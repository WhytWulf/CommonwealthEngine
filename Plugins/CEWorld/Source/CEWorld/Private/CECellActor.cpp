// SPDX-License-Identifier: MIT
#include "CEWorld/CECellActor.h"
#include "CEWorld/CELocalLightFog.h"
#include "CEWorld/CEMirrors.h"
#include "CEWorld/CEGroundGrass.h"
#include "CEWorld/CEAssetCache.h"
#include "RHI.h"
#include "CEWorld/CEPrintsSubsystem.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEParticleComponent.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CENavigation.h"
#include "CEData/Navmesh.h"
#include "PhysicsEngine/PhysicsConstraintComponent.h"
#include "Engine/OverlapResult.h"
#include "ProceduralMeshComponent.h"
#include "Async/Async.h"
#include "CEWorld/CECoordinates.h"
#include "GameFramework/GameStateBase.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "PhysicsEngine/BodySetup.h"
#include "Components/SphereComponent.h"
#include "Components/BoxComponent.h"
#include "CEData/FormDatabase.h"
#include "CEData/LandRecords.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/SkyLight.h"
#include "Engine/Light.h"
#include "EngineUtils.h"
#include "GameFramework/Character.h"
#include "Components/CapsuleComponent.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/RenderRecords.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Animation/TransformProviderData.h"
#include "Engine/SkeletalMesh.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/Crc.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Components/SkyLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/TextureCube.h"
#include "CEWorld/CEActivationRules.h"
#include "CEWorld/CEExteriorActor.h"
#include "Components/PostProcessComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshOperations.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Camera/PlayerCameraManager.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "CEAssetCachePending.h"

namespace
{
	TAutoConsoleVariable<bool> CVarWater(TEXT("ce.Water"), true, TEXT("Draw exterior water surfaces."));
	TAutoConsoleVariable<bool> CVarPhysicsParts(TEXT("ce.Physics.Joints"), true,
		TEXT("Parts held by Havok constraints (hinged gates and flaps, swings, hanging chains) move under physics. Applies to cells loaded after the change."));
	TAutoConsoleVariable<float> CVarPhysicsAngularDamping(TEXT("ce.Physics.MinAngularDamping"), 0.5f,
		TEXT("Least angular damping for jointed parts (Havok's own is lower, and its hinge friction isn't modelled)."));
	TAutoConsoleVariable<int32> CVarHingeSign(TEXT("ce.Physics.HingeSign"), 1,
		TEXT("Which way an off-centre hinge range is turned (1 or -1); for checking the limits."));
	TAutoConsoleVariable<bool> CVarMeshTriggers(TEXT("ce.Scripts.MeshTriggers"), true,
		TEXT("Trigger bodies in animated meshes (Havok layer 12: can chime traps) send their reference OnTriggerEnter/Leave."));
	TAutoConsoleVariable<bool> CVarRagdollPose(TEXT("ce.Physics.RagdollPose"), true,
		TEXT("Placed skeletons and corpses take the pose saved on the reference (XRGD) instead of the mesh's own."));
	/** Havok layers the character controller passes through: clutter, weapon, biped, props, debris, dead biped, biped without controller. */
	bool IsLayerWalkThrough(uint8 Layer)
	{
		return Layer == 4 || Layer == 5 || Layer == 8 || Layer == 10 || Layer == 19 || Layer == 20 || Layer == 32 || Layer == 33;
	}
	TAutoConsoleVariable<int32> CVarDebugNoStatics(TEXT("ce.Debug.PhysicsNoWorld"), 0, TEXT("Walk-through physics parts: 1 ignore the world, 2 no gravity, 3 both (for checking joints)."));
	TAutoConsoleVariable<bool> CVarDebugFreeAngles(TEXT("ce.Debug.PhysicsFreeAngles"), false, TEXT("Joints keep their pivots but turn freely (for checking limits)."));
	/**
	 * A component simulated as a Havok body: asleep until something touches it, as in the game (a corpse keeps its
	 * saved pose, a gate hangs still, a bottle stays on its shelf). Clutter, props and body parts don't stop a walking
	 * character in the game: characters pass through them rather than standing on them. bSystem: one of several bodies
	 * of a Havok system, which don't collide with each other.
	 */
	void ConfigureBody(UStaticMeshComponent& Component, const FHavokBody& Body, bool bSystem)
	{
		Component.SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
		if (IsLayerWalkThrough(Body.Layer))
		{
			Component.SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
			Component.SetCollisionResponseToChannel(ECC_Camera, ECR_Ignore);
		}
		if (bSystem)
		{
			// Unreal only skips directly jointed pairs: these get an object type of their own that ignores itself.
			Component.SetCollisionObjectType(ECC_Destructible);
			Component.SetCollisionResponseToChannel(ECC_Destructible, ECR_Ignore);
		}
		const int32 DebugWorld = CVarDebugNoStatics.GetValueOnGameThread();
		if (DebugWorld == 1 || DebugWorld == 3)
		{
			Component.SetCollisionResponseToChannel(ECC_WorldStatic, ECR_Ignore);
			Component.SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Ignore);
		}
		if (DebugWorld >= 2)
		{
			Component.SetEnableGravity(false);
		}
		Component.BodyInstance.bSimulatePhysics = true;
		Component.BodyInstance.bStartAwake = false;
		UCEPrintsSubsystem::TrackBody(&Component); // marks in snow and mud where it lands, rolls or is dragged
		Component.BodyInstance.SetMassOverride(FMath::Max(Body.Mass, bSystem ? 1.f : 0.1f));
		Component.BodyInstance.LinearDamping = Body.LinearDamping;
		Component.BodyInstance.AngularDamping = FMath::Max(Body.AngularDamping, CVarPhysicsAngularDamping.GetValueOnGameThread());
	}

	constexpr uint32 Signature(const char (&S)[5])
	{
		return uint32(uint8(S[0])) | uint32(uint8(S[1])) << 8 | uint32(uint8(S[2])) << 16 | uint32(uint8(S[3])) << 24;
	}

	/** Base types the game lets Havok move (items, movable statics); statics hold still whatever their mesh says. */
	bool IsHavokable(uint32 BaseType)
	{
		for (const uint32 Type : { Signature("MISC"), Signature("WEAP"), Signature("ARMO"), Signature("AMMO"), Signature("ALCH"), Signature("BOOK"),
			Signature("KEYM"), Signature("NOTE"), Signature("INGR"), Signature("MSTT") })
		{
			if (BaseType == Type) return true;
		}
		return false;
	}
	TAutoConsoleVariable<bool> CVarMaterialSwaps(TEXT("ce.Render.MaterialSwaps"), true, TEXT("Placed objects drawn with their model's and their reference's material swaps (MODS, XMSP), as cells load."));
	TAutoConsoleVariable<bool> CVarFreeBodies(TEXT("ce.Physics.Clutter"), true, TEXT("Items and movable statics with a free Havok body (clutter, weapons, debris) are simulated, asleep until disturbed."));
	TAutoConsoleVariable<bool> CVarCollisionMarkers(TEXT("ce.Collision.Markers"), true, TEXT("Build the game's collision markers (invisible walls and floors)."));
	TAutoConsoleVariable<bool> CVarLogPhysics(TEXT("ce.Physics.Log"), false, TEXT("Log each physics joint as cells load."));
	// Lighting settings changed from the console re-light the loaded interiors too (the settings menu also calls it).
	void RelightWorlds(IConsoleVariable*)
	{
		if (!GEngine || IsRunningDedicatedServer()) return;
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (World && World->IsGameWorld()) ACECellActor::RefreshLighting(World);
		}
	}
	TAutoConsoleVariable<int32> CVarLighting(TEXT("ce.Lighting"), 0,
		TEXT("0 = game-style lighting (cell ambient, no dynamic GI, screen-space AO); 1 = Lumen global illumination (hardware-traced GI from the surface cache, see ce.Lighting.LumenCards; screen-space reflections unless ce.Lighting.LumenReflections), indoors and out. Changing it re-lights the loaded cells (ACECellActor::RefreshLighting)."),
		FConsoleVariableDelegate::CreateStatic(&RelightWorlds));
	// Lumen's software tracing needs mesh distance fields, which meshes built at load time don't have: its reflections
	// can only be hardware traced, and those hung an RTX 5070 Laptop (UE 5.8.4, device removed) even with engine cubes.
	TAutoConsoleVariable<bool> CVarLumenReflections(TEXT("ce.Lighting.LumenReflections"), false,
		TEXT("With ce.Lighting 1: hardware ray-traced Lumen reflections (these hung the GPU on an RTX 5070 Laptop); 0 = screen-space reflections."),
		FConsoleVariableDelegate::CreateStatic(&RelightWorlds));
	TAutoConsoleVariable<bool> CVarLumenHitLighting(TEXT("ce.Lighting.LumenHitLighting"), false,
		TEXT("With ce.Lighting 1: light Lumen's ray hits by tracing the lights there (hit lighting: sharper, a few ms more) instead of reading the surface cache. On whenever ce.Lighting.LumenCards is 0."),
		FConsoleVariableDelegate::CreateStatic(&RelightWorlds));
	TAutoConsoleVariable<bool> CVarLumenOutdoors(TEXT("ce.Lighting.LumenOutdoors"), true,
		TEXT("With ce.Lighting 1: Lumen outdoors too (0 = interiors only, the exterior keeps screen-space GI)."));
	TAutoConsoleVariable<bool> CVarScreenGI(TEXT("ce.Lighting.ScreenGI"), true,
		TEXT("Without Lumen (ce.Lighting 0): light bounces off what's on screen (Unreal's screen-space global illumination), so shade isn't flat. Quality: r.SSGI.Quality."));
	TAutoConsoleVariable<float> CVarExposureBias(TEXT("ce.ExposureBias"), 0.f,
		TEXT("Exposure compensation (EV) on top of the cell's image space."));
	TAutoConsoleVariable<int32> CVarAutoExposure(TEXT("ce.AutoExposure"), 1,
		TEXT("1 = eye adaptation within the image space's exposure range (as the game does); 0 = fixed exposure 1.0."));
	TAutoConsoleVariable<float> CVarLightIntensity(TEXT("ce.LightIntensity"), 1.f,
		TEXT("Multiplier on light brightness. 1 = Unreal intensity equal to the game's fade value, which keeps eye adaptation inside the image spaces' exposure ranges (pi, undoing Unreal's Lambert 1/pi, overexposed Vault 111)."));
	TAutoConsoleVariable<bool> CVarSplines(TEXT("ce.Splines"), true, TEXT("Draw bendable splines (power lines, wires, ropes)."));
	TAutoConsoleVariable<float> CVarSplineSag(TEXT("ce.Splines.Sag"), 1.f,
		TEXT("Wire sag: the lowest point hangs slack x span x this below the straight line (the game's curve isn't documented)."));
	TAutoConsoleVariable<float> CVarSplineThickness(TEXT("ce.Splines.Thickness"), 1.f, TEXT("Wire thickness scale (1 = the reference's thickness as the diameter)."));
	TAutoConsoleVariable<float> CVarAmbientScale(TEXT("ce.AmbientScale"), 1.f,
		TEXT("Multiplier on the cell's directional ambient light."));
	TAutoConsoleVariable<float> CVarLumenAmbientScale(TEXT("ce.LumenAmbientScale"), 0.25f,
		TEXT("With ce.Lighting 1, indoors: how much of the cell's ambient to keep alongside Lumen's bounced light (as Lumen's sky light leaking: a sealed interior shades all of its sky light)."),
		FConsoleVariableDelegate::CreateStatic(&RelightWorlds));
	TAutoConsoleVariable<float> CVarLumenExposureRange(TEXT("ce.Lighting.LumenExposureRange"), 1.5f,
		TEXT("With ce.Lighting 1: how much further (EV) eye adaptation may brighten than the image space allows, for rooms lit only through their windows."),
		FConsoleVariableDelegate::CreateStatic(&RelightWorlds));
	TAutoConsoleVariable<int32> CVarAmbientSRGB(TEXT("ce.AmbientSRGB"), 1,
		TEXT("How to read the cell's ambient and fog colour bytes: 1 = sRGB, decoded to linear like light colours; 0 = plain 0-1 values (brighter, flatter)."));
	TAutoConsoleVariable<float> CVarAmbientOcclusion(TEXT("ce.AmbientOcclusion"), 1.f,
		TEXT("Screen-space ambient occlusion strength on the ambient light, 0-1 (game-style lighting)."));
	TAutoConsoleVariable<float> CVarAmbientOcclusionRadius(TEXT("ce.AmbientOcclusion.Radius"), 120.f,
		TEXT("Ambient occlusion radius in cm (smaller: tighter contact shading in corners and under things)."));
	TAutoConsoleVariable<float> CVarAmbientOcclusionPower(TEXT("ce.AmbientOcclusion.Power"), 2.5f,
		TEXT("Ambient occlusion contrast (higher: darker creases)."));
	TAutoConsoleVariable<int32> CVarAllShadows(TEXT("ce.AllLightsCastShadows"), 0,
		TEXT("1 = every light casts shadows, not just the ones the game flags (more shadows, more GPU time)."));
	TAutoConsoleVariable<int32> CVarDebugMeshes(TEXT("ce.Debug.Meshes"), 0,
		TEXT("Debugging: 0 = normal; 1 = cell meshes with the engine default material; 2 = an engine cube with the default material in place of every mesh."));
	TAutoConsoleVariable<FString> CVarDebugSkipMeshes(TEXT("ce.Debug.SkipMeshes"), TEXT(""),
		TEXT("Debugging: comma-separated substrings; meshes whose path contains any of them aren't placed."));
	bool IsSkippedForDebugging(const FString& MeshPath)
	{
		const FString List = CVarDebugSkipMeshes.GetValueOnAnyThread();
		if (List.IsEmpty())
		{
			return false;
		}
		TArray<FString> Parts;
		List.ParseIntoArray(Parts, TEXT(","));
		return Parts.ContainsByPredicate([&](const FString& P) { return MeshPath.Contains(P.TrimStartAndEnd()); });
	}

	TAutoConsoleVariable<int32> CVarDebugMaxLights(TEXT("ce.Debug.MaxLights"), -1,
		TEXT("Debugging: create at most this many of the cell's lights (-1 = all)."));
	TAutoConsoleVariable<int32> CVarFog(TEXT("ce.Fog"), 1,
		TEXT("Draw the cell's distance fog."));
	TAutoConsoleVariable<float> CVarVolumetricFog(TEXT("ce.VolumetricFog"), 1.f,
		TEXT("Haze the cell's lights scatter in (halos around lamps, shafts through gaps): 0 = off, 1 = default density, higher = thicker. Applies on cell load."));
	TAutoConsoleVariable<int32> CVarRoomCulling(TEXT("ce.RoomCulling"), 1,
		TEXT("Draw only the rooms visible from the camera's room through portals, as the game does (hides the rest of the level through gaps in walls)."));
	TAutoConsoleVariable<int32> CVarDebugRooms(TEXT("ce.Debug.Rooms"), 0,
		TEXT("Debugging: log the camera's room and the visible rooms when they change."));
	TAutoConsoleVariable<int32> CVarLightFade(TEXT("ce.LightFade"), 1,
		TEXT("Fade lights out with distance as the cell's light fade distances say (fewer lights to draw)."));

	FLinearColor CellColor(const FColor& C)
	{
		return CVarAmbientSRGB.GetValueOnGameThread() ? FLinearColor::FromSRGBColor(C) : FLinearColor(C.R / 255.f, C.G / 255.f, C.B / 255.f);
	}

	// LIGH DATA flags.
	constexpr uint32 LightNegative = 0x4;
	constexpr uint32 LightOffByDefault = 0x20;
	constexpr uint32 LightShadowSpot = 0x400;
	constexpr uint32 LightShadowHemi = 0x800;
	constexpr uint32 LightShadowOmni = 0x1000;
	constexpr uint32 LightNonShadowSpot = 0x4000;
	constexpr uint32 LightNonSpecular = 0x8000;
}

ACECellActor::ACECellActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PostUpdateWork;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent->SetMobility(EComponentMobility::Static);
	PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcess"));
	PostProcess->SetupAttachment(RootComponent);
	PostProcess->bUnbound = true;
	// Off until an interior turns them on (ApplyCellLook): a streaming exterior cell's actor exists for a while before
	// its cell loads, and an unbound interior exposure and a second sky light flashed the whole view each time.
	PostProcess->bEnabled = false;
	Ambient = CreateDefaultSubobject<USkyLightComponent>(TEXT("Ambient"));
	Ambient->SetVisibility(false);
	Ambient->SetupAttachment(RootComponent);
	Ambient->SetMobility(EComponentMobility::Movable);
	Ambient->SourceType = SLS_SpecifiedCubemap;
	Ambient->bLowerHemisphereIsBlack = false;
	Ambient->bRealTimeCapture = false;
	// The ambient is a stand-in for the game's flat ambient; it shouldn't light the haze (that would be a uniform grey veil).
	Ambient->VolumetricScatteringIntensity = 0.f;
	Haze = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("Haze"));
	Haze->SetupAttachment(RootComponent);
	Haze->SetVisibility(false);
	FPostProcessSettings& Settings = PostProcess->Settings;
	Settings.bOverride_AutoExposureMethod = true;
	Settings.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	Settings.AutoExposureApplyPhysicalCameraExposure = false;
	Settings.bOverride_AutoExposureBias = true;
	Settings.bOverride_AutoExposureMinBrightness = true;
	Settings.bOverride_AutoExposureMaxBrightness = true;
	Settings.bOverride_AutoExposureSpeedUp = true;
	Settings.bOverride_AutoExposureSpeedDown = true;
	Settings.bOverride_HistogramLogMin = true;
	Settings.bOverride_HistogramLogMax = true;
	// The game has no local exposure; keep contrast as authored.
	Settings.bOverride_LocalExposureHighlightContrastScale = true;
	Settings.LocalExposureHighlightContrastScale = 1.f;
	Settings.bOverride_LocalExposureShadowContrastScale = true;
	Settings.LocalExposureShadowContrastScale = 1.f;
	Settings.bOverride_DynamicGlobalIlluminationMethod = true;
	Settings.bOverride_ReflectionMethod = true;
	Settings.bOverride_AmbientOcclusionIntensity = true;
	Settings.bOverride_ColorSaturation = true;
	Settings.bOverride_ColorContrast = true;
	Settings.bOverride_ColorGain = true;
	Settings.bOverride_SceneColorTint = true;
	Settings.bOverride_BloomIntensity = true;
	Settings.bOverride_BloomThreshold = true;
}

namespace
{
	// MegaLights (opt-in): the renderer samples a few lights per pixel and traces their shadows, so many shadowed lights
	// cost about the same as a few. It needs the ray tracing scene; the sun keeps its virtual shadow maps.
	void ApplyMegaLights(IConsoleVariable* Var);
	TAutoConsoleVariable<int32> CVarMegaLights(TEXT("ce.MegaLights"), 0,
		TEXT("1 = MegaLights: stochastic, ray-traced direct lighting for the cells' lights (a fixed cost per pixel however many ")
		TEXT("lights; some noise on moving lights). Needs a ray tracing GPU. 0 = Unreal's usual per-light lighting."),
		FConsoleVariableDelegate::CreateStatic(&ApplyMegaLights));

	bool MegaLightsWanted() { return CVarMegaLights.GetValueOnGameThread() != 0 && GRHISupportsRayTracing; }

