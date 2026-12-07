// Copyright Shared Orbit 2026. All Rights Reserved.
#include "SBuildMenuEditorWidget.h"

#include "AssetRegistry/AssetData.h"
#include "AssetToolsModule.h"
#include "BuildMenuClassUtils.h"
#include "BuildMenuEngineCompatibility.h"
#include "BuildMenuEditorModule.h"
#include "BuildMenuOrderUtils.h"
#include "BuildMenuSettings.h"
#include "ClassViewerFilter.h"
#include "Engine/Texture2D.h"
#include "Factories/Factory.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Input/DragAndDrop.h"
#include "InputCoreTypes.h"
#include "Internationalization/Text.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Modules/ModuleManager.h"
#include "PropertyCustomizationHelpers.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateIconFinder.h"
#include "ToolMenus.h"
#include "UObject/SoftObjectPath.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "BuildMenuEditorWidget"

namespace
{
	const FName ContentBrowserAddNewMenuName(TEXT("ContentBrowser.AddNewContextMenu"));

	using FBuildMenuIndexItem = TSharedPtr<int32>;
	DECLARE_DELEGATE_OneParam(FBuildMenuIndexHoverDelegate, FBuildMenuIndexItem);

	enum class EBuildMenuDragList : uint8
	{
		Entry,
		ShortcutOrder,
		CategoryOrder
	};

	class SBuildMenuIndexRow final : public STableRow<FBuildMenuIndexItem>
	{
	public:
		SLATE_BEGIN_ARGS(SBuildMenuIndexRow)
			: _Padding(FMargin(0.0f))
		{
		}

			SLATE_ATTRIBUTE(FMargin, Padding)
			SLATE_EVENT(FOnDragDetected, OnDragDetected)
			SLATE_EVENT(STableRow<FBuildMenuIndexItem>::FOnCanAcceptDrop, OnCanAcceptDrop)
			SLATE_EVENT(STableRow<FBuildMenuIndexItem>::FOnAcceptDrop, OnAcceptDrop)
			SLATE_EVENT(FBuildMenuIndexHoverDelegate, OnHovered)
			SLATE_EVENT(FBuildMenuIndexHoverDelegate, OnUnhovered)
			SLATE_EVENT(FBuildMenuIndexHoverDelegate, OnRightClicked)
			SLATE_DEFAULT_SLOT(FArguments, Content)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& OwnerTableView, FBuildMenuIndexItem InItem)
		{
			Item = InItem;
			OnHovered = InArgs._OnHovered;
			OnUnhovered = InArgs._OnUnhovered;
			OnRightClicked = InArgs._OnRightClicked;

			STableRow<FBuildMenuIndexItem>::Construct(
				typename STableRow<FBuildMenuIndexItem>::FArguments()
				.Padding(InArgs._Padding)
				.ShowSelection(false)
				.OnDragDetected(InArgs._OnDragDetected)
				.OnCanAcceptDrop(InArgs._OnCanAcceptDrop)
				.OnAcceptDrop(InArgs._OnAcceptDrop)
				[
					InArgs._Content.Widget
				],
				OwnerTableView
			);
		}

		virtual void OnMouseEnter(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			STableRow<FBuildMenuIndexItem>::OnMouseEnter(MyGeometry, MouseEvent);
			OnHovered.ExecuteIfBound(Item);
		}

		virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
			{
				OnRightClicked.ExecuteIfBound(Item);
			}

			return STableRow<FBuildMenuIndexItem>::OnMouseButtonUp(MyGeometry, MouseEvent);
		}

		virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override
		{
			STableRow<FBuildMenuIndexItem>::OnMouseLeave(MouseEvent);
			OnUnhovered.ExecuteIfBound(Item);
		}

	private:
		FBuildMenuIndexItem Item;
		FBuildMenuIndexHoverDelegate OnHovered;
		FBuildMenuIndexHoverDelegate OnUnhovered;
		FBuildMenuIndexHoverDelegate OnRightClicked;
	};

	class FBuildMenuDragDropOp final : public FDragDropOperation
	{
	public:
		DRAG_DROP_OPERATOR_TYPE(FBuildMenuDragDropOp, FDragDropOperation)

		static TSharedRef<FBuildMenuDragDropOp> New(EBuildMenuDragList InListType, int32 InCategoryIndex, int32 InEntryIndex, const FText& InLabel)
		{
			const TSharedRef<FBuildMenuDragDropOp> Operation = MakeShared<FBuildMenuDragDropOp>();
			Operation->ListType = InListType;
			Operation->CategoryIndex = InCategoryIndex;
			Operation->EntryIndex = InEntryIndex;
			Operation->Label = InLabel;
			Operation->Construct();
			return Operation;
		}

		virtual TSharedPtr<SWidget> GetDefaultDecorator() const override
		{
			return SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
				.Padding(FMargin(8.0f, 4.0f))
				[
					SNew(STextBlock)
					.Text(Label)
				];
		}

		EBuildMenuDragList ListType = EBuildMenuDragList::Entry;
		int32 CategoryIndex = INDEX_NONE;
		int32 EntryIndex = INDEX_NONE;
		FText Label;
	};

	int32 CalculateDropInsertIndex(int32 SourceIndex, int32 TargetIndex, EItemDropZone DropZone, int32 ItemCount)
	{
		if (ItemCount <= 0
			|| !FMath::IsWithinInclusive(SourceIndex, 0, ItemCount - 1)
			|| !FMath::IsWithinInclusive(TargetIndex, 0, ItemCount - 1)
			|| SourceIndex == TargetIndex)
		{
			return INDEX_NONE;
		}

		int32 InsertIndex = TargetIndex;
		if (DropZone != EItemDropZone::AboveItem)
		{
			++InsertIndex;
		}

		if (SourceIndex < InsertIndex)
		{
			--InsertIndex;
		}

		InsertIndex = FMath::Clamp(InsertIndex, 0, ItemCount - 1);
		return InsertIndex == SourceIndex ? INDEX_NONE : InsertIndex;
	}

	void SyncIndexItems(TArray<FBuildMenuIndexItem>& Items, int32 ItemCount)
	{
		Items.SetNum(FMath::Max(0, ItemCount));
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			if (!Items[Index].IsValid())
			{
				Items[Index] = MakeShared<int32>(Index);
			}
			else
			{
				*Items[Index] = Index;
			}
		}
	}

	UClass* LoadEditorWidgetClassFromPath(const FSoftClassPath& ClassPath)
	{
		return ClassPath.IsValid() ? ClassPath.TryLoadClass<UObject>() : nullptr;
	}

	UClass* ResolveEditorWidgetLegacyFactoryAssetClass(const FBuildMenuEntry& Entry)
	{
		UClass* FactoryClass = LoadEditorWidgetClassFromPath(Entry.FactoryClass);
		UFactory* FactoryDefaultObject = FactoryClass ? Cast<UFactory>(FactoryClass->GetDefaultObject()) : nullptr;
		if (!FactoryDefaultObject)
		{
			return nullptr;
		}

		if (UClass* SupportedClass = FactoryDefaultObject->GetSupportedClass())
		{
			return SupportedClass;
		}

		return FactoryDefaultObject->ResolveSupportedClass();
	}

	bool EditorWidgetFactorySupportsAssetClass(UFactory* Factory, UClass* AssetClass)
	{
		if (!Factory
			|| !BuildMenuClassUtils::IsPersistentlyReferenceableClass(AssetClass)
			|| AssetClass->HasAnyClassFlags(CLASS_Abstract)
			|| !Factory->CanCreateNew()
			|| !Factory->ShouldShowInNewMenu())
		{
			return false;
		}

		if (UClass* SupportedClass = Factory->GetSupportedClass())
		{
			return AssetClass->IsChildOf(SupportedClass);
		}

		return Factory->DoesSupportClass(AssetClass);
	}

	bool CanCreateAssetFromClass(UClass* AssetClass)
	{
		if (!BuildMenuClassUtils::IsPersistentlyReferenceableClass(AssetClass))
		{
			return false;
		}

		static TMap<UClass*, bool> FactorySupportCache;
		if (const bool* CachedResult = FactorySupportCache.Find(AssetClass))
		{
			return *CachedResult;
		}

		bool bCanCreateAsset = false;
		const IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
		for (UFactory* Factory : AssetTools.GetNewAssetFactories())
		{
			if (EditorWidgetFactorySupportsAssetClass(Factory, AssetClass))
			{
				bCanCreateAsset = true;
				break;
			}
		}

		if (!bCanCreateAsset)
		{
			bCanCreateAsset = BuildMenuClassUtils::CanCreateBlueprintAssetFromClass(AssetClass);
		}

		FactorySupportCache.Add(AssetClass, bCanCreateAsset);
		return bCanCreateAsset;
	}

	class FBuildMenuCreatableClassFilter final : public IClassViewerFilter
	{
	public:
		FBuildMenuCreatableClassFilter()
		{
			const IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
			for (UFactory* Factory : AssetTools.GetNewAssetFactories())
			{
				if (!Factory || !Factory->CanCreateNew() || !Factory->ShouldShowInNewMenu())
				{
					continue;
				}

				if (UClass* SupportedClass = Factory->GetSupportedClass())
				{
					SupportedAssetClasses.Add(SupportedClass);
				}
				else
				{
					FactoriesWithoutSupportedClass.Add(Factory);
				}
			}
		}

		virtual bool IsClassAllowed(
			const FClassViewerInitializationOptions& InInitOptions,
			const UClass* InClass,
			TSharedRef<FClassViewerFilterFuncs> InFilterFuncs) override
		{
			if (!BuildMenuClassUtils::IsPersistentlyReferenceableClass(InClass))
			{
				return false;
			}

			const bool bHasDirectFactory = !InClass->HasAnyClassFlags(CLASS_Abstract)
				&& InFilterFuncs->IfInChildOfClassesSet(SupportedAssetClasses, InClass) == EFilterReturn::Passed;
			if (bHasDirectFactory || BuildMenuClassUtils::CanCreateBlueprintAssetFromClass(InClass))
			{
				return true;
			}

			for (const TWeakObjectPtr<UFactory>& Factory : FactoriesWithoutSupportedClass)
			{
				if (EditorWidgetFactorySupportsAssetClass(Factory.Get(), const_cast<UClass*>(InClass)))
				{
					return true;
				}
			}

			return false;
		}

		virtual bool IsUnloadedClassAllowed(
			const FClassViewerInitializationOptions& InInitOptions,
			const TSharedRef<const IUnloadedBlueprintData> InClass,
			TSharedRef<FClassViewerFilterFuncs> InFilterFuncs) override
		{
			if (InClass->HasAnyClassFlags(CLASS_Transient | CLASS_Deprecated | CLASS_NewerVersionExists))
			{
				return false;
			}

			if (!InClass->HasAnyClassFlags(CLASS_Abstract)
				&& InFilterFuncs->IfInChildOfClassesSet(SupportedAssetClasses, InClass) == EFilterReturn::Passed)
			{
				return true;
			}

			bool bAllowDerivedBlueprints = false;
			GConfig->GetBool(TEXT("Kismet"), TEXT("AllowDerivedBlueprints"), bAllowDerivedBlueprints, GEngineIni);
			return bAllowDerivedBlueprints
				&& InClass->IsNormalBlueprintType();
		}

	private:
		TSet<const UClass*> SupportedAssetClasses;
		TArray<TWeakObjectPtr<UFactory>> FactoriesWithoutSupportedClass;
	};

	TArray<TSharedRef<IClassViewerFilter>> MakeCreatableAssetClassFilters()
	{
		TArray<TSharedRef<IClassViewerFilter>> Filters;
		Filters.Add(MakeShared<FBuildMenuCreatableClassFilter>());
		return Filters;
	}

	FText EditorWidgetTextOrDefault(const FString& Value, const FText& DefaultText)
	{
		return Value.IsEmpty() ? DefaultText : FText::FromString(Value);
	}

	FText GetCategoryLabel(const FBuildMenuCategory& Category)
	{
		return EditorWidgetTextOrDefault(Category.DisplayName, Category.Id.IsNone() ? LOCTEXT("UnnamedCategory", "Unnamed Category") : FText::FromName(Category.Id));
	}

	FText GetEntryLabel(const FBuildMenuEntry& Entry)
	{
		if (!Entry.Label.IsEmpty())
		{
			return FText::FromString(Entry.Label);
		}

		if (UClass* AssetClass = LoadEditorWidgetClassFromPath(Entry.AssetClass))
		{
			return AssetClass->GetDisplayNameText();
		}

		return LOCTEXT("UnnamedEntry", "New Asset");
	}

	void SaveBuildMenuSettings(UBuildMenuSettings* Settings)
	{
		if (!Settings)
		{
			return;
		}

		Settings->SaveConfig();
		Settings->TryUpdateDefaultConfigFile();
		Settings->PostEditChange();

		if (UToolMenus* ToolMenus = UToolMenus::TryGet())
		{
			ToolMenus->RefreshMenuWidget(ContentBrowserAddNewMenuName);
		}
	}
}

