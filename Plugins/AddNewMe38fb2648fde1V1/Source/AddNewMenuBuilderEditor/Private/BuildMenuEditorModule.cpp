// Copyright Shared Orbit 2026. All Rights Reserved.
#include "BuildMenuEditorModule.h"

#include "AssetToolsModule.h"
#include "BuildMenuClassUtils.h"
#include "BuildMenuEngineCompatibility.h"
#include "BuildMenuOrderUtils.h"
#include "BuildMenuSettings.h"
#include "ContentBrowserDataLegacyBridge.h"
#include "ContentBrowserDataMenuContexts.h"
#include "ContentBrowserDataSubsystem.h"
#include "ContentBrowserModule.h"
#include "Engine/Blueprint.h"
#include "Engine/Texture2D.h"
#include "Editor.h"
#include "Factories/BlueprintFactory.h"
#include "Factories/Factory.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Commands/UIAction.h"
#include "IContentBrowserDataModule.h"
#include "Internationalization/Text.h"
#include "IContentBrowserSingleton.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "SBuildMenuEditorWidget.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateIconFinder.h"
#include "Styling/SlateStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "ToolMenu.h"
#include "ToolMenuEntry.h"
#include "ToolMenuMisc.h"
#include "ToolMenuSection.h"
#include "ToolMenus.h"
#include "Types/ISlateMetaData.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "BuildMenuEditor"

namespace
{
	const FName BuildMenuSorterSectionName(TEXT("BuildMenuSorter"));
	const FName BuildMenuDynamicSectionName(TEXT("BuildMenuDynamicCategories"));
	const FName BasicAssetListSectionName(TEXT("ContentBrowserNewBasicAsset"));
	const FName AdvancedAssetSectionName(TEXT("ContentBrowserNewAdvancedAsset"));
	const FName BasicAssetSectionName(TEXT("ContentBrowserNewAsset"));
	const FName AddNewContextMenuName(TEXT("ContentBrowser.AddNewContextMenu"));
	const FName BuildMenuEditorTabName(TEXT("BuildMenuEditor"));
	const FName BuildMenuStyleSetName(TEXT("BuildMenuEditorStyle"));

	TUniquePtr<FSlateStyleSet> BuildMenuStyleSet;
	TSet<FName> RegisteredIconStyleNames;
	TArray<TStrongObjectPtr<UTexture2D>> RegisteredIconTextures;
	TArray<FBuildMenuNativeMenuItem> NativeShortcutMenuItems;
	TArray<FBuildMenuNativeMenuItem> NativeCategoryMenuItems;
	TArray<UFactory*> CachedSortedNewAssetFactories;
	TMap<UClass*, UFactory*> CachedFactoryByAssetClass;
	TMap<FString, TWeakObjectPtr<UClass>> CachedConfiguredAssetClasses;
	TSet<FString> RequestedAsyncLoadPaths;
	TMap<FString, FString> CachedNativeOrderKeys;
	bool bCachedSortedNewAssetFactories = false;
	bool bBuildMenuModuleAlive = false;
	uint32 AsyncLoadGeneration = 0;

	FToolMenuSection& FindOrAddSectionCompat(UToolMenu* Menu, const FName SectionName, const FText& Label)
	{
#if !UE_VERSION_OLDER_THAN(5, 4, 0)
		return Menu->FindOrAddSection(SectionName, Label);
#else
		FToolMenuSection& Section = Menu->FindOrAddSection(SectionName);
		if (!Section.Label.IsSet())
		{
			Section.Label = Label;
		}
		return Section;
#endif
	}

	void RemoveSectionAtCompat(TArray<FToolMenuSection>& Sections, const int32 Index)
	{
#if !UE_VERSION_OLDER_THAN(5, 4, 0)
		Sections.RemoveAt(Index, 1, EAllowShrinking::No);
#else
		Sections.RemoveAt(Index, 1, false);
#endif
	}

	void ApplyLegacyEntryInsertPosition(FToolMenuEntry& Entry)
	{
#if UE_VERSION_OLDER_THAN(5, 7, 0)
		// Legacy ToolMenus has no section-level sorter. Keep configured items
		// together and ahead of native Add New items on that compatibility path.
		Entry.InsertPosition = FToolMenuInsert(NAME_None, EToolMenuInsertType::First);
#else
		(void)Entry;
#endif
	}

	struct FBuildMenuKeyedBlock
	{
		FString OrderKey;
		FToolMenuEntry Block;
	};

	struct FBuildMenuEntrySortKey
	{
		int32 Group = MAX_int32;
		int32 Rank = MAX_int32;
	};


	UClass* ResolveConfiguredAssetClass(const FBuildMenuEntry& Entry);
	UFactory* FindFactoryForAssetClass(UClass* AssetClass);

	UClass* ResolveCachedClassPath(const FSoftClassPath& ClassPath)
	{
		if (!ClassPath.IsValid())
		{
			return nullptr;
		}

		if (UClass* LoadedClass = ClassPath.ResolveClass())
		{
			CachedConfiguredAssetClasses.Add(ClassPath.ToString(), LoadedClass);
			return LoadedClass;
		}

		if (const TWeakObjectPtr<UClass>* CachedClass = CachedConfiguredAssetClasses.Find(ClassPath.ToString()))
		{
			return CachedClass->Get();
		}

		return nullptr;
	}

	const TArray<UFactory*>& GetSortedNewAssetFactories()
	{
		if (!bCachedSortedNewAssetFactories)
		{
			const IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
			CachedSortedNewAssetFactories = AssetTools.GetNewAssetFactories();
			CachedSortedNewAssetFactories.Sort([](const UFactory& Left, const UFactory& Right)
			{
				return Left.GetDisplayName().CompareToCaseIgnored(Right.GetDisplayName()) < 0;
			});
			bCachedSortedNewAssetFactories = true;
		}

		return CachedSortedNewAssetFactories;
	}

	int32 FindReorderableBlockStart(const FToolMenuSection& Section)
	{
		int32 StartIndex = 0;
		while (Section.Blocks.IsValidIndex(StartIndex)
			&& Section.Blocks[StartIndex].Type == EMultiBlockType::Separator)
		{
			++StartIndex;
		}

		return StartIndex;
	}

