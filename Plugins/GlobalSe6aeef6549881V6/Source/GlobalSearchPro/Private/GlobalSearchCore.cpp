// Copyright Adrián Herrero Heras 2025. All Rights Reserved.

#include "GlobalSearchCore.h"
#include "BlueprintSearchIndexer.h"
#include "Styling/AppStyle.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "UObject/SoftObjectPath.h"

#define LOCTEXT_NAMESPACE "GlobalSearchCore"

//========================================================================
// Singleton
//========================================================================

FGlobalSearchCore& FGlobalSearchCore::Get()
{
	static FGlobalSearchCore Instance;
	return Instance;
}

//========================================================================
// Filter Types
//========================================================================

const TArray<ESearchResultType>& FGlobalSearchCore::GetAllFilterTypes()
{
	static const TArray<ESearchResultType> AllTypes = []()
	{
		TArray<ESearchResultType> SupportedTypes;
		const TSet<ESearchResultType> UnsupportedTypes = {
			ESearchResultType::Class,
			ESearchResultType::Actor,
			ESearchResultType::LandscapeLayer,
			ESearchResultType::LandscapeSpline,
			ESearchResultType::MotionWarpingAsset,
			ESearchResultType::VolumetricCloud,
			ESearchResultType::GameplayTag
		};

		for (uint8 i = 0; i < static_cast<uint8>(ESearchResultType::MAX_TYPE); ++i)
		{
			const ESearchResultType Type = static_cast<ESearchResultType>(i);
			if (!UnsupportedTypes.Contains(Type))
			{
				SupportedTypes.Add(Type);
			}
		}
		return SupportedTypes;
	}();

	return AllTypes;
}

void FGlobalSearchCore::InitializeAllFiltersActive(TSet<ESearchResultType>& OutFilters)
{
	OutFilters.Empty();
	for (ESearchResultType Type : GetAllFilterTypes())
	{
		OutFilters.Add(Type);
	}
}

bool FGlobalSearchCore::AreAllFiltersActive(const TSet<ESearchResultType>& ActiveFilters)
{
	const TArray<ESearchResultType>& SupportedTypes = GetAllFilterTypes();
	if (ActiveFilters.Num() != SupportedTypes.Num())
	{
		return false;
	}
	for (ESearchResultType Type : SupportedTypes)
	{
		if (!ActiveFilters.Contains(Type))
		{
			return false;
		}
	}
	return true;
}

//========================================================================
// Type Display Helpers
//========================================================================

