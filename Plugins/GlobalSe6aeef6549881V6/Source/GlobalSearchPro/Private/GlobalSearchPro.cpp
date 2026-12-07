// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchPro.h"
#include "GlobalSearchProStyle.h"
#include "GlobalSearchProCommands.h"
#include "GlobalSearchProSettings.h"
#include "GlobalSearchPluginContentPathCustomization.h"
#include "GlobalSearchWidget.h"
#include "GlobalSearchWindow.h"
#include "BlueprintSearchIndexer.h"
#include "LevelEditor.h"
#include "ToolMenus.h"
#include "Framework/Application/SlateApplication.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/Ticker.h"
#include "ISettingsModule.h"
#include "PropertyEditorModule.h"

DEFINE_LOG_CATEGORY(LogGlobalSearchPro);

#define LOCTEXT_NAMESPACE "FGlobalSearchProModule"

// Initialize static member
TSharedPtr<FBlueprintSearchIndexer> FGlobalSearchProModule::SharedIndexer = nullptr;

//========================================================================
// FGlobalSearchInputProcessor Implementation
//========================================================================

FGlobalSearchInputProcessor::FGlobalSearchInputProcessor(FGlobalSearchProModule* InModule)
	: OwnerModule(InModule)
{
}

FGlobalSearchInputProcessor::~FGlobalSearchInputProcessor()
{
	OwnerModule = nullptr;
	if (ReopenDropdownTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(ReopenDropdownTickerHandle);
		ReopenDropdownTickerHandle.Reset();
	}
}

bool FGlobalSearchInputProcessor::HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent)
{
	const FInputChord EventChord(
		InKeyEvent.GetKey(),
		EModifierKey::FromBools(
			InKeyEvent.IsControlDown(),
			InKeyEvent.IsAltDown(),
			InKeyEvent.IsShiftDown(),
			InKeyEvent.IsCommandDown()));
	const TSharedRef<const FInputChord> ActiveChord =
		FGlobalSearchProCommands::Get().OpenPluginWindow->GetActiveChord(EMultipleKeyBindingIndex::Primary);

	if (EventChord == *ActiveChord)
	{
		if (OwnerModule)
		{
			OwnerModule->OnGlobalShortcutTriggered();
			return true; // Consume the event
		}
	}
	return false;
}

bool FGlobalSearchInputProcessor::HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent)
{
	// Check if dropdown is open and click is outside of it
	if (SGlobalSearchWindow::IsDropdownOpen())
	{
		// Get the dropdown window
		TSharedPtr<SWindow> DropdownWindow = SGlobalSearchWindow::GetDropdownWindow();
		if (DropdownWindow.IsValid())
		{
			// Get mouse position in screen space
			const FVector2D MousePos = MouseEvent.GetScreenSpacePosition();

			// Get window bounds
			const FSlateRect WindowRect = DropdownWindow->GetRectInScreen();

			// Check if click is outside the window
			if (!WindowRect.ContainsPoint(MousePos))
			{
				// Check if clicking on the search bar widget itself
				if (SGlobalSearchWidget::IsPointInsideAnySearchWidget(MousePos))
				{
					// Save the current search text BEFORE the dropdown closes
					FString SavedSearchText = SGlobalSearchWindow::GetDropdownSearchText();

					// The dropdown will auto-close due to EWindowType::Menu behavior.
					// Reopen it on the next frame using an owned, cancellable ticker.
					if (!SavedSearchText.IsEmpty())
					{
						if (ReopenDropdownTickerHandle.IsValid())
						{
							FTSTicker::GetCoreTicker().RemoveTicker(ReopenDropdownTickerHandle);
						}

						TWeakPtr<FGlobalSearchInputProcessor> WeakProcessor = AsShared();
						ReopenDropdownTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
							FTickerDelegate::CreateLambda([WeakProcessor, SavedSearchText](float) -> bool
							{
								if (TSharedPtr<FGlobalSearchInputProcessor> StrongThis = WeakProcessor.Pin())
								{
									StrongThis->ReopenDropdownTickerHandle.Reset();
									if (!SGlobalSearchWindow::IsDropdownOpen())
									{
										SGlobalSearchWidget::ReopenDropdownWithText(SavedSearchText);
									}
								}
								return false;
							}),
							0.05f);
					}

					// Don't consume the event - let the click go through to focus the search bar
					return false;
				}

				// Close the dropdown (click was outside both dropdown and search bar)
				SGlobalSearchWindow::CloseDropdown();
				// Don't consume the event - let the click through to whatever was clicked
				return false;
			}
		}
	}
	return false;
}

