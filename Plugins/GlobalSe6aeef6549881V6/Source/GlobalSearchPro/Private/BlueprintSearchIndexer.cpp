// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "BlueprintSearchIndexer.h"
#include "GlobalSearchPro.h"
#include "AsyncBlueprintIndexer.h"
#include "GlobalSearchProSettings.h"
#include "InvertedSearchIndex.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/Blueprint.h"
#include "Misc/FileHelper.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/Paths.h"
#include "TimerManager.h"
#include "Editor.h"
#include "UObject/SavePackage.h"
#include "UObject/ObjectSaveContext.h"
#include "Async/Async.h"
#include "Containers/StringConv.h"
#include "Misc/Crc.h"
#include "Misc/PackageName.h"
#include "Misc/EngineVersionComparison.h"

FBlueprintSearchIndexer::FBlueprintSearchIndexer()
	: ActiveIndexingScopeHash(0)
	, bInvertedIndexDirty(false)
	, bRebuildingInvertedIndex(false)
	, bSearchIndexReady(false)
	, CurrentProgress(0)
	, TotalProgress(0)
	, bHasShutdown(false)
	, bIsIndexingPaused(false)
	, AssetRegistry(nullptr)
	, IndexingCompletedTime(0.0)
	, LastAssetChangeTime(0.0)
{
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Initializing ASYNC indexer system"));

	// Create the async worker thread
	AsyncIndexer = MakeShared<FAsyncBlueprintIndexer>();

	// Create the inverted search index
	InvertedIndex = MakeUnique<FInvertedSearchIndex>();

	// Capture the current package scope before registering asset-change delegates.
	RefreshIndexingScope();

	// Set callbacks
	AsyncIndexer->SetProgressCallback(FOnIndexingProgress::CreateRaw(this, &FBlueprintSearchIndexer::OnIndexingProgress));
	AsyncIndexer->SetCompleteCallback(FOnIndexingComplete::CreateRaw(this, &FBlueprintSearchIndexer::OnIndexingComplete));
	AsyncIndexer->SetAssetReindexedCallback(FOnAssetReindexed::CreateRaw(this, &FBlueprintSearchIndexer::OnAssetReindexed));

	// Get asset registry and register for events
	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
	AssetRegistry = &AssetRegistryModule.Get();

	// Register delegates for asset changes
	OnAssetAddedHandle = AssetRegistry->OnAssetAdded().AddRaw(this, &FBlueprintSearchIndexer::OnAssetAdded);
	OnAssetRemovedHandle = AssetRegistry->OnAssetRemoved().AddRaw(this, &FBlueprintSearchIndexer::OnAssetRemoved);
	OnAssetRenamedHandle = AssetRegistry->OnAssetRenamed().AddRaw(this, &FBlueprintSearchIndexer::OnAssetRenamed);
	// OnAssetUpdated is NOT used - we use OnPackageSaved instead to avoid save conflicts
	// OnAssetUpdatedHandle = AssetRegistry->OnAssetUpdated().AddRaw(this, &FBlueprintSearchIndexer::OnAssetUpdated);

	// Register for package saved events (fires AFTER save completes, no conflicts)
	OnPackageSavedHandle = UPackage::PackageSavedWithContextEvent.AddRaw(this, &FBlueprintSearchIndexer::OnPackageSaved);

	// Register for PIE (Play-In-Editor) events to pause/resume indexing
	PreBeginPIEHandle = FEditorDelegates::PreBeginPIE.AddRaw(this, &FBlueprintSearchIndexer::OnPreBeginPIE);
	EndPIEHandle = FEditorDelegates::EndPIE.AddRaw(this, &FBlueprintSearchIndexer::OnEndPIE);
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Registered PIE pause/resume delegates"));

	// Check if cache exists - if so, set loading flag immediately for early UI feedback
	// This prevents "Indexing 0/0..." from showing before we start loading cache
	FString CachePath = GetCacheFilePath();
	if (FPaths::FileExists(CachePath))
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache file detected at startup, setting loading flag for UI"));
		AsyncIndexer->SetLoadingCache(true);
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: ASYNC indexer initialized successfully!"));
}

FBlueprintSearchIndexer::~FBlueprintSearchIndexer()
{
	// Always call Shutdown if it hasn't been called yet
	if (!bHasShutdown)
	{
		Shutdown();
	}
}

void FBlueprintSearchIndexer::RefreshIndexingScope()
{
	const UGlobalSearchProSettings* Settings = UGlobalSearchProSettings::Get();
	if (Settings)
	{
		ActiveIndexingPackagePaths = Settings->GetIndexingPackagePaths();
	}
	else
	{
		ActiveIndexingPackagePaths.Reset();
		ActiveIndexingPackagePaths.Add(TEXT("/Game"));
	}

	ActiveIndexingPackagePaths.Sort();

	ActiveIndexingScopeHash = 0;
	for (const FString& PackagePath : ActiveIndexingPackagePaths)
	{
		ActiveIndexingScopeHash = FCrc::StrCrc32(*PackagePath, ActiveIndexingScopeHash);
	}

	// Asset-tag policy changes alter the result set just like a path-scope change,
	// so include them in cache identity. Order user arrays before hashing to avoid
	// invalidation caused only by reordering equivalent entries in Project Settings.
	if (Settings)
	{
		TArray<FString> AllowedTags;
		TArray<FString> BlockedTags;
		for (const FName Tag : Settings->AssetTagAllowList)
		{
			AllowedTags.Add(Tag.ToString());
		}
		for (const FName Tag : Settings->AssetTagBlockList)
		{
			BlockedTags.Add(Tag.ToString());
		}
		AllowedTags.Sort();
		BlockedTags.Sort();

		const FString TagPolicyIdentity = FString::Printf(
			TEXT("AssetTags=%d;MaxTags=%d;MaxLength=%d;Allow=%s;Block=%s"),
			Settings->bIndexAssetTags ? 1 : 0,
			Settings->MaxAssetTagsPerAsset,
			Settings->MaxAssetTagValueLength,
			*FString::Join(AllowedTags, TEXT(",")),
			*FString::Join(BlockedTags, TEXT(",")));
		ActiveIndexingScopeHash = FCrc::StrCrc32(*TagPolicyIdentity, ActiveIndexingScopeHash);
	}

	if (AsyncIndexer.IsValid())
	{
		AsyncIndexer->SetIndexingScopeHash(ActiveIndexingScopeHash);
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Active indexing scope: %s (hash=0x%08X)"),
		*FString::Join(ActiveIndexingPackagePaths, TEXT(", ")), ActiveIndexingScopeHash);
}

bool FBlueprintSearchIndexer::IsPathInIndexingScope(const FString& PackagePath) const
{
	FString NormalizedPath = PackagePath;
	NormalizedPath.TrimStartAndEndInline();
	NormalizedPath.ReplaceInline(TEXT("\\"), TEXT("/"));

	if (!NormalizedPath.IsEmpty() && !NormalizedPath.StartsWith(TEXT("/")))
	{
		NormalizedPath.InsertAt(0, TEXT('/'));
	}

	while (NormalizedPath.Len() > 1 && NormalizedPath.EndsWith(TEXT("/")))
	{
		NormalizedPath.LeftChopInline(1);
	}

	for (const FString& ScopeRoot : ActiveIndexingPackagePaths)
	{
		if (NormalizedPath.Equals(ScopeRoot, ESearchCase::IgnoreCase) ||
			NormalizedPath.StartsWith(ScopeRoot + TEXT("/"), ESearchCase::IgnoreCase))
		{
			return true;
		}
	}

	return false;
}

FIoHash FBlueprintSearchIndexer::BuildPackageStateHash(FName PackageName, const FIoHash& SavedHash, int64 DiskSize)
{
	FIoHashBuilder HashBuilder;
	const FString PackageNameString = PackageName.ToString();
	const FTCHARToUTF8 PackageNameUtf8(*PackageNameString);
	const int32 PackageNameLength = PackageNameUtf8.Length();
	HashBuilder.Update(&PackageNameLength, sizeof(PackageNameLength));
	HashBuilder.Update(PackageNameUtf8.Get(), PackageNameLength);

	const uint8 StateSource = SavedHash.IsZero() ? 0 : 1;
	HashBuilder.Update(&StateSource, sizeof(StateSource));
	if (StateSource != 0)
	{
		HashBuilder.Update(SavedHash.GetBytes(), sizeof(FIoHash::ByteArray));
	}
	else
	{
		// Unsaved/legacy packages can lack a SavedHash. Disk size is a weaker but
		// deterministic fallback; package name and package count still catch moves.
		HashBuilder.Update(&DiskSize, sizeof(DiskSize));
	}

	return HashBuilder.Finalize();
}

void FBlueprintSearchIndexer::XorHash(FIoHash& InOutAggregate, const FIoHash& Value)
{
	for (uint32 ByteIndex = 0; ByteIndex < sizeof(FIoHash::ByteArray); ++ByteIndex)
	{
		InOutAggregate.GetBytes()[ByteIndex] ^= Value.GetBytes()[ByteIndex];
	}
}

void FBlueprintSearchIndexer::PublishAssetStateFingerprint(bool bQueueOnIndexerPipe)
{
	if (!AsyncIndexer.IsValid())
	{
		return;
	}

	const int32 PackageCount = TrackedPackageStateHashes.Num();
	if (bQueueOnIndexerPipe)
	{
		AsyncIndexer->QueueAssetStateFingerprintUpdate(ActiveAssetStateHash, PackageCount);
	}
	else
	{
		AsyncIndexer->SetAssetStateFingerprint(ActiveAssetStateHash, PackageCount);
	}
}

