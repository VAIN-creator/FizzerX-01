// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchPluginContentPathCustomization.h"

#include "ContentBrowserModule.h"
#include "DetailWidgetRow.h"
#include "IContentBrowserSingleton.h"
#include "Modules/ModuleManager.h"
#include "Misc/EngineVersionComparison.h"
#include "PropertyHandle.h"
#include "Styling/AppStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "GlobalSearchPluginContentPathCustomization"

TSharedRef<IPropertyTypeCustomization> FGlobalSearchPluginContentPathCustomization::MakeInstance()
{
	return MakeShared<FGlobalSearchPluginContentPathCustomization>();
}

void FGlobalSearchPluginContentPathCustomization::CustomizeHeader(
	TSharedRef<IPropertyHandle> StructPropertyHandle,
	FDetailWidgetRow& HeaderRow,
	IPropertyTypeCustomizationUtils& StructCustomizationUtils)
{
	TSharedPtr<IPropertyHandle> PathProperty = StructPropertyHandle->GetChildHandle(TEXT("Path"));
	if (!PathProperty.IsValid())
	{
		return;
	}

	FPathPickerConfig PathPickerConfig;
	PathProperty->GetValue(PathPickerConfig.DefaultPath);
	PathPickerConfig.bAllowContextMenu = false;
	PathPickerConfig.bAllowReadOnlyFolders = true;
#if !UE_VERSION_OLDER_THAN(5, 5, 0)
	PathPickerConfig.bForceShowPluginContent = true;
	PathPickerConfig.bShowViewOptions = true;
#endif
	PathPickerConfig.bOnPathSelectedPassesVirtualPaths = false;
	PathPickerConfig.OnPathSelected = FOnPathSelected::CreateSP(
		this,
		&FGlobalSearchPluginContentPathCustomization::OnPathPicked,
		PathProperty.ToSharedRef());

	FContentBrowserModule& ContentBrowserModule =
		FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));

	HeaderRow
	.NameContent()
	[
		StructPropertyHandle->CreatePropertyNameWidget()
	]
	.ValueContent()
	.MinDesiredWidth(125.0f)
	.MaxDesiredWidth(600.0f)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			PathProperty->CreatePropertyValueWidget()
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		.VAlign(VAlign_Center)
		[
			SAssignNew(PickerButton, SComboButton)
			.ButtonStyle(FAppStyle::Get(), TEXT("HoverHintOnly"))
			.HasDownArrow(false)
			.ContentPadding(2.0f)
			.ToolTipText(LOCTEXT("PluginFolderPickerTooltip", "Choose a plugin content directory"))
			.ButtonContent()
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush(TEXT("PropertyWindow.Button_Ellipsis")))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
			.MenuContent()
			[
				SNew(SBox)
				.WidthOverride(420.0f)
				.HeightOverride(420.0f)
				[
					ContentBrowserModule.Get().CreatePathPicker(PathPickerConfig)
				]
			]
		]
	];
}

void FGlobalSearchPluginContentPathCustomization::CustomizeChildren(
	TSharedRef<IPropertyHandle> StructPropertyHandle,
	IDetailChildrenBuilder& StructBuilder,
	IPropertyTypeCustomizationUtils& StructCustomizationUtils)
{
}

void FGlobalSearchPluginContentPathCustomization::OnPathPicked(
	const FString& Path,
	TSharedRef<IPropertyHandle> PathProperty)
{
	PathProperty->SetValue(Path);

	if (PickerButton.IsValid())
	{
		PickerButton->SetIsOpen(false);
	}
}

#undef LOCTEXT_NAMESPACE
