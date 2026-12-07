// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "LevelActorIndexer.h"
#include "GlobalSearchPro.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "GameFramework/Actor.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "Misc/CoreDelegates.h"
#include "Misc/EngineVersionComparison.h"

// Lights
#include "Engine/PointLight.h"
#include "Engine/SpotLight.h"
#include "Engine/DirectionalLight.h"
#include "Engine/RectLight.h"
#include "Engine/SkyLight.h"
#include "Components/LightComponent.h"

// Volumes
#include "GameFramework/Volume.h"
#include "Engine/TriggerVolume.h"
#include "Engine/BlockingVolume.h"
#include "PhysicsEngine/PhysicsConstraintActor.h"
#include "Engine/PostProcessVolume.h"
#include "Sound/AudioVolume.h"

// Audio
#include "Sound/AmbientSound.h"

// Camera
#include "Camera/CameraActor.h"

// Visual
#include "Engine/DecalActor.h"
#include "Engine/ExponentialHeightFog.h"
#include "Components/ReflectionCaptureComponent.h"
#include "Engine/ReflectionCapture.h"

// Gameplay
#include "GameFramework/PlayerStart.h"
#include "Engine/TargetPoint.h"
#include "Engine/Note.h"

// Splines
#include "Components/SplineComponent.h"

FLevelActorIndexer::FLevelActorIndexer()
{
}

FLevelActorIndexer::~FLevelActorIndexer()
{
	Shutdown();
}

void FLevelActorIndexer::Initialize()
{
	if (bIsInitialized)
	{
		return;
	}

	// Register for world change events
	if (GEditor)
	{
		OnWorldChangedHandle = FEditorDelegates::MapChange.AddRaw(this, &FLevelActorIndexer::OnMapChanged);
	}
	if (GEngine)
	{
		OnActorSpawnedHandle = GEngine->OnLevelActorAdded().AddRaw(this, &FLevelActorIndexer::OnActorSpawned);
		OnActorDeletedHandle = GEngine->OnLevelActorDeleted().AddRaw(this, &FLevelActorIndexer::OnActorDeleted);
	}
	OnActorLabelChangedHandle = FCoreDelegates::OnActorLabelChanged.AddRaw(this, &FLevelActorIndexer::OnActorUpdated);

	// Register for level streaming events
	OnLevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddRaw(this, &FLevelActorIndexer::OnLevelAddedToWorld);
	OnLevelRemovedHandle = FWorldDelegates::LevelRemovedFromWorld.AddRaw(this, &FLevelActorIndexer::OnLevelRemovedFromWorld);

	bIsInitialized = true;

	// Index current world
	IndexCurrentWorld();
}

void FLevelActorIndexer::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}

	// Unregister delegates
	if (OnWorldChangedHandle.IsValid())
	{
		FEditorDelegates::MapChange.Remove(OnWorldChangedHandle);
		OnWorldChangedHandle.Reset();
	}

	if (GEngine && OnActorSpawnedHandle.IsValid())
	{
		GEngine->OnLevelActorAdded().Remove(OnActorSpawnedHandle);
		OnActorSpawnedHandle.Reset();
	}

	if (GEngine && OnActorDeletedHandle.IsValid())
	{
		GEngine->OnLevelActorDeleted().Remove(OnActorDeletedHandle);
		OnActorDeletedHandle.Reset();
	}

	if (OnActorLabelChangedHandle.IsValid())
	{
		FCoreDelegates::OnActorLabelChanged.Remove(OnActorLabelChangedHandle);
		OnActorLabelChangedHandle.Reset();
	}

	if (OnLevelAddedHandle.IsValid())
	{
		FWorldDelegates::LevelAddedToWorld.Remove(OnLevelAddedHandle);
		OnLevelAddedHandle.Reset();
	}

	if (OnLevelRemovedHandle.IsValid())
	{
		FWorldDelegates::LevelRemovedFromWorld.Remove(OnLevelRemovedHandle);
		OnLevelRemovedHandle.Reset();
	}

	// Clear indexed actors
	IndexedActors.Empty();

	bIsInitialized = false;
	bIsIndexingComplete = false;
}

void FLevelActorIndexer::IndexCurrentWorld()
{
	IndexedActors.Empty();
	bIsIndexingComplete = false;

	UWorld* World = nullptr;

	// Try to get the editor world
	if (GEditor)
	{
		World = GEditor->GetEditorWorldContext().World();
	}

	if (!World)
	{
		UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: No world available for actor indexing"));
		bIsIndexingComplete = true;
		return;
	}

	// Index all levels
	for (ULevel* Level : World->GetLevels())
	{
		if (Level)
		{
			IndexLevel(Level);
		}
	}

	bIsIndexingComplete = true;
}