void FBlueprintSearchIndexer::InitializeAssetStateFingerprint(const TArray<FAssetData>& Assets)
{
	TrackedAssetPackages.Empty();
	TrackedPackageAssetCounts.Empty();
	TrackedPackageStateHashes.Empty();
	ActiveAssetStateHash.Reset();

	for (const FAssetData& Asset : Assets)
	{
		const FName ObjectPath(*Asset.GetObjectPathString());
		if (!TrackedAssetPackages.Contains(ObjectPath))
		{
			TrackedAssetPackages.Add(ObjectPath, Asset.PackageName);
			++TrackedPackageAssetCounts.FindOrAdd(Asset.PackageName);
		}
	}

	TArray<FName> PackageNames;
	TrackedPackageAssetCounts.GetKeys(PackageNames);
	constexpr int32 PackageDataBatchSize = 1024;
	for (int32 BatchStart = 0; BatchStart < PackageNames.Num(); BatchStart += PackageDataBatchSize)
	{
		const int32 BatchCount = FMath::Min(PackageDataBatchSize, PackageNames.Num() - BatchStart);
		TArray<TOptional<FAssetPackageData>> PackageDatas;
		if (AssetRegistry)
		{
#if UE_VERSION_OLDER_THAN(5, 5, 0)
			PackageDatas.Reserve(BatchCount);
			for (int32 BatchIndex = 0; BatchIndex < BatchCount; ++BatchIndex)
			{
				PackageDatas.Add(AssetRegistry->GetAssetPackageDataCopy(PackageNames[BatchStart + BatchIndex]));
			}
#else
			PackageDatas = AssetRegistry->GetAssetPackageDatasCopy(
				MakeArrayView(PackageNames.GetData() + BatchStart, BatchCount));
#endif
		}

		for (int32 BatchIndex = 0; BatchIndex < BatchCount; ++BatchIndex)
		{
			FIoHash SavedHash;
			int64 DiskSize = -1;
			if (PackageDatas.IsValidIndex(BatchIndex) && PackageDatas[BatchIndex].IsSet())
			{
				const FAssetPackageData& PackageData = PackageDatas[BatchIndex].GetValue();
#if !UE_VERSION_OLDER_THAN(5, 4, 0)
				SavedHash = PackageData.GetPackageSavedHash();
#endif
				DiskSize = PackageData.DiskSize;
			}

			const FName PackageName = PackageNames[BatchStart + BatchIndex];
			const FIoHash PackageStateHash = BuildPackageStateHash(PackageName, SavedHash, DiskSize);
			TrackedPackageStateHashes.Add(PackageName, PackageStateHash);
			XorHash(ActiveAssetStateHash, PackageStateHash);
		}
	}

	PublishAssetStateFingerprint(false);
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset-state fingerprint built for %d assets in %d packages"),
		TrackedAssetPackages.Num(), TrackedPackageStateHashes.Num());
}

void FBlueprintSearchIndexer::RefreshTrackedPackageState(FName PackageName, const FIoHash* SavedHashOverride, int64 DiskSizeOverride)
{
	if (const FIoHash* PreviousHash = TrackedPackageStateHashes.Find(PackageName))
	{
		XorHash(ActiveAssetStateHash, *PreviousHash);
		TrackedPackageStateHashes.Remove(PackageName);
	}

	const int32* AssetCount = TrackedPackageAssetCounts.Find(PackageName);
	if (!AssetCount || *AssetCount <= 0)
	{
		return;
	}

	FIoHash SavedHash;
	int64 DiskSize = DiskSizeOverride;
	if (SavedHashOverride)
	{
		SavedHash = *SavedHashOverride;
	}
	else if (AssetRegistry)
	{
		const TOptional<FAssetPackageData> PackageData = AssetRegistry->GetAssetPackageDataCopy(PackageName);
		if (PackageData.IsSet())
		{
			const FAssetPackageData& PackageDataValue = PackageData.GetValue();
#if !UE_VERSION_OLDER_THAN(5, 4, 0)
			SavedHash = PackageDataValue.GetPackageSavedHash();
#endif
			DiskSize = PackageDataValue.DiskSize;
		}
	}

	const FIoHash PackageStateHash = BuildPackageStateHash(PackageName, SavedHash, DiskSize);
	TrackedPackageStateHashes.Add(PackageName, PackageStateHash);
	XorHash(ActiveAssetStateHash, PackageStateHash);
}

void FBlueprintSearchIndexer::TrackSavedAssetState(const FAssetData& AssetData, const FIoHash& SavedHash, int64 DiskSize)
{
	const FName ObjectPath(*AssetData.GetObjectPathString());
	if (const FName* PreviousPackage = TrackedAssetPackages.Find(ObjectPath))
	{
		if (*PreviousPackage != AssetData.PackageName)
		{
			FName PreviousPackageName = *PreviousPackage;
			TrackedAssetPackages.Remove(ObjectPath);
			if (int32* PreviousCount = TrackedPackageAssetCounts.Find(PreviousPackageName))
			{
				if (--(*PreviousCount) <= 0)
				{
					TrackedPackageAssetCounts.Remove(PreviousPackageName);
				}
			}
			RefreshTrackedPackageState(PreviousPackageName);
		}
	}

	if (!TrackedAssetPackages.Contains(ObjectPath))
	{
		TrackedAssetPackages.Add(ObjectPath, AssetData.PackageName);
		++TrackedPackageAssetCounts.FindOrAdd(AssetData.PackageName);
	}

	RefreshTrackedPackageState(AssetData.PackageName, &SavedHash, DiskSize);
	PublishAssetStateFingerprint(true);
}

void FBlueprintSearchIndexer::RemoveTrackedAssetState(const FString& ObjectPath)
{
	const FName ObjectPathName(*ObjectPath);
	const FName* PackageNamePtr = TrackedAssetPackages.Find(ObjectPathName);
	if (!PackageNamePtr)
	{
		return;
	}

	const FName PackageName = *PackageNamePtr;
	TrackedAssetPackages.Remove(ObjectPathName);
	if (int32* AssetCount = TrackedPackageAssetCounts.Find(PackageName))
	{
		if (--(*AssetCount) <= 0)
		{
			TrackedPackageAssetCounts.Remove(PackageName);
		}
	}

	RefreshTrackedPackageState(PackageName);
	PublishAssetStateFingerprint(true);
}

void FBlueprintSearchIndexer::RenameTrackedAssetState(const FString& OldObjectPath, const FAssetData& NewAssetData)
{
	const FName OldObjectPathName(*OldObjectPath);
	FName OldPackageName(*FPackageName::ObjectPathToPackageName(OldObjectPath));
	if (const FName* TrackedOldPackage = TrackedAssetPackages.Find(OldObjectPathName))
	{
		OldPackageName = *TrackedOldPackage;
		TrackedAssetPackages.Remove(OldObjectPathName);
		if (int32* OldCount = TrackedPackageAssetCounts.Find(OldPackageName))
		{
			if (--(*OldCount) <= 0)
			{
				TrackedPackageAssetCounts.Remove(OldPackageName);
			}
		}
	}

	const FName NewObjectPath(*NewAssetData.GetObjectPathString());
	if (!TrackedAssetPackages.Contains(NewObjectPath))
	{
		TrackedAssetPackages.Add(NewObjectPath, NewAssetData.PackageName);
		++TrackedPackageAssetCounts.FindOrAdd(NewAssetData.PackageName);
	}

	RefreshTrackedPackageState(OldPackageName);
	if (NewAssetData.PackageName != OldPackageName)
	{
		RefreshTrackedPackageState(NewAssetData.PackageName);
	}
	PublishAssetStateFingerprint(true);
}