	void ApplyMegaLights(IConsoleVariable*)
	{
		const bool bOn = MegaLightsWanted();
		if (IConsoleVariable* Project = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MegaLights.EnableForProject")))
		{
			if ((Project->GetInt() != 0) != bOn) Project->Set(bOn ? 1 : 0, ECVF_SetByCode);
		}
		if (CVarMegaLights.GetValueOnGameThread() != 0 && !GRHISupportsRayTracing)
		{
			UE_LOG(LogCEWorld, Warning, TEXT("MegaLights: this GPU or RHI has no ray tracing; staying with per-light lighting"));
		}
		// Its shadows need the ray tracing scene now (turning it off waits for the next cell, unless Lumen wants it).
		if (bOn) ACECellActor::UpdateRayTracing(false);
		UE_LOG(LogCEWorld, Log, TEXT("MegaLights %s"), bOn ? TEXT("on") : TEXT("off"));
	}
}

void ACECellActor::UpdateRayTracing(bool bLumen)
{
	// The ray tracing scene (every mesh's acceleration structure, always resident, rebuilt as cells stream in) serves
	// only hardware Lumen and MegaLights: without them, it's video memory and loading hitches for nothing.
	static TAutoConsoleVariable<int32> CVarRayTracing(TEXT("ce.Render.RayTracing"), -1,
		TEXT("Ray tracing scene: -1 only where Lumen (ce.Lighting=1) or MegaLights (ce.MegaLights=1) is on, 0 never, 1 always."));
	const int32 Wanted = CVarRayTracing.GetValueOnGameThread();
	const bool bMegaLights = MegaLightsWanted();
	// (A command-line setting is applied before the delegate exists: kept in step here, at every cell load.)
	if (IConsoleVariable* Project = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MegaLights.EnableForProject")); Project && (Project->GetInt() != 0) != bMegaLights)
	{
		Project->Set(bMegaLights ? 1 : 0, ECVF_SetByCode);
	}
	const bool bOn = Wanted < 0 ? (bLumen || bMegaLights) : Wanted != 0;
	if (IConsoleVariable* Enable = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RayTracing.Enable")))
	{
		if (Enable->GetBool() != bOn)
		{
			Enable->Set(bOn ? 1 : 0, ECVF_SetByCode);
			UE_LOG(LogCEWorld, Log, TEXT("Ray tracing scene %s"), bOn ? TEXT("on") : TEXT("off"));
		}
	}
}

bool ACECellActor::WantsLumen(bool bExterior)
{
	return CVarLighting.GetValueOnGameThread() == 1 && (!bExterior || CVarLumenOutdoors.GetValueOnGameThread());
}

void ACECellActor::ApplyLightingMethod(FPostProcessSettings& S, bool bLumen)
{
	S.bOverride_DynamicGlobalIlluminationMethod = S.bOverride_ReflectionMethod = true;
	S.DynamicGlobalIlluminationMethod = bLumen ? EDynamicGlobalIlluminationMethod::Lumen : EDynamicGlobalIlluminationMethod::None;
	// Lumen reflections only where they can trace: hardware ray tracing (see CVarLumenReflections), else Lumen shows
	// "has no ray tracing data" and reflects nothing.
	const bool bLumenReflections = bLumen && CVarLumenReflections.GetValueOnGameThread() && GRHISupportsRayTracing;
	S.ReflectionMethod = bLumenReflections ? EReflectionMethod::Lumen : EReflectionMethod::ScreenSpace;
	ApplyAmbientOcclusion(S, bLumen);
	if (bLumen)
	{
		// Set by code, so the console or command line can still override either.
		// Ray hits read the surface cache (the cards UCEAssetCache::BuildLumenCards gives our meshes: sky light and
		// bounce included, the cheaper mode); hit lighting when asked, or with no cards to read.
		const IConsoleVariable* Cards = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Lighting.LumenCards"));
		const int32 Mode = CVarLumenHitLighting.GetValueOnGameThread() || (Cards && Cards->GetInt() <= 0) ? 1 : 0;
		if (IConsoleVariable* HitLighting = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Lumen.HardwareRayTracing.LightingMode")); HitLighting && HitLighting->GetInt() != Mode)
		{
			HitLighting->Set(Mode, ECVF_SetByCode);
		}
		if (IConsoleVariable* HardwareReflections = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Lumen.Reflections.HardwareRayTracing")); HardwareReflections && HardwareReflections->GetInt() != (bLumenReflections ? 1 : 0))
		{
			HardwareReflections->Set(bLumenReflections ? 1 : 0, ECVF_SetByCode);
		}
	}
}

void ACECellActor::RefreshLighting(UWorld* World)
{
	if (!World || IsRunningDedicatedServer()) return;
	bool bAnyLumen = false;
	for (TActorIterator<ACECellActor> It(World); It; ++It)
	{
		ACECellActor* Cell = *It;
		if (!IsValid(Cell) || !Cell->bPostProcessOn) continue; // exterior cells: the exterior actor's look (it follows each frame)
		const bool bLumen = WantsLumen(false);
		bAnyLumen |= bLumen;
		ApplyLightingMethod(Cell->PostProcess->Settings, bLumen);
		ApplyInteriorAmbient(Cell->PostProcess->Settings, bLumen);
		ApplyImageSpace(Cell->PostProcess->Settings, Cell->CellImageSpace, bLumen); // (its exposure range follows the lighting)
	}
	UpdateRayTracing(bAnyLumen || WantsLumen(true));
	UE_LOG(LogCEWorld, Log, TEXT("Lighting refreshed: %s"), CVarLighting.GetValueOnGameThread() == 1 ? TEXT("Lumen") : CVarScreenGI.GetValueOnGameThread() ? TEXT("screen-space GI") : TEXT("game-style"));
}

void ACECellActor::ApplyInteriorAmbient(FPostProcessSettings& S, bool bLumen)
{
	// The cell's ambient is its sky light. Lumen traces sky light like daylight, so in a sealed room none of it
	// arrives: the share kept is let through untraced instead (Lumen's sky light leaking).
	S.bOverride_LumenSkylightLeaking = true;
	S.LumenSkylightLeaking = bLumen ? FMath::Clamp(CVarLumenAmbientScale.GetValueOnGameThread(), 0.f, 1.f) : 0.f;
}

void ACECellActor::ApplyAmbientOcclusion(FPostProcessSettings& S, bool bLumen)
{
	S.bOverride_AmbientOcclusionIntensity = S.bOverride_AmbientOcclusionRadius = S.bOverride_AmbientOcclusionPower = true;
	S.bOverride_AmbientOcclusionQuality = S.bOverride_AmbientOcclusionStaticFraction = S.bOverride_AmbientOcclusionFadeDistance = true;
	if (!bLumen)
	{
		S.bOverride_DynamicGlobalIlluminationMethod = true;
		S.DynamicGlobalIlluminationMethod = CVarScreenGI.GetValueOnGameThread() ? EDynamicGlobalIlluminationMethod::ScreenSpace : EDynamicGlobalIlluminationMethod::None;
	}
	S.AmbientOcclusionIntensity = bLumen ? 0.f : FMath::Clamp(CVarAmbientOcclusion.GetValueOnGameThread(), 0.f, 1.f);
	S.AmbientOcclusionRadius = FMath::Max(10.f, CVarAmbientOcclusionRadius.GetValueOnGameThread());
	S.AmbientOcclusionPower = FMath::Clamp(CVarAmbientOcclusionPower.GetValueOnGameThread(), 0.1f, 8.f);
	S.AmbientOcclusionQuality = 100.f;
	S.AmbientOcclusionStaticFraction = 1.f;
	S.AmbientOcclusionFadeDistance = 20000.f;
}

void ACECellActor::ApplyCellLook(const FCellRenderList& List)
{
	const FCellLighting& L = List.Lighting;
	const bool bLumen = WantsLumen(false);
	UpdateRayTracing(bLumen);
	bPostProcessOn = true;
	PostProcess->bEnabled = bViewed;
	Ambient->SetVisibility(true);
	FPostProcessSettings& S = PostProcess->Settings;
	ApplyLightingMethod(S, bLumen);
	ApplyInteriorAmbient(S, bLumen);

	// Directional ambient: a sky light whose cubemap faces (+X, -X, +Y, -Y, +Z, -Z in Unreal axes) are the six
	// face colours, so a surface facing a direction is lit mostly by that face's colour. Being sky light rather
	// than emissive, screen-space AO darkens it in corners and crevices, as the game's AO does.
	{
		// (Lumen's share is the light's intensity, so RefreshLighting can change it without rebuilding the cubemap.)
		const float Scale = CVarAmbientScale.GetValueOnGameThread();
		FLinearColor Faces[FCellLighting::NumFaces];
		for (int32 Face = 0; Face < FCellLighting::NumFaces; ++Face)
		{
			Faces[CEWorld::ToUnrealAmbientFace(Face, CEWorld::AmbientSkyOnZNeg())] = CellColor(L.bHasDirectionalAmbient ? L.DirectionalAmbient[Face] : L.Ambient) * Scale;
		}
		constexpr int32 Size = 4;
		AmbientCube = UTextureCube::CreateTransient(Size, Size, PF_FloatRGBA, MakeUniqueObjectName(GetTransientPackage(), UTextureCube::StaticClass(), TEXT("CellAmbient")));
		FTexture2DMipMap& Mip = AmbientCube->GetPlatformData()->Mips[0];
		FFloat16Color* Texels = static_cast<FFloat16Color*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
		for (int32 Face = 0; Face < FCellLighting::NumFaces; ++Face)
		{
			for (int32 i = 0; i < Size * Size; ++i)
			{
				Texels[Face * Size * Size + i] = FFloat16Color(Faces[Face]);
			}
		}
		Mip.BulkData.Unlock();
		AmbientCube->SRGB = false;
		AmbientCube->UpdateResource();
		Ambient->CubemapResolution = 16;
		Ambient->SetCubemap(AmbientCube);
		Ambient->SetIntensity(1.f);
		Ambient->RecaptureSky();
	}

	FImageSpace Space = List.bHasImageSpace ? List.ImageSpace : FImageSpace();
	CellImageSpace = Space;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->ApplyImageSpaceModifiers(Space);
	ApplyImageSpace(S, Space, bLumen);

	// Volumetric haze: no colour of its own (inscattering black), only what local lights scatter in it.
	const float HazeDensity = CVarVolumetricFog.GetValueOnGameThread();
	if (HazeDensity > 0.f)
	{
		Haze->SetFogDensity(0.15f * HazeDensity);
		Haze->SetFogHeightFalloff(0.001f);
		Haze->SetFogInscatteringColor(FLinearColor::Black);
		Haze->SetDirectionalInscatteringColor(FLinearColor::Black);
		Haze->SetVolumetricFog(true);
		Haze->SetVolumetricFogScatteringDistribution(0.5f);
		Haze->SetVolumetricFogAlbedo(FColor::White);
		Haze->SetVolumetricFogExtinctionScale(1.f);
		Haze->SetVolumetricFogDistance(12000.f);
		Haze->SetWorldLocation(Bounds.IsValid ? Bounds.GetCenter() : FVector::ZeroVector);
		Haze->SetVisibility(true);
	}
	else
	{
		Haze->SetVisibility(false);
	}

	// Distance fog: amount = FogMax * ((depth - near) / (far - near)) ^ FogPower, colour from near to far.
	S.WeightedBlendables.Array.Reset();
	Fog = nullptr;
	// No Interior Fog (GLXRM_NoInteriorFog.dll): interiors (and their lighting templates) without distance fog.
	bool bNoInteriorFog = false;
	if (List.Cell.bInterior)
	{
		FString DataError;
		UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(DataError) : nullptr;
		bNoInteriorFog = Data && Data->HasF4sePlugin(TEXT("GLXRM_NoInteriorFog.dll"));
	}
	if (CVarFog.GetValueOnGameThread() && !bNoInteriorFog && L.FogMax > 0.f && L.FogFar > L.FogNear)
	{
		if (UMaterialInterface* FogMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Fog.M_CE_Fog")))
		{
			Fog = UMaterialInstanceDynamic::Create(FogMaterial, this);
			Fog->SetScalarParameterValue(TEXT("FogNear"), float(L.FogNear * CEWorld::UnitsToCm));
			Fog->SetScalarParameterValue(TEXT("FogFar"), float(L.FogFar * CEWorld::UnitsToCm));
			Fog->SetScalarParameterValue(TEXT("FogPower"), FMath::Max(L.FogPower, 0.01f));
			Fog->SetScalarParameterValue(TEXT("FogMax"), FMath::Clamp(L.FogMax, 0.f, 1.f));
			Fog->SetVectorParameterValue(TEXT("FogNearColor"), CellColor(L.FogNearColor));
			Fog->SetVectorParameterValue(TEXT("FogFarColor"), CellColor(L.FogFarColor));
			S.WeightedBlendables.Array.Add(FWeightedBlendable(1.f, Fog));
		}
	}

	UE_LOG(LogCEWorld, Log, TEXT("Cell look: %s lighting, image space %s (exposure %.2f-%.2f, middle grey %.2f), ambient Z+ %s Z- %s, fog %s (%.0f-%.0f, max %.2f), light fade %.0f-%.0f"),
		bLumen ? TEXT("Lumen") : TEXT("game-style"), List.bHasImageSpace ? *Space.EditorId : TEXT("(default)"), Space.ExposureMin, Space.ExposureMax, Space.MiddleGray,
		*L.DirectionalAmbient[FCellLighting::ZPos].ToString(), *L.DirectionalAmbient[FCellLighting::ZNeg].ToString(),
		Fog ? TEXT("on") : TEXT("off"), L.FogNear, L.FogFar, L.FogMax, L.LightFadeBegin, L.LightFadeEnd);
}

bool ACECellActor::LoadCell(const FFormKey& Cell, FString& OutError)
{
	return LoadCellImpl(Cell, nullptr, OutError);
}

bool ACECellActor::LoadExteriorCell(const FFormKey& Cell, const FExteriorOptions& Options, FString& OutError)
{
	return LoadCellImpl(Cell, &Options, OutError);
}

struct FCECellPrep
{
	FFormKey Cell;
	bool bOk = false;
	FString Error;
	FCellRenderList List;
	double ListTime = 0;
	/** The cell's navmeshes (NAVM), linked and indexed. */
	TSharedPtr<FCENavGraph> Navigation;
	int32 NavmeshesFailed = 0;
	bool bExterior = false;
	/** Trees and bushes here are grown (UCEAssetCache::GetGrownPlant), not the game's models. */
	bool bGrowPlants = false;
	bool bHasGrid = false;
	FIntPoint Grid = FIntPoint::ZeroValue;
	float DefaultLandHeight = 0.f;
	FLandData Land;
	/** Each land texture's grasses (ground grass, CEGroundGrass.cpp). */
	TMap<FFormKey, TArray<FGrassInfo>> Grasses;
	bool bHasWater = false;
	float WaterHeight = 0.f;
	FWaterType Water;
	/** Water types of placed water objects (ponds, creeks, puddles), by type form. */
	TMap<FFormKey, FWaterType> PlacedWater;
	/** Placed weapons as their default mods assemble them (the record's model is mostly an empty receiver dummy), by item. */
	TMap<int32, TArray<FCEWeaponPart>> WeaponParts;
	/** Material swaps items are drawn with (their model's and their own): the distinct sets, and each item's (-1: none). */
	TArray<TMap<FString, FString>> SwapSets;
	TArray<int32> ItemSwapSet;
	TSharedPtr<FCEPreparedAssets> Assets;
};

/** A cell around Sanctuary: named for it, or in a location (or one inside a location) named for it. */
static bool IsSanctuaryCell(const FFormDatabase& Db, const FFormKey& Cell)
{
	FRecordData R;
	FString Error;
	if (!Db.Read(Cell, R, Error)) return false;
	if (R.GetString(CEData::MakeTag("EDID")).Contains(TEXT("Sanctuary"))) return true;
	FFormKey Location = R.GetFormKey(CEData::MakeTag("XLCN"));
	for (int32 Depth = 0; Depth < 8 && !Location.IsNull(); ++Depth)
	{
		FRecordData L;
		if (!Db.Read(Location, L, Error)) return false;
		if (L.GetString(CEData::MakeTag("EDID")).Contains(TEXT("Sanctuary"))) return true;
		Location = L.GetFormKey(CEData::MakeTag("PNAM"));
	}
	return false;
}

TSharedRef<FCECellPrep> ACECellActor::PrepareCell(const TSharedRef<const FCEGameData>& Data, const UCEAssetCache& Cache, const FFormKey& Cell,
	const FExteriorOptions* Exterior, int32 AreaSlot)
{
	TSharedRef<FCECellPrep> Prep = MakeShared<FCECellPrep>();
	Prep->Cell = Cell;
	const double Start = FPlatformTime::Seconds();
	const FDataVfs& Vfs = Data->GetVfs();
	if (!CEData::BuildCellRenderList(Data->GetDatabase(), Cell, Prep->List, Prep->Error, [&](const FString& Path) { return Vfs.Exists(Path); },
		Exterior ? TConstArrayView<FFormKey>(Exterior->PersistentReferences) : TConstArrayView<FFormKey>()))
	{
		return Prep;
	}
	Prep->ListTime = FPlatformTime::Seconds() - Start;
	// Grown trees and bushes (ce.Trees.Grown): everywhere, or around Sanctuary.
	{
		const int32 GrowMode = UCEAssetCache::GetGrownPlantsMode();
		Prep->bGrowPlants = GrowMode >= 2 || (GrowMode == 1 && IsSanctuaryCell(Data->GetDatabase(), Cell));
	}

	// Where actors walk: the cell's own navmeshes, as the data (and mods) left them.
	Prep->Navigation = MakeShared<FCENavGraph>();
	const FVector NavOrigin = CEWorld::AreaOrigin(Exterior ? Exterior->AreaSlot : AreaSlot); // (laid out in the cell's area slot)
	for (const FFormKey& Navmesh : Data->GetDatabase().GetCellNavmeshes(Cell))
	{
		FRecordData Record;
		FString NavError;
		FNavmesh Mesh;
		if (Data->GetDatabase().Read(Navmesh, Record, NavError) && !(Record.Flags & 0x800) && CEData::DecodeNavmesh(Record, Mesh, &NavError))
		{
			Prep->Navigation->Add(Mesh, NavOrigin);
		}
		else if (!(Record.Flags & 0x800)) ++Prep->NavmeshesFailed;
	}
	Prep->Navigation->Build();

	TArray<FString> MeshPaths;
	for (const FCellRenderList::FItem& Item : Prep->List.Items)
	{
		if (!Item.MeshPath.IsEmpty() && !IsSkippedForDebugging(Item.MeshPath)) MeshPaths.Add(Item.MeshPath);
		// A weapon lying about (the Overseer's 10mm): its parts, loaded with the rest.
		if (Item.BaseType == CEData::MakeTag("WEAP") && !Item.Base.IsNull())
		{
			TArray<FCEWeaponPart> Parts;
			FString WeaponError;
			if (CEWorld::AssembleWeapon(*Data, Item.Base, Parts, WeaponError) && Parts.Num() > 1)
			{
				for (const FCEWeaponPart& Part : Parts) if (!IsSkippedForDebugging(Part.Model)) MeshPaths.Add(Part.Model);
				Prep->WeaponParts.Add(int32(&Item - Prep->List.Items.GetData()), MoveTemp(Parts));
			}
		}
	}
	TArray<FString> LandColor, LandNormal;
	if (Exterior)
	{
		Prep->bExterior = true;
		Prep->DefaultLandHeight = Exterior->DefaultLandHeight;
		Prep->bHasGrid = Data->GetDatabase().GetCellGrid(Cell, Prep->Grid);
		FRecordData LandRecord;
		FString LandError;
		const FFormKey LandForm = Data->GetDatabase().GetCellLand(Cell);
		if (!LandForm.IsNull() && Data->GetDatabase().Read(LandForm, LandRecord, LandError))
		{
			CEData::DecodeLand(LandRecord, Prep->Land);
		}
		// Read the terrain's textures now too (BuildLandscape then finds them cached).
		TSet<FFormKey> LandTextures;
		for (const FLandData::FQuadrant& Quadrant : Prep->Land.Quadrants)
		{
			LandTextures.Add(Quadrant.Base);
			for (const FLandData::FLayer& Layer : Quadrant.Layers) LandTextures.Add(Layer.Texture);
		}
		for (const FFormKey& Texture : LandTextures)
		{
			const TPair<FString, FString> Paths = Cache.ReadLandTexturePaths(Texture);
			LandColor.Add(Paths.Key);
			LandNormal.Add(Paths.Value);
		}
		// Ground grass: each texture's grasses; the game's models it uses load with the cell's.
		if (const int32 GrassStyle = CEWorld::GroundGrassStyle(); GrassStyle > 0)
		{
			for (const FFormKey& Texture : LandTextures)
			{
				TArray<FGrassInfo> Found;
				for (const FFormKey& G : CEData::ReadLandTextureGrasses(Data->GetDatabase(), Texture))
				{
					FRecordData GrassRecord;
					FString GrassError;
					FGrassInfo Info;
					if (!Data->GetDatabase().Read(G, GrassRecord, GrassError) || !CEData::DecodeGrass(GrassRecord, Info)) continue;
					Info.Form = G;
					if (!Info.Model.IsEmpty() && (GrassStyle == 2 || !CEWorld::IsGrassBlades(Info))) MeshPaths.AddUnique(Info.Model);
					Found.Add(MoveTemp(Info));
				}
				if (Found.Num()) Prep->Grasses.Add(Texture, MoveTemp(Found));
			}
		}
		// Water: the cell's own height and type, or the worldspace's.
		const FCellInfo& Info = Prep->List.Cell;
		if (Info.bHasWater && CVarWater.GetValueOnAnyThread())
		{
			Prep->bHasWater = true;
			Prep->WaterHeight = Info.bHasWaterHeight ? Info.WaterHeight : Exterior->DefaultWaterHeight;
			const FFormKey Type = Info.WaterType.IsNull() ? Exterior->DefaultWaterType : Info.WaterType;
			FRecordData WaterRecord;
			FString WaterError;
			if (!Type.IsNull() && Data->GetDatabase().Read(Type, WaterRecord, WaterError))
			{
				CEData::DecodeWaterType(WaterRecord, Prep->Water);
			}
			if (!Prep->Water.NoiseTextures[0].IsEmpty())
			{
				LandNormal.Add(Prep->Water.NoiseTextures[0]);
			}
		}
	}
	// Placed water: each object's own water type (colours, noise, and which way it flows).
	for (const FCellRenderList::FItem& Item : Prep->List.Items)
	{
		if (Item.WaterType.IsNull() || Prep->PlacedWater.Contains(Item.WaterType))
		{
			continue;
		}
		FWaterType& Type = Prep->PlacedWater.Add(Item.WaterType);
		FRecordData WaterRecord;
		FString WaterError;
		if (Data->GetDatabase().Read(Item.WaterType, WaterRecord, WaterError))
		{
			CEData::DecodeWaterType(WaterRecord, Type);
		}
		if (!Type.NoiseTextures[0].IsEmpty())
		{
			LandNormal.AddUnique(Type.NoiseTextures[0]);
		}
	}
	for (const FCellRenderList::FSpline& Spline : Prep->List.Splines)
	{
		if (!Spline.Diffuse.IsEmpty()) LandColor.AddUnique(Spline.Diffuse);
		if (!Spline.Normal.IsEmpty()) LandNormal.AddUnique(Spline.Normal);
	}
	// Material swaps: each distinct set read once, its textures loaded with the rest.
	TArray<FString> SwapLinear;
	{
		TMap<FString, int32> SetByKey;
		Prep->ItemSwapSet.Init(INDEX_NONE, Prep->List.Items.Num());
		for (int32 i = 0; i < Prep->List.Items.Num(); ++i)
		{
			const FCellRenderList::FItem& Item = Prep->List.Items[i];
			if (Item.MaterialSwaps.IsEmpty() || Item.MeshPath.IsEmpty() || !CVarMaterialSwaps.GetValueOnAnyThread()) continue;
			FString Key;
			for (const FFormKey& S : Item.MaterialSwaps) Key += S.ToString() + TEXT(";");
			if (const int32* Found = SetByKey.Find(Key)) { Prep->ItemSwapSet[i] = *Found; continue; }
			TMap<FString, FString> Swaps = CEWorld::ReadMaterialSwaps(*Data, Item.MaterialSwaps);
			if (Swaps.IsEmpty()) { SetByKey.Add(Key, INDEX_NONE); continue; }
			Cache.GetSwapTextures(Swaps, LandColor, LandNormal, SwapLinear);
			const int32 Index = Prep->SwapSets.Add(MoveTemp(Swaps));
			SetByKey.Add(Key, Index);
			Prep->ItemSwapSet[i] = Index;
		}
	}
	Prep->Assets = Cache.PrepareAssets(MeshPaths, LandColor, LandNormal, SwapLinear);
	Prep->bOk = true;
	return Prep;
}

bool ACECellActor::LoadCellImpl(const FFormKey& Cell, const FExteriorOptions* Exterior, FString& OutError)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!Subsystem)
	{
		OutError = TEXT("no game instance");
		return false;
	}
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(OutError);
	if (!Data)
	{
		return false;
	}
	if (Exterior) SetAreaSlot(Exterior->AreaSlot);
	Subsystem->SetCellSlot(Cell, AreaSlot);
	const TSharedRef<FCECellPrep> Prep = PrepareCell(Data.ToSharedRef(), *Subsystem->GetAssetCache(), Cell, Exterior, AreaSlot);
	if (!Prep->bOk)
	{
		OutError = Prep->Error;
		return false;
	}
	Subsystem->GetAssetCache()->CommitAssets(*Prep->Assets, LoadStats, DBL_MAX);
	return FinishCell(*Prep, OutError) && NotifyScripts();
}

void ACECellActor::BeginLoadExteriorCell(const FFormKey& Cell, const FExteriorOptions& Options)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(Error) : nullptr;
	LoadedCell = Cell;
	PersistentReferences = Options.PersistentReferences;
	SetAreaSlot(Options.AreaSlot);
	if (Subsystem) Subsystem->SetCellSlot(Cell, AreaSlot);
	if (!Data)
	{
		TSharedRef<FCECellPrep> Failed = MakeShared<FCECellPrep>();
		Failed->Error = Error;
		Pending = Failed;
		return;
	}
	// The cache lives as long as the world subsystem; EndPlay waits for the task.
	const UCEAssetCache* Cache = Subsystem->GetAssetCache();
	PendingTask = AsyncPool(UCEAssetCache::GetPreparePool(), [Data = Data.ToSharedRef(), Cache, Cell, Options]() -> TSharedPtr<FCECellPrep>
	{
		return PrepareCell(Data, *Cache, Cell, &Options);
	});
}

ACECellActor::ELoadProgress ACECellActor::ContinueLoad(double Deadline, FString& OutError)
{
	if (!Pending)
	{
		if (!PendingTask.IsValid())
		{
			return ELoadProgress::Done;
		}
		if (!PendingTask.IsReady())
		{
			return ELoadProgress::Loading;
		}
		Pending = PendingTask.Get();
		PendingTask = TFuture<TSharedPtr<FCECellPrep>>();
	}
	if (!Pending->bOk)
	{
		OutError = Pending->Error;
		Pending.Reset();
		return ELoadProgress::Failed;
	}
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	if (!Subsystem->GetAssetCache()->CommitAssets(*Pending->Assets, LoadStats, Deadline))
	{
		return ELoadProgress::Loading;
	}
	const TSharedPtr<FCECellPrep> Prep = MoveTemp(Pending);
	Pending.Reset();
	return FinishCell(*Prep, OutError) && NotifyScripts() ? ELoadProgress::Done : ELoadProgress::Failed;
}

bool ACECellActor::NotifyScripts()
{
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
	{
		// Scripts run on the server only.
		if (GetNetMode() != NM_Client) Scripts->OnCellLoaded(this);
		if (!EnableChangedHandle.IsValid()) EnableChangedHandle = Scripts->OnEnableChanged.AddUObject(this, &ACECellActor::OnReferenceEnableChanged);
		if (!LightBrokenHandle.IsValid())
		{
			LightBrokenHandle = Scripts->OnLightBroken.AddWeakLambda(this, [this](const FFormKey& Reference) { ShowLightBroken(Reference, true); });
		}
		// Lights shot out before (this visit, an earlier one, or on the host before this player joined) stay dark.
		for (const FFormKey& Reference : LightReferences)
		{
			if (Scripts->IsLightBroken(Reference)) ShowLightBroken(Reference, false);
		}
		if (GetNetMode() == NM_Client) Scripts->NoteEnableChildren(*this);
		// Shown as the scripts have it now: what starts disabled may be enabled already, and what was taken or
		// disabled since (on an earlier visit) stays gone.
		TMap<FFormKey, bool> Start;
		for (const FCellRenderList::FItem& Item : PlacedItems)
		{
			if (Start.Contains(Item.Reference)) continue;
			// Scrapped in a settlement (clients learn it by replication, not from scripts).
			const bool bDisabled = Scripts->IsDisabled(Item.Reference) || UCEWorkshopSubsystem::IsScrappedIn(GetWorld(), Item.Reference);
			if (Item.bStartsDisabled || bDisabled) Start.Add(Item.Reference, !bDisabled);
		}
		ShowReferences(Start);
		// Objects as far through what scripts last played on them as they are (a remote player's: the host's; the
		// host's own, loaded again or from a save: Vault 111's gear door stays rolled open).
		Scripts->ApplyHostAnimations(*this);
		// Collision markers as scripts left them (enabled or disabled before this cell loaded).
		for (const TPair<FFormKey, TArray<TWeakObjectPtr<UPrimitiveComponent>>>& Marker : CollisionMarkers)
		{
			const bool bEnabled = !Scripts->IsDisabled(Marker.Key);
			for (const TWeakObjectPtr<UPrimitiveComponent>& Shape : Marker.Value)
			{
				if (Shape.IsValid()) Shape->SetCollisionEnabled(bEnabled ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
			}
		}
	}
	return true;
}

void ACECellActor::ShowReferences(const TMap<FFormKey, bool>& Shown)
{
	if (Shown.IsEmpty()) return;
	auto ShowComponent = [this](UPrimitiveComponent* Component, bool bEnabled)
	{
		if (!Component) return;
		Component->SetHiddenInGame(!bEnabled, true);
		if (!bEnabled)
		{
			if (!HiddenCollision.Contains(Component)) HiddenCollision.Add(Component, Component->GetCollisionEnabled());
			Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
		else if (const ECollisionEnabled::Type* Was = HiddenCollision.Find(Component))
		{
			Component->SetCollisionEnabled(*Was);
			HiddenCollision.Remove(Component);
		}
	};
	for (FAnimatedInstance& Instance : Animated)
	{
		const bool* bEnabled = Shown.Find(Instance.Reference);
		if (!bEnabled) continue;
		for (UStaticMeshComponent* Part : Instance.Parts) ShowComponent(Part, *bEnabled);
		if (Instance.Skin) Instance.Skin->SetHiddenInGame(!*bEnabled, true);
	}
	for (const TPair<TObjectKey<UPrimitiveComponent>, TArray<int32>>& Pair : ComponentItems)
	{
		UPrimitiveComponent* Component = Pair.Key.ResolveObjectPtr();
		if (UInstancedStaticMeshComponent* Batch = Cast<UInstancedStaticMeshComponent>(Component))
		{
			// Its instances in a batch: shrunk away (and their collision with them), or put back.
			for (int32 i = 0; i < Pair.Value.Num(); ++i)
			{
				const bool* bEnabled = PlacedItems.IsValidIndex(Pair.Value[i]) ? Shown.Find(PlacedItems[Pair.Value[i]].Reference) : nullptr;
				if (!bEnabled) continue;
				// (Drawn by stand-ins: its placed copy stays hidden.)
				static const bool bKeptHidden = false;
				if (*bEnabled && LookStandIns.Contains(PlacedItems[Pair.Value[i]].Reference)) bEnabled = &bKeptHidden;
				const TPair<TObjectKey<UPrimitiveComponent>, int32> Key(Pair.Key, i);
				if (!*bEnabled && !HiddenInstances.Contains(Key))
				{
					FTransform Was;
					if (!Batch->GetInstanceTransform(i, Was, true)) continue;
					HiddenInstances.Add(Key, Was);
					FTransform Gone = Was;
					Gone.SetScale3D(FVector::ZeroVector);
					Batch->UpdateInstanceTransform(i, Gone, true, true, true);
				}
				else if (*bEnabled)
				{
					FTransform Was;
					if (HiddenInstances.RemoveAndCopyValue(Key, Was)) Batch->UpdateInstanceTransform(i, Was, true, true, true);
				}
			}
			continue;
		}
		// A component of its own: all its items one reference's.
		if (!Component || !Pair.Value.Num() || !PlacedItems.IsValidIndex(Pair.Value[0])) continue;
		const FFormKey& Reference = PlacedItems[Pair.Value[0]].Reference;
		const bool* bEnabled = Shown.Find(Reference);
		if (!bEnabled) continue;
		if (Pair.Value.ContainsByPredicate([&](int32 i) { return !PlacedItems.IsValidIndex(i) || PlacedItems[i].Reference != Reference; })) continue;
		ShowComponent(Component, *bEnabled && (StandInComponents.Contains(Component) || !LookStandIns.Contains(Reference)));
	}
	// Trees and bushes drawn as foliage instances (the game's model under them only kept for collision).
	bool bFoliageChanged = false;
	for (FFoliagePlacement& Placement : FoliagePlacements)
	{
		if (const bool* bEnabled = Shown.Find(Placement.Reference); bEnabled && Placement.bHidden == *bEnabled)
		{
			Placement.bHidden = !*bEnabled;
			bFoliageChanged = true;
		}
	}
	if (bFoliageChanged) RebuildFoliage();
	for (int32 i = 0; i < ParticleComponents.Num() && i < ParticleReferences.Num(); ++i)
	{
		if (const bool* bEnabled = Shown.Find(ParticleReferences[i]); bEnabled && ParticleComponents[i])
		{
			ParticleComponents[i]->SetEmitting(*bEnabled);
			ParticleComponents[i]->SetHiddenInGame(!*bEnabled);
		}
	}
	for (int32 i = 0; i < Lights.Num() && i < LightReferences.Num(); ++i)
	{
		if (const bool* bEnabled = Shown.Find(LightReferences[i]); bEnabled && Lights[i]) Lights[i]->SetHiddenInGame(!*bEnabled);
	}
}

namespace { FFormKey TriggerActorReference(const AActor* Other); }

void ACECellActor::OnReferenceEnableChanged(const FFormKey& Reference, bool bEnabled)
{
	if (const TArray<TWeakObjectPtr<UPrimitiveComponent>>* Shapes = CollisionMarkers.Find(Reference))
	{
		for (const TWeakObjectPtr<UPrimitiveComponent>& Shape : *Shapes)
		{
			if (Shape.IsValid()) Shape->SetCollisionEnabled(bEnabled ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
		}
	}
	ShowReferences({ { Reference, bEnabled } });
	if (!bEnabled || !HasAuthority()) return;
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	for (const TPair<TObjectKey<UPrimitiveComponent>, FFormKey>& Trigger : TriggerReferences)
	{
		UPrimitiveComponent* Volume = Trigger.Value == Reference ? Trigger.Key.ResolveObjectPtr() : nullptr;
		if (!Volume || !Scripts) continue;
		TArray<AActor*> Inside;
		Volume->GetOverlappingActors(Inside, APawn::StaticClass());
		for (AActor* Other : Inside)
		{
			const FFormKey Actor = TriggerActorReference(Other);
			if (!Actor.IsNull()) Scripts->OnTriggerEnter(Reference, Actor);
		}
	}
	for (const TPair<TObjectKey<UPrimitiveComponent>, int32>& Auto : AutoDoorVolumes)
	{
		UPrimitiveComponent* Volume = Doors.IsValidIndex(Auto.Value) && Doors[Auto.Value].Reference == Reference ? Auto.Key.ResolveObjectPtr() : nullptr;
		if (!Volume) continue;
		TArray<AActor*> Inside;
		Volume->GetOverlappingActors(Inside, APawn::StaticClass());
		for (AActor* Other : Inside)
		{
			OnAutoDoorOverlap(Volume, Other, nullptr, 0, false, FHitResult());
			break;
		}
	}
}

void ACECellActor::EndPlay(const EEndPlayReason::Type Reason)
{
	if (UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr)
	{
		Subsystem->ClearCellSlot(GetCell(), AreaSlot);
	}
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
	{
		Scripts->OnCellUnloaded(this);
		Scripts->OnEnableChanged.Remove(EnableChangedHandle);
		EnableChangedHandle.Reset();
		Scripts->OnLightBroken.Remove(LightBrokenHandle);
		LightBrokenHandle.Reset();
	}
	StopCellAudio();
	if (UCEMirrorSubsystem* Mirrors = GetWorld() ? GetWorld()->GetSubsystem<UCEMirrorSubsystem>() : nullptr) Mirrors->RemoveAll(this);
	if (PendingTask.IsValid())
	{
		const FCEPendingBudget::FReleaseScope Release; // a load held back for the game thread to commit: let it finish
		PendingTask.Wait();
	}
	Super::EndPlay(Reason);
}

bool ACECellActor::FinishCell(FCECellPrep& Prep, FString& OutError)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(OutError) : nullptr;
	if (!Data)
	{
		return false;
	}
	const FFormKey Cell = Prep.Cell;
	LoadedCell = Cell;
	const FCellRenderList& List = Prep.List;
	const double ListTime = Prep.ListTime;
	double Start = FPlatformTime::Seconds();
	UCEAssetCache* Cache = Subsystem->GetAssetCache();
	if (Prep.bExterior)
	{
		// The sky, sun, fog and exposure come from the exterior as a whole.
		PostProcess->bEnabled = false;
		bPostProcessOn = false;
		Ambient->SetVisibility(false);
		Haze->SetVisibility(false);
	}
	else
	{
		ApplyCellLook(List);
	}
	Hazards.Reset();
	for (const FCellRenderList::FHazard& H : List.Hazards) Hazards.Add({ H.Reference, H.Base, PlacedPosition(H.Placement.Position), H.Placement.Scale });

	// Lights fade out between the cell's light fade distances from the camera.
	const bool bLightFade = CVarLightFade.GetValueOnGameThread() && List.Lighting.LightFadeEnd > 0.f;
	const float FadeEnd = float(List.Lighting.LightFadeEnd * CEWorld::UnitsToCm);
	const float FadeRange = float(FMath::Max(0.f, List.Lighting.LightFadeEnd - List.Lighting.LightFadeBegin) * CEWorld::UnitsToCm);

	Start = FPlatformTime::Seconds();
	// Rooms and portals in Unreal space (at most 64 rooms are culled; with more, everything is drawn).
	if (List.Rooms.Num() <= 64)
	{
		for (const FCellRenderList::FRoom& Room : List.Rooms)
		{
			FCullRoom& R = CullRooms.AddDefaulted_GetRef();
			FPlacement Placement = Room.Placement;
			R.ToWorld = PlacedTransform(Placement);
			R.ToWorld.SetScale3D(FVector::OneVector);
			R.Extents = FVector(Room.Extents) * Placement.Scale * CEWorld::UnitsToCm;
			R.Volume = R.Extents.X * R.Extents.Y * R.Extents.Z;
			R.Linked = Room.LinkedRooms;
		}
		for (const FCellRenderList::FPortal& Portal : List.Portals)
		{
			FCullPortal& P = CullPortals.AddDefaulted_GetRef();
			const FTransform T = PlacedTransform(Portal.Placement);
			const FVector E = FVector(Portal.Extents) * CEWorld::UnitsToCm; // scale already in T
			const FVector X = T.TransformVector(FVector(E.X, 0, 0));
			const FVector Z = T.TransformVector(FVector(0, 0, E.Z));
			P.Center = T.GetLocation();
			P.Corners[0] = P.Center - X - Z;
			P.Corners[1] = P.Center + X - Z;
			P.Corners[2] = P.Center + X + Z;
			P.Corners[3] = P.Center - X + Z;
			P.Normal = FVector::CrossProduct(X, Z).GetSafeNormal();
			P.HalfWidth = X.Size();
			P.HalfHeight = Z.Size();
			P.RoomA = Portal.RoomA;
			P.RoomB = Portal.RoomB;
		}
	}
	// Batched by mesh, rooms, and water type (placed water meshes are shared by many types).
	TMap<TTuple<UStaticMesh*, uint64, FFormKey, bool, int32>, UInstancedStaticMeshComponent*> ByMesh;
	// (And by material swaps: each set its own batches.)
	ItemSwapSets = Prep.SwapSets;
	ItemSwapSet = Prep.ItemSwapSet;
	int32 NumSwapped = 0;
	auto ApplyItemSwaps = [&](UMeshComponent& Component, int32 ItemIndex)
	{
		const int32 Set = ItemSwapSet.IsValidIndex(ItemIndex) ? ItemSwapSet[ItemIndex] : INDEX_NONE;
		if (ItemSwapSets.IsValidIndex(Set) && Cache->ApplyMaterialSwaps(Component, ItemSwapSets[Set])) ++NumSwapped;
	};
	// Nanite foliage species standing in for trees and bushes, one component per species.
	// The world weather's bare trees as the cell is built (it may change later: SetFoliageBare).
	if (UMaterialParameterCollection* Look = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/CEWorld/Materials/MPC_CE_Weather.MPC_CE_Weather")))
	{
		FLinearColor Value;
		if (UMaterialParameterCollectionInstance* Instance = GetWorld()->GetParameterCollectionInstance(Look); Instance && Instance->GetVectorParameterValue(FName(TEXT("World")), Value))
		{
			FoliageBare = Value.R;
		}
	}
	Animated.Reset();
	Doors.Reset();
	TMap<FFormKey, int32> AnimatedByReference;
	int32 NumShadowLights = 0, NumSpotLights = 0, NumBadTransforms = 0, NumWaterSurfaces = 0, NumGrownPlants = 0;
	Navigation = Prep.Navigation;
	if (Navigation && Navigation->NumNavmeshes())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Navigation: %d navmeshes, %d triangles%s"), Navigation->NumNavmeshes(), Navigation->NumTriangles(),
			Prep.NavmeshesFailed ? *FString::Printf(TEXT(" (%d unreadable)"), Prep.NavmeshesFailed) : TEXT(""));
	}
	PlacedItems = List.Items;
	PlacedActors = List.Actors;
	PlacedMarkers = List.Markers;
	PlacedWaterSurfaces.Reset();
	ComponentItems.Reset();
	LooseBodies.Reset();
	AppliedLooks.Reset();
	LookStandIns.Reset();
	StandInComponents.Reset();
	for (const FCellRenderList::FItem& Item : List.Items)
	{
		const int32 ItemIndex = int32(&Item - List.Items.GetData());
		FTransform World = PlacedTransform(Item.Placement);
		if (Item.bHasLocal)
		{
			World = CEWorld::ToUnrealTransform(Item.Local) * World;
		}

		if (World.ContainsNaN() || World.GetScale3D().GetMin() <= UE_KINDA_SMALL_NUMBER)
		{
			++NumBadTransforms;
			continue;
		}
		UStaticMesh* ItemMesh = Item.MeshPath.IsEmpty() || IsSkippedForDebugging(Item.MeshPath) ? nullptr : Cache->FindMesh(Item.MeshPath);
		// A Nanite foliage species drawn in its place: the game's model stays, unseen, for collision (and for what asks
		// whether a tree is there: drifts, fires).
		bool bFoliageHidden = false;
		if (ItemMesh && Prep.bGrowPlants && !Item.bIsLight && !Item.bHasLocal)
		{
			FTransform Fit;
			UMaterialInterface* Leaves = nullptr;
			bool bLeafy = false;
			const uint32 Seed = StableReferenceHash(Item.Reference);
			if (USkeletalMesh* Species = Cache->GetFoliageSpecies(Item.BaseType, Item.MeshPath, ItemMesh, Seed, Fit, Leaves, bLeafy))
			{
				FFoliagePlacement& Placement = FoliagePlacements.AddDefaulted_GetRef();
				Placement.Species = Species;
				Placement.Leaves = Leaves;
				Placement.World = Fit * World;
				Placement.Pick = float((Seed * 2654435761u) >> 8) / float(1 << 24);
				Placement.bLeafy = bLeafy;
				Placement.Reference = Item.Reference;
				GetFoliageComponent(Species, Leaves, GetFoliageLook(Placement))->AddInstance(Placement.World, 0, /*bWorldSpace*/ true);
				bFoliageHidden = true;
				++NumGrownPlants;
			}
		}
		if (ItemMesh && Prep.bGrowPlants && !Item.bIsLight && !Item.bHasLocal && !bFoliageHidden)
		{
			if (UStaticMesh* Grown = Cache->GetGrownPlant(Item.BaseType, Item.MeshPath, ItemMesh, GetTypeHash(Item.Reference)))
			{
				ItemMesh = Grown;
				++NumGrownPlants;
				UE_LOG(LogCEWorld, Verbose, TEXT("Grown plant at %s: %s"), *Item.Reference.ToString(), *Item.MeshPath);
			}
		}
		UStaticMeshComponent* FreeItemComponent = nullptr;
		const FHavokBody* FreeBody = ItemMesh && CVarFreeBodies.GetValueOnGameThread() && IsHavokable(Item.BaseType) && UCEAssetCache::HasSimpleCollision(ItemMesh)
			? Cache->FindFreeBody(Item.MeshPath) : nullptr;
		if (FreeBody)
		{
			// Loose clutter: a simulated body of its own, not attached (physics owns its transform).
			UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(this);
			Component->SetMobility(EComponentMobility::Movable);
			Component->SetStaticMesh(ItemMesh);
			Component->SetWorldTransform(World);
			ConfigureBody(*Component, *FreeBody, false);
			ApplyItemSwaps(*Component, ItemIndex);
			FreeItemComponent = Component;
			const FBox Box = ItemMesh->GetBounds().GetBox().TransformBy(World);
			MeshComponents.Add(Component);
			MeshComponentRooms.Add(RoomMask(Box));
			ComponentItems.FindOrAdd(Component).Add(ItemIndex);
			FreeComponents.Add({ Component, Item.MeshPath });
			++InstanceCount;
			Bounds += Box;
		}
		else if (UStaticMesh* Mesh = ItemMesh)
		{
			const FBox InstanceBox = Mesh->GetBounds().GetBox().TransformBy(World);
			const uint64 Rooms = RoomMask(InstanceBox);
			const FWaterType* PlacedWater = Prep.PlacedWater.Find(Item.WaterType);
			const int32 SwapSet = ItemSwapSet.IsValidIndex(ItemIndex) ? ItemSwapSet[ItemIndex] : INDEX_NONE;
			UInstancedStaticMeshComponent*& Component = ByMesh.FindOrAdd({ Mesh, Rooms, PlacedWater ? Item.WaterType : FFormKey(), bFoliageHidden, SwapSet });
			if (!Component)
			{
				Component = NewObject<UInstancedStaticMeshComponent>(this);
				Component->SetMobility(EComponentMobility::Static);
				const int32 DebugMeshes = CVarDebugMeshes.GetValueOnGameThread();
				// Not a static: nothing would keep the mesh from garbage collection between uses (crashed on re-entering the exterior).
				UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				Component->SetStaticMesh(DebugMeshes == 2 && Cube ? Cube : Mesh);
				// Rain and snow get through trees and plants (the sky capture, top down, would take canopies for roofs and
				// leave bare, blocky patches under every tree).
				Component->bHiddenInSceneCapture = Cache->IsWindMesh(Mesh);
				if (bFoliageHidden)
				{
					Component->SetHiddenInGame(true);
					Component->SetCastShadow(false);
				}
				if (DebugMeshes != 0)
				{
					for (int32 Slot = 0; Slot < Component->GetNumMaterials(); ++Slot)
					{
						Component->SetMaterial(Slot, UMaterial::GetDefaultMaterial(MD_Surface));
					}
				}
				else if (PlacedWater)
				{
					const TArray<FStaticMaterial>& Slots = Mesh->GetStaticMaterials();
					for (int32 Slot = 0; Slot < Slots.Num(); ++Slot)
					{
						if (UCEAssetCache::IsWaterSlot(Slots[Slot].MaterialSlotName))
						{
							Component->SetMaterial(Slot, Cache->GetWaterMaterial(*PlacedWater, false, true));
							++NumWaterSurfaces;
						}
					}
				}
				if (DebugMeshes == 0) ApplyItemSwaps(*Component, ItemIndex);
				// Collision cooked from the drawn triangles, or the game's own Havok shapes (barrels, rocks, chairs...).
				if ((UCEAssetCache::HasCollision(Mesh) || UCEAssetCache::HasSimpleCollision(Mesh)) && DebugMeshes != 2)
				{
					Component->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
				}
				else
				{
					Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				}
				Component->SetupAttachment(RootComponent);
				MeshComponents.Add(Component);
				MeshComponentRooms.Add(Rooms);
			}
			Component->AddInstance(World, /*bWorldSpace*/ true);
			if (PlacedWater)
			{
				// The water shapes' own bounds: a mesh with a little water in it (a sink, a flooded corner) isn't water all over.
				const FBox WaterBox = Cache->GetWaterBounds(Mesh);
				PlacedWaterSurfaces.Add({ World, WaterBox.IsValid ? WaterBox : Mesh->GetBounds().GetBox(), *PlacedWater, Item.Base });
				const FBox Placed = PlacedWaterSurfaces.Last().LocalBox.TransformBy(World);
				UE_LOG(LogCEWorld, Verbose, TEXT("Placed water %s (%s): %s, %s, surface at %.0f"), *Item.Reference.ToString(), *PlacedWater->EditorId,
					*Item.MeshPath, *Placed.ToString(), Placed.Max.Z);
			}
			if (const TArray<FCEMirrorPlane>* Planes = Cache->GetMirrorPlanes(Mesh))
			{
				if (UCEMirrorSubsystem* Mirrors = GetWorld()->GetSubsystem<UCEMirrorSubsystem>())
				{
					for (const FCEMirrorPlane& Plane : *Planes)
					{
						Mirrors->Add(this, World.TransformPosition(Plane.Center), World.TransformVectorNoScale(Plane.Normal).GetSafeNormal(), Plane.Radius * World.GetMaximumAxisScale());
					}
				}
			}
			ComponentItems.FindOrAdd(Component).Add(ItemIndex);
			++InstanceCount;
			Bounds += InstanceBox;
		}

		// A weapon's assembled parts (its own model being the receiver dummy they hang on): on its body if it has
		// one (they ride its physics), else where it lies. Each its own component, so it's picked up and hidden whole.
		if (const TArray<FCEWeaponPart>* Weapon = Prep.WeaponParts.Find(ItemIndex))
		{
			int32 Drawn = 0;
			for (const FCEWeaponPart& Part : *Weapon)
			{
				if (Part.Model.Equals(Item.MeshPath, ESearchCase::IgnoreCase) && ItemMesh) continue; // drawn above
				UStaticMesh* PartMesh = IsSkippedForDebugging(Part.Model) ? nullptr : Cache->FindMesh(Part.Model);
				if (!PartMesh) continue;
				const FTransform PartAt = CEWorld::ToUnrealTransform(Part.Transform.Rotation, Part.Transform.Translation, Part.Transform.Scale);
				UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(this);
				Component->SetMobility(EComponentMobility::Movable);
				Component->SetStaticMesh(PartMesh);
				// Something to aim at to pick it up; the body (if any) does the colliding.
				if (UCEAssetCache::HasCollision(PartMesh) || UCEAssetCache::HasSimpleCollision(PartMesh))
				{
					Component->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
					Component->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
				}
				else Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				if (FreeItemComponent)
				{
					Component->SetupAttachment(FreeItemComponent);
					Component->SetRelativeTransform(PartAt);
				}
				else
				{
					Component->SetupAttachment(RootComponent);
					Component->SetWorldTransform(PartAt * World);
				}
				const FBox PartBox = PartMesh->GetBounds().GetBox().TransformBy(PartAt * World);
				MeshComponents.Add(Component);
				MeshComponentRooms.Add(RoomMask(PartBox));
				ComponentItems.FindOrAdd(Component).Add(ItemIndex);
				Bounds += PartBox;
				++Drawn;
			}
			UE_LOG(LogCEWorld, Verbose, TEXT("Placed weapon %s (%s): %d of %d parts drawn"), *Item.Reference.ToString(), *Item.Base.ToString(), Drawn, Weapon->Num());
		}

		// Moving parts (doors, lids): one component per part per reference, posed by PoseAnimated.
		if (const FCEAnimatedModel* Model = Item.MeshPath.IsEmpty() || IsSkippedForDebugging(Item.MeshPath) ? nullptr : Cache->FindAnimated(Item.MeshPath))
		{
			FAnimatedInstance& Instance = Animated.AddDefaulted_GetRef();
			Instance.Model = Model;
			Instance.Reference = Item.Reference;
			Instance.World = World;
			// A placed skeleton or corpse lies as the reference's saved ragdoll pose says: entry i is body i's node,
			// relative to its parent node (the first relative to the reference).
			if (Item.RagdollPose.Num() > 0 && CVarRagdollPose.GetValueOnGameThread())
			{
				Instance.PosedParts = Model->Parts;
				for (int32 b = 0; b < Item.RagdollPose.Num() && b < Model->Physics.Bodies.Num(); ++b)
				{
					const int32 Part = Model->Physics.Bodies[b].Part;
					if (!Instance.PosedParts.IsValidIndex(Part)) continue;
					double G[3][3];
					CEWorld::GameRotationMatrix(Item.RagdollPose[b].Rotation, G);
					FMatrix44f M = FMatrix44f::Identity;
					for (int32 i = 0; i < 3; ++i)
						for (int32 j = 0; j < 3; ++j)
							M.M[j][i] = float(G[i][j]); // column vectors -> Unreal's row vectors
					FNifTransform& Rest = Instance.PosedParts[Part].Rest;
					Rest.Rotation = FQuat4f(M).GetNormalized();
					Rest.Translation = Item.RagdollPose[b].Position;
				}
			}
			for (int32 p = 0; p < Model->Parts.Num(); ++p)
			{
				UStaticMesh* PartMesh = Model->PartMeshes[p];
				UStaticMeshComponent* Component = nullptr;
				if (PartMesh)
				{
					Component = NewObject<UStaticMeshComponent>(this);
					Component->SetMobility(EComponentMobility::Movable);
					Component->SetStaticMesh(PartMesh);
					ApplyItemSwaps(*Component, ItemIndex);
					const FHavokBody* Body = CVarPhysicsParts.GetValueOnGameThread() ? Model->FindBody(p) : nullptr;
					if (Body && UCEAssetCache::HasSimpleCollision(PartMesh))
					{
						// Simulated from where PoseAnimated puts it; not attached, physics owns its transform.
						ConfigureBody(*Component, *Body, IsLayerWalkThrough(Body->Layer));
						Instance.bPhysics = true;
					}
					else if (UCEAssetCache::HasCollision(PartMesh) || UCEAssetCache::HasSimpleCollision(PartMesh))
					{
						Component->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
					}
					else
					{
						Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
					}
					if (!Component->BodyInstance.bSimulatePhysics)
					{
						Component->SetupAttachment(RootComponent);
					}
					// Layers the model orders (a TV's pictures, then its glass): drawn over each other in that order.
					if (Model->PartDrawOrder.IsValidIndex(p) && Model->PartDrawOrder[p] >= 0) Component->SetTranslucentSortPriority(1 + Model->PartDrawOrder[p]);
					if (Model->HiddenParts.IsValidIndex(p) && Model->HiddenParts[p])
					{
						// Only carries a physics body; what it moves is drawn by the skin.
						Component->SetHiddenInGame(true);
						Component->SetCastShadow(false);
					}
					const FBox PartBox = PartMesh->GetBounds().GetBox().TransformBy(World);
					MeshComponents.Add(Component);
					MeshComponentRooms.Add(RoomMask(PartBox));
					ComponentItems.FindOrAdd(Component).Add(ItemIndex);
					Bounds += PartBox;
				}
				Instance.Parts.Add(Component);
			}
			if (Model->Skinned.Num() > 0)
			{
				UProceduralMeshComponent* Skin = NewObject<UProceduralMeshComponent>(this);
				Skin->SetMobility(EComponentMobility::Movable);
				Skin->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				Skin->bUseAsyncCooking = true;
				Skin->SetupAttachment(RootComponent);
				Skin->SetWorldTransform(World);
				for (int32 s = 0; s < Model->Skinned.Num(); ++s)
				{
					const FCESkinnedSection& Section = Model->Skinned[s];
					TArray<FVector> Positions, Normals;
					TArray<FVector2D> UVs;
					TArray<FProcMeshTangent> Tangents;
					for (int32 v = 0; v < Section.Positions.Num(); ++v)
					{
						Positions.Add(FVector(Section.Positions[v]));
						Normals.Add(FVector(Section.Normals[v]));
						UVs.Add(FVector2D(Section.UVs[v]));
						Tangents.Add(FProcMeshTangent(FVector(FVector3f(Section.Tangents[v])), Section.Tangents[v].W < 0.f));
					}
					Skin->CreateMeshSection(s, Positions, Section.Triangles, Normals, UVs, Section.Colors, Tangents, false);
					Skin->SetMaterial(s, Section.Material);
				}
				for (int32 p = 0; p < Model->Parts.Num(); ++p)
				{
					const FNifTransform Rest = Model->PartToMesh(p, nullptr, 0.f);
					Instance.SkinRestInverse.Add(FMatrix44f(CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale).ToMatrixWithScale().Inverse()));
				}
				Instance.Skin = Skin;
			}
			AnimatedByReference.Add(Item.Reference, Animated.Num() - 1);
			PoseAnimated(Instance);
			// Trigger bodies (Havok layer 12) in the mesh: a box of the body's shape that sends the reference's script
			// OnTriggerEnter / OnTriggerLeave (can chime traps, tripwires' own boxes).
			if (CVarMeshTriggers.GetValueOnGameThread())
			{
				for (const FHavokBody& Body : Model->Physics.Bodies)
				{
					if (Body.Layer != 12) continue;
					const FNifTransform ToMesh = Body.Part != INDEX_NONE ? Model->PartToMesh(Body.Part, nullptr, 0.f) : FNifTransform();
					FBox3f Box(ForceInit);
					for (const FHavokConvex& Convex : Body.Convexes)
					{
						for (const FVector3f& V : Convex.Vertices) Box += ToMesh.Apply(V);
						if (Convex.Vertices.Num()) Box = Box.ExpandBy(Convex.Radius * ToMesh.Scale);
					}
					if (!Box.IsValid) continue;
					const FTransform At = CEWorld::ToUnrealTransform(FQuat4f::Identity, Box.GetCenter(), 1.f) * World;
					AddTriggerBox(Item.Reference, At, FVector(Box.GetExtent()) * CEWorld::UnitsToCm);
					UE_LOG(LogCEWorld, Verbose, TEXT("Trigger body in %s (%s): %s game units"), *Item.Reference.ToString(), *Item.MeshPath, *(Box.GetExtent() * 2.f).ToString());
				}
			}
			static IConsoleVariable* LogParts = IConsoleManager::Get().RegisterConsoleVariable(TEXT("ce.Debug.LogAnimatedParts"), false,
				TEXT("Log each animated object's parts (rest position in the mesh, drawn bounds) as cells load."));
			if (LogParts->GetBool())
			{
				for (int32 p = 0; p < Model->Parts.Num(); ++p)
				{
					const FNifTransform Rest = Model->PartToMesh(p, nullptr, 0.f);
					UE_LOG(LogCEWorld, Log, TEXT("Animated %s part %d %s (parent %d): rest at %s rot %s, mesh %s"), *Item.Reference.ToString(), p, *Model->Parts[p].Node,
						Model->Parts[p].Parent, *Rest.Translation.ToString(), *Rest.Rotation.Euler().ToString(),
						Instance.Parts[p] ? *Instance.Parts[p]->Bounds.Origin.ToString() : TEXT("none"));
				}
			}
		}

		// Particle systems (steam, dust, sparks): simulated and drawn by a component of their own, driven by the
		// object's animation when it has one (the gear door's stages).
		if (const FCEParticleModel* Particles = Item.MeshPath.IsEmpty() || IsSkippedForDebugging(Item.MeshPath) ? nullptr : Cache->FindParticles(Item.MeshPath))
		{
			UCEParticleComponent* Component = NewObject<UCEParticleComponent>(this);
			Component->SetMobility(EComponentMobility::Movable);
			Component->SetupAttachment(RootComponent);
			Component->SetWorldTransform(World);
			Component->SetModel(Particles);
			ParticleComponents.Add(Component);
			ParticleReferences.Add(Item.Reference);
			if (Animated.Num() > 0 && Animated.Last().Reference == Item.Reference)
			{
				Animated.Last().Particles = Component;
				PoseAnimated(Animated.Last());
			}
		}

		const int32 MaxLights = CVarDebugMaxLights.GetValueOnGameThread();
		if (Item.bIsLight && !(Item.Light.Flags & (LightNegative | LightOffByDefault)) && Item.Light.Radius > 0
			&& (MaxLights < 0 || Lights.Num() < MaxLights))
		{
			const bool bSpot = (Item.Light.Flags & (LightShadowSpot | LightNonShadowSpot)) != 0;
			ULocalLightComponent* Light = nullptr;
			if (bSpot)
			{
				USpotLightComponent* Spot = NewObject<USpotLightComponent>(this);
				Spot->SetOuterConeAngle(FMath::Clamp(Item.Light.FieldOfView * 0.5f, 1.f, 89.f));
				Spot->SetInnerConeAngle(FMath::Clamp(Item.Light.FieldOfView * 0.35f, 0.f, 89.f));
				Light = Spot;
			}
			else
			{
				Light = NewObject<UPointLightComponent>(this);
			}
			UPointLightComponent* Point = CastChecked<UPointLightComponent>(Light);
			Point->bUseInverseSquaredFalloff = false;
			Point->LightFalloffExponent = FMath::Max(0.1f, Item.Light.FalloffExponent);
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetAttenuationRadius(float(Item.Light.Radius * CEWorld::UnitsToCm));
			Light->SetLightColor(FLinearColor(FColor(Item.Light.Color.R, Item.Light.Color.G, Item.Light.Color.B)));
			Light->SetIntensity(FMath::Max(0.f, Item.Light.Fade) * CVarLightIntensity.GetValueOnGameThread());
			if (bLightFade)
			{
				Light->MaxDrawDistance = FadeEnd;
				Light->MaxDistanceFadeRange = FadeRange;
			}
			const bool bShadows = CVarAllShadows.GetValueOnGameThread() != 0
				|| (Item.Light.Flags & (LightShadowSpot | LightShadowHemi | LightShadowOmni)) != 0;
			Light->SetCastShadows(bShadows);
			// Fill lights flagged non-specular light surfaces without highlights.
			Light->SetSpecularScale((Item.Light.Flags & LightNonSpecular) ? 0.f : 1.f);
			NumShadowLights += bShadows ? 1 : 0;
			NumSpotLights += bSpot ? 1 : 0;
			// Spot lights shine along the reference's forward (+Y in game space).
			FTransform LightTransform = World;
			if (bSpot)
			{
				const FVector Forward = World.GetRotation().RotateVector(FVector(0, -1, 0));
				LightTransform.SetRotation(Forward.ToOrientationQuat());
			}
			LightTransform.SetScale3D(FVector::OneVector);
			Light->SetupAttachment(RootComponent);
			Light->SetWorldTransform(LightTransform);
			// Its model moves its light node: it rides that.
			if (const int32* AnimatedIndex = AnimatedByReference.Find(Item.Reference); AnimatedIndex && Animated.IsValidIndex(*AnimatedIndex))
			{
				FAnimatedInstance& Instance = Animated[*AnimatedIndex];
				for (int32 p = 0; p < Instance.Model->Parts.Num(); ++p)
				{
					const FString& Node = Instance.Model->Parts[p].Node;
					if (!Node.StartsWith(TEXT("Omni")) && !Node.StartsWith(TEXT("AttachLight"))) continue;
					Instance.Light = Light;
					Instance.LightPart = p;
					Instance.LightLocal = FTransform(World.GetRotation().Inverse() * LightTransform.GetRotation());
					PoseAnimated(Instance);
					UE_LOG(LogCEWorld, Log, TEXT("Light %s rides its model's node %s (%s)"), *Item.Reference.ToString(), *Node, bSpot ? TEXT("spot") : TEXT("omni"));
					break;
				}
			}
			Lights.Add(Light);
			LightReferences.Add(Item.Reference);
			if (Item.bStartsDisabled) Light->SetHiddenInGame(true);
			const FVector Reach(Item.Light.Radius * CEWorld::UnitsToCm);
			LightRooms.Add(RoomMask(FBox(LightTransform.GetLocation() - Reach, LightTransform.GetLocation() + Reach)));
		}
	}
	// Exterior terrain, placed at the cell's south-west corner.
	const FIntPoint Grid = Prep.Grid;
	if (Prep.bExterior && Prep.bHasGrid)
	{
		if (UStaticMesh* LandMesh = Cache->BuildLandscape(Prep.Land, Prep.DefaultLandHeight, LoadStats))
		{
			Landscape = NewObject<UStaticMeshComponent>(this);
			Landscape->SetStaticMesh(LandMesh);
			Landscape->SetMobility(EComponentMobility::Static);
			Landscape->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			Landscape->SetupAttachment(RootComponent);
			Landscape->SetWorldLocation(PlacedPosition(FVector3f(Grid.X * FFormDatabase::CellSize, Grid.Y * FFormDatabase::CellSize, 0.f)));
			Landscape->RegisterComponent();
			Bounds += Landscape->Bounds.GetBox();
		}
	}
	// What the ground grows (ground grass, built near the player by the exterior).
	if (Prep.bExterior && Prep.bHasGrid && Prep.Grasses.Num())
	{
		TSharedPtr<FCEGroundCover> Cover = MakeShared<FCEGroundCover>();
		Cover->Land = Prep.Land;
		Cover->DefaultHeight = Prep.DefaultLandHeight;
		Cover->Grid = Grid;
		Cover->bWater = Prep.bHasWater;
		Cover->WaterHeight = Prep.WaterHeight;
		Cover->Grasses = Prep.Grasses;
		GroundCover = Cover;
	}
	// Water: the land grid at the water height, with the depth at each point (waves calm and foam gathers towards
	// the shore); dry quads are left out and the terrain hides the rest where the ground is higher.
	if (Prep.bExterior && Prep.bHasGrid && Prep.bHasWater)
	{
		const TArray<float> Depths = CEData::WaterDepths(Prep.Land, Prep.WaterHeight, Prep.DefaultLandHeight);
		if (UStaticMesh* Surface = Cache->BuildWaterSurface(Depths, Cache->GetWaterMaterial(Prep.Water), LoadStats))
		{
			Water = NewObject<UStaticMeshComponent>(this);
			Water->SetStaticMesh(Surface);
			Water->SetMobility(EComponentMobility::Static);
			Water->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Water->SetCastShadow(false);
			Water->SetupAttachment(RootComponent);
			Water->SetWorldLocation(PlacedPosition(FVector3f(Grid.X * FFormDatabase::CellSize, Grid.Y * FFormDatabase::CellSize, Prep.WaterHeight)));
			Water->RegisterComponent();
			WaterHeightCm = Water->GetComponentLocation().Z;
			WaterDepths = Depths;
			WaterType = Prep.Water;
			WaterOrigin = FVector2f(Grid.X * FFormDatabase::CellSize, Grid.Y * FFormDatabase::CellSize);
		}
	}
	// Wires.
	if (CVarSplines.GetValueOnGameThread() && Prep.List.Splines.Num() > 0)
	{
		if (UStaticMesh* WireMesh = BuildSplineMesh(this, Prep.List.Splines, *Cache, LoadStats))
		{
			Wires = NewObject<UStaticMeshComponent>(this);
			Wires->SetStaticMesh(WireMesh);
			Wires->SetMobility(EComponentMobility::Static);
			Wires->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Wires->SetupAttachment(RootComponent);
			Wires->SetWorldLocation(SlotOrigin); // (built in the area's own space)
			Wires->RegisterComponent();
		}
	}
	for (UStaticMeshComponent* Component : MeshComponents)
	{
		Component->RegisterComponent();
	}
	for (UInstancedSkinnedMeshComponent* Component : FoliageComponents)
	{
		Component->RegisterComponent();
	}
	bFoliageRegistered = true;
	int32 NumLifted = 0;
	for (const TPair<UStaticMeshComponent*, FString>& Free : FreeComponents)
	{
		const FHavokBody* Body = Cache->FindFreeBody(Free.Value);
		if (!Body) continue;
		const double Lift = LiftClear({ TPair<UStaticMeshComponent*, const FHavokBody*>(Free.Key, Body) }, {});
		if (Lift > 0.0)
		{
			Free.Key->AddWorldOffset(FVector(0, 0, Lift), false, nullptr, ETeleportType::TeleportPhysics);
			Free.Key->PutRigidBodyToSleep(); // a teleport wakes it
			++NumLifted;
		}
	}
	if (FreeComponents.Num() > 0)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Physics: %d loose clutter bodies (%d lifted clear of the floor)"), FreeComponents.Num(), NumLifted);
	}
	// Multiplayer: the server's clutter is the one that moves; clients' follow it (not simulated there).
	const bool bClient = GetWorld()->GetNetMode() == NM_Client;
	for (const TPair<UStaticMeshComponent*, FString>& Free : FreeComponents)
	{
		const TArray<int32>* Items = ComponentItems.Find(Free.Key);
		const FFormKey Reference = Items && Items->Num() && PlacedItems.IsValidIndex((*Items)[0]) ? PlacedItems[(*Items)[0]].Reference : FFormKey();
		if (Reference.IsNull()) continue;
		FLooseBody& Loose = LooseBodies.AddDefaulted_GetRef();
		Loose.Component = Free.Key;
		Loose.Reference = Reference;
		Loose.Placed = Free.Key->GetComponentTransform();
		Loose.Target = Loose.Placed;
		if (bClient) Free.Key->SetSimulatePhysics(false);
	}
	if (CVarLogPhysics.GetValueOnGameThread() && FreeComponents.Num() > 0)
	{
		// Anything that moved on its own a few seconds in (they should all still be asleep where they were placed).
		TArray<TPair<TWeakObjectPtr<UStaticMeshComponent>, FVector>> Placed;
		for (const TPair<UStaticMeshComponent*, FString>& Free : FreeComponents) Placed.Add({ Free.Key, Free.Key->GetComponentLocation() });
		FTimerHandle Check;
		GetWorldTimerManager().SetTimer(Check, FTimerDelegate::CreateWeakLambda(this, [this, Placed]()
		{
			int32 Moved = 0, Awake = 0;
			for (const TPair<TWeakObjectPtr<UStaticMeshComponent>, FVector>& S : Placed)
			{
				const UStaticMeshComponent* C = S.Key.Get();
				if (!C) continue;
				Awake += C->RigidBodyIsAwake() ? 1 : 0;
				const double D = FVector::Dist(C->GetComponentLocation(), S.Value);
				if (D > 1.0)
				{
					++Moved;
					const TArray<int32>* Items = ComponentItems.Find(C);
					UE_LOG(LogCEWorld, Log, TEXT("Physics: clutter %s (%s) moved %.0f cm on its own"), *C->GetStaticMesh()->GetName(),
						Items && Items->Num() && PlacedItems.IsValidIndex((*Items)[0]) ? *PlacedItems[(*Items)[0]].Reference.ToString() : TEXT("?"), D);
				}
			}
			UE_LOG(LogCEWorld, Log, TEXT("Physics: after 8 s, %d of %d clutter bodies moved, %d awake"), Moved, Placed.Num(), Awake);
		}), 8.f, false);
	}
	FreeComponents.Reset();
	// Objects the opening leaves posed differently from their default (DefaultGame.ini [CommonwealthEngine.WorldStart]).
	if (CEData::IsWorldStartActive())
	{
		TArray<FString> Starts;
		GConfig->GetArray(TEXT("CommonwealthEngine.WorldStart"), TEXT("StartAnimation"), Starts, GGameIni);
		for (const FString& Entry : Starts)
		{
			FString Reference, Sequence;
			if (!Entry.Split(TEXT("="), &Reference, &Sequence)) continue;
			for (FAnimatedInstance& Instance : Animated)
			{
				if (Instance.Reference.ToString().Equals(Reference, ESearchCase::IgnoreCase))
				{
					const FNifSequence* Found = Instance.Model->FindSequence(Sequence);
					if (!Found) { UE_LOG(LogCEWorld, Warning, TEXT("World start: %s has no animation %s"), *Reference, *Sequence); break; }
					Instance.Pose = Found;
					Instance.Time = Found->StopTime;
					Instance.bPlaying = false;
					Instance.bScripted = true;
					PoseAnimated(Instance);
					UE_LOG(LogCEWorld, Log, TEXT("World start: %s posed as at the end of %s"), *Reference, *Sequence);
				}
			}
		}
	}
	// Objects with their own behaviour graph show the sequence its start state plays (a TV's screen off: IdleA), not
	// the NIF's rest pose, until a script runs the graph.
	if (UCEScriptSubsystem* GraphScripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
	{
		for (FAnimatedInstance& Instance : Animated)
		{
			if (Instance.Pose || Instance.Model->BehaviorGraph.IsEmpty() || Instance.Model->Sequences.IsEmpty()) continue;
			const FString Sequence = GraphScripts->InitialObjectGraphSequence(Instance.Model->BehaviorGraph);
			const FNifSequence* Found = Sequence.IsEmpty() ? nullptr : Instance.Model->FindSequence(Sequence);
			if (!Found) continue;
			Instance.Pose = Found;
			Instance.Time = Found->StartTime;
			Instance.bPlaying = true;
			Instance.bScripted = true;
			PoseAnimated(Instance);
			UE_LOG(LogCEWorld, Verbose, TEXT("Graph start: %s shows %s (%s)"), *Instance.Reference.ToString(), *Sequence, *Instance.Model->BehaviorGraph);
		}
	}
	// Ambient loops (a fan's blades, a windmill): a model nothing else drives plays its looping SpecialIdle, each from
	// its own point (a room's fans not in step).
	for (FAnimatedInstance& Instance : Animated)
	{
		if (Instance.Pose || !Instance.Model->BehaviorGraph.IsEmpty()) continue;
		const FNifSequence* Idle = Instance.Model->FindSequence(TEXT("SpecialIdle"));
		if (!Idle || Idle->Cycle != 0 || Idle->StopTime <= Idle->StartTime) continue;
		Instance.Pose = Idle;
		Instance.Time = Idle->StartTime + FMath::FRandRange(0.f, Idle->StopTime - Idle->StartTime);
		Instance.bPlaying = true;
		Instance.bScripted = true;
		PoseAnimated(Instance);
	}
	for (FAnimatedInstance& Instance : Animated)
	{
		if (Instance.Skin) Instance.Skin->RegisterComponent();
		if (Instance.bPhysics) StartPhysics(Instance);
		UpdateSkin(Instance);
	}
	for (ULocalLightComponent* Light : Lights)
	{
		Light->SetVolumetricScatteringIntensity(CEWorld::LocalLightFogScatter());
		Light->RegisterComponent();
	}
	for (UCEParticleComponent* Particles : ParticleComponents)
	{
		Particles->RegisterComponent();
	}

	StartCellAudio(List);
	for (const FCellRenderList::FDoor& Door : List.Doors)
	{
		if (!Door.OpenSound.IsNull() || !Door.CloseSound.IsNull()) DoorSounds.Add(Door.Reference, { Door.OpenSound, Door.CloseSound });
		FDoorTarget& Target = Doors.AddDefaulted_GetRef();
		Target.Reference = Door.Reference;
		Target.bHasTeleport = Door.bHasTeleport;
		Target.TeleportDoor = Door.TeleportDoor;
		Target.TeleportPlacement = Door.TeleportPlacement;
		Target.bAutomatic = Door.bAutomatic && Door.bHasTeleport;
		const FTransform World = PlacedTransform(Door.Placement);
		FBox Local(ForceInit);
		if (UStaticMesh* Mesh = Door.MeshPath.IsEmpty() ? nullptr : Cache->FindMesh(Door.MeshPath))
		{
			Local += Mesh->GetBounds().GetBox();
		}
		if (const int32* Index = AnimatedByReference.Find(Door.Reference))
		{
			Target.AnimatedIndex = *Index;
			const FCEAnimatedModel& Model = *Animated[*Index].Model;
			for (int32 p = 0; p < Model.PartMeshes.Num(); ++p)
			{
				if (UStaticMesh* PartMesh = Model.PartMeshes[p])
				{
					// Parts are built in their own frames: place them at rest (closed).
					const FNifTransform Rest = Model.PartToMesh(p, nullptr, 0.f);
					Local += PartMesh->GetBounds().GetBox().TransformBy(CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale));
				}
			}
			if (Door.bOpenByDefault)
			{
				FAnimatedInstance& Instance = Animated[*Index];
				if (const FNifSequence* Open = Instance.Model->FindSequence(TEXT("Open")))
				{
					Instance.bOpen = true;
					Instance.Pose = Open;
					Instance.Time = Open->StopTime;
					PoseAnimated(Instance);
				}
			}
		}
		if (!Local.IsValid)
		{
			// Invisible load doors: a door-sized box (game units: 128 wide, 192 tall) standing on the reference.
			const double U = CEWorld::UnitsToCm;
			Local = FBox(FVector(-64 * U, -64 * U, 0), FVector(64 * U, 64 * U, 192 * U));
		}
		Target.Box = Local.TransformBy(World);
		if (Target.bAutomatic && Local.IsValid)
		{
			// Walk (or ride) into it and through you go. The game takes travellers a little short of the marker (Vault
			// 111's lift stops with the player's head some 50 units below its load door): the volume reaches 64 units
			// (about 90 cm) further each way, and across at least a lift's width (the marker is a small sign over the
			// middle of a platform the player may stand anywhere on: 256 units each way).
			UBoxComponent* Volume = NewObject<UBoxComponent>(this);
			const double U = CEWorld::UnitsToCm;
			FVector Extent = Local.GetExtent() + FVector(64.0 * U);
			Extent.X = FMath::Max(Extent.X, 256.0 * U);
			Extent.Y = FMath::Max(Extent.Y, 256.0 * U);
			Volume->SetBoxExtent(Extent, false);
			Volume->SetMobility(EComponentMobility::Static);
			Volume->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			Volume->SetCollisionObjectType(TriggerChannel);
			Volume->SetCollisionResponseToAllChannels(ECR_Ignore);
			Volume->SetCollisionResponseToChannel(ECC_Pawn, ECR_Overlap);
			Volume->SetGenerateOverlapEvents(true);
			Volume->SetHiddenInGame(true);
			Volume->SetupAttachment(RootComponent);
			Volume->SetWorldTransform(FTransform(Local.GetCenter()) * World);
			Volume->OnComponentBeginOverlap.AddDynamic(this, &ACECellActor::OnAutoDoorOverlap);
			Volume->RegisterComponent();
			AutoDoorVolumes.Add(Volume, Doors.Num() - 1);
		}
	}

	// Collision markers: the game's invisible walls and floors (the lid over Vault 111's lift shaft, ledges you
	// mustn't step off). Boxes and spheres that stop characters and loose objects, not the camera.
	int32 NumCollisionMarkers = 0;
	for (const FCellRenderList::FMarker& Marker : List.Markers)
	{
		if (!Marker.BaseEditorId.Equals(TEXT("CollisionMarker"), ESearchCase::IgnoreCase) || (Marker.PrimitiveType != 1 && Marker.PrimitiveType != 2)
			|| Marker.PrimitiveExtents.GetMin() <= 0.f || !CVarCollisionMarkers.GetValueOnGameThread())
		{
			continue;
		}
		FTransform World = PlacedTransform(Marker.Placement);
		if (World.ContainsNaN()) continue;
		const FVector Extents = FVector(Marker.PrimitiveExtents) * CEWorld::UnitsToCm;
		UShapeComponent* Shape = nullptr;
		if (Marker.PrimitiveType == 1)
		{
			UBoxComponent* Box = NewObject<UBoxComponent>(this);
			Box->SetBoxExtent(Extents, false);
			Shape = Box;
		}
		else
		{
			USphereComponent* Sphere = NewObject<USphereComponent>(this);
			Sphere->SetSphereRadius(Extents.X, false);
			Shape = Sphere;
		}
		Shape->SetMobility(EComponentMobility::Static);
		Shape->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		Shape->SetCollisionResponseToChannel(ECC_Camera, ECR_Ignore);
		Shape->SetCollisionResponseToChannel(ECC_Visibility, ECR_Ignore);
		Shape->SetHiddenInGame(true);
		Shape->SetupAttachment(RootComponent);
		Shape->SetWorldTransform(World);
		if (Marker.bStartsDisabled) Shape->SetCollisionEnabled(ECollisionEnabled::NoCollision); // until a script enables it
		Shape->RegisterComponent();
		CollisionMarkers.FindOrAdd(Marker.Reference).Add(Shape);
		++NumCollisionMarkers;
	}
	if (NumCollisionMarkers > 0) UE_LOG(LogCEWorld, Log, TEXT("Collision markers: %d"), NumCollisionMarkers);

	for (const FCellRenderList::FMarker& Marker : List.Markers)
	{
		if (Marker.BaseEditorId.Equals(TEXT("COCMarkerHeading"), ESearchCase::IgnoreCase))
		{
			bHasEntry = true;
			EntryLocation = PlacedPosition(Marker.Placement.Position); // on the floor
			EntryRotation = FRotator(0, CEWorld::ToUnrealYaw(Marker.Placement.Rotation.Z), 0);
			break;
		}
	}

	if (Prep.bGrowPlants) UE_LOG(LogCEWorld, Log, TEXT("Grown plants: %d trees and bushes grown in place of the game's"), NumGrownPlants);
	if (NumSwapped) UE_LOG(LogCEWorld, Log, TEXT("Material swaps: %d batches and parts drawn with their own (%d sets)"), NumSwapped, ItemSwapSets.Num());
	UE_LOG(LogCEWorld, Log, TEXT("Lights: %d (%d spot, %d casting shadows); %d items skipped for non-finite or zero-scale placement; %d non-finite vertices; %d decal shapes, %d refraction shapes (%d skipped), %d shapes hidden at rest; %d glowing materials; %d rooms, %d portals; %d meshes with collision (%.2f s), %d as their Havok shapes; %d swaying in the wind; %d placed water surfaces (%d water types)"),
		Lights.Num(), NumSpotLights, NumShadowLights, NumBadTransforms, LoadStats.NonFiniteVertices, LoadStats.DecalShapes, LoadStats.RefractionShapes,
		LoadStats.RefractionShapesSkipped, LoadStats.HiddenShapes, LoadStats.EmissiveMaterials, CullRooms.Num(), CullPortals.Num(),
		LoadStats.CollisionMeshes, LoadStats.CollisionSeconds, LoadStats.HavokShapeMeshes, LoadStats.WindMeshes, NumWaterSurfaces, Prep.PlacedWater.Num());
	UE_LOG(LogCEWorld, Log, TEXT("Cell %s (%s): %d refs (%d hidden by enable parent) -> %d items, %d markers; %d meshes built (%d failed), %d shapes (%d effect), %d effect shapes skipped, ")
		TEXT("%d materials (%d material files missing), %d textures (%d missing, %d failed, %.0f MB); %d instances in %d components, %d lights. ")
		TEXT("List %.2fs, parse %.2fs, build %.2fs, place %.2fs"),
		*List.Cell.EditorId, *Cell.ToString(), List.NumReferences, List.NumDisabledByParent, List.Items.Num(), List.Markers.Num(),
		LoadStats.MeshesBuilt, LoadStats.MeshesFailed, LoadStats.Shapes, LoadStats.EffectShapes, LoadStats.EffectShapesSkipped,
		LoadStats.Materials, LoadStats.MaterialFilesMissing, LoadStats.Textures, LoadStats.TexturesMissing, LoadStats.TexturesFailed,
		LoadStats.TextureBytes / (1024.0 * 1024.0), InstanceCount, MeshComponents.Num(), Lights.Num(),
		ListTime, LoadStats.ParseSeconds, LoadStats.BuildSeconds, FPlatformTime::Seconds() - Start);
	for (const FString& Error : LoadStats.Errors)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("  %s"), *Error);
	}
	ApplySavedDoors();
	return true;
}

