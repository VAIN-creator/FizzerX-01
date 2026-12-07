// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"
#include "BlueprintSearchData.h"
#include "Engine/StreamableManager.h"

class SEditableTextBox;
class FBlueprintSearchIndexer;
class FLevelActorIndexer;
class SGraphPanel;
class UEdGraph;
class UEdGraphNode;
class UBlueprint;
class SMenuAnchor;
class SWindow;
class SSearchBox;

/**
 * Search category for tab filtering
 */
enum class ESearchCategory : uint8
{
	All,
	Assets,
	Symbols,
	Comments,
	Actors
};

/**
 * Search scope for filtering by location
 */
enum class ESearchScope : uint8
{
	AllPlaces,
	Project,
	Game,         // Solo /Game/
	CppModules,   // Solo /Script/
	Engine,
	Plugins
};

/**
 * Floating search window - Spotlight/Alfred style
 * Opens with the configurable search command (Alt+O by default), closes with Escape
 * Features: Split-view, category tabs, scope filtering, graph preview, pin/unpin
 */
class SGlobalSearchWindow : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SGlobalSearchWindow)
		: _bDropdownMode(false)
	{}
		/** If true, hides header and search box (used when embedded as dropdown) */
		SLATE_ARGUMENT(bool, bDropdownMode)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SGlobalSearchWindow();

	// === STANDALONE WINDOW MODE ===

	/** Open the search window (creates and shows it) */
	static void Open();

	/** Close the search window */
	static void Close();

	/** Check if window is currently open */
	static bool IsOpen();

	/** Toggle the window open/closed */
	static void Toggle();

	// === DROPDOWN MODE ===

	/** Open as dropdown below anchor widget */
	static void OpenAsDropdown(TSharedPtr<SWidget> AnchorWidget, const FGeometry& AnchorGeometry, const FString& InitialSearchText = TEXT(""));

	/** Close the dropdown */
	static void CloseDropdown();

	/** Check if dropdown is open */
	static bool IsDropdownOpen();

	/** Update search text from external source (for dropdown mode) */
	static void SetExternalSearchText(const FString& SearchText);

	/** Get the dropdown widget instance */
	static TSharedPtr<SGlobalSearchWindow> GetDropdownInstance();

	/** Get the dropdown window instance (for bounds checking) */
	static TSharedPtr<SWindow> GetDropdownWindow() { return DropdownWindowInstance; }

	/** Get the current search text from the dropdown (empty if not open) */
	static FString GetDropdownSearchText();

	// === COMMON ===

	/** Set the parent window for dragging */
	void SetParentWindow(TSharedPtr<SWindow> InParentWindow) { ParentWindow = InParentWindow; }

	/** Get the search box for focus */
	TSharedPtr<SSearchBox> GetSearchBox() const { return SearchBox; }

	/** Set search text and execute search */
	void SetSearchText(const FString& Text);