void SBuildMenuEditorWidget::Construct(const FArguments& InArgs)
{
	MigrateLegacyFactoryClasses();
	EnsureStableIds();
	RefreshShortcutItems();
	RefreshCategoryItems();
	RefreshEntryItems();

	const UBuildMenuSettings* Settings = GetSettings();
	ActivePage = Settings && Settings->Shortcuts.IsEmpty() && !Settings->Categories.IsEmpty()
		? EEditorPage::Categories
		: EEditorPage::Shortcuts;

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
		.Padding(8.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				MakeToolbar()
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			.Padding(0.0f, 8.0f, 0.0f, 0.0f)
			[
				SNew(SWidgetSwitcher)
				.WidgetIndex_Lambda([this]()
				{
					return static_cast<int32>(ActivePage);
				})
				+ SWidgetSwitcher::Slot()
				[
					MakeShortcutPage()
				]
				+ SWidgetSwitcher::Slot()
				[
					MakeCategoriesPage()
				]
			]
		]
	];

	RestoreShortcutListSelection();
	RestoreCategoryListSelection();
	RestoreEntryListSelection();
}

UBuildMenuSettings* SBuildMenuEditorWidget::GetSettings() const
{
	return GetMutableDefault<UBuildMenuSettings>();
}

FBuildMenuEntry* SBuildMenuEditorWidget::GetSelectedShortcut() const
{
	UBuildMenuSettings* Settings = GetSettings();
	if (!Settings || !Settings->Shortcuts.IsValidIndex(SelectedShortcutIndex))
	{
		return nullptr;
	}

	return &Settings->Shortcuts[SelectedShortcutIndex];
}

FBuildMenuCategory* SBuildMenuEditorWidget::GetSelectedCategory() const
{
	UBuildMenuSettings* Settings = GetSettings();
	if (!Settings || !Settings->Categories.IsValidIndex(SelectedCategoryIndex))
	{
		return nullptr;
	}

	return &Settings->Categories[SelectedCategoryIndex];
}

SBuildMenuEditorWidget::FOrderItemPtr SBuildMenuEditorWidget::GetShortcutOrderItem(FIndexItem Item) const
{
	return Item.IsValid() && ShortcutOrderItems.IsValidIndex(*Item)
		? ShortcutOrderItems[*Item]
		: nullptr;
}

int32 SBuildMenuEditorWidget::FindCustomShortcutIndex(const FOrderItemPtr& Item) const
{
	const UBuildMenuSettings* Settings = GetSettings();
	if (!Settings || !Item.IsValid() || Item->bNative)
	{
		return INDEX_NONE;
	}

	for (int32 ShortcutIndex = 0; ShortcutIndex < Settings->Shortcuts.Num(); ++ShortcutIndex)
	{
		if (BuildMenuOrderUtils::MakeShortcutKey(Settings->Shortcuts[ShortcutIndex], ShortcutIndex) == Item->OrderKey)
		{
			return ShortcutIndex;
		}
	}

	return INDEX_NONE;
}

SBuildMenuEditorWidget::FOrderItemPtr SBuildMenuEditorWidget::GetCategoryOrderItem(FIndexItem Item) const
{
	return Item.IsValid() && CategoryOrderItems.IsValidIndex(*Item)
		? CategoryOrderItems[*Item]
		: nullptr;
}

int32 SBuildMenuEditorWidget::FindCustomCategoryIndex(const FOrderItemPtr& Item) const
{
	const UBuildMenuSettings* Settings = GetSettings();
	if (!Settings || !Item.IsValid() || Item->bNative)
	{
		return INDEX_NONE;
	}

	for (int32 CategoryIndex = 0; CategoryIndex < Settings->Categories.Num(); ++CategoryIndex)
	{
		if (BuildMenuOrderUtils::MakeCategoryKey(Settings->Categories[CategoryIndex], CategoryIndex) == Item->OrderKey)
		{
			return CategoryIndex;
		}
	}

	return INDEX_NONE;
}

FBuildMenuEntry* SBuildMenuEditorWidget::GetSelectedEntry() const
{
	if (ActivePage == EEditorPage::Shortcuts)
	{
		return GetSelectedShortcut();
	}

	FBuildMenuCategory* Category = GetSelectedCategory();
	if (!Category || !Category->Entries.IsValidIndex(SelectedEntryIndex))
	{
		return nullptr;
	}

	return &Category->Entries[SelectedEntryIndex];
}

void SBuildMenuEditorWidget::SaveSettings() const
{
	SaveBuildMenuSettings(GetSettings());
}

void SBuildMenuEditorWidget::MigrateLegacyFactoryClasses()
{
	UBuildMenuSettings* Settings = GetSettings();
	if (!Settings)
	{
		return;
	}

	bool bChanged = false;
	const auto MigrateEntries = [&bChanged](TArray<FBuildMenuEntry>& Entries)
	{
		for (FBuildMenuEntry& Entry : Entries)
		{
			if (!Entry.FactoryClass.IsValid())
			{
				continue;
			}

			if (!Entry.AssetClass.IsValid())
			{
				if (UClass* AssetClass = ResolveEditorWidgetLegacyFactoryAssetClass(Entry))
				{
					Entry.AssetClass = FSoftClassPath(AssetClass);
				}
			}

			Entry.FactoryClass.Reset();
			bChanged = true;
		}
	};

	MigrateEntries(Settings->Shortcuts);
	for (FBuildMenuCategory& Category : Settings->Categories)
	{
		MigrateEntries(Category.Entries);
	}

	if (bChanged)
	{
		SaveBuildMenuSettings(Settings);
	}
}

void SBuildMenuEditorWidget::EnsureStableIds()
{
	UBuildMenuSettings* Settings = GetSettings();
	if (!Settings)
	{
		return;
	}

	bool bChanged = false;
	TSet<FString> ShortcutIds;
	for (FBuildMenuEntry& Shortcut : Settings->Shortcuts)
	{
		while (Shortcut.StableId.IsEmpty() || ShortcutIds.Contains(Shortcut.StableId))
		{
			Shortcut.StableId = BuildMenuOrderUtils::NewStableId();
			bChanged = true;
		}
		ShortcutIds.Add(Shortcut.StableId);
	}

	TSet<FString> CategoryIds;
	for (FBuildMenuCategory& Category : Settings->Categories)
	{
		while (Category.StableId.IsEmpty() || CategoryIds.Contains(Category.StableId))
		{
			Category.StableId = BuildMenuOrderUtils::NewStableId();
			bChanged = true;
		}
		CategoryIds.Add(Category.StableId);
	}

	if (bChanged)
	{
		SaveBuildMenuSettings(Settings);
	}
}

void SBuildMenuEditorWidget::RefreshOrderItems()
{
	RefreshOrderItems(EOrderList::Shortcuts);
	RefreshOrderItems(EOrderList::Categories);
}

void SBuildMenuEditorWidget::RefreshOrderItems(const EOrderList OrderList)
{
	const UBuildMenuSettings* Settings = GetSettings();
	if (!Settings)
	{
		return;
	}

	TArray<FOrderItemPtr>& TargetItems = OrderList == EOrderList::Shortcuts
		? ShortcutOrderItems
		: CategoryOrderItems;
	const TArray<FBuildMenuNativeMenuItem>& NativeMenuItems = OrderList == EOrderList::Shortcuts
		? FBuildMenuEditorModule::GetNativeShortcutMenuItems()
		: FBuildMenuEditorModule::GetNativeCategoryMenuItems();

	TArray<FOrderItemPtr> NativeItems;
	TArray<FOrderItemPtr> CustomItems;
	TMap<FString, FOrderItemPtr> AvailableItems;

	for (const FBuildMenuNativeMenuItem& NativeItem : NativeMenuItems)
	{
		FOrderItemPtr Item = MakeShared<FOrderItem>();
		Item->OrderKey = NativeItem.OrderKey;
		Item->Label = NativeItem.Label;
		Item->bNative = true;
		NativeItems.Add(Item);
		AvailableItems.Add(Item->OrderKey, Item);
	}

	if (OrderList == EOrderList::Shortcuts)
	{
		for (int32 ShortcutIndex = 0; ShortcutIndex < Settings->Shortcuts.Num(); ++ShortcutIndex)
		{
			const FBuildMenuEntry& Shortcut = Settings->Shortcuts[ShortcutIndex];
			FOrderItemPtr Item = MakeShared<FOrderItem>();
			Item->OrderKey = BuildMenuOrderUtils::MakeShortcutKey(Shortcut, ShortcutIndex);
			Item->Label = GetEntryLabel(Shortcut);
			CustomItems.Add(Item);
			AvailableItems.Add(Item->OrderKey, Item);
		}
	}
	else
	{
		for (int32 CategoryIndex = 0; CategoryIndex < Settings->Categories.Num(); ++CategoryIndex)
		{
			const FBuildMenuCategory& Category = Settings->Categories[CategoryIndex];
			FOrderItemPtr Item = MakeShared<FOrderItem>();
			Item->OrderKey = BuildMenuOrderUtils::MakeCategoryKey(Category, CategoryIndex);
			Item->Label = GetCategoryLabel(Category);
			CustomItems.Add(Item);
			AvailableItems.Add(Item->OrderKey, Item);
		}
	}

	TargetItems.Reset();
	TSet<FString> AddedKeys;
	const auto AppendItem = [&TargetItems, &AddedKeys](const FOrderItemPtr& Item)
	{
		if (Item.IsValid() && !AddedKeys.Contains(Item->OrderKey))
		{
			TargetItems.Add(Item);
			AddedKeys.Add(Item->OrderKey);
		}
	};

	const TArray<FString>& OrderOverride = OrderList == EOrderList::Shortcuts
		? Settings->ShortcutOrderOverride
		: Settings->CategoryOrderOverride;
	const bool bHasOrderOverride = !OrderOverride.IsEmpty();

	if (bHasOrderOverride)
	{
		for (const FString& OrderKey : OrderOverride)
		{
			if (const FOrderItemPtr* Item = AvailableItems.Find(OrderKey))
			{
				AppendItem(*Item);
			}
		}
		for (const FOrderItemPtr& Item : NativeItems)
		{
			AppendItem(Item);
		}
		for (const FOrderItemPtr& Item : CustomItems)
		{
			AppendItem(Item);
		}
	}
	else
	{
		for (const FOrderItemPtr& Item : CustomItems)
		{
			AppendItem(Item);
		}
		for (const FOrderItemPtr& Item : NativeItems)
		{
			AppendItem(Item);
		}
	}

	if (OrderList == EOrderList::Shortcuts)
	{
		SyncIndexItems(ShortcutItems, TargetItems.Num());
		if (ShortcutListView.IsValid())
		{
			ShortcutListView->RequestListRefresh();
		}
	}
	else
	{
		SyncIndexItems(CategoryItems, TargetItems.Num());
		if (CategoryListView.IsValid())
		{
			CategoryListView->RequestListRefresh();
		}
	}
}
void SBuildMenuEditorWidget::RefreshShortcutItems()
{
	RefreshOrderItems(EOrderList::Shortcuts);
	NormalizeShortcutSelection();

	if (ShortcutListView.IsValid())
	{
		ShortcutListView->RequestListRefresh();
		RestoreShortcutListSelection();
	}

}

