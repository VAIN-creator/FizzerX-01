// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HAL/ThreadSafeBool.h"
#include "Async/Future.h"
#include "IO/IoHash.h"
#include "BlueprintSearchData.h"

class UBlueprint;
class UEdGraph;
class FAssetRegistryModule;
class IAssetRegistry;
class FAsyncBlueprintIndexer;
class FObjectPostSaveContext;
class FInvertedSearchIndex;
struct FAssetData;

/**
 * Indexer that scans all blueprints in the project and builds a searchable database
 * NOW FULLY ASYNCHRONOUS - runs indexing in background thread
 * Uses an inverted index for fast exact/prefix lookups with bounded fuzzy matching
 */
class FBlueprintSearchIndexer : public TSharedFromThis<FBlueprintSearchIndexer>
{
public:
	FBlueprintSearchIndexer();
	virtual ~FBlueprintSearchIndexer();

	/** Shutdown the indexer and clean up delegates - call this before destruction */
	void Shutdown();

	/** Start indexing all blueprints (ASYNC - runs in background thread) */
	void StartIndexing();

	/** Search for elements matching the query using the inverted index */
	TArray<FBlueprintSearchResult> Search(const FString& Query, int32 MaxResults = 50, const TSet<ESearchResultType>* TypeFilters = nullptr);

	/** Search with fuzzy matching enabled (tolerates typos) */
	TArray<FBlueprintSearchResult> SearchWithFuzzy(const FString& Query, int32 MaxResults = 50, const TSet<ESearchResultType>* TypeFilters = nullptr, float FuzzyThreshold = 0.6f);

	/** Get an owned snapshot of all results. Prefer Search() for normal UI queries. */
	TArray<FBlueprintSearchResult> GetResults() const;

	/** Get the current result count under the results read lock. */
	int32 GetResultCount() const;

	/** Check if indexing is complete */
	bool IsIndexingComplete() const;

	/** Check if currently resolving cross-blueprint references */
	bool IsResolvingReferences() const;

	/** Check if currently saving cache */
	bool IsSavingCache() const;

	/** Check if currently loading cache */
	bool IsLoadingCache() const;

	/** Check if cache load failed */
	bool HasCacheLoadError() const;

	/** Get cache load error message */
	FString GetCacheLoadErrorMessage() const;

	/** Get deferred references count */
	int32 GetDeferredReferencesCount() const;

	/** Get indexing progress (0.0 to 1.0) */
	float GetIndexingProgress() const;

	/** Get total number of blueprints to index */
	int32 GetTotalBlueprintsCount() const;

	/** Get current indexed count */
	int32 GetIndexedCount() const;

	/** Handle asset added event */
	void OnAssetAdded(const FAssetData& AssetData);

	/** Handle asset removed event */
	void OnAssetRemoved(const FAssetData& AssetData);

	/** Handle asset renamed event */
	void OnAssetRenamed(const FAssetData& AssetData, const FString& OldPath);

	/** Handle asset updated/saved event */
	void OnAssetUpdated(const FAssetData& AssetData);

	/** Handle package saved event (fires AFTER save completes) */
	void OnPackageSaved(const FString& PackageFileName, UPackage* Package, FObjectPostSaveContext ObjectSaveContext);

	/** Get the cache file path */
	static FString GetCacheFilePath();

	/** Force a complete re-indexation - deletes cache and starts fresh */
	void ForceReindex();

	/**
	 * Prepare for a Blueprint restore operation.
	 * Call this BEFORE restoring a Blueprint to clean up the index.
	 * @param BlueprintPath - The path of the Blueprint being restored
	 */
	void PrepareForBlueprintRestore(const FString& BlueprintPath);

	/**
	 * Cleanup any entries with invalid references.
	 * Call this after Blueprint operations that may invalidate object pointers.
	 */
	void CleanupInvalidEntries();

