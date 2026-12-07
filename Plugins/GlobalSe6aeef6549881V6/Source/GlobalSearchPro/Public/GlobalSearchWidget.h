// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"
#include "BlueprintSearchData.h"
#include "GlobalSearchProSettings.h"

class SEditableTextBox;
class SMenuAnchor;
class FBlueprintSearchIndexer;
class SSearchResultItem;

DECLARE_DELEGATE_OneParam(FOnNavigateToReference, const FBlueprintReference&);

/**
 * Filter category for grouping related asset types
 * Named with GSP prefix to avoid conflict with Unreal's FFilterCategory in FilterBase.h
 */
struct FGSPFilterCategory
{
	FText Name;
	TArray<ESearchResultType> Types;
	bool bIsExpanded = true;

	FGSPFilterCategory() = default;
	FGSPFilterCategory(const FText& InName, TArray<ESearchResultType> InTypes, bool bExpanded = true)
		: Name(InName), Types(MoveTemp(InTypes)), bIsExpanded(bExpanded) {}
};

/**
 * Integrated search widget that lives in the toolbar
 */
class SGlobalSearchWidget : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SGlobalSearchWidget)
		: _Location(ESearchBarLocation::LevelEditor)
	{}
		SLATE_ARGUMENT(ESearchBarLocation, Location)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual ~SGlobalSearchWidget();

	/** Check if a screen position is inside any active search widget */
	static bool IsPointInsideAnySearchWidget(const FVector2D& ScreenPosition);

	/** Reopen the dropdown with the given search text (called after auto-close when clicking search bar) */
	static void ReopenDropdownWithText(const FString& SearchText);

private:
	/** Register this widget instance for focus tracking */
	void RegisterInstance();

	/** Unregister this widget instance */
	void UnregisterInstance();

	/** Active widget instances (raw pointers - registered in Construct, unregistered in destructor) */
	static TArray<SGlobalSearchWidget*> ActiveWidgets;

	/** Handle search text changed */
	void OnSearchTextChanged(const FText& InText);

	/** Handle search text committed (Enter pressed) */
	void OnSearchTextCommitted(const FText& InText, ETextCommit::Type CommitType);

	/** Generate a row widget for search results */
	TSharedRef<ITableRow> OnGenerateRow(TSharedPtr<FBlueprintSearchResult> Item, const TSharedRef<STableViewBase>& OwnerTable);

	/** Handle item click */
	void OnItemClicked(TSharedPtr<FBlueprintSearchResult> Item);

	/** Navigate to the selected search result */
	void NavigateToResult(TSharedPtr<FBlueprintSearchResult> Result);

	/** Get icon for result type */
	const FSlateBrush* GetIconForType(ESearchResultType Type) const;

	/** Get color for result type */
	FSlateColor GetColorForType(ESearchResultType Type) const;

	/** Get display text for result type */
	FText GetTypeDisplayText(ESearchResultType Type) const;

	/** Update search results */
	void UpdateSearchResults();

	/** Timer callback to update indexing progress */
	EActiveTimerReturnType UpdateIndexingProgress(double InCurrentTime, float InDeltaTime);

	/** Get the menu content (dropdown) */
	TSharedRef<SWidget> GetMenuContent();

	/** Get hint text based on indexing state */
	FText GetHintText() const;

	/** Handle focus received */
	virtual FReply OnFocusReceived(const FGeometry& MyGeometry, const FFocusEvent& InFocusEvent) override;

	/** Show references window for a result */
	void ShowReferencesWindow(TSharedPtr<FBlueprintSearchResult> Result);

	/** Navigate to a specific reference (public for helper widget) */
	void NavigateToReference(const FBlueprintReference& Reference);

	/** Get the filter menu content (dropdown with checkboxes) */
	TSharedRef<SWidget> GetFilterMenuContent();

	/** Handle filter checkbox toggled */
	void OnFilterToggled(ECheckBoxState NewState, ESearchResultType Type);

	/** Handle select/deselect all filters */
	FReply OnToggleAllFilters();

	/** Check if all filters are currently active */
	bool AreAllFiltersActive() const;

	/** Check if a filter is currently active */
	ECheckBoxState IsFilterActive(ESearchResultType Type) const;

	/** Create a filter checkbox widget */
	TSharedRef<SWidget> MakeFilterCheckbox(ESearchResultType Type, const FText& Label);

	/** Handle filter menu open/close state changes */
	void OnFilterMenuOpenChanged(bool bIsOpen);

	/** Handle results menu open/close state changes */
	void OnResultsMenuOpenChanged(bool bIsOpen);

	/** Get compact filter header text (shows how many filters are active) */
	FText GetFilterHeaderText() const;

	/** Toggle filters expanded/collapsed */
	FReply OnToggleFiltersExpanded();

	// === FILTER CATEGORIES ===

	/** Initialize filter categories */
	void InitializeFilterCategories();

	/** Build a category row for the filter menu */
	TSharedRef<SWidget> BuildFilterCategoryRow(int32 CategoryIndex);

	/** Toggle category expansion state */
	void OnCategoryToggleExpanded(int32 CategoryIndex);

	/** Check if all types in a category are active */
	bool AreCategoryFiltersActive(int32 CategoryIndex) const;

	/** Toggle all filters in a category */
	void OnCategoryToggleAll(int32 CategoryIndex);

	/** Get count of active filters in a category */
	int32 GetActiveCategoryFilterCount(int32 CategoryIndex) const;

	// === SEARCH HISTORY ===

	/** Add a search query to history */
	void AddToSearchHistory(const FString& Query);

	/** Get search history content widget */
	TSharedRef<SWidget> GetSearchHistoryContent();

	/** Handle history item clicked */
	void OnHistoryItemClicked(const FString& Query);

	/** Clear all search history */
	void ClearSearchHistory();

	/** Load search history from settings */
	void LoadSearchHistory();

	/** Save search history to settings */
	void SaveSearchHistory();

	// === AUTOCOMPLETE ===

	/** Get autocomplete suggestions content widget */
	TSharedRef<SWidget> GetAutocompleteSuggestionsContent();

	/** Handle autocomplete suggestion selected */
	void OnAutocompleteSuggestionSelected(const FString& Suggestion);

	/** Update autocomplete suggestions based on current input */
	void UpdateAutocompleteSuggestions();

