// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "InvertedSearchIndex.h"
#include "Misc/Char.h"
#include "Async/ParallelFor.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Algo/BinarySearch.h"

DEFINE_LOG_CATEGORY(LogGlobalSearchIndex);

// Static stop words that should not be indexed
const TSet<FString> FInvertedSearchIndex::StopWords = {
	TEXT("the"), TEXT("and"), TEXT("or"), TEXT("but"), TEXT("in"), TEXT("on"), TEXT("at"),
	TEXT("to"), TEXT("for"), TEXT("of"), TEXT("with"), TEXT("by"), TEXT("an"), TEXT("a"),
	TEXT("is"), TEXT("it"), TEXT("as"), TEXT("be"), TEXT("was"), TEXT("are"), TEXT("been"),
	TEXT("bp")
};

//========================================================================
// Lifecycle
//========================================================================

FInvertedSearchIndex::FInvertedSearchIndex()
	: bIndexBuilt(false)
{
}

FInvertedSearchIndex::~FInvertedSearchIndex()
{
	ClearIndex();
}

void FInvertedSearchIndex::ClearIndex()
{
	WordToIndices.Empty();
	SortedWords.Empty();
	bIndexBuilt = false;
}

//========================================================================
// Index Building (PARALLEL)
//========================================================================

// Helper struct for per-thread local data
struct FLocalIndexData
{
	TMap<FString, TArray<int32>> WordToIndices;
	TSet<FString> UniqueWords;

	void Reserve(int32 NumResults)
	{
		const int32 EstimatedWordsPerResult = 5;
		WordToIndices.Reserve(NumResults * EstimatedWordsPerResult);
		UniqueWords.Reserve(NumResults * EstimatedWordsPerResult);
	}
};

void FInvertedSearchIndex::BuildIndex(const TArray<FBlueprintSearchResult>& Results)
{
	const double StartTime = FPlatformTime::Seconds();

	UE_LOG(LogGlobalSearchIndex, Log, TEXT("Building SIMPLIFIED inverted index for %d results"), Results.Num());

	ClearIndex();

	if (Results.Num() == 0)
	{
		bIndexBuilt = true;
		return;
	}

	// Determine number of workers
	const int32 NumCores = FPlatformMisc::NumberOfCoresIncludingHyperthreads();
	const int32 NumWorkers = FMath::Clamp(NumCores - 1, 2, 8);
	const int32 ChunkSize = FMath::DivideAndRoundUp(Results.Num(), NumWorkers);

	UE_LOG(LogGlobalSearchIndex, Log, TEXT("Using %d parallel workers"), NumWorkers);

	// Create per-worker local data
	TArray<FLocalIndexData> WorkerData;
	WorkerData.SetNum(NumWorkers);

	for (int32 i = 0; i < NumWorkers; ++i)
	{
		const int32 WorkerStartIdx = i * ChunkSize;
		const int32 WorkerEndIdx = FMath::Min(WorkerStartIdx + ChunkSize, Results.Num());
		WorkerData[i].Reserve(WorkerEndIdx - WorkerStartIdx);
	}

	// Progress tracking
	TAtomic<int32> ProcessedCount(0);

	//====================================================================
	// PHASE 1: Parallel processing
	//====================================================================
	const double Phase1Start = FPlatformTime::Seconds();

	ParallelFor(NumWorkers, [&](int32 WorkerIndex)
	{
		const int32 StartIdx = WorkerIndex * ChunkSize;
		const int32 EndIdx = FMath::Min(StartIdx + ChunkSize, Results.Num());
		FLocalIndexData& LocalData = WorkerData[WorkerIndex];

		for (int32 i = StartIdx; i < EndIdx; ++i)
		{
			const FBlueprintSearchResult& Result = Results[i];

			// Tokenize
			TSet<FString> Words = TokenizeResult(Result);

			// Add prefixes for prefix search (max 16 chars for better long-name matching)
			FString DisplayNameLower = Result.DisplayName.ToLower();
			const int32 MaxPrefixLen = FMath::Min(16, DisplayNameLower.Len());
			for (int32 PrefixLen = 2; PrefixLen <= MaxPrefixLen; ++PrefixLen)
			{
				Words.Add(DisplayNameLower.Left(PrefixLen));
			}

			// Add to local index
			for (const FString& Word : Words)
			{
				if (ShouldIndexWord(Word))
				{
					TArray<int32>& Indices = LocalData.WordToIndices.FindOrAdd(Word);
					Indices.Add(i);
					LocalData.UniqueWords.Add(Word);
				}
			}

			// Progress
			int32 NewCount = ++ProcessedCount;
			if (NewCount % 100000 == 0)
			{
				UE_LOG(LogGlobalSearchIndex, Log, TEXT("Index progress: %d/%d (%.1f%%)"),
					NewCount, Results.Num(), (NewCount * 100.0f) / Results.Num());
			}
		}
	});

	const double Phase1End = FPlatformTime::Seconds();
	UE_LOG(LogGlobalSearchIndex, Log, TEXT("Phase 1 (parallel): %.2f seconds"), Phase1End - Phase1Start);

	//====================================================================
	// PHASE 2: Merge (memory-optimized)
	//====================================================================
	const double Phase2Start = FPlatformTime::Seconds();

	// Merge worker data directly into WordToIndices, freeing each worker immediately
	for (FLocalIndexData& LocalData : WorkerData)
	{
		for (auto& Pair : LocalData.WordToIndices)
		{
			TArray<int32>* ExistingIndices = WordToIndices.Find(Pair.Key);
			if (ExistingIndices)
			{
				ExistingIndices->Append(MoveTemp(Pair.Value));
			}
			else
			{
				WordToIndices.Add(MoveTemp(Pair.Key), MoveTemp(Pair.Value));
			}
		}
		// Free this worker's data immediately after merging to reduce peak memory
		LocalData.WordToIndices.Empty();
		LocalData.UniqueWords.Empty();
	}
	WorkerData.Empty();

	// Build sorted words array directly from WordToIndices keys (no intermediate TSet)
	WordToIndices.GetKeys(SortedWords);
	SortedWords.Sort();
	SortedWords.Shrink();

	// Shrink the main index to release over-allocated memory
	WordToIndices.Shrink();

	const double Phase2End = FPlatformTime::Seconds();
	UE_LOG(LogGlobalSearchIndex, Log, TEXT("Phase 2 (merge): %.2f seconds"), Phase2End - Phase2Start);

	bIndexBuilt = true;

	const double EndTime = FPlatformTime::Seconds();
	UE_LOG(LogGlobalSearchIndex, Log, TEXT("SIMPLIFIED index built in %.2f seconds: %d words, ~%.1f MB"),
		EndTime - StartTime, WordToIndices.Num(), GetMemoryUsage() / (1024.0f * 1024.0f));
}

