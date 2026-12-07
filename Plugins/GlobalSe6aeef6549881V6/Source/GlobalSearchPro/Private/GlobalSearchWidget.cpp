// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchWidget.h"
#include "GlobalSearchPro.h"
#include "GlobalSearchProStyle.h"
#include "GlobalSearchProSettings.h"
#include "GlobalSearchCore.h"
#include "GlobalSearchWindow.h"
#include "BlueprintSearchIndexer.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Application/SlateApplication.h"
#include "EditorStyleSet.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "BlueprintEditor.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor.h"
#include "GraphEditorSettings.h"
#include "GraphEditor.h"
#include "SGraphPanel.h"
#include "SNodePanel.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_CustomEvent.h"
#include "Async/Async.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"

#define LOCTEXT_NAMESPACE "GlobalSearchWidget"

// Static member definition
TArray<SGlobalSearchWidget*> SGlobalSearchWidget::ActiveWidgets;

// Forward declarations for helper functions
static FLinearColor GetPinTypeColor(const FEdGraphPinType& PinType);
static FString GetPinTypeName(const FEdGraphPinType& PinType);

// Use GlobalSearchCore for all filter types (ensures consistency with GlobalSearchWindow)
static const TArray<ESearchResultType>& GetAllFilterTypes()
{
	return FGlobalSearchCore::GetAllFilterTypes();
}

// Helper function to find the function/event that contains a node by tracing execution pins
static FString FindContainingFunctionName(UEdGraphNode* TargetNode, UEdGraph* Graph)
{
	if (!TargetNode || !Graph)
	{
		return TEXT("Unknown");
	}

	// Check if the graph itself is a function graph
	if (Graph->GetSchema()->GetGraphType(Graph) == GT_Function)
	{
		// Look for function entry node
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (UK2Node_FunctionEntry* FunctionEntry = Cast<UK2Node_FunctionEntry>(Node))
			{
				if (!FunctionEntry->CustomGeneratedFunctionName.IsNone())
				{
					return FunctionEntry->CustomGeneratedFunctionName.ToString();
				}
				return Graph->GetName();
			}
		}
		return Graph->GetName();
	}

	// For EventGraph, we need to trace back through execution pins to find the root event
	TSet<UEdGraphNode*> VisitedNodes;
	TArray<UEdGraphNode*> NodesToCheck;
	NodesToCheck.Add(TargetNode);

	while (NodesToCheck.Num() > 0)
	{
		UEdGraphNode* CurrentNode = NodesToCheck.Pop();

		if (VisitedNodes.Contains(CurrentNode))
		{
			continue;
		}
		VisitedNodes.Add(CurrentNode);

		// Check if this is an event node
		if (UK2Node_Event* EventNode = Cast<UK2Node_Event>(CurrentNode))
		{
			return EventNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
		}

		// Check if this is a custom event
		if (UK2Node_CustomEvent* CustomEventNode = Cast<UK2Node_CustomEvent>(CurrentNode))
		{
			return CustomEventNode->GetNodeTitle(ENodeTitleType::ListView).ToString();
		}

		// Check if this is a function entry (in case we're in a function graph)
		if (UK2Node_FunctionEntry* FunctionEntry = Cast<UK2Node_FunctionEntry>(CurrentNode))
		{
			if (!FunctionEntry->CustomGeneratedFunctionName.IsNone())
			{
				return FunctionEntry->CustomGeneratedFunctionName.ToString();
			}
			if (FunctionEntry->GetGraph())
			{
				return FunctionEntry->GetGraph()->GetName();
			}
		}

		// Trace back through input execution pins
		for (UEdGraphPin* Pin : CurrentNode->Pins)
		{
			if (Pin && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec && Pin->Direction == EGPD_Input)
			{
				// Follow linked pins backwards
				for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
				{
					if (LinkedPin && LinkedPin->GetOwningNode())
					{
						NodesToCheck.Add(LinkedPin->GetOwningNode());
					}
				}
			}
		}
	}

	// If we couldn't find an event/function, just return the graph name
	return Graph->GetName();
}

void SGlobalSearchWidget::Construct(const FArguments& InArgs)
{
	// Store location for visibility control
	Location = InArgs._Location;

	// Get the shared indexer from the module
	Indexer = FGlobalSearchProModule::GetIndexer();

	// Initialize cached hint text
	CachedHintText = GetHintText();

	// Restore the user's per-project preset. New filter types default to enabled.
	UGlobalSearchProSettings::Get()->LoadTypeFilterPreset(ActiveFilters);

	// Initialize filter categories for organized UI
	InitializeFilterCategories();

	// Load search history from settings
	LoadSearchHistory();

	// Set dynamic visibility based on settings
	SetVisibility(TAttribute<EVisibility>::Create(TAttribute<EVisibility>::FGetter::CreateLambda([this]()
	{
		const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get();
		return Settings && Settings->IsLocationEnabled(Location) ? EVisibility::Visible : EVisibility::Collapsed;
	})));

	ChildSlot
	[
		SAssignNew(MenuAnchor, SMenuAnchor)
		.Placement(MenuPlacement_BelowAnchor)
		.Method(EPopupMethod::UseCurrentWindow)
		.OnGetMenuContent(this, &SGlobalSearchWidget::GetMenuContent)
		.OnMenuOpenChanged(this, &SGlobalSearchWidget::OnResultsMenuOpenChanged)
		[
			SNew(SBox)
			.WidthOverride(400.0f)  // Filters moved inside results panel
			.HeightOverride(26.0f)
			.Padding(FMargin(3.0f, 0.0f, 0.0f, 0.0f))
			[
				SNew(SOverlay)

				// Search box (base layer)
				+ SOverlay::Slot()
				[
					SAssignNew(SearchBox, SSearchBox)
					.HintText_Lambda([this]() { return CachedHintText; })
					.ToolTipText(LOCTEXT("SearchSyntaxTooltip", "All terms are required. Use || between alternatives, for example: Status.Active || Status.Blocked"))
					.OnTextChanged(this, &SGlobalSearchWidget::OnSearchTextChanged)
					.OnTextCommitted(this, &SGlobalSearchWidget::OnSearchTextCommitted)
					// Recreating the results popup may briefly restore focus here. Leave a
					// typing caret instead of selecting the complete query.
					.SelectAllTextWhenFocused(false)
				]

				// Re-index button (overlay, aligned right)
				+ SOverlay::Slot()
				.HAlign(HAlign_Right)
				.VAlign(VAlign_Center)
				.Padding(FMargin(0.0f, 0.0f, 8.0f, 0.0f))
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "FlatButton")
					.ContentPadding(FMargin(1.0f, 2.0f))
					.IsEnabled_Lambda([this]()
					{
						return Indexer.IsValid() && Indexer->IsIndexingComplete();
					})
					.ToolTipText(LOCTEXT("ReindexTooltip", "Force a complete re-indexation of all blueprints. Use this if search results don't match the current project state."))
					.OnClicked_Lambda([this]()
					{
						if (Indexer.IsValid())
						{
							// Show confirmation dialog
							EAppReturnType::Type Result = FMessageDialog::Open(
								EAppMsgType::YesNo,
								LOCTEXT("ReindexConfirmMessage", "This will delete the current search cache and re-index all blueprints in the project.\n\nThis operation may take several minutes depending on the number of assets.\n\nDo you want to continue?"),
								LOCTEXT("ReindexConfirmTitle", "Confirm Re-indexation")
							);

							if (Result == EAppReturnType::Yes)
							{
								Indexer->ForceReindex();
								// Clear current search results since we're re-indexing
								SearchResults.Empty();
								if (ResultsListView.IsValid())
								{
									ResultsListView->RequestListRefresh();
								}
							}
						}
						return FReply::Handled();
					})
					[
						SNew(SHorizontalBox)

						// Refresh icon
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(0.0f, 0.0f, 4.0f, 0.0f)
						[
							SNew(SImage)
							.Image(FAppStyle::GetBrush("Icons.Refresh"))
							.ColorAndOpacity(FSlateColor::UseForeground())
						]

						// Text
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Text_Lambda([this]()
							{
								return Indexer.IsValid() && !Indexer->IsIndexingComplete()
									? LOCTEXT("IndexingButton", "Indexing...")
									: LOCTEXT("ReindexButton", "Re-index");
							})
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
						]
					]
				]
			]
		]
	];

	// Register timer to update indexing progress and tick indexer
	RegisterActiveTimer(0.1f, FWidgetActiveTimerDelegate::CreateSP(this, &SGlobalSearchWidget::UpdateIndexingProgress));

	// Register this instance for focus tracking (so dropdown knows when click is on search bar)
	RegisterInstance();
}

SGlobalSearchWidget::~SGlobalSearchWidget()
{
	++SearchRequestGeneration;

	// Unregister this instance from focus tracking
	UnregisterInstance();

	// The indexer is now managed by the module, so we don't need to shut it down here
	// Just clear our reference
	Indexer.Reset();
}

void SGlobalSearchWidget::RegisterInstance()
{
	// Add this instance (raw pointer is safe because we unregister in destructor)
	ActiveWidgets.AddUnique(this);
}

void SGlobalSearchWidget::UnregisterInstance()
{
	// Remove this instance from the list
	ActiveWidgets.Remove(this);
}

bool SGlobalSearchWidget::IsPointInsideAnySearchWidget(const FVector2D& ScreenPosition)
{
	// Check each active widget
	for (SGlobalSearchWidget* Widget : ActiveWidgets)
	{
		if (Widget)
		{
			// Get the widget's geometry in screen space
			const FGeometry WidgetGeometry = Widget->GetCachedGeometry();

			// Convert to screen space (absolute position)
			const FVector2D AbsoluteTopLeft = WidgetGeometry.LocalToAbsolute(FVector2D::ZeroVector);
			const FVector2D AbsoluteSize = WidgetGeometry.GetAbsoluteSize();
			const FSlateRect ScreenRect(AbsoluteTopLeft, AbsoluteTopLeft + AbsoluteSize);

			if (ScreenRect.ContainsPoint(ScreenPosition))
			{
				return true;
			}
		}
	}

	return false;
}

void SGlobalSearchWidget::ReopenDropdownWithText(const FString& SearchText)
{
	// Find the first active widget that has focus or is valid
	for (SGlobalSearchWidget* Widget : ActiveWidgets)
	{
		if (Widget && Widget->SearchBox.IsValid())
		{
			// Reopen the dropdown with the saved search text
			const FGeometry SearchBoxGeometry = Widget->SearchBox->GetCachedGeometry();
			SGlobalSearchWindow::OpenAsDropdown(Widget->SearchBox, SearchBoxGeometry, SearchText);

			// Update the widget's current search query
			Widget->CurrentSearchQuery = SearchText;
			break;
		}
	}
}

