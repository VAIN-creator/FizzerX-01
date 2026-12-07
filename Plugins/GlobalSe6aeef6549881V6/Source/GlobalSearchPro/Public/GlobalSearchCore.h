// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "BlueprintSearchData.h"
#include "Styling/SlateColor.h"

class FBlueprintSearchIndexer;
class UBlueprint;
class UEdGraph;
class UEdGraphNode;

/**
 * Core search functionality shared between GlobalSearchWindow and GlobalSearchWidget.
 * This class centralizes all search logic to ensure consistency between different UI implementations.
 */
class GLOBALSEARCHPRO_API FGlobalSearchCore
{
public:
	//========================================================================
	// Singleton Access
	//========================================================================

	/** Get the singleton instance */
	static FGlobalSearchCore& Get();

	//========================================================================
	// Filter Types
	//========================================================================

	/**
	 * Get the authoritative set of result types currently produced by an indexer.
	 * Enum values without a producer are deliberately omitted from the UI.
	 */
	static const TArray<ESearchResultType>& GetAllFilterTypes();

	/** Initialize all filters as active */
	static void InitializeAllFiltersActive(TSet<ESearchResultType>& OutFilters);

	/** Check if all filters are active */
	static bool AreAllFiltersActive(const TSet<ESearchResultType>& ActiveFilters);

	//========================================================================
	// Type Display Helpers
	//========================================================================

	/** Get the icon brush for a result type */
	const FSlateBrush* GetIconForType(ESearchResultType Type) const;

	/** Get the color for a result type */
	FSlateColor GetColorForType(ESearchResultType Type) const;

	/** Get the display text for a result type */
	FText GetTypeDisplayText(ESearchResultType Type) const;

	//========================================================================
	// Search Execution
	//========================================================================

	/**
	 * Execute a search query with filters.
	 * @param Indexer - The indexer to search in
	 * @param Query - The search query string
	 * @param MaxResults - Maximum number of results to return
	 * @param ActiveFilters - Set of active type filters (nullptr = all types)
	 * @return Array of search results
	 */
	TArray<FBlueprintSearchResult> ExecuteSearch(
		TSharedPtr<FBlueprintSearchIndexer> Indexer,
		const FString& Query,
		int32 MaxResults,
		const TSet<ESearchResultType>* ActiveFilters = nullptr
	);

	//========================================================================
	// Navigation
	//========================================================================

	/** Navigate to a search result (opens blueprint/asset and focuses on the element) */
	void NavigateToResult(TSharedPtr<FBlueprintSearchResult> Result);

	/** Navigate to a specific reference */
	void NavigateToReference(const FBlueprintReference& Reference);

	/** Resolve a graph from its live pointer, persistent name and/or target node GUID. */
	UEdGraph* ResolveGraph(UBlueprint* Blueprint, UEdGraph* PreferredGraph, const FString& GraphName, const FGuid& NodeGuid) const;

	/** Resolve a node by GUID within a graph. */
	UEdGraphNode* ResolveNode(UEdGraph* Graph, const FGuid& NodeGuid) const;

private:
	FGlobalSearchCore() = default;
	~FGlobalSearchCore() = default;

	// Non-copyable
	FGlobalSearchCore(const FGlobalSearchCore&) = delete;
	FGlobalSearchCore& operator=(const FGlobalSearchCore&) = delete;
};
