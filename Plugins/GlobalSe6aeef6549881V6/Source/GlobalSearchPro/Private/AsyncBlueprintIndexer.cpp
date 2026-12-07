// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "AsyncBlueprintIndexer.h"
#include "GlobalSearchPro.h"
#include "InvertedSearchIndex.h"
#include "GlobalSearchProSettings.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Misc/FileHelper.h"
#include "Misc/App.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"
#include "Async/Async.h"
#include "GameplayTagContainer.h"
#include "Engine/StreamableManager.h"
#include "Engine/AssetManager.h"
#include "Engine/Engine.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/LargeMemoryWriter.h"
#include "Misc/Compression.h"
#include "HAL/PlatformTime.h"
#include "HAL/UnrealMemory.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Containers/Ticker.h"
#include "Misc/PackageName.h"
#include "Misc/EngineVersionComparison.h"
#include "PackageTools.h"
#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/UObjectIterator.h"
#include "UObject/StrongObjectPtr.h"

// Blueprint graph includes for manual traversal
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphSchema_K2.h"
#include "K2Node.h"
#include "K2Node_CallFunction.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "K2Node_Event.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_BaseMCDelegate.h"
#include "Engine/MemberReference.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "EdGraphNode_Comment.h"

namespace
{
	FString MakeReferenceLookupKey(ESearchResultType Type, const FString& Name, const FString& ScopeName = FString())
	{
		if (Type == ESearchResultType::LocalVariable)
		{
			Type = ESearchResultType::Variable;
		}
		else if (Type == ESearchResultType::CustomEvent)
		{
			Type = ESearchResultType::Event;
		}
		return FString::Printf(TEXT("%u:%s:%s"), static_cast<uint8>(Type), *ScopeName, *Name);
	}

	int32 CountActiveResults(const TArray<FBlueprintSearchResult>& SearchResults)
	{
		int32 Count = 0;
		for (const FBlueprintSearchResult& Result : SearchResults)
		{
			if (!Result.DisplayName.IsEmpty())
			{
				++Count;
			}
		}
		return Count;
	}
}

FAsyncBlueprintIndexer::FAsyncBlueprintIndexer()
	: bShutdownRequested(false)
	, WorkGeneration(0)
	, CompletedWorkerCount(0)
	, IndexerPipe(TEXT("GlobalSearchProIndexerPipe"))
	, CurrentProcessingIndex(0)
	, bIndexingComplete(false)
	, bIndexingInProgress(false)
	, bIndexingPaused(false)
	, bMemoryCleanupPending(false)
	, bResolvingReferences(false)
	, bSavingCache(false)
	, bLoadingCache(false)
	, bCacheLoadFailed(false)
	, CurrentProgress(0)
	, TotalProgress(0)
	, CachedResultCount(0)
	, IndexedAssetTagCount(0)
	, SkippedAssetTagCount(0)
	, TruncatedAssetTagCount(0)
	, AssetsSinceLastCleanup(0)
	, LastProgressNotifyTime(0.0)
	, LastCleanupTime(0.0)
	, LastCacheSaveTime(0.0)
{
}

FAsyncBlueprintIndexer::~FAsyncBlueprintIndexer()
{
	Shutdown();
}

void FAsyncBlueprintIndexer::Shutdown()
{
	if (bShutdownRequested)
	{
		WaitForAllTasks();
		return;
	}

	ClearCallbacks();
	CancelCurrentWork(true);
}

void FAsyncBlueprintIndexer::ClearCallbacks()
{
	OnProgressCallback.Unbind();
	OnCompleteCallback.Unbind();
	OnAssetReindexedCallback.Unbind();
}

void FAsyncBlueprintIndexer::SetAssetStateFingerprint(const FIoHash& InStateHash, int32 InPackageCount)
{
	FScopeLock Lock(&CacheFingerprintMutex);
	AssetStateHash = InStateHash;
	IndexedPackageCount = InPackageCount;
}

void FAsyncBlueprintIndexer::QueueAssetStateFingerprintUpdate(const FIoHash& InStateHash, int32 InPackageCount)
{
	const uint64 Generation = WorkGeneration.Load();
	IndexerPipe.Launch(UE_SOURCE_LOCATION, [this, InStateHash, InPackageCount, Generation]()
	{
		if (!IsWorkCurrent(Generation)) return;
		SetAssetStateFingerprint(InStateHash, InPackageCount);
	});
}

bool FAsyncBlueprintIndexer::IsWorkCurrent(uint64 Generation) const
{
	return !bShutdownRequested && WorkGeneration.Load() == Generation;
}

void FAsyncBlueprintIndexer::CancelScheduledTickers()
{
	if (ProcessNextAssetTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(ProcessNextAssetTickerHandle);
		ProcessNextAssetTickerHandle.Reset();
	}

	if (CompletionCheckTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(CompletionCheckTickerHandle);
		CompletionCheckTickerHandle.Reset();
	}

}

void FAsyncBlueprintIndexer::CancelCurrentWork(bool bForShutdown)
{
	// Invalidate queued callbacks before cancelling their underlying work.
	++WorkGeneration;
	if (bForShutdown)
	{
		bShutdownRequested = true;
	}

	CancelScheduledTickers();

	{
		FScopeLock Lock(&PendingAssetsMutex);
		PendingAssets.Empty();
	}

	{
		FScopeLock Lock(&LoadHandlesMutex);
		for (TSharedPtr<FStreamableHandle>& Handle : ActiveLoadHandles)
		{
			if (Handle.IsValid())
			{
				Handle->CancelHandle();
				Handle->ReleaseHandle();
			}
		}
		ActiveLoadHandles.Empty();
	}

	WaitForAllTasks();
	if (IsInGameThread())
	{
		PerformBatchMemoryCleanup();
	}

	{
		FScopeLock Lock(&LoadedPackagesMutex);
		PackagesLoadedBeforeIndexing.Empty();
		PackagesLoadedByIndexer.Empty();
	}
	AssetsSinceLastCleanup.Store(0);
	bMemoryCleanupPending = false;
	IncrementalExtractionSerials.Empty();
}

void FAsyncBlueprintIndexer::WaitForAllTasks()
{
	if (CacheLoadTask.IsValid())
	{
		CacheLoadTask.Wait();
		CacheLoadTask = UE::Tasks::FTask();
	}

	// Wait for all worker tasks to complete
	for (UE::Tasks::FTask& Task : ActiveWorkerTasks)
	{
		if (Task.IsValid())
		{
			Task.Wait();
		}
	}
	ActiveWorkerTasks.Empty();

	// Wait for the pipe to drain all queued lambdas
	IndexerPipe.WaitUntilEmpty();
}

void FAsyncBlueprintIndexer::ResetForForceReindex()
{
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Resetting indexer state for force reindex"));
	CancelCurrentWork(false);

	// Reset progress counters so UI shows 0%
	CurrentProgress.Store(0);
	TotalProgress.Store(0);

	// Reset the in-progress flag to allow new indexing
	bIndexingInProgress = false;
	bIndexingComplete = false;
	bResolvingReferences = false;
	bLoadingCache = false;
	bSavingCache = false;
	IndexedAssetTagCount.Store(0);
	SkippedAssetTagCount.Store(0);
	TruncatedAssetTagCount.Store(0);
	if (const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get())
	{
		bShouldIndexAssetTags = Settings->bIndexAssetTags;
		AssetTagAllowList = TSet<FName>(Settings->AssetTagAllowList);
		AssetTagBlockList = TSet<FName>(Settings->AssetTagBlockList);
		MaxAssetTagsPerAsset = FMath::Max(0, Settings->MaxAssetTagsPerAsset);
		MaxAssetTagValueLength = FMath::Max(32, Settings->MaxAssetTagValueLength);
	}

	// Clear results
	{
		FWriteScopeLock WriteLock(ResultsLock);
		Results.Empty();
	}
	CachedResultCount.Store(0);
}

void FAsyncBlueprintIndexer::StartIndexing(const TArray<FAssetData>& Assets)
{
	if (bShutdownRequested)
	{
		return;
	}

	// GUARD: Prevent re-entry if indexing is already in progress
	if (bIndexingInProgress)
	{
		UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: StartIndexing called but indexing already in progress! Ignoring."));
		return;
	}


	// Set in-progress flag FIRST to prevent re-entry
	bIndexingInProgress = true;
	const uint64 Generation = ++WorkGeneration;

	// Reset all state flags to ensure clean start (important for ForceReindex)
	bIndexingComplete = false;
	bCacheLoadFailed = false;
	bResolvingReferences = false;
	bSavingCache = false;
	IndexedAssetTagCount.Store(0);
	SkippedAssetTagCount.Store(0);
	TruncatedAssetTagCount.Store(0);
	if (const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get())
	{
		bShouldIndexAssetTags = Settings->bIndexAssetTags;
		AssetTagAllowList = TSet<FName>(Settings->AssetTagAllowList);
		AssetTagBlockList = TSet<FName>(Settings->AssetTagBlockList);
		MaxAssetTagsPerAsset = FMath::Max(0, Settings->MaxAssetTagsPerAsset);
		MaxAssetTagValueLength = FMath::Max(32, Settings->MaxAssetTagValueLength);
	}
	{
		FScopeLock Lock(&CacheErrorMutex);
		CacheLoadErrorMessage.Empty();
	}

	// Set loading flag BEFORE starting the async task
	bLoadingCache = true;

	// Launch cache loading as async task to give UI time to update
	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	CacheLoadTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [WeakIndexer, Assets, Generation]()
	{
		TSharedPtr<FAsyncBlueprintIndexer> Self = WeakIndexer.Pin();
		if (!Self.IsValid() || !Self->IsWorkCurrent(Generation)) return;
		// STEP 1: Load cache into TEMPORARY array (no locks needed)
		// Also load InvertedIndex if pointer was provided
		TArray<FBlueprintSearchResult> LoadedResults;
		bool bCacheLoaded = false;
		if (Self->InvertedIndexForCacheLoad != nullptr)
		{
			// Load with InvertedIndex to avoid rebuild on startup
			bCacheLoaded = Self->LoadCacheFromDiskToArrayWithIndex(LoadedResults, Self->InvertedIndexForCacheLoad);
		}
		else
		{
			bCacheLoaded = Self->LoadCacheFromDiskToArray(LoadedResults);
		}
		if (!Self->IsWorkCurrent(Generation)) return;

		if (bCacheLoaded && LoadedResults.Num() > 0)
		{
			// STEP 2: Build valid asset paths set for O(1) lookup (NO LOCK NEEDED)
			TSet<FString> ValidAssetPaths;
			ValidAssetPaths.Reserve(Assets.Num());
			for (const FAssetData& Asset : Assets)
			{
				ValidAssetPaths.Add(Asset.GetObjectPathString());
			}

			// STEP 3: Filter orphaned entries IN THE TEMPORARY ARRAY (NO LOCK!)
			// This is the expensive operation - but it doesn't block the UI
			int32 OriginalCount = LoadedResults.Num();
			LoadedResults.RemoveAll([&ValidAssetPaths](const FBlueprintSearchResult& Result)
			{
				return !ValidAssetPaths.Contains(Result.BlueprintPath);
			});
			int32 RemovedCount = OriginalCount - LoadedResults.Num();

			if (RemovedCount > 0)
			{
				UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Removed %d orphaned cache entries (assets no longer exist)"), RemovedCount);
			}

			const int32 NumResults = CountActiveResults(LoadedResults);

			// STEP 4: Atomic swap - VERY FAST, minimal lock time (WRITE lock)
			{
				FWriteScopeLock WriteLock(Self->ResultsLock);
				Self->Results = MoveTemp(LoadedResults);
			}
			// Update atomic counter AFTER releasing lock
			Self->CachedResultCount.Store(NumResults);

			UE_LOG(LogGlobalSearchPro, Display, TEXT("GlobalSearchPro: Search index ready; loaded %d results from cache."), NumResults);

			// Only update flags on Game Thread (very fast operation)
			AsyncTask(ENamedThreads::GameThread, [WeakIndexer, Generation, NumResults, NumAssets = Assets.Num()]()
			{
				TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
				if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation)) return;
				StrongThis->bLoadingCache = false;
				StrongThis->bIndexingComplete = true;
				StrongThis->bIndexingInProgress = false;
				StrongThis->TotalProgress.Store(NumAssets);
				StrongThis->CurrentProgress.Store(NumAssets);
				StrongThis->NotifyComplete(Generation);
			});
			return;
		}

		// Cache not loaded - schedule fresh indexing on Game Thread (just to start workers)
		AsyncTask(ENamedThreads::GameThread, [WeakIndexer, Assets, Generation]()
		{
			TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
			if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation)) return;
			// Clear loading flag
			StrongThis->bLoadingCache = false;

			// Reset state - quick operation (WRITE lock)
			{
				FWriteScopeLock WriteLock(StrongThis->ResultsLock);
				StrongThis->Results.Empty();
			}
			StrongThis->CachedResultCount.Store(0);

			StrongThis->bIndexingComplete = false;
			StrongThis->CurrentProgress.Store(0);
			StrongThis->TotalProgress.Store(Assets.Num());
			StrongThis->CurrentProcessingIndex.Store(0);
			StrongThis->CompletedWorkerCount.Store(0);

			// Use parallel workers for fast indexing
			StrongThis->StartParallelIndexing(Assets, Generation);
		});
	});
}

int32 FAsyncBlueprintIndexer::CalculateDynamicBudget() const
{
	const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get();
	const int32 ConfiguredMaximum = Settings ? FMath::Max(1, Settings->BlueprintsPerTick) : 10;
	auto CapToConfiguredMaximum = [ConfiguredMaximum](int32 DynamicBudget)
	{
		return FMath::Min(DynamicBudget, ConfiguredMaximum);
	};

	// If editor is not in the foreground, no user to bother - go full speed
	if (!FPlatformApplicationMisc::IsThisApplicationForeground())
	{
		return CapToConfiguredMaximum(150);
	}

	// Get last frame time in milliseconds (correct calculation using delta time)
	float LastFrameTimeMS = FApp::GetDeltaTime() * 1000.0f;

	// Detect if user is actively working (user input within last 2 seconds = active)
	double CurrentTime = FPlatformTime::Seconds();
	double LastUserInteractionTime = FSlateApplication::Get().GetLastUserInteractionTime();
	double TimeSinceLastInput = CurrentTime - LastUserInteractionTime;
	bool bUserIsActive = TimeSinceLastInput < 2.0; // 2 seconds threshold

	// Two different strategies: aggressive when idle, conservative when user is working
	if (bUserIsActive)
	{
		// USER IS WORKING - Be VERY conservative to avoid stutters/hitches
		if (LastFrameTimeMS > TARGET_FRAME_TIME_MS * 1.5f)
		{
			// Editor is lagging badly, process only 1 asset per tick
			return CapToConfiguredMaximum(1);
		}
		else if (LastFrameTimeMS > TARGET_FRAME_TIME_MS * 1.2f)
		{
			// Editor is slightly lagging, be very gentle
			return CapToConfiguredMaximum(2);
		}
		else if (LastFrameTimeMS > TARGET_FRAME_TIME_MS)
		{
			// Editor is at target FPS but no headroom, be conservative
			return CapToConfiguredMaximum(3);
		}
		else if (LastFrameTimeMS < TARGET_FRAME_TIME_MS * 0.5f)
		{
			// Editor is running VERY smoothly (< 8.3ms), safe to increase a bit
			return CapToConfiguredMaximum(8);
		}
		else if (LastFrameTimeMS < TARGET_FRAME_TIME_MS * 0.7f)
		{
			// Editor is running smoothly (< 11.6ms), moderate increase
			return CapToConfiguredMaximum(5);
		}

		// Default budget when user is working
		return CapToConfiguredMaximum(4);
	}
	else
	{
		// USER IS IDLE - Be aggressive to index faster
		if (LastFrameTimeMS > TARGET_FRAME_TIME_MS * 1.5f)
		{
			// Editor is lagging badly, still be careful
			return CapToConfiguredMaximum(5);
		}
		else if (LastFrameTimeMS > TARGET_FRAME_TIME_MS * 1.2f)
		{
			// Editor is slightly lagging, reduce load
			return CapToConfiguredMaximum(15);
		}
		else if (LastFrameTimeMS < TARGET_FRAME_TIME_MS * 0.5f)
		{
			// Editor is running very smoothly (<8ms), GO MAXIMUM!
			return CapToConfiguredMaximum(100);
		}
		else if (LastFrameTimeMS < TARGET_FRAME_TIME_MS * 0.7f)
		{
			// Editor is running smoothly (<12ms), go fast
			return CapToConfiguredMaximum(75);
		}
		else if (LastFrameTimeMS < TARGET_FRAME_TIME_MS * 0.9f)
		{
			// Editor is at good FPS, moderate-high
			return CapToConfiguredMaximum(50);
		}

		// Default budget when user is idle
		return CapToConfiguredMaximum(30);
	}
}

void FAsyncBlueprintIndexer::ProcessNextAsset(uint64 Generation)
{
	if (!IsWorkCurrent(Generation)) return;

	const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get();
	const float BatchDelaySeconds = Settings
		? FMath::Max(0.001f, static_cast<float>(Settings->BatchProcessingDelayMs) / 1000.0f)
		: 0.2f;

	if (bIndexingPaused)
	{
		if (ProcessNextAssetTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(ProcessNextAssetTickerHandle);
		}
		TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
		ProcessNextAssetTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakIndexer, Generation](float)
			{
				if (TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin())
				{
					StrongThis->ProcessNextAssetTickerHandle.Reset();
					StrongThis->ProcessNextAsset(Generation);
				}
				return false;
			}),
			BatchDelaySeconds);
		return;
	}

	// Clean up completed handles FIRST, before counting active loads
	// CRITICAL: Call ReleaseHandle() to free loaded assets from memory!
	{
		FScopeLock Lock(&LoadHandlesMutex);
		ActiveLoadHandles.RemoveAll([](const TSharedPtr<FStreamableHandle>& Handle)
		{
			if (!Handle.IsValid())
			{
				return true;
			}
			if (Handle->HasLoadCompleted())
			{
				// Release the strong reference to free the asset from memory
				Handle->ReleaseHandle();
				return true;
			}
			return false;
		});
	}

	// Count active loads (after cleanup)
	// Keep this conservative to avoid memory bloat during indexing
	// Each loaded Blueprint can be 1-10MB+ in memory
	const int32 MAX_CONCURRENT_LOADS = 15;
	int32 ActiveLoads = 0;
	{
		FScopeLock Lock(&LoadHandlesMutex);
		ActiveLoads = ActiveLoadHandles.Num();
	}

	// A cleanup checkpoint deliberately stops new Blueprint loads. Once the
	// already-dispatched loads have completed, unload only packages introduced
	// by this indexing run, then resume on a later tick.
	if (bMemoryCleanupPending)
	{
		if (ActiveLoads == 0 && PerformBatchMemoryCleanup())
		{
			AssetsSinceLastCleanup.Store(0);
			bMemoryCleanupPending = false;
		}

		if (ProcessNextAssetTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(ProcessNextAssetTickerHandle);
		}
		TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
		ProcessNextAssetTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakIndexer, Generation](float)
			{
				if (TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin())
				{
					StrongThis->ProcessNextAssetTickerHandle.Reset();
					StrongThis->ProcessNextAsset(Generation);
				}
				return false;
			}),
			BatchDelaySeconds);
		return;
	}

	if (ActiveLoads >= MAX_CONCURRENT_LOADS)
	{
		CheckIfComplete(Generation);

		// Use FTSTicker which survives level changes (unlike World TimerManager)
		if (ProcessNextAssetTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(ProcessNextAssetTickerHandle);
		}
		TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
		ProcessNextAssetTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakIndexer, Generation](float)
			{
				if (TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin())
				{
					StrongThis->ProcessNextAssetTickerHandle.Reset();
					StrongThis->ProcessNextAsset(Generation);
				}
				return false; // One-shot
			}),
			BatchDelaySeconds);
		return;
	}

	// Use dynamic budget based on current frame time
	const int32 AssetsThisTick = CalculateDynamicBudget();

	for (int32 i = 0; i < AssetsThisTick; ++i)
	{
		FAssetData AssetToProcess;
		bool bHasAsset = false;

		{
			FScopeLock Lock(&PendingAssetsMutex);
			if (PendingAssets.Num() > 0)
			{
				AssetToProcess = PendingAssets.Pop();
				bHasAsset = true;
			}
		}

		if (!bHasAsset)
		{
			CheckIfComplete(Generation);
			return;
		}

		// Process the asset
		if (IsBlueprintAsset(AssetToProcess))
		{
			IndexBlueprintAsync(AssetToProcess, Generation);
		}
		else
		{
			IndexGenericAsset(AssetToProcess, Generation);
		}

		// Update progress
		++CurrentProgress;
		NotifyProgress(Generation);

	}

	// Schedule next batch
	int32 PendingCount = 0;
	{
		FScopeLock Lock(&PendingAssetsMutex);
		PendingCount = PendingAssets.Num();
	}

	if (PendingCount > 0)
	{
		if (ProcessNextAssetTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(ProcessNextAssetTickerHandle);
		}
		TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
		ProcessNextAssetTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakIndexer, Generation](float)
			{
				if (TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin())
				{
					StrongThis->ProcessNextAssetTickerHandle.Reset();
					StrongThis->ProcessNextAsset(Generation);
				}
				return false;
			}),
			BatchDelaySeconds);
	}
	else
	{
		CheckIfComplete(Generation);
	}
}

void FAsyncBlueprintIndexer::IndexBlueprintAsync(const FAssetData& AssetData, uint64 Generation)
{
	if (!IsWorkCurrent(Generation)) return;

	// ASYNC LOADING using GLOBAL StreamableManager from UAssetManager
	FSoftObjectPath BlueprintPath(AssetData.GetObjectPathString());

	// CRITICAL: Use the GLOBAL StreamableManager, not our local one!
	UAssetManager& AssetManager = UAssetManager::Get();
	TSharedPtr<FStreamableHandle> Handle = AssetManager.GetStreamableManager().RequestAsyncLoad(
		BlueprintPath,
		FStreamableDelegate::CreateLambda([WeakIndexer = TWeakPtr<FAsyncBlueprintIndexer>(AsShared()), AssetData, BlueprintPath, Generation]()
		{
			TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
			if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation)) return;
			// This callback runs on Game Thread when asset is loaded
			UObject* LoadedObject = BlueprintPath.ResolveObject();
			UBlueprint* Blueprint = Cast<UBlueprint>(LoadedObject);

			if (!Blueprint)
			{
				// Preserve at least the Asset Registry metadata and the incremental
				// completion notification when a Blueprint cannot be materialized.
				StrongThis->IndexGenericAsset(AssetData, Generation);
				StrongThis->ScheduleLoadHandleCleanup();
				return;
			}

			// Process the loaded blueprint
			StrongThis->ProcessLoadedBlueprint(Blueprint, AssetData, Generation);
			StrongThis->ScheduleLoadHandleCleanup();
		}),
		FStreamableManager::AsyncLoadHighPriority
	);

	// CRITICAL: Must keep handle alive or load gets cancelled!
	if (Handle.IsValid())
	{
		FScopeLock Lock(&LoadHandlesMutex);
		ActiveLoadHandles.Add(Handle);
	}
}