FText SGlobalSearchWidget::GetHintText() const
{
	if (!Indexer.IsValid())
	{
		return LOCTEXT("Initializing", "Initializing...");
	}

	// Check if cache load failed (show error to user)
	if (Indexer->HasCacheLoadError())
	{
		FString ErrorMsg = Indexer->GetCacheLoadErrorMessage();
		return FText::FromString(FString::Printf(TEXT("⚠️ %s"), *ErrorMsg));
	}

	// Check if loading cache (highest priority - happens first)
	if (Indexer->IsLoadingCache())
	{
		return LOCTEXT("LoadingCache", "Loading from local cache...");
	}

	// Check if saving cache
	if (Indexer->IsSavingCache())
	{
		return LOCTEXT("SavingCache", "Saving search cache...");
	}

	// Check if resolving references
	if (Indexer->IsResolvingReferences())
	{
		int32 RefCount = Indexer->GetDeferredReferencesCount();
		return FText::Format(
			LOCTEXT("ResolvingReferences", "Resolving cross-blueprint references... ({0} deferred)"),
			FText::AsNumber(RefCount)
		);
	}

	if (!Indexer->IsIndexingComplete())
	{
		int32 Current = Indexer->GetIndexedCount();
		int32 Total = Indexer->GetTotalBlueprintsCount();
		float Progress = Indexer->GetIndexingProgress() * 100.0f;

		// Special case: If we haven't indexed anything yet but have blueprints to index,
		// check if a cache file exists - if so, we're loading from cache
		if (Current == 0 && Total > 0)
		{
			FString CachePath = FBlueprintSearchIndexer::GetCacheFilePath();
			if (FPaths::FileExists(CachePath))
			{
				return LOCTEXT("LoadingCache", "Loading from local cache...");
			}
		}

		return FText::Format(
			LOCTEXT("IndexingFormat", "Indexing blueprints... {0}/{1} ({2}%)"),
			FText::AsNumber(Current),
			FText::AsNumber(Total),
			FText::AsNumber(FMath::RoundToInt(Progress))
		);
	}

	return LOCTEXT("SearchHint", "Search blueprints, functions, variables, events...");
}

void SGlobalSearchWidget::OnSearchTextChanged(const FText& InText)
{
	const FString SearchText = InText.ToString();

	// If text is empty, close dropdown
	if (SearchText.IsEmpty())
	{
		CurrentSearchQuery.Empty();
		SGlobalSearchWindow::CloseDropdown();
		return;
	}

	CurrentSearchQuery = SearchText;

	// Open or re-anchor the shared dropdown. Calling this while another editor's
	// search bar owns it closes/recreates the native child under the new window.
	if (SearchBox.IsValid())
	{
		const FGeometry SearchBoxGeometry = SearchBox->GetCachedGeometry();
		SGlobalSearchWindow::OpenAsDropdown(SearchBox, SearchBoxGeometry, SearchText);
	}
}

void SGlobalSearchWidget::OnSearchTextCommitted(const FText& InText, ETextCommit::Type CommitType)
{
	// Handle Enter press - the dropdown handles navigation
	// Don't close on focus loss - let the user click on results in dropdown
}

TSharedRef<SWidget> SGlobalSearchWidget::GetMenuContent()
{
	// PERFORMANCE: Cache menu content to prevent recreating widgets on every call
	// This eliminates a major memory leak where SMenuAnchor would call this multiple times
	if (!CachedMenuContent.IsValid() || bNeedsMenuRebuild)
	{
		CachedMenuContent = SNew(SBox)
		.MinDesiredWidth(400.0f)
		.MaxDesiredWidth(600.0f)  // Limit horizontal expansion
		.MaxDesiredHeight_Lambda([this]() { return bFiltersExpanded ? 750.0f : 500.0f; })  // Expand when filters are open
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Menu.Background"))
			.Padding(5.0f)
			[
				SNew(SVerticalBox)

				// Compact filters header (always visible)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(5.0f, 2.0f)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "FlatButton")
					.HAlign(HAlign_Fill)
					.ForegroundColor_Lambda([this]()
					{
						const int32 ActiveCount = ActiveFilters.Num();
						const int32 TotalCount = GetAllFilterTypes().Num();
						if (ActiveCount == TotalCount)
						{
							return FSlateColor::UseForeground();
						}
						return ActiveCount == 0
							? FSlateColor(FLinearColor(1.0f, 0.62f, 0.12f))
							: FSlateColor(FLinearColor(0.35f, 0.65f, 1.0f));
					})
					.ToolTipText(LOCTEXT("ExpandFiltersTooltip", "Show or hide the active search type filters"))
					.OnClicked(this, &SGlobalSearchWidget::OnToggleFiltersExpanded)
					[
						SNew(SHorizontalBox)

						// Filter icon
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(0.0f, 0.0f, 5.0f, 0.0f)
						[
							SNew(SImage)
							.Image(FAppStyle::GetBrush("Icons.Filter"))
							.ColorAndOpacity(FSlateColor::UseForeground())
						]

						// Filter text
						+ SHorizontalBox::Slot()
						.FillWidth(1.0f)
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Text(this, &SGlobalSearchWidget::GetFilterHeaderText)
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
						]

						// Expand/collapse arrow
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Text_Lambda([this]() { return bFiltersExpanded ? FText::FromString(TEXT("▲")) : FText::FromString(TEXT("▼")); })
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
						]
					]
				]

				// Filters content (only visible when expanded)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(5.0f, 0.0f)
				[
					SNew(SBox)
					.Visibility_Lambda([this]() { return bFiltersExpanded ? EVisibility::Visible : EVisibility::Collapsed; })
					.MaxDesiredHeight(280.0f)  // Increased to fit 3 columns with 9 filters each
					[
						GetFilterMenuContent()
					]
				]

				// Separator
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SSeparator)
				]

				// Results count
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(5.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([this]()
					{
						const int32 DisplayedCount = SearchResults.Num();
						if (DisplayedCount >= MaxResultsAfterDebounce)
						{
							// Results were limited - show helpful message
							return FText::Format(
								LOCTEXT("ResultsCountLimited", "Showing first {0} results. Refine your search for more specific results."),
								FText::AsNumber(DisplayedCount));
						}
						return FText::Format(LOCTEXT("ResultsCount", "{0} results found"), FText::AsNumber(DisplayedCount));
					})
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.AutoWrapText(true)
				]

				// Separator
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SSeparator)
				]

				// Results list
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					SNew(SOverlay)

					// Results list (visible when we have results)
					// IMPORTANT: Do NOT wrap SListView in SScrollBox - it breaks virtualization!
					// SListView has its own internal scrolling.
					+ SOverlay::Slot()
					[
						SAssignNew(ResultsListView, SListView<TSharedPtr<FBlueprintSearchResult>>)
						.ListItemsSource(&SearchResults)
						.OnGenerateRow(this, &SGlobalSearchWidget::OnGenerateRow)
						.OnMouseButtonClick(this, &SGlobalSearchWidget::OnItemClicked)
						.SelectionMode(ESelectionMode::Single)
						.Visibility_Lambda([this]() { return SearchResults.Num() > 0 ? EVisibility::Visible : EVisibility::Collapsed; })
					]

					// "No results" message (visible when we have no results)
					+ SOverlay::Slot()
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Visibility_Lambda([this]() { return SearchResults.Num() == 0 ? EVisibility::Visible : EVisibility::Collapsed; })
						.Text(LOCTEXT("NoResults", "No results found. Try adjusting your filters."))
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
						.Justification(ETextJustify::Center)
					]
				]
			]
		];

		// Mark cache as fresh
		bNeedsMenuRebuild = false;
	}

	return CachedMenuContent.ToSharedRef();
}

TSharedRef<ITableRow> SGlobalSearchWidget::OnGenerateRow(TSharedPtr<FBlueprintSearchResult> Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	// Check if it's a container variable and override icon/color/type
	const FSlateBrush* Icon = GetIconForType(Item->Type);
	FSlateColor IconColor = GetColorForType(Item->Type);
	FText TypeText = GetTypeDisplayText(Item->Type);

	// For variables, use the pin type color
	if (Item->Type == ESearchResultType::Variable)
	{
		IconColor = FSlateColor(GetPinTypeColor(Item->PinType));

		// Override for container types
		if (Item->IsArrayVariable())
		{
			Icon = FAppStyle::GetBrush("Kismet.VariableList.ArrayTypeIcon");
			TypeText = LOCTEXT("TypeArray", "Array");
		}
		else if (Item->IsSetVariable())
		{
			Icon = FAppStyle::GetBrush("Kismet.VariableList.SetTypeIcon");
			TypeText = LOCTEXT("TypeSet", "Set");
		}
		else if (Item->IsMapVariable())
		{
			Icon = FAppStyle::GetBrush("Kismet.VariableList.MapKeyTypeIcon");
			TypeText = LOCTEXT("TypeMap", "Map");
		}
		else
		{
			// Simple variable - show the type name in the badge
			TypeText = FText::FromString(GetPinTypeName(Item->PinType));
		}
	}
	// For GameplayTags, check if they come from a container and use appropriate icon
	else if (Item->Type == ESearchResultType::GameplayTag)
	{
		// Check ContextInfo to determine container type
		if (Item->ContextInfo.Contains(TEXT("(array:")))
		{
			Icon = FAppStyle::GetBrush("Kismet.VariableList.ArrayTypeIcon");
		}
		else if (Item->ContextInfo.Contains(TEXT("(set:")))
		{
			Icon = FAppStyle::GetBrush("Kismet.VariableList.SetTypeIcon");
		}
		else if (Item->ContextInfo.Contains(TEXT("(map")))
		{
			Icon = FAppStyle::GetBrush("Kismet.VariableList.MapKeyTypeIcon");
		}
		// else keep the default GameplayTag icon
	}

	return SNew(SSearchResultItem, OwnerTable)
		.Result(Item)
		.Icon(Icon)
		.IconColor(IconColor)
		.TypeText(TypeText)
		.OnShowReferences_Lambda([this, Item]()
		{
			// For single reference, navigate directly
			if (Item->GetReferenceCount() == 1)
			{
				NavigateToReference(Item->References[0]);
			}
			else
			{
				ShowReferencesWindow(Item);
			}
		})
		.OnNavigateToReference(FOnNavigateToReference::CreateSP(this, &SGlobalSearchWidget::NavigateToReference));
}

void SGlobalSearchWidget::OnItemClicked(TSharedPtr<FBlueprintSearchResult> Item)
{
	NavigateToResult(Item);
	MenuAnchor->SetIsOpen(false);
	SearchBox->SetText(FText::GetEmpty());
}

void SGlobalSearchWidget::NavigateToResult(TSharedPtr<FBlueprintSearchResult> Result)
{
	FGlobalSearchCore::Get().NavigateToResult(Result);
}

const FSlateBrush* SGlobalSearchWidget::GetIconForType(ESearchResultType Type) const
{
	// Delegate to GlobalSearchCore for consistency with GlobalSearchWindow
	return FGlobalSearchCore::Get().GetIconForType(Type);
}