void FInvertedSearchIndex::AddResult(const FBlueprintSearchResult& Result, int32 ResultIndex)
{
	TSet<FString> Words = TokenizeResult(Result);
	const FString DisplayNameLower = Result.DisplayName.ToLower();
	const int32 MaxPrefixLen = FMath::Min(16, DisplayNameLower.Len());
	for (int32 PrefixLen = 2; PrefixLen <= MaxPrefixLen; ++PrefixLen)
	{
		Words.Add(DisplayNameLower.Left(PrefixLen));
	}

	TArray<FString> NewWords;
	for (const FString& Word : Words)
	{
		if (!ShouldIndexWord(Word))
		{
			continue;
		}

		const bool bWasAlreadyIndexed = WordToIndices.Contains(Word);
		WordToIndices.FindOrAdd(Word).AddUnique(ResultIndex);
		if (!bWasAlreadyIndexed)
		{
			NewWords.Add(Word);
		}
	}

	if (!NewWords.IsEmpty())
	{
		SortedWords.Append(MoveTemp(NewWords));
		SortedWords.Sort();
	}
}

void FInvertedSearchIndex::AddResults(const TArray<FBlueprintSearchResult>& Results, const TArray<int32>& ResultIndices)
{
	TSet<FString> NewWords;

	for (int32 ResultIndex : ResultIndices)
	{
		if (!Results.IsValidIndex(ResultIndex))
		{
			continue;
		}

		const FBlueprintSearchResult& Result = Results[ResultIndex];
		TSet<FString> Words = TokenizeResult(Result);

		const FString DisplayNameLower = Result.DisplayName.ToLower();
		const int32 MaxPrefixLen = FMath::Min(16, DisplayNameLower.Len());
		for (int32 PrefixLen = 2; PrefixLen <= MaxPrefixLen; ++PrefixLen)
		{
			Words.Add(DisplayNameLower.Left(PrefixLen));
		}

		for (const FString& Word : Words)
		{
			if (!ShouldIndexWord(Word))
			{
				continue;
			}

			const bool bWasAlreadyIndexed = WordToIndices.Contains(Word);
			WordToIndices.FindOrAdd(Word).AddUnique(ResultIndex);
			if (!bWasAlreadyIndexed)
			{
				NewWords.Add(Word);
			}
		}
	}

	if (!NewWords.IsEmpty())
	{
		SortedWords.Append(NewWords.Array());
		SortedWords.Sort();
	}
}

void FInvertedSearchIndex::RemoveResultsByBlueprintPath(const FString& BlueprintPath, const TArray<FBlueprintSearchResult>& Results)
{
	// Find all indices that match this blueprint path
	TSet<int32> IndicesToRemove;
	for (int32 i = 0; i < Results.Num(); ++i)
	{
		if (Results[i].BlueprintPath == BlueprintPath)
		{
			IndicesToRemove.Add(i);
		}
	}

	if (IndicesToRemove.Num() == 0)
	{
		return;
	}

	RemoveResultsByIndices(IndicesToRemove);
	UE_LOG(LogGlobalSearchIndex, Verbose, TEXT("Removed %d results for: %s"), IndicesToRemove.Num(), *BlueprintPath);
}

void FInvertedSearchIndex::RemoveResultsByIndices(const TSet<int32>& IndicesToRemove)
{
	if (IndicesToRemove.IsEmpty())
	{
		return;
	}

	// Remove from all word entries
	TArray<FString> EmptyWords;
	for (auto& Pair : WordToIndices)
	{
		Pair.Value.RemoveAll([&IndicesToRemove](int32 Index) {
			return IndicesToRemove.Contains(Index);
		});

		if (Pair.Value.Num() == 0)
		{
			EmptyWords.Add(Pair.Key);
		}
	}

	// Remove empty words
	for (const FString& Word : EmptyWords)
	{
		WordToIndices.Remove(Word);
	}

	// Rebuild sorted words
	if (EmptyWords.Num() > 0)
	{
		TSet<FString> AllWords;
		WordToIndices.GetKeys(AllWords);
		SortedWords = AllWords.Array();
		SortedWords.Sort();
	}

}

