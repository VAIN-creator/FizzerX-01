// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchWindow.h"
#include "GlobalSearchPro.h"
#include "GlobalSearchProStyle.h"
#include "GlobalSearchProSettings.h"
#include "GlobalSearchCore.h"
#include "BlueprintSearchIndexer.h"

#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Framework/Application/SlateApplication.h"
#include "Containers/Ticker.h"
#include "Async/Async.h"
#include "Styling/SlateTypes.h"
#include "Styling/CoreStyle.h"
#include "EditorStyleSet.h"
#include "Misc/EngineVersionComparison.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor.h"

// For Blueprint navigation and preview
#include "Kismet2/BlueprintEditorUtils.h"
#include "Engine/Blueprint.h"
#include "BlueprintEditor.h"
#include "EdGraph/EdGraph.h"
#include "SGraphPanel.h"
#include "GraphEditor.h"

// For UI components
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "ContentBrowserModule.h"
#include "IContentBrowserSingleton.h"

// For Level Actor Search
#include "LevelActorIndexer.h"

// For async blueprint loading (non-blocking preview)
#include "Engine/AssetManager.h"

// For custom window
#include "Widgets/SWindow.h"



#define LOCTEXT_NAMESPACE "GlobalSearchWindow"

// Static members - Standalone window
TSharedPtr<SWindow> SGlobalSearchWindow::WindowInstance = nullptr;
TWeakPtr<SGlobalSearchWindow> SGlobalSearchWindow::WidgetInstance;

// Static members - Dropdown mode
TSharedPtr<SWindow> SGlobalSearchWindow::DropdownWindowInstance = nullptr;
TWeakPtr<SGlobalSearchWindow> SGlobalSearchWindow::DropdownWidgetInstance;

// Colors - Clean dark theme
namespace GSPColors
{
	// Background colors
	const FLinearColor Background(0.11f, 0.11f, 0.12f, 1.0f);      // Main window background
	const FLinearColor Panel(0.14f, 0.14f, 0.15f, 1.0f);           // Panel backgrounds
	const FLinearColor PanelDark(0.09f, 0.09f, 0.10f, 1.0f);       // Darker panels (search box)
	const FLinearColor Border(0.2f, 0.2f, 0.22f, 1.0f);            // Subtle borders
	const FLinearColor RowHover(0.18f, 0.18f, 0.20f, 1.0f);        // Row hover state
	const FLinearColor RowSelected(0.22f, 0.35f, 0.55f, 0.4f);     // Selected row

	// Tab colors
	const FLinearColor TabBg(0.18f, 0.18f, 0.20f, 1.0f);           // Tab background (active)
	const FLinearColor TabActive(0.85f, 0.85f, 0.9f, 1.0f);        // Active tab text
	const FLinearColor TabInactive(0.5f, 0.5f, 0.55f, 1.0f);       // Inactive tab text

	// Text colors
	const FLinearColor TextBright(0.92f, 0.92f, 0.95f, 1.0f);      // Bright text (names)
	const FLinearColor TextNormal(0.75f, 0.75f, 0.78f, 1.0f);      // Normal text
	const FLinearColor TextMuted(0.45f, 0.45f, 0.50f, 1.0f);       // Muted text (paths)
	const FLinearColor TextDim(0.35f, 0.35f, 0.40f, 1.0f);         // Very dim text

	// Accent colors
	const FLinearColor Accent(0.35f, 0.65f, 1.0f, 1.0f);           // Blue accent
	const FLinearColor AccentMuted(0.25f, 0.45f, 0.75f, 0.6f);     // Muted blue
	const FLinearColor RefCount(0.5f, 0.75f, 1.0f, 1.0f);          // Reference count color
	const FLinearColor SearchIcon(0.4f, 0.4f, 0.45f, 1.0f);        // Search/magnifying glass

	// Type colors (matching Unreal's style)
	const FLinearColor TypeBlueprint(0.15f, 0.45f, 0.9f, 1.0f);
	const FLinearColor TypeFunction(0.3f, 0.7f, 1.0f, 1.0f);
	const FLinearColor TypeVariable(0.2f, 0.85f, 0.45f, 1.0f);
	const FLinearColor TypeEvent(0.95f, 0.35f, 0.35f, 1.0f);
}

void SGlobalSearchWindow::Open()
{
	if (WindowInstance.IsValid())
	{
		WindowInstance->BringToFront();
		if (auto Widget = WidgetInstance.Pin())
		{
			FSlateApplication::Get().SetKeyboardFocus(Widget->SearchBox, EFocusCause::SetDirectly);
			Widget->SearchBox->SelectAllText();
		}
		return;
	}

	FDisplayMetrics DisplayMetrics;
	FSlateApplication::Get().GetDisplayMetrics(DisplayMetrics);

	const FVector2D WindowSize(1200, 1000);
	const FVector2D WindowPosition(
		(DisplayMetrics.PrimaryDisplayWidth - WindowSize.X) / 2,
		(DisplayMetrics.PrimaryDisplayHeight - WindowSize.Y) / 3
	);

	// Create widget first
	TSharedRef<SGlobalSearchWindow> SearchWidget = SNew(SGlobalSearchWindow);
	WidgetInstance = SearchWidget;

	// Create window with no native title bar (we have a custom one)
	WindowInstance = SNew(SWindow)
		.Title(LOCTEXT("WindowTitle", "Global Search Pro"))
		.ClientSize(WindowSize)
		.ScreenPosition(WindowPosition)
		.FocusWhenFirstShown(true)
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		.IsTopmostWindow(false)
		.SizingRule(ESizingRule::UserSized)
		.AutoCenter(EAutoCenter::None)
		.CreateTitleBar(false)  // Custom title bar in widget
		[
			SearchWidget
		];

	// Set parent window reference for dragging
	SearchWidget->SetParentWindow(WindowInstance);

	WindowInstance->SetOnWindowClosed(FOnWindowClosed::CreateLambda([](const TSharedRef<SWindow>&)
	{
		WindowInstance.Reset();
	}));

	// Set widget to focus when window activates
	WindowInstance->SetWidgetToFocusOnActivate(SearchWidget->GetSearchBox());

	FSlateApplication::Get().AddWindow(WindowInstance.ToSharedRef(), true);
	FSlateApplication::Get().SetKeyboardFocus(SearchWidget->GetSearchBox(), EFocusCause::SetDirectly);
}

void SGlobalSearchWindow::Close()
{
	if (WindowInstance.IsValid())
	{
		// Check if pinned
		if (auto Widget = WidgetInstance.Pin())
		{
			if (Widget->bIsPinned)
			{
				return;  // Don't close if pinned
			}
		}
		WindowInstance->RequestDestroyWindow();
		WindowInstance.Reset();
	}
}

bool SGlobalSearchWindow::IsOpen()
{
	return WindowInstance.IsValid();
}

void SGlobalSearchWindow::Toggle()
{
	if (IsOpen())
	{
		// Force close even if pinned when toggling
		if (WindowInstance.IsValid())
		{
			WindowInstance->RequestDestroyWindow();
			WindowInstance.Reset();
		}
	}
	else
	{
		Open();
	}
}

// === DROPDOWN MODE ===

void SGlobalSearchWindow::OpenAsDropdown(TSharedPtr<SWidget> AnchorWidget, const FGeometry& AnchorGeometry, const FString& InitialSearchText)
{
	// Reuse the popup only while it belongs to this exact search field. A shared
	// popup anchored to another editor window must be recreated as that window's
	// native child or it will keep following/stacking above the previous editor.
	if (IsDropdownOpen())
	{
		const TSharedPtr<SGlobalSearchWindow> ExistingDropdown = DropdownWidgetInstance.Pin();
		const TSharedPtr<SWidget> ExistingAnchor = ExistingDropdown.IsValid()
			? ExistingDropdown->DropdownAnchorWidget.Pin()
			: nullptr;
		if (ExistingAnchor == AnchorWidget)
		{
			if (!InitialSearchText.IsEmpty())
			{
				SetExternalSearchText(InitialSearchText);
			}
			return;
		}
		CloseDropdown();
	}

	// Calculate position below the anchor widget
	const FVector2D AnchorPosition = AnchorGeometry.GetAbsolutePosition();
	const FVector2D AnchorSize = AnchorGeometry.GetAbsoluteSize();
	const FVector2D DropdownPosition(AnchorPosition.X, AnchorPosition.Y + AnchorSize.Y);

	// Dropdown size - similar to the menu content but with room for preview
	const FVector2D DropdownSize(1200, 1000);

	// Create the widget in dropdown mode
	TSharedRef<SGlobalSearchWindow> DropdownWidget = SNew(SGlobalSearchWindow)
		.bDropdownMode(true);
	DropdownWidget->DropdownAnchorWidget = AnchorWidget;
	DropdownWidget->DropdownAnchorTimerHandle = DropdownWidget->RegisterActiveTimer(
		0.0f,
		FWidgetActiveTimerDelegate::CreateSP(DropdownWidget, &SGlobalSearchWindow::TrackDropdownAnchor));
	DropdownWidgetInstance = DropdownWidget;

	// Set initial search text if provided
	if (!InitialSearchText.IsEmpty())
	{
		DropdownWidget->SetSearchText(InitialSearchText);
	}

	// Create popup window - non-movable (no title bar), but resizable
	DropdownWindowInstance = SNew(SWindow)
		.Type(EWindowType::Menu)  // Menu type for proper popup behavior
		.ClientSize(DropdownSize)
		.ScreenPosition(DropdownPosition)
		// The embedded search box owns keyboard focus while this popup is open.
		// Activating the popup would select/interrupt the text being typed.
		.FocusWhenFirstShown(false)
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		.IsTopmostWindow(true)
		.SizingRule(ESizingRule::UserSized)  // Allow resizing
		.AutoCenter(EAutoCenter::None)
		.HasCloseButton(false)
		.CreateTitleBar(false)  // No title bar - can't be moved
		.ActivationPolicy(EWindowActivationPolicy::Never)
		[
			DropdownWidget
		];

	// Close when window is closed (cleanup static pointers)
	DropdownWindowInstance->SetOnWindowClosed(FOnWindowClosed::CreateLambda([](const TSharedRef<SWindow>&)
	{
		DropdownWindowInstance.Reset();
		DropdownWidgetInstance.Reset();
	}));

	const bool bRestoreAnchorFocus = AnchorWidget.IsValid() &&
		(AnchorWidget->HasKeyboardFocus() || AnchorWidget->HasFocusedDescendants());

	// Keep the popup owned by the editor window containing its search field. The
	// active timer above also follows Slate-level moves where the native parent
	// relationship alone is not enough (for example docked asset editors).
	TSharedPtr<SWindow> AnchorWindow;
	if (AnchorWidget.IsValid())
	{
		AnchorWindow = FSlateApplication::Get().FindWidgetWindow(AnchorWidget.ToSharedRef());
	}
	if (AnchorWindow.IsValid())
	{
		FSlateApplication::Get().AddWindowAsNativeChild(
			DropdownWindowInstance.ToSharedRef(), AnchorWindow.ToSharedRef(), true);
	}
	else
	{
		FSlateApplication::Get().AddWindow(DropdownWindowInstance.ToSharedRef(), true);
	}

	// Creating a native child can clear the current Slate focus path even when the
	// window is non-activating. Restore the embedded search immediately, then once
	// more on the next core tick after the native show notifications have settled.
	// The search box disables select-all-on-focus, so restoring focus leaves it
	// ready for continued typing and does not need the old synthetic End key event.
	if (bRestoreAnchorFocus)
	{
		FSlateApplication::Get().SetKeyboardFocus(AnchorWidget, EFocusCause::SetDirectly);

		const TWeakPtr<SWidget> WeakAnchorWidget = AnchorWidget;
		FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakAnchorWidget](float) -> bool
			{
				if (const TSharedPtr<SWidget> PinnedAnchorWidget = WeakAnchorWidget.Pin())
				{
					FSlateApplication::Get().SetKeyboardFocus(PinnedAnchorWidget, EFocusCause::SetDirectly);
				}
				return false;
			}),
			0.0f);
	}
}