void SBuildMenuEditorWidget::RefreshCategoryItems()
{
	RefreshOrderItems(EOrderList::Categories);
	NormalizeCategorySelection();

	if (CategoryListView.IsValid())
	{
		CategoryListView->RequestListRefresh();
		RestoreCategoryListSelection();
	}
}

void SBuildMenuEditorWidget::RefreshEntryItems()
{
	const FBuildMenuCategory* Category = GetSelectedCategory();
	SyncIndexItems(EntryItems, Category ? Category->Entries.Num() : 0);
	NormalizeEntrySelection();

	if (EntryListView.IsValid())
	{
		EntryListView->RequestListRefresh();
		RestoreEntryListSelection();
	}
}

void SBuildMenuEditorWidget::RefreshActiveEntryItems()
{
	if (ActivePage == EEditorPage::Shortcuts)
	{
		RefreshShortcutItems();
	}
	else
	{
		RefreshEntryItems();
	}
}

void SBuildMenuEditorWidget::NormalizeShortcutSelection()
{
	const UBuildMenuSettings* Settings = GetSettings();
	if (!Settings || ShortcutOrderItems.IsEmpty())
	{
		SelectedShortcutIndex = INDEX_NONE;
		SelectedShortcutOrderIndex = INDEX_NONE;
		SelectedShortcutOrderKey.Reset();
		return;
	}

	int32 NewShortcutOrderIndex = INDEX_NONE;
	if (!SelectedShortcutOrderKey.IsEmpty())
	{
		for (int32 ShortcutOrderIndex = 0; ShortcutOrderIndex < ShortcutOrderItems.Num(); ++ShortcutOrderIndex)
		{
			if (ShortcutOrderItems[ShortcutOrderIndex].IsValid()
				&& ShortcutOrderItems[ShortcutOrderIndex]->OrderKey == SelectedShortcutOrderKey)
			{
				NewShortcutOrderIndex = ShortcutOrderIndex;
				break;
			}
		}
	}

	if (NewShortcutOrderIndex == INDEX_NONE && Settings->Shortcuts.IsValidIndex(SelectedShortcutIndex))
	{
		const FString SelectedCustomShortcutKey = BuildMenuOrderUtils::MakeShortcutKey(
			Settings->Shortcuts[SelectedShortcutIndex],
			SelectedShortcutIndex);
		for (int32 ShortcutOrderIndex = 0; ShortcutOrderIndex < ShortcutOrderItems.Num(); ++ShortcutOrderIndex)
		{
			if (ShortcutOrderItems[ShortcutOrderIndex].IsValid()
				&& ShortcutOrderItems[ShortcutOrderIndex]->OrderKey == SelectedCustomShortcutKey)
			{
				NewShortcutOrderIndex = ShortcutOrderIndex;
				break;
			}
		}
	}

	if (NewShortcutOrderIndex == INDEX_NONE && ShortcutOrderItems.IsValidIndex(SelectedShortcutOrderIndex))
	{
		NewShortcutOrderIndex = SelectedShortcutOrderIndex;
	}

	SelectedShortcutOrderIndex = NewShortcutOrderIndex == INDEX_NONE ? 0 : NewShortcutOrderIndex;
	SelectedShortcutOrderKey = ShortcutOrderItems[SelectedShortcutOrderIndex].IsValid()
		? ShortcutOrderItems[SelectedShortcutOrderIndex]->OrderKey
		: FString();
	SelectedShortcutIndex = FindCustomShortcutIndex(ShortcutOrderItems[SelectedShortcutOrderIndex]);
}

void SBuildMenuEditorWidget::NormalizeCategorySelection()
{
	const UBuildMenuSettings* Settings = GetSettings();
	if (!Settings || CategoryOrderItems.IsEmpty())
	{
		SelectedCategoryIndex = INDEX_NONE;
		SelectedCategoryOrderIndex = INDEX_NONE;
		SelectedCategoryOrderKey.Reset();
		return;
	}

	int32 NewCategoryOrderIndex = INDEX_NONE;
	if (!SelectedCategoryOrderKey.IsEmpty())
	{
		for (int32 CategoryOrderIndex = 0; CategoryOrderIndex < CategoryOrderItems.Num(); ++CategoryOrderIndex)
		{
			if (CategoryOrderItems[CategoryOrderIndex].IsValid()
				&& CategoryOrderItems[CategoryOrderIndex]->OrderKey == SelectedCategoryOrderKey)
			{
				NewCategoryOrderIndex = CategoryOrderIndex;
				break;
			}
		}
	}

	if (NewCategoryOrderIndex == INDEX_NONE && Settings->Categories.IsValidIndex(SelectedCategoryIndex))
	{
		const FString SelectedCustomCategoryKey = BuildMenuOrderUtils::MakeCategoryKey(
			Settings->Categories[SelectedCategoryIndex],
			SelectedCategoryIndex);
		for (int32 CategoryOrderIndex = 0; CategoryOrderIndex < CategoryOrderItems.Num(); ++CategoryOrderIndex)
		{
			if (CategoryOrderItems[CategoryOrderIndex].IsValid()
				&& CategoryOrderItems[CategoryOrderIndex]->OrderKey == SelectedCustomCategoryKey)
			{
				NewCategoryOrderIndex = CategoryOrderIndex;
				break;
			}
		}
	}

	if (NewCategoryOrderIndex == INDEX_NONE && CategoryOrderItems.IsValidIndex(SelectedCategoryOrderIndex))
	{
		NewCategoryOrderIndex = SelectedCategoryOrderIndex;
	}

	SelectedCategoryOrderIndex = NewCategoryOrderIndex == INDEX_NONE ? 0 : NewCategoryOrderIndex;
	SelectedCategoryOrderKey = CategoryOrderItems[SelectedCategoryOrderIndex].IsValid()
		? CategoryOrderItems[SelectedCategoryOrderIndex]->OrderKey
		: FString();
	SelectedCategoryIndex = FindCustomCategoryIndex(CategoryOrderItems[SelectedCategoryOrderIndex]);
}

void SBuildMenuEditorWidget::NormalizeEntrySelection()
{
	const FBuildMenuCategory* Category = GetSelectedCategory();
	if (!Category || Category->Entries.IsEmpty())
	{
		SelectedEntryIndex = INDEX_NONE;
		return;
	}

	SelectedEntryIndex = SelectedEntryIndex == INDEX_NONE
		? 0
		: FMath::Clamp(SelectedEntryIndex, 0, Category->Entries.Num() - 1);
}

void SBuildMenuEditorWidget::SelectCategoryOrderIndex(const int32 CategoryOrderIndex)
{
	if (!CategoryListView.IsValid())
	{
		return;
	}

	for (const FIndexItem& Item : CategoryItems)
	{
		if (Item.IsValid() && *Item == CategoryOrderIndex)
		{
			CategoryListView->SetSelection(Item);
			return;
		}
	}
}

void SBuildMenuEditorWidget::SelectShortcutOrderIndex(const int32 ShortcutOrderIndex)
{
	if (!ShortcutListView.IsValid())
	{
		return;
	}

	for (const FIndexItem& Item : ShortcutItems)
	{
		if (Item.IsValid() && *Item == ShortcutOrderIndex)
		{
			ShortcutListView->SetSelection(Item);
			return;
		}
	}
}

void SBuildMenuEditorWidget::SelectEntryIndex(int32 EntryIndex)
{
	if (!EntryListView.IsValid())
	{
		return;
	}

	for (const FIndexItem& Item : EntryItems)
	{
		if (Item.IsValid() && *Item == EntryIndex)
		{
			EntryListView->SetSelection(Item);
			return;
		}
	}
}

void SBuildMenuEditorWidget::RestoreCategoryListSelection()
{
	bRestoringListSelection = true;
	SelectCategoryOrderIndex(SelectedCategoryOrderIndex);
	bRestoringListSelection = false;
}

void SBuildMenuEditorWidget::RestoreShortcutListSelection()
{
	bRestoringListSelection = true;
	SelectShortcutOrderIndex(SelectedShortcutOrderIndex);
	bRestoringListSelection = false;
}

void SBuildMenuEditorWidget::RestoreEntryListSelection()
{
	bRestoringListSelection = true;
	SelectEntryIndex(SelectedEntryIndex);
	bRestoringListSelection = false;
}

void SBuildMenuEditorWidget::SetEditorPage(EEditorPage NewPage)
{
	if (ActivePage == NewPage)
	{
		return;
	}

	ActivePage = NewPage;
	if (ActivePage == EEditorPage::Shortcuts)
	{
		NormalizeShortcutSelection();
		RestoreShortcutListSelection();
	}
	else
	{
		NormalizeCategorySelection();
		NormalizeEntrySelection();
		RestoreCategoryListSelection();
		RestoreEntryListSelection();
	}
}

TSharedRef<ITableRow> SBuildMenuEditorWidget::GenerateShortcutRow(FIndexItem Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(SBuildMenuIndexRow, OwnerTable, Item)
		.Padding(FMargin(0.0f))
		.OnHovered(this, &SBuildMenuEditorWidget::OnShortcutRowHovered)
		.OnUnhovered(this, &SBuildMenuEditorWidget::OnShortcutRowUnhovered)
		.OnRightClicked(this, &SBuildMenuEditorWidget::OnShortcutRowRightClicked)
		.OnDragDetected_Lambda([this, Item](const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
		{
			return OnShortcutDragDetected(Item, MyGeometry, MouseEvent);
		})
		.OnCanAcceptDrop(this, &SBuildMenuEditorWidget::OnShortcutCanAcceptDrop)
		.OnAcceptDrop(this, &SBuildMenuEditorWidget::OnShortcutAcceptDrop)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush(TEXT("WhiteBrush")))
			.BorderBackgroundColor_Lambda([this, Item]()
			{
				return Item.IsValid() && *Item == SelectedShortcutOrderIndex
					? FSlateColor(FLinearColor(0.0f, 0.22f, 0.52f, 1.0f))
					: FSlateColor(FLinearColor::Transparent);
			})
			.Padding(FMargin(6.0f, 4.0f))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([this, Item]()
					{
						const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(Item);
						return ShortcutItem.IsValid() ? ShortcutItem->Label : LOCTEXT("MissingShortcut", "Missing");
					})
					.ColorAndOpacity_Lambda([this, Item]()
					{
						return Item.IsValid() && *Item == SelectedShortcutOrderIndex
							? FSlateColor(FLinearColor::White)
							: FSlateColor::UseForeground();
					})
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([this, Item]()
					{
						const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(Item);
						return ShortcutItem.IsValid() && ShortcutItem->bNative
							? LOCTEXT("NativeShortcut", "Unreal")
							: LOCTEXT("CustomShortcut", "Custom");
					})
					.ColorAndOpacity_Lambda([this, Item]()
					{
						const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(Item);
						return ShortcutItem.IsValid() && ShortcutItem->bNative
							? FSlateColor::UseSubduedForeground()
							: FSlateColor(FLinearColor(0.45f, 0.7f, 1.0f));
					})
				]
			]
		];
}

