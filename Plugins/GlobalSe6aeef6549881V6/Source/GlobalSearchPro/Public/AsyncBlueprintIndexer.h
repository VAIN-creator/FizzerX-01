// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Tasks/Task.h"
#include "Tasks/Pipe.h"
#include "HAL/ThreadSafeBool.h"
#include "Templates/Function.h"
#include "Containers/Ticker.h"
#include "BlueprintSearchData.h"
#include "Engine/StreamableManager.h"

class UBlueprint;
class UEdGraph;
struct FAssetData;
struct FStreamableHandle;
class FInvertedSearchIndex;

/**
 * Progress callback delegate - called on Game Thread
 */
DECLARE_DELEGATE_TwoParams(FOnIndexingProgress, int32 /*Current*/, int32 /*Total*/);
DECLARE_DELEGATE(FOnIndexingComplete);
DECLARE_DELEGATE_OneParam(FOnAssetReindexed, const FString& /*AssetPath*/);

/**
 * Async blueprint indexer using manual graph traversal
 * Extracts functions, variables, events, nodes, and REFERENCES directly from blueprint graphs
 * Uses FPipe for thread-safe sequential access to the index
 *
 * PARALLEL ARCHITECTURE:
 * - Uses 5 worker threads for parallel indexing
 * - Assets are partitioned among workers for parallel extraction
 * - Results are merged thread-safely after all workers complete
 */
class FAsyncBlueprintIndexer : public TSharedFromThis<FAsyncBlueprintIndexer>
{
public:
	/** Number of parallel workers for indexing (0 = use old sequential method) */
	static constexpr int32 NUM_WORKERS = 5;

	FAsyncBlueprintIndexer();
	~FAsyncBlueprintIndexer();

	/** Cancel current work, unbind callbacks and wait for owned background tasks. */
	void Shutdown();

	/** Start indexing all blueprints in the project */
	void StartIndexing(const TArray<FAssetData>& Assets);

	/** Reset indexing state for force reindex (allows StartIndexing to run even if in progress) */
	void ResetForForceReindex();

	/** Pause/resume scheduling. Already-dispatched async loads are allowed to finish safely. */
	void SetPaused(bool bPaused) { bIndexingPaused = bPaused; }

	/** Set the InvertedIndex to load from cache (call before StartIndexing) */
	void SetInvertedIndexForCacheLoad(FInvertedSearchIndex* InIndex) { InvertedIndexForCacheLoad = InIndex; }

	/** Set the indexing-scope hash used to validate and write disk caches */
	void SetIndexingScopeHash(uint32 InScopeHash) { IndexingScopeHash = InScopeHash; }

	/** Set the package-state fingerprint before a new indexing run starts. */
	void SetAssetStateFingerprint(const FIoHash& InStateHash, int32 InPackageCount);

	/** Queue a fingerprint update behind prior result mutations on the indexer pipe. */
	void QueueAssetStateFingerprintUpdate(const FIoHash& InStateHash, int32 InPackageCount);

	/**
	 * Execute a reader while holding the results read lock.
	 * The supplied array reference is only valid for the duration of Reader and
	 * must never be stored by the caller.
	 */
	void ReadResults(TFunctionRef<void(const TArray<FBlueprintSearchResult>&)> Reader) const;

	/** Get an owned snapshot of the current results (thread-safe, potentially expensive). */
	TArray<FBlueprintSearchResult> GetResultsSnapshot() const;

	/** Get result count without locking (thread-safe, lock-free) - USE THIS FOR UI */
	int32 GetResultCount() const { return CachedResultCount.Load(); }

	/** Check if indexing is complete (thread-safe) */
	bool IsIndexingComplete() const { return bIndexingComplete; }

	/** Check if currently resolving references (thread-safe) */
	bool IsResolvingReferences() const { return bResolvingReferences; }

	/** Check if currently saving cache (thread-safe) */
	bool IsSavingCache() const { return bSavingCache; }

	/** Check if currently loading cache (thread-safe) */
	bool IsLoadingCache() const { return bLoadingCache; }

	/** Set loading cache flag (for early UI feedback) */
	void SetLoadingCache(bool bInLoadingCache) { bLoadingCache = bInLoadingCache; }