void FAsyncBlueprintIndexer::ProcessLoadedBlueprint(UBlueprint* Blueprint, const FAssetData& AssetData, uint64 Generation)
{
	if (!IsWorkCurrent(Generation)) return;

	// Use IsValid() to catch stale pointers after Blueprint restore
	if (!IsValid(Blueprint))
	{
		UE_LOG(LogGlobalSearchPro, Warning, TEXT("ProcessLoadedBlueprint: Invalid Blueprint for %s"), *AssetData.AssetName.ToString());
		return;
	}

	// Saves and other one-asset refreshes must not traverse a large Blueprint in
	// one game-thread callback. Preserve the full-index path below, but split
	// incremental extraction over several ticks.
	if (bIndexingComplete)
	{
		BeginIncrementalBlueprintExtraction(Blueprint, AssetData, Generation, false);
		return;
	}

	// Start performance timer
	double StartTime = FPlatformTime::Seconds();

	// MANUAL GRAPH TRAVERSAL - Extract data directly from blueprint graphs
	TArray<FBlueprintSearchResult> NewResults = ExtractFromBlueprintGraphs(Blueprint, AssetData);

	// Calculate processing time
	double ProcessingTime = (FPlatformTime::Seconds() - StartTime) * 1000.0; // Convert to ms

	// Log if this blueprint took a long time to process
	if (ProcessingTime > 50.0) // More than 50ms
	{
		UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Blueprint '%s' took %.1fms to process (%d results, %d graphs)"),
			*AssetData.AssetName.ToString(),
			ProcessingTime,
			NewResults.Num(),
			Blueprint->FunctionGraphs.Num() + Blueprint->MacroGraphs.Num());
	}
	else if (ProcessingTime > 10.0) // More than 10ms (verbose)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Blueprint '%s' processed in %.1fms (%d results)"),
			*AssetData.AssetName.ToString(),
			ProcessingTime,
			NewResults.Num());
	}

	const FString IndexedAssetPath = AssetData.GetObjectPathString();
	TrackLoadedPackage(IndexedAssetPath);
	CommitExtractedBlueprintResults(MoveTemp(NewResults), IndexedAssetPath, Generation, false);

	if (++AssetsSinceLastCleanup >= MEMORY_CLEANUP_BATCH_SIZE)
	{
		// ProcessNextAsset observes this gate on the game thread, drains the
		// outstanding handles and performs the cleanup before dispatching more.
		bMemoryCleanupPending = true;
	}

}

void FAsyncBlueprintIndexer::CommitExtractedBlueprintResults(
	TArray<FBlueprintSearchResult>&& NewResults,
	const FString& IndexedAssetPath,
	uint64 Generation,
	bool bIncrementalUpdate)
{
	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	IndexerPipe.Launch(UE_SOURCE_LOCATION,
		[WeakIndexer, Generation, IndexedAssetPath, bIncrementalUpdate, NewResults = MoveTemp(NewResults)]() mutable
	{
		TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
		if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation)) return;

		const int32 AddedResultCount = NewResults.Num();
		{
			FWriteScopeLock WriteLock(StrongThis->ResultsLock);
			int32 NextNewResult = 0;
			if (bIncrementalUpdate)
			{
				for (FBlueprintSearchResult& ExistingResult : StrongThis->Results)
				{
					if (NextNewResult >= NewResults.Num()) break;
					if (ExistingResult.BlueprintPath == IndexedAssetPath && ExistingResult.DisplayName.IsEmpty())
					{
						ExistingResult = MoveTemp(NewResults[NextNewResult++]);
					}
				}
			}
			for (; NextNewResult < NewResults.Num(); ++NextNewResult)
			{
				StrongThis->Results.Add(MoveTemp(NewResults[NextNewResult]));
			}
		}
		StrongThis->CachedResultCount += AddedResultCount;

		if (bIncrementalUpdate)
		{
			AsyncTask(ENamedThreads::GameThread, [WeakIndexer, Generation, IndexedAssetPath]()
			{
				if (TSharedPtr<FAsyncBlueprintIndexer> GameThreadThis = WeakIndexer.Pin())
				{
					if (GameThreadThis->IsWorkCurrent(Generation) && GameThreadThis->OnAssetReindexedCallback.IsBound())
					{
						GameThreadThis->OnAssetReindexedCallback.Execute(IndexedAssetPath);
					}
				}
			});
		}
	});

	if (bIncrementalUpdate)
	{
		ScheduleDeferredReferenceRebuild(Generation);
	}
}

void FAsyncBlueprintIndexer::ScheduleDeferredReferenceRebuild(uint64 Generation)
{
	const uint64 RebuildSerial = ++DeferredReferenceRebuildSerial;
	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateLambda([WeakIndexer, Generation, RebuildSerial](float)
		{
			TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
			if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation) ||
				StrongThis->DeferredReferenceRebuildSerial.Load() != RebuildSerial)
			{
				return false;
			}

			// Several assets are commonly saved together. Coalesce their global
			// registry/reference refresh into one ordered pipe task.
			StrongThis->IndexerPipe.Launch(UE_SOURCE_LOCATION, [WeakIndexer, Generation, RebuildSerial]()
			{
				TSharedPtr<FAsyncBlueprintIndexer> PipeThis = WeakIndexer.Pin();
				if (!PipeThis.IsValid() || !PipeThis->IsWorkCurrent(Generation) ||
					PipeThis->DeferredReferenceRebuildSerial.Load() != RebuildSerial)
				{
					return;
				}
				PipeThis->BuildGlobalRegistry();
				PipeThis->ResolveDeferredReferencesAsync();
			});
			return false;
		}),
		1.0f);
}

void FAsyncBlueprintIndexer::BeginIncrementalBlueprintExtraction(
	UBlueprint* Blueprint,
	const FAssetData& AssetData,
	uint64 Generation,
	bool bRemoveExistingOnCommit)
{
	check(IsInGameThread());
	if (!IsWorkCurrent(Generation) || !IsValid(Blueprint))
	{
		return;
	}

	struct FIncrementalExtractionState
	{
		FIncrementalExtractionState(UBlueprint* InBlueprint, const FAssetData& InAssetData)
			: Blueprint(InBlueprint)
			, AssetData(InAssetData)
		{
		}

		TStrongObjectPtr<UBlueprint> Blueprint;
		FAssetData AssetData;
		FString AssetPath;
		TArray<FBlueprintSearchResult> Results;
		TMap<FString, int32> TypedNameToIndexMap;
		TArray<TWeakObjectPtr<UEdGraph>> Graphs;
		int32 ReferenceGraphIndex = 0;
		int32 ReferenceNodeIndex = 0;
		int32 NodeGraphIndex = 0;
		int32 NodeIndex = 0;
		int32 TotalReferenceNodes = 0;
		int32 TotalSearchNodes = 0;
		uint64 Serial = 0;
		bool bHeaderExtracted = false;
		bool bRemoveExistingOnCommit = false;
	};

	TSharedRef<FIncrementalExtractionState, ESPMode::ThreadSafe> State =
		MakeShared<FIncrementalExtractionState, ESPMode::ThreadSafe>(Blueprint, AssetData);
	State->AssetPath = AssetData.GetObjectPathString();
	State->Serial = ++NextIncrementalExtractionSerial;
	State->bRemoveExistingOnCommit = bRemoveExistingOnCommit;
	IncrementalExtractionSerials.Add(State->AssetPath, State->Serial);
	++DeferredReferenceRebuildSerial;

	// Discard unresolved work from an older extraction of this same Blueprint.
	{
		FScopeLock Lock(&DeferredReferencesMutex);
		DeferredReferences.RemoveAll([&State](const FDeferredReference& DeferredReference)
		{
			return DeferredReference.SourceBlueprintPath == State->AssetPath;
		});
	}

	TArray<UEdGraph*> AllGraphs;
	Blueprint->GetAllGraphs(AllGraphs);
	State->Graphs.Reserve(AllGraphs.Num());
	for (UEdGraph* Graph : AllGraphs)
	{
		State->Graphs.Add(Graph);
	}

	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateLambda([WeakIndexer, State, Generation](float)
		{
			TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
			if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation))
			{
				return false;
			}
			const uint64* CurrentSerial = StrongThis->IncrementalExtractionSerials.Find(State->AssetPath);
			if (!CurrentSerial || *CurrentSerial != State->Serial || !IsValid(State->Blueprint.Get()))
			{
				return false;
			}

			constexpr int32 NodesPerFrame = 128;
			constexpr int32 MaxReferenceNodes = 15000;
			constexpr int32 MaxSearchNodes = 10000;
			if (StrongThis->IncrementalExtractionBudgetFrame != GFrameCounter)
			{
				StrongThis->IncrementalExtractionBudgetFrame = GFrameCounter;
				StrongThis->IncrementalExtractionNodesRemaining = NodesPerFrame;
			}
			const int32 AvailableNodeBudget = StrongThis->IncrementalExtractionNodesRemaining;
			if (AvailableNodeBudget <= 0)
			{
				return true;
			}

			// Even the member/header pass walks function entry nodes. Keep it out of
			// the post-save timer callback and allow only one extraction unit this frame.
			if (!State->bHeaderExtracted)
			{
				StrongThis->ExtractBlueprintHeaderAndMembers(
					State->Blueprint.Get(), State->AssetData,
					State->Results, State->TypedNameToIndexMap);
				State->bHeaderExtracted = true;
				StrongThis->IncrementalExtractionNodesRemaining = 0;
				return true;
			}

			// Phase 1: cross-Blueprint references.
			while (State->ReferenceGraphIndex < State->Graphs.Num() && State->TotalReferenceNodes < MaxReferenceNodes)
			{
				UEdGraph* Graph = State->Graphs[State->ReferenceGraphIndex].Get();
				if (!IsValid(Graph))
				{
					++State->ReferenceGraphIndex;
					State->ReferenceNodeIndex = 0;
					continue;
				}

				const int32 RemainingNodes = Graph->Nodes.Num() - State->ReferenceNodeIndex;
				const int32 NodesThisTick = FMath::Min(
					AvailableNodeBudget,
					FMath::Min(FMath::Max(0, RemainingNodes), MaxReferenceNodes - State->TotalReferenceNodes));
				if (NodesThisTick > 0)
				{
					StrongThis->ExtractReferencesFromGraphs(
						State->Blueprint.Get(), State->AssetPath, State->Results,
						State->TypedNameToIndexMap, Graph, State->ReferenceNodeIndex, NodesThisTick);
					State->ReferenceNodeIndex += NodesThisTick;
					State->TotalReferenceNodes += NodesThisTick;
					StrongThis->IncrementalExtractionNodesRemaining -= NodesThisTick;
				}
				if (State->ReferenceNodeIndex >= Graph->Nodes.Num())
				{
					++State->ReferenceGraphIndex;
					State->ReferenceNodeIndex = 0;
				}
				return true;
			}

			// Phase 2: searchable node titles, comments and pin values.
			while (State->NodeGraphIndex < State->Graphs.Num() && State->TotalSearchNodes < MaxSearchNodes)
			{
				UEdGraph* Graph = State->Graphs[State->NodeGraphIndex].Get();
				if (!IsValid(Graph))
				{
					++State->NodeGraphIndex;
					State->NodeIndex = 0;
					continue;
				}

				const int32 RemainingNodes = Graph->Nodes.Num() - State->NodeIndex;
				const int32 NodesThisTick = FMath::Min(
					AvailableNodeBudget,
					FMath::Min(FMath::Max(0, RemainingNodes), MaxSearchNodes - State->TotalSearchNodes));
				if (NodesThisTick > 0)
				{
					StrongThis->ExtractNodesAndPinValues(
						State->Blueprint.Get(), State->AssetPath, State->Results,
						Graph, State->NodeIndex, NodesThisTick);
					State->NodeIndex += NodesThisTick;
					State->TotalSearchNodes += NodesThisTick;
					StrongThis->IncrementalExtractionNodesRemaining -= NodesThisTick;
				}
				if (State->NodeIndex >= Graph->Nodes.Num())
				{
					++State->NodeGraphIndex;
					State->NodeIndex = 0;
				}
				return true;
			}

			StrongThis->IndexAssetTags(State->AssetData, State->Results);

			// Per-chunk extraction deliberately uses fresh uniqueness maps. Collapse
			// duplicate node/pin display rows before publishing the replacement set.
			TSet<FString> SeenNodeRows;
			State->Results.RemoveAll([&SeenNodeRows](const FBlueprintSearchResult& Result)
			{
				if (Result.Type != ESearchResultType::Node) return false;
				const FString& Key = Result.DisplayName;
				if (SeenNodeRows.Contains(Key)) return true;
				SeenNodeRows.Add(Key);
				return false;
			});

			if (State->bRemoveExistingOnCommit)
			{
				StrongThis->RemoveAssetFromIndex(State->AssetPath);
			}
			StrongThis->CommitExtractedBlueprintResults(
				MoveTemp(State->Results), State->AssetPath, Generation, true);
			StrongThis->IncrementalExtractionSerials.Remove(State->AssetPath);
			return false;
		}),
		0.0f);
}

void FAsyncBlueprintIndexer::IndexGenericAsset(const FAssetData& AssetData, uint64 Generation)
{
	if (!IsWorkCurrent(Generation)) return;

	// For non-blueprint assets, just index basic info and tags
	TArray<FBlueprintSearchResult> NewResults = ExtractSearchResults(AssetData);

	// Add to index via pipe
	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	const bool bIncrementalUpdate = bIndexingComplete;
	const FString IndexedAssetPath = AssetData.GetObjectPathString();
	IndexerPipe.Launch(UE_SOURCE_LOCATION,
		[WeakIndexer, Generation, IndexedAssetPath, bIncrementalUpdate, NewResults = MoveTemp(NewResults)]() mutable
	{
		TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
		if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation)) return;
		const int32 AddedResultCount = NewResults.Num();
		{
			FWriteScopeLock WriteLock(StrongThis->ResultsLock);
			int32 NextNewResult = 0;
			if (bIncrementalUpdate)
			{
				for (FBlueprintSearchResult& ExistingResult : StrongThis->Results)
				{
					if (NextNewResult >= NewResults.Num())
					{
						break;
					}
					if (ExistingResult.BlueprintPath == IndexedAssetPath && ExistingResult.DisplayName.IsEmpty())
					{
						ExistingResult = MoveTemp(NewResults[NextNewResult++]);
					}
				}
			}
			for (; NextNewResult < NewResults.Num(); ++NextNewResult)
			{
				StrongThis->Results.Add(MoveTemp(NewResults[NextNewResult]));
			}
		}
		StrongThis->CachedResultCount += AddedResultCount;
		if (bIncrementalUpdate)
		{
			AsyncTask(ENamedThreads::GameThread, [WeakIndexer, Generation, IndexedAssetPath]()
			{
				if (TSharedPtr<FAsyncBlueprintIndexer> GameThreadThis = WeakIndexer.Pin())
				{
					if (GameThreadThis->IsWorkCurrent(Generation) && GameThreadThis->OnAssetReindexedCallback.IsBound())
					{
						GameThreadThis->OnAssetReindexedCallback.Execute(IndexedAssetPath);
					}
				}
			});
		}
	});

}

TArray<FBlueprintSearchResult> FAsyncBlueprintIndexer::ExtractFromBlueprintGraphs(UBlueprint* Blueprint, const FAssetData& AssetData)
{
	TArray<FBlueprintSearchResult> NewResults;
	TMap<FString, int32> TypedNameToIndexMap;
	ExtractBlueprintHeaderAndMembers(Blueprint, AssetData, NewResults, TypedNameToIndexMap);
	const FString BlueprintPath = AssetData.GetObjectPathString();

	// Extract cross-blueprint references by traversing graphs
	// Uses throttling system (10 blueprints per tick) to avoid freezing
	ExtractReferencesFromGraphs(Blueprint, BlueprintPath, NewResults, TypedNameToIndexMap);

	// Extract node titles and pin default values for full-text search
	ExtractNodesAndPinValues(Blueprint, BlueprintPath, NewResults);

	// Also index asset tags
	IndexAssetTags(AssetData, NewResults);

	return NewResults;
}

void FAsyncBlueprintIndexer::ExtractBlueprintHeaderAndMembers(
	UBlueprint* Blueprint,
	const FAssetData& AssetData,
	TArray<FBlueprintSearchResult>& OutResults,
	TMap<FString, int32>& OutTypedNameToIndexMap)
{
	if (!IsValid(Blueprint))
	{
		return;
	}

	const FString BlueprintPath = AssetData.GetObjectPathString();
	FBlueprintSearchResult BlueprintResult;
	const FString BlueprintAssetClass = AssetData.AssetClassPath.ToString();
	auto ParentHierarchyContains = [Blueprint](const TCHAR* ClassNameFragment)
	{
		for (UClass* ParentClass = Blueprint->ParentClass; ParentClass; ParentClass = ParentClass->GetSuperClass())
		{
			if (ParentClass->GetName().Contains(ClassNameFragment)) return true;
		}
		return false;
	};

	if (Blueprint->BlueprintType == BPTYPE_Interface) BlueprintResult.Type = ESearchResultType::Interface;
	else if (BlueprintAssetClass.Contains(TEXT("WidgetBlueprint"))) BlueprintResult.Type = ESearchResultType::WidgetBlueprint;
	else if (BlueprintAssetClass.Contains(TEXT("AnimBlueprint"))) BlueprintResult.Type = ESearchResultType::AnimBlueprint;
	else if (BlueprintAssetClass.Contains(TEXT("ControlRigBlueprint"))) BlueprintResult.Type = ESearchResultType::ControlRigBlueprint;
	else if (ParentHierarchyContains(TEXT("AIController"))) BlueprintResult.Type = ESearchResultType::AIController;
	else if (ParentHierarchyContains(TEXT("GameplayAbility"))) BlueprintResult.Type = ESearchResultType::GameplayAbility;
	else if (ParentHierarchyContains(TEXT("GameplayEffect"))) BlueprintResult.Type = ESearchResultType::GameplayEffect;
	else if (ParentHierarchyContains(TEXT("GameplayCueNotify"))) BlueprintResult.Type = ESearchResultType::GameplayCue;
	else if (ParentHierarchyContains(TEXT("AnimNotify"))) BlueprintResult.Type = ESearchResultType::AnimNotify;
	else BlueprintResult.Type = ESearchResultType::Blueprint;

	BlueprintResult.DisplayName = AssetData.AssetName.ToString();
	BlueprintResult.BlueprintPath = BlueprintPath;
	BlueprintResult.Blueprint = Blueprint;
	OutResults.Add(MoveTemp(BlueprintResult));

	ExtractVariablesFromBlueprint(Blueprint, BlueprintPath, OutResults);
	ExtractFunctionsFromBlueprint(Blueprint, BlueprintPath, OutResults);

	for (int32 ResultIndex = 0; ResultIndex < OutResults.Num(); ++ResultIndex)
	{
		const FString ScopeName = OutResults[ResultIndex].Type == ESearchResultType::LocalVariable
			? OutResults[ResultIndex].GraphName
			: FString();
		OutTypedNameToIndexMap.Add(
			MakeReferenceLookupKey(OutResults[ResultIndex].Type, OutResults[ResultIndex].DisplayName, ScopeName),
			ResultIndex);
	}
}

void FAsyncBlueprintIndexer::ExtractVariablesFromBlueprint(UBlueprint* Blueprint, const FString& BlueprintPath, TArray<FBlueprintSearchResult>& OutResults)
{
	// Safety check - Blueprint may have been invalidated after restore
	if (!IsValid(Blueprint))
	{
		return;
	}

	// Extract variables from NewVariables array
	for (const FBPVariableDescription& Variable : Blueprint->NewVariables)
	{
		// Check if this is a delegate/event dispatcher
		bool bIsDelegate = Variable.VarType.PinCategory == UEdGraphSchema_K2::PC_MCDelegate ||
		                   Variable.VarType.PinCategory == UEdGraphSchema_K2::PC_Delegate;

		FBlueprintSearchResult VarResult;
		VarResult.Type = bIsDelegate ? ESearchResultType::Delegate : ESearchResultType::Variable;
		VarResult.DisplayName = Variable.VarName.ToString();
		VarResult.BlueprintPath = BlueprintPath;
		VarResult.Blueprint = Blueprint;
		VarResult.VariableName = Variable.VarName;
		VarResult.PinType = Variable.VarType;
		VarResult.ContextInfo = bIsDelegate ? TEXT("Event Dispatcher") : Variable.VarType.PinCategory.ToString();
		OutResults.Add(VarResult);
	}

	// Extract local variables from function graphs
	for (UEdGraph* FunctionGraph : Blueprint->FunctionGraphs)
	{
		if (!IsValid(FunctionGraph))
		{
			continue;
		}

		// Find local variables in function entry node
		for (UEdGraphNode* Node : FunctionGraph->Nodes)
		{
			if (!IsValid(Node)) continue;

			if (UK2Node_FunctionEntry* EntryNode = Cast<UK2Node_FunctionEntry>(Node))
			{
				// Extract local variables from the function
				for (const FBPVariableDescription& LocalVar : EntryNode->LocalVariables)
				{
					FBlueprintSearchResult LocalVarResult;
					LocalVarResult.Type = ESearchResultType::LocalVariable;
					LocalVarResult.DisplayName = LocalVar.VarName.ToString();
					LocalVarResult.BlueprintPath = BlueprintPath;
					LocalVarResult.Blueprint = Blueprint;
					LocalVarResult.Graph = FunctionGraph;
					LocalVarResult.GraphName = FunctionGraph->GetName();
					LocalVarResult.VariableName = LocalVar.VarName;
					LocalVarResult.PinType = LocalVar.VarType;
					LocalVarResult.ContextInfo = FString::Printf(TEXT("Local in %s"), *FunctionGraph->GetName());
					LocalVarResult.NodeGuid = EntryNode->NodeGuid;
					OutResults.Add(LocalVarResult);
				}
				break; // Only one entry node per graph
			}
		}
	}
}