FSlateColor SGlobalSearchWidget::GetColorForType(ESearchResultType Type) const
{
	// Delegate to GlobalSearchCore for consistency with GlobalSearchWindow
	return FGlobalSearchCore::Get().GetColorForType(Type);
}

FText SGlobalSearchWidget::GetTypeDisplayText(ESearchResultType Type) const
{
	// Delegate to GlobalSearchCore for consistency with GlobalSearchWindow
	return FGlobalSearchCore::Get().GetTypeDisplayText(Type);
}

void SGlobalSearchWidget::ExecuteSearch()
{
	// Mark search as in progress and clear pending flag
	bSearchInProgress = true;
	bSearchPending = false;

	// Apply the pending query
	CurrentSearchQuery = PendingSearchQuery;

	// PERFORMANCE: Execute search asynchronously to prevent UI blocking
	ExecuteSearchAsync();

	// Note: bSearchInProgress will be cleared in OnAsyncSearchComplete()
}

void SGlobalSearchWidget::UpdateSearchResults()
{
	if (!Indexer.IsValid() || !Indexer->IsIndexingComplete())
	{
		SearchResults.Empty();
		TotalResultsFound = 0;
		if (ResultsListView.IsValid())
		{
			ResultsListView->RequestListRefresh();
		}
		return;
	}

	// If no filters are active, don't show any results
	if (ActiveFilters.Num() == 0)
	{
		SearchResults.Empty();
		TotalResultsFound = 0;
		if (ResultsListView.IsValid())
		{
			ResultsListView->ClearSelection();
			ResultsListView->RequestListRefresh();
		}
		return;
	}

	if (CurrentSearchQuery.IsEmpty())
	{
		SearchResults.Empty();
		TotalResultsFound = 0;
		if (ResultsListView.IsValid())
		{
			ResultsListView->ClearSelection();
			ResultsListView->RequestListRefresh();
		}
		return;
	}

	// PERFORMANCE: Limit results to prevent UI overwhelm
	// Use the class constant for result limiting
	const int32 MaxSearchResults = MaxResultsAfterDebounce;

	// Perform search (pass active filters so indexer can filter BEFORE limiting results)
	TArray<FBlueprintSearchResult> RawResults = Indexer->Search(CurrentSearchQuery, MaxSearchResults, &ActiveFilters);

	// Store total for UI message
	TotalResultsFound = RawResults.Num();

	// PERFORMANCE: Clear and reserve to avoid reallocations
	SearchResults.Empty(RawResults.Num());
	SearchResults.Reserve(RawResults.Num());

	// Convert to shared pointers (type filtering already done in indexer)
	for (FBlueprintSearchResult& Result : RawResults)
	{
		// PERFORMANCE: Use MoveTemp to avoid copying the result data
		TSharedPtr<FBlueprintSearchResult> SharedResult = MakeShared<FBlueprintSearchResult>(MoveTemp(Result));
		SearchResults.Add(SharedResult);
	}

	// Refresh the list view - use RequestListRefresh (lighter than RebuildList)
	if (ResultsListView.IsValid())
	{
		ResultsListView->ClearSelection();
		ResultsListView->ScrollToTop();
		ResultsListView->RequestListRefresh();
	}

	// PERFORMANCE: Invalidate menu cache so it rebuilds with new results
	// This prevents stale widget references and ensures proper cleanup
	InvalidateMenuCache();

	// Open dropdown if we have results or if we're actively searching (even with 0 results)
	// Keep menu open so user can adjust filters
	if (!CurrentSearchQuery.IsEmpty() && MenuAnchor.IsValid())
	{
		MenuAnchor->SetIsOpen(true, false); // false = don't take focus
	}
	else if (CurrentSearchQuery.IsEmpty() && MenuAnchor.IsValid())
	{
		MenuAnchor->SetIsOpen(false);
	}
}

void SGlobalSearchWidget::ExecuteSearchAsync()
{
	if (!Indexer.IsValid() || !Indexer->IsIndexingComplete())
	{
		bSearchInProgress = false;
		return;
	}

	CurrentAsyncSearchQuery = CurrentSearchQuery;
	const FString Query = CurrentAsyncSearchQuery;
	const TSet<ESearchResultType> Filters = ActiveFilters;
	const uint64 RequestGeneration = ++SearchRequestGeneration;
	TSharedPtr<FBlueprintSearchIndexer> SearchIndexer = Indexer;
	TWeakPtr<SGlobalSearchWidget> WeakSearchWidget = StaticCastSharedRef<SGlobalSearchWidget>(AsShared());

	Async(EAsyncExecution::ThreadPool, [WeakSearchWidget, SearchIndexer, Query, Filters, RequestGeneration]() mutable
	{
		TArray<FBlueprintSearchResult> Results = SearchIndexer->Search(Query, MaxResultsAfterDebounce, &Filters);
		AsyncTask(ENamedThreads::GameThread, [WeakSearchWidget, Results = MoveTemp(Results), Query, RequestGeneration]() mutable
		{
			if (TSharedPtr<SGlobalSearchWidget> StrongThis = WeakSearchWidget.Pin())
			{
				StrongThis->OnAsyncSearchComplete(MoveTemp(Results), Query, RequestGeneration);
			}
		});
	});
}

void SGlobalSearchWidget::PerformMemoryCleanup()
{
	// PERFORMANCE: Shrink SearchResults array to release excess memory
	SearchResults.Shrink();

	// Clear cached menu content to free widgets
	CachedMenuContent.Reset();
	bNeedsMenuRebuild = true;

	// Request list refresh to release widget references
	if (ResultsListView.IsValid())
	{
		ResultsListView->RequestListRefresh();
	}
}

void SGlobalSearchWidget::OnAsyncSearchComplete(TArray<FBlueprintSearchResult> Results, FString Query, uint64 RequestGeneration)
{
	// Check if this search is still relevant (user might have typed more)
	if (RequestGeneration != SearchRequestGeneration || Query != CurrentAsyncSearchQuery)
	{
		// Results are stale - ignore them without changing the active request state.
		return;
	}

	// Increment search counter
	SearchCount++;

	// PERFORMANCE: Perform aggressive cleanup every 10 searches to prevent memory accumulation
	if (SearchCount % 10 == 0)
	{
		PerformMemoryCleanup();
	}

	// Update total count
	TotalResultsFound = Results.Num();

	// Convert to shared pointers
	SearchResults.Empty(Results.Num());
	SearchResults.Reserve(Results.Num());

	for (FBlueprintSearchResult& Result : Results)
	{
		TSharedPtr<FBlueprintSearchResult> SharedResult = MakeShared<FBlueprintSearchResult>(MoveTemp(Result));
		SearchResults.Add(SharedResult);
	}

	// Refresh the list view
	if (ResultsListView.IsValid())
	{
		ResultsListView->ClearSelection();
		ResultsListView->ScrollToTop();
		ResultsListView->RequestListRefresh();
	}

	// Invalidate menu cache
	InvalidateMenuCache();

	// Open/close dropdown
	if (!CurrentSearchQuery.IsEmpty() && MenuAnchor.IsValid())
	{
		MenuAnchor->SetIsOpen(true, false);
	}
	else if (CurrentSearchQuery.IsEmpty() && MenuAnchor.IsValid())
	{
		MenuAnchor->SetIsOpen(false);
	}

	// Mark search as complete
	bSearchInProgress = false;
}

EActiveTimerReturnType SGlobalSearchWidget::UpdateIndexingProgress(double InCurrentTime, float InDeltaTime)
{
	// === DEBOUNCE CHECK ===
	// If there's a pending search and enough time has passed, execute it
	if (bSearchPending && !bSearchInProgress)
	{
		double CurrentTime = FPlatformTime::Seconds();
		double TimeSinceLastChange = CurrentTime - LastSearchChangeTime;

		if (TimeSinceLastChange >= SearchDebounceSeconds)
		{
			// Debounce period complete - execute search
			ExecuteSearch();
		}
	}

	// Update cached hint text explicitly
	FText NewHintText = GetHintText();

	// Only invalidate if the text actually changed to avoid unnecessary redraws
	if (!CachedHintText.EqualTo(NewHintText))
	{
		CachedHintText = NewHintText;

		// Force Slate to redraw by invalidating the widget
		if (SearchBox.IsValid())
		{
			SearchBox->Invalidate(EInvalidateWidgetReason::Paint);
		}

		// Also invalidate parent to ensure update
		Invalidate(EInvalidateWidgetReason::Paint);
	}

	// Keep ticking forever
	return EActiveTimerReturnType::Continue;
}

FReply SGlobalSearchWidget::OnFocusReceived(const FGeometry& MyGeometry, const FFocusEvent& InFocusEvent)
{
	// Forward focus to search box
	if (SearchBox.IsValid())
	{
		// If we have a search query and the dropdown is not open, reopen it
		// This handles the case where user clicks back on the search bar after the dropdown auto-closed
		if (!CurrentSearchQuery.IsEmpty() && !SGlobalSearchWindow::IsDropdownOpen())
		{
			const FGeometry SearchBoxGeometry = SearchBox->GetCachedGeometry();
			SGlobalSearchWindow::OpenAsDropdown(SearchBox, SearchBoxGeometry, CurrentSearchQuery);
		}

		return FReply::Handled().SetUserFocus(SearchBox.ToSharedRef(), EFocusCause::SetDirectly);
	}

	return SCompoundWidget::OnFocusReceived(MyGeometry, InFocusEvent);
}

// SSearchResultItem implementation

static FLinearColor GetPinTypeColor(const FEdGraphPinType& PinType)
{
	// Use Unreal's standard pin type colors
	const UGraphEditorSettings* Settings = GetDefault<UGraphEditorSettings>();
	if (Settings)
	{
		// Boolean - Red
		if (PinType.PinCategory == UEdGraphSchema_K2::PC_Boolean)
		{
			return Settings->BooleanPinTypeColor;
		}
		// Byte/Integer - Cyan
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Byte ||
				 PinType.PinCategory == UEdGraphSchema_K2::PC_Int ||
				 PinType.PinCategory == UEdGraphSchema_K2::PC_Int64)
		{
			return Settings->IntPinTypeColor;
		}
		// Float/Double - Green
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Real)
		{
			return Settings->FloatPinTypeColor;
		}
		// String - Magenta/Pink
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_String)
		{
			return Settings->StringPinTypeColor;
		}
		// Name - Light Purple
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Name)
		{
			return Settings->NamePinTypeColor;
		}
		// Text - Pink
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Text)
		{
			return Settings->TextPinTypeColor;
		}
		// Struct - Blue
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Struct)
		{
			return Settings->StructPinTypeColor;
		}
		// Object - Cyan/Blue
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Object ||
				 PinType.PinCategory == UEdGraphSchema_K2::PC_SoftObject)
		{
			return Settings->ObjectPinTypeColor;
		}
		// Class - Purple
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Class ||
				 PinType.PinCategory == UEdGraphSchema_K2::PC_SoftClass)
		{
			return Settings->ClassPinTypeColor;
		}
		// Interface - Light Cyan
		else if (PinType.PinCategory == UEdGraphSchema_K2::PC_Interface)
		{
			return Settings->InterfacePinTypeColor;
		}
	}

	// Default color
	return FLinearColor::White;
}