void FGlobalSearchProModule::StartupModule()
{
	bShuttingDown = false;
	// This code will execute after your module is loaded into memory; the exact timing is specified in the .uplugin file per-module
	ISettingsModule& SettingsModule = FModuleManager::LoadModuleChecked<ISettingsModule>(TEXT("Settings"));
	FPropertyEditorModule& PropertyEditorModule =
		FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	PropertyEditorModule.RegisterCustomPropertyTypeLayout(
		FGlobalSearchPluginContentPath::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(
			&FGlobalSearchPluginContentPathCustomization::MakeInstance));
	PropertyEditorModule.NotifyCustomizationModuleChanged();

	SettingsModule.RegisterSettings(
		TEXT("Project"),
		TEXT("Plugins"),
		TEXT("GlobalSearchPro"),
		LOCTEXT("GlobalSearchProSettingsName", "Global Search Pro"),
		LOCTEXT("GlobalSearchProSettingsDescription", "Configure Global Search Pro search bars and indexing."),
		GetMutableDefault<UGlobalSearchProSettings>());

	FGlobalSearchProStyle::Initialize();
	FGlobalSearchProStyle::ReloadTextures();

	FGlobalSearchProCommands::Register();

	PluginCommands = MakeShareable(new FUICommandList);

	PluginCommands->MapAction(
		FGlobalSearchProCommands::Get().OpenPluginWindow,
		FExecuteAction::CreateRaw(this, &FGlobalSearchProModule::OpenSearchWindow),
		FCanExecuteAction());

	// Register the command list with the Level Editor (for menu/toolbar button)
	FLevelEditorModule& LevelEditorModule = FModuleManager::LoadModuleChecked<FLevelEditorModule>("LevelEditor");
	LevelEditorModule.GetGlobalLevelEditorActions()->Append(PluginCommands.ToSharedRef());

	// Register the configurable command shortcut globally (works from any editor surface).
	InputProcessor = MakeShared<FGlobalSearchInputProcessor>(this);
	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().RegisterInputPreProcessor(InputProcessor);
	}

	// Create the shared indexer instance at module startup
	// This ensures it lives as long as the module and is destroyed in the correct order
	SharedIndexer = MakeShared<FBlueprintSearchIndexer>();

	// DON'T start indexing immediately - wait for Asset Registry to finish loading
	// AND give editor time to fully initialize (shaders, materials, etc.)
	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");
	IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();

	if (AssetRegistry.IsLoadingAssets())
	{
		// Asset Registry is still scanning - wait for it to finish
		AssetRegistryFilesLoadedHandle = AssetRegistry.OnFilesLoaded().AddRaw(
			this, &FGlobalSearchProModule::OnAssetRegistryFilesLoaded);
	}
	else
	{
		// Asset Registry already finished - start indexing immediately (this is a reindex scenario)
		SharedIndexer->StartIndexing();
	}

	// Worker thread runs indexing automatically - no ticking needed!

	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FGlobalSearchProModule::RegisterMenus));
}