void FAsyncBlueprintIndexer::ExtractFunctionsFromBlueprint(UBlueprint* Blueprint, const FString& BlueprintPath, TArray<FBlueprintSearchResult>& OutResults)
{
	// Safety check - Blueprint may have been invalidated after restore
	if (!IsValid(Blueprint))
	{
		return;
	}

	// Skip indexing if Blueprint is being compiled or regenerated - graphs may be in invalid state
	if (Blueprint->bBeingCompiled || Blueprint->bIsRegeneratingOnLoad)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Skipping '%s' - Blueprint is being compiled/regenerated"), *BlueprintPath);
		return;
	}

	int32 InitialCount = OutResults.Num();

	// Extract functions from FunctionGraphs
	// Make a copy of the array to avoid issues if it changes during iteration
	TArray<UEdGraph*> FunctionGraphsCopy = Blueprint->FunctionGraphs;
	for (UEdGraph* FunctionGraph : FunctionGraphsCopy)
	{
		// Multiple safety checks - during Blueprint restore, pointers can pass IsValid but be corrupted
		if (FunctionGraph == nullptr || !IsValid(FunctionGraph) || FunctionGraph->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed))
		{
			continue;
		}

		// Additional check - verify the graph has a valid outer
		if (!IsValid(FunctionGraph->GetOuter()))
		{
			continue;
		}

		FBlueprintSearchResult FuncResult;
		FuncResult.Type = ESearchResultType::Function;
		FuncResult.DisplayName = FunctionGraph->GetName();
		FuncResult.BlueprintPath = BlueprintPath;
		FuncResult.Blueprint = Blueprint;
		FuncResult.Graph = FunctionGraph;
		FuncResult.GraphName = FunctionGraph->GetName();
		FuncResult.ContextInfo = FunctionGraph->GetFName().ToString();

		// Find the entry node for navigation
		for (UEdGraphNode* Node : FunctionGraph->Nodes)
		{
			if (!IsValid(Node)) continue;
			if (UK2Node_FunctionEntry* EntryNode = Cast<UK2Node_FunctionEntry>(Node))
			{
				FuncResult.NodeGuid = EntryNode->NodeGuid;
				break;
			}
		}

		OutResults.Add(FuncResult);
	}

	// Extract macros from MacroGraphs
	// Make a copy of the array to avoid issues if it changes during iteration
	TArray<UEdGraph*> MacroGraphsCopy = Blueprint->MacroGraphs;
	for (UEdGraph* MacroGraph : MacroGraphsCopy)
	{
		// Multiple safety checks - during Blueprint restore, pointers can pass IsValid but be corrupted
		if (MacroGraph == nullptr || !IsValid(MacroGraph) || MacroGraph->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed))
		{
			continue;
		}

		// Additional check - verify the graph has a valid outer
		if (!IsValid(MacroGraph->GetOuter()))
		{
			continue;
		}

		FBlueprintSearchResult MacroResult;
		MacroResult.Type = ESearchResultType::Macro;
		MacroResult.DisplayName = MacroGraph->GetName();
		MacroResult.BlueprintPath = BlueprintPath;
		MacroResult.Blueprint = Blueprint;
		MacroResult.Graph = MacroGraph;
		MacroResult.GraphName = MacroGraph->GetName();
		MacroResult.ContextInfo = MacroGraph->GetFName().ToString();

		// Find the entry node for navigation (macros also use FunctionEntry)
		for (UEdGraphNode* Node : MacroGraph->Nodes)
		{
			if (!IsValid(Node)) continue;
			if (UK2Node_FunctionEntry* EntryNode = Cast<UK2Node_FunctionEntry>(Node))
			{
				MacroResult.NodeGuid = EntryNode->NodeGuid;
				break;
			}
		}

		OutResults.Add(MacroResult);
	}

	// Extract custom events using FBlueprintEditorUtils (searches ALL graphs automatically)
	TArray<UK2Node_CustomEvent*> CustomEventNodes;
	FBlueprintEditorUtils::GetAllNodesOfClass<UK2Node_CustomEvent>(Blueprint, CustomEventNodes);

	for (UK2Node_CustomEvent* EventNode : CustomEventNodes)
	{
		// Use IsValid() to catch stale pointers after Blueprint restore
		if (IsValid(EventNode))
		{
			UEdGraph* EventGraph = EventNode->GetGraph();

			FBlueprintSearchResult EventResult;
			EventResult.Type = ESearchResultType::CustomEvent;
			// Use CustomFunctionName (the actual function name) instead of FullTitle (which includes "Custom Event\n")
			EventResult.DisplayName = EventNode->CustomFunctionName.ToString();
			EventResult.BlueprintPath = BlueprintPath;
			EventResult.Blueprint = Blueprint;
			EventResult.Graph = EventGraph;
			EventResult.GraphName = IsValid(EventGraph) ? EventGraph->GetName() : FString();
			EventResult.NodeGuid = EventNode->NodeGuid;
			EventResult.ContextInfo = IsValid(EventGraph) ? EventGraph->GetFName().ToString() : TEXT("Unknown");
			OutResults.Add(EventResult);
		}
	}

	// Successfully extracted custom events
}

void FAsyncBlueprintIndexer::ExtractReferencesFromGraphs(
	UBlueprint* Blueprint,
	const FString& BlueprintPath,
	TArray<FBlueprintSearchResult>& OutResults,
	TMap<FString, int32>& TypedNameToIndexMap,
	UEdGraph* OnlyGraph,
	int32 StartNodeIndex,
	int32 MaxNodesToProcess)
{
	// Safety check - Blueprint may have been invalidated after restore
	if (!IsValid(Blueprint))
	{
		return;
	}

	// Member names are not globally unique. Preserve the owner encoded in the
	// K2 node so deferred resolution can distinguish homonymous members.
	auto GetMemberOwnerPath = [Blueprint](const FMemberReference& MemberReference) -> FString
	{
		UClass* SelfScope = Blueprint->GeneratedClass ? Blueprint->GeneratedClass : Blueprint->ParentClass;
		if (UClass* MemberParentClass = MemberReference.GetMemberParentClass(SelfScope))
		{
			if (UBlueprint* OwnerBlueprint = Cast<UBlueprint>(MemberParentClass->ClassGeneratedBy))
			{
				return OwnerBlueprint->GetPathName();
			}
		}
		return FString();
	};

	// Iterate through ALL graphs in the blueprint
	TArray<UEdGraph*> AllGraphs;
	Blueprint->GetAllGraphs(AllGraphs);
	if (OnlyGraph)
	{
		AllGraphs.Reset(1);
		AllGraphs.Add(OnlyGraph);
	}

	// Safety limit: Skip blueprints with too many graphs (likely corrupted or extremely complex)
	constexpr int32 MAX_GRAPHS = 200;
	if (AllGraphs.Num() > MAX_GRAPHS)
	{
		UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Blueprint '%s' has %d graphs (max %d), skipping reference extraction for performance"),
			*Blueprint->GetName(), AllGraphs.Num(), MAX_GRAPHS);
		return;
	}

	int32 TotalNodesProcessed = 0;
	constexpr int32 MAX_NODES_PER_BLUEPRINT = 15000;

	for (UEdGraph* Graph : AllGraphs)
	{
		// Use IsValid() to catch stale pointers after Blueprint restore
		if (!IsValid(Graph))
		{
			continue;
		}

		// Safety check: Stop if we've processed too many nodes
		if (TotalNodesProcessed > MAX_NODES_PER_BLUEPRINT)
		{
			UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Blueprint '%s' exceeded max nodes limit (%d), stopping reference extraction"),
				*Blueprint->GetName(), MAX_NODES_PER_BLUEPRINT);
			break;
		}

		// Iterate through all nodes in the graph
		const int32 EndNodeIndex = FMath::Min(Graph->Nodes.Num(), StartNodeIndex + MaxNodesToProcess);
		for (int32 NodeIndex = StartNodeIndex; NodeIndex < EndNodeIndex; ++NodeIndex)
		{
			UEdGraphNode* GraphNode = Graph->Nodes[NodeIndex];
			// Use IsValid() to catch stale pointers after Blueprint restore
			if (!IsValid(GraphNode))
			{
				continue;
			}

			// Increment counter
			TotalNodesProcessed++;

			// Check for function call nodes
			if (UK2Node_CallFunction* CallFunctionNode = Cast<UK2Node_CallFunction>(GraphNode))
			{
				FMemberReference FunctionRef = CallFunctionNode->FunctionReference;
				FString FunctionName = FunctionRef.GetMemberName().ToString();
				const FString TargetOwnerPath = GetMemberOwnerPath(FunctionRef);

				if (FunctionName.IsEmpty())
				{
					continue;
				}

				// Create reference info
				FBlueprintReference Ref;
				Ref.BlueprintPath = BlueprintPath;
				Ref.Blueprint = Blueprint;
				Ref.Graph = Graph;
				Ref.GraphName = Graph->GetFName().ToString();
				Ref.NodeGuid = CallFunctionNode->NodeGuid;
				Ref.ContextInfo = FString::Printf(TEXT("Called in %s"), *Graph->GetName());
				Ref.DisplayName = FString::Printf(TEXT("%s -> %s"), *Graph->GetName(), *FunctionName);

				// Check if it's same-blueprint reference
				int32* IndexPtr = TypedNameToIndexMap.Find(MakeReferenceLookupKey(ESearchResultType::Function, FunctionName));
				if ((TargetOwnerPath.IsEmpty() || TargetOwnerPath == BlueprintPath) && IndexPtr && OutResults.IsValidIndex(*IndexPtr))
				{
					// Same-blueprint reference - add immediately
					OutResults[*IndexPtr].References.Add(Ref);
				}
				else
				{
					// Only add to deferred if NOT same-blueprint (avoid duplicates)
					FDeferredReference DeferredRef;
					DeferredRef.SourceBlueprintPath = BlueprintPath;
					DeferredRef.TargetElementName = FunctionName;
					DeferredRef.TargetOwnerPath = TargetOwnerPath;
					DeferredRef.TargetType = ESearchResultType::Function;
					DeferredRef.ReferenceInfo = Ref;

					FScopeLock Lock(&DeferredReferencesMutex);
					DeferredReferences.Add(DeferredRef);
				}
			}
			// Check for variable get/set nodes
			else if (UK2Node_VariableGet* VarGetNode = Cast<UK2Node_VariableGet>(GraphNode))
			{
				const FMemberReference& VariableReference = VarGetNode->VariableReference;
				FString VariableName = VariableReference.GetMemberName().ToString();
				const FString TargetOwnerPath = GetMemberOwnerPath(VariableReference);
				const FString ScopeName = VariableReference.IsLocalScope() ? VariableReference.GetMemberScopeName() : FString();

				if (!VariableName.IsEmpty())
				{
					// Create reference info
					FBlueprintReference Ref;
					Ref.BlueprintPath = BlueprintPath;
					Ref.Blueprint = Blueprint;
					Ref.Graph = Graph;
					Ref.GraphName = Graph->GetFName().ToString();
					Ref.NodeGuid = VarGetNode->NodeGuid;
					Ref.ContextInfo = FString::Printf(TEXT("Get in %s"), *Graph->GetName());
					Ref.DisplayName = FString::Printf(TEXT("%s -> Get %s"), *Graph->GetName(), *VariableName);

					// Check if it's same-blueprint reference
					int32* IndexPtr = TypedNameToIndexMap.Find(MakeReferenceLookupKey(ESearchResultType::Variable, VariableName, ScopeName));
					if ((TargetOwnerPath.IsEmpty() || TargetOwnerPath == BlueprintPath) && IndexPtr && OutResults.IsValidIndex(*IndexPtr))
					{
						OutResults[*IndexPtr].References.Add(Ref);
					}
					else if (!VariableReference.IsLocalScope())
					{
						// Only add to deferred if NOT same-blueprint (avoid duplicates)
						FDeferredReference DeferredRef;
						DeferredRef.SourceBlueprintPath = BlueprintPath;
						DeferredRef.TargetElementName = VariableName;
						DeferredRef.TargetOwnerPath = TargetOwnerPath;
						DeferredRef.TargetType = ESearchResultType::Variable;
						DeferredRef.ReferenceInfo = Ref;

						FScopeLock Lock(&DeferredReferencesMutex);
						DeferredReferences.Add(DeferredRef);
					}
				}
			}
			else if (UK2Node_VariableSet* VarSetNode = Cast<UK2Node_VariableSet>(GraphNode))
			{
				const FMemberReference& VariableReference = VarSetNode->VariableReference;
				FString VariableName = VariableReference.GetMemberName().ToString();
				const FString TargetOwnerPath = GetMemberOwnerPath(VariableReference);
				const FString ScopeName = VariableReference.IsLocalScope() ? VariableReference.GetMemberScopeName() : FString();

				if (!VariableName.IsEmpty())
				{
					// Create reference info
					FBlueprintReference Ref;
					Ref.BlueprintPath = BlueprintPath;
					Ref.Blueprint = Blueprint;
					Ref.Graph = Graph;
					Ref.GraphName = Graph->GetFName().ToString();
					Ref.NodeGuid = VarSetNode->NodeGuid;
					Ref.ContextInfo = FString::Printf(TEXT("Set in %s"), *Graph->GetName());
					Ref.DisplayName = FString::Printf(TEXT("%s -> Set %s"), *Graph->GetName(), *VariableName);

					// Check if it's same-blueprint reference
					int32* IndexPtr = TypedNameToIndexMap.Find(MakeReferenceLookupKey(ESearchResultType::Variable, VariableName, ScopeName));
					if ((TargetOwnerPath.IsEmpty() || TargetOwnerPath == BlueprintPath) && IndexPtr && OutResults.IsValidIndex(*IndexPtr))
					{
						OutResults[*IndexPtr].References.Add(Ref);
					}
					else if (!VariableReference.IsLocalScope())
					{
						// Only add to deferred if NOT same-blueprint (avoid duplicates)
						FDeferredReference DeferredRef;
						DeferredRef.SourceBlueprintPath = BlueprintPath;
						DeferredRef.TargetElementName = VariableName;
						DeferredRef.TargetOwnerPath = TargetOwnerPath;
						DeferredRef.TargetType = ESearchResultType::Variable;
						DeferredRef.ReferenceInfo = Ref;

						FScopeLock Lock(&DeferredReferencesMutex);
						DeferredReferences.Add(DeferredRef);
					}
				}
			}
			// Check for custom event calls
			else if (UK2Node_CustomEvent* CustomEventNode = Cast<UK2Node_CustomEvent>(GraphNode))
			{
				FString EventName = CustomEventNode->CustomFunctionName.ToString();

				if (!EventName.IsEmpty())
				{
					// This is where a custom event is DEFINED, not called
					// We don't need to track this as a reference
				}
			}
			// Check for macro instance nodes
			else if (UK2Node_MacroInstance* MacroNode = Cast<UK2Node_MacroInstance>(GraphNode))
			{
				UEdGraph* MacroGraph = MacroNode->GetMacroGraph();
				FName MacroName = MacroGraph ? MacroGraph->GetFName() : NAME_None;
				UBlueprint* MacroOwner = MacroGraph ? FBlueprintEditorUtils::FindBlueprintForGraph(MacroGraph) : nullptr;
				const FString TargetOwnerPath = MacroOwner ? MacroOwner->GetPathName() : FString();

				if (MacroName != NAME_None)
				{
					FString MacroNameStr = MacroName.ToString();

					// Create reference info
					FBlueprintReference Ref;
					Ref.BlueprintPath = BlueprintPath;
					Ref.Blueprint = Blueprint;
					Ref.Graph = Graph;
					Ref.GraphName = Graph->GetFName().ToString();
					Ref.NodeGuid = MacroNode->NodeGuid;
					Ref.ContextInfo = FString::Printf(TEXT("Macro instance in %s"), *Graph->GetName());
					Ref.DisplayName = FString::Printf(TEXT("%s -> %s"), *Graph->GetName(), *MacroNameStr);

					// Check if it's same-blueprint reference
					int32* IndexPtr = TypedNameToIndexMap.Find(MakeReferenceLookupKey(ESearchResultType::Macro, MacroNameStr));
					if ((TargetOwnerPath.IsEmpty() || TargetOwnerPath == BlueprintPath) && IndexPtr && OutResults.IsValidIndex(*IndexPtr))
					{
						OutResults[*IndexPtr].References.Add(Ref);
					}
					else
					{
						// Only add to deferred if NOT same-blueprint (avoid duplicates)
						FDeferredReference DeferredRef;
						DeferredRef.SourceBlueprintPath = BlueprintPath;
						DeferredRef.TargetElementName = MacroNameStr;
						DeferredRef.TargetOwnerPath = TargetOwnerPath;
						DeferredRef.TargetType = ESearchResultType::Macro;
						DeferredRef.ReferenceInfo = Ref;

						FScopeLock Lock(&DeferredReferencesMutex);
						DeferredReferences.Add(DeferredRef);
					}
				}
			}
			// Check for Event Dispatcher calls (Call, Bind, Unbind, etc.)
			else if (UK2Node* K2Node = Cast<UK2Node>(GraphNode))
			{
				// Event dispatchers use various node types, check the class name
				FString NodeClassName = K2Node->GetClass()->GetName();

				// Check if it's any delegate/event dispatcher node
				if (NodeClassName.Contains(TEXT("Delegate")) || NodeClassName.Contains(TEXT("Event")))
				{
					// Try to get delegate/event name from the node
					FString DelegateName;
					FString TargetOwnerPath;

					// Most delegate nodes have a DelegateReference member
					if (UK2Node_BaseMCDelegate* DelegateNode = Cast<UK2Node_BaseMCDelegate>(K2Node))
					{
						DelegateName = DelegateNode->DelegateReference.GetMemberName().ToString();
						TargetOwnerPath = GetMemberOwnerPath(DelegateNode->DelegateReference);
					}
					// Fallback: try to get from node title
					else
					{
						FText NodeTitle = K2Node->GetNodeTitle(ENodeTitleType::ListView);
						DelegateName = NodeTitle.ToString();
						// Extract delegate name from title (usually "Call [DelegateName]" or "Bind [DelegateName]")
						if (DelegateName.Contains(TEXT(" ")))
						{
							int32 SpaceIndex;
							if (DelegateName.FindLastChar(TEXT(' '), SpaceIndex))
							{
								DelegateName = DelegateName.RightChop(SpaceIndex + 1);
							}
						}
					}

					if (!DelegateName.IsEmpty() && !DelegateName.Contains(TEXT("self")))
					{
						// Determine the action type from the node class
						FString ActionType = TEXT("Used");
						if (NodeClassName.Contains(TEXT("Call"))) ActionType = TEXT("Called");
						else if (NodeClassName.Contains(TEXT("Assign")) || NodeClassName.Contains(TEXT("Bind"))) ActionType = TEXT("Bound");
						else if (NodeClassName.Contains(TEXT("Clear")) || NodeClassName.Contains(TEXT("Unbind"))) ActionType = TEXT("Unbound");
						else if (NodeClassName.Contains(TEXT("Add"))) ActionType = TEXT("Added");
						else if (NodeClassName.Contains(TEXT("Remove"))) ActionType = TEXT("Removed");

						// Create reference info
						FBlueprintReference Ref;
						Ref.BlueprintPath = BlueprintPath;
						Ref.Blueprint = Blueprint;
						Ref.Graph = Graph;
						Ref.GraphName = Graph->GetFName().ToString();
						Ref.NodeGuid = K2Node->NodeGuid;
						Ref.ContextInfo = FString::Printf(TEXT("%s in %s"), *ActionType, *Graph->GetName());
						Ref.DisplayName = FString::Printf(TEXT("%s -> %s %s"), *Graph->GetName(), *ActionType, *DelegateName);

						// Check if it's same-blueprint reference
						int32* IndexPtr = TypedNameToIndexMap.Find(MakeReferenceLookupKey(ESearchResultType::Delegate, DelegateName));
						if ((TargetOwnerPath.IsEmpty() || TargetOwnerPath == BlueprintPath) && IndexPtr && OutResults.IsValidIndex(*IndexPtr))
						{
							OutResults[*IndexPtr].References.Add(Ref);
						}
						else
						{
							// Add to deferred - could be an event dispatcher from another blueprint
							FDeferredReference DeferredRef;
							DeferredRef.SourceBlueprintPath = BlueprintPath;
							DeferredRef.TargetElementName = DelegateName;
							DeferredRef.TargetOwnerPath = TargetOwnerPath;
							DeferredRef.TargetType = ESearchResultType::Delegate;
							DeferredRef.ReferenceInfo = Ref;

							FScopeLock Lock(&DeferredReferencesMutex);
							DeferredReferences.Add(DeferredRef);
						}
					}
				}
			}
		}
	}
}

void FAsyncBlueprintIndexer::ExtractNodesAndPinValues(
	UBlueprint* Blueprint,
	const FString& BlueprintPath,
	TArray<FBlueprintSearchResult>& OutResults,
	UEdGraph* OnlyGraph,
	int32 StartNodeIndex,
	int32 MaxNodesToProcess)
{
	if (!IsValid(Blueprint))
	{
		return;
	}

	// Collect ALL graphs (delegates, interfaces, child graphs, extensions, etc.)
	// Using GetAllGraphs() instead of manual collection to match engine's own traversal
	TArray<UEdGraph*> AllGraphs;
	Blueprint->GetAllGraphs(AllGraphs);
	if (OnlyGraph)
	{
		AllGraphs.Reset(1);
		AllGraphs.Add(OnlyGraph);
	}

	// Track unique node titles to avoid massive duplication (one entry per unique title per BP)
	// Maps NodeTitle -> (GraphName, NodeGuid) of first occurrence
	TMap<FString, TPair<FString, FGuid>> IndexedNodeTitles;

	// Track unique pin values
	// Maps PinValue -> (NodeTitle, GraphName, NodeGuid)
	TMap<FString, FString> IndexedPinValues;

	// Maximum nodes to process per blueprint (safety limit)
	constexpr int32 MAX_NODES = 10000;
	int32 NodesProcessed = 0;

	for (UEdGraph* Graph : AllGraphs)
	{
		if (!IsValid(Graph))
		{
			continue;
		}

		FString GraphName = Graph->GetFName().ToString();

		const int32 EndNodeIndex = FMath::Min(Graph->Nodes.Num(), StartNodeIndex + MaxNodesToProcess);
		for (int32 NodeIndex = StartNodeIndex; NodeIndex < EndNodeIndex; ++NodeIndex)
		{
			UEdGraphNode* Node = Graph->Nodes[NodeIndex];
			if (!IsValid(Node))
			{
				continue;
			}

			// Safety limit
			if (++NodesProcessed > MAX_NODES)
			{
				break;
			}

			// Check for comment nodes BEFORE the UK2Node cast
			// UEdGraphNode_Comment inherits from UEdGraphNode (NOT UK2Node), so it would be skipped
			if (UEdGraphNode_Comment* CommentNode = Cast<UEdGraphNode_Comment>(Node))
			{
				// Use GetNodeTitle (like QuickSearchPro) - NodeComment can be empty
				// while GetNodeTitle returns the actual displayed text
				FString CommentText = CommentNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString();
				if (!CommentText.IsEmpty())
				{
					FBlueprintSearchResult CommentResult;
					CommentResult.Type = ESearchResultType::Comment;
					// Truncate long comments to save memory in the index
					if (CommentText.Len() > 200)
					{
						CommentText.LeftInline(200);
					}
					CommentResult.DisplayName = CommentText;
					CommentResult.BlueprintPath = BlueprintPath;
					CommentResult.Blueprint = Blueprint;
					CommentResult.Graph = Graph;
					CommentResult.GraphName = GraphName;
					CommentResult.NodeGuid = CommentNode->NodeGuid;
					CommentResult.ContextInfo = FString::Printf(TEXT("Comment in %s"), *GraphName);
					CommentResult.OwnerBlueprintName = Blueprint->GetName();
					OutResults.Add(CommentResult);
				}
				continue;
			}

			UK2Node* K2Node = Cast<UK2Node>(Node);
			if (!K2Node)
			{
				continue;
			}

			// Get node title for indexing
			FText NodeTitleText = K2Node->GetNodeTitle(ENodeTitleType::ListView);
			FString NodeTitle = NodeTitleText.ToString();

			// Skip empty titles and common structural nodes
			if (NodeTitle.IsEmpty() ||
				NodeTitle == TEXT("Sequence") ||
				NodeTitle == TEXT("Branch") ||
				NodeTitle == TEXT("Return Node") ||
				NodeTitle.StartsWith(TEXT("Entry")))
			{
				// Still process pins for these nodes
			}
			else
			{
				// Index the node title if not already indexed in this blueprint
				if (!IndexedNodeTitles.Contains(NodeTitle))
				{
					IndexedNodeTitles.Add(NodeTitle, TPair<FString, FGuid>(GraphName, K2Node->NodeGuid));

					FBlueprintSearchResult NodeResult;
					NodeResult.Type = ESearchResultType::Node;
					NodeResult.DisplayName = NodeTitle;
					NodeResult.BlueprintPath = BlueprintPath;
					NodeResult.Blueprint = Blueprint;
					NodeResult.Graph = Graph;
					NodeResult.GraphName = GraphName;
					NodeResult.NodeGuid = K2Node->NodeGuid;
					NodeResult.ContextInfo = FString::Printf(TEXT("Node in %s"), *GraphName);
					NodeResult.OwnerBlueprintName = Blueprint->GetName();
					OutResults.Add(NodeResult);
				}
			}

			// Process pin default values
			for (UEdGraphPin* Pin : K2Node->Pins)
			{
				if (!Pin || Pin->Direction != EGPD_Input)
				{
					continue;
				}

				// Get the default value
				FString DefaultValue = Pin->DefaultValue;
				if (DefaultValue.IsEmpty())
				{
					// Also check DefaultTextValue for text pins
					if (!Pin->DefaultTextValue.IsEmpty())
					{
						DefaultValue = Pin->DefaultTextValue.ToString();
					}
				}

				// Skip empty values, common values, and very short values
				if (DefaultValue.IsEmpty() ||
					DefaultValue.Len() < 2 ||
					DefaultValue == TEXT("None") ||
					DefaultValue == TEXT("0") ||
					DefaultValue == TEXT("1") ||
					DefaultValue == TEXT("0.0") ||
					DefaultValue == TEXT("1.0") ||
					DefaultValue == TEXT("true") ||
					DefaultValue == TEXT("false") ||
					DefaultValue == TEXT("0,0,0") ||
					DefaultValue == TEXT("1,1,1"))
				{
					continue;
				}

				// Also skip if the value is the same as the pin name (common pattern)
				if (DefaultValue.Equals(Pin->PinName.ToString(), ESearchCase::IgnoreCase))
				{
					continue;
				}

				// Index unique pin values
				if (!IndexedPinValues.Contains(DefaultValue))
				{
					IndexedPinValues.Add(DefaultValue, NodeTitle);

					// Create a searchable entry for the pin value
					FBlueprintSearchResult PinResult;
					PinResult.Type = ESearchResultType::Node;
					PinResult.DisplayName = DefaultValue;
					PinResult.BlueprintPath = BlueprintPath;
					PinResult.Blueprint = Blueprint;
					PinResult.Graph = Graph;
					PinResult.GraphName = GraphName;
					PinResult.NodeGuid = K2Node->NodeGuid;
					PinResult.ContextInfo = FString::Printf(TEXT("Pin value in %s (%s)"), *NodeTitle, *Pin->PinName.ToString());
					PinResult.OwnerBlueprintName = Blueprint->GetName();
					OutResults.Add(PinResult);
				}
			}
		}

		if (NodesProcessed > MAX_NODES)
		{
			UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Blueprint '%s' exceeded max nodes limit for node/pin indexing"), *Blueprint->GetName());
			break;
		}
	}
}

