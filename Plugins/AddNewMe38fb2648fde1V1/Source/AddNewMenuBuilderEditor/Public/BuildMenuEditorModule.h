// Copyright Shared Orbit 2026. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "ContentBrowserDataMenuContexts.h"
#include "Modules/ModuleManager.h"

class UToolMenu;
class SDockTab;
class FSpawnTabArgs;
struct FBuildMenuCategory;
struct FBuildMenuEntry;

struct FBuildMenuNativeMenuItem
{
	FString OrderKey;
	FText Label;
};

class FBuildMenuEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	static void OpenEditor();

	static const TArray<FBuildMenuNativeMenuItem>& GetNativeShortcutMenuItems();
	static const TArray<FBuildMenuNativeMenuItem>& GetNativeCategoryMenuItems();

private:
	void RegisterMenus();
	TSharedRef<SDockTab> SpawnEditorTab(const FSpawnTabArgs& Args);
	static void PopulateContentBrowserMenu(UToolMenu* Menu);
	static void PopulateCategorySubMenu(UToolMenu* Menu, FBuildMenuCategory Category, FString PackagePath, UContentBrowserDataMenuContext_AddNewMenu::FOnBeginItemCreation OnBeginItemCreation);
	static void ExecuteCreateAsset(FBuildMenuEntry Entry, FString PackagePath, UContentBrowserDataMenuContext_AddNewMenu::FOnBeginItemCreation OnBeginItemCreation);
};