void SGlobalSearchWindow::CloseDropdown()
{
	if (DropdownWindowInstance.IsValid())
	{
		DropdownWindowInstance->RequestDestroyWindow();
		DropdownWindowInstance.Reset();
		DropdownWidgetInstance.Reset();
	}
}

bool SGlobalSearchWindow::IsDropdownOpen()
{
	return DropdownWindowInstance.IsValid();
}

void SGlobalSearchWindow::SetExternalSearchText(const FString& SearchText)
{
	if (auto Widget = DropdownWidgetInstance.Pin())
	{
		Widget->SetSearchText(SearchText);
	}
}

TSharedPtr<SGlobalSearchWindow> SGlobalSearchWindow::GetDropdownInstance()
{
	return DropdownWidgetInstance.Pin();
}

FString SGlobalSearchWindow::GetDropdownSearchText()
{
	if (auto Widget = DropdownWidgetInstance.Pin())
	{
		return Widget->CurrentSearchQuery;
	}
	return FString();
}

void SGlobalSearchWindow::SetSearchText(const FString& Text)
{
	CurrentSearchQuery = Text;
	PendingSearchQuery = Text;
	bSearchPending = false;
	ExecuteSearch();
}

SGlobalSearchWindow::~SGlobalSearchWindow()
{
	++SearchRequestGeneration;
	if (DropdownAnchorTimerHandle.IsValid())
	{
		UnRegisterActiveTimer(DropdownAnchorTimerHandle.ToSharedRef());
		DropdownAnchorTimerHandle.Reset();
	}

	// Cancel active timers first
	CancelSearchDebounceTimer();
	StopIndexingProgressTimer();
	if (AsyncPreviewLoadHandle.IsValid())
	{
		AsyncPreviewLoadHandle->CancelHandle();
		AsyncPreviewLoadHandle->ReleaseHandle();
		AsyncPreviewLoadHandle.Reset();
	}

	// Clear graph preview state
	PreviewGraph.Reset();
	PreviewNode.Reset();
	PreviewBlueprint.Reset();

	// Clear references panel state
	ReferencePtrs.Empty();
	CurrentPreviewReference.Reset();
	ReferencesListView.Reset();
	ReferencePreviewBox.Reset();
	ReferencesPanelBox.Reset();

	// Clear UI widgets
	SearchBox.Reset();
	ResultsListView.Reset();
	GraphPreviewBox.Reset();
	PreviewTitleText.Reset();
	MainSplitter.Reset();
	CurrentBlueprintText.Reset();
	CurrentGraphText.Reset();
	ToolsMenuAnchor.Reset();
	ScopeMenuAnchor.Reset();
	TypeFilterMenuAnchor.Reset();
	ResultsPanelBox.Reset();

	// Clear search results
	SearchResults.Empty();
	FilteredResults.Empty();

	// Shutdown actor indexer
	if (ActorIndexer.IsValid())
	{
		ActorIndexer->Shutdown();
		ActorIndexer.Reset();
	}
}

void SGlobalSearchWindow::Construct(const FArguments& InArgs)
{
	// Store dropdown mode flag
	bIsDropdownMode = InArgs._bDropdownMode;

	Indexer = FGlobalSearchProModule::GetIndexer();

	// Initialize actor indexer for level actor search
	ActorIndexer = MakeShared<FLevelActorIndexer>();
	ActorIndexer->Initialize();

	// Restore the user's per-project preset. New filter types default to enabled.
	UGlobalSearchProSettings::Get()->LoadTypeFilterPreset(ActiveTypeFilters);

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("Brushes.Panel"))
		.Padding(0)
		[
			SNew(SVerticalBox)

			// === CUSTOM TITLE BAR (for dragging) - Hidden in dropdown mode ===
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBox)
				.Visibility(bIsDropdownMode ? EVisibility::Collapsed : EVisibility::Visible)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("Brushes.Header"))
					.Padding(FMargin(10, 6))
					[
						SNew(SHorizontalBox)

						// Title
						+ SHorizontalBox::Slot()
						.FillWidth(1.0f)
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Text(LOCTEXT("WindowTitle", "Global Search Pro"))
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
							.ColorAndOpacity(FSlateColor(GSPColors::TextBright))
						]

						// Rate button (star)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(4, 0, 0, 0)
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
							.OnClicked(this, &SGlobalSearchWindow::OnRateClicked)
							.ToolTipText(LOCTEXT("RateTooltip", "Rate this plugin on Fab!"))
							.ContentPadding(FMargin(4))
							[
								SNew(SImage)
								.Image(FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.Star"))
								.ColorAndOpacity(FSlateColor(FLinearColor(1.0f, 0.8f, 0.0f, 1.0f)))  // Yellow star
								.DesiredSizeOverride(FVector2D(20, 20))
							]
						]

						// Pin button
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(4, 0, 0, 0)
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
							.OnClicked(this, &SGlobalSearchWindow::OnPinClicked)
							.ToolTipText(this, &SGlobalSearchWindow::GetPinTooltip)
							.ContentPadding(FMargin(4))
							[
								SNew(SImage)
								.Image(this, &SGlobalSearchWindow::GetPinIcon)
								.ColorAndOpacity_Lambda([this]()
								{
									return bIsPinned ? FSlateColor(GSPColors::Accent) : FSlateColor(GSPColors::TextMuted);
								})
								.DesiredSizeOverride(FVector2D(18, 18))
							]
						]

						// Close button
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(4, 0, 0, 0)
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
							.OnClicked(this, &SGlobalSearchWindow::OnCloseButtonClicked)
							.ToolTipText(LOCTEXT("CloseTooltip", "Close (ESC)"))
							.ContentPadding(FMargin(4))
							[
								SNew(SImage)
								.Image(FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.Close"))
								.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
								.DesiredSizeOverride(FVector2D(18, 18))
							]
						]
					]
				]
			]

			// === TOP BAR: Tabs + Scope + Tools ===
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(10, 6, 10, 0)
			[
				SNew(SHorizontalBox)

				// Category tabs (includes scope selector on right)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				[
					BuildCategoryTabs()
				]

				// Tools menu button
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(8, 0, 0, 0)
				.VAlign(VAlign_Center)
				[
					BuildToolsButton()
				]

				// Rate button (star) - Only visible in dropdown mode (standalone has it in title bar)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(4, 0, 0, 0)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.Visibility(bIsDropdownMode ? EVisibility::Visible : EVisibility::Collapsed)
					[
						SNew(SButton)
						.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
						.OnClicked(this, &SGlobalSearchWindow::OnRateClicked)
						.ToolTipText(LOCTEXT("RateTooltipDropdown", "Rate this plugin on Fab!"))
						.ContentPadding(FMargin(4))
						[
							SNew(SImage)
							.Image(FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.Star"))
							.ColorAndOpacity(FSlateColor(FLinearColor(1.0f, 0.8f, 0.0f, 1.0f)))  // Yellow star
							.DesiredSizeOverride(FVector2D(20, 20))
						]
					]
				]
			]

			// === SEARCH BOX - Hidden in dropdown mode ===
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBox)
				.Visibility(bIsDropdownMode ? EVisibility::Collapsed : EVisibility::Visible)
				.Padding(FMargin(10, 8, 10, 0))
				[
					SNew(SHorizontalBox)

					// Search input (SSearchBox already has its own search icon)
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					[
						SAssignNew(SearchBox, SSearchBox)
						.HintText(LOCTEXT("SearchHint", "Search blueprints, functions, variables..."))
						.ToolTipText(LOCTEXT("SearchSyntaxTooltip", "All terms are required. Use || between alternatives, for example: Status.Active || Status.Blocked"))
						.OnTextChanged(this, &SGlobalSearchWindow::OnSearchTextChanged)
						.OnTextCommitted(this, &SGlobalSearchWindow::OnSearchTextCommitted)
						.SelectAllTextWhenFocused(true)
					]

					// ESC hint
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(8, 0, 0, 0)
					[
						SNew(SBorder)
						.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
						.Padding(FMargin(6, 3))
						[
							SNew(STextBlock)
							.Text(LOCTEXT("EscHint", "ESC"))
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
							.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
						]
					]
				]
			]

			// === STATUS BAR ===
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(12, 6, 12, 4)
			[
				SNew(STextBlock)
				.Text(this, &SGlobalSearchWindow::GetStatusText)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.ColorAndOpacity(FSlateColor(GSPColors::TextDim))
			]

			// === MAIN CONTENT: Split View ===
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			.Padding(10, 0, 10, 10)
			[
				SNew(SHorizontalBox)

				// LEFT: Resizable results list with splitter
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				[
					SNew(SSplitter)
					.Orientation(Orient_Horizontal)
					.PhysicalSplitterHandleSize(4.0f)

					// Results list panel
					+ SSplitter::Slot()
					.Value(0.42f)
					.MinSize(150.0f)
					[
						SAssignNew(ResultsPanelBox, SBox)
						.Visibility(this, &SGlobalSearchWindow::GetResultsListVisibility)
						[
							SNew(SBorder)
							.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
							.Padding(2)
							[
								SAssignNew(ResultsListView, SListView<TSharedPtr<FBlueprintSearchResult>>)
								.ListItemsSource(&FilteredResults)
								.OnGenerateRow(this, &SGlobalSearchWindow::OnGenerateRow)
								.OnMouseButtonDoubleClick(this, &SGlobalSearchWindow::OnItemDoubleClicked)
								.OnSelectionChanged(this, &SGlobalSearchWindow::OnSelectionChanged)
								.SelectionMode(ESelectionMode::Single)
							]
						]
					]

					// Graph preview panel
					+ SSplitter::Slot()
					.Value(0.58f)
					.MinSize(200.0f)
					[
						SNew(SHorizontalBox)

						// Collapse button (subtle)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(4, 0)
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
							.OnClicked(this, &SGlobalSearchWindow::OnCollapseToggle)
							.ToolTipText(LOCTEXT("CollapseTooltip", "Toggle results panel"))
							.ContentPadding(FMargin(3, 12))
							[
								SNew(SImage)
								.Image(this, &SGlobalSearchWindow::GetCollapseIcon)
								.ColorAndOpacity(FSlateColor(GSPColors::TextDim))
								.DesiredSizeOverride(FVector2D(14, 14))
							]
						]

						// Graph preview with header
						+ SHorizontalBox::Slot()
						.FillWidth(1.0f)
						[
							BuildGraphPreview()
						]
					]
				]
			]
		]
	];

	// Start indexing progress timer (will auto-stop when indexing completes)
	StartIndexingProgressTimer();
}

// === CATEGORY TABS ===

TSharedRef<SWidget> SGlobalSearchWindow::BuildCategoryTabs()
{
	// Lightweight text tabs preserve the compact look of the original window.
	auto MakeTab = [this](ESearchCategory Cat, const FText& Label) -> TSharedRef<SWidget>
	{
		return SNew(SButton)
			.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
			.OnClicked(this, &SGlobalSearchWindow::OnCategoryClicked, Cat)
			.ContentPadding(FMargin(12, 6))
			[
				SNew(STextBlock)
				.Text(Label)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(this, &SGlobalSearchWindow::GetCategoryColor, Cat)
			];
	};

	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth() [ MakeTab(ESearchCategory::All, LOCTEXT("TabAll", "All")) ]
		+ SHorizontalBox::Slot().AutoWidth() [ MakeTab(ESearchCategory::Assets, LOCTEXT("TabAssets", "Assets")) ]
		+ SHorizontalBox::Slot().AutoWidth() [ MakeTab(ESearchCategory::Symbols, LOCTEXT("TabSymbols", "Symbols")) ]
		+ SHorizontalBox::Slot().AutoWidth() [ MakeTab(ESearchCategory::Comments, LOCTEXT("TabComments", "Comments")) ]
		+ SHorizontalBox::Slot().AutoWidth() [ MakeTab(ESearchCategory::Actors, LOCTEXT("TabActors", "Actors")) ]

		// Spacer
		+ SHorizontalBox::Slot().FillWidth(1.0f) [ SNew(SSpacer) ]

		// Type filters button
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0, 0, 8, 0)
		[
			BuildTypeFilterButton()
		]

		// Scope dropdown (custom popup style)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			BuildScopeSelector()
		];
}