TArray<FBlueprintSearchResult> FAsyncBlueprintIndexer::ExtractSearchResults(const FAssetData& AssetData)
{
	TArray<FBlueprintSearchResult> NewResults;
	FString AssetPath = AssetData.GetObjectPathString();

	// Add the asset itself
	FBlueprintSearchResult AssetResult;

	// Determine the correct type based on asset class
	FString AssetClassStr = AssetData.AssetClassPath.ToString();
	bool bTypeFound = true;

	//========================================================================
	// Materials (check specific types before generic Material)
	//========================================================================
	if (AssetClassStr.Contains(TEXT("MaterialInstanceConstant")) || AssetClassStr.Contains(TEXT("MaterialInstanceDynamic")))
	{
		AssetResult.Type = ESearchResultType::MaterialInstance;
	}
	else if (AssetClassStr.Contains(TEXT("MaterialFunction")))
	{
		AssetResult.Type = ESearchResultType::MaterialFunction;
	}
	else if (AssetClassStr.Contains(TEXT("Material")))
	{
		AssetResult.Type = ESearchResultType::Material;
	}
	//========================================================================
	// Textures (check specific types before generic Texture)
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("TextureCube")))
	{
		AssetResult.Type = ESearchResultType::TextureCube;
	}
	else if (AssetClassStr.Contains(TEXT("TextureRenderTarget")) || AssetClassStr.Contains(TEXT("CanvasRenderTarget")))
	{
		AssetResult.Type = ESearchResultType::TextureRenderTarget;
	}
	else if (AssetClassStr.Contains(TEXT("MediaTexture")))
	{
		AssetResult.Type = ESearchResultType::MediaTexture;
	}
	else if (AssetClassStr.Contains(TEXT("RuntimeVirtualTexture")))
	{
		AssetResult.Type = ESearchResultType::RuntimeVirtualTexture;
	}
	else if (AssetClassStr.Contains(TEXT("Texture")) || AssetClassStr == TEXT("/Script/Engine.Texture2D"))
	{
		AssetResult.Type = ESearchResultType::Texture;
	}
	//========================================================================
	// Meshes
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("StaticMesh")) || AssetClassStr == TEXT("/Script/Engine.StaticMesh"))
	{
		AssetResult.Type = ESearchResultType::StaticMesh;
	}
	else if (AssetClassStr.Contains(TEXT("SkeletalMesh")) || AssetClassStr == TEXT("/Script/Engine.SkeletalMesh"))
	{
		AssetResult.Type = ESearchResultType::SkeletalMesh;
	}
	//========================================================================
	// Animation (check specific types - order matters!)
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("AimOffsetBlendSpace")) || AssetClassStr.Contains(TEXT("AimOffset")))
	{
		AssetResult.Type = ESearchResultType::AimOffset;
	}
	else if (AssetClassStr.Contains(TEXT("BlendSpace1D")))
	{
		AssetResult.Type = ESearchResultType::BlendSpace1D;
	}
	else if (AssetClassStr.Contains(TEXT("BlendSpace")))
	{
		AssetResult.Type = ESearchResultType::BlendSpace;
	}
	else if (AssetClassStr.Contains(TEXT("AnimMontage")))
	{
		AssetResult.Type = ESearchResultType::AnimMontage;
	}
	else if (AssetClassStr.Contains(TEXT("AnimComposite")))
	{
		AssetResult.Type = ESearchResultType::AnimComposite;
	}
	else if (AssetClassStr.Contains(TEXT("PoseAsset")))
	{
		AssetResult.Type = ESearchResultType::PoseAsset;
	}
	else if (AssetClassStr.Contains(TEXT("AnimSequence")))
	{
		AssetResult.Type = ESearchResultType::AnimSequence;
	}
	//========================================================================
	// Audio (check specific types before generic Sound)
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("SoundCue")))
	{
		AssetResult.Type = ESearchResultType::SoundCue;
	}
	else if (AssetClassStr.Contains(TEXT("SoundWave")))
	{
		AssetResult.Type = ESearchResultType::SoundWave;
	}
	else if (AssetClassStr.Contains(TEXT("SoundClass")))
	{
		AssetResult.Type = ESearchResultType::SoundClass;
	}
	else if (AssetClassStr.Contains(TEXT("SoundMix")))
	{
		AssetResult.Type = ESearchResultType::SoundMix;
	}
	else if (AssetClassStr.Contains(TEXT("DialogueWave")))
	{
		AssetResult.Type = ESearchResultType::DialogueWave;
	}
	else if (AssetClassStr.Contains(TEXT("ReverbEffect")))
	{
		AssetResult.Type = ESearchResultType::ReverbEffect;
	}
	else if (AssetClassStr.Contains(TEXT("SoundAttenuation")))
	{
		AssetResult.Type = ESearchResultType::SoundAttenuation;
	}
	else if (AssetClassStr.Contains(TEXT("SoundConcurrency")))
	{
		AssetResult.Type = ESearchResultType::SoundConcurrency;
	}
	else if (AssetClassStr.Contains(TEXT("MetaSoundSource")))
	{
		AssetResult.Type = ESearchResultType::MetaSoundSource;
	}
	else if (AssetClassStr.Contains(TEXT("MetaSoundPatch")))
	{
		AssetResult.Type = ESearchResultType::MetaSoundPatch;
	}
	else if (AssetClassStr.Contains(TEXT("SoundModulationPatch")) || AssetClassStr.Contains(TEXT("SoundModulation")))
	{
		AssetResult.Type = ESearchResultType::SoundModulation;
	}
	else if (AssetClassStr.Contains(TEXT("Sound")))
	{
		AssetResult.Type = ESearchResultType::Sound;
	}
	//========================================================================
	// VFX
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("ParticleSystem")) || AssetClassStr == TEXT("/Script/Engine.ParticleSystem"))
	{
		AssetResult.Type = ESearchResultType::ParticleSystem;
	}
	else if (AssetClassStr.Contains(TEXT("NiagaraEmitter")))
	{
		AssetResult.Type = ESearchResultType::NiagaraEmitter;
	}
	else if (AssetClassStr.Contains(TEXT("NiagaraSystem")) || AssetClassStr == TEXT("/Script/Niagara.NiagaraSystem"))
	{
		AssetResult.Type = ESearchResultType::NiagaraSystem;
	}
	else if (AssetClassStr.Contains(TEXT("NiagaraScript")))
	{
		AssetResult.Type = ESearchResultType::NiagaraScript;
	}
	//========================================================================
	// AI
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("BehaviorTree")))
	{
		AssetResult.Type = ESearchResultType::BehaviorTree;
	}
	else if (AssetClassStr.Contains(TEXT("BlackboardData")))
	{
		AssetResult.Type = ESearchResultType::BlackboardData;
	}
	else if (AssetClassStr.Contains(TEXT("EnvQuery")) || AssetClassStr.Contains(TEXT("EnvironmentQuery")))
	{
		AssetResult.Type = ESearchResultType::EnvQuery;
	}
	//========================================================================
	// Input (Enhanced Input System)
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("InputAction")))
	{
		AssetResult.Type = ESearchResultType::InputAction;
	}
	else if (AssetClassStr.Contains(TEXT("InputMappingContext")))
	{
		AssetResult.Type = ESearchResultType::InputMappingContext;
	}
	//========================================================================
	// World & Levels
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("LevelSequence")))
	{
		AssetResult.Type = ESearchResultType::LevelSequence;
	}
	else if (AssetClassStr.Contains(TEXT("World")) || AssetClassStr == TEXT("/Script/Engine.World"))
	{
		AssetResult.Type = ESearchResultType::Map;
	}
	//========================================================================
	// Physics
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("PhysicsAsset")))
	{
		AssetResult.Type = ESearchResultType::PhysicsAsset;
	}
	else if (AssetClassStr.Contains(TEXT("PhysicalMaterial")))
	{
		AssetResult.Type = ESearchResultType::PhysicalMaterial;
	}
	//========================================================================
	// Curves
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("CurveLinearColor")))
	{
		AssetResult.Type = ESearchResultType::CurveLinearColor;
	}
	else if (AssetClassStr.Contains(TEXT("CurveVector")))
	{
		AssetResult.Type = ESearchResultType::CurveVector;
	}
	else if (AssetClassStr.Contains(TEXT("CurveFloat")) || AssetClassStr.Contains(TEXT("CurveBase")))
	{
		AssetResult.Type = ESearchResultType::CurveFloat;
	}
	//========================================================================
	// Data Assets
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("MirrorDataTable")))
	{
		AssetResult.Type = ESearchResultType::MirrorDataTable;
	}
	else if (AssetClassStr.Contains(TEXT("DataTable")) || AssetClassStr == TEXT("/Script/Engine.DataTable"))
	{
		AssetResult.Type = ESearchResultType::DataTable;
	}
	else if (AssetClassStr.Contains(TEXT("UserDefinedStruct")))
	{
		AssetResult.Type = ESearchResultType::Struct;
	}
	else if (AssetClassStr.Contains(TEXT("UserDefinedEnum")))
	{
		AssetResult.Type = ESearchResultType::Enum;
	}
	else if (AssetClassStr.Contains(TEXT("StateTree")))
	{
		AssetResult.Type = ESearchResultType::StateTree;
	}
	else if (AssetClassStr.Contains(TEXT("SmartObjectDefinition")))
	{
		AssetResult.Type = ESearchResultType::SmartObjectDefinition;
	}
	//========================================================================
	// Media
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("MediaPlayer")))
	{
		AssetResult.Type = ESearchResultType::MediaPlayer;
	}
	else if (AssetClassStr.Contains(TEXT("FileMediaSource")))
	{
		AssetResult.Type = ESearchResultType::FileMediaSource;
	}
	else if (AssetClassStr.Contains(TEXT("StreamMediaSource")) || AssetClassStr.Contains(TEXT("PlatformMediaSource")))
	{
		AssetResult.Type = ESearchResultType::StreamMediaSource;
	}
	else if (AssetClassStr.Contains(TEXT("ImgMediaSource")))
	{
		AssetResult.Type = ESearchResultType::ImgMediaSource;
	}
	else if (AssetClassStr.Contains(TEXT("MediaSource")))
	{
		AssetResult.Type = ESearchResultType::MediaSource;
	}
	//========================================================================
	// Foliage & Landscape
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("FoliageType")))
	{
		AssetResult.Type = ESearchResultType::FoliageType;
	}
	else if (AssetClassStr.Contains(TEXT("LandscapeLayerInfoObject")))
	{
		AssetResult.Type = ESearchResultType::LandscapeLayerInfoObject;
	}
	else if (AssetClassStr.Contains(TEXT("LandscapeLayer")))
	{
		AssetResult.Type = ESearchResultType::LandscapeLayer;
	}
	else if (AssetClassStr.Contains(TEXT("LandscapeGrassType")))
	{
		AssetResult.Type = ESearchResultType::LandscapeGrassType;
	}
	else if (AssetClassStr.Contains(TEXT("ProceduralFoliageSpawner")))
	{
		AssetResult.Type = ESearchResultType::ProceduralFoliage;
	}
	else if (AssetClassStr.Contains(TEXT("PCGGraph")))
	{
		AssetResult.Type = ESearchResultType::PCGGraph;
	}
	//========================================================================
	// Paper2D
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("PaperSprite")))
	{
		AssetResult.Type = ESearchResultType::PaperSprite;
	}
	else if (AssetClassStr.Contains(TEXT("PaperFlipbook")))
	{
		AssetResult.Type = ESearchResultType::PaperFlipbook;
	}
	else if (AssetClassStr.Contains(TEXT("PaperTileSet")))
	{
		AssetResult.Type = ESearchResultType::PaperTileSet;
	}
	else if (AssetClassStr.Contains(TEXT("PaperTileMap")))
	{
		AssetResult.Type = ESearchResultType::PaperTileMap;
	}
	//========================================================================
	// ControlRig
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("ControlRigBlueprint")))
	{
		AssetResult.Type = ESearchResultType::ControlRigBlueprint;
	}
	else if (AssetClassStr.Contains(TEXT("ControlRigSequence")))
	{
		AssetResult.Type = ESearchResultType::ControlRigSequence;
	}
	else if (AssetClassStr.Contains(TEXT("ControlRigPoseAsset")) || AssetClassStr.Contains(TEXT("ControlRigPose")))
	{
		AssetResult.Type = ESearchResultType::ControlRigPose;
	}
	//========================================================================
	// Chaos / Geometry
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("GeometryCollection")))
	{
		AssetResult.Type = ESearchResultType::GeometryCollection;
	}
	else if (AssetClassStr.Contains(TEXT("ChaosCache")) || AssetClassStr.Contains(TEXT("ChaosCacheCollection")))
	{
		AssetResult.Type = ESearchResultType::ChaosCache;
	}
	else if (AssetClassStr.Contains(TEXT("FieldSystem")))
	{
		AssetResult.Type = ESearchResultType::FieldSystem;
	}
	else if (AssetClassStr.Contains(TEXT("GeometryCache")))
	{
		AssetResult.Type = ESearchResultType::GeometryCache;
	}
	//========================================================================
	// Gameplay Abilities
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("GameplayAbility")) && AssetClassStr.Contains(TEXT("Blueprint")))
	{
		AssetResult.Type = ESearchResultType::GameplayAbility;
	}
	else if (AssetClassStr.Contains(TEXT("GameplayEffect")))
	{
		AssetResult.Type = ESearchResultType::GameplayEffect;
	}
	else if (AssetClassStr.Contains(TEXT("GameplayCueNotify")))
	{
		AssetResult.Type = ESearchResultType::GameplayCue;
	}
	//========================================================================
	// Skeletal / Animation Extra
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("Skeleton")) && !AssetClassStr.Contains(TEXT("Mesh")))
	{
		AssetResult.Type = ESearchResultType::Skeleton;
	}
	else if (AssetClassStr.Contains(TEXT("IKRetargeter")))
	{
		AssetResult.Type = ESearchResultType::IKRetargeter;
	}
	else if (AssetClassStr.Contains(TEXT("IKRigDefinition")) || AssetClassStr.Contains(TEXT("IKRig")))
	{
		AssetResult.Type = ESearchResultType::IKRig;
	}
	else if (AssetClassStr.Contains(TEXT("AnimNotify")))
	{
		AssetResult.Type = ESearchResultType::AnimNotify;
	}
	else if (AssetClassStr.Contains(TEXT("MotionWarping")))
	{
		AssetResult.Type = ESearchResultType::MotionWarpingAsset;
	}
	//========================================================================
	// UE5 New Features
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("MassEntityConfigAsset")) || AssetClassStr.Contains(TEXT("MassEntityConfig")))
	{
		AssetResult.Type = ESearchResultType::MassEntityConfig;
	}
	//========================================================================
	// Misc Rendering
	//========================================================================
	else if (AssetClassStr.Contains(TEXT("SubsurfaceProfile")))
	{
		AssetResult.Type = ESearchResultType::SubsurfaceProfile;
	}
	else if (AssetClassStr.Contains(TEXT("VolumetricCloud")))
	{
		AssetResult.Type = ESearchResultType::VolumetricCloud;
	}
	else if (AssetClassStr.Contains(TEXT("DataAsset")) || AssetClassStr.Contains(TEXT("PrimaryDataAsset")))
	{
		AssetResult.Type = ESearchResultType::DataAsset;
	}
	else
	{
		// Unknown asset type - skip it (don't index everything as DataAsset)
		// Only index tags for unknown types
		bTypeFound = false;
		IndexAssetTags(AssetData, NewResults);
		return NewResults;
	}

	AssetResult.DisplayName = AssetData.AssetName.ToString();
	AssetResult.BlueprintPath = AssetPath;
	NewResults.Add(AssetResult);

	// Index asset tags
	IndexAssetTags(AssetData, NewResults);

	return NewResults;
}

void FAsyncBlueprintIndexer::IndexAssetTags(const FAssetData& AssetData, TArray<FBlueprintSearchResult>& OutResults)
{
	if (!bShouldIndexAssetTags || MaxAssetTagsPerAsset <= 0)
	{
		return;
	}

	// Blacklist of internal engine metadata tags that shouldn't be searchable
	static const TSet<FName> InternalTagsBlacklist = {
		FName("GeneratedClass"),
		FName("ImplementedInterfaces"),
		FName("BlueprintPath"),
		FName("ParentClass"),
		FName("NativeParentClass"),
		FName("NumReplicatedProperties"),
		FName("BlueprintType"),
		FName("BlueprintDescription"),
		FName("IsDataOnly"),
		FName("FiBData"),
		FName("CookedPackageNamesHash"),
		FName("NativeClass"),
		FName("ClassFlags"),
		FName("BlueprintSystemVersion"),
		FName("HasNativizedParent")
	};

	FString AssetPath = AssetData.GetObjectPathString();
	TArray<TPair<FName, FString>> SearchableTags;
	SearchableTags.Reserve(AssetData.TagsAndValues.Num());

	for (const auto& TagPair : AssetData.TagsAndValues)
	{
		// Skip internal engine tags
		if (InternalTagsBlacklist.Contains(TagPair.Key) ||
			AssetTagBlockList.Contains(TagPair.Key) ||
			(!AssetTagAllowList.IsEmpty() && !AssetTagAllowList.Contains(TagPair.Key)))
		{
			++SkippedAssetTagCount;
			continue;
		}

		FString TagValue = TagPair.Value.AsString();
		if (!TagValue.IsEmpty())
		{
			SearchableTags.Emplace(TagPair.Key, MoveTemp(TagValue));
		}
	}

	// Asset Registry tag iteration order is not a stable API. Sort before applying
	// the cap so identical assets always produce the same searchable metadata.
	SearchableTags.Sort([](const TPair<FName, FString>& A, const TPair<FName, FString>& B)
	{
		return A.Key.LexicalLess(B.Key);
	});

	const int32 TagsToAdd = FMath::Min(SearchableTags.Num(), MaxAssetTagsPerAsset);
	SkippedAssetTagCount += SearchableTags.Num() - TagsToAdd;
	for (int32 TagIndex = 0; TagIndex < TagsToAdd; ++TagIndex)
	{
		TPair<FName, FString>& SearchableTag = SearchableTags[TagIndex];
		if (SearchableTag.Value.Len() > MaxAssetTagValueLength)
		{
#if UE_VERSION_OLDER_THAN(5, 4, 0)
			SearchableTag.Value.LeftInline(MaxAssetTagValueLength, false);
#else
			SearchableTag.Value.LeftInline(MaxAssetTagValueLength, EAllowShrinking::No);
#endif
			++TruncatedAssetTagCount;
		}

		FBlueprintSearchResult TagResult;
		TagResult.Type = ESearchResultType::AssetTag;
		TagResult.DisplayName = SearchableTag.Key.ToString();
		TagResult.BlueprintPath = AssetPath;
		TagResult.ContextInfo = MoveTemp(SearchableTag.Value);
		OutResults.Add(MoveTemp(TagResult));
		++IndexedAssetTagCount;
	}
}

bool FAsyncBlueprintIndexer::IsBlueprintAsset(const FAssetData& AssetData) const
{
	// Check if this is a Blueprint or any Blueprint-derived class (WidgetBlueprint, AnimBlueprint, etc.)
	FTopLevelAssetPath BlueprintPath = UBlueprint::StaticClass()->GetClassPathName();

	// Exact match
	if (AssetData.AssetClassPath == BlueprintPath)
	{
		return true;
	}

	// Check for known Blueprint subclasses. Behavior Trees and Blackboards are
	// regular assets and must go through ExtractSearchResults().
	static const TSet<FTopLevelAssetPath> BlueprintSubclasses = {
		FTopLevelAssetPath(TEXT("/Script/UMGEditor"), TEXT("WidgetBlueprint")),
		FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("AnimBlueprint")),
		FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("Blueprint")),
		FTopLevelAssetPath(TEXT("/Script/ControlRigDeveloper"), TEXT("ControlRigBlueprint"))
	};

	if (BlueprintSubclasses.Contains(AssetData.AssetClassPath))
	{
		return true;
	}

	// Fallback: Check if the AssetClass tag indicates it's a blueprint
	FString AssetClassStr = AssetData.AssetClassPath.ToString();
	return AssetClassStr.Contains(TEXT("Blueprint"));
}