const FSlateBrush* FGlobalSearchCore::GetIconForType(ESearchResultType Type) const
{
	switch (Type)
	{
		//========================================================================
		// Blueprint Elements
		//========================================================================
		case ESearchResultType::Blueprint:
			return FAppStyle::GetBrush("ClassIcon.Blueprint");
		case ESearchResultType::Function:
			return FAppStyle::GetBrush("GraphEditor.Function_16x");
		case ESearchResultType::Variable:
		case ESearchResultType::LocalVariable:
			return FAppStyle::GetBrush("Kismet.VariableList.TypeIcon");
		case ESearchResultType::Event:
		case ESearchResultType::CustomEvent:
			return FAppStyle::GetBrush("GraphEditor.Event_16x");
		case ESearchResultType::Macro:
			return FAppStyle::GetBrush("GraphEditor.Macro_16x");
		case ESearchResultType::Delegate:
			return FAppStyle::GetBrush("GraphEditor.Delegate_16x");
		case ESearchResultType::Node:
			return FAppStyle::GetBrush("GraphEditor.Default_16x");
		case ESearchResultType::Comment:
			return FAppStyle::GetBrush("GraphEditor.Comment_16x");

		//========================================================================
		// Blueprint Types
		//========================================================================
		case ESearchResultType::WidgetBlueprint:
			return FAppStyle::GetBrush("ClassIcon.WidgetBlueprint");
		case ESearchResultType::AnimBlueprint:
			return FAppStyle::GetBrush("ClassIcon.AnimBlueprint");
		case ESearchResultType::Interface:
			return FAppStyle::GetBrush("ClassIcon.Interface");
		case ESearchResultType::ControlRigBlueprint:
			return FAppStyle::GetBrush("ClassIcon.ControlRigBlueprint");

		//========================================================================
		// Data Assets
		//========================================================================
		case ESearchResultType::DataAsset:
			return FAppStyle::GetBrush("ClassIcon.DataAsset");
		case ESearchResultType::DataTable:
			return FAppStyle::GetBrush("ClassIcon.DataTable");
		case ESearchResultType::Struct:
			return FAppStyle::GetBrush("ClassIcon.UserDefinedStruct");
		case ESearchResultType::Enum:
			return FAppStyle::GetBrush("ClassIcon.UserDefinedEnum");
		case ESearchResultType::CurveFloat:
		case ESearchResultType::CurveLinearColor:
		case ESearchResultType::CurveVector:
			return FAppStyle::GetBrush("ClassIcon.CurveBase");
		case ESearchResultType::StateTree:
			return FAppStyle::GetBrush("ClassIcon.StateTree");
		case ESearchResultType::SmartObjectDefinition:
			return FAppStyle::GetBrush("ClassIcon.SmartObjectDefinition");

		//========================================================================
		// Materials & Textures
		//========================================================================
		case ESearchResultType::Material:
			return FAppStyle::GetBrush("ClassIcon.Material");
		case ESearchResultType::MaterialInstance:
			return FAppStyle::GetBrush("ClassIcon.MaterialInstanceConstant");
		case ESearchResultType::MaterialFunction:
			return FAppStyle::GetBrush("ClassIcon.MaterialFunction");
		case ESearchResultType::Texture:
			return FAppStyle::GetBrush("ClassIcon.Texture2D");
		case ESearchResultType::TextureCube:
			return FAppStyle::GetBrush("ClassIcon.TextureCube");
		case ESearchResultType::TextureRenderTarget:
			return FAppStyle::GetBrush("ClassIcon.TextureRenderTarget2D");
		case ESearchResultType::MediaTexture:
			return FAppStyle::GetBrush("ClassIcon.MediaTexture");
		case ESearchResultType::SubsurfaceProfile:
			return FAppStyle::GetBrush("ClassIcon.SubsurfaceProfile");
		case ESearchResultType::RuntimeVirtualTexture:
			return FAppStyle::GetBrush("ClassIcon.RuntimeVirtualTexture");

		//========================================================================
		// Meshes
		//========================================================================
		case ESearchResultType::StaticMesh:
			return FAppStyle::GetBrush("ClassIcon.StaticMesh");
		case ESearchResultType::SkeletalMesh:
			return FAppStyle::GetBrush("ClassIcon.SkeletalMesh");
		case ESearchResultType::Skeleton:
			return FAppStyle::GetBrush("ClassIcon.Skeleton");
		case ESearchResultType::GeometryCollection:
			return FAppStyle::GetBrush("ClassIcon.GeometryCollection");
		case ESearchResultType::GeometryCache:
			return FAppStyle::GetBrush("ClassIcon.GeometryCache");

		//========================================================================
		// Animation
		//========================================================================
		case ESearchResultType::AnimSequence:
			return FAppStyle::GetBrush("ClassIcon.AnimSequence");
		case ESearchResultType::AnimMontage:
			return FAppStyle::GetBrush("ClassIcon.AnimMontage");
		case ESearchResultType::BlendSpace:
		case ESearchResultType::BlendSpace1D:
			return FAppStyle::GetBrush("ClassIcon.BlendSpace");
		case ESearchResultType::AnimComposite:
			return FAppStyle::GetBrush("ClassIcon.AnimComposite");
		case ESearchResultType::AimOffset:
			return FAppStyle::GetBrush("ClassIcon.AimOffsetBlendSpace");
		case ESearchResultType::PoseAsset:
			return FAppStyle::GetBrush("ClassIcon.PoseAsset");
		case ESearchResultType::IKRetargeter:
			return FAppStyle::GetBrush("ClassIcon.IKRetargeter");
		case ESearchResultType::IKRig:
			return FAppStyle::GetBrush("ClassIcon.IKRigDefinition");
		case ESearchResultType::MirrorDataTable:
			return FAppStyle::GetBrush("ClassIcon.MirrorDataTable");
		case ESearchResultType::AnimNotify:
			return FAppStyle::GetBrush("ClassIcon.AnimNotify");
		case ESearchResultType::ControlRigSequence:
			return FAppStyle::GetBrush("ClassIcon.ControlRigSequence");
		case ESearchResultType::ControlRigPose:
			return FAppStyle::GetBrush("ClassIcon.ControlRigPose");
		case ESearchResultType::MotionWarpingAsset:
			return FAppStyle::GetBrush("ClassIcon.MotionWarpingConfiguration");

		//========================================================================
		// Audio
		//========================================================================
		case ESearchResultType::Sound:
		case ESearchResultType::SoundCue:
			return FAppStyle::GetBrush("ClassIcon.SoundCue");
		case ESearchResultType::SoundWave:
			return FAppStyle::GetBrush("ClassIcon.SoundWave");
		case ESearchResultType::SoundClass:
			return FAppStyle::GetBrush("ClassIcon.SoundClass");
		case ESearchResultType::SoundMix:
			return FAppStyle::GetBrush("ClassIcon.SoundMix");
		case ESearchResultType::ReverbEffect:
			return FAppStyle::GetBrush("ClassIcon.ReverbEffect");
		case ESearchResultType::SoundAttenuation:
			return FAppStyle::GetBrush("ClassIcon.SoundAttenuation");
		case ESearchResultType::SoundConcurrency:
			return FAppStyle::GetBrush("ClassIcon.SoundConcurrency");
		case ESearchResultType::DialogueWave:
			return FAppStyle::GetBrush("ClassIcon.DialogueWave");
		case ESearchResultType::SoundModulation:
			return FAppStyle::GetBrush("ClassIcon.SoundModulationPatch");
		case ESearchResultType::MetaSoundSource:
			return FAppStyle::GetBrush("ClassIcon.MetaSoundSource");
		case ESearchResultType::MetaSoundPatch:
			return FAppStyle::GetBrush("ClassIcon.MetaSoundPatch");

		//========================================================================
		// Media
		//========================================================================
		case ESearchResultType::MediaPlayer:
			return FAppStyle::GetBrush("ClassIcon.MediaPlayer");
		case ESearchResultType::MediaSource:
		case ESearchResultType::FileMediaSource:
		case ESearchResultType::StreamMediaSource:
		case ESearchResultType::ImgMediaSource:
			return FAppStyle::GetBrush("ClassIcon.MediaSource");

		//========================================================================
		// VFX
		//========================================================================
		case ESearchResultType::ParticleSystem:
			return FAppStyle::GetBrush("ClassIcon.ParticleSystem");
		case ESearchResultType::NiagaraSystem:
		case ESearchResultType::NiagaraEmitter:
		case ESearchResultType::NiagaraScript:
			return FAppStyle::GetBrush("ClassIcon.NiagaraSystem");
		case ESearchResultType::FieldSystem:
			return FAppStyle::GetBrush("ClassIcon.FieldSystemActor");

		//========================================================================
		// AI
		//========================================================================
		case ESearchResultType::BehaviorTree:
			return FAppStyle::GetBrush("ClassIcon.BehaviorTree");
		case ESearchResultType::BlackboardData:
			return FAppStyle::GetBrush("ClassIcon.BlackboardData");
		case ESearchResultType::EnvQuery:
			return FAppStyle::GetBrush("ClassIcon.EnvQuery");
		case ESearchResultType::AIController:
			return FAppStyle::GetBrush("ClassIcon.AIController");
		case ESearchResultType::MassEntityConfig:
			return FAppStyle::GetBrush("ClassIcon.MassEntityConfigAsset");

		//========================================================================
		// Gameplay Abilities
		//========================================================================
		case ESearchResultType::GameplayAbility:
			return FAppStyle::GetBrush("ClassIcon.GameplayAbilityBlueprint");
		case ESearchResultType::GameplayEffect:
			return FAppStyle::GetBrush("ClassIcon.GameplayEffect");
		case ESearchResultType::GameplayCue:
			return FAppStyle::GetBrush("ClassIcon.GameplayCueNotify_Static");

		//========================================================================
		// Input
		//========================================================================
		case ESearchResultType::InputAction:
			return FAppStyle::GetBrush("ClassIcon.InputAction");
		case ESearchResultType::InputMappingContext:
			return FAppStyle::GetBrush("ClassIcon.InputMappingContext");

		//========================================================================
		// World & Levels
		//========================================================================
		case ESearchResultType::Map:
			return FAppStyle::GetBrush("ClassIcon.World");
		case ESearchResultType::LevelSequence:
			return FAppStyle::GetBrush("ClassIcon.LevelSequence");
		case ESearchResultType::VolumetricCloud:
			return FAppStyle::GetBrush("ClassIcon.VolumetricCloud");

		//========================================================================
		// Foliage & Landscape
		//========================================================================
		case ESearchResultType::FoliageType:
			return FAppStyle::GetBrush("ClassIcon.FoliageType_InstancedStaticMesh");
		case ESearchResultType::LandscapeLayer:
			return FAppStyle::GetBrush("ClassIcon.LandscapeLayerInfoObject");
		case ESearchResultType::LandscapeGrassType:
			return FAppStyle::GetBrush("ClassIcon.LandscapeGrassType");
		case ESearchResultType::LandscapeLayerInfoObject:
			return FAppStyle::GetBrush("ClassIcon.LandscapeLayerInfoObject");
		case ESearchResultType::ProceduralFoliage:
			return FAppStyle::GetBrush("ClassIcon.ProceduralFoliageSpawner");
		case ESearchResultType::LandscapeSpline:
			return FAppStyle::GetBrush("ClassIcon.LandscapeSplinesComponent");

		//========================================================================
		// Procedural Content Generation
		//========================================================================
		case ESearchResultType::PCGGraph:
			return FAppStyle::GetBrush("ClassIcon.PCGGraph");

		//========================================================================
		// Paper2D
		//========================================================================
		case ESearchResultType::PaperSprite:
			return FAppStyle::GetBrush("ClassIcon.PaperSprite");
		case ESearchResultType::PaperFlipbook:
			return FAppStyle::GetBrush("ClassIcon.PaperFlipbook");
		case ESearchResultType::PaperTileSet:
			return FAppStyle::GetBrush("ClassIcon.PaperTileSet");
		case ESearchResultType::PaperTileMap:
			return FAppStyle::GetBrush("ClassIcon.PaperTileMap");

		//========================================================================
		// Physics
		//========================================================================
		case ESearchResultType::PhysicsAsset:
			return FAppStyle::GetBrush("ClassIcon.PhysicsAsset");
		case ESearchResultType::PhysicalMaterial:
			return FAppStyle::GetBrush("ClassIcon.PhysicalMaterial");
		case ESearchResultType::ChaosCache:
			return FAppStyle::GetBrush("ClassIcon.ChaosCacheCollection");

		//========================================================================
		// Misc
		//========================================================================
		case ESearchResultType::Class:
		case ESearchResultType::Actor:
			return FAppStyle::GetBrush("ClassIcon.Actor");

		//========================================================================
		// Level Actors
		//========================================================================
		case ESearchResultType::LevelActor:
			return FAppStyle::GetBrush("ClassIcon.Actor");
		case ESearchResultType::LevelLight:
			return FAppStyle::GetBrush("ClassIcon.Light");
		case ESearchResultType::LevelVolume:
			return FAppStyle::GetBrush("ClassIcon.Volume");
		case ESearchResultType::LevelCamera:
			return FAppStyle::GetBrush("ClassIcon.CameraActor");
		case ESearchResultType::LevelTrigger:
			return FAppStyle::GetBrush("ClassIcon.TriggerBase");
		case ESearchResultType::LevelSpawnPoint:
			return FAppStyle::GetBrush("ClassIcon.PlayerStart");
		case ESearchResultType::LevelNavigation:
			return FAppStyle::GetBrush("ClassIcon.NavMeshBoundsVolume");
		case ESearchResultType::LevelAudio:
			return FAppStyle::GetBrush("ClassIcon.AmbientSound");
		case ESearchResultType::LevelDecal:
			return FAppStyle::GetBrush("ClassIcon.DecalActor");
		case ESearchResultType::LevelReflection:
			return FAppStyle::GetBrush("ClassIcon.SphereReflectionCapture");

		//========================================================================
		// Tags
		//========================================================================
		case ESearchResultType::AssetTag:
			return FAppStyle::GetBrush("Icons.Search");
		case ESearchResultType::GameplayTag:
			return FAppStyle::GetBrush("Kismet.VariableList.TypeIcon");

		default:
			return FAppStyle::GetBrush("Icons.Help");
	}
}