	/** Check if cache load failed (thread-safe) */
	bool HasCacheLoadError() const { return bCacheLoadFailed; }

	/** Get cache load error message (thread-safe) */
	FString GetCacheLoadErrorMessage() const;

	/** Get deferred references count (thread-safe) */
	int32 GetDeferredReferencesCount() const;

	/** Get progress (thread-safe) */
	void GetProgress(int32& OutCurrent, int32& OutTotal) const;

	/** Set progress callback (called on Game Thread) */
	void SetProgressCallback(FOnIndexingProgress InCallback) { OnProgressCallback = InCallback; }
	void SetCompleteCallback(FOnIndexingComplete InCallback) { OnCompleteCallback = InCallback; }
	void SetAssetReindexedCallback(FOnAssetReindexed InCallback) { OnAssetReindexedCallback = InCallback; }
	void ClearCallbacks();

	/** Get cache file path */
	static FString GetCacheFilePath();

	//========================================================================
	// Cache Statistics & Memory Management
	//========================================================================

	/** Get cache statistics for memory monitoring */
	void GetCacheStats(int32& OutTotalEntries, int64& OutMemoryUsage) const;

	/** Get cache age in seconds since last save */
	double GetCacheAgeSeconds() const;

	/** Check if cache should be considered stale (older than TTL) */
	bool IsCacheStale() const;

	/** Cache configuration */
	static constexpr double CACHE_TTL_SECONDS = 600.0;  // 10 minutes TTL
	static constexpr int32 MAX_CACHED_RESULTS = 1000000;  // Max results to keep in memory

	/** Remove all entries for an asset (thread-safe via pipe) */
	void RemoveAssetFromIndex(const FString& AssetPath);

	/** Rename all entries for an asset (thread-safe via pipe) */
	void RenameAssetInIndex(const FString& OldPath, const FString& NewPath);

	/** Reindex a single asset (thread-safe via pipe) */
	void ReindexSingleAsset(const FAssetData& AssetData);

	/** Index an already-loaded blueprint directly (thread-safe via pipe) */
	void IndexLoadedBlueprint(UBlueprint* Blueprint, const FAssetData& AssetData);

	/** Save cache to disk (thread-safe via pipe) */
	UE::Tasks::FTask SaveCache();

	/** Save cache to disk with InvertedIndex (thread-safe via pipe).
	 *  IndexLock (optional): the InvertedIndex's mutex; when provided, the index is
	 *  serialized under it so we don't race with incremental updates mutating it. */
	UE::Tasks::FTask SaveCacheWithIndex(FInvertedSearchIndex* InvertedIndex, FCriticalSection* IndexLock = nullptr);

	/** Load cache from disk including InvertedIndex */
	bool LoadCacheFromDiskToArrayWithIndex(TArray<FBlueprintSearchResult>& OutResults, FInvertedSearchIndex* OutInvertedIndex);

	/**
	 * Build InvertedIndex directly from Results without copying the array.
	 * This holds a read lock during the entire build process.
	 * @param OutIndex - The inverted index to build into
	 * @param OutIndexMutex - Mutex to lock while building (prevents concurrent searches)
	 * @return true if build succeeded, false if no results or shutdown requested
	 */
	bool BuildInvertedIndexFromResults(FInvertedSearchIndex* OutIndex, FCriticalSection* OutIndexMutex);

	/**
	 * Remove entries with invalid Blueprint/Graph references (thread-safe via pipe)
	 * Call this after a Blueprint is restored/reloaded to clean up stale entries
	 */
	void CleanupInvalidEntries();

	/**
	 * Cleanup invalid entries if enough time has passed since last cleanup (rate-limited)
	 * Safe to call frequently - will only actually cleanup every 5 seconds max
	 */
	void CleanupInvalidEntriesIfNeeded();

	/**
	 * Remove entries for a specific Blueprint path and cleanup any stale references
	 * Call this BEFORE restoring a Blueprint to ensure clean slate
	 */
	void PrepareForBlueprintRestore(const FString& BlueprintPath);

	/** Wait for all owned in-flight background tasks to finish. */
	void WaitForAllTasks();

private:
	/** Thread-safe shutdown requested flag - checked by all async work */
	FThreadSafeBool bShutdownRequested;