private:
	/** Search text box */
	TSharedPtr<SSearchBox> SearchBox;

	/** Menu anchor for dropdown */
	TSharedPtr<SMenuAnchor> MenuAnchor;

	/** List view for search results */
	TSharedPtr<SListView<TSharedPtr<FBlueprintSearchResult>>> ResultsListView;

	/** Current search results */
	TArray<TSharedPtr<FBlueprintSearchResult>> SearchResults;

	/** The indexer instance */
	TSharedPtr<FBlueprintSearchIndexer> Indexer;

	/** Current search query */
	FString CurrentSearchQuery;

	/** Location of this widget (for visibility control) */
	ESearchBarLocation Location;

	/** Cached hint text that we update explicitly from timer */
	FText CachedHintText;

	/** Menu anchor for filter dropdown */
	TSharedPtr<SMenuAnchor> FilterMenuAnchor;

	/** Active type filters (empty = all types enabled) */
	TSet<ESearchResultType> ActiveFilters;

	/** Track if the filter menu is currently open (to prevent auto-close on checkbox clicks) */
	bool bFilterMenuOpen = false;

	/** Track if the results menu is currently open (to prevent auto-close when opening filters) */
	bool bResultsMenuOpen = false;

	/** Track if the filters section is expanded (for compact filters inside results panel) */
	bool bFiltersExpanded = false;

	// === DEBOUNCE SYSTEM ===

	/** Pending search query (set when text changes, cleared when search executes) */
	FString PendingSearchQuery;

	/** Is there a pending search waiting for debounce? */
	bool bSearchPending = false;

	/** Is a search currently in progress? */
	bool bSearchInProgress = false;

	/** Time when the last text change occurred */
	double LastSearchChangeTime = 0.0;

	/** Debounce delay in seconds (search executes after this delay of no typing) */
	static constexpr double SearchDebounceSeconds = 0.18;

	/** Max results to show during typing (lower for responsiveness) */
	static constexpr int32 MaxResultsDuringTyping = 100;

	/** Max results to show after debounce completes (can be higher) */
	static constexpr int32 MaxResultsAfterDebounce = 300;

	/** Total results found (before limit) */
	int32 TotalResultsFound = 0;

	/** Execute the actual search (called after debounce) */
	void ExecuteSearch();

	/** Execute search asynchronously (non-blocking) */
	void ExecuteSearchAsync();

	/** Handle async search completion (called on Game Thread) */
	void OnAsyncSearchComplete(TArray<FBlueprintSearchResult> Results, FString Query, uint64 RequestGeneration);

	// === ASYNC SEARCH TRACKING ===

	/** Query that the current async task is searching for (to detect if it's stale) */
	FString CurrentAsyncSearchQuery;

	/** Monotonic request generation used to discard callbacks from older searches. */
	uint64 SearchRequestGeneration = 0;

	// === MEMORY MANAGEMENT ===

	/** Count of searches performed (for periodic cleanup) */
	int32 SearchCount = 0;

	/** Perform aggressive memory cleanup */
	void PerformMemoryCleanup();

	// === MENU CONTENT CACHING (prevents memory leaks) ===

	/** Cached menu content widget (only rebuild when results change) */
	TSharedPtr<SWidget> CachedMenuContent;

	/** Flag to force menu content rebuild */
	bool bNeedsMenuRebuild = true;

	/** Invalidate menu cache (call when results change) */
	void InvalidateMenuCache() { bNeedsMenuRebuild = true; }

	// === FILTER CATEGORIES ===

	/** Filter categories for organized display */
	TArray<FGSPFilterCategory> FilterCategories;

	/** Cached filter menu content widget (only rebuild when needed) */
	TSharedPtr<SWidget> CachedFilterMenuContent;

	/** Flag to force filter menu rebuild */
	bool bNeedsFilterMenuRebuild = true;

	/** Invalidate filter menu cache */
	void InvalidateFilterMenuCache() { bNeedsFilterMenuRebuild = true; }

	// === SEARCH HISTORY ===

	/** Search history (most recent first) */
	TArray<FString> SearchHistory;

	/** Maximum history entries to keep */
	static constexpr int32 MaxHistorySize = 20;

	// === AUTOCOMPLETE ===

	/** Current autocomplete suggestions */
	TArray<FString> AutocompleteSuggestions;

	/** Menu anchor for autocomplete dropdown */
	TSharedPtr<SMenuAnchor> AutocompleteMenuAnchor;

	/** Maximum autocomplete suggestions to show */
	static constexpr int32 MaxAutocompleteSuggestions = 8;
};


