// Copyright Shared Orbit 2026. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

class ITableRow;
class FDragDropEvent;
class STableViewBase;
class UBuildMenuSettings;
struct FGeometry;
struct FKeyEvent;
struct FPointerEvent;
struct FAssetData;
struct FBuildMenuCategory;
struct FBuildMenuEntry;
enum class EItemDropZone;

class SBuildMenuEditorWidget : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SBuildMenuEditorWidget)
	{
	}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	using FIndexItem = TSharedPtr<int32>;
	struct FOrderItem
	{
		FString OrderKey;
		FText Label;
		bool bNative = false;
	};
	using FOrderItemPtr = TSharedPtr<FOrderItem>;

	enum class EEditorPage : uint8
	{
		Shortcuts,
		Categories
	};

	enum class EOrderList : uint8
	{
		Shortcuts,
		Categories
	};

	UBuildMenuSettings* GetSettings() const;
	FBuildMenuEntry* GetSelectedShortcut() const;
	FBuildMenuCategory* GetSelectedCategory() const;
	FBuildMenuEntry* GetSelectedEntry() const;

	void SaveSettings() const;
	void MigrateLegacyFactoryClasses();
	void EnsureStableIds();
	void RefreshOrderItems();
	void RefreshOrderItems(EOrderList OrderList);
	void RefreshShortcutItems();
	void RefreshCategoryItems();
	void RefreshEntryItems();
	void RefreshActiveEntryItems();
	void NormalizeShortcutSelection();
	void NormalizeCategorySelection();
	void NormalizeEntrySelection();
	void SelectShortcutOrderIndex(int32 ShortcutOrderIndex);
	void SelectCategoryOrderIndex(int32 CategoryOrderIndex);
	void SelectEntryIndex(int32 EntryIndex);
	void RestoreShortcutListSelection();
	void RestoreCategoryListSelection();
	void RestoreEntryListSelection();
	void SetEditorPage(EEditorPage NewPage);
	FOrderItemPtr GetShortcutOrderItem(FIndexItem Item) const;
	FOrderItemPtr GetCategoryOrderItem(FIndexItem Item) const;
	int32 FindCustomShortcutIndex(const FOrderItemPtr& Item) const;
	int32 FindCustomCategoryIndex(const FOrderItemPtr& Item) const;

	TSharedRef<ITableRow> GenerateShortcutRow(FIndexItem Item, const TSharedRef<STableViewBase>& OwnerTable);
	TSharedRef<ITableRow> GenerateCategoryRow(FIndexItem Item, const TSharedRef<STableViewBase>& OwnerTable);
	TSharedRef<ITableRow> GenerateEntryRow(FIndexItem Item, const TSharedRef<STableViewBase>& OwnerTable);
	void OnShortcutSelectionChanged(FIndexItem Item, ESelectInfo::Type SelectInfo);
	void OnCategorySelectionChanged(FIndexItem Item, ESelectInfo::Type SelectInfo);
	void OnEntrySelectionChanged(FIndexItem Item, ESelectInfo::Type SelectInfo);
	void OnShortcutRowHovered(FIndexItem Item);
	void OnShortcutRowUnhovered(FIndexItem Item);
	void OnShortcutRowRightClicked(FIndexItem Item);
	void OnCategoryRowHovered(FIndexItem Item);
	void OnCategoryRowUnhovered(FIndexItem Item);
	void OnCategoryRowRightClicked(FIndexItem Item);
	void OnEntryRowHovered(FIndexItem Item);
	void OnEntryRowUnhovered(FIndexItem Item);
	void OnEntryRowRightClicked(FIndexItem Item);
	FReply OnShortcutListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent);
	FReply OnCategoryListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent);
	FReply OnEntryListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent);
	FReply OnShortcutDragDetected(FIndexItem Item, const FGeometry& MyGeometry, const FPointerEvent& MouseEvent);
	TOptional<EItemDropZone> OnShortcutCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem) const;
	FReply OnShortcutAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem);
	FReply OnCategoryDragDetected(FIndexItem Item, const FGeometry& MyGeometry, const FPointerEvent& MouseEvent);
	TOptional<EItemDropZone> OnCategoryCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem) const;
	FReply OnCategoryAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem);
	FReply OnEntryDragDetected(FIndexItem Item, const FGeometry& MyGeometry, const FPointerEvent& MouseEvent);
	TOptional<EItemDropZone> OnEntryCanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem) const;
	FReply OnEntryAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FIndexItem TargetItem);
	FReply OnOrderDragDetected(EOrderList OrderList, FOrderItemPtr Item, const FGeometry& MyGeometry, const FPointerEvent& MouseEvent);
	TOptional<EItemDropZone> OnOrderCanAcceptDrop(EOrderList OrderList, const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FOrderItemPtr TargetItem) const;
	FReply OnOrderAcceptDrop(EOrderList OrderList, const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, FOrderItemPtr TargetItem);

	TSharedRef<SWidget> MakeToolbar();
	TSharedRef<SWidget> MakeShortcutPage();
	TSharedRef<SWidget> MakeCategoriesPage();
	TSharedRef<SWidget> MakeShortcutPanel();
	TSharedRef<SWidget> MakeCategoryPanel();
	TSharedRef<SWidget> MakeEntryPanel();
	TSharedRef<SWidget> MakeCategoryDetails();
	TSharedRef<SWidget> MakeEntryDetails();
	TSharedPtr<SWidget> MakeShortcutContextMenu();
	TSharedPtr<SWidget> MakeCategoryContextMenu();
	TSharedPtr<SWidget> MakeEntryContextMenu();
	TSharedRef<SWidget> MakeLabeledRow(const FText& Label, const TSharedRef<SWidget>& ValueWidget) const;
	TSharedRef<SWidget> MakeEmptyDetails(const FText& Text) const;
	FReply ResetOrderOverride(EOrderList OrderList);
	void CommitOrderOverride(EOrderList OrderList);

	FReply AddShortcut();
	FReply DeleteShortcut();
	void DeleteShortcutAt(int32 ShortcutIndex);
	void MoveShortcutOrderAt(int32 ShortcutOrderIndex, int32 Direction);
	FReply AddCategory();
	FReply DeleteCategory();
	void DeleteCategoryAt(int32 CategoryIndex);
	void MoveCategoryOrderAt(int32 CategoryOrderIndex, int32 Direction);
	FReply AddEntry();
	FReply DeleteEntry();
	void DeleteEntryAt(int32 EntryIndex);
	void MoveEntryAt(int32 EntryIndex, int32 Direction);

	bool HasSelectedShortcut() const;
	bool HasSelectedCategory() const;
	bool HasSelectedEntry() const;
	int32 GetActiveShortcutIndex() const;
	int32 GetActiveCategoryIndex() const;
	int32 GetActiveEntryIndex() const;
	bool CanMoveShortcutOrder(int32 ShortcutOrderIndex, int32 Direction) const;
	bool CanMoveCategoryOrder(int32 CategoryOrderIndex, int32 Direction) const;
	bool CanMoveEntry(int32 EntryIndex, int32 Direction) const;

	const UClass* GetSelectedEntryAssetClass() const;
	FString GetSelectedEntryIconPath() const;
	void OnAssetClassPicked(const UClass* PickedClass);
	void OnIconPicked(const FAssetData& AssetData);

	EEditorPage ActivePage = EEditorPage::Shortcuts;
	int32 SelectedShortcutIndex = INDEX_NONE;
	int32 SelectedShortcutOrderIndex = INDEX_NONE;
	FString SelectedShortcutOrderKey;
	int32 SelectedCategoryIndex = INDEX_NONE;
	int32 SelectedCategoryOrderIndex = INDEX_NONE;
	FString SelectedCategoryOrderKey;
	int32 SelectedEntryIndex = INDEX_NONE;
	int32 HoveredShortcutIndex = INDEX_NONE;
	int32 HoveredCategoryIndex = INDEX_NONE;
	int32 HoveredEntryIndex = INDEX_NONE;
	int32 ContextShortcutIndex = INDEX_NONE;
	int32 ContextCategoryIndex = INDEX_NONE;
	int32 ContextEntryIndex = INDEX_NONE;
	bool bRestoringListSelection = false;
	TArray<FIndexItem> ShortcutItems;
	TArray<FIndexItem> CategoryItems;
	TArray<FIndexItem> EntryItems;
	TArray<FOrderItemPtr> ShortcutOrderItems;
	TArray<FOrderItemPtr> CategoryOrderItems;
	TSharedPtr<SListView<FIndexItem>> ShortcutListView;
	TSharedPtr<SListView<FIndexItem>> CategoryListView;
	TSharedPtr<SListView<FIndexItem>> EntryListView;
};