void FAsyncBlueprintIndexer::CheckIfComplete(uint64 Generation)
{
	if (!IsWorkCurrent(Generation)) return;

	int32 Pending = 0;
	{
		FScopeLock Lock(&PendingAssetsMutex);
		Pending = PendingAssets.Num();
	}

	if (Pending == 0)
	{
		// Cleanup completed handles before counting (prevents memory accumulation)
		CleanupStaleLoadHandles();

		// CRITICAL: Also check if all async blueprint loads have completed
		int32 ActiveLoads = 0;
		{
			FScopeLock Lock(&LoadHandlesMutex);
			// Count only handles that haven't completed yet
			for (const TSharedPtr<FStreamableHandle>& Handle : ActiveLoadHandles)
			{
				if (Handle.IsValid() && !Handle->HasLoadCompleted())
				{
					ActiveLoads++;
				}
			}
		}

		if (ActiveLoads > 0)
		{
			// Still have active blueprint loads, wait for them to complete
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Waiting for %d async blueprint loads to complete..."), ActiveLoads);

			// Use FTSTicker which survives level changes (unlike World TimerManager)
			if (CompletionCheckTickerHandle.IsValid())
			{
				FTSTicker::GetCoreTicker().RemoveTicker(CompletionCheckTickerHandle);
			}
			TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
			CompletionCheckTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
				FTickerDelegate::CreateLambda([WeakIndexer, Generation](float)
				{
					if (TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin())
					{
						StrongThis->CompletionCheckTickerHandle.Reset();
						StrongThis->CheckIfComplete(Generation);
					}
					return false; // One-shot
				}),
				0.5f);

			return;
		}

		// The last partial batch may contain fewer than the normal checkpoint
		// size. Release it before the reference-resolution phase starts.
		if (PerformBatchMemoryCleanup())
		{
			AssetsSinceLastCleanup.Store(0);
			bMemoryCleanupPending = false;
		}

		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: All assets processed! Waiting for pipe to flush..."));

		// CRITICAL FIX: Execute BuildGlobalRegistry INSIDE the pipe to ensure all results have been added
		// The pipe guarantees sequential execution, so this will run AFTER all IndexerPipe.Launch() tasks
		TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
		IndexerPipe.Launch(UE_SOURCE_LOCATION, [WeakIndexer, Generation]()
		{
			TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
			if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation)) return;
			int32 TotalResults = 0;
			{
				FReadScopeLock ReadLock(StrongThis->ResultsLock);
				TotalResults = StrongThis->Results.Num();
			}

			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Pipe flushed! Total results: %d"), TotalResults);
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Building global registry and resolving cross-blueprint references..."));

			// Mark as resolving references for UI feedback
			StrongThis->bResolvingReferences = true;

			// Build global registry DIRECTLY in the pipe (sequential execution guaranteed)
			StrongThis->BuildGlobalRegistry();

			// Resolve deferred references in batches
			StrongThis->ResolveDeferredReferencesAsync();
			if (!StrongThis->IsWorkCurrent(Generation)) return;

			// Mark complete on Game Thread
			AsyncTask(ENamedThreads::GameThread, [WeakIndexer, Generation]()
			{
				TSharedPtr<FAsyncBlueprintIndexer> GameThreadThis = WeakIndexer.Pin();
				if (!GameThreadThis.IsValid() || !GameThreadThis->IsWorkCurrent(Generation)) return;
				UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cross-blueprint references resolved!"));
				UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset tags indexed=%d, skipped=%d, truncated=%d"),
					GameThreadThis->IndexedAssetTagCount.Load(),
					GameThreadThis->SkippedAssetTagCount.Load(),
					GameThreadThis->TruncatedAssetTagCount.Load());

				// Perform final memory cleanup to release all loaded blueprints
				GameThreadThis->PerformFinalMemoryCleanup();

				GameThreadThis->bResolvingReferences = false;
				GameThreadThis->bIndexingComplete = true;
				GameThreadThis->bIndexingInProgress = false;

				// NOTE: Cache save is handled by BlueprintSearchIndexer::OnIndexingComplete()
				// after the InvertedIndex is built (or loaded from cache).
				// DO NOT save cache here to avoid duplicate saves and overwriting
				// the good cache (with InvertedIndex) with a bad one (without).

				GameThreadThis->NotifyComplete(Generation);
			});
		});
	}
}

void FAsyncBlueprintIndexer::CleanupStaleLoadHandles()
{
	FScopeLock Lock(&LoadHandlesMutex);

	int32 OriginalCount = ActiveLoadHandles.Num();

	// Remove handles that are invalid or have completed loading
	// CRITICAL: Call ReleaseHandle() to actually free the loaded assets from memory!
	ActiveLoadHandles.RemoveAll([](const TSharedPtr<FStreamableHandle>& Handle)
	{
		// Remove if invalid
		if (!Handle.IsValid())
		{
			return true;
		}
		// If loading has completed, RELEASE the handle to free the asset from memory
		if (Handle->HasLoadCompleted())
		{
			// This releases the strong reference to the loaded asset
			// Without this, assets stay in memory indefinitely!
			Handle->ReleaseHandle();
			return true;
		}
		// Keep active handles
		return false;
	});

	int32 RemovedCount = OriginalCount - ActiveLoadHandles.Num();
	if (RemovedCount > 0)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cleaned up %d stale/completed load handles (%d remaining)"),
			RemovedCount, ActiveLoadHandles.Num());
	}
}

//========================================================================
// Parallel Worker System
//========================================================================

void FAsyncBlueprintIndexer::StartParallelIndexing(const TArray<FAssetData>& Assets, uint64 Generation)
{
	if (!IsWorkCurrent(Generation)) return;
	CaptureInitiallyLoadedPackages();

	// HYBRID APPROACH:
	// 1. Non-blueprint assets: Process in parallel (just metadata, no loading needed)
	// 2. Blueprint assets: Use throttled async loading on Game Thread

	// Separate assets by type
	TArray<FAssetData> BlueprintAssets;
	TArray<FAssetData> NonBlueprintAssets;

	for (const FAssetData& Asset : Assets)
	{
		if (IsBlueprintAsset(Asset))
		{
			BlueprintAssets.Add(Asset);
		}
		else
		{
			NonBlueprintAssets.Add(Asset);
		}
	}

	// === PHASE 1: Process non-blueprints in parallel (background threads) ===
	if (NonBlueprintAssets.Num() > 0)
	{
		const int32 TotalNonBP = NonBlueprintAssets.Num();
		const int32 AssetsPerWorker = (TotalNonBP + NUM_WORKERS - 1) / NUM_WORKERS;
		const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get();
		const int32 AssetsPerWorkerTick = Settings ? FMath::Max(1, Settings->AssetsPerWorkerTick) : 100;
		const float WorkerTickDelaySeconds = Settings
			? FMath::Max(0.001f, static_cast<float>(Settings->WorkerThreadTickRateMs) / 1000.0f)
			: 0.016f;

		// Prepare worker results arrays
		TSharedRef<TArray<TArray<FBlueprintSearchResult>>, ESPMode::ThreadSafe> WorkerResults =
			MakeShared<TArray<TArray<FBlueprintSearchResult>>, ESPMode::ThreadSafe>();
		WorkerResults->SetNum(NUM_WORKERS);

		ActiveWorkerTasks.Empty();
		ActiveWorkerTasks.Reserve(NUM_WORKERS);
		CompletedWorkerCount.Store(0);

		for (int32 WorkerIndex = 0; WorkerIndex < NUM_WORKERS; ++WorkerIndex)
		{
			const int32 StartIndex = WorkerIndex * AssetsPerWorker;
			const int32 EndIndex = FMath::Min(StartIndex + AssetsPerWorker, TotalNonBP);

			if (StartIndex >= TotalNonBP)
			{
				CompletedWorkerCount++;
				continue;
			}

			// Create chunk for this worker
			TArray<FAssetData> Chunk;
			Chunk.Reserve(EndIndex - StartIndex);
			for (int32 i = StartIndex; i < EndIndex; ++i)
			{
				Chunk.Add(NonBlueprintAssets[i]);
			}

			// Launch worker task for non-blueprints (safe - just metadata extraction)
			UE::Tasks::FTask WorkerTask = UE::Tasks::Launch(
				UE_SOURCE_LOCATION,
				[WeakIndexer = TWeakPtr<FAsyncBlueprintIndexer>(AsShared()), WorkerIndex, Chunk = MoveTemp(Chunk), WorkerResults, BlueprintAssets, Generation, AssetsPerWorkerTick, WorkerTickDelaySeconds]() mutable
				{
					TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
					if (!StrongThis.IsValid() || !StrongThis->IsWorkCurrent(Generation)) return;
					// Process non-blueprint assets (just metadata, no UObject access)
					TArray<FBlueprintSearchResult>& OutResults = (*WorkerResults)[WorkerIndex];
					OutResults.Reserve(Chunk.Num() * 2);

					int32 AssetsProcessedThisTick = 0;
					for (const FAssetData& AssetData : Chunk)
					{
						if (!StrongThis->IsWorkCurrent(Generation)) return;
						while (StrongThis->bIndexingPaused && StrongThis->IsWorkCurrent(Generation))
						{
							FPlatformProcess::SleepNoStats(WorkerTickDelaySeconds);
						}
						if (!StrongThis->IsWorkCurrent(Generation)) return;
						TArray<FBlueprintSearchResult> AssetResults = StrongThis->ExtractSearchResults(AssetData);
						OutResults.Append(MoveTemp(AssetResults));
						StrongThis->CurrentProgress++;

						if (++AssetsProcessedThisTick >= AssetsPerWorkerTick)
						{
							AssetsProcessedThisTick = 0;
							FPlatformProcess::SleepNoStats(WorkerTickDelaySeconds);
						}
					}

					int32 Completed = ++StrongThis->CompletedWorkerCount;

					if (Completed >= NUM_WORKERS)
					{
						// All non-blueprint workers done - merge and start blueprint phase
						AsyncTask(ENamedThreads::GameThread, [WeakIndexer, WorkerResults, BlueprintAssets, Generation]()
						{
							TSharedPtr<FAsyncBlueprintIndexer> GameThreadThis = WeakIndexer.Pin();
							if (!GameThreadThis.IsValid() || !GameThreadThis->IsWorkCurrent(Generation)) return;
							// Merge non-blueprint results
							GameThreadThis->MergeWorkerResults(*WorkerResults);

							// === PHASE 2: Process blueprints with async loading (Game Thread) ===
							if (BlueprintAssets.Num() > 0)
							{
								// Store blueprints for throttled processing
								{
									FScopeLock Lock(&GameThreadThis->PendingAssetsMutex);
									GameThreadThis->PendingAssets = BlueprintAssets;
								}

								// Start throttled blueprint processing
								GameThreadThis->ProcessNextAsset(Generation);
							}
							else
							{
								// No blueprints - we're done
								GameThreadThis->CheckIfComplete(Generation);
							}
						});
					}
				},
				UE::Tasks::ETaskPriority::BackgroundNormal
			);

			ActiveWorkerTasks.Add(MoveTemp(WorkerTask));
		}
	}
	else
	{
		// No non-blueprint assets - go straight to blueprints
		if (BlueprintAssets.Num() > 0)
		{
			{
				FScopeLock Lock(&PendingAssetsMutex);
				PendingAssets = BlueprintAssets;
			}
			ProcessNextAsset(Generation);
		}
		else
		{
			// No assets at all
			CheckIfComplete(Generation);
		}
	}
}

void FAsyncBlueprintIndexer::WorkerProcessChunk(int32 WorkerIndex, TArray<FAssetData> AssetsChunk, TArray<FBlueprintSearchResult>& OutResults)
{
	// Reserve space for results (estimate 10 results per asset)
	OutResults.Reserve(AssetsChunk.Num() * 10);

	int32 ProcessedCount = 0;
	const int32 TotalChunk = AssetsChunk.Num();

	for (const FAssetData& AssetData : AssetsChunk)
	{
		// Process asset synchronously
		TArray<FBlueprintSearchResult> AssetResults = ProcessAssetSync(AssetData);

		// Add to worker's result array
		OutResults.Append(MoveTemp(AssetResults));

		// Update progress
		ProcessedCount++;
		CurrentProgress++;

		// Periodic progress notification (every 50 assets)
		if (ProcessedCount % 50 == 0)
		{
			NotifyProgress(WorkGeneration.Load());
		}

		// Periodic logging (every 500 assets)
		if (ProcessedCount % 500 == 0)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Worker %d progress: %d/%d"),
				WorkerIndex, ProcessedCount, TotalChunk);
		}
	}
}

TArray<FBlueprintSearchResult> FAsyncBlueprintIndexer::ProcessAssetSync(const FAssetData& AssetData)
{
	TArray<FBlueprintSearchResult> LocalResults;

	if (IsBlueprintAsset(AssetData))
	{
		// Load blueprint SYNCHRONOUSLY (we're in a background thread)
		UObject* LoadedObject = AssetData.GetAsset();
		UBlueprint* Blueprint = Cast<UBlueprint>(LoadedObject);

		if (Blueprint)
		{
			LocalResults = ExtractFromBlueprintGraphs(Blueprint, AssetData);
		}
	}
	else
	{
		// Generic asset (non-blueprint)
		LocalResults = ExtractSearchResults(AssetData);
	}

	return LocalResults;
}

void FAsyncBlueprintIndexer::MergeWorkerResults(const TArray<TArray<FBlueprintSearchResult>>& WorkerResults)
{
	// Calculate total result count
	int32 TotalResults = 0;
	for (const TArray<FBlueprintSearchResult>& WorkerResult : WorkerResults)
	{
		TotalResults += WorkerResult.Num();
	}

	// Reserve space and merge
	int32 FinalCount = 0;
	{
		FWriteScopeLock WriteLock(ResultsLock);
		Results.Reserve(TotalResults);

		for (const TArray<FBlueprintSearchResult>& WorkerResult : WorkerResults)
		{
			Results.Append(WorkerResult);
		}
		FinalCount = Results.Num();
	}
	// Update atomic counter AFTER releasing lock
	CachedResultCount.Store(FinalCount);
}

void FAsyncBlueprintIndexer::NotifyProgress(uint64 Generation)
{
	if (!IsWorkCurrent(Generation)) return;

	double CurrentTime = FPlatformTime::Seconds();
	double LastNotifyTime = LastProgressNotifyTime.Load();

	// Throttle notifications to every 100ms for smoother UI updates
	if (CurrentTime - LastNotifyTime < 0.1)
	{
		return;
	}

	LastProgressNotifyTime.Store(CurrentTime);

	int32 Current = CurrentProgress.Load();
	int32 Total = TotalProgress.Load();

	// Call on Game Thread
	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	AsyncTask(ENamedThreads::GameThread, [WeakIndexer, Generation, Current, Total]()
	{
		TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
		if (StrongThis.IsValid() && StrongThis->IsWorkCurrent(Generation) && StrongThis->OnProgressCallback.IsBound())
		{
			StrongThis->OnProgressCallback.Execute(Current, Total);
		}
	});
}

void FAsyncBlueprintIndexer::NotifyComplete(uint64 Generation)
{
	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	AsyncTask(ENamedThreads::GameThread, [WeakIndexer, Generation]()
	{
		TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin();
		if (StrongThis.IsValid() && StrongThis->IsWorkCurrent(Generation) && StrongThis->OnCompleteCallback.IsBound())
		{
			StrongThis->OnCompleteCallback.Execute();
		}
	});
}

void FAsyncBlueprintIndexer::ReadResults(TFunctionRef<void(const TArray<FBlueprintSearchResult>&)> Reader) const
{
	FReadScopeLock ReadLock(ResultsLock);
	Reader(Results);
}

TArray<FBlueprintSearchResult> FAsyncBlueprintIndexer::GetResultsSnapshot() const
{
	FReadScopeLock ReadLock(ResultsLock);
	return Results;
}

void FAsyncBlueprintIndexer::GetProgress(int32& OutCurrent, int32& OutTotal) const
{
	OutCurrent = CurrentProgress.Load();
	OutTotal = TotalProgress.Load();
}

int32 FAsyncBlueprintIndexer::GetDeferredReferencesCount() const
{
	FScopeLock Lock(&DeferredReferencesMutex);
	return DeferredReferences.Num();
}

FString FAsyncBlueprintIndexer::GetCacheLoadErrorMessage() const
{
	FScopeLock Lock(&CacheErrorMutex);
	return CacheLoadErrorMessage;
}

void FAsyncBlueprintIndexer::RemoveAssetFromIndex(const FString& AssetPath)
{
	const uint64 Generation = WorkGeneration.Load();
	IndexerPipe.Launch(UE_SOURCE_LOCATION, [this, AssetPath, Generation]()
	{
		if (!IsWorkCurrent(Generation)) return;
		FWriteScopeLock WriteLock(ResultsLock);
		int32 RemovedResultCount = 0;
		// Soft delete: clear entry data but keep array slot to preserve indices
		// This prevents inverted index corruption caused by array index shifting
		// when entries are removed from the middle of the Results array
		for (FBlueprintSearchResult& Result : Results)
		{
			// Remove usages originating in the asset being replaced. New references
			// will be resolved after the updated Blueprint results are appended.
			Result.References.RemoveAll([&AssetPath](const FBlueprintReference& Reference)
			{
				return Reference.BlueprintPath == AssetPath;
			});

			if (Result.BlueprintPath == AssetPath)
			{
				RemovedResultCount += Result.DisplayName.IsEmpty() ? 0 : 1;
				// Tombstone marker = empty DisplayName (that's what Search filters on).
				// IMPORTANT: keep BlueprintPath INTACT. The incremental inverted-index
				// update (UpdateInvertedIndexForAsset -> RemoveResultsByBlueprintPath)
				// locates the old entries to purge BY PATH; if we blank the path here it
				// can never find them and their stale indices leak into the index,
				// polluting later searches (fixed jul-2026).
				Result.DisplayName.Empty();
				Result.OwnerBlueprintName.Empty();
				Result.ContextInfo.Empty();
				Result.GraphName.Empty();
				Result.NodeGuid.Invalidate();
				Result.References.Empty();
				Result.Blueprint = nullptr;
				Result.Graph = nullptr;
			}
		}
		if (RemovedResultCount > 0)
		{
			CachedResultCount -= RemovedResultCount;
		}
	});
}

void FAsyncBlueprintIndexer::RenameAssetInIndex(const FString& OldPath, const FString& NewPath)
{
	const uint64 Generation = WorkGeneration.Load();
	IndexerPipe.Launch(UE_SOURCE_LOCATION, [this, OldPath, NewPath, Generation]()
	{
		if (!IsWorkCurrent(Generation)) return;
		FWriteScopeLock WriteLock(ResultsLock);
		for (FBlueprintSearchResult& Result : Results)
		{
			if (Result.BlueprintPath == OldPath)
			{
				Result.BlueprintPath = NewPath;
			}
			for (FBlueprintReference& Reference : Result.References)
			{
				if (Reference.BlueprintPath == OldPath)
				{
					Reference.BlueprintPath = NewPath;
				}
			}
		}
	});
}

void FAsyncBlueprintIndexer::ReindexSingleAsset(const FAssetData& AssetData)
{
	// Remove old entries
	FString AssetPath = AssetData.GetObjectPathString();
	RemoveAssetFromIndex(AssetPath);

	// Reindex
	if (IsBlueprintAsset(AssetData))
	{
		IndexBlueprintAsync(AssetData, WorkGeneration.Load());
	}
	else
	{
		IndexGenericAsset(AssetData, WorkGeneration.Load());
	}
}

UE::Tasks::FTask FAsyncBlueprintIndexer::SaveCache()
{
	const uint64 Generation = WorkGeneration.Load();
	return IndexerPipe.Launch(UE_SOURCE_LOCATION, [this, Generation]()
	{
		if (!IsWorkCurrent(Generation)) return;
		SaveCacheToDisk();
	});
}

UE::Tasks::FTask FAsyncBlueprintIndexer::SaveCacheWithIndex(FInvertedSearchIndex* InvertedIndex, FCriticalSection* IndexLock)
{
	const uint64 Generation = WorkGeneration.Load();
	return IndexerPipe.Launch(UE_SOURCE_LOCATION, [this, InvertedIndex, IndexLock, Generation]()
	{
		if (!IsWorkCurrent(Generation)) return;
		SaveCacheToDiskWithIndex(InvertedIndex, IndexLock);
	});
}

void FAsyncBlueprintIndexer::CleanupInvalidEntries()
{
	// INTENTIONAL NO-OP (fixed jul-2026 — this was destroying the search index).
	//
	// This used to soft-delete every entry whose Result.Blueprint weak pointer was
	// invalid. But an invalid weak pointer ONLY means the Blueprint is not currently
	// LOADED in memory — which is the normal state for almost every indexed asset,
	// because indexed Blueprints are normally released after traversal and may be
	// unloaded by the editor at any time. So this wiped the entire index down to
	// whatever Blueprint happened to still be loaded (typically the one just edited),
	// making searches return ONLY results from that single Blueprint. "Unloaded" was
	// being wrongly treated as "deleted".
	//
	// Real asset deletion/rename is already handled correctly and by PATH (which does not
	// depend on load state): OnAssetRemoved/OnAssetRenamed -> RemoveAssetFromIndex /
	// RenameAssetInIndex at runtime, plus the cache-load path filters orphaned entries
	// against the AssetRegistry (see StartIndexing's ValidAssetPaths). There is therefore
	// nothing safe to purge here based on the weak pointer; keeping this a no-op preserves
	// the index for all on-disk assets regardless of whether they are currently loaded.
	//
	// (If stricter runtime cleanup is ever wanted, validate entries by AssetRegistry
	// existence — NEVER by weak-pointer validity.)
}

void FAsyncBlueprintIndexer::CleanupInvalidEntriesIfNeeded()
{
	// Rate-limit cleanup to once every 5 seconds
	constexpr double CLEANUP_INTERVAL_SECONDS = 5.0;

	double CurrentTime = FPlatformTime::Seconds();
	double LastTime = LastCleanupTime.Load();

	if (CurrentTime - LastTime >= CLEANUP_INTERVAL_SECONDS)
	{
		// Update timestamp atomically
		LastCleanupTime.Store(CurrentTime);
		CleanupInvalidEntries();
	}
}

void FAsyncBlueprintIndexer::PrepareForBlueprintRestore(const FString& BlueprintPath)
{
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: PrepareForBlueprintRestore - Removing entries for: %s"), *BlueprintPath);

	// Remove all entries for this Blueprint path before restore
	RemoveAssetFromIndex(BlueprintPath);

	// Also cleanup any other stale entries
	CleanupInvalidEntries();
}

