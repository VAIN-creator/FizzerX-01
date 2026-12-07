// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "IPropertyTypeCustomization.h"

class IPropertyHandle;
class SComboButton;

/** Content path picker that always exposes plugin content in the virtual folder tree. */
class FGlobalSearchPluginContentPathCustomization : public IPropertyTypeCustomization
{
public:
	static TSharedRef<IPropertyTypeCustomization> MakeInstance();

	virtual void CustomizeHeader(
		TSharedRef<IPropertyHandle> StructPropertyHandle,
		FDetailWidgetRow& HeaderRow,
		IPropertyTypeCustomizationUtils& StructCustomizationUtils) override;

	virtual void CustomizeChildren(
		TSharedRef<IPropertyHandle> StructPropertyHandle,
		IDetailChildrenBuilder& StructBuilder,
		IPropertyTypeCustomizationUtils& StructCustomizationUtils) override;

private:
	void OnPathPicked(const FString& Path, TSharedRef<IPropertyHandle> PathProperty);

	TSharedPtr<SComboButton> PickerButton;
};