	/**
	 * Cleanup invalid entries if enough time has passed (rate-limited).
	 * Safe to call frequently - will only actually cleanup every 5 seconds max.
	 * Called automatically on package saves.
	 */
	void CleanupInvalidEntriesIfNeeded();

	//========================================================================
	// PIE (Play-In-Editor) Pause System
	//========================================================================

	/** Check if indexing is paused (e.g., during PIE) */
	bool IsIndexingPaused() const { return bIsIndexingPaused; }

	/** Pause background indexing (called when PIE starts) */
	void PauseIndexing();

	/** Resume background indexing (called when PIE ends) */
	void ResumeIndexing();

	//========================================================================
	// Inverted Index Access
	//========================================================================

	/** Get the inverted search index (for advanced queries) */
	FInvertedSearchIndex* GetInvertedIndex() const { return InvertedIndex.Get(); }

	/** Check if the inverted index is built and ready */
	bool IsInvertedIndexReady() const;

	/** Rebuild the inverted index from current results */
	void RebuildInvertedIndex();

	/** Mark inverted index as dirty (needs rebuild) - called when results change */
	void MarkInvertedIndexDirty();

	/** Mark a specific asset as needing inverted index update (incremental) */
	void MarkInvertedIndexDirtyForAsset(const FString& AssetPath);

	//========================================================================
	// Autocomplete
	//========================================================================

	/** Get autocomplete suggestions for a prefix */
	TArray<FString> GetAutocompleteSuggestions(const FString& Prefix, int32 MaxSuggestions = 8) const;

private:
	/** Refresh the package roots used by the current indexing run */
	void RefreshIndexingScope();

	/** Check a package/object path against the active indexing roots */
	bool IsPathInIndexingScope(const FString& PackagePath) const;

	/** Called when indexing progresses (from worker thread) */
	void OnIndexingProgress(int32 Current, int32 Total);

	/** Called when indexing completes (from worker thread) */
	void OnIndexingComplete();

	/** Called after a saved asset's replacement results have reached the results array. */
	void OnAssetReindexed(const FString& AssetPath);

	/** Calculate match score for a search result */
	float CalculateScore(const FBlueprintSearchResult& Result, const FString& Query) const;

	/** Request a debounced cache save (won't save if already pending) */
	void RequestDebouncedCacheSave();

	/** Timer callback to actually save the cache after debounce period */
	void DebouncedCacheSaveCallback();

	/** Process assets queued by OnPackageSaved after the save callback has returned. */
	void ProcessPendingSavedAssets();

	/** Timer callback to rebuild inverted index in background after debounce period */
	void DebouncedInvertedIndexRebuildCallback();

	/** Asset Registry completion callback used when StartIndexing is requested early. */
	void OnAssetRegistryFilesLoaded();

	void ClearOwnedTimers();
	void WaitForInvertedIndexRebuild();

	/** Build and maintain the package SavedHash fingerprint represented by the cache. */
	void InitializeAssetStateFingerprint(const TArray<FAssetData>& Assets);
	void TrackSavedAssetState(const FAssetData& AssetData, const FIoHash& SavedHash, int64 DiskSize);
	void RemoveTrackedAssetState(const FString& ObjectPath);
	void RenameTrackedAssetState(const FString& OldObjectPath, const FAssetData& NewAssetData);
	void RefreshTrackedPackageState(FName PackageName, const FIoHash* SavedHashOverride = nullptr, int64 DiskSizeOverride = -1);
	void PublishAssetStateFingerprint(bool bQueueOnIndexerPipe);
	static FIoHash BuildPackageStateHash(FName PackageName, const FIoHash& SavedHash, int64 DiskSize);
	static void XorHash(FIoHash& InOutAggregate, const FIoHash& Value);

	//========================================================================
	// PIE Event Handlers
	//========================================================================

	/** Called before PIE starts */
	void OnPreBeginPIE(bool bIsSimulating);