static FString GetPinTypeName(const FEdGraphPinType& PinType)
{
	FString TypeName;

	// Get the base type name
	if (PinType.PinSubCategoryObject.IsValid())
	{
		TypeName = PinType.PinSubCategoryObject->GetName();
	}
	else
	{
		TypeName = PinType.PinCategory.ToString();
	}

	// Add container type prefix (Array, Set, Map)
	if (PinType.ContainerType == EPinContainerType::Array)
	{
		TypeName = FString::Printf(TEXT("Array<%s>"), *TypeName);
	}
	else if (PinType.ContainerType == EPinContainerType::Set)
	{
		TypeName = FString::Printf(TEXT("Set<%s>"), *TypeName);
	}
	else if (PinType.ContainerType == EPinContainerType::Map)
	{
		FString ValueType = TEXT("Value");
		if (PinType.PinValueType.TerminalSubCategoryObject.IsValid())
		{
			ValueType = PinType.PinValueType.TerminalSubCategoryObject->GetName();
		}
		else if (!PinType.PinValueType.TerminalCategory.IsNone())
		{
			ValueType = PinType.PinValueType.TerminalCategory.ToString();
		}
		TypeName = FString::Printf(TEXT("Map<%s, %s>"), *TypeName, *ValueType);
	}

	return TypeName;
}

void SSearchResultItem::Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& InOwnerTable)
{
	Result = InArgs._Result;
	OnShowReferences = InArgs._OnShowReferences;
	OnNavigateToReference = InArgs._OnNavigateToReference;

	// PERFORMANCE: Don't build ReferencePtrs here - do it lazily in GetReferencesMenuContent()
	// This avoids creating hundreds of shared pointers during list construction

	// PERFORMANCE: Pre-calculate all text values to avoid lambdas being called every frame
	// This is critical for virtualized list performance

	// Pre-calculate subtitle text (owner info or context)
	FText CachedSubtitleText = FText::GetEmpty();
	if (Result->Type == ESearchResultType::AssetTag || Result->Type == ESearchResultType::GameplayTag)
	{
		if (!Result->ContextInfo.IsEmpty())
		{
			CachedSubtitleText = FText::FromString(Result->ContextInfo);
		}
	}
	else
	{
		bool bShowOwner = false;
		switch (Result->Type)
		{
			case ESearchResultType::Function:
			case ESearchResultType::Variable:
			case ESearchResultType::Event:
			case ESearchResultType::CustomEvent:
			case ESearchResultType::Macro:
			case ESearchResultType::Comment:
				bShowOwner = !Result->OwnerBlueprintName.IsEmpty();
				break;
			default:
				break;
		}
		if (bShowOwner)
		{
			CachedSubtitleText = FText::FromString(FString::Printf(TEXT("in %s"), *Result->OwnerBlueprintName));
		}
	}

	// Pre-calculate reference count text and visibility
	const bool bHasReferences = Result->HasReferences();
	const int32 RefCount = Result->GetReferenceCount();
	const EVisibility RefButtonVisibility = bHasReferences ? EVisibility::Visible : EVisibility::Collapsed;
	const FText CachedRefCountText = bHasReferences
		? FText::Format(LOCTEXT("RefCount", "{0} ref{1}"), RefCount, RefCount == 1 ? FText::GetEmpty() : FText::FromString(TEXT("s")))
		: FText::GetEmpty();
	const FText CachedRefTooltipText = bHasReferences
		? FText::Format(LOCTEXT("RefCountTooltip", "Click to show/hide {0} reference(s)"), RefCount)
		: FText::GetEmpty();

	// Build the main content based on type
	TSharedRef<SWidget> MainContentWidget = SNullWidget::NullWidget;

	if (Result->Type == ESearchResultType::Variable &&
		(Result->IsArrayVariable() || Result->IsSetVariable() || Result->IsMapVariable()))
	{
		// For container variables, show name + full type on the right
		MainContentWidget = SNew(SHorizontalBox)
			// Variable name
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Result->DisplayName))
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
			// Full type for containers (e.g., "Map<Name, BP_Button>")
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				.Padding(FMargin(5.0f, 2.0f))
				[
					SNew(STextBlock)
					.Text(FText::FromString(GetPinTypeName(Result->PinType)))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
					.ColorAndOpacity(GetPinTypeColor(Result->PinType))
				]
			];
	}
	else if (Result->Type == ESearchResultType::AssetTag || Result->Type == ESearchResultType::GameplayTag)
	{
		// For tags, show arrow notation: "-> BP ActorName"
		// Determine asset type abbreviation from the Blueprint
		FString AssetTypeAbbrev = TEXT("BP");
		if (Result->Blueprint.IsValid())
		{
			UBlueprint* BP = Result->Blueprint.Get();
			if (BP->GetClass()->GetFName() == TEXT("WidgetBlueprint"))
			{
				AssetTypeAbbrev = TEXT("Widget");
			}
			else if (BP->GetClass()->GetFName() == TEXT("AnimBlueprint"))
			{
				AssetTypeAbbrev = TEXT("Anim");
			}
		}

		MainContentWidget = SNew(STextBlock)
			.Text(FText::FromString(FString::Printf(TEXT("-> %s %s"), *AssetTypeAbbrev, *Result->DisplayName)))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}
	else
	{
		// For simple variables and other types, just show the name
		MainContentWidget = SNew(STextBlock)
			.Text(FText::FromString(Result->DisplayName))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}

	STableRow<TSharedPtr<FBlueprintSearchResult>>::Construct(
		STableRow<TSharedPtr<FBlueprintSearchResult>>::FArguments()
		.Padding(2.0f)
		.Content()
		[
			SNew(SHorizontalBox)

			// Icon
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f)
			[
				SNew(SImage)
				.Image(InArgs._Icon)
				.ColorAndOpacity(InArgs._IconColor)
			]

			// Type badge
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				.Padding(FMargin(5.0f, 2.0f))
				[
					SNew(STextBlock)
					.Text(InArgs._TypeText)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
					.ColorAndOpacity(InArgs._IconColor)
				]
			]

			// Main content (takes all available space)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f)
			[
				SNew(SVerticalBox)

				// Display name (with variable type if applicable)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					MainContentWidget
				]

				// Owner blueprint name (only for blueprint elements)
				// PERFORMANCE: Use pre-calculated text instead of lambda
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(CachedSubtitleText)
					.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
			]

			// Reference count badge - AT THE END (only show if has references)
			// PERFORMANCE: Use pre-calculated values instead of lambdas
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f)
			[
				SAssignNew(ReferencesMenuAnchor, SMenuAnchor)
				.Placement(MenuPlacement_ComboBox)
				.Method(EPopupMethod::UseCurrentWindow)
				.IsCollapsedByParent(false)  // Keep menu open even when focus is lost to tooltip
				.OnGetMenuContent(this, &SSearchResultItem::GetReferencesMenuContent)
				.OnMenuOpenChanged(this, &SSearchResultItem::OnReferencesMenuOpenChanged)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "FlatButton.Success")  // Green button style
					.ContentPadding(FMargin(6.0f, 3.0f))
					.Visibility(RefButtonVisibility)  // Pre-calculated visibility
					.OnClicked(this, &SSearchResultItem::OnReferenceBadgeClicked)
					.ToolTipText(CachedRefTooltipText)  // Pre-calculated tooltip
					[
						SNew(SHorizontalBox)

						// Icon
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(0.0f, 0.0f, 4.0f, 0.0f)
						[
							SNew(SImage)
							.Image(FAppStyle::GetBrush("Icons.Search"))
							.ColorAndOpacity(FLinearColor::White)
						]

						// Text
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Text(CachedRefCountText)  // Pre-calculated text
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
							.ColorAndOpacity(FLinearColor::White)
						]
					]
				]
			]
		],
		InOwnerTable
	);
}

FReply SSearchResultItem::OnReferenceBadgeClicked()
{
	if (!Result.IsValid() || !Result->HasReferences())
	{
		return FReply::Handled();
	}

	// Toggle dropdown based on our tracked state (open if closed, close if open)
	if (ReferencesMenuAnchor.IsValid())
	{
		// Don't take focus when opening - this prevents issues with interactive tooltips
		ReferencesMenuAnchor->SetIsOpen(!bReferencesMenuOpen, false);
	}

	return FReply::Handled();
}

void SSearchResultItem::OnReferencesMenuOpenChanged(bool bIsOpen)
{
	// Track the actual state of the menu
	bReferencesMenuOpen = bIsOpen;
}

SSearchResultItem::~SSearchResultItem()
{
	// Clear shared pointers to help prevent memory leaks
	Result.Reset();
	ReferencesMenuAnchor.Reset();
	ReferencePtrs.Empty();
	CurrentPreviewReference.Reset();
	GraphPreviewWidget.Reset();
	CachedReferencesMenuContent.Reset();
}

FReply SSearchResultItem::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	// Check for right-click
	if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton && Result->HasReferences())
	{
		// Open context menu
		FSlateApplication::Get().PushMenu(
			AsShared(),
			FWidgetPath(),
			BuildContextMenu().ToSharedRef(),
			MouseEvent.GetScreenSpacePosition(),
			FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu)
		);
		return FReply::Handled();
	}

	// Call parent implementation for other mouse buttons
	return STableRow<TSharedPtr<FBlueprintSearchResult>>::OnMouseButtonUp(MyGeometry, MouseEvent);
}

TSharedPtr<SWidget> SSearchResultItem::BuildContextMenu()
{
	if (!Result->HasReferences())
	{
		return SNullWidget::NullWidget;
	}

	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.AddMenuEntry(
		FText::Format(LOCTEXT("FindReferences", "Find References ({0})"), Result->GetReferenceCount()),
		FText::Format(LOCTEXT("FindReferencesTooltip", "Show all {0} references to this element"), Result->GetReferenceCount()),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]()
		{
			if (OnShowReferences.IsBound())
			{
				OnShowReferences.Execute();
			}
		}))
	);

	return MenuBuilder.MakeWidget();
}

// Helper widget to hold references list
class SReferencesListWidget : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SReferencesListWidget) {}
		SLATE_ARGUMENT(TArray<FBlueprintReference>, References)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		// Copy references to our internal array
		for (const FBlueprintReference& Ref : InArgs._References)
		{
			ReferencePtrs.Add(MakeShared<FBlueprintReference>(Ref));
		}

		ChildSlot
		[
			SAssignNew(ReferencesList, SListView<TSharedPtr<FBlueprintReference>>)
			.ListItemsSource(&ReferencePtrs)
			.OnGenerateRow(this, &SReferencesListWidget::OnGenerateRow)
			.OnMouseButtonDoubleClick(this, &SReferencesListWidget::OnDoubleClick)
		];
	}

	void SetOnNavigateDelegate(TFunction<void(const FBlueprintReference&)> InDelegate)
	{
		OnNavigate = InDelegate;
	}

	virtual ~SReferencesListWidget()
	{
		// PERFORMANCE: Clean up shared pointers to help prevent memory leaks
		ReferencePtrs.Empty();
		ReferencesList.Reset();
		OnNavigate = nullptr;
	}

