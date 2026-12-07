// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "Framework/Application/IInputProcessor.h"
#include "Containers/Ticker.h"

DECLARE_LOG_CATEGORY_EXTERN(LogGlobalSearchPro, Log, All);

class FToolBarBuilder;
class FMenuBuilder;
class FBlueprintSearchIndexer;

/**
 * Global input processor to handle:
 * - The configured Global Search Pro command shortcut from anywhere (including viewport)
 * - Click outside dropdown to close it
 */
class FGlobalSearchInputProcessor : public IInputProcessor, public TSharedFromThis<FGlobalSearchInputProcessor>
{
public:
	FGlobalSearchInputProcessor(class FGlobalSearchProModule* InModule);
	virtual ~FGlobalSearchInputProcessor() override;

	// IInputProcessor interface
	virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override {}
	virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override;
	virtual bool HandleKeyUpEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override { return false; }
	virtual bool HandleAnalogInputEvent(FSlateApplication& SlateApp, const FAnalogInputEvent& InAnalogInputEvent) override { return false; }
	virtual bool HandleMouseMoveEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override { return false; }
	virtual bool HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override;
	virtual bool HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override { return false; }
	virtual bool HandleMouseButtonDoubleClickEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override { return false; }
	virtual bool HandleMouseWheelOrGestureEvent(FSlateApplication& SlateApp, const FPointerEvent& InWheelEvent, const FPointerEvent* InGestureEvent) override { return false; }
	virtual bool HandleMotionDetectedEvent(FSlateApplication& SlateApp, const FMotionEvent& MotionEvent) override { return false; }
	virtual const TCHAR* GetDebugName() const override { return TEXT("GlobalSearchInputProcessor"); }

private:
	class FGlobalSearchProModule* OwnerModule;
	FTSTicker::FDelegateHandle ReopenDropdownTickerHandle;
};

class FGlobalSearchProModule : public IModuleInterface
{
public:

	/** IModuleInterface implementation */
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	/** Get the shared indexer instance */
	static TSharedPtr<FBlueprintSearchIndexer> GetIndexer();

	/**
	 * Prepare GlobalSearchPro for a Blueprint restore operation.
	 * Call this BEFORE restoring a Blueprint to clean up stale index entries.
	 * Safe to call even if GlobalSearchPro is not loaded.
	 * @param BlueprintPath - The path of the Blueprint being restored
	 */
	static void PrepareForBlueprintRestore(const FString& BlueprintPath);

	/**
	 * Cleanup any entries with invalid references.
	 * Call this after Blueprint operations that may invalidate object pointers.
	 * Safe to call even if GlobalSearchPro is not loaded.
	 */
	static void CleanupInvalidEntries();

	/** Called by input processor when shortcut is triggered */
	void OnGlobalShortcutTriggered();

private:
	void RegisterMenus();
	void OpenSearchWindow();
	void OnAssetRegistryFilesLoaded();
	void StartInitialIndexing();

private:
	TSharedPtr<class FUICommandList> PluginCommands;

	/** Shared indexer instance - created once at startup, destroyed at shutdown */
	static TSharedPtr<FBlueprintSearchIndexer> SharedIndexer;

	/** Timer handle for delayed initial indexing */
	FTimerHandle InitialIndexingTimerHandle;

	/** Asset Registry startup delegate, removed explicitly during shutdown. */
	FDelegateHandle AssetRegistryFilesLoadedHandle;

	bool bShuttingDown = false;

	/** Global input processor for the configurable search command (Alt+O by default) */
	TSharedPtr<FGlobalSearchInputProcessor> InputProcessor;
};