void FBlueprintSearchIndexer::Shutdown()
{
	// Prevent double shutdown
	if (bHasShutdown)
	{
		return;
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Shutting down ASYNC indexer..."));

	bHasShutdown = true;
	ClearOwnedTimers();

	// Stop all external event sources before waiting for background work.
	if (FModuleManager::Get().IsModuleLoaded("AssetRegistry") && AssetRegistry)
	{
		if (OnFilesLoadedHandle.IsValid())
		{
			AssetRegistry->OnFilesLoaded().Remove(OnFilesLoadedHandle);
			OnFilesLoadedHandle.Reset();
		}
		if (OnAssetAddedHandle.IsValid())
		{
			AssetRegistry->OnAssetAdded().Remove(OnAssetAddedHandle);
			OnAssetAddedHandle.Reset();
		}
		if (OnAssetRemovedHandle.IsValid())
		{
			AssetRegistry->OnAssetRemoved().Remove(OnAssetRemovedHandle);
			OnAssetRemovedHandle.Reset();
		}
		if (OnAssetRenamedHandle.IsValid())
		{
			AssetRegistry->OnAssetRenamed().Remove(OnAssetRenamedHandle);
			OnAssetRenamedHandle.Reset();
		}
		if (OnAssetUpdatedHandle.IsValid())
		{
			AssetRegistry->OnAssetUpdated().Remove(OnAssetUpdatedHandle);
			OnAssetUpdatedHandle.Reset();
		}
	}

	if (OnPackageSavedHandle.IsValid())
	{
		UPackage::PackageSavedWithContextEvent.Remove(OnPackageSavedHandle);
		OnPackageSavedHandle.Reset();
	}
	if (PreBeginPIEHandle.IsValid())
	{
		FEditorDelegates::PreBeginPIE.Remove(PreBeginPIEHandle);
		PreBeginPIEHandle.Reset();
	}
	if (EndPIEHandle.IsValid())
	{
		FEditorDelegates::EndPIE.Remove(EndPIEHandle);
		EndPIEHandle.Reset();
	}

	WaitForInvertedIndexRebuild();

	// Unbind callbacks first; queued notifications will see an empty delegate.
	if (AsyncIndexer.IsValid())
	{
		AsyncIndexer->ClearCallbacks();
		AsyncIndexer->Shutdown();
		AsyncIndexer.Reset();
	}

	// Clear inverted index (with lock to ensure no background task is using it)
	{
		FScopeLock Lock(&InvertedIndexMutex);
		if (InvertedIndex.IsValid())
		{
			InvertedIndex->ClearIndex();
			InvertedIndex.Reset();
		}
	}

	AssetRegistry = nullptr;
	TrackedAssetPackages.Empty();
	TrackedPackageAssetCounts.Empty();
	TrackedPackageStateHashes.Empty();
	ActiveAssetStateHash.Reset();

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: ASYNC indexer shut down successfully"));
}

void FBlueprintSearchIndexer::ClearOwnedTimers()
{
	PendingSavedAssets.Empty();
	if (!GEditor)
	{
		return;
	}

	GEditor->GetTimerManager()->ClearTimer(DebouncedCacheSaveTimer);
	DebouncedCacheSaveTimer.Invalidate();
	GEditor->GetTimerManager()->ClearTimer(InvertedIndexRebuildTimer);
	InvertedIndexRebuildTimer.Invalidate();
	GEditor->GetTimerManager()->ClearTimer(SavedAssetReindexTimer);
	SavedAssetReindexTimer.Invalidate();
}

void FBlueprintSearchIndexer::WaitForInvertedIndexRebuild()
{
	if (InvertedIndexRebuildFuture.IsValid())
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Waiting for inverted index rebuild to complete..."));
		InvertedIndexRebuildFuture.Wait();
		InvertedIndexRebuildFuture = TFuture<void>();
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Inverted index rebuild completed"));
	}
}

void FBlueprintSearchIndexer::StartIndexing()
{
	if (bHasShutdown)
	{
		return;
	}

	if (!AsyncIndexer.IsValid())
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: AsyncIndexer is invalid!"));
		return;
	}

	if (!AssetRegistry)
	{
		UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: AssetRegistry is invalid!"));
		return;
	}

	// Check if Asset Registry is still loading
	if (AssetRegistry->IsLoadingAssets())
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset Registry still loading, waiting..."));

		// Wait for Asset Registry to finish loading before indexing
		if (!OnFilesLoadedHandle.IsValid())
		{
			OnFilesLoadedHandle = AssetRegistry->OnFilesLoaded().AddRaw(this, &FBlueprintSearchIndexer::OnAssetRegistryFilesLoaded);
		}
		return;
	}

	// Settings changes take effect on a new indexing run (startup or explicit Re-index).
	RefreshIndexingScope();

	// Build filter for assets we care about (MUST be done on Game Thread!)
	FARFilter Filter;

	//========================================================================
	// Blueprints
	//========================================================================
	Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());

	//========================================================================
	// Data Assets
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("DataAsset")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("DataTable")));
	// UserDefinedStruct moved to CoreUObject in UE5.5 (was in Engine before)
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/CoreUObject"), TEXT("UserDefinedStruct")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("UserDefinedEnum")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("CurveFloat")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("CurveLinearColor")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("CurveVector")));

	//========================================================================
	// Materials & Textures
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("Material")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("MaterialInstance")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("MaterialInstanceConstant")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("MaterialFunction")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("Texture2D")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("TextureCube")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("TextureRenderTarget2D")));

	//========================================================================
	// Meshes
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("StaticMesh")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("SkeletalMesh")));

	//========================================================================
	// Animation
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("AnimSequence")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("AnimMontage")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("BlendSpace")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("BlendSpace1D")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("AnimComposite")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("AimOffsetBlendSpace")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("PoseAsset")));

	//========================================================================
	// Audio
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("SoundCue")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("SoundWave")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("SoundClass")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("SoundMix")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("DialogueWave")));

	//========================================================================
	// VFX
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("ParticleSystem")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Niagara"), TEXT("NiagaraSystem")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Niagara"), TEXT("NiagaraEmitter")));

	//========================================================================
	// AI
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/AIModule"), TEXT("BehaviorTree")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/AIModule"), TEXT("BlackboardData")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/AIModule"), TEXT("EnvQuery")));

	//========================================================================
	// Enhanced Input
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/EnhancedInput"), TEXT("InputAction")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/EnhancedInput"), TEXT("InputMappingContext")));

	//========================================================================
	// World & Levels
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("World")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/LevelSequence"), TEXT("LevelSequence")));

	//========================================================================
	// Physics
	//========================================================================
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("PhysicsAsset")));
	Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/PhysicsCore"), TEXT("PhysicalMaterial")));

	//========================================================================
	// Optional/editor asset families represented by visible search filters.
	// FTopLevelAssetPath values are data-only: unavailable optional modules are
	// simply ignored by Asset Registry, without loading or linking them.
	//========================================================================
	auto AddAssetClass = [&Filter](const TCHAR* ModuleName, const TCHAR* ClassName)
	{
		Filter.ClassPaths.Add(FTopLevelAssetPath(ModuleName, ClassName));
	};

	AddAssetClass(TEXT("/Script/Engine"), TEXT("Texture"));
	AddAssetClass(TEXT("/Script/Engine"), TEXT("ReverbEffect"));
	AddAssetClass(TEXT("/Script/Engine"), TEXT("SoundAttenuation"));
	AddAssetClass(TEXT("/Script/Engine"), TEXT("SoundConcurrency"));
	AddAssetClass(TEXT("/Script/Engine"), TEXT("Skeleton"));
	AddAssetClass(TEXT("/Script/Engine"), TEXT("MirrorDataTable"));
	AddAssetClass(TEXT("/Script/Engine"), TEXT("SubsurfaceProfile"));
	AddAssetClass(TEXT("/Script/Engine"), TEXT("RuntimeVirtualTexture"));

	AddAssetClass(TEXT("/Script/Niagara"), TEXT("NiagaraScript"));
	AddAssetClass(TEXT("/Script/MediaAssets"), TEXT("MediaPlayer"));
	AddAssetClass(TEXT("/Script/MediaAssets"), TEXT("MediaSource"));
	AddAssetClass(TEXT("/Script/MediaAssets"), TEXT("MediaTexture"));
	AddAssetClass(TEXT("/Script/ImgMedia"), TEXT("ImgMediaSource"));

	AddAssetClass(TEXT("/Script/Foliage"), TEXT("FoliageType"));
	AddAssetClass(TEXT("/Script/Landscape"), TEXT("LandscapeLayerInfoObject"));
	AddAssetClass(TEXT("/Script/Landscape"), TEXT("LandscapeGrassType"));
	AddAssetClass(TEXT("/Script/ProceduralFoliage"), TEXT("ProceduralFoliageSpawner"));
	AddAssetClass(TEXT("/Script/PCG"), TEXT("PCGGraph"));

	AddAssetClass(TEXT("/Script/Paper2D"), TEXT("PaperSprite"));
	AddAssetClass(TEXT("/Script/Paper2D"), TEXT("PaperFlipbook"));
	AddAssetClass(TEXT("/Script/Paper2D"), TEXT("PaperTileSet"));
	AddAssetClass(TEXT("/Script/Paper2D"), TEXT("PaperTileMap"));

	AddAssetClass(TEXT("/Script/ControlRigDeveloper"), TEXT("ControlRigBlueprint"));
	AddAssetClass(TEXT("/Script/ControlRig"), TEXT("ControlRigPoseAsset"));
	AddAssetClass(TEXT("/Script/LevelSequence"), TEXT("ControlRigSequence"));
	AddAssetClass(TEXT("/Script/MetasoundEngine"), TEXT("MetaSoundSource"));
	AddAssetClass(TEXT("/Script/MetasoundEngine"), TEXT("MetaSoundPatch"));
	AddAssetClass(TEXT("/Script/AudioModulation"), TEXT("SoundModulationPatch"));

	AddAssetClass(TEXT("/Script/GeometryCollectionEngine"), TEXT("GeometryCollection"));
	AddAssetClass(TEXT("/Script/ChaosCaching"), TEXT("ChaosCacheCollection"));
	AddAssetClass(TEXT("/Script/FieldSystemEngine"), TEXT("FieldSystem"));
	AddAssetClass(TEXT("/Script/GeometryCache"), TEXT("GeometryCache"));

	AddAssetClass(TEXT("/Script/GameplayAbilities"), TEXT("GameplayEffect"));
	AddAssetClass(TEXT("/Script/GameplayAbilities"), TEXT("GameplayCueNotify_Static"));
	AddAssetClass(TEXT("/Script/GameplayAbilities"), TEXT("GameplayCueNotify_Actor"));
	AddAssetClass(TEXT("/Script/IKRig"), TEXT("IKRigDefinition"));
	AddAssetClass(TEXT("/Script/IKRig"), TEXT("IKRetargeter"));
	AddAssetClass(TEXT("/Script/MassEntity"), TEXT("MassEntityConfigAsset"));
	AddAssetClass(TEXT("/Script/StateTreeModule"), TEXT("StateTree"));
	AddAssetClass(TEXT("/Script/SmartObjectsModule"), TEXT("SmartObjectDefinition"));

	Filter.bRecursiveClasses = true;
	Filter.bIncludeOnlyOnDiskAssets = false;
	for (const FString& PackagePath : ActiveIndexingPackagePaths)
	{
		Filter.PackagePaths.Add(FName(*PackagePath));
	}
	Filter.bRecursivePaths = true;

	// Get all assets (MUST be done on Game Thread!)
	TArray<FAssetData> AllAssets;
	AssetRegistry->GetAssets(Filter, AllAssets);

	// Apply the same scope helper used by incremental asset events.
	TArray<FAssetData> AssetsToIndex;
	for (const FAssetData& Asset : AllAssets)
	{
		FString PackagePath = Asset.PackageName.ToString();
		if (IsPathInIndexingScope(PackagePath))
		{
			AssetsToIndex.Add(Asset);
		}
	}

	// The cache is valid only for this exact set of package SavedHashes.
	InitializeAssetStateFingerprint(AssetsToIndex);

	// Check if cache exists - if so, set loading flag BEFORE starting indexing
	// This prevents the "Indexing 0/1234..." message from appearing
	FString CachePath = GetCacheFilePath();
	if (FPaths::FileExists(CachePath))
	{
		// Set the flag IMMEDIATELY so UI shows "Loading from local cache..." instead of "Indexing 0/1234..."
		AsyncIndexer->SetLoadingCache(true);
	}

	// OPTIMIZATION: Pass InvertedIndex pointer so it can be loaded from cache
	// This avoids expensive rebuild on startup (saves 2-5 seconds on large projects)
	AsyncIndexer->SetInvertedIndexForCacheLoad(InvertedIndex.Get());

	// Start indexing via Tasks System (will load cache if available)
	AsyncIndexer->StartIndexing(AssetsToIndex);
}

