// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

using UnrealBuildTool;

public class GlobalSearchPro : ModuleRules
{
	public GlobalSearchPro(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicIncludePaths.AddRange(
			new string[] {
			}
			);


		PrivateIncludePaths.AddRange(
			new string[] {
			}
			);


		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
			}
			);


		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"CoreUObject",
				"Engine",
				"Slate",
				"SlateCore",
				"InputCore",
				"UnrealEd",
				"LevelEditor",
				"EditorStyle",
				"AssetRegistry",
				"ContentBrowser",
				"Kismet",
				"KismetWidgets",
				"BlueprintGraph",
				"GraphEditor",
				"GameplayTags",
				"ToolMenus",
				"Projects",
				"KismetCompiler",
				"DeveloperSettings",
				"Settings",
				"Json",
				"JsonUtilities",
				"EditorSubsystem",
				"PropertyEditor",
				"DataTableEditor",
				"ApplicationCore",
			}
			);

		DynamicallyLoadedModuleNames.AddRange(
			new string[]
			{
			}
			);
	}
}