FSlateColor FGlobalSearchCore::GetColorForType(ESearchResultType Type) const
{
	switch (Type)
	{
		//========================================================================
		// Blueprint Elements
		//========================================================================
		case ESearchResultType::Blueprint:
			return FLinearColor(0.1f, 0.5f, 1.0f); // Blue
		case ESearchResultType::Function:
			return FLinearColor(0.2f, 0.7f, 0.2f); // Green
		case ESearchResultType::Variable:
			return FLinearColor(0.9f, 0.5f, 0.1f); // Orange
		case ESearchResultType::LocalVariable:
			return FLinearColor(0.7f, 0.4f, 0.1f); // Darker Orange
		case ESearchResultType::Event:
		case ESearchResultType::CustomEvent:
			return FLinearColor(1.0f, 0.2f, 0.2f); // Red
		case ESearchResultType::Macro:
			return FLinearColor(0.8f, 0.2f, 0.8f); // Purple
		case ESearchResultType::Delegate:
			return FLinearColor(1.0f, 0.1f, 0.1f); // Bright Red
		case ESearchResultType::Node:
			return FLinearColor(0.5f, 0.5f, 0.7f); // Slate
		case ESearchResultType::Comment:
			return FLinearColor(0.6f, 0.6f, 0.6f); // Gray

		//========================================================================
		// Blueprint Types
		//========================================================================
		case ESearchResultType::WidgetBlueprint:
			return FLinearColor(0.8f, 0.4f, 0.1f); // Orange
		case ESearchResultType::AnimBlueprint:
			return FLinearColor(0.8f, 0.2f, 0.5f); // Pink
		case ESearchResultType::Interface:
			return FLinearColor(0.3f, 0.7f, 0.9f); // Light Blue
		case ESearchResultType::ControlRigBlueprint:
			return FLinearColor(0.5f, 0.8f, 0.7f); // Mint

		//========================================================================
		// Data Assets
		//========================================================================
		case ESearchResultType::DataAsset:
			return FLinearColor(0.6f, 0.3f, 0.8f); // Purple
		case ESearchResultType::DataTable:
			return FLinearColor(0.8f, 0.6f, 0.2f); // Gold
		case ESearchResultType::Struct:
			return FLinearColor(0.2f, 0.6f, 0.8f); // Light Blue
		case ESearchResultType::Enum:
			return FLinearColor(0.3f, 0.8f, 0.6f); // Teal
		case ESearchResultType::CurveFloat:
			return FLinearColor(0.1f, 0.8f, 0.3f); // Green
		case ESearchResultType::CurveLinearColor:
			return FLinearColor(0.9f, 0.5f, 0.7f); // Pink
		case ESearchResultType::CurveVector:
			return FLinearColor(0.8f, 0.7f, 0.2f); // Gold
		case ESearchResultType::StateTree:
			return FLinearColor(0.4f, 0.7f, 0.4f); // Soft Green
		case ESearchResultType::SmartObjectDefinition:
			return FLinearColor(0.5f, 0.6f, 0.9f); // Periwinkle

		//========================================================================
		// Materials & Textures
		//========================================================================
		case ESearchResultType::Material:
			return FLinearColor(0.3f, 0.8f, 0.3f); // Lime
		case ESearchResultType::MaterialInstance:
			return FLinearColor(0.2f, 0.7f, 0.4f); // Darker Lime
		case ESearchResultType::MaterialFunction:
			return FLinearColor(0.4f, 0.9f, 0.4f); // Bright Lime
		case ESearchResultType::Texture:
			return FLinearColor(0.8f, 0.2f, 0.2f); // Red
		case ESearchResultType::TextureCube:
			return FLinearColor(0.7f, 0.3f, 0.3f); // Darker Red
		case ESearchResultType::TextureRenderTarget:
			return FLinearColor(0.9f, 0.3f, 0.5f); // Pink Red
		case ESearchResultType::MediaTexture:
			return FLinearColor(0.6f, 0.4f, 0.7f); // Purple
		case ESearchResultType::SubsurfaceProfile:
			return FLinearColor(0.9f, 0.6f, 0.5f); // Salmon
		case ESearchResultType::RuntimeVirtualTexture:
			return FLinearColor(0.5f, 0.7f, 0.4f); // Olive Green

		//========================================================================
		// Meshes
		//========================================================================
		case ESearchResultType::StaticMesh:
			return FLinearColor(0.5f, 0.5f, 0.5f); // Gray
		case ESearchResultType::SkeletalMesh:
			return FLinearColor(0.7f, 0.4f, 0.3f); // Brown
		case ESearchResultType::Skeleton:
			return FLinearColor(0.8f, 0.5f, 0.4f); // Light Brown
		case ESearchResultType::GeometryCollection:
			return FLinearColor(0.6f, 0.3f, 0.2f); // Dark Brown
		case ESearchResultType::GeometryCache:
			return FLinearColor(0.5f, 0.4f, 0.6f); // Dusty Purple

		//========================================================================
		// Animation
		//========================================================================
		case ESearchResultType::AnimSequence:
			return FLinearColor(0.8f, 0.3f, 0.5f); // Pink
		case ESearchResultType::AnimMontage:
			return FLinearColor(0.9f, 0.2f, 0.4f); // Hot Pink
		case ESearchResultType::BlendSpace:
		case ESearchResultType::BlendSpace1D:
			return FLinearColor(0.7f, 0.4f, 0.6f); // Mauve
		case ESearchResultType::AnimComposite:
			return FLinearColor(0.6f, 0.3f, 0.5f); // Purple Pink
		case ESearchResultType::AimOffset:
			return FLinearColor(0.5f, 0.2f, 0.6f); // Violet
		case ESearchResultType::PoseAsset:
			return FLinearColor(0.8f, 0.5f, 0.7f); // Light Pink
		case ESearchResultType::IKRetargeter:
			return FLinearColor(0.7f, 0.6f, 0.8f); // Lavender
		case ESearchResultType::IKRig:
			return FLinearColor(0.6f, 0.5f, 0.7f); // Muted Purple
		case ESearchResultType::MirrorDataTable:
			return FLinearColor(0.5f, 0.6f, 0.5f); // Gray Green
		case ESearchResultType::AnimNotify:
			return FLinearColor(1.0f, 0.4f, 0.3f); // Coral
		case ESearchResultType::ControlRigSequence:
			return FLinearColor(0.4f, 0.7f, 0.6f); // Teal
		case ESearchResultType::ControlRigPose:
			return FLinearColor(0.3f, 0.6f, 0.5f); // Dark Teal
		case ESearchResultType::MotionWarpingAsset:
			return FLinearColor(0.9f, 0.6f, 0.3f); // Tangerine

		//========================================================================
		// Audio
		//========================================================================
		case ESearchResultType::Sound:
		case ESearchResultType::SoundCue:
			return FLinearColor(0.9f, 0.7f, 0.2f); // Yellow
		case ESearchResultType::SoundWave:
			return FLinearColor(0.8f, 0.6f, 0.1f); // Dark Yellow
		case ESearchResultType::SoundClass:
			return FLinearColor(0.7f, 0.5f, 0.2f); // Mustard
		case ESearchResultType::SoundMix:
			return FLinearColor(0.9f, 0.8f, 0.3f); // Light Yellow
		case ESearchResultType::ReverbEffect:
			return FLinearColor(0.6f, 0.5f, 0.3f); // Brown Yellow
		case ESearchResultType::SoundAttenuation:
			return FLinearColor(0.8f, 0.7f, 0.2f); // Gold
		case ESearchResultType::SoundConcurrency:
			return FLinearColor(0.7f, 0.6f, 0.1f); // Dark Gold
		case ESearchResultType::DialogueWave:
			return FLinearColor(0.8f, 0.7f, 0.4f); // Cream
		case ESearchResultType::SoundModulation:
			return FLinearColor(0.7f, 0.6f, 0.3f); // Gold Brown
		case ESearchResultType::MetaSoundSource:
			return FLinearColor(0.4f, 0.8f, 0.9f); // Cyan
		case ESearchResultType::MetaSoundPatch:
			return FLinearColor(0.3f, 0.7f, 0.8f); // Dark Cyan

		//========================================================================
		// Media
		//========================================================================
		case ESearchResultType::MediaPlayer:
			return FLinearColor(0.2f, 0.6f, 0.9f); // Sky Blue
		case ESearchResultType::MediaSource:
		case ESearchResultType::FileMediaSource:
		case ESearchResultType::StreamMediaSource:
		case ESearchResultType::ImgMediaSource:
			return FLinearColor(0.3f, 0.5f, 0.8f); // Blue

		//========================================================================
		// VFX
		//========================================================================
		case ESearchResultType::ParticleSystem:
			return FLinearColor(0.9f, 0.5f, 0.1f); // Orange
		case ESearchResultType::NiagaraSystem:
			return FLinearColor(0.9f, 0.4f, 0.0f); // Deep Orange
		case ESearchResultType::NiagaraEmitter:
			return FLinearColor(1.0f, 0.5f, 0.1f); // Bright Orange
		case ESearchResultType::NiagaraScript:
			return FLinearColor(0.8f, 0.4f, 0.1f); // Orange Brown
		case ESearchResultType::FieldSystem:
			return FLinearColor(0.8f, 0.3f, 0.2f); // Rust

		//========================================================================
		// AI
		//========================================================================
		case ESearchResultType::BehaviorTree:
			return FLinearColor(0.2f, 0.5f, 0.2f); // Dark Green
		case ESearchResultType::BlackboardData:
			return FLinearColor(0.3f, 0.3f, 0.3f); // Dark Gray
		case ESearchResultType::EnvQuery:
			return FLinearColor(0.4f, 0.6f, 0.3f); // Olive
		case ESearchResultType::AIController:
			return FLinearColor(0.3f, 0.5f, 0.4f); // Teal Green
		case ESearchResultType::MassEntityConfig:
			return FLinearColor(0.5f, 0.4f, 0.3f); // Brown Gray

		//========================================================================
		// Gameplay Abilities
		//========================================================================
		case ESearchResultType::GameplayAbility:
			return FLinearColor(0.1f, 0.6f, 0.9f); // Bright Blue
		case ESearchResultType::GameplayEffect:
			return FLinearColor(0.3f, 0.4f, 0.8f); // Blue Purple
		case ESearchResultType::GameplayCue:
			return FLinearColor(0.5f, 0.3f, 0.9f); // Violet

		//========================================================================
		// Input
		//========================================================================
		case ESearchResultType::InputAction:
			return FLinearColor(0.2f, 0.8f, 0.9f); // Cyan
		case ESearchResultType::InputMappingContext:
			return FLinearColor(0.1f, 0.7f, 0.8f); // Dark Cyan

		//========================================================================
		// World & Levels
		//========================================================================
		case ESearchResultType::Map:
			return FLinearColor(0.4f, 0.6f, 0.9f); // Sky Blue
		case ESearchResultType::LevelSequence:
			return FLinearColor(0.6f, 0.3f, 0.9f); // Purple Blue
		case ESearchResultType::VolumetricCloud:
			return FLinearColor(0.7f, 0.8f, 0.9f); // Light Gray Blue

		//========================================================================
		// Foliage & Landscape
		//========================================================================
		case ESearchResultType::FoliageType:
			return FLinearColor(0.3f, 0.7f, 0.3f); // Grass Green
		case ESearchResultType::LandscapeLayer:
			return FLinearColor(0.5f, 0.6f, 0.3f); // Olive
		case ESearchResultType::LandscapeGrassType:
			return FLinearColor(0.4f, 0.8f, 0.4f); // Bright Green
		case ESearchResultType::LandscapeLayerInfoObject:
			return FLinearColor(0.5f, 0.7f, 0.3f); // Yellow Green
		case ESearchResultType::ProceduralFoliage:
			return FLinearColor(0.2f, 0.6f, 0.3f); // Forest Green
		case ESearchResultType::LandscapeSpline:
			return FLinearColor(0.6f, 0.5f, 0.4f); // Brown

		//========================================================================
		// Procedural Content Generation
		//========================================================================
		case ESearchResultType::PCGGraph:
			return FLinearColor(0.4f, 0.6f, 0.8f); // Steel Blue

		//========================================================================
		// Paper2D
		//========================================================================
		case ESearchResultType::PaperSprite:
			return FLinearColor(0.9f, 0.4f, 0.1f); // Orange
		case ESearchResultType::PaperFlipbook:
			return FLinearColor(0.8f, 0.3f, 0.2f); // Red Orange
		case ESearchResultType::PaperTileSet:
			return FLinearColor(0.7f, 0.5f, 0.2f); // Amber
		case ESearchResultType::PaperTileMap:
			return FLinearColor(0.6f, 0.4f, 0.3f); // Brown

		//========================================================================
		// Physics
		//========================================================================
		case ESearchResultType::PhysicsAsset:
			return FLinearColor(0.6f, 0.6f, 0.8f); // Light Purple
		case ESearchResultType::PhysicalMaterial:
			return FLinearColor(0.5f, 0.5f, 0.7f); // Slate
		case ESearchResultType::ChaosCache:
			return FLinearColor(0.7f, 0.4f, 0.5f); // Dusty Rose

		//========================================================================
		// Misc
		//========================================================================
		case ESearchResultType::Class:
		case ESearchResultType::Actor:
			return FLinearColor(0.1f, 0.4f, 0.8f); // Blue

		//========================================================================
		// Level Actors
		//========================================================================
		case ESearchResultType::LevelActor:
			return FLinearColor(0.5f, 0.5f, 0.5f); // Gray
		case ESearchResultType::LevelLight:
			return FLinearColor(1.0f, 0.9f, 0.4f); // Light Yellow
		case ESearchResultType::LevelVolume:
			return FLinearColor(0.4f, 0.7f, 0.4f); // Green
		case ESearchResultType::LevelCamera:
			return FLinearColor(0.3f, 0.3f, 0.8f); // Blue
		case ESearchResultType::LevelTrigger:
			return FLinearColor(0.8f, 0.4f, 0.4f); // Light Red
		case ESearchResultType::LevelSpawnPoint:
			return FLinearColor(0.2f, 0.8f, 0.2f); // Bright Green
		case ESearchResultType::LevelNavigation:
			return FLinearColor(0.2f, 0.6f, 0.8f); // Teal
		case ESearchResultType::LevelAudio:
			return FLinearColor(0.9f, 0.7f, 0.2f); // Yellow
		case ESearchResultType::LevelDecal:
			return FLinearColor(0.7f, 0.5f, 0.3f); // Brown
		case ESearchResultType::LevelReflection:
			return FLinearColor(0.6f, 0.8f, 1.0f); // Light Blue

		//========================================================================
		// Tags
		//========================================================================
		case ESearchResultType::AssetTag:
			return FLinearColor(0.9f, 0.8f, 0.2f); // Yellow
		case ESearchResultType::GameplayTag:
			return FLinearColor(0.0f, 0.4f, 0.8f); // Dark Blue

		default:
			return FLinearColor::White;
	}
}