void FBlueprintSearchIndexer::OnAssetRegistryFilesLoaded()
{
	if (AssetRegistry && OnFilesLoadedHandle.IsValid())
	{
		AssetRegistry->OnFilesLoaded().Remove(OnFilesLoadedHandle);
		OnFilesLoadedHandle.Reset();
	}

	if (!bHasShutdown)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset Registry loaded, starting indexing now..."));
		StartIndexing();
	}
}

bool FBlueprintSearchIndexer::IsIndexingComplete() const
{
	if (AsyncIndexer.IsValid())
	{
		return AsyncIndexer->IsIndexingComplete() && bSearchIndexReady;
	}
	return false;
}

bool FBlueprintSearchIndexer::IsResolvingReferences() const
{
	return AsyncIndexer.IsValid() && AsyncIndexer->IsResolvingReferences();
}

bool FBlueprintSearchIndexer::IsSavingCache() const
{
	return AsyncIndexer.IsValid() && AsyncIndexer->IsSavingCache();
}

bool FBlueprintSearchIndexer::IsLoadingCache() const
{
	return AsyncIndexer.IsValid() && AsyncIndexer->IsLoadingCache();
}

bool FBlueprintSearchIndexer::HasCacheLoadError() const
{
	return AsyncIndexer.IsValid() && AsyncIndexer->HasCacheLoadError();
}

FString FBlueprintSearchIndexer::GetCacheLoadErrorMessage() const
{
	return AsyncIndexer.IsValid() ? AsyncIndexer->GetCacheLoadErrorMessage() : FString();
}

int32 FBlueprintSearchIndexer::GetDeferredReferencesCount() const
{
	if (!AsyncIndexer.IsValid())
	{
		return 0;
	}
	return AsyncIndexer->GetDeferredReferencesCount();
}

float FBlueprintSearchIndexer::GetIndexingProgress() const
{
	int32 Total = TotalProgress.Load();
	if (Total == 0)
	{
		return 0.0f;
	}

	int32 Current = CurrentProgress.Load();
	return static_cast<float>(Current) / static_cast<float>(Total);
}

int32 FBlueprintSearchIndexer::GetTotalBlueprintsCount() const
{
	return TotalProgress.Load();
}

int32 FBlueprintSearchIndexer::GetIndexedCount() const
{
	return CurrentProgress.Load();
}

TArray<FBlueprintSearchResult> FBlueprintSearchIndexer::Search(const FString& Query, int32 MaxResults, const TSet<ESearchResultType>* TypeFilters)
{
	if (Query.IsEmpty() || !IsIndexingComplete())
	{
		return TArray<FBlueprintSearchResult>();
	}

	if (!AsyncIndexer.IsValid())
	{
		return TArray<FBlueprintSearchResult>();
	}

	TArray<FBlueprintSearchResult> SearchResults;
	AsyncIndexer->ReadResults([&](const TArray<FBlueprintSearchResult>& AllResults)
	{

	// Resolve candidates while both the results snapshot and inverted index are stable.
	TArray<int32> MatchIndices;
	bool bUseInvertedIndex = false;
	{
		FScopeLock IndexLock(&InvertedIndexMutex);
		// The mutex already makes an in-progress mutation safe. Prefer waiting for
		// that background update over falling back to a different query language
		// while the index is dirty/rebuilding.
		if (InvertedIndex.IsValid() && InvertedIndex->IsIndexBuilt())
		{
			MatchIndices = InvertedIndex->Search(Query, AllResults, MaxResults * 2, TypeFilters);
			bUseInvertedIndex = true;
		}
	}

	if (bUseInvertedIndex)
	{
		TArray<FBlueprintSearchResult> Results;
		Results.Reserve(MatchIndices.Num());

		// Track seen results to prevent duplicates (key = Path::Type::DisplayName)
		TSet<FString> SeenResults;

		for (int32 Index : MatchIndices)
		{
			if (AllResults.IsValidIndex(Index))
			{
				const FBlueprintSearchResult& Result = AllResults[Index];

				// Skip soft-deleted entries (preserved for index stability)
				if (Result.DisplayName.IsEmpty())
				{
					continue;
				}

				// Apply type filter
				if (TypeFilters && !TypeFilters->Contains(Result.Type))
				{
					continue;
				}

				// Generate unique key for deduplication (excludes array index)
				FString DedupeKey = FString::Printf(TEXT("%s::%d::%s"),
					*Result.BlueprintPath,
					static_cast<int32>(Result.Type),
					*Result.DisplayName);

				// Skip if we've already seen this result
				if (SeenResults.Contains(DedupeKey))
				{
					continue;
				}
				SeenResults.Add(DedupeKey);

				// Copy and add score
				FBlueprintSearchResult MutableResult = Result;
				MutableResult.Score = CalculateScore(MutableResult, Query);
				Results.Add(MutableResult);

				if (Results.Num() >= MaxResults)
				{
					break;
				}
			}
		}

		SearchResults = MoveTemp(Results);
		return;
	}

	// Fallback to linear search if inverted index not ready
	TArray<FBlueprintSearchResult> Results;
	FString LowerQuery = Query.ToLower();

	// Build normalized query (alphanumeric only) for cross-boundary matching
	FString NormalizedQuery;
	for (TCHAR c : LowerQuery)
	{
		if (FChar::IsAlnum(c))
		{
			NormalizedQuery.AppendChar(c);
		}
	}

	// Track seen results to prevent duplicates (key = Path::Type::DisplayName)
	TSet<FString> SeenResults;

	for (const FBlueprintSearchResult& Result : AllResults)
	{
		// Skip soft-deleted entries (preserved for index stability)
		if (Result.DisplayName.IsEmpty())
		{
			continue;
		}

		// Apply type filter FIRST (before matching query)
		if (TypeFilters && !TypeFilters->Contains(Result.Type))
		{
			continue; // Skip this result - type is filtered out
		}

		FString LowerDisplayName = Result.DisplayName.ToLower();
		bool bMatches = LowerDisplayName.Contains(LowerQuery);

		// Cross-boundary matching: "InteractEnd" should match "Interact End"
		// "GameInstance" should match "BP_ParcelGameInstance"
		if (!bMatches && NormalizedQuery.Len() >= 3)
		{
			FString NormalizedDisplayName;
			for (TCHAR c : LowerDisplayName)
			{
				if (FChar::IsAlnum(c))
				{
					NormalizedDisplayName.AppendChar(c);
				}
			}
			bMatches = NormalizedDisplayName.Contains(NormalizedQuery);
		}

		// For tags, also search in ContextInfo
		if (!bMatches && (Result.Type == ESearchResultType::AssetTag || Result.Type == ESearchResultType::GameplayTag))
		{
			FString LowerContextInfo = Result.ContextInfo.ToLower();
			bMatches = LowerContextInfo.Contains(LowerQuery);
		}

		if (bMatches)
		{
			// Generate unique key for deduplication (excludes array index)
			FString DedupeKey = FString::Printf(TEXT("%s::%d::%s"),
				*Result.BlueprintPath,
				static_cast<int32>(Result.Type),
				*Result.DisplayName);

			// Skip if we've already seen this result
			if (SeenResults.Contains(DedupeKey))
			{
				continue;
			}
			SeenResults.Add(DedupeKey);

			// Copy result since we need to modify Score (Result is const ref)
			FBlueprintSearchResult MutableResult = Result;
			MutableResult.Score = CalculateScore(MutableResult, Query);
			Results.Add(MutableResult);
		}
	}

	// Sort by score (highest first)
	Results.Sort([](const FBlueprintSearchResult& A, const FBlueprintSearchResult& B)
	{
		return A.Score > B.Score;
	});

	// Limit results
	if (Results.Num() > MaxResults)
	{
		Results.SetNum(MaxResults);
	}

	SearchResults = MoveTemp(Results);
	});

	return SearchResults;
}