	int32 FindReorderableBlockEnd(const FToolMenuSection& Section, const int32 StartIndex)
	{
		int32 EndIndex = StartIndex;
		while (Section.Blocks.IsValidIndex(EndIndex)
			&& Section.Blocks[EndIndex].Type != EMultiBlockType::Separator)
		{
			++EndIndex;
		}

		return EndIndex;
	}

	FText FindFactoryDisplayName(const FName AssetTypeName)
	{
		if (AssetTypeName.IsNone())
		{
			return FText::GetEmpty();
		}

		for (UFactory* Factory : GetSortedNewAssetFactories())
		{
			if (Factory && Factory->GetSupportedClass() && Factory->GetSupportedClass()->GetFName() == AssetTypeName)
			{
				return Factory->GetDisplayName();
			}
		}

		return FText::FromName(AssetTypeName);
	}

	TArray<FBuildMenuKeyedBlock> CaptureNativeBlocks(
		UToolMenu* Menu,
		const FToolMenuSection& Section,
		const int32 StartIndex,
		const int32 EndIndex,
		const bool bShortcutSection)
	{
		TArray<FBuildMenuKeyedBlock> Result;
		TArray<FBuildMenuNativeMenuItem>& CachedItems = bShortcutSection
			? NativeShortcutMenuItems
			: NativeCategoryMenuItems;
		CachedItems.Reset();

		TMap<FString, int32> IdentityOccurrences;
		for (int32 BlockIndex = StartIndex; BlockIndex < EndIndex; ++BlockIndex)
		{
			const FToolMenuEntry& Block = Section.Blocks[BlockIndex];
			FText Label = Block.Label.IsSet() ? Block.Label.Get() : FText::GetEmpty();
			FString Identity;

			if (Identity.IsEmpty() && !Block.Name.IsNone())
			{
				Identity = Block.Name.ToString();
			}

			if (Identity.IsEmpty() && !Label.IsEmpty())
			{
				Identity = Label.BuildSourceString();
			}

			if (Identity.IsEmpty())
			{
				Identity = FString::Printf(TEXT("Block%d"), BlockIndex - StartIndex);
			}

			if (Label.IsEmpty())
			{
				Label = FText::FromString(Identity);
			}

			int32& Occurrence = IdentityOccurrences.FindOrAdd(Identity);
			const FString OrderKey = bShortcutSection
				? BuildMenuOrderUtils::MakeNativeShortcutKey(Identity, Occurrence)
				: BuildMenuOrderUtils::MakeNativeCategoryKey(Identity, Occurrence);
			++Occurrence;

			Result.Add({OrderKey, Block});
			CachedItems.Add({OrderKey, Label});
		}

		return Result;
	}

	void ApplyBlockOrder(
		FToolMenuSection& Section,
		const int32 StartIndex,
		const int32 EndIndex,
		const TArray<FBuildMenuKeyedBlock>& NativeBlocks,
		const TArray<FBuildMenuKeyedBlock>& CustomBlocks,
		const TArray<FString>& OrderOverride)
	{
		TArray<FBuildMenuKeyedBlock> OrderedBlocks;
		TSet<FString> AddedKeys;

		const auto AppendBlock = [&OrderedBlocks, &AddedKeys](const FBuildMenuKeyedBlock& Block)
		{
			if (!AddedKeys.Contains(Block.OrderKey))
			{
				OrderedBlocks.Add(Block);
				AddedKeys.Add(Block.OrderKey);
			}
		};

		if (!OrderOverride.IsEmpty())
		{
			TMap<FString, const FBuildMenuKeyedBlock*> BlocksByKey;
			for (const FBuildMenuKeyedBlock& Block : NativeBlocks)
			{
				BlocksByKey.Add(Block.OrderKey, &Block);
			}
			for (const FBuildMenuKeyedBlock& Block : CustomBlocks)
			{
				BlocksByKey.Add(Block.OrderKey, &Block);
			}

			for (const FString& OrderKey : OrderOverride)
			{
				if (const FBuildMenuKeyedBlock* const* FoundBlock = BlocksByKey.Find(OrderKey))
				{
					AppendBlock(**FoundBlock);
				}
			}

			for (const FBuildMenuKeyedBlock& Block : NativeBlocks)
			{
				AppendBlock(Block);
			}
			for (const FBuildMenuKeyedBlock& Block : CustomBlocks)
			{
				AppendBlock(Block);
			}
		}
		else
		{
			for (const FBuildMenuKeyedBlock& Block : CustomBlocks)
			{
				AppendBlock(Block);
			}
			for (const FBuildMenuKeyedBlock& Block : NativeBlocks)
			{
				AppendBlock(Block);
			}
		}

		if (EndIndex > StartIndex)
		{
			Section.Blocks.RemoveAt(StartIndex, EndIndex - StartIndex);
		}

		for (int32 OrderedIndex = 0; OrderedIndex < OrderedBlocks.Num(); ++OrderedIndex)
		{
			Section.Blocks.Insert(OrderedBlocks[OrderedIndex].Block, StartIndex + OrderedIndex);
		}
	}