private:
	TSharedRef<ITableRow> OnGenerateRow(TSharedPtr<FBlueprintReference> RefItem, const TSharedRef<STableViewBase>& OwnerTable)
	{
		return SNew(STableRow<TSharedPtr<FBlueprintReference>>, OwnerTable)
			.Padding(2.0f)
			[
				SNew(SHorizontalBox)

				// Icon
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(5.0f, 0.0f)
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.Search"))
				]

				// Reference info
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(5.0f, 0.0f)
				[
					SNew(SVerticalBox)

					// Display name (Blueprint - Graph)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(STextBlock)
						.Text(FText::FromString(RefItem->DisplayName))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
					]

					// Context info
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(STextBlock)
						.Text(FText::FromString(RefItem->ContextInfo))
						.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					]
				]
			];
	}

	void OnDoubleClick(TSharedPtr<FBlueprintReference> RefItem)
	{
		if (OnNavigate && RefItem.IsValid())
		{
			OnNavigate(*RefItem);
		}
	}

	TArray<TSharedPtr<FBlueprintReference>> ReferencePtrs;
	TSharedPtr<SListView<TSharedPtr<FBlueprintReference>>> ReferencesList;
	TFunction<void(const FBlueprintReference&)> OnNavigate;
};

void SGlobalSearchWidget::ShowReferencesWindow(TSharedPtr<FBlueprintSearchResult> Result)
{
	if (!Result.IsValid() || !Result->HasReferences())
	{
		return;
	}

	// Create a new window to show references
	TSharedRef<SWindow> ReferencesWindow = SNew(SWindow)
		.Title(FText::Format(LOCTEXT("ReferencesWindowTitle", "References to '{0}'"), FText::FromString(Result->DisplayName)))
		.ClientSize(FVector2D(600, 400))
		.SupportsMaximize(true)
		.SupportsMinimize(true);

	// Create the references list widget
	TSharedPtr<SReferencesListWidget> RefListWidget;

	// Set window content
	ReferencesWindow->SetContent(
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(5.0f)
		[
			SNew(SVerticalBox)

			// Header
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(5.0f)
			[
				SNew(STextBlock)
				.Text(FText::Format(LOCTEXT("ReferencesHeader", "Found {0} reference(s):"), Result->GetReferenceCount()))
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
			]

			// References list
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SAssignNew(RefListWidget, SReferencesListWidget)
				.References(Result->References)
			]

			// Instructions
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(5.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("ReferencesInstructions", "Double-click a reference to navigate to it"))
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 9))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		]
	);

	// Set the navigation delegate using a lambda that captures this
	RefListWidget->SetOnNavigateDelegate([this](const FBlueprintReference& Ref)
	{
		NavigateToReference(Ref);
	});

	// Show the window
	FSlateApplication::Get().AddWindow(ReferencesWindow);
}

void SGlobalSearchWidget::NavigateToReference(const FBlueprintReference& Reference)
{
	FGlobalSearchCore::Get().NavigateToReference(Reference);
}

// Custom widget that wraps the graph editor and handles Control key for panning
class SInteractiveGraphPreview : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SInteractiveGraphPreview) {}
		SLATE_ARGUMENT(TSharedPtr<FBlueprintReference>, RefItem)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		RefItem = InArgs._RefItem;

		if (!RefItem.IsValid() || RefItem->BlueprintPath.IsEmpty())
		{
			ChildSlot
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Reference not available")))
				.Justification(ETextJustify::Center)
			];
			return;
		}

		// Try to resolve Blueprint if not already loaded (e.g., loaded from cache)
		if (!RefItem->Blueprint.IsValid())
		{
			// First try in-memory lookup (fast, no disk I/O)
			UBlueprint* LoadedBP = FindObject<UBlueprint>(nullptr, *RefItem->BlueprintPath);

			if (!LoadedBP)
			{
				// Blueprint not in memory - load ASYNCHRONOUSLY
				ChildSlot
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("Loading preview...")))
					.Justification(ETextJustify::Center)
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				];

				// Start async load, rebuild widget content when complete
				FSoftObjectPath SoftPath(RefItem->BlueprintPath);
				TWeakPtr<SInteractiveGraphPreview> WeakSelf = StaticCastSharedRef<SInteractiveGraphPreview>(AsShared());

				AsyncLoadHandle = UAssetManager::Get().GetStreamableManager().RequestAsyncLoad(
					SoftPath,
					FStreamableDelegate::CreateLambda([WeakSelf, SoftPath]()
					{
						if (TSharedPtr<SInteractiveGraphPreview> StrongThis = WeakSelf.Pin())
						{
							// Pre-resolve the Blueprint from the loaded package
							UObject* LoadedObj = SoftPath.ResolveObject();
							if (UBlueprint* BP = Cast<UBlueprint>(LoadedObj))
							{
								StrongThis->RefItem->Blueprint = BP;
							}
							StrongThis->OnBlueprintLoaded();
						}
					})
				);
				return;
			}

			// Blueprint found in memory - resolve graph pointers
			RefItem->Blueprint = LoadedBP;
			ResolveGraphFromBlueprint(LoadedBP);
		}

		BuildGraphContent();
	}

	~SInteractiveGraphPreview()
	{
		if (AsyncLoadHandle.IsValid())
		{
			AsyncLoadHandle->CancelHandle();
		}
	}

private:
	/** Called when async blueprint load completes (Blueprint already set by callback) */
	void OnBlueprintLoaded()
	{
		UBlueprint* LoadedBP = RefItem->Blueprint.Get();
		if (!LoadedBP)
		{
			ChildSlot
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Graph not available")))
				.Justification(ETextJustify::Center)
			];
			return;
		}

		ResolveGraphFromBlueprint(LoadedBP);
		BuildGraphContent();
	}

	/** Resolve the graph pointer from a loaded blueprint */
	void ResolveGraphFromBlueprint(UBlueprint* LoadedBP)
	{
		RefItem->Graph = FGlobalSearchCore::Get().ResolveGraph(
			LoadedBP,
			RefItem->Graph.Get(),
			RefItem->GraphName,
			RefItem->NodeGuid);
	}

	/** Build the graph editor UI content (called after blueprint is available) */
	void BuildGraphContent()
	{
		if (!RefItem->Graph.IsValid())
		{
			ChildSlot
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Graph not available")))
				.Justification(ETextJustify::Center)
			];
			return;
		}

		UEdGraph* Graph = RefItem->Graph.Get();

		// Find the target node
		UEdGraphNode* TargetNode = nullptr;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (Node && Node->NodeGuid == RefItem->NodeGuid)
			{
				TargetNode = Node;
				break;
			}
		}

		if (!TargetNode)
		{
			ChildSlot
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Node not found")))
				.Justification(ETextJustify::Center)
			];
			return;
		}

		// Create graph editor appearance
		FGraphAppearanceInfo AppearanceInfo;
		AppearanceInfo.CornerText = FText::FromString(RefItem->GraphName);

		// Create a simple graph editor just for preview (interactive, but not editable)
		SGraphEditor::FGraphEditorEvents Events;

		GraphEditor = SNew(SGraphEditor)
			.GraphToEdit(Graph)
			.IsEditable(false)
			.ShowGraphStateOverlay(false)
			.Appearance(AppearanceInfo)
			.GraphEvents(Events);

		// Get the graph panel immediately
		SGraphPanel* GraphPanel = GraphEditor->GetGraphPanel();

		if (GraphPanel)
		{
			// Calculate bounds of the node
			FVector2D NodeSize(TargetNode->NodeWidth, TargetNode->NodeHeight);
			if (NodeSize.X <= 0) NodeSize.X = 200.0f;
			if (NodeSize.Y <= 0) NodeSize.Y = 100.0f;

			FVector2D TopLeft(TargetNode->NodePosX, TargetNode->NodePosY);
			FVector2D BottomRight = TopLeft + NodeSize;
			FVector2D BoundsCenter = (TopLeft + BottomRight) * 0.5f;

			const float DesiredZoom = 0.6f;

			// Calculate view offset for a 500x400 viewport (our box size)
			const FVector2D ViewportSize(500.0f, 400.0f);
			FVector2D ViewOffset = BoundsCenter - (ViewportSize / (2.0f * DesiredZoom));

			// Apply immediately
			GraphPanel->RestoreViewSettings(ViewOffset, DesiredZoom);
		}

		// Get Blueprint name
		FString BlueprintName = TEXT("Unknown");
		if (RefItem->Blueprint.IsValid())
		{
			BlueprintName = RefItem->Blueprint.Get()->GetName();
		}

		// Get Function name using the helper function
		FString FunctionName = FindContainingFunctionName(TargetNode, Graph);

		// Get Node title
		FText NodeTitle = TargetNode->GetNodeTitle(ENodeTitleType::ListView);

		ChildSlot
		[
			SNew(SVerticalBox)

			// Header with Blueprint and Function info
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(5.0f)
			[
				SNew(SVerticalBox)

				// Blueprint and Function info
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(FString::Printf(TEXT("Owner: %s | Function: %s"), *BlueprintName, *FunctionName)))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(FLinearColor(0.8f, 0.8f, 1.0f))
				]

				// Node title
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 3.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(FText::Format(FText::FromString(TEXT("Node: {0}")), NodeTitle))
					.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
			]

			// Graph preview
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SNew(SBox)
				.WidthOverride(500.0f)
				.HeightOverride(400.0f)
				[
					GraphEditor.ToSharedRef()
				]
			]
		];
	}

	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		// If we're panning (Control + left mouse button held)
		if (bIsPanning && MouseEvent.IsControlDown() && MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton))
		{
			if (GraphEditor.IsValid())
			{
				SGraphPanel* GraphPanel = GraphEditor->GetGraphPanel();
				if (GraphPanel)
				{
					// Calculate pan delta based on mouse movement
					FVector2D CurrentMousePosition = MouseEvent.GetScreenSpacePosition();
					FVector2D CursorDelta = CurrentMousePosition - LastMousePosition;
					LastMousePosition = CurrentMousePosition;

					// Get current view settings
					FVector2D CurrentViewOffset = GraphPanel->GetViewOffset();
					float CurrentZoom = GraphPanel->GetZoomAmount();

					// Apply pan (negate delta for natural scrolling)
					FVector2D NewViewOffset = CurrentViewOffset - (CursorDelta / CurrentZoom);
					GraphPanel->RestoreViewSettings(NewViewOffset, CurrentZoom);

					// CRITICAL: Return Handled() to prevent event from reaching SGraphPanel
					// which might try to capture mouse and close the menu
					return FReply::Handled();
				}
			}
		}

		// When Control is pressed, consume all mouse moves to prevent graph interaction
		if (MouseEvent.IsControlDown())
		{
			return FReply::Handled();
		}

		return FReply::Unhandled();
	}

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		// If control is pressed, start panning but DON'T capture mouse
		// Capturing the mouse causes the menu stack to collapse
		if (MouseEvent.IsControlDown() && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
		{
			bIsPanning = true;
			LastMousePosition = MouseEvent.GetScreenSpacePosition();
			return FReply::Handled().PreventThrottling();
		}

		// CRITICAL: When Control is pressed, consume ALL mouse button events
		// to prevent them from reaching SGraphPanel
		if (MouseEvent.IsControlDown())
		{
			return FReply::Handled();
		}

		return FReply::Unhandled();
	}

	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		// Stop panning when mouse button is released
		if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && bIsPanning)
		{
			bIsPanning = false;
			return FReply::Handled();
		}

		// CRITICAL: When Control is pressed, consume ALL mouse button events
		// to prevent them from reaching SGraphPanel
		if (MouseEvent.IsControlDown())
		{
			return FReply::Handled();
		}

		return FReply::Unhandled();
	}

	virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override
	{
		// If we leave the widget, stop panning
		if (bIsPanning)
		{
			bIsPanning = false;
		}

		SCompoundWidget::OnMouseLeave(MouseEvent);
	}

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

		// If we're panning but Control was released, stop panning
		if (bIsPanning && !FSlateApplication::Get().GetModifierKeys().IsControlDown())
		{
			bIsPanning = false;
		}
	}

	virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		// If control is pressed, allow zooming
		if (MouseEvent.IsControlDown() && GraphEditor.IsValid())
		{
			SGraphPanel* GraphPanel = GraphEditor->GetGraphPanel();
			if (GraphPanel)
			{
				// Get current view settings
				FVector2D CurrentViewOffset = GraphPanel->GetViewOffset();
				float CurrentZoom = GraphPanel->GetZoomAmount();

				// Calculate new zoom
				const float ZoomDelta = MouseEvent.GetWheelDelta() * 0.1f;
				float NewZoom = FMath::Clamp(CurrentZoom + ZoomDelta, 0.1f, 2.0f);

				// Zoom towards mouse position
				FVector2D WidgetSpaceMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
				FVector2D GraphSpaceMousePos = (WidgetSpaceMousePos + CurrentViewOffset) / CurrentZoom;
				FVector2D NewViewOffset = (GraphSpaceMousePos * NewZoom) - WidgetSpaceMousePos;

				GraphPanel->RestoreViewSettings(NewViewOffset, NewZoom);

				return FReply::Handled();
			}
		}

		return FReply::Unhandled();
	}

	virtual FCursorReply OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const override
	{
		// Change cursor when control is pressed to indicate panning is available
		if (CursorEvent.IsControlDown())
		{
			if (CursorEvent.IsMouseButtonDown(EKeys::LeftMouseButton) || bIsPanning)
			{
				return FCursorReply::Cursor(EMouseCursor::GrabHandClosed);
			}
			return FCursorReply::Cursor(EMouseCursor::GrabHand);
		}

		return FCursorReply::Cursor(EMouseCursor::Default);
	}