//========================================================================
// Search
//========================================================================

void FInvertedSearchIndex::AppendTermMatches(const FString& Term, TSet<int32>& OutIndices) const
{
	if (Term.IsEmpty())
	{
		return;
	}

	const int32 StartIndex = Algo::LowerBound(SortedWords, Term);
	for (int32 WordIndex = StartIndex; WordIndex < SortedWords.Num(); ++WordIndex)
	{
		const FString& Word = SortedWords[WordIndex];
		if (!Word.StartsWith(Term))
		{
			break;
		}

		if (const TArray<int32>* Indices = WordToIndices.Find(Word))
		{
			for (int32 ResultIndex : *Indices)
			{
				OutIndices.Add(ResultIndex);
			}
		}
	}
}

TArray<int32> FInvertedSearchIndex::Search(const FString& Query, const TArray<FBlueprintSearchResult>& SourceResults, int32 MaxResults, const TSet<ESearchResultType>* TypeFilters) const
{
	TArray<int32> ResultIndices;

	if (Query.IsEmpty() || !bIndexBuilt)
	{
		return ResultIndices;
	}

	struct FQueryClause
	{
		FString NormalizedText;
		TSet<FString> QueryWords;
		enum class EAssetExtension : uint8
		{
			None,
			UAsset,
			UMap
		};
		EAssetExtension AssetExtension = EAssetExtension::None;
	};

	auto IsAssetFileResult = [](ESearchResultType Type)
	{
		switch (Type)
		{
		case ESearchResultType::Function:
		case ESearchResultType::Variable:
		case ESearchResultType::LocalVariable:
		case ESearchResultType::Event:
		case ESearchResultType::CustomEvent:
		case ESearchResultType::Macro:
		case ESearchResultType::Delegate:
		case ESearchResultType::Node:
		case ESearchResultType::Comment:
		case ESearchResultType::Class:
		case ESearchResultType::Actor:
		case ESearchResultType::LevelActor:
		case ESearchResultType::LevelLight:
		case ESearchResultType::LevelVolume:
		case ESearchResultType::LevelCamera:
		case ESearchResultType::LevelTrigger:
		case ESearchResultType::LevelSpawnPoint:
		case ESearchResultType::LevelNavigation:
		case ESearchResultType::LevelAudio:
		case ESearchResultType::LevelDecal:
		case ESearchResultType::LevelReflection:
		case ESearchResultType::AssetTag:
		case ESearchResultType::GameplayTag:
			return false;
		default:
			return true;
		}
	};

	// Whitespace and punctuation inside one clause are implicit AND. Only ||
	// creates alternatives. This mirrors the Content Browser's predictable
	// narrowing behavior and prevents dotted GameplayTags from degrading to OR.
	TArray<FString> RawClauses;
	Query.ParseIntoArray(RawClauses, TEXT("||"), true);

	TArray<FQueryClause> Clauses;
	TSet<int32> CandidateIndices;

	for (FString RawClause : RawClauses)
	{
		RawClause.TrimStartAndEndInline();
		if (RawClause.IsEmpty())
		{
			continue;
		}

		FQueryClause Clause;
		Clause.NormalizedText = RawClause.ToLower();
		if (Clause.NormalizedText.EndsWith(TEXT(".uasset")))
		{
			Clause.AssetExtension = FQueryClause::EAssetExtension::UAsset;
			Clause.NormalizedText = Clause.NormalizedText.LeftChop(7);
			Clause.NormalizedText.TrimStartAndEndInline();
		}
		else if (Clause.NormalizedText.EndsWith(TEXT(".umap")))
		{
			Clause.AssetExtension = FQueryClause::EAssetExtension::UMap;
			Clause.NormalizedText = Clause.NormalizedText.LeftChop(5);
			Clause.NormalizedText.TrimStartAndEndInline();
		}
		if (Clause.NormalizedText.Len() < 2 && Clause.AssetExtension == FQueryClause::EAssetExtension::None)
		{
			continue;
		}
		Clause.QueryWords = TokenizeString(Clause.NormalizedText);

		TArray<FString> ActiveWords;
		for (const FString& Word : Clause.QueryWords)
		{
			if (!StopWords.Contains(Word))
			{
				ActiveWords.Add(Word);
			}
		}

		TSet<int32> ClauseCandidates;
		bool bHasWordCandidates = false;
		for (const FString& Word : ActiveWords)
		{
			TSet<int32> WordCandidates;
			AppendTermMatches(Word, WordCandidates);

			if (!bHasWordCandidates)
			{
				ClauseCandidates = MoveTemp(WordCandidates);
				bHasWordCandidates = true;
			}
			else
			{
				ClauseCandidates = ClauseCandidates.Intersect(WordCandidates);
			}

			if (ClauseCandidates.IsEmpty())
			{
				break;
			}
		}

		// Also accept an exact/prefix compound representation. For example,
		// Status.Active can match an indexed StatusActive token without relaxing
		// either word independently.
		if (Clause.NormalizedText.Len() >= 2)
		{
			AppendTermMatches(Clause.NormalizedText, ClauseCandidates);
		}

		FString AlphanumericClause;
		for (TCHAR Character : Clause.NormalizedText)
		{
			if (FChar::IsAlnum(Character))
			{
				AlphanumericClause.AppendChar(Character);
			}
		}
		if (AlphanumericClause.Len() >= 3)
		{
			AppendTermMatches(AlphanumericClause, ClauseCandidates);
		}

		if (Clause.QueryWords.IsEmpty() && Clause.AssetExtension == FQueryClause::EAssetExtension::None)
		{
			Clause.QueryWords.Add(Clause.NormalizedText);
		}

		// Stop words deliberately do not have huge posting lists. If a clause only
		// consists of stop words (or just an extension), validate it against the
		// source rows below instead of silently returning no results.
		if (!bHasWordCandidates && ClauseCandidates.IsEmpty())
		{
			for (int32 ResultIndex = 0; ResultIndex < SourceResults.Num(); ++ResultIndex)
			{
				ClauseCandidates.Add(ResultIndex);
			}
		}

		CandidateIndices.Append(ClauseCandidates);
		Clauses.Add(MoveTemp(Clause));
	}

	if (Clauses.IsEmpty())
	{
		return ResultIndices;
	}

	// Score candidates
	TArray<TPair<int32, float>> ScoredResults;
	ScoredResults.Reserve(CandidateIndices.Num());

	for (int32 Idx : CandidateIndices)
	{
		if (SourceResults.IsValidIndex(Idx))
		{
			// Skip soft-deleted entries (empty DisplayName from index preservation)
			if (SourceResults[Idx].DisplayName.IsEmpty())
			{
				continue;
			}
			// Apply the type filter HERE, BEFORE the score-based cap below. Otherwise the
			// cap keeps the top-scored candidates regardless of type (e.g. all the common
			// "Health*" variables), and filtering out that type afterwards can leave
			// nothing — even though lower-scored matches of the wanted type existed
			// (that's why "Health" with Variables unchecked returned nothing).
			if (TypeFilters && !TypeFilters->Contains(SourceResults[Idx].Type))
			{
				continue;
			}
			float Score = 0.0f;
			for (const FQueryClause& Clause : Clauses)
			{
				const FBlueprintSearchResult& Result = SourceResults[Idx];
				if ((Clause.AssetExtension == FQueryClause::EAssetExtension::UMap && Result.Type != ESearchResultType::Map) ||
					(Clause.AssetExtension == FQueryClause::EAssetExtension::UAsset &&
						(Result.Type == ESearchResultType::Map || !IsAssetFileResult(Result.Type))))
				{
					continue;
				}

				const bool bSearchTagValue = Result.Type == ESearchResultType::AssetTag ||
					Result.Type == ESearchResultType::GameplayTag;
				auto FieldMatchesWord = [this](const FString& Text, const FString& Word)
				{
					if (!StopWords.Contains(Word))
					{
						return Text.Contains(Word, ESearchCase::IgnoreCase);
					}

					// Stop words are intentionally absent from the posting lists, but they
					// still carry meaning in a query (GetHealth vs SetHealth). Match them
					// at token boundaries so "get" does not accidentally match "Budget".
					for (const FString& Token : TokenizeString(Text))
					{
						if (Token.StartsWith(Word))
						{
							return true;
						}
					}
					return false;
				};
				bool bHasDirectTerm = Clause.QueryWords.IsEmpty();
				bool bAllTermsMatch = true;
				for (const FString& Word : Clause.QueryWords)
				{
					const bool bDirectMatch = FieldMatchesWord(Result.DisplayName, Word) ||
						(bSearchTagValue && FieldMatchesWord(Result.ContextInfo, Word));
					bHasDirectTerm |= bDirectMatch;
					if (!bDirectMatch && !FieldMatchesWord(Result.OwnerBlueprintName, Word))
					{
						bAllTermsMatch = false;
						break;
					}
				}
				if (!bAllTermsMatch || !bHasDirectTerm)
				{
					continue;
				}

				const float ClauseScore = Clause.QueryWords.IsEmpty()
					? 1.0f
					: CalculateRelevanceScore(Result, Clause.QueryWords, Clause.NormalizedText);
				Score = FMath::Max(Score, ClauseScore);
			}

			// Relevance floor: drop candidates with no real textual match. The candidate set
			// is generated from loose prefix/compound lookups, so unrelated entries slip in;
			// CalculateRelevanceScore returns 0 when nothing genuinely matched. Pure query-time
			// guard — no impact on indexing.
			if (Score <= 0.0f)
			{
				continue;
			}

			ScoredResults.Add(TPair<int32, float>(Idx, Score));
		}
	}

	// Sort by score
	ScoredResults.Sort([&SourceResults](const TPair<int32, float>& A, const TPair<int32, float>& B) {
		if (!FMath::IsNearlyEqual(A.Value, B.Value))
		{
			return A.Value > B.Value;
		}
		const int32 NameComparison = SourceResults[A.Key].DisplayName.Compare(SourceResults[B.Key].DisplayName);
		return NameComparison != 0 ? NameComparison < 0 : A.Key < B.Key;
	});

	// Return top results
	int32 NumResults = MaxResults > 0 ? FMath::Min(MaxResults, ScoredResults.Num()) : ScoredResults.Num();
	ResultIndices.Reserve(NumResults);

	for (int32 i = 0; i < NumResults; ++i)
	{
		ResultIndices.Add(ScoredResults[i].Key);
	}

	return ResultIndices;
}