	class SBuildMenuShortcutEntry : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SBuildMenuShortcutEntry)
			: _AssetClass(nullptr)
			, _UseCustomIcon(false)
		{}
			SLATE_ARGUMENT(FText, Label)
			SLATE_ARGUMENT(FText, ToolTipText)
			SLATE_ARGUMENT(FSlateIcon, Icon)
			SLATE_ARGUMENT(UClass*, AssetClass)
			SLATE_ARGUMENT(bool, UseCustomIcon)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			constexpr float IconContainerSize = 24.0f;
			constexpr float IconSize = 16.0f;
			constexpr float VerticalEntryPadding = 4.0f;
			constexpr float DefaultMenuIconSize = 14.0f;
			constexpr float VerticalPaddingAdjustment =
				((IconContainerSize - DefaultMenuIconSize) / 2.0f) - VerticalEntryPadding;

			TSharedRef<SWidget> IconWidget = SNullWidget::NullWidget;
			if (InArgs._UseCustomIcon || InArgs._AssetClass)
			{
				IconWidget =
					SNew(SBox)
					.WidthOverride(IconContainerSize)
					.HeightOverride(IconContainerSize)
					[
						SNew(SOverlay)

						+ SOverlay::Slot()
						[
							SNew(SBorder)
							.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
							.BorderBackgroundColor(FSlateColor(FStyleColors::Background))
							.Padding(2.0f)
							.HAlign(HAlign_Center)
							.VAlign(VAlign_Center)
							[
								SNew(SImage)
								.DesiredSizeOverride(FVector2D(IconSize, IconSize))
								.Image(InArgs._Icon.GetIcon())
							]
						]
					];
			}

			ChildSlot
			.Padding(FMargin(0.0f, -VerticalPaddingAdjustment))
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(FMargin(2.0f, 0.0f, 3.0f, 0.0f))
				[
					IconWidget
				]

				+ SHorizontalBox::Slot()
				.VAlign(VAlign_Center)
				.Padding(FMargin(4.0f, 0.0f, 6.0f, 0.0f))
				[
					SNew(STextBlock)
					.Font(FAppStyle::GetFontStyle("LevelViewportContextMenu.AssetLabel.Text.Font"))
					.Text(InArgs._Label)
				]
			];

			SetToolTipText(InArgs._ToolTipText);
		}
	};

	FName MakeStableMenuName(const FString& Prefix, const FString& Source, const int32 Index)
	{
		FString Sanitized;
		Sanitized.Reserve(Source.Len());

		for (const TCHAR Character : Source)
		{
			Sanitized.AppendChar(FChar::IsAlnum(Character) ? Character : TEXT('_'));
		}

		if (Sanitized.IsEmpty())
		{
			Sanitized = FString::FromInt(Index);
		}

		return FName(*FString::Printf(TEXT("%s_%s_%d"), *Prefix, *Sanitized, Index));
	}

	FName MakeShortcutMenuName(const FBuildMenuEntry& Shortcut, const int32 Index)
	{
		const FString StableNameSource = Shortcut.StableId.IsEmpty() ? Shortcut.Label : Shortcut.StableId;
		return MakeStableMenuName(TEXT("BuildMenuShortcut"), StableNameSource, Index);
	}

	FName MakeCategoryMenuName(const FBuildMenuCategory& Category, const int32 Index)
	{
		const FString CategoryNameSource = Category.StableId.IsEmpty()
			? (Category.Id.IsNone() ? Category.DisplayName : Category.Id.ToString())
			: Category.StableId;
		return MakeStableMenuName(TEXT("BuildMenuCategory"), CategoryNameSource, Index);
	}

	FText TextOrDefault(const FString& Value, const FText& DefaultText)
	{
		return Value.IsEmpty() ? DefaultText : FText::FromString(Value);
	}

	TArray<FBuildMenuCategory> GetConfiguredCategories()
	{
		return GetDefault<UBuildMenuSettings>()->Categories;
	}

	TArray<FBuildMenuEntry> GetConfiguredShortcuts()
	{
		return GetDefault<UBuildMenuSettings>()->Shortcuts;
	}

	TSharedRef<SWidget> MakeCategoryLabelWidget(const FText& Label)
	{
		return SNew(STextBlock)
			.Text(Label)
			.ColorAndOpacity(FSlateColor(FLinearColor(0.72f, 0.86f, 1.0f)));
	}

	TArray<FBuildMenuEntry> GetConfiguredEntries(const FBuildMenuCategory& Category)
	{
		return Category.Entries;
	}

	FString ResolvePackagePath(const UContentBrowserDataMenuContext_AddNewMenu* AddNewContext)
	{
		if (AddNewContext)
		{
			UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem();
			for (const FName& SelectedPath : AddNewContext->SelectedPaths)
			{
				if (ContentBrowserData)
				{
					FName ConvertedPath;
					if (ContentBrowserData->TryConvertVirtualPath(SelectedPath, ConvertedPath) == EContentBrowserPathType::Internal)
					{
						const FString PackagePath = ConvertedPath.ToString();
						if (FPackageName::IsValidPath(PackagePath))
						{
							return PackagePath;
						}
					}
				}

				const FString PackagePath = SelectedPath.ToString();
				if (FPackageName::IsValidPath(PackagePath))
				{
					return PackagePath;
				}
			}
		}

		return TEXT("/Game");
	}

	UClass* LoadClassFromPath(const FSoftClassPath& ClassPath)
	{
		return ClassPath.IsValid() ? ClassPath.TryLoadClass<UObject>() : nullptr;
	}

	UClass* ResolveLegacyFactoryAssetClass(const FBuildMenuEntry& Entry)
	{
		UClass* FactoryClass = LoadClassFromPath(Entry.FactoryClass);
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

	UClass* ResolveConfiguredAssetClass(const FBuildMenuEntry& Entry)
	{
		if (UClass* AssetClass = LoadClassFromPath(Entry.AssetClass))
		{
			return AssetClass;
		}

		return ResolveLegacyFactoryAssetClass(Entry);
	}

	UClass* ResolveCachedConfiguredAssetClass(const FBuildMenuEntry& Entry)
	{
		if (UClass* AssetClass = ResolveCachedClassPath(Entry.AssetClass))
		{
			return AssetClass;
		}

		if (UClass* FactoryClass = ResolveCachedClassPath(Entry.FactoryClass))
		{
			UFactory* FactoryDefaultObject = Cast<UFactory>(FactoryClass->GetDefaultObject());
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

		return nullptr;
	}

	void RequestAsyncClassPath(const FSoftClassPath& ClassPath)
	{
		if (!bBuildMenuModuleAlive || !ClassPath.IsValid())
		{
			return;
		}

		const FString PathString = ClassPath.ToString();
		if (UClass* LoadedClass = ClassPath.ResolveClass())
		{
			CachedConfiguredAssetClasses.Add(PathString, LoadedClass);
			return;
		}

		if (RequestedAsyncLoadPaths.Contains(PathString))
		{
			return;
		}

		// A bad config path must not turn project startup or menu opening into a package load warning.
		// Native script classes have no package file; all other class paths must point to an existing package.
		if (!PathString.StartsWith(TEXT("/Script/"))
			&& !FPackageName::DoesPackageExist(ClassPath.GetLongPackageName()))
		{
			RequestedAsyncLoadPaths.Add(PathString);
			return;
		}

		RequestedAsyncLoadPaths.Add(PathString);
		const uint32 LoadGeneration = AsyncLoadGeneration;
		BuildMenuEngineCompatibility::RequestAsyncSoftObjectPath(ClassPath,
			[PathString, LoadGeneration](UObject* LoadedObject)
			{
				if (!bBuildMenuModuleAlive || LoadGeneration != AsyncLoadGeneration)
				{
					return;
				}

				if (UClass* LoadedClass = Cast<UClass>(LoadedObject))
				{
					CachedConfiguredAssetClasses.Add(PathString, LoadedClass);
				}
			});
	}

	bool FactorySupportsAssetClass(UFactory* Factory, UClass* AssetClass)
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

	UFactory* FindFactoryForAssetClass(UClass* AssetClass)
	{
		if (!AssetClass)
		{
			return nullptr;
		}

		if (UFactory** CachedFactory = CachedFactoryByAssetClass.Find(AssetClass))
		{
			return *CachedFactory;
		}

		UFactory* BestFactory = nullptr;
		UClass* BestSupportedClass = nullptr;
		for (UFactory* Factory : GetSortedNewAssetFactories())
		{
			if (!FactorySupportsAssetClass(Factory, AssetClass))
			{
				continue;
			}

			UClass* SupportedClass = Factory->GetSupportedClass();
			if (SupportedClass == AssetClass)
			{
				CachedFactoryByAssetClass.Add(AssetClass, Factory);
				return Factory;
			}

			if (!BestFactory || (SupportedClass && BestSupportedClass && SupportedClass->IsChildOf(BestSupportedClass)))
			{
				BestFactory = Factory;
				BestSupportedClass = SupportedClass;
			}
		}

		CachedFactoryByAssetClass.Add(AssetClass, BestFactory);
		return BestFactory;
	}

	FName MakeIconStyleName(const FSoftObjectPath& IconPath)
	{
		FString Sanitized = IconPath.ToString();
		for (TCHAR& Character : Sanitized)
		{
			if (!FChar::IsAlnum(Character))
			{
				Character = TEXT('_');
			}
		}

		return FName(*FString::Printf(TEXT("BuildMenu.Icon.%s"), *Sanitized));
	}

	FSlateIcon RegisterCustomIconTexture(const FSoftObjectPath& IconPath, UTexture2D* IconTexture)
	{
		if (!BuildMenuStyleSet || !IconPath.IsValid() || !IconTexture)
		{
			return FSlateIcon();
		}

		const FName StyleName = MakeIconStyleName(IconPath);
		if (RegisteredIconStyleNames.Contains(StyleName))
		{
			return FSlateIcon(BuildMenuStyleSet->GetStyleSetName(), StyleName);
		}

		FSlateBrush* Brush = new FSlateBrush();
		Brush->DrawAs = ESlateBrushDrawType::Image;
		Brush->ImageType = ESlateBrushImageType::FullColor;
		Brush->SetImageSize(FVector2D(16.0f, 16.0f));
		Brush->SetResourceObject(IconTexture);

		BuildMenuStyleSet->Set(StyleName, Brush);
		RegisteredIconStyleNames.Add(StyleName);
		RegisteredIconTextures.Emplace(IconTexture);

		return FSlateIcon(BuildMenuStyleSet->GetStyleSetName(), StyleName);
	}

	FSlateIcon GetCustomIcon(const FBuildMenuEntry& Entry)
	{
		if (!BuildMenuStyleSet || !Entry.Icon.IsValid())
		{
			return FSlateIcon();
		}

		const FName StyleName = MakeIconStyleName(Entry.Icon);
		if (RegisteredIconStyleNames.Contains(StyleName))
		{
			return FSlateIcon(BuildMenuStyleSet->GetStyleSetName(), StyleName);
		}

		// Menu construction must never synchronously load a configured icon.
		return RegisterCustomIconTexture(Entry.Icon, Cast<UTexture2D>(Entry.Icon.ResolveObject()));
	}

	void RequestAsyncIconPath(const FSoftObjectPath& IconPath)
	{
		if (!bBuildMenuModuleAlive || !IconPath.IsValid())
		{
			return;
		}

		if (UTexture2D* LoadedTexture = Cast<UTexture2D>(IconPath.ResolveObject()))
		{
			RegisterCustomIconTexture(IconPath, LoadedTexture);
			return;
		}

		const FString PathString = IconPath.ToString();
		if (RequestedAsyncLoadPaths.Contains(PathString))
		{
			return;
		}

		if (!FPackageName::DoesPackageExist(IconPath.GetLongPackageName()))
		{
			RequestedAsyncLoadPaths.Add(PathString);
			return;
		}

		RequestedAsyncLoadPaths.Add(PathString);
		const uint32 LoadGeneration = AsyncLoadGeneration;
		BuildMenuEngineCompatibility::RequestAsyncSoftObjectPath(IconPath,
			[IconPath, LoadGeneration](UObject* LoadedObject)
			{
				if (!bBuildMenuModuleAlive || LoadGeneration != AsyncLoadGeneration)
				{
					return;
				}

				RegisterCustomIconTexture(IconPath, Cast<UTexture2D>(LoadedObject));
			});
	}

	void RequestAsyncEntryAssets(const FBuildMenuEntry& Entry)
	{
		if (Entry.AssetClass.IsValid())
		{
			RequestAsyncClassPath(Entry.AssetClass);
		}
		else if (Entry.FactoryClass.IsValid())
		{
			RequestAsyncClassPath(Entry.FactoryClass);
		}

		if (Entry.Icon.IsValid())
		{
			RequestAsyncIconPath(Entry.Icon);
		}
	}

	void PreloadConfiguredAssets()
	{
		const UBuildMenuSettings* Settings = GetDefault<UBuildMenuSettings>();
		if (!Settings)
		{
			return;
		}

		for (const FBuildMenuEntry& Shortcut : Settings->Shortcuts)
		{
			RequestAsyncEntryAssets(Shortcut);
		}

		for (const FBuildMenuCategory& Category : Settings->Categories)
		{
			for (const FBuildMenuEntry& Entry : Category.Entries)
			{
				RequestAsyncEntryAssets(Entry);
			}
		}

	}

	FSlateIcon GetEntryIcon(const FBuildMenuEntry& Entry, UClass* AssetClass)
	{
		const FSlateIcon CustomIcon = GetCustomIcon(Entry);
		if (CustomIcon.IsSet())
		{
			return CustomIcon;
		}

		if (AssetClass)
		{
			return FSlateIconFinder::FindIconForClass(AssetClass);
		}

		return FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("ClassIcon.Object"));
	}

	FText GetSafeAssetClassDisplayName(UClass* AssetClass, const FText& DefaultText)
	{
		if (!AssetClass)
		{
			return DefaultText;
		}

		const FText DisplayName = AssetClass->GetDisplayNameText();
		return DisplayName.IsEmpty() ? DefaultText : DisplayName;
	}

	FString MakeDefaultAssetName(const FBuildMenuEntry& Entry, UClass* AssetClass)
	{
		FString SourceName = Entry.Label;
		if (SourceName.IsEmpty() && AssetClass)
		{
			SourceName = AssetClass->GetDisplayNameText().ToString();
		}

		if (SourceName.IsEmpty())
		{
			SourceName = TEXT("Asset");
		}

		return TEXT("New") + SourceName;
	}

	FText GetSafeFactoryToolTip(const FString& ConfiguredToolTip)
	{
		return TextOrDefault(ConfiguredToolTip, LOCTEXT("BuildMenuEntryTooltip", "Create a configured asset."));
	}

	bool CanCreateCachedConfiguredAsset(const FBuildMenuEntry Entry)
	{
		UClass* AssetClass = ResolveCachedConfiguredAssetClass(Entry);
		return AssetClass
			&& BuildMenuClassUtils::IsPersistentlyReferenceableClass(AssetClass)
			&& !AssetClass->HasAnyClassFlags(CLASS_Abstract);
	}

	bool TryGetCustomShortcutOrderKey(const FName EntryName, const UBuildMenuSettings* Settings, FString& OutOrderKey, int32& OutIndex)
	{
		if (!Settings || EntryName.IsNone())
		{
			return false;
		}

		for (int32 ShortcutIndex = 0; ShortcutIndex < Settings->Shortcuts.Num(); ++ShortcutIndex)
		{
			const FBuildMenuEntry& Shortcut = Settings->Shortcuts[ShortcutIndex];
			if (MakeShortcutMenuName(Shortcut, ShortcutIndex) == EntryName)
			{
				OutOrderKey = BuildMenuOrderUtils::MakeShortcutKey(Shortcut, ShortcutIndex);
				OutIndex = ShortcutIndex;
				return true;
			}
		}

		return false;
	}

	bool TryGetCustomCategoryOrderKey(const FName EntryName, const UBuildMenuSettings* Settings, FString& OutOrderKey, int32& OutIndex)
	{
		if (!Settings || EntryName.IsNone())
		{
			return false;
		}

		for (int32 CategoryIndex = 0; CategoryIndex < Settings->Categories.Num(); ++CategoryIndex)
		{
			const FBuildMenuCategory& Category = Settings->Categories[CategoryIndex];
			if (MakeCategoryMenuName(Category, CategoryIndex) == EntryName)
			{
				OutOrderKey = BuildMenuOrderUtils::MakeCategoryKey(Category, CategoryIndex);
				OutIndex = CategoryIndex;
				return true;
			}
		}

		return false;
	}

	FString MakeNativeOrderKeyFromMenuEntry(const FToolMenuEntry& Entry, const FToolMenuContext& Context, const bool bShortcutSection)
	{
		FText Label = Entry.Label.IsSet() ? Entry.Label.Get() : FText::GetEmpty();
		const bool bCanUseCacheKey = !Entry.Name.IsNone() || !Label.IsEmpty();
		const FString CacheKey = bCanUseCacheKey
			? FString::Printf(
				TEXT("%d|%d|%s|%s"),
				bShortcutSection ? 1 : 0,
				static_cast<int32>(Entry.Type),
				*Entry.Name.ToString(),
				*Label.BuildSourceString())
			: FString();
		if (bCanUseCacheKey)
		{
			if (const FString* CachedOrderKey = CachedNativeOrderKeys.Find(CacheKey))
			{
				return *CachedOrderKey;
			}
		}

		FString Identity;

		if (Identity.IsEmpty() && !Entry.Name.IsNone())
		{
			Identity = Entry.Name.ToString();
		}

		if (Identity.IsEmpty() && !Label.IsEmpty())
		{
			Identity = Label.BuildSourceString();
		}

		// UE's basic Add New entries are custom widgets with no Name or Label.
		// ContentBrowserAssetDataSource tags those widgets with the supported asset
		// class, which is the same identity used by the native order list.
		if (Identity.IsEmpty() && bShortcutSection && Entry.MakeCustomWidget.IsBound())
		{
			const FToolMenuCustomWidgetContext CustomWidgetContext;
			const TSharedRef<SWidget> Widget = Entry.MakeCustomWidget.Execute(Context, CustomWidgetContext);
			if (const TSharedPtr<FTagMetaData> TagMetaData = Widget->GetMetaData<FTagMetaData>(); TagMetaData.IsValid() && !TagMetaData->Tag.IsNone())
			{
				Identity = TagMetaData->Tag.ToString();
			}
		}

		if (Identity.IsEmpty())
		{
			return FString();
		}

		const FString OrderKey = bShortcutSection
			? BuildMenuOrderUtils::MakeNativeShortcutKey(Identity, 0)
			: BuildMenuOrderUtils::MakeNativeCategoryKey(Identity, 0);
		if (bCanUseCacheKey)
		{
			CachedNativeOrderKeys.Add(CacheKey, OrderKey);
		}

		return OrderKey;
	}

	FBuildMenuEntrySortKey MakeMenuEntrySortKey(
		const FToolMenuEntry& Entry,
		const FToolMenuContext& Context,
		const bool bShortcutSection)
	{
		if (Entry.Type == EMultiBlockType::Separator || Entry.Type == EMultiBlockType::Heading)
		{
			return {MIN_int32, 0};
		}

		const UBuildMenuSettings* Settings = GetDefault<UBuildMenuSettings>();
		if (!Settings)
		{
			return {};
		}

		FString OrderKey;
		int32 CustomIndex = INDEX_NONE;
		const bool bCustom = bShortcutSection
			? TryGetCustomShortcutOrderKey(Entry.Name, Settings, OrderKey, CustomIndex)
			: TryGetCustomCategoryOrderKey(Entry.Name, Settings, OrderKey, CustomIndex);
		if (!bCustom)
		{
			OrderKey = MakeNativeOrderKeyFromMenuEntry(Entry, Context, bShortcutSection);
		}

		const TArray<FString>& OrderOverride = bShortcutSection
			? Settings->ShortcutOrderOverride
			: Settings->CategoryOrderOverride;

		if (!OrderOverride.IsEmpty())
		{
			const int32 OverrideRank = OrderOverride.Find(OrderKey);
			if (OverrideRank != INDEX_NONE)
			{
				return {0, OverrideRank};
			}

			return bCustom
				? FBuildMenuEntrySortKey{2, CustomIndex == INDEX_NONE ? MAX_int32 : CustomIndex}
				: FBuildMenuEntrySortKey{1, 0};
		}

		return bCustom
			? FBuildMenuEntrySortKey{0, CustomIndex == INDEX_NONE ? MAX_int32 : CustomIndex}
			: FBuildMenuEntrySortKey{1, 0};
	}

	bool CompareMenuEntries(const FToolMenuEntry& Left, const FToolMenuEntry& Right, const FToolMenuContext& Context, const bool bShortcutSection)
	{
		const FBuildMenuEntrySortKey LeftKey = MakeMenuEntrySortKey(Left, Context, bShortcutSection);
		const FBuildMenuEntrySortKey RightKey = MakeMenuEntrySortKey(Right, Context, bShortcutSection);
		if (LeftKey.Group != RightKey.Group)
		{
			return LeftKey.Group < RightKey.Group;
		}

		if (LeftKey.Rank != RightKey.Rank)
		{
			return LeftKey.Rank < RightKey.Rank;
		}

		return false;
	}

	bool CompareShortcutMenuEntries(const FToolMenuEntry& Left, const FToolMenuEntry& Right, const FToolMenuContext& Context)
	{
		return CompareMenuEntries(Left, Right, Context, true);
	}

	bool CompareCategoryMenuEntries(const FToolMenuEntry& Left, const FToolMenuEntry& Right, const FToolMenuContext& Context)
	{
		return CompareMenuEntries(Left, Right, Context, false);
	}

	void PopulateSorterSections(UToolMenu* Menu)
	{
		FToolMenuSection& ShortcutSection = Menu->AddSection(BasicAssetListSectionName, FText::GetEmpty(), FToolMenuInsert(BasicAssetSectionName, EToolMenuInsertType::After));
		(void)ShortcutSection;
#if !UE_VERSION_OLDER_THAN(5, 7, 0)
		ShortcutSection.Sorter = FToolMenuSectionSorter::CreateStatic(&CompareShortcutMenuEntries);
#endif

		FToolMenuSection& CategorySection = Menu->AddSection(AdvancedAssetSectionName, FText::GetEmpty(), FToolMenuInsert(BasicAssetListSectionName, EToolMenuInsertType::After));
#if !UE_VERSION_OLDER_THAN(5, 7, 0)
		CategorySection.Sorter = FToolMenuSectionSorter::CreateStatic(&CompareCategoryMenuEntries);
#endif
	}

	void EnsureNativeShortcutMenuItems()
	{
		if (!NativeShortcutMenuItems.IsEmpty())
		{
			return;
		}

		TArray<UFactory*> Factories;
		for (UFactory* Factory : GetSortedNewAssetFactories())
		{
			if (Factory
				&& Factory->CanCreateNew()
				&& Factory->ShouldShowInNewMenu()
				&& (Factory->GetMenuCategories() & EAssetTypeCategories::Basic))
			{
				Factories.Add(Factory);
			}
		}

		TMap<FString, int32> IdentityOccurrences;
		for (UFactory* Factory : Factories)
		{
			const FText Label = Factory->GetDisplayName();
			const FString Identity = Factory->GetSupportedClass()
				? Factory->GetSupportedClass()->GetFName().ToString()
				: Label.BuildSourceString();
			int32& Occurrence = IdentityOccurrences.FindOrAdd(Identity);
			NativeShortcutMenuItems.Add({
				BuildMenuOrderUtils::MakeNativeShortcutKey(Identity, Occurrence),
				Label
			});
			++Occurrence;
		}
	}

	void EnsureNativeCategoryMenuItems()
	{
		if (!NativeCategoryMenuItems.IsEmpty())
		{
			return;
		}

		IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
		TArray<FAdvancedAssetCategory> AdvancedAssetCategories;
		AssetTools.GetAllAdvancedAssetCategories(AdvancedAssetCategories);
		AdvancedAssetCategories.Sort([](const FAdvancedAssetCategory& A, const FAdvancedAssetCategory& B)
		{
			return A.CategoryName.CompareToCaseIgnored(B.CategoryName) < 0;
		});

		TMap<FString, int32> IdentityOccurrences;
		const TArray<UFactory*>& NewAssetFactories = GetSortedNewAssetFactories();
		for (const FAdvancedAssetCategory& AdvancedAssetCategory : AdvancedAssetCategories)
		{
			bool bHasFactory = false;
			for (UFactory* Factory : NewAssetFactories)
			{
				if (Factory
					&& Factory->CanCreateNew()
					&& Factory->ShouldShowInNewMenu()
					&& (Factory->GetMenuCategories() & AdvancedAssetCategory.CategoryType))
				{
					bHasFactory = true;
					break;
				}
			}

			if (!bHasFactory)
			{
				continue;
			}

			const FString Identity = AdvancedAssetCategory.CategoryName.BuildSourceString();
			int32& Occurrence = IdentityOccurrences.FindOrAdd(Identity);
			NativeCategoryMenuItems.Add({
				BuildMenuOrderUtils::MakeNativeCategoryKey(Identity, Occurrence),
				AdvancedAssetCategory.CategoryName
			});
			++Occurrence;
		}
	}

	void RegisterBuildMenuStyle()
	{
		if (!BuildMenuStyleSet)
		{
			BuildMenuStyleSet = MakeUnique<FSlateStyleSet>(BuildMenuStyleSetName);
			FSlateStyleRegistry::RegisterSlateStyle(*BuildMenuStyleSet);
		}
	}

	void UnregisterBuildMenuStyle()
	{
		RegisteredIconTextures.Reset();
		RegisteredIconStyleNames.Reset();

		if (BuildMenuStyleSet)
		{
			FSlateStyleRegistry::UnRegisterSlateStyle(*BuildMenuStyleSet);
			BuildMenuStyleSet.Reset();
		}
	}

	void AddOpenEditorEntry(UToolMenu* Menu)
	{
		FToolMenuSection& Section = FindOrAddSectionCompat(Menu, BasicAssetSectionName, FText::GetEmpty());
		FToolMenuEntry& Entry = Section.AddMenuEntry(
			TEXT("BuildMenuOpenEditor"),
			LOCTEXT("OpenBuildMenuEditor", "Add New Menu Builder"),
			LOCTEXT("OpenBuildMenuEditorTooltip", "Customize the Content Browser Add New menu."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Edit")),
			FUIAction(FExecuteAction::CreateStatic(&FBuildMenuEditorModule::OpenEditor))
		);
		Entry.InsertPosition = FToolMenuInsert(TEXT("NewFolder"), EToolMenuInsertType::After);
	}
}

void FBuildMenuEditorModule::StartupModule()
{
	bBuildMenuModuleAlive = true;
	++AsyncLoadGeneration;
	CachedConfiguredAssetClasses.Reset();
	RequestedAsyncLoadPaths.Reset();

	RegisterBuildMenuStyle();
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(BuildMenuEditorTabName, FOnSpawnTab::CreateRaw(this, &FBuildMenuEditorModule::SpawnEditorTab))
		.SetDisplayName(LOCTEXT("BuildMenuEditorTabTitle", "Add New Menu Builder"))
		.SetTooltipText(LOCTEXT("BuildMenuEditorTabTooltip", "Customize the Content Browser Add New menu."))
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Edit")));

	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FBuildMenuEditorModule::RegisterMenus));
	PreloadConfiguredAssets();
}