FText FGlobalSearchCore::GetTypeDisplayText(ESearchResultType Type) const
{
	switch (Type)
	{
		//========================================================================
		// Blueprint Elements
		//========================================================================
		case ESearchResultType::Blueprint:
			return LOCTEXT("TypeBlueprint", "BP");
		case ESearchResultType::Function:
			return LOCTEXT("TypeFunction", "Func");
		case ESearchResultType::Variable:
			return LOCTEXT("TypeVariable", "Var");
		case ESearchResultType::LocalVariable:
			return LOCTEXT("TypeLocalVariable", "Local");
		case ESearchResultType::Event:
			return LOCTEXT("TypeEvent", "Event");
		case ESearchResultType::CustomEvent:
			return LOCTEXT("TypeCustomEvent", "Custom");
		case ESearchResultType::Macro:
			return LOCTEXT("TypeMacro", "Macro");
		case ESearchResultType::Delegate:
			return LOCTEXT("TypeDelegate", "Delegate");
		case ESearchResultType::Node:
			return LOCTEXT("TypeNode", "Node");
		case ESearchResultType::Comment:
			return LOCTEXT("TypeComment", "Comment");

		//========================================================================
		// Blueprint Types
		//========================================================================
		case ESearchResultType::WidgetBlueprint:
			return LOCTEXT("TypeWidgetBlueprint", "Widget");
		case ESearchResultType::AnimBlueprint:
			return LOCTEXT("TypeAnimBlueprint", "AnimBP");
		case ESearchResultType::Interface:
			return LOCTEXT("TypeInterface", "Interface");
		case ESearchResultType::ControlRigBlueprint:
			return LOCTEXT("TypeControlRigBP", "CRigBP");

		//========================================================================
		// Data Assets
		//========================================================================
		case ESearchResultType::DataAsset:
			return LOCTEXT("TypeDataAsset", "Data");
		case ESearchResultType::DataTable:
			return LOCTEXT("TypeDataTable", "Table");
		case ESearchResultType::Struct:
			return LOCTEXT("TypeStruct", "Struct");
		case ESearchResultType::Enum:
			return LOCTEXT("TypeEnum", "Enum");
		case ESearchResultType::CurveFloat:
			return LOCTEXT("TypeCurveFloat", "Curve");
		case ESearchResultType::CurveLinearColor:
			return LOCTEXT("TypeCurveColor", "ColorCurve");
		case ESearchResultType::CurveVector:
			return LOCTEXT("TypeCurveVector", "VecCurve");
		case ESearchResultType::StateTree:
			return LOCTEXT("TypeStateTree", "StateTree");
		case ESearchResultType::SmartObjectDefinition:
			return LOCTEXT("TypeSmartObject", "SmartObj");

		//========================================================================
		// Materials & Textures
		//========================================================================
		case ESearchResultType::Material:
			return LOCTEXT("TypeMaterial", "Mat");
		case ESearchResultType::MaterialInstance:
			return LOCTEXT("TypeMaterialInstance", "MatInst");
		case ESearchResultType::MaterialFunction:
			return LOCTEXT("TypeMaterialFunction", "MatFunc");
		case ESearchResultType::Texture:
			return LOCTEXT("TypeTexture", "Tex");
		case ESearchResultType::TextureCube:
			return LOCTEXT("TypeTextureCube", "Cube");
		case ESearchResultType::TextureRenderTarget:
			return LOCTEXT("TypeTextureRT", "RT");
		case ESearchResultType::MediaTexture:
			return LOCTEXT("TypeMediaTexture", "MediaTex");
		case ESearchResultType::SubsurfaceProfile:
			return LOCTEXT("TypeSubsurface", "SSS");
		case ESearchResultType::RuntimeVirtualTexture:
			return LOCTEXT("TypeRVT", "RVT");

		//========================================================================
		// Meshes
		//========================================================================
		case ESearchResultType::StaticMesh:
			return LOCTEXT("TypeStaticMesh", "Mesh");
		case ESearchResultType::SkeletalMesh:
			return LOCTEXT("TypeSkeletalMesh", "SkMesh");
		case ESearchResultType::Skeleton:
			return LOCTEXT("TypeSkeleton", "Skeleton");
		case ESearchResultType::GeometryCollection:
			return LOCTEXT("TypeGeomColl", "GeomColl");
		case ESearchResultType::GeometryCache:
			return LOCTEXT("TypeGeomCache", "GeomCache");

		//========================================================================
		// Animation
		//========================================================================
		case ESearchResultType::AnimSequence:
			return LOCTEXT("TypeAnimSequence", "Seq");
		case ESearchResultType::AnimMontage:
			return LOCTEXT("TypeAnimMontage", "Montage");
		case ESearchResultType::BlendSpace:
			return LOCTEXT("TypeBlendSpace", "Blend");
		case ESearchResultType::BlendSpace1D:
			return LOCTEXT("TypeBlendSpace1D", "Blend1D");
		case ESearchResultType::AnimComposite:
			return LOCTEXT("TypeAnimComposite", "Composite");
		case ESearchResultType::AimOffset:
			return LOCTEXT("TypeAimOffset", "AimOff");
		case ESearchResultType::PoseAsset:
			return LOCTEXT("TypePoseAsset", "Pose");
		case ESearchResultType::IKRetargeter:
			return LOCTEXT("TypeIKRetarget", "IKRetarg");
		case ESearchResultType::IKRig:
			return LOCTEXT("TypeIKRig", "IKRig");
		case ESearchResultType::MirrorDataTable:
			return LOCTEXT("TypeMirrorTable", "Mirror");
		case ESearchResultType::AnimNotify:
			return LOCTEXT("TypeAnimNotify", "Notify");
		case ESearchResultType::ControlRigSequence:
			return LOCTEXT("TypeCRigSeq", "CRigSeq");
		case ESearchResultType::ControlRigPose:
			return LOCTEXT("TypeCRigPose", "CRigPose");
		case ESearchResultType::MotionWarpingAsset:
			return LOCTEXT("TypeMotionWarp", "MoWarp");

		//========================================================================
		// Audio
		//========================================================================
		case ESearchResultType::Sound:
			return LOCTEXT("TypeSound", "Sound");
		case ESearchResultType::SoundCue:
			return LOCTEXT("TypeSoundCue", "Cue");
		case ESearchResultType::SoundWave:
			return LOCTEXT("TypeSoundWave", "Wave");
		case ESearchResultType::SoundClass:
			return LOCTEXT("TypeSoundClass", "SndClass");
		case ESearchResultType::SoundMix:
			return LOCTEXT("TypeSoundMix", "Mix");
		case ESearchResultType::ReverbEffect:
			return LOCTEXT("TypeReverbEffect", "Reverb");
		case ESearchResultType::SoundAttenuation:
			return LOCTEXT("TypeSoundAtten", "Atten");
		case ESearchResultType::SoundConcurrency:
			return LOCTEXT("TypeSoundConc", "Conc");
		case ESearchResultType::DialogueWave:
			return LOCTEXT("TypeDialogueWave", "Dialogue");
		case ESearchResultType::SoundModulation:
			return LOCTEXT("TypeSoundMod", "SndMod");
		case ESearchResultType::MetaSoundSource:
			return LOCTEXT("TypeMetaSound", "MetaSound");
		case ESearchResultType::MetaSoundPatch:
			return LOCTEXT("TypeMetaPatch", "MetaPatch");

		//========================================================================
		// Media
		//========================================================================
		case ESearchResultType::MediaPlayer:
			return LOCTEXT("TypeMediaPlayer", "Player");
		case ESearchResultType::MediaSource:
			return LOCTEXT("TypeMediaSource", "Media");
		case ESearchResultType::FileMediaSource:
			return LOCTEXT("TypeFileMedia", "FileMedia");
		case ESearchResultType::StreamMediaSource:
			return LOCTEXT("TypeStreamMedia", "Stream");
		case ESearchResultType::ImgMediaSource:
			return LOCTEXT("TypeImgMedia", "ImgMedia");

		//========================================================================
		// VFX
		//========================================================================
		case ESearchResultType::ParticleSystem:
			return LOCTEXT("TypeParticleSystem", "VFX");
		case ESearchResultType::NiagaraSystem:
			return LOCTEXT("TypeNiagaraSystem", "Niagara");
		case ESearchResultType::NiagaraEmitter:
			return LOCTEXT("TypeNiagaraEmitter", "Emitter");
		case ESearchResultType::NiagaraScript:
			return LOCTEXT("TypeNiagaraScript", "NScript");
		case ESearchResultType::FieldSystem:
			return LOCTEXT("TypeFieldSystem", "Field");

		//========================================================================
		// AI
		//========================================================================
		case ESearchResultType::BehaviorTree:
			return LOCTEXT("TypeBehaviorTree", "BT");
		case ESearchResultType::BlackboardData:
			return LOCTEXT("TypeBlackboardData", "BB");
		case ESearchResultType::EnvQuery:
			return LOCTEXT("TypeEnvQuery", "EQS");
		case ESearchResultType::AIController:
			return LOCTEXT("TypeAIController", "AIC");
		case ESearchResultType::MassEntityConfig:
			return LOCTEXT("TypeMassEntity", "Mass");

		//========================================================================
		// Gameplay Abilities
		//========================================================================
		case ESearchResultType::GameplayAbility:
			return LOCTEXT("TypeGameplayAbility", "GA");
		case ESearchResultType::GameplayEffect:
			return LOCTEXT("TypeGameplayEffect", "GE");
		case ESearchResultType::GameplayCue:
			return LOCTEXT("TypeGameplayCue", "GCue");

		//========================================================================
		// Input
		//========================================================================
		case ESearchResultType::InputAction:
			return LOCTEXT("TypeInputAction", "IA");
		case ESearchResultType::InputMappingContext:
			return LOCTEXT("TypeInputMappingContext", "IMC");

		//========================================================================
		// World & Levels
		//========================================================================
		case ESearchResultType::Map:
			return LOCTEXT("TypeMap", "Map");
		case ESearchResultType::LevelSequence:
			return LOCTEXT("TypeLevelSequence", "LvlSeq");
		case ESearchResultType::VolumetricCloud:
			return LOCTEXT("TypeVolCloud", "VolCloud");

		//========================================================================
		// Foliage & Landscape
		//========================================================================
		case ESearchResultType::FoliageType:
			return LOCTEXT("TypeFoliage", "Foliage");
		case ESearchResultType::LandscapeLayer:
			return LOCTEXT("TypeLandLayer", "LandLayer");
		case ESearchResultType::LandscapeGrassType:
			return LOCTEXT("TypeLandGrass", "LandGrass");
		case ESearchResultType::LandscapeLayerInfoObject:
			return LOCTEXT("TypeLandLayerInfo", "LayerInfo");
		case ESearchResultType::ProceduralFoliage:
			return LOCTEXT("TypeProcFoliage", "ProcFol");
		case ESearchResultType::LandscapeSpline:
			return LOCTEXT("TypeLandSpline", "LandSpline");

		//========================================================================
		// Procedural Content Generation
		//========================================================================
		case ESearchResultType::PCGGraph:
			return LOCTEXT("TypePCGGraph", "PCG");

		//========================================================================
		// Paper2D
		//========================================================================
		case ESearchResultType::PaperSprite:
			return LOCTEXT("TypePaperSprite", "Sprite");
		case ESearchResultType::PaperFlipbook:
			return LOCTEXT("TypePaperFlipbook", "Flipbook");
		case ESearchResultType::PaperTileSet:
			return LOCTEXT("TypePaperTileSet", "TileSet");
		case ESearchResultType::PaperTileMap:
			return LOCTEXT("TypePaperTileMap", "TileMap");

		//========================================================================
		// Physics
		//========================================================================
		case ESearchResultType::PhysicsAsset:
			return LOCTEXT("TypePhysicsAsset", "PhysAsset");
		case ESearchResultType::PhysicalMaterial:
			return LOCTEXT("TypePhysicalMaterial", "PhysMat");
		case ESearchResultType::ChaosCache:
			return LOCTEXT("TypeChaosCache", "Chaos");

		//========================================================================
		// Misc
		//========================================================================
		case ESearchResultType::Class:
			return LOCTEXT("TypeClass", "Class");
		case ESearchResultType::Actor:
			return LOCTEXT("TypeActor", "Actor");

		//========================================================================
		// Level Actors
		//========================================================================
		case ESearchResultType::LevelActor:
			return LOCTEXT("TypeLevelActor", "Actor");
		case ESearchResultType::LevelLight:
			return LOCTEXT("TypeLevelLight", "Light");
		case ESearchResultType::LevelVolume:
			return LOCTEXT("TypeLevelVolume", "Volume");
		case ESearchResultType::LevelCamera:
			return LOCTEXT("TypeLevelCamera", "Camera");
		case ESearchResultType::LevelTrigger:
			return LOCTEXT("TypeLevelTrigger", "Trigger");
		case ESearchResultType::LevelSpawnPoint:
			return LOCTEXT("TypeLevelSpawn", "Spawn");
		case ESearchResultType::LevelNavigation:
			return LOCTEXT("TypeLevelNav", "Nav");
		case ESearchResultType::LevelAudio:
			return LOCTEXT("TypeLevelAudio", "Audio");
		case ESearchResultType::LevelDecal:
			return LOCTEXT("TypeLevelDecal", "Decal");
		case ESearchResultType::LevelReflection:
			return LOCTEXT("TypeLevelReflect", "Reflect");

		//========================================================================
		// Tags
		//========================================================================
		case ESearchResultType::AssetTag:
			return LOCTEXT("TypeAssetTag", "Tag");
		case ESearchResultType::GameplayTag:
			return LOCTEXT("TypeGameplayTag", "GTag");

		default:
			return LOCTEXT("TypeUnknown", "?");
	}
}