	/** Monotonic work generation used to invalidate callbacks from an older run. */
	TAtomic<uint64> WorkGeneration;

	bool IsWorkCurrent(uint64 Generation) const;
	void CancelCurrentWork(bool bForShutdown);
	void CancelScheduledTickers();

	/** Start async loading of a blueprint */
	void IndexBlueprintAsync(const FAssetData& AssetData, uint64 Generation);

	/** Process a loaded blueprint (called after async load completes) */
	void ProcessLoadedBlueprint(UBlueprint* Blueprint, const FAssetData& AssetData, uint64 Generation);
	void BeginIncrementalBlueprintExtraction(UBlueprint* Blueprint, const FAssetData& AssetData, uint64 Generation, bool bRemoveExistingOnCommit);
	void CommitExtractedBlueprintResults(TArray<FBlueprintSearchResult>&& NewResults, const FString& IndexedAssetPath, uint64 Generation, bool bIncrementalUpdate);
	void ScheduleDeferredReferenceRebuild(uint64 Generation);

	/** Index a generic asset (non-blueprint) */
	void IndexGenericAsset(const FAssetData& AssetData, uint64 Generation);

	/** Extract search results by manually traversing blueprint graphs */
	TArray<FBlueprintSearchResult> ExtractFromBlueprintGraphs(UBlueprint* Blueprint, const FAssetData& AssetData);
	void ExtractBlueprintHeaderAndMembers(UBlueprint* Blueprint, const FAssetData& AssetData,
		TArray<FBlueprintSearchResult>& OutResults, TMap<FString, int32>& OutTypedNameToIndexMap);

	/** Extract variables from blueprint */
	void ExtractVariablesFromBlueprint(UBlueprint* Blueprint, const FString& BlueprintPath, TArray<FBlueprintSearchResult>& OutResults);

	/** Extract functions and macros from blueprint */
	void ExtractFunctionsFromBlueprint(UBlueprint* Blueprint, const FString& BlueprintPath, TArray<FBlueprintSearchResult>& OutResults);

	/** Extract cross-blueprint references by traversing graphs */
	void ExtractReferencesFromGraphs(UBlueprint* Blueprint, const FString& BlueprintPath, TArray<FBlueprintSearchResult>& OutResults,
		TMap<FString, int32>& TypedNameToIndexMap, UEdGraph* OnlyGraph = nullptr,
		int32 StartNodeIndex = 0, int32 MaxNodesToProcess = MAX_int32);

	/** Extract node titles and pin default values for searching */
	void ExtractNodesAndPinValues(UBlueprint* Blueprint, const FString& BlueprintPath,
		TArray<FBlueprintSearchResult>& OutResults, UEdGraph* OnlyGraph = nullptr,
		int32 StartNodeIndex = 0, int32 MaxNodesToProcess = MAX_int32);

	/** Extract search results from a generic asset */
	TArray<FBlueprintSearchResult> ExtractSearchResults(const FAssetData& AssetData);

	/** Index asset tags */
	void IndexAssetTags(const FAssetData& AssetData, TArray<FBlueprintSearchResult>& OutResults);

	/** Save cache to disk (called via pipe) */
	void SaveCacheToDisk();

	/** Save cache to disk with InvertedIndex (called via pipe).
	 *  IndexLock (optional): serialize the InvertedIndex while holding it. */
	void SaveCacheToDiskWithIndex(FInvertedSearchIndex* InvertedIndex, FCriticalSection* IndexLock = nullptr);

	/** Load cache from disk */
	bool LoadCacheFromDisk();

	/** Load cache from disk into a provided array (NO LOCKS - for double-buffering) */
	bool LoadCacheFromDiskToArray(TArray<FBlueprintSearchResult>& OutResults);

	/** Check if asset is a blueprint */
	bool IsBlueprintAsset(const FAssetData& AssetData) const;

	/** Notify progress on Game Thread */
	void NotifyProgress(uint64 Generation);

	/** Notify completion on Game Thread */
	void NotifyComplete(uint64 Generation);

	/** Check if all async loads completed */
	void CheckIfComplete(uint64 Generation);