TSharedRef<ITableRow> SBuildMenuEditorWidget::GenerateCategoryRow(FIndexItem Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(SBuildMenuIndexRow, OwnerTable, Item)
		.Padding(FMargin(0.0f))
		.OnHovered(this, &SBuildMenuEditorWidget::OnCategoryRowHovered)
		.OnUnhovered(this, &SBuildMenuEditorWidget::OnCategoryRowUnhovered)
		.OnRightClicked(this, &SBuildMenuEditorWidget::OnCategoryRowRightClicked)
		.OnDragDetected_Lambda([this, Item](const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
		{
			return OnCategoryDragDetected(Item, MyGeometry, MouseEvent);
		})
		.OnCanAcceptDrop(this, &SBuildMenuEditorWidget::OnCategoryCanAcceptDrop)
		.OnAcceptDrop(this, &SBuildMenuEditorWidget::OnCategoryAcceptDrop)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush(TEXT("WhiteBrush")))
			.BorderBackgroundColor_Lambda([this, Item]()
			{
				return Item.IsValid() && *Item == SelectedCategoryOrderIndex
					? FSlateColor(FLinearColor(0.0f, 0.22f, 0.52f, 1.0f))
					: FSlateColor(FLinearColor::Transparent);
			})
			.Padding(FMargin(6.0f, 4.0f))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([this, Item]()
					{
						const FOrderItemPtr CategoryItem = GetCategoryOrderItem(Item);
						return CategoryItem.IsValid() ? CategoryItem->Label : LOCTEXT("MissingCategory", "Missing");
					})
					.ColorAndOpacity_Lambda([this, Item]()
					{
						return Item.IsValid() && *Item == SelectedCategoryOrderIndex
							? FSlateColor(FLinearColor::White)
							: FSlateColor::UseForeground();
					})
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([this, Item]()
					{
						const FOrderItemPtr CategoryItem = GetCategoryOrderItem(Item);
						return CategoryItem.IsValid() && CategoryItem->bNative
							? LOCTEXT("NativeCategory", "Unreal")
							: LOCTEXT("CustomCategory", "Custom");
					})
					.ColorAndOpacity_Lambda([this, Item]()
					{
						const FOrderItemPtr CategoryItem = GetCategoryOrderItem(Item);
						return CategoryItem.IsValid() && CategoryItem->bNative
							? FSlateColor::UseSubduedForeground()
							: FSlateColor(FLinearColor(0.45f, 0.7f, 1.0f));
					})
				]
			]
		];
}

TSharedRef<ITableRow> SBuildMenuEditorWidget::GenerateEntryRow(FIndexItem Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(SBuildMenuIndexRow, OwnerTable, Item)
		.Padding(FMargin(0.0f))
		.OnHovered(this, &SBuildMenuEditorWidget::OnEntryRowHovered)
		.OnUnhovered(this, &SBuildMenuEditorWidget::OnEntryRowUnhovered)
		.OnRightClicked(this, &SBuildMenuEditorWidget::OnEntryRowRightClicked)
		.OnDragDetected_Lambda([this, Item](const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
		{
			return OnEntryDragDetected(Item, MyGeometry, MouseEvent);
		})
		.OnCanAcceptDrop(this, &SBuildMenuEditorWidget::OnEntryCanAcceptDrop)
		.OnAcceptDrop(this, &SBuildMenuEditorWidget::OnEntryAcceptDrop)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush(TEXT("WhiteBrush")))
			.BorderBackgroundColor_Lambda([this, Item]()
			{
				return Item.IsValid() && *Item == SelectedEntryIndex
					? FSlateColor(FLinearColor(0.0f, 0.22f, 0.52f, 1.0f))
					: FSlateColor(FLinearColor::Transparent);
			})
			.Padding(FMargin(6.0f, 4.0f))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([this, Item]()
					{
						const FBuildMenuCategory* Category = GetSelectedCategory();
						const FBuildMenuEntry* Entry = Category && Item.IsValid() && Category->Entries.IsValidIndex(*Item) ? &Category->Entries[*Item] : nullptr;
						return Entry ? GetEntryLabel(*Entry) : LOCTEXT("MissingEntry", "Missing");
					})
					.ColorAndOpacity_Lambda([this, Item]()
					{
						return Item.IsValid() && *Item == SelectedEntryIndex
							? FSlateColor(FLinearColor::White)
							: FSlateColor::UseForeground();
					})
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([Item]()
					{
						return Item.IsValid() ? FText::AsNumber(*Item) : FText::GetEmpty();
					})
					.ColorAndOpacity_Lambda([this, Item]()
					{
						return Item.IsValid() && *Item == SelectedEntryIndex
							? FSlateColor(FLinearColor(0.86f, 0.93f, 1.0f, 1.0f))
							: FSlateColor::UseSubduedForeground();
					})
				]
			]
		];
}


void SBuildMenuEditorWidget::OnShortcutSelectionChanged(FIndexItem Item, ESelectInfo::Type SelectInfo)
{
	if (bRestoringListSelection)
	{
		return;
	}

	if (Item.IsValid())
	{
		const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(Item);
		if (!ShortcutItem.IsValid())
		{
			return;
		}

		const int32 NewShortcutOrderIndex = *Item;
		if (NewShortcutOrderIndex != SelectedShortcutOrderIndex)
		{
			SelectedShortcutOrderIndex = NewShortcutOrderIndex;
			SelectedShortcutOrderKey = ShortcutItem->OrderKey;
			SelectedShortcutIndex = FindCustomShortcutIndex(ShortcutItem);
		}
	}
	else if (!ShortcutOrderItems.IsValidIndex(SelectedShortcutOrderIndex))
	{
		SelectedShortcutIndex = INDEX_NONE;
		SelectedShortcutOrderIndex = INDEX_NONE;
		SelectedShortcutOrderKey.Reset();
	}
	else
	{
		RestoreShortcutListSelection();
	}
}

void SBuildMenuEditorWidget::OnCategorySelectionChanged(FIndexItem Item, ESelectInfo::Type SelectInfo)
{
	if (bRestoringListSelection)
	{
		return;
	}

	if (Item.IsValid())
	{
		const FOrderItemPtr CategoryItem = GetCategoryOrderItem(Item);
		if (!CategoryItem.IsValid())
		{
			return;
		}

		const int32 NewCategoryOrderIndex = *Item;
		const int32 NewCategoryIndex = FindCustomCategoryIndex(CategoryItem);
		if (NewCategoryOrderIndex != SelectedCategoryOrderIndex)
		{
			SelectedCategoryOrderIndex = NewCategoryOrderIndex;
			SelectedCategoryOrderKey = CategoryItem->OrderKey;
			SelectedCategoryIndex = NewCategoryIndex;
			SelectedEntryIndex = INDEX_NONE;
			HoveredEntryIndex = INDEX_NONE;
			RefreshEntryItems();
		}
	}
	else if (!CategoryOrderItems.IsValidIndex(SelectedCategoryOrderIndex))
	{
		SelectedCategoryIndex = INDEX_NONE;
		SelectedCategoryOrderIndex = INDEX_NONE;
		SelectedCategoryOrderKey.Reset();
		SelectedEntryIndex = INDEX_NONE;
		HoveredEntryIndex = INDEX_NONE;
		RefreshEntryItems();
	}
	else
	{
		RestoreCategoryListSelection();
		RestoreEntryListSelection();
	}
}

void SBuildMenuEditorWidget::OnEntrySelectionChanged(FIndexItem Item, ESelectInfo::Type SelectInfo)
{
	if (bRestoringListSelection)
	{
		return;
	}

	if (Item.IsValid())
	{
		SelectedEntryIndex = *Item;
	}
	else if (const FBuildMenuCategory* Category = GetSelectedCategory(); !Category || !Category->Entries.IsValidIndex(SelectedEntryIndex))
	{
		SelectedEntryIndex = INDEX_NONE;
	}
	else
	{
		RestoreEntryListSelection();
	}
}

void SBuildMenuEditorWidget::OnShortcutRowHovered(FIndexItem Item)
{
	HoveredShortcutIndex = FindCustomShortcutIndex(GetShortcutOrderItem(Item));
}

void SBuildMenuEditorWidget::OnShortcutRowUnhovered(FIndexItem Item)
{
	const int32 CustomShortcutIndex = FindCustomShortcutIndex(GetShortcutOrderItem(Item));
	if (CustomShortcutIndex != INDEX_NONE && HoveredShortcutIndex == CustomShortcutIndex)
	{
		HoveredShortcutIndex = INDEX_NONE;
	}
}

void SBuildMenuEditorWidget::OnShortcutRowRightClicked(FIndexItem Item)
{
	const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(Item);
	if (!ShortcutItem.IsValid() || !Item.IsValid())
	{
		ContextShortcutIndex = INDEX_NONE;
		return;
	}

	const int32 ShortcutOrderIndex = *Item;
	const int32 ShortcutIndex = FindCustomShortcutIndex(ShortcutItem);
	ContextShortcutIndex = ShortcutIndex;
	SelectedShortcutOrderIndex = ShortcutOrderIndex;
	SelectedShortcutOrderKey = ShortcutItem->OrderKey;
	SelectedShortcutIndex = ShortcutIndex;
	HoveredShortcutIndex = ShortcutIndex;
	RestoreShortcutListSelection();
}

void SBuildMenuEditorWidget::OnCategoryRowHovered(FIndexItem Item)
{
	HoveredCategoryIndex = FindCustomCategoryIndex(GetCategoryOrderItem(Item));
}

void SBuildMenuEditorWidget::OnCategoryRowUnhovered(FIndexItem Item)
{
	const int32 CustomCategoryIndex = FindCustomCategoryIndex(GetCategoryOrderItem(Item));
	if (CustomCategoryIndex != INDEX_NONE && HoveredCategoryIndex == CustomCategoryIndex)
	{
		HoveredCategoryIndex = INDEX_NONE;
	}
}

void SBuildMenuEditorWidget::OnCategoryRowRightClicked(FIndexItem Item)
{
	const FOrderItemPtr CategoryItem = GetCategoryOrderItem(Item);
	if (!CategoryItem.IsValid() || !Item.IsValid())
	{
		ContextCategoryIndex = INDEX_NONE;
		return;
	}

	const int32 CategoryOrderIndex = *Item;
	const int32 CategoryIndex = FindCustomCategoryIndex(CategoryItem);
	const bool bCategoryChanged = CategoryOrderIndex != SelectedCategoryOrderIndex;
	ContextCategoryIndex = CategoryIndex;
	SelectedCategoryOrderIndex = CategoryOrderIndex;
	SelectedCategoryOrderKey = CategoryItem->OrderKey;
	SelectedCategoryIndex = CategoryIndex;
	HoveredCategoryIndex = CategoryIndex;
	if (bCategoryChanged)
	{
		SelectedEntryIndex = INDEX_NONE;
		HoveredEntryIndex = INDEX_NONE;
		RefreshEntryItems();
	}
	RestoreCategoryListSelection();
}