TArray<int32> FInvertedSearchIndex::SearchWithFuzzy(const FString& Query, const TArray<FBlueprintSearchResult>& SourceResults, int32 MaxResults, float FuzzyThreshold) const
{
	// First get exact/prefix matches
	const int32 ExactSearchLimit = MaxResults > 0 ? MaxResults * 2 : 0;
	TArray<int32> ExactResults = Search(Query, SourceResults, ExactSearchLimit); // Get more for fuzzy filtering
	const TSet<FString> ParsedQueryWords = TokenizeString(Query);
	const FString LowerQueryForSyntax = Query.ToLower();
	const bool bStructuredQuery = Query.Contains(TEXT("||")) || ParsedQueryWords.Num() > 1 ||
		LowerQueryForSyntax.EndsWith(TEXT(".uasset")) || LowerQueryForSyntax.EndsWith(TEXT(".umap"));
	if (bStructuredQuery)
	{
		if (MaxResults > 0 && ExactResults.Num() > MaxResults)
		{
			ExactResults.SetNum(MaxResults);
		}
		return ExactResults;
	}

	if (MaxResults > 0 && ExactResults.Num() >= MaxResults)
	{
		ExactResults.SetNum(MaxResults);
		return ExactResults;
	}

	// If not enough exact matches, apply fuzzy to candidates
	FString NormalizedQuery = Query.ToLower();

	// Get more candidates for fuzzy matching
	TSet<int32> AllCandidates;
	for (int32 Idx : ExactResults)
	{
		AllCandidates.Add(Idx);
	}

	// Evaluate a bounded lexical range instead of the complete vocabulary. Most
	// useful typo matches retain the first character; the length bound removes
	// words that cannot possibly meet the configured similarity threshold.
	const FString FuzzyPrefix = NormalizedQuery.Left(1);
	const int32 StartWordIndex = Algo::LowerBound(SortedWords, FuzzyPrefix);
	const int32 MaxLengthDelta = FMath::Max(1, FMath::CeilToInt(NormalizedQuery.Len() * (1.0f - FuzzyThreshold)));
	const int32 MaxWordsToEvaluate = 4096;
	const int32 MaxCandidateResults = MaxResults > 0 ? FMath::Max(MaxResults * 10, 100) : 10000;
	int32 EvaluatedWords = 0;

	for (int32 WordIndex = StartWordIndex; WordIndex < SortedWords.Num() && EvaluatedWords < MaxWordsToEvaluate; ++WordIndex)
	{
		const FString& CandidateWord = SortedWords[WordIndex];
		if (!CandidateWord.StartsWith(FuzzyPrefix))
		{
			break;
		}

		if (FMath::Abs(CandidateWord.Len() - NormalizedQuery.Len()) > MaxLengthDelta)
		{
			continue;
		}

		++EvaluatedWords;
		const float Similarity = LevenshteinSimilarity(NormalizedQuery, CandidateWord);
		if (Similarity >= FuzzyThreshold)
		{
			if (const TArray<int32>* CandidateIndices = WordToIndices.Find(CandidateWord))
			{
				for (int32 Idx : *CandidateIndices)
				{
					AllCandidates.Add(Idx);
				}
			}
		}

		if (AllCandidates.Num() >= MaxCandidateResults)
		{
			break;
		}
	}

	// Score all candidates with fuzzy bonus
	TArray<TPair<int32, float>> ScoredResults;
	ScoredResults.Reserve(AllCandidates.Num());

	TSet<FString> QueryWords = TokenizeString(NormalizedQuery);
	if (QueryWords.Num() == 0)
	{
		QueryWords.Add(NormalizedQuery);
	}

	for (int32 Idx : AllCandidates)
	{
		if (!SourceResults.IsValidIndex(Idx))
		{
			continue;
		}

		const FBlueprintSearchResult& Result = SourceResults[Idx];

		// Skip soft-deleted entries (empty DisplayName from index preservation)
		if (Result.DisplayName.IsEmpty())
		{
			continue;
		}

		// Base score
		float Score = CalculateRelevanceScore(Result, QueryWords, NormalizedQuery);

		// Fuzzy matching must be direct as well. OwnerBlueprintName is indexed for
		// compound context queries, but an owner-only typo match must not surface
		// every child symbol in that Blueprint.
		const FString DisplayNameLower = Result.DisplayName.ToLower();
		float FuzzySimilarity = LevenshteinSimilarity(NormalizedQuery, DisplayNameLower);
		for (const FString& DisplayToken : TokenizeString(Result.DisplayName))
		{
			FuzzySimilarity = FMath::Max(
				FuzzySimilarity,
				LevenshteinSimilarity(NormalizedQuery, DisplayToken));
		}
		if (Score <= 0.0f && FuzzySimilarity < FuzzyThreshold)
		{
			continue;
		}
		Score += FuzzySimilarity * 100.0f;

		ScoredResults.Add(TPair<int32, float>(Idx, Score));
	}

	// Sort by score
	ScoredResults.Sort([&SourceResults](const TPair<int32, float>& A, const TPair<int32, float>& B) {
		if (!FMath::IsNearlyEqual(A.Value, B.Value))
		{
			return A.Value > B.Value;
		}
		const int32 NameComparison = SourceResults[A.Key].DisplayName.Compare(SourceResults[B.Key].DisplayName);
		return NameComparison != 0 ? NameComparison < 0 : A.Key < B.Key;
	});

	// Return top results
	TArray<int32> ResultIndices;
	int32 NumResults = MaxResults > 0 ? FMath::Min(MaxResults, ScoredResults.Num()) : ScoredResults.Num();
	ResultIndices.Reserve(NumResults);

	for (int32 i = 0; i < NumResults; ++i)
	{
		ResultIndices.Add(ScoredResults[i].Key);
	}

	return ResultIndices;
}

