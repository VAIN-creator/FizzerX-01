// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IO/IoHash.h"
#include "UObject/WeakObjectPtr.h"
#include "EdGraph/EdGraphPin.h"
#include "BlueprintSearchData.generated.h"

class UBlueprint;
class UEdGraph;
class UK2Node;

/** Enum for different types of searchable elements */
UENUM()
enum class ESearchResultType : uint8
{
	//========================================================================
	// Blueprint Elements
	//========================================================================
	Blueprint,
	Function,
	Variable,
	LocalVariable,      // Local variables within functions
	Event,
	CustomEvent,
	Macro,
	Delegate,           // Event Dispatchers / Multicast Delegates
	Node,
	Comment,

	//========================================================================
	// Blueprint Types
	//========================================================================
	WidgetBlueprint,
	AnimBlueprint,
	Interface,
	ControlRigBlueprint, // NEW: Control Rig Blueprints

	//========================================================================
	// Data Assets
	//========================================================================
	DataAsset,
	DataTable,
	Struct,             // User Defined Structs
	Enum,               // User Defined Enums
	CurveFloat,         // Float Curves
	CurveLinearColor,   // Color Curves
	CurveVector,        // Vector Curves
	StateTree,          // NEW: State Trees (UE5)
	SmartObjectDefinition, // NEW: Smart Object Definitions

	//========================================================================
	// Materials & Textures
	//========================================================================
	Material,
	MaterialInstance,   // Material Instances
	MaterialFunction,   // Material Functions
	Texture,
	TextureCube,        // Cubemap textures
	TextureRenderTarget, // Render targets
	MediaTexture,       // NEW: Media Textures
	SubsurfaceProfile,  // NEW: Subsurface Profiles
	RuntimeVirtualTexture, // NEW: Runtime Virtual Textures

	//========================================================================
	// Meshes
	//========================================================================
	StaticMesh,
	SkeletalMesh,
	Skeleton,           // NEW: Skeleton assets
	GeometryCollection, // NEW: Geometry Collections (Chaos)
	GeometryCache,      // NEW: Geometry Cache (Alembic)

	//========================================================================
	// Animation
	//========================================================================
	AnimSequence,       // Animation sequences
	AnimMontage,        // Animation montages
	BlendSpace,         // Blend spaces (2D)
	BlendSpace1D,       // Blend spaces 1D
	AnimComposite,      // Animation composites
	AimOffset,          // Aim offsets
	PoseAsset,          // Pose assets
	IKRetargeter,       // NEW: IK Retargeters
	IKRig,              // NEW: IK Rigs
	MirrorDataTable,    // NEW: Mirror Data Tables
	AnimNotify,         // NEW: Animation Notifies
	ControlRigSequence, // NEW: Control Rig Sequences
	ControlRigPose,     // NEW: Control Rig Poses
	MotionWarpingAsset, // NEW: Motion Warping Assets (UE5)

	//========================================================================
	// Audio
	//========================================================================
	Sound,              // Generic sound (SoundBase)
	SoundCue,           // Sound cues
	SoundWave,          // Sound waves
	SoundClass,         // Sound classes
	SoundMix,           // Sound mixes
	ReverbEffect,       // Reverb effects
	SoundAttenuation,   // Sound attenuation settings
	SoundConcurrency,   // Sound concurrency settings
	DialogueWave,       // Dialogue waves
	SoundModulation,    // NEW: Sound Modulation
	MetaSoundSource,    // NEW: MetaSound Sources
	MetaSoundPatch,     // NEW: MetaSound Patches

	//========================================================================
	// Media
	//========================================================================
	MediaPlayer,        // NEW: Media Players
	MediaSource,        // NEW: Media Sources (generic)
	FileMediaSource,    // NEW: File Media Sources
	StreamMediaSource,  // NEW: Stream Media Sources
	ImgMediaSource,     // Image sequence media sources

	//========================================================================
	// VFX
	//========================================================================
	ParticleSystem,     // Cascade particle systems
	NiagaraSystem,      // Niagara systems
	NiagaraEmitter,     // Niagara emitters
	NiagaraScript,      // Niagara scripts/modules
	FieldSystem,        // NEW: Field Systems (Chaos Physics)