void FGlobalSearchProModule::ShutdownModule()
{
	bShuttingDown = true;

	if (GEditor)
	{
		GEditor->GetTimerManager()->ClearTimer(InitialIndexingTimerHandle);
		InitialIndexingTimerHandle.Invalidate();
	}

	if (AssetRegistryFilesLoadedHandle.IsValid() && FModuleManager::Get().IsModuleLoaded("AssetRegistry"))
	{
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::GetModuleChecked<FAssetRegistryModule>("AssetRegistry");
		AssetRegistryModule.Get().OnFilesLoaded().Remove(AssetRegistryFilesLoadedHandle);
		AssetRegistryFilesLoadedHandle.Reset();
	}

	// This function may be called during shutdown to clean up your module.  For modules that support dynamic reloading,
	// we call this function before unloading the module.
	if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>(TEXT("Settings")))
	{
		SettingsModule->UnregisterSettings(TEXT("Project"), TEXT("Plugins"), TEXT("GlobalSearchPro"));
	}

	if (FPropertyEditorModule* PropertyEditorModule =
		FModuleManager::GetModulePtr<FPropertyEditorModule>(TEXT("PropertyEditor")))
	{
		PropertyEditorModule->UnregisterCustomPropertyTypeLayout(
			FGlobalSearchPluginContentPath::StaticStruct()->GetFName());
		PropertyEditorModule->NotifyCustomizationModuleChanged();
	}

	// Unregister global input processor
	if (InputProcessor.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().UnregisterInputPreProcessor(InputProcessor);
	}
	InputProcessor.Reset();

	// CRITICAL: Shutdown and destroy the indexer FIRST, before anything else
	// This ensures AssetRegistry delegates are unregistered while AssetRegistry is still valid
	if (SharedIndexer.IsValid())
	{
		SharedIndexer->Shutdown();
		SharedIndexer.Reset();
	}

	UToolMenus::UnRegisterStartupCallback(this);

	UToolMenus::UnregisterOwner(this);

	if (PluginCommands.IsValid())
	{
		PluginCommands->UnmapAction(FGlobalSearchProCommands::Get().OpenPluginWindow);
		PluginCommands.Reset();
	}

	FGlobalSearchProStyle::Shutdown();

	FGlobalSearchProCommands::Unregister();
}

void FGlobalSearchProModule::OnAssetRegistryFilesLoaded()
{
	if (FModuleManager::Get().IsModuleLoaded("AssetRegistry") && AssetRegistryFilesLoadedHandle.IsValid())
	{
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::GetModuleChecked<FAssetRegistryModule>("AssetRegistry");
		AssetRegistryModule.Get().OnFilesLoaded().Remove(AssetRegistryFilesLoadedHandle);
		AssetRegistryFilesLoadedHandle.Reset();
	}

	if (bShuttingDown || !GEditor)
	{
		return;
	}

	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Asset Registry loaded. Delaying indexing by 10 seconds to let editor initialize..."));
	GEditor->GetTimerManager()->SetTimer(
		InitialIndexingTimerHandle,
		FTimerDelegate::CreateRaw(this, &FGlobalSearchProModule::StartInitialIndexing),
		10.0f,
		false);
}

void FGlobalSearchProModule::StartInitialIndexing()
{
	InitialIndexingTimerHandle.Invalidate();
	// A manual Force Reindex may have completed while the startup delay was
	// pending. Do not start a redundant second indexing generation in that case.
	if (!bShuttingDown && SharedIndexer.IsValid() && !SharedIndexer->IsIndexingComplete())
	{
		SharedIndexer->StartIndexing();
	}
}

TSharedPtr<FBlueprintSearchIndexer> FGlobalSearchProModule::GetIndexer()
{
	return SharedIndexer;
}

void FGlobalSearchProModule::PrepareForBlueprintRestore(const FString& BlueprintPath)
{
	// Safe to call even if indexer is not available
	if (SharedIndexer.IsValid())
	{
		SharedIndexer->PrepareForBlueprintRestore(BlueprintPath);
	}
}

void FGlobalSearchProModule::CleanupInvalidEntries()
{
	// Safe to call even if indexer is not available
	if (SharedIndexer.IsValid())
	{
		SharedIndexer->CleanupInvalidEntries();
	}
}