void FBuildMenuEditorModule::ShutdownModule()
{
	bBuildMenuModuleAlive = false;
	++AsyncLoadGeneration;
	CachedConfiguredAssetClasses.Reset();
	RequestedAsyncLoadPaths.Reset();

	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(BuildMenuEditorTabName);
	UnregisterBuildMenuStyle();

	if (UToolMenus* ToolMenus = UToolMenus::TryGet())
	{
		ToolMenus->UnregisterOwner(this);
		UToolMenus::UnRegisterStartupCallback(this);
	}
}

void FBuildMenuEditorModule::RegisterMenus()
{
	FToolMenuOwnerScoped OwnerScoped(this);

	UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(AddNewContextMenuName);
	Menu->AddDynamicSection(
		BuildMenuSorterSectionName,
		FNewToolMenuDelegate::CreateStatic(&PopulateSorterSections),
		FToolMenuInsert(NAME_None, EToolMenuInsertType::First)
	);
	const int32 SorterSectionIndex = Menu->Sections.IndexOfByPredicate([](const FToolMenuSection& Section)
	{
		return Section.Name == BuildMenuSorterSectionName;
	});
	if (SorterSectionIndex > 0)
	{
		FToolMenuSection SorterSection = MoveTemp(Menu->Sections[SorterSectionIndex]);
		RemoveSectionAtCompat(Menu->Sections, SorterSectionIndex);
		Menu->Sections.Insert(MoveTemp(SorterSection), 0);
	}

	Menu->AddDynamicSection(
		BuildMenuDynamicSectionName,
		FNewToolMenuDelegate::CreateStatic(&FBuildMenuEditorModule::PopulateContentBrowserMenu),
		FToolMenuInsert(
			#if !UE_VERSION_OLDER_THAN(5, 7, 0)
				NAME_None, EToolMenuInsertType::Last
			#else
				BasicAssetListSectionName, EToolMenuInsertType::After
			#endif
		)
	);
}