void SBuildMenuEditorWidget::OnEntryRowHovered(FIndexItem Item)
{
	HoveredEntryIndex = Item.IsValid() ? *Item : INDEX_NONE;
}

void SBuildMenuEditorWidget::OnEntryRowUnhovered(FIndexItem Item)
{
	if (Item.IsValid() && HoveredEntryIndex == *Item)
	{
		HoveredEntryIndex = INDEX_NONE;
	}
}

void SBuildMenuEditorWidget::OnEntryRowRightClicked(FIndexItem Item)
{
	const FBuildMenuCategory* Category = GetSelectedCategory();
	if (!Category || !Item.IsValid() || !Category->Entries.IsValidIndex(*Item))
	{
		ContextEntryIndex = INDEX_NONE;
		return;
	}

	const int32 EntryIndex = *Item;
	ContextEntryIndex = EntryIndex;
	SelectedEntryIndex = EntryIndex;
	HoveredEntryIndex = EntryIndex;
	RestoreEntryListSelection();
}

FReply SBuildMenuEditorWidget::OnShortcutListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Delete)
	{
		const int32 ShortcutIndex = GetActiveShortcutIndex();
		if (const UBuildMenuSettings* Settings = GetSettings(); Settings && Settings->Shortcuts.IsValidIndex(ShortcutIndex))
		{
			DeleteShortcutAt(ShortcutIndex);
			return FReply::Handled();
		}
	}

	return FReply::Unhandled();
}

FReply SBuildMenuEditorWidget::OnCategoryListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Delete)
	{
		const int32 CategoryIndex = GetActiveCategoryIndex();
		if (GetSettings() && GetSettings()->Categories.IsValidIndex(CategoryIndex))
		{
			DeleteCategoryAt(CategoryIndex);
			return FReply::Handled();
		}
	}

	return FReply::Unhandled();
}

FReply SBuildMenuEditorWidget::OnEntryListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Delete)
	{
		const FBuildMenuCategory* Category = GetSelectedCategory();
		const int32 EntryIndex = GetActiveEntryIndex();
		if (Category && Category->Entries.IsValidIndex(EntryIndex))
		{
			DeleteEntryAt(EntryIndex);
			return FReply::Handled();
		}
	}

	return FReply::Unhandled();
}

FReply SBuildMenuEditorWidget::OnShortcutDragDetected(FIndexItem Item, const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(Item);
	if (!ShortcutItem.IsValid())
	{
		return FReply::Unhandled();
	}

	return OnOrderDragDetected(EOrderList::Shortcuts, ShortcutItem, MyGeometry, MouseEvent);
}

TOptional<EItemDropZone> SBuildMenuEditorWidget::OnShortcutCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem) const
{
	const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(TargetItem);
	if (!ShortcutItem.IsValid())
	{
		return TOptional<EItemDropZone>();
	}

	return OnOrderCanAcceptDrop(EOrderList::Shortcuts, DragDropEvent, DropZone, ShortcutItem);
}

FReply SBuildMenuEditorWidget::OnShortcutAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem)
{
	const FOrderItemPtr ShortcutItem = GetShortcutOrderItem(TargetItem);
	if (!ShortcutItem.IsValid())
	{
		return FReply::Unhandled();
	}

	return OnOrderAcceptDrop(EOrderList::Shortcuts, DragDropEvent, DropZone, ShortcutItem);
}

FReply SBuildMenuEditorWidget::OnCategoryDragDetected(FIndexItem Item, const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const FOrderItemPtr CategoryItem = GetCategoryOrderItem(Item);
	if (!CategoryItem.IsValid())
	{
		return FReply::Unhandled();
	}

	return OnOrderDragDetected(EOrderList::Categories, CategoryItem, MyGeometry, MouseEvent);
}

TOptional<EItemDropZone> SBuildMenuEditorWidget::OnCategoryCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem) const
{
	const FOrderItemPtr CategoryItem = GetCategoryOrderItem(TargetItem);
	if (!CategoryItem.IsValid())
	{
		return TOptional<EItemDropZone>();
	}

	return OnOrderCanAcceptDrop(EOrderList::Categories, DragDropEvent, DropZone, CategoryItem);
}

FReply SBuildMenuEditorWidget::OnCategoryAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem)
{
	const FOrderItemPtr CategoryItem = GetCategoryOrderItem(TargetItem);
	if (!CategoryItem.IsValid())
	{
		return FReply::Unhandled();
	}

	return OnOrderAcceptDrop(EOrderList::Categories, DragDropEvent, DropZone, CategoryItem);
}

FReply SBuildMenuEditorWidget::OnEntryDragDetected(FIndexItem Item, const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton))
	{
		return FReply::Unhandled();
	}

	const FBuildMenuCategory* Category = GetSelectedCategory();
	const FBuildMenuEntry* Entry = Category && Item.IsValid() && Category->Entries.IsValidIndex(*Item) ? &Category->Entries[*Item] : nullptr;
	if (!Entry)
	{
		return FReply::Unhandled();
	}

	return FReply::Handled().BeginDragDrop(FBuildMenuDragDropOp::New(EBuildMenuDragList::Entry, SelectedCategoryIndex, *Item, GetEntryLabel(*Entry)));
}

TOptional<EItemDropZone> SBuildMenuEditorWidget::OnEntryCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem) const
{
	const TSharedPtr<FBuildMenuDragDropOp> DragDropOp = DragDropEvent.GetOperationAs<FBuildMenuDragDropOp>();
	const FBuildMenuCategory* Category = GetSelectedCategory();
	if (!DragDropOp.IsValid() || DragDropOp->ListType != EBuildMenuDragList::Entry || DragDropOp->CategoryIndex != SelectedCategoryIndex || !Category || !TargetItem.IsValid())
	{
		return TOptional<EItemDropZone>();
	}

	return CalculateDropInsertIndex(DragDropOp->EntryIndex, *TargetItem, DropZone, Category->Entries.Num()) != INDEX_NONE
		? TOptional<EItemDropZone>(DropZone)
		: TOptional<EItemDropZone>();
}

FReply SBuildMenuEditorWidget::OnEntryAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem)
{
	TSharedPtr<FBuildMenuDragDropOp> DragDropOp = DragDropEvent.GetOperationAs<FBuildMenuDragDropOp>();
	FBuildMenuCategory* Category = GetSelectedCategory();
	if (!DragDropOp.IsValid() || DragDropOp->ListType != EBuildMenuDragList::Entry || DragDropOp->CategoryIndex != SelectedCategoryIndex || !Category || !TargetItem.IsValid())
	{
		return FReply::Unhandled();
	}

	const int32 InsertIndex = CalculateDropInsertIndex(DragDropOp->EntryIndex, *TargetItem, DropZone, Category->Entries.Num());
	if (InsertIndex == INDEX_NONE)
	{
		return FReply::Unhandled();
	}

	FBuildMenuEntry MovedEntry = MoveTemp(Category->Entries[DragDropOp->EntryIndex]);
	Category->Entries.RemoveAt(DragDropOp->EntryIndex);
	Category->Entries.Insert(MoveTemp(MovedEntry), InsertIndex);
	SelectedEntryIndex = InsertIndex;

	SaveSettings();
	RefreshEntryItems();
	return FReply::Handled();
}

FReply SBuildMenuEditorWidget::OnOrderDragDetected(
	const EOrderList OrderList,
	FOrderItemPtr Item,
	const FGeometry& MyGeometry,
	const FPointerEvent& MouseEvent)
{
	if (!MouseEvent.IsMouseButtonDown(EKeys::LeftMouseButton) || !Item.IsValid())
	{
		return FReply::Unhandled();
	}

	const TArray<FOrderItemPtr>& Items = OrderList == EOrderList::Shortcuts
		? ShortcutOrderItems
		: CategoryOrderItems;
	const int32 SourceIndex = Items.Find(Item);
	if (SourceIndex == INDEX_NONE)
	{
		return FReply::Unhandled();
	}

	const EBuildMenuDragList DragList = OrderList == EOrderList::Shortcuts
		? EBuildMenuDragList::ShortcutOrder
		: EBuildMenuDragList::CategoryOrder;
	return FReply::Handled().BeginDragDrop(FBuildMenuDragDropOp::New(DragList, INDEX_NONE, SourceIndex, Item->Label));
}

TOptional<EItemDropZone> SBuildMenuEditorWidget::OnOrderCanAcceptDrop(
	const EOrderList OrderList,
	const FDragDropEvent& DragDropEvent,
	EItemDropZone DropZone,
	FOrderItemPtr TargetItem) const
{
	const TSharedPtr<FBuildMenuDragDropOp> DragDropOp = DragDropEvent.GetOperationAs<FBuildMenuDragDropOp>();
	if (!DragDropOp.IsValid() || !TargetItem.IsValid())
	{
		return TOptional<EItemDropZone>();
	}

	const EBuildMenuDragList ExpectedList = OrderList == EOrderList::Shortcuts
		? EBuildMenuDragList::ShortcutOrder
		: EBuildMenuDragList::CategoryOrder;
	const TArray<FOrderItemPtr>& Items = OrderList == EOrderList::Shortcuts
		? ShortcutOrderItems
		: CategoryOrderItems;
	if (DragDropOp->ListType != ExpectedList)
	{
		return TOptional<EItemDropZone>();
	}
	if (!Items.IsValidIndex(DragDropOp->EntryIndex))
	{
		return TOptional<EItemDropZone>();
	}

	const int32 TargetIndex = Items.Find(TargetItem);
	return CalculateDropInsertIndex(DragDropOp->EntryIndex, TargetIndex, DropZone, Items.Num()) != INDEX_NONE
		? TOptional<EItemDropZone>(DropZone)
		: TOptional<EItemDropZone>();
}