	/** Called when PIE ends */
	void OnEndPIE(bool bIsSimulating);

private:
	/** Async worker thread for indexing (RUNS IN BACKGROUND!) */
	TSharedPtr<FAsyncBlueprintIndexer> AsyncIndexer;

	/** Inverted search index for exact, prefix and bounded fuzzy lookups */
	TUniquePtr<FInvertedSearchIndex> InvertedIndex;

	/** Package roots captured for the current indexing run (/Game plus selected plugin paths) */
	TArray<FString> ActiveIndexingPackagePaths;

	/** Stable hash of ActiveIndexingPackagePaths stored in the disk cache header */
	uint32 ActiveIndexingScopeHash;

	/** Incrementally maintained package state represented by the current Results array. */
	TMap<FName, FName> TrackedAssetPackages;
	TMap<FName, int32> TrackedPackageAssetCounts;
	TMap<FName, FIoHash> TrackedPackageStateHashes;
	FIoHash ActiveAssetStateHash;

	/** Mutex to protect inverted index during concurrent access */
	mutable FCriticalSection InvertedIndexMutex;

	/** Flag indicating if inverted index needs to be rebuilt */
	FThreadSafeBool bInvertedIndexDirty;

	/** Flag indicating if inverted index is currently being rebuilt in background */
	FThreadSafeBool bRebuildingInvertedIndex;

	/** Initial extraction and the first searchable inverted index are both ready. */
	FThreadSafeBool bSearchIndexReady;

	/** Future for the inverted index rebuild async task (for waiting on shutdown) */
	TFuture<void> InvertedIndexRebuildFuture;

	/** Debounce timer for inverted index rebuild (prevents rebuild spam) */
	FTimerHandle InvertedIndexRebuildTimer;

	/** Set of asset paths pending incremental update (instead of full rebuild) */
	TSet<FString> PendingInvertedIndexUpdates;
	FCriticalSection PendingUpdatesMutex;

	/** Update inverted index for a single asset (incremental, much faster than full rebuild) */
	void UpdateInvertedIndexForAsset(const FString& AssetPath);
	void UpdateInvertedIndexForAssets(const TSet<FString>& AssetPaths);

	/** Current progress (atomic, updated by worker thread) */
	TAtomic<int32> CurrentProgress;
	TAtomic<int32> TotalProgress;

	/** Has shutdown been called (thread-safe for async task checking) */
	FThreadSafeBool bHasShutdown;

	/** Is indexing currently paused (e.g., during PIE) */
	bool bIsIndexingPaused;

	/** Last search query for caching */
	FString LastSearchQuery;

	/** Asset Registry reference for event listening */
	IAssetRegistry* AssetRegistry;

	/** Delegate handles for asset registry events */
	FDelegateHandle OnAssetAddedHandle;
	FDelegateHandle OnAssetRemovedHandle;
	FDelegateHandle OnAssetRenamedHandle;
	FDelegateHandle OnAssetUpdatedHandle;
	FDelegateHandle OnFilesLoadedHandle;
	FDelegateHandle OnPackageSavedHandle;

	/** Delegate handles for PIE events */
	FDelegateHandle PreBeginPIEHandle;
	FDelegateHandle EndPIEHandle;

	/** Timestamp when indexing completed (to ignore spurious OnAssetUpdated events) */
	double IndexingCompletedTime;

	/** Debounce timer for cache saves (prevents save spam during bulk asset updates) */
	FTimerHandle DebouncedCacheSaveTimer;

	/** Timestamp of last asset change (for debouncing) */
	double LastAssetChangeTime;

	/** Saved assets waiting for the post-save debounce. Keeping a weak object lets
	 *  Blueprints that are still open avoid an unnecessary async reload/handle. */
	TMap<FString, TWeakObjectPtr<UObject>> PendingSavedAssets;
	FTimerHandle SavedAssetReindexTimer;
};