FReply SGlobalSearchWindow::OnCategoryClicked(ESearchCategory Category)
{
	CurrentCategory = Category;
	ExecuteSearch();  // Re-filter results
	return FReply::Handled();
}

FSlateColor SGlobalSearchWindow::GetCategoryColor(ESearchCategory Category) const
{
	if (CurrentCategory == Category)
	{
		return FSlateColor(FLinearColor::White);
	}
	return FSlateColor(FLinearColor(0.6f, 0.6f, 0.65f, 1.0f));
}

EVisibility SGlobalSearchWindow::GetCategoryUnderlineVisibility(ESearchCategory Category) const
{
	return CurrentCategory == Category ? EVisibility::Visible : EVisibility::Hidden;
}

bool SGlobalSearchWindow::DoesResultMatchCategory(const FBlueprintSearchResult& Result, ESearchCategory Category) const
{
	if (Category == ESearchCategory::All) return true;

	switch (Category)
	{
	case ESearchCategory::Assets:
		// All asset types (excludes Symbols, Comments, and Actors which have their own categories)
		return Result.Type == ESearchResultType::Blueprint ||
			   Result.Type == ESearchResultType::WidgetBlueprint ||
			   Result.Type == ESearchResultType::AnimBlueprint ||
			   Result.Type == ESearchResultType::Interface ||
			   Result.Type == ESearchResultType::ControlRigBlueprint ||
			   Result.Type == ESearchResultType::GameplayAbility ||
			   Result.Type == ESearchResultType::GameplayEffect ||
			   Result.Type == ESearchResultType::GameplayCue ||
			   // Data Assets
			   Result.Type == ESearchResultType::DataAsset ||
			   Result.Type == ESearchResultType::DataTable ||
			   Result.Type == ESearchResultType::Struct ||
			   Result.Type == ESearchResultType::Enum ||
			   Result.Type == ESearchResultType::CurveFloat ||
			   Result.Type == ESearchResultType::CurveLinearColor ||
			   Result.Type == ESearchResultType::CurveVector ||
			   Result.Type == ESearchResultType::StateTree ||
			   Result.Type == ESearchResultType::SmartObjectDefinition ||
			   // Materials & Textures
			   Result.Type == ESearchResultType::Material ||
			   Result.Type == ESearchResultType::MaterialInstance ||
			   Result.Type == ESearchResultType::MaterialFunction ||
			   Result.Type == ESearchResultType::Texture ||
			   Result.Type == ESearchResultType::TextureCube ||
			   Result.Type == ESearchResultType::TextureRenderTarget ||
			   Result.Type == ESearchResultType::MediaTexture ||
			   Result.Type == ESearchResultType::SubsurfaceProfile ||
			   Result.Type == ESearchResultType::RuntimeVirtualTexture ||
			   // Meshes
			   Result.Type == ESearchResultType::StaticMesh ||
			   Result.Type == ESearchResultType::SkeletalMesh ||
			   Result.Type == ESearchResultType::Skeleton ||
			   Result.Type == ESearchResultType::GeometryCollection ||
			   Result.Type == ESearchResultType::GeometryCache ||
			   // Animation
			   Result.Type == ESearchResultType::AnimSequence ||
			   Result.Type == ESearchResultType::AnimMontage ||
			   Result.Type == ESearchResultType::BlendSpace ||
			   Result.Type == ESearchResultType::BlendSpace1D ||
			   Result.Type == ESearchResultType::AnimComposite ||
			   Result.Type == ESearchResultType::AimOffset ||
			   Result.Type == ESearchResultType::PoseAsset ||
			   Result.Type == ESearchResultType::IKRetargeter ||
			   Result.Type == ESearchResultType::IKRig ||
			   Result.Type == ESearchResultType::MirrorDataTable ||
			   Result.Type == ESearchResultType::AnimNotify ||
			   Result.Type == ESearchResultType::ControlRigSequence ||
			   Result.Type == ESearchResultType::ControlRigPose ||
			   Result.Type == ESearchResultType::MotionWarpingAsset ||
			   // Audio
			   Result.Type == ESearchResultType::Sound ||
			   Result.Type == ESearchResultType::SoundWave ||
			   Result.Type == ESearchResultType::SoundCue ||
			   Result.Type == ESearchResultType::SoundClass ||
			   Result.Type == ESearchResultType::SoundMix ||
			   Result.Type == ESearchResultType::ReverbEffect ||
			   Result.Type == ESearchResultType::SoundAttenuation ||
			   Result.Type == ESearchResultType::SoundConcurrency ||
			   Result.Type == ESearchResultType::MetaSoundSource ||
			   // VFX
			   Result.Type == ESearchResultType::NiagaraSystem ||
			   Result.Type == ESearchResultType::NiagaraEmitter ||
			   Result.Type == ESearchResultType::NiagaraScript ||
			   Result.Type == ESearchResultType::ParticleSystem ||
			   // Maps & Level
			   Result.Type == ESearchResultType::Map ||
			   // Other
			   Result.Type == ESearchResultType::PhysicsAsset ||
			   Result.Type == ESearchResultType::PhysicalMaterial ||
			   Result.Type == ESearchResultType::FoliageType ||
			   Result.Type == ESearchResultType::LandscapeGrassType ||
			   Result.Type == ESearchResultType::LandscapeLayerInfoObject ||
			   Result.Type == ESearchResultType::PCGGraph ||
			   Result.Type == ESearchResultType::MassEntityConfig ||
			   Result.Type == ESearchResultType::VolumetricCloud ||
			   Result.Type == ESearchResultType::MediaPlayer ||
			   Result.Type == ESearchResultType::FileMediaSource ||
			   Result.Type == ESearchResultType::ImgMediaSource;

	case ESearchCategory::Symbols:
		return Result.Type == ESearchResultType::Function ||
			   Result.Type == ESearchResultType::Variable ||
			   Result.Type == ESearchResultType::LocalVariable ||
			   Result.Type == ESearchResultType::Event ||
			   Result.Type == ESearchResultType::CustomEvent ||
			   Result.Type == ESearchResultType::Macro ||
			   Result.Type == ESearchResultType::Delegate ||
			   Result.Type == ESearchResultType::Node;

	case ESearchCategory::Comments:
		return Result.Type == ESearchResultType::Comment;

	case ESearchCategory::Actors:
		return Result.Type == ESearchResultType::Actor ||
			   Result.Type == ESearchResultType::LevelActor ||
			   Result.Type == ESearchResultType::LevelLight ||
			   Result.Type == ESearchResultType::LevelVolume ||
			   Result.Type == ESearchResultType::LevelCamera ||
			   Result.Type == ESearchResultType::LevelTrigger ||
			   Result.Type == ESearchResultType::LevelSpawnPoint ||
			   Result.Type == ESearchResultType::LevelNavigation ||
			   Result.Type == ESearchResultType::LevelAudio ||
			   Result.Type == ESearchResultType::LevelDecal ||
			   Result.Type == ESearchResultType::LevelReflection;

	default:
		return true;
	}
}

// === SCOPE FILTERING ===

TSharedRef<SWidget> SGlobalSearchWindow::BuildScopeSelector()
{
	return SAssignNew(ScopeMenuAnchor, SMenuAnchor)
		.Placement(MenuPlacement_BelowAnchor)
		.OnGetMenuContent(this, &SGlobalSearchWindow::GetScopeMenuContent)
		[
			SNew(SButton)
			.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
			.OnClicked_Lambda([this]() -> FReply
			{
				ScopeMenuAnchor->SetIsOpen(true);
				return FReply::Handled();
			})
			.ContentPadding(FMargin(8, 4))
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(this, &SGlobalSearchWindow::GetScopeDisplayText)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.ColorAndOpacity(FSlateColor(GSPColors::TextNormal))
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4, 0, 0, 0)
				[
					SNew(SImage)
					.Image(FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.ChevronDown"))
					.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
					.DesiredSizeOverride(FVector2D(14, 14))
				]
			]
		];
}

TSharedRef<SWidget> SGlobalSearchWindow::GetScopeMenuContent()
{
	auto MakeScopeItem = [this](ESearchScope Scope, const FText& Label) -> TSharedRef<SWidget>
	{
		return SNew(SButton)
			.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
			.OnClicked_Lambda([this, Scope]() -> FReply
			{
				OnScopeSelected(Scope);
				return FReply::Handled();
			})
			.ContentPadding(FMargin(8, 4))
			[
				SNew(SHorizontalBox)

				// Radio bullet for current selection
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 6, 0)
				[
					SNew(STextBlock)
					.Text_Lambda([this, Scope]() {
						return CurrentScope == Scope ? FText::FromString(TEXT("\u2022")) : FText::GetEmpty();
					})
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 12))
					.ColorAndOpacity(FSlateColor(GSPColors::Accent))
				]

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(Label)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.ColorAndOpacity_Lambda([this, Scope]() {
						return CurrentScope == Scope ? FSlateColor(GSPColors::TextBright) : FSlateColor(GSPColors::TextNormal);
					})
				]
			];
	};

	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(FMargin(4, 6))
		[
			SNew(SVerticalBox)

			// Header
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(8, 2, 8, 6)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("ScopeHeader", "SEARCH SCOPE"))
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
			]

			// Scope options
			+ SVerticalBox::Slot().AutoHeight() [ MakeScopeItem(ESearchScope::AllPlaces, LOCTEXT("ScopeAll", "All Places")) ]
			+ SVerticalBox::Slot().AutoHeight() [ MakeScopeItem(ESearchScope::Project, LOCTEXT("ScopeProject", "Project")) ]
			+ SVerticalBox::Slot().AutoHeight() [ MakeScopeItem(ESearchScope::Game, LOCTEXT("ScopeGame", "Game")) ]
			+ SVerticalBox::Slot().AutoHeight() [ MakeScopeItem(ESearchScope::CppModules, LOCTEXT("ScopeCpp", "C++")) ]
			+ SVerticalBox::Slot().AutoHeight() [ MakeScopeItem(ESearchScope::Engine, LOCTEXT("ScopeEngine", "Engine")) ]
			+ SVerticalBox::Slot().AutoHeight() [ MakeScopeItem(ESearchScope::Plugins, LOCTEXT("ScopePlugins", "Plugins")) ]
		];
}

void SGlobalSearchWindow::OnScopeSelected(ESearchScope Scope)
{
	CurrentScope = Scope;
	ScopeMenuAnchor->SetIsOpen(false);
	ExecuteSearch();
}

FText SGlobalSearchWindow::GetScopeDisplayText() const
{
	switch (CurrentScope)
	{
	case ESearchScope::AllPlaces: return LOCTEXT("ScopeDisplayAll", "All Places");
	case ESearchScope::Project: return LOCTEXT("ScopeDisplayProject", "Project");
	case ESearchScope::Game: return LOCTEXT("ScopeDisplayGame", "Game");
	case ESearchScope::CppModules: return LOCTEXT("ScopeDisplayCpp", "C++");
	case ESearchScope::Engine: return LOCTEXT("ScopeDisplayEngine", "Engine");
	case ESearchScope::Plugins: return LOCTEXT("ScopeDisplayPlugins", "Plugins");
	default: return LOCTEXT("ScopeDisplayDefault", "All");
	}
}

bool SGlobalSearchWindow::DoesResultMatchScope(const FBlueprintSearchResult& Result, ESearchScope Scope) const
{
	if (Scope == ESearchScope::AllPlaces) return true;

	const FString& Path = Result.BlueprintPath;

	switch (Scope)
	{
	case ESearchScope::Project:
		return Path.StartsWith(TEXT("/Game/")) || Path.StartsWith(TEXT("/Script/"));

	case ESearchScope::Game:
		return Path.StartsWith(TEXT("/Game/"));

	case ESearchScope::CppModules:
		return Path.StartsWith(TEXT("/Script/"));

	case ESearchScope::Engine:
		return Path.StartsWith(TEXT("/Engine/"));

	case ESearchScope::Plugins:
		return !Path.StartsWith(TEXT("/Game/")) && !Path.StartsWith(TEXT("/Engine/")) && !Path.StartsWith(TEXT("/Script/"));

	default:
		return true;
	}
}

