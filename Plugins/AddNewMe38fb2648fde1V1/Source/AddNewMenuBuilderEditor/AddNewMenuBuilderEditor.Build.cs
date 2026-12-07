// Copyright Shared Orbit 2026. All Rights Reserved.
using UnrealBuildTool;

public class AddNewMenuBuilderEditor : ModuleRules
{
	public AddNewMenuBuilderEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new[]
			{
				"Core",
				"CoreUObject",
				"Engine"
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new[]
			{
				"AssetTools",
				"ContentBrowser",
				"ContentBrowserData",
				"DeveloperSettings",
				"ClassViewer",
				"InputCore",
				"Projects",
				"PropertyEditor",
				"Slate",
				"SlateCore",
				"ToolMenus",
				"UnrealEd"
			}
		);

	}
}
