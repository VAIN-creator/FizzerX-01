// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Framework/Commands/Commands.h"
#include "GlobalSearchProStyle.h"

class FGlobalSearchProCommands : public TCommands<FGlobalSearchProCommands>
{
public:

	FGlobalSearchProCommands()
		: TCommands<FGlobalSearchProCommands>(TEXT("GlobalSearchPro"), NSLOCTEXT("Contexts", "GlobalSearchPro", "GlobalSearchPro Plugin"), NAME_None, FGlobalSearchProStyle::GetStyleSetName())
	{
	}

	// TCommands<> interface
	virtual void RegisterCommands() override;

public:
	TSharedPtr< FUICommandInfo > OpenPluginWindow;
};