TArray<FBlueprintSearchResult> FBlueprintSearchIndexer::GetResults() const
{
	if (!AsyncIndexer.IsValid())
	{
		return TArray<FBlueprintSearchResult>();
	}
	return AsyncIndexer->GetResultsSnapshot();
}

int32 FBlueprintSearchIndexer::GetResultCount() const
{
	if (!AsyncIndexer.IsValid())
	{
		return 0;
	}
	int32 ResultCount = 0;
	AsyncIndexer->ReadResults([&ResultCount](const TArray<FBlueprintSearchResult>& Results)
	{
		ResultCount = Results.Num();
	});
	return ResultCount;
}

float FBlueprintSearchIndexer::CalculateScore(const FBlueprintSearchResult& Result, const FString& Query) const
{
	if (Query.Contains(TEXT("||")))
	{
		TArray<FString> Clauses;
		Query.ParseIntoArray(Clauses, TEXT("||"), true);
		float BestClauseScore = 0.0f;
		for (FString Clause : Clauses)
		{
			Clause.TrimStartAndEndInline();
			if (!Clause.IsEmpty())
			{
				BestClauseScore = FMath::Max(BestClauseScore, CalculateScore(Result, Clause));
			}
		}
		return BestClauseScore;
	}

	float Score = 0.0f;
	FString LowerDisplayName = Result.DisplayName.ToLower();
	FString LowerQuery = Query.ToLower();

	// Build normalized versions (alphanumeric only) for cross-boundary matching
	FString NormalizedDisplayName;
	for (TCHAR c : LowerDisplayName)
	{
		if (FChar::IsAlnum(c))
		{
			NormalizedDisplayName.AppendChar(c);
		}
	}

	FString NormalizedQuery;
	for (TCHAR c : LowerQuery)
	{
		if (FChar::IsAlnum(c))
		{
			NormalizedQuery.AppendChar(c);
		}
	}

	// For tags, check both DisplayName AND ContextInfo
	FString SearchText = LowerDisplayName;
	if (Result.Type == ESearchResultType::AssetTag || Result.Type == ESearchResultType::GameplayTag)
	{
		SearchText = LowerDisplayName + TEXT(" ") + Result.ContextInfo.ToLower();
	}

	// Exact match gets highest score
	if (LowerDisplayName.Equals(LowerQuery) || NormalizedDisplayName == NormalizedQuery ||
		Result.ContextInfo.ToLower().Equals(LowerQuery))
	{
		Score = 100.0f;
	}
	// Starts with query gets high score
	else if (LowerDisplayName.StartsWith(LowerQuery) || NormalizedDisplayName.StartsWith(NormalizedQuery) ||
		Result.ContextInfo.ToLower().StartsWith(LowerQuery))
	{
		Score = 80.0f;
	}
	// Contains query gets medium score (check both raw and normalized)
	else if (SearchText.Contains(LowerQuery) || NormalizedDisplayName.Contains(NormalizedQuery))
	{
		Score = 50.0f;
	}

	// Bonus points for type priority
	switch (Result.Type)
	{
		case ESearchResultType::Blueprint:
			Score += 10.0f;
			break;
		case ESearchResultType::Function:
			Score += 8.0f;
			break;
		case ESearchResultType::Event:
		case ESearchResultType::CustomEvent:
			Score += 7.0f;
			break;
		case ESearchResultType::Variable:
			Score += 6.0f;
			break;
		case ESearchResultType::Macro:
			Score += 5.0f;
			break;
		case ESearchResultType::GameplayTag:
			Score += 9.0f;
			break;
		case ESearchResultType::AssetTag:
			Score += 4.0f;
			break;
		default:
			break;
	}

	return Score;
}

void FBlueprintSearchIndexer::OnAssetAdded(const FAssetData& AssetData)
{
	if (!IsPathInIndexingScope(AssetData.PackageName.ToString()))
	{
		return;
	}

	// DON'T reindex on asset added - new assets aren't saved to disk yet!
	// When the user saves the asset, OnPackageSaved will fire and index it then.
	//
	// This prevents errors when:
	// 1. User creates new blueprint → OnAssetAdded fires
	// 2. We try to async load it → FAILS because file doesn't exist on disk yet
	// 3. User saves → Conflicts with our load attempt
	//
	// The correct flow:
	// 1. User creates new blueprint → OnAssetAdded fires → we do nothing
	// 2. User saves → OnPackageSaved fires → we index (safe, file exists now)

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset added (will index on first save): %s"), *AssetData.AssetName.ToString());
}

void FBlueprintSearchIndexer::OnAssetRemoved(const FAssetData& AssetData)
{
	FString PackagePath = AssetData.PackageName.ToString();
	if (!IsPathInIndexingScope(PackagePath))
	{
		return;
	}

	// Skip if indexing hasn't completed yet
	if (!AsyncIndexer.IsValid() || !AsyncIndexer->IsIndexingComplete())
	{
		return;
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset removed, removing from index: %s"), *AssetData.AssetName.ToString());

	// Remove from index via Tasks System (thread-safe via pipe)
	if (AsyncIndexer.IsValid())
	{
		FString AssetPath = AssetData.GetObjectPathString();
		AsyncIndexer->RemoveAssetFromIndex(AssetPath);
		RemoveTrackedAssetState(AssetPath);

		// Request debounced cache save and mark inverted index for incremental update
		RequestDebouncedCacheSave();
		MarkInvertedIndexDirtyForAsset(AssetPath);
	}
}

void FBlueprintSearchIndexer::OnAssetRenamed(const FAssetData& AssetData, const FString& OldPath)
{
	const FString NewPackagePath = AssetData.PackageName.ToString();
	const bool bOldPathInScope = IsPathInIndexingScope(OldPath);
	const bool bNewPathInScope = IsPathInIndexingScope(NewPackagePath);
	if (!bOldPathInScope && !bNewPathInScope)
	{
		return;
	}

	// Skip if indexing hasn't completed yet
	if (!AsyncIndexer.IsValid() || !AsyncIndexer->IsIndexingComplete())
	{
		return;
	}

	// Keep the index correct when assets move into, out of, or within the active scope.
	if (AsyncIndexer.IsValid())
	{
		const FString NewPath = AssetData.GetObjectPathString();

		if (bOldPathInScope && bNewPathInScope)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset renamed inside indexing scope: %s -> %s"), *OldPath, *NewPath);
			AsyncIndexer->RenameAssetInIndex(OldPath, NewPath);
			RenameTrackedAssetState(OldPath, AssetData);
			MarkInvertedIndexDirtyForAsset(NewPath);
		}
		else if (bOldPathInScope)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset moved out of indexing scope: %s"), *OldPath);
			AsyncIndexer->RemoveAssetFromIndex(OldPath);
			RemoveTrackedAssetState(OldPath);
			MarkInvertedIndexDirtyForAsset(OldPath);
		}
		else
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset moved into indexing scope: %s"), *NewPath);
			AsyncIndexer->ReindexSingleAsset(AssetData);
			RenameTrackedAssetState(OldPath, AssetData);
			MarkInvertedIndexDirtyForAsset(NewPath);
		}

		RequestDebouncedCacheSave();
	}
}

void FBlueprintSearchIndexer::OnAssetUpdated(const FAssetData& AssetData)
{
	// DISABLED: We now use OnPackageSaved instead to avoid save conflicts
	// OnAssetUpdated fires while the asset is being saved, causing conflicts
	// OnPackageSaved fires AFTER the save completes, so it's safe to reindex
	return;
}