// === GRAPH PREVIEW ===

TSharedRef<SWidget> SGlobalSearchWindow::BuildGraphPreview()
{
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(0)
		[
			SNew(SVerticalBox)

			// === HEADER BAR ===
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
				.Padding(FMargin(10, 6))
				[
					SNew(SHorizontalBox)

					// Blueprint/Asset name (main title)
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					[
						SAssignNew(CurrentBlueprintText, STextBlock)
						.Text(LOCTEXT("SelectItem", "Select an item"))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
						.ColorAndOpacity(FSlateColor(GSPColors::TextNormal))
					]

					// Navigate to Content Browser button
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(SButton)
						.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
						.OnClicked(this, &SGlobalSearchWindow::OnNavigateClicked)
						.IsEnabled(this, &SGlobalSearchWindow::CanNavigate)
						.ToolTipText(LOCTEXT("NavigateTooltip", "Browse to Asset"))
						.ContentPadding(FMargin(4))
						[
							SNew(SImage)
							.Image(FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.Browse"))
							.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
							.DesiredSizeOverride(FVector2D(18, 18))
						]
					]
				]
			]

			// === CONTEXT INFO (Graph name, etc) ===
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(10, 6, 10, 4)
			[
				SNew(SHorizontalBox)

				// Graph icon
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 4, 0)
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("GraphEditor.EventGraph_16x"))
					.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
					.DesiredSizeOverride(FVector2D(12, 12))
				]

				// Graph/Context name
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SAssignNew(CurrentGraphText, STextBlock)
					.Text(LOCTEXT("NoContext", ""))
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
				]
			]

			// === GRAPH PREVIEW + REFERENCES (resizable splitter) ===
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			.Padding(4)
			[
				SNew(SSplitter)
				.Orientation(Orient_Vertical)
				.PhysicalSplitterHandleSize(4.0f)

				// Graph preview panel (collapsible)
				+ SSplitter::Slot()
				.Value(0.5f)
				.MinSize(50.0f)
				[
					SNew(SBox)
					.Visibility_Lambda([this]() { return bGraphPreviewVisible ? EVisibility::Visible : EVisibility::Collapsed; })
					[
						SAssignNew(GraphPreviewBox, SBox)
						[
							SNew(SBorder)
							.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
							.HAlign(HAlign_Center)
							.VAlign(VAlign_Center)
							[
								SNew(SVerticalBox)

								+ SVerticalBox::Slot()
								.AutoHeight()
								.HAlign(HAlign_Center)
								.Padding(0, 0, 0, 8)
								[
									SNew(SImage)
									.Image(FAppStyle::GetBrush("Icons.Help"))
									.ColorAndOpacity(FSlateColor(GSPColors::TextDim))
									.DesiredSizeOverride(FVector2D(24, 24))
								]

								+ SVerticalBox::Slot()
								.AutoHeight()
								.HAlign(HAlign_Center)
								[
									SAssignNew(PreviewTitleText, STextBlock)
									.Text(LOCTEXT("NoPreview", "Select an item to preview"))
									.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
									.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
								]
							]
						]
					]
				]

				// References panel (always visible)
				+ SSplitter::Slot()
				.Value(0.5f)
				.MinSize(80.0f)
				[
					BuildReferencesPanel()
				]
			]
		];
}

void SGlobalSearchWindow::UpdateGraphPreview(TSharedPtr<FBlueprintSearchResult> Result)
{
	if (!Result.IsValid())
	{
		ClearGraphPreview();
		return;
	}

	// Update header info
	UpdateHeaderInfo(Result);

	// Update title
	FString Title = Result->DisplayName;
	if (!Result->ContextInfo.IsEmpty())
	{
		Title += TEXT(" - ") + Result->ContextInfo;
	}
	PreviewTitleText->SetText(FText::FromString(Title));

	// Some assets only need a metadata preview. Maps are never loaded merely by
	// selection unless the user explicitly opts in; opening one remains available.
	if (Result->Type == ESearchResultType::DataTable ||
	    Result->Type == ESearchResultType::Struct ||
	    Result->Type == ESearchResultType::Enum ||
	    (Result->Type == ESearchResultType::Map && !AreMapPreviewsEnabled()))
	{
		ShowAssetInfoPreview(Result);
		return;
	}

	// === STEP 1: Resolve Blueprint pointer if needed ===
	if (!Result->Blueprint.IsValid() && !Result->BlueprintPath.IsEmpty())
	{
		// Try in-memory lookup first (fast, no disk I/O)
		UBlueprint* LoadedBP = FindObject<UBlueprint>(nullptr, *Result->BlueprintPath);
		if (LoadedBP)
		{
			Result->Blueprint = LoadedBP;
		}
		else
		{
			// Not a Blueprint in memory. Check if the asset exists at all (non-Blueprint type like Material)
			UObject* LoadedObj = FindObject<UObject>(nullptr, *Result->BlueprintPath);
			if (!LoadedObj)
			{
				// Asset not in memory - load it ASYNCHRONOUSLY to avoid freezing the editor
				if (AsyncPreviewLoadHandle.IsValid())
				{
					AsyncPreviewLoadHandle->CancelHandle();
					AsyncPreviewLoadHandle->ReleaseHandle();
					AsyncPreviewLoadHandle.Reset();
				}

				// Show loading placeholder
				GraphPreviewBox->SetContent(
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("LoadingPreview", "Loading preview..."))
						.Font(FCoreStyle::GetDefaultFontStyle("Italic", 10))
						.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
					]
				);

				// Start async load. In the callback, resolve the Blueprint BEFORE calling
				// UpdateGraphPreview again so that graph resolution can proceed.
				FSoftObjectPath SoftPath(Result->BlueprintPath);
				TWeakPtr<SGlobalSearchWindow> WeakSelf = StaticCastSharedRef<SGlobalSearchWindow>(AsShared());
				TSharedPtr<FBlueprintSearchResult> CapturedResult = Result;

				AsyncPreviewLoadHandle = UAssetManager::Get().GetStreamableManager().RequestAsyncLoad(
					SoftPath,
					FStreamableDelegate::CreateLambda([WeakSelf, CapturedResult, SoftPath]()
					{
						if (TSharedPtr<SGlobalSearchWindow> StrongThis = WeakSelf.Pin())
						{
							// Pre-resolve: set the Blueprint pointer BEFORE re-entering UpdateGraphPreview
							// so that graph resolution (Step 2) can run
							UObject* LoadedObj = SoftPath.ResolveObject();
							if (UBlueprint* BP = Cast<UBlueprint>(LoadedObj))
							{
								CapturedResult->Blueprint = BP;
							}
							StrongThis->UpdateGraphPreview(CapturedResult);
						}
					})
				);
				return;
			}
			// else: Asset is loaded but not a UBlueprint (Material, Texture, etc.)
			// Fall through to asset info display
		}
	}

	// === STEP 2: Resolve Graph pointer if we have Blueprint but no Graph ===
	if (Result->Blueprint.IsValid() && !Result->Graph.IsValid())
	{
		UBlueprint* BP = Result->Blueprint.Get();
		Result->Graph = FGlobalSearchCore::Get().ResolveGraph(
			BP,
			nullptr,
			Result->GraphName,
			Result->NodeGuid);
	}

	// Try to get graph for preview
	UEdGraph* Graph = Result->Graph.IsValid() ? Result->Graph.Get() : nullptr;

	if (Graph)
	{
		PreviewGraph = Graph;

		// Try to find node by GUID
		UEdGraphNode* Node = nullptr;
		if (Result->NodeGuid.IsValid())
		{
			for (UEdGraphNode* GraphNode : Graph->Nodes)
			{
				if (GraphNode && GraphNode->NodeGuid == Result->NodeGuid)
				{
					Node = GraphNode;
					break;
				}
			}
		}
		PreviewNode = Node;

		// MEMORY: Clear previous content before creating new SGraphEditor
		// This ensures the old graph editor is properly released
		GraphPreviewBox->SetContent(SNullWidget::NullWidget);

		// Create a read-only graph editor for preview
		TSharedRef<SGraphEditor> GraphEditor = SNew(SGraphEditor)
			.AdditionalCommands(nullptr)
			.IsEditable(false)
			.GraphToEdit(Graph)
			.AutoExpandActionMenu(false);

		// Focus on the node if available
		if (Node)
		{
			GraphEditor->JumpToNode(Node, false);
		}

		GraphPreviewBox->SetContent(GraphEditor);
	}
	else
	{
		// Show asset info instead of graph
		FString AssetPath = Result->BlueprintPath;
		FString AssetInfo = FString::Printf(TEXT("Asset: %s\nType: %s"),
			*FPaths::GetBaseFilename(AssetPath),
			*GetTypeDisplayText(Result->Type).ToString());

		if (Result->References.Num() > 0)
		{
			AssetInfo += FString::Printf(TEXT("\nReferences: %d"), Result->References.Num());
		}

		GraphPreviewBox->SetContent(
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
			.BorderBackgroundColor(FLinearColor(0.02f, 0.02f, 0.025f, 1.0f))
			.Padding(16)
			[
				SNew(STextBlock)
				.Text(FText::FromString(AssetInfo))
				.ColorAndOpacity(FSlateColor(GSPColors::TextNormal))
				.AutoWrapText(true)
			]
		);
	}
}

void SGlobalSearchWindow::ClearGraphPreview()
{
	// Cancel any pending async blueprint load
	if (AsyncPreviewLoadHandle.IsValid())
	{
		AsyncPreviewLoadHandle->CancelHandle();
		AsyncPreviewLoadHandle->ReleaseHandle();
		AsyncPreviewLoadHandle.Reset();
	}

	PreviewGraph.Reset();
	PreviewNode.Reset();
	PreviewBlueprint.Reset();

	// Clear header info
	if (CurrentBlueprintText.IsValid())
	{
		CurrentBlueprintText->SetText(LOCTEXT("SelectItem", "Select an item"));
	}
	if (CurrentGraphText.IsValid())
	{
		CurrentGraphText->SetText(FText::GetEmpty());
	}
	if (PreviewTitleText.IsValid())
	{
		PreviewTitleText->SetText(LOCTEXT("PreviewHint", "Select an item to preview"));
	}

	GraphPreviewBox->SetContent(
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(0, 0, 0, 8)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.Help"))
				.ColorAndOpacity(FSlateColor(GSPColors::TextDim))
				.DesiredSizeOverride(FVector2D(24, 24))
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("NoPreview", "Select an item to preview"))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
			]
		]
	);
}

void SGlobalSearchWindow::ShowAssetInfoPreview(TSharedPtr<FBlueprintSearchResult> Result)
{
	if (!Result.IsValid() || Result->BlueprintPath.IsEmpty())
	{
		return;
	}

	// Get icon and type text based on result type
	const FSlateBrush* IconBrush = GetIconForType(Result->Type);
	FText TypeText = GetTypeDisplayText(Result->Type);

	// MEMORY: Clear previous content
	GraphPreviewBox->SetContent(SNullWidget::NullWidget);

	TWeakPtr<SGlobalSearchWindow> WeakWindow = StaticCastSharedRef<SGlobalSearchWindow>(AsShared());
	TSharedPtr<FBlueprintSearchResult> ResultCopy = Result;

	GraphPreviewBox->SetContent(
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
		.BorderBackgroundColor(FLinearColor(0.02f, 0.02f, 0.025f, 1.0f))
		.Padding(16)
		[
			SNew(SVerticalBox)

			// Icon and name
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(0, 20, 0, 16)
			[
				SNew(SImage)
				.Image(IconBrush)
				.DesiredSizeOverride(FVector2D(64, 64))
				.ColorAndOpacity(GetColorForType(Result->Type))
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(0, 0, 0, 8)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Result->DisplayName))
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 14))
				.ColorAndOpacity(FSlateColor(FLinearColor(0.9f, 0.9f, 0.9f)))
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(0, 0, 0, 20)
			[
				SNew(STextBlock)
				.Text(TypeText)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(FSlateColor(FLinearColor(0.6f, 0.6f, 0.6f)))
			]

			// Open button
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "FlatButton.Primary")
				.ContentPadding(FMargin(16, 8))
				.OnClicked_Lambda([WeakWindow, ResultCopy]() -> FReply
				{
					if (TSharedPtr<SGlobalSearchWindow> This = WeakWindow.Pin())
					{
						This->NavigateToResult(ResultCopy);
					}
					return FReply::Handled();
				})
				[
					SNew(STextBlock)
					.Text(LOCTEXT("OpenAsset", "Open Asset"))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(0, 12, 0, 0)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("DoubleClickHint", "or double-click to open"))
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 9))
				.ColorAndOpacity(FSlateColor(FLinearColor(0.4f, 0.4f, 0.4f)))
			]
		]
	);
}