//========================================================================
// Autocomplete (Binary Search)
//========================================================================

TArray<FString> FInvertedSearchIndex::GetAutocompleteSuggestions(const FString& Prefix, int32 MaxResults) const
{
	TArray<FString> Suggestions;

	if (Prefix.IsEmpty() || SortedWords.Num() == 0)
	{
		return Suggestions;
	}

	FString LowerPrefix = Prefix.ToLower();

	// Binary search for first word >= prefix
	int32 StartIdx = Algo::LowerBound(SortedWords, LowerPrefix);

	// Collect words that start with prefix
	for (int32 i = StartIdx; i < SortedWords.Num() && Suggestions.Num() < MaxResults; ++i)
	{
		if (SortedWords[i].StartsWith(LowerPrefix))
		{
			Suggestions.Add(SortedWords[i]);
		}
		else
		{
			break; // No more matches (array is sorted)
		}
	}

	return Suggestions;
}

//========================================================================
// Tokenization
//========================================================================

TSet<FString> FInvertedSearchIndex::TokenizeResult(const FBlueprintSearchResult& Result) const
{
	TSet<FString> Words;
	const bool bSearchTagValue = Result.Type == ESearchResultType::AssetTag ||
		Result.Type == ESearchResultType::GameplayTag;

	Words.Append(TokenizeString(Result.DisplayName));
	Words.Append(TokenizeString(Result.OwnerBlueprintName));
	if (bSearchTagValue)
	{
		Words.Append(TokenizeString(Result.ContextInfo));
	}

	// Generate compound tokens for cross-boundary matching
	// This allows queries like "GameInstance" to match "BP_ParcelGameInstance"
	// and "InteractEnd" to match "Interact End"
	auto GenerateCompoundTokens = [this, &Words](const FString& Name)
	{
		if (Name.IsEmpty()) return;

		TArray<FString> OrderedWords = TokenizeStringOrdered(Name);

		if (OrderedWords.Num() >= 2)
		{
			const int32 MaxWords = FMath::Min(OrderedWords.Num(), 6);

			for (int32 StartIdx = 0; StartIdx < MaxWords; ++StartIdx)
			{
				FString Compound;
				for (int32 EndIdx = StartIdx; EndIdx < MaxWords; ++EndIdx)
				{
					Compound.Append(OrderedWords[EndIdx]);
					if (EndIdx > StartIdx && Compound.Len() >= 3)
					{
						Words.Add(Compound);
					}
				}
			}
		}
	};

	GenerateCompoundTokens(Result.DisplayName);
	GenerateCompoundTokens(Result.OwnerBlueprintName);
	if (bSearchTagValue)
	{
		GenerateCompoundTokens(Result.ContextInfo);
	}

	// Also add the full normalized name (alphanumeric only, lowercase)
	// This enables prefix matching: "bpstackedcoins" matches query prefix "bpstackedc"
	auto AddNormalizedFullName = [&Words](const FString& Name)
	{
		if (!Name.IsEmpty())
		{
			FString NormalizedFullName;
			FString LowerName = Name.ToLower();
			for (TCHAR c : LowerName)
			{
				if (FChar::IsAlnum(c))
				{
					NormalizedFullName.AppendChar(c);
				}
			}
			if (NormalizedFullName.Len() >= 3)
			{
				Words.Add(NormalizedFullName);
			}
		}
	};

	AddNormalizedFullName(Result.DisplayName);
	AddNormalizedFullName(Result.OwnerBlueprintName);
	if (bSearchTagValue)
	{
		AddNormalizedFullName(Result.ContextInfo);
	}

	return Words;
}

