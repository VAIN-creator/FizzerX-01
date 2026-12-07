// Copyright Shared Orbit 2026. All Rights Reserved.
#pragma once

#include "BuildMenuSettings.h"
#include "Misc/Crc.h"

namespace BuildMenuOrderUtils
{
	inline FString NewStableId()
	{
		return FGuid::NewGuid().ToString(EGuidFormats::Digits);
	}

	inline FString MakeShortcutKey(const FBuildMenuEntry& Entry, const int32 Index)
	{
		if (!Entry.StableId.IsEmpty())
		{
			return TEXT("CustomShortcut:") + Entry.StableId;
		}

		const FString Identity = Entry.Label + TEXT("|") + Entry.AssetClass.ToString();
		return FString::Printf(TEXT("CustomShortcutFallback:%08x:%d"), FCrc::StrCrc32(*Identity), Index);
	}

	inline FString MakeCategoryKey(const FBuildMenuCategory& Category, const int32 Index)
	{
		if (!Category.StableId.IsEmpty())
		{
			return TEXT("CustomCategory:") + Category.StableId;
		}

		const FString Identity = Category.Id.ToString() + TEXT("|") + Category.DisplayName;
		return FString::Printf(TEXT("CustomCategoryFallback:%08x:%d"), FCrc::StrCrc32(*Identity), Index);
	}

	inline FString MakeNativeShortcutKey(const FString& Identity, const int32 Occurrence)
	{
		return FString::Printf(TEXT("NativeShortcut:%08x:%d"), FCrc::StrCrc32(*Identity), Occurrence);
	}

	inline FString MakeNativeCategoryKey(const FString& Identity, const int32 Occurrence)
	{
		return FString::Printf(TEXT("NativeCategory:%08x:%d"), FCrc::StrCrc32(*Identity), Occurrence);
	}

	inline bool IsCustomKey(const FString& Key)
	{
		return Key.StartsWith(TEXT("CustomShortcut:")) || Key.StartsWith(TEXT("CustomCategory:"));
	}
}