void FBlueprintSearchIndexer::OnPackageSaved(const FString& PackageFileName, UPackage* Package, FObjectPostSaveContext ObjectSaveContext)
{
	// Skip if indexing hasn't completed yet
	if (!AsyncIndexer.IsValid() || !AsyncIndexer->IsIndexingComplete())
	{
		return;
	}

	// Ignore events immediately after indexing completes
	// (Unreal fires many save events when blueprints are loaded/unloaded during indexing)
	double TimeSinceCompletion = FPlatformTime::Seconds() - IndexingCompletedTime;
	if (TimeSinceCompletion < 5.0)  // Grace period: 5 seconds
	{
		return;
	}

	// Validate package
	if (!Package)
	{
		return;
	}

	FString PackageName = Package->GetName();
	if (!IsPathInIndexingScope(PackageName))
	{
		return;
	}

	// Skip transient packages (e.g., Blueprints loaded for diff comparison)
	// Only skip if the package itself is marked as transient (RF_Transient)
	// This catches Blueprints loaded from snapshot files for visual comparison
	if (Package->HasAnyFlags(RF_Transient))
	{
		return;
	}

	// Skip snapshot files (BlueprintsUndoPlus stores snapshots in Saved/BlueprintSnapshots)
	// These are .usnapshot files that should not be indexed
	if (PackageFileName.Contains(TEXT("BlueprintSnapshots")) ||
		PackageFileName.EndsWith(TEXT(".usnapshot")))
	{
		return;
	}

	// Get the main asset from the package
	UObject* Asset = Package->FindAssetInPackage();
	if (!Asset)
	{
		return;
	}

	// Get FAssetData from the asset registry
	if (!AssetRegistry)
	{
		return;
	}

	FAssetData AssetData = AssetRegistry->GetAssetByObjectPath(FSoftObjectPath(Asset));
	if (!AssetData.IsValid())
	{
		return;
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Package saved, reindexing: %s"), *AssetData.AssetName.ToString());

	if (!AsyncIndexer.IsValid())
	{
		return;
	}

	// Never traverse Blueprint graphs or mutate the global index inside Unreal's
	// save notification. Deduplicate rapid saves and reindex shortly after this
	// callback returns so Save itself stays responsive.
	const FString AssetPath = AssetData.GetObjectPathString();
	PendingSavedAssets.Add(AssetPath, Asset);
	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(SavedAssetReindexTimer);
		GEditor->GetTimerManager()->SetTimer(
			SavedAssetReindexTimer,
			FTimerDelegate::CreateRaw(this, &FBlueprintSearchIndexer::ProcessPendingSavedAssets),
			0.5f,
			false);
	}

	// Update the inexpensive package fingerprint immediately. The result mutation
	// and cache write are deferred and retain their own ordering through the pipe.
	const int64 PackageDiskSize = PackageFileName.IsEmpty() ? -1 : IFileManager::Get().FileSize(*PackageFileName);
#if UE_VERSION_OLDER_THAN(5, 4, 0)
	TrackSavedAssetState(AssetData, FIoHash(), PackageDiskSize);
#else
	TrackSavedAssetState(AssetData, Package->GetSavedHash(), PackageDiskSize);
#endif
}

void FBlueprintSearchIndexer::ProcessPendingSavedAssets()
{
	SavedAssetReindexTimer.Invalidate();
	if (bHasShutdown || !AssetRegistry || !AsyncIndexer.IsValid())
	{
		PendingSavedAssets.Empty();
		return;
	}

	TMap<FString, TWeakObjectPtr<UObject>> SavedAssets = MoveTemp(PendingSavedAssets);
	PendingSavedAssets.Empty();

	int32 QueuedUpdates = 0;
	for (const TPair<FString, TWeakObjectPtr<UObject>>& SavedAsset : SavedAssets)
	{
		const FString& AssetPath = SavedAsset.Key;
		const FAssetData AssetData = AssetRegistry->GetAssetByObjectPath(FSoftObjectPath(AssetPath));
		if (!AssetData.IsValid() || !IsPathInIndexingScope(AssetData.PackageName.ToString()))
		{
			continue;
		}

		if (UBlueprint* LoadedBlueprint = Cast<UBlueprint>(SavedAsset.Value.Get()))
		{
			// The saved Blueprint is normally still open. Reuse it without creating a
			// StreamableHandle that could retain the package after its editor closes.
			AsyncIndexer->IndexLoadedBlueprint(LoadedBlueprint, AssetData);
		}
		else
		{
			AsyncIndexer->ReindexSingleAsset(AssetData);
		}
		++QueuedUpdates;
	}

	if (QueuedUpdates > 0)
	{
		UE_LOG(LogGlobalSearchPro, Verbose,
			TEXT("GlobalSearchPro: Deferred reindex queued for %d saved asset(s)"), QueuedUpdates);
	}
}

FString FBlueprintSearchIndexer::GetCacheFilePath()
{
	return FAsyncBlueprintIndexer::GetCacheFilePath();
}

void FBlueprintSearchIndexer::ForceReindex()
{
	if (bHasShutdown)
	{
		return;
	}

	UE_LOG(LogGlobalSearchPro, Display, TEXT("GlobalSearchPro: Force reindex requested - restarting indexing..."));
	ClearOwnedTimers();
	WaitForInvertedIndexRebuild();

	{
		FScopeLock Lock(&PendingUpdatesMutex);
		PendingInvertedIndexUpdates.Empty();
	}
	bInvertedIndexDirty = false;
	bRebuildingInvertedIndex = false;
	bSearchIndexReady = false;

	// Reset own progress counters so UI shows 0%
	CurrentProgress.Store(0);
	TotalProgress.Store(0);

	// Reset AsyncIndexer state (clears in-progress flag, pending assets, load handles)
	if (AsyncIndexer.IsValid())
	{
		AsyncIndexer->ResetForForceReindex();
	}

	// Clear and reset InvertedIndex
	{
		FScopeLock Lock(&InvertedIndexMutex);
		if (InvertedIndex.IsValid())
		{
			InvertedIndex->ClearIndex();
		}
	}

	// Delete cache file
	FString CachePath = GetCacheFilePath();
	if (FPaths::FileExists(CachePath))
	{
		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		bool bDeleted = PlatformFile.DeleteFile(*CachePath);
		if (bDeleted)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache file deleted successfully: %s"), *CachePath);
		}
		else
		{
			UE_LOG(LogGlobalSearchPro, Error, TEXT("GlobalSearchPro: FAILED to delete cache file: %s"), *CachePath);
		}
	}
	else
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Cache file did not exist: %s"), *CachePath);
	}

	// Restart indexing
	StartIndexing();
}

void FBlueprintSearchIndexer::PrepareForBlueprintRestore(const FString& BlueprintPath)
{
	if (AsyncIndexer.IsValid())
	{
		AsyncIndexer->PrepareForBlueprintRestore(BlueprintPath);
	}
}

void FBlueprintSearchIndexer::CleanupInvalidEntries()
{
	if (AsyncIndexer.IsValid())
	{
		AsyncIndexer->CleanupInvalidEntries();
	}
}

void FBlueprintSearchIndexer::CleanupInvalidEntriesIfNeeded()
{
	if (AsyncIndexer.IsValid())
	{
		AsyncIndexer->CleanupInvalidEntriesIfNeeded();
	}
}

void FBlueprintSearchIndexer::OnIndexingProgress(int32 Current, int32 Total)
{
	if (bHasShutdown)
	{
		return;
	}

	CurrentProgress.Store(Current);
	TotalProgress.Store(Total);
}

void FBlueprintSearchIndexer::OnAssetReindexed(const FString& AssetPath)
{
	if (!bHasShutdown)
	{
		MarkInvertedIndexDirtyForAsset(AssetPath);
		// Start the disk-cache debounce only after the replacement rows reached
		// Results. This guarantees that the cache cannot overtake a slow load or
		// Blueprint extraction.
		RequestDebouncedCacheSave();
	}
}

void FBlueprintSearchIndexer::OnIndexingComplete()
{
	if (bHasShutdown)
	{
		return;
	}

	// Called from Game Thread by worker thread
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Indexing COMPLETE!"));

	// Store completion time to ignore spurious OnAssetUpdated events
	IndexingCompletedTime = FPlatformTime::Seconds();

	// Clear dirty flag since we're building fresh
	bInvertedIndexDirty = false;

	// Check if InvertedIndex was loaded from cache (OPTIMIZATION)
	// If it was, we can skip the expensive rebuild
	{
		FScopeLock Lock(&InvertedIndexMutex);
		if (InvertedIndex.IsValid() && InvertedIndex->IsIndexBuilt())
		{
			bSearchIndexReady = true;
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: InvertedIndex loaded from cache (%d words, %lld bytes), skipping rebuild!"),
				InvertedIndex->GetWordCount(), InvertedIndex->GetMemoryUsage());
			return;
		}
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Building inverted index in background (NO COPY optimization)..."));

	// Mark that we're rebuilding
	bRebuildingInvertedIndex = true;

	// Build the inverted index for fast exact/prefix lookups IN BACKGROUND THREAD
	// OPTIMIZATION: Use BuildInvertedIndexFromResults which holds a read lock
	// instead of copying the entire 500K+ results array (saves ~1-2GB RAM!)
	// Store the future so Shutdown() can wait for it deterministically
	TWeakPtr<FBlueprintSearchIndexer> WeakIndexer = AsShared();
	InvertedIndexRebuildFuture = Async(EAsyncExecution::Thread, [WeakIndexer]()
	{
		TSharedPtr<FBlueprintSearchIndexer> StrongThis = WeakIndexer.Pin();
		if (!StrongThis.IsValid()) return;

		// Check if shutdown was requested before starting expensive work
		if (StrongThis->bHasShutdown)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Shutdown requested, skipping inverted index build"));
			StrongThis->bRebuildingInvertedIndex = false;
			return;
		}

		// Validate AsyncIndexer and InvertedIndex
		if (!StrongThis->AsyncIndexer.IsValid() || !StrongThis->InvertedIndex.IsValid())
		{
			UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: AsyncIndexer or InvertedIndex invalid, skipping build"));
			StrongThis->bRebuildingInvertedIndex = false;
			return;
		}

		// Build inverted index directly from Results without copying the array
		// This method holds the read lock internally during the entire build
		bool bSuccess = StrongThis->AsyncIndexer->BuildInvertedIndexFromResults(
			StrongThis->InvertedIndex.Get(), &StrongThis->InvertedIndexMutex);

		if (!bSuccess)
		{
			UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Failed to build inverted index"));
			StrongThis->bRebuildingInvertedIndex = false;
			return;
		}

		StrongThis->bSearchIndexReady = true;
		StrongThis->bRebuildingInvertedIndex = false;
		if (!StrongThis->bHasShutdown)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Ready to search with inverted index!"));
			if (StrongThis->AsyncIndexer.IsValid())
			{
				UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Saving cache with InvertedIndex..."));
				StrongThis->AsyncIndexer->SaveCacheWithIndex(
					StrongThis->InvertedIndex.Get(), &StrongThis->InvertedIndexMutex);
			}
		}
	});
}