private:
	TSharedPtr<FBlueprintReference> RefItem;
	TSharedPtr<SGraphEditor> GraphEditor;
	TSharedPtr<FStreamableHandle> AsyncLoadHandle;
	bool bIsPanning = false;
	FVector2D LastMousePosition = FVector2D::ZeroVector;
};

TSharedRef<SWidget> SSearchResultItem::GetReferencesMenuContent()
{
	// PERFORMANCE: Cache menu content to prevent recreating widgets on every call
	if (!CachedReferencesMenuContent.IsValid() || bNeedsReferencesMenuRebuild)
	{
		// PERFORMANCE: Build ReferencePtrs lazily only when dropdown is opened
		if (ReferencePtrs.Num() == 0 && Result.IsValid() && Result->References.Num() > 0)
		{
			ReferencePtrs.Reserve(Result->References.Num());
			for (const FBlueprintReference& Ref : Result->References)
			{
				ReferencePtrs.Add(MakeShared<FBlueprintReference>(Ref));
			}
		}

		// Set initial preview to first reference if available
		if (ReferencePtrs.Num() > 0)
		{
			CurrentPreviewReference = ReferencePtrs[0];
		}

		CachedReferencesMenuContent = SNew(SBox)
		.MinDesiredWidth(900.0f)  // Wider to accommodate split view
		.MinDesiredHeight(450.0f)
		.MaxDesiredHeight(600.0f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Menu.Background"))
			.Padding(5.0f)
			[
				SNew(SVerticalBox)

				// Header
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(5.0f)
				[
					SNew(SHorizontalBox)

					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(STextBlock)
						.Text(FText::Format(LOCTEXT("ReferencesDropdownHeader", "{0} reference(s):"), Result->GetReferenceCount()))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					]
				]

				// Separator
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SSeparator)
				]

				// Split view: List on left, Preview on right
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					SNew(SHorizontalBox)

					// Left side: References list
					+ SHorizontalBox::Slot()
					.FillWidth(0.35f)  // 35% width for list
					[
						SNew(SBorder)
						.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
						.Padding(2.0f)
						[
							SNew(SScrollBox)
							+ SScrollBox::Slot()
							[
								SNew(SListView<TSharedPtr<FBlueprintReference>>)
								.ListItemsSource(&ReferencePtrs)
								.OnGenerateRow(this, &SSearchResultItem::OnGenerateReferenceRow)
								.OnMouseButtonDoubleClick(this, &SSearchResultItem::OnReferenceItemDoubleClicked)
								.OnSelectionChanged(this, &SSearchResultItem::OnReferenceSelectionChanged)
								.SelectionMode(ESelectionMode::Single)
							]
						]
					]

					// Right side: Graph preview
					+ SHorizontalBox::Slot()
					.FillWidth(0.65f)  // 65% width for preview
					.Padding(5.0f, 0.0f, 0.0f, 0.0f)
					[
						SNew(SBorder)
						.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
						.Padding(5.0f)
						[
							// Dynamic preview widget that updates based on selection
							SAssignNew(GraphPreviewWidget, SBox)
							[
								// Initial preview content
								SNew(SInteractiveGraphPreview)
								.RefItem(CurrentPreviewReference)
							]
						]
					]
				]
			]
		];

		// Mark cache as fresh
		bNeedsReferencesMenuRebuild = false;
	}

	return CachedReferencesMenuContent.ToSharedRef();
}

void SSearchResultItem::OnReferenceSelectionChanged(TSharedPtr<FBlueprintReference> SelectedItem, ESelectInfo::Type SelectInfo)
{
	if (SelectedItem.IsValid())
	{
		// PERFORMANCE: Only update if the reference actually changed
		// This prevents recreating the expensive SInteractiveGraphPreview widget
		// when the user clicks the same item multiple times
		if (CurrentPreviewReference != SelectedItem)
		{
			// Update the current preview reference
			CurrentPreviewReference = SelectedItem;

			// Update the preview widget
			if (GraphPreviewWidget.IsValid())
			{
				GraphPreviewWidget->SetContent(
					SNew(SInteractiveGraphPreview)
					.RefItem(CurrentPreviewReference)
				);
			}
		}
	}
}

void SSearchResultItem::OnReferenceItemDoubleClicked(TSharedPtr<FBlueprintReference> RefItem)
{
	if (RefItem.IsValid() && OnNavigateToReference.IsBound())
	{
		// Close the dropdown
		if (ReferencesMenuAnchor.IsValid())
		{
			ReferencesMenuAnchor->SetIsOpen(false);
		}

		// Navigate directly to the specific reference (only on double-click)
		OnNavigateToReference.Execute(*RefItem);
	}
}

TSharedRef<ITableRow> SSearchResultItem::OnGenerateReferenceRow(TSharedPtr<FBlueprintReference> RefItem, const TSharedRef<STableViewBase>& OwnerTable)
{
	// Simple row without tooltip - the preview is now shown in the panel on the right
	return SNew(STableRow<TSharedPtr<FBlueprintReference>>, OwnerTable)
		.Padding(2.0f)
		[
			SNew(SHorizontalBox)

			// Icon
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.Search"))
			]

			// Reference info
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f)
			[
				SNew(SVerticalBox)

				// Display name (Blueprint - Graph)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(RefItem->DisplayName))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				]

				// Context info
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(RefItem->ContextInfo))
					.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
			]
		];
}

TSharedRef<SWidget> SGlobalSearchWidget::GetFilterMenuContent()
{
	TSharedRef<SVerticalBox> CategoryList = SNew(SVerticalBox);
	for (int32 CategoryIndex = 0; CategoryIndex < FilterCategories.Num(); ++CategoryIndex)
	{
		CategoryList->AddSlot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 3.0f)
		[
			BuildFilterCategoryRow(CategoryIndex)
		];
	}

	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("Menu.Background"))
		.Padding(6.0f)
		[
			SNew(SVerticalBox)

			// Compact heading and global toggle.
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("FilterTypesHeading", "SEARCH TYPES"))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([this]()
					{
						return FText::Format(
							LOCTEXT("ActiveFilterCount", "{0}/{1} active"),
							FText::AsNumber(ActiveFilters.Num()),
							FText::AsNumber(GetAllFilterTypes().Num()));
					})
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "FlatButton")
					.ContentPadding(FMargin(6.0f, 2.0f))
					.Text_Lambda([this]()
					{
						return AreAllFiltersActive()
							? LOCTEXT("DeselectAll", "None")
							: LOCTEXT("SelectAll", "All");
					})
					.OnClicked(this, &SGlobalSearchWidget::OnToggleAllFilters)
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 4.0f)
			[
				SNew(SSeparator)
			]

			+ SVerticalBox::Slot()
			.MaxHeight(260.0f)
			[
				SNew(SScrollBox)
				+ SScrollBox::Slot()
				[
					CategoryList
				]
			]
		];
}

TSharedRef<SWidget> SGlobalSearchWidget::MakeFilterCheckbox(ESearchResultType Type, const FText& Label)
{
	return SNew(SCheckBox)
		.Style(FGlobalSearchProStyle::Get(), "GlobalSearchPro.FilterToggle")
		.IsChecked(this, &SGlobalSearchWidget::IsFilterActive, Type)
		.OnCheckStateChanged(this, &SGlobalSearchWidget::OnFilterToggled, Type)
		.Padding(FMargin(5.0f, 3.0f))
		.ToolTipText(FText::Format(LOCTEXT("EmbeddedFilterTypeTooltip", "Include or exclude {0} results"), Label))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 6.0f, 0.0f)
			[
				SNew(SImage)
				.Image(FGlobalSearchCore::Get().GetIconForType(Type))
				.ColorAndOpacity_Lambda([this, Type]()
				{
					return ActiveFilters.Contains(Type)
						? FSlateColor::UseForeground()
						: FSlateColor(FLinearColor(0.38f, 0.38f, 0.42f));
				})
				.DesiredSizeOverride(FVector2D(14.0f, 14.0f))
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(Label)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.ColorAndOpacity_Lambda([this, Type]()
				{
					return ActiveFilters.Contains(Type)
						? FSlateColor::UseForeground()
						: FSlateColor::UseSubduedForeground();
				})
			]
		];
}