FFormKey ACECellActor::NearestDoor(const FVector& Point, double& OutDistance) const
{
	FFormKey Best;
	OutDistance = TNumericLimits<double>::Max();
	for (const FAnimatedInstance& Instance : Animated)
	{
		if (!Instance.Model || !Instance.Model->FindSequence(TEXT("Open"))) continue;
		const double D = FVector::Dist(Instance.World.GetLocation(), Point);
		if (D < OutDistance) { OutDistance = D; Best = Instance.Reference; }
	}
	return Best;
}

void ACECellActor::ApplySavedDoors()
{
	// Doors as they were left (this game, or the save's), not as the data places them; no swing, and scripts don't
	// hear OnOpen/OnClose for it (nobody opened anything just now).
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts || !Scripts->SavedDoorState) return;
	int32 Changed = 0;
	for (FAnimatedInstance& Instance : Animated)
	{
		const TOptional<bool> Saved = Scripts->SavedDoorState(Instance.Reference);
		if (!Saved.IsSet() || *Saved == Instance.bOpen) continue;
		const FNifSequence* Open = Instance.Model ? Instance.Model->FindSequence(TEXT("Open")) : nullptr;
		if (*Saved && !Open) continue;
		Instance.bOpen = *Saved;
		Instance.bPlaying = false;
		Instance.bReverse = false;
		Instance.Pose = *Saved ? Open : nullptr;
		Instance.Time = *Saved ? Open->StopTime : 0.f;
		PoseAnimated(Instance);
		++Changed;
	}
	if (Changed) UE_LOG(LogCEWorld, Log, TEXT("Cell %s: %d doors as they were left"), *GetCell().ToString(), Changed);
}