/**
 * Widget for individual search result row
 */
class SSearchResultItem : public STableRow<TSharedPtr<FBlueprintSearchResult>>
{
public:
	SLATE_BEGIN_ARGS(SSearchResultItem) {}
		SLATE_ARGUMENT(TSharedPtr<FBlueprintSearchResult>, Result)
		SLATE_ARGUMENT(const FSlateBrush*, Icon)
		SLATE_ARGUMENT(FSlateColor, IconColor)
		SLATE_ARGUMENT(FText, TypeText)
		SLATE_EVENT(FSimpleDelegate, OnShowReferences)
		SLATE_EVENT(FOnNavigateToReference, OnNavigateToReference)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& InOwnerTable);
	virtual ~SSearchResultItem();

	/** Override to add context menu */
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;

private:
	/** Handle reference badge clicked */
	FReply OnReferenceBadgeClicked();

	/** Build context menu */
	TSharedPtr<SWidget> BuildContextMenu();

	/** Get references dropdown content */
	TSharedRef<SWidget> GetReferencesMenuContent();

	/** Handle reference item double-clicked in dropdown */
	void OnReferenceItemDoubleClicked(TSharedPtr<FBlueprintReference> RefItem);

	/** Generate row for reference in dropdown */
	TSharedRef<ITableRow> OnGenerateReferenceRow(TSharedPtr<FBlueprintReference> RefItem, const TSharedRef<STableViewBase>& OwnerTable);

	/** Handle selection changed in references list */
	void OnReferenceSelectionChanged(TSharedPtr<FBlueprintReference> SelectedItem, ESelectInfo::Type SelectInfo);

private:
	TSharedPtr<FBlueprintSearchResult> Result;
	FSimpleDelegate OnShowReferences;
	FOnNavigateToReference OnNavigateToReference;
	TSharedPtr<SMenuAnchor> ReferencesMenuAnchor;
	TArray<TSharedPtr<FBlueprintReference>> ReferencePtrs;

	// Currently selected/hovered reference for preview
	TSharedPtr<FBlueprintReference> CurrentPreviewReference;

	// Widget that shows the graph preview (SBox so we can update its content)
	TSharedPtr<SBox> GraphPreviewWidget;

	// Track if the references menu is currently open
	bool bReferencesMenuOpen = false;

	// Handle menu open/close state changes
	void OnReferencesMenuOpenChanged(bool bIsOpen);

	// === MENU CONTENT CACHING (prevents memory leaks) ===

	/** Cached references menu content widget (only rebuild when needed) */
	TSharedPtr<SWidget> CachedReferencesMenuContent;

	/** Flag to force references menu content rebuild */
	bool bNeedsReferencesMenuRebuild = true;

	/** Invalidate references menu cache (call when references change) */
	void InvalidateReferencesMenuCache() { bNeedsReferencesMenuRebuild = true; }
};