void SGlobalSearchWidget::OnFilterToggled(ECheckBoxState NewState, ESearchResultType Type)
{
	if (NewState == ECheckBoxState::Checked)
	{
		ActiveFilters.Add(Type);
	}
	else
	{
		ActiveFilters.Remove(Type);
	}

	// Update search results immediately (real-time filtering)
	UGlobalSearchProSettings::GetMutable()->SaveTypeFilterPreset(ActiveFilters);
	UpdateSearchResults();

	// Filters are now inside the results panel, so no need to manage separate menu
}

ECheckBoxState SGlobalSearchWidget::IsFilterActive(ESearchResultType Type) const
{
	return ActiveFilters.Contains(Type) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

FReply SGlobalSearchWidget::OnToggleAllFilters()
{
	if (AreAllFiltersActive())
	{
		// Deselect all
		ActiveFilters.Empty();
	}
	else
	{
		// PERFORMANCE: Select all using the static helper (DRY principle)
		ActiveFilters.Empty();
		for (ESearchResultType Type : GetAllFilterTypes())
		{
			ActiveFilters.Add(Type);
		}
	}

	// Update search results immediately
	UGlobalSearchProSettings::GetMutable()->SaveTypeFilterPreset(ActiveFilters);
	UpdateSearchResults();

	return FReply::Handled();
}

bool SGlobalSearchWidget::AreAllFiltersActive() const
{
	return FGlobalSearchCore::AreAllFiltersActive(ActiveFilters);
}

void SGlobalSearchWidget::OnFilterMenuOpenChanged(bool bIsOpen)
{
	bFilterMenuOpen = bIsOpen;

	// Just track the state - don't try to keep both menus open simultaneously
	// (that causes an infinite loop of reopening)
}

void SGlobalSearchWidget::OnResultsMenuOpenChanged(bool bIsOpen)
{
	bResultsMenuOpen = bIsOpen;

	// PERFORMANCE: When menu closes, aggressively clean up to prevent memory leaks
	if (!bIsOpen)
	{
		// Clear list view selection and refresh to release widget references
		if (ResultsListView.IsValid())
		{
			ResultsListView->ClearSelection();
			ResultsListView->RequestListRefresh();
		}

		// CRITICAL: Clear cached menu content to free up all widgets
		// This prevents accumulation of widgets across multiple searches
		CachedMenuContent.Reset();
		bNeedsMenuRebuild = true;

		// Also clear each result item's cached references menu
		for (TSharedPtr<FBlueprintSearchResult>& Result : SearchResults)
		{
			// The SSearchResultItem widgets will be destroyed when RequestListRefresh happens
			// Their destructors will clean up their caches
		}
	}
}

FText SGlobalSearchWidget::GetFilterHeaderText() const
{
	int32 NumActive = ActiveFilters.Num();
	int32 TotalFilters = GetAllFilterTypes().Num();

	if (NumActive == TotalFilters)
	{
		return LOCTEXT("AllFiltersActive", "Filters: All Types");
	}
	else if (NumActive == 0)
	{
		return LOCTEXT("NoFiltersActive", "Filters: None (no results will show)");
	}
	else
	{
		return FText::Format(LOCTEXT("SomeFiltersActive", "Filters: {0} active"), FText::AsNumber(NumActive));
	}
}

FReply SGlobalSearchWidget::OnToggleFiltersExpanded()
{
	bFiltersExpanded = !bFiltersExpanded;
	return FReply::Handled();
}

//========================================================================
// Filter Categories
//========================================================================

void SGlobalSearchWidget::InitializeFilterCategories()
{
	FilterCategories.Empty();

	// Blueprint Elements
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryBlueprint", "Blueprint"),
		{
			ESearchResultType::Blueprint,
			ESearchResultType::Function,
			ESearchResultType::Variable,
			ESearchResultType::LocalVariable,
			ESearchResultType::Event,
			ESearchResultType::CustomEvent,
			ESearchResultType::Macro,
			ESearchResultType::Delegate,
			ESearchResultType::Node,
			ESearchResultType::Comment
		}
	));

	// Blueprint Types
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryBlueprintTypes", "Blueprint Types"),
		{
			ESearchResultType::WidgetBlueprint,
			ESearchResultType::AnimBlueprint,
			ESearchResultType::Interface,
			ESearchResultType::ControlRigBlueprint
		}
	));

	// Data Assets
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryData", "Data"),
		{
			ESearchResultType::DataAsset,
			ESearchResultType::DataTable,
			ESearchResultType::Struct,
			ESearchResultType::Enum,
			ESearchResultType::CurveFloat,
			ESearchResultType::CurveLinearColor,
			ESearchResultType::CurveVector,
			ESearchResultType::StateTree,
			ESearchResultType::SmartObjectDefinition
		}
	));

	// Materials & Textures
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryMaterials", "Materials"),
		{
			ESearchResultType::Material,
			ESearchResultType::MaterialInstance,
			ESearchResultType::MaterialFunction,
			ESearchResultType::SubsurfaceProfile,
			ESearchResultType::RuntimeVirtualTexture
		}
	));

	// Textures
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryTextures", "Textures"),
		{
			ESearchResultType::Texture,
			ESearchResultType::TextureCube,
			ESearchResultType::TextureRenderTarget,
			ESearchResultType::MediaTexture
		}
	));

	// Meshes
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryMeshes", "Meshes"),
		{
			ESearchResultType::StaticMesh,
			ESearchResultType::SkeletalMesh,
			ESearchResultType::Skeleton,
			ESearchResultType::GeometryCollection,
			ESearchResultType::GeometryCache
		}
	));

	// Animation
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryAnimation", "Animation"),
		{
			ESearchResultType::AnimSequence,
			ESearchResultType::AnimMontage,
			ESearchResultType::BlendSpace,
			ESearchResultType::BlendSpace1D,
			ESearchResultType::AnimComposite,
			ESearchResultType::AimOffset,
			ESearchResultType::PoseAsset,
			ESearchResultType::IKRetargeter,
			ESearchResultType::IKRig,
			ESearchResultType::MirrorDataTable,
			ESearchResultType::AnimNotify,
			ESearchResultType::ControlRigSequence,
			ESearchResultType::ControlRigPose,
			ESearchResultType::MotionWarpingAsset
		}
	));

	// Audio
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryAudio", "Audio"),
		{
			ESearchResultType::Sound,
			ESearchResultType::SoundCue,
			ESearchResultType::SoundWave,
			ESearchResultType::SoundClass,
			ESearchResultType::SoundMix,
			ESearchResultType::ReverbEffect,
			ESearchResultType::SoundAttenuation,
			ESearchResultType::SoundConcurrency,
			ESearchResultType::DialogueWave,
			ESearchResultType::SoundModulation,
			ESearchResultType::MetaSoundSource,
			ESearchResultType::MetaSoundPatch
		}
	));

	// Media
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryMedia", "Media"),
		{
			ESearchResultType::MediaPlayer,
			ESearchResultType::MediaSource,
			ESearchResultType::FileMediaSource,
			ESearchResultType::StreamMediaSource,
			ESearchResultType::ImgMediaSource
		}
	));

	// VFX
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryVFX", "VFX"),
		{
			ESearchResultType::ParticleSystem,
			ESearchResultType::NiagaraSystem,
			ESearchResultType::NiagaraEmitter,
			ESearchResultType::NiagaraScript,
			ESearchResultType::FieldSystem
		}
	));

	// AI
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryAI", "AI"),
		{
			ESearchResultType::BehaviorTree,
			ESearchResultType::BlackboardData,
			ESearchResultType::EnvQuery,
			ESearchResultType::AIController,
			ESearchResultType::MassEntityConfig
		}
	));

	// Gameplay Abilities
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryGAS", "Gameplay Abilities"),
		{
			ESearchResultType::GameplayAbility,
			ESearchResultType::GameplayEffect,
			ESearchResultType::GameplayCue
		}
	));

	// Input
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryInput", "Input"),
		{
			ESearchResultType::InputAction,
			ESearchResultType::InputMappingContext
		}
	));

	// World & Levels
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryWorld", "World"),
		{
			ESearchResultType::Map,
			ESearchResultType::LevelSequence,
			ESearchResultType::VolumetricCloud
		}
	));

	// Foliage & Landscape
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryFoliage", "Foliage & Landscape"),
		{
			ESearchResultType::FoliageType,
			ESearchResultType::LandscapeLayer,
			ESearchResultType::LandscapeLayerInfoObject,
			ESearchResultType::LandscapeGrassType,
			ESearchResultType::ProceduralFoliage,
			ESearchResultType::PCGGraph
		}
	));

	// Paper2D
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryPaper2D", "Paper2D"),
		{
			ESearchResultType::PaperSprite,
			ESearchResultType::PaperFlipbook,
			ESearchResultType::PaperTileSet,
			ESearchResultType::PaperTileMap
		}
	));

	// Physics
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryPhysics", "Physics"),
		{
			ESearchResultType::PhysicsAsset,
			ESearchResultType::PhysicalMaterial,
			ESearchResultType::ChaosCache
		}
	));

	// Actors placed in loaded levels
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryLevelActors", "Level Actors"),
		{
			ESearchResultType::LevelActor,
			ESearchResultType::LevelLight,
			ESearchResultType::LevelVolume,
			ESearchResultType::LevelCamera,
			ESearchResultType::LevelTrigger,
			ESearchResultType::LevelSpawnPoint,
			ESearchResultType::LevelNavigation,
			ESearchResultType::LevelAudio,
			ESearchResultType::LevelDecal,
			ESearchResultType::LevelReflection
		}
	));

	// Tags
	FilterCategories.Add(FGSPFilterCategory(
		LOCTEXT("CategoryTags", "Tags"),
		{
			ESearchResultType::AssetTag
		}
	));

	// Keep this UI in lockstep with the authoritative list of types that the
	// indexers can actually produce. This prevents future enum additions from
	// silently creating checkboxes that can never return a result.
	const TArray<ESearchResultType>& SupportedTypes = FGlobalSearchCore::GetAllFilterTypes();
	for (int32 CategoryIndex = FilterCategories.Num() - 1; CategoryIndex >= 0; --CategoryIndex)
	{
		FilterCategories[CategoryIndex].Types.RemoveAll(
			[&SupportedTypes](ESearchResultType Type)
			{
				return !SupportedTypes.Contains(Type);
			});

		if (FilterCategories[CategoryIndex].Types.IsEmpty())
		{
			FilterCategories.RemoveAt(CategoryIndex);
		}
	}

	// Start compact: expose the most common Blueprint filters and keep the
	// remaining groups one click away inside the scrollable panel.
	for (FGSPFilterCategory& Category : FilterCategories)
	{
		Category.bIsExpanded = false;
	}
	if (!FilterCategories.IsEmpty())
	{
		FilterCategories[0].bIsExpanded = true;
	}
}