void FBlueprintSearchIndexer::RequestDebouncedCacheSave()
{
	if (bHasShutdown)
	{
		return;
	}

	// Update last change time
	LastAssetChangeTime = FPlatformTime::Seconds();

	// Cache save debounce: 30 seconds to batch multiple changes together
	// This significantly reduces save frequency in large projects (30k+ blueprints)
	constexpr float CACHE_SAVE_DEBOUNCE_SECONDS = 30.0f;

	// If timer is already active, it will restart automatically on next fire
	// Otherwise, start a new timer
	if (!DebouncedCacheSaveTimer.IsValid() && GEditor)
	{
		// Always use the editor timer manager. Using the PIE world's manager here
		// made the raw callback impossible to clear reliably during module shutdown.
		GEditor->GetTimerManager()->SetTimer(
			DebouncedCacheSaveTimer,
			FTimerDelegate::CreateRaw(this, &FBlueprintSearchIndexer::DebouncedCacheSaveCallback),
			CACHE_SAVE_DEBOUNCE_SECONDS,
			false);
	}
}

void FBlueprintSearchIndexer::DebouncedCacheSaveCallback()
{
	if (bHasShutdown)
	{
		return;
	}

	// Cache save debounce: 30 seconds to batch multiple changes together
	constexpr double CACHE_SAVE_DEBOUNCE_SECONDS = 30.0;

	// Check if there have been more changes in the debounce window
	double TimeSinceLastChange = FPlatformTime::Seconds() - LastAssetChangeTime;

	if (TimeSinceLastChange < CACHE_SAVE_DEBOUNCE_SECONDS)
	{
		// More changes happened recently, reschedule
		if (GEditor)
		{
			GEditor->GetTimerManager()->SetTimer(
				DebouncedCacheSaveTimer,
				FTimerDelegate::CreateRaw(this, &FBlueprintSearchIndexer::DebouncedCacheSaveCallback),
				static_cast<float>(CACHE_SAVE_DEBOUNCE_SECONDS),
				false);
		}
		return;
	}

	// IMPORTANT: Don't save cache while InvertedIndex is still being built!
	// Saving now would create a cache WITHOUT the InvertedIndex, which defeats the purpose.
	if (bRebuildingInvertedIndex)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Debounced cache save delayed - InvertedIndex still building"));
		// Reschedule for later
		if (GEditor)
		{
			GEditor->GetTimerManager()->SetTimer(
				DebouncedCacheSaveTimer,
				FTimerDelegate::CreateRaw(this, &FBlueprintSearchIndexer::DebouncedCacheSaveCallback),
				5.0f, // Check again in 5 seconds
				false);
		}
		return;
	}

	// No recent changes, safe to save cache
	DebouncedCacheSaveTimer.Invalidate();

	if (AsyncIndexer.IsValid())
	{
		// Cleanup any stale entries before saving (handles restored/reloaded Blueprints)
		AsyncIndexer->CleanupInvalidEntries();

		// Only log "with InvertedIndex" if it's actually built
		bool bHasInvertedIndex = InvertedIndex.IsValid() && InvertedIndex->IsIndexBuilt();
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Debounced cache save triggered (InvertedIndex: %s)"),
			bHasInvertedIndex ? TEXT("YES") : TEXT("NO"));

		// Save with InvertedIndex to ensure it's cached for next startup.
		// Pass the index mutex so serialization can't race with incremental updates.
		AsyncIndexer->SaveCacheWithIndex(InvertedIndex.Get(), &InvertedIndexMutex);
	}
}

//========================================================================
// PIE (Play-In-Editor) Pause/Resume
//========================================================================

void FBlueprintSearchIndexer::OnPreBeginPIE(bool bIsSimulating)
{
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: PIE starting - pausing background indexing"));
	PauseIndexing();
}

void FBlueprintSearchIndexer::OnEndPIE(bool bIsSimulating)
{
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: PIE ended - resuming background indexing"));
	ResumeIndexing();
}

void FBlueprintSearchIndexer::PauseIndexing()
{
	if (!bIsIndexingPaused)
	{
		bIsIndexingPaused = true;
		if (AsyncIndexer.IsValid())
		{
			AsyncIndexer->SetPaused(true);
		}
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Indexing PAUSED"));
	}
}

void FBlueprintSearchIndexer::ResumeIndexing()
{
	if (bIsIndexingPaused)
	{
		bIsIndexingPaused = false;
		if (AsyncIndexer.IsValid())
		{
			AsyncIndexer->SetPaused(false);
		}
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Indexing RESUMED"));
	}
}

//========================================================================
// Inverted Index Management
//========================================================================

bool FBlueprintSearchIndexer::IsInvertedIndexReady() const
{
	FScopeLock Lock(&InvertedIndexMutex);

	// Not ready if we're currently rebuilding the index or if it's dirty
	if (bRebuildingInvertedIndex || bInvertedIndexDirty)
	{
		return false;
	}
	return InvertedIndex.IsValid() && InvertedIndex->IsIndexBuilt();
}

void FBlueprintSearchIndexer::RebuildInvertedIndex()
{
	{
		FScopeLock Lock(&InvertedIndexMutex);
		if (!InvertedIndex.IsValid())
		{
			InvertedIndex = MakeUnique<FInvertedSearchIndex>();
		}
	}

	if (!AsyncIndexer.IsValid())
	{
		return;
	}

	// Clear dirty flag
	bInvertedIndexDirty = false;

	// Build with the canonical lock order: ResultsLock -> InvertedIndexMutex.
	AsyncIndexer->BuildInvertedIndexFromResults(InvertedIndex.Get(), &InvertedIndexMutex);
}

void FBlueprintSearchIndexer::MarkInvertedIndexDirty()
{
	if (bHasShutdown)
	{
		return;
	}

	// Do not make the Game Thread wait for a background index mutation merely to
	// record more pending work. The pointer is only destroyed on this thread after
	// Shutdown has waited for the worker.
	if (!InvertedIndex.IsValid())
	{
		return;
	}
	if (!bRebuildingInvertedIndex)
	{
		FScopeLock Lock(&InvertedIndexMutex);
		if (!InvertedIndex->IsIndexBuilt())
		{
			return;
		}
	}

	// Mark as dirty
	bInvertedIndexDirty = true;

	// Debounce: rebuild after 2 seconds of no changes
	// This batches multiple rapid changes together
	constexpr float REBUILD_DEBOUNCE_SECONDS = 2.0f;

	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(InvertedIndexRebuildTimer);
		GEditor->GetTimerManager()->SetTimer(
			InvertedIndexRebuildTimer,
			FTimerDelegate::CreateRaw(this, &FBlueprintSearchIndexer::DebouncedInvertedIndexRebuildCallback),
			REBUILD_DEBOUNCE_SECONDS,
			false // One-shot timer
		);
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Inverted index marked dirty, will rebuild in %.1f seconds"), REBUILD_DEBOUNCE_SECONDS);
}

void FBlueprintSearchIndexer::MarkInvertedIndexDirtyForAsset(const FString& AssetPath)
{
	if (bHasShutdown)
	{
		return;
	}

	if (!InvertedIndex.IsValid())
	{
		return;
	}
	if (!bRebuildingInvertedIndex)
	{
		FScopeLock Lock(&InvertedIndexMutex);
		if (!InvertedIndex->IsIndexBuilt())
		{
			return;
		}
	}

	// Add to pending updates set
	{
		FScopeLock Lock(&PendingUpdatesMutex);
		PendingInvertedIndexUpdates.Add(AssetPath);
	}

	// Mark as dirty
	bInvertedIndexDirty = true;

	// Debounce: rebuild/update after 2 seconds of no changes
	constexpr float REBUILD_DEBOUNCE_SECONDS = 2.0f;

	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(InvertedIndexRebuildTimer);
		GEditor->GetTimerManager()->SetTimer(
			InvertedIndexRebuildTimer,
			FTimerDelegate::CreateRaw(this, &FBlueprintSearchIndexer::DebouncedInvertedIndexRebuildCallback),
			REBUILD_DEBOUNCE_SECONDS,
			false
		);
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Inverted index marked dirty for asset %s"), *AssetPath);
}

void FBlueprintSearchIndexer::UpdateInvertedIndexForAsset(const FString& AssetPath)
{
	TSet<FString> AssetPaths;
	AssetPaths.Add(AssetPath);
	UpdateInvertedIndexForAssets(AssetPaths);
}