FReply SBuildMenuEditorWidget::OnOrderAcceptDrop(
	const EOrderList OrderList,
	const FDragDropEvent& DragDropEvent,
	EItemDropZone DropZone,
	FOrderItemPtr TargetItem)
{
	TSharedPtr<FBuildMenuDragDropOp> DragDropOp = DragDropEvent.GetOperationAs<FBuildMenuDragDropOp>();
	if (!DragDropOp.IsValid() || !TargetItem.IsValid())
	{
		return FReply::Unhandled();
	}

	const EBuildMenuDragList ExpectedList = OrderList == EOrderList::Shortcuts
		? EBuildMenuDragList::ShortcutOrder
		: EBuildMenuDragList::CategoryOrder;
	TArray<FOrderItemPtr>& Items = OrderList == EOrderList::Shortcuts
		? ShortcutOrderItems
		: CategoryOrderItems;
	if (DragDropOp->ListType != ExpectedList)
	{
		return FReply::Unhandled();
	}
	if (!Items.IsValidIndex(DragDropOp->EntryIndex))
	{
		return FReply::Unhandled();
	}

	const int32 TargetIndex = Items.Find(TargetItem);
	const int32 InsertIndex = CalculateDropInsertIndex(DragDropOp->EntryIndex, TargetIndex, DropZone, Items.Num());
	if (InsertIndex == INDEX_NONE)
	{
		return FReply::Unhandled();
	}

	FOrderItemPtr MovedItem = Items[DragDropOp->EntryIndex];
	Items.RemoveAt(DragDropOp->EntryIndex);
	Items.Insert(MovedItem, InsertIndex);
	CommitOrderOverride(OrderList);

	if (OrderList == EOrderList::Shortcuts)
	{
		RefreshShortcutItems();
	}
	else
	{
		RefreshCategoryItems();
	}

	return FReply::Handled();
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeToolbar()
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("Header", "Add New Menu Builder"))
			.TextStyle(FAppStyle::Get(), TEXT("DetailsView.CategoryTextStyle"))
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(260.0f)
			[
				SNew(SSegmentedControl<EEditorPage>)
				.Value_Lambda([this]()
				{
					return ActivePage;
				})
				.OnValueChanged(this, &SBuildMenuEditorWidget::SetEditorPage)
				+ SSegmentedControl<EEditorPage>::Slot(EEditorPage::Shortcuts)
				.Text(LOCTEXT("ShortcutsTab", "Shortcuts"))
				+ SSegmentedControl<EEditorPage>::Slot(EEditorPage::Categories)
				.Text(LOCTEXT("CategoriesTab", "Categories"))
			]
		]
		;
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeShortcutPage()
{
	return SNew(SSplitter)
		+ SSplitter::Slot()
		.Value(0.28f)
		[
			MakeShortcutPanel()
		]
		+ SSplitter::Slot()
		.Value(0.72f)
		[
			SNew(SScrollBox)
			+ SScrollBox::Slot()
			[
				MakeEntryDetails()
			]
		];
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeCategoriesPage()
{
	return SNew(SSplitter)
		+ SSplitter::Slot()
		.Value(0.28f)
		[
			MakeCategoryPanel()
		]
		+ SSplitter::Slot()
		.Value(0.72f)
		[
			MakeEntryPanel()
		];
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeShortcutPanel()
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 8.0f, 6.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("Shortcuts", "Shortcuts"))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("AddShortcut", "+"))
				.OnClicked(this, &SBuildMenuEditorWidget::AddShortcut)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("DeleteShortcut", "-"))
				.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedShortcut)
				.OnClicked(this, &SBuildMenuEditorWidget::DeleteShortcut)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.ContentPadding(FMargin(4.0f, 2.0f))
				.ToolTipText(LOCTEXT("ResetShortcutOrderTooltip", "Reset shortcut order"))
				.OnClicked_Lambda([this]()
				{
					return ResetOrderOverride(EOrderList::Shortcuts);
				})
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Refresh"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		]
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		.Padding(0.0f, 0.0f, 8.0f, 0.0f)
		[
			SAssignNew(ShortcutListView, SListView<FIndexItem>)
			.ListItemsSource(&ShortcutItems)
			.SelectionMode(ESelectionMode::Single)
			.ClearSelectionOnClick(false)
			.OnGenerateRow(this, &SBuildMenuEditorWidget::GenerateShortcutRow)
			.OnSelectionChanged(this, &SBuildMenuEditorWidget::OnShortcutSelectionChanged)
			.OnContextMenuOpening(this, &SBuildMenuEditorWidget::MakeShortcutContextMenu)
			.OnKeyDownHandler(this, &SBuildMenuEditorWidget::OnShortcutListKeyDown)
		];
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeCategoryPanel()
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 8.0f, 6.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("Categories", "Categories"))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("AddCategory", "+"))
				.OnClicked(this, &SBuildMenuEditorWidget::AddCategory)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("DeleteCategory", "-"))
				.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedCategory)
				.OnClicked(this, &SBuildMenuEditorWidget::DeleteCategory)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.ContentPadding(FMargin(4.0f, 2.0f))
				.ToolTipText(LOCTEXT("ResetCategoryOrderTooltip", "Reset category order"))
				.OnClicked_Lambda([this]()
				{
					return ResetOrderOverride(EOrderList::Categories);
				})
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Refresh"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		]
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		.Padding(0.0f, 0.0f, 8.0f, 0.0f)
		[
			SAssignNew(CategoryListView, SListView<FIndexItem>)
			.ListItemsSource(&CategoryItems)
			.SelectionMode(ESelectionMode::Single)
			.ClearSelectionOnClick(false)
			.OnGenerateRow(this, &SBuildMenuEditorWidget::GenerateCategoryRow)
			.OnSelectionChanged(this, &SBuildMenuEditorWidget::OnCategorySelectionChanged)
			.OnContextMenuOpening(this, &SBuildMenuEditorWidget::MakeCategoryContextMenu)
			.OnKeyDownHandler(this, &SBuildMenuEditorWidget::OnCategoryListKeyDown)
		];
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeEntryPanel()
{
	return SNew(SScrollBox)
		+ SScrollBox::Slot()
		[
			MakeCategoryDetails()
		]
		+ SScrollBox::Slot()
		.Padding(0.0f, 12.0f, 0.0f, 0.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("Entries", "Entries"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(2.0f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("AddEntry", "+"))
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedCategory)
					.OnClicked(this, &SBuildMenuEditorWidget::AddEntry)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(2.0f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("DeleteEntry", "-"))
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedEntry)
					.OnClicked(this, &SBuildMenuEditorWidget::DeleteEntry)
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				SNew(SBox)
				.HeightOverride(150.0f)
				[
					SAssignNew(EntryListView, SListView<FIndexItem>)
					.ListItemsSource(&EntryItems)
					.SelectionMode(ESelectionMode::Single)
					.ClearSelectionOnClick(false)
					.OnGenerateRow(this, &SBuildMenuEditorWidget::GenerateEntryRow)
					.OnSelectionChanged(this, &SBuildMenuEditorWidget::OnEntrySelectionChanged)
					.OnContextMenuOpening(this, &SBuildMenuEditorWidget::MakeEntryContextMenu)
					.OnKeyDownHandler(this, &SBuildMenuEditorWidget::OnEntryListKeyDown)
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 12.0f, 0.0f, 0.0f)
			[
				MakeEntryDetails()
			]
		];
}

TSharedPtr<SWidget> SBuildMenuEditorWidget::MakeShortcutContextMenu()
{
	const UBuildMenuSettings* Settings = GetSettings();
	const int32 MenuShortcutIndex = Settings
		&& Settings->Shortcuts.IsValidIndex(ContextShortcutIndex)
		&& ContextShortcutIndex == SelectedShortcutIndex
			? ContextShortcutIndex
			: SelectedShortcutIndex;
	const int32 MenuShortcutOrderIndex = SelectedShortcutOrderIndex;
	ContextShortcutIndex = INDEX_NONE;

	FMenuBuilder MenuBuilder(true, nullptr);
	MenuBuilder.BeginSection(TEXT("BuildMenuShortcutActions"), LOCTEXT("ShortcutContextSection", "Shortcut"));
	MenuBuilder.AddMenuEntry(
		LOCTEXT("AddShortcutContext", "Add Shortcut"),
		LOCTEXT("AddShortcutContextTooltip", "Add a new shortcut."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Plus")),
		FUIAction(FExecuteAction::CreateLambda([this]()
		{
			AddShortcut();
		}))
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("DeleteShortcutContext", "Delete"),
		LOCTEXT("DeleteShortcutContextTooltip", "Delete the selected shortcut."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Delete")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuShortcutIndex]()
			{
				DeleteShortcutAt(MenuShortcutIndex);
			}),
			FCanExecuteAction::CreateLambda([this, MenuShortcutIndex]()
			{
				const UBuildMenuSettings* CurrentSettings = GetSettings();
				return CurrentSettings && CurrentSettings->Shortcuts.IsValidIndex(MenuShortcutIndex);
			})
		)
	);
	MenuBuilder.AddSeparator();
	MenuBuilder.AddMenuEntry(
		LOCTEXT("MoveShortcutUpContext", "Move Up"),
		LOCTEXT("MoveShortcutUpContextTooltip", "Move the selected shortcut up."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.ArrowUp")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuShortcutOrderIndex]()
			{
				MoveShortcutOrderAt(MenuShortcutOrderIndex, -1);
			}),
			FCanExecuteAction::CreateLambda([this, MenuShortcutOrderIndex]()
			{
				return CanMoveShortcutOrder(MenuShortcutOrderIndex, -1);
			})
		)
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("MoveShortcutDownContext", "Move Down"),
		LOCTEXT("MoveShortcutDownContextTooltip", "Move the selected shortcut down."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.ArrowDown")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuShortcutOrderIndex]()
			{
				MoveShortcutOrderAt(MenuShortcutOrderIndex, 1);
			}),
			FCanExecuteAction::CreateLambda([this, MenuShortcutOrderIndex]()
			{
				return CanMoveShortcutOrder(MenuShortcutOrderIndex, 1);
			})
		)
	);
	MenuBuilder.EndSection();

	return MenuBuilder.MakeWidget();
}

TSharedPtr<SWidget> SBuildMenuEditorWidget::MakeCategoryContextMenu()
{
	const UBuildMenuSettings* Settings = GetSettings();
	const int32 MenuCategoryIndex = Settings
		&& Settings->Categories.IsValidIndex(ContextCategoryIndex)
		&& ContextCategoryIndex == SelectedCategoryIndex
			? ContextCategoryIndex
			: SelectedCategoryIndex;
	const int32 MenuCategoryOrderIndex = SelectedCategoryOrderIndex;
	ContextCategoryIndex = INDEX_NONE;

	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.BeginSection(TEXT("BuildMenuCategoryActions"), LOCTEXT("CategoryContextSection", "Category"));
	MenuBuilder.AddMenuEntry(
		LOCTEXT("AddCategoryContext", "Add Category"),
		LOCTEXT("AddCategoryContextTooltip", "Add a new category."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Plus")),
		FUIAction(FExecuteAction::CreateLambda([this]()
		{
			AddCategory();
		}))
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("DeleteCategoryContext", "Delete"),
		LOCTEXT("DeleteCategoryContextTooltip", "Delete the selected category."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Delete")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuCategoryIndex]()
			{
				DeleteCategoryAt(MenuCategoryIndex);
			}),
			FCanExecuteAction::CreateLambda([this, MenuCategoryIndex]()
			{
				const UBuildMenuSettings* Settings = GetSettings();
				return Settings && Settings->Categories.IsValidIndex(MenuCategoryIndex);
			})
		)
	);
	MenuBuilder.AddSeparator();
	MenuBuilder.AddMenuEntry(
		LOCTEXT("MoveCategoryUpContext", "Move Up"),
		LOCTEXT("MoveCategoryUpContextTooltip", "Move the selected category up."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.ArrowUp")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuCategoryOrderIndex]()
			{
				MoveCategoryOrderAt(MenuCategoryOrderIndex, -1);
			}),
			FCanExecuteAction::CreateLambda([this, MenuCategoryOrderIndex]()
			{
				return CanMoveCategoryOrder(MenuCategoryOrderIndex, -1);
			})
		)
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("MoveCategoryDownContext", "Move Down"),
		LOCTEXT("MoveCategoryDownContextTooltip", "Move the selected category down."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.ArrowDown")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuCategoryOrderIndex]()
			{
				MoveCategoryOrderAt(MenuCategoryOrderIndex, 1);
			}),
			FCanExecuteAction::CreateLambda([this, MenuCategoryOrderIndex]()
			{
				return CanMoveCategoryOrder(MenuCategoryOrderIndex, 1);
			})
		)
	);
	MenuBuilder.EndSection();

	return MenuBuilder.MakeWidget();
}