void FLevelActorIndexer::IndexLevel(ULevel* Level)
{
	if (!Level)
	{
		return;
	}

	FString LevelName = Level->GetOuter() ? Level->GetOuter()->GetName() : TEXT("Unknown");

	for (AActor* Actor : Level->Actors)
	{
		if (!Actor || !IsSearchableActor(Actor))
		{
			continue;
		}

		FLevelActorSearchResult Result;
		Result.Actor = Actor;
		Result.ActorLabel = GetActorDisplayName(Actor);
		Result.ActorClass = Actor->GetClass()->GetName();
		Result.LevelName = LevelName;
		Result.Location = Actor->GetActorLocation();
		Result.Type = GetActorType(Actor);

		IndexedActors.Add(Result);
	}
}

TArray<TSharedPtr<FBlueprintSearchResult>> FLevelActorIndexer::Search(const FString& Query, int32 MaxResults)
{
	TArray<TSharedPtr<FBlueprintSearchResult>> Results;

	if (Query.IsEmpty())
	{
		return Results;
	}

	FString LowerQuery = Query.ToLower();

	for (const FLevelActorSearchResult& ActorResult : IndexedActors)
	{
		if (!ActorResult.IsValid())
		{
			continue;
		}

		if (CurrentScope == EActorSearchScope::CurrentLevelAndSublevels && GEditor)
		{
			UWorld* EditorWorld = GEditor->GetEditorWorldContext().World();
			AActor* Actor = ActorResult.Actor.Get();
			if (!EditorWorld || !Actor || Actor->GetWorld() != EditorWorld)
			{
				continue;
			}
		}

		// Check if actor matches query
		bool bMatches = false;

		FString LowerLabel = ActorResult.ActorLabel.ToLower();
		FString LowerClass = ActorResult.ActorClass.ToLower();

		if (LowerLabel.Contains(LowerQuery) || LowerClass.Contains(LowerQuery))
		{
			bMatches = true;
		}

		if (bMatches)
		{
			TSharedPtr<FBlueprintSearchResult> Result = MakeShared<FBlueprintSearchResult>();
			Result->Type = ActorResult.Type;
			Result->DisplayName = ActorResult.ActorLabel;
			Result->ContextInfo = FString::Printf(TEXT("%s | %s"), *ActorResult.ActorClass, *ActorResult.LevelName);
			Result->BlueprintPath = ActorResult.LevelName;
			Result->Asset = ActorResult.Actor.Get();

			// Calculate score
			if (LowerLabel.Equals(LowerQuery))
			{
				Result->Score = 100.0f;
			}
			else if (LowerLabel.StartsWith(LowerQuery))
			{
				Result->Score = 80.0f;
			}
			else
			{
				Result->Score = 50.0f;
			}

			Results.Add(Result);
		}
	}

	// Sort by score
	Results.Sort([](const TSharedPtr<FBlueprintSearchResult>& A, const TSharedPtr<FBlueprintSearchResult>& B)
	{
		if (!FMath::IsNearlyEqual(A->Score, B->Score))
		{
			return A->Score > B->Score;
		}
		return A->DisplayName < B->DisplayName;
	});

	if (MaxResults >= 0 && Results.Num() > MaxResults)
	{
#if UE_VERSION_OLDER_THAN(5, 4, 0)
		Results.SetNum(MaxResults, false);
#else
		Results.SetNum(MaxResults, EAllowShrinking::No);
#endif
	}

	return Results;
}

bool FLevelActorIndexer::IsSearchableActor(AActor* Actor) const
{
	if (!Actor)
	{
		return false;
	}

	// Skip hidden actors and editor-only actors in certain contexts
	if (Actor->IsHidden() && !Actor->IsTemporarilyHiddenInEditor())
	{
		// Allow hidden actors that are explicitly marked
	}

	// Skip actors without a valid class
	UClass* ActorClass = Actor->GetClass();
	if (!ActorClass)
	{
		return false;
	}

	// Index all non-transient actors
	if (Actor->HasAnyFlags(RF_Transient))
	{
		return false;
	}

	// Skip the world settings actor
	if (Actor->IsA(AWorldSettings::StaticClass()))
	{
		return false;
	}

	// Skip brush actors (BSP)
	if (ActorClass->GetName().Contains(TEXT("Brush")))
	{
		return false;
	}

	return true;
}

