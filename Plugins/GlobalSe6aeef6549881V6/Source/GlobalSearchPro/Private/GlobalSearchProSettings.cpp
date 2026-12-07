// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchProSettings.h"
#include "GlobalSearchCore.h"
#include "Interfaces/IPluginManager.h"

namespace
{
	const UEnum* GetSearchResultTypeEnum()
	{
		// UE 5.8 no longer exposes a generated StaticEnum<T>() specialization for
		// every reflected enum in the same way as earlier releases. Resolve the
		// registered enum object by its stable script path instead; this works from
		// UE 5.3 onward and keeps the persisted config names version-independent.
		return FindObject<UEnum>(nullptr, TEXT("/Script/GlobalSearchPro.ESearchResultType"));
	}

	FString NormalizePackagePath(FString Path)
	{
		Path.TrimStartAndEndInline();
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));

		if (!Path.IsEmpty() && !Path.StartsWith(TEXT("/")))
		{
			Path.InsertAt(0, TEXT('/'));
		}

		while (Path.Len() > 1 && Path.EndsWith(TEXT("/")))
		{
			Path.LeftChopInline(1);
		}

		return Path;
	}

	bool IsPathWithinRoot(const FString& Path, const FString& Root)
	{
		return Path.Equals(Root, ESearchCase::IgnoreCase) ||
			Path.StartsWith(Root + TEXT("/"), ESearchCase::IgnoreCase);
	}
}

UGlobalSearchProSettings::UGlobalSearchProSettings()
	: bLoadMapPreviews(false)
	, bShowInLevelEditor(true)
	, bShowInBlueprintEditor(false)
	, bShowInWidgetEditor(false)
	, bShowInAnimBlueprintEditor(false)
	, bIndexPluginContent(false)
	, BlueprintsPerTick(10)              // Reduced to 10 to avoid saturating StreamableManager
	, BatchProcessingDelayMs(200)        // Increased to 200ms to give system breathing room
	, AssetsPerWorkerTick(100)            // Process 100 assets per worker tick
	, WorkerThreadTickRateMs(16)          // ~60 FPS worker thread
	, bIndexAssetTags(true)
	, MaxAssetTagsPerAsset(48)
	, MaxAssetTagValueLength(1024)
{
}

const UGlobalSearchProSettings* UGlobalSearchProSettings::Get()
{
	return GetDefault<UGlobalSearchProSettings>();
}

UGlobalSearchProSettings* UGlobalSearchProSettings::GetMutable()
{
	return GetMutableDefault<UGlobalSearchProSettings>();
}

void UGlobalSearchProSettings::SaveSettings()
{
	SaveConfig();
}

bool UGlobalSearchProSettings::IsLocationEnabled(ESearchBarLocation Location) const
{
	switch (Location)
	{
	case ESearchBarLocation::LevelEditor:
		return bShowInLevelEditor;
	case ESearchBarLocation::BlueprintEditor:
		return bShowInBlueprintEditor;
	case ESearchBarLocation::WidgetEditor:
		return bShowInWidgetEditor;
	case ESearchBarLocation::AnimBlueprintEditor:
		return bShowInAnimBlueprintEditor;
	default:
		return true;
	}
}

TArray<FString> UGlobalSearchProSettings::GetIndexingPackagePaths() const
{
	TArray<FString> PackagePaths;
	PackagePaths.Add(TEXT("/Game"));

	if (!bIndexPluginContent || PluginContentPaths.IsEmpty())
	{
		return PackagePaths;
	}

	TArray<FString> EnabledPluginRoots;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
	{
		const FString PluginRoot = NormalizePackagePath(Plugin->GetMountedAssetPath());
		if (!PluginRoot.IsEmpty())
		{
			EnabledPluginRoots.AddUnique(PluginRoot);
		}
	}

	for (const FGlobalSearchPluginContentPath& ConfiguredPath : PluginContentPaths)
	{
		const FString NormalizedPath = NormalizePackagePath(ConfiguredPath.Path);
		if (NormalizedPath.IsEmpty())
		{
			continue;
		}

		const bool bBelongsToEnabledPlugin = EnabledPluginRoots.ContainsByPredicate(
			[&NormalizedPath](const FString& PluginRoot)
			{
				return IsPathWithinRoot(NormalizedPath, PluginRoot);
			});

		if (bBelongsToEnabledPlugin)
		{
			PackagePaths.AddUnique(NormalizedPath);
		}
	}

	PackagePaths.Sort();
	return PackagePaths;
}

void UGlobalSearchProSettings::LoadTypeFilterPreset(TSet<ESearchResultType>& OutActiveFilters) const
{
	FGlobalSearchCore::InitializeAllFiltersActive(OutActiveFilters);

	const UEnum* ResultTypeEnum = GetSearchResultTypeEnum();
	if (!ResultTypeEnum)
	{
		return;
	}

	const TArray<ESearchResultType>& SupportedTypes = FGlobalSearchCore::GetAllFilterTypes();
	for (const FString& DisabledTypeName : DisabledSearchResultTypes)
	{
		const int64 EnumValue = ResultTypeEnum->GetValueByNameString(DisabledTypeName);
		if (EnumValue == INDEX_NONE)
		{
			continue;
		}

		const ESearchResultType Type = static_cast<ESearchResultType>(EnumValue);
		if (SupportedTypes.Contains(Type))
		{
			OutActiveFilters.Remove(Type);
		}
	}
}

void UGlobalSearchProSettings::SaveTypeFilterPreset(const TSet<ESearchResultType>& ActiveFilters)
{
	const UEnum* ResultTypeEnum = GetSearchResultTypeEnum();
	if (!ResultTypeEnum)
	{
		return;
	}

	TArray<FString> NewDisabledTypes;
	for (const ESearchResultType Type : FGlobalSearchCore::GetAllFilterTypes())
	{
		if (!ActiveFilters.Contains(Type))
		{
			NewDisabledTypes.Add(ResultTypeEnum->GetNameStringByValue(static_cast<int64>(Type)));
		}
	}
	NewDisabledTypes.Sort();

	if (DisabledSearchResultTypes != NewDisabledTypes)
	{
		DisabledSearchResultTypes = MoveTemp(NewDisabledTypes);
		SaveConfig();
	}
}