void SGlobalSearchWindow::UpdateHeaderInfo(TSharedPtr<FBlueprintSearchResult> Result)
{
	if (!Result.IsValid())
	{
		ClearGraphPreview();
		return;
	}

	// Get blueprint (only if already in memory - no disk I/O for preview)
	UBlueprint* Blueprint = Result->Blueprint.Get();
	if (!Blueprint)
	{
		// Only check in-memory objects (FindObject) - never LoadObject for preview header
		UObject* Asset = FindObject<UObject>(nullptr, *Result->BlueprintPath);
		Blueprint = Cast<UBlueprint>(Asset);
	}

	PreviewBlueprint = Blueprint;

	// Update BP name
	if (CurrentBlueprintText.IsValid())
	{
		FString BPName = Blueprint ? Blueprint->GetName() : FPaths::GetBaseFilename(Result->BlueprintPath);
		CurrentBlueprintText->SetText(FText::FromString(BPName));
	}

	// Update Graph name
	if (CurrentGraphText.IsValid())
	{
		FString GraphName = Result->Graph.IsValid() ? Result->Graph->GetName() : Result->GraphName;
		if (GraphName.IsEmpty())
		{
			GraphName = Result->DisplayName;
		}
		CurrentGraphText->SetText(FText::FromString(GraphName));
	}
}

// === PIN/UNPIN ===

FReply SGlobalSearchWindow::OnPinClicked()
{
	bIsPinned = !bIsPinned;
	return FReply::Handled();
}

const FSlateBrush* SGlobalSearchWindow::GetPinIcon() const
{
	return bIsPinned ?
		FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.PinActive") :
		FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.PinInactive");
}

FText SGlobalSearchWindow::GetPinTooltip() const
{
	return bIsPinned ? LOCTEXT("UnpinTooltip", "Unpin window (allow close)") : LOCTEXT("PinTooltip", "Pin window (prevent close)");
}

// === RATE BUTTON ===

FReply SGlobalSearchWindow::OnRateClicked()
{
	// Open Fab product page in web browser
	const FString FabURL = TEXT("https://www.fab.com/listings/6fcf528e-0500-4f4f-af43-61418b81fd79");
	FPlatformProcess::LaunchURL(*FabURL, nullptr, nullptr);
	return FReply::Handled();
}

// === SEARCH ===

void SGlobalSearchWindow::OnSearchTextChanged(const FText& InText)
{
	PendingSearchQuery = InText.ToString();
	bSearchPending = true;

	// Start/restart debounce timer
	StartSearchDebounceTimer();
}

void SGlobalSearchWindow::OnSearchTextCommitted(const FText& InText, ETextCommit::Type CommitType)
{
	if (CommitType == ETextCommit::OnEnter)
	{
		// Cancel debounce and execute immediately
		CancelSearchDebounceTimer();
		if (bSearchPending)
		{
			bSearchPending = false;
			CurrentSearchQuery = PendingSearchQuery;
			bNavigateOnSearchComplete = true;
			ExecuteSearch();
			return;
		}

		if (FilteredResults.Num() > 0)
		{
			int32 Idx = (SelectedIndex >= 0 && SelectedIndex < FilteredResults.Num()) ? SelectedIndex : 0;
			NavigateToResult(FilteredResults[Idx]);
			if (!bIsPinned) Close();
		}
	}
}

void SGlobalSearchWindow::UpdateSearchResults()
{
	// Called by debounce timer - just execute if pending
	if (!bSearchPending) return;

	bSearchPending = false;
	CurrentSearchQuery = PendingSearchQuery;
	ExecuteSearch();
}

void SGlobalSearchWindow::ExecuteSearch()
{
	if (CurrentSearchQuery.IsEmpty())
	{
		++SearchRequestGeneration;
		SearchResults.Empty();
		FilteredResults.Empty();
		SelectedIndex = -1;
		ResultsListView->RequestListRefresh();
		ClearGraphPreview();
		UpdateReferencesPanel(nullptr);
		return;
	}

	const FString Query = CurrentSearchQuery;
	const TSet<ESearchResultType> TypeFilters = ActiveTypeFilters;
	const ESearchCategory Category = CurrentCategory;
	const uint64 RequestGeneration = ++SearchRequestGeneration;
	TSharedPtr<FBlueprintSearchIndexer> SearchIndexer = Indexer;
	TWeakPtr<SGlobalSearchWindow> WeakSearchWindow = StaticCastSharedRef<SGlobalSearchWindow>(AsShared());

	Async(EAsyncExecution::ThreadPool, [WeakSearchWindow, SearchIndexer, Query, TypeFilters, Category, RequestGeneration]() mutable
	{
		TArray<FBlueprintSearchResult> RawResults;
		if (SearchIndexer.IsValid() && Category != ESearchCategory::Actors)
		{
			RawResults = SearchIndexer->Search(Query, SGlobalSearchWindow::MaxResults * 5, &TypeFilters);
		}

		AsyncTask(ENamedThreads::GameThread, [WeakSearchWindow, RawResults = MoveTemp(RawResults), Query, RequestGeneration]() mutable
		{
			if (TSharedPtr<SGlobalSearchWindow> StrongThis = WeakSearchWindow.Pin())
			{
				StrongThis->OnAsyncSearchComplete(MoveTemp(RawResults), Query, RequestGeneration);
			}
		});
	});
}

void SGlobalSearchWindow::OnAsyncSearchComplete(TArray<FBlueprintSearchResult> RawResults, FString Query, uint64 RequestGeneration)
{
	if (RequestGeneration != SearchRequestGeneration || Query != CurrentSearchQuery)
	{
		return;
	}

	SearchResults.Empty();
	FilteredResults.Empty();
	SelectedIndex = -1;

	for (FBlueprintSearchResult& Result : RawResults)
	{
		if (DoesResultMatchCategory(Result, CurrentCategory) && DoesResultMatchScope(Result, CurrentScope))
		{
			SearchResults.Add(MakeShared<FBlueprintSearchResult>(MoveTemp(Result)));
		}
	}

	// Actor state belongs to the editor world and remains on the Game Thread.
	if (ActorIndexer.IsValid() && (CurrentCategory == ESearchCategory::All || CurrentCategory == ESearchCategory::Actors))
	{
		int32 ActorMaxResults = (CurrentCategory == ESearchCategory::Actors) ? MaxResults : MaxResults / 4;
		TArray<TSharedPtr<FBlueprintSearchResult>> ActorResults = ActorIndexer->Search(CurrentSearchQuery, ActorMaxResults);

		for (const TSharedPtr<FBlueprintSearchResult>& ActorResult : ActorResults)
		{
			// Also apply type filter to actor results
			if (ActiveTypeFilters.Contains(ActorResult->Type))
			{
				SearchResults.Add(ActorResult);
			}
		}
	}

	FilteredResults = SearchResults;

	// Sort by score
	FilteredResults.Sort([](const TSharedPtr<FBlueprintSearchResult>& A, const TSharedPtr<FBlueprintSearchResult>& B)
	{
		if (!FMath::IsNearlyEqual(A->Score, B->Score))
		{
			return A->Score > B->Score;
		}
		return A->DisplayName < B->DisplayName;
	});

	if (FilteredResults.Num() > MaxResults)
	{
#if UE_VERSION_OLDER_THAN(5, 4, 0)
		FilteredResults.SetNum(MaxResults, false);
#else
		FilteredResults.SetNum(MaxResults, EAllowShrinking::No);
#endif
	}
	SearchResults = FilteredResults;

	// Auto-select first
	if (FilteredResults.Num() > 0)
	{
		SelectedIndex = 0;
		ResultsListView->SetSelection(FilteredResults[0]);
		UpdateGraphPreview(FilteredResults[0]);
		UpdateReferencesPanel(FilteredResults[0]);
	}
	else
	{
		ClearGraphPreview();
		UpdateReferencesPanel(nullptr);
	}

	ResultsListView->RequestListRefresh();

	if (bNavigateOnSearchComplete)
	{
		bNavigateOnSearchComplete = false;
		if (FilteredResults.Num() > 0)
		{
			NavigateToResult(FilteredResults[0]);
			if (!bIsPinned)
			{
				Close();
			}
		}
	}
}

// === KEYBOARD ===

FReply SGlobalSearchWindow::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Escape)
	{
		if (bIsDropdownMode)
		{
			CloseDropdown();
			return FReply::Handled();
		}
		else if (!bIsPinned)
		{
			CloseWindow();
			return FReply::Handled();
		}
	}
	return FReply::Unhandled();
}

FReply SGlobalSearchWindow::OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Down)
	{
		if (FilteredResults.Num() > 0)
		{
			SelectedIndex = FMath::Min(SelectedIndex + 1, FilteredResults.Num() - 1);
			ResultsListView->SetSelection(FilteredResults[SelectedIndex]);
			ResultsListView->RequestScrollIntoView(FilteredResults[SelectedIndex]);
			UpdateGraphPreview(FilteredResults[SelectedIndex]);
		}
		return FReply::Handled();
	}
	else if (InKeyEvent.GetKey() == EKeys::Up)
	{
		if (FilteredResults.Num() > 0)
		{
			SelectedIndex = FMath::Max(SelectedIndex - 1, 0);
			ResultsListView->SetSelection(FilteredResults[SelectedIndex]);
			ResultsListView->RequestScrollIntoView(FilteredResults[SelectedIndex]);
			UpdateGraphPreview(FilteredResults[SelectedIndex]);
		}
		return FReply::Handled();
	}
	else if (InKeyEvent.GetKey() == EKeys::Enter)
	{
		if (FilteredResults.Num() > 0 && SelectedIndex >= 0)
		{
			NavigateToResult(FilteredResults[SelectedIndex]);
			if (bIsDropdownMode)
			{
				CloseDropdown();
			}
			else if (!bIsPinned)
			{
				Close();
			}
			return FReply::Handled();
		}
	}
	return FReply::Unhandled();
}

void SGlobalSearchWindow::OnSelectionChanged(TSharedPtr<FBlueprintSearchResult> Item, ESelectInfo::Type SelectInfo)
{
	if (Item.IsValid())
	{
		SelectedIndex = FilteredResults.IndexOfByKey(Item);
		UpdateGraphPreview(Item);
		UpdateReferencesPanel(Item);
	}
}

void SGlobalSearchWindow::OnItemDoubleClicked(TSharedPtr<FBlueprintSearchResult> Item)
{
	if (Item.IsValid())
	{
		NavigateToResult(Item);
		// Close the window after navigation (unless pinned for standalone mode)
		if (bIsDropdownMode)
		{
			CloseDropdown();
		}
		else if (!bIsPinned)
		{
			Close();
		}
	}
}

void SGlobalSearchWindow::NavigateToResult(TSharedPtr<FBlueprintSearchResult> Result)
{
	FGlobalSearchCore::Get().NavigateToResult(Result);
}

// === TIMERS ===

void SGlobalSearchWindow::StartSearchDebounceTimer()
{
	// Cancel existing timer if any
	CancelSearchDebounceTimer();

	// Register a one-shot timer for debounce
	SearchDebounceTimerHandle = RegisterActiveTimer(
		SearchDebounceSeconds,
		FWidgetActiveTimerDelegate::CreateSP(this, &SGlobalSearchWindow::OnSearchDebounceTimer)
	);
}

void SGlobalSearchWindow::CancelSearchDebounceTimer()
{
	if (SearchDebounceTimerHandle.IsValid())
	{
		UnRegisterActiveTimer(SearchDebounceTimerHandle.ToSharedRef());
		SearchDebounceTimerHandle.Reset();
	}
}