void FGlobalSearchProModule::RegisterMenus()
{
	// Owner will be used for cleanup in call to UToolMenus::UnregisterOwner
	FToolMenuOwnerScoped OwnerScoped(this);

	// Discoverable entry matching the documented Window menu workflow.
	{
		UToolMenu* WindowMenu = UToolMenus::Get()->ExtendMenu("MainFrame.MainMenu.Window");
		FToolMenuSection& Section = WindowMenu->FindOrAddSection("GlobalSearchPro");
		Section.AddMenuEntryWithCommandList(
			FGlobalSearchProCommands::Get().OpenPluginWindow,
			PluginCommands);
	}

	// IMPORTANT: Use MakeWidget delegate to create a NEW widget instance for each editor window
	// Previously we used SNew() directly which created ONE shared widget for all windows of the same type
	// This caused all search boxes to share the same text and results!

	// Add to the level editor toolbar (no dedicated section to avoid separator gaps)
	{
		UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu("LevelEditor.LevelEditorToolBar.User");
		FToolMenuEntry Entry;
		Entry.Name = "GlobalSearchWidget";
		Entry.Type = EMultiBlockType::Widget;
		Entry.Label = LOCTEXT("GlobalSearchLabel", "Search");
		Entry.MakeCustomWidget.BindLambda([](const FToolMenuContext& Context, const FToolMenuCustomWidgetContext& WidgetContext) -> TSharedRef<SWidget>
		{
			return SNew(SGlobalSearchWidget).Location(ESearchBarLocation::LevelEditor);
		});
		ToolbarMenu->AddMenuEntry(NAME_None, Entry);
	}

	// Add to the Blueprint Editor toolbar
	{
		UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu("AssetEditor.BlueprintEditor.ToolBar");
		FToolMenuEntry Entry;
		Entry.Name = "GlobalSearchWidgetBP";
		Entry.Type = EMultiBlockType::Widget;
		Entry.Label = LOCTEXT("GlobalSearchLabelBP", "Search");
		Entry.MakeCustomWidget.BindLambda([](const FToolMenuContext& Context, const FToolMenuCustomWidgetContext& WidgetContext) -> TSharedRef<SWidget>
		{
			return SNew(SGlobalSearchWidget).Location(ESearchBarLocation::BlueprintEditor);
		});
		ToolbarMenu->AddMenuEntry(NAME_None, Entry);
	}

	// Add to the Widget Blueprint Editor toolbar
	{
		UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu("AssetEditor.WidgetBlueprintEditor.ToolBar");
		FToolMenuEntry Entry;
		Entry.Name = "GlobalSearchWidgetWidget";
		Entry.Type = EMultiBlockType::Widget;
		Entry.Label = LOCTEXT("GlobalSearchLabelWidget", "Search");
		Entry.MakeCustomWidget.BindLambda([](const FToolMenuContext& Context, const FToolMenuCustomWidgetContext& WidgetContext) -> TSharedRef<SWidget>
		{
			return SNew(SGlobalSearchWidget).Location(ESearchBarLocation::WidgetEditor);
		});
		ToolbarMenu->AddMenuEntry(NAME_None, Entry);
	}

	// Add to the Animation Blueprint Editor toolbar
	{
		UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu("AssetEditor.AnimationBlueprintEditor.ToolBar");
		FToolMenuEntry Entry;
		Entry.Name = "GlobalSearchWidgetAnim";
		Entry.Type = EMultiBlockType::Widget;
		Entry.Label = LOCTEXT("GlobalSearchLabelAnim", "Search");
		Entry.MakeCustomWidget.BindLambda([](const FToolMenuContext& Context, const FToolMenuCustomWidgetContext& WidgetContext) -> TSharedRef<SWidget>
		{
			return SNew(SGlobalSearchWidget).Location(ESearchBarLocation::AnimBlueprintEditor);
		});
		ToolbarMenu->AddMenuEntry(NAME_None, Entry);
	}
}

void FGlobalSearchProModule::OnGlobalShortcutTriggered()
{
	// Called by the global input processor when the active command chord is pressed.
	OpenSearchWindow();
}

void FGlobalSearchProModule::OpenSearchWindow()
{
	// Open the floating search window (Spotlight/Alfred style)
	SGlobalSearchWindow::Toggle();
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FGlobalSearchProModule, GlobalSearchPro)