TSharedPtr<SWidget> SBuildMenuEditorWidget::MakeEntryContextMenu()
{
	const FBuildMenuCategory* Category = GetSelectedCategory();
	const int32 MenuEntryIndex = Category
		&& Category->Entries.IsValidIndex(ContextEntryIndex)
		&& ContextEntryIndex == SelectedEntryIndex
			? ContextEntryIndex
			: SelectedEntryIndex;
	ContextEntryIndex = INDEX_NONE;

	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.BeginSection(TEXT("BuildMenuEntryActions"), LOCTEXT("EntryContextSection", "Entry"));
	MenuBuilder.AddMenuEntry(
		LOCTEXT("AddEntryContext", "Add Entry"),
		LOCTEXT("AddEntryContextTooltip", "Add a new entry."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Plus")),
		FUIAction(
			FExecuteAction::CreateLambda([this]()
			{
				AddEntry();
			}),
			FCanExecuteAction::CreateLambda([this]()
			{
				return HasSelectedCategory();
			})
		)
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("DeleteEntryContext", "Delete"),
		LOCTEXT("DeleteEntryContextTooltip", "Delete the selected entry."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Delete")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuEntryIndex]()
			{
				DeleteEntryAt(MenuEntryIndex);
			}),
			FCanExecuteAction::CreateLambda([this, MenuEntryIndex]()
			{
				const FBuildMenuCategory* Category = GetSelectedCategory();
				return Category && Category->Entries.IsValidIndex(MenuEntryIndex);
			})
		)
	);
	MenuBuilder.AddSeparator();
	MenuBuilder.AddMenuEntry(
		LOCTEXT("MoveEntryUpContext", "Move Up"),
		LOCTEXT("MoveEntryUpContextTooltip", "Move the selected entry up."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.ArrowUp")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuEntryIndex]()
			{
				MoveEntryAt(MenuEntryIndex, -1);
			}),
			FCanExecuteAction::CreateLambda([this, MenuEntryIndex]()
			{
				return CanMoveEntry(MenuEntryIndex, -1);
			})
		)
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("MoveEntryDownContext", "Move Down"),
		LOCTEXT("MoveEntryDownContextTooltip", "Move the selected entry down."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.ArrowDown")),
		FUIAction(
			FExecuteAction::CreateLambda([this, MenuEntryIndex]()
			{
				MoveEntryAt(MenuEntryIndex, 1);
			}),
			FCanExecuteAction::CreateLambda([this, MenuEntryIndex]()
			{
				return CanMoveEntry(MenuEntryIndex, 1);
			})
		)
	);
	MenuBuilder.EndSection();

	return MenuBuilder.MakeWidget();
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeCategoryDetails()
{
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
		.Padding(8.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
			SNew(STextBlock)
			.Text(LOCTEXT("CategoryDetails", "Category"))
		]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 8.0f, 0.0f, 0.0f)
			[
				MakeLabeledRow(LOCTEXT("CategoryName", "Name"),
					SNew(SEditableTextBox)
					.Text_Lambda([this]()
					{
						const FBuildMenuCategory* Category = GetSelectedCategory();
						return Category ? FText::FromString(Category->DisplayName) : FText::GetEmpty();
					})
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedCategory)
					.OnTextCommitted_Lambda([this](const FText& NewText, ETextCommit::Type CommitType)
					{
						if (FBuildMenuCategory* Category = GetSelectedCategory())
						{
							Category->DisplayName = NewText.ToString();
							if (Category->Id.IsNone() && !Category->DisplayName.IsEmpty())
							{
								Category->Id = FName(*Category->DisplayName);
							}
							SaveSettings();
							RefreshCategoryItems();
						}
					})
				)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				MakeLabeledRow(LOCTEXT("CategoryTooltip", "Tooltip"),
					SNew(SEditableTextBox)
					.Text_Lambda([this]()
					{
						const FBuildMenuCategory* Category = GetSelectedCategory();
						return Category ? FText::FromString(Category->ToolTip) : FText::GetEmpty();
					})
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedCategory)
					.OnTextCommitted_Lambda([this](const FText& NewText, ETextCommit::Type CommitType)
					{
						if (FBuildMenuCategory* Category = GetSelectedCategory())
						{
							Category->ToolTip = NewText.ToString();
							SaveSettings();
						}
					})
				)
			]
		];
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeEntryDetails()
{
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
		.Padding(8.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text_Lambda([this]()
				{
					return ActivePage == EEditorPage::Shortcuts
						? LOCTEXT("ShortcutDetails", "Shortcut")
						: LOCTEXT("EntryDetails", "Entry");
				})
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 8.0f, 0.0f, 0.0f)
			[
				MakeLabeledRow(LOCTEXT("EntryLabel", "Name"),
					SNew(SEditableTextBox)
					.Text_Lambda([this]()
					{
						const FBuildMenuEntry* Entry = GetSelectedEntry();
						return Entry ? FText::FromString(Entry->Label) : FText::GetEmpty();
					})
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedEntry)
					.OnTextCommitted_Lambda([this](const FText& NewText, ETextCommit::Type CommitType)
					{
						if (FBuildMenuEntry* Entry = GetSelectedEntry())
						{
							Entry->Label = NewText.ToString();
							SaveSettings();
							RefreshActiveEntryItems();
						}
					})
				)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				MakeLabeledRow(LOCTEXT("EntryTooltip", "Tooltip"),
					SNew(SEditableTextBox)
					.Text_Lambda([this]()
					{
						const FBuildMenuEntry* Entry = GetSelectedEntry();
						return Entry ? FText::FromString(Entry->ToolTip) : FText::GetEmpty();
					})
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedEntry)
					.OnTextCommitted_Lambda([this](const FText& NewText, ETextCommit::Type CommitType)
					{
						if (FBuildMenuEntry* Entry = GetSelectedEntry())
						{
							Entry->ToolTip = NewText.ToString();
							SaveSettings();
						}
					})
				)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				MakeLabeledRow(LOCTEXT("EntryAssetClass", "Asset Class"),
					SNew(SClassPropertyEntryBox)
					.MetaClass(UObject::StaticClass())
					.AllowAbstract(true)
					.AllowNone(true)
					.HideViewOptions(true)
					.ShowDisplayNames(true)
				#if !UE_VERSION_OLDER_THAN(5, 4, 0)
					.ClassViewerFilters(MakeCreatableAssetClassFilters())
				#endif
					.SelectedClass(this, &SBuildMenuEditorWidget::GetSelectedEntryAssetClass)
					.OnSetClass(this, &SBuildMenuEditorWidget::OnAssetClassPicked)
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedEntry)
				)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				MakeLabeledRow(LOCTEXT("EntryIcon", "Icon"),
					SNew(SObjectPropertyEntryBox)
					.ObjectPath(this, &SBuildMenuEditorWidget::GetSelectedEntryIconPath)
					.AllowedClass(UTexture2D::StaticClass())
					.AllowClear(true)
					.AllowCreate(false)
					.DisplayThumbnail(true)
					.OnObjectChanged(this, &SBuildMenuEditorWidget::OnIconPicked)
					.IsEnabled(this, &SBuildMenuEditorWidget::HasSelectedEntry)
				)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 8.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text_Lambda([this]()
				{
					if (!HasSelectedEntry())
					{
						return ActivePage == EEditorPage::Shortcuts
							? LOCTEXT("NoShortcutSelected", "Select or add a shortcut.")
							: LOCTEXT("NoEntrySelected", "Select or add an entry.");
					}

					UClass* AssetClass = const_cast<UClass*>(GetSelectedEntryAssetClass());
					return CanCreateAssetFromClass(AssetClass)
						? LOCTEXT("AssetCreationReady", "Ready: Unreal will create this asset automatically.")
						: LOCTEXT("FactoryMissing", "Pick an asset class that can be created from the Content Browser.");
				})
				.ColorAndOpacity_Lambda([this]()
				{
					UClass* AssetClass = const_cast<UClass*>(GetSelectedEntryAssetClass());
					return CanCreateAssetFromClass(AssetClass)
						? FSlateColor(FLinearColor(0.45f, 0.85f, 0.55f))
						: FSlateColor::UseSubduedForeground();
				})
			]
		];
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeLabeledRow(const FText& Label, const TSharedRef<SWidget>& ValueWidget) const
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.VAlign(VAlign_Center)
		.AutoWidth()
		[
			SNew(SBox)
			.WidthOverride(130.0f)
			[
				SNew(STextBlock)
				.Text(Label)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		[
			ValueWidget
		];
}

TSharedRef<SWidget> SBuildMenuEditorWidget::MakeEmptyDetails(const FText& Text) const
{
	return SNew(STextBlock)
		.Text(Text)
		.ColorAndOpacity(FSlateColor::UseSubduedForeground());
}

FReply SBuildMenuEditorWidget::ResetOrderOverride(const EOrderList OrderList)
{
	UBuildMenuSettings* Settings = GetSettings();
	if (!Settings)
	{
		return FReply::Handled();
	}

	if (OrderList == EOrderList::Shortcuts)
	{
		Settings->ShortcutOrderOverride.Reset();
	}
	else
	{
		Settings->CategoryOrderOverride.Reset();
	}

	SaveSettings();
	if (OrderList == EOrderList::Shortcuts)
	{
		RefreshShortcutItems();
	}
	else
	{
		RefreshCategoryItems();
	}
	return FReply::Handled();
}

void SBuildMenuEditorWidget::CommitOrderOverride(const EOrderList OrderList)
{
	UBuildMenuSettings* Settings = GetSettings();
	if (!Settings)
	{
		return;
	}

	const TArray<FOrderItemPtr>& Items = OrderList == EOrderList::Shortcuts
		? ShortcutOrderItems
		: CategoryOrderItems;
	TArray<FString>& OrderOverride = OrderList == EOrderList::Shortcuts
		? Settings->ShortcutOrderOverride
		: Settings->CategoryOrderOverride;

	TArray<FString> NewOrderOverride;
	NewOrderOverride.Reserve(Items.Num());
	for (const FOrderItemPtr& Item : Items)
	{
		if (Item.IsValid())
		{
			NewOrderOverride.Add(Item->OrderKey);
		}
	}

	if (OrderOverride == NewOrderOverride)
	{
		return;
	}

	OrderOverride = MoveTemp(NewOrderOverride);
	SaveSettings();
}

FReply SBuildMenuEditorWidget::AddShortcut()
{
	if (UBuildMenuSettings* Settings = GetSettings())
	{
		FBuildMenuEntry NewShortcut;
		NewShortcut.Label = TEXT("New Asset");
		NewShortcut.StableId = BuildMenuOrderUtils::NewStableId();
		const FString NewShortcutKey = BuildMenuOrderUtils::MakeShortcutKey(NewShortcut, 0);
		Settings->Shortcuts.Insert(MoveTemp(NewShortcut), 0);
		SelectedShortcutIndex = 0;
		SelectedShortcutOrderIndex = INDEX_NONE;
		SelectedShortcutOrderKey = NewShortcutKey;
		if (!Settings->ShortcutOrderOverride.IsEmpty())
		{
			Settings->ShortcutOrderOverride.Remove(NewShortcutKey);
			Settings->ShortcutOrderOverride.Insert(NewShortcutKey, 0);
		}
		SaveSettings();
		RefreshShortcutItems();
	}

	return FReply::Handled();
}

FReply SBuildMenuEditorWidget::DeleteShortcut()
{
	DeleteShortcutAt(SelectedShortcutIndex);
	return FReply::Handled();
}

void SBuildMenuEditorWidget::DeleteShortcutAt(int32 ShortcutIndex)
{
	if (UBuildMenuSettings* Settings = GetSettings(); Settings && Settings->Shortcuts.IsValidIndex(ShortcutIndex))
	{
		const bool bHadShortcutOrderOverride = !Settings->ShortcutOrderOverride.IsEmpty();
		Settings->Shortcuts.RemoveAt(ShortcutIndex);
		SelectedShortcutIndex = Settings->Shortcuts.IsEmpty() ? INDEX_NONE : FMath::Clamp(ShortcutIndex, 0, Settings->Shortcuts.Num() - 1);
		SelectedShortcutOrderIndex = INDEX_NONE;
		SelectedShortcutOrderKey.Reset();
		HoveredShortcutIndex = INDEX_NONE;
		SaveSettings();
		RefreshShortcutItems();
		if (bHadShortcutOrderOverride)
		{
			CommitOrderOverride(EOrderList::Shortcuts);
		}
	}
}

void SBuildMenuEditorWidget::MoveShortcutOrderAt(const int32 ShortcutOrderIndex, const int32 Direction)
{
	if (!CanMoveShortcutOrder(ShortcutOrderIndex, Direction))
	{
		return;
	}

	const int32 NewShortcutOrderIndex = ShortcutOrderIndex + Direction;
	FOrderItemPtr MovedShortcut = MoveTemp(ShortcutOrderItems[ShortcutOrderIndex]);
	ShortcutOrderItems.RemoveAt(ShortcutOrderIndex);
	ShortcutOrderItems.Insert(MoveTemp(MovedShortcut), NewShortcutOrderIndex);

	SelectedShortcutOrderIndex = NewShortcutOrderIndex;
	SelectedShortcutOrderKey = ShortcutOrderItems[NewShortcutOrderIndex].IsValid()
		? ShortcutOrderItems[NewShortcutOrderIndex]->OrderKey
		: FString();
	SelectedShortcutIndex = FindCustomShortcutIndex(ShortcutOrderItems[NewShortcutOrderIndex]);
	HoveredShortcutIndex = SelectedShortcutIndex;

	CommitOrderOverride(EOrderList::Shortcuts);
	RefreshShortcutItems();
}

FReply SBuildMenuEditorWidget::AddCategory()
{
	if (UBuildMenuSettings* Settings = GetSettings())
	{
		FBuildMenuCategory NewCategory;
		NewCategory.DisplayName = TEXT("New Category");
		NewCategory.Id = FName(*FString::Printf(TEXT("BuildMenuCategory%d"), Settings->Categories.Num() + 1));
		NewCategory.StableId = BuildMenuOrderUtils::NewStableId();
		const FString NewCategoryKey = BuildMenuOrderUtils::MakeCategoryKey(NewCategory, 0);
		Settings->Categories.Insert(MoveTemp(NewCategory), 0);
		SelectedCategoryIndex = 0;
		SelectedCategoryOrderIndex = INDEX_NONE;
		SelectedCategoryOrderKey = NewCategoryKey;
		SelectedEntryIndex = INDEX_NONE;
		if (!Settings->CategoryOrderOverride.IsEmpty())
		{
			Settings->CategoryOrderOverride.Remove(NewCategoryKey);
			Settings->CategoryOrderOverride.Insert(NewCategoryKey, 0);
		}
		SaveSettings();
		RefreshCategoryItems();
		RefreshEntryItems();
	}

	return FReply::Handled();
}

FReply SBuildMenuEditorWidget::DeleteCategory()
{
	DeleteCategoryAt(SelectedCategoryIndex);
	return FReply::Handled();
}

void SBuildMenuEditorWidget::DeleteCategoryAt(int32 CategoryIndex)
{
	if (UBuildMenuSettings* Settings = GetSettings(); Settings && Settings->Categories.IsValidIndex(CategoryIndex))
	{
		const bool bHadCategoryOrderOverride = !Settings->CategoryOrderOverride.IsEmpty();
		Settings->Categories.RemoveAt(CategoryIndex);
		SelectedCategoryIndex = Settings->Categories.IsEmpty() ? INDEX_NONE : FMath::Clamp(CategoryIndex, 0, Settings->Categories.Num() - 1);
		SelectedCategoryOrderIndex = INDEX_NONE;
		SelectedCategoryOrderKey.Reset();
		SelectedEntryIndex = INDEX_NONE;
		HoveredCategoryIndex = INDEX_NONE;
		HoveredEntryIndex = INDEX_NONE;
		SaveSettings();
		RefreshCategoryItems();
		if (bHadCategoryOrderOverride)
		{
			CommitOrderOverride(EOrderList::Categories);
		}
		RefreshEntryItems();
	}
}

void SBuildMenuEditorWidget::MoveCategoryOrderAt(const int32 CategoryOrderIndex, const int32 Direction)
{
	if (!CanMoveCategoryOrder(CategoryOrderIndex, Direction))
	{
		return;
	}

	const int32 NewCategoryOrderIndex = CategoryOrderIndex + Direction;
	FOrderItemPtr MovedCategory = MoveTemp(CategoryOrderItems[CategoryOrderIndex]);
	CategoryOrderItems.RemoveAt(CategoryOrderIndex);
	CategoryOrderItems.Insert(MoveTemp(MovedCategory), NewCategoryOrderIndex);

	SelectedCategoryOrderIndex = NewCategoryOrderIndex;
	SelectedCategoryOrderKey = CategoryOrderItems[NewCategoryOrderIndex].IsValid()
		? CategoryOrderItems[NewCategoryOrderIndex]->OrderKey
		: FString();
	SelectedCategoryIndex = FindCustomCategoryIndex(CategoryOrderItems[NewCategoryOrderIndex]);
	HoveredCategoryIndex = SelectedCategoryIndex;
	HoveredEntryIndex = INDEX_NONE;

	CommitOrderOverride(EOrderList::Categories);
	RefreshCategoryItems();
	RefreshEntryItems();
}

FReply SBuildMenuEditorWidget::AddEntry()
{
	if (FBuildMenuCategory* Category = GetSelectedCategory())
	{
		FBuildMenuEntry& Entry = Category->Entries.AddDefaulted_GetRef();
		Entry.Label = TEXT("New Asset");
		SelectedEntryIndex = Category->Entries.Num() - 1;
		SaveSettings();
		RefreshEntryItems();
	}

	return FReply::Handled();
}

FReply SBuildMenuEditorWidget::DeleteEntry()
{
	DeleteEntryAt(SelectedEntryIndex);
	return FReply::Handled();
}

void SBuildMenuEditorWidget::DeleteEntryAt(int32 EntryIndex)
{
	if (FBuildMenuCategory* Category = GetSelectedCategory(); Category && Category->Entries.IsValidIndex(EntryIndex))
	{
		Category->Entries.RemoveAt(EntryIndex);
		SelectedEntryIndex = Category->Entries.IsEmpty() ? INDEX_NONE : FMath::Clamp(EntryIndex, 0, Category->Entries.Num() - 1);
		HoveredEntryIndex = INDEX_NONE;
		SaveSettings();
		RefreshEntryItems();
	}
}

void SBuildMenuEditorWidget::MoveEntryAt(int32 EntryIndex, int32 Direction)
{
	FBuildMenuCategory* Category = GetSelectedCategory();
	if (!Category || !CanMoveEntry(EntryIndex, Direction))
	{
		return;
	}

	const int32 NewEntryIndex = EntryIndex + Direction;
	FBuildMenuEntry MovedEntry = MoveTemp(Category->Entries[EntryIndex]);
	Category->Entries.RemoveAt(EntryIndex);
	Category->Entries.Insert(MoveTemp(MovedEntry), NewEntryIndex);
	SelectedEntryIndex = NewEntryIndex;
	HoveredEntryIndex = NewEntryIndex;

	SaveSettings();
	RefreshEntryItems();
}

bool SBuildMenuEditorWidget::HasSelectedShortcut() const
{
	return GetSelectedShortcut() != nullptr;
}

bool SBuildMenuEditorWidget::HasSelectedCategory() const
{
	return GetSelectedCategory() != nullptr;
}

bool SBuildMenuEditorWidget::HasSelectedEntry() const
{
	return GetSelectedEntry() != nullptr;
}

int32 SBuildMenuEditorWidget::GetActiveShortcutIndex() const
{
	const UBuildMenuSettings* Settings = GetSettings();
	if (Settings && Settings->Shortcuts.IsValidIndex(HoveredShortcutIndex))
	{
		return HoveredShortcutIndex;
	}

	return SelectedShortcutIndex;
}

int32 SBuildMenuEditorWidget::GetActiveCategoryIndex() const
{
	const UBuildMenuSettings* Settings = GetSettings();
	if (Settings && Settings->Categories.IsValidIndex(HoveredCategoryIndex))
	{
		return HoveredCategoryIndex;
	}

	return SelectedCategoryIndex;
}

int32 SBuildMenuEditorWidget::GetActiveEntryIndex() const
{
	const FBuildMenuCategory* Category = GetSelectedCategory();
	if (Category && Category->Entries.IsValidIndex(HoveredEntryIndex))
	{
		return HoveredEntryIndex;
	}

	return SelectedEntryIndex;
}

bool SBuildMenuEditorWidget::CanMoveCategoryOrder(const int32 CategoryOrderIndex, const int32 Direction) const
{
	return CategoryOrderItems.IsValidIndex(CategoryOrderIndex)
		&& CategoryOrderItems.IsValidIndex(CategoryOrderIndex + Direction);
}

bool SBuildMenuEditorWidget::CanMoveShortcutOrder(const int32 ShortcutOrderIndex, const int32 Direction) const
{
	return ShortcutOrderItems.IsValidIndex(ShortcutOrderIndex)
		&& ShortcutOrderItems.IsValidIndex(ShortcutOrderIndex + Direction);
}

bool SBuildMenuEditorWidget::CanMoveEntry(int32 EntryIndex, int32 Direction) const
{
	const FBuildMenuCategory* Category = GetSelectedCategory();
	return Category && Category->Entries.IsValidIndex(EntryIndex) && Category->Entries.IsValidIndex(EntryIndex + Direction);
}

const UClass* SBuildMenuEditorWidget::GetSelectedEntryAssetClass() const
{
	const FBuildMenuEntry* Entry = GetSelectedEntry();
	return Entry ? LoadEditorWidgetClassFromPath(Entry->AssetClass) : nullptr;
}

FString SBuildMenuEditorWidget::GetSelectedEntryIconPath() const
{
	const FBuildMenuEntry* Entry = GetSelectedEntry();
	return Entry && Entry->Icon.IsValid() ? Entry->Icon.ToString() : FString();
}

void SBuildMenuEditorWidget::OnAssetClassPicked(const UClass* PickedClass)
{
	if (PickedClass && !CanCreateAssetFromClass(const_cast<UClass*>(PickedClass)))
	{
		return;
	}

	if (FBuildMenuEntry* Entry = GetSelectedEntry())
	{
		Entry->AssetClass = PickedClass ? FSoftClassPath(PickedClass) : FSoftClassPath();
		Entry->FactoryClass.Reset();
		if (Entry->Label.IsEmpty() && PickedClass)
		{
			Entry->Label = PickedClass->GetDisplayNameText().ToString();
		}
		SaveSettings();
		RefreshActiveEntryItems();
	}
}

void SBuildMenuEditorWidget::OnIconPicked(const FAssetData& AssetData)
{
	if (FBuildMenuEntry* Entry = GetSelectedEntry())
	{
		Entry->Icon = AssetData.IsValid() ? AssetData.GetSoftObjectPath() : FSoftObjectPath();
		SaveSettings();
	}
}

#undef LOCTEXT_NAMESPACE