private:
	// === WINDOW DRAGGING ===
	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	bool IsMouseOverTitleBar(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) const;
	FReply OnCloseButtonClicked();

	// === SEARCH ===
	void OnSearchTextChanged(const FText& InText);
	void OnSearchTextCommitted(const FText& InText, ETextCommit::Type CommitType);
	void UpdateSearchResults();
	void ExecuteSearch();
	void OnAsyncSearchComplete(TArray<FBlueprintSearchResult> RawResults, FString Query, uint64 RequestGeneration);

	// === RESULTS LIST ===
	TSharedRef<ITableRow> OnGenerateRow(TSharedPtr<FBlueprintSearchResult> Item, const TSharedRef<STableViewBase>& OwnerTable);
	void OnItemDoubleClicked(TSharedPtr<FBlueprintSearchResult> Item);
	void OnSelectionChanged(TSharedPtr<FBlueprintSearchResult> Item, ESelectInfo::Type SelectInfo);
	void NavigateToResult(TSharedPtr<FBlueprintSearchResult> Result);

	// === KEYBOARD ===
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	virtual FReply OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	// === CATEGORY TABS ===
	TSharedRef<SWidget> BuildCategoryTabs();
	FReply OnCategoryClicked(ESearchCategory Category);
	FSlateColor GetCategoryColor(ESearchCategory Category) const;
	EVisibility GetCategoryUnderlineVisibility(ESearchCategory Category) const;
	bool DoesResultMatchCategory(const FBlueprintSearchResult& Result, ESearchCategory Category) const;

	// === SCOPE FILTERING ===
	TSharedRef<SWidget> BuildScopeSelector();
	TSharedRef<SWidget> GetScopeMenuContent();
	void OnScopeSelected(ESearchScope Scope);
	FText GetScopeDisplayText() const;
	bool DoesResultMatchScope(const FBlueprintSearchResult& Result, ESearchScope Scope) const;

	// === GRAPH PREVIEW ===
	TSharedRef<SWidget> BuildGraphPreview();
	void UpdateGraphPreview(TSharedPtr<FBlueprintSearchResult> Result);
	void ClearGraphPreview();
	void UpdateHeaderInfo(TSharedPtr<FBlueprintSearchResult> Result);

	// === ASSET INFO PREVIEW (DataTable, Struct, Enum - simple info with open button) ===
	void ShowAssetInfoPreview(TSharedPtr<FBlueprintSearchResult> Result);

	// === REFERENCES PANEL ===
	TSharedRef<SWidget> BuildReferencesPanel();
	void UpdateReferencesPanel(TSharedPtr<FBlueprintSearchResult> Result);
	void ClearReferencesPanel();
	TSharedRef<ITableRow> OnGenerateReferenceRow(TSharedPtr<FBlueprintReference> RefItem, const TSharedRef<STableViewBase>& OwnerTable);
	void OnReferenceSelectionChanged(TSharedPtr<FBlueprintReference> SelectedItem, ESelectInfo::Type SelectInfo);
	void OnReferenceDoubleClicked(TSharedPtr<FBlueprintReference> RefItem);
	void NavigateToReference(const FBlueprintReference& Reference);
	void UpdateReferencePreview(TSharedPtr<FBlueprintReference> RefItem);
	FReply OnToggleReferencesPanel();

	// === NAVIGATE BUTTON ===
	FReply OnNavigateClicked();
	bool CanNavigate() const;

	// === COLLAPSIBLE PANEL ===
	FReply OnCollapseToggle();
	const FSlateBrush* GetCollapseIcon() const;
	EVisibility GetResultsListVisibility() const;
	float GetResultsPanelWidth() const;

	// === TOOLS MENU ===
	TSharedRef<SWidget> BuildToolsButton();
	TSharedRef<SWidget> GetToolsMenuContent();
	void OnClearCache();
	void OnToggleGraphPreview();
	ECheckBoxState GetGraphPreviewCheckState() const;
	void OnToggleMapPreviews();
	bool AreMapPreviewsEnabled() const;
	EActiveTimerReturnType TrackDropdownAnchor(double InCurrentTime, float InDeltaTime);

	// === TYPE FILTERS ===
	TSharedRef<SWidget> BuildTypeFilterButton();
	TSharedRef<SWidget> GetTypeFilterMenuContent();
	void OnTypeFilterChanged(ESearchResultType Type, bool bEnabled);
	void OnSelectAllTypes();
	void OnDeselectAllTypes();
	FText GetActiveFiltersText() const;

	// === PIN/UNPIN ===
	FReply OnPinClicked();
	const FSlateBrush* GetPinIcon() const;
	FText GetPinTooltip() const;

	// === RATE BUTTON ===
	FReply OnRateClicked();

	// === HELPERS ===
	const FSlateBrush* GetIconForType(ESearchResultType Type) const;
	FSlateColor GetColorForType(ESearchResultType Type) const;
	FText GetTypeDisplayText(ESearchResultType Type) const;
	FText GetStatusText() const;
	FText GetResultCountText() const;
	void CloseWindow();