TSharedRef<SWidget> SGlobalSearchWidget::BuildFilterCategoryRow(int32 CategoryIndex)
{
	if (!FilterCategories.IsValidIndex(CategoryIndex))
	{
		return SNullWidget::NullWidget;
	}

	const FGSPFilterCategory& Category = FilterCategories[CategoryIndex];
	TSharedRef<SVerticalBox> FilterItems = SNew(SVerticalBox);
	for (const ESearchResultType Type : Category.Types)
	{
		FilterItems->AddSlot()
		.AutoHeight()
		.Padding(2.0f, 1.0f)
		[
			MakeFilterCheckbox(Type, FGlobalSearchCore::Get().GetTypeDisplayText(Type))
		];
	}

	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("Brushes.Panel"))
		.Padding(FMargin(3.0f, 2.0f))
		[
		SNew(SVerticalBox)

		// Category header (clickable to expand/collapse)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "FlatButton")
			.ContentPadding(FMargin(2.0f, 1.0f))
			.OnClicked_Lambda([this, CategoryIndex]()
			{
				OnCategoryToggleExpanded(CategoryIndex);
				InvalidateFilterMenuCache();
				return FReply::Handled();
			})
			[
				SNew(SHorizontalBox)

				// Expand/collapse arrow
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([this, CategoryIndex]()
					{
						return FilterCategories.IsValidIndex(CategoryIndex) && FilterCategories[CategoryIndex].bIsExpanded
							? FText::FromString(TEXT("\u25BC"))  // Down arrow
							: FText::FromString(TEXT("\u25B6")); // Right arrow
					})
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
				]

				// Category name
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(Category.Name)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
				]

				// Active count badge
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([this, CategoryIndex]()
					{
						const int32 ActiveCount = GetActiveCategoryFilterCount(CategoryIndex);
						const int32 TotalCount = FilterCategories.IsValidIndex(CategoryIndex)
							? FilterCategories[CategoryIndex].Types.Num()
							: 0;
						return FText::Format(
							LOCTEXT("CategoryCountFormat", "{0}/{1}"),
							FText::AsNumber(ActiveCount),
							FText::AsNumber(TotalCount));
					})
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
					.ColorAndOpacity_Lambda([this, CategoryIndex]()
					{
						return AreCategoryFiltersActive(CategoryIndex)
							? FSlateColor::UseForeground()
							: FSlateColor(FLinearColor(1.0f, 0.7f, 0.0f));
					})
				]

				// Toggle all button
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "FlatButton")
					.ContentPadding(FMargin(4.0f, 0.0f))
					.OnClicked_Lambda([this, CategoryIndex]()
					{
						OnCategoryToggleAll(CategoryIndex);
						return FReply::Handled();
					})
					[
						SNew(STextBlock)
						.Text_Lambda([this, CategoryIndex]()
						{
							return AreCategoryFiltersActive(CategoryIndex)
								? LOCTEXT("CategoryDeselectAll", "None")
								: LOCTEXT("CategorySelectAll", "All");
						})
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
					]
				]
			]
		]

		// Category items (only shown when expanded)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBox)
			.Visibility_Lambda([this, CategoryIndex]()
			{
				return FilterCategories.IsValidIndex(CategoryIndex) && FilterCategories[CategoryIndex].bIsExpanded
					? EVisibility::Visible
					: EVisibility::Collapsed;
			})
			.Padding(FMargin(16.0f, 0.0f, 0.0f, 4.0f))
			[
				FilterItems
			]
		]
	];
}

void SGlobalSearchWidget::OnCategoryToggleExpanded(int32 CategoryIndex)
{
	if (FilterCategories.IsValidIndex(CategoryIndex))
	{
		FilterCategories[CategoryIndex].bIsExpanded = !FilterCategories[CategoryIndex].bIsExpanded;
	}
}

bool SGlobalSearchWidget::AreCategoryFiltersActive(int32 CategoryIndex) const
{
	if (!FilterCategories.IsValidIndex(CategoryIndex))
	{
		return false;
	}

	const FGSPFilterCategory& Category = FilterCategories[CategoryIndex];
	for (ESearchResultType Type : Category.Types)
	{
		if (!ActiveFilters.Contains(Type))
		{
			return false;
		}
	}
	return true;
}

void SGlobalSearchWidget::OnCategoryToggleAll(int32 CategoryIndex)
{
	if (!FilterCategories.IsValidIndex(CategoryIndex))
	{
		return;
	}

	const FGSPFilterCategory& Category = FilterCategories[CategoryIndex];
	bool bAllActive = AreCategoryFiltersActive(CategoryIndex);

	for (ESearchResultType Type : Category.Types)
	{
		if (bAllActive)
		{
			ActiveFilters.Remove(Type);
		}
		else
		{
			ActiveFilters.Add(Type);
		}
	}

	UGlobalSearchProSettings::GetMutable()->SaveTypeFilterPreset(ActiveFilters);
	UpdateSearchResults();
}

int32 SGlobalSearchWidget::GetActiveCategoryFilterCount(int32 CategoryIndex) const
{
	if (!FilterCategories.IsValidIndex(CategoryIndex))
	{
		return 0;
	}

	const FGSPFilterCategory& Category = FilterCategories[CategoryIndex];
	int32 Count = 0;
	for (ESearchResultType Type : Category.Types)
	{
		if (ActiveFilters.Contains(Type))
		{
			Count++;
		}
	}
	return Count;
}

//========================================================================
// Search History
//========================================================================

void SGlobalSearchWidget::AddToSearchHistory(const FString& Query)
{
	if (Query.IsEmpty() || Query.Len() < 2)
	{
		return;
	}

	// Remove if already exists (will be re-added at top)
	SearchHistory.Remove(Query);

	// Add to front (most recent first)
	SearchHistory.Insert(Query, 0);

	// Trim to max size
	while (SearchHistory.Num() > MaxHistorySize)
	{
		SearchHistory.Pop();
	}

	// Save to settings
	SaveSearchHistory();
}

TSharedRef<SWidget> SGlobalSearchWidget::GetSearchHistoryContent()
{
	if (SearchHistory.Num() == 0)
	{
		return SNew(SBox)
			.Padding(8.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("NoSearchHistory", "No search history yet"))
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 9))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
	}

	TSharedRef<SVerticalBox> HistoryBox = SNew(SVerticalBox);

	// Add history items
	for (const FString& Query : SearchHistory)
	{
		HistoryBox->AddSlot()
		.AutoHeight()
		[
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "FlatButton")
			.HAlign(HAlign_Fill)
			.OnClicked_Lambda([this, Query]()
			{
				OnHistoryItemClicked(Query);
				return FReply::Handled();
			})
			[
				SNew(SHorizontalBox)

				// History icon
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.Clock"))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]

				// Query text
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(FText::FromString(Query))
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				]
			]
		];
	}

	// Add clear history button
	HistoryBox->AddSlot()
	.AutoHeight()
	.Padding(0.0f, 4.0f, 0.0f, 0.0f)
	[
		SNew(SSeparator)
	];

	HistoryBox->AddSlot()
	.AutoHeight()
	[
		SNew(SButton)
		.HAlign(HAlign_Center)
		.Text(LOCTEXT("ClearHistory", "Clear History"))
		.OnClicked_Lambda([this]()
		{
			ClearSearchHistory();
			return FReply::Handled();
		})
	];

	return HistoryBox;
}

void SGlobalSearchWidget::OnHistoryItemClicked(const FString& Query)
{
	// Set the search box text
	if (SearchBox.IsValid())
	{
		SearchBox->SetText(FText::FromString(Query));
	}

	CurrentSearchQuery = Query;

	// Open dropdown window with the query
	if (!SGlobalSearchWindow::IsDropdownOpen())
	{
		if (SearchBox.IsValid())
		{
			const FGeometry SearchBoxGeometry = SearchBox->GetCachedGeometry();
			SGlobalSearchWindow::OpenAsDropdown(SearchBox, SearchBoxGeometry, Query);
		}
	}
	else
	{
		SGlobalSearchWindow::SetExternalSearchText(Query);
	}
}

void SGlobalSearchWidget::ClearSearchHistory()
{
	SearchHistory.Empty();
	SaveSearchHistory();
}

void SGlobalSearchWidget::LoadSearchHistory()
{
	// Load from settings
	if (UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::GetMutable())
	{
		SearchHistory = Settings->SearchHistory;
	}
}

void SGlobalSearchWidget::SaveSearchHistory()
{
	// Save to settings
	if (UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::GetMutable())
	{
		Settings->SearchHistory = SearchHistory;
		Settings->SaveSettings();
	}
}

//========================================================================
// Autocomplete
//========================================================================

TSharedRef<SWidget> SGlobalSearchWidget::GetAutocompleteSuggestionsContent()
{
	if (AutocompleteSuggestions.Num() == 0)
	{
		return SNullWidget::NullWidget;
	}

	TSharedRef<SVerticalBox> SuggestionsBox = SNew(SVerticalBox);

	for (const FString& Suggestion : AutocompleteSuggestions)
	{
		SuggestionsBox->AddSlot()
		.AutoHeight()
		[
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "FlatButton")
			.HAlign(HAlign_Fill)
			.OnClicked_Lambda([this, Suggestion]()
			{
				OnAutocompleteSuggestionSelected(Suggestion);
				return FReply::Handled();
			})
			[
				SNew(STextBlock)
				.Text(FText::FromString(Suggestion))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
			]
		];
	}

	return SuggestionsBox;
}

void SGlobalSearchWidget::OnAutocompleteSuggestionSelected(const FString& Suggestion)
{
	// Set the search box text
	if (SearchBox.IsValid())
	{
		SearchBox->SetText(FText::FromString(Suggestion));
	}

	CurrentSearchQuery = Suggestion;

	// Add to history
	AddToSearchHistory(Suggestion);

	// Open dropdown window with the suggestion
	if (!SGlobalSearchWindow::IsDropdownOpen())
	{
		if (SearchBox.IsValid())
		{
			const FGeometry SearchBoxGeometry = SearchBox->GetCachedGeometry();
			SGlobalSearchWindow::OpenAsDropdown(SearchBox, SearchBoxGeometry, Suggestion);
		}
	}
	else
	{
		SGlobalSearchWindow::SetExternalSearchText(Suggestion);
	}
}

void SGlobalSearchWidget::UpdateAutocompleteSuggestions()
{
	AutocompleteSuggestions.Empty();

	if (CurrentSearchQuery.Len() < 2 || !Indexer.IsValid())
	{
		return;
	}

	// Get suggestions from the inverted index
	AutocompleteSuggestions = Indexer->GetAutocompleteSuggestions(CurrentSearchQuery, MaxAutocompleteSuggestions);
}

#undef LOCTEXT_NAMESPACE