bool ACECellActor::GetEntryPoint(FVector& OutLocation, FRotator& OutRotation) const
{
	if (bHasEntry)
	{
		OutLocation = EntryLocation;
		OutRotation = EntryRotation;
		return true;
	}
	if (Bounds.IsValid)
	{
		OutLocation = Bounds.GetCenter();
		OutRotation = FRotator::ZeroRotator;
		return true;
	}
	return false;
}

FString ACECellActor::DescribeLight(const ULocalLightComponent* Light) const
{
	const int32 i = Lights.IndexOfByPredicate([Light](const TObjectPtr<ULocalLightComponent>& L) { return L.Get() == Light; });
	return i == INDEX_NONE ? FString() : FString::Printf(TEXT(" ref %s, rooms %llx (seen %llx, camera room %d),"), *LightReferences[i].ToString(),
		LightRooms.IsValidIndex(i) ? LightRooms[i] : 0ull, AppliedVisibleRooms, LastCameraRoom);
}

uint64 ACECellActor::RoomMask(const FBox& WorldBox) const
{
	uint64 Mask = 0;
	FVector Corners[8];
	WorldBox.GetVertices(Corners);
	for (int32 r = 0; r < CullRooms.Num(); ++r)
	{
		const FCullRoom& Room = CullRooms[r];
		FBox Local(ForceInit);
		for (const FVector& C : Corners)
		{
			Local += Room.ToWorld.InverseTransformPosition(C);
		}
		// A little slack so pieces sitting exactly on a room's boundary count as touching it.
		const FBox RoomBox(-Room.Extents - FVector(5.0), Room.Extents + FVector(5.0));
		if (Local.Intersect(RoomBox))
		{
			Mask |= uint64(1) << r;
		}
	}
	return Mask;
}

int32 ACECellActor::FindCameraRoom(const FVector& Location) const
{
	int32 Best = INDEX_NONE;
	for (int32 r = 0; r < CullRooms.Num(); ++r)
	{
		const FCullRoom& Room = CullRooms[r];
		const FVector L = Room.ToWorld.InverseTransformPosition(Location);
		if (FMath::Abs(L.X) <= Room.Extents.X && FMath::Abs(L.Y) <= Room.Extents.Y && FMath::Abs(L.Z) <= Room.Extents.Z
			&& (Best == INDEX_NONE || Room.Volume < CullRooms[Best].Volume))
		{
			Best = r;
		}
	}
	return Best;
}

uint64 ACECellActor::ComputeVisibleRooms(const FVector& Location, const FMatrix& ViewProjection) const
{
	const int32 Start = FindCameraRoom(Location);
	if (Start == INDEX_NONE)
	{
		return ~uint64(0);
	}
	struct FRect { double MinX, MinY, MaxX, MaxY; };
	uint64 Visible = 0;
	// Depth-first through portals, narrowing the screen rectangle to each portal's projection.
	TFunction<void(int32, FRect, uint64, int32)> Visit = [&](int32 Room, FRect Rect, uint64 Path, int32 Depth)
	{
		Visible |= uint64(1) << Room;
		if (Depth > 24)
		{
			return;
		}
		// Linked rooms are open to this one: seen through the same screen area.
		for (const int32 Other : CullRooms[Room].Linked)
		{
			if (!(Path & (uint64(1) << Other)))
			{
				Visit(Other, Rect, Path | (uint64(1) << Other), Depth + 1);
			}
		}
		for (const FCullPortal& Portal : CullPortals)
		{
			const int32 Other = Portal.RoomA == Room ? Portal.RoomB : Portal.RoomB == Room ? Portal.RoomA : INDEX_NONE;
			if (Other == INDEX_NONE || (Path & (uint64(1) << Other)))
			{
				continue;
			}
			FRect P = { 1e9, 1e9, -1e9, -1e9 };
			int32 Behind = 0;
			for (const FVector& C : Portal.Corners)
			{
				const FVector4 Clip = ViewProjection.TransformFVector4(FVector4(C, 1.0));
				if (Clip.W <= 1.0)
				{
					++Behind;
					continue;
				}
				P.MinX = FMath::Min(P.MinX, Clip.X / Clip.W); P.MaxX = FMath::Max(P.MaxX, Clip.X / Clip.W);
				P.MinY = FMath::Min(P.MinY, Clip.Y / Clip.W); P.MaxY = FMath::Max(P.MaxY, Clip.Y / Clip.W);
			}
			if (Behind == 4)
			{
				continue;
			}
			FRect Next = Rect;
			if (Behind == 0)
			{
				// Small margin for aspect-ratio and rounding differences.
				Next = { FMath::Max(Rect.MinX, P.MinX - 0.02), FMath::Max(Rect.MinY, P.MinY - 0.02),
					FMath::Min(Rect.MaxX, P.MaxX + 0.02), FMath::Min(Rect.MaxY, P.MaxY + 0.02) };
				if (Next.MinX >= Next.MaxX || Next.MinY >= Next.MaxY)
				{
					continue;
				}
			}
			Visit(Other, Next, Path | (uint64(1) << Other), Depth + 1);
		}
	};
	Visit(Start, { -1, -1, 1, 1 }, uint64(1) << Start, 0);
	return Visible;
}

void ACECellActor::ApplyRoomVisibility(uint64 Visible)
{
	if (bVisibilityApplied && Visible == AppliedVisibleRooms)
	{
		return;
	}
	for (int32 i = 0; i < MeshComponents.Num(); ++i)
	{
		const uint64 Rooms = MeshComponentRooms[i];
		const bool bRoomSeen = Rooms == 0 || (Rooms & Visible) != 0;
		const bool bKeyedHidden = KeyedHiddenParts.Num() && KeyedHiddenParts.Contains(TObjectKey<UPrimitiveComponent>(MeshComponents[i].Get()));
		const bool bVisible = bRoomSeen && !bKeyedHidden;
		// A room out of sight still throws its shadows into the ones in sight (Vault 111's gear room: a wall lit up
		// as the view turned and the room behind it was culled); parts hidden on purpose don't.
		if (MeshComponents[i]->bCastHiddenShadow != !bKeyedHidden)
		{
			MeshComponents[i]->SetCastHiddenShadow(!bKeyedHidden);
		}
		if (MeshComponents[i]->IsVisible() != bVisible)
		{
			MeshComponents[i]->SetVisibility(bVisible);
		}
	}
	for (int32 i = 0; i < Lights.Num(); ++i)
	{
		const uint64 Rooms = LightRooms[i];
		const bool bVisible = Rooms == 0 || (Rooms & Visible) != 0;
		if (Lights[i]->IsVisible() != bVisible)
		{
			Lights[i]->SetVisibility(bVisible);
		}
	}
	AppliedVisibleRooms = Visible;
	bVisibilityApplied = true;
}

FNifTransform ACECellActor::FAnimatedInstance::PartToMesh(int32 Part, const FNifSequence* Sequence, float At) const
{
	return PosedParts.Num() > 0 ? FNifMesh::PartToMesh(PosedParts, Part, Sequence, At) : Model->PartToMesh(Part, Sequence, At);
}

TArray<FString> ACECellActor::DescribeJoints(const UPrimitiveComponent* Part) const
{
	TArray<FString> Out;
	for (const FAnimatedInstance& Instance : Animated)
	{
		if (!Instance.Parts.Contains(Part)) continue;
		auto NameOf = [&Instance](const UPrimitiveComponent* C)
		{
			const int32 p = Instance.Parts.IndexOfByKey(C);
			return p != INDEX_NONE ? Instance.Model->Parts[p].Node : FString(TEXT("?"));
		};
		for (const UPhysicsConstraintComponent* Joint : Instance.Joints)
		{
			const FConstraintInstance& J = Joint->ConstraintInstance;
			const FConstraintProfileProperties& P = J.ProfileInstance;
			auto Limit = [](EAngularConstraintMotion Motion, float Degrees) { return Motion == ACM_Free ? FString(TEXT("free")) : Motion == ACM_Locked ? FString(TEXT("locked")) : FString::Printf(TEXT("%.0f"), Degrees); };
			// How far apart the two sides' pivots are now (0 when the joint holds).
			auto PivotOf = [&J](const UPrimitiveComponent* C, EConstraintFrame::Type Frame)
			{
				FTransform T = C ? C->GetComponentTransform() : FTransform::Identity;
				T.SetScale3D(FVector::OneVector);
				return T.TransformPosition(J.GetRefFrame(Frame).GetLocation());
			};
			const double Gap = FVector::Dist(PivotOf(Joint->OverrideComponent1.Get(), EConstraintFrame::Frame1), PivotOf(Joint->OverrideComponent2.Get(), EConstraintFrame::Frame2));
			Out.Add(FString::Printf(TEXT("%s: gap %.1f cm, twist %.0f (limit %s), swing1 %.0f (%s), swing2 %.0f (%s)"),
				*NameOf(Joint->OverrideComponent1.Get()), Gap,
				FMath::RadiansToDegrees(J.GetCurrentTwist()), *Limit(P.TwistLimit.TwistMotion, P.TwistLimit.TwistLimitDegrees),
				FMath::RadiansToDegrees(J.GetCurrentSwing1()), *Limit(P.ConeLimit.Swing1Motion, P.ConeLimit.Swing1LimitDegrees),
				FMath::RadiansToDegrees(J.GetCurrentSwing2()), *Limit(P.ConeLimit.Swing2Motion, P.ConeLimit.Swing2LimitDegrees)));
		}
	}
	return Out;
}

double ACECellActor::LiftClear(TConstArrayView<TPair<UStaticMeshComponent*, const FHavokBody*>> Bodies, TConstArrayView<UStaticMeshComponent*> Ignore) const
{
	// Placed bodies can sink a little into the floor (this engine's floor collision isn't Havok's); waking would throw
	// them out of it hard (a ragdoll curls up, a bottle hops). How far up clears every body's underside: each body's
	// lowest points probed from just above (not its top, which could be under a shelf), and never more than a few cm.
	constexpr double ProbeAbove = 12.0, MaxLift = 12.0, Underside = 3.0; // cm
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPhysicsLift));
	for (const UStaticMeshComponent* Other : Ignore) if (Other) Params.AddIgnoredComponent(Other);
	for (const TPair<UStaticMeshComponent*, const FHavokBody*>& B : Bodies) Params.AddIgnoredComponent(B.Key);
	const FCollisionObjectQueryParams Statics(ECC_WorldStatic);
	double Lift = 0.0;
	TArray<FVector, TInlineAllocator<64>> Points;
	for (const TPair<UStaticMeshComponent*, const FHavokBody*>& B : Bodies)
	{
		const FTransform& T = B.Key->GetComponentTransform();
		const double Radius = (B.Value->Convexes.Num() ? B.Value->Convexes[0].Radius : 0.f) * CEWorld::UnitsToCm * T.GetMaximumAxisScale();
		Points.Reset();
		double Lowest = DBL_MAX;
		for (const FHavokConvex& Convex : B.Value->Convexes)
		{
			for (const FVector3f& V : Convex.Vertices)
			{
				const FVector P = T.TransformPosition(CEWorld::ToUnrealPosition(V)) - FVector(0, 0, Convex.Radius * CEWorld::UnitsToCm * T.GetMaximumAxisScale());
				Points.Add(P);
				Lowest = FMath::Min(Lowest, P.Z);
			}
		}
		for (const FVector& P : Points)
		{
			if (P.Z > Lowest + Underside) continue;
			FHitResult Hit;
			if (GetWorld()->LineTraceSingleByObjectType(Hit, P + FVector(0, 0, ProbeAbove), P, Statics, Params) && !Hit.bStartPenetrating)
			{
				Lift = FMath::Max(Lift, Hit.ImpactPoint.Z - P.Z);
			}
		}
		(void)Radius;
	}
	return Lift > 0.05 ? FMath::Min(Lift, MaxLift) + 0.2 : 0.0;
}

void ACECellActor::RestartPhysics(FAnimatedInstance& Instance)
{
	for (UPhysicsConstraintComponent* Joint : Instance.Joints) if (Joint) Joint->DestroyComponent();
	Instance.Joints.Reset();
	int32 Moved = 0;
	for (int32 p = 0; p < Instance.Parts.Num(); ++p)
	{
		UStaticMeshComponent* C = Instance.Parts[p];
		if (!C || !C->IsSimulatingPhysics()) continue;
		FNifTransform Rest = Instance.PartToMesh(p, nullptr, 0.f);
		Rest.Rotation.Normalize();
		C->SetWorldTransform(CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale) * Instance.World, false, nullptr, ETeleportType::TeleportPhysics);
		C->SetPhysicsLinearVelocity(FVector::ZeroVector);
		C->SetPhysicsAngularVelocityInDegrees(FVector::ZeroVector);
		++Moved;
	}
	FVector Before;
	const double Teleported = GetPhysicsPartDrift(Instance.Reference, &Before);
	StartPhysics(Instance);
	FVector After;
	const double Joined = GetPhysicsPartDrift(Instance.Reference, &After);
	UE_LOG(LogCEWorld, Log, TEXT("Physics %s: moved, %d physics parts started again there (%d joints; first part %.1f cm off after the teleport %s, %.1f after joining %s; world %s)"),
		*Instance.Reference.ToString(), Moved, Instance.Joints.Num(), Teleported, *Before.ToCompactString(), Joined, *After.ToCompactString(), *Instance.World.GetLocation().ToCompactString());
}

double ACECellActor::GetPhysicsPartDrift(const FFormKey& Reference, FVector* Offset) const
{
	const FAnimatedInstance* I = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; });
	if (!I || !I->bPhysics) return -1.0;
	for (int32 p = 0; p < I->Parts.Num(); ++p)
	{
		const UStaticMeshComponent* C = I->Parts[p];
		if (!C || !C->IsSimulatingPhysics()) continue;
		FNifTransform Rest = I->PartToMesh(p, nullptr, 0.f);
		Rest.Rotation.Normalize();
		const FVector Want = (CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale) * I->World).GetLocation();
		if (Offset) *Offset = C->GetComponentLocation() - Want;
		return FVector::Dist(C->GetComponentLocation(), Want);
	}
	return -1.0;
}

void ACECellActor::TestRestartPhysics(const FFormKey& Reference)
{
	if (FAnimatedInstance* I = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; }); I && I->bPhysics) RestartPhysics(*I);
}

FFormKey ACECellActor::GetPhysicsAnimatedReference(const FFormKey& Skip) const
{
	for (const FAnimatedInstance& A : Animated)
	{
		if (A.Reference.IsNull() || !A.bPhysics || A.Reference == Skip) continue;
		if (A.Parts.ContainsByPredicate([](const UStaticMeshComponent* C) { return C && C->IsSimulatingPhysics(); })) return A.Reference;
	}
	return FFormKey();
}

void ACECellActor::StartPhysics(FAnimatedInstance& Instance)
{
	const FCEAnimatedModel& Model = *Instance.Model;
	const FHavokPhysics& Physics = Model.Physics;
	auto Simulated = [&](int32 Body) -> UStaticMeshComponent*
	{
		const FHavokBody& B = Physics.Bodies[Body];
		UStaticMeshComponent* C = B.bDynamic && Instance.Parts.IsValidIndex(B.Part) ? Instance.Parts[B.Part] : nullptr;
		return C && C->IsSimulatingPhysics() ? C : nullptr;
	};
	// A body's frame (its part's rest frame, or mesh space) in the world; points go through ToUnrealPosition first.
	auto FrameToWorld = [&](int32 Body)
	{
		const int32 Part = Physics.Bodies[Body].Part;
		const FNifTransform F = Part != INDEX_NONE ? Model.PartToMesh(Part, nullptr, 0.f) : FNifTransform();
		return CEWorld::ToUnrealTransform(F.Rotation, F.Translation, F.Scale) * Instance.World;
	};
	auto SignedAngle = [](FVector From, FVector To, const FVector& Axis)
	{
		From = FVector::VectorPlaneProject(From, Axis).GetSafeNormal();
		To = FVector::VectorPlaneProject(To, Axis).GetSafeNormal();
		return FMath::Atan2(FVector::DotProduct(FVector::CrossProduct(From, To), Axis), FVector::DotProduct(From, To));
	};
	{
		TArray<TPair<UStaticMeshComponent*, const FHavokBody*>> Bodies;
		for (int32 b = 0; b < Physics.Bodies.Num(); ++b)
		{
			if (UStaticMeshComponent* Part = Simulated(b)) Bodies.Add({ Part, &Physics.Bodies[b] });
		}
		const double Lift = LiftClear(Bodies, Instance.Parts);
		if (Lift > 0.0)
		{
			for (UStaticMeshComponent* Part : Instance.Parts)
			{
				if (Part && Part->IsSimulatingPhysics())
				{
					Part->AddWorldOffset(FVector(0, 0, Lift), false, nullptr, ETeleportType::TeleportPhysics);
					Part->PutRigidBodyToSleep(); // a teleport wakes it
				}
			}
			if (CVarLogPhysics.GetValueOnGameThread())
			{
				UE_LOG(LogCEWorld, Log, TEXT("Physics %s: lifted %.1f cm clear of the floor"), *Instance.Reference.ToString(), Lift);
			}
		}
	}
	const float Sign = CVarHingeSign.GetValueOnGameThread() < 0 ? -1.f : 1.f;
	TSet<UStaticMeshComponent*> Joined;
	for (const FHavokConstraint& C : Physics.Constraints)
	{
		if (C.Type == EHavokConstraint::Unsupported || C.BodyA == INDEX_NONE)
		{
			continue;
		}
		UStaticMeshComponent* A = Simulated(C.BodyA);
		UStaticMeshComponent* B = Simulated(C.BodyB);
		if (!A && !B)
		{
			continue;
		}
		// Unreal's first body is the moving one; with only B simulated, swap sides (the angle range turns round).
		const bool bSwap = A == nullptr;
		const int32 BodyA = bSwap ? C.BodyB : C.BodyA;
		const int32 BodyB = bSwap ? C.BodyA : C.BodyB;
		const FTransform ToWorldA = FrameToWorld(BodyA);
		const FTransform ToWorldB = FrameToWorld(BodyB);
		// Each side's joint frame as Havok gives it (pivot, main axis as X, reference axis as Y), in the world at the
		// mesh's rest pose. Limits are measured between the two frames, as in Havok.
		auto JointFrame = [](const FTransform& T, const FVector3f& Pivot, const FVector3f& Axis, const FVector3f& Perp)
		{
			const FVector X = T.TransformVectorNoScale(CEWorld::ToUnrealPosition(Axis)).GetSafeNormal();
			const FVector Y = T.TransformVectorNoScale(CEWorld::ToUnrealPosition(Perp)).GetSafeNormal();
			return FTransform(FRotationMatrix::MakeFromXY(X, Y).ToQuat(), T.TransformPosition(CEWorld::ToUnrealPosition(Pivot)));
		};
		const FTransform WorldA = bSwap ? JointFrame(ToWorldA, C.PivotB, C.AxisB, C.PerpB) : JointFrame(ToWorldA, C.PivotA, C.AxisA, C.PerpA);
		const FTransform WorldB = bSwap ? JointFrame(ToWorldB, C.PivotA, C.AxisA, C.PerpA) : JointFrame(ToWorldB, C.PivotB, C.AxisB, C.PerpB);
		// Havok's range is A's angle from B, right-handed in game axes; the Y mirror into Unreal turns it round.
		const float Min = bSwap ? -C.MaxAngle : C.MinAngle;
		const float Max = bSwap ? -C.MinAngle : C.MaxAngle;
		const float Rest = SignedAngle(WorldB.GetUnitAxis(EAxis::Y), WorldA.GetUnitAxis(EAxis::Y), WorldA.GetUnitAxis(EAxis::X));
		const float Low = -Max, High = -Min;
		const float Center = (Low + High) * 0.5f, Half = (High - Low) * 0.5f;

		UPhysicsConstraintComponent* Joint = NewObject<UPhysicsConstraintComponent>(this);
		Joint->SetWorldTransform(WorldA);
		FConstraintInstance& J = Joint->ConstraintInstance;
		J.SetDisableCollision(true);
		J.SetLinearXLimit(LCM_Locked, 0.f);
		J.SetLinearYLimit(LCM_Locked, 0.f);
		J.SetLinearZLimit(LCM_Locked, 0.f);
		// Unreal's angular limits are soft springs by default; Havok's are hard stops.
		J.ProfileInstance.TwistLimit.bSoftConstraint = false;
		J.ProfileInstance.ConeLimit.bSoftConstraint = false;
		const bool bHinge = C.Type == EHavokConstraint::Hinge || C.Type == EHavokConstraint::LimitedHinge;
		const bool bTwistLimited = C.bLimited && Half < UE_PI * 0.99f && C.Type != EHavokConstraint::BallAndSocket;
		J.SetAngularTwistLimit(bTwistLimited ? ACM_Limited : ACM_Free, FMath::RadiansToDegrees(Half));
		if (bHinge)
		{
			J.SetAngularSwing1Limit(ACM_Locked, 0.f);
			J.SetAngularSwing2Limit(ACM_Locked, 0.f);
		}
		else if (C.Type == EHavokConstraint::Ragdoll && C.bLimited)
		{
			// The cone bounds the twist axis's swing every way; the plane limits (towards the reference axis, which
			// swing 1 turns X towards) narrow it in that direction. Unreal's are symmetric: take the larger side.
			const float Cone = FMath::Clamp(C.ConeAngle, 0.f, UE_PI);
			const float Planes = FMath::Max(FMath::Abs(C.PlaneMin), FMath::Abs(C.PlaneMax));
			J.SetAngularSwing1Limit(ACM_Limited, FMath::RadiansToDegrees(FMath::Min(Cone, Planes)));
			J.SetAngularSwing2Limit(ACM_Limited, FMath::RadiansToDegrees(Cone));
		}
		else
		{
			J.SetAngularSwing1Limit(ACM_Free, 0.f);
			J.SetAngularSwing2Limit(ACM_Free, 0.f);
		}
		if (CVarDebugFreeAngles.GetValueOnGameThread())
		{
			J.SetAngularTwistLimit(ACM_Free, 0.f);
			J.SetAngularSwing1Limit(ACM_Free, 0.f);
			J.SetAngularSwing2Limit(ACM_Free, 0.f);
		}
		Joint->SetupAttachment(RootComponent);
		Joint->RegisterComponent();
		UStaticMeshComponent* First = bSwap ? B : A;
		UStaticMeshComponent* Second = bSwap ? A : B;
		// Frames in each body's (unscaled) frame at the rest pose, whatever pose the bodies start in (a ragdoll pose):
		// SetConstrainedComponents takes them from the joint's place, so they're set again after (SetRefFrame updates
		// the live joint). The second is turned so the allowed range is centred on zero (Unreal's limits are symmetric).
		auto Unscaled = [](FTransform T) { T.SetScale3D(FVector::OneVector); return T; };
		const FTransform Frame1 = WorldA.GetRelativeTransform(Unscaled(ToWorldA));
		FTransform Frame2 = Second ? WorldB.GetRelativeTransform(Unscaled(ToWorldB)) : WorldB;
		if (bTwistLimited && FMath::Abs(Center) > 1e-3f)
		{
			Frame2.SetRotation(Frame2.GetRotation() * FQuat(FVector::XAxisVector, Sign * Center));
		}
		Joint->SetConstrainedComponents(First, NAME_None, Second, NAME_None);
		J.SetRefFrame(EConstraintFrame::Frame1, Frame1);
		J.SetRefFrame(EConstraintFrame::Frame2, Frame2);
		Instance.Joints.Add(Joint);
		Joined.Add(First);
		if (Second) Joined.Add(Second);
		if (CVarLogPhysics.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Physics %s: %s %s body %d (%s, %.1f kg) to %s; range %.0f..%.0f deg (rest %.0f), twist %s %.0f"),
				*Instance.Reference.ToString(), *C.Class, bSwap ? TEXT("swapped") : TEXT(""), BodyA, *Physics.Bodies[BodyA].Node, Physics.Bodies[BodyA].Mass,
				Second ? *Physics.Bodies[BodyB].Node : TEXT("world"), FMath::RadiansToDegrees(Min), FMath::RadiansToDegrees(Max), FMath::RadiansToDegrees(Rest),
				bTwistLimited ? TEXT("limited") : TEXT("free"), FMath::RadiansToDegrees(Half));
		}
	}
	if (CVarLogPhysics.GetValueOnGameThread())
	{
		{
			FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPhysicsFloor));
			for (const UStaticMeshComponent* Other : Instance.Parts) if (Other) Params.AddIgnoredComponent(Other);
			FHitResult Hit;
			const FVector At = Instance.World.GetLocation();
			if (GetWorld()->LineTraceSingleByChannel(Hit, At + FVector(0, 0, 300), At - FVector(0, 0, 300), ECC_WorldStatic, Params))
			{
				UE_LOG(LogCEWorld, Log, TEXT("Physics %s: floor %.1f game units below the reference (%s)"), *Instance.Reference.ToString(),
					(At.Z - Hit.ImpactPoint.Z) / CEWorld::UnitsToCm, Hit.GetComponent() ? *Hit.GetComponent()->GetName() : TEXT("?"));
			}
		}
		// What each simulated part starts inside of (the solver pushes such overlaps apart when it wakes).
		for (int32 p = 0; p < Instance.Parts.Num(); ++p)
		{
			UStaticMeshComponent* Part = Instance.Parts[p];
			if (!Part || !Part->IsSimulatingPhysics()) continue;
			TArray<FOverlapResult> Overlaps;
			FComponentQueryParams Params(SCENE_QUERY_STAT(CEPhysicsStart));
			for (const UStaticMeshComponent* Other : Instance.Parts) if (Other) Params.AddIgnoredComponent(Other);
			Part->ComponentOverlapMulti(Overlaps, GetWorld(), Part->GetComponentLocation(), Part->GetComponentQuat(), ECC_PhysicsBody, Params);
			for (const FOverlapResult& O : Overlaps)
			{
				const UPrimitiveComponent* C = O.GetComponent();
				const UStaticMeshComponent* SM = Cast<UStaticMeshComponent>(C);
				UE_LOG(LogCEWorld, Log, TEXT("Physics %s: part %s starts inside %s (%s)"), *Instance.Reference.ToString(), *Instance.Model->Parts[p].Node,
					C ? *C->GetName() : TEXT("?"), SM && SM->GetStaticMesh() ? *SM->GetStaticMesh()->GetName() : TEXT(""));
			}
		}
	}
	// A simulated part no joint holds would fall away: keep it where the mesh puts it.
	for (int32 p = 0; p < Instance.Parts.Num(); ++p)
	{
		UStaticMeshComponent* Part = Instance.Parts[p];
		if (Part && Part->IsSimulatingPhysics() && !Joined.Contains(Part))
		{
			Part->SetSimulatePhysics(false);
			Part->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		}
	}
	PoseAnimated(Instance);
}

void ACECellActor::UpdateSkin(FAnimatedInstance& Instance) const
{
	if (!Instance.Skin || !Instance.Skin->IsRegistered())
	{
		return;
	}
	const FCEAnimatedModel& Model = *Instance.Model;
	// Each part's motion from its rest place, in mesh space (Unreal axes).
	const int32 NumParts = Model.Parts.Num();
	TArray<FMatrix44f, TInlineAllocator<64>> Matrices;
	Matrices.SetNum(NumParts);
	bool bChanged = Instance.SkinMatrices.Num() != NumParts;
	for (int32 p = 0; p < NumParts; ++p)
	{
		FTransform Current;
		if (const UStaticMeshComponent* Part = Instance.Parts.IsValidIndex(p) ? Instance.Parts[p] : nullptr)
		{
			Current = Part->GetComponentTransform().GetRelativeTransform(Instance.World);
		}
		else
		{
			const FNifTransform T = Instance.PartToMesh(p, Instance.Pose, Instance.Time);
			Current = CEWorld::ToUnrealTransform(T.Rotation, T.Translation, T.Scale);
		}
		Matrices[p] = Instance.SkinRestInverse[p] * FMatrix44f(Current.ToMatrixWithScale());
		bChanged = bChanged || !Matrices[p].Equals(Instance.SkinMatrices[p], 1e-4f);
	}
	if (!bChanged)
	{
		return;
	}
	if (CVarLogPhysics.GetValueOnGameThread() && Instance.SkinMatrices.Num() == NumParts)
	{
		// Which parts moved since the last frame, and how far (a resting object shouldn't re-skin at all).
		for (int32 p = 0; p < NumParts; ++p)
		{
			const float Moved = (Matrices[p].GetOrigin() - Instance.SkinMatrices[p].GetOrigin()).Size();
			if (!Matrices[p].Equals(Instance.SkinMatrices[p], 1e-4f) && GFrameCounter % 30 == 0)
			{
				const UStaticMeshComponent* Part = Instance.Parts.IsValidIndex(p) ? Instance.Parts[p] : nullptr;
				UE_LOG(LogCEWorld, Log, TEXT("Skin %s: part %d %s moved %.3f cm (%s, awake %d)"), *Instance.Reference.ToString(), p, *Model.Parts[p].Node, Moved,
					Part ? (Part->IsSimulatingPhysics() ? TEXT("simulated") : TEXT("posed")) : TEXT("no component"), Part ? int32(Part->RigidBodyIsAwake()) : 0);
			}
		}
	}
	Instance.SkinMatrices = Matrices;
	TArray<FVector> Positions, Normals;
	TArray<FProcMeshTangent> Tangents;
	for (int32 s = 0; s < Model.Skinned.Num(); ++s)
	{
		const FCESkinnedSection& Section = Model.Skinned[s];
		const int32 Num = Section.Positions.Num();
		Positions.SetNumUninitialized(Num, EAllowShrinking::No);
		Normals.SetNumUninitialized(Num, EAllowShrinking::No);
		Tangents.SetNumUninitialized(Num, EAllowShrinking::No);
		for (int32 v = 0; v < Num; ++v)
		{
			const FNifSkinWeights& W = Section.Skin[v];
			const FVector3f& P = Section.Positions[v];
			const FVector3f& N = Section.Normals[v];
			const FVector3f T(Section.Tangents[v]);
			FVector3f SP = FVector3f::ZeroVector, SN = FVector3f::ZeroVector, ST = FVector3f::ZeroVector;
			float Total = 0.f;
			for (int32 k = 0; k < 4; ++k)
			{
				const float Weight = W.Weights[k];
				if (Weight <= 0.f) continue;
				Total += Weight;
				if (!Matrices.IsValidIndex(W.Parts[k]))
				{
					SP += P * Weight; SN += N * Weight; ST += T * Weight; // mesh space: stays
					continue;
				}
				const FMatrix44f& M = Matrices[W.Parts[k]];
				SP += M.TransformPosition(P) * Weight;
				SN += M.TransformVector(N) * Weight;
				ST += M.TransformVector(T) * Weight;
			}
			if (Total <= 0.f)
			{
				SP = P; SN = N; ST = T; Total = 1.f;
			}
			Positions[v] = FVector(SP / Total);
			Normals[v] = FVector(SN.GetSafeNormal(UE_SMALL_NUMBER, N));
			Tangents[v] = FProcMeshTangent(FVector(ST.GetSafeNormal(UE_SMALL_NUMBER, T)), Section.Tangents[v].W < 0.f);
		}
		Instance.Skin->UpdateMeshSection(s, Positions, Normals, TArray<FVector2D>(), TArray<FColor>(), Tangents);
	}
}

