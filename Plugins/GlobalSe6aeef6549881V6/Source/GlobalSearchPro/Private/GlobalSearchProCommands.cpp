// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchProCommands.h"

#define LOCTEXT_NAMESPACE "FGlobalSearchProModule"

void FGlobalSearchProCommands::RegisterCommands()
{
	UI_COMMAND(OpenPluginWindow, "Global Search Pro", "Open Global Search Pro window (Alt+O)", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Alt, EKeys::O));
}

#undef LOCTEXT_NAMESPACE