TSet<FString> FInvertedSearchIndex::TokenizeString(const FString& Input) const
{
	TSet<FString> Words;

	if (Input.IsEmpty())
	{
		return Words;
	}

	FString LowerInput = Input.ToLower();
	FString CurrentWord;
	bool bPrevWasLower = false;

	for (int32 i = 0; i < LowerInput.Len(); ++i)
	{
		TCHAR Char = LowerInput[i];
		TCHAR OriginalChar = Input[i];

		if (FChar::IsAlnum(Char))
		{
			bool bIsUpper = FChar::IsUpper(OriginalChar);
			if (bPrevWasLower && bIsUpper && CurrentWord.Len() > 0)
			{
				if (CurrentWord.Len() >= 2)
				{
					Words.Add(CurrentWord);
				}
				CurrentWord.Empty();
			}

			CurrentWord.AppendChar(Char);
			bPrevWasLower = FChar::IsLower(OriginalChar);
		}
		else
		{
			if (CurrentWord.Len() >= 2)
			{
				Words.Add(CurrentWord);
			}
			CurrentWord.Empty();
			bPrevWasLower = false;
		}
	}

	if (CurrentWord.Len() >= 2)
	{
		Words.Add(CurrentWord);
	}

	return Words;
}

TArray<FString> FInvertedSearchIndex::TokenizeStringOrdered(const FString& Input) const
{
	TArray<FString> Words;

	if (Input.IsEmpty())
	{
		return Words;
	}

	FString LowerInput = Input.ToLower();
	FString CurrentWord;
	bool bPrevWasLower = false;

	for (int32 i = 0; i < LowerInput.Len(); ++i)
	{
		TCHAR Char = LowerInput[i];
		TCHAR OriginalChar = Input[i];

		if (FChar::IsAlnum(Char))
		{
			bool bIsUpper = FChar::IsUpper(OriginalChar);
			if (bPrevWasLower && bIsUpper && CurrentWord.Len() > 0)
			{
				Words.Add(CurrentWord);
				CurrentWord.Empty();
			}

			CurrentWord.AppendChar(Char);
			bPrevWasLower = FChar::IsLower(OriginalChar);
		}
		else
		{
			if (CurrentWord.Len() > 0)
			{
				Words.Add(CurrentWord);
			}
			CurrentWord.Empty();
			bPrevWasLower = false;
		}
	}

	if (CurrentWord.Len() > 0)
	{
		Words.Add(CurrentWord);
	}

	return Words;
}

