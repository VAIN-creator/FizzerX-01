// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "BlueprintSearchData.h"

class AActor;
class UWorld;
class ULevel;

/**
 * Actor search scope for filtering
 */
enum class EActorSearchScope : uint8
{
	AllLevels,
	CurrentLevelAndSublevels
};

/**
 * Struct to hold level actor search result data
 */
struct FLevelActorSearchResult
{
	TWeakObjectPtr<AActor> Actor;
	FString ActorLabel;
	FString ActorClass;
	FString LevelName;
	FVector Location;
	ESearchResultType Type;

	FLevelActorSearchResult()
		: Location(FVector::ZeroVector)
		, Type(ESearchResultType::Actor)
	{
	}

	bool IsValid() const
	{
		return Actor.IsValid();
	}
};

/**
 * Indexer for level actors - enables searching actors in the current world
 * Supports 80+ actor types including lights, volumes, audio, cameras, etc.
 */
class FLevelActorIndexer
{
public:
	FLevelActorIndexer();
	~FLevelActorIndexer();

	/** Initialize delegates and index current world */
	void Initialize();

	/** Shutdown and cleanup */
	void Shutdown();

	/** Index all actors in the current world */
	void IndexCurrentWorld();

	/** Index actors in a specific level */
	void IndexLevel(ULevel* Level);

	/** Search for actors matching the query */
	TArray<TSharedPtr<FBlueprintSearchResult>> Search(const FString& Query, int32 MaxResults = 50);

	/** Set the actor search scope */
	void SetActorScope(EActorSearchScope Scope) { CurrentScope = Scope; }

	/** Get the current actor scope */
	EActorSearchScope GetActorScope() const { return CurrentScope; }

	/** Check if indexing is complete */
	bool IsIndexingComplete() const { return bIsIndexingComplete; }

	/** Get total number of indexed actors */
	int32 GetIndexedActorCount() const { return IndexedActors.Num(); }

	/** Force reindex */
	void ForceReindex();

private:
	/** Check if an actor should be indexed */
	bool IsSearchableActor(AActor* Actor) const;

	/** Get the search result type for an actor */
	ESearchResultType GetActorType(AActor* Actor) const;

	/** Get display name for an actor */
	FString GetActorDisplayName(AActor* Actor) const;

	/** Handle actor spawned */
	void OnActorSpawned(AActor* Actor);

	/** Handle actor deleted */
	void OnActorDeleted(AActor* Actor);

	/** Refresh mutable actor metadata (label, class, level and position) */
	void OnActorUpdated(AActor* Actor);

	/** Handle map changed (called by FEditorDelegates::MapChange) */
	void OnMapChanged(uint32 MapChangeFlags);

	/** Handle level added to world */
	void OnLevelAddedToWorld(ULevel* Level, UWorld* World);

	/** Handle level removed from world */
	void OnLevelRemovedFromWorld(ULevel* Level, UWorld* World);

private:
	/** All indexed actors */
	TArray<FLevelActorSearchResult> IndexedActors;

	/** Current search scope */
	EActorSearchScope CurrentScope = EActorSearchScope::AllLevels;

	/** Is indexing complete */
	bool bIsIndexingComplete = false;

	/** Has been initialized */
	bool bIsInitialized = false;

	/** Delegate handles */
	FDelegateHandle OnActorSpawnedHandle;
	FDelegateHandle OnActorDeletedHandle;
	FDelegateHandle OnActorLabelChangedHandle;
	FDelegateHandle OnWorldChangedHandle;
	FDelegateHandle OnLevelAddedHandle;
	FDelegateHandle OnLevelRemovedHandle;
};
