// Copyright Shared Orbit 2026. All Rights Reserved.
#pragma once

#include "Kismet2/KismetEditorUtilities.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"

namespace BuildMenuClassUtils
{
	inline bool IsPersistentlyReferenceableClass(const UClass* AssetClass)
	{
		return IsValid(AssetClass)
			&& AssetClass->CanCreateAssetOfClass()
			&& !AssetClass->HasAnyClassFlags(CLASS_Transient | CLASS_Deprecated | CLASS_NewerVersionExists)
			&& !FKismetEditorUtilities::IsClassABlueprintSkeleton(AssetClass)
			&& AssetClass->GetOutermost() != GetTransientPackage();
	}

	inline bool CanCreateBlueprintAssetFromClass(const UClass* AssetClass)
	{
		return IsPersistentlyReferenceableClass(AssetClass)
			&& FKismetEditorUtilities::CanCreateBlueprintOfClass(AssetClass);
	}
}