//========================================================================
// Search Execution
//========================================================================

TArray<FBlueprintSearchResult> FGlobalSearchCore::ExecuteSearch(
	TSharedPtr<FBlueprintSearchIndexer> Indexer,
	const FString& Query,
	int32 MaxResults,
	const TSet<ESearchResultType>* ActiveFilters)
{
	if (!Indexer.IsValid() || Query.IsEmpty())
	{
		return TArray<FBlueprintSearchResult>();
	}

	// Use the indexer's Search function which already handles filtering
	return Indexer->Search(Query, MaxResults, ActiveFilters);
}

//========================================================================
// Navigation
//========================================================================

void FGlobalSearchCore::NavigateToResult(TSharedPtr<FBlueprintSearchResult> Result)
{
	if (!Result.IsValid() || !GEditor)
	{
		return;
	}

	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!AssetEditorSubsystem)
	{
		return;
	}

	UObject* Asset = Result->Blueprint.IsValid() ? static_cast<UObject*>(Result->Blueprint.Get()) : Result->Asset.Get();
	if (!Asset && !Result->BlueprintPath.IsEmpty())
	{
		const FSoftObjectPath AssetPath(Result->BlueprintPath);
		Asset = AssetPath.ResolveObject();
		if (!Asset)
		{
			Asset = AssetPath.TryLoad();
		}
	}

	if (!Asset)
	{
		return;
	}

	AssetEditorSubsystem->OpenEditorForAsset(Asset);

	UBlueprint* Blueprint = Cast<UBlueprint>(Asset);
	if (!Blueprint)
	{
		return;
	}

	Result->Blueprint = Blueprint;
	UEdGraph* Graph = ResolveGraph(Blueprint, Result->Graph.Get(), Result->GraphName, Result->NodeGuid);
	if (Graph)
	{
		Result->Graph = Graph;
		if (Result->GraphName.IsEmpty())
		{
			Result->GraphName = Graph->GetName();
		}

		if (UEdGraphNode* Node = ResolveNode(Graph, Result->NodeGuid))
		{
			TSet<const UEdGraphNode*> NodeSet;
			NodeSet.Add(Node);
			Graph->SelectNodeSet(NodeSet);
			FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(Node);
		}
		else
		{
			FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(Graph);
		}
	}
	else if (Result->VariableName != NAME_None)
	{
		FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(Blueprint, false);
	}
}