bool FInvertedSearchIndex::ShouldIndexWord(const FString& Word) const
{
	return Word.Len() >= 2 && !StopWords.Contains(Word);
}

//========================================================================
// Fuzzy Matching (Levenshtein - On Demand)
//========================================================================

int32 FInvertedSearchIndex::LevenshteinDistance(const FString& A, const FString& B)
{
	const int32 LenA = A.Len();
	const int32 LenB = B.Len();

	if (LenA == 0) return LenB;
	if (LenB == 0) return LenA;

	// Use two rows instead of full matrix (memory optimization)
	TArray<int32> PrevRow;
	TArray<int32> CurrRow;
	PrevRow.SetNumUninitialized(LenB + 1);
	CurrRow.SetNumUninitialized(LenB + 1);

	for (int32 j = 0; j <= LenB; ++j)
	{
		PrevRow[j] = j;
	}

	for (int32 i = 1; i <= LenA; ++i)
	{
		CurrRow[0] = i;

		for (int32 j = 1; j <= LenB; ++j)
		{
			int32 Cost = (A[i - 1] == B[j - 1]) ? 0 : 1;
			CurrRow[j] = FMath::Min3(
				PrevRow[j] + 1,      // Deletion
				CurrRow[j - 1] + 1,  // Insertion
				PrevRow[j - 1] + Cost // Substitution
			);
		}

		Swap(PrevRow, CurrRow);
	}

	return PrevRow[LenB];
}

float FInvertedSearchIndex::LevenshteinSimilarity(const FString& A, const FString& B)
{
	if (A.IsEmpty() && B.IsEmpty())
	{
		return 1.0f;
	}

	int32 Distance = LevenshteinDistance(A, B);
	int32 MaxLen = FMath::Max(A.Len(), B.Len());

	return 1.0f - (static_cast<float>(Distance) / static_cast<float>(MaxLen));
}

//========================================================================
// Scoring
//========================================================================

