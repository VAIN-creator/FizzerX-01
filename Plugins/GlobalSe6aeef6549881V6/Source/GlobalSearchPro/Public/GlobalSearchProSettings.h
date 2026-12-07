// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "UObject/NoExportTypes.h"
#include "GlobalSearchProSettings.generated.h"

enum class ESearchResultType : uint8;

/** Enum for search bar locations */
UENUM()
enum class ESearchBarLocation : uint8
{
	LevelEditor,
	BlueprintEditor,
	WidgetEditor,
	AnimBlueprintEditor
};

/** A plugin content path selected from the Content Browser hierarchy. */
USTRUCT()
struct GLOBALSEARCHPRO_API FGlobalSearchPluginContentPath
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Plugin Content")
	FString Path;
};

/**
 * Settings for Global Search Pro plugin
 * Configure where to display the search bar and other options
 */
UCLASS(config = EditorPerProjectUserSettings, defaultconfig, meta = (DisplayName = "Global Search Pro"))
class GLOBALSEARCHPRO_API UGlobalSearchProSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UGlobalSearchProSettings();

	/** Get the settings instance (const) */
	static const UGlobalSearchProSettings* Get();

	/** Get the settings instance (mutable) */
	static UGlobalSearchProSettings* GetMutable();

	/** Save settings to config */
	void SaveSettings();

	/** Check if a specific location is enabled */
	bool IsLocationEnabled(ESearchBarLocation Location) const;

	/** Build the normalized package roots used by the indexer. /Game is always included. */
	TArray<FString> GetIndexingPackagePaths() const;

	/** Restore the per-project filter preset. Newly added filter types remain enabled by default. */
	void LoadTypeFilterPreset(TSet<ESearchResultType>& OutActiveFilters) const;

	/** Persist the disabled filter types for future editor sessions. */
	void SaveTypeFilterPreset(const TSet<ESearchResultType>& ActiveFilters);

	/** Whether selecting a map result may load it to build a preview. Disabled by default. */
	UPROPERTY(config, EditAnywhere, Category = "Search", meta = (
		DisplayName = "Load Map Previews",
		ToolTip = "Allow selecting a map result to load that map for preview. Disabled by default because large maps can stall the editor. Maps remain searchable and can still be opened explicitly."
	))
	bool bLoadMapPreviews;

	// ---- Search Bar Display Locations ----

	/** Show search bar in the Level Editor toolbar */
	UPROPERTY(config, EditAnywhere, Category = "Search Bar Locations", meta = (DisplayName = "Level Editor"))
	bool bShowInLevelEditor;

	/** Show search bar in the Blueprint Editor toolbar */
	UPROPERTY(config, EditAnywhere, Category = "Search Bar Locations", meta = (DisplayName = "Blueprint Editor"))
	bool bShowInBlueprintEditor;

	/** Show search bar in the Widget Blueprint Editor toolbar */
	UPROPERTY(config, EditAnywhere, Category = "Search Bar Locations", meta = (DisplayName = "Widget Blueprint Editor"))
	bool bShowInWidgetEditor;

	/** Show search bar in the Animation Blueprint Editor toolbar */
	UPROPERTY(config, EditAnywhere, Category = "Search Bar Locations", meta = (DisplayName = "Animation Blueprint Editor"))
	bool bShowInAnimBlueprintEditor;

	// ---- Indexing Settings ----

	/** Allow the indexer to include selected content folders from enabled plugins */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Scope", meta = (
		DisplayName = "Index Plugin Content",
		ToolTip = "Include the selected plugin content paths in addition to /Game. Run Re-index after changing this setting."
	))
	bool bIndexPluginContent;

	/** Plugin mount roots or subfolders to include (for example /MyPlugin or /MyPlugin/Blueprints) */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Scope", meta = (
		DisplayName = "Plugin Content Paths",
		ToolTip = "Choose plugin content roots or subfolders to index. Only paths belonging to enabled content plugins are accepted. /Game is always indexed. Run Re-index after changing this list.",
		ContentDir,
		LongPackageName,
		EditCondition = "bIndexPluginContent"
	))
	TArray<FGlobalSearchPluginContentPath> PluginContentPaths;

	/** Number of async loads to schedule per batch (lower = smoother, higher = faster indexing) */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Performance", meta = (
		DisplayName = "Async Loads Per Batch",
		ToolTip = "How many blueprints to schedule for async loading per batch. Lower values reduce memory pressure and prevent overwhelming the asset loading system.",
		ClampMin = "1",
		ClampMax = "100"
	))
	int32 BlueprintsPerTick;

	/** Delay in milliseconds between processing batches (lower = faster, higher = smoother editor) */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Performance", meta = (
		DisplayName = "Batch Processing Delay (ms)",
		ToolTip = "How long to wait between processing batches. Higher values give the editor more breathing room.",
		ClampMin = "1",
		ClampMax = "1000"
	))
	int32 BatchProcessingDelayMs;

	/** Maximum number of assets to process per worker thread tick */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Performance", meta = (
		DisplayName = "Assets Per Worker Tick",
		ToolTip = "How many assets to process per iteration of the worker thread. Lower = more gradual indexing.",
		ClampMin = "10",
		ClampMax = "500"
	))
	int32 AssetsPerWorkerTick;

	/** Worker thread tick rate in milliseconds (how often the worker processes batches) */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Performance", meta = (
		DisplayName = "Worker Thread Tick Rate (ms)",
		ToolTip = "How frequently the background worker thread processes assets. ~16ms = 60 FPS, ~33ms = 30 FPS",
		ClampMin = "1",
		ClampMax = "100"
	))
	int32 WorkerThreadTickRateMs;

	/** Index searchable Asset Registry metadata alongside asset names. */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Asset Tags", meta = (
		DisplayName = "Index Asset Tags",
		ToolTip = "Index selected Asset Registry metadata values. Disable this if asset-name search is sufficient for your project."
	))
	bool bIndexAssetTags;

	/** If non-empty, only these metadata keys are indexed. */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Asset Tags", meta = (
		DisplayName = "Asset Tag Allow List",
		ToolTip = "Optional metadata-key allow list. Leave empty to allow all non-internal keys."
	))
	TArray<FName> AssetTagAllowList;

	/** Additional metadata keys to exclude. Internal engine keys are always excluded. */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Asset Tags", meta = (
		DisplayName = "Asset Tag Block List"
	))
	TArray<FName> AssetTagBlockList;

	/** Maximum metadata entries emitted for one asset. */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Asset Tags", meta = (
		DisplayName = "Maximum Tags Per Asset",
		ClampMin = "0",
		ClampMax = "256"
	))
	int32 MaxAssetTagsPerAsset;

	/** Maximum characters retained from one metadata value. */
	UPROPERTY(config, EditAnywhere, Category = "Indexing|Asset Tags", meta = (
		DisplayName = "Maximum Tag Value Length",
		ClampMin = "32",
		ClampMax = "8192"
	))
	int32 MaxAssetTagValueLength;

	/** Warning message for performance settings */
	UPROPERTY(VisibleAnywhere, Category = "Indexing|Performance", meta = (
		DisplayName = "⚠️ Performance Tips",
		MultiLine = "true"
	))
	FString IndexingWarning = TEXT("For large projects (10K+ assets):\n• Async Loads Per Batch: 20-50\n• Batch Delay: 50-100ms\n• Assets Per Worker Tick: 100-200\n• Worker Tick Rate: 16-33ms\n\nDefaults are optimized for ~5K assets.");

	// ---- Search History (stored per-project) ----

	/** Recent search queries (most recent first) */
	UPROPERTY(config)
	TArray<FString> SearchHistory;

	/** Disabled result-type names. Storing the exclusions keeps new result types enabled after upgrades. */
	UPROPERTY(config)
	TArray<FString> DisabledSearchResultTypes;

	// UDeveloperSettings interface
	virtual FName GetCategoryName() const override { return FName("Plugins"); }
	virtual FName GetSectionName() const override { return FName("Global Search Pro"); }

#if WITH_EDITOR
	virtual FText GetSectionText() const override { return NSLOCTEXT("GlobalSearchPro", "SettingsSection", "Global Search Pro"); }
	virtual FText GetSectionDescription() const override { return NSLOCTEXT("GlobalSearchPro", "SettingsDescription", "Configure Global Search Pro plugin settings"); }
#endif
};
