// Copyright Shared Orbit 2026. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "BuildMenuSettings.generated.h"

class UFactory;

USTRUCT(BlueprintType)
struct FBuildMenuEntry
{
	GENERATED_BODY()

	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Entries are always enabled."))
	bool bEnabled = true;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder")
	FString Label;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder")
	FString ToolTip;

	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Factories are resolved automatically from AssetClass."))
	FSoftClassPath FactoryClass;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder", meta = (MetaClass = "/Script/CoreUObject.Object"))
	FSoftClassPath AssetClass;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder", meta = (AllowedClasses = "/Script/Engine.Texture2D"))
	FSoftObjectPath Icon;

	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "The entry name is used as the default asset name."))
	FString DefaultAssetName = TEXT("NewAsset");

	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Order is now controlled by the array index."))
	int32 ImportanceIndex = 100;

	UPROPERTY()
	FString StableId;
};

USTRUCT(BlueprintType)
struct FBuildMenuCategory
{
	GENERATED_BODY()

	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Categories are always enabled."))
	bool bEnabled = true;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder")
	FName Id;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder")
	FString DisplayName;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder")
	FString ToolTip;

	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Order is now controlled by the array index."))
	int32 ImportanceIndex = 100;

	UPROPERTY(EditAnywhere, Category = "Add New Menu Builder")
	TArray<FBuildMenuEntry> Entries;

	UPROPERTY()
	FString StableId;
};

UCLASS(Config = Editor, DefaultConfig, DisplayName = "Add New Menu Builder")
class ADDNEWMENUBUILDEREDITOR_API UBuildMenuSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UBuildMenuSettings();

	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Add New Menu Builder is always enabled."))
	bool bEnableContentBrowserMenu = true;

	UPROPERTY(EditAnywhere, Config, Category = "Add New Menu Builder")
	TArray<FBuildMenuEntry> Shortcuts;

	UPROPERTY(EditAnywhere, Config, Category = "Add New Menu Builder")
	TArray<FBuildMenuCategory> Categories;

	virtual FName GetCategoryName() const override;

	UPROPERTY(Config)
	TArray<FString> ShortcutOrderOverride;

	UPROPERTY(Config)
	TArray<FString> CategoryOrderOverride;
	virtual FName GetSectionName() const override;

#if WITH_EDITOR
	virtual FText GetSectionText() const override;
	virtual FText GetSectionDescription() const override;
#endif
};