	//========================================================================
	// AI
	//========================================================================
	BehaviorTree,       // Behavior trees
	BlackboardData,     // Blackboard data assets
	EnvQuery,           // Environment queries (EQS)
	AIController,       // AI Controller blueprints
	MassEntityConfig,   // NEW: Mass Entity Configs (UE5 Mass AI)

	//========================================================================
	// Gameplay Abilities
	//========================================================================
	GameplayAbility,    // NEW: Gameplay Ability Blueprints
	GameplayEffect,     // NEW: Gameplay Effects
	GameplayCue,        // NEW: Gameplay Cue Notifies

	//========================================================================
	// Input
	//========================================================================
	InputAction,        // Enhanced Input Actions
	InputMappingContext, // Input Mapping Contexts

	//========================================================================
	// World & Levels
	//========================================================================
	Map,                // World/Level assets
	LevelSequence,      // Level sequences (cinematics)
	VolumetricCloud,    // NEW: Volumetric Cloud assets

	//========================================================================
	// Foliage & Landscape
	//========================================================================
	FoliageType,        // NEW: Foliage Types
	LandscapeLayer,     // NEW: Landscape Layers
	LandscapeGrassType, // NEW: Landscape Grass Types
	LandscapeLayerInfoObject, // Landscape layer info objects
	ProceduralFoliage,  // NEW: Procedural Foliage Spawners
	LandscapeSpline,    // NEW: Landscape Splines

	//========================================================================
	// Procedural Content Generation
	//========================================================================
	PCGGraph,           // PCG (Procedural Content Generation) graphs

	//========================================================================
	// Paper2D
	//========================================================================
	PaperSprite,        // NEW: Paper2D Sprites
	PaperFlipbook,      // NEW: Paper2D Flipbooks
	PaperTileSet,       // NEW: Paper2D Tile Sets
	PaperTileMap,       // NEW: Paper2D Tile Maps

	//========================================================================
	// Physics
	//========================================================================
	PhysicsAsset,       // Physics assets
	PhysicalMaterial,   // Physical materials
	ChaosCache,         // NEW: Chaos Cache (physics simulation cache)

	//========================================================================
	// Misc
	//========================================================================
	Class,              // Native/Blueprint classes
	Actor,              // Actor assets

	//========================================================================
	// Level Actors (spawned in levels)
	//========================================================================
	LevelActor,         // Generic level actor
	LevelLight,         // Point, Spot, Directional, Rect, Sky lights
	LevelVolume,        // Trigger, Blocking, Kill, PostProcess volumes
	LevelCamera,        // Camera, CineCamera actors
	LevelTrigger,       // Trigger volumes and actors
	LevelSpawnPoint,    // PlayerStart, TargetPoint
	LevelNavigation,    // NavMesh bounds, Nav links
	LevelAudio,         // Ambient sounds, audio volumes
	LevelDecal,         // Decal actors
	LevelReflection,    // Reflection captures, planar reflections

	//========================================================================
	// Tags
	//========================================================================
	AssetTag,           // Asset Registry tags (metadata)
	GameplayTag,        // Gameplay Tags (from variables)

	//========================================================================
	// Keep this last for iteration
	//========================================================================
	MAX_TYPE UMETA(Hidden)
};

/** Struct to hold reference information (where something is used) */
struct FBlueprintReference
{
	// Blueprint that contains this reference
	FString BlueprintPath;
	TWeakObjectPtr<UBlueprint> Blueprint;

	// Graph where the reference is located
	TWeakObjectPtr<UEdGraph> Graph;
	FString GraphName;

	// Node that makes the reference
	FGuid NodeGuid;

	// Context information
	FString ContextInfo;

	// Display name for the referencing location
	FString DisplayName;

	FBlueprintReference()
	{
	}

	bool IsValid() const
	{
		return Blueprint.IsValid() && Graph.IsValid();
	}
};