private:
	/** Standalone window instance */
	static TSharedPtr<SWindow> WindowInstance;
	static TWeakPtr<SGlobalSearchWindow> WidgetInstance;

	/** Dropdown mode instance */
	static TSharedPtr<SWindow> DropdownWindowInstance;
	static TWeakPtr<SGlobalSearchWindow> DropdownWidgetInstance;
	TWeakPtr<SWidget> DropdownAnchorWidget;
	TSharedPtr<FActiveTimerHandle> DropdownAnchorTimerHandle;

	/** Whether this instance is in dropdown mode */
	bool bIsDropdownMode = false;

	/** UI Elements */
	TSharedPtr<SSearchBox> SearchBox;
	TSharedPtr<SListView<TSharedPtr<FBlueprintSearchResult>>> ResultsListView;
	TSharedPtr<SBox> GraphPreviewBox;
	TSharedPtr<STextBlock> PreviewTitleText;
	TSharedPtr<SSplitter> MainSplitter;

	/** Data */
	TArray<TSharedPtr<FBlueprintSearchResult>> SearchResults;
	TArray<TSharedPtr<FBlueprintSearchResult>> FilteredResults;  // After category/scope filter
	TSharedPtr<FBlueprintSearchIndexer> Indexer;
	TSharedPtr<FLevelActorIndexer> ActorIndexer;
	FString CurrentSearchQuery;
	int32 SelectedIndex = -1;

	/** Current filters */
	ESearchCategory CurrentCategory = ESearchCategory::All;
	ESearchScope CurrentScope = ESearchScope::AllPlaces;
	TSet<ESearchResultType> ActiveTypeFilters;  // Type filters (Blueprint, Material, etc.)

	/** Pin state */
	bool bIsPinned = false;

	/** Window dragging state */
	TWeakPtr<SWindow> ParentWindow;
	bool bIsDragging = false;
	FVector2D DragStartMousePosition;
	FVector2D DragStartWindowPosition;

	/** Collapsible panel state */
	bool bResultsPanelCollapsed = false;

	/** Graph preview panel visibility (upper splitter panel) */
	bool bGraphPreviewVisible = true;

	/** Graph preview state */
	TWeakObjectPtr<UEdGraph> PreviewGraph;
	TWeakObjectPtr<UEdGraphNode> PreviewNode;
	TWeakObjectPtr<UBlueprint> PreviewBlueprint;

	/** Async loading handles for blueprint preview (non-blocking disk I/O) */
	TSharedPtr<FStreamableHandle> AsyncPreviewLoadHandle;
	TSharedPtr<FStreamableHandle> AsyncRefPreviewLoadHandle;

	/** Header widgets */
	TSharedPtr<STextBlock> CurrentBlueprintText;
	TSharedPtr<STextBlock> CurrentGraphText;

	/** References panel state */
	bool bReferencesPanelExpanded = false;
	bool bCurrentSelectionHasReferences = false;  // Track if current selection has references
	TArray<TSharedPtr<FBlueprintReference>> ReferencePtrs;
	TSharedPtr<FBlueprintReference> CurrentPreviewReference;
	TSharedPtr<SListView<TSharedPtr<FBlueprintReference>>> ReferencesListView;
	TSharedPtr<SBox> ReferencePreviewBox;
	TSharedPtr<SBox> ReferencesPanelBox;
	TSharedPtr<STextBlock> ReferencesCountText;

	/** Tools menu */
	TSharedPtr<SMenuAnchor> ToolsMenuAnchor;

	/** Scope selector menu */
	TSharedPtr<SMenuAnchor> ScopeMenuAnchor;

	/** Type filters menu */
	TSharedPtr<SMenuAnchor> TypeFilterMenuAnchor;

	/** Results panel container */
	TSharedPtr<SBox> ResultsPanelBox;

	// === TIMERS & DEBOUNCE ===
	/** Handle for the debounce timer (only active when search text changes) */
	TSharedPtr<FActiveTimerHandle> SearchDebounceTimerHandle;

	/** Handle for the indexing progress timer (only active during indexing) */
	TSharedPtr<FActiveTimerHandle> IndexingProgressTimerHandle;

	FString PendingSearchQuery;
	bool bSearchPending = false;
	bool bNavigateOnSearchComplete = false;
	uint64 SearchRequestGeneration = 0;
	static constexpr float SearchDebounceSeconds = 0.15f;
	static constexpr int32 MaxResults = 100;

	/** Start the debounce timer for search */
	void StartSearchDebounceTimer();

	/** Cancel the debounce timer */
	void CancelSearchDebounceTimer();

	/** Timer callback for debounced search */
	EActiveTimerReturnType OnSearchDebounceTimer(double InCurrentTime, float InDeltaTime);

	/** Start the indexing progress timer */
	void StartIndexingProgressTimer();

	/** Stop the indexing progress timer */
	void StopIndexingProgressTimer();

	/** Timer callback for indexing progress */
	EActiveTimerReturnType OnIndexingProgressTimer(double InCurrentTime, float InDeltaTime);
};

/**
 * Row widget for search results
 */
class SGlobalSearchResultRow : public STableRow<TSharedPtr<FBlueprintSearchResult>>
{
public:
	SLATE_BEGIN_ARGS(SGlobalSearchResultRow) {}
		SLATE_ARGUMENT(TSharedPtr<FBlueprintSearchResult>, Result)
		SLATE_ARGUMENT(const FSlateBrush*, Icon)
		SLATE_ARGUMENT(FSlateColor, IconColor)
		SLATE_ARGUMENT(FText, TypeText)
		SLATE_ARGUMENT(int32, ReferenceCount)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& InOwnerTable);

private:
	TSharedPtr<FBlueprintSearchResult> Result;
};
