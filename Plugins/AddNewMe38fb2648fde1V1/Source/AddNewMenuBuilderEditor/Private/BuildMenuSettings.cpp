// Copyright Shared Orbit 2026. All Rights Reserved.
#include "BuildMenuSettings.h"

#define LOCTEXT_NAMESPACE "BuildMenuSettings"

UBuildMenuSettings::UBuildMenuSettings()
{
	CategoryName = TEXT("Plugins");
	SectionName = TEXT("BuildMenu");
}

FName UBuildMenuSettings::GetCategoryName() const
{
	return CategoryName;
}

FName UBuildMenuSettings::GetSectionName() const
{
	return SectionName;
}

#if WITH_EDITOR
FText UBuildMenuSettings::GetSectionText() const
{
	return LOCTEXT("BuildMenuSectionText", "Add New Menu Builder");
}

FText UBuildMenuSettings::GetSectionDescription() const
{
	return LOCTEXT("BuildMenuSectionDescription", "Configure custom Content Browser add-new categories and their priority order.");
}
#endif

#undef LOCTEXT_NAMESPACE