EActiveTimerReturnType SGlobalSearchWindow::OnSearchDebounceTimer(double InCurrentTime, float InDeltaTime)
{
	// Execute search and stop timer (one-shot)
	UpdateSearchResults();
	SearchDebounceTimerHandle.Reset();
	return EActiveTimerReturnType::Stop;
}

void SGlobalSearchWindow::StartIndexingProgressTimer()
{
	// Only start if not already running
	if (IndexingProgressTimerHandle.IsValid())
	{
		return;
	}

	IndexingProgressTimerHandle = RegisterActiveTimer(
		0.1f, // Check every 100ms (10 times/sec instead of 20)
		FWidgetActiveTimerDelegate::CreateSP(this, &SGlobalSearchWindow::OnIndexingProgressTimer)
	);
}

void SGlobalSearchWindow::StopIndexingProgressTimer()
{
	if (IndexingProgressTimerHandle.IsValid())
	{
		UnRegisterActiveTimer(IndexingProgressTimerHandle.ToSharedRef());
		IndexingProgressTimerHandle.Reset();
	}
}

EActiveTimerReturnType SGlobalSearchWindow::OnIndexingProgressTimer(double InCurrentTime, float InDeltaTime)
{
	// Check if indexing is complete
	if (Indexer.IsValid() && Indexer->IsIndexingComplete() && !Indexer->IsLoadingCache())
	{
		// Indexing done - stop the timer
		IndexingProgressTimerHandle.Reset();
		return EActiveTimerReturnType::Stop;
	}

	// Still indexing - continue timer
	return EActiveTimerReturnType::Continue;
}

// === HELPERS ===

FText SGlobalSearchWindow::GetStatusText() const
{
	if (!Indexer.IsValid()) return LOCTEXT("NoIndexer", "Indexer unavailable");

	if (Indexer->IsLoadingCache()) return LOCTEXT("Loading", "Loading cache...");

	if (!Indexer->IsIndexingComplete())
	{
		float Progress = Indexer->GetIndexingProgress() * 100.0f;
		return FText::Format(LOCTEXT("Indexing", "Indexing... {0}%"), FText::AsNumber(FMath::RoundToInt(Progress)));
	}

	if (CurrentSearchQuery.IsEmpty())
	{
		return FText::Format(LOCTEXT("Ready", "{0} items indexed"), FText::AsNumber(Indexer->GetResultCount()));
	}

	return FText::Format(LOCTEXT("Results", "{0} results"), FText::AsNumber(FilteredResults.Num()));
}

void SGlobalSearchWindow::CloseWindow()
{
	if (bIsDropdownMode)
	{
		CloseDropdown();
	}
	else if (WindowInstance.IsValid())
	{
		WindowInstance->RequestDestroyWindow();
		WindowInstance.Reset();
	}
}

TSharedRef<ITableRow> SGlobalSearchWindow::OnGenerateRow(TSharedPtr<FBlueprintSearchResult> Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(SGlobalSearchResultRow, OwnerTable)
		.Result(Item)
		.Icon(GetIconForType(Item->Type))
		.IconColor(GetColorForType(Item->Type))
		.TypeText(GetTypeDisplayText(Item->Type))
		.ReferenceCount(Item->References.Num());
}

const FSlateBrush* SGlobalSearchWindow::GetIconForType(ESearchResultType Type) const
{
	return FGlobalSearchCore::Get().GetIconForType(Type);
}

FSlateColor SGlobalSearchWindow::GetColorForType(ESearchResultType Type) const
{
	return FGlobalSearchCore::Get().GetColorForType(Type);
}

FText SGlobalSearchWindow::GetTypeDisplayText(ESearchResultType Type) const
{
	return FGlobalSearchCore::Get().GetTypeDisplayText(Type);
}

// === RESULT ROW ===

void SGlobalSearchResultRow::Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& InOwnerTable)
{
	Result = InArgs._Result;

	// Extract file information
	FString PathStr = Result->BlueprintPath;
	FString FileName = FPaths::GetBaseFilename(PathStr);
	FString FileExt = FPaths::GetExtension(PathStr);

	// Build context string - prefer ContextInfo, fallback to owner blueprint name
	FString ContextStr;
	if (!Result->ContextInfo.IsEmpty())
	{
		ContextStr = Result->ContextInfo;
	}
	else if (!Result->OwnerBlueprintName.IsEmpty())
	{
		ContextStr = Result->OwnerBlueprintName;
	}
	else
	{
		FString FolderPath = FPaths::GetPath(PathStr);
		if (FolderPath.StartsWith(TEXT("/Game/"))) FolderPath = FolderPath.RightChop(6);
		ContextStr = FolderPath;
	}

	// Build file display text (like "BP_Player.h" or just "BP_Player")
	FString FileDisplayName = FileName;

	STableRow<TSharedPtr<FBlueprintSearchResult>>::Construct(
		STableRow<TSharedPtr<FBlueprintSearchResult>>::FArguments()
		.Style(&FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row"))
		.Padding(FMargin(8, 5)),
		InOwnerTable
	);

	ChildSlot
	[
		SNew(SHorizontalBox)

		// LEFT: Icon + Type indicator
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0, 0, 8, 0)
		[
			SNew(SOverlay)

			+ SOverlay::Slot()
			[
				SNew(SImage)
				.Image(InArgs._Icon)
				.ColorAndOpacity(InArgs._IconColor)
				.DesiredSizeOverride(FVector2D(16, 16))
			]
		]

		// CENTER: Name + Context (stacked)
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(SVerticalBox)

			// Main name
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)

				// Type label (like "Void C++")
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 6, 0)
				[
					SNew(STextBlock)
					.Text(InArgs._TypeText)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.ColorAndOpacity(InArgs._IconColor)
				]

				// Display name
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(FText::FromString(Result->DisplayName))
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
					.ColorAndOpacity(FSlateColor(GSPColors::TextBright))
				]
			]

			// Context/path line
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 1, 0, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(ContextStr))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
			]
		]

		// RIGHT: File reference + ref count + search icon
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(12, 0, 0, 0)
		[
			SNew(SHorizontalBox)

			// File name (like "QuickInterface.h")
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(FileDisplayName))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
			]

			// Reference count badge (only if > 0)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8, 0, 0, 0)
			[
				SNew(SBox)
				.Visibility(InArgs._ReferenceCount > 0 ? EVisibility::Visible : EVisibility::Collapsed)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
					.Padding(FMargin(6, 2))
					[
						SNew(STextBlock)
						.Text(FText::FromString(FString::Printf(TEXT("%d refs"), InArgs._ReferenceCount)))
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
						.ColorAndOpacity(FSlateColor(GSPColors::RefCount))
					]
				]
			]
		]
	];
}

// === NAVIGATE BUTTON ===

FReply SGlobalSearchWindow::OnNavigateClicked()
{
	if (PreviewBlueprint.IsValid())
	{
		TArray<FAssetData> AssetsToSync;
		AssetsToSync.Add(FAssetData(PreviewBlueprint.Get()));

		FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser");
		ContentBrowserModule.Get().SyncBrowserToAssets(AssetsToSync);
	}
	return FReply::Handled();
}

bool SGlobalSearchWindow::CanNavigate() const
{
	return PreviewBlueprint.IsValid();
}

// === COLLAPSIBLE PANEL ===

FReply SGlobalSearchWindow::OnCollapseToggle()
{
	bResultsPanelCollapsed = !bResultsPanelCollapsed;
	return FReply::Handled();
}

const FSlateBrush* SGlobalSearchWindow::GetCollapseIcon() const
{
	return bResultsPanelCollapsed ?
		FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.ChevronRight") :
		FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.ChevronLeft");
}

EVisibility SGlobalSearchWindow::GetResultsListVisibility() const
{
	return bResultsPanelCollapsed ? EVisibility::Collapsed : EVisibility::Visible;
}

float SGlobalSearchWindow::GetResultsPanelWidth() const
{
	return bResultsPanelCollapsed ? 0.02f : 0.45f;
}

// === TOOLS MENU ===

TSharedRef<SWidget> SGlobalSearchWindow::BuildToolsButton()
{
	return SAssignNew(ToolsMenuAnchor, SMenuAnchor)
		.Placement(MenuPlacement_BelowAnchor)
		.OnGetMenuContent(this, &SGlobalSearchWindow::GetToolsMenuContent)
		[
			SNew(SButton)
			.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
			.OnClicked_Lambda([this]() -> FReply
			{
				ToolsMenuAnchor->SetIsOpen(true);
				return FReply::Handled();
			})
			.ToolTipText(LOCTEXT("ToolsTooltip", "Tools Menu"))
			.ContentPadding(FMargin(4))
			[
				SNew(SImage)
				.Image(FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.Settings"))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
				.DesiredSizeOverride(FVector2D(20, 20))
			]
		];
}

TSharedRef<SWidget> SGlobalSearchWindow::GetToolsMenuContent()
{
	FMenuBuilder MenuBuilder(true, nullptr);

	// View section
	MenuBuilder.BeginSection("View", LOCTEXT("ViewSection", "View"));
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowGraphPreview", "Show Graph Preview"),
			LOCTEXT("ShowGraphPreviewTip", "Toggle the graph preview panel visibility"),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &SGlobalSearchWindow::OnToggleGraphPreview),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda([this]() { return bGraphPreviewVisible; })
			),
			NAME_None,
			EUserInterfaceActionType::ToggleButton
		);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("LoadMapPreviews", "Load Map Previews"),
			LOCTEXT("LoadMapPreviewsTip", "Allow selecting a map result to load it for preview. Disabled by default to protect the editor from large-map stalls."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &SGlobalSearchWindow::OnToggleMapPreviews),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &SGlobalSearchWindow::AreMapPreviewsEnabled)
			),
			NAME_None,
			EUserInterfaceActionType::ToggleButton
		);
	}
	MenuBuilder.EndSection();

	// Cache section
	MenuBuilder.BeginSection("Cache", LOCTEXT("CacheSection", "Cache"));
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("ClearCache", "Clear Search Cache"),
			LOCTEXT("ClearCacheTip", "Delete cache and rebuild index from scratch"),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Delete"),
			FUIAction(FExecuteAction::CreateSP(this, &SGlobalSearchWindow::OnClearCache))
		);
	}
	MenuBuilder.EndSection();

	return MenuBuilder.MakeWidget();
}

void SGlobalSearchWindow::OnClearCache()
{
	if (Indexer.IsValid())
	{
		Indexer->ForceReindex();
	}
	ToolsMenuAnchor->SetIsOpen(false);
}

void SGlobalSearchWindow::OnToggleGraphPreview()
{
	bGraphPreviewVisible = !bGraphPreviewVisible;
}