void FGlobalSearchCore::NavigateToReference(const FBlueprintReference& Reference)
{
	if (!GEditor)
	{
		return;
	}

	UBlueprint* Blueprint = Reference.Blueprint.Get();

	if (!Blueprint && !Reference.BlueprintPath.IsEmpty())
	{
		const FSoftObjectPath BlueprintPath(Reference.BlueprintPath);
		Blueprint = Cast<UBlueprint>(BlueprintPath.ResolveObject());
		if (!Blueprint)
		{
			Blueprint = Cast<UBlueprint>(BlueprintPath.TryLoad());
		}
	}

	if (!Blueprint)
	{
		return;
	}

	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!AssetEditorSubsystem)
	{
		return;
	}

	AssetEditorSubsystem->OpenEditorForAsset(Blueprint);

	UEdGraph* Graph = ResolveGraph(Blueprint, Reference.Graph.Get(), Reference.GraphName, Reference.NodeGuid);
	if (!Graph)
	{
		return;
	}

	if (UEdGraphNode* Node = ResolveNode(Graph, Reference.NodeGuid))
	{
		TSet<const UEdGraphNode*> NodeSet;
		NodeSet.Add(Node);
		Graph->SelectNodeSet(NodeSet);
		FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(Node);
	}
	else
	{
		FKismetEditorUtilities::BringKismetToFocusAttentionOnObject(Graph);
	}
}

