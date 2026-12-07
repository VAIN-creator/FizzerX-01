// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "BlueprintSearchData.h"

DECLARE_LOG_CATEGORY_EXTERN(LogGlobalSearchIndex, Log, All);

/**
 * SIMPLIFIED Inverted search index for fast lookups
 *
 * DESIGN PHILOSOPHY:
 * - Minimal memory footprint (~50-100MB instead of ~1GB+)
 * - Word → int32 indices (NOT string keys)
 * - NO pre-computed n-grams (fuzzy search uses Levenshtein on-demand)
 * - NO trie (autocomplete uses sorted array + binary search)
 * - Fuzzy matching applied ONLY to top candidates (fast)
 */
class GLOBALSEARCHPRO_API FInvertedSearchIndex
{
public:
	FInvertedSearchIndex();
	~FInvertedSearchIndex();

	//========================================================================
	// Index Building
	//========================================================================

	/**
	 * Build the inverted index from search results (PARALLEL)
	 * @param Results Array of search results to index
	 */
	void BuildIndex(const TArray<FBlueprintSearchResult>& Results);

	/**
	 * Add a single result to the index
	 * @param Result Search result to add
	 * @param ResultIndex Index in the source results array
	 */
	void AddResult(const FBlueprintSearchResult& Result, int32 ResultIndex);

	/** Add several results and rebuild the sorted vocabulary at most once. */
	void AddResults(const TArray<FBlueprintSearchResult>& Results, const TArray<int32>& ResultIndices);

	/**
	 * Remove all results matching a blueprint path
	 * @param BlueprintPath Path of the blueprint to remove
	 * @param Results Source results array (needed to find indices)
	 */
	void RemoveResultsByBlueprintPath(const FString& BlueprintPath, const TArray<FBlueprintSearchResult>& Results);
	/** Remove a precomputed set of result indices with one vocabulary pass. */
	void RemoveResultsByIndices(const TSet<int32>& IndicesToRemove);

	/**
	 * Clear the entire index
	 */
	void ClearIndex();

	//========================================================================
	// Search Operations
	//========================================================================

	/**
	 * Search the index for results matching the query
	 * @param Query Search query string
	 * @param SourceResults Original results array (for retrieving full data)
	 * @param MaxResults Maximum number of results to return (0 = unlimited)
	 * @return Array of indices into SourceResults, sorted by relevance
	 */
	TArray<int32> Search(const FString& Query, const TArray<FBlueprintSearchResult>& SourceResults, int32 MaxResults = 100, const TSet<ESearchResultType>* TypeFilters = nullptr) const;

	/**
	 * Search with fuzzy matching (Levenshtein on top candidates)
	 * @param Query Search query string
	 * @param SourceResults Original results array
	 * @param MaxResults Maximum number of results
	 * @param FuzzyThreshold Similarity threshold (0.0-1.0, default 0.6)
	 * @return Array of indices sorted by relevance
	 */
	TArray<int32> SearchWithFuzzy(const FString& Query, const TArray<FBlueprintSearchResult>& SourceResults, int32 MaxResults = 100, float FuzzyThreshold = 0.6f) const;

	//========================================================================
	// Autocomplete
	//========================================================================

	/**
	 * Get autocomplete suggestions for a prefix (binary search, no trie)
	 * @param Prefix Prefix to search for
	 * @param MaxResults Maximum number of results to return
	 * @return Array of suggested words
	 */
	TArray<FString> GetAutocompleteSuggestions(const FString& Prefix, int32 MaxResults = 8) const;

	//========================================================================
	// Statistics
	//========================================================================

	/** Get the number of indexed words */
	int32 GetWordCount() const { return WordToIndices.Num(); }

	/** Check if the index is built */
	bool IsIndexBuilt() const { return bIndexBuilt; }

	/** Get approximate memory usage in bytes */
	int64 GetMemoryUsage() const;

	//========================================================================
	// Serialization
	//========================================================================

	/** Serialize the index to archive */
	void Serialize(FArchive& Ar);

private:
	//========================================================================
	// Tokenization
	//========================================================================

	/** Tokenize a result into searchable words */
	TSet<FString> TokenizeResult(const FBlueprintSearchResult& Result) const;

	/** Tokenize a string into searchable words */
	TSet<FString> TokenizeString(const FString& Input) const;

	/** Tokenize a string preserving word order (for compound token generation) */
	TArray<FString> TokenizeStringOrdered(const FString& Input) const;

	/** Check if a word should be indexed */
	bool ShouldIndexWord(const FString& Word) const;

	//========================================================================
	// Fuzzy Matching (On-Demand)
	//========================================================================

	/**
	 * Calculate Levenshtein distance between two strings
	 * @return Edit distance (lower = more similar)
	 */
	static int32 LevenshteinDistance(const FString& A, const FString& B);

	/**
	 * Calculate similarity score (0.0 to 1.0) based on Levenshtein distance
	 */
	static float LevenshteinSimilarity(const FString& A, const FString& B);

	//========================================================================
	// Scoring
	//========================================================================

	/** Calculate relevance score for a result match */
	float CalculateRelevanceScore(const FBlueprintSearchResult& Result, const TSet<FString>& QueryWords, const FString& OriginalQuery) const;

	/** Append exact and prefix matches using the sorted vocabulary range. */
	void AppendTermMatches(const FString& Term, TSet<int32>& OutIndices) const;

	//========================================================================
	// Data Structures (MINIMAL!)
	//========================================================================

	/** Word → result indices (THE CORE INDEX) */
	TMap<FString, TArray<int32>> WordToIndices;

	/** Sorted words for autocomplete (binary search) */
	TArray<FString> SortedWords;

	/** Stop words that should not be indexed */
	static const TSet<FString> StopWords;

	/** Flag indicating if index is built */
	bool bIndexBuilt;
};