ECheckBoxState SGlobalSearchWindow::GetGraphPreviewCheckState() const
{
	return bGraphPreviewVisible ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

void SGlobalSearchWindow::OnToggleMapPreviews()
{
	UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::GetMutable();
	Settings->bLoadMapPreviews = !Settings->bLoadMapPreviews;
	Settings->SaveSettings();

	if (FilteredResults.IsValidIndex(SelectedIndex))
	{
		UpdateGraphPreview(FilteredResults[SelectedIndex]);
	}
}

bool SGlobalSearchWindow::AreMapPreviewsEnabled() const
{
	const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get();
	return Settings && Settings->bLoadMapPreviews;
}

EActiveTimerReturnType SGlobalSearchWindow::TrackDropdownAnchor(double InCurrentTime, float InDeltaTime)
{
	if (!bIsDropdownMode || !DropdownWindowInstance.IsValid())
	{
		DropdownAnchorTimerHandle.Reset();
		return EActiveTimerReturnType::Stop;
	}

	const TSharedPtr<SWidget> Anchor = DropdownAnchorWidget.Pin();
	if (!Anchor.IsValid())
	{
		DropdownAnchorTimerHandle.Reset();
		FSlateApplication::Get().RequestDestroyWindow(DropdownWindowInstance.ToSharedRef());
		return EActiveTimerReturnType::Stop;
	}

	const FGeometry& AnchorGeometry = Anchor->GetCachedGeometry();
	const FVector2D DesiredPosition =
		AnchorGeometry.GetAbsolutePosition() + FVector2D(0.0f, AnchorGeometry.GetAbsoluteSize().Y);
	const FVector2D CurrentPosition = DropdownWindowInstance->GetPositionInScreen();
	if (!CurrentPosition.Equals(DesiredPosition, 0.5f))
	{
		DropdownWindowInstance->MoveWindowTo(DesiredPosition);
	}

	return EActiveTimerReturnType::Continue;
}

// === TYPE FILTERS ===

TSharedRef<SWidget> SGlobalSearchWindow::BuildTypeFilterButton()
{
	return SAssignNew(TypeFilterMenuAnchor, SMenuAnchor)
		.Placement(MenuPlacement_BelowRightAnchor)
		.Method(EPopupMethod::UseCurrentWindow)
		.OnGetMenuContent(this, &SGlobalSearchWindow::GetTypeFilterMenuContent)
		[
			SNew(SButton)
			.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
			.OnClicked_Lambda([this]() -> FReply
			{
				TypeFilterMenuAnchor->SetIsOpen(true);
				return FReply::Handled();
			})
			.ToolTipText(LOCTEXT("TypeFilterTooltip", "Filter by asset type"))
			.ContentPadding(0)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
				.BorderBackgroundColor_Lambda([this]()
				{
					const int32 ActiveCount = ActiveTypeFilters.Num();
					const int32 TotalCount = FGlobalSearchCore::GetAllFilterTypes().Num();
					if (ActiveCount == TotalCount)
					{
						return FSlateColor(FLinearColor::Transparent);
					}
					return ActiveCount == 0
						? FSlateColor(FLinearColor(0.85f, 0.45f, 0.05f, 0.14f))
						: FSlateColor(FLinearColor(GSPColors::Accent.R, GSPColors::Accent.G, GSPColors::Accent.B, 0.14f));
				})
				.Padding(FMargin(8, 4))
				[
					SNew(SHorizontalBox)

					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0, 0, 4, 0)
					[
						SNew(SImage)
						.Image(FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.Filter"))
						.ColorAndOpacity_Lambda([this]()
						{
							const int32 ActiveCount = ActiveTypeFilters.Num();
							const int32 TotalCount = FGlobalSearchCore::GetAllFilterTypes().Num();
							if (ActiveCount == TotalCount) return FSlateColor(GSPColors::TextMuted);
							return ActiveCount == 0
								? FSlateColor(FLinearColor(1.0f, 0.62f, 0.12f))
								: FSlateColor(GSPColors::Accent);
						})
						.DesiredSizeOverride(FVector2D(16, 16))
					]

					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(this, &SGlobalSearchWindow::GetActiveFiltersText)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
						.ColorAndOpacity_Lambda([this]()
						{
							const int32 ActiveCount = ActiveTypeFilters.Num();
							const int32 TotalCount = FGlobalSearchCore::GetAllFilterTypes().Num();
							if (ActiveCount == TotalCount) return FSlateColor(GSPColors::TextNormal);
							return ActiveCount == 0
								? FSlateColor(FLinearColor(1.0f, 0.72f, 0.25f))
								: FSlateColor(GSPColors::TextBright);
						})
					]
				]
			]
		];
}

TSharedRef<SWidget> SGlobalSearchWindow::GetTypeFilterMenuContent()
{
	auto MakeFilterItem = [this](ESearchResultType Type, const FText& Label) -> TSharedRef<SWidget>
	{
		return SNew(SCheckBox)
			.Style(FGlobalSearchProStyle::Get(), "GlobalSearchPro.FilterToggle")
			.IsChecked_Lambda([this, Type]()
			{
				return ActiveTypeFilters.Contains(Type) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
			})
			.OnCheckStateChanged_Lambda([this, Type](ECheckBoxState NewState)
			{
				OnTypeFilterChanged(Type, NewState == ECheckBoxState::Checked);
			})
			.Padding(FMargin(6, 3))
			.ToolTipText(FText::Format(LOCTEXT("FilterTypeTooltip", "Include or exclude {0} results"), Label))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 6, 0)
				[
					SNew(SImage)
					.Image_Lambda([this, Type]()
					{
						return ActiveTypeFilters.Contains(Type)
							? FAppStyle::GetBrush("Icons.Check")
							: FAppStyle::GetBrush("Icons.BulletPoint");
					})
					.ColorAndOpacity_Lambda([this, Type]()
					{
						return ActiveTypeFilters.Contains(Type)
							? FSlateColor(GSPColors::Accent)
							: FSlateColor(GSPColors::TextDim);
					})
					.DesiredSizeOverride(FVector2D(12, 12))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 5, 0)
				[
					SNew(SImage)
					.Image(FGlobalSearchCore::Get().GetIconForType(Type))
					.ColorAndOpacity_Lambda([this, Type]()
					{
						return ActiveTypeFilters.Contains(Type)
							? FSlateColor::UseForeground()
							: FSlateColor(GSPColors::TextDim);
					})
					.DesiredSizeOverride(FVector2D(14, 14))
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
						return ActiveTypeFilters.Contains(Type)
							? FSlateColor(GSPColors::TextBright)
							: FSlateColor(GSPColors::TextNormal);
					})
				]
			];
	};

	TArray<TSharedRef<SVerticalBox>> FilterColumns;
	FilterColumns.Add(SNew(SVerticalBox));
	FilterColumns.Add(SNew(SVerticalBox));
	FilterColumns.Add(SNew(SVerticalBox));
	FilterColumns.Add(SNew(SVerticalBox));

	const TArray<ESearchResultType>& FilterTypes = FGlobalSearchCore::GetAllFilterTypes();
	const int32 TypesPerColumn = FMath::DivideAndRoundUp(FilterTypes.Num(), FilterColumns.Num());
	for (int32 TypeIndex = 0; TypeIndex < FilterTypes.Num(); ++TypeIndex)
	{
		const ESearchResultType Type = FilterTypes[TypeIndex];
		const int32 ColumnIndex = FMath::Min(TypeIndex / TypesPerColumn, FilterColumns.Num() - 1);
		FilterColumns[ColumnIndex]->AddSlot()
		.AutoHeight()
		.Padding(0.0f, 0.5f)
		[
			MakeFilterItem(Type, FGlobalSearchCore::Get().GetTypeDisplayText(Type))
		];
	}

	return SNew(SBox)
		.WidthOverride(760.0f)
		.MaxDesiredHeight(540.0f)
		[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(FMargin(10, 8))
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4, 0, 4, 6)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("TypeFiltersHeader", "FILTER BY TYPE"))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 12, 0)
				[
					SNew(STextBlock)
					.Text_Lambda([this]()
					{
						return FText::Format(
							LOCTEXT("FilterSelectionCount", "{0}/{1} active"),
							FText::AsNumber(ActiveTypeFilters.Num()),
							FText::AsNumber(FGlobalSearchCore::GetAllFilterTypes().Num()));
					})
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
					.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 4, 0)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "FlatButton")
					.ContentPadding(FMargin(8, 3))
					.Text(LOCTEXT("SelectAll", "All"))
					.IsEnabled_Lambda([this]()
					{
						return ActiveTypeFilters.Num() != FGlobalSearchCore::GetAllFilterTypes().Num();
					})
					.ToolTipText(LOCTEXT("SelectAllTypesTooltip", "Enable every result type"))
					.OnClicked_Lambda([this]()
					{
						OnSelectAllTypes();
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "FlatButton")
					.ContentPadding(FMargin(8, 3))
					.Text(LOCTEXT("DeselectAll", "None"))
					.IsEnabled_Lambda([this]() { return ActiveTypeFilters.Num() > 0; })
					.ToolTipText(LOCTEXT("DeselectAllTypesTooltip", "Disable every result type"))
					.OnClicked_Lambda([this]()
					{
						OnDeselectAllTypes();
						return FReply::Handled();
					})
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4, 0, 4, 6)
			[
				SNew(SSeparator)
				.SeparatorImage(FAppStyle::GetBrush("Menu.Separator"))
				.Thickness(1.0f)
			]
			+ SVerticalBox::Slot()
			.MaxHeight(470.0f)
			[
				SNew(SScrollBox)
				+ SScrollBox::Slot()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0, 0, 10, 0)[FilterColumns[0]]
					+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0, 0, 10, 0)[FilterColumns[1]]
					+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0, 0, 10, 0)[FilterColumns[2]]
					+ SHorizontalBox::Slot().FillWidth(1.0f)[FilterColumns[3]]
				]
			]
		]
		];
}
void SGlobalSearchWindow::OnTypeFilterChanged(ESearchResultType Type, bool bEnabled)
{
	if (bEnabled)
	{
		ActiveTypeFilters.Add(Type);
	}
	else
	{
		ActiveTypeFilters.Remove(Type);
	}

	UGlobalSearchProSettings::GetMutable()->SaveTypeFilterPreset(ActiveTypeFilters);
	// Re-execute search with new filters
	ExecuteSearch();
}

void SGlobalSearchWindow::OnSelectAllTypes()
{
	ActiveTypeFilters.Empty();
	for (ESearchResultType Type : FGlobalSearchCore::GetAllFilterTypes())
	{
		ActiveTypeFilters.Add(Type);
	}
	UGlobalSearchProSettings::GetMutable()->SaveTypeFilterPreset(ActiveTypeFilters);
	ExecuteSearch();
}

void SGlobalSearchWindow::OnDeselectAllTypes()
{
	ActiveTypeFilters.Empty();
	UGlobalSearchProSettings::GetMutable()->SaveTypeFilterPreset(ActiveTypeFilters);
	ExecuteSearch();
}

FText SGlobalSearchWindow::GetActiveFiltersText() const
{
	int32 NumActive = ActiveTypeFilters.Num();
	int32 TotalFilters = FGlobalSearchCore::GetAllFilterTypes().Num();

	if (NumActive == TotalFilters)
	{
		return LOCTEXT("AllTypes", "All Types");
	}
	else if (NumActive == 0)
	{
		return LOCTEXT("NoTypes", "No Types");
	}
	else
	{
		return FText::Format(LOCTEXT("SomeTypes", "{0}/{1} Types"), FText::AsNumber(NumActive), FText::AsNumber(TotalFilters));
	}
}

FText SGlobalSearchWindow::GetResultCountText() const
{
	return FText::Format(LOCTEXT("ResultCount", "{0} results"), FText::AsNumber(FilteredResults.Num()));
}

// === REFERENCES PANEL ===

TSharedRef<SWidget> SGlobalSearchWindow::BuildReferencesPanel()
{
	// Panel is visible when there ARE references (header always visible, content depends on expanded state)
	return SAssignNew(ReferencesPanelBox, SBox)
		.Visibility_Lambda([this]() {
			return bCurrentSelectionHasReferences ? EVisibility::Visible : EVisibility::Collapsed;
		})
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(4)
			[
				SNew(SVerticalBox)

				// Header with count and expand/collapse button (ALWAYS VISIBLE when there are references)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(4, 2)
				[
					SNew(SHorizontalBox)

					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					[
						SAssignNew(ReferencesCountText, STextBlock)
						.Text(LOCTEXT("References", "References"))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
						.ColorAndOpacity(FSlateColor(GSPColors::TextNormal))
					]

					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SButton)
						.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
						.OnClicked(this, &SGlobalSearchWindow::OnToggleReferencesPanel)
						.ToolTipText_Lambda([this]() {
							return bReferencesPanelExpanded
								? LOCTEXT("CollapseReferences", "Collapse references panel")
								: LOCTEXT("ExpandReferences", "Expand references panel");
						})
						.ContentPadding(FMargin(4))
						[
							SNew(SImage)
							.Image_Lambda([this]() {
								return bReferencesPanelExpanded
									? FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.ChevronDown")
									: FGlobalSearchProStyle::Get().GetBrush("GlobalSearchPro.Icon.ChevronRight");
							})
							.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
							.DesiredSizeOverride(FVector2D(14, 14))
						]
					]
				]

				// Separator (only visible when expanded)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBox)
					.Visibility_Lambda([this]() {
						return bReferencesPanelExpanded ? EVisibility::Visible : EVisibility::Collapsed;
					})
					[
						SNew(SSeparator)
					]
				]

				// Split: List + Preview (only visible when expanded)
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					SNew(SBox)
					.Visibility_Lambda([this]() {
						return bReferencesPanelExpanded ? EVisibility::Visible : EVisibility::Collapsed;
					})
					[
						SNew(SHorizontalBox)

						// Left: References list (35%)
						+ SHorizontalBox::Slot()
					.FillWidth(0.35f)
					[
						SNew(SBorder)
						.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
						.Padding(2)
						[
							SAssignNew(ReferencesListView, SListView<TSharedPtr<FBlueprintReference>>)
							.ListItemsSource(&ReferencePtrs)
							.OnGenerateRow(this, &SGlobalSearchWindow::OnGenerateReferenceRow)
							.OnMouseButtonDoubleClick(this, &SGlobalSearchWindow::OnReferenceDoubleClicked)
							.OnSelectionChanged(this, &SGlobalSearchWindow::OnReferenceSelectionChanged)
							.SelectionMode(ESelectionMode::Single)
						]
					]

					// Right: Reference preview (65%)
					+ SHorizontalBox::Slot()
					.FillWidth(0.65f)
					.Padding(4, 0, 0, 0)
					[
						SAssignNew(ReferencePreviewBox, SBox)
						[
							SNew(SBorder)
							.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
							.HAlign(HAlign_Center)
							.VAlign(VAlign_Center)
							[
								SNew(STextBlock)
								.Text(LOCTEXT("SelectReference", "Select a reference to preview"))
								.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
								.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
							]
						]
					]
					]
				]
			]
		];
}