void FBlueprintSearchIndexer::UpdateInvertedIndexForAssets(const TSet<FString>& AssetPaths)
{
	// Results have stable array slots, so a batch can discover every affected row
	// with one results scan and remove all old postings with one vocabulary pass.

	if (AssetPaths.IsEmpty() || !InvertedIndex.IsValid() || !AsyncIndexer.IsValid())
	{
		return;
	}

	TArray<int32> AffectedIndices;
	TSet<int32> IndicesToRemove;
	AsyncIndexer->ReadResults([&](const TArray<FBlueprintSearchResult>& Results)
	{
		for (int32 i = 0; i < Results.Num(); ++i)
		{
			if (!AssetPaths.Contains(Results[i].BlueprintPath))
			{
				continue;
			}
			IndicesToRemove.Add(i);
			// Only re-index LIVE entries. Soft-deleted tombstones keep their BlueprintPath
			// (so RemoveResultsByBlueprintPath below still purges their stale indices), but
			// they must NOT be re-added — detect them via the empty-DisplayName marker.
			if (!Results[i].DisplayName.IsEmpty())
			{
				AffectedIndices.Add(i);
			}
		}

		// Lock order is ResultsLock -> InvertedIndexMutex, matching full index builds.
		FScopeLock Lock(&InvertedIndexMutex);

		InvertedIndex->RemoveResultsByIndices(IndicesToRemove);

		// Then add all new entries as one batch. Rebuilding SortedWords once per
		// result made a single Blueprint save extremely expensive in large projects.
		InvertedIndex->AddResults(Results, AffectedIndices);
	});

	UE_LOG(LogGlobalSearchPro, Verbose,
		TEXT("GlobalSearchPro: Incrementally updated inverted index for %d asset(s) (%d live entries)"),
		AssetPaths.Num(), AffectedIndices.Num());
}

void FBlueprintSearchIndexer::DebouncedInvertedIndexRebuildCallback()
{
	InvertedIndexRebuildTimer.Invalidate();

	if (bHasShutdown)
	{
		return;
	}

	// Skip if not dirty anymore (e.g., full rebuild happened)
	if (!bInvertedIndexDirty)
	{
		return;
	}

	// Preserve the pending work while another background update owns the index.
	if (bRebuildingInvertedIndex)
	{
		if (GEditor)
		{
			GEditor->GetTimerManager()->SetTimer(
				InvertedIndexRebuildTimer,
				FTimerDelegate::CreateRaw(this, &FBlueprintSearchIndexer::DebouncedInvertedIndexRebuildCallback),
				0.5f,
				false);
		}
		return;
	}

	// Get pending updates and decide between incremental vs full rebuild
	TSet<FString> PendingUpdates;
	{
		FScopeLock Lock(&PendingUpdatesMutex);
		PendingUpdates = MoveTemp(PendingInvertedIndexUpdates);
		PendingInvertedIndexUpdates.Empty();
	}

	// OPTIMIZATION: Use incremental update when fewer assets changed
	// With 40K blueprints and 700K entries (~17 entries/blueprint):
	// - 100 blueprints = ~1,700 entries to update (fast)
	// - Full rebuild = 700,000 entries (slow)
	// Even 500 modified blueprints is still faster incrementally
	constexpr int32 INCREMENTAL_UPDATE_THRESHOLD = 500;

	if (PendingUpdates.Num() > 0 && PendingUpdates.Num() <= INCREMENTAL_UPDATE_THRESHOLD)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Using INCREMENTAL update for %d assets (fast path)"), PendingUpdates.Num());

		bRebuildingInvertedIndex = true;
		bInvertedIndexDirty = false;

		// Updating posting lists may still touch a large vocabulary. Keep that work
		// away from the Game Thread so saving an asset cannot halt the editor.
		TWeakPtr<FBlueprintSearchIndexer> WeakIndexer = AsShared();
		InvertedIndexRebuildFuture = Async(EAsyncExecution::Thread,
			[WeakIndexer, PendingUpdates = MoveTemp(PendingUpdates)]() mutable
		{
			TSharedPtr<FBlueprintSearchIndexer> StrongThis = WeakIndexer.Pin();
			if (!StrongThis.IsValid() || StrongThis->bHasShutdown)
			{
				return;
			}

			if (!StrongThis->bHasShutdown)
			{
				StrongThis->UpdateInvertedIndexForAssets(PendingUpdates);
			}

			StrongThis->bRebuildingInvertedIndex = false;
			if (!StrongThis->bHasShutdown)
			{
				UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Incremental update complete!"));
			}
		});
		return;
	}

	// Fall back to full rebuild if too many changes or no specific assets tracked
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Using FULL rebuild (%d assets changed, threshold=%d) - NO COPY optimization"),
		PendingUpdates.Num(), INCREMENTAL_UPDATE_THRESHOLD);

	// Validate before starting background thread
	if (!AsyncIndexer.IsValid() || !InvertedIndex.IsValid())
	{
		bInvertedIndexDirty = false;
		return;
	}

	// Mark as rebuilding and clear dirty flag
	bRebuildingInvertedIndex = true;
	bInvertedIndexDirty = false;

	// Rebuild in background thread using NO COPY optimization
	TWeakPtr<FBlueprintSearchIndexer> WeakIndexer = AsShared();
	InvertedIndexRebuildFuture = Async(EAsyncExecution::Thread, [WeakIndexer]()
	{
		TSharedPtr<FBlueprintSearchIndexer> StrongThis = WeakIndexer.Pin();
		if (!StrongThis.IsValid()) return;

		// Check if shutdown was requested before starting expensive work
		if (StrongThis->bHasShutdown)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Shutdown requested, skipping inverted index rebuild"));
			StrongThis->bRebuildingInvertedIndex = false;
			return;
		}

		// Validate again in background thread
		if (!StrongThis->AsyncIndexer.IsValid() || !StrongThis->InvertedIndex.IsValid())
		{
			UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: AsyncIndexer or InvertedIndex invalid, skipping rebuild"));
			StrongThis->bRebuildingInvertedIndex = false;
			return;
		}

		// Build directly from Results without copying (saves ~1-2GB RAM!)
		bool bSuccess = StrongThis->AsyncIndexer->BuildInvertedIndexFromResults(
			StrongThis->InvertedIndex.Get(), &StrongThis->InvertedIndexMutex);

		if (!bSuccess)
		{
			UE_LOG(LogGlobalSearchPro, Warning, TEXT("GlobalSearchPro: Failed to rebuild inverted index"));
			StrongThis->bRebuildingInvertedIndex = false;
			return;
		}

		StrongThis->bRebuildingInvertedIndex = false;
		if (!StrongThis->bHasShutdown)
		{
			UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Inverted index rebuild complete!"));
		}
	});
}

//========================================================================
// Autocomplete
//========================================================================

TArray<FString> FBlueprintSearchIndexer::GetAutocompleteSuggestions(const FString& Prefix, int32 MaxSuggestions) const
{
	if (Prefix.Len() < 2)
	{
		return TArray<FString>();
	}

	FScopeLock Lock(&InvertedIndexMutex);
	if (bRebuildingInvertedIndex || bInvertedIndexDirty || !InvertedIndex.IsValid() || !InvertedIndex->IsIndexBuilt())
	{
		return TArray<FString>();
	}

	return InvertedIndex->GetAutocompleteSuggestions(Prefix, MaxSuggestions);
}

//========================================================================
// Search with Fuzzy Matching
//========================================================================

TArray<FBlueprintSearchResult> FBlueprintSearchIndexer::SearchWithFuzzy(const FString& Query, int32 MaxResults, const TSet<ESearchResultType>* TypeFilters, float FuzzyThreshold)
{
	if (Query.IsEmpty() || !IsIndexingComplete())
	{
		return TArray<FBlueprintSearchResult>();
	}

	if (!AsyncIndexer.IsValid())
	{
		return TArray<FBlueprintSearchResult>();
	}

	TArray<FBlueprintSearchResult> SearchResults;
	bool bUsedInvertedIndex = false;
	AsyncIndexer->ReadResults([&](const TArray<FBlueprintSearchResult>& AllResults)
	{
		TArray<int32> MatchIndices;
		{
			FScopeLock IndexLock(&InvertedIndexMutex);
			if (!InvertedIndex.IsValid() || !InvertedIndex->IsIndexBuilt())
			{
				return;
			}

			MatchIndices = InvertedIndex->SearchWithFuzzy(Query, AllResults, MaxResults * 2, FuzzyThreshold);
		}

		if (MatchIndices.IsEmpty())
		{
			bUsedInvertedIndex = true;
			return;
		}

		bUsedInvertedIndex = true;

		TArray<FBlueprintSearchResult> Results;
		Results.Reserve(MatchIndices.Num());

		// Track seen results to prevent duplicates (key = Path::Type::DisplayName)
		TSet<FString> SeenResults;

		for (int32 Index : MatchIndices)
		{
			if (AllResults.IsValidIndex(Index))
			{
				const FBlueprintSearchResult& Result = AllResults[Index];

				// Skip soft-deleted entries (preserved for index stability)
				if (Result.DisplayName.IsEmpty())
				{
					continue;
				}

				// Apply type filter
				if (TypeFilters && !TypeFilters->Contains(Result.Type))
				{
					continue;
				}

				// Generate unique key for deduplication (excludes array index)
				FString DedupeKey = FString::Printf(TEXT("%s::%d::%s"),
					*Result.BlueprintPath,
					static_cast<int32>(Result.Type),
					*Result.DisplayName);

				// Skip if we've already seen this result
				if (SeenResults.Contains(DedupeKey))
				{
					continue;
				}
				SeenResults.Add(DedupeKey);

				Results.Add(Result);

				if (Results.Num() >= MaxResults)
				{
					break;
				}
			}
		}

		SearchResults = MoveTemp(Results);
	});

	if (bUsedInvertedIndex)
	{
		return SearchResults;
	}

	// Fallback to regular search if inverted index not ready
	return Search(Query, MaxResults, TypeFilters);
}