UEdGraph* FGlobalSearchCore::ResolveGraph(UBlueprint* Blueprint, UEdGraph* PreferredGraph, const FString& GraphName, const FGuid& NodeGuid) const
{
	if (!IsValid(Blueprint))
	{
		return nullptr;
	}

	TArray<UEdGraph*> AllGraphs;
	Blueprint->GetAllGraphs(AllGraphs);

	if (IsValid(PreferredGraph) && AllGraphs.Contains(PreferredGraph))
	{
		if (!NodeGuid.IsValid() || ResolveNode(PreferredGraph, NodeGuid))
		{
			return PreferredGraph;
		}
	}

	UEdGraph* NamedGraph = nullptr;
	if (!GraphName.IsEmpty())
	{
		for (UEdGraph* CandidateGraph : AllGraphs)
		{
			if (!IsValid(CandidateGraph) || CandidateGraph->GetName() != GraphName)
			{
				continue;
			}

			if (!NamedGraph)
			{
				NamedGraph = CandidateGraph;
			}

			if (!NodeGuid.IsValid() || ResolveNode(CandidateGraph, NodeGuid))
			{
				return CandidateGraph;
			}
		}
	}

	// A graph may have been renamed without its node GUID changing. Prefer the
	// stable node identity over opening a similarly named but incorrect graph.
	if (NodeGuid.IsValid())
	{
		for (UEdGraph* CandidateGraph : AllGraphs)
		{
			if (ResolveNode(CandidateGraph, NodeGuid))
			{
				return CandidateGraph;
			}
		}
	}

	return NamedGraph;
}

UEdGraphNode* FGlobalSearchCore::ResolveNode(UEdGraph* Graph, const FGuid& NodeGuid) const
{
	if (!IsValid(Graph) || !NodeGuid.IsValid())
	{
		return nullptr;
	}

	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (IsValid(Node) && Node->NodeGuid == NodeGuid)
		{
			return Node;
		}
	}

	return nullptr;
}

#undef LOCTEXT_NAMESPACE
