// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchProStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Framework/Application/SlateApplication.h"
#include "Slate/SlateGameResources.h"
#include "Interfaces/IPluginManager.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateStyleMacros.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "Brushes/SlateRoundedBoxBrush.h"

#define RootToContentDir Style->RootToContentDir

TSharedPtr<FSlateStyleSet> FGlobalSearchProStyle::StyleInstance = nullptr;

void FGlobalSearchProStyle::Initialize()
{
	if (!StyleInstance.IsValid())
	{
		StyleInstance = Create();
		FSlateStyleRegistry::RegisterSlateStyle(*StyleInstance);
	}
}

void FGlobalSearchProStyle::Shutdown()
{
	FSlateStyleRegistry::UnRegisterSlateStyle(*StyleInstance);
	ensure(StyleInstance.IsUnique());
	StyleInstance.Reset();
}

FName FGlobalSearchProStyle::GetStyleSetName()
{
	static FName StyleSetName(TEXT("GlobalSearchProStyle"));
	return StyleSetName;
}

const FVector2D Icon16x16(16.0f, 16.0f);
const FVector2D Icon20x20(20.0f, 20.0f);
const FVector2D Icon32x32(32.0f, 32.0f);

TSharedRef< FSlateStyleSet > FGlobalSearchProStyle::Create()
{
	TSharedRef< FSlateStyleSet > Style = MakeShareable(new FSlateStyleSet("GlobalSearchProStyle"));
	Style->SetContentRoot(IPluginManager::Get().FindPlugin("GlobalSearchPro")->GetBaseDir() / TEXT("Resources"));

	Style->Set("GlobalSearchPro.OpenPluginWindow", new IMAGE_BRUSH_SVG(TEXT("PlaceholderButtonIcon"), Icon20x20));

	// Custom UI Icons (PNG) - 32x32 for main icons, 20x20 for chevrons
	Style->Set("GlobalSearchPro.Icon.PinActive", new IMAGE_BRUSH(TEXT("pin_active"), Icon32x32));
	Style->Set("GlobalSearchPro.Icon.PinInactive", new IMAGE_BRUSH(TEXT("pin_inactive"), Icon32x32));
	Style->Set("GlobalSearchPro.Icon.Close", new IMAGE_BRUSH(TEXT("close"), Icon32x32));
	Style->Set("GlobalSearchPro.Icon.Settings", new IMAGE_BRUSH(TEXT("settings"), Icon32x32));
	Style->Set("GlobalSearchPro.Icon.Filter", new IMAGE_BRUSH(TEXT("filter"), Icon32x32));
	Style->Set("GlobalSearchPro.Icon.Browse", new IMAGE_BRUSH(TEXT("browse"), Icon32x32));
	Style->Set("GlobalSearchPro.Icon.ChevronDown", new IMAGE_BRUSH(TEXT("chevron_down"), Icon20x20));
	Style->Set("GlobalSearchPro.Icon.ChevronLeft", new IMAGE_BRUSH(TEXT("chevron_left"), Icon20x20));
	Style->Set("GlobalSearchPro.Icon.ChevronRight", new IMAGE_BRUSH(TEXT("chevron_right"), Icon20x20));
	Style->Set("GlobalSearchPro.Icon.Star", new IMAGE_BRUSH(TEXT("star"), Icon20x20));

	// A deliberately restrained toggle style for dense filter lists. Unreal's
	// default ToggleButtonCheckbox uses the full selection blue, which becomes
	// visually overwhelming when most of a large filter set is enabled.
	FLinearColor HoverFill = FStyleColors::Foreground.GetSpecifiedColor();
	HoverFill.A = 0.055f;
	FLinearColor PressedFill = FStyleColors::Foreground.GetSpecifiedColor();
	PressedFill.A = 0.09f;
	FLinearColor ActiveFill = FStyleColors::Primary.GetSpecifiedColor();
	ActiveFill.A = 0.065f;
	FLinearColor ActiveHoverFill = FStyleColors::Primary.GetSpecifiedColor();
	ActiveHoverFill.A = 0.11f;
	FLinearColor ActivePressedFill = FStyleColors::Primary.GetSpecifiedColor();
	ActivePressedFill.A = 0.15f;

	FCheckBoxStyle SubtleFilterToggle = FAppStyle::Get().GetWidgetStyle<FCheckBoxStyle>("ToggleButtonCheckbox");
	SubtleFilterToggle
		.SetUncheckedImage(FSlateRoundedBoxBrush(FLinearColor::Transparent, 3.0f))
		.SetUncheckedHoveredImage(FSlateRoundedBoxBrush(HoverFill, 3.0f))
		.SetUncheckedPressedImage(FSlateRoundedBoxBrush(PressedFill, 3.0f))
		.SetCheckedImage(FSlateRoundedBoxBrush(ActiveFill, 3.0f))
		.SetCheckedHoveredImage(FSlateRoundedBoxBrush(ActiveHoverFill, 3.0f))
		.SetCheckedPressedImage(FSlateRoundedBoxBrush(ActivePressedFill, 3.0f))
		.SetUndeterminedImage(FSlateRoundedBoxBrush(ActiveFill, 3.0f))
		.SetUndeterminedHoveredImage(FSlateRoundedBoxBrush(ActiveHoverFill, 3.0f))
		.SetUndeterminedPressedImage(FSlateRoundedBoxBrush(ActivePressedFill, 3.0f))
		.SetPadding(0.0f)
		.SetBorderBackgroundColor(FSlateColor(FLinearColor::White))
		.SetForegroundColor(FStyleColors::Foreground)
		.SetHoveredForegroundColor(FStyleColors::ForegroundHover)
		.SetPressedForegroundColor(FStyleColors::ForegroundHover)
		.SetCheckedForegroundColor(FStyleColors::Foreground)
		.SetCheckedHoveredForegroundColor(FStyleColors::ForegroundHover)
		.SetCheckedPressedForegroundColor(FStyleColors::ForegroundHover);
	Style->Set("GlobalSearchPro.FilterToggle", SubtleFilterToggle);

	return Style;
}

void FGlobalSearchProStyle::ReloadTextures()
{
	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().GetRenderer()->ReloadTextureResources();
	}
}

const ISlateStyle& FGlobalSearchProStyle::Get()
{
	return *StyleInstance;
}