	/** Cleanup stale/completed load handles to prevent memory accumulation */
	void CleanupStaleLoadHandles();
	void ScheduleLoadHandleCleanup();

	/** Process next asset from queue (throttling) */
	void ProcessNextAsset(uint64 Generation);

	/** Build global registry from current results */
	void BuildGlobalRegistry();

	/** Resolve deferred cross-blueprint references (synchronous) */
	void ResolveDeferredReferences();

	/** Resolve deferred references asynchronously with batching */
	void ResolveDeferredReferencesAsync();

	//========================================================================
	// Parallel Worker System
	//========================================================================

	/** Start parallel indexing with multiple workers */
	void StartParallelIndexing(const TArray<FAssetData>& Assets, uint64 Generation);

	/** Worker function - processes a chunk of assets in a background thread */
	void WorkerProcessChunk(int32 WorkerIndex, TArray<FAssetData> AssetsChunk, TArray<FBlueprintSearchResult>& OutResults);

	/** Merge results from all workers into the main Results array */
	void MergeWorkerResults(const TArray<TArray<FBlueprintSearchResult>>& WorkerResults);

	/** Process a single asset synchronously (for use in worker threads) */
	TArray<FBlueprintSearchResult> ProcessAssetSync(const FAssetData& AssetData);

	/** Active worker tasks */
	TArray<UE::Tasks::FTask> ActiveWorkerTasks;

	/** Cache-load task, tracked separately from worker tasks. */
	UE::Tasks::FTask CacheLoadTask;

	/** Worker completion count (atomic) */
	TAtomic<int32> CompletedWorkerCount;

private:
	/** Struct to hold deferred reference information */
	struct FDeferredReference
	{
		FString SourceBlueprintPath;     // Blueprint that contains the reference
		FString TargetElementName;        // Name of function/variable/event being referenced
		FString TargetOwnerPath;          // Owning Blueprint object path, when encoded by the node
		ESearchResultType TargetType;     // Type of element being referenced
		FBlueprintReference ReferenceInfo; // Full reference info (graph, node, etc.)

		FDeferredReference() : TargetType(ESearchResultType::Function) {}
	};
	/** Pipe for sequential access to Results (prevents race conditions) */
	UE::Tasks::FPipe IndexerPipe;

	/** Global registries for cross-blueprint reference tracking */
	/** Map: ElementName -> Array of (BlueprintPath, ResultIndex) */
	TMap<FString, TArray<TPair<FString, int32>>> GlobalFunctionRegistry;
	TMap<FString, TArray<TPair<FString, int32>>> GlobalVariableRegistry;
	TMap<FString, TArray<TPair<FString, int32>>> GlobalEventRegistry;
	TMap<FString, TArray<TPair<FString, int32>>> GlobalDelegateRegistry;
	TMap<FString, TArray<TPair<FString, int32>>> GlobalMacroRegistry;
	FCriticalSection GlobalRegistryMutex;

	/** Deferred references collected during indexing (resolved at the end) */
	TArray<FDeferredReference> DeferredReferences;
	mutable FCriticalSection DeferredReferencesMutex;

	/** Newer saves supersede an in-progress time-sliced extraction for the same asset. */
	TMap<FString, uint64> IncrementalExtractionSerials;
	uint64 NextIncrementalExtractionSerial = 0;
	uint64 IncrementalExtractionBudgetFrame = MAX_uint64;
	int32 IncrementalExtractionNodesRemaining = 0;
	TAtomic<uint64> DeferredReferenceRebuildSerial{0};

	/** Results array (protected by RWLock - multiple readers, single writer) */
	TArray<FBlueprintSearchResult> Results;
	mutable FRWLock ResultsLock;

	/** Throttling system for processing blueprints per tick */
	TArray<FAssetData> PendingAssets;
	FCriticalSection PendingAssetsMutex;
	TAtomic<int32> CurrentProcessingIndex;

	/** Dynamic throttling based on frame time */
	static constexpr float TARGET_FRAME_TIME_MS = 16.6f;  // 60 FPS target
	static constexpr float MAX_INDEXING_TIME_MS = 3.0f;   // Max 3ms/frame for indexing (conservative)
	int32 CalculateDynamicBudget() const;