void ACECellActor::PoseAnimated(FAnimatedInstance& Instance) const
{
	// Shown or hidden by the sequence's visibility keys (a part under a hidden one goes with it). As on the game's
	// nodes, a part stays as its last keys left it until keys say otherwise (Vault 111's skeleton keeps its Pip-Boy
	// off once taken, whatever plays after).
	{
		const int32 Num = Instance.Model->Parts.Num();
		TArray<int8> Keyed;
		Keyed.Init(-1, Num);
		bool bAny = false;
		if (Instance.Pose)
		{
			for (const FNifTrack& Track : Instance.Pose->Tracks)
			{
				if (Track.Visible.IsEmpty() || !Keyed.IsValidIndex(Track.Part)) continue;
				Keyed[Track.Part] = Track.SampleVisible(Instance.Time) ? 1 : 0;
				bAny = true;
			}
		}
		// Parts hidden in the file until a sequence shows them: hidden from the start.
		const bool bStartHidden = Instance.KeyedHidden.IsEmpty() && Instance.Model->Parts.ContainsByPredicate([](const FNifPart& P) { return P.bStartsHidden; });
		if (bAny || Instance.KeyedHidden.Num() || bStartHidden)
		{
			const bool bFirst = Instance.KeyedHidden.IsEmpty();
			Instance.KeyedHidden.SetNumZeroed(Num);
			// Each part's own state: its keys now, else what they last said.
			TArray<bool> Own;
			Own.SetNumUninitialized(Num);
			for (int32 p = 0; p < Num; ++p)
			{
				Own[p] = Keyed[p] >= 0 ? Keyed[p] == 0
					: bFirst ? Instance.Model->Parts[p].bStartsHidden : (Instance.OwnHidden.IsValidIndex(p) && Instance.OwnHidden[p]);
			}
			Instance.OwnHidden = Own;
			for (int32 p = 0; p < Num; ++p)
			{
				bool bGone = Own[p];
				for (int32 Up = Instance.Model->Parts[p].Parent, Guard = 0; !bGone && Own.IsValidIndex(Up) && Guard < 64; Up = Instance.Model->Parts[Up].Parent, ++Guard)
				{
					bGone = Own[Up];
				}
				UStaticMeshComponent* Component = Instance.Parts.IsValidIndex(p) ? Instance.Parts[p] : nullptr;
				if (Component && bGone != Instance.KeyedHidden[p])
				{
					if (bGone)
					{
						KeyedHiddenParts.Add(TObjectKey<UPrimitiveComponent>(Component));
						Component->SetVisibility(false);
					}
					else
					{
						// Back: as the rooms have it (the next pass of room culling decides); with no rooms to cull by
						// (exteriors: the pre-war house's TV pictures) there is no such pass, so shown now.
						KeyedHiddenParts.Remove(TObjectKey<UPrimitiveComponent>(Component));
						bVisibilityApplied = false;
						if (CullRooms.Num() == 0) Component->SetVisibility(true);
					}
				}
				Instance.KeyedHidden[p] = bGone;
			}
		}
	}
	// Texture offsets stepped by the sequence (a TV's picture flipping through its atlas): on that part's own materials.
	if (Instance.Pose)
	{
		for (const FNifTrack& Track : Instance.Pose->Tracks)
		{
			if (Track.UOffset.IsEmpty() && Track.VOffset.IsEmpty()) continue;
			UStaticMeshComponent* Component = Instance.Parts.IsValidIndex(Track.Part) ? Instance.Parts[Track.Part] : nullptr;
			if (!Component) continue;
			const FVector2f* Last = Instance.PartUV.Find(Track.Part);
			FVector2f UV(Last ? Last->X : 0.f, Last ? Last->Y : 0.f);
			bool bHaveU = Last != nullptr, bHaveV = Last != nullptr;
			if (Track.UOffset.Num()) { UV.X = FNifTrack::SampleHeld(Track.UOffset, Instance.Time); bHaveU = true; }
			if (Track.VOffset.Num()) { UV.Y = FNifTrack::SampleHeld(Track.VOffset, Instance.Time); bHaveV = true; }
			if (Last && Last->Equals(UV, 1e-5f)) continue;
			for (int32 m = 0; m < Component->GetNumMaterials(); ++m)
			{
				UMaterialInterface* Current = Component->GetMaterial(m);
				UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(Current);
				// Its own instance (the cached one is shared by every placement of the model).
				if (!Mid || Mid->GetOuter() != Component) Mid = Current ? Component->CreateDynamicMaterialInstance(m, Current) : nullptr;
				if (!Mid) continue;
				FLinearColor Transform(0, 0, 1, 1);
				Mid->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("UVTransform")), Transform);
				if (bHaveU) Transform.R = UV.X;
				if (bHaveV) Transform.G = UV.Y;
				Mid->SetVectorParameterValue(TEXT("UVTransform"), Transform);
			}
			Instance.PartUV.Add(Track.Part, UV);
			static const IConsoleVariable* GraphLog = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Scripts.LogObjectGraphs"));
			if (GraphLog && GraphLog->GetBool())
			{
				UE_LOG(LogCEWorld, Log, TEXT("Animated %s: %s part %d (%s) uv %.4f %.4f, visible %d, hidden in game %d, keyed hidden %d, sort %d"), *Instance.Reference.ToString(),
					*Instance.Pose->Name, Track.Part, *Instance.Model->Parts[Track.Part].Node, UV.X, UV.Y, Component->IsVisible(), Component->bHiddenInGame,
					Instance.KeyedHidden.IsValidIndex(Track.Part) && Instance.KeyedHidden[Track.Part], Component->TranslucencySortPriority);
			}
		}
	}
	for (int32 p = 0; p < Instance.Parts.Num(); ++p)
	{
		if (UStaticMeshComponent* Component = Instance.Parts[p])
		{
			if (Component->IsSimulatingPhysics())
			{
				continue; // physics moves it
			}
			FNifTransform Part = Instance.PartToMesh(p, Instance.Pose, Instance.Time);
			if (Part.Rotation.ContainsNaN() || Part.Translation.ContainsNaN() || !FMath::IsFinite(Part.Scale) || Part.Rotation.SizeSquared() < 0.25f)
			{
				UE_LOG(LogCEWorld, Warning, TEXT("Animated %s: part %d (%s) has a bad pose in %s at %.2f s (rot %s, pos %s, scale %g); left at rest"),
					*Instance.Reference.ToString(), p, *Instance.Model->Parts[p].Node, Instance.Pose ? *Instance.Pose->Name : TEXT("rest"), Instance.Time,
					*Part.Rotation.ToString(), *Part.Translation.ToString(), Part.Scale);
				Part = Instance.PartToMesh(p, nullptr, 0.f);
			}
			Part.Rotation.Normalize();
			Component->SetWorldTransform(CEWorld::ToUnrealTransform(Part.Rotation, Part.Translation, Part.Scale) * Instance.World,
				false, nullptr, ETeleportType::None);
		}
	}
	if (Instance.Light && Instance.Model->Parts.IsValidIndex(Instance.LightPart))
	{
		FNifTransform Node = Instance.PartToMesh(Instance.LightPart, Instance.Pose, Instance.Time);
		if (!Node.Rotation.ContainsNaN() && !Node.Translation.ContainsNaN() && Node.Rotation.SizeSquared() > 0.25f)
		{
			Node.Rotation.Normalize();
			FTransform At = CEWorld::ToUnrealTransform(Node.Rotation, Node.Translation, 1.f) * Instance.World;
			At.SetScale3D(FVector::OneVector);
			Instance.Light->SetWorldTransform(Instance.LightLocal * At);
		}
	}
	// Its particle systems follow its sequence and its parts.
	if (Instance.Particles)
	{
		TArray<FNifTransform> Frames;
		for (int32 p = 0; p < Instance.Model->Parts.Num(); ++p)
		{
			const UStaticMeshComponent* Component = Instance.Parts.IsValidIndex(p) ? Instance.Parts[p] : nullptr;
			if (Component && Component->IsSimulatingPhysics())
			{
				// Physics moves it: its frame relative to the object, as a NIF-space transform (Y mirrored back).
				const FTransform Rel = Component->GetComponentTransform().GetRelativeTransform(Instance.World);
				const FQuat Q = Rel.GetRotation();
				FNifTransform T;
				T.Rotation = FQuat4f(-Q.X, Q.Y, -Q.Z, Q.W);
				const FVector L = Rel.GetLocation() / CEWorld::UnitsToCm;
				T.Translation = FVector3f(L.X, -L.Y, L.Z);
				T.Scale = Rel.GetScale3D().X;
				Frames.Add(T);
				continue;
			}
			Frames.Add(Instance.PartToMesh(p, Instance.Pose, Instance.Time));
		}
		Instance.Particles->SetPartFrames(MoveTemp(Frames));
		Instance.Particles->SetSequence(Instance.Pose ? Instance.Pose->Name : FString(), Instance.Time);
	}
}

bool ACECellActor::HasAnimated(const FFormKey& Reference) const
{
	return Animated.ContainsByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; });
}

TArray<FString> ACECellActor::GetAnimationNames(const FFormKey& Reference) const
{
	TArray<FString> Names;
	if (const FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; }))
	{
		for (const FNifSequence& S : Instance->Model->Sequences)
		{
			Names.Add(FString::Printf(TEXT("%s (%.1f s)"), *S.Name, S.StopTime - S.StartTime));
		}
	}
	return Names;
}

bool ACECellActor::PlayAnimation(const FFormKey& Reference, const FString& Name, float Skip)
{
	FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; });
	const FNifSequence* Sequence = Instance ? Instance->Model->FindSequence(Name) : nullptr;
	if (!Sequence)
	{
		return false;
	}
	Instance->Pose = Sequence;
	Instance->Time = Sequence->StartTime;
	Instance->bPlaying = true;
	Instance->bReverse = false;
	Instance->bScripted = true;
	if (Name.Equals(TEXT("Open"), ESearchCase::IgnoreCase)) Instance->bOpen = true;
	if (Name.Equals(TEXT("Close"), ESearchCase::IgnoreCase)) Instance->bOpen = false;
	if (Skip > 0.f)
	{
		// Partway through already: where it is now (looping ones round again; one-shots done hold their last frame).
		const float Length = Sequence->StopTime - Sequence->StartTime;
		if (Sequence->Cycle == 0 && Length > 0.f) Instance->Time = Sequence->StartTime + FMath::Fmod(Skip, Length);
		else if (Skip >= Length) { Instance->Time = Sequence->StopTime; Instance->bPlaying = false; }
		else Instance->Time = Sequence->StartTime + Skip;
	}
	PoseAnimated(*Instance);
	// (Not when brought back partway: it's still the one that started then.)
	if (GetNetMode() != NM_Client && Skip <= 0.f)
	{
		if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnObjectAnimation.Broadcast(Reference, Name);
	}
	return true;
}

TArray<FString> ACECellActor::GetPartNames(const FFormKey& Reference) const
{
	TArray<FString> Names;
	if (const FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; }))
	{
		for (const FNifPart& P : Instance->Model->Parts) Names.Add(P.Node);
	}
	return Names;
}

FString ACECellActor::GetScriptedSequence(const FFormKey& Reference) const
{
	const FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; });
	return Instance && Instance->bScripted && Instance->Pose ? Instance->Pose->Name : FString();
}

bool ACECellActor::PoseParts(const FFormKey& Reference, const TMap<FName, FTransform>& Locals)
{
	FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; });
	if (!Instance || Locals.IsEmpty()) return false;
	if (Instance->PosedParts.IsEmpty()) Instance->PosedParts = Instance->Model->Parts;
	int32 Posed = 0;
	for (int32 p = 0; p < Instance->PosedParts.Num(); ++p)
	{
		const FTransform* Local = Locals.Find(FName(*Instance->Model->Parts[p].Node));
		FNifTransform& Rest = Instance->PosedParts[p].Rest;
		if (!Local)
		{
			Rest = Instance->Model->Parts[p].Rest;
			continue;
		}
		// Unreal space back to the NIF's (Y mirrored: see CEWorld::ToUnrealTransform).
		const FQuat Q = Local->GetRotation();
		const FVector L = Local->GetLocation() / CEWorld::UnitsToCm;
		Rest.Rotation = FQuat4f(-Q.X, Q.Y, -Q.Z, Q.W).GetNormalized();
		Rest.Translation = FVector3f(L.X, -L.Y, L.Z);
		Rest.Scale = float(Local->GetScale3D().X);
		++Posed;
	}
	if (Posed == 0) return false;
	// The clip decides now, not a NIF sequence.
	Instance->Pose = nullptr;
	Instance->bPlaying = false;
	PoseAnimated(*Instance);
	return true;
}

void ACECellActor::TickAnimated(float DeltaSeconds)
{
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	for (FAnimatedInstance& Instance : Animated)
	{
		if (!Instance.bPlaying || !Instance.Pose)
		{
			continue;
		}
		const FNifSequence& Sequence = *Instance.Pose;
		const float Before = Instance.Time;
		Instance.Time += Instance.bReverse ? -DeltaSeconds : DeltaSeconds;
		// Text keys passed this frame are animation events (scripts wait on them: "opened", "done"...).
		// (Objects with their own behaviour graph raise events from it instead.)
		if (Scripts && !Instance.bReverse && !Scripts->HasObjectGraph(Instance.Reference))
		{
			for (const TPair<float, FString>& Key : Sequence.TextKeys)
			{
				if (Key.Key > Before && Key.Key <= Instance.Time)
				{
					Scripts->OnAnimationEvent(Instance.Reference, Key.Value);
				}
			}
		}
		if (Instance.bScripted)
		{
			if (Instance.Time >= Sequence.StopTime)
			{
				if (Sequence.Cycle == 0 && Sequence.StopTime > Sequence.StartTime)
				{
					Instance.Time = Sequence.StartTime + FMath::Fmod(Instance.Time - Sequence.StartTime, Sequence.StopTime - Sequence.StartTime);
				}
				else
				{
					Instance.Time = Sequence.StopTime;
					Instance.bPlaying = false;
					if (Scripts) Scripts->OnAnimationFinished(Instance.Reference, Sequence.Name);
				}
			}
			PoseAnimated(Instance);
			continue;
		}
		const bool bDone = Instance.bReverse ? Instance.Time <= Sequence.StartTime : Instance.Time >= Sequence.StopTime;
		Instance.Time = FMath::Clamp(Instance.Time, Sequence.StartTime, Sequence.StopTime);
		if (bDone)
		{
			Instance.bPlaying = false;
			if (!Instance.bOpen)
			{
				// Closed: back to the rest pose (the mesh as authored).
				Instance.Pose = nullptr;
				Instance.Time = 0.f;
			}
			// Open: hold the last frame of Open.
		}
		PoseAnimated(Instance);
	}
}

void ACECellActor::StartCellAudio(const FCellRenderList& List)
{
	StopCellAudio();
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	AudioCell = List.Cell;
	if (List.Cell.bInterior && bViewed) ApplyInteriorAudio();
	// Radios: they play what's on air on their frequency.
	for (const FCellRenderList::FRadio& R : List.Radios)
	{
		Audio->AddRadio(this, R.Reference, PlacedPosition(R.Placement.Position), R.Receiver);
	}
	// Placed acoustic spaces (fake interiors in ruins outdoors, rooms within interiors).
	for (const FCellRenderList::FAcousticVolume& V : List.AcousticSpaces)
	{
		FTransform Where = PlacedTransform(V.Placement);
		Where.SetScale3D(FVector::OneVector);
		Audio->AddAcousticVolume(this, V.Space, Where, FVector(V.Extents) * V.Placement.Scale * CEWorld::UnitsToCm, V.Shape == 2);
	}
	for (const FCellRenderList::FSound& Sound : List.Sounds)
	{
		FPlacedSound& P = PlacedSounds.AddDefaulted_GetRef();
		P.Descriptor = Sound.Descriptor;
		P.Location = PlacedTransform(Sound.Placement).GetLocation();
		P.bRepeats = Sound.bRepeats && Sound.RepeatMax > 0.f;
		P.RepeatMin = Sound.RepeatMin;
		P.RepeatMax = FMath::Max(Sound.RepeatMin, Sound.RepeatMax);
		P.NextAt = P.bRepeats ? FPlatformTime::Seconds() + FMath::FRandRange(0.f, P.RepeatMax) : 0.0;
	}
	TickCellAudio();
	UE_LOG(LogCEWorld, Log, TEXT("Cell audio: music %s, acoustic space %s, %d placed sounds, %d acoustic volumes"), *List.Cell.MusicType.ToString(), *List.Cell.AcousticSpace.ToString(), List.Sounds.Num(), List.AcousticSpaces.Num());
}

void ACECellActor::ApplyInteriorAudio()
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(Error) : nullptr;
	if (!Audio || !Data) return;
	const FCellInfo& Cell = AudioCell;
	Audio->SetInterior(true);
	Audio->SetSpace(Cell.Form);
	Audio->SetPlaceMusic(Cell.MusicType);
	FFormKey Ambience;
	FRecordData Space;
	FAcousticSpace Acoustic;
	if (!Cell.AcousticSpace.IsNull() && Data->GetDatabase().Read(Cell.AcousticSpace, Space, Error) && CEData::DecodeAcousticSpace(Space, Acoustic))
	{
		Ambience = Acoustic.LoopingSound;
	}
	Audio->SetAmbience(Ambience);
	Audio->SetRegions(Cell.Regions);
	Audio->SetAcousticSpace(Cell.AcousticSpace);
}

void ACECellActor::SetViewed(bool bInViewed)
{
	if (bViewed == bInViewed) return;
	bViewed = bInViewed;
	// Only the place the local player is in lights, fogs and draws (its sky light and fog are the whole world's).
	SetActorHiddenInGame(!bViewed);
	if (PostProcess) PostProcess->bEnabled = bViewed && bPostProcessOn; // (unbound: the whole world's too)
	if (bViewed && AudioCell.bInterior) ApplyInteriorAudio();
	if (!bViewed)
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this))
		{
			for (FPlacedSound& P : PlacedSounds) if (P.Handle) { Audio->Stop(P.Handle, 0.5f); P.Handle = 0; }
		}
	}
}

void ACECellActor::TickCellAudio()
{
	if (PlacedSounds.IsEmpty() || !bViewed) return;
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	const double Now = FPlatformTime::Seconds();
	const FVector Listener = Audio->GetListener();
	for (FPlacedSound& P : PlacedSounds)
	{
		if (P.Range < 0.f)
		{
			P.Range = Audio->GetRange(P.Descriptor);
			P.bLoops = Audio->Loops(P.Descriptor);
		}
		const double Distance = FVector::Dist(Listener, P.Location);
		const bool bInRange = P.Range <= 0.f || Distance < P.Range;
		if (P.bRepeats)
		{
			if (Now >= P.NextAt)
			{
				if (bInRange && Audio->ConditionsMet(P.Descriptor)) P.Handle = Audio->Play(P.Descriptor, P.Location);
				P.NextAt = Now + FMath::FRandRange(P.RepeatMin, P.RepeatMax);
			}
			continue;
		}
		const bool bPlaying = P.Handle && Audio->IsPlaying(P.Handle);
		if (!bInRange) P.bPlayedOnce = false;
		// Conditional ones (rain on a roof) wait for theirs, and stop when it ends.
		const bool bAllowed = Audio->ConditionsMet(P.Descriptor);
		if (bPlaying && !bAllowed)
		{
			Audio->Stop(P.Handle, 2.f);
			P.Handle = 0;
			continue;
		}
		if (!bPlaying && bInRange && !P.bPlayedOnce && bAllowed)
		{
			P.Handle = Audio->Play(P.Descriptor, P.Location);
			P.bPlayedOnce = !P.bLoops || !P.Handle;
		}
		else if (bPlaying && P.Range > 0.f && Distance > P.Range * 1.2f)
		{
			Audio->Stop(P.Handle, 0.5f);
			P.Handle = 0;
		}
	}
}

void ACECellActor::StopCellAudio()
{
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this))
	{
		for (const FPlacedSound& P : PlacedSounds)
		{
			if (P.Handle) Audio->Stop(P.Handle, 0.5f);
		}
		Audio->RemoveAcousticVolumes(this);
		Audio->RemoveRadios(this);
	}
	PlacedSounds.Reset();
	DoorSounds.Reset();
}

void ACECellActor::ToggleAnimated(FAnimatedInstance& Instance)
{
	const FNifSequence* Open = Instance.Model->FindSequence(TEXT("Open"));
	const FNifSequence* Close = Instance.Model->FindSequence(TEXT("Close"));
	const float Elapsed = Instance.Pose ? (Instance.bReverse ? Instance.Pose->StopTime - Instance.Time : Instance.Time - Instance.Pose->StartTime) : 0.f;
	const bool bWasPlaying = Instance.bPlaying;
	Instance.bScripted = false;
	Instance.bOpen = !Instance.bOpen;
	Instance.bPlaying = true;
	if (const TPair<FFormKey, FFormKey>* Sounds = DoorSounds.Find(Instance.Reference))
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this))
		{
			Audio->Play(Instance.bOpen ? Sounds->Key : Sounds->Value, Instance.World.GetLocation());
		}
	}
	Instance.bReverse = false;
	if (Instance.bOpen && Open)
	{
		Instance.Pose = Open;
		// Reopening while still closing: carry on from the matching point rather than snapping shut.
		Instance.Time = bWasPlaying ? FMath::Max(Open->StartTime, Open->StopTime - Elapsed) : Open->StartTime;
	}
	else if (!Instance.bOpen && Close)
	{
		Instance.Pose = Close;
		Instance.Time = bWasPlaying ? FMath::Max(Close->StartTime, Close->StopTime - Elapsed) : Close->StartTime;
	}
	else if (!Instance.bOpen && Open)
	{
		Instance.Pose = Open; // no Close: play Open backwards
		Instance.bReverse = true;
		Instance.Time = bWasPlaying ? FMath::Min(Open->StopTime, Open->StartTime + Elapsed) : Open->StopTime;
	}
	else
	{
		Instance.bPlaying = false;
	}
	// Scripts hear it (OnOpen / OnClose: the front door's DefaultAliasOnOpen lets the Vault-Tec rep in).
	if (GetNetMode() != NM_Client)
	{
		if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnOpenChanged(Instance.Reference, Instance.bOpen);
	}
}

namespace
{
	/** Distance along a ray to where it enters Box, if it does within MaxDistance (0 if it starts inside). */
	bool RayEntersBox(const FBox& Box, const FVector& Start, const FVector& Direction, double MaxDistance, double& OutDistance)
	{
		double Near = 0.0, Far = MaxDistance;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const double D = Direction[Axis], O = Start[Axis];
			if (FMath::Abs(D) < 1e-9)
			{
				if (O < Box.Min[Axis] || O > Box.Max[Axis])
				{
					return false;
				}
				continue;
			}
			double T0 = (Box.Min[Axis] - O) / D, T1 = (Box.Max[Axis] - O) / D;
			if (T0 > T1) Swap(T0, T1);
			Near = FMath::Max(Near, T0);
			Far = FMath::Min(Far, T1);
			if (Near > Far)
			{
				return false;
			}
		}
		OutDistance = Near;
		return true;
	}
}

ACECellActor::FActivation ACECellActor::ActivateAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore)
{
	FActivation Result = ResolveActivation(Start, Direction, Reach, Ignore);
	ApplyActivation(Result);
	return Result;
}

ACECellActor::FActivation ACECellActor::ResolveActivationInWorld(UWorld* World, const FHitResult& Hit, const FVector& Start, const FVector& Direction, float Reach,
	const AActor* Ignore, const ACECellActor** OutCell)
{
	if (OutCell) *OutCell = nullptr;
	if (!World) return FActivation();
	const ACECellActor* HitCell = Cast<ACECellActor>(Hit.GetActor());
	// Outdoors: as the game mode's activation searches (the viewer's cell, then its neighbours).
	for (TActorIterator<ACEExteriorActor> It(World); It; ++It)
	{
		if (!It->FindCellAt(Start) || (HitCell && !It->HasCell(HitCell))) continue;
		ACECellActor* Cell = nullptr;
		FActivation Result = It->ResolveActivationAlong(Start, Direction, Reach, Ignore, &Cell);
		if (OutCell) *OutCell = Cell;
		return Result;
	}
	if (!HitCell) return FActivation();
	FActivation Result = HitCell->ResolveActivation(Start, Direction, Reach, Ignore);
	if (OutCell && !Result.Description.IsEmpty()) *OutCell = HitCell;
	return Result;
}

void ACECellActor::ApplyActivation(FActivation& Result)
{
	if (!Animated.IsValidIndex(Result.AnimatedIndex) || Animated[Result.AnimatedIndex].Reference != Result.Toggled) return;
	FAnimatedInstance& Instance = Animated[Result.AnimatedIndex];
	ToggleAnimated(Instance);
	Result.bNowOpen = Instance.bOpen;
}