TSharedRef<SDockTab> FBuildMenuEditorModule::SpawnEditorTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		.Label(LOCTEXT("BuildMenuEditorTabLabel", "Add New Menu Builder"))
		[
			SNew(SBuildMenuEditorWidget)
		];
}

void FBuildMenuEditorModule::PopulateContentBrowserMenu(UToolMenu* Menu)
{
	AddOpenEditorEntry(Menu);

	const UContentBrowserDataMenuContext_AddNewMenu* AddNewContext = Menu->FindContext<UContentBrowserDataMenuContext_AddNewMenu>();
	if (AddNewContext && (!AddNewContext->bCanBeModified || !AddNewContext->bContainsValidPackagePath))
	{
		return;
	}

	FToolMenuSection& ShortcutSection = FindOrAddSectionCompat(Menu, BasicAssetListSectionName, FText::GetEmpty());
	FToolMenuSection& CategorySection = FindOrAddSectionCompat(Menu, AdvancedAssetSectionName, FText::GetEmpty());
	const TArray<FBuildMenuEntry> Shortcuts = GetConfiguredShortcuts();
	const TArray<FBuildMenuCategory> Categories = GetConfiguredCategories();
	const FString PackagePath = ResolvePackagePath(AddNewContext);
	const UContentBrowserDataMenuContext_AddNewMenu::FOnBeginItemCreation OnBeginItemCreation = AddNewContext
		? AddNewContext->OnBeginItemCreation
		: UContentBrowserDataMenuContext_AddNewMenu::FOnBeginItemCreation();

	for (int32 ShortcutIndex = 0; ShortcutIndex < Shortcuts.Num(); ++ShortcutIndex)
	{
		const FBuildMenuEntry& Shortcut = Shortcuts[ShortcutIndex];
		RequestAsyncEntryAssets(Shortcut);
		UClass* AssetClass = ResolveCachedConfiguredAssetClass(Shortcut);

		const FName EntryName = MakeShortcutMenuName(Shortcut, ShortcutIndex);
		const FText Label = TextOrDefault(Shortcut.Label, GetSafeAssetClassDisplayName(AssetClass, LOCTEXT("BuildMenuUnnamedShortcut", "Create Asset")));
		const FText ToolTip = GetSafeFactoryToolTip(Shortcut.ToolTip);
		const FSlateIcon CustomIcon = GetCustomIcon(Shortcut);
		const bool bUseCustomIcon = CustomIcon.IsSet();
		const FSlateIcon EntryIcon = bUseCustomIcon ? CustomIcon : GetEntryIcon(Shortcut, AssetClass);
		FToolMenuEntry ShortcutMenuEntry = FToolMenuEntry::InitMenuEntry(
			EntryName,
			FUIAction(
				FExecuteAction::CreateStatic(&FBuildMenuEditorModule::ExecuteCreateAsset, Shortcut, PackagePath, OnBeginItemCreation),
				FCanExecuteAction::CreateStatic(&CanCreateCachedConfiguredAsset, Shortcut)),
			SNew(SBuildMenuShortcutEntry)
			.Label(Label)
			.ToolTipText(ToolTip)
			.Icon(EntryIcon)
			.AssetClass(AssetClass)
			.UseCustomIcon(bUseCustomIcon)
		);
		ApplyLegacyEntryInsertPosition(ShortcutMenuEntry);
		ShortcutSection.Blocks.Add(MoveTemp(ShortcutMenuEntry));
	}

	for (int32 CategoryIndex = 0; CategoryIndex < Categories.Num(); ++CategoryIndex)
	{
		const FBuildMenuCategory& Category = Categories[CategoryIndex];
		const FName MenuName = MakeCategoryMenuName(Category, CategoryIndex);
		const FText Label = TextOrDefault(Category.DisplayName, FText::FromName(Category.Id));
		const FText ToolTip = TextOrDefault(Category.ToolTip, FText::Format(LOCTEXT("BuildMenuCategoryTooltip", "Create assets from {0}."), Label));

		FToolMenuEntry CategoryMenuEntry = FToolMenuEntry::InitSubMenu(
			MenuName,
			FUIAction(),
			MakeCategoryLabelWidget(Label),
			FNewToolMenuDelegate::CreateStatic(&FBuildMenuEditorModule::PopulateCategorySubMenu, Category, PackagePath, OnBeginItemCreation)
		);
		CategoryMenuEntry.Label = Label;
		CategoryMenuEntry.ToolTip = ToolTip;
		ApplyLegacyEntryInsertPosition(CategoryMenuEntry);
	#if !UE_VERSION_OLDER_THAN(5, 7, 0)
		CategoryMenuEntry.SubMenuData.Style.StyleName = TEXT("ContentBrowser.AddNewMenu");
	#endif
		CategorySection.Blocks.Add(MoveTemp(CategoryMenuEntry));
	}
}
void FBuildMenuEditorModule::PopulateCategorySubMenu(
	UToolMenu* Menu,
	FBuildMenuCategory Category,
	FString PackagePath,
	UContentBrowserDataMenuContext_AddNewMenu::FOnBeginItemCreation OnBeginItemCreation)
{
	const TArray<FBuildMenuEntry> Entries = GetConfiguredEntries(Category);
	if (Entries.IsEmpty())
	{
		return;
	}

	FToolMenuSection& Section = Menu->AddSection(TEXT("BuildMenuEntries"));

	for (int32 EntryIndex = 0; EntryIndex < Entries.Num(); ++EntryIndex)
	{
		const FBuildMenuEntry& Entry = Entries[EntryIndex];
		RequestAsyncEntryAssets(Entry);
		UClass* AssetClass = ResolveCachedConfiguredAssetClass(Entry);

		const FName EntryName = MakeStableMenuName(TEXT("BuildMenuEntry"), Entry.Label, EntryIndex);
		const FText Label = TextOrDefault(Entry.Label, GetSafeAssetClassDisplayName(AssetClass, LOCTEXT("BuildMenuUnnamedEntry", "Create Asset")));
		const FText ToolTip = GetSafeFactoryToolTip(Entry.ToolTip);

		Section.AddMenuEntry(
			EntryName,
			Label,
			ToolTip,
			GetEntryIcon(Entry, AssetClass),
			FUIAction(
				FExecuteAction::CreateStatic(&FBuildMenuEditorModule::ExecuteCreateAsset, Entry, PackagePath, OnBeginItemCreation),
				FCanExecuteAction::CreateStatic(&CanCreateCachedConfiguredAsset, Entry)
			)
		);
	}
}