	/** Active load handles - MUST keep these alive or loads get cancelled! */
	TArray<TSharedPtr<FStreamableHandle>> ActiveLoadHandles;
	FCriticalSection LoadHandlesMutex;

	/** One-shot tickers used while throttling loads and waiting for completion. */
	FTSTicker::FDelegateHandle ProcessNextAssetTickerHandle;
	FTSTicker::FDelegateHandle CompletionCheckTickerHandle;

	/** Thread-safe indexing complete flag */
	FThreadSafeBool bIndexingComplete;

	/** Thread-safe indexing in progress flag (prevents re-entry) */
	FThreadSafeBool bIndexingInProgress;

	/** Thread-safe pause gate used by PIE and background workers. */
	FThreadSafeBool bIndexingPaused;

	/** Stops dispatching new loads while a batch of indexer-owned packages is released. */
	FThreadSafeBool bMemoryCleanupPending;

	/** Thread-safe resolving references flag */
	FThreadSafeBool bResolvingReferences;

	/** Thread-safe saving cache flag */
	FThreadSafeBool bSavingCache;

	/** Thread-safe loading cache flag */
	FThreadSafeBool bLoadingCache;

	/** Thread-safe cache load failed flag */
	FThreadSafeBool bCacheLoadFailed;

	/** Cache load error message */
	FString CacheLoadErrorMessage;
	mutable FCriticalSection CacheErrorMutex;

	/** Current progress (atomic) */
	TAtomic<int32> CurrentProgress;
	TAtomic<int32> TotalProgress;

	/** Cached result count (atomic) - for lock-free UI access */
	TAtomic<int32> CachedResultCount;

	/** Asset-tag indexing diagnostics for the current run. */
	TAtomic<int32> IndexedAssetTagCount;
	TAtomic<int32> SkippedAssetTagCount;
	TAtomic<int32> TruncatedAssetTagCount;

	/** Number of fully extracted Blueprints since the last package cleanup checkpoint. */
	TAtomic<int32> AssetsSinceLastCleanup;

	/** Immutable asset-tag settings snapshot read by background workers. */
	bool bShouldIndexAssetTags = true;
	TSet<FName> AssetTagAllowList;
	TSet<FName> AssetTagBlockList;
	int32 MaxAssetTagsPerAsset = 48;
	int32 MaxAssetTagValueLength = 1024;

	/** Callbacks */
	FOnIndexingProgress OnProgressCallback;
	FOnIndexingComplete OnCompleteCallback;
	FOnAssetReindexed OnAssetReindexedCallback;

	/** Last progress notification time (to avoid spamming) */
	TAtomic<double> LastProgressNotifyTime;

	/** Last cleanup time (to rate-limit automatic cleanup) */
	TAtomic<double> LastCleanupTime;

	/** Last cache save time (for TTL calculation) */
	TAtomic<double> LastCacheSaveTime;

	/** Pointer to InvertedIndex for loading from cache (owned by BlueprintSearchIndexer) */
	FInvertedSearchIndex* InvertedIndexForCacheLoad = nullptr;

	/** Hash of the package roots represented by the current index/cache */
	uint32 IndexingScopeHash = 0;

	/** Package-state metadata represented by Results, protected during cache I/O. */
	FIoHash AssetStateHash;
	int32 IndexedPackageCount = 0;
	mutable FCriticalSection CacheFingerprintMutex;

	//========================================================================
	// Batch Memory Cleanup System
	//========================================================================

	/** Keep the peak bounded without interrupting every individual async load. */
	static constexpr int32 MEMORY_CLEANUP_BATCH_SIZE = 500;

	/** Packages that predated this indexing run must never be unloaded by the indexer. */
	TSet<FName> PackagesLoadedBeforeIndexing;

	/** Packages loaded by this indexing run and eligible for cleanup. */
	TSet<FName> PackagesLoadedByIndexer;
	FCriticalSection LoadedPackagesMutex;

	void CaptureInitiallyLoadedPackages();
	void TrackLoadedPackage(const FString& ObjectPath);
	bool PerformBatchMemoryCleanup();

	/** Release all remaining references and indexer-owned packages. */
	void PerformFinalMemoryCleanup();
};