ACECellActor::FActivation ACECellActor::ResolveActivation(const FVector& Start, const FVector& InDirection, float Reach, const AActor* Ignore) const
{
	FActivation Result;
	const FVector Direction = InDirection.GetSafeNormal();
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEActivate), true, Ignore);
	const bool bHit = GetWorld()->LineTraceSingleByChannel(Hit, Start, Start + Direction * Reach, ECC_Visibility, Params);
	// Things behind what the ray hits are out of reach, give or take a door's thickness (invisible load
	// doors sit in or just behind the opening they lead through).
	const double Limit = bHit ? FMath::Min<double>(Reach, Hit.Distance + 40.0) : Reach;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();

	// What the crosshair is straight on (the HUD's prompt names it). If that's usable it's what E uses: the guesses
	// below (a door's box the ray enters, things whose middle passes near the line of sight, the lid nearest the hit)
	// are only for when it's on nothing usable (a caps stash on a desk opened the desk's drawers instead).
	FFormKey DirectRef;
	uint32 DirectType = 0;
	if (bHit)
	{
		const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
		const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
		const int32 HitItem = Items && Items->IsValidIndex(Instance) ? (*Items)[Instance] : INDEX_NONE;
		if (PlacedItems.IsValidIndex(HitItem) && !PlacedItems[HitItem].bHasLocal && !(Scripts && Scripts->IsDisabled(PlacedItems[HitItem].Reference)))
		{
			DirectRef = PlacedItems[HitItem].Reference;
			DirectType = PlacedItems[HitItem].BaseType;
		}
	}
	const bool bMayGuess = CEActivation::MayGuessOver(DirectType, !DirectRef.IsNull() && Scripts && Scripts->HasScripts(DirectRef), 0);

	// A moving part that was hit directly.
	int32 AnimatedHit = INDEX_NONE;
	FFormKey ScriptedPartHit;
	if (bHit)
	{
		for (int32 i = 0; i < Animated.Num(); ++i)
		{
			if (Animated[i].Parts.Contains(Cast<UStaticMeshComponent>(Hit.GetComponent())))
			{
				AnimatedHit = i;
				break;
			}
		}
		// Objects whose animations only scripts play (no Open sequence: walkways, machinery, buttons) aren't opened by
		// E, but are still what was activated (their scripts hear about it).
		if (AnimatedHit != INDEX_NONE && !Animated[AnimatedHit].Model->FindSequence(TEXT("Open")))
		{
			ScriptedPartHit = Animated[AnimatedHit].Reference;
			AnimatedHit = INDEX_NONE;
		}
	}
	// Otherwise the nearest door whose box the ray enters in reach.
	const FDoorTarget* Door = nullptr;
	double DoorDistance = Limit;
	const UCEScriptSubsystem* DoorScripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	for (const FDoorTarget& Target : Doors)
	{
		if (DoorScripts && DoorScripts->IsDisabled(Target.Reference)) continue;
		double Distance = 0.0;
		if (AnimatedHit != INDEX_NONE ? Target.AnimatedIndex == AnimatedHit
			: (bMayGuess || Target.Reference == DirectRef) && RayEntersBox(Target.Box, Start, Direction, Limit, Distance) && Distance <= DoorDistance)
		{
			Door = &Target;
			DoorDistance = Distance;
			if (AnimatedHit != INDEX_NONE)
			{
				break;
			}
		}
	}
	// An item looked at inside an open door's box (a display case: the Cryolator in Vault 111) is what's taken; the
	// door counted only because the ray entered its box, and E shut the case again instead.
	if (Door && AnimatedHit == INDEX_NONE && bHit && !Door->bHasTeleport
		&& Animated.IsValidIndex(Door->AnimatedIndex) && Animated[Door->AnimatedIndex].bOpen)
	{
		const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
		const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
		const int32 HitItem = Items && Items->IsValidIndex(Instance) ? (*Items)[Instance] : INDEX_NONE;
		if (PlacedItems.IsValidIndex(HitItem) && IsPickupType(PlacedItems[HitItem].BaseType) && !PlacedItems[HitItem].bHasLocal
			&& !(Scripts && Scripts->IsDisabled(PlacedItems[HitItem].Reference)))
		{
			Door = nullptr;
		}
	}
	if (Door && Scripts && Scripts->IsActivationBlocked(Door->Reference))
	{
		// Scripts took over this door (BlockActivation): only OnActivate runs.
		Result.Reference = Door->Reference;
		Result.Description = FString::Printf(TEXT("%s (activation blocked by script)"), *Door->Reference.ToString());
		return Result;
	}
	if (Door && Scripts && !(Animated.IsValidIndex(Door->AnimatedIndex) && Animated[Door->AnimatedIndex].bOpen) && Scripts->GetLock(Door->Reference).bLocked)
	{
		Result.Reference = Door->Reference;
		Result.bLocked = true;
		Result.Description = FString::Printf(TEXT("%s (locked)"), *Door->Reference.ToString());
		return Result;
	}
	if (Door && Door->bHasTeleport)
	{
		Result.Reference = Door->Reference;
		Result.bTeleport = true;
		Result.TeleportDoor = Door->TeleportDoor;
		Result.Arrival = Door->TeleportPlacement;
		Result.Description = FString::Printf(TEXT("load door %s to %s"), *Door->Reference.ToString(), *Door->TeleportDoor.ToString());
		return Result;
	}
	int32 Index = Door ? Door->AnimatedIndex : AnimatedHit;
	{
		// A container (CONT): looked at directly, its lid looked at, or the one whose middle passes nearest the line of sight.
		const uint32 CONT = CEData::MakeTag("CONT");
		int32 Box = INDEX_NONE;
		if (bHit)
		{
			const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
			const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
			const int32 HitItem = Items && Items->IsValidIndex(Instance) ? (*Items)[Instance] : INDEX_NONE;
			if (PlacedItems.IsValidIndex(HitItem) && PlacedItems[HitItem].BaseType == CONT && !PlacedItems[HitItem].bHasLocal) Box = HitItem;
		}
		const FFormKey Lid = Animated.IsValidIndex(Index) ? Animated[Index].Reference : FFormKey();
		double BestMiss = 50.0;
		double BoxMiss = 0.0; // looked at directly (or its lid): 0
		for (int32 i = 0; i < PlacedItems.Num() && Box == INDEX_NONE; ++i)
		{
			const FCellRenderList::FItem& Item = PlacedItems[i];
			if (Item.BaseType != CONT || Item.bHasLocal) continue;
			if (!Lid.IsNull() && Item.Reference == Lid)
			{
				Box = i;
				break;
			}
		}
		if (Box == INDEX_NONE && Index == INDEX_NONE && bMayGuess)
		{
			int32 Nearest = INDEX_NONE;
			for (int32 i = 0; i < PlacedItems.Num(); ++i)
			{
				const FCellRenderList::FItem& Item = PlacedItems[i];
				if (Item.BaseType != CONT || Item.bHasLocal) continue;
				const FVector Middle = PlacedPosition(Item.Placement.Position) + FVector(0.0, 0.0, 30.0);
				const double Along = (Middle - Start) | Direction;
				if (Along < 0.0 || Along > Limit + 50.0) continue;
				const double Miss = FVector::Dist(Start + Direction * Along, Middle);
				if (Miss < BestMiss)
				{
					BestMiss = Miss;
					Nearest = i;
				}
			}
			Box = Nearest;
			BoxMiss = BestMiss;
		}
		// An item lying by it (on a shelf, by a box): looked at directly, or nearer the line of sight than a container
		// that's only near it, it's what's taken (the box won before, always).
		if (Box != INDEX_NONE && BoxMiss > 0.0)
		{
			bool bItemNearer = false;
			if (bHit)
			{
				const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
				const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
				const int32 HitItem = Items && Items->IsValidIndex(Instance) ? (*Items)[Instance] : INDEX_NONE;
				bItemNearer = PlacedItems.IsValidIndex(HitItem) && IsPickupType(PlacedItems[HitItem].BaseType) && !PlacedItems[HitItem].bHasLocal;
			}
			for (int32 i = 0; i < PlacedItems.Num() && !bItemNearer; ++i)
			{
				const FCellRenderList::FItem& Item = PlacedItems[i];
				if (!IsPickupType(Item.BaseType) || Item.bHasLocal || (Scripts && Scripts->IsDisabled(Item.Reference))) continue;
				const FVector Where = PlacedPosition(Item.Placement.Position) + FVector(0.0, 0.0, 5.0);
				const double Along = (Where - Start) | Direction;
				if (Along < 0.0 || Along > Limit + 30.0) continue;
				bItemNearer = FVector::Dist(Start + Direction * Along, Where) < FMath::Min(BoxMiss, 30.0);
			}
			if (bItemNearer) Box = INDEX_NONE;
		}
		if (Box != INDEX_NONE && !(Scripts && Scripts->IsDisabled(PlacedItems[Box].Reference)))
		{
			const FCellRenderList::FItem& Item = PlacedItems[Box];
			Result.Reference = Item.Reference;
			if (Scripts && Scripts->IsActivationBlocked(Item.Reference))
			{
				Result.Description = FString::Printf(TEXT("%s (activation blocked by script)"), *Item.Reference.ToString());
				return Result;
			}
			if (Scripts && Scripts->GetLock(Item.Reference).bLocked)
			{
				Result.bLocked = true;
				Result.Description = FString::Printf(TEXT("container %s (locked)"), *Item.Reference.ToString());
				return Result;
			}
			Result.ContainerBase = Item.Base;
			Result.ContainerLocation = PlacedPosition(Item.Placement.Position);
			// Its lid opens (and stays open: the game shuts it when the menu closes; here it's left).
			for (int32 a = 0; a < Animated.Num(); ++a)
			{
				const FAnimatedInstance& Instance = Animated[a];
				if (Instance.Reference != Item.Reference || Instance.bOpen || !Instance.Model->FindSequence(TEXT("Open"))) continue;
				Result.AnimatedIndex = a; // (ApplyActivation opens it)
				Result.Toggled = Instance.Reference;
				Result.bNowOpen = true;
				break;
			}
			Result.Description = FString::Printf(TEXT("container %s (base %s)"), *Item.Reference.ToString(), *Item.Base.ToString());
			return Result;
		}
	}
	if (Index == INDEX_NONE)
	{
		// An item lying about: looked at directly, or the one whose middle passes nearest the line of sight (they're
		// small, and often barely collide).
		int32 Best = INDEX_NONE;
		double BestMiss = 30.0;
		if (bHit)
		{
			const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
			const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
			const int32 HitItem = Items && Items->IsValidIndex(Instance) ? (*Items)[Instance] : INDEX_NONE;
			if (PlacedItems.IsValidIndex(HitItem) && IsPickupType(PlacedItems[HitItem].BaseType) && !PlacedItems[HitItem].bHasLocal)
			{
				Best = HitItem;
				BestMiss = 0.0;
			}
		}
		for (int32 i = 0; i < PlacedItems.Num() && BestMiss > 0.0 && bMayGuess; ++i)
		{
			const FCellRenderList::FItem& Item = PlacedItems[i];
			if (!IsPickupType(Item.BaseType) || Item.bHasLocal) continue;
			const FVector Where = PlacedPosition(Item.Placement.Position) + FVector(0.0, 0.0, 5.0);
			const double Along = (Where - Start) | Direction;
			if (Along < 0.0 || Along > Limit + 30.0) continue;
			const double Miss = FVector::Dist(Start + Direction * Along, Where);
			if (Miss < BestMiss)
			{
				BestMiss = Miss;
				Best = i;
			}
		}
		if (Best != INDEX_NONE && !(Scripts && Scripts->IsDisabled(PlacedItems[Best].Reference)))
		{
			const FCellRenderList::FItem& Item = PlacedItems[Best];
			Result.Reference = Item.Reference;
			if (Scripts && Scripts->IsActivationBlocked(Item.Reference))
			{
				Result.Description = FString::Printf(TEXT("%s (activation blocked by script)"), *Item.Reference.ToString());
				return Result;
			}
			Result.PickupBase = Item.Base;
			Result.PickupCount = FMath::Max(Item.Count, 1);
			Result.Description = FString::Printf(TEXT("take %s (%d of %s)"), *Item.Reference.ToString(), Result.PickupCount, *Item.Base.ToString());
			return Result;
		}
	}
	if (Index == INDEX_NONE)
	{
		// A terminal: looked at, or the one whose screen (a little above its origin) passes nearest the line of sight.
		const uint32 TERM = CEData::MakeTag("TERM");
		int32 Best = INDEX_NONE;
		double BestMiss = 45.0;
		if (bHit)
		{
			const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
			const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
			const int32 HitItem = Items && Items->IsValidIndex(Instance) ? (*Items)[Instance] : INDEX_NONE;
			if (PlacedItems.IsValidIndex(HitItem) && PlacedItems[HitItem].BaseType == TERM)
			{
				Best = HitItem;
				BestMiss = 0.0;
			}
		}
		for (int32 i = 0; i < PlacedItems.Num() && BestMiss > 0.0 && bMayGuess; ++i)
		{
			const FCellRenderList::FItem& Item = PlacedItems[i];
			if (Item.BaseType != TERM || Item.bHasLocal) continue;
			const FVector Screen = PlacedPosition(Item.Placement.Position) + FVector(0.0, 0.0, 30.0);
			const double Along = (Screen - Start) | Direction;
			if (Along < 0.0 || Along > Limit + 45.0) continue;
			const double Miss = FVector::Dist(Start + Direction * Along, Screen);
			if (Miss < BestMiss)
			{
				BestMiss = Miss;
				Best = i;
			}
		}
		if (Best != INDEX_NONE && !(Scripts && Scripts->IsDisabled(PlacedItems[Best].Reference)))
		{
			const FCellRenderList::FItem& Item = PlacedItems[Best];
			Result.Reference = Item.Reference;
			if (!(Scripts && Scripts->IsActivationBlocked(Item.Reference))) Result.TerminalBase = Item.Base;
			Result.Description = FString::Printf(TEXT("terminal %s (base %s)%s"), *Item.Reference.ToString(), *Item.Base.ToString(),
				Result.TerminalBase.IsNull() ? TEXT(", activation blocked by script") : TEXT(""));
			return Result;
		}
	}
	if (Index == INDEX_NONE)
	{
		// Furniture: the user sits on it (and its scripts hear about it). Chairs are thin and often barely collide, so
		// the piece whose seat (a little above its origin) passes nearest the line of sight, within reach, counts.
		int32 Best = INDEX_NONE;
		double BestMiss = 60.0;
		// Looked straight at (beds and benches are big, their origins far from where the eye lands).
		if (bHit)
		{
			const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
			const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
			const int32 HitItem = Items && Items->IsValidIndex(Instance) ? (*Items)[Instance] : INDEX_NONE;
			if (PlacedItems.IsValidIndex(HitItem) && PlacedItems[HitItem].BaseType == CEData::MakeTag("FURN") && !PlacedItems[HitItem].bHasLocal)
			{
				Best = HitItem;
				BestMiss = 0.0;
			}
		}
		for (int32 i = 0; i < PlacedItems.Num() && BestMiss > 0.0 && bMayGuess; ++i)
		{
			const FCellRenderList::FItem& Item = PlacedItems[i];
			if (Item.BaseType != CEData::MakeTag("FURN") || Item.bHasLocal) continue;
			const FVector Seat = PlacedPosition(Item.Placement.Position) + FVector(0.0, 0.0, 40.0);
			const double Along = (Seat - Start) | Direction;
			if (Along < 0.0 || Along > Limit + 60.0) continue;
			const double Miss = FVector::Dist(Start + Direction * Along, Seat);
			if (Miss < BestMiss)
			{
				BestMiss = Miss;
				Best = i;
			}
		}
		if (Best != INDEX_NONE && !(Scripts && (Scripts->IsActivationBlocked(PlacedItems[Best].Reference) || Scripts->IsDisabled(PlacedItems[Best].Reference))))
		{
			const FCellRenderList::FItem& Item = PlacedItems[Best];
			Result.Reference = Item.Reference;
			Result.FurnitureBase = Item.Base;
			Result.FurnitureTransform = PlacedTransform(Item.Placement);
			Result.Description = FString::Printf(TEXT("furniture %s (base %s)"), *Item.Reference.ToString(), *Item.Base.ToString());
			return Result;
		}
	}
	if (Index == INDEX_NONE && bHit && bMayGuess)
	{
		// Not a door: a lid or other animated object near the hit (its static base is batched with others).
		double Best = 150.0 * 150.0;
		for (int32 i = 0; i < Animated.Num(); ++i)
		{
			if (!Animated[i].Model->FindSequence(TEXT("Open")))
			{
				continue;
			}
			const double Distance = FVector::DistSquared(Animated[i].World.GetLocation(), Hit.ImpactPoint);
			if (Distance < Best)
			{
				Best = Distance;
				Index = i;
			}
		}
	}
	if (Index == INDEX_NONE || (Scripts && Scripts->IsActivationBlocked(Animated[Index].Reference)))
	{
		// Nothing moves: a scripted object that was hit (button, switch, terminal...) still counts as activated.
		const FFormKey Hit_ = Index != INDEX_NONE ? Animated[Index].Reference : !ScriptedPartHit.IsNull() ? ScriptedPartHit : bHit ? ReferenceAt(Hit) : FFormKey();
		if (!Hit_.IsNull() && Scripts && Scripts->HasScripts(Hit_))
		{
			Result.Reference = Hit_;
			Result.Description = FString::Printf(TEXT("scripted %s"), *Hit_.ToString());
		}
		else if (const FFormKey Near = Scripts ? NearestScriptedActivator(Start, Direction, Limit, *Scripts) : FFormKey(); !Near.IsNull())
		{
			// A button or switch half sunk into what the ray hit (Vault 111's lift button sits inside its control pod).
			Result.Reference = Near;
			Result.Description = FString::Printf(TEXT("scripted %s (behind what was hit)"), *Near.ToString());
		}
		else if (const FFormKey Box = ActivatorBoxAlong(Start, Direction, Limit); !Box.IsNull())
		{
			Result.Reference = Box;
			Result.Description = FString::Printf(TEXT("activator box %s"), *Box.ToString());
		}
		else if (bHit)
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Activate: ray hit %s (%s, reference %s, scripts %d) at %.0f cm; nothing to use"), *GetNameSafe(Hit.GetComponent()),
				*GetNameSafe(Hit.GetActor()), *Hit_.ToString(), Scripts && !Hit_.IsNull() ? int32(Scripts->HasScripts(Hit_)) : -1, Hit.Distance);
		}
		return Result;
	}
	const FAnimatedInstance& Instance = Animated[Index];
	Result.Reference = Instance.Reference;
	Result.AnimatedIndex = Index; // (ApplyActivation swings it)
	Result.Toggled = Instance.Reference;
	Result.bNowOpen = !Instance.bOpen;
	Result.Description = FString::Printf(TEXT("%s %s"), Result.bNowOpen ? TEXT("opening") : TEXT("closing"), *Instance.Reference.ToString());
	return Result;
}

FFormKey ACECellActor::ActivatorBoxAlong(const FVector& Start, const FVector& Direction, double Limit, double* OutDistance) const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return FFormKey();
	FFormKey Best;
	double BestDistance = Limit + 1.0;
	for (const TPair<TObjectKey<UPrimitiveComponent>, FFormKey>& Pair : TriggerReferences)
	{
		const UBoxComponent* Box = Cast<UBoxComponent>(Pair.Key.ResolveObjectPtr());
		if (!Box || Scripts->IsDisabled(Pair.Value)) continue;
		const FTransform At = Box->GetComponentTransform();
		const FVector Extent = Box->GetUnscaledBoxExtent();
		if (FVector::DistSquared(At.GetLocation(), Start) > FMath::Square(Limit + Extent.Size())) continue;
		// In its own frame: inside it, or where the aim comes into it.
		const FVector LocalStart = At.InverseTransformPosition(Start);
		const FVector LocalDirection = At.InverseTransformVectorNoScale(Direction).GetSafeNormal();
		const FBox Local(-Extent, Extent);
		double Distance = 0.0;
		if (Local.IsInside(LocalStart)) Distance = Limit;
		else if (!RayEntersBox(Local, LocalStart, LocalDirection, Limit, Distance)) continue;
		if (Distance >= BestDistance) continue;
		// An activator with a name (the game's own trigger boxes have none: they aren't used, only walked into).
		FRecordData R;
		const FFormKey Base = Scripts->ReferenceBase(Pair.Value);
		if (Base.IsNull() || !Scripts->ReadRecord(Base, R) || R.Type != CEData::MakeTag("ACTI") || R.Get(CEData::MakeTag("FULL")).Num() == 0) continue;
		Best = Pair.Value;
		BestDistance = Distance;
	}
	if (OutDistance) *OutDistance = BestDistance;
	return Best;
}

FFormKey ACECellActor::NearestScriptedActivator(const FVector& Start, const FVector& Direction, double Limit, const UCEScriptSubsystem& Scripts) const
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	FFormKey Best;
	double BestDistance = Limit;
	auto Consider = [&](const FFormKey& Reference, const FBox& Box)
	{
		double Distance = 0.0;
		if (Box.IsValid && RayEntersBox(Box, Start, Direction, BestDistance, Distance) && Distance <= BestDistance)
		{
			BestDistance = Distance;
			Best = Reference;
		}
	};
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.BaseType != CEData::MakeTag("ACTI") || Item.bHasLocal || Item.MeshPath.IsEmpty() || !Cache) continue;
		if (!Scripts.HasScripts(Item.Reference) || Scripts.IsDisabled(Item.Reference)) continue;
		if (FVector::DistSquared(PlacedPosition(Item.Placement.Position), Start) > FMath::Square(Limit + 500.0)) continue;
		if (UStaticMesh* Mesh = Cache->FindMesh(Item.MeshPath))
		{
			Consider(Item.Reference, Mesh->GetBounds().GetBox().TransformBy(PlacedTransform(Item.Placement)));
		}
	}
	for (const FAnimatedInstance& Instance : Animated)
	{
		if (!Scripts.HasScripts(Instance.Reference) || Scripts.IsDisabled(Instance.Reference)) continue;
		FBox Box(ForceInit);
		for (const UStaticMeshComponent* Part : Instance.Parts)
		{
			if (Part) Box += Part->Bounds.GetBox();
		}
		// Drawn only by its skin (no part of its own drawn: Red Rocket's garage door button box), which doesn't collide.
		if (Instance.Skin && Instance.Skin->IsRegistered()) Box += Instance.Skin->Bounds.GetBox();
		Consider(Instance.Reference, Box);
	}
	return Best;
}

bool ACECellActor::SetDoorOpen(const FFormKey& Reference, bool bOpen, bool bAnimate)
{
	FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; });
	if (!Instance)
	{
		return false;
	}
	if (Instance->bOpen != bOpen)
	{
		ToggleAnimated(*Instance);
		if (GetNetMode() != NM_Client)
		{
			if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnDoorChanged.Broadcast(Reference, bOpen);
		}
	}
	if (!bAnimate && Instance->bPlaying)
	{
		// Jump to the end: open holds Open's last frame, closed is the rest pose.
		const FNifSequence* Open = Instance->Model->FindSequence(TEXT("Open"));
		Instance->bPlaying = false;
		Instance->bReverse = false;
		Instance->Pose = bOpen ? Open : nullptr;
		Instance->Time = bOpen && Open ? Open->StopTime : 0.f;
		PoseAnimated(*Instance);
	}
	return true;
}

TArray<UPrimitiveComponent*> ACECellActor::GetAnimatedComponents(const FFormKey& Reference) const
{
	TArray<UPrimitiveComponent*> Out;
	if (const FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; }))
	{
		for (UStaticMeshComponent* Part : Instance->Parts) if (Part) Out.Add(Part);
		if (Instance->Skin) Out.Add(Instance->Skin);
	}
	return Out;
}

TOptional<bool> ACECellActor::IsDoorOpen(const FFormKey& Reference) const
{
	const FAnimatedInstance* Instance = Animated.FindByPredicate([&](const FAnimatedInstance& A) { return A.Reference == Reference; });
	return Instance ? TOptional<bool>(Instance->bOpen) : TOptional<bool>();
}

void ACECellActor::ClearStartupLighting(UWorld* World)
{
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		if (It->IsA<ALight>() || It->IsA<ASkyLight>() || It->IsA<AExponentialHeightFog>())
		{
			It->Destroy();
		}
	}
}

void ACECellActor::GetMovedLooseBodies(TArray<TPair<FFormKey, FTransform>>& Out) const
{
	for (const FLooseBody& L : LooseBodies)
	{
		const UStaticMeshComponent* C = L.Component.Get();
		if (!C) continue;
		const FTransform Now = C->GetComponentTransform();
		if (FVector::DistSquared(Now.GetLocation(), L.Placed.GetLocation()) < 1.0 && Now.GetRotation().AngularDistance(L.Placed.GetRotation()) < 0.02) continue;
		Out.Add({ L.Reference, Now });
	}
}

UStaticMeshComponent* ACECellActor::FindLooseBody(const FFormKey& Reference) const
{
	const FLooseBody* L = LooseBodies.FindByPredicate([&](const FLooseBody& B) { return B.Reference == Reference; });
	return L ? L->Component.Get() : nullptr;
}

void ACECellActor::SetHostLooseBodies(const TMap<FFormKey, FTransform>& Host)
{
	for (FLooseBody& L : LooseBodies)
	{
		const FTransform* At = Host.Find(L.Reference);
		const FTransform Want = At ? FTransform(At->GetRotation(), At->GetLocation(), L.Placed.GetScale3D()) : L.Placed;
		if (Want.Equals(L.Target, 0.01)) continue;
		L.Target = Want;
		L.bMoving = true;
	}
}

void ACECellActor::TickLooseBodies(float DeltaSeconds)
{
	if (GetWorld()->GetNetMode() != NM_Client) return;
	// Towards the host's places (updated a few times a second): fast enough to follow a throw, smooth between updates.
	const float Alpha = FMath::Clamp(DeltaSeconds * 12.f, 0.f, 1.f);
	for (FLooseBody& L : LooseBodies)
	{
		if (!L.bMoving) continue;
		UStaticMeshComponent* C = L.Component.Get();
		if (!C) { L.bMoving = false; continue; }
		const FTransform Now = C->GetComponentTransform();
		const FVector To = FMath::Lerp(Now.GetLocation(), L.Target.GetLocation(), Alpha);
		const FQuat Turn = FQuat::Slerp(Now.GetRotation(), L.Target.GetRotation(), Alpha);
		const bool bThere = FVector::DistSquared(To, L.Target.GetLocation()) < 0.04 && Turn.AngularDistance(L.Target.GetRotation()) < 0.002;
		C->SetWorldLocationAndRotation(bThere ? L.Target.GetLocation() : To, bThere ? L.Target.GetRotation() : Turn, false, nullptr, ETeleportType::TeleportPhysics);
		L.bMoving = !bThere;
	}
}

void ACECellActor::Tick(float DeltaSeconds)
{
	// Interiors: image space modifiers (night vision, flashes) over the cell's image space while any are on.
	if (PostProcess && bPostProcessOn)
	{
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const bool bModifiers = Scripts && Scripts->HasImageSpaceModifiers();
		if (bModifiers || bImageSpaceModified)
		{
			FImageSpace Space = CellImageSpace;
			if (Scripts) Scripts->ApplyImageSpaceModifiers(Space);
			ApplyImageSpace(PostProcess->Settings, Space, WantsLumen(false));
			bImageSpaceModified = bModifiers;
		}
	}
	TickCellAudio();
	Super::Tick(DeltaSeconds);
	if (DyingLights.Num() || Sparks.Num()) TickBrokenLights(FPlatformTime::Seconds());
	TickAnimated(DeltaSeconds);
	TickLooseBodies(DeltaSeconds);
	if (AppliedLooks.Num()) TickLooks();
	for (FAnimatedInstance& Instance : Animated)
	{
		UpdateSkin(Instance);
	}
	if (CullRooms.Num() == 0)
	{
		return;
	}
	APlayerController* Controller = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
	if (!CVarRoomCulling.GetValueOnGameThread() || !Controller || !Controller->PlayerCameraManager)
	{
		ApplyRoomVisibility(~uint64(0));
		return;
	}
	FMinimalViewInfo View = Controller->PlayerCameraManager->GetCameraCacheView();
	int32 SizeX = 0, SizeY = 0;
	Controller->GetViewportSize(SizeX, SizeY);
	if (SizeX > 0 && SizeY > 0)
	{
		View.AspectRatio = float(SizeX) / float(SizeY);
	}
	FMatrix ViewMatrix, ProjectionMatrix, ViewProjection;
	UGameplayStatics::GetViewProjectionMatrix(View, ViewMatrix, ProjectionMatrix, ViewProjection);
	const uint64 Visible = ComputeVisibleRooms(View.Location, ViewProjection);
	const int32 CameraRoom = FindCameraRoom(View.Location);
	if (CVarDebugRooms.GetValueOnGameThread() && (CameraRoom != LastCameraRoom || Visible != AppliedVisibleRooms))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Rooms: camera in %d, visible mask %llx"), CameraRoom, Visible);
	}
	LastCameraRoom = CameraRoom;
	ApplyRoomVisibility(Visible);
}

bool ACECellActor::IsPickupType(uint32 BaseType)
{
	return CEActivation::IsPickupType(BaseType);
}

// ---------------------------------------------------------------- lights shot out

namespace
{
	TAutoConsoleVariable<bool> CVarBreakableLights(TEXT("ce.Lights.Breakable"), true,
		TEXT("Shots and blows break lights: the bulb's own model, or a small fixture right at a light."));
	TAutoConsoleVariable<float> CVarLightBreakRadius(TEXT("ce.Lights.BreakRadius"), 40.f,
		TEXT("How near a light (cm) a hit on a small fixture must land to break it."));
	TAutoConsoleVariable<float> CVarLightFixtureSize(TEXT("ce.Lights.FixtureSize"), 75.f,
		TEXT("The largest object (bounding radius, cm) that counts as a light fixture: a hit on a wall beside a lamp doesn't break it."));
	TAutoConsoleVariable<FString> CVarLightBreakEffect(TEXT("ce.Lights.BreakEffect"), TEXT("rl_SparksExplosion_LitBulb"),
		TEXT("The explosion record (editor ID) whose model and sound play when a light breaks; empty: none."));

	/** Bounding radius of what a hit touched: one instance's for a batch, the component's otherwise. */
	double HitObjectRadius(const FHitResult& Hit)
	{
		const UPrimitiveComponent* Component = Hit.GetComponent();
		if (!Component) return TNumericLimits<double>::Max();
		if (const UInstancedStaticMeshComponent* Batch = Cast<UInstancedStaticMeshComponent>(Component); Batch && Batch->GetStaticMesh())
		{
			FTransform Instance;
			if (!Batch->GetInstanceTransform(Hit.Item, Instance, true)) return TNumericLimits<double>::Max();
			return Batch->GetStaticMesh()->GetBounds().SphereRadius * Instance.GetMaximumAxisScale();
		}
		return Component->Bounds.SphereRadius;
	}
}

FFormKey ACECellActor::FindBreakableLight(const FHitResult& Hit) const
{
	if (!CVarBreakableLights.GetValueOnGameThread() || !Hit.GetComponent()) return FFormKey();
	const FFormKey HitReference = ReferenceAt(Hit);
	const double Radius = CVarLightBreakRadius.GetValueOnGameThread();
	const bool bFixture = HitObjectRadius(Hit) <= CVarLightFixtureSize.GetValueOnGameThread();
	FFormKey Best;
	double BestDistance = Radius;
	for (int32 i = 0; i < Lights.Num() && i < LightReferences.Num(); ++i)
	{
		const ULocalLightComponent* Light = Lights[i];
		const FFormKey& Reference = LightReferences[i];
		if (!Light || BrokenShown.Contains(Reference) || Light->bHiddenInGame || Light->Intensity <= 0.f) continue;
		// The light's own model (a bulb, a lamp with its light in it).
		if (!HitReference.IsNull() && Reference == HitReference) return Reference;
		if (!bFixture) continue;
		const double Distance = FVector::Dist(Light->GetComponentLocation(), Hit.ImpactPoint);
		if (Distance < BestDistance)
		{
			BestDistance = Distance;
			Best = Reference;
		}
	}
	return Best;
}

bool ACECellActor::GetLightLocation(const FFormKey& Reference, FVector& OutLocation) const
{
	const int32 i = LightReferences.IndexOfByKey(Reference);
	if (i == INDEX_NONE || !Lights.IsValidIndex(i) || !Lights[i]) return false;
	OutLocation = Lights[i]->GetComponentLocation();
	return true;
}

void ACECellActor::GetLightBreakEffect(const UWorld* World, FString& OutModel, FFormKey& OutSound)
{
	OutModel.Reset();
	OutSound = FFormKey();
	const FString EditorId = CVarLightBreakEffect.GetValueOnGameThread();
	UCEWorldSubsystem* WorldData = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = WorldData && !EditorId.IsEmpty() ? WorldData->GetGameData(Error) : nullptr;
	if (!Data) return;
	const FFormKey Explosion = Data->GetDatabase().FindByEditorId(CEData::MakeTag("EXPL"), EditorId);
	FRecordData Record;
	if (Explosion.IsNull() || !Data->GetDatabase().Read(Explosion, Record, Error))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Light break effect: no explosion %s in the game data"), *EditorId);
		return;
	}
	const FString Model = Record.GetString(CEData::MakeTag("MODL"));
	if (!Model.IsEmpty()) OutModel = CEData::MeshDataPath(Model);
	// DATA: light, sound 1, sound 2, impact data set, ... (form IDs first).
	OutSound = Record.GetFormKey(CEData::MakeTag("DATA"), 4);
	UE_LOG(LogCEWorld, Log, TEXT("Light break effect %s (%s): model %s, sound %s"), *EditorId, *Explosion.ToString(), *OutModel, *OutSound.ToString());
}

void ACECellActor::ShowLightBroken(const FFormKey& Reference, bool bLive)
{
	if (Reference.IsNull() || BrokenShown.Contains(Reference)) return;
	const double Now = FPlatformTime::Seconds();
	bool bHere = false;
	FVector Where = FVector::ZeroVector;
	for (int32 i = 0; i < Lights.Num() && i < LightReferences.Num(); ++i)
	{
		ULocalLightComponent* Light = Lights[i];
		if (!Light || LightReferences[i] != Reference) continue;
		bHere = true;
		Where = Light->GetComponentLocation();
		if (bLive)
		{
			DyingLights.Add({ Light, Light->Intensity, Now });
		}
		else
		{
			// Dark: no light and no shadow (intensity, not visibility, which enabling and room culling own).
			Light->SetIntensity(0.f);
			Light->SetCastShadows(false);
		}
	}
	if (!bHere) return;
	BrokenShown.Add(Reference);
	// Its glow goes: the light's own model, and small fixtures drawn on their own right at it. (Batched meshes
	// share their materials with every copy in the cell, so they keep theirs.)
	const double Radius = CVarLightBreakRadius.GetValueOnGameThread();
	const double Fixture = CVarLightFixtureSize.GetValueOnGameThread();
	int32 Darkened = 0;
	for (UStaticMeshComponent* Mesh : MeshComponents)
	{
		if (!Mesh || Mesh->IsA<UInstancedStaticMeshComponent>()) continue;
		const TArray<int32>* Items = ComponentItems.Find(Mesh);
		const bool bOwn = Items && Items->Num() && !Items->ContainsByPredicate([&](int32 i) { return !PlacedItems.IsValidIndex(i) || PlacedItems[i].Reference != Reference; });
		const bool bAtLight = Mesh->Bounds.SphereRadius <= Fixture && FVector::Dist(Mesh->Bounds.Origin, Where) <= Radius + Mesh->Bounds.SphereRadius;
		if (!bOwn && !bAtLight) continue;
		for (int32 Slot = 0; Slot < Mesh->GetNumMaterials(); ++Slot)
		{
			UMaterialInterface* Material = Mesh->GetMaterial(Slot);
			FLinearColor Emissive;
			if (!Material || !Material->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("Emissive")), Emissive)) continue;
			if (FMath::Max3(Emissive.R, Emissive.G, Emissive.B) <= 0.f) continue;
			UMaterialInstanceDynamic* Dark = UMaterialInstanceDynamic::Create(Material, this);
			Dark->SetVectorParameterValue(TEXT("Emissive"), FLinearColor(0, 0, 0, 1));
			Mesh->SetMaterial(Slot, Dark);
			++Darkened;
		}
	}
	// A burst of the game's sparks where it was.
	int32 NumSparks = 0;
	if (bLive)
	{
		FString Model;
		FFormKey Sound;
		GetLightBreakEffect(GetWorld(), Model, Sound);
		UCEWorldSubsystem* WorldData = GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		UCEAssetCache* Cache = WorldData ? WorldData->GetAssetCache() : nullptr;
		if (Cache && !Model.IsEmpty())
		{
			if (!Cache->FindParticles(Model))
			{
				FCEAssetLoadStats Stats;
				Cache->LoadMeshes({ Model }, Stats);
			}
			if (const FCEParticleModel* Particles = Cache->FindParticles(Model))
			{
				UCEParticleComponent* Burst = NewObject<UCEParticleComponent>(this);
				Burst->SetMobility(EComponentMobility::Movable);
				Burst->SetupAttachment(RootComponent);
				Burst->SetWorldLocation(Where);
				Burst->RegisterComponent();
				Burst->SetModel(Particles);
				// An explosion's emitters burst on its sequence's keys; without one, its own looping controllers for a moment.
				FSparkTiming Timing;
				Timing.Start = Now;
				Timing.End = Now + 0.35;
				if (const FNifSequence* Sequence = Particles->Sequences.FindByPredicate([](const FNifSequence& S) { return S.Emitters.Num() > 0; }))
				{
					Timing.Sequence = Sequence->Name;
					Timing.SequenceStart = Sequence->StartTime;
					Timing.End = Now + FMath::Clamp(double(Sequence->StopTime - Sequence->StartTime), 0.1, 4.0);
					Burst->SetSequence(Timing.Sequence, Timing.SequenceStart);
				}
				UE_LOG(LogCEWorld, Log, TEXT("Light sparks %s: %d systems, sequence %s (%.2f s)"), *Model, Particles->Systems.Num(),
					Timing.Sequence.IsEmpty() ? TEXT("none") : *Timing.Sequence, Timing.End - Now);
				Sparks.Add(Burst);
				SparkTimings.Add(MoveTemp(Timing));
				NumSparks = 1;
			}
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Light %s shown broken%s: %d glowing surfaces darkened%s"), *Reference.ToString(), bLive ? TEXT(" (live)") : TEXT(""),
		Darkened, NumSparks ? TEXT(", sparks") : bLive ? TEXT(", no sparks (see ce.Lights.BreakEffect)") : TEXT(""));
}

void ACECellActor::TickBrokenLights(double Now)
{
	// Flickers, fainter each time, for half a second, then dark.
	constexpr double Dying = 0.5;
	for (int32 i = DyingLights.Num() - 1; i >= 0; --i)
	{
		FDyingLight& D = DyingLights[i];
		ULocalLightComponent* Light = D.Light.Get();
		const double Age = Now - D.Start;
		if (!Light || Age >= Dying)
		{
			if (Light)
			{
				Light->SetIntensity(0.f);
				Light->SetCastShadows(false);
			}
			DyingLights.RemoveAtSwap(i);
			continue;
		}
		const bool bFlash = FMath::Frac(Age * 23.0 + D.Start) < 0.45;
		Light->SetIntensity(bFlash ? D.Intensity * float(1.0 - Age / Dying) * 1.3f : 0.f);
	}
	// Sparks stop coming after a moment, and go once the last has burnt out.
	for (int32 i = Sparks.Num() - 1; i >= 0; --i)
	{
		UCEParticleComponent* Burst = Sparks[i];
		FSparkTiming& Timing = SparkTimings[i];
		if (Burst && !Timing.bCounted && Now - Timing.Start > 0.25)
		{
			Timing.bCounted = true;
			UE_LOG(LogCEWorld, Log, TEXT("Light sparks: %d in the air"), Burst->NumLiveParticles());
		}
		if (Burst && Now < Timing.End && !Timing.Sequence.IsEmpty()) Burst->SetSequence(Timing.Sequence, Timing.SequenceStart + float(Now - Timing.Start));
		if (Burst && Now >= Timing.End && Burst->IsEmitting())
		{
			Burst->SetEmitting(false);
		}
		if (!Burst || (Now >= Timing.End + 0.2 && Burst->NumLiveParticles() == 0) || Now >= Timing.End + 5.0)
		{
			if (Burst) Burst->DestroyComponent();
			Sparks.RemoveAtSwap(i);
			SparkTimings.RemoveAtSwap(i);
		}
	}
}