void FAsyncBlueprintIndexer::IndexLoadedBlueprint(UBlueprint* Blueprint, const FAssetData& AssetData)
{
	// DIRECT INDEXING: The blueprint is already loaded in memory
	// No async loading is needed. This entry point is called by OnPackageSaved on
	// the Game Thread, which is where UObject graph traversal must remain. The
	// extracted value results are appended through the pipe by ProcessLoadedBlueprint.

	const uint64 Generation = WorkGeneration.Load();
	if (!IsWorkCurrent(Generation) || !Blueprint || !Blueprint->IsValidLowLevel())
	{
		return;
	}

	// Preserve the previous searchable rows until the replacement extraction is
	// complete, then replace them atomically through the pipe.
	BeginIncrementalBlueprintExtraction(Blueprint, AssetData, Generation, true);
}

void FAsyncBlueprintIndexer::SaveCacheToDisk()
{
	bSavingCache = true;

	FString CachePath = GetCacheFilePath();
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Saving cache to %s (BINARY FORMAT WITH STRING TABLE)"), *CachePath);

	// OPTIMIZATION: Copy results once to release lock quickly (READ lock)
	// This allows searches to continue while we serialize (can take 30+ seconds in large projects)
	TArray<FBlueprintSearchResult> ResultsCopy;
	{
		FReadScopeLock ReadLock(ResultsLock);
		ResultsCopy = Results;
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Building string table from %d results..."), ResultsCopy.Num());

	// PHASE 1: Build string table by collecting all unique strings (no lock needed - working with copy)
	FCacheStringTable StringTable;

	for (const FBlueprintSearchResult& Result : ResultsCopy)
	{
		// Add all strings to table
		StringTable.AddString(Result.DisplayName);
		StringTable.AddString(Result.BlueprintPath);
		StringTable.AddString(Result.OwnerBlueprintName);
		StringTable.AddString(Result.ContextInfo);

		// Handle FName - empty if NAME_None
		if (Result.VariableName != NAME_None)
		{
			StringTable.AddString(Result.VariableName.ToString());
		}

		StringTable.AddString(Result.GraphName);

		// Add pin type strings
		StringTable.AddString(Result.PinType.PinCategory.ToString());
		StringTable.AddString(Result.PinType.PinSubCategory.ToString());

		if (Result.PinType.PinSubCategoryObject.IsValid())
		{
			StringTable.AddString(Result.PinType.PinSubCategoryObject->GetPathName());
		}

		// Add reference strings
		for (const FBlueprintReference& Ref : Result.References)
		{
			StringTable.AddString(Ref.BlueprintPath);
			StringTable.AddString(Ref.GraphName);
			StringTable.AddString(Ref.ContextInfo);
			StringTable.AddString(Ref.DisplayName);
		}
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: String table built - %d unique strings"), StringTable.Strings.Num());

	// PHASE 2: Serialize to binary format (no lock needed - working with copy)
	TArray<uint8> BinaryData;
	FMemoryWriter MemoryWriter(BinaryData, true);

	// Write placeholder header (we'll update UncompressedSize later)
	FSearchCacheHeader Header;
	Header.NumResults = ResultsCopy.Num();
	Header.IndexingScopeHash = IndexingScopeHash;
	{
		FScopeLock FingerprintLock(&CacheFingerprintMutex);
		Header.AssetStateHash = AssetStateHash;
		Header.IndexedPackageCount = IndexedPackageCount;
	}
	int64 HeaderPosition = MemoryWriter.Tell();
	MemoryWriter << Header;

	// Write string table
	MemoryWriter << StringTable;

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Serializing %d results to binary (using string indices)..."), Header.NumResults);

	// Serialize all results using string indices (no lock needed - working with copy)
	for (const FBlueprintSearchResult& Result : ResultsCopy)
	{
		// Serialize type
		uint8 TypeByte = (uint8)Result.Type;
		MemoryWriter << TypeByte;

		// Serialize strings as indices
		int32 DisplayNameIdx = StringTable.AddString(Result.DisplayName);
		int32 BlueprintPathIdx = StringTable.AddString(Result.BlueprintPath);
		int32 OwnerBlueprintNameIdx = StringTable.AddString(Result.OwnerBlueprintName);
		int32 ContextInfoIdx = StringTable.AddString(Result.ContextInfo);

		// Handle FName - use -1 if NAME_None
		int32 VariableNameIdx = -1;
		if (Result.VariableName != NAME_None)
		{
			VariableNameIdx = StringTable.AddString(Result.VariableName.ToString());
		}

		MemoryWriter << DisplayNameIdx;
		MemoryWriter << BlueprintPathIdx;
		MemoryWriter << OwnerBlueprintNameIdx;
		MemoryWriter << ContextInfoIdx;
		MemoryWriter << VariableNameIdx;

		// Serialize NodeGuid
		FGuid NodeGuidCopy = Result.NodeGuid;
		MemoryWriter << NodeGuidCopy;

		// Serialize graph name
		int32 GraphNameIdx = StringTable.AddString(Result.GraphName);
		MemoryWriter << GraphNameIdx;

		// Serialize pin type data - convert FName to string indices
		int32 PinCategoryIdx = StringTable.AddString(Result.PinType.PinCategory.ToString());
		int32 PinSubCategoryIdx = StringTable.AddString(Result.PinType.PinSubCategory.ToString());

		MemoryWriter << PinCategoryIdx;
		MemoryWriter << PinSubCategoryIdx;

		int32 PinSubCategoryObjectIdx = -1;
		if (Result.PinType.PinSubCategoryObject.IsValid())
		{
			PinSubCategoryObjectIdx = StringTable.AddString(Result.PinType.PinSubCategoryObject->GetPathName());
		}
		MemoryWriter << PinSubCategoryObjectIdx;

		uint8 ContainerTypeByte = (uint8)Result.PinType.ContainerType;
		MemoryWriter << ContainerTypeByte;

		// Serialize references
		int32 NumReferences = Result.References.Num();
		MemoryWriter << NumReferences;

		for (const FBlueprintReference& Ref : Result.References)
		{
			int32 RefBlueprintPathIdx = StringTable.AddString(Ref.BlueprintPath);
			int32 RefGraphNameIdx = StringTable.AddString(Ref.GraphName);
			int32 RefContextInfoIdx = StringTable.AddString(Ref.ContextInfo);
			int32 RefDisplayNameIdx = StringTable.AddString(Ref.DisplayName);

			MemoryWriter << RefBlueprintPathIdx;
			MemoryWriter << RefGraphNameIdx;

			FGuid RefNodeGuidCopy = Ref.NodeGuid;
			MemoryWriter << RefNodeGuidCopy;

			MemoryWriter << RefContextInfoIdx;
			MemoryWriter << RefDisplayNameIdx;
		}
	}

	// Update header with uncompressed size
	Header.UncompressedSize = BinaryData.Num();
	FMemoryWriter HeaderWriter(BinaryData, true);
	HeaderWriter.Seek(HeaderPosition);
	HeaderWriter << Header;

	int32 UncompressedSize = BinaryData.Num();

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Binary data size: %.2f MB (including %d unique strings)"),
		UncompressedSize / (1024.0f * 1024.0f),
		StringTable.Strings.Num());

	// Compress with LZ4 (much faster than Zlib, ~5-10x speed improvement)
	int32 CompressedSize = FCompression::CompressMemoryBound(NAME_LZ4, UncompressedSize);
	TArray<uint8> CompressedData;
	CompressedData.SetNumUninitialized(CompressedSize);

	if (FCompression::CompressMemory(NAME_LZ4, CompressedData.GetData(), CompressedSize, BinaryData.GetData(), UncompressedSize))
	{
		// Trim to actual compressed size
		CompressedData.SetNum(CompressedSize);

		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Compressed size: %.2f MB (%.1f%% reduction)"),
			CompressedData.Num() / (1024.0f * 1024.0f),
			(1.0f - (float)CompressedData.Num() / UncompressedSize) * 100.0f);

		// Create final file data: [UncompressedSize:int32] + [CompressedData]
		TArray<uint8> FinalData;
		FMemoryWriter FinalWriter(FinalData, true);
		FinalWriter << UncompressedSize;
		FinalWriter.Serialize(CompressedData.GetData(), CompressedData.Num());

		// Save to disk
		if (FFileHelper::SaveArrayToFile(FinalData, *CachePath))
		{
			// Store wall-clock time so cache age remains meaningful across sessions.
			LastCacheSaveTime.Store(static_cast<double>(FDateTime::UtcNow().ToUnixTimestamp()));

			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache saved successfully! (%d results, %.2f MB on disk)"),
				Header.NumResults, FinalData.Num() / (1024.0f * 1024.0f));
		}
		else
		{
			UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to save cache to %s"), *CachePath);
		}
	}
	else
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to compress cache data"));
	}

	bSavingCache = false;
}

void FAsyncBlueprintIndexer::SaveCacheToDiskWithIndex(FInvertedSearchIndex* InvertedIndex, FCriticalSection* IndexLock)
{
	bSavingCache = true;

	FString CachePath = GetCacheFilePath();
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Saving cache with InvertedIndex to %s"), *CachePath);

	// Determine if we should include InvertedIndex
	// NOTE: In-memory size can be 2+ GB due to TMap/TArray overhead, but serialized size is MUCH smaller
	// (e.g., 2.4 GB in memory → ~100 MB serialized → ~20 MB compressed)
	bool bIncludeInvertedIndex = (InvertedIndex != nullptr && InvertedIndex->IsIndexBuilt());

	if (bIncludeInvertedIndex)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: InvertedIndex in-memory: %.2f MB (serialized will be much smaller due to no TMap/TArray overhead)"),
			InvertedIndex->GetMemoryUsage() / (1024.0f * 1024.0f));
	}

	// MEMORY OPTIMIZATION: Use READ lock throughout serialization instead of copying ~100-200MB array
	// READ lock allows concurrent searches to continue (multiple readers OK)
	// This is done in a background thread so UI remains responsive
	FReadScopeLock ReadLock(ResultsLock);

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Building string table from %d results (no copy)..."), Results.Num());

	// PHASE 1: Build string table by collecting all unique strings
	FCacheStringTable StringTable;

	for (const FBlueprintSearchResult& Result : Results)
	{
		StringTable.AddString(Result.DisplayName);
		StringTable.AddString(Result.BlueprintPath);
		StringTable.AddString(Result.OwnerBlueprintName);
		StringTable.AddString(Result.ContextInfo);

		if (Result.VariableName != NAME_None)
		{
			StringTable.AddString(Result.VariableName.ToString());
		}

		StringTable.AddString(Result.GraphName);

		StringTable.AddString(Result.PinType.PinCategory.ToString());
		StringTable.AddString(Result.PinType.PinSubCategory.ToString());

		if (Result.PinType.PinSubCategoryObject.IsValid())
		{
			StringTable.AddString(Result.PinType.PinSubCategoryObject->GetPathName());
		}

		for (const FBlueprintReference& Ref : Result.References)
		{
			StringTable.AddString(Ref.BlueprintPath);
			StringTable.AddString(Ref.GraphName);
			StringTable.AddString(Ref.ContextInfo);
			StringTable.AddString(Ref.DisplayName);
		}
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: String table built - %d unique strings"), StringTable.Strings.Num());

	// PHASE 2: Serialize to binary format
	// CRITICAL: Use FLargeMemoryWriter to support >2GB serialization
	// The InvertedIndex can serialize to several GB before compression
	// FLargeMemoryWriter(InitialSize, bIsPersistent, Name)
	FLargeMemoryWriter MemoryWriter(0, true);

	// Write header with InvertedIndex flag (use our pre-calculated decision)
	FSearchCacheHeader Header;
	Header.NumResults = Results.Num();
	Header.bHasInvertedIndex = bIncludeInvertedIndex;
	Header.IndexingScopeHash = IndexingScopeHash;
	{
		FScopeLock FingerprintLock(&CacheFingerprintMutex);
		Header.AssetStateHash = AssetStateHash;
		Header.IndexedPackageCount = IndexedPackageCount;
	}
	int64 HeaderPosition = MemoryWriter.Tell();
	MemoryWriter << Header;

	// Write string table
	MemoryWriter << StringTable;

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Serializing %d results to binary..."), Header.NumResults);

	// Serialize all results using string indices
	for (const FBlueprintSearchResult& Result : Results)
	{
		uint8 TypeByte = (uint8)Result.Type;
		MemoryWriter << TypeByte;

		int32 DisplayNameIdx = StringTable.AddString(Result.DisplayName);
		int32 BlueprintPathIdx = StringTable.AddString(Result.BlueprintPath);
		int32 OwnerBlueprintNameIdx = StringTable.AddString(Result.OwnerBlueprintName);
		int32 ContextInfoIdx = StringTable.AddString(Result.ContextInfo);

		int32 VariableNameIdx = -1;
		if (Result.VariableName != NAME_None)
		{
			VariableNameIdx = StringTable.AddString(Result.VariableName.ToString());
		}

		MemoryWriter << DisplayNameIdx;
		MemoryWriter << BlueprintPathIdx;
		MemoryWriter << OwnerBlueprintNameIdx;
		MemoryWriter << ContextInfoIdx;
		MemoryWriter << VariableNameIdx;

		FGuid NodeGuidCopy = Result.NodeGuid;
		MemoryWriter << NodeGuidCopy;

		int32 GraphNameIdx = StringTable.AddString(Result.GraphName);
		MemoryWriter << GraphNameIdx;

		int32 PinCategoryIdx = StringTable.AddString(Result.PinType.PinCategory.ToString());
		int32 PinSubCategoryIdx = StringTable.AddString(Result.PinType.PinSubCategory.ToString());

		MemoryWriter << PinCategoryIdx;
		MemoryWriter << PinSubCategoryIdx;

		int32 PinSubCategoryObjectIdx = -1;
		if (Result.PinType.PinSubCategoryObject.IsValid())
		{
			PinSubCategoryObjectIdx = StringTable.AddString(Result.PinType.PinSubCategoryObject->GetPathName());
		}
		MemoryWriter << PinSubCategoryObjectIdx;

		uint8 ContainerTypeByte = (uint8)Result.PinType.ContainerType;
		MemoryWriter << ContainerTypeByte;

		int32 NumReferences = Result.References.Num();
		MemoryWriter << NumReferences;

		for (const FBlueprintReference& Ref : Result.References)
		{
			int32 RefBlueprintPathIdx = StringTable.AddString(Ref.BlueprintPath);
			int32 RefGraphNameIdx = StringTable.AddString(Ref.GraphName);
			int32 RefContextInfoIdx = StringTable.AddString(Ref.ContextInfo);
			int32 RefDisplayNameIdx = StringTable.AddString(Ref.DisplayName);

			MemoryWriter << RefBlueprintPathIdx;
			MemoryWriter << RefGraphNameIdx;

			FGuid RefNodeGuidCopy = Ref.NodeGuid;
			MemoryWriter << RefNodeGuidCopy;

			MemoryWriter << RefContextInfoIdx;
			MemoryWriter << RefDisplayNameIdx;
		}
	}

	// PHASE 3: Serialize InvertedIndex if available AND safe to do so
	if (bIncludeInvertedIndex)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Serializing InvertedIndex (%d words, %lld bytes)..."),
			InvertedIndex->GetWordCount(), InvertedIndex->GetMemoryUsage());

		// FIX (jul-2026): serialize the index UNDER its mutex. This save runs on the
		// IndexerPipe (background thread) while incremental updates
		// (UpdateInvertedIndexForAsset) mutate WordToIndices on the game thread under
		// the same lock. Serializing a TMap/TArray mid-mutation writes broken indices
		// into the cache, so the reloaded index is corrupt and misaligned vs the
		// results (garbage search results after restart). The lock makes save and
		// incremental-update mutually exclusive.
		if (IndexLock)
		{
			FScopeLock IndexSerializeLock(IndexLock);
			InvertedIndex->Serialize(MemoryWriter);
		}
		else
		{
			InvertedIndex->Serialize(MemoryWriter);
		}
	}

	// Update header with uncompressed size
	int64 UncompressedSize64 = MemoryWriter.TotalSize();
	Header.UncompressedSize = static_cast<int32>(FMath::Min(UncompressedSize64, (int64)MAX_int32));

	// Seek back to header position and update it
	MemoryWriter.Seek(HeaderPosition);
	MemoryWriter << Header;
	MemoryWriter.Seek(UncompressedSize64); // Seek back to end

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Binary data size: %.2f MB (including InvertedIndex: %s)"),
		UncompressedSize64 / (1024.0f * 1024.0f),
		Header.bHasInvertedIndex ? TEXT("YES") : TEXT("NO"));

	// Check if data exceeds compression API limit (2GB)
	// FCompression uses int32 for sizes, so we can't compress >2GB in one shot
	if (UncompressedSize64 > MAX_int32)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Serialized data (%.2f MB) exceeds 2GB compression limit! Saving without InvertedIndex."),
			UncompressedSize64 / (1024.0f * 1024.0f));
		// Fall back to saving without InvertedIndex - caller should retry
		bSavingCache = false;
		return;
	}

	int32 UncompressedSize = static_cast<int32>(UncompressedSize64);

	// Use scoped block to ensure compression buffers are freed before GC
	{
		// Compress with LZ4
		int32 CompressedSize = FCompression::CompressMemoryBound(NAME_LZ4, UncompressedSize);
		TArray<uint8> CompressedData;
		CompressedData.SetNumUninitialized(CompressedSize);

		if (FCompression::CompressMemory(NAME_LZ4, CompressedData.GetData(), CompressedSize, MemoryWriter.GetData(), UncompressedSize))
		{
			CompressedData.SetNum(CompressedSize);

			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Compressed size: %.2f MB (%.1f%% reduction)"),
				CompressedData.Num() / (1024.0f * 1024.0f),
				(1.0f - (float)CompressedData.Num() / UncompressedSize) * 100.0f);

			// Create final file data in another scope
			{
				TArray<uint8> FinalData;
				FMemoryWriter FinalWriter(FinalData, true);
				FinalWriter << UncompressedSize;
				FinalWriter.Serialize(CompressedData.GetData(), CompressedData.Num());

				if (FFileHelper::SaveArrayToFile(FinalData, *CachePath))
				{
					LastCacheSaveTime.Store(static_cast<double>(FDateTime::UtcNow().ToUnixTimestamp()));

					UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache saved! (%d results, %.2f MB on disk, InvertedIndex: %s)"),
						Header.NumResults, FinalData.Num() / (1024.0f * 1024.0f),
						Header.bHasInvertedIndex ? TEXT("YES") : TEXT("NO"));
				}
				else
				{
					UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to save cache to %s"), *CachePath);
				}
			} // FinalData freed here
		}
		else
		{
			UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to compress cache data"));
		}
	} // CompressedData freed here

	// Release MemoryWriter data explicitly (~80MB buffer)
	// ReleaseOwnership returns the data pointer and releases it from the writer
	// We must free it manually with FMemory::Free
	uint8* ReleasedData = MemoryWriter.ReleaseOwnership();
	if (ReleasedData)
	{
		FMemory::Free(ReleasedData);
	}

	// Clear the StringTable explicitly
	StringTable.Strings.Empty();
	StringTable.StringToIndex.Empty();

	bSavingCache = false;

}