ESearchResultType FLevelActorIndexer::GetActorType(AActor* Actor) const
{
	if (!Actor)
	{
		return ESearchResultType::LevelActor;
	}

	// Lights
	if (Actor->IsA(APointLight::StaticClass()) ||
		Actor->IsA(ASpotLight::StaticClass()) ||
		Actor->IsA(ADirectionalLight::StaticClass()) ||
		Actor->IsA(ARectLight::StaticClass()) ||
		Actor->IsA(ASkyLight::StaticClass()))
	{
		return ESearchResultType::LevelLight;
	}

	// Triggers
	if (Actor->IsA(ATriggerVolume::StaticClass()))
	{
		return ESearchResultType::LevelTrigger;
	}

	// Navigation actors are commonly volume-derived, so classify them before
	// the generic volume branch without adding hard module dependencies.
	const FString ActorClassName = Actor->GetClass()->GetName();
	if (ActorClassName.Contains(TEXT("NavMeshBounds")) ||
		ActorClassName.Contains(TEXT("NavLink")) ||
		ActorClassName.Contains(TEXT("NavigationData")))
	{
		return ESearchResultType::LevelNavigation;
	}

	// Audio volumes also derive from AVolume and must be checked first.
	if (Actor->IsA(AAmbientSound::StaticClass()) || Actor->IsA(AAudioVolume::StaticClass()))
	{
		return ESearchResultType::LevelAudio;
	}

	// Volumes (check after specific volume types)
	if (Actor->IsA(AVolume::StaticClass()))
	{
		return ESearchResultType::LevelVolume;
	}

	// Camera
	if (Actor->IsA(ACameraActor::StaticClass()))
	{
		return ESearchResultType::LevelCamera;
	}

	// Gameplay - Spawn points
	if (Actor->IsA(APlayerStart::StaticClass()) || Actor->IsA(ATargetPoint::StaticClass()))
	{
		return ESearchResultType::LevelSpawnPoint;
	}

	// Decals
	if (Actor->IsA(ADecalActor::StaticClass()))
	{
		return ESearchResultType::LevelDecal;
	}

	// Reflection captures
	if (Actor->IsA(AReflectionCapture::StaticClass()) || ActorClassName.Contains(TEXT("PlanarReflection")))
	{
		return ESearchResultType::LevelReflection;
	}

	return ESearchResultType::LevelActor;
}

FString FLevelActorIndexer::GetActorDisplayName(AActor* Actor) const
{
	if (!Actor)
	{
		return TEXT("Unknown");
	}

	// Use actor label if available (user-set name)
	FString Label = Actor->GetActorLabel();
	if (!Label.IsEmpty())
	{
		return Label;
	}

	// Otherwise use the object name
	return Actor->GetName();
}

void FLevelActorIndexer::OnActorSpawned(AActor* Actor)
{
	if (!Actor || !IsSearchableActor(Actor))
	{
		return;
	}

	// Some editor operations emit multiple add notifications for the same actor.
	OnActorDeleted(Actor);

	ULevel* Level = Actor->GetLevel();
	FString LevelName = Level && Level->GetOuter() ? Level->GetOuter()->GetName() : TEXT("Unknown");

	FLevelActorSearchResult Result;
	Result.Actor = Actor;
	Result.ActorLabel = GetActorDisplayName(Actor);
	Result.ActorClass = Actor->GetClass()->GetName();
	Result.LevelName = LevelName;
	Result.Location = Actor->GetActorLocation();
	Result.Type = GetActorType(Actor);

	IndexedActors.Add(Result);
}

void FLevelActorIndexer::OnActorUpdated(AActor* Actor)
{
	if (!Actor)
	{
		return;
	}

	for (FLevelActorSearchResult& Result : IndexedActors)
	{
		if (Result.Actor.Get() == Actor)
		{
			ULevel* Level = Actor->GetLevel();
			Result.ActorLabel = GetActorDisplayName(Actor);
			Result.ActorClass = Actor->GetClass()->GetName();
			Result.LevelName = Level && Level->GetOuter() ? Level->GetOuter()->GetName() : TEXT("Unknown");
			Result.Location = Actor->GetActorLocation();
			Result.Type = GetActorType(Actor);
			return;
		}
	}

	OnActorSpawned(Actor);
}

void FLevelActorIndexer::OnActorDeleted(AActor* Actor)
{
	if (!Actor)
	{
		return;
	}

	// Remove from indexed actors
	IndexedActors.RemoveAll([Actor](const FLevelActorSearchResult& Result)
	{
		return Result.Actor.Get() == Actor;
	});
}

void FLevelActorIndexer::OnMapChanged(uint32 MapChangeFlags)
{
	// Reindex when the world changes
	// MapChangeFlags uses EMapChangeType values as flags
	if (MapChangeFlags == static_cast<uint32>(EMapChangeType::LoadMap) ||
		MapChangeFlags == static_cast<uint32>(EMapChangeType::NewMap))
	{
		IndexCurrentWorld();
	}
	else if (MapChangeFlags == static_cast<uint32>(EMapChangeType::TearDownWorld))
	{
		IndexedActors.Empty();
		bIsIndexingComplete = false;
	}
}

void FLevelActorIndexer::OnLevelAddedToWorld(ULevel* Level, UWorld* World)
{
	if (Level)
	{
		IndexLevel(Level);
	}
}

void FLevelActorIndexer::OnLevelRemovedFromWorld(ULevel* Level, UWorld* World)
{
	if (!Level)
	{
		return;
	}

	// Remove all actors from this level
	IndexedActors.RemoveAll([Level](const FLevelActorSearchResult& Result)
	{
		AActor* Actor = Result.Actor.Get();
		return !Actor || Actor->GetLevel() == Level;
	});
}

void FLevelActorIndexer::ForceReindex()
{
	UE_LOG(LogGlobalSearchPro, Verbose, TEXT("GlobalSearchPro: Force reindexing level actors"));
	IndexCurrentWorld();
}