void ACECellActor::GetDrawnShapes(const FFormKey& Reference, TArray<FDrawnShape>& Out) const
{
	for (const TPair<TObjectKey<UPrimitiveComponent>, TArray<int32>>& Pair : ComponentItems)
	{
		UStaticMeshComponent* Mesh = Cast<UStaticMeshComponent>(Pair.Key.ResolveObjectPtr());
		if (!Mesh || !Mesh->GetStaticMesh() || !Mesh->IsRegistered() || Mesh->bHiddenInGame || !Mesh->IsVisible()) continue;
		UInstancedStaticMeshComponent* Batch = Cast<UInstancedStaticMeshComponent>(Mesh);
		for (int32 k = 0; k < Pair.Value.Num(); ++k)
		{
			const int32 j = Pair.Value[k];
			if (!PlacedItems.IsValidIndex(j) || PlacedItems[j].Reference != Reference) continue;
			// (An instanced batch's instances are its items, in order.)
			FTransform T = Mesh->GetComponentTransform();
			if (Batch && !Batch->GetInstanceTransform(k, T, /*bWorldSpace*/ true)) continue;
			if (T.GetScale3D().GetAbsMin() <= UE_KINDA_SMALL_NUMBER) continue; // (hidden by shrinking)
			Out.Add({ Mesh, Mesh->GetStaticMesh(), nullptr, T });
			if (!Batch) break;
		}
	}
	for (const FFoliagePlacement& Placement : FoliagePlacements)
	{
		if (Placement.Reference != Reference || Placement.bHidden || !Placement.Species) continue;
		UInstancedSkinnedMeshComponent* const* Source = FoliageByKey.Find({ Placement.Species, Placement.Leaves, uint8(GetFoliageLook(Placement)) });
		Out.Add({ Source ? *Source : nullptr, nullptr, Placement.Species, Placement.World });
	}
}

void ACECellActor::DescribeReference(const FFormKey& Reference, TArray<FString>& Lines) const
{
	for (int32 i = 0; i < PlacedItems.Num(); ++i)
	{
		const FCellRenderList::FItem& Item = PlacedItems[i];
		if (Item.Reference != Reference) continue;
		Lines.Add(FString::Printf(TEXT("%s item %d: %s base %s%s, %d material swaps (set %d)"), *GetName(), i, *Item.MeshPath, *Item.Base.ToString(), Item.bStartsDisabled ? TEXT(" starts disabled") : TEXT(""),
			Item.MaterialSwaps.Num(), ItemSwapSet.IsValidIndex(i) ? ItemSwapSet[i] : -2));
		for (const TPair<TObjectKey<UPrimitiveComponent>, TArray<int32>>& Pair : ComponentItems)
		{
			if (!Pair.Value.Contains(i)) continue;
			const UPrimitiveComponent* C = Pair.Key.ResolveObjectPtr();
			if (!C) continue;
			TSet<FFormKey> Refs;
			for (int32 j : Pair.Value) if (PlacedItems.IsValidIndex(j)) Refs.Add(PlacedItems[j].Reference);
			Lines.Add(FString::Printf(TEXT("  %s %s: %d items of %d references, hidden %d, collision %d"), *C->GetClass()->GetName(), *C->GetName(), Pair.Value.Num(), Refs.Num(),
				C->bHiddenInGame ? 1 : 0, int32(C->GetCollisionEnabled())));
			for (int32 m = 0; m < C->GetNumMaterials(); ++m)
			{
				const UMaterialInterface* M = C->GetMaterial(m);
				Lines.Add(FString::Printf(TEXT("    material %d: %s"), m, M ? *M->GetName() : TEXT("none")));
			}
			if (const UInstancedStaticMeshComponent* Batch = Cast<UInstancedStaticMeshComponent>(C))
			{
				for (int32 k = 0; k < Pair.Value.Num(); ++k)
				{
					FTransform T;
					Batch->GetInstanceTransform(k, T, true);
					const int32 j = Pair.Value[k];
					Lines.Add(FString::Printf(TEXT("    instance %d of %d: %s at %s scale %.2f"), k, Batch->GetInstanceCount(), PlacedItems.IsValidIndex(j) ? *PlacedItems[j].Reference.ToString() : TEXT("?"),
						*T.GetLocation().ToCompactString(), T.GetScale3D().X));
				}
			}
		}
	}
}

FFormKey ACECellActor::ReferenceAt(const FHitResult& Hit) const
{
	const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
	const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
	if (!Items || !Items->IsValidIndex(Instance) || !PlacedItems.IsValidIndex((*Items)[Instance])) return FFormKey();
	return PlacedItems[(*Items)[Instance]].Reference;
}

const FString* ACECellActor::MeshPathAt(const FHitResult& Hit) const
{
	const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
	const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
	if (!Items || !Items->IsValidIndex(Instance) || !PlacedItems.IsValidIndex((*Items)[Instance])) return nullptr;
	return &PlacedItems[(*Items)[Instance]].MeshPath;
}

bool ACECellActor::IsTreeAt(const FHitResult& Hit) const
{
	const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
	const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
	if (!Items || !Items->IsValidIndex(Instance) || !PlacedItems.IsValidIndex((*Items)[Instance])) return false;
	const FCellRenderList::FItem& Item = PlacedItems[(*Items)[Instance]];
	return Item.BaseType == CEData::MakeTag("TREE") || Item.MeshPath.Contains(TEXT("landscape/trees/"));
}

TArray<TPair<FFormKey, FBox>> ACECellActor::FindDoorsNear(const FVector& Point, double Radius) const
{
	TArray<TPair<FFormKey, FBox>> Out;
	for (const FDoorTarget& Door : Doors)
	{
		if (Door.bHasTeleport || Door.AnimatedIndex == INDEX_NONE) continue;
		if (Door.Box.ComputeSquaredDistanceToPoint(Point) <= Radius * Radius) Out.Emplace(Door.Reference, Door.Box);
	}
	return Out;
}

TArray<FBox> ACECellActor::GetDoorBoxes() const
{
	TArray<FBox> Out;
	for (const FDoorTarget& Door : Doors) Out.Add(Door.Box);
	return Out;
}

TArray<FString> ACECellActor::DescribeAnimatedParts(const FFormKey& Reference) const
{
	TArray<FString> Lines;
	for (const FAnimatedInstance& A : Animated)
	{
		if (A.Reference != Reference || !A.Model) continue;
		for (int32 p = 0; p < A.Parts.Num() && p < A.Model->Parts.Num(); ++p)
		{
			const UStaticMeshComponent* C = A.Parts[p];
			if (!C)
			{
				Lines.Add(FString::Printf(TEXT("part %d '%s': nothing drawn"), p, *A.Model->Parts[p].Node));
				continue;
			}
			const FBox Box = C->Bounds.GetBox();
			Lines.Add(FString::Printf(TEXT("part %d '%s': at game %.0f %.0f %.0f, rot %s, bounds z %.0f..%.0f, %s"), p, *A.Model->Parts[p].Node,
				C->GetComponentLocation().X * 0.7, -C->GetComponentLocation().Y * 0.7, C->GetComponentLocation().Z * 0.7, *C->GetComponentRotation().ToString(),
				Box.Min.Z * 0.7, Box.Max.Z * 0.7, C->IsCollisionEnabled() ? TEXT("solid") : TEXT("not solid")));
		}
	}
	return Lines;
}

void ACECellActor::ListItemsNear(const FVector3f& GamePosition, float Radius, const FString& Filter, TArray<FString>& Out) const
{
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.MeshPath.IsEmpty() || (!Filter.IsEmpty() && !Item.MeshPath.Contains(Filter))) continue;
		const FVector3f At = Item.Placement.Position;
		if (FVector2f::Distance(FVector2f(At.X, At.Y), FVector2f(GamePosition.X, GamePosition.Y)) > Radius) continue;
		// The ground under it (what's solid below its origin, itself not counted: it has no collision, or ignores it).
		FString Below = TEXT("-");
		const FVector Top = CEWorld::ToUnrealPosition(At + FVector3f(0.f, 0.f, 200.f));
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CENearRefs), true);
		if (GetWorld() && GetWorld()->LineTraceSingleByChannel(Hit, Top, Top - FVector(0, 0, 2000), ECC_Visibility, Params))
		{
			Below = FString::Printf(TEXT("%.1f (%s)"), Hit.ImpactPoint.Z / CEWorld::UnitsToCm, Hit.GetComponent() ? *Hit.GetComponent()->GetName() : TEXT("?"));
		}
		Out.Add(FString::Printf(TEXT("%s base %s %s at %.1f %.1f %.1f rot %.1f %.1f %.1f scale %.2f%s; solid below at game z %s"), *Item.Reference.ToString(), *Item.Base.ToString(), *Item.MeshPath,
			At.X, At.Y, At.Z, FMath::RadiansToDegrees(Item.Placement.Rotation.X), FMath::RadiansToDegrees(Item.Placement.Rotation.Y), FMath::RadiansToDegrees(Item.Placement.Rotation.Z),
			Item.Placement.Scale, Item.bHasLocal ? TEXT(" (collection part)") : TEXT(""), *Below));
	}
}

FString ACECellActor::Describe(const FHitResult& Hit) const
{
	const TArray<int32>* Items = ComponentItems.Find(Hit.GetComponent());
	if (!Items)
	{
		return Hit.GetComponent() == Landscape ? FString::Printf(TEXT("terrain of cell %s"), *LoadedCell.ToString()) : FString();
	}
	const int32 Instance = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent()) ? Hit.Item : 0;
	if (!Items->IsValidIndex(Instance) || !PlacedItems.IsValidIndex((*Items)[Instance]))
	{
		return FString();
	}
	const FCellRenderList::FItem& Item = PlacedItems[(*Items)[Instance]];
	FString RefPlugin = TEXT("?"), BasePlugin = TEXT("?");
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	if (const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(Error) : nullptr)
	{
		if (const FFormDatabase::FLocation* Where = Data->GetDatabase().Find(Item.Reference)) RefPlugin = Data->GetDatabase().GetPluginName(Where->Plugin).ToString();
		if (const FFormDatabase::FLocation* Where = Data->GetDatabase().Find(Item.Base)) BasePlugin = Data->GetDatabase().GetPluginName(Where->Plugin).ToString();
	}
	FString Type = TEXT("????");
	for (int32 c = 0; c < 4; ++c) Type[c] = TCHAR((Item.BaseType >> (8 * c)) & 0xFF);
	// A moving part (a lift's floor, a hatch): which node of the model.
	FString PartNote;
	for (const FAnimatedInstance& A : Animated)
	{
		const int32 p = A.Parts.IndexOfByKey(Hit.GetComponent());
		if (p != INDEX_NONE && A.Model && A.Model->Parts.IsValidIndex(p)) { PartNote = FString::Printf(TEXT(", moving part %d '%s'"), p, *A.Model->Parts[p].Node); break; }
	}
	return FString::Printf(TEXT("ref %s (last changed by %s) in cell %s, base %s %s (from %s), mesh %s%s, collision %s"), *Item.Reference.ToString(), *RefPlugin,
		*LoadedCell.ToString(), *Type, *Item.Base.ToString(), *BasePlugin, *Item.MeshPath, *PartNote,
		Subsystem ? *Subsystem->GetAssetCache()->DescribeCollision(Item.MeshPath) : TEXT("?"));
}

UStaticMesh* ACECellActor::BuildSplineMesh(UObject* Outer, const TArray<FCellRenderList::FSpline>& Splines, UCEAssetCache& Cache, FCEAssetLoadStats& Stats)
{
	FMeshDescription Description;
	FStaticMeshAttributes Attributes(Description);
	Attributes.Register();
	TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
	TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
	TVertexInstanceAttributesRef<FVector4f> Colors = Attributes.GetVertexInstanceColors();
	TPolygonGroupAttributesRef<FName> SlotNames = Attributes.GetPolygonGroupMaterialSlotNames();
	UVs.SetNumChannels(1);

	TMap<FString, FPolygonGroupID> Groups;
	TArray<FStaticMaterial> StaticMaterials;
	const float SagScale = CVarSplineSag.GetValueOnGameThread();
	const float ThicknessScale = CVarSplineThickness.GetValueOnGameThread();
	for (const FCellRenderList::FSpline& Spline : Splines)
	{
		const FString Key = Spline.Diffuse + TEXT("|") + Spline.Normal;
		FPolygonGroupID* Group = Groups.Find(Key);
		if (!Group)
		{
			const FName Slot(*FString::Printf(TEXT("Wire%d"), Groups.Num()));
			Group = &Groups.Add(Key, Description.CreatePolygonGroup());
			SlotNames[*Group] = Slot;
			StaticMaterials.Emplace(Cache.GetSplineMaterial(Spline.Diffuse, Spline.Normal), Slot);
		}
		// A parabola between the ends, its lowest point Slack x span below the straight line (the game's exact
		// curve isn't documented).
		const FVector A = CEWorld::ToUnrealPosition(Spline.Start);
		const FVector B = CEWorld::ToUnrealPosition(Spline.End);
		const double Span = FVector::Dist(A, B);
		if (Span < 1.0)
		{
			continue;
		}
		const double Sag = Spline.Slack * Span * SagScale;
		const double Radius = FMath::Max(0.3, Spline.Thickness * 0.5 * CEWorld::UnitsToCm * ThicknessScale);
		const int32 Segments = FMath::Clamp(int32(Span / 150.0), 4, 32);
		const int32 Sides = Spline.Type.Slices;
		const double Tiles = Spline.Type.bTilesPerLength ? Spline.Type.Tiles * Span / (100.0 * CEWorld::UnitsToCm) : Spline.Type.Tiles;
		// The record's colour is a stored (gamma) value, as the game's colours are (black wire: 0.255, near black lit):
		// the material multiplies vertex colour as linear.
		const FVector4f Color(FMath::Pow(Spline.Type.Color.R, 2.2f), FMath::Pow(Spline.Type.Color.G, 2.2f), FMath::Pow(Spline.Type.Color.B, 2.2f), 1.f);
		auto Point = [&](double T) { return FMath::Lerp(A, B, T) - FVector(0, 0, 4.0 * Sag * T * (1.0 - T)); };

		TArray<FVertexInstanceID> Ring, PreviousRing;
		for (int32 i = 0; i <= Segments; ++i)
		{
			const double T = double(i) / Segments;
			const FVector P = Point(T);
			const FVector Tangent = (Point(FMath::Min(T + 0.01, 1.0)) - Point(FMath::Max(T - 0.01, 0.0))).GetSafeNormal();
			const FVector Side = FMath::Abs(Tangent.Z) > 0.99 ? FVector::ForwardVector : FVector::CrossProduct(Tangent, FVector::UpVector).GetSafeNormal();
			const FVector Up = FVector::CrossProduct(Side, Tangent);
			Ring.Reset();
			for (int32 k = 0; k <= Sides; ++k)
			{
				const double Angle = 2.0 * PI * k / Sides;
				const FVector Normal = Side * FMath::Cos(Angle) + Up * FMath::Sin(Angle);
				const FVertexID Vertex = Description.CreateVertex();
				Positions[Vertex] = FVector3f(P + Normal * Radius);
				const FVertexInstanceID Instance = Description.CreateVertexInstance(Vertex);
				Normals[Instance] = FVector3f(Normal);
				UVs.Set(Instance, 0, FVector2f(float(k) / Sides, float(T * Tiles)));
				Colors[Instance] = Color;
				Ring.Add(Instance);
			}
			if (i > 0)
			{
				for (int32 k = 0; k < Sides; ++k)
				{
					Description.CreatePolygon(*Group, { PreviousRing[k], Ring[k], Ring[k + 1] });
					Description.CreatePolygon(*Group, { PreviousRing[k], Ring[k + 1], PreviousRing[k + 1] });
				}
			}
			PreviousRing = Ring;
		}
	}
	if (Description.Polygons().Num() == 0)
	{
		return nullptr;
	}
	FStaticMeshOperations::ComputeMikktTangents(Description, true);
	UStaticMesh* Mesh = NewObject<UStaticMesh>(Outer, NAME_None, RF_Transient);
	Mesh->GetStaticMaterials() = MoveTemp(StaticMaterials);
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	Params.bBuildSimpleCollision = false;
	UCEAssetCache::InitUVDensities(*Mesh);
	if (!Mesh->BuildFromMeshDescriptions({ &Description }, Params))
	{
		++Stats.MeshesFailed;
		return nullptr;
	}
	UCEAssetCache::BuildLumenCards(*Mesh, Description, UCEAssetCache::ELumenCards::Bounds);
	return Mesh;
}

void ACECellActor::ApplyImageSpace(FPostProcessSettings& S, const FImageSpace& Space, bool bLumen)
{
	S.bOverride_AutoExposureMethod = S.bOverride_AutoExposureBias = S.bOverride_AutoExposureMinBrightness = S.bOverride_AutoExposureMaxBrightness = true;
	S.bOverride_AutoExposureSpeedUp = S.bOverride_AutoExposureSpeedDown = S.bOverride_HistogramLogMin = S.bOverride_HistogramLogMax = true;
	S.bOverride_ColorSaturation = S.bOverride_ColorContrast = S.bOverride_ColorGain = S.bOverride_SceneColorTint = true;
	S.bOverride_BloomIntensity = S.bOverride_BloomThreshold = true;
	// Eye adaptation: the game aims the average luminance at the image space's middle grey, keeping the
	// exposure multiplier within [ExposureMin, ExposureMax]. Unreal aims at 0.18 and clamps the scene's
	// white point (average / 0.18), so the clamp is the reciprocal of the exposure range.
	const bool bAuto = CVarAutoExposure.GetValueOnGameThread() != 0;
	S.AutoExposureMethod = bAuto ? AEM_Histogram : AEM_Manual;
	S.AutoExposureBias = CVarExposureBias.GetValueOnGameThread()
		+ (bAuto ? FMath::Log2(FMath::Max(Space.MiddleGray, 0.01f) / 0.18f) : 0.f);
	const float ExposureMin = FMath::Max(Space.ExposureMin, 0.01f);
	// Under Lumen a room lit through its windows is far darker than the game's flat ambient made it, darker than the
	// image space lets the eye open up for: a little more room to brighten.
	const float ExposureMax = FMath::Max(Space.ExposureMax, ExposureMin) * (bLumen ? FMath::Exp2(FMath::Clamp(CVarLumenExposureRange.GetValueOnGameThread(), 0.f, 6.f)) : 1.f);
	float WhiteMin = 1.f / ExposureMax, WhiteMax = 1.f / ExposureMin;
	float LogMin = -12.f, LogMax = 4.f;
	static const IConsoleVariable* Extended = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DefaultFeature.AutoExposure.ExtendDefaultLuminanceRange"));
	if (Extended && Extended->GetInt() != 0)
	{
		// Settings are EV100 relative to the sensor's saturation luminance (see PostProcessEyeAdaptation.cpp).
		static const IConsoleVariable* Lens = IConsoleManager::Get().FindConsoleVariable(TEXT("r.EyeAdaptation.LensAttenuation"));
		const float LuminanceMax = 0.78f / FMath::Max(Lens ? Lens->GetFloat() : 0.78f, 0.01f);
		WhiteMin = FMath::Log2(WhiteMin / LuminanceMax);
		WhiteMax = FMath::Log2(WhiteMax / LuminanceMax);
		LogMin -= FMath::Log2(LuminanceMax);
		LogMax -= FMath::Log2(LuminanceMax);
	}
	S.AutoExposureMinBrightness = WhiteMin;
	S.AutoExposureMaxBrightness = WhiteMax;
	S.HistogramLogMin = LogMin;
	S.HistogramLogMax = LogMax;
	S.AutoExposureSpeedUp = S.AutoExposureSpeedDown = FMath::Clamp(Space.EyeAdaptSpeed, 0.5f, 20.f);

	// Grading and bloom.
	S.ColorSaturation = FVector4(1, 1, 1, Space.Saturation);
	S.ColorContrast = FVector4(1, 1, 1, Space.Contrast);
	// (An image space modifier's fade: towards its colour, as much as its amount.)
	const float Kept = 1.f - FMath::Clamp(Space.FadeAmount, 0.f, 1.f);
	S.bOverride_ColorOffset = true;
	S.ColorGain = FVector4(Space.Brightness * Kept * Space.Gain.R, Space.Brightness * Kept * Space.Gain.G, Space.Brightness * Kept * Space.Gain.B, 1);
	S.ColorOffset = FVector4(Space.Fade.R * (1.f - Kept), Space.Fade.G * (1.f - Kept), Space.Fade.B * (1.f - Kept), 0);
	S.SceneColorTint = FMath::Lerp(FLinearColor::White, Space.Tint, FMath::Clamp(Space.TintAmount, 0.f, 1.f));
	S.BloomIntensity = Space.BloomScale;
	S.BloomThreshold = Space.BloomThreshold;

}

bool ACECellActor::HasWaterAt(const FVector& Location) const
{
	constexpr int32 N = FLandData::Size;
	if (!WaterHeightCm.IsSet() || WaterDepths.Num() != N * N)
	{
		return false;
	}
	const FVector3f Game = CEWorld::ToGamePosition(Location);
	const float X = (Game.X - WaterOrigin.X) / FLandData::Spacing;
	const float Y = (Game.Y - WaterOrigin.Y) / FLandData::Spacing;
	if (X < 0.f || Y < 0.f || X > N - 1 || Y > N - 1)
	{
		return false;
	}
	const int32 C = FMath::Min(int32(X), N - 2), R = FMath::Min(int32(Y), N - 2);
	const float U = X - C, V = Y - R;
	const float Depth = FMath::Lerp(FMath::Lerp(WaterDepths[R * N + C], WaterDepths[R * N + C + 1], U),
		FMath::Lerp(WaterDepths[(R + 1) * N + C], WaterDepths[(R + 1) * N + C + 1], U), V);
	return Depth > 0.f;
}

void ACECellActor::SetWaterFrozen(bool bFrozen)
{
	if (bFrozen == bWaterFrozen) return;
	if (bFrozen && GetWorld())
	{
		// Anyone in the water as it freezes ends up on the ice, not in it (the server moves them; clients follow).
		for (TActorIterator<ACharacter> It(GetWorld()); It; ++It)
		{
			ACharacter* Who = *It;
			if (!Who->HasAuthority() || !Who->GetCapsuleComponent()) continue;
			const double Half = Who->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
			const FVector Feet = Who->GetActorLocation() - FVector(0, 0, Half);
			double Surface = 0.0;
			const FWaterType* Type = nullptr;
			if (!FindWaterAt(Feet, Surface, Type)) continue;
			Who->SetActorLocation(FVector(Feet.X, Feet.Y, Surface + Half + 5.0), false, nullptr, ETeleportType::TeleportPhysics);
			UE_LOG(LogCEWorld, Log, TEXT("Ice: %s lifted onto the ice (was %.0f cm under)"), *Who->GetName(), Surface - Feet.Z);
		}
	}
	bWaterFrozen = bFrozen;
	if (bFrozen && !bIceBuilt)
	{
		bIceBuilt = true;
		constexpr double Thickness = 30.0; // cm, below the surface
		auto AddIce = [this](const FTransform& Transform, const FVector& Extent)
		{
			UBoxComponent* Box = NewObject<UBoxComponent>(this);
			Box->SetBoxExtent(Extent, false);
			Box->SetMobility(EComponentMobility::Static);
			Box->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			Box->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Box->SetHiddenInGame(true);
			Box->SetupAttachment(RootComponent);
			Box->SetWorldTransform(Transform);
			Box->RegisterComponent();
			IceBoxes.Add(Box);
		};
		// The cell's water: a box per run of wet quads along each row (the quads the water mesh draws).
		if (WaterHeightCm.IsSet() && WaterDepths.Num() == FLandData::Size * FLandData::Size)
		{
			constexpr int32 N = FLandData::Size;
			const double Z = WaterHeightCm.GetValue() - Thickness * 0.5;
			for (int32 r = 0; r + 1 < N; ++r)
			{
				for (int32 c = 0; c + 1 < N;)
				{
					if (!CEData::IsWaterQuadWet(WaterDepths, r, c, 48.f)) { ++c; continue; }
					int32 End = c;
					while (End + 1 < N - 1 && CEData::IsWaterQuadWet(WaterDepths, r, End + 1, 48.f)) ++End;
					const FVector A = PlacedPosition(FVector3f(WaterOrigin.X + c * FLandData::Spacing, WaterOrigin.Y + r * FLandData::Spacing, 0.f));
					const FVector B = PlacedPosition(FVector3f(WaterOrigin.X + (End + 1) * FLandData::Spacing, WaterOrigin.Y + (r + 1) * FLandData::Spacing, 0.f));
					const FVector Min(FMath::Min(A.X, B.X), FMath::Min(A.Y, B.Y), Z), Max(FMath::Max(A.X, B.X), FMath::Max(A.Y, B.Y), Z);
					AddIce(FTransform((Min + Max) * 0.5), FVector((Max.X - Min.X) * 0.5, (Max.Y - Min.Y) * 0.5, Thickness * 0.5));
					c = End + 1;
				}
			}
		}
		// Placed water (ponds, creeks): a slab under each surface, in its own frame.
		for (const FPlacedWaterSurface& W : PlacedWaterSurfaces)
		{
			const FVector Scale = W.Transform.GetScale3D().GetAbs();
			const double LocalThickness = Thickness / FMath::Max(Scale.Z, 0.01);
			const FVector Centre(W.LocalBox.GetCenter().X, W.LocalBox.GetCenter().Y, W.LocalBox.Max.Z - LocalThickness * 0.5);
			FTransform T = W.Transform;
			T.SetLocation(W.Transform.TransformPosition(Centre));
			AddIce(T, FVector(W.LocalBox.GetExtent().X, W.LocalBox.GetExtent().Y, LocalThickness * 0.5));
		}
		UE_LOG(LogCEWorld, Log, TEXT("Ice: %s frozen over with %d slabs"), *GetName(), IceBoxes.Num());
	}
	for (UBoxComponent* Box : IceBoxes)
	{
		if (Box) Box->SetCollisionEnabled(bFrozen ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
	}
}

bool ACECellActor::FindWaterAt(const FVector& Location, double& OutSurface, const FWaterType*& OutType, double MaxDepth) const
{
	// Frozen: ice, not water (nothing to swim in or under).
	if (bWaterFrozen) return false;
	bool bFound = false;
	if (const TOptional<double> Cell = WaterSurfaceAt(Location); Cell.IsSet() && Location.Z < Cell.GetValue())
	{
		OutSurface = Cell.GetValue();
		OutType = &WaterType;
		bFound = true;
	}
	for (const FPlacedWaterSurface& W : PlacedWaterSurfaces)
	{
		const FVector Local = W.Transform.InverseTransformPosition(Location);
		if (Local.X < W.LocalBox.Min.X || Local.X > W.LocalBox.Max.X || Local.Y < W.LocalBox.Min.Y || Local.Y > W.LocalBox.Max.Y)
		{
			continue;
		}
		const double Surface = W.Transform.TransformPosition(FVector(Local.X, Local.Y, W.LocalBox.Max.Z)).Z;
		// The highest surface above the position wins (a pond over a cell's lower sea level).
		if (Location.Z < Surface && Surface - Location.Z < MaxDepth && (!bFound || Surface > OutSurface))
		{
			OutSurface = Surface;
			OutType = &W.Type;
			bFound = true;
		}
	}
	return bFound;
}

bool ACECellActor::WaterAlong(const FVector& Start, const FVector& Direction, double MaxDistance, double& OutDistance, const FWaterType*& OutType, FFormKey* OutBase) const
{
	if (bWaterFrozen || Direction.Z >= -1e-4) return false; // (only met from above)
	bool bFound = false;
	OutDistance = MaxDistance;
	auto Meet = [&](double SurfaceZ) -> TOptional<double>
	{
		const double T = (SurfaceZ - Start.Z) / Direction.Z;
		return T >= 0.0 && T <= OutDistance ? TOptional<double>(T) : TOptional<double>();
	};
	if (WaterHeightCm.IsSet())
	{
		if (const TOptional<double> T = Meet(WaterHeightCm.GetValue()); T && HasWaterAt(Start + Direction * *T))
		{
			OutDistance = *T;
			OutType = &WaterType;
			if (OutBase) *OutBase = FFormKey();
			bFound = true;
		}
	}
	for (const FPlacedWaterSurface& W : PlacedWaterSurfaces)
	{
		const FVector LocalStart = W.Transform.InverseTransformPosition(Start);
		const FVector LocalDir = W.Transform.InverseTransformVector(Direction);
		if (LocalDir.Z >= -1e-6) continue;
		const double LocalT = (W.LocalBox.Max.Z - LocalStart.Z) / LocalDir.Z;
		if (LocalT < 0.0) continue;
		const FVector LocalHit = LocalStart + LocalDir * LocalT;
		if (LocalHit.X < W.LocalBox.Min.X || LocalHit.X > W.LocalBox.Max.X || LocalHit.Y < W.LocalBox.Min.Y || LocalHit.Y > W.LocalBox.Max.Y) continue;
		const double T = FVector::Dist(Start, W.Transform.TransformPosition(LocalHit));
		if (T > OutDistance) continue;
		OutDistance = T;
		OutType = &W.Type;
		if (OutBase) *OutBase = W.Base;
		bFound = true;
	}
	return bFound;
}

FFormKey ACECellActor::ReferenceAlong(const FVector& From, const FVector& Direction, double MaxDistance, TFunctionRef<bool(const FFormKey& Reference, const FFormKey& Base)> Accept, double& Along) const
{
	const UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	FFormKey Best;
	Along = MaxDistance;
	if (!Cache || !Bounds.IsValid || FMath::LineBoxIntersection(Bounds.ExpandBy(100.0), From, From + Direction * MaxDistance, Direction * MaxDistance) == false) return Best;
	TSet<FFormKey> Refused;
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.bHasLocal || Item.MeshPath.IsEmpty() || Refused.Contains(Item.Reference)) continue;
		const FTransform World = PlacedTransform(Item.Placement);
		if (FVector::DistSquared(World.GetLocation(), From) > FMath::Square(MaxDistance + 2000.0)) continue;
		// (Not what's disabled: a mod's stand-in in its place is what's there.)
		if (!Accept(Item.Reference, Item.Base) || (Scripts && Scripts->IsDisabled(Item.Reference))) { Refused.Add(Item.Reference); continue; }
		const UStaticMesh* Mesh = Cache->FindMesh(Item.MeshPath);
		if (!Mesh) continue;
		// In the model's own space: its bounds against the ray brought there.
		const FBox Local = Mesh->GetBounds().GetBox();
		const FVector A = World.InverseTransformPosition(From), B = World.InverseTransformPosition(From + Direction * Along);
		FVector Hit, Normal;
		float Time = 0.f;
		if (!FMath::LineExtentBoxIntersection(Local, A, B, FVector::ZeroVector, Hit, Normal, Time)) continue;
		Along *= Time;
		Best = Item.Reference;
	}
	return Best;
}

bool ACECellActor::FindReference(const FFormKey& Reference, FTransform& OutTransform, FFormKey* OutBase, uint32* OutType) const
{
	auto Found = [&](const FFormKey& Base, uint32 Type, const FPlacement& Placement)
	{
		OutTransform = PlacedTransform(Placement);
		if (OutBase) *OutBase = Base;
		if (OutType) *OutType = Type;
		return true;
	};
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.Reference == Reference && !Item.bHasLocal) return Found(Item.Base, Item.BaseType, Item.Placement);
	}
	for (const FCellRenderList::FMarker& Marker : PlacedMarkers)
	{
		if (Marker.Reference == Reference) return Found(Marker.Base, Marker.BaseType, Marker.Placement);
	}
	for (const FCellRenderList::FActor& Actor : PlacedActors)
	{
		if (Actor.Reference == Reference) return Found(Actor.Base, CEData::MakeTag("NPC_"), Actor.Placement);
	}
	return false;
}

TArray<ACECellActor::FUsable> ACECellActor::FindUsables(const FVector& Near, double Radius) const
{
	TArray<FUsable> Out;
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	auto Consider = [&](const FFormKey& Reference, const FFormKey& Base, uint32 Type, const FPlacement& Placement)
	{
		if (Type != CEData::MakeTag("FURN") && Type != CEData::MakeTag("IDLM")) return;
		const FTransform Transform = PlacedTransform(Placement);
		if (FVector::DistSquared(Transform.GetLocation(), Near) > Radius * Radius) return;
		if (Type == CEData::MakeTag("FURN") && Scripts && Scripts->IsActivationBlocked(Reference)) return;
		Out.Add({ Reference, Base, Type, Transform });
	};
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (!Item.bHasLocal) Consider(Item.Reference, Item.Base, Item.BaseType, Item.Placement);
	}
	for (const FCellRenderList::FMarker& Marker : PlacedMarkers) Consider(Marker.Reference, Marker.Base, Marker.BaseType, Marker.Placement);
	return Out;
}


TArray<ACECellActor::FUsable> ACECellActor::FindPlacedOfType(const FVector& Near, double Radius, uint32 BaseType) const
{
	TArray<FUsable> Out;
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.BaseType != BaseType || Item.bHasLocal) continue;
		const FTransform Transform = PlacedTransform(Item.Placement);
		if (FVector::DistSquared(Transform.GetLocation(), Near) > Radius * Radius) continue;
		// Taken (picked up references are disabled), or kept from being used.
		if (Scripts && (Scripts->IsDisabled(Item.Reference) || Scripts->IsActivationBlocked(Item.Reference))) continue;
		Out.Add({ Item.Reference, Item.Base, Item.BaseType, Transform });
	}
	return Out;
}