void FBuildMenuEditorModule::OpenEditor()
{
	FGlobalTabmanager::Get()->TryInvokeTab(FTabId(BuildMenuEditorTabName));
}

const TArray<FBuildMenuNativeMenuItem>& FBuildMenuEditorModule::GetNativeShortcutMenuItems()
{
	EnsureNativeShortcutMenuItems();
	return NativeShortcutMenuItems;
}

const TArray<FBuildMenuNativeMenuItem>& FBuildMenuEditorModule::GetNativeCategoryMenuItems()
{
	EnsureNativeCategoryMenuItems();
	return NativeCategoryMenuItems;
}

void FBuildMenuEditorModule::ExecuteCreateAsset(
	FBuildMenuEntry Entry,
	FString PackagePath,
	UContentBrowserDataMenuContext_AddNewMenu::FOnBeginItemCreation OnBeginItemCreation)
{
	UClass* AssetClass = ResolveConfiguredAssetClass(Entry);
	if (!BuildMenuClassUtils::IsPersistentlyReferenceableClass(AssetClass))
	{
		return;
	}
	UFactory* FactoryTemplate = FindFactoryForAssetClass(AssetClass);

	UClass* AssetClassToCreate = AssetClass;
	UFactory* Factory = nullptr;
	if (FactoryTemplate)
	{
		Factory = DuplicateObject<UFactory>(FactoryTemplate, GetTransientPackage());
	}
	else if (BuildMenuClassUtils::CanCreateBlueprintAssetFromClass(AssetClass))
	{
		UBlueprintFactory* BlueprintFactory = NewObject<UBlueprintFactory>(GetTransientPackage());
		BlueprintFactory->ParentClass = AssetClass;
		BlueprintFactory->bSkipClassPicker = true;
		Factory = BlueprintFactory;
		AssetClassToCreate = UBlueprint::StaticClass();
	}

	if (!Factory)
	{
		return;
	}
	if (!Factory->GetSupportedClass())
	{
		Factory->SupportedClass = AssetClassToCreate;
	}
	TStrongObjectPtr<UFactory> FactoryStrong(Factory);

	FEditorDelegates::OnConfigureNewAssetProperties.Broadcast(Factory);
	if (!Factory->ConfigureProperties())
	{
		return;
	}
	FEditorDelegates::OnNewAssetCreated.Broadcast(Factory);

	const FString BaseAssetName = MakeDefaultAssetName(Entry, AssetClass);
	const FString BasePackageName = PackagePath / BaseAssetName;

	FString UniquePackageName;
	FString UniqueAssetName;
	FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
	AssetToolsModule.Get().CreateUniqueAssetName(BasePackageName, TEXT(""), UniquePackageName, UniqueAssetName);


	FOnCreateNewAsset& CreateNewAsset = ContentBrowserDataLegacyBridge::OnCreateNewAsset();
	if (CreateNewAsset.IsBound() && OnBeginItemCreation.IsBound())
	{
		CreateNewAsset.Execute(FName(*UniqueAssetName), FName(*PackagePath), AssetClassToCreate, Factory, OnBeginItemCreation);
	}
	else
	{
		FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
		ContentBrowserModule.Get().CreateNewAsset(UniqueAssetName, PackagePath, AssetClassToCreate, Factory);
	}
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FBuildMenuEditorModule, AddNewMenuBuilderEditor)