/** Serializable version of search result for disk cache */
struct FSerializedSearchResult
{
	ESearchResultType Type;
	FString DisplayName;
	FString BlueprintPath;
	FString OwnerBlueprintName;
	FString ContextInfo;
	FName VariableName;
	FGuid NodeGuid;
	FString GraphName;

	// Pin type data (serializable parts)
	FName PinCategory;
	FName PinSubCategory;
	FString PinSubCategoryObject;
	uint8 ContainerType;
	bool bIsArray;
	bool bIsSet;
	bool bIsMap;

	// Serialized references
	struct FSerializedReference
	{
		FString BlueprintPath;
		FString GraphName;
		FGuid NodeGuid;
		FString ContextInfo;
		FString DisplayName;

		friend FArchive& operator<<(FArchive& Ar, FSerializedReference& Ref)
		{
			Ar << Ref.BlueprintPath;
			Ar << Ref.GraphName;
			Ar << Ref.NodeGuid;
			Ar << Ref.ContextInfo;
			Ar << Ref.DisplayName;
			return Ar;
		}
	};
	TArray<FSerializedReference> References;

	FSerializedSearchResult()
		: Type(ESearchResultType::Blueprint)
		, ContainerType(0)
		, bIsArray(false)
		, bIsSet(false)
		, bIsMap(false)
	{
	}

	// Serialization
	friend FArchive& operator<<(FArchive& Ar, FSerializedSearchResult& Result)
	{
		Ar << (uint8&)Result.Type;
		Ar << Result.DisplayName;
		Ar << Result.BlueprintPath;
		Ar << Result.OwnerBlueprintName;
		Ar << Result.ContextInfo;
		Ar << Result.VariableName;
		Ar << Result.NodeGuid;
		Ar << Result.GraphName;
		Ar << Result.PinCategory;
		Ar << Result.PinSubCategory;
		Ar << Result.PinSubCategoryObject;
		Ar << Result.ContainerType;
		Ar << Result.bIsArray;
		Ar << Result.bIsSet;
		Ar << Result.bIsMap;
		Ar << Result.References;
		return Ar;
	}
};

/** Disk cache header with version info */
struct FSearchCacheHeader
{
	uint32 Magic;
	uint32 Version;
	int32 NumResults;
	int32 UncompressedSize;  // Size before compression (for decompression buffer)
	FDateTime CacheTime;
	bool bHasInvertedIndex;  // Version 6+: Whether InvertedIndex is cached
	uint32 IndexingScopeHash; // Version 7+: Package roots represented by this cache
	FIoHash AssetStateHash; // Version 8+: Aggregate SavedHash of all indexed packages
	int32 IndexedPackageCount; // Version 8+: Detect package additions/removals

	static const uint32 CACHE_MAGIC = 0x47535043; // "GSPC" - Global Search Pro Cache
	static const uint32 CACHE_VERSION = 10; // Version 10: AssetTag values participate in the inverted index

	FSearchCacheHeader()
		: Magic(CACHE_MAGIC)
		, Version(CACHE_VERSION)
		, NumResults(0)
		, UncompressedSize(0)
		, CacheTime(FDateTime::UtcNow())
		, bHasInvertedIndex(false)
		, IndexingScopeHash(0)
		, AssetStateHash()
		, IndexedPackageCount(0)
	{
	}

	bool IsValid(uint32 ExpectedIndexingScopeHash, const FIoHash& ExpectedAssetStateHash, int32 ExpectedPackageCount) const
	{
		return Magic == CACHE_MAGIC &&
			Version == CACHE_VERSION &&
			IndexingScopeHash == ExpectedIndexingScopeHash &&
			AssetStateHash == ExpectedAssetStateHash &&
			IndexedPackageCount == ExpectedPackageCount;
	}