bool FAsyncBlueprintIndexer::LoadCacheFromDisk()
{
	// Helper lambda to set error and return false
	auto SetErrorAndFail = [this](const FString& ErrorMsg)
	{
		{
			FScopeLock Lock(&CacheErrorMutex);
			CacheLoadErrorMessage = ErrorMsg;
		}
		bCacheLoadFailed = true;
		return false;
	};

	FString CachePath = GetCacheFilePath();

	if (!FPaths::FileExists(CachePath))
	{
		// No cache is not an error, just means first run
		return false;
	}

	// Validate file size (limit to 500 MB compressed)
	int64 FileSize = IFileManager::Get().FileSize(*CachePath);
	if (FileSize <= 0)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache file is empty or invalid"));
		return SetErrorAndFail(TEXT("Cache empty/corrupted"));
	}

	const int64 MaxCacheSize = 500 * 1024 * 1024; // 500 MB
	if (FileSize > MaxCacheSize)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache file too large (%.2f MB), rejecting to prevent OOM"),
			FileSize / (1024.0f * 1024.0f));
		return SetErrorAndFail(FString::Printf(TEXT("Cache too large (%.0f MB)"), FileSize / (1024.0f * 1024.0f)));
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loading cache from %s (%.2f MB on disk)"),
		*CachePath, FileSize / (1024.0f * 1024.0f));

	// Load file data
	TArray<uint8> FileData;
	if (!FFileHelper::LoadFileToArray(FileData, *CachePath))
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to load cache file"));
		return SetErrorAndFail(TEXT("Failed to read cache"));
	}

	// Read uncompressed size from file header
	FMemoryReader FileReader(FileData, true);
	int32 UncompressedSize = 0;
	FileReader << UncompressedSize;

	if (UncompressedSize <= 0 || UncompressedSize > 500 * 1024 * 1024)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Invalid uncompressed size in cache: %d"), UncompressedSize);
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Cache corrupted (size)"));
	}

	// Read compressed data (rest of the file)
	int32 CompressedDataSize = FileData.Num() - sizeof(int32);
	const uint8* CompressedDataPtr = FileData.GetData() + sizeof(int32);

	// Decompress using exact size
	// Try LZ4 first (new format), fall back to Zlib (old format) for backwards compatibility
	TArray<uint8> BinaryData;
	BinaryData.SetNumUninitialized(UncompressedSize);

	bool bDecompressed = FCompression::UncompressMemory(NAME_LZ4, BinaryData.GetData(), UncompressedSize, CompressedDataPtr, CompressedDataSize);

	if (!bDecompressed)
	{
		// Try Zlib for backwards compatibility with old cache files
		bDecompressed = FCompression::UncompressMemory(NAME_Zlib, BinaryData.GetData(), UncompressedSize, CompressedDataPtr, CompressedDataSize);
		if (bDecompressed)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loaded old Zlib cache format, will save as LZ4 next time"));
		}
	}

	if (!bDecompressed)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to decompress cache (file may be corrupted)"));

		// Try to delete corrupted cache
		IFileManager::Get().Delete(*CachePath);
		UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Deleted corrupted cache file"));
		return SetErrorAndFail(TEXT("Failed to decompress"));
	}

	// Trim to actual uncompressed size
	BinaryData.SetNum(UncompressedSize);

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Decompressed size: %.2f MB"), BinaryData.Num() / (1024.0f * 1024.0f));

	// Read from binary archive
	FMemoryReader MemoryReader(BinaryData, true);

	// Read and validate header
	FSearchCacheHeader Header;
	MemoryReader << Header;

	FIoHash ExpectedAssetStateHash;
	int32 ExpectedPackageCount = 0;
	{
		FScopeLock FingerprintLock(&CacheFingerprintMutex);
		ExpectedAssetStateHash = AssetStateHash;
		ExpectedPackageCount = IndexedPackageCount;
	}

	if (!Header.IsValid(IndexingScopeHash, ExpectedAssetStateHash, ExpectedPackageCount))
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache metadata is stale (magic=0x%08X, version=%d, scope=0x%08X/0x%08X, packages=%d/%d, stateHashMatch=%s)"),
			Header.Magic, Header.Version, Header.IndexingScopeHash, IndexingScopeHash,
			Header.IndexedPackageCount, ExpectedPackageCount,
			Header.AssetStateHash == ExpectedAssetStateHash ? TEXT("YES") : TEXT("NO"));

		// Delete invalid cache
		IFileManager::Get().Delete(*CachePath);
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Deleted invalid cache file"));
		// Expected when the plugin, selected content paths, or indexed packages changed.
		// Fall back to a clean index without presenting this as cache corruption.
		return false;
	}
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache header valid - %d results, uncompressed size: %.2f MB (cached on %s)"),
		Header.NumResults, Header.UncompressedSize / (1024.0f * 1024.0f), *Header.CacheTime.ToString());

	// Load string table
	FCacheStringTable StringTable;
	MemoryReader << StringTable;

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: String table loaded - %d unique strings"), StringTable.Strings.Num());

	// Deserialize results using string indices
	TArray<FBlueprintSearchResult> LoadedResults;
	LoadedResults.Reserve(Header.NumResults);

	for (int32 i = 0; i < Header.NumResults; ++i)
	{
		if (MemoryReader.AtEnd())
		{
			UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Unexpected end of cache data at result %d/%d"), i, Header.NumResults);

			// Partial load - use what we have
			UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Loaded partial cache (%d/%d results)"), LoadedResults.Num(), Header.NumResults);
			break;
		}

		// Deserialize type
		uint8 TypeByte;
		MemoryReader << TypeByte;

		// Deserialize string indices
		int32 DisplayNameIdx, BlueprintPathIdx, OwnerBlueprintNameIdx, ContextInfoIdx, VariableNameIdx;
		MemoryReader << DisplayNameIdx;
		MemoryReader << BlueprintPathIdx;
		MemoryReader << OwnerBlueprintNameIdx;
		MemoryReader << ContextInfoIdx;
		MemoryReader << VariableNameIdx;

		// Deserialize NodeGuid
		FGuid NodeGuid;
		MemoryReader << NodeGuid;

		// Deserialize graph name index
		int32 GraphNameIdx;
		MemoryReader << GraphNameIdx;

		// Deserialize pin type data - read as string indices
		int32 PinCategoryIdx, PinSubCategoryIdx;
		MemoryReader << PinCategoryIdx;
		MemoryReader << PinSubCategoryIdx;

		int32 PinSubCategoryObjectIdx;
		MemoryReader << PinSubCategoryObjectIdx;

		uint8 ContainerType;
		MemoryReader << ContainerType;

		// Deserialize references
		int32 NumReferences;
		MemoryReader << NumReferences;

		TArray<FBlueprintReference> References;
		References.Reserve(NumReferences);

		for (int32 RefIdx = 0; RefIdx < NumReferences; ++RefIdx)
		{
			int32 RefBlueprintPathIdx, RefGraphNameIdx, RefContextInfoIdx, RefDisplayNameIdx;
			FGuid RefNodeGuid;

			MemoryReader << RefBlueprintPathIdx;
			MemoryReader << RefGraphNameIdx;
			MemoryReader << RefNodeGuid;
			MemoryReader << RefContextInfoIdx;
			MemoryReader << RefDisplayNameIdx;

			FBlueprintReference Ref;
			Ref.BlueprintPath = StringTable.GetString(RefBlueprintPathIdx);
			Ref.GraphName = StringTable.GetString(RefGraphNameIdx);
			Ref.NodeGuid = RefNodeGuid;
			Ref.ContextInfo = StringTable.GetString(RefContextInfoIdx);
			Ref.DisplayName = StringTable.GetString(RefDisplayNameIdx);
			References.Add(Ref);
		}

		// Convert to runtime format
		FBlueprintSearchResult Result;
		Result.Type = (ESearchResultType)TypeByte;
		Result.DisplayName = StringTable.GetString(DisplayNameIdx);
		Result.BlueprintPath = StringTable.GetString(BlueprintPathIdx);
		Result.OwnerBlueprintName = StringTable.GetString(OwnerBlueprintNameIdx);
		Result.ContextInfo = StringTable.GetString(ContextInfoIdx);

		// Handle FName - use NAME_None if index is -1
		if (VariableNameIdx >= 0)
		{
			Result.VariableName = FName(*StringTable.GetString(VariableNameIdx));
		}
		else
		{
			Result.VariableName = NAME_None;
		}

		Result.NodeGuid = NodeGuid;
		Result.GraphName = StringTable.GetString(GraphNameIdx);

		// Reconstruct pin type (for variables) - convert from string indices
		FString PinCategoryStr = StringTable.GetString(PinCategoryIdx);
		FString PinSubCategoryStr = StringTable.GetString(PinSubCategoryIdx);
		Result.PinType.PinCategory = FName(*PinCategoryStr);
		Result.PinType.PinSubCategory = FName(*PinSubCategoryStr);

		FString PinSubCategoryObjectPath = StringTable.GetString(PinSubCategoryObjectIdx);
		if (!PinSubCategoryObjectPath.IsEmpty())
		{
			Result.PinType.PinSubCategoryObject = FindObject<UObject>(nullptr, *PinSubCategoryObjectPath);
		}
		Result.PinType.ContainerType = (EPinContainerType)ContainerType;

		// Add references
		Result.References = MoveTemp(References);

		LoadedResults.Add(Result);
	}

	if (MemoryReader.IsError() || LoadedResults.Num() != Header.NumResults)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache result data is incomplete (%d/%d)"),
			LoadedResults.Num(), Header.NumResults);
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Cache corrupted (incomplete results)"));
	}

	// Update results
	const int32 LoadedCount = CountActiveResults(LoadedResults);
	int32 ResultsWithRefs = 0;
	int32 TotalRefs = 0;

	// Count references before moving (we'll lose access to LoadedResults after move)
	for (const FBlueprintSearchResult& Result : LoadedResults)
	{
		if (Result.HasReferences())
		{
			ResultsWithRefs++;
			TotalRefs += Result.References.Num();
		}
	}

	{
		FWriteScopeLock WriteLock(ResultsLock);
		Results = MoveTemp(LoadedResults);
	}
	// Update atomic counter AFTER releasing lock
	CachedResultCount.Store(LoadedCount);
	LastCacheSaveTime.Store(static_cast<double>(Header.CacheTime.ToUnixTimestamp()));

	UE_LOG(LogGlobalSearchPro, Display, TEXT("GlobalSearchPro: Cache loaded successfully (%d results, %d with references, %d total refs)."),
		LoadedCount, ResultsWithRefs, TotalRefs);
	return true;
}

bool FAsyncBlueprintIndexer::LoadCacheFromDiskToArray(TArray<FBlueprintSearchResult>& OutResults)
{
	// This version loads directly into the provided array WITHOUT ANY LOCKS
	// Used for double-buffering to prevent UI freezes during cache loading

	// Helper lambda to set error and return false
	auto SetErrorAndFail = [this](const FString& ErrorMsg)
	{
		{
			FScopeLock Lock(&CacheErrorMutex);
			CacheLoadErrorMessage = ErrorMsg;
		}
		bCacheLoadFailed = true;
		return false;
	};

	FString CachePath = GetCacheFilePath();

	if (!FPaths::FileExists(CachePath))
	{
		return false;
	}

	// Validate file size (limit to 500 MB compressed)
	int64 FileSize = IFileManager::Get().FileSize(*CachePath);
	if (FileSize <= 0)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache file is empty or invalid"));
		return SetErrorAndFail(TEXT("Cache empty/corrupted"));
	}

	const int64 MaxCacheSize = 500 * 1024 * 1024; // 500 MB
	if (FileSize > MaxCacheSize)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache file too large (%.2f MB), rejecting to prevent OOM"),
			FileSize / (1024.0f * 1024.0f));
		return SetErrorAndFail(FString::Printf(TEXT("Cache too large (%.0f MB)"), FileSize / (1024.0f * 1024.0f)));
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loading cache from %s (%.2f MB on disk)"),
		*CachePath, FileSize / (1024.0f * 1024.0f));

	// Load file data
	TArray<uint8> FileData;
	if (!FFileHelper::LoadFileToArray(FileData, *CachePath))
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to load cache file"));
		return SetErrorAndFail(TEXT("Failed to read cache"));
	}

	// Read uncompressed size from file header
	FMemoryReader FileReader(FileData, true);
	int32 UncompressedSize = 0;
	FileReader << UncompressedSize;

	if (UncompressedSize <= 0 || UncompressedSize > 500 * 1024 * 1024)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Invalid uncompressed size in cache: %d"), UncompressedSize);
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Cache corrupted (size)"));
	}

	// Read compressed data (rest of the file)
	int32 CompressedDataSize = FileData.Num() - sizeof(int32);
	const uint8* CompressedDataPtr = FileData.GetData() + sizeof(int32);

	// Decompress using exact size
	TArray<uint8> BinaryData;
	BinaryData.SetNumUninitialized(UncompressedSize);

	bool bDecompressed = FCompression::UncompressMemory(NAME_LZ4, BinaryData.GetData(), UncompressedSize, CompressedDataPtr, CompressedDataSize);

	if (!bDecompressed)
	{
		// Try Zlib for backwards compatibility
		bDecompressed = FCompression::UncompressMemory(NAME_Zlib, BinaryData.GetData(), UncompressedSize, CompressedDataPtr, CompressedDataSize);
		if (bDecompressed)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loaded old Zlib cache format, will save as LZ4 next time"));
		}
	}

	if (!bDecompressed)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to decompress cache (file may be corrupted)"));
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Failed to decompress"));
	}

	BinaryData.SetNum(UncompressedSize);

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Decompressed cache: %.2f MB"), BinaryData.Num() / (1024.0f * 1024.0f));

	// Read from binary archive
	FMemoryReader MemoryReader(BinaryData, true);

	// Read and validate header
	FSearchCacheHeader Header;
	MemoryReader << Header;

	FIoHash ExpectedAssetStateHash;
	int32 ExpectedPackageCount = 0;
	{
		FScopeLock FingerprintLock(&CacheFingerprintMutex);
		ExpectedAssetStateHash = AssetStateHash;
		ExpectedPackageCount = IndexedPackageCount;
	}

	if (!Header.IsValid(IndexingScopeHash, ExpectedAssetStateHash, ExpectedPackageCount))
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache metadata is stale (magic=0x%08X, version=%d, scope=0x%08X/0x%08X, packages=%d/%d, stateHashMatch=%s)"),
			Header.Magic, Header.Version, Header.IndexingScopeHash, IndexingScopeHash,
			Header.IndexedPackageCount, ExpectedPackageCount,
			Header.AssetStateHash == ExpectedAssetStateHash ? TEXT("YES") : TEXT("NO"));
		IFileManager::Get().Delete(*CachePath);
		// Expected when the plugin, selected content paths, or indexed packages changed.
		return false;
	}
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache header valid - %d results"), Header.NumResults);

	// Load string table
	FCacheStringTable StringTable;
	MemoryReader << StringTable;

	// Pre-allocate output array for best performance
	OutResults.Empty();
	OutResults.Reserve(Header.NumResults);

	// Deserialize results directly into OutResults (NO LOCK NEEDED!)
	for (int32 i = 0; i < Header.NumResults; ++i)
	{
		if (MemoryReader.AtEnd())
		{
			UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Unexpected end of cache data at result %d/%d"), i, Header.NumResults);
			break;
		}

		// Deserialize type
		uint8 TypeByte;
		MemoryReader << TypeByte;

		// Deserialize string indices
		int32 DisplayNameIdx, BlueprintPathIdx, OwnerBlueprintNameIdx, ContextInfoIdx, VariableNameIdx;
		MemoryReader << DisplayNameIdx;
		MemoryReader << BlueprintPathIdx;
		MemoryReader << OwnerBlueprintNameIdx;
		MemoryReader << ContextInfoIdx;
		MemoryReader << VariableNameIdx;

		// Deserialize NodeGuid
		FGuid NodeGuid;
		MemoryReader << NodeGuid;

		// Deserialize graph name index
		int32 GraphNameIdx;
		MemoryReader << GraphNameIdx;

		// Deserialize pin type data
		int32 PinCategoryIdx, PinSubCategoryIdx;
		MemoryReader << PinCategoryIdx;
		MemoryReader << PinSubCategoryIdx;

		int32 PinSubCategoryObjectIdx;
		MemoryReader << PinSubCategoryObjectIdx;

		uint8 ContainerType;
		MemoryReader << ContainerType;

		// Deserialize references
		int32 NumReferences;
		MemoryReader << NumReferences;

		TArray<FBlueprintReference> References;
		References.Reserve(NumReferences);

		for (int32 RefIdx = 0; RefIdx < NumReferences; ++RefIdx)
		{
			int32 RefBlueprintPathIdx, RefGraphNameIdx, RefContextInfoIdx, RefDisplayNameIdx;
			FGuid RefNodeGuid;

			MemoryReader << RefBlueprintPathIdx;
			MemoryReader << RefGraphNameIdx;
			MemoryReader << RefNodeGuid;
			MemoryReader << RefContextInfoIdx;
			MemoryReader << RefDisplayNameIdx;

			FBlueprintReference Ref;
			Ref.BlueprintPath = StringTable.GetString(RefBlueprintPathIdx);
			Ref.GraphName = StringTable.GetString(RefGraphNameIdx);
			Ref.NodeGuid = RefNodeGuid;
			Ref.ContextInfo = StringTable.GetString(RefContextInfoIdx);
			Ref.DisplayName = StringTable.GetString(RefDisplayNameIdx);
			References.Add(Ref);
		}

		// Convert to runtime format
		FBlueprintSearchResult Result;
		Result.Type = (ESearchResultType)TypeByte;
		Result.DisplayName = StringTable.GetString(DisplayNameIdx);
		Result.BlueprintPath = StringTable.GetString(BlueprintPathIdx);
		Result.OwnerBlueprintName = StringTable.GetString(OwnerBlueprintNameIdx);
		Result.ContextInfo = StringTable.GetString(ContextInfoIdx);

		if (VariableNameIdx >= 0)
		{
			Result.VariableName = FName(*StringTable.GetString(VariableNameIdx));
		}
		else
		{
			Result.VariableName = NAME_None;
		}

		Result.NodeGuid = NodeGuid;
		Result.GraphName = StringTable.GetString(GraphNameIdx);

		// Reconstruct pin type
		FString PinCategoryStr = StringTable.GetString(PinCategoryIdx);
		FString PinSubCategoryStr = StringTable.GetString(PinSubCategoryIdx);
		Result.PinType.PinCategory = FName(*PinCategoryStr);
		Result.PinType.PinSubCategory = FName(*PinSubCategoryStr);

		FString PinSubCategoryObjectPath = StringTable.GetString(PinSubCategoryObjectIdx);
		if (!PinSubCategoryObjectPath.IsEmpty())
		{
			Result.PinType.PinSubCategoryObject = FindObject<UObject>(nullptr, *PinSubCategoryObjectPath);
		}
		Result.PinType.ContainerType = (EPinContainerType)ContainerType;

		Result.References = MoveTemp(References);

		OutResults.Add(Result);
	}

	if (MemoryReader.IsError() || OutResults.Num() != Header.NumResults)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache result data is incomplete (%d/%d)"),
			OutResults.Num(), Header.NumResults);
		OutResults.Empty();
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Cache corrupted (incomplete results)"));
	}

	LastCacheSaveTime.Store(static_cast<double>(Header.CacheTime.ToUnixTimestamp()));
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loaded %d results into buffer (no locks)"), OutResults.Num());
	return true;
}

bool FAsyncBlueprintIndexer::LoadCacheFromDiskToArrayWithIndex(TArray<FBlueprintSearchResult>& OutResults, FInvertedSearchIndex* OutInvertedIndex)
{
	// This version loads Results AND InvertedIndex from cache
	auto SetErrorAndFail = [this](const FString& ErrorMsg)
	{
		{
			FScopeLock Lock(&CacheErrorMutex);
			CacheLoadErrorMessage = ErrorMsg;
		}
		bCacheLoadFailed = true;
		return false;
	};

	FString CachePath = GetCacheFilePath();

	if (!FPaths::FileExists(CachePath))
	{
		return false;
	}

	int64 FileSize = IFileManager::Get().FileSize(*CachePath);
	if (FileSize <= 0)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache file is empty or invalid"));
		return SetErrorAndFail(TEXT("Cache empty/corrupted"));
	}

	const int64 MaxCacheSize = 500 * 1024 * 1024;
	if (FileSize > MaxCacheSize)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache file too large (%.2f MB)"),
			FileSize / (1024.0f * 1024.0f));
		return SetErrorAndFail(FString::Printf(TEXT("Cache too large (%.0f MB)"), FileSize / (1024.0f * 1024.0f)));
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loading cache with InvertedIndex from %s (%.2f MB)"),
		*CachePath, FileSize / (1024.0f * 1024.0f));

	TArray<uint8> FileData;
	if (!FFileHelper::LoadFileToArray(FileData, *CachePath))
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to load cache file"));
		return SetErrorAndFail(TEXT("Failed to read cache"));
	}

	FMemoryReader FileReader(FileData, true);
	int32 UncompressedSize = 0;
	FileReader << UncompressedSize;

	if (UncompressedSize <= 0 || UncompressedSize > 500 * 1024 * 1024)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Invalid uncompressed size: %d"), UncompressedSize);
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Cache corrupted (size)"));
	}

	int32 CompressedDataSize = FileData.Num() - sizeof(int32);
	const uint8* CompressedDataPtr = FileData.GetData() + sizeof(int32);

	TArray<uint8> BinaryData;
	BinaryData.SetNumUninitialized(UncompressedSize);

	bool bDecompressed = FCompression::UncompressMemory(NAME_LZ4, BinaryData.GetData(), UncompressedSize, CompressedDataPtr, CompressedDataSize);
	if (!bDecompressed)
	{
		bDecompressed = FCompression::UncompressMemory(NAME_Zlib, BinaryData.GetData(), UncompressedSize, CompressedDataPtr, CompressedDataSize);
	}

	if (!bDecompressed)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Failed to decompress cache"));
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Failed to decompress"));
	}

	BinaryData.SetNum(UncompressedSize);

	FMemoryReader MemoryReader(BinaryData, true);

	FSearchCacheHeader Header;
	MemoryReader << Header;

	FIoHash ExpectedAssetStateHash;
	int32 ExpectedPackageCount = 0;
	{
		FScopeLock FingerprintLock(&CacheFingerprintMutex);
		ExpectedAssetStateHash = AssetStateHash;
		ExpectedPackageCount = IndexedPackageCount;
	}

	if (!Header.IsValid(IndexingScopeHash, ExpectedAssetStateHash, ExpectedPackageCount))
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache metadata is stale (version=%d, scope=0x%08X/0x%08X, packages=%d/%d, stateHashMatch=%s)"),
			Header.Version, Header.IndexingScopeHash, IndexingScopeHash,
			Header.IndexedPackageCount, ExpectedPackageCount,
			Header.AssetStateHash == ExpectedAssetStateHash ? TEXT("YES") : TEXT("NO"));
		IFileManager::Get().Delete(*CachePath);
		// Expected when the plugin, selected content paths, or indexed packages changed.
		return false;
	}
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache header - %d results, HasInvertedIndex=%s"),
		Header.NumResults, Header.bHasInvertedIndex ? TEXT("YES") : TEXT("NO"));

	FCacheStringTable StringTable;
	MemoryReader << StringTable;

	OutResults.Empty();
	OutResults.Reserve(Header.NumResults);

	// Deserialize results
	for (int32 i = 0; i < Header.NumResults; ++i)
	{
		if (MemoryReader.AtEnd())
		{
			UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Unexpected end of cache at result %d/%d"), i, Header.NumResults);
			break;
		}

		uint8 TypeByte;
		MemoryReader << TypeByte;

		int32 DisplayNameIdx, BlueprintPathIdx, OwnerBlueprintNameIdx, ContextInfoIdx, VariableNameIdx;
		MemoryReader << DisplayNameIdx;
		MemoryReader << BlueprintPathIdx;
		MemoryReader << OwnerBlueprintNameIdx;
		MemoryReader << ContextInfoIdx;
		MemoryReader << VariableNameIdx;

		FGuid NodeGuid;
		MemoryReader << NodeGuid;

		int32 GraphNameIdx;
		MemoryReader << GraphNameIdx;

		int32 PinCategoryIdx, PinSubCategoryIdx;
		MemoryReader << PinCategoryIdx;
		MemoryReader << PinSubCategoryIdx;

		int32 PinSubCategoryObjectIdx;
		MemoryReader << PinSubCategoryObjectIdx;

		uint8 ContainerType;
		MemoryReader << ContainerType;

		int32 NumReferences;
		MemoryReader << NumReferences;

		TArray<FBlueprintReference> References;
		References.Reserve(NumReferences);

		for (int32 RefIdx = 0; RefIdx < NumReferences; ++RefIdx)
		{
			int32 RefBlueprintPathIdx, RefGraphNameIdx, RefContextInfoIdx, RefDisplayNameIdx;
			FGuid RefNodeGuid;

			MemoryReader << RefBlueprintPathIdx;
			MemoryReader << RefGraphNameIdx;
			MemoryReader << RefNodeGuid;
			MemoryReader << RefContextInfoIdx;
			MemoryReader << RefDisplayNameIdx;

			FBlueprintReference Ref;
			Ref.BlueprintPath = StringTable.GetString(RefBlueprintPathIdx);
			Ref.GraphName = StringTable.GetString(RefGraphNameIdx);
			Ref.NodeGuid = RefNodeGuid;
			Ref.ContextInfo = StringTable.GetString(RefContextInfoIdx);
			Ref.DisplayName = StringTable.GetString(RefDisplayNameIdx);
			References.Add(Ref);
		}

		FBlueprintSearchResult Result;
		Result.Type = (ESearchResultType)TypeByte;
		Result.DisplayName = StringTable.GetString(DisplayNameIdx);
		Result.BlueprintPath = StringTable.GetString(BlueprintPathIdx);
		Result.OwnerBlueprintName = StringTable.GetString(OwnerBlueprintNameIdx);
		Result.ContextInfo = StringTable.GetString(ContextInfoIdx);

		if (VariableNameIdx >= 0)
		{
			Result.VariableName = FName(*StringTable.GetString(VariableNameIdx));
		}
		else
		{
			Result.VariableName = NAME_None;
		}

		Result.NodeGuid = NodeGuid;
		Result.GraphName = StringTable.GetString(GraphNameIdx);

		FString PinCategoryStr = StringTable.GetString(PinCategoryIdx);
		FString PinSubCategoryStr = StringTable.GetString(PinSubCategoryIdx);
		Result.PinType.PinCategory = FName(*PinCategoryStr);
		Result.PinType.PinSubCategory = FName(*PinSubCategoryStr);

		FString PinSubCategoryObjectPath = StringTable.GetString(PinSubCategoryObjectIdx);
		if (!PinSubCategoryObjectPath.IsEmpty())
		{
			Result.PinType.PinSubCategoryObject = FindObject<UObject>(nullptr, *PinSubCategoryObjectPath);
		}
		Result.PinType.ContainerType = (EPinContainerType)ContainerType;

		Result.References = MoveTemp(References);

		OutResults.Add(Result);
	}

	if (MemoryReader.IsError() || OutResults.Num() != Header.NumResults)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: Cache result data is incomplete (%d/%d)"),
			OutResults.Num(), Header.NumResults);
		OutResults.Empty();
		IFileManager::Get().Delete(*CachePath);
		return SetErrorAndFail(TEXT("Cache corrupted (incomplete results)"));
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loaded %d results into buffer"), OutResults.Num());

	// Load InvertedIndex if present in cache
	if (Header.bHasInvertedIndex && OutInvertedIndex != nullptr)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Loading InvertedIndex from cache..."));
		OutInvertedIndex->Serialize(MemoryReader);
		if (MemoryReader.IsError())
		{
			OutInvertedIndex->ClearIndex();
			OutResults.Empty();
			IFileManager::Get().Delete(*CachePath);
			return SetErrorAndFail(TEXT("Cache corrupted (incomplete inverted index)"));
		}
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: InvertedIndex loaded - %d words, %lld bytes"),
			OutInvertedIndex->GetWordCount(), OutInvertedIndex->GetMemoryUsage());
	}
	else if (Header.bHasInvertedIndex)
	{
		UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Cache has InvertedIndex but no output pointer provided"));
	}

	LastCacheSaveTime.Store(static_cast<double>(Header.CacheTime.ToUnixTimestamp()));
	return true;
}

