// Copyright Adrian Herrero Heras 2025. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "InvertedSearchIndex.h"
#include "GlobalSearchCore.h"
#include "Engine/Blueprint.h"
#include "EdGraph/EdGraph.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGlobalSearchPrefixAndFilterTest,
	"GlobalSearchPro.Search.PrefixAndTypeFilter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGlobalSearchPrefixAndFilterTest::RunTest(const FString& Parameters)
{
	TArray<FBlueprintSearchResult> SourceResults;

	FBlueprintSearchResult BlueprintResult;
	BlueprintResult.Type = ESearchResultType::Blueprint;
	BlueprintResult.DisplayName = TEXT("AlphaInventory");
	BlueprintResult.BlueprintPath = TEXT("/Game/BP_AlphaInventory.BP_AlphaInventory");
	SourceResults.Add(BlueprintResult);

	FBlueprintSearchResult FunctionResult;
	FunctionResult.Type = ESearchResultType::Function;
	FunctionResult.DisplayName = TEXT("AlphaFunction");
	FunctionResult.BlueprintPath = BlueprintResult.BlueprintPath;
	SourceResults.Add(FunctionResult);

	FBlueprintSearchResult UnrelatedResult;
	UnrelatedResult.Type = ESearchResultType::Blueprint;
	UnrelatedResult.DisplayName = TEXT("BetaInventory");
	UnrelatedResult.BlueprintPath = TEXT("/Game/BP_BetaInventory.BP_BetaInventory");
	SourceResults.Add(UnrelatedResult);

	FBlueprintSearchResult FlyBlueprintResult;
	FlyBlueprintResult.Type = ESearchResultType::Blueprint;
	FlyBlueprintResult.DisplayName = TEXT("BP_Fly_Map");
	FlyBlueprintResult.OwnerBlueprintName = TEXT("BP_Fly_Map");
	FlyBlueprintResult.BlueprintPath = TEXT("/Game/BP_Fly_Map.BP_Fly_Map");
	SourceResults.Add(FlyBlueprintResult);

	FBlueprintSearchResult FlyChildNodeResult;
	FlyChildNodeResult.Type = ESearchResultType::Node;
	FlyChildNodeResult.DisplayName = TEXT("Calculate_52");
	FlyChildNodeResult.OwnerBlueprintName = TEXT("BP_Fly_Map");
	FlyChildNodeResult.BlueprintPath = FlyBlueprintResult.BlueprintPath;
	SourceResults.Add(FlyChildNodeResult);

	FBlueprintSearchResult DottedTagResult;
	DottedTagResult.Type = ESearchResultType::AssetTag;
	DottedTagResult.DisplayName = TEXT("Status.Active");
	DottedTagResult.BlueprintPath = TEXT("/Game/Tags/DA_Active.DA_Active");
	const int32 DottedTagIndex = SourceResults.Add(DottedTagResult);

	FBlueprintSearchResult StatusOnlyResult;
	StatusOnlyResult.Type = ESearchResultType::AssetTag;
	StatusOnlyResult.DisplayName = TEXT("Status");
	StatusOnlyResult.BlueprintPath = TEXT("/Game/Tags/DA_Status.DA_Status");
	const int32 StatusOnlyIndex = SourceResults.Add(StatusOnlyResult);

	FBlueprintSearchResult ActiveOnlyResult;
	ActiveOnlyResult.Type = ESearchResultType::AssetTag;
	ActiveOnlyResult.DisplayName = TEXT("Active");
	ActiveOnlyResult.BlueprintPath = TEXT("/Game/Tags/DA_ActiveOnly.DA_ActiveOnly");
	const int32 ActiveOnlyIndex = SourceResults.Add(ActiveOnlyResult);

	FBlueprintSearchResult RealTagValueResult;
	RealTagValueResult.Type = ESearchResultType::AssetTag;
	RealTagValueResult.DisplayName = TEXT("GameplayTags");
	RealTagValueResult.ContextInfo = TEXT("(GameplayTags=(Status.Active))");
	RealTagValueResult.BlueprintPath = TEXT("/Game/Tags/DA_RealTag.DA_RealTag");
	const int32 RealTagValueIndex = SourceResults.Add(RealTagValueResult);

	FBlueprintSearchResult GetHealthResult;
	GetHealthResult.Type = ESearchResultType::Function;
	GetHealthResult.DisplayName = TEXT("GetHealth");
	GetHealthResult.BlueprintPath = BlueprintResult.BlueprintPath;
	const int32 GetHealthIndex = SourceResults.Add(GetHealthResult);

	FBlueprintSearchResult SetHealthResult;
	SetHealthResult.Type = ESearchResultType::Function;
	SetHealthResult.DisplayName = TEXT("SetHealth");
	SetHealthResult.BlueprintPath = BlueprintResult.BlueprintPath;
	const int32 SetHealthIndex = SourceResults.Add(SetHealthResult);

	FBlueprintSearchResult MapResult;
	MapResult.Type = ESearchResultType::Map;
	MapResult.DisplayName = TEXT("AlphaInventoryMap");
	MapResult.BlueprintPath = TEXT("/Game/Maps/AlphaInventoryMap.AlphaInventoryMap");
	const int32 MapIndex = SourceResults.Add(MapResult);

	FInvertedSearchIndex Index;
	Index.BuildIndex(SourceResults);

	const TArray<int32> PrefixResults = Index.Search(TEXT("alp"), SourceResults, 10);
	TestTrue(TEXT("Prefix search finds the Blueprint"), PrefixResults.Contains(0));
	TestTrue(TEXT("Prefix search finds the function"), PrefixResults.Contains(1));
	TestFalse(TEXT("Prefix search excludes unrelated words"), PrefixResults.Contains(2));
	const TArray<int32> UnlimitedFuzzyResults = Index.SearchWithFuzzy(TEXT("alp"), SourceResults, 0);
	TestTrue(TEXT("Zero keeps its documented unlimited meaning in fuzzy search"), UnlimitedFuzzyResults.Contains(0));

	TSet<ESearchResultType> FunctionOnly;
	FunctionOnly.Add(ESearchResultType::Function);
	const TArray<int32> FilteredResults = Index.Search(TEXT("alpha"), SourceResults, 10, &FunctionOnly);
	TestEqual(TEXT("Type filter leaves one result"), FilteredResults.Num(), 1);
	if (FilteredResults.Num() == 1)
	{
		TestEqual(TEXT("Type filter returns the function"), FilteredResults[0], 1);
	}

	const TSet<ESearchResultType> NoTypes;
	const TArray<int32> NoTypeResults = Index.Search(TEXT("alpha"), SourceResults, 10, &NoTypes);
	TestTrue(TEXT("Deselecting all types returns no results"), NoTypeResults.IsEmpty());

	const TArray<int32> OwnerOnlyResults = Index.Search(TEXT("fly"), SourceResults, 10);
	TestTrue(TEXT("A direct Blueprint-name match remains searchable"), OwnerOnlyResults.Contains(3));
	TestFalse(TEXT("An owner-only match does not surface every child node"), OwnerOnlyResults.Contains(4));

	const TArray<int32> ContextualResults = Index.Search(TEXT("fly calculate"), SourceResults, 10);
	TestTrue(TEXT("Owner context can still refine a direct child-name match"), ContextualResults.Contains(4));

	const TArray<int32> DottedResults = Index.Search(TEXT("Status.Active"), SourceResults, 10);
	TestTrue(TEXT("Dotted terms match their compound value"), DottedResults.Contains(DottedTagIndex));
	TestFalse(TEXT("Dotted terms do not fall back to Status OR Active"), DottedResults.Contains(StatusOnlyIndex));
	TestFalse(TEXT("Dotted terms exclude Active-only values"), DottedResults.Contains(ActiveOnlyIndex));
	TestTrue(TEXT("Dotted terms search the real AssetTag value in ContextInfo"), DottedResults.Contains(RealTagValueIndex));

	const TArray<int32> ExplicitOrResults = Index.Search(TEXT("Status || Active"), SourceResults, 10);
	TestTrue(TEXT("Explicit OR includes Status-only values"), ExplicitOrResults.Contains(StatusOnlyIndex));
	TestTrue(TEXT("Explicit OR includes Active-only values"), ExplicitOrResults.Contains(ActiveOnlyIndex));

	const TArray<int32> AllTermsResults = Index.Search(TEXT("get health"), SourceResults, 10);
	TestTrue(TEXT("Common operator words remain mandatory in implicit AND queries"), AllTermsResults.Contains(GetHealthIndex));
	TestFalse(TEXT("get health does not degrade to health"), AllTermsResults.Contains(SetHealthIndex));
	const TArray<int32> OperatorWordResults = Index.Search(TEXT("get"), SourceResults, 10);
	TestTrue(TEXT("A common operator-word query remains searchable"), OperatorWordResults.Contains(GetHealthIndex));
	TestFalse(TEXT("A common operator-word query excludes non-matching symbols"), OperatorWordResults.Contains(SetHealthIndex));

	const TArray<int32> UAssetResults = Index.Search(TEXT("AlphaInventory.uasset"), SourceResults, 10);
	TestTrue(TEXT("uasset extension finds the matching asset"), UAssetResults.Contains(0));
	TestFalse(TEXT("uasset extension excludes child symbols"), UAssetResults.Contains(1));
	const TArray<int32> UMapResults = Index.Search(TEXT("AlphaInventoryMap.umap"), SourceResults, 10);
	TestTrue(TEXT("umap extension finds maps"), UMapResults.Contains(MapIndex));
	TestFalse(TEXT("umap extension excludes uassets"), UMapResults.Contains(0));

	const TArray<FString> Suggestions = Index.GetAutocompleteSuggestions(TEXT("alp"), 10);
	TestTrue(TEXT("Autocomplete uses the same prefix vocabulary"),
		Suggestions.ContainsByPredicate([](const FString& Suggestion)
		{
			return Suggestion.StartsWith(TEXT("alp"));
		}));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGlobalSearchSupportedTypesTest,
	"GlobalSearchPro.Filters.OnlyIndexableTypesAreExposed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGlobalSearchSupportedTypesTest::RunTest(const FString& Parameters)
{
	const TArray<ESearchResultType>& Types = FGlobalSearchCore::GetAllFilterTypes();
	TestFalse(TEXT("Generic Class filter is not exposed"), Types.Contains(ESearchResultType::Class));
	TestFalse(TEXT("Generic Actor filter is not exposed"), Types.Contains(ESearchResultType::Actor));
	TestFalse(TEXT("LandscapeSpline filter is not exposed"), Types.Contains(ESearchResultType::LandscapeSpline));
	TestFalse(TEXT("Non-asset LandscapeLayer filter is not exposed"), Types.Contains(ESearchResultType::LandscapeLayer));
	TestFalse(TEXT("Non-asset VolumetricCloud filter is not exposed"), Types.Contains(ESearchResultType::VolumetricCloud));
	TestFalse(TEXT("Unavailable MotionWarping asset filter is not exposed"), Types.Contains(ESearchResultType::MotionWarpingAsset));
	TestFalse(TEXT("GameplayTag filter is not exposed until it has a producer"), Types.Contains(ESearchResultType::GameplayTag));
	TestTrue(TEXT("Asset tags remain filterable"), Types.Contains(ESearchResultType::AssetTag));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGlobalSearchCacheHeaderTest,
	"GlobalSearchPro.Cache.HeaderValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGlobalSearchCacheHeaderTest::RunTest(const FString& Parameters)
{
	FSearchCacheHeader Header;
	Header.IndexingScopeHash = 0x12345678;
	Header.IndexedPackageCount = 17;
	const FIoHash ExpectedState;
	Header.AssetStateHash = ExpectedState;

	TestTrue(TEXT("Matching cache identity is accepted"), Header.IsValid(0x12345678, ExpectedState, 17));
	TestFalse(TEXT("Different indexing scope is rejected"), Header.IsValid(0x87654321, ExpectedState, 17));
	TestFalse(TEXT("Different package count is rejected"), Header.IsValid(0x12345678, ExpectedState, 18));

	Header.Version = FSearchCacheHeader::CACHE_VERSION - 1;
	TestFalse(TEXT("Older cache format is rejected"), Header.IsValid(0x12345678, ExpectedState, 17));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGlobalSearchGraphResolutionTest,
	"GlobalSearchPro.Navigation.ResolveGraphByPersistentName",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGlobalSearchGraphResolutionTest::RunTest(const FString& Parameters)
{
	UBlueprint* Blueprint = NewObject<UBlueprint>(GetTransientPackage());
	UEdGraph* Graph = NewObject<UEdGraph>(Blueprint, TEXT("PersistentSearchGraph"));
	Blueprint->FunctionGraphs.Add(Graph);

	UEdGraph* ResolvedGraph = FGlobalSearchCore::Get().ResolveGraph(
		Blueprint,
		nullptr,
		TEXT("PersistentSearchGraph"),
		FGuid());

	TestEqual(TEXT("Graph is recovered without relying on a live weak pointer"), ResolvedGraph, Graph);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