	friend FArchive& operator<<(FArchive& Ar, FSearchCacheHeader& Header)
	{
		Ar << Header.Magic;
		Ar << Header.Version;
		Ar << Header.NumResults;
		Ar << Header.UncompressedSize;
		Ar << Header.CacheTime;
		// Version 6+: Cache InvertedIndex flag
		if (Header.Version >= 6)
		{
			Ar << Header.bHasInvertedIndex;
		}
		if (Header.Version >= 7)
		{
			Ar << Header.IndexingScopeHash;
		}
		if (Header.Version >= 8)
		{
			Ar << Header.AssetStateHash;
			Ar << Header.IndexedPackageCount;
		}
		return Ar;
	}
};

/** String table for normalizing repeated strings in cache */
struct FCacheStringTable
{
	TArray<FString> Strings;
	TMap<FString, int32> StringToIndex;

	/** Reset the table */
	void Reset()
	{
		Strings.Empty();
		StringToIndex.Empty();
	}

	/** Add a string and return its index (or return existing index) */
	int32 AddString(const FString& Str)
	{
		// Empty strings always use index -1
		if (Str.IsEmpty())
		{
			return -1;
		}

		// Check if already exists
		if (int32* ExistingIndex = StringToIndex.Find(Str))
		{
			return *ExistingIndex;
		}

		// Add new string
		int32 NewIndex = Strings.Add(Str);
		StringToIndex.Add(Str, NewIndex);
		return NewIndex;
	}

	/** Get string by index */
	FString GetString(int32 Index) const
	{
		if (Index < 0 || !Strings.IsValidIndex(Index))
		{
			return FString();
		}
		return Strings[Index];
	}

	/** Serialization */
	friend FArchive& operator<<(FArchive& Ar, FCacheStringTable& Table)
	{
		if (Ar.IsSaving())
		{
			// Save string array
			Ar << Table.Strings;
		}
		else if (Ar.IsLoading())
		{
			// Load string array
			Ar << Table.Strings;

			// Rebuild index map
			Table.StringToIndex.Empty();
			for (int32 i = 0; i < Table.Strings.Num(); ++i)
			{
				Table.StringToIndex.Add(Table.Strings[i], i);
			}
		}
		return Ar;
	}
};

/** Struct to hold search result data */
struct FBlueprintSearchResult
{
	// Type of search result
	ESearchResultType Type;

	// Display name of the element
	FString DisplayName;

	// Full path to the blueprint asset
	FString BlueprintPath;

	// Weak pointer to the blueprint
	TWeakObjectPtr<UBlueprint> Blueprint;

	// Generic asset pointer (for non-blueprint assets)
	TWeakObjectPtr<UObject> Asset;

	// Graph that contains this element (if applicable)
	TWeakObjectPtr<UEdGraph> Graph;

	// Persistent graph identity used when the weak pointer expires or data comes from cache
	FString GraphName;

	// Node GUID (if applicable)
	FGuid NodeGuid;

	// Variable name (if applicable)
	FName VariableName;

	// Additional context info
	FString ContextInfo;

	// Owner blueprint name (for display)
	FString OwnerBlueprintName;

	// Pin type (for variables)
	FEdGraphPinType PinType;

	// Score for sorting (higher = better match)
	float Score;

	// NEW: References to this element (where it's used)
	TArray<FBlueprintReference> References;

	// Helper to check if this is a container variable
	bool IsArrayVariable() const { return Type == ESearchResultType::Variable && PinType.ContainerType == EPinContainerType::Array; }
	bool IsSetVariable() const { return Type == ESearchResultType::Variable && PinType.ContainerType == EPinContainerType::Set; }
	bool IsMapVariable() const { return Type == ESearchResultType::Variable && PinType.ContainerType == EPinContainerType::Map; }

	// Helper to check if this element has references
	bool HasReferences() const { return References.Num() > 0; }
	int32 GetReferenceCount() const { return References.Num(); }

	FBlueprintSearchResult()
		: Type(ESearchResultType::Blueprint)
		, Score(0.0f)
	{
	}

	bool IsValid() const
	{
		return Blueprint.IsValid() || Asset.IsValid();
	}

	UObject* GetAsset() const
	{
		if (Blueprint.IsValid())
		{
			return Blueprint.Get();
		}
		return Asset.Get();
	}
};