bool FAsyncBlueprintIndexer::BuildInvertedIndexFromResults(FInvertedSearchIndex* OutIndex, FCriticalSection* OutIndexMutex)
{
	if (OutIndex == nullptr)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: BuildInvertedIndexFromResults called with null index"));
		return false;
	}

	// Acquire READ lock on Results - this prevents any writes to Results during build
	// We hold this lock for the entire build process to avoid copying the array
	FReadScopeLock ReadLock(ResultsLock);

	const int32 NumResults = Results.Num();
	if (NumResults == 0)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Building an empty inverted index"));
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Building inverted index for %d results (NO COPY, holding read lock)..."), NumResults);

	// Lock the inverted index mutex if provided (prevents concurrent searches during build)
	if (OutIndexMutex != nullptr)
	{
		OutIndexMutex->Lock();
	}

	// Build the index directly from our Results array (no copy!)
	OutIndex->BuildIndex(Results);

	// Release the index mutex
	if (OutIndexMutex != nullptr)
	{
		OutIndexMutex->Unlock();
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Inverted index built - %d words, %lld bytes memory"),
		OutIndex->GetWordCount(), OutIndex->GetMemoryUsage());

	return true;
}

FString FAsyncBlueprintIndexer::GetCacheFilePath()
{
	// Changed from .json to .bin for binary format
	return FPaths::ProjectSavedDir() / TEXT("GlobalSearchPro") / TEXT("SearchCache.bin");
}

void FAsyncBlueprintIndexer::BuildGlobalRegistry()
{
	// OPTIMIZATION: Take a quick snapshot of the data we need, then release the lock
	// This prevents blocking readers on the UI thread

	struct FRegistryEntry
	{
		FString DisplayName;
		FString BlueprintPath;
		ESearchResultType Type;
		int32 Index;
	};

	TArray<FRegistryEntry> Snapshot;

	// Brief lock to take snapshot (READ lock - multiple readers OK)
	{
		FReadScopeLock ReadLock(ResultsLock);
		Snapshot.Reserve(Results.Num());
		for (int32 i = 0; i < Results.Num(); ++i)
		{
			const FBlueprintSearchResult& Result = Results[i];
			// Only snapshot types we care about for registries
			if (!Result.DisplayName.IsEmpty() &&
				(Result.Type == ESearchResultType::Function ||
				Result.Type == ESearchResultType::Variable ||
				Result.Type == ESearchResultType::Delegate ||
				Result.Type == ESearchResultType::Event ||
				Result.Type == ESearchResultType::CustomEvent ||
				Result.Type == ESearchResultType::Macro))
			{
				FRegistryEntry Entry;
				Entry.DisplayName = Result.DisplayName;
				Entry.BlueprintPath = Result.BlueprintPath;
				Entry.Type = Result.Type;
				Entry.Index = i;
				Snapshot.Add(MoveTemp(Entry));
			}
		}
	}
	// ResultsLock is now RELEASED - UI readers can proceed

	// Build registries without holding ResultsLock (only RegistryMutex needed)
	{
		FScopeLock RegistryLock(&GlobalRegistryMutex);

		// Clear existing registries
		GlobalFunctionRegistry.Empty();
		GlobalVariableRegistry.Empty();
		GlobalEventRegistry.Empty();
		GlobalDelegateRegistry.Empty();
		GlobalMacroRegistry.Empty();

		// Process snapshot
		for (const FRegistryEntry& Entry : Snapshot)
		{
			switch (Entry.Type)
			{
			case ESearchResultType::Function:
				GlobalFunctionRegistry.FindOrAdd(Entry.DisplayName).Add(TPair<FString, int32>(Entry.BlueprintPath, Entry.Index));
				break;

			case ESearchResultType::Variable:
				GlobalVariableRegistry.FindOrAdd(Entry.DisplayName).Add(TPair<FString, int32>(Entry.BlueprintPath, Entry.Index));
				break;

			case ESearchResultType::Event:
			case ESearchResultType::CustomEvent:
				GlobalEventRegistry.FindOrAdd(Entry.DisplayName).Add(TPair<FString, int32>(Entry.BlueprintPath, Entry.Index));
				break;

			case ESearchResultType::Delegate:
				GlobalDelegateRegistry.FindOrAdd(Entry.DisplayName).Add(TPair<FString, int32>(Entry.BlueprintPath, Entry.Index));
				break;

			case ESearchResultType::Macro:
				GlobalMacroRegistry.FindOrAdd(Entry.DisplayName).Add(TPair<FString, int32>(Entry.BlueprintPath, Entry.Index));
				break;

			default:
				break;
			}
		}
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Built global registry from %d entries - Functions: %d, Variables: %d, Events: %d, Delegates: %d, Macros: %d"),
		Snapshot.Num(), GlobalFunctionRegistry.Num(), GlobalVariableRegistry.Num(), GlobalEventRegistry.Num(), GlobalDelegateRegistry.Num(), GlobalMacroRegistry.Num());
}

void FAsyncBlueprintIndexer::ResolveDeferredReferencesAsync()
{
	// OPTIMIZATION: Minimize lock contention to prevent UI freezes
	// Strategy:
	// 1. Copy all deferred references out (brief lock), then clear original
	// 2. Process WITHOUT locks - registries are read-only at this point (BuildGlobalRegistry finished)
	// 3. Apply results updates in small batches with very brief locks

	// Step 1: Copy deferred references out with brief lock
	TArray<FDeferredReference> LocalDeferredRefs;
	{
		FScopeLock Lock(&DeferredReferencesMutex);
		LocalDeferredRefs = MoveTemp(DeferredReferences);
		DeferredReferences.Empty();
	}
	// DeferredReferencesMutex released - never needed again

	int32 TotalDeferred = LocalDeferredRefs.Num();
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Resolving %d deferred references (optimized)..."), TotalDeferred);

	if (TotalDeferred == 0)
	{
		return;
	}

	// Step 2: Process ALL deferred references WITHOUT any locks
	// Build a list of (ResultIndex, ReferenceInfo) pairs to apply
	// NOTE: Global*Registry maps are safe to read here because:
	// - They were built by BuildGlobalRegistry() which runs BEFORE us (same pipe, sequential)
	// - No other code modifies them after BuildGlobalRegistry completes
	struct FReferenceUpdate
	{
		int32 ResultIndex;
		FBlueprintReference RefInfo;
	};

	TArray<FReferenceUpdate> PendingUpdates;
	PendingUpdates.Reserve(TotalDeferred); // Pre-allocate for efficiency

	int32 ResolvedCount = 0;
	int32 CrossBlueprintCount = 0;

	for (const FDeferredReference& DeferredRef : LocalDeferredRefs)
	{
		// Select the appropriate registry based on type
		const TMap<FString, TArray<TPair<FString, int32>>>* Registry = nullptr;

		switch (DeferredRef.TargetType)
		{
		case ESearchResultType::Function:
			Registry = &GlobalFunctionRegistry;
			break;
		case ESearchResultType::Variable:
			Registry = &GlobalVariableRegistry;
			break;
		case ESearchResultType::Event:
		case ESearchResultType::CustomEvent:
			Registry = &GlobalEventRegistry;
			break;
		case ESearchResultType::Delegate:
			Registry = &GlobalDelegateRegistry;
			break;
		case ESearchResultType::Macro:
			Registry = &GlobalMacroRegistry;
			break;
		default:
			continue;
		}

		// Look up in the global registry
		const TArray<TPair<FString, int32>>* FoundEntries = Registry->Find(DeferredRef.TargetElementName);

		// FALLBACK: If not found in primary registry, try other registries
		if (!FoundEntries)
		{
			if (DeferredRef.TargetType == ESearchResultType::Function)
			{
				FoundEntries = GlobalEventRegistry.Find(DeferredRef.TargetElementName);
				if (!FoundEntries)
				{
					FoundEntries = GlobalMacroRegistry.Find(DeferredRef.TargetElementName);
				}
			}
			else if (DeferredRef.TargetType == ESearchResultType::Event ||
			         DeferredRef.TargetType == ESearchResultType::CustomEvent)
			{
				FoundEntries = GlobalFunctionRegistry.Find(DeferredRef.TargetElementName);
			}
		}

		if (FoundEntries)
		{
			TArray<const TPair<FString, int32>*> MatchingEntries;
			for (const TPair<FString, int32>& Entry : *FoundEntries)
			{
				if (Entry.Key != DeferredRef.SourceBlueprintPath &&
					(DeferredRef.TargetOwnerPath.IsEmpty() || Entry.Key == DeferredRef.TargetOwnerPath))
				{
					MatchingEntries.Add(&Entry);
				}
			}

			// Older nodes and a few K2 node classes do not encode their owner. In
			// that case only resolve a globally unique name; guessing among
			// homonyms produces convincing but incorrect reference counts.
			if (!DeferredRef.TargetOwnerPath.IsEmpty() || MatchingEntries.Num() == 1)
			{
				for (const TPair<FString, int32>* Entry : MatchingEntries)
				{
					FReferenceUpdate Update;
					Update.ResultIndex = Entry->Value;
					Update.RefInfo = DeferredRef.ReferenceInfo;
					PendingUpdates.Add(MoveTemp(Update));
					CrossBlueprintCount++;
				}
				ResolvedCount += MatchingEntries.IsEmpty() ? 0 : 1;
			}
		}
	}

	// Free memory from local copy
	LocalDeferredRefs.Empty();

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Processed references, applying %d updates..."), PendingUpdates.Num());

	// Step 3: Apply updates to Results in small batches with very brief locks
	// This ensures UI read scopes don't block for long
	constexpr int32 UPDATE_BATCH_SIZE = 100; // Small batches for minimal lock time
	int32 TotalUpdates = PendingUpdates.Num();
	int32 AppliedUpdates = 0;

	// Get current Results count to validate indices (READ lock)
	int32 ResultsCount = 0;
	{
		FReadScopeLock ReadLock(ResultsLock);
		ResultsCount = Results.Num();
	}

	for (int32 BatchStart = 0; BatchStart < TotalUpdates; BatchStart += UPDATE_BATCH_SIZE)
	{
		int32 BatchEnd = FMath::Min(BatchStart + UPDATE_BATCH_SIZE, TotalUpdates);

		// Apply this batch with brief lock
		{
			FWriteScopeLock WriteLock(ResultsLock);
			for (int32 i = BatchStart; i < BatchEnd; ++i)
			{
				const FReferenceUpdate& Update = PendingUpdates[i];
				if (Update.ResultIndex >= 0 && Update.ResultIndex < ResultsCount)
				{
					Results[Update.ResultIndex].References.Add(Update.RefInfo);
					AppliedUpdates++;
				}
			}
		}
		// Lock released immediately after small batch

		// Yield to let UI thread run between batches
		if (BatchEnd < TotalUpdates)
		{
			FPlatformProcess::Sleep(0.0001f); // 0.1ms yield
		}

		// Log progress occasionally
		if ((BatchStart / UPDATE_BATCH_SIZE) % 50 == 0 && BatchStart > 0)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Applied %d/%d reference updates..."), BatchEnd, TotalUpdates);
		}
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Resolved %d/%d deferred references (%d cross-blueprint updates applied)"),
		ResolvedCount, TotalDeferred, AppliedUpdates);
}

void FAsyncBlueprintIndexer::ResolveDeferredReferences()
{
	FScopeLock DeferredLock(&DeferredReferencesMutex);
	FScopeLock RegistryLock(&GlobalRegistryMutex);
	FWriteScopeLock WriteLock(ResultsLock);

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Resolving %d deferred references..."), DeferredReferences.Num());

	int32 ResolvedCount = 0;
	int32 CrossBlueprintCount = 0;

	for (const FDeferredReference& DeferredRef : DeferredReferences)
	{
		// Select the appropriate registry based on type
		TMap<FString, TArray<TPair<FString, int32>>>* Registry = nullptr;

		switch (DeferredRef.TargetType)
		{
		case ESearchResultType::Function:
			Registry = &GlobalFunctionRegistry;
			break;
		case ESearchResultType::Variable:
			Registry = &GlobalVariableRegistry;
			break;
		case ESearchResultType::Event:
		case ESearchResultType::CustomEvent:
			Registry = &GlobalEventRegistry;
			break;
		case ESearchResultType::Delegate:
			Registry = &GlobalDelegateRegistry;
			break;
		case ESearchResultType::Macro:
			Registry = &GlobalMacroRegistry;
			break;
		default:
			continue;
		}

		// Look up in the global registry
		TArray<TPair<FString, int32>>* FoundEntries = Registry->Find(DeferredRef.TargetElementName);
		if (FoundEntries)
		{
			TArray<const TPair<FString, int32>*> MatchingEntries;
			for (const TPair<FString, int32>& Entry : *FoundEntries)
			{
				if (Entry.Key != DeferredRef.SourceBlueprintPath &&
					(DeferredRef.TargetOwnerPath.IsEmpty() || Entry.Key == DeferredRef.TargetOwnerPath))
				{
					MatchingEntries.Add(&Entry);
				}
			}

			if (!DeferredRef.TargetOwnerPath.IsEmpty() || MatchingEntries.Num() == 1)
			{
				for (const TPair<FString, int32>* Entry : MatchingEntries)
				{
					if (Results.IsValidIndex(Entry->Value))
					{
						Results[Entry->Value].References.Add(DeferredRef.ReferenceInfo);
						CrossBlueprintCount++;
					}
				}
				ResolvedCount += MatchingEntries.IsEmpty() ? 0 : 1;
			}
		}
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Resolved %d/%d deferred references (%d cross-blueprint references added)"),
		ResolvedCount, DeferredReferences.Num(), CrossBlueprintCount);

	// Clear deferred references to free memory
	DeferredReferences.Empty();
}

//========================================================================
// Cache Statistics & Memory Management
//========================================================================

void FAsyncBlueprintIndexer::GetCacheStats(int32& OutTotalEntries, int64& OutMemoryUsage) const
{
	FReadScopeLock ReadLock(ResultsLock);

	OutTotalEntries = Results.Num();
	OutMemoryUsage = 0;

	// Calculate approximate memory usage
	// Base array overhead
	OutMemoryUsage += sizeof(TArray<FBlueprintSearchResult>);
	OutMemoryUsage += Results.GetAllocatedSize();

	// Calculate per-result memory usage
	for (const FBlueprintSearchResult& Result : Results)
	{
		// Base struct size
		OutMemoryUsage += sizeof(FBlueprintSearchResult);

		// String memory (FString stores length + data)
		OutMemoryUsage += Result.DisplayName.GetAllocatedSize();
		OutMemoryUsage += Result.BlueprintPath.GetAllocatedSize();
		OutMemoryUsage += Result.OwnerBlueprintName.GetAllocatedSize();
		OutMemoryUsage += Result.ContextInfo.GetAllocatedSize();
		OutMemoryUsage += Result.GraphName.GetAllocatedSize();

		// References array
		OutMemoryUsage += Result.References.GetAllocatedSize();
		for (const FBlueprintReference& Ref : Result.References)
		{
			OutMemoryUsage += sizeof(FBlueprintReference);
			OutMemoryUsage += Ref.BlueprintPath.GetAllocatedSize();
			OutMemoryUsage += Ref.GraphName.GetAllocatedSize();
			OutMemoryUsage += Ref.ContextInfo.GetAllocatedSize();
			OutMemoryUsage += Ref.DisplayName.GetAllocatedSize();
		}
	}

	// Add global registry memory (approximate)
	// Note: We skip locking here since GetAllocatedSize() is read-only and
	// the registries don't change after indexing completes. This avoids
	// const-correctness issues with FScopeLock requiring non-const mutex.
	OutMemoryUsage += GlobalFunctionRegistry.GetAllocatedSize();
	OutMemoryUsage += GlobalVariableRegistry.GetAllocatedSize();
	OutMemoryUsage += GlobalEventRegistry.GetAllocatedSize();
	OutMemoryUsage += GlobalDelegateRegistry.GetAllocatedSize();
	OutMemoryUsage += GlobalMacroRegistry.GetAllocatedSize();
}

double FAsyncBlueprintIndexer::GetCacheAgeSeconds() const
{
	double SaveTime = LastCacheSaveTime.Load();
	if (SaveTime <= 0.0)
	{
		// No cache timestamp is available yet.
		return 0.0;
	}

	return FMath::Max(0.0, static_cast<double>(FDateTime::UtcNow().ToUnixTimestamp()) - SaveTime);
}

bool FAsyncBlueprintIndexer::IsCacheStale() const
{
	double Age = GetCacheAgeSeconds();

	// If never saved, not stale (fresh index)
	if (Age <= 0.0)
	{
		return false;
	}

	return Age > CACHE_TTL_SECONDS;
}

//========================================================================
// Batch Memory Cleanup System
//========================================================================

void FAsyncBlueprintIndexer::CaptureInitiallyLoadedPackages()
{
	check(IsInGameThread());

	FScopeLock Lock(&LoadedPackagesMutex);
	PackagesLoadedBeforeIndexing.Empty();
	PackagesLoadedByIndexer.Empty();

	for (TObjectIterator<UPackage> It; It; ++It)
	{
		UPackage* Package = *It;
		if (IsValid(Package))
		{
			PackagesLoadedBeforeIndexing.Add(Package->GetFName());
		}
	}

	AssetsSinceLastCleanup.Store(0);
	bMemoryCleanupPending = false;
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Memory baseline captured (%d packages already loaded)."),
		PackagesLoadedBeforeIndexing.Num());
}

void FAsyncBlueprintIndexer::ScheduleLoadHandleCleanup()
{
	// A StreamableHandle may not report completion until its delegate returns.
	// Revisit it on the following core tick so incremental loads are released even
	// after the full-index ProcessNextAsset ticker has stopped running.
	TWeakPtr<FAsyncBlueprintIndexer> WeakIndexer = AsShared();
	FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateLambda([WeakIndexer](float)
		{
			if (TSharedPtr<FAsyncBlueprintIndexer> StrongThis = WeakIndexer.Pin())
			{
				StrongThis->CleanupStaleLoadHandles();
			}
			return false;
		}),
		0.0f);
}

void FAsyncBlueprintIndexer::TrackLoadedPackage(const FString& ObjectPath)
{
	const FString PackagePath = FPackageName::ObjectPathToPackageName(ObjectPath);
	if (PackagePath.IsEmpty())
	{
		return;
	}

	const FName PackageName(*PackagePath);
	FScopeLock Lock(&LoadedPackagesMutex);
	if (!PackagesLoadedBeforeIndexing.Contains(PackageName))
	{
		PackagesLoadedByIndexer.Add(PackageName);
	}
}

bool FAsyncBlueprintIndexer::PerformBatchMemoryCleanup()
{
	if (!IsInGameThread())
	{
		return false;
	}

	CleanupStaleLoadHandles();
	{
		FScopeLock Lock(&LoadHandlesMutex);
		if (!ActiveLoadHandles.IsEmpty())
		{
			return false;
		}
	}

	TSet<FName> PackageNames;
	TSet<FName> BaselinePackageNames;
	{
		FScopeLock Lock(&LoadedPackagesMutex);
		PackageNames = MoveTemp(PackagesLoadedByIndexer);
		PackagesLoadedByIndexer.Empty();
		BaselinePackageNames = PackagesLoadedBeforeIndexing;
	}

	if (PackageNames.IsEmpty())
	{
		return true;
	}

	// A package may have been opened or modified by the user after indexing
	// started. Such packages are no longer indexer-owned and must be preserved.
	TSet<FName> EditedPackageNames;
	if (GEditor)
	{
		if (UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			for (UObject* EditedAsset : AssetEditorSubsystem->GetAllEditedAssets())
			{
				if (IsValid(EditedAsset) && EditedAsset->GetOutermost())
				{
					EditedPackageNames.Add(EditedAsset->GetOutermost()->GetFName());
				}
			}
		}
	}

	TArray<UPackage*> PackagesToUnload;
	PackagesToUnload.Reserve(PackageNames.Num());
	for (const FName PackageName : PackageNames)
	{
		if (BaselinePackageNames.Contains(PackageName) || EditedPackageNames.Contains(PackageName))
		{
			continue;
		}

		UPackage* Package = FindPackage(nullptr, *PackageName.ToString());
		if (IsValid(Package) &&
			!Package->IsDirty() &&
			!Package->HasAnyPackageFlags(PKG_CompiledIn))
		{
			PackagesToUnload.Add(Package);
		}
	}

	if (PackagesToUnload.IsEmpty())
	{
		return true;
	}

	UPackageTools::FUnloadPackageParams UnloadParams(PackagesToUnload);
	UnloadParams.bUnloadDirtyPackages = false;
	// Never erase the user's undo history merely to reduce indexing memory.
	// Packages still referenced by the transaction buffer are simply retained.
	UnloadParams.bResetTransBuffer = false;
	const bool bUnloadedAnyPackages = UPackageTools::UnloadPackages(UnloadParams);

	if (!UnloadParams.OutErrorMessage.IsEmpty())
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Some indexed packages were retained: %s"),
			*UnloadParams.OutErrorMessage.ToString());
	}

	// PackageTools performs the required reachability passes. Trim only at this
	// bounded checkpoint so Task Manager also reflects the released allocator pages.
	FMemory::Trim();
	UE_LOG(LogGlobalSearchPro, Display,
		TEXT("GlobalSearchPro: Memory checkpoint processed %d indexer-owned packages (unload requested: %s)."),
		PackagesToUnload.Num(), bUnloadedAnyPackages ? TEXT("yes") : TEXT("no"));

	return true;
}

void FAsyncBlueprintIndexer::PerformFinalMemoryCleanup()
{
	{
		FScopeLock Lock(&LoadHandlesMutex);
		for (TSharedPtr<FStreamableHandle>& Handle : ActiveLoadHandles)
		{
			if (Handle.IsValid())
			{
				Handle->ReleaseHandle();
			}
		}
		ActiveLoadHandles.Empty();
	}

	PerformBatchMemoryCleanup();
}