float FInvertedSearchIndex::CalculateRelevanceScore(const FBlueprintSearchResult& Result, const TSet<FString>& QueryWords, const FString& OriginalQuery) const
{
	float Score = 0.0f;

	FString DisplayNameLower = Result.DisplayName.ToLower();
	FString OwnerNameLower = Result.OwnerBlueprintName.ToLower();
	const bool bSearchTagValue = Result.Type == ESearchResultType::AssetTag ||
		Result.Type == ESearchResultType::GameplayTag;
	const FString ContextInfoLower = bSearchTagValue ? Result.ContextInfo.ToLower() : FString();
	const FString DirectSearchText = bSearchTagValue
		? DisplayNameLower + TEXT(" ") + ContextInfoLower
		: DisplayNameLower;

	// Build normalized versions (alphanumeric only) for cross-boundary matching
	FString NormalizedDisplayName;
	for (TCHAR c : DirectSearchText)
	{
		if (FChar::IsAlnum(c))
		{
			NormalizedDisplayName.AppendChar(c);
		}
	}

	FString NormalizedQuery;
	for (TCHAR c : OriginalQuery)
	{
		if (FChar::IsAlnum(c))
		{
			NormalizedQuery.AppendChar(c);
		}
	}

	// Whole-word (camelCase / underscore token) match detection. A query that equals a
	// COMPLETE word inside the name — e.g. "health" inside "SetHealth", "GetHealth",
	// "PurgeHealth" or "Health_642" — is a strong signal, far stronger than a mid-string
	// substring. Without this tier such symbols only get the weak "contains" score (500)
	// and, for a common token like "health", get cut below the result cap by everything
	// that merely STARTS WITH the query. TokenizeString splits camelCase so "SetHealth"
	// yields {set, health}.
	bool bWholeWordMatch = false;
	{
		TSet<FString> DisplayTokens = TokenizeString(Result.DisplayName);
		if (bSearchTagValue)
		{
			DisplayTokens.Append(TokenizeString(Result.ContextInfo));
		}
		for (const FString& Word : QueryWords)
		{
			if (DisplayTokens.Contains(Word))
			{
				bWholeWordMatch = true;
				break;
			}
		}
	}

	// Track whether there was a DIRECT textual match on the result itself. The owner name
	// is useful context for compound queries ("fly calculate"), but an owner-only match
	// must not turn every node in BP_Fly_* into an independent result for "fly".
	bool bAnyTextMatch = bWholeWordMatch;

	// Exact match (highest priority)
	if (DisplayNameLower == OriginalQuery || ContextInfoLower == OriginalQuery || NormalizedDisplayName == NormalizedQuery)
	{
		Score += 2000.0f;
		bAnyTextMatch = true;
	}
	// Starts with query
	else if (DisplayNameLower.StartsWith(OriginalQuery) || ContextInfoLower.StartsWith(OriginalQuery) || NormalizedDisplayName.StartsWith(NormalizedQuery))
	{
		Score += 1000.0f;
		// Shorter names that start with query are more relevant
		Score += (100.0f - FMath::Min(100.0f, static_cast<float>(DisplayNameLower.Len())));
		bAnyTextMatch = true;
	}
	// Whole-word token match (query is a complete word inside the name) — ranks just
	// under "starts with" so e.g. "Health" surfaces Get/Set/PurgeHealth prominently.
	else if (bWholeWordMatch)
	{
		Score += 800.0f;
	}
	// Contains query as substring (check both raw and normalized)
	else if (DisplayNameLower.Contains(OriginalQuery) || ContextInfoLower.Contains(OriginalQuery) || NormalizedDisplayName.Contains(NormalizedQuery))
	{
		Score += 500.0f;
		bAnyTextMatch = true;
	}

	// All-words-match bonus: big bonus when ALL query words appear in DisplayName
	if (QueryWords.Num() > 1)
	{
		bool bAllWordsMatch = true;
		for (const FString& Word : QueryWords)
		{
			if (!DirectSearchText.Contains(Word))
			{
				bAllWordsMatch = false;
				break;
			}
		}
		if (bAllWordsMatch)
		{
			Score += 200.0f;
		}
	}

	// Individual word matches
	for (const FString& Word : QueryWords)
	{
		if (DirectSearchText.Contains(Word))
		{
			Score += 15.0f;
			bAnyTextMatch = true;
		}
		if (OwnerNameLower.Contains(Word))
		{
			Score += 5.0f;
		}
	}

	// No direct match → not a standalone result. Owner-only candidates remain in the index
	// so they can participate in compound context queries when another word matches the
	// result name, but they are discarded for a query such as just "fly".
	if (!bAnyTextMatch)
	{
		return 0.0f;
	}

	// Type bonuses (only reached when there was a real textual match)
	switch (Result.Type)
	{
	case ESearchResultType::Function:
	case ESearchResultType::Variable:
	case ESearchResultType::Event:
		Score += 20.0f;
		break;
	case ESearchResultType::Blueprint:
		Score += 15.0f;
		break;
	default:
		break;
	}

	return Score;
}

//========================================================================
// Serialization (SIMPLE!)
//========================================================================

void FInvertedSearchIndex::Serialize(FArchive& Ar)
{
	const int32 SERIALIZATION_VERSION = 5; // AssetTag values are now part of the vocabulary

	if (Ar.IsSaving())
	{
		int32 Version = SERIALIZATION_VERSION;
		Ar << Version;

		// Save word index
		int32 NumWords = WordToIndices.Num();
		Ar << NumWords;

		for (auto& Pair : WordToIndices)
		{
			FString Word = Pair.Key;
			Ar << Word;
			Ar << Pair.Value;
		}

		// Save sorted words
		Ar << SortedWords;

		Ar << bIndexBuilt;

		UE_LOG(LogGlobalSearchIndex, Log, TEXT("Serialized SIMPLIFIED index: %d words"), NumWords);
	}
	else if (Ar.IsLoading())
	{
		ClearIndex();

		int32 Version;
		Ar << Version;

		if (Version != SERIALIZATION_VERSION)
		{
			UE_LOG(LogGlobalSearchIndex, Warning, TEXT("Index version mismatch (got %d, expected %d), will rebuild"),
				Version, SERIALIZATION_VERSION);
			return;
		}

		// Load word index
		int32 NumWords;
		Ar << NumWords;
		WordToIndices.Reserve(NumWords);

		for (int32 i = 0; i < NumWords; ++i)
		{
			FString Word;
			Ar << Word;
			TArray<int32> Indices;
			Ar << Indices;
			WordToIndices.Add(MoveTemp(Word), MoveTemp(Indices));
		}

		// Load sorted words
		Ar << SortedWords;

		Ar << bIndexBuilt;

		UE_LOG(LogGlobalSearchIndex, Log, TEXT("Loaded SIMPLIFIED index: %d words"), NumWords);
	}
}

//========================================================================
// Memory Usage
//========================================================================

int64 FInvertedSearchIndex::GetMemoryUsage() const
{
	int64 MemoryUsage = 0;

	// WordToIndices
	for (const auto& Pair : WordToIndices)
	{
		MemoryUsage += Pair.Key.GetAllocatedSize();
		MemoryUsage += Pair.Value.GetAllocatedSize();
	}
	MemoryUsage += WordToIndices.GetAllocatedSize();

	// SortedWords
	for (const FString& Word : SortedWords)
	{
		MemoryUsage += Word.GetAllocatedSize();
	}
	MemoryUsage += SortedWords.GetAllocatedSize();

	return MemoryUsage;
}