const TArray<ACECellActor::FFlammable>& ACECellActor::GetFlammables(const FString& Keywords)
{
	if (bFlammablesBuilt && FlammableKeywords == Keywords)
	{
		return Flammables;
	}
	bFlammablesBuilt = true;
	FlammableKeywords = Keywords;
	Flammables = FindPlacedByModel(Keywords);
	return Flammables;
}

TArray<ACECellActor::FFlammable> ACECellActor::FindPlacedByModel(const FString& Keywords) const
{
	TArray<FFlammable> Out;
	TArray<FString> Include, Exclude;
	{
		TArray<FString> Words;
		Keywords.ParseIntoArray(Words, TEXT(","));
		for (FString& Word : Words)
		{
			Word.TrimStartAndEndInline();
			if (Word.StartsWith(TEXT("-"))) Exclude.Add(Word.Mid(1));
			else if (!Word.IsEmpty()) Include.Add(Word);
		}
	}
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	if (!Cache || Include.IsEmpty())
	{
		return Out;
	}
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.MeshPath.IsEmpty()) continue;
		const FString File = FPaths::GetBaseFilename(Item.MeshPath).ToLower();
		const bool bMatch = Include.ContainsByPredicate([&](const FString& W) { return File.Contains(W); })
			&& !Exclude.ContainsByPredicate([&](const FString& W) { return File.Contains(W); });
		if (!bMatch) continue;
		const UStaticMesh* Mesh = Cache->FindMesh(Item.MeshPath);
		if (!Mesh) continue;
		FTransform World = PlacedTransform(Item.Placement);
		if (Item.bHasLocal)
		{
			World = CEWorld::ToUnrealTransform(Item.Local) * World;
		}
		if (World.ContainsNaN()) continue;
		Out.Add({ Item.Reference, Mesh->GetBounds().GetBox().TransformBy(World) });
	}
	return Out;
}

TArray<ACECellActor::FPlacedObject> ACECellActor::GetPlacedObjects() const
{
	TArray<FPlacedObject> Out;
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	if (!Cache) return Out;
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.bHasLocal || Item.MeshPath.IsEmpty() || Item.Reference.IsNull()) continue;
		const UStaticMesh* Mesh = Cache->FindMesh(Item.MeshPath);
		if (!Mesh) continue;
		FPlacedObject& O = Out.AddDefaulted_GetRef();
		O.Reference = Item.Reference;
		O.Base = Item.Base;
		O.BaseType = Item.BaseType;
		O.World = PlacedTransform(Item.Placement);
		O.Box = Mesh->GetBounds().GetBox().TransformBy(O.World);
		O.MeshPath = Item.MeshPath;
	}
	return Out;
}

bool ACECellActor::GetPlacedObject(const FFormKey& Reference, FPlacedObject& Out) const
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.Reference != Reference || Item.bHasLocal) continue;
		Out.Reference = Item.Reference;
		Out.Base = Item.Base;
		Out.BaseType = Item.BaseType;
		Out.World = PlacedTransform(Item.Placement);
		const UStaticMesh* Mesh = Cache && !Item.MeshPath.IsEmpty() ? Cache->FindMesh(Item.MeshPath) : nullptr;
		Out.Box = Mesh ? Mesh->GetBounds().GetBox().TransformBy(Out.World) : FBox(Out.World.GetLocation() - FVector(30), Out.World.GetLocation() + FVector(30));
		Out.MeshPath = Item.MeshPath;
		return true;
	}
	return false;
}

void ACECellActor::SetReferenceModel(const FFormKey& Reference, const FString& Model, bool bRestore)
{
	if (TWeakObjectPtr<UStaticMeshComponent> Was; ReplacedModels.RemoveAndCopyValue(Reference, Was) && Was.IsValid())
	{
		ComponentItems.Remove(Was.Get());
		Was->DestroyComponent();
	}
	if (bRestore)
	{
		ShowReferences({ { Reference, true } });
		return;
	}
	FPlacedObject Placed;
	if (!GetPlacedObject(Reference, Placed)) return;
	ShowReferences({ { Reference, false } });
	if (Model.IsEmpty()) return;
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	if (!Cache) return;
	UStaticMesh* Mesh = Cache->FindMesh(Model);
	if (!Mesh)
	{
		FCEAssetLoadStats Stats;
		Cache->LoadMeshes({ Model }, Stats);
		Mesh = Cache->FindMesh(Model);
	}
	if (!Mesh) { UE_LOG(LogCEWorld, Warning, TEXT("Destruction: %s's model %s didn't load"), *Reference.ToString(), *Model); return; }
	UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
	C->SetStaticMesh(Mesh);
	C->SetMobility(EComponentMobility::Movable);
	if (UCEAssetCache::HasCollision(Mesh) || UCEAssetCache::HasSimpleCollision(Mesh)) C->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
	else C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	C->SetupAttachment(RootComponent);
	C->SetWorldTransform(Placed.World);
	C->RegisterComponent();
	// (Hits on it are hits on the reference.)
	const int32 ItemIndex = PlacedItems.IndexOfByPredicate([&](const FCellRenderList::FItem& I) { return I.Reference == Reference && !I.bHasLocal; });
	if (ItemIndex != INDEX_NONE) ComponentItems.FindOrAdd(C).Add(ItemIndex);
	ReplacedModels.Add(Reference, C);
}

void ACECellActor::SetObjectLooks(const TMap<FFormKey, FObjectLook>& Looks)
{
	TArray<FFormKey> Gone;
	for (const TPair<FFormKey, FObjectLook>& A : AppliedLooks) if (!Looks.Contains(A.Key)) Gone.Add(A.Key);
	for (const FFormKey& R : Gone)
	{
		if (!InPlaceLooks.Contains(R)) { ClearLook(R); continue; }
		ApplyLookInPlace(R, nullptr, ServerSeconds(), true);
		AppliedLooks.Remove(R);
		InPlaceLooks.Remove(R);
	}
	for (const TPair<FFormKey, FObjectLook>& L : Looks)
	{
		const FObjectLook* Have = AppliedLooks.Find(L.Key);
		if (Have && *Have == L.Value) continue;
		// Animated models and loose clutter: their own components take the look.
		if (InPlaceLooks.Contains(L.Key) || Animated.ContainsByPredicate([&](const FAnimatedInstance& I) { return I.Reference == L.Key; })
			|| LooseBodies.ContainsByPredicate([&](const FLooseBody& B) { return B.Reference == L.Key; }))
		{
			const bool bDrawing = !Have || !Have->SameDrawing(L.Value);
			AppliedLooks.Add(L.Key, L.Value);
			ApplyLookInPlace(L.Key, &L.Value, ServerSeconds(), bDrawing);
			continue;
		}
		// Moved (or gliding) elsewhere, drawn the same: its stand-ins just move.
		if (Have && Have->SameDrawing(L.Value) && Have->bPlaced && LookStandIns.Contains(L.Key))
		{
			AppliedLooks.Add(L.Key, L.Value);
			PlaceLook(L.Key, L.Value, ServerSeconds());
			continue;
		}
		// Only references drawn here as plain meshes (not animated, not loose clutter, not a destruction stand-in).
		if (!Have)
		{
			if (!PlacedItems.ContainsByPredicate([&](const FCellRenderList::FItem& I) { return I.Reference == L.Key && !I.bIsLight && !I.MeshPath.IsEmpty(); })) continue;
			if (Animated.ContainsByPredicate([&](const FAnimatedInstance& I) { return I.Reference == L.Key; })) continue;
			if (LooseBodies.ContainsByPredicate([&](const FLooseBody& B) { return B.Reference == L.Key; })) continue;
			if (ReplacedModels.Contains(L.Key)) continue;
		}
		BuildLook(L.Key, L.Value);
	}
}

void ACECellActor::ClearLook(const FFormKey& Reference)
{
	AppliedLooks.Remove(Reference);
	TArray<TWeakObjectPtr<UStaticMeshComponent>> Was;
	if (!LookStandIns.RemoveAndCopyValue(Reference, Was)) return;
	for (const TWeakObjectPtr<UStaticMeshComponent>& C : Was)
	{
		if (!C.IsValid()) continue;
		StandInComponents.Remove(C.Get());
		ComponentItems.Remove(C.Get());
		C->DestroyComponent();
	}
	// Its placed copy back (if it's enabled).
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ShowReferences({ { Reference, !(Scripts && Scripts->IsDisabled(Reference)) } });
}

void ACECellActor::BuildLook(const FFormKey& Reference, const FObjectLook& Look)
{
	if (LookStandIns.Contains(Reference)) ClearLook(Reference);
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	if (!Cache) return;
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const bool bEnabled = !(Scripts && Scripts->IsDisabled(Reference));
	TArray<TWeakObjectPtr<UStaticMeshComponent>>& Made = LookStandIns.Add(Reference);
	AppliedLooks.Add(Reference, Look);
	for (int32 ItemIndex = 0; ItemIndex < PlacedItems.Num(); ++ItemIndex)
	{
		const FCellRenderList::FItem& Item = PlacedItems[ItemIndex];
		if (Item.Reference != Reference || Item.bIsLight || Item.MeshPath.IsEmpty()) continue;
		UStaticMesh* Mesh = Cache->FindMesh(Item.MeshPath);
		if (!Mesh)
		{
			FCEAssetLoadStats Stats;
			Cache->LoadMeshes({ Item.MeshPath }, Stats);
			Mesh = Cache->FindMesh(Item.MeshPath);
		}
		if (!Mesh) continue; // (markers: not drawn)
		FTransform World = PlacedTransform(Look.bPlaced ? Look.At(ServerSeconds()) : Item.Placement);
		if (Item.bHasLocal) World = CEWorld::ToUnrealTransform(Item.Local) * World;
		UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
		C->SetStaticMesh(Mesh);
		C->SetMobility(EComponentMobility::Movable);
		if (UCEAssetCache::HasCollision(Mesh) || UCEAssetCache::HasSimpleCollision(Mesh)) C->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		else C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetupAttachment(RootComponent);
		C->SetWorldTransform(World);
		// Its own swaps (its model's, its reference's), under any a script set.
		TMap<FString, FString> Swaps = ItemSwapSet.IsValidIndex(ItemIndex) && ItemSwapSets.IsValidIndex(ItemSwapSet[ItemIndex]) ? ItemSwapSets[ItemSwapSet[ItemIndex]] : TMap<FString, FString>();
		Swaps.Append(Look.MaterialSwaps);
		if (Swaps.Num()) Cache->ApplyMaterialSwaps(*C, Swaps);
		C->SetHiddenInGame(!bEnabled);
		C->RegisterComponent();
		ComponentItems.FindOrAdd(C).Add(ItemIndex); // (hits on it are hits on the reference)
		StandInComponents.Add(C);
		Made.Add(C);
	}
	if (Made.IsEmpty())
	{
		LookStandIns.Remove(Reference); // (nothing drawn of it: a marker)
		return;
	}
	// Its placed copy hidden (the stand-ins are it now).
	ShowReferences({ { Reference, false } });
	if (bEnabled) ShowReferences({ { Reference, true } }); // (stand-ins shown, the placed copy kept hidden)
	UE_LOG(LogCEWorld, Log, TEXT("Object %s drawn as scripts left it (%d parts%s%s)"), *Reference.ToString(), Made.Num(),
		Look.bPlaced ? *FString::Printf(TEXT(", moved, scale %.2f"), Look.Placement.Scale) : TEXT(""), Look.MaterialSwaps.Num() ? TEXT(", material swap") : TEXT(""));
}

FPlacement ACECellActor::FObjectLook::At(double ServerSeconds) const
{
	if (!bGliding || GlideSeconds <= 0.f) return Placement;
	return CEWorld::GlidePlacement(From, Placement, float((ServerSeconds - GlideStart) / GlideSeconds));
}

double ACECellActor::ServerSeconds() const
{
	const UWorld* World = GetWorld();
	const AGameStateBase* GameState = World ? World->GetGameState() : nullptr;
	return GameState ? GameState->GetServerWorldTimeSeconds() : World ? World->GetTimeSeconds() : 0.0;
}

void ACECellActor::PlaceLook(const FFormKey& Reference, const FObjectLook& Look, double Seconds)
{
	if (InPlaceLooks.Contains(Reference)) { ApplyLookInPlace(Reference, &Look, Seconds, false); return; }
	const TArray<TWeakObjectPtr<UStaticMeshComponent>>* Made = LookStandIns.Find(Reference);
	if (!Made || !Look.bPlaced) return;
	const FTransform Where = PlacedTransform(Look.At(Seconds));
	for (const TWeakObjectPtr<UStaticMeshComponent>& C : *Made)
	{
		if (!C.IsValid()) continue;
		FTransform World = Where;
		if (const TArray<int32>* Items = ComponentItems.Find(C.Get()); Items && Items->Num() && PlacedItems.IsValidIndex((*Items)[0]))
		{
			const FCellRenderList::FItem& Item = PlacedItems[(*Items)[0]];
			if (Item.bHasLocal) World = CEWorld::ToUnrealTransform(Item.Local) * Where;
		}
		C->SetWorldTransform(World);
	}
}

void ACECellActor::ApplyLookInPlace(const FFormKey& Reference, const FObjectLook* Look, double Seconds, bool bDrawing)
{
	FAnimatedInstance* Anim = Animated.FindByPredicate([&](const FAnimatedInstance& I) { return I.Reference == Reference; });
	FLooseBody* Loose = Anim ? nullptr : LooseBodies.FindByPredicate([&](const FLooseBody& B) { return B.Reference == Reference; });
	UStaticMeshComponent* Body = Loose ? Loose->Component.Get() : nullptr;
	if (!Anim && !Body) return;
	const FTransform* First = InPlaceLooks.Find(Reference);
	if (!First) First = &InPlaceLooks.Add(Reference, Anim ? Anim->World : Loose->Placed);
	const FTransform Was = *First;
	// Where the look puts it: its own frame kept relative to its placement (a model's parts sit off the reference).
	const int32 ItemIndex = PlacedItems.IndexOfByPredicate([&](const FCellRenderList::FItem& I) { return I.Reference == Reference && !I.bHasLocal; });
	FTransform Want = Was;
	if (Look && Look->bPlaced)
	{
		const FTransform To = PlacedTransform(Look->At(Seconds));
		Want = ItemIndex != INDEX_NONE ? Was.GetRelativeTransform(PlacedTransform(PlacedItems[ItemIndex].Placement)) * To : To;
	}
	// Its own swaps (its model's, its reference's), under any a script set.
	TArray<UStaticMeshComponent*> Parts;
	if (Anim) { for (UStaticMeshComponent* P : Anim->Parts) if (P) Parts.Add(P); }
	else Parts.Add(Body);
	// (Materials only touched when a script's swap comes or goes.)
	const bool bSwapNow = Look && Look->MaterialSwaps.Num() > 0;
	if (bDrawing && (bSwapNow || InPlaceSwapped.Contains(Reference)))
	{
		if (bSwapNow) InPlaceSwapped.Add(Reference);
		else InPlaceSwapped.Remove(Reference);
		UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
		TMap<FString, FString> Swaps = ItemIndex != INDEX_NONE && ItemSwapSet.IsValidIndex(ItemIndex) && ItemSwapSets.IsValidIndex(ItemSwapSet[ItemIndex]) ? ItemSwapSets[ItemSwapSet[ItemIndex]] : TMap<FString, FString>();
		if (Look) Swaps.Append(Look->MaterialSwaps);
		for (UStaticMeshComponent* P : Parts)
		{
			P->EmptyOverrideMaterials();
			if (Cache && Swaps.Num()) Cache->ApplyMaterialSwaps(*P, Swaps);
		}
	}
	if (bDrawing) UE_LOG(LogCEWorld, Log, TEXT("Object %s (%s) drawn as scripts left it%s%s"), *Reference.ToString(), Anim ? TEXT("animated") : TEXT("loose"),
		Look && Look->bPlaced ? *FString::Printf(TEXT(", moved, scale %.2f"), Look->Placement.Scale) : TEXT(""), Look && Look->MaterialSwaps.Num() ? TEXT(", material swap") : TEXT(""));
	if (Anim)
	{
		const bool bMoved = !Anim->World.Equals(Want, 0.01);
		Anim->World = Want;
		PoseAnimated(*Anim);
		if (bMoved && Anim->bPhysics) RestartPhysics(*Anim);
	}
	else if (GetWorld()->GetNetMode() != NM_Client)
	{
		// Here (the host) it's simulated; clients follow where it is from here, at its size. Only a new place moves it
		// (from its record's, or where scripts last put it), put there still: a new size or swap alone leaves it where
		// physics has it, at that size. A move undone puts it back.
		const FPlacement Record = ItemIndex != INDEX_NONE ? PlacedItems[ItemIndex].Placement : FPlacement();
		const FPlacement* Last = InPlaceMovedTo.Find(Reference);
		const FPlacement From = Last ? *Last : Record;
		bool bMove = false;
		if (Look && Look->bPlaced)
		{
			const FPlacement To = Look->At(Seconds);
			bMove = !To.Position.Equals(From.Position, 0.5f) || !To.Rotation.Equals(From.Rotation, 0.001f);
			if (bMove) InPlaceMovedTo.Add(Reference, To);
		}
		else if (!Look && Last)
		{
			bMove = true;
			InPlaceMovedTo.Remove(Reference);
		}
		Body->SetWorldScale3D(Want.GetScale3D());
		if (!bMove) return;
		Body->SetWorldTransform(Want, false, nullptr, ETeleportType::TeleportPhysics);
		if (Body->IsSimulatingPhysics())
		{
			Body->SetPhysicsLinearVelocity(FVector::ZeroVector);
			Body->SetPhysicsAngularVelocityInRadians(FVector::ZeroVector);
		}
	}
	else Body->SetWorldScale3D(Want.GetScale3D());
}

void ACECellActor::TickLooks()
{
	double Seconds = -1.0;
	for (TPair<FFormKey, FObjectLook>& L : AppliedLooks)
	{
		if (!L.Value.bGliding) continue;
		if (Seconds < 0.0) Seconds = ServerSeconds();
		PlaceLook(L.Key, L.Value, Seconds);
		if (Seconds >= L.Value.GlideStart + L.Value.GlideSeconds) L.Value.bGliding = false; // (there: still until it's told otherwise)
	}
}

FFormKey ACECellActor::GetPlainObjectReference(int32 Index) const
{
	for (const FCellRenderList::FItem& I : PlacedItems)
	{
		if (I.Reference.IsNull() || I.bIsLight || I.MeshPath.IsEmpty() || I.bHasLocal || I.bStartsDisabled || I.MeshPath.Contains(TEXT("marker"))) continue;
		if (Animated.ContainsByPredicate([&](const FAnimatedInstance& A) { return A.Reference == I.Reference; })) continue;
		if (LooseBodies.ContainsByPredicate([&](const FLooseBody& B) { return B.Reference == I.Reference; })) continue;
		if (Index-- == 0) return I.Reference;
	}
	return FFormKey();
}

FFormKey ACECellActor::GetAnimatedReference(int32 Index) const
{
	for (const FAnimatedInstance& A : Animated)
	{
		if (A.Reference.IsNull() || A.bPhysics || !A.Parts.ContainsByPredicate([](const UStaticMeshComponent* P) { return P != nullptr; })) continue;
		if (Index-- == 0) return A.Reference;
	}
	return FFormKey();
}

bool ACECellActor::GetAnimatedFrame(const FFormKey& Reference, FTransform& Out) const
{
	const FAnimatedInstance* A = Animated.FindByPredicate([&](const FAnimatedInstance& I) { return I.Reference == Reference; });
	if (A) Out = A->World;
	return A != nullptr;
}

void ACECellActor::GetLookComponents(const FFormKey& Reference, TArray<UStaticMeshComponent*>& Out) const
{
	if (const TArray<TWeakObjectPtr<UStaticMeshComponent>>* Made = LookStandIns.Find(Reference))
	{
		for (const TWeakObjectPtr<UStaticMeshComponent>& C : *Made) if (C.IsValid()) Out.Add(C.Get());
	}
}

void ACECellActor::AddReferenceComponent(UPrimitiveComponent* Component, const FFormKey& Reference)
{
	const int32 ItemIndex = PlacedItems.IndexOfByPredicate([&](const FCellRenderList::FItem& I) { return I.Reference == Reference && !I.bHasLocal; });
	if (Component && ItemIndex != INDEX_NONE) ComponentItems.FindOrAdd(Component).Add(ItemIndex);
}

TArray<FString> ACECellActor::FindWalkThrough(const FVector& Near, double Radius) const
{
	TArray<FString> Out;
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	if (!Cache || !GetWorld()) return Out;
	TSet<FString> Seen;
	for (const FCellRenderList::FItem& Item : PlacedItems)
	{
		if (Item.MeshPath.IsEmpty()) continue;
		const UStaticMesh* Mesh = Cache->FindMesh(Item.MeshPath);
		if (!Mesh) continue;
		FTransform World = PlacedTransform(Item.Placement);
		if (Item.bHasLocal) World = CEWorld::ToUnrealTransform(Item.Local) * World;
		if (World.ContainsNaN()) continue;
		const FBox Box = Mesh->GetBounds().GetBox().TransformBy(World);
		const FVector Size = Box.GetSize();
		if (FVector::Dist2D(Box.GetCenter(), Near) > Radius || Size.Z < 50.0 || Size.Z > 600.0 || FMath::Max(Size.X, Size.Y) < 30.0 || FMath::Max(Size.X, Size.Y) > 600.0) continue;
		// A thin capsule swept level through the middle at knee-to-waist height, from one side to the other.
		const FVector Center = Box.GetCenter();
		const double Z = FMath::Clamp(Box.Min.Z + 50.0, Box.Min.Z + 20.0, Center.Z);
		const double Reach = FVector2D(Size.X, Size.Y).Size() * 0.5 + 60.0;
		bool bBlocked = false;
		FString Hits;
		for (int32 d = 0; d < 4 && !bBlocked; ++d)
		{
			const FVector Dir = FRotator(0, d * 45.0, 0).Vector();
			const FVector From(Center.X - Dir.X * Reach, Center.Y - Dir.Y * Reach, Z), To(Center.X + Dir.X * Reach, Center.Y + Dir.Y * Reach, Z);
			TArray<FHitResult> HitList;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWalkThrough), true);
			GetWorld()->SweepMultiByChannel(HitList, From, To, FQuat::Identity, ECC_Pawn, FCollisionShape::MakeCapsule(5.f, 20.f), Params);
			for (const FHitResult& H : HitList)
			{
				const UPrimitiveComponent* C = H.GetComponent();
				if (H.bBlockingHit && C && C->Bounds.GetBox().Intersect(Box.ExpandBy(5.0)) && FVector::Dist2D(H.ImpactPoint, Center) < Reach - 30.0) { bBlocked = true; break; }
			}
		}
		if (bBlocked) continue;
		FString Key = Item.MeshPath;
		if (Seen.Contains(Key)) continue;
		Seen.Add(Key);
		const bool bFree = Cache->FindFreeBody(Item.MeshPath) != nullptr;
		const FString Note = Cache->DescribeCollision(Item.MeshPath);
		FString Shape = TEXT("no body setup");
		if (const UBodySetup* Setup = const_cast<UStaticMesh*>(Mesh)->GetBodySetup())
		{
			const FBox Agg = Setup->AggGeom.CalcAABB(FTransform::Identity);
			Shape = FString::Printf(TEXT("%d convex, %d box, %d sphere, %d capsule, complex %s; simple bounds %s vs mesh %s"), Setup->AggGeom.ConvexElems.Num(), Setup->AggGeom.BoxElems.Num(),
				Setup->AggGeom.SphereElems.Num(), Setup->AggGeom.SphylElems.Num(), *FString::FromInt(int32(Setup->CollisionTraceFlag)),
				Agg.IsValid ? *Agg.ToString() : TEXT("-"), *Mesh->GetBounds().GetBox().ToString());
		}
		// What collision the drawn component has.
		FString Comp = TEXT("component ?");
		for (const UActorComponent* AC : GetComponents())
		{
			const UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(AC);
			if (SMC && SMC->GetStaticMesh() == Mesh)
			{
				Comp = FString::Printf(TEXT("component %s %s pawn=%d"), *SMC->GetCollisionProfileName().ToString(), *UEnum::GetValueAsString(SMC->GetCollisionEnabled()),
					int32(SMC->GetCollisionResponseToChannel(ECC_Pawn)));
				break;
			}
		}
		Out.Add(FString::Printf(TEXT("%s (%s %s, %.0fx%.0fx%.0f cm%s): %s; %s; %s"), *Item.MeshPath, *CEData::TagToString(Item.BaseType), *Item.Reference.ToString(),
			Size.X, Size.Y, Size.Z, bFree ? TEXT(", loose body") : TEXT(""), *Note, *Shape, *Comp));
	}
	return Out;
}

void ACECellActor::AddTriggerVolume(const FFormKey& Reference, const FPlacement& Placement, const FVector3f& Extents)
{
	AddTriggerBox(Reference, PlacedTransform(Placement), FVector(Extents) * CEWorld::UnitsToCm);
}

void ACECellActor::AddTriggerBox(const FFormKey& Reference, const FTransform& World, const FVector& HalfExtentsCm)
{
	if (World.ContainsNaN() || HalfExtentsCm.GetMin() <= 0.0) return;
	UBoxComponent* Box = NewObject<UBoxComponent>(this);
	Box->SetBoxExtent(HalfExtentsCm, false);
	Box->SetMobility(EComponentMobility::Static);
	Box->SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
	Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	Box->SetCollisionObjectType(TriggerChannel);
	Box->SetCollisionResponseToAllChannels(ECR_Ignore);
	Box->SetCollisionResponseToChannel(ECC_Pawn, ECR_Overlap);
	Box->SetGenerateOverlapEvents(true);
	Box->SetHiddenInGame(true);
	Box->SetupAttachment(RootComponent);
	Box->SetWorldTransform(World);
	Box->OnComponentBeginOverlap.AddDynamic(this, &ACECellActor::OnTriggerBeginOverlap);
	Box->OnComponentEndOverlap.AddDynamic(this, &ACECellActor::OnTriggerEndOverlap);
	Box->RegisterComponent();
	TriggerReferences.Add(Box, Reference);
}

void ACECellActor::MoveTriggerVolume(const FFormKey& Reference, const FPlacement& Placement, const FVector3f& Extents)
{
	for (const TPair<TObjectKey<UPrimitiveComponent>, FFormKey>& Pair : TriggerReferences)
	{
		UPrimitiveComponent* Box = Pair.Key.ResolveObjectPtr();
		if (Pair.Value == Reference && Box)
		{
			Box->SetMobility(EComponentMobility::Movable);
			Box->SetWorldTransform(PlacedTransform(Placement));
			return;
		}
	}
	AddTriggerVolume(Reference, Placement, Extents);
}

namespace
{
	/** The reference a character stands for in scripts: the player's for a player-controlled one, else its own. */
	FFormKey TriggerActorReference(const AActor* Other)
	{
		const APawn* Pawn = Cast<APawn>(Other);
		if (!Pawn) return FFormKey();
		// (A player's is theirs: PlayerRef for the host.)
		const UCEScriptSubsystem* Scripts = Pawn->GetWorld() ? Pawn->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		const FFormKey Ref = Scripts && Scripts->ReferenceOfActor ? Scripts->ReferenceOfActor(Pawn) : FFormKey();
		return Ref.IsNull() && Pawn->IsPlayerControlled() ? UCEScriptSubsystem::PlayerReference() : Ref;
	}
}

void ACECellActor::OnTriggerBeginOverlap(UPrimitiveComponent* Component, AActor* Other, UPrimitiveComponent*, int32, bool, const FHitResult&)
{
	const FFormKey* Reference = TriggerReferences.Find(Component);
	const FFormKey Actor = TriggerActorReference(Other);
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Reference && !Actor.IsNull() && Scripts && HasAuthority()) Scripts->OnTriggerEnter(*Reference, Actor);
}

void ACECellActor::OnTriggerEndOverlap(UPrimitiveComponent* Component, AActor* Other, UPrimitiveComponent*, int32)
{
	const FFormKey* Reference = TriggerReferences.Find(Component);
	const FFormKey Actor = TriggerActorReference(Other);
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Reference && !Actor.IsNull() && Scripts && HasAuthority()) Scripts->OnTriggerLeave(*Reference, Actor);
}

bool ACECellActor::GetDoorTeleport(const FFormKey& Door, FFormKey& OutTeleportDoor, FPlacement& OutArrival) const
{
	const FDoorTarget* Target = Doors.FindByPredicate([&](const FDoorTarget& T) { return T.Reference == Door; });
	if (!Target || !Target->bHasTeleport) return false;
	OutTeleportDoor = Target->TeleportDoor;
	OutArrival = Target->TeleportPlacement;
	return true;
}

void ACECellActor::OnAutoDoorOverlap(UPrimitiveComponent* Component, AActor* Other, UPrimitiveComponent*, int32, bool, const FHitResult&)
{
	const int32* Index = AutoDoorVolumes.Find(Component);
	const APawn* Pawn = Cast<APawn>(Other);
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Index || !Doors.IsValidIndex(*Index) || !Pawn || !Pawn->IsPlayerControlled() || !Scripts || !Scripts->TravelThrough || !HasAuthority()) return;
	const FDoorTarget& Door = Doors[*Index];
	if (Scripts->IsDisabled(Door.Reference)) return;
	UE_LOG(LogCEWorld, Log, TEXT("Automatic load door %s: through to %s"), *Door.Reference.ToString(), *Door.TeleportDoor.ToString());
	Scripts->TravelThrough(Door.Reference, Door.TeleportDoor, Door.TeleportPlacement);
}

uint32 ACECellActor::StableReferenceHash(const FFormKey& Reference)
{
	uint32 H = FCrc::StrCrc32(*Reference.Plugin.ToString().ToLower());
	H = HashCombine(H, Reference.LocalId);
	H ^= H >> 16; H *= 0x7feb352du; H ^= H >> 15; H *= 0x846ca68bu; H ^= H >> 16;
	return H;
}

ACECellActor::EFoliageLook ACECellActor::GetFoliageLook(const FFoliagePlacement& Placement) const
{
	if (Placement.bCharred) return EFoliageLook::Charred;
	return Placement.bLeafy && Placement.Pick < FoliageBare ? EFoliageLook::Bare : EFoliageLook::Leafy;
}

UInstancedSkinnedMeshComponent* ACECellActor::GetFoliageComponent(USkeletalMesh* Species, UMaterialInterface* Leaves, EFoliageLook Look)
{
	UInstancedSkinnedMeshComponent*& Foliage = FoliageByKey.FindOrAdd({ Species, Leaves, uint8(Look) });
	if (Foliage) return Foliage;
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr;
	Foliage = NewObject<UInstancedSkinnedMeshComponent>(this);
	Foliage->SetMobility(EComponentMobility::Static);
	Foliage->SetSkinnedAssetAndUpdate(Species, false); // (tells the engine too; the bare setter tripped an ensure in editor builds)
	// Other leaves on the species' leaf slots: none at all for a bare or burnt tree, else the given ones (if any);
	// charcoal for a burnt one's bark and branches.
	UMaterialInterface* OnLeaves = Look != EFoliageLook::Leafy && Cache ? Cache->GetHiddenLeaves() : Leaves;
	UMaterialInterface* OnBark = Look == EFoliageLook::Charred && Cache ? Cache->GetCharredBark() : nullptr;
	const TArray<FSkeletalMaterial>& Slots = Species->GetMaterials();
	for (int32 Slot = 0; Slot < Slots.Num(); ++Slot)
	{
		UMaterialInterface* Replace = UCEAssetCache::IsFoliageLeafSlot(Slots[Slot].MaterialInterface) ? OnLeaves : OnBark;
		if (Replace) Foliage->SetMaterial(Slot, Replace);
	}
	if (UTransformProviderData* Wind = Cache ? Cache->GetFoliageWind() : nullptr) Foliage->SetTransformProvider(Wind);
	Foliage->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	// As the game's plants: rain and snow get through (the sky capture would take canopies for roofs).
	Foliage->bHiddenInSceneCapture = true;
	Foliage->SetupAttachment(RootComponent);
	FoliageComponents.Add(Foliage);
	if (bFoliageRegistered) Foliage->RegisterComponent();
	return Foliage;
}

void ACECellActor::SetFoliageBare(float Bare)
{
	if (FMath::IsNearlyEqual(Bare, FoliageBare)) return;
	FoliageBare = Bare;
	RebuildFoliage();
}

void ACECellActor::SetFoliageCharred(const FFormKey& Reference)
{
	bool bChanged = false;
	for (FFoliagePlacement& Placement : FoliagePlacements)
	{
		if (Placement.Reference == Reference && !Placement.bCharred)
		{
			Placement.bCharred = true;
			bChanged = true;
		}
	}
	if (bChanged) RebuildFoliage();
}

void ACECellActor::RebuildFoliage()
{
	// (A cell has a few dozen; instances are cheap to re-add, and each look has its own component.)
	for (UInstancedSkinnedMeshComponent* Component : FoliageComponents)
	{
		if (Component) Component->ClearInstances();
	}
	for (const FFoliagePlacement& Placement : FoliagePlacements)
	{
		if (Placement.bHidden) continue;
		GetFoliageComponent(Placement.Species, Placement.Leaves, GetFoliageLook(Placement))->AddInstance(Placement.World, 0, /*bWorldSpace*/ true);
	}
}