void SGlobalSearchWindow::UpdateReferencesPanel(TSharedPtr<FBlueprintSearchResult> Result)
{
	// Clear previous references
	ReferencePtrs.Empty();
	CurrentPreviewReference.Reset();

	if (!Result.IsValid() || !Result->HasReferences())
	{
		// No references - hide panel completely
		bCurrentSelectionHasReferences = false;
		bReferencesPanelExpanded = false;
		if (ReferencesListView.IsValid())
		{
			ReferencesListView->RequestListRefresh();
		}
		ClearReferencesPanel();
		return;
	}

	// Has references - show and expand panel
	bCurrentSelectionHasReferences = true;

	// Build references list
	ReferencePtrs.Reserve(Result->References.Num());
	for (const FBlueprintReference& Ref : Result->References)
	{
		ReferencePtrs.Add(MakeShared<FBlueprintReference>(Ref));
	}

	// Auto-expand panel when there are references
	bReferencesPanelExpanded = true;

	// Update count text
	if (ReferencesCountText.IsValid())
	{
		ReferencesCountText->SetText(FText::Format(
			LOCTEXT("ReferencesCount", "{0} reference(s)"),
			FText::AsNumber(ReferencePtrs.Num())
		));
	}

	// Refresh list
	if (ReferencesListView.IsValid())
	{
		ReferencesListView->RequestListRefresh();

		// Auto-select first reference
		if (ReferencePtrs.Num() > 0)
		{
			CurrentPreviewReference = ReferencePtrs[0];
			ReferencesListView->SetSelection(ReferencePtrs[0]);
			UpdateReferencePreview(ReferencePtrs[0]);
		}
	}
}

void SGlobalSearchWindow::ClearReferencesPanel()
{
	// Cancel any pending async reference load
	if (AsyncRefPreviewLoadHandle.IsValid())
	{
		AsyncRefPreviewLoadHandle->CancelHandle();
		AsyncRefPreviewLoadHandle.Reset();
	}

	if (ReferencePreviewBox.IsValid())
	{
		ReferencePreviewBox->SetContent(
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("SelectReference", "Select a reference to preview"))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
			]
		);
	}
}

TSharedRef<ITableRow> SGlobalSearchWindow::OnGenerateReferenceRow(TSharedPtr<FBlueprintReference> RefItem, const TSharedRef<STableViewBase>& OwnerTable)
{
	FString BPName = FPaths::GetBaseFilename(RefItem->BlueprintPath);

	return SNew(STableRow<TSharedPtr<FBlueprintReference>>, OwnerTable)
		.Padding(FMargin(4, 2))
		[
			SNew(SHorizontalBox)

			// Icon
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0, 0, 6, 0)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush("ClassIcon.Blueprint"))
				.ColorAndOpacity(FSlateColor(GSPColors::TypeBlueprint))
				.DesiredSizeOverride(FVector2D(14, 14))
			]

			// Info
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SVerticalBox)

				// Blueprint name
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(BPName))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(FSlateColor(GSPColors::TextBright))
				]

				// Graph/Context info
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(RefItem->GraphName.IsEmpty() ? RefItem->ContextInfo : RefItem->GraphName))
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
					.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
				]
			]
		];
}

void SGlobalSearchWindow::OnReferenceSelectionChanged(TSharedPtr<FBlueprintReference> SelectedItem, ESelectInfo::Type SelectInfo)
{
	if (SelectedItem.IsValid() && SelectedItem != CurrentPreviewReference)
	{
		CurrentPreviewReference = SelectedItem;
		UpdateReferencePreview(SelectedItem);
	}
}

void SGlobalSearchWindow::OnReferenceDoubleClicked(TSharedPtr<FBlueprintReference> RefItem)
{
	if (RefItem.IsValid())
	{
		NavigateToReference(*RefItem);
		if (!bIsPinned) Close();
	}
}

void SGlobalSearchWindow::UpdateReferencePreview(TSharedPtr<FBlueprintReference> RefItem)
{
	if (!RefItem.IsValid() || !ReferencePreviewBox.IsValid())
	{
		ClearReferencesPanel();
		return;
	}

	// MEMORY: Clear previous content before creating new
	ReferencePreviewBox->SetContent(SNullWidget::NullWidget);

	// === STEP 1: Resolve Blueprint pointer if needed ===
	if (!RefItem->Blueprint.IsValid() && !RefItem->BlueprintPath.IsEmpty())
	{
		UBlueprint* LoadedBP = FindObject<UBlueprint>(nullptr, *RefItem->BlueprintPath);
		if (LoadedBP)
		{
			RefItem->Blueprint = LoadedBP;
		}
		else
		{
			UObject* LoadedObj = FindObject<UObject>(nullptr, *RefItem->BlueprintPath);
			if (!LoadedObj)
			{
				// Asset not in memory - load ASYNCHRONOUSLY
				if (AsyncRefPreviewLoadHandle.IsValid())
				{
					AsyncRefPreviewLoadHandle->CancelHandle();
					AsyncRefPreviewLoadHandle.Reset();
				}

				ReferencePreviewBox->SetContent(
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("LoadingRefPreview", "Loading preview..."))
						.Font(FCoreStyle::GetDefaultFontStyle("Italic", 9))
						.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
					]
				);

				FSoftObjectPath SoftPath(RefItem->BlueprintPath);
				TWeakPtr<SGlobalSearchWindow> WeakSelf = StaticCastSharedRef<SGlobalSearchWindow>(AsShared());
				TSharedPtr<FBlueprintReference> CapturedRef = RefItem;

				AsyncRefPreviewLoadHandle = UAssetManager::Get().GetStreamableManager().RequestAsyncLoad(
					SoftPath,
					FStreamableDelegate::CreateLambda([WeakSelf, CapturedRef, SoftPath]()
					{
						if (TSharedPtr<SGlobalSearchWindow> StrongThis = WeakSelf.Pin())
						{
							// Pre-resolve Blueprint before re-entering
							UObject* Obj = SoftPath.ResolveObject();
							if (UBlueprint* BP = Cast<UBlueprint>(Obj))
							{
								CapturedRef->Blueprint = BP;
							}
							StrongThis->UpdateReferencePreview(CapturedRef);
						}
					})
				);
				return;
			}
		}
	}

	// === STEP 2: Resolve Graph pointer if we have Blueprint but no Graph ===
	if (RefItem->Blueprint.IsValid() && !RefItem->Graph.IsValid())
	{
		UBlueprint* BP = RefItem->Blueprint.Get();
		RefItem->Graph = FGlobalSearchCore::Get().ResolveGraph(
			BP,
			nullptr,
			RefItem->GraphName,
			RefItem->NodeGuid);
	}

	if (!RefItem->Graph.IsValid())
	{
		ReferencePreviewBox->SetContent(
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("GraphNotAvailable", "Graph not available"))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
			]
		);
		return;
	}

	UEdGraph* Graph = RefItem->Graph.Get();

	// Find target node
	UEdGraphNode* TargetNode = nullptr;
	if (RefItem->NodeGuid.IsValid())
	{
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (Node && Node->NodeGuid == RefItem->NodeGuid)
			{
				TargetNode = Node;
				break;
			}
		}
	}

	// Create graph preview
	TSharedRef<SGraphEditor> GraphEditor = SNew(SGraphEditor)
		.GraphToEdit(Graph)
		.IsEditable(false)
		.ShowGraphStateOverlay(false);

	// Jump to node if found
	if (TargetNode)
	{
		GraphEditor->JumpToNode(TargetNode, false);
	}

	// Build preview with header
	FString BPName = RefItem->Blueprint.IsValid() ? RefItem->Blueprint->GetName() : FPaths::GetBaseFilename(RefItem->BlueprintPath);
	FString NodeTitle = TargetNode ? TargetNode->GetNodeTitle(ENodeTitleType::ListView).ToString() : TEXT("Unknown");

	ReferencePreviewBox->SetContent(
		SNew(SVerticalBox)

		// Header
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(4)
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(FText::FromString(FString::Printf(TEXT("%s :: %s"), *BPName, *RefItem->GraphName)))
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
				.ColorAndOpacity(FSlateColor(GSPColors::TextBright))
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(FText::FromString(FString::Printf(TEXT("Node: %s"), *NodeTitle)))
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
				.ColorAndOpacity(FSlateColor(GSPColors::TextMuted))
			]
		]

		// Graph preview
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			GraphEditor
		]
	);
}

void SGlobalSearchWindow::NavigateToReference(const FBlueprintReference& Reference)
{
	FGlobalSearchCore::Get().NavigateToReference(Reference);
}

FReply SGlobalSearchWindow::OnToggleReferencesPanel()
{
	bReferencesPanelExpanded = !bReferencesPanelExpanded;
	return FReply::Handled();
}

// === WINDOW DRAGGING ===

FReply SGlobalSearchWindow::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && IsMouseOverTitleBar(MyGeometry, MouseEvent))
	{
		TSharedPtr<SWindow> Window = ParentWindow.Pin();
		if (Window.IsValid())
		{
			bIsDragging = true;
			DragStartMousePosition = MouseEvent.GetScreenSpacePosition();
			DragStartWindowPosition = Window->GetPositionInScreen();
			return FReply::Handled().CaptureMouse(SharedThis(this));
		}
	}
	return SCompoundWidget::OnMouseButtonDown(MyGeometry, MouseEvent);
}

FReply SGlobalSearchWindow::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (bIsDragging)
	{
		TSharedPtr<SWindow> Window = ParentWindow.Pin();
		if (Window.IsValid())
		{
			FVector2D CurrentMousePosition = MouseEvent.GetScreenSpacePosition();
			FVector2D Delta = CurrentMousePosition - DragStartMousePosition;
			FVector2D NewPosition = DragStartWindowPosition + Delta;
			Window->MoveWindowTo(NewPosition);
			return FReply::Handled();
		}
	}
	return SCompoundWidget::OnMouseMove(MyGeometry, MouseEvent);
}

FReply SGlobalSearchWindow::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (bIsDragging && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		bIsDragging = false;
		return FReply::Handled().ReleaseMouseCapture();
	}
	return SCompoundWidget::OnMouseButtonUp(MyGeometry, MouseEvent);
}

bool SGlobalSearchWindow::IsMouseOverTitleBar(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) const
{
	// The title bar is at the top of the widget, approximately 32 pixels tall
	// (includes padding and text)
	FVector2D LocalPosition = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	const float TitleBarHeight = 32.0f;
	return LocalPosition.Y >= 0 && LocalPosition.Y <= TitleBarHeight;
}

FReply SGlobalSearchWindow::OnCloseButtonClicked()
{
	CloseWindow();
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
