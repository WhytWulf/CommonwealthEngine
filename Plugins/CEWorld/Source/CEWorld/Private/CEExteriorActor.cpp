// SPDX-License-Identifier: MIT
#include "CEWorld/CEExteriorActor.h"
#include "RenderCore.h"
#include "RHI.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEWildfire.h"
#include "CEDrifts.h"
#include "TextureResource.h"
#include "StaticMeshResources.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshAttributes.h"
#include "Components/SceneCaptureComponent2D.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEData/RenderRecords.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "CEData/MaterialFile.h"
#include "CEData/DataVfs.h"
#include "CEWorld/CEAssetCache.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Texture2D.h"
#include "Async/Async.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/PostProcessComponent.h"
#include "Engine/TextureCube.h"
#include "UObject/ConstructorHelpers.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "EngineUtils.h"
#include "Components/SkyLightComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Camera/PlayerCameraManager.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/GameStateBase.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "CEAssetCachePending.h"

static TAutoConsoleVariable<bool> CVarSunMinAngle(TEXT("ce.Sky.SunMinAngle"), true, TEXT("The world light stays fSunShadowMinAngle degrees up when a plugin or script sets that game setting."));
static TAutoConsoleVariable<bool> CVarModifierSunlight(TEXT("ce.Sky.ModifierSunlight"), true, TEXT("Image space modifiers' sunlight scale dims the sun (dawn/dusk shadow fades)."));
static TAutoConsoleVariable<int32> CVarExteriorRadius(TEXT("ce.Exterior.Radius"), 2,
	TEXT("Exterior cells loaded each way around the viewer (2 = 5 x 5 cells, about 290 m across)."));
static TAutoConsoleVariable<int32> CVarExteriorFriendRadius(TEXT("ce.Exterior.FriendRadius"), 2,
	TEXT("Host: exterior cells loaded each way around every other player out here (at most ce.Exterior.Radius), so friends roaming apart have their part of the world simulated."));
static TAutoConsoleVariable<float> CVarExteriorFrameBudget(TEXT("ce.Exterior.FrameBudgetMs"), 4.f,
	TEXT("Game-thread time per frame for turning streamed-in cells into meshes and placing them (milliseconds). Reading and parsing happen on worker threads."));
static TAutoConsoleVariable<float> CVarDebugAutoFly(TEXT("ce.Debug.AutoFly"), 0.f,
	TEXT("Diagnostics: moves the player straight ahead to exercise cell streaming: flies at this speed (game units per second) in no-clip, walks otherwise."));
static TAutoConsoleVariable<float> CVarHitchLog(TEXT("ce.Exterior.HitchLogMs"), 50.f,
	TEXT("Logs outdoor frames longer than this (milliseconds), with how many cells were loading; 0 = off."));
static TAutoConsoleVariable<bool> CVarLod(TEXT("ce.Lod"), true, TEXT("Draw the worldspace's distant LOD (terrain and objects) beyond the loaded cells."));
static TAutoConsoleVariable<FString> CVarLodRadii(TEXT("ce.Lod.Radii"), TEXT("16,48,128"),
	TEXT("How far (cells) the 4-, 8- and 16-cell LOD chunks reach; 32-cell chunks cover the rest. Not in the game data; picked to match the game's look."));
static TAutoConsoleVariable<bool> CVarLodObjects(TEXT("ce.Lod.Objects"), true, TEXT("Draw distant object LOD (.bto) as well as terrain."));
static TAutoConsoleVariable<int32> CVarLodShadows(TEXT("ce.Lod.Shadows"), 1,
	TEXT("What the distant LOD shadows from the sun and moon: 0 = nothing (a sun behind far hills still glints on water), 1 = terrain, ")
	TEXT("2 = trees and buildings too while the light is low, within about 10 degrees of the horizon (at dawn about 3 to 4 ms more GPU time than 1)."));
static TAutoConsoleVariable<int32> CVarLodObjectMinLevel(TEXT("ce.Lod.ObjectMinLevel"), 8,
	TEXT("Finest object LOD level drawn (4 or 8). Level-4 object chunks are very dense (about 190k triangles each with the usual LOD packs), ")
	TEXT("so by default the nearest ring draws the level-8 objects instead."));

static TAutoConsoleVariable<float> CVarGodRaysReference(TEXT("ce.Sky.GodRaysReference"), 1.f,
	TEXT("A weather's god rays (GDRY) intensity that gives full light shafts (ce.Sky.LightShafts); others scale from it."));
static TAutoConsoleVariable<float> CVarSunTilt(TEXT("ce.Sky.SunTilt"), 30.f,
	TEXT("Degrees the sun's midday position leans south of straight up (not in the game data; Boston's latitude would be about 42)."));
static TAutoConsoleVariable<float> CVarSunLux(TEXT("ce.Sky.SunIntensity"), PI,
	TEXT("Sun (and moon) intensity for a full-white weather sunlight colour (lux). Pi matches the game's scale (it doesn't divide by pi, Unreal does), ")
	TEXT("which the weathers' image-space exposure ranges assume."));
static TAutoConsoleVariable<float> CVarSkyBrightness(TEXT("ce.Sky.Brightness"), 1.f, TEXT("Sky dome brightness: weather sky colours times this."));
static TAutoConsoleVariable<bool> CVarLowerHemisphere(TEXT("ce.Sky.LowerHemisphere"), true,
	TEXT("The ambient cube's lower faces light things from below (false: black, as Unreal's sky light defaults to)."));
static TAutoConsoleVariable<float> CVarFogAmbient(TEXT("ce.Sky.FogAmbient"), 0.6f,
	TEXT("In a whiteout, gloom or sand storm, the ambient from above is the fog's colour times this, as much as the fog hides the sky (0: the weather's own)."));
static TAutoConsoleVariable<float> CVarGroundBounce(TEXT("ce.Sky.GroundBounce"), 1.f,
	TEXT("Light reflected off snow or sand cover onto characters and things from below and the sides (0: the weather's own ambient only)."));
static TAutoConsoleVariable<bool> CVarAmbientLog(TEXT("ce.Sky.AmbientLog"), false, TEXT("Logs the outdoor ambient cube's six colours (+X -X +Y -Y up down) each time it's rebuilt."));
static TAutoConsoleVariable<float> CVarSkyAmbient(TEXT("ce.Sky.AmbientScale"), 1.f, TEXT("Outdoor directional ambient (weather DALC colours) times this."));
static TAutoConsoleVariable<float> CVarShadeLight(TEXT("ce.Sky.ShadeLight"), 1.8f,
	TEXT("Outdoors, the weather's ambient from above and the sides times this (the game's renderer lit shade more flatly than Unreal's: under a bright sky it went near black); 1: as the weather has it."));
static TAutoConsoleVariable<float> CVarGroundLight(TEXT("ce.Sky.GroundLight"), 1.f,
	TEXT("Outdoors, light from below is what bare ground gives back (about a fifth of the sun and sky on it) times this, not the weather's grey (which lit arms and chins pale from below); 0: the weather's own."));
static TAutoConsoleVariable<float> CVarCloudScale(TEXT("ce.Sky.CloudScale"), 0.3f, TEXT("Cloud texture repeats across the sky overhead (smaller = bigger clouds)."));
static TAutoConsoleVariable<bool> CVarPrecipitation(TEXT("ce.Precip"), true, TEXT("Draw rain and snow."));
static TAutoConsoleVariable<float> CVarPrecipCount(TEXT("ce.Precip.Count"), 1500.f, TEXT("Particles per unit of the precipitation's density."));
static TAutoConsoleVariable<float> CVarPrecipOpacity(TEXT("ce.Precip.Opacity"), 1.f, TEXT("Precipitation opacity scale."));
static TAutoConsoleVariable<float> CVarPrecipBrightness(TEXT("ce.Precip.Brightness"), 1.f, TEXT("Precipitation brightness (lit by ambient + half the sunlight)."));
static TAutoConsoleVariable<float> CVarPrecipStreak(TEXT("ce.Precip.Streak"), 0.06f,
	TEXT("Rain streak length: size Y x fall speed x this many seconds (the game's size meaning isn't documented)."));
static TAutoConsoleVariable<bool> CVarPrecipOcclusion(TEXT("ce.Precip.Occlusion"), true,
	TEXT("Hide rain and snow under roofs (a top-down depth capture round the camera)."));
static TAutoConsoleVariable<bool> CVarPrecipOcclusionDebug(TEXT("ce.Precip.OcclusionDebug"), false, TEXT("Log the roof capture's depth range after each capture (slow)."));
// The look push on surfaces (MPC_CE_Weather LookLand / LookObject; 1 = the textures as they are, parallax 0 = none).
static TAutoConsoleVariable<float> CVarLookLandNormal(TEXT("ce.Look.LandNormal"), 1.4f, TEXT("Ground: normal map strength (1 = as made)."));
static TAutoConsoleVariable<float> CVarLookLandContrast(TEXT("ce.Look.LandContrast"), 1.6f, TEXT("Ground: local contrast, detail against its blurred self (1 = as made)."));
static TAutoConsoleVariable<float> CVarLookLandParallax(TEXT("ce.Look.LandParallax"), 0.025f, TEXT("Ground: parallax depth from its brightness, in texture repeats (0 = off)."));
static TAutoConsoleVariable<float> CVarLookLandSaturation(TEXT("ce.Look.LandSaturation"), 1.1f, TEXT("Ground: colour saturation (1 = as made)."));
static TAutoConsoleVariable<float> CVarLookNormal(TEXT("ce.Look.Normal"), 1.6f, TEXT("Objects: normal map strength (1 = as made)."));
static TAutoConsoleVariable<float> CVarLookContrast(TEXT("ce.Look.Contrast"), 1.5f, TEXT("Objects: local contrast (1 = as made)."));
static TAutoConsoleVariable<float> CVarLookSaturation(TEXT("ce.Look.Saturation"), 1.08f, TEXT("Objects: colour saturation (1 = as made)."));

static void ApplyLook(UMaterialParameterCollectionInstance& Instance)
{
	Instance.SetVectorParameterValue(TEXT("LookLand"), FLinearColor(FMath::Max(CVarLookLandNormal.GetValueOnGameThread(), 0.f),
		FMath::Max(CVarLookLandContrast.GetValueOnGameThread(), 0.f), FMath::Clamp(CVarLookLandParallax.GetValueOnGameThread(), 0.f, 0.2f),
		FMath::Max(CVarLookLandSaturation.GetValueOnGameThread(), 0.f)));
	Instance.SetVectorParameterValue(TEXT("LookObject"), FLinearColor(FMath::Max(CVarLookNormal.GetValueOnGameThread(), 0.f),
		FMath::Max(CVarLookContrast.GetValueOnGameThread(), 0.f), FMath::Max(CVarLookSaturation.GetValueOnGameThread(), 0.f), 0.f));
}

static TAutoConsoleVariable<float> CVarSkyOcclusion(TEXT("ce.Lighting.SkyOcclusion"), 1.f,
	TEXT("How much roofs and walls round a surface (the roof capture round the camera) shade the sky light on it, 0..1 (0 = off)."));
static TAutoConsoleVariable<float> CVarSkyOcclusionFloor(TEXT("ce.Lighting.SkyOcclusionFloor"), 0.08f,
	TEXT("Least share of the sky light left in the most sheltered places."));
static TAutoConsoleVariable<float> CVarPrecipOcclusionSize(TEXT("ce.Precip.OcclusionSize"), 10000.f, TEXT("Width of the roof capture, cm."));
static TAutoConsoleVariable<int32> CVarPrecipOcclusionResolution(TEXT("ce.Precip.OcclusionResolution"), 1024, TEXT("Roof capture resolution."));
static TAutoConsoleVariable<float> CVarPrecipRainWidth(TEXT("ce.Precip.RainWidth"), 3.f, TEXT("Rain streak width scale."));
static TAutoConsoleVariable<bool> CVarSurfaceWeather(TEXT("ce.Weather.Surfaces"), true, TEXT("Rain wets and snow settles on surfaces open to the sky."));
static TAutoConsoleVariable<float> CVarWetSeconds(TEXT("ce.Weather.WetSeconds"), 40.f, TEXT("Seconds of full rain to soak surfaces."));
static TAutoConsoleVariable<float> CVarDrySeconds(TEXT("ce.Weather.DrySeconds"), 300.f, TEXT("Seconds for soaked surfaces to dry."));
static TAutoConsoleVariable<float> CVarSnowSeconds(TEXT("ce.Weather.SnowSeconds"), 180.f, TEXT("Seconds of full snow to cover the ground."));
static TAutoConsoleVariable<float> CVarRainOverride(TEXT("ce.Weather.RainOverride"), -1.f, TEXT("Rain falling on surfaces (running water, ripples), 0..1; negative = the weather's."));
static TAutoConsoleVariable<float> CVarSnowDrift(TEXT("ce.Weather.SnowDrift"), 1.f, TEXT("How much snow settles on faces turned into the wind it fell in (0: only on tops)."));
static TAutoConsoleVariable<float> CVarMeltSeconds(TEXT("ce.Weather.MeltSeconds"), 600.f, TEXT("Seconds for full snow cover to melt."));
static TAutoConsoleVariable<float> CVarWetOverride(TEXT("ce.Weather.Wetness"), -1.f, TEXT("Fixed surface wetness 0..1 (-1 = from the weather)."));
static TAutoConsoleVariable<float> CVarSnowOverride(TEXT("ce.Weather.SnowCover"), -1.f, TEXT("Fixed snow cover 0..1 (-1 = from the weather)."));
static TAutoConsoleVariable<bool> CVarPrecipFar(TEXT("ce.Precip.Far"), true, TEXT("Draw precipitation into the distance (boxes 3x and 9x the game's)."));
static TAutoConsoleVariable<float> CVarPrecipFlake(TEXT("ce.Precip.FlakeScale"), 3.f, TEXT("Snow and ash particle size scale."));
static TAutoConsoleVariable<float> CVarPrecipWind(TEXT("ce.Precip.Wind"), 150.f, TEXT("Sideways drift at full weather wind, game units per second."));
static TAutoConsoleVariable<bool> CVarLightning(TEXT("ce.Lightning"), true, TEXT("Lightning flashes in thunder weathers."));
static TAutoConsoleVariable<float> CVarLightningIntensity(TEXT("ce.Lightning.Intensity"), 6.f, TEXT("Flash light intensity at its peak (the sun is pi x its colour)."));
static TAutoConsoleVariable<float> CVarLightningSky(TEXT("ce.Lightning.SkyFlash"), 3.f, TEXT("How much brighter the sky and clouds get at a flash's peak."));
static TAutoConsoleVariable<float> CVarLightningForce(TEXT("ce.Lightning.Force"), -1.f,
	TEXT("Testing: hold a flash at this brightness (0..1) in any weather, from the north-west; -1 = off."));
static TAutoConsoleVariable<float> CVarLightningInterval(TEXT("ce.Lightning.IntervalScale"), 1.f, TEXT("Scales the time between flashes."));
static TAutoConsoleVariable<float> CVarWindStrength(TEXT("ce.Wind.Strength"), 1.f, TEXT("Tree and plant sway: the weather's wind speed (0..1) times this."));
static TAutoConsoleVariable<float> CVarWindLean(TEXT("ce.Wind.Lean"), 1.8f,
	TEXT("How far trees and plants lean downwind for their sway (1: the old, slight lean; stronger winds lean more on top)."));
static TAutoConsoleVariable<float> CVarWindMin(TEXT("ce.Wind.Min"), 0.08f, TEXT("Least sway outdoors, so plants never stand perfectly still."));
static TAutoConsoleVariable<float> CVarWindOverride(TEXT("ce.Wind.Override"), -1.f, TEXT("Testing: use this wind speed (0..1) instead of the weather's; -1 = off."));
static TAutoConsoleVariable<float> CVarCloudSpeed(TEXT("ce.Sky.CloudSpeed"), 1.f, TEXT("Cloud drift: the weather's layer speeds times this."));
static TAutoConsoleVariable<float> CVarFogDensity(TEXT("ce.Sky.FogDensity"), 1.f, TEXT("Outdoor fog density scale: 1 = the weather's own fog distances, 2 = fog twice as thick, 0 = none."));
static TAutoConsoleVariable<bool> CVarSunUnderwater(TEXT("ce.Water.SunFade"), true,
	TEXT("Direct sunlight fades with depth under water (and its shadows with it), through a light function on the sun."));
static TAutoConsoleVariable<float> CVarCaustics(TEXT("ce.Water.Caustics"), 0.35f, TEXT("Strength of the sunlight caustics in shallow water. Tuned by eye."));
static TAutoConsoleVariable<bool> CVarUnderwater(TEXT("ce.Water.Underwater"), true, TEXT("Underwater fog while the camera is below cell water."));
static TAutoConsoleVariable<float> CVarUnderwaterBrightness(TEXT("ce.Water.UnderwaterBrightness"), 0.05f,
	TEXT("Brightness of the water's own colour under the surface, against the outdoor far fog. Tuned by eye."));
static TAutoConsoleVariable<float> CVarWaterClarityUnder(TEXT("ce.Water.UnderwaterClarity"), 1.f,
	TEXT("Scales how far you see under water (1 = the type's visibility: ocean 20 m, clearest 40 m)."));
static TAutoConsoleVariable<float> CVarGloomSight(TEXT("ce.World.GloomSight"), 3000.f,
	TEXT("Fog Gloom world weather: game units at which the fog is complete and nobody sees further."));
static TAutoConsoleVariable<float> CVarGloomFogFar(TEXT("ce.World.GloomFogFar"), 15000.f,
	TEXT("Fog Gloom world weather: weathers whose day fog ends within this (game units) count as fog weathers."));
static TAutoConsoleVariable<float> CVarGloomBrightness(TEXT("ce.World.GloomBrightness"), 0.45f,
	TEXT("Fog Gloom world weather: the fog's colour times this (a dim murk rather than a white glare)."));
static TAutoConsoleVariable<float> CVarSandSight(TEXT("ce.World.SandSight"), 5000.f,
	TEXT("Sand Storm: how far one sees through the blown sand, game units."));
static TAutoConsoleVariable<float> CVarSandBrightness(TEXT("ce.World.SandBrightness"), 0.8f, TEXT("Sand Storm: brightness of the sand haze."));
static TAutoConsoleVariable<float> CVarSandWind(TEXT("ce.World.SandWind"), 1800.f, TEXT("Sand Storm: how fast the blown sand flies, cm per second."));
static TAutoConsoleVariable<float> CVarSandParticles(TEXT("ce.World.SandParticles"), 18.f, TEXT("Sand Storm: density of the blown sand (as a weather's precipitation density)."));
static TAutoConsoleVariable<float> CVarWinterBare(TEXT("ce.World.WinterBare"), 0.85f,
	TEXT("Winter Wonderland world weather: share of leaves and ground plants gone (0..1)."));
static TAutoConsoleVariable<float> CVarFogSkyFar(TEXT("ce.Sky.FogSkyFar"), 600.f,
	TEXT("Metres: a weather whose fog ends nearer than this fogs the sky too, fully as it closes in (0: off)."));
static TAutoConsoleVariable<float> CVarSnowSkyFog(TEXT("ce.Sky.SnowSkyFog"), 0.85f,
	TEXT("While snow falls, how far the sky takes the fog's colour (times the snowfall and the fog's strength; 1: the sky is the fog)."));
static TAutoConsoleVariable<float> CVarHazeClearFar(TEXT("ce.Sky.HazeClearFar"), 180000.f,
	TEXT("Horizon haze: fogs ending this far (game units) or further leave the sky low down alone; nearer ones blend it into the fog."));
static TAutoConsoleVariable<float> CVarFogBrightness(TEXT("ce.Sky.FogBrightness"), 1.f, TEXT("Outdoor fog colours (the weather's near and far fog colours) times this; keep near ce.Sky.Brightness so the horizon meets the sky."));

namespace
{
	constexpr int32 LodMaskSize = 256; // cells across the mask: the Commonwealth spans about -64..64
	constexpr int32 LodMaskOrigin = -LodMaskSize / 2;
}

static TAutoConsoleVariable<int32> CVarExteriorMaxLoading(TEXT("ce.Exterior.MaxLoading"), 3,
	TEXT("Exterior cells read and parsed in the background at once."));

ACEExteriorActor::ACEExteriorActor()
{
	PrimaryActorTick.bCanEverTick = true;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));

	// Sun (or moon at night), sky, fog and ambient all follow the time of day and weather (ApplySky).
	Sun = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Sun"));
	Sun->SetupAttachment(RootComponent);
	Sun->SetMobility(EComponentMobility::Movable);
	Sun->SetIntensity(8.f);
	Sun->SetRelativeRotation(FRotator(-40.f, 135.f, 0.f));
	Sun->SetCastShadows(true);
	// Small things' own shadows (grass, stones, a leaf's on the one below) where the shadow map is too coarse.
	Sun->ContactShadowLength = 0.03f;
	Sun->DynamicShadowDistanceMovableLight = 30000.f;
	Wildfire = CreateDefaultSubobject<UCEWildfireComponent>(TEXT("Wildfire"));
	Wildfire->SetupAttachment(RootComponent);
	Lightning = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Lightning"));
	Lightning->SetupAttachment(RootComponent);
	Lightning->SetMobility(EComponentMobility::Movable);
	Lightning->SetIntensity(0.f);
	Lightning->SetCastShadows(false);
	Lightning->SetAtmosphereSunLight(false);
	Lightning->SetVisibility(false);
	SkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight"));
	SkyLight->SetupAttachment(RootComponent);
	SkyLight->SetMobility(EComponentMobility::Movable);
	SkyLight->SourceType = SLS_SpecifiedCubemap;
	SkyLight->CubemapResolution = 16;
	// The ambient from below is the ground's bounce (the cube's lower faces): not blacked out.
	SkyLight->bLowerHemisphereIsBlack = false;
	Fog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("Fog"));
	Fog->SetupAttachment(RootComponent);
	Fog->SetFogDensity(0.002f);
	Fog->SetFogHeightFalloff(0.002f);
	// The sky: a sphere around the camera, coloured by the weather (M_CE_Sky).
	SkyDome = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("SkyDome"));
	SkyDome->SetupAttachment(RootComponent);
	SkyDome->SetMobility(EComponentMobility::Movable);
	SkyDome->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SkyDome->SetCastShadow(false);
	SkyDome->bAffectDistanceFieldLighting = false;
	// Lumen and ray tracing see the sky as the sky light (where rays miss), not as a 150 km sphere.
	SkyDome->bVisibleInRayTracing = false;
	SkyDome->bAffectDynamicIndirectLighting = false;
	SkyDome->SetAbsolute(true, true, true);
	static ConstructorHelpers::FObjectFinder<UStaticMesh> Sphere(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	if (Sphere.Succeeded())
	{
		SkyDome->SetStaticMesh(Sphere.Object);
	}
	// 50 cm sphere -> 150 km: beyond the farthest LOD, and past the depth the fog material treats as "nothing drawn",
	// so the sky keeps the weather's own colours.
	SkyDome->SetWorldScale3D(FVector(300000.0));
	Fog->SetVisibility(false); // distance fog is the game's formula, in M_CE_Fog (ApplySky)
	PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcess"));
	PostProcess->SetupAttachment(RootComponent);
	PostProcess->bUnbound = true;
	FPostProcessSettings& S = PostProcess->Settings;
	S.bOverride_AutoExposureBias = true;
	S.AutoExposureBias = -0.7f;
	S.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	S.AutoExposureApplyPhysicalCameraExposure = false;
	S.bOverride_DynamicGlobalIlluminationMethod = true;
	S.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::None;
	// A film's response outdoors: deeper blacks, a softer shoulder, shade a touch cooler than sunlight (on top of
	// the weather's image space, which keeps its own contrast, saturation and tint).
	S.bOverride_ToneCurveAmount = true;
	S.ToneCurveAmount = 1.f;
	S.bOverride_FilmToe = true;
	S.FilmToe = 0.62f;
	S.bOverride_FilmShoulder = true;
	S.FilmShoulder = 0.24f;
	S.bOverride_ColorGainShadows = true;
	S.ColorGainShadows = FVector4(0.96, 0.99, 1.04, 1.0);
	S.bOverride_ColorGainHighlights = true;
	S.ColorGainHighlights = FVector4(1.03, 1.01, 0.97, 1.0);
	S.bOverride_ColorSaturationShadows = true;
	S.ColorSaturationShadows = FVector4(1.0, 1.0, 1.0, 0.9);
	S.bOverride_ReflectionMethod = true;
	S.ReflectionMethod = EReflectionMethod::ScreenSpace;
	ACECellActor::UpdateRayTracing(false);
}

FIntPoint ACEExteriorActor::GridAt(const FVector& Location)
{
	const FVector3f Game = CEWorld::ToGamePosition(Location);
	return FIntPoint(FMath::FloorToInt32(Game.X / FFormDatabase::CellSize), FMath::FloorToInt32(Game.Y / FFormDatabase::CellSize));
}

bool ACEExteriorActor::LoadWorld(const FFormKey& World, const FVector& Center, FString& OutError, bool bBlocking)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(OutError) : nullptr;
	if (!Data)
	{
		return false;
	}
	FRecordData Record;
	if (!Data->GetDatabase().Read(World, Record, OutError) || Record.Type != CEData::MakeTag("WRLD"))
	{
		OutError = FString::Printf(TEXT("%s is not a worldspace %s"), *World.ToString(), *OutError);
		return false;
	}
	WorldForm = World;
	Subsystem->SetCellSlot(World, AreaSlot); // (where things measured in this worldspace are laid out)
	// DNAM: default land height, default water height.
	Record.Read(CEData::MakeTag("DNAM"), 0, DefaultLandHeight);
	WorldName = Record.GetString(CEData::MakeTag("EDID")).ToLower();
	// The mask LOD materials hide loaded cells with; it has to exist before any LOD mesh gets its materials.
	LodMask = UTexture2D::CreateTransient(LodMaskSize, LodMaskSize, PF_G8);
	LodMask->Filter = TF_Nearest;
	LodMask->SRGB = false;
	LodMask->AddressX = LodMask->AddressY = TA_Clamp;
	LodMaskData.SetNumZeroed(LodMaskSize * LodMaskSize);
	LodMask->UpdateResource();
	bLodMaskDirty = true;
	GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache()->SetLodMask(LodMask,
		FLinearColor(LodMaskOrigin, LodMaskOrigin, LodMaskSize, float(FFormDatabase::CellSize * CEWorld::UnitsToCm)));
	Record.Read(CEData::MakeTag("DNAM"), 4, DefaultWaterHeight);
	DefaultWaterType = Record.GetFormKey(CEData::MakeTag("NAM2"));
	// ZNAM: the worldspace's music.
	WorldMusic = Record.GetFormKey(CEData::MakeTag("ZNAM"));
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this))
	{
		Audio->SetPlaceMusic(WorldMusic);
		Audio->SetAmbience(FFormKey());
		Audio->SetInterior(false);
		Audio->SetSpace(WorldForm);
		Audio->SetRegions(TArray<FFormKey>());
		Audio->SetAcousticSpace(FFormKey());
	}
	AudioGrid = FIntPoint(MAX_int32, MAX_int32);
	AudioSpace = FFormKey();
	AudioCell = FFormKey();
	// CNAM: the climate (sun times, weathers).
	{
		FRecordData ClimateRecord;
		FString ClimateError;
		const FFormKey ClimateForm = Record.GetFormKey(CEData::MakeTag("CNAM"));
		if (ClimateForm.IsNull() || !Data->GetDatabase().Read(ClimateForm, ClimateRecord, ClimateError) || !CEData::DecodeClimate(ClimateRecord, Climate))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Worldspace %s: no climate (%s); default sun times, no weather"), *WorldName, *ClimateError);
		}
		FString List;
		for (FClimate::FEntry& Entry : Climate.Weathers)
		{
			FRecordData GlobalRecord;
			float Chance;
			if (!Entry.Global.IsNull() && Data->GetDatabase().Read(Entry.Global, GlobalRecord, ClimateError) && CEData::DecodeGlobal(GlobalRecord, Chance))
			{
				Entry.Chance = FMath::RoundToInt32(Chance);
			}
			const FWeather* Weather = GetWeather(Entry.Weather);
			List += FString::Printf(TEXT("%s%s %d%%"), List.IsEmpty() ? TEXT("") : TEXT(", "), Weather ? *Weather->EditorId : *Entry.Weather.ToString(), Entry.Chance);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Climate %s: sunrise %.1f-%.1f, sunset %.1f-%.1f; weathers: %s"), *Climate.EditorId,
			Climate.SunriseBegin, Climate.SunriseEnd, Climate.SunsetBegin, Climate.SunsetEnd, *List);
		if (Climate.Weathers.Num() > 0)
		{
			SkyWeather = SkyPrevious = Climate.Weathers[0].Weather;
		}
	}
	{
		FWaterType Water;
		FRecordData WaterRecord;
		FString WaterError;
		if (!DefaultWaterType.IsNull() && Data->GetDatabase().Read(DefaultWaterType, WaterRecord, WaterError))
		{
			CEData::DecodeWaterType(WaterRecord, Water);
		}
		LodWaterNoise = Water.NoiseTextures[0];
		GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache()->SetLodWater(Water);
		DefaultWater = Water;
	}
	const double Start = FPlatformTime::Seconds();
	const FIntPoint Grid = GridAt(Center);
	if (!bBlocking)
	{
		// Streams from Tick, round Center until the caller has put the player there.
		Focus = Center;
		UpdateCells(Grid, FMath::Max(1, CVarExteriorMaxLoading.GetValueOnGameThread()));
		UE_LOG(LogCEWorld, Log, TEXT("Exterior %s (%s): streaming in around (%d, %d)"), *Record.GetString(CEData::MakeTag("EDID")), *World.ToString(), Grid.X, Grid.Y);
		return true;
	}
	// The first batch loads completely (in parallel) before play starts, so there's ground to stand on.
	UpdateCells(Grid, MAX_int32);
	while (Loading.Num() > 0)
	{
		const int32 Before = Loading.Num();
		ContinueLoads(Grid, DBL_MAX);
		if (Loading.Num() == Before)
		{
			FPlatformProcess::Sleep(0.002f); // waiting on worker threads
		}
	}
	// And the distant LOD, so the horizon is there from the start (for the local player's view only).
	if (CVarLod.GetValueOnGameThread() && bViewed)
	{
		const double LodStart = FPlatformTime::Seconds();
		UpdateLod(Grid);
		while (LodLoads.Num() > 0)
		{
			const int32 Before = LodLoads.Num();
			ContinueLod(DBL_MAX);
			if (LodLoads.Num() == Before)
			{
				FPlatformProcess::Sleep(0.002f);
			}
		}
		FlushLodMask();
		int64 Tris[2][4] = {};
		for (int32 k = 0; k < 2; ++k)
		{
			for (const auto& Pair : k ? LodObjects : LodTerrain)
			{
				const UStaticMesh* Mesh = Pair.Value ? Pair.Value->GetStaticMesh() : nullptr;
				if (Mesh && Mesh->GetRenderData() && Mesh->GetRenderData()->LODResources.Num())
				{
					Tris[k][FMath::FloorLog2(Pair.Key.X) - 2] += Mesh->GetRenderData()->LODResources[0].GetNumTriangles();
				}
			}
		}
		UE_LOG(LogCEWorld, Log, TEXT("Distant LOD: %d terrain and %d object chunks in %.2f s; triangles by level (4/8/16/32): terrain %lld/%lld/%lld/%lld, objects %lld/%lld/%lld/%lld"),
			LodTerrain.Num(), LodObjects.Num(), FPlatformTime::Seconds() - LodStart, Tris[0][0], Tris[0][1], Tris[0][2], Tris[0][3], Tris[1][0], Tris[1][1], Tris[1][2], Tris[1][3]);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Exterior %s (%s): %d cells around (%d, %d) in %.2f s"), *Record.GetString(CEData::MakeTag("EDID")),
		*World.ToString(), Cells.Num(), Grid.X, Grid.Y, FPlatformTime::Seconds() - Start);
	return true;
}

bool ACEExteriorActor::IsLoadedAround(const FVector& Location) const
{
	const FIntPoint Center = GridAt(Location);
	if (!Cells.Contains(Center) && !Empty.Contains(Center))
	{
		return false;
	}
	for (int32 Y = -1; Y <= 1; ++Y)
	{
		for (int32 X = -1; X <= 1; ++X)
		{
			if (Loading.Contains(Center + FIntPoint(X, Y)))
			{
				return false;
			}
		}
	}
	return true;
}

void ACEExteriorActor::UpdateAcousticSpace(const FIntPoint& Grid)
{
	if (Grid == AudioGrid) return;
	AudioGrid = Grid;
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(Error) : nullptr;
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Data || !Audio) return;
	// The cell's acoustic space (a town's, the wilds' default); a cell without one keeps the last heard.
	const FFormKey Cell = Data->GetDatabase().FindExteriorCell(WorldForm, Grid);
	FRecordData Record;
	FCellInfo Info;
	if (Cell.IsNull() || !Data->GetDatabase().Read(Cell, Record, Error) || !CEData::DecodeCell(Record, Info)) return;
	// The cell's regions: their ambient sounds, and their music over the worldspace's (Sanctuary's, the marsh's).
	if (Info.Regions.Num() || Cell != AudioCell)
	{
		AudioCell = Cell;
		Audio->SetRegions(Info.Regions);
		const FFormKey RegionMusic = Audio->GetRegionMusic();
		Audio->SetPlaceMusic(RegionMusic.IsNull() ? WorldMusic : RegionMusic);
	}
	if (Info.AcousticSpace.IsNull() || Info.AcousticSpace == AudioSpace) return;
	AudioSpace = Info.AcousticSpace;
	FAcousticSpace Space;
	if (Data->GetDatabase().Read(AudioSpace, Record, Error) && CEData::DecodeAcousticSpace(Record, Space)) Audio->SetAmbience(Space.LoopingSound);
	Audio->SetAcousticSpace(AudioSpace);
	UE_LOG(LogCEWorld, Verbose, TEXT("Exterior audio: cell %d,%d acoustic space %s, ambience %s"), Grid.X, Grid.Y, *AudioSpace.ToString(), *Space.LoopingSound.ToString());
}

bool ACEExteriorActor::StartGridCell(const FIntPoint& Grid)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(Error);
	const FFormKey Cell = Data ? Data->GetDatabase().FindExteriorCell(WorldForm, Grid) : FFormKey();
	if (Cell.IsNull())
	{
		return false;
	}
	ACECellActor::FExteriorOptions Options;
	Options.PersistentReferences = Data->GetDatabase().GetPersistentReferences(WorldForm, Grid);
	Options.DefaultLandHeight = DefaultLandHeight;
	Options.DefaultWaterHeight = DefaultWaterHeight;
	Options.DefaultWaterType = DefaultWaterType;
	Options.AreaSlot = AreaSlot;
	ACECellActor* Actor = GetWorld()->SpawnActor<ACECellActor>();
	Actor->SetViewed(bViewed);
	Actor->BeginLoadExteriorCell(Cell, Options);
	Loading.Add(Grid, Actor);
	return true;
}

namespace
{
	/** Squared distance to the nearest of the centres (the viewer's first: ties go to it). */
	int32 NearestSquared(const FIntPoint& Grid, const FIntPoint& Center, TConstArrayView<FIntPoint> Others)
	{
		int32 Best = (Grid - Center).SizeSquared();
		for (const FIntPoint& Other : Others) Best = FMath::Min(Best, (Grid - Other).SizeSquared() + 1);
		return Best;
	}
}

void ACEExteriorActor::ContinueLoads(const FIntPoint& Center, double Deadline, TConstArrayView<FIntPoint> Others)
{
	TArray<FIntPoint> Order;
	Loading.GetKeys(Order);
	Order.Sort([&](const FIntPoint& A, const FIntPoint& B) { return NearestSquared(A, Center, Others) < NearestSquared(B, Center, Others); });
	for (const FIntPoint& Grid : Order)
	{
		if (FPlatformTime::Seconds() > Deadline)
		{
			break;
		}
		ACECellActor* Actor = Loading[Grid];
		FString Error;
		const ACECellActor::ELoadProgress Progress = Actor ? Actor->ContinueLoad(Deadline, Error) : ACECellActor::ELoadProgress::Failed;
		if (Progress == ACECellActor::ELoadProgress::Loading)
		{
			continue;
		}
		Loading.Remove(Grid);
		if (Progress == ACECellActor::ELoadProgress::Failed)
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Exterior cell (%d, %d): %s"), Grid.X, Grid.Y, *Error);
			if (Actor) Actor->Destroy();
			Empty.Add(Grid);
			continue;
		}
		Cells.Add(Grid, Actor);
		SetCellLoaded(Grid, true);
		const FCEAssetLoadStats& Stats = Actor->GetLoadStats();
		if (Stats.LandLayersMissingTexture > 0 || Stats.LandLayersDropped > 0)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Exterior cell (%d, %d): %d terrain layers, %d without a texture, %d dropped (over six)"),
				Grid.X, Grid.Y, Stats.LandLayers, Stats.LandLayersMissingTexture, Stats.LandLayersDropped);
		}
	}
}

void ACEExteriorActor::UpdateCells(const FIntPoint& Center, int32 MaxStarts, TConstArrayView<FIntPoint> Others)
{
	const int32 Radius = FMath::Clamp(CVarExteriorRadius.GetValueOnGameThread(), 0, 8);
	const int32 FriendRadius = FMath::Clamp(CVarExteriorFriendRadius.GetValueOnGameThread(), 0, Radius);
	auto Reach = [](const FIntPoint& Grid, const FIntPoint& From) { const FIntPoint D = Grid - From; return FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)); };
	// Unload cells more than a cell beyond the radius of everyone (the extra cell avoids reloading at a boundary).
	auto Far = [&](const FIntPoint& Grid)
	{
		if (Reach(Grid, Center) <= Radius + 1) return false;
		for (const FIntPoint& Other : Others) if (Reach(Grid, Other) <= FriendRadius + 1) return false;
		return true;
	};
	for (TMap<FIntPoint, TObjectPtr<ACECellActor>>* Map : { &Cells, &Loading })
	{
		for (auto It = Map->CreateIterator(); It; ++It)
		{
			if (Far(It->Key))
			{
				bUnloadedSinceTrim = true;
				if (It->Value)
				{
					It->Value->Destroy();
				}
				if (Map == &Cells)
				{
					SetCellLoaded(It->Key, false);
				}
				It.RemoveCurrent();
			}
		}
	}
	// What the unloaded cells alone used can go (once nothing is loading: a cell being built holds what it asked for
	// only by name until its components exist).
	if (bUnloadedSinceTrim && Loading.IsEmpty())
	{
		if (UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache())
		{
			Cache->Trim(GetWorld());
			bUnloadedSinceTrim = false;
		}
	}
	// Start missing cells, nearest first.
	TArray<FIntPoint> Missing;
	auto AddAround = [&](const FIntPoint& From, int32 Each)
	{
		for (int32 Y = -Each; Y <= Each; ++Y)
		{
			for (int32 X = -Each; X <= Each; ++X)
			{
				const FIntPoint Grid = From + FIntPoint(X, Y);
				if (!Cells.Contains(Grid) && !Loading.Contains(Grid) && !Empty.Contains(Grid))
				{
					Missing.AddUnique(Grid);
				}
			}
		}
	};
	AddAround(Center, Radius);
	for (const FIntPoint& Other : Others) AddAround(Other, FriendRadius);
	Missing.Sort([&](const FIntPoint& A, const FIntPoint& B) { return NearestSquared(A, Center, Others) < NearestSquared(B, Center, Others); });
	int32 Started = 0;
	for (const FIntPoint& Grid : Missing)
	{
		if (Started >= MaxStarts)
		{
			break;
		}
		if (StartGridCell(Grid))
		{
			++Started;
		}
		else
		{
			Empty.Add(Grid);
		}
	}
}

void ACEExteriorActor::Tick(float DeltaSeconds)
{
	TickWeatherSounds();
	Super::Tick(DeltaSeconds);
	if (WorldForm.IsNull())
	{
		HideVolumetricFog();
		if (GrassComponents.Num()) ClearGroundGrass();
		return;
	}
	const APlayerController* Controller = GetWorld()->GetFirstPlayerController();
	if (!Controller || !Controller->PlayerCameraManager)
	{
		return;
	}
	if (bViewed)
	{
		ApplySky(Controller->PlayerCameraManager->GetCameraLocation());
		UpdateGroundGrass(Controller->PlayerCameraManager->GetCameraLocation());
		UpdateSunWater(Controller->PlayerCameraManager->GetCameraLocation());
	}
	const float HitchMs = CVarHitchLog.GetValueOnGameThread();
	if (HitchMs > 0.f && !Focus && DeltaSeconds * 1000.f > HitchMs && GetWorld()->GetTimeSeconds() > 2.0)
	{
		// Which side was slow (the last measured frame's game thread, render thread, GPU): stutter on a laptop's
		// battery is the GPU; scripts or physics the game thread.
		UE_LOG(LogCEWorld, Log, TEXT("Hitch: %.0f ms frame (%d cells loading, %d loaded; last frame's streaming: unload %.1f ms, load %.1f ms; game %.0f ms, render %.0f ms, GPU %.0f ms)"),
			DeltaSeconds * 1000.f, Loading.Num(), Cells.Num(), LastUnloadMs, LastLoadMs,
			FPlatformTime::ToMilliseconds(GGameThreadTime), FPlatformTime::ToMilliseconds(GRenderThreadTime), FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles()));
	}
	if (const float Fly = CVarDebugAutoFly.GetValueOnGameThread(); Fly > 0.f && Controller->GetPawn())
	{
		APawn* Pawn = Controller->GetPawn();
		const FVector Ahead = FRotator(0, Controller->GetControlRotation().Yaw, 0).Vector();
		if (Pawn->GetActorEnableCollision())
		{
			Pawn->AddMovementInput(Ahead, 1.f); // on foot: walk, so streamed-in collision gets exercised
		}
		else
		{
			Pawn->SetActorLocation(Pawn->GetActorLocation() + Ahead * Fly * CEWorld::UnitsToCm * FMath::Min(DeltaSeconds, 0.1f));
		}
	}
	// Stream around the player's body: the camera only catches up a frame after a teleport (load door, coc), and
	// streaming around where it was (often indoors, near the origin) unloaded every cell at the destination.
	// (Unviewed on the host: round the first player out here instead; nobody here, nothing to keep.)
	const APawn* Primary = bViewed ? Controller->GetPawn() : nullptr;
	if (!bViewed && !Focus)
	{
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It && !Primary; ++It)
		{
			if (It->Get() && It->Get()->GetPawn() && IsInThisArea(It->Get()->GetPawn())) Primary = It->Get()->GetPawn();
		}
		if (!Primary) return;
	}
	const FIntPoint Center = GridAt(Focus ? *Focus : Primary ? Primary->GetActorLocation() : Controller->PlayerCameraManager->GetCameraLocation());
	if (!Focus && bViewed) UpdateAcousticSpace(Center);
	double T0 = FPlatformTime::Seconds();
	// Behind the loading screen (Focus set) streaming gets most of the frame: the spinner only needs ~20 fps.
	const int32 MaxLoading = Focus ? 16 : CVarExteriorMaxLoading.GetValueOnGameThread();
	const double Budget = Focus ? 0.05 : CVarExteriorFrameBudget.GetValueOnGameThread() / 1000.0;
	// The host also simulates the ground round every other player out here (friends roaming on their own).
	TArray<FIntPoint> Others;
	if (HasAuthority() && GetNetMode() != NM_Standalone)
	{
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			const APlayerController* Other = It->Get();
			if (Other && Other->GetPawn() && Other->GetPawn() != Primary && IsInThisArea(Other->GetPawn()))
			{
				const FIntPoint Grid = GridAt(Other->GetPawn()->GetActorLocation());
				if (Grid != Center) Others.AddUnique(Grid);
			}
		}
	}
	UpdateCells(Center, FMath::Max(0, MaxLoading - Loading.Num()), Others);
	const double T1 = FPlatformTime::Seconds();
	ContinueLoads(Center, T1 + Budget, Others);
	LastUnloadMs = (T1 - T0) * 1000.0;
	LastLoadMs = (FPlatformTime::Seconds() - T1) * 1000.0;
	if (CVarLod.GetValueOnGameThread() && bViewed)
	{
		UpdateLod(Center);
		// LOD gets what's left of the frame budget (at least a little, so it's never starved).
		ContinueLod(FMath::Max(T1 + Budget, FPlatformTime::Seconds() + (Focus ? 0.01 : 0.001)));
		if (GetNetMode() != NM_DedicatedServer) UpdateLodShadows();
	}
	FlushLodMask();
	if (!Focus && bViewed)
	{
		if (!Drifts) Drifts = MakeShared<FCEDrifts>(this);
		// The weather's wind now, not the lying snow's remembered one: everyone in a session has the same weather, so
		// the same drifts to walk on (each machine builds its own).
		Drifts->Update(Cells, Center, DriftAmount, bDriftSand, WindNow);
	}
}

bool ACEExteriorActor::IsInThisArea(const AActor* Actor) const
{
	return Actor && CEWorld::AreaSlotAt(Actor->GetActorLocation()) == AreaSlot;
}

void ACEExteriorActor::SetViewed(bool bInViewed)
{
	if (bViewed == bInViewed) return;
	bViewed = bInViewed;
	SetActorHiddenInGame(!bViewed); // (sun, sky, fog: the whole world's)
	for (const TMap<FIntPoint, TObjectPtr<ACECellActor>>* Map : { &Cells, &Loading })
	{
		for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : *Map) if (Pair.Value) Pair.Value->SetViewed(bViewed);
	}
	if (!bViewed && GrassComponents.Num()) ClearGroundGrass();
	if (bViewed) { AudioGrid = FIntPoint(MAX_int32, MAX_int32); LodCenter = FIntPoint(MAX_int32, MAX_int32); }
}

FString ACEExteriorActor::DescribeDrifts() const
{
	return Drifts ? Drifts->Describe() : FString(TEXT("Drifts: none"));
}

UTexture2D* ACEExteriorActor::GetSandTexture()
{
	if (SandTexture) return SandTexture;
	// A grain's streak: bright at its head, fading along its tail, soft across; a few specks either side (grit).
	constexpr int32 TW = 16, TH = 64;
	UTexture2D* Texture = UTexture2D::CreateTransient(TW, TH, PF_B8G8R8A8);
	if (!Texture) return nullptr;
	Texture->SRGB = true;
	FColor* Pixels = static_cast<FColor*>(Texture->GetPlatformData()->Mips[0].BulkData.Lock(LOCK_READ_WRITE));
	FRandomStream Random(7);
	for (int32 y = 0; y < TH; ++y)
	{
		for (int32 x = 0; x < TW; ++x)
		{
			const float u = (x + 0.5f) / TW * 2.f - 1.f, v = (y + 0.5f) / TH;
			const float Across = FMath::Exp(-u * u * 9.f);
			const float Along = FMath::Pow(1.f - v, 1.5f) * FMath::SmoothStep(0.f, 0.08f, v);
			float A = Across * Along;
			if (Random.FRand() < 0.04f) A = FMath::Max(A, 0.5f * Random.FRand());
			const float Shade = 0.85f + 0.15f * Random.FRand();
			Pixels[y * TW + x] = FColor(uint8(225 * Shade), uint8(190 * Shade), uint8(140 * Shade), uint8(FMath::Clamp(A, 0.f, 1.f) * 255.f));
		}
	}
	Texture->GetPlatformData()->Mips[0].BulkData.Unlock();
	Texture->UpdateResource();
	SandTexture = Texture;
	return Texture;
}

void ACEExteriorActor::EndPlay(const EEndPlayReason::Type Reason)
{
	if (UCEWorldSubsystem* Places = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr; Places && !WorldForm.IsNull())
	{
		Places->ClearCellSlot(WorldForm, AreaSlot);
	}
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this))
	{
		for (const int32 H : WeatherSoundHandles) Audio->Stop(H, 1.f);
	}
	WeatherSoundHandles.Reset();
	SetWind(FVector2D(1, 0), 0.f, FVector::ZeroVector); // still air indoors
	// What lies is kept for the next exterior (back outside after a building, the snow's still there).
	if (UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr; Subsystem && bSurfaceRestored)
	{
		Subsystem->SurfaceState = GetSurfaceState();
		Subsystem->bHasSurfaceState = true;
	}
	SurfaceWet = SurfaceSnow = SurfaceSand = 0.f;
	Drifts.Reset();
	if (UMaterialParameterCollectionInstance* Instance = WeatherCollection ? GetWorld()->GetParameterCollectionInstance(WeatherCollection) : nullptr)
	{
		Instance->SetVectorParameterValue(TEXT("Surface"), FLinearColor::Transparent); // dry indoors
		Instance->SetVectorParameterValue(TEXT("SkyCapture"), FLinearColor::Transparent);
		Instance->SetVectorParameterValue(TEXT("SkyOcclusion"), FLinearColor::Transparent);
		ApplyLook(*Instance);
	}
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Cells)
	{
		if (Pair.Value)
		{
			Pair.Value->Destroy();
		}
	}
	bUnloadedSinceTrim |= Cells.Num() > 0;
	Cells.Reset();
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Loading)
	{
		if (Pair.Value)
		{
			Pair.Value->Destroy();
		}
	}
	Loading.Reset();
	// Loads held back for the game thread to commit (ce.Cache.PendingMaxMB): let them finish.
	const FCEPendingBudget::FReleaseScope Release;
	for (FLodLoad& Load : LodLoads)
	{
		if (Load.Task.IsValid())
		{
			Load.Task.Wait();
		}
	}
	LodLoads.Reset();
	for (FLodLoad& Load : SkyLoads)
	{
		if (Load.Task.IsValid())
		{
			Load.Task.Wait();
		}
	}
	SkyLoads.Reset();
	Super::EndPlay(Reason);
}

ACECellActor* ACEExteriorActor::FindCellAt(const FVector& Location) const
{
	const TObjectPtr<ACECellActor>* Found = Cells.Find(GridAt(Location));
	return Found ? Found->Get() : nullptr;
}

ACECellActor::FActivation ACEExteriorActor::ActivateAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore)
{
	ACECellActor* Cell = nullptr;
	ACECellActor::FActivation Result = ResolveActivationAlong(Start, Direction, Reach, Ignore, &Cell);
	if (Cell) Cell->ApplyActivation(Result);
	return Result;
}

ACECellActor::FActivation ACEExteriorActor::ResolveActivationAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore, ACECellActor** OutCell) const
{
	if (OutCell) *OutCell = nullptr;
	// The viewer's cell first, then its neighbours (a door can belong to the next cell over).
	TArray<ACECellActor*> Order;
	if (ACECellActor* Here = FindCellAt(Start))
	{
		Order.Add(Here);
	}
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Cells)
	{
		const FIntPoint D = Pair.Key - GridAt(Start);
		if (Pair.Value && FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) <= 1)
		{
			Order.AddUnique(Pair.Value);
		}
	}
	for (ACECellActor* Cell : Order)
	{
		ACECellActor::FActivation Result = Cell->ResolveActivation(Start, Direction, Reach, Ignore);
		if (!Result.Description.IsEmpty())
		{
			if (OutCell) *OutCell = Cell;
			return Result;
		}
	}
	return ACECellActor::FActivation();
}

bool ACEExteriorActor::HasCell(const ACECellActor* Cell) const
{
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Cells)
	{
		if (Pair.Value == Cell) return true;
	}
	return false;
}

FIntVector ACEExteriorActor::LodObjectChunk(const FIntVector& Chunk) const
{
	const int32 MinLevel = CVarLodObjectMinLevel.GetValueOnGameThread() >= 8 ? 8 : 4;
	if (Chunk.X >= MinLevel)
	{
		return Chunk;
	}
	// The finer rings are made of whole MinLevel blocks: the block's corner chunk carries the block's objects.
	const FIntVector Parent(MinLevel, FMath::FloorToInt(double(Chunk.Y) / MinLevel) * MinLevel, FMath::FloorToInt(double(Chunk.Z) / MinLevel) * MinLevel);
	return Parent.Y == Chunk.Y && Parent.Z == Chunk.Z ? Parent : FIntVector(0, 0, 0);
}

FString ACEExteriorActor::LodPath(const FIntVector& Chunk, bool bObjects) const
{
	return FString::Printf(TEXT("meshes/terrain/%s/%s%s.%d.%d.%d.%s"), *WorldName, bObjects ? TEXT("objects/") : TEXT(""), *WorldName,
		Chunk.X, Chunk.Y, Chunk.Z, bObjects ? TEXT("bto") : TEXT("btr"));
}

void ACEExteriorActor::UpdateLod(const FIntPoint& Center)
{
	if (Center == LodCenter)
	{
		return;
	}
	LodCenter = Center;
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(Error);
	if (!Data)
	{
		return;
	}
	TArray<FString> RadiusText;
	CVarLodRadii.GetValueOnGameThread().ParseIntoArray(RadiusText, TEXT(","));
	const int32 Radius[3] = { RadiusText.IsValidIndex(0) ? FCString::Atoi(*RadiusText[0]) : 16, RadiusText.IsValidIndex(1) ? FCString::Atoi(*RadiusText[1]) : 48,
		RadiusText.IsValidIndex(2) ? FCString::Atoi(*RadiusText[2]) : 128 };
	auto Floor = [](int32 V, int32 Size) { return int32(FMath::FloorToInt(double(V) / Size)) * Size; };

	// Each level covers whole chunks of the next level up, so the rings fit together without overlap:
	// level L draws its chunks inside its region minus the region of level L/2.
	TSet<FIntPoint> Inner; // the previous level's region, as blocks the size of this level's chunks
	LodWanted.Reset();
	const int32 Levels[4] = { 4, 8, 16, 32 };
	for (int32 l = 0; l < 4; ++l)
	{
		const int32 L = Levels[l];
		const int32 Block = L * 2;
		TSet<FIntPoint> Region; // blocks of 2L (for the top level: everything, as L-sized chunks)
		const int32 Reach = l < 3 ? Radius[l] : LodMaskSize / 2;
		const int32 Step = l < 3 ? Block : L;
		for (int32 Y = Floor(Center.Y - Reach, Step); Y <= Center.Y + Reach; Y += Step)
		{
			for (int32 X = Floor(Center.X - Reach, Step); X <= Center.X + Reach; X += Step)
			{
				Region.Add(FIntPoint(X, Y));
			}
		}
		for (const FIntPoint& B : Region)
		{
			for (int32 Y = B.Y; Y < B.Y + Step; Y += L)
			{
				for (int32 X = B.X; X < B.X + Step; X += L)
				{
					if (!Inner.Contains(FIntPoint(X, Y)) && Data->GetVfs().Exists(LodPath(FIntVector(L, X, Y), false)))
					{
						LodWanted.Add(FIntVector(L, X, Y));
					}
				}
			}
		}
		// The next level's chunks are 2L: express this region in those terms.
		Inner.Reset();
		for (const FIntPoint& B : Region)
		{
			Inner.Add(FIntPoint(Floor(B.X, Block), Floor(B.Y, Block)));
		}
	}

	{
		int32 PerLevel[4] = {};
		for (const FIntVector& Chunk : LodWanted) PerLevel[FMath::FloorLog2(Chunk.X) - 2] += 1;
		UE_LOG(LogCEWorld, Verbose, TEXT("LOD around (%d, %d): %d / %d / %d / %d chunks of 4 / 8 / 16 / 32 cells"), Center.X, Center.Y,
			PerLevel[0], PerLevel[1], PerLevel[2], PerLevel[3]);
	}
	// Start loads for what's missing, nearest first (bounded, so a long jump doesn't queue everything at once).
	TArray<FIntVector> Missing;
	for (const FIntVector& Chunk : LodWanted)
	{
		if (!LodTerrain.Contains(Chunk) && !LodLoads.ContainsByPredicate([&](const FLodLoad& Load) { return Load.Chunk == Chunk; }))
		{
			Missing.Add(Chunk);
		}
	}
	Missing.Sort([&](const FIntVector& A, const FIntVector& B)
	{
		return FVector2D(A.Y + A.X / 2.0 - Center.X, A.Z + A.X / 2.0 - Center.Y).SizeSquared() < FVector2D(B.Y + B.X / 2.0 - Center.X, B.Z + B.X / 2.0 - Center.Y).SizeSquared();
	});
	const UCEAssetCache* Cache = Subsystem->GetAssetCache();
	const bool bObjects = CVarLodObjects.GetValueOnGameThread();
	for (const FIntVector& Chunk : Missing)
	{
		TArray<FString> Paths = { LodPath(Chunk, false) };
		const FIntVector ObjectChunk = LodObjectChunk(Chunk);
		const FString Objects = ObjectChunk.X ? LodPath(ObjectChunk, true) : FString();
		if (bObjects && ObjectChunk.X && Data->GetVfs().Exists(Objects))
		{
			Paths.Add(Objects);
		}
		FLodLoad& Load = LodLoads.AddDefaulted_GetRef();
		Load.Chunk = Chunk;
		TArray<FString> Normals;
		if (!LodWaterNoise.IsEmpty())
		{
			Normals.Add(LodWaterNoise);
		}
		Load.Task = AsyncPool(UCEAssetCache::GetPreparePool(), [Cache, Paths, Normals]() -> TSharedPtr<FCEPreparedAssets>
		{
			return Cache->PrepareAssets(Paths, {}, Normals);
		});
	}
}

void ACEExteriorActor::ContinueLod(double Deadline)
{
	UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache();
	for (int32 i = 0; i < LodLoads.Num() && FPlatformTime::Seconds() < Deadline; )
	{
		FLodLoad& Load = LodLoads[i];
		if (!Load.Prepared)
		{
			if (!Load.Task.IsReady())
			{
				++i;
				continue;
			}
			Load.Prepared = Load.Task.Get();
		}
		FCEAssetLoadStats Stats;
		if (!Cache->CommitAssets(*Load.Prepared, Stats, Deadline))
		{
			break;
		}
		const FIntVector Chunk = Load.Chunk;
		if (Stats.TexturesMissing + Stats.TexturesFailed + Stats.MeshesFailed > 0)
		{
			UE_LOG(LogCEWorld, Log, TEXT("LOD chunk %d.%d.%d: %d textures missing, %d failed, %d meshes failed%s%s"), Chunk.X, Chunk.Y, Chunk.Z,
				Stats.TexturesMissing, Stats.TexturesFailed, Stats.MeshesFailed, Stats.Errors.Num() ? TEXT(": ") : TEXT(""),
				Stats.Errors.Num() ? *Stats.Errors[0] : TEXT(""));
		}
		LodLoads.RemoveAt(i);
		if (!LodWanted.Contains(Chunk))
		{
			continue;
		}
		auto Place = [&](const FString& Path, const FVector& Location, bool bShadow) -> UStaticMeshComponent*
		{
			UStaticMesh* Mesh = Cache->FindMesh(Path);
			if (!Mesh)
			{
				return nullptr;
			}
			UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(this);
			Component->SetStaticMesh(Mesh);
			Component->SetMobility(EComponentMobility::Static);
			Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			// A chunk's water is part of its mesh, and would shadow itself and its bed.
			if (FStaticMeshRenderData* Render = Mesh->GetRenderData(); Render && Render->LODResources.Num())
			{
				for (FStaticMeshSection& Section : Render->LODResources[0].Sections)
				{
					const UMaterialInterface* Material = Mesh->GetMaterial(Section.MaterialIndex);
					if (Section.bCastShadow && Material && Material->GetShadingModels().HasShadingModel(MSM_SingleLayerWater))
					{
						Section.bCastShadow = false;
					}
				}
			}
			Component->SetCastShadow(bShadow);
			// Without this, virtual shadow maps drop casters past the sun's DynamicShadowDistanceMovableLight.
			Component->bCastFarShadow = true;
			Component->SetupAttachment(RootComponent);
			Component->SetWorldLocation(Location);
			Component->RegisterComponent();
			return Component;
		};
		// Terrain chunks are relative to their south-west corner; object chunks are in world space.
		LodTerrain.Add(Chunk, Place(LodPath(Chunk, false), CEWorld::ToUnrealPosition(FVector3f(Chunk.Y * FFormDatabase::CellSize, Chunk.Z * FFormDatabase::CellSize, 0.f)) + SlotOrigin,
			CVarLodShadows.GetValueOnGameThread() > 0));
		const FIntVector ObjectChunk = LodObjectChunk(Chunk);
		if (UStaticMeshComponent* Objects = ObjectChunk.X ? Place(LodPath(ObjectChunk, true), SlotOrigin, bLodObjectShadows) : nullptr)
		{
			LodObjects.Add(Chunk, Objects);
		}
	}
	// Swap out the old rings only once the new ones are all in, so nothing goes missing in between.
	if (LodLoads.Num() == 0)
	{
		for (TMap<FIntVector, TObjectPtr<UStaticMeshComponent>>* Map : { &LodTerrain, &LodObjects })
		{
			for (auto It = Map->CreateIterator(); It; ++It)
			{
				if (!LodWanted.Contains(It->Key))
				{
					if (It->Value)
					{
						It->Value->DestroyComponent();
					}
					It.RemoveCurrent();
				}
			}
		}
	}
}

double ACEExteriorActor::WaveReach(float WindStrength)
{
	// As the water material moves its surface (WAVES_WPO in Scripts/CreateMaterials.py, WaveHeight 12): its four waves'
	// shares of the height added up. Shallows have less.
	constexpr double WaveHeight = 12.0, Shares = 1.0 + 0.55 + 0.32 + 0.18;
	return WaveHeight * Shares * (0.25 + FMath::Max(0.f, WindStrength));
}

bool ACEExteriorActor::IsViewUnderwater(double Depth, double Reach, bool bNow)
{
	constexpr double Margin = 4.0; // (a floating body bobs)
	return Depth > Reach + (bNow ? 0.0 : Margin);
}

bool ACEExteriorActor::LodObjectsCastShadows(int32 Mode, float LightHeight, bool bNow)
{
	// Past the loaded cells (at least 117 m) a 20 m tree only reaches a light under 10 degrees. Kept up to 12 once on,
	// so it doesn't flip back and forth.
	return Mode >= 2 && LightHeight < FMath::Sin(FMath::DegreesToRadians(bNow ? 12.f : 10.f));
}

void ACEExteriorActor::UpdateLodShadows()
{
	const int32 Mode = CVarLodShadows.GetValueOnGameThread();
	bLodObjectShadows = LodObjectsCastShadows(Mode, float(-Sun->GetForwardVector().Z), bLodObjectShadows);
	// A change recreates the chunk's render state: a few a frame.
	int32 Left = 4;
	auto Apply = [&Left](const TMap<FIntVector, TObjectPtr<UStaticMeshComponent>>& Map, bool bShadow)
	{
		for (const auto& Pair : Map)
		{
			if (Left <= 0) return;
			if (Pair.Value && bool(Pair.Value->CastShadow) != bShadow)
			{
				Pair.Value->SetCastShadow(bShadow);
				--Left;
			}
		}
	};
	Apply(LodTerrain, Mode > 0);
	Apply(LodObjects, bLodObjectShadows);
}

void ACEExteriorActor::SetCellLoaded(const FIntPoint& Grid, bool bLoaded)
{
	const FIntPoint T = Grid - FIntPoint(LodMaskOrigin, LodMaskOrigin);
	if (T.X >= 0 && T.Y >= 0 && T.X < LodMaskSize && T.Y < LodMaskSize && LodMaskData.Num() > 0)
	{
		LodMaskData[T.Y * LodMaskSize + T.X] = bLoaded ? 255 : 0;
		bLodMaskDirty = true;
	}	bWaterMapDirty = true;
}

void ACEExteriorActor::UpdateSunWater(const FVector& Camera)
{
	if (!CVarSunUnderwater.GetValueOnGameThread())
	{
		if (Sun->LightFunctionMaterial)
		{
			Sun->SetLightFunctionMaterial(nullptr);
		}
		return;
	}
	if (!SunWaterMaterial)
	{
		UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_SunWater.M_CE_SunWater"));
		if (!Base)
		{
			return;
		}
		SunWaterMaterial = UMaterialInstanceDynamic::Create(Base, this);
		WaterMap = UTexture2D::CreateTransient(WaterMapSize, WaterMapSize, PF_R32_FLOAT);
		WaterMap->Filter = TF_Nearest;
		WaterMap->SRGB = false;
		WaterMap->AddressX = WaterMap->AddressY = TA_Clamp;
		WaterMap->UpdateResource();
		SunWaterMaterial->SetTextureParameterValue(TEXT("WaterMap"), WaterMap);
	}
	if (Sun->LightFunctionMaterial != SunWaterMaterial)
	{
		Sun->SetLightFunctionMaterial(SunWaterMaterial);
		Sun->LightFunctionFadeDistance = 1e7f; // the default fades it out (to half brightness) in the distance
		Sun->DisabledBrightness = 1.f;
		Sun->MarkRenderStateDirty();
	}
	const FIntPoint Origin = GridAt(Camera) - FIntPoint(WaterMapSize / 2, WaterMapSize / 2);
	if (Origin != WaterMapOrigin)
	{
		WaterMapOrigin = Origin;
		bWaterMapDirty = true;
	}
	// How fast sunlight fades: the water type at the camera's cell, else the worldspace's.
	const ACECellActor* Here = FindCellAt(Camera);
	const FWaterType& Type = Here && Here->GetWaterHeight().IsSet() ? Here->GetWaterType() : DefaultWater;
	// Seen from above, the water surface itself already fades what's below for the light's way down (single-layer water):
	// the light function then only adds the other half.
	SunWaterMaterial->SetScalarParameterValue(TEXT("Sigma"), CEData::WaterExtinctionPerMeter(Type) * (bUnderwater ? 1.f : 0.5f));
	SunWaterMaterial->SetScalarParameterValue(TEXT("Caustics"), CVarCaustics.GetValueOnGameThread());
	if (!bWaterMapDirty || !WaterMap->GetResource())
	{
		return;
	}
	bWaterMapDirty = false;
	// In the game a cell's water plane covers the whole cell: anything below its height there is under water.
	float* Heights = static_cast<float*>(FMemory::Malloc(WaterMapSize * WaterMapSize * sizeof(float)));
	for (int32 i = 0; i < WaterMapSize * WaterMapSize; ++i)
	{
		Heights[i] = -1e7f;
	}
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Cells)
	{
		const FIntPoint T = Pair.Key - Origin;
		if (Pair.Value && Pair.Value->GetWaterHeight().IsSet() && T.X >= 0 && T.Y >= 0 && T.X < WaterMapSize && T.Y < WaterMapSize)
		{
			Heights[T.Y * WaterMapSize + T.X] = float(Pair.Value->GetWaterHeight().GetValue());
		}
	}
	FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, WaterMapSize, WaterMapSize);
	WaterMap->UpdateTextureRegions(0, 1, Region, WaterMapSize * sizeof(float), sizeof(float), reinterpret_cast<uint8*>(Heights),
		[](uint8* Data, const FUpdateTextureRegion2D* Regions)
		{
			FMemory::Free(Data);
			delete Regions;
		});
	SunWaterMaterial->SetVectorParameterValue(TEXT("MapInfo"), FLinearColor(Origin.X, Origin.Y, float(FFormDatabase::CellSize * CEWorld::UnitsToCm), WaterMapSize));
}

void ACEExteriorActor::FlushLodMask()
{
	if (!bLodMaskDirty || !LodMask || !LodMask->GetResource())
	{
		return;
	}
	bLodMaskDirty = false;
	uint8* Copy = static_cast<uint8*>(FMemory::Malloc(LodMaskData.Num()));
	FMemory::Memcpy(Copy, LodMaskData.GetData(), LodMaskData.Num());
	FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, LodMaskSize, LodMaskSize);
	LodMask->UpdateTextureRegions(0, 1, Region, LodMaskSize, 1, Copy, [](uint8* Data, const FUpdateTextureRegion2D* Regions)
	{
		FMemory::Free(Data);
		delete Regions;
	});
}

const FWeather* ACEExteriorActor::GetWeather(const FFormKey& Form)
{
	if (Form.IsNull())
	{
		return nullptr;
	}
	if (const TOptional<FWeather>* Found = Weathers.Find(Form))
	{
		return Found->GetPtrOrNull();
	}
	TOptional<FWeather>& Entry = Weathers.Add(Form);
	FString Error;
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(Error);
	FRecordData Record;
	FWeather Weather;
	if (Data && Data->GetDatabase().Read(Form, Record, Error) && CEData::DecodeWeather(Record, Weather))
	{
		Entry = MoveTemp(Weather);
	}
	return Entry.GetPtrOrNull();
}

FImageSpace ACEExteriorActor::WeatherImageSpace(const FWeather& Weather)
{
	auto Get = [&](EWeatherTime Time) -> FImageSpace
	{
		const FFormKey Form = Weather.ImageSpaces[int32(Time)];
		if (Form.IsNull())
		{
			return FImageSpace();
		}
		TOptional<FImageSpace>* Found = ImageSpaces.Find(Form);
		if (!Found)
		{
			Found = &ImageSpaces.Add(Form);
			FString Error;
			const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
			FRecordData Record;
			FImageSpace Space;
			if (Data && Data->GetDatabase().Read(Form, Record, Error) && CEData::DecodeImageSpace(Record, Space))
			{
				*Found = Space;
				UE_LOG(LogCEWorld, Log, TEXT("Weather image space %s: exposure %.2f-%.2f, middle grey %.2f, adapt %.1f, brightness %.2f, contrast %.2f, saturation %.2f, bloom %.2f/%.2f, tint %.2f %s"),
					*Space.EditorId, Space.ExposureMin, Space.ExposureMax, Space.MiddleGray, Space.EyeAdaptSpeed, Space.Brightness, Space.Contrast, Space.Saturation,
					Space.BloomScale, Space.BloomThreshold, Space.TintAmount, *Space.Tint.ToString());
			}
		}
		return Found->IsSet() ? Found->GetValue() : FImageSpace();
	};
	EWeatherTime A, B;
	float T;
	CEData::WeatherTimeBlend(Climate, SkyHour, A, B, T);
	FImageSpace Out = Get(A);
	if (T > 0.f && B != A)
	{
		const FImageSpace To = Get(B);
		Out.EyeAdaptSpeed = FMath::Lerp(Out.EyeAdaptSpeed, To.EyeAdaptSpeed, T);
		Out.ExposureMin = FMath::Lerp(Out.ExposureMin, To.ExposureMin, T);
		Out.ExposureMax = FMath::Lerp(Out.ExposureMax, To.ExposureMax, T);
		Out.MiddleGray = FMath::Lerp(Out.MiddleGray, To.MiddleGray, T);
		Out.Saturation = FMath::Lerp(Out.Saturation, To.Saturation, T);
		Out.Brightness = FMath::Lerp(Out.Brightness, To.Brightness, T);
		Out.Contrast = FMath::Lerp(Out.Contrast, To.Contrast, T);
		Out.TintAmount = FMath::Lerp(Out.TintAmount, To.TintAmount, T);
		Out.Tint = FMath::Lerp(Out.Tint, To.Tint, T);
		Out.BloomScale = FMath::Lerp(Out.BloomScale, To.BloomScale, T);
		Out.BloomThreshold = FMath::Lerp(Out.BloomThreshold, To.BloomThreshold, T);
	}
	return Out;
}

// godrayssurvey: each of the climate's weathers, its kind and its god rays by day and night (the light shafts' scale).
void ACEExteriorActor::SurveyGodRays()
{
	const float Hour = SkyHour;
	for (const FClimate::FEntry& Entry : Climate.Weathers)
	{
		const FWeather* W = GetWeather(Entry.Weather);
		if (!W) continue;
		FString Line = FString::Printf(TEXT("%s (%s%s%s%s, chance %d):"), *W->EditorId, (W->Flags & FWeather::Pleasant) ? TEXT("pleasant ") : TEXT(""),
			(W->Flags & FWeather::Cloudy) ? TEXT("cloudy ") : TEXT(""), (W->Flags & FWeather::Rainy) ? TEXT("rainy ") : TEXT(""), (W->Flags & FWeather::Snow) ? TEXT("snow") : TEXT(""), Entry.Chance);
		for (const float H : { 13.f, 1.f })
		{
			SkyHour = H;
			FGodRays Rays;
			Line += WeatherGodRays(*W, Rays) ? FString::Printf(TEXT(" %02.0fh %s %.2f phase %.2f"), H, *Rays.EditorId, Rays.Intensity, Rays.ForwardPhase) : FString::Printf(TEXT(" %02.0fh none"), H);
		}
		UE_LOG(LogCEWorld, Log, TEXT("God rays survey: %s"), *Line);
	}
	SkyHour = Hour;
}

bool ACEExteriorActor::WeatherGodRays(const FWeather& Weather, FGodRays& Out)
{
	auto Get = [&](EWeatherTime Time) -> const FGodRays*
	{
		const FFormKey Form = Weather.GodRays[int32(Time)];
		if (Form.IsNull()) return nullptr;
		TOptional<FGodRays>* Found = GodRaysCache.Find(Form);
		if (!Found)
		{
			Found = &GodRaysCache.Add(Form);
			FString Error;
			const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
			FRecordData Record;
			FGodRays Rays;
			if (Data && Data->GetDatabase().Read(Form, Record, Error) && CEData::DecodeGodRays(Record, Rays))
			{
				*Found = Rays;
				UE_LOG(LogCEWorld, Log, TEXT("Weather god rays %s: intensity %.2f, air %s x%.2f, forward %s x%.2f phase %.2f, back %s x%.2f phase %.2f"),
					*Rays.EditorId, Rays.Intensity, *Rays.AirColor.ToString(), Rays.AirScale, *Rays.ForwardColor.ToString(), Rays.ForwardScale, Rays.ForwardPhase,
					*Rays.BackColor.ToString(), Rays.BackScale, Rays.BackPhase);
			}
		}
		return Found->IsSet() ? &Found->GetValue() : nullptr;
	};
	EWeatherTime A, B;
	float T;
	CEData::WeatherTimeBlend(Climate, SkyHour, A, B, T);
	const FGodRays* From = Get(A);
	const FGodRays* To = T > 0.f && B != A ? Get(B) : From;
	if (!From && !To) return false;
	if (!From) From = To;
	if (!To) To = From;
	Out = From->Lerp(*To, T);
	return true;
}

void ACEExteriorActor::RequestSkyTextures(const FWeather& Weather)
{
	TArray<FString> Paths;
	for (const FWeather::FCloudLayer& Layer : Weather.Clouds)
	{
		if (Layer.bEnabled)
		{
			Paths.Add(Layer.Texture);
		}
	}
	RequestTextures(Paths);
}

void ACEExteriorActor::RequestTextures(const TArray<FString>& Requested)
{
	TArray<FString> Paths;
	for (const FString& Path : Requested)
	{
		if (!Path.IsEmpty() && !SkyTexturesRequested.Contains(Path))
		{
			SkyTexturesRequested.Add(Path);
			Paths.Add(Path);
		}
	}
	if (Paths.Num() > 0)
	{
		const UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache();
		FLodLoad& Load = SkyLoads.AddDefaulted_GetRef();
		Load.Task = AsyncPool(UCEAssetCache::GetPreparePool(), [Cache, Paths]() -> TSharedPtr<FCEPreparedAssets>
		{
			return Cache->PrepareAssets({}, Paths, {});
		});
	}
}

FFormKey ACEExteriorActor::PickWeather(float Random) const
{
	const int32 Index = CEData::PickWeather(Climate, Random);
	return Climate.Weathers.IsValidIndex(Index) ? Climate.Weathers[Index].Weather : FFormKey();
}

const TCHAR* WorldWeatherName(ECEWorldWeather Mode)
{
	switch (Mode)
	{
	case ECEWorldWeather::Winter: return TEXT("Winter Wonderland");
	case ECEWorldWeather::Gloom: return TEXT("Fog Gloom");
	case ECEWorldWeather::Storms: return TEXT("Rain and Storms");
	case ECEWorldWeather::Sand: return TEXT("Sand Storms");
	default: return TEXT("Climate");
	}
}

ECEWorldWeather ParseWorldWeather(const FString& Text)
{
	if (Text.Contains(TEXT("winter")) || Text.Contains(TEXT("snow")) || Text == TEXT("1")) return ECEWorldWeather::Winter;
	if (Text.Contains(TEXT("gloom")) || Text.Contains(TEXT("fog")) || Text == TEXT("2")) return ECEWorldWeather::Gloom;
	if (Text.Contains(TEXT("sand")) || Text.Contains(TEXT("dust")) || Text == TEXT("4")) return ECEWorldWeather::Sand;
	if (Text.Contains(TEXT("storm")) || Text.Contains(TEXT("rain")) || Text == TEXT("3")) return ECEWorldWeather::Storms;
	return ECEWorldWeather::Climate;
}

namespace
{
	/** Weathers made for one place or event (radiation storms, quest memories, DLC lands, tests): not for every day. */
	bool IsSpecialWeather(const FString& EditorId)
	{
		static const TCHAR* Words[] = { TEXT("Rad"), TEXT("MQ"), TEXT("VR"), TEXT("Test"), TEXT("Interior"), TEXT("Memory"), TEXT("Prewar"),
			TEXT("PreWar"), TEXT("Institute"), TEXT("Glowing"), TEXT("Fire"), TEXT("Dust"), TEXT("Ash"), TEXT("Nuka"), TEXT("DLC0") };
		for (const TCHAR* Word : Words) if (EditorId.Contains(Word, ESearchCase::CaseSensitive)) return true;
		return false;
	}

	bool IsRealSnow(const FPrecipitation& P)
	{
		return P.Type == FPrecipitation::EType::Snow && !P.EditorId.Contains(TEXT("Ash")) && !P.EditorId.Contains(TEXT("Dust"));
	}

	bool IsDustName(const FString& EditorId)
	{
		return EditorId.Contains(TEXT("Dust")) || EditorId.Contains(TEXT("Sand"));
	}

	/** Our own blown sand for Sand Storms, as a precipitation type (no plugin has this name). */
	const FFormKey& SandParticles()
	{
		static const FFormKey Key(FName(TEXT("CommonwealthEngine:Sand")), 1);
		return Key;
	}
}

bool ACEExteriorActor::FitsWorldWeather(ECEWorldWeather Mode, const FFormKey& Form)
{
	if (Mode == ECEWorldWeather::Climate) return true;
	const FWeather* W = GetWeather(Form);
	if (!W) return false;
	const FPrecipitationType* P = W->Precipitation.IsNull() ? nullptr : GetPrecipitation(W->Precipitation);
	const bool bSnow = P && IsRealSnow(P->Data);
	const bool bRain = P && P->Data.Type == FPrecipitation::EType::Rain && !P->Data.EditorId.Contains(TEXT("Dust"));
	// Sand storms: dust weathers (a mod's, or a DLC's), radiation and story ones aside.
	if (Mode == ECEWorldWeather::Sand)
	{
		const bool bDusty = IsDustName(W->EditorId) || (P && IsDustName(P->Data.EditorId));
		return bDusty && !bSnow && !W->EditorId.Contains(TEXT("Rad"), ESearchCase::CaseSensitive) && !W->EditorId.Contains(TEXT("MQ"), ESearchCase::CaseSensitive)
			&& !W->EditorId.Contains(TEXT("Test"), ESearchCase::CaseSensitive) && !W->EditorId.Contains(TEXT("Interior"), ESearchCase::CaseSensitive);
	}
	if (IsSpecialWeather(W->EditorId)) return false;
	switch (Mode)
	{
	case ECEWorldWeather::Winter: return bSnow;
	case ECEWorldWeather::Storms: return bRain;
	case ECEWorldWeather::Gloom:
	{
		// Grey fog: radiation fogs are tinted (and mods rename them, so the name can't tell).
		const FColor FogColor = W->Colors[int32(EWeatherColor::FogFar)][int32(EWeatherTime::Day)];
		const FLinearColor Hsv = FLinearColor(FogColor).LinearRGBToHSV();
		// ...and light: a grey murk by day, not a black one (night-only and cave weathers).
		const FColor Sky = W->Colors[int32(EWeatherColor::SkyUpper)][int32(EWeatherTime::Day)];
		return !bSnow && !bRain && W->DayFog.Far <= CVarGloomFogFar.GetValueOnGameThread() && Hsv.G < 0.35f && Hsv.B > 0.03f
			&& FLinearColor(Sky).GetLuminance() > 0.015f;
	}
	default: return true;
	}
}

bool ACEExteriorActor::IsStoryWeather(const FFormKey& Form)
{
	const FWeather* W = GetWeather(Form);
	return W && IsSpecialWeather(W->EditorId);
}

FFormKey ACEExteriorActor::PickWorldWeather(ECEWorldWeather Mode, float Random)
{
	if (Mode == ECEWorldWeather::Climate) return PickWeather(Random);
	const TArray<FFormKey> Fit = WorldWeatherChoices(Mode);
	return Fit.IsEmpty() ? FFormKey() : Fit[FMath::Clamp(int32(Random * Fit.Num()), 0, Fit.Num() - 1)];
}

bool ACEExteriorActor::IsWorldWeatherChoice(ECEWorldWeather Mode, const FFormKey& Weather)
{
	if (Mode == ECEWorldWeather::Climate) return true;
	const TArray<FFormKey> Fit = WorldWeatherChoices(Mode);
	return Fit.IsEmpty() || Fit.Contains(Weather);
}

TArray<FFormKey> ACEExteriorActor::WorldWeatherChoices(ECEWorldWeather Mode)
{
	if (Mode == ECEWorldWeather::Climate) return {};
	// The climate's own first (made for this land), else the load order's.
	TArray<FFormKey> Fit;
	for (const FClimate::FEntry& Entry : Climate.Weathers)
	{
		if (FitsWorldWeather(Mode, Entry.Weather)) Fit.AddUnique(Entry.Weather);
	}
	if (Fit.IsEmpty())
	{
		TArray<FFormKey>* Cached = WorldWeatherCandidates.Find(uint8(Mode));
		if (!Cached)
		{
			Cached = &WorldWeatherCandidates.Add(uint8(Mode));
			FString Error;
			const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
			if (Data)
			{
				for (const FFormKey& Form : Data->GetDatabase().GetFormsOfType(CEData::MakeTag("WTHR")))
				{
					if (FitsWorldWeather(Mode, Form)) Cached->Add(Form);
				}
			}
			FString Names;
			for (const FFormKey& Form : *Cached) Names += FString::Printf(TEXT(" %s(%s, fog %.0f)"), *GetWeather(Form)->EditorId, *Form.ToString(), GetWeather(Form)->DayFog.Far);
			UE_LOG(LogCEWorld, Log, TEXT("World weather %s: %d weathers in the load order fit (none in this climate):%s"), WorldWeatherName(Mode), Cached->Num(), *Names);
		}
		Fit = *Cached;
	}
	if (Fit.IsEmpty() && Mode == ECEWorldWeather::Gloom)
	{
		// No fog weather anywhere: the climate's calmest, foggiest (the setting thickens the fog itself).
		for (const FClimate::FEntry& Entry : Climate.Weathers)
		{
			const FWeather* W = GetWeather(Entry.Weather);
			if (W && !IsSpecialWeather(W->EditorId) && !(W->Flags & (FWeather::Rainy | FWeather::Snow | FWeather::Thunder)) && W->Precipitation.IsNull())
			{
				Fit.Add(Entry.Weather);
			}
		}
	}
	if (Fit.IsEmpty() && Mode == ECEWorldWeather::Sand)
	{
		// No dust weather anywhere (the base game's Commonwealth has none): the climate's dry, clear weathers, the
		// windiest first (the setting brings the sand itself).
		for (const FClimate::FEntry& Entry : Climate.Weathers)
		{
			const FWeather* W = GetWeather(Entry.Weather);
			if (W && !IsSpecialWeather(W->EditorId) && !(W->Flags & (FWeather::Rainy | FWeather::Snow | FWeather::Thunder)) && W->Precipitation.IsNull())
			{
				Fit.AddUnique(Entry.Weather);
			}
		}
		Fit.Sort([this](const FFormKey& A, const FFormKey& B) { return GetWeather(A)->WindSpeed > GetWeather(B)->WindSpeed; });
		Fit.SetNum(FMath::Min(Fit.Num(), 3));
	}
	if (Mode == ECEWorldWeather::Gloom && !Fit.IsEmpty())
	{
		// The thickest fogs.
		Fit.Sort([this](const FFormKey& A, const FFormKey& B) { return GetWeather(A)->DayFog.Far < GetWeather(B)->DayFog.Far; });
		Fit.SetNum(FMath::Min(Fit.Num(), 3));
	}
	return Fit;
}

FFormKey ACEExteriorActor::FindFallbackSnow()
{
	if (FallbackSnow.IsSet()) return FallbackSnow.GetValue();
	FallbackSnow = FFormKey();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Data) return FFormKey();
	for (const FFormKey& Form : Data->GetDatabase().GetFormsOfType(CEData::MakeTag("SPGD")))
	{
		FRecordData R;
		FPrecipitation P;
		if (Data->GetDatabase().Read(Form, R, Error) && CEData::DecodePrecipitation(R, P) && IsRealSnow(P))
		{
			FallbackSnow = Form;
			break;
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("World weather: snow particles for weathers without their own: %s"),
		FallbackSnow->IsNull() ? TEXT("none in the load order (snow lies, none falls)") : *FallbackSnow->ToString());
	return FallbackSnow.GetValue();
}

void ACEExteriorActor::ApplyWorldLook()
{
	if (!WeatherCollection)
	{
		WeatherCollection = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/CEWorld/Materials/MPC_CE_Weather.MPC_CE_Weather"));
	}
	UMaterialParameterCollectionInstance* Instance = WeatherCollection ? GetWorld()->GetParameterCollectionInstance(WeatherCollection) : nullptr;
	if (!Instance) return;
	// (bare trees, thinned ground plants, ice on water, frost on what's left), each 0..1.
	FLinearColor Look(0, 0, 0, 0);
	if (WorldWeather == ECEWorldWeather::Winter)
	{
		const float Bare = FMath::Clamp(CVarWinterBare.GetValueOnGameThread(), 0.f, 1.f);
		Look = FLinearColor(Bare, Bare, 1.f, 1.f);
	}
	else if (WorldWeather == ECEWorldWeather::Gloom)
	{
		Look = FLinearColor(1.f, 0.f, 0.f, 0.f);
	}
	else if (WorldWeather == ECEWorldWeather::Sand)
	{
		// Dust bowl: half the trees stripped, the ground plants thinned.
		Look = FLinearColor(0.5f, 0.6f, 0.f, 0.f);
	}
	Instance->SetVectorParameterValue(TEXT("World"), Look);
	// The ice the look shows is solid underfoot.
	const bool bFrozen = Look.B >= 0.5f;
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Cell : Cells)
	{
		if (Cell.Value)
		{
			Cell.Value->SetWaterFrozen(bFrozen);
			// Foliage species (Megaplants) lose their leaves as the game's trees do.
			Cell.Value->SetFoliageBare(Look.R);
		}
	}
}

bool ACEExteriorActor::ClimateHas(const FFormKey& Weather) const
{
	for (const auto& Entry : Climate.Weathers) if (Entry.Weather == Weather) return true;
	return false;
}

FString ACEExteriorActor::GetWeatherName(const FFormKey& Form)
{
	const FWeather* Weather = GetWeather(Form);
	return Weather ? Weather->EditorId : FString();
}

FFormKey ACEExteriorActor::FindWeather(const FString& Name)
{
	for (const FClimate::FEntry& Entry : Climate.Weathers)
	{
		if (GetWeatherName(Entry.Weather).Equals(Name, ESearchCase::IgnoreCase))
		{
			return Entry.Weather;
		}
	}
	FString Plugin, Id;
	if (Name.Split(TEXT(":"), &Plugin, &Id))
	{
		const FFormKey Form(FName(*Plugin), uint32(FCString::Strtoui64(*Id, nullptr, 16)) & 0xFFFFFF);
		if (GetWeather(Form))
		{
			return Form;
		}
	}
	return FFormKey();
}

void ACEExteriorActor::TickWeatherSounds()
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	const double Now = FPlatformTime::Seconds();
	if (SkyWeather != SoundWeather)
	{
		for (const int32 H : WeatherSoundHandles) Audio->Stop(H, 4.f);
		WeatherSoundHandles.Reset();
		ThunderSound = FFormKey();
		SoundWeather = SkyWeather;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
		const FWeather* W = GetWeather(SkyWeather);
		Audio->SetWeatherFlags(W ? W->Flags : 0);
		for (int32 i = 0; Data && W && i < W->Sounds.Num(); ++i)
		{
			// A sound marker (SOUN) stands for its descriptor.
			FFormKey Sound = W->Sounds[i].Sound;
			FRecordData R;
			if (Data->GetDatabase().Read(Sound, R, Error) && R.Type == CEData::MakeTag("SOUN")) Sound = R.GetFormKey(CEData::MakeTag("SDSC"));
			// Weathers also list what they sound like from indoors (rain on a roof: conditions we don't evaluate);
			// out here, only the outdoor ones.
			FRecordData Descriptor;
			if (Data->GetDatabase().Read(Sound, Descriptor, Error) && Descriptor.GetString(CEData::MakeTag("EDID")).Contains(TEXT("Interior"))) continue;
			if (W->Sounds[i].Type == 3)
			{
				ThunderSound = Sound;
				continue;
			}
			if (const int32 H = Audio->Play2D(Sound)) WeatherSoundHandles.Add(H);
		}
	}
	if (ThunderSound.IsNull() || SkyBlend <= 0.5f) { PendingThunderAt = -1.0; return; }
	// No lightning to follow: a roll from the shared clock, the same on every machine.
	if (LightningAmountNow <= 0.f)
	{
		const AGameStateBase* State = GetWorld()->GetGameState();
		const double Shared = State ? State->GetServerWorldTimeSeconds() : GetWorld()->GetTimeSeconds();
		const int64 Slot = int64(Shared / 20.0);
		const uint32 Roll = GetTypeHash(Slot * 2654435761ll);
		const double At = double(Slot) * 20.0 + double(Roll % 2000u) / 100.0;
		if (Slot != LastThunderSlot && Shared >= At)
		{
			LastThunderSlot = Slot;
			if (Roll % 3u != 0u) { PendingThunderAt = Now; PendingThunderVolume = 0.5f + float((Roll >> 12) % 50u) / 100.f; }
		}
	}
	if (PendingThunderAt >= 0.0 && Now >= PendingThunderAt)
	{
		Audio->Play2D(ThunderSound, PendingThunderVolume);
		PendingThunderAt = -1.0;
	}
}

void ACEExteriorActor::SetSky(float Hour, const FFormKey& Weather, const FFormKey& Previous, float Blend)
{
	SkyHour = Hour;
	SkyWeather = Weather;
	SkyPrevious = Previous.IsNull() ? Weather : Previous;
	SkyBlend = FMath::Clamp(Blend, 0.f, 1.f);
}

const ACEExteriorActor::FPrecipitationType* ACEExteriorActor::GetPrecipitation(const FFormKey& Form)
{
	if (Form.IsNull())
	{
		return nullptr;
	}
	if (const TOptional<FPrecipitationType>* Found = Precipitations.Find(Form))
	{
		return Found->GetPtrOrNull();
	}
	TOptional<FPrecipitationType>& Entry = Precipitations.Add(Form);
	if (Form == SandParticles())
	{
		// Grit on the wind: short streaks flying flat, a dense cloud of them (texture: GetSandTexture).
		FPrecipitationType Sand;
		Sand.Data.EditorId = TEXT("CESandStorm");
		Sand.Data.Type = FPrecipitation::EType::Rain;
		Sand.Data.Gravity = 60.f;
		Sand.Data.SwirlMin = 5.f;
		Sand.Data.SwirlMax = 25.f;
		Sand.Data.RotationVelocity = 90.f;
		Sand.Data.BoxSize = 900.f;
		Sand.Data.Density = 18.f;
		Entry = MoveTemp(Sand);
		return Entry.GetPtrOrNull();
	}
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	FRecordData Record;
	FPrecipitationType Type;
	if (!Data || !Data->GetDatabase().Read(Form, Record, Error) || !CEData::DecodePrecipitation(Record, Type.Data))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Precipitation %s: %s"), *Form.ToString(), Error.IsEmpty() ? TEXT("not shader particle geometry") : *Error);
		return nullptr;
	}
	// The particle texture comes from the effect material (.bgem).
	TArray64<uint8> Bytes;
	FEffectMaterialFile Material;
	if (Data->GetVfs().ReadFile(Type.Data.Material, Bytes, Error) && CEData::ReadEffectMaterialFile(Bytes, Material, Error))
	{
		Type.Texture = Material.BaseTexture;
		RequestTextures({ Type.Texture });
	}
	else
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Precipitation %s: material %s: %s"), *Type.Data.EditorId, *Type.Data.Material, *Error);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Precipitation %s: %s, falls %.0f, box %.0f, density %.1f, texture %s"), *Type.Data.EditorId,
		Type.Data.Type == FPrecipitation::EType::Snow ? TEXT("snow") : TEXT("rain"), Type.Data.Gravity, Type.Data.BoxSize, Type.Data.Density, *Type.Texture);
	Entry = MoveTemp(Type);
	return Entry.GetPtrOrNull();
}

UStaticMesh* ACEExteriorActor::BuildPrecipitationMesh()
{
	// Every quad is one particle: tiny real quads (degenerate ones may be dropped by the build), the material moves
	// and sizes them. TexCoord0 = corner, TexCoord1 = seed xy, TexCoord2 = (seed z, index / count).
	FMeshDescription Description;
	FStaticMeshAttributes Attributes(Description);
	Attributes.Register();
	TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
	TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
	UVs.SetNumChannels(3);
	const FPolygonGroupID Group = Description.CreatePolygonGroup();
	Attributes.GetPolygonGroupMaterialSlotNames()[Group] = TEXT("Precipitation");
	Description.ReserveNewVertices(MaxPrecipitation * 4);
	Description.ReserveNewVertexInstances(MaxPrecipitation * 4);
	Description.ReserveNewPolygons(MaxPrecipitation * 2);
	FRandomStream Random(0x5EED);
	static const FVector2f Corners[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
	for (int32 i = 0; i < MaxPrecipitation; ++i)
	{
		const FVector2f Seed(Random.GetFraction(), Random.GetFraction());
		const FVector2f Seed2(Random.GetFraction(), (i + 0.5f) / MaxPrecipitation);
		FVertexInstanceID Quad[4];
		for (int32 c = 0; c < 4; ++c)
		{
			const FVertexID Vertex = Description.CreateVertex();
			Positions[Vertex] = FVector3f(Corners[c].X - 0.5f, 0.f, Corners[c].Y - 0.5f);
			Quad[c] = Description.CreateVertexInstance(Vertex);
			UVs.Set(Quad[c], 0, Corners[c]);
			UVs.Set(Quad[c], 1, Seed);
			UVs.Set(Quad[c], 2, Seed2);
			Normals[Quad[c]] = FVector3f(0, -1, 0);
		}
		Description.CreateTriangle(Group, { Quad[0], Quad[1], Quad[2] });
		Description.CreateTriangle(Group, { Quad[0], Quad[2], Quad[3] });
	}
	UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
	Mesh->GetStaticMaterials().Emplace(nullptr, TEXT("Precipitation"));
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	Params.bBuildSimpleCollision = false;
	UCEAssetCache::InitUVDensities(*Mesh);
	if (!Mesh->BuildFromMeshDescriptions({ &Description }, Params))
	{
		return nullptr;
	}
	// The particles are moved anywhere within the box round the camera.
	Mesh->SetExtendedBounds(FBoxSphereBounds(FVector::ZeroVector, FVector(10000.0), 17321.0));
	return Mesh;
}

bool ACEExteriorActor::UpdatePrecipitationOcclusion(const FVector& Camera, FLinearColor& OutInfo)
{
	if (!CVarPrecipOcclusion.GetValueOnGameThread())
	{
		return false;
	}
	const double Size = FMath::Max(500.f, CVarPrecipOcclusionSize.GetValueOnGameThread());
	const int32 Resolution = FMath::Clamp(CVarPrecipOcclusionResolution.GetValueOnGameThread(), 64, 2048);
	const double Height = 5000.0; // capture from this far above the camera
	if (!PrecipitationCapture)
	{
		// The shared asset: every surface material reads it too (where rain wets and snow settles).
		PrecipitationDepth = LoadObject<UTextureRenderTarget2D>(nullptr, TEXT("/CEWorld/Materials/RT_CE_SkyDepth.RT_CE_SkyDepth"));
		if (!PrecipitationDepth)
		{
			PrecipitationDepth = NewObject<UTextureRenderTarget2D>(this);
		}
		PrecipitationDepth->RenderTargetFormat = RTF_R32f;
		PrecipitationDepth->ClearColor = FLinearColor(1e6f, 0, 0, 0);
		PrecipitationDepth->ResizeTarget(Resolution, Resolution);
		PrecipitationDepth->UpdateResourceImmediate(true);
		USceneCaptureComponent2D* Capture = NewObject<USceneCaptureComponent2D>(this);
		Capture->ProjectionType = ECameraProjectionMode::Orthographic;
		Capture->OrthoWidth = Size;
		Capture->CaptureSource = SCS_SceneDepth;
		Capture->TextureTarget = PrecipitationDepth;
		Capture->bCaptureEveryFrame = false;
		Capture->bCaptureOnMovement = false;
		Capture->bAlwaysPersistRenderingState = false;
		Capture->MaxViewDistanceOverride = Height * 4.0;
		// Depth only: skip what doesn't change it.
		Capture->ShowFlags.SetLighting(false);
		Capture->ShowFlags.SetPostProcessing(false);
		Capture->ShowFlags.SetFog(false);
		Capture->ShowFlags.SetAtmosphere(false);
		Capture->ShowFlags.SetTranslucency(false);
		Capture->ShowFlags.SetParticles(false);
		Capture->ShowFlags.SetDynamicShadows(false);
		Capture->ShowFlags.SetAmbientOcclusion(false);
		Capture->ShowFlags.SetGlobalIllumination(false);
		Capture->ShowFlags.SetReflectionEnvironment(false);
		Capture->ShowFlags.SetScreenSpaceReflections(false);
		Capture->ShowFlags.SetDecals(false);
		// Characters don't roof themselves: their own heads would keep their bodies dry.
		Capture->ShowFlags.SetSkeletalMeshes(false);
		Capture->SetAbsolute(true, true, true);
		Capture->SetWorldRotation(FRotator(-90.0, 0.0, 0.0));
		Capture->RegisterComponent();
		Capture->HiddenComponents.Add(SkyDome);
		PrecipitationCapture = Capture;
	}
	// Re-capture after moving a little (snapped to whole texels so edges don't crawl) or every second (cells stream in).
	const double Texel = Size / Resolution;
	const FVector Snapped(FMath::GridSnap(Camera.X, Texel), FMath::GridSnap(Camera.Y, Texel), Camera.Z);
	const double Now = GetWorld()->GetTimeSeconds();
	if (FVector::Dist2D(Snapped, PrecipitationCaptureAt) > Size * 0.1 || FMath::Abs(Camera.Z - PrecipitationCaptureAt.Z) > 1000.0
		|| Now - PrecipitationCaptureTime > 1.0)
	{
		PrecipitationCaptureAt = Snapped;
		PrecipitationCaptureTime = Now;
		PrecipitationCapture->OrthoWidth = Size;
		PrecipitationCapture->SetWorldLocation(FVector(Snapped.X, Snapped.Y, Camera.Z + Height));
		PrecipitationCapture->CaptureScene();
		if (CVarPrecipOcclusionDebug.GetValueOnGameThread())
		{
			TArray<FLinearColor> Pixels;
			if (FRenderTarget* Target = PrecipitationDepth->GameThread_GetRenderTargetResource(); Target && Target->ReadLinearColorPixels(Pixels) && Pixels.Num() > 0)
			{
				float Min = FLT_MAX, Max = -FLT_MAX;
				for (const FLinearColor& P : Pixels) { Min = FMath::Min(Min, P.R); Max = FMath::Max(Max, P.R); }
				// Greyscale PGM next to the screenshots: white = high (near the capture), image as sampled (u right, v down).
				TArray<uint8> Pgm;
				const FString Header = FString::Printf(TEXT("P5 %d %d 255\n"), Resolution, Resolution);
				Pgm.Append((const uint8*)TCHAR_TO_ANSI(*Header), Header.Len());
				for (const FLinearColor& P : Pixels) Pgm.Add(uint8(FMath::Clamp(255.f - (P.R - Min) / FMath::Max(Max - Min, 1.f) * 255.f, 0.f, 255.f)));
				FFileHelper::SaveArrayToFile(Pgm, *FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Shots"), TEXT("roofcapture.pgm")));
				UE_LOG(LogCEWorld, Log, TEXT("Roof capture at %s: depth min %.1f max %.1f centre %.1f (camera %.0f below the capture)"), *PrecipitationCaptureAt.ToString(),
					Min, Max, Pixels[Pixels.Num() / 2 + Resolution / 2].R, Height);
			}
		}
	}
	// Relative to the camera: the material works in camera-relative space.
	OutInfo = FLinearColor(PrecipitationCaptureAt.X - Camera.X, PrecipitationCaptureAt.Y - Camera.Y, Size, PrecipitationCaptureAt.Z + Height - Camera.Z);
	return true;
}

void ACEExteriorActor::UpdatePrecipitation(const FVector& Camera, const FWeather& Current, const FWeather* Previous, const FWeatherSample& Sample)
{
	float Amounts[2];
	CEData::PrecipitationAmounts(Previous, Current, SkyBlend, Amounts[1], Amounts[0]);
	FFormKey Forms[2] = { Current.Precipitation, Previous ? Previous->Precipitation : FFormKey() };
	// Winter over a weather without snow of its own (the base game has none): snow falls in its place.
	if (WorldWeather == ECEWorldWeather::Winter)
	{
		for (int32 w = 0; w < 2; ++w)
		{
			const FPrecipitationType* Own = Forms[w].IsNull() ? nullptr : GetPrecipitation(Forms[w]);
			if (Own && IsRealSnow(Own->Data)) continue;
			const FFormKey Snow = FindFallbackSnow();
			if (Snow.IsNull()) break;
			Forms[w] = Snow;
			if (w == 0) Amounts[0] = FMath::Max(Amounts[0], Previous ? SkyBlend : 1.f);
		}
	}
	// Sand storms: our blown sand in the current weather's place.
	if (WorldWeather == ECEWorldWeather::Sand)
	{
		Forms[0] = SandParticles();
		Amounts[0] = 1.f;
	}
	const float Winds[2] = { Current.WindSpeed, Previous ? Previous->WindSpeed : 0.f };
	const float WindDirs[2] = { Current.WindDirection, Previous ? Previous->WindDirection : 0.f };
	if (!CVarPrecipitation.GetValueOnGameThread())
	{
		Amounts[0] = Amounts[1] = 0.f;
	}

	// Each layer keeps showing the same precipitation while it can (its particles don't jump).
	int32 Slot[2] = { INDEX_NONE, INDEX_NONE };
	for (int32 w = 0; w < 2; ++w)
	{
		if (Amounts[w] <= 0.001f || Forms[w].IsNull() || (w == 1 && Forms[1] == Forms[0]))
		{
			continue;
		}
		for (int32 l = 0; l < 2; ++l)
		{
			if (PrecipitationShown[l] == Forms[w]) Slot[w] = l;
		}
	}
	for (int32 w = 0; w < 2; ++w)
	{
		if (Slot[w] == INDEX_NONE && Amounts[w] > 0.001f && !Forms[w].IsNull() && !(w == 1 && Forms[1] == Forms[0]))
		{
			const int32 Taken = Slot[1 - w];
			Slot[w] = Taken == 0 ? 1 : 0;
			PrecipitationShown[Slot[w]] = Forms[w];
			for (int32 c = 0; c < PrecipCascades; ++c) PrecipitationPhase[Slot[w] * PrecipCascades + c] = FVector::ZeroVector;
		}
	}
	if (Forms[1] == Forms[0])
	{
		Amounts[0] = FMath::Max(Amounts[0], Amounts[1]);
	}

	const float DeltaSeconds = GetWorld()->GetDeltaSeconds();
	const FLinearColor Light = (Sample.Colors[int32(EWeatherColor::Ambient)] + Sample.Colors[int32(EWeatherColor::Sunlight)] * 0.5f + LightningNow * 0.5f)
		* CVarPrecipBrightness.GetValueOnGameThread();
	UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache();
	bool bShown[2] = { false, false };
	FLinearColor OcclusionInfo(0, 0, 1, 0);
	const bool bAny = (Slot[0] != INDEX_NONE && Amounts[0] > 0.001f) || (Slot[1] != INDEX_NONE && Amounts[1] > 0.001f);
	// The roof capture also tells surfaces where they're sheltered (from the weather while they're wet or snowy, and
	// from the sky's light always).
	const bool bOcclusion = (bAny || SurfaceWet > 0.005f || SurfaceSnow > 0.005f || CVarSkyOcclusion.GetValueOnGameThread() > 0.f)
		&& UpdatePrecipitationOcclusion(Camera, OcclusionInfo);
	{
		float Rain = 0.f, Snow = 0.f, Sand = 0.f;
		for (int32 w = 0; w < 2; ++w)
		{
			const FPrecipitationType* Type = Slot[w] == INDEX_NONE ? nullptr : GetPrecipitation(Forms[w]);
			if (Type && Amounts[w] > 0.001f)
			{
				// Snow weathers' particles are snow; ash (also drawn as flakes) neither wets nor settles; dust and sand
				// (drawn as rain) settle as sand.
				const bool bSnowType = Type->Data.Type == FPrecipitation::EType::Snow;
				const bool bDust = IsDustName(Type->Data.EditorId) || Forms[w] == SandParticles();
				const bool bAsh = Type->Data.EditorId.Contains(TEXT("Ash"));
				if (bDust) Sand = FMath::Max(Sand, Amounts[w]);
				else if (bSnowType && !bAsh) Snow = FMath::Max(Snow, Amounts[w]);
				else if (!bSnowType) Rain = FMath::Max(Rain, Amounts[w]);
			}
		}
		RainfallNow = Rain;
		SandfallNow = Sand;
		ApplySurfaceWeather(Rain, Snow, Sand, OcclusionInfo, bOcclusion, Camera);
	}
	for (int32 w = 0; w < 2; ++w)
	{
		const int32 l = Slot[w];
		const FPrecipitationType* Type = l == INDEX_NONE ? nullptr : GetPrecipitation(Forms[w]);
		const bool bSandLayer = Forms[w] == SandParticles();
		UTexture2D* Texture = bSandLayer ? GetSandTexture() : (Type ? Cache->FindTexture(Type->Texture) : nullptr);
		if (!Texture)
		{
			continue;
		}
		if (!PrecipitationMesh)
		{
			PrecipitationMesh = BuildPrecipitationMesh();
			if (!PrecipitationMesh)
			{
				return;
			}
		}
		for (int32 c = 0; c < PrecipCascades; ++c)
		{
			const int32 k = l * PrecipCascades + c;
			if (PrecipitationLayers[k]) continue;
			UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Precip.M_CE_Precip"));
			if (!Base)
			{
				UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_Precip missing - run Scripts\\CreateMaterials.ps1"));
				CVarPrecipitation->Set(false);
				return;
			}
			UStaticMeshComponent* Layer = NewObject<UStaticMeshComponent>(this);
			Layer->SetMobility(EComponentMobility::Movable);
			Layer->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Layer->SetCastShadow(false);
			Layer->bAffectDistanceFieldLighting = false;
			Layer->bVisibleInRayTracing = false;
			Layer->bAffectDynamicIndirectLighting = false;
			Layer->SetStaticMesh(PrecipitationMesh);
			PrecipitationMaterials[k] = UMaterialInstanceDynamic::Create(Base, this);
			Layer->SetMaterial(0, PrecipitationMaterials[k]);
			Layer->SetAbsolute(true, true, true);
			Layer->RegisterComponent();
			PrecipitationLayers[k] = Layer;
		}
		const FPrecipitation& P = Type->Data;
		const bool bSnow = P.Type == FPrecipitation::EType::Snow;
		const double Box = P.BoxSize * CEWorld::UnitsToCm;
		// Drift with the wind (game heading, 0 north, clockwise; game north is Unreal -Y).
		const double WindDir = FMath::DegreesToRadians(WindDirs[w]);
		const double Wind = Winds[w] * CVarPrecipWind.GetValueOnGameThread() * CEWorld::UnitsToCm;
		FVector Fall(FMath::Sin(WindDir) * Wind, -FMath::Cos(WindDir) * Wind, -P.Gravity * CEWorld::UnitsToCm);
		FVector2f Size = bSnow
			? FVector2f(P.SizeX, P.SizeY) * CEWorld::UnitsToCm * CVarPrecipFlake.GetValueOnGameThread()
			: FVector2f(P.SizeX * CEWorld::UnitsToCm * CVarPrecipRainWidth.GetValueOnGameThread(), P.SizeY * P.Gravity * CVarPrecipStreak.GetValueOnGameThread() * CEWorld::UnitsToCm);
		if (bSandLayer)
		{
			// Flat along the wind now, fast, a little gravity: grains streaking past (about a frame's travel long).
			const double Speed = CVarSandWind.GetValueOnGameThread();
			Fall = FVector(WindNow.X * Speed, WindNow.Y * Speed, -P.Gravity * CEWorld::UnitsToCm);
			Size = FVector2f(0.6f, FMath::Clamp(float(Speed) / 100.f, 6.f, 40.f));
		}

		// Each cascade is the same box scaled up: as many particles in a bigger box, so its shell adds about as many on
		// screen as the near one does; flakes grow with the square root of the scale so distant ones still read.
		float Scale = 1.f;
		for (int32 c = 0; c < PrecipCascades; ++c, Scale *= 3.f)
		{
			const int32 k = l * PrecipCascades + c;
			UMaterialInstanceDynamic* M = PrecipitationMaterials[k];
			const float SizeScale = FMath::Sqrt(Scale);
			M->SetTextureParameterValue(TEXT("Texture"), Texture);
			FVector& Phase = PrecipitationPhase[k];
			Phase += Fall * DeltaSeconds / (Box * Scale);
			Phase = FVector(FMath::Frac(Phase.X), FMath::Frac(Phase.Y), FMath::Frac(Phase.Z));
			M->SetVectorParameterValue(TEXT("Phase"), FLinearColor(Phase.X, Phase.Y, Phase.Z, 0));
			M->SetScalarParameterValue(TEXT("Box"), Box * Scale);
			M->SetScalarParameterValue(TEXT("Inner"), c == 0 ? 0.f : Box * Scale / 3.f);
			M->SetVectorParameterValue(TEXT("Fall"), FLinearColor(Fall.X, Fall.Y, Fall.Z, 0));
			M->SetScalarParameterValue(TEXT("Snow"), bSnow ? 1.f : 0.f);
			M->SetVectorParameterValue(TEXT("Swirl"), FLinearColor(P.SwirlMin * CEWorld::UnitsToCm, P.SwirlMax * CEWorld::UnitsToCm,
				FMath::DegreesToRadians(P.RotationVelocity), 0));
			const float Density = bSandLayer ? CVarSandParticles.GetValueOnGameThread() : P.Density;
			M->SetScalarParameterValue(TEXT("Count"), FMath::Clamp(Density * CVarPrecipCount.GetValueOnGameThread() / MaxPrecipitation, 0.f, 1.f));
			M->SetVectorParameterValue(TEXT("Size"), FLinearColor(Size.X * SizeScale, Size.Y * (bSnow ? SizeScale : 1.f), 0, 0));
			M->SetVectorParameterValue(TEXT("SubUV"), FLinearColor(P.SubTexturesX, P.SubTexturesY, 0, 0));
			M->SetVectorParameterValue(TEXT("Light"), Light);
			M->SetScalarParameterValue(TEXT("Alpha"), Amounts[w] * CVarPrecipOpacity.GetValueOnGameThread() * (c == 0 ? 1.f : 0.8f));
			M->SetScalarParameterValue(TEXT("OcclusionOn"), bOcclusion ? 1.f : 0.f);
			if (bOcclusion)
			{
				M->SetTextureParameterValue(TEXT("Occlusion"), PrecipitationDepth);
				M->SetVectorParameterValue(TEXT("OcclusionInfo"), OcclusionInfo);
			}
			PrecipitationLayers[k]->SetWorldLocation(Camera);
			PrecipitationLayers[k]->SetVisibility(c == 0 || CVarPrecipFar.GetValueOnGameThread());
		}
		bShown[l] = true;
	}
	for (int32 l = 0; l < 2; ++l)
	{
		for (int32 c = 0; c < PrecipCascades; ++c)
		{
			if (!bShown[l] && PrecipitationLayers[l * PrecipCascades + c])
			{
				PrecipitationLayers[l * PrecipCascades + c]->SetVisibility(false);
			}
		}
		if (Slot[0] != l && Slot[1] != l)
		{
			PrecipitationShown[l] = FFormKey();
		}
	}
}

FCESurfaceState ACEExteriorActor::GetSurfaceState() const
{
	FCESurfaceState S;
	S.Wet = SurfaceWet;
	S.Snow = SurfaceSnow;
	S.Sand = SurfaceSand;
	S.Drift = SnowDrift;
	S.DriftStrength = SnowDriftStrength;
	return S;
}

void ACEExteriorActor::SetSurfaceState(const FCESurfaceState& State)
{
	SurfaceWet = FMath::Clamp(State.Wet, 0.f, 1.f);
	SurfaceSnow = FMath::Clamp(State.Snow, 0.f, 1.f);
	SurfaceSand = FMath::Clamp(State.Sand, 0.f, 1.f);
	if (!State.Drift.IsNearlyZero()) SnowDrift = State.Drift.GetSafeNormal();
	SnowDriftStrength = State.DriftStrength;
}

void ACEExteriorActor::ApplySurfaceWeather(float Rain, float Snow, float Sand, const FLinearColor& OcclusionInfo, bool bOcclusion, const FVector& Camera)
{
	// Our model (the game keeps no wetness state we know of): soak while it rains, dry after; snow builds while it
	// snows and melts after (rain melts it faster).
	const float Dt = GetWorld()->GetDeltaSeconds();
	SnowfallNow = CVarSurfaceWeather.GetValueOnGameThread() ? Snow : 0.f;
	if (!bSurfaceRestored)
	{
		bSurfaceRestored = true;
		const UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		if (Subsystem && Subsystem->bHasSurfaceState) SetSurfaceState(Subsystem->SurfaceState);
	}
	const float WetOverride = CVarWetOverride.GetValueOnGameThread(), SnowOverride = CVarSnowOverride.GetValueOnGameThread();
	if (bFollowHostSurface)
	{
		// A client: the host's cover, eased to (late joiners get it within a few seconds; nothing here of its own).
		const float A = FMath::Clamp(Dt * 1.5f, 0.f, 1.f);
		SurfaceWet = FMath::Lerp(SurfaceWet, HostSurface.Wet, A);
		SurfaceSnow = FMath::Lerp(SurfaceSnow, HostSurface.Snow, A);
		SurfaceSand = FMath::Lerp(SurfaceSand, HostSurface.Sand, A);
		SnowDrift = FMath::Lerp(SnowDrift, HostSurface.Drift, A).GetSafeNormal();
		if (SnowDrift.IsNearlyZero()) SnowDrift = HostSurface.Drift;
		SnowDriftStrength = FMath::Lerp(SnowDriftStrength, HostSurface.DriftStrength, A);
	}
	else
	{
		// Winter: the snow lies everywhere, all the time.
		if (WorldWeather == ECEWorldWeather::Winter) SurfaceSnow = 1.f;
		SurfaceWet = FMath::Clamp(SurfaceWet + (Rain > 0.f ? Rain * Dt / FMath::Max(1.f, CVarWetSeconds.GetValueOnGameThread())
			: -Dt / FMath::Max(1.f, CVarDrySeconds.GetValueOnGameThread())), 0.f, 1.f);
		SurfaceSnow = FMath::Clamp(SurfaceSnow + (Snow > 0.f ? Snow * Dt / FMath::Max(1.f, CVarSnowSeconds.GetValueOnGameThread())
			: -Dt * (1.f + 3.f * Rain) / FMath::Max(1.f, CVarMeltSeconds.GetValueOnGameThread())), 0.f, 1.f);
		if (WorldWeather == ECEWorldWeather::Winter) SurfaceSnow = 1.f;
		// Sand: blown in as fast as snow settles, blown off (or washed off) as slowly as snow melts; a sand storm's lies all
		// the time.
		SurfaceSand = FMath::Clamp(SurfaceSand + (Sand > 0.f ? Sand * Dt / FMath::Max(1.f, CVarSnowSeconds.GetValueOnGameThread())
			: -Dt * (1.f + 3.f * Rain) / FMath::Max(1.f, CVarMeltSeconds.GetValueOnGameThread())), 0.f, 1.f);
		// The settings' own cover lies alone: winter's snow buries any sand, a sand storm scours the snow away.
		if (WorldWeather == ECEWorldWeather::Sand) { SurfaceSand = 1.f; SurfaceSnow = 0.f; }
		if (WorldWeather == ECEWorldWeather::Winter) SurfaceSand = 0.f;
		// The lying snow keeps the wind it fell in: while it snows, the drift turns toward the wind now (new snow over the
		// old), as fast as the cover builds; it stays as it was once the snow stops. Forced cover takes the wind now.
		const float Strength = FMath::Clamp(WindNowStrength, 0.f, 1.f);
		if (SnowOverride >= 0.f)
		{
			SnowDrift = WindNow;
			SnowDriftStrength = Strength;
		}
		else if (Snow > 0.f || Sand > 0.f)
		{
			const float Rate = FMath::Clamp(FMath::Max(Snow, Sand) * Dt * 3.f / FMath::Max(1.f, CVarSnowSeconds.GetValueOnGameThread()), 0.f, 1.f);
			SnowDrift = FMath::Lerp(SnowDrift, WindNow, Rate).GetSafeNormal();
			if (SnowDrift.IsNearlyZero()) SnowDrift = WindNow;
			SnowDriftStrength = FMath::Lerp(SnowDriftStrength, Strength, Rate);
		}
	}
	if (!WeatherCollection)
	{
		WeatherCollection = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/CEWorld/Materials/MPC_CE_Weather.MPC_CE_Weather"));
	}
	UMaterialParameterCollectionInstance* Instance = WeatherCollection ? GetWorld()->GetParameterCollectionInstance(WeatherCollection) : nullptr;
	if (!Instance)
	{
		return;
	}
	const bool bOn = CVarSurfaceWeather.GetValueOnGameThread();
	Instance->SetVectorParameterValue(TEXT("Drift"), FLinearColor(SnowDrift.X, SnowDrift.Y, bOn ? SnowDriftStrength * CVarSnowDrift.GetValueOnGameThread() : 0.f, 0));
	const float Wet = bOn ? (WetOverride >= 0.f ? WetOverride : SurfaceWet) : 0.f;
	const float Cover = bOn ? (SnowOverride >= 0.f ? SnowOverride : SurfaceSnow) : 0.f;
	const float RainOverride = CVarRainOverride.GetValueOnGameThread();
	static double NextLog = 0.0;
	if (GetWorld()->GetTimeSeconds() >= NextLog)
	{
		NextLog = GetWorld()->GetTimeSeconds() + 10.0;
		UE_LOG(LogCEWorld, Verbose, TEXT("Surface weather: wet %.2f, snow %.2f, sand %.2f, rain %.2f; drift (%.2f, %.2f) x %.2f; roof capture %s"), Wet, Cover,
			SurfaceSand, RainOverride >= 0.f ? RainOverride : Rain, SnowDrift.X, SnowDrift.Y, SnowDriftStrength, bOcclusion ? TEXT("on") : TEXT("off"));
	}
	const float SandCover = bOn ? SurfaceSand : 0.f;
	Instance->SetVectorParameterValue(TEXT("Surface"), FLinearColor(Wet, Cover, bOn ? (RainOverride >= 0.f ? RainOverride : Rain) : 0.f, SandCover));
	// Drifts: as deep as the cover is full.
	DriftAmount = FMath::Max(Cover, SandCover);
	bDriftSand = SandCover * (1.f - Cover) > Cover;
	// The capture in absolute world space (OcclusionInfo is camera-relative: centre offset xy, width, top height).
	Instance->SetVectorParameterValue(TEXT("SkyCapture"), bOcclusion
		? FLinearColor(Camera.X + OcclusionInfo.R, Camera.Y + OcclusionInfo.G, OcclusionInfo.B, Camera.Z + OcclusionInfo.A)
		: FLinearColor(0, 0, 0, 0));
	// (Not under Lumen: it traces the sky's shadowing itself, and it darkens all its light, bounce too, by material
	// ambient occlusion, so a room under a roof went black.)
	Instance->SetVectorParameterValue(TEXT("SkyOcclusion"), FLinearColor(ACECellActor::WantsLumen(true) ? 0.f : FMath::Clamp(CVarSkyOcclusion.GetValueOnGameThread(), 0.f, 1.f),
		FMath::Clamp(CVarSkyOcclusionFloor.GetValueOnGameThread(), 0.f, 1.f), 0, 0));
	ApplyLook(*Instance);
}

void ACEExteriorActor::AddSplash(UWorld* World, const FVector& Location)
{
	static TWeakObjectPtr<UMaterialParameterCollection> Collection;
	static int32 Next = 0;
	if (!World)
	{
		return;
	}
	if (!Collection.IsValid())
	{
		Collection = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/CEWorld/Materials/MPC_CE_Weather.MPC_CE_Weather"));
	}
	if (UMaterialParameterCollectionInstance* Instance = Collection.IsValid() ? World->GetParameterCollectionInstance(Collection.Get()) : nullptr)
	{
		static const FName Names[4] = { TEXT("Splash0"), TEXT("Splash1"), TEXT("Splash2"), TEXT("Splash3") };
		Instance->SetVectorParameterValue(Names[Next], FLinearColor(Location.X, Location.Y, Location.Z, World->GetTimeSeconds()));
		Next = (Next + 1) % 4;
	}
}

static bool HasLightningColor(const FWeather& W)
{
	return (W.LightningColor.R | W.LightningColor.G | W.LightningColor.B) != 0;
}

void ACEExteriorActor::SetWind(const FVector2D& Direction, float Strength, const FVector& Camera)
{
	if (!WindCollection)
	{
		WindCollection = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/CEWorld/Materials/MPC_CE_Wind.MPC_CE_Wind"));
	}
	UMaterialParameterCollectionInstance* Instance = WindCollection && GetWorld() ? GetWorld()->GetParameterCollectionInstance(WindCollection) : nullptr;
	if (!Instance)
	{
		return;
	}
	// w: how far plants lean downwind for their sway (more in a gale than a breeze; see the wind material).
	const float Lean = FMath::Max(0.f, CVarWindLean.GetValueOnGameThread()) * (1.f + 0.6f * FMath::Clamp(Strength - 0.5f, 0.f, 1.f));
	Instance->SetVectorParameterValue(TEXT("Wind"), FLinearColor(Direction.X, Direction.Y, Strength, Lean));
	// The camera's position modulo the gust pattern's period (whole wave numbers in the material), kept small for precision.
	constexpr double Period = 204800.0;
	Instance->SetVectorParameterValue(TEXT("WindCamera"), FLinearColor(FMath::Fmod(Camera.X, Period), FMath::Fmod(Camera.Y, Period), 0, 0));
}

void ACEExteriorActor::ApplyWind(const FVector& Camera, const FWeather& Current, const FWeather* Previous, float Blend)
{
	// Our model: strength = the weather's wind speed (0..1) x ce.Wind.Strength, never quite still; direction from the
	// weather (game heading, 0 north, clockwise; north is Unreal -Y), both blended through a weather change.
	auto Vector = [](const FWeather& W) { const double A = FMath::DegreesToRadians(W.WindDirection); return FVector2D(FMath::Sin(A), -FMath::Cos(A)); };
	FVector2D Direction = Vector(Current);
	float Speed = Current.WindSpeed;
	if (Previous && Blend < 1.f)
	{
		Direction = FMath::Lerp(Vector(*Previous), Direction, Blend);
		Speed = FMath::Lerp(Previous->WindSpeed, Speed, Blend);
	}
	Direction = Direction.GetSafeNormal();
	if (Direction.IsNearlyZero()) Direction = FVector2D(1, 0);
	const float Override = CVarWindOverride.GetValueOnGameThread();
	// Capped: past about one and a half times full wind the bend model stops looking like bending.
	float Strength = FMath::Clamp((Override >= 0.f ? Override : Speed) * CVarWindStrength.GetValueOnGameThread(), CVarWindMin.GetValueOnGameThread(), 1.5f);
	// Gloom: dead still air.
	if (WorldWeather == ECEWorldWeather::Gloom) Strength = 0.f;
	// Sand storms: a gale.
	if (WorldWeather == ECEWorldWeather::Sand) Strength = FMath::Max(Strength, 1.1f);
	WindNow = Direction;
	WindNowStrength = Strength;
	SetWind(Direction, Strength, Camera);
	UCEAssetCache::UpdateFoliageWind(GetWorld(), Camera, Direction, Strength);
	UCEAssetCache::UpdateFoliageLook(GetWorld(), RainfallNow);
}

void ACEExteriorActor::ApplySky(const FVector& Camera)
{
	const FWeather* Current = GetWeather(SkyWeather);
	const FWeather* Previous = GetWeather(SkyPrevious);
	if (!Current)
	{
		return; // no weather data: the constructor's fixed sun and haze stay
	}
	const bool bFading = Previous && Previous != Current && SkyBlend < 1.f;
	const FWeatherSample CurrentSample = CEData::SampleWeather(*Current, Climate, SkyHour);
	const FWeatherSample PreviousSample = bFading ? CEData::SampleWeather(*Previous, Climate, SkyHour) : CurrentSample;
	const FWeatherSample Sample = bFading ? FWeatherSample::Lerp(PreviousSample, CurrentSample, SkyBlend) : CurrentSample;
	RequestSkyTextures(*Current);
	if (bFading)
	{
		RequestSkyTextures(*Previous);
	}
	auto Color = [&](EWeatherColor C) { return Sample.Colors[int32(C)]; };

	// Sun by day; by night the same light comes from the opposite side of the sky (the moon), coloured by the
	// weather's sunlight colour for the night. It fades out right at the horizon so the swap isn't seen.
	const FVector3f SunGame = CEData::SunDirection(Climate, SkyHour, CVarSunTilt.GetValueOnGameThread());
	FVector3f LightGame = SunGame.Z >= 0.f ? SunGame : -SunGame;
	// The game keeps the world light at least fSunShadowMinAngle degrees up (its own 30 hides long dawn shadows; Sunlight
	// Alignment Tweak lowers it to 0.5 to have the light where the sun is). Ours follows the sun unless a plugin or
	// script sets the setting (a fixed 30 here would also lift the atmosphere's sun and wash out sunrises).
	if (const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>(); Scripts && CVarSunMinAngle.GetValueOnGameThread())
	{
		const float MinAngle = Scripts->GetGameSettingFloat(TEXT("fSunShadowMinAngle"), -1.f);
		const float MinZ = MinAngle > 0.f ? FMath::Sin(FMath::DegreesToRadians(FMath::Min(MinAngle, 89.f))) : 0.f;
		if (LightGame.Z < MinZ)
		{
			const FVector2f Flat = FVector2f(LightGame.X, LightGame.Y).GetSafeNormal();
			const float Across = FMath::Sqrt(1.f - MinZ * MinZ);
			LightGame = FVector3f(Flat.X * Across, Flat.Y * Across, MinZ);
		}
	}
	const FVector LightDir = FVector(CEWorld::ToUnrealDirection(LightGame));
	Sun->SetWorldRotation((-LightDir).Rotation());
	const FLinearColor Sunlight = Color(EWeatherColor::Sunlight);
	const float SunPeak = FMath::Max3(Sunlight.R, Sunlight.G, Sunlight.B);
	const float HorizonFade = FMath::SmoothStep(0.f, 0.04f, FMath::Abs(LightGame.Z));
	Sun->SetLightColor(SunPeak > 0.f ? Sunlight / SunPeak : FLinearColor::White, false);
	// Gloom: the sun is only a brightness in the murk (no hard shadows).
	const float Murk = WorldWeather == ECEWorldWeather::Gloom ? 0.2f : (WorldWeather == ECEWorldWeather::Sand ? 0.45f : 1.f);
	Sun->SetIntensity(CVarSunLux.GetValueOnGameThread() * SunPeak * HorizonFade * Murk);
	// The sun through the weather, by its kind: overcast, rain and snow let no beams through to the fog (its shadows
	// there drew dark streaks from poles and buildings across a grey sky).
	auto Through = [](const FWeather& W)
	{
		if (W.Flags & (FWeather::Rainy | FWeather::Snow)) return 0.1f;
		if (W.Flags & FWeather::Cloudy) return 0.2f;
		return 1.f;
	};
	// The weather's own god rays (GDRY: what NAC and other weather mods set) say how strong and what colour the beams
	// are; a weather naming none falls back on its kind.
	FGodRays CurrentRays, PreviousRays;
	const bool bCurrentRays = WeatherGodRays(*Current, CurrentRays);
	const bool bPreviousRays = bFading && WeatherGodRays(*Previous, PreviousRays);
	const float Reference = FMath::Max(CVarGodRaysReference.GetValueOnGameThread(), 0.01f);
	auto Strength = [&](const FWeather& W, bool bRays, const FGodRays& Rays)
	{
		return bRays ? FMath::Clamp(Rays.Intensity / Reference, 0.f, 2.f) : Through(W);
	};
	const float CurrentStrength = Strength(*Current, bCurrentRays, CurrentRays);
	SunThrough = (bFading ? FMath::Lerp(Strength(*Previous, bPreviousRays, PreviousRays), CurrentStrength, SkyBlend) : CurrentStrength) * Murk;
	bSkyGodRays = bCurrentRays || bPreviousRays;
	if (bSkyGodRays)
	{
		SkyGodRays = !bFading || !bPreviousRays ? (bCurrentRays ? CurrentRays : PreviousRays)
			: (bCurrentRays ? PreviousRays.Lerp(CurrentRays, SkyBlend) : PreviousRays);
	}

	// Lightning: from the shared clock (server time), so everyone sees the same flashes.
	float Flash = 0.f;
	if (CVarLightning.GetValueOnGameThread())
	{
		float PreviousAmount, CurrentAmount;
		CEData::LightningAmounts(bFading ? Previous : nullptr, *Current, SkyBlend, PreviousAmount, CurrentAmount);
		const AGameStateBase* State = GetWorld()->GetGameState();
		const double Now = State ? State->GetServerWorldTimeSeconds() : GetWorld()->GetTimeSeconds();
		const float Scale = CVarLightningInterval.GetValueOnGameThread();
		FVector3f DirectionGame;
		const FWeather* Source = Current;
		if (CurrentAmount > 0.f)
		{
			Flash = CurrentAmount * CEData::LightningFlash(Now, CEData::LightningInterval(*Current, Scale), DirectionGame);
		}
		if (PreviousAmount > 0.f)
		{
			FVector3f PreviousDirection;
			const float PreviousFlash = PreviousAmount * CEData::LightningFlash(Now + 0.5, CEData::LightningInterval(*Previous, Scale), PreviousDirection);
			if (PreviousFlash > Flash)
			{
				Flash = PreviousFlash;
				DirectionGame = PreviousDirection;
				Source = Previous;
			}
		}
		if (CVarLightningForce.GetValueOnGameThread() >= 0.f)
		{
			Flash = FMath::Min(CVarLightningForce.GetValueOnGameThread(), 1.f);
			DirectionGame = -FVector3f(-0.5f, 0.5f, 0.7f).GetSafeNormal();
			if (!HasLightningColor(*Source)) Source = nullptr;
		}
		// A flash begun: its thunder a moment later (a few seconds: the strike is some way off).
		LightningAmountNow = FMath::Max(PreviousAmount, CurrentAmount);
		const bool bFlashing = Flash > 0.2f;
		if (bFlashing && !bWasFlashing)
		{
			// (The strike's direction comes from the shared clock: the same delay on every machine.)
			const uint32 Roll = GetTypeHash(FIntVector(FMath::RoundToInt(DirectionGame.X * 100.f), FMath::RoundToInt(DirectionGame.Y * 100.f), FMath::RoundToInt(DirectionGame.Z * 100.f)));
			PendingThunderAt = FPlatformTime::Seconds() + 1.0 + double(Roll % 300u) / 100.0;
			PendingThunderVolume = FMath::Clamp(0.5f + Flash * 0.5f, 0.5f, 1.f);
		}
		bWasFlashing = bFlashing;
		if (Flash > 0.001f)
		{
			Lightning->SetWorldRotation(FVector(CEWorld::ToUnrealDirection(DirectionGame)).Rotation());
			Lightning->SetLightColor(Source ? FLinearColor(Source->LightningColor) : FLinearColor(0.9f, 0.92f, 1.f), false);
			Lightning->SetIntensity(Flash * CVarLightningIntensity.GetValueOnGameThread());
		}
	}
	Lightning->SetVisibility(Flash > 0.001f);
	LightningNow = Flash > 0.001f ? Lightning->GetLightColor() * (Flash * CVarLightningIntensity.GetValueOnGameThread() / UE_PI) : FLinearColor::Black;

	// Sky dome, centred on the camera.
	SkyDome->SetWorldLocation(Camera);
	if (!SkyMaterial && SkyDome->GetStaticMesh())
	{
		if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Sky.M_CE_Sky")))
		{
			SkyMaterial = UMaterialInstanceDynamic::Create(Base, this);
			SkyDome->SetMaterial(0, SkyMaterial);
		}
		else
		{
			UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_Sky missing - run Scripts\\CreateMaterials.ps1"));
			SkyDome->SetVisibility(false);
		}
	}
	if (SkyMaterial)
	{
		const float Bright = CVarSkyBrightness.GetValueOnGameThread() * (1.f + Flash * CVarLightningSky.GetValueOnGameThread());
		SkyMaterial->SetVectorParameterValue(TEXT("SkyUpper"), Color(EWeatherColor::SkyUpper) * Bright);
		SkyMaterial->SetVectorParameterValue(TEXT("SkyLower"), Color(EWeatherColor::SkyLower) * Bright);
		SkyMaterial->SetVectorParameterValue(TEXT("Horizon"), Color(EWeatherColor::Horizon) * Bright);
		SkyMaterial->SetVectorParameterValue(TEXT("SunColor"), Color(EWeatherColor::Sun) * Bright);
		SkyMaterial->SetVectorParameterValue(TEXT("SunGlare"), Color(EWeatherColor::SunGlare) * Bright);
		SkyMaterial->SetVectorParameterValue(TEXT("StarColor"), Color(EWeatherColor::Stars) * Bright);
		SkyMaterial->SetVectorParameterValue(TEXT("SunDir"), FLinearColor(FVector(CEWorld::ToUnrealDirection(SunGame))));
		SkyMaterial->SetScalarParameterValue(TEXT("Night"), Sample.Night);

		// Cloud layers: the four strongest right now across both weathers while they fade (each layer keeps
		// its own texture), drawn in layer order.
		struct FSlot { int32 Order; UTexture2D* Texture; FLinearColor Color; FVector2f Speed; };
		TArray<FSlot> Slots;
		UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache();
		auto Gather = [&](const FWeather& W, const FWeatherSample& S, float Weight, int32 OrderBase)
		{
			for (int32 l = 0; l < FWeather::NumCloudLayers; ++l)
			{
				const float Alpha = S.CloudAlphas[l] * Weight;
				UTexture2D* Texture = W.Clouds[l].bEnabled && Alpha > 0.01f ? Cache->FindTexture(W.Clouds[l].Texture) : nullptr;
				if (Texture)
				{
					const FLinearColor C = S.CloudColors[l] * Bright;
					Slots.Add({ OrderBase + l, Texture, FLinearColor(C.R, C.G, C.B, Alpha), W.Clouds[l].Speed });
				}
			}
		};
		Gather(*Current, CurrentSample, bFading ? SkyBlend : 1.f, 100);
		if (bFading)
		{
			Gather(*Previous, PreviousSample, 1.f - SkyBlend, 0);
		}
		Slots.Sort([](const FSlot& A, const FSlot& B) { return A.Color.A > B.Color.A; });
		Slots.SetNum(FMath::Min(Slots.Num(), 4));
		Slots.Sort([](const FSlot& A, const FSlot& B) { return A.Order < B.Order; });
		const float Speed = CVarCloudSpeed.GetValueOnGameThread();
		FVector2f Speeds[4] = {};
		for (int32 i = 0; i < 4; ++i)
		{
			const bool bUsed = Slots.IsValidIndex(i);
			SkyMaterial->SetVectorParameterValue(*FString::Printf(TEXT("CloudColor%d"), i), bUsed ? Slots[i].Color : FLinearColor(0, 0, 0, 0));
			if (bUsed)
			{
				SkyMaterial->SetTextureParameterValue(*FString::Printf(TEXT("Cloud%d"), i), Slots[i].Texture);
				Speeds[i] = FVector2f(Slots[i].Speed.X, -Slots[i].Speed.Y) * Speed; // game north is Unreal -Y
			}
		}
		SkyMaterial->SetVectorParameterValue(TEXT("CloudSpeed01"), FLinearColor(Speeds[0].X, Speeds[0].Y, Speeds[1].X, Speeds[1].Y));
		SkyMaterial->SetVectorParameterValue(TEXT("CloudSpeed23"), FLinearColor(Speeds[2].X, Speeds[2].Y, Speeds[3].X, Speeds[3].Y));
		SkyMaterial->SetScalarParameterValue(TEXT("CloudScale"), CVarCloudScale.GetValueOnGameThread());
	}
	// Unreal's sky (the Sky setting): the atmosphere and volumetric clouds from the same weather values.
	{
		const float Bright = CVarSkyBrightness.GetValueOnGameThread() * (1.f + Flash * CVarLightningSky.GetValueOnGameThread());
		const float CurrentCover = WeatherCloudCover(*Current, CurrentSample);
		const float Cover = bFading ? FMath::Lerp(WeatherCloudCover(*Previous, PreviousSample), CurrentCover, SkyBlend) : CurrentCover;
		UpdateUnrealSky(Sample, Bright, Cover, FMath::Clamp(FMath::Max(RainfallNow, SnowfallNow), 0.f, 1.f));
	}

	UpdatePrecipitation(Camera, *Current, bFading ? Previous : nullptr, Sample);
	ApplyWind(Camera, *Current, bFading ? Previous : nullptr, SkyBlend);
	ApplyWorldLook();
	{
		// Fire weather (as much as the current weather has faded in, and the last has yet to fade out).
		float FireAmount = UCEWildfireComponent::IsFireWeather(Current->EditorId) ? (bFading ? SkyBlend : 1.f) : 0.f;
		if (bFading && UCEWildfireComponent::IsFireWeather(Previous->EditorId)) FireAmount += 1.f - SkyBlend;
		Wildfire->Update(Camera, FireAmount, WindNow, WindNowStrength, SkyHour, Cells, GetWorld()->GetDeltaSeconds());
	}

	// Finish sky texture loads (a little each frame).
	{
		UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache();
		const double Deadline = FPlatformTime::Seconds() + 0.002;
		for (int32 i = 0; i < SkyLoads.Num(); )
		{
			FLodLoad& Load = SkyLoads[i];
			if (!Load.Prepared)
			{
				if (!Load.Task.IsReady())
				{
					++i;
					continue;
				}
				Load.Prepared = Load.Task.Get();
			}
			FCEAssetLoadStats Stats;
			if (!Cache->CommitAssets(*Load.Prepared, Stats, Deadline))
			{
				break;
			}
			SkyLoads.RemoveAt(i);
		}
	}

	// Distance fog, the game's formula (as indoors): amount = max * ((depth - near) / (far - near)) ^ power,
	// colour from the weather's near fog colour to its far one.
	FPostProcessSettings& Post = PostProcess->Settings;
	// GI and reflections follow the lighting setting (ce.Lighting, ce.Lighting.ScreenGI) as it changes.
	{
		const bool bLumen = ACECellActor::WantsLumen(true);
		ACECellActor::ApplyLightingMethod(Post, bLumen);
		if (bLumen != bLumenLook)
		{
			bLumenLook = bLumen;
			ACECellActor::UpdateRayTracing(bLumen);
		}
	}
	if (!FogMaterial)
	{
		if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Fog.M_CE_Fog")))
		{
			FogMaterial = UMaterialInstanceDynamic::Create(Base, this);
			Post.WeightedBlendables.Array.Add(FWeightedBlendable(1.f, FogMaterial));
		}
	}
	if (FogMaterial)
	{
		const float FogScale = CVarFogDensity.GetValueOnGameThread();
		const float FogBright = CVarFogBrightness.GetValueOnGameThread();
		float Near = Sample.Fog.Near * CEWorld::UnitsToCm;
		float Far = FMath::Max(Near + 100.f, float(Sample.Fog.Far * CEWorld::UnitsToCm) / FMath::Max(FogScale, 0.01f));
		float Max = FogScale > 0.f ? FMath::Clamp(Sample.Fog.Max, 0.f, 1.f) : 0.f;
		SightLimit = TNumericLimits<float>::Max();
		if (WorldWeather == ECEWorldWeather::Gloom)
		{
			// Gloom: the fog closes in at a stone's throw, whatever the weather says, and sight ends there.
			const float Sight = FMath::Max(500.f, CVarGloomSight.GetValueOnGameThread());
			SightLimit = Sight;
			Far = FMath::Min(Far, Sight * float(CEWorld::UnitsToCm));
			Near = FMath::Min(Near, Far * 0.05f);
			Max = 1.f;
		}
		const bool bSandStorm = WorldWeather == ECEWorldWeather::Sand;
		if (bSandStorm)
		{
			// Sand storm: a brown wall a stone's throw or two off.
			const float Sight = FMath::Max(500.f, CVarSandSight.GetValueOnGameThread());
			SightLimit = Sight;
			Far = FMath::Min(Far, Sight * float(CEWorld::UnitsToCm));
			Near = FMath::Min(Near, Far * 0.02f);
			Max = 1.f;
		}
		FogMaterial->SetScalarParameterValue(TEXT("FogNear"), Near);
		FogMaterial->SetScalarParameterValue(TEXT("FogFar"), Far);
		const bool bGloom = WorldWeather == ECEWorldWeather::Gloom;
		// Gloom: thickening steadily with distance (near things stay plain), and a dim grey, not a glare.
		FogMaterial->SetScalarParameterValue(TEXT("FogPower"), bGloom ? FMath::Max(Sample.Fog.Power, 1.4f) : (bSandStorm ? 0.8f : FMath::Max(Sample.Fog.Power, 0.01f)));
		FogMaterial->SetScalarParameterValue(TEXT("FogMax"), Max);
		// Gloom: the sky is lost in it too. Falling snow hides the sky the same way, more the heavier it falls (a
		// whiteout's sky is its fog's colour).
		float SnowSky = FMath::Clamp(SnowfallNow, 0.f, 1.f) * CVarSnowSkyFog.GetValueOnGameThread() * Max;
		// A thick fog weather's too: the land a few hundred metres off is lost in it, so the sky is (the land was fogged
		// white against storm clouds and stars at noon: NAC's fog, heavy rain).
		const float SkyFogFar = CVarFogSkyFar.GetValueOnGameThread() * 100.f;
		if (SkyFogFar > 0.f) SnowSky = FMath::Max(SnowSky, Max * FMath::Clamp(1.f - Far / SkyFogFar, 0.f, 1.f));
		FogMaterial->SetScalarParameterValue(TEXT("SkyFog"), bGloom ? 1.f : (bSandStorm ? 0.85f : SnowSky));
		// Low in the sky, as thick as the fog the farthest ground has: the horizon meets the land in one colour
		// (thinner fogs reach the sky less: none by ce.Sky.HazeClearFar).
		const float ClearFar = FMath::Max(CVarHazeClearFar.GetValueOnGameThread(), 1000.f) * float(CEWorld::UnitsToCm);
		const float Thick = FMath::Clamp((ClearFar - Far) / (ClearFar * 0.8f), 0.f, 1.f);
		FogMaterial->SetScalarParameterValue(TEXT("HorizonHaze"), bGloom || bSandStorm ? 1.f : Max * Thick);
		const float Dim = bGloom ? CVarGloomBrightness.GetValueOnGameThread() : (bSandStorm ? CVarSandBrightness.GetValueOnGameThread() : 1.f);
		// (Gloom: grey, whatever tint the weather's fog has; sand: ochre, as bright as the weather's fog.)
		auto Murky = [bGloom, bSandStorm](const FLinearColor& C)
		{
			const float L = C.GetLuminance();
			if (bSandStorm) return FLinearColor(0.62f, 0.45f, 0.26f, C.A) * (L / 0.47f);
			return bGloom ? FMath::Lerp(C, FLinearColor(L, L, L, C.A), 0.85f) : C;
		};
		FogMaterial->SetVectorParameterValue(TEXT("FogNearColor"), Murky(Color(EWeatherColor::FogNear)) * FogBright * Dim);
		FogMaterial->SetVectorParameterValue(TEXT("FogFarColor"), Murky(Color(EWeatherColor::FogFar)) * FogBright * Dim);
		AmbientSkyFog = bGloom ? 1.f : (bSandStorm ? 0.85f : SnowSky);
		AmbientFogColor = Murky(Color(EWeatherColor::FogFar)) * FogBright * Dim;
		// The weather's own fog, as a cloud: full at a stone's throw, none past ce.Sky.HazeClearFar.
		FogWeatherThickness = Max * FMath::Clamp((ClearFar - Far) / (ClearFar * 0.9f), 0.f, 1.f);
		UpdateVolumetricFog(Camera, bGloom, bSandStorm, Murky(Color(EWeatherColor::FogNear)) * FogBright * Dim, GetWorld()->GetDeltaSeconds());
	}

	// Underwater: when the camera is below the loaded cell water it stands in, and its waves, the water type's underwater fog
	// replaces the air's. The game gives only its colour; its brightness follows the outdoor far fog (so it darkens
	// at night and in storms), times ce.Water.UnderwaterBrightness.
	{
		double Surface = 0.0;
		const FWaterType* UnderType = nullptr;
		const bool bInWater = FindWaterAt(Camera, Surface, UnderType);
		const bool bWasUnderwater = bUnderwater;
		// Only a cell's own water has waves; placed water (ponds, creeks) lies flat.
		double Reach = 0.0;
		if (const TObjectPtr<ACECellActor>* Cell = bInWater ? Cells.Find(GridAt(Camera)) : nullptr; Cell && *Cell)
		{
			const TOptional<double> Level = (*Cell)->WaterSurfaceAt(Camera);
			if (Level.IsSet() && FMath::IsNearlyEqual(Level.GetValue(), Surface, 0.1)) Reach = WaveReach(WindNowStrength);
		}
		bUnderwater = bInWater && UnderType && CVarUnderwater.GetValueOnGameThread() && IsViewUnderwater(Surface - Camera.Z, Reach, bUnderwater);
		if (bUnderwater && !UnderwaterMaterial)
		{
			if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Underwater.M_CE_Underwater")))
			{
				UnderwaterMaterial = UMaterialInstanceDynamic::Create(Base, this);
				Post.WeightedBlendables.Array.Add(FWeightedBlendable(0.f, UnderwaterMaterial));
			}
		}
		if (UnderwaterMaterial)
		{
			for (FWeightedBlendable& Blendable : Post.WeightedBlendables.Array)
			{
				if (Blendable.Object == UnderwaterMaterial)
				{
					Blendable.Weight = bUnderwater ? 1.f : 0.f;
				}
			}
		}
		if (bUnderwater && UnderwaterMaterial)
		{
			const FWaterType& Type = *UnderType;
			const FVector3f Weights = CEData::WaterChannelWeights(Type);
			const FVector3f Sigma = Weights * CEData::WaterExtinctionPerMeter(Type, CVarWaterClarityUnder.GetValueOnGameThread());
			// The water's own colour: the type's underwater colour, greener where green lasts longer, as bright as the
			// outdoor far fog (so it follows the time of day and the weather) times ce.Water.UnderwaterBrightness.
			const FLinearColor Base = FLinearColor::FromSRGBColor(Type.UnderwaterColor);
			FLinearColor Tint(Base.R / Weights.X, Base.G / Weights.Y, Base.B / Weights.Z);
			Tint /= FMath::Max(Tint.GetLuminance(), 1e-4f);
			Tint = FMath::Lerp(Tint, FLinearColor(1, 1, 1, 1), 0.35f); // murky, not vivid
			const FLinearColor Far = Color(EWeatherColor::FogFar) * CVarFogBrightness.GetValueOnGameThread();
			UnderwaterMaterial->SetVectorParameterValue(TEXT("Fog"), Tint * (Far.GetLuminance() * CVarUnderwaterBrightness.GetValueOnGameThread()));
			UnderwaterMaterial->SetVectorParameterValue(TEXT("Sigma"), FLinearColor(Sigma.X, Sigma.Y, Sigma.Z, 0));
			UnderwaterMaterial->SetScalarParameterValue(TEXT("CamDepth"), float(Surface - Camera.Z));
			if (FogMaterial)
			{
				FogMaterial->SetScalarParameterValue(TEXT("FogMax"), 0.f);
			}
		}
		if (bUnderwater != bWasUnderwater)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Camera %s water"), bUnderwater ? TEXT("under") : TEXT("out of"));
		}
	}

	// Eye adaptation and grading: the weather's image spaces for this time of day.
	{
		FImageSpace Space = WeatherImageSpace(*Current);
		if (Previous && Previous != Current && SkyBlend < 1.f)
		{
			const FImageSpace From = WeatherImageSpace(*Previous);
			const float T = SkyBlend;
			Space.EyeAdaptSpeed = FMath::Lerp(From.EyeAdaptSpeed, Space.EyeAdaptSpeed, T);
			Space.ExposureMin = FMath::Lerp(From.ExposureMin, Space.ExposureMin, T);
			Space.ExposureMax = FMath::Lerp(From.ExposureMax, Space.ExposureMax, T);
			Space.MiddleGray = FMath::Lerp(From.MiddleGray, Space.MiddleGray, T);
			Space.Saturation = FMath::Lerp(From.Saturation, Space.Saturation, T);
			Space.Brightness = FMath::Lerp(From.Brightness, Space.Brightness, T);
			Space.Contrast = FMath::Lerp(From.Contrast, Space.Contrast, T);
			Space.TintAmount = FMath::Lerp(From.TintAmount, Space.TintAmount, T);
			Space.Tint = FMath::Lerp(From.Tint, Space.Tint, T);
			Space.BloomScale = FMath::Lerp(From.BloomScale, Space.BloomScale, T);
			Space.BloomThreshold = FMath::Lerp(From.BloomThreshold, Space.BloomThreshold, T);
		}
		const float SunlightBefore = Space.SunlightScale;
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->ApplyImageSpaceModifiers(Space);
		// Modifiers' sunlight scale dims the sun itself (Sunlight Alignment Tweak fades it out round sunrise and sunset);
		// as a ratio, so weather image spaces' own scales keep the look they have.
		const float SunRatio = SunlightBefore > 0.f && CVarModifierSunlight.GetValueOnGameThread() ? FMath::Max(Space.SunlightScale / SunlightBefore, 0.f) : 1.f;
		if (SunRatio != 1.f) Sun->SetIntensity(Sun->Intensity * SunRatio);
		static float LoggedSunRatio = 1.f;
		if (FMath::Abs(SunRatio - LoggedSunRatio) > 0.25f || (SunRatio == 1.f && LoggedSunRatio != 1.f))
		{
			LoggedSunRatio = SunRatio;
			UE_LOG(LogCEWorld, Log, TEXT("Sky: image space modifiers scale the sun x%.3f (now %.2f)"), SunRatio, Sun->Intensity);
		}
		ACECellActor::ApplyImageSpace(Post, Space, ACECellActor::WantsLumen(true));
	}

	// Directional ambient: a 6-face cubemap of the weather's DALC colours (as indoors), rebuilt when it changes.
	const float AmbientScale = CVarSkyAmbient.GetValueOnGameThread();
	FLinearColor Faces[6];
	bool bChanged = !AmbientCube;
	for (int32 Face = 0; Face < 6; ++Face)
	{
		Faces[CEWorld::ToUnrealAmbientFace(Face, CEWorld::AmbientSkyOnZNeg())] = Sample.DirectionalAmbient[Face] * AmbientScale;
	}
	// Shade: lit more by the sky than the game's numbers give under Unreal's lighting.
	if (const float Shade = CVarShadeLight.GetValueOnGameThread(); Shade != 1.f && Shade > 0.f)
	{
		for (int32 Face = 0; Face < 5; ++Face) Faces[Face] *= Shade;
	}
	// From below: what bare ground gives back of the sun and sky on it (albedo ~0.2; a matte floor gives back
	// albedo / pi of pi x the light's colour), warm in the sun's colour. Snow and sand cover brighten it below.
	if (const float GroundLight = CVarGroundLight.GetValueOnGameThread(); GroundLight > 0.f)
	{
		const FLinearColor SkyOnGround = (Faces[4] * 2.f + Faces[0] + Faces[1] + Faces[2] + Faces[3]) / 6.f;
		const FLinearColor Lit = Sunlight * (HorizonFade * Murk * FMath::Max(LightGame.Z, 0.f)) + SkyOnGround;
		Faces[5] = Lit * (0.2f * GroundLight);
	}
	// In a whiteout or a storm the sky seen is the fog: the light from above (and the sides, less) is its colour, not
	// the weather's clear-sky ambient (characters stood dark under a bright white or ochre sky).
	if (const float FogAmbient = CVarFogAmbient.GetValueOnGameThread(); FogAmbient > 0.f && AmbientSkyFog > 0.f)
	{
		const FLinearColor Seen = AmbientFogColor * FogAmbient;
		const float T = FMath::Clamp(AmbientSkyFog, 0.f, 1.f);
		const FLinearColor Up = Faces[4];
		Faces[4] = FMath::Lerp(Up, FLinearColor(FMath::Max(Up.R, Seen.R), FMath::Max(Up.G, Seen.G), FMath::Max(Up.B, Seen.B)), T);
		for (int32 Side = 0; Side < 4; ++Side)
		{
			const FLinearColor S = Faces[Side];
			Faces[Side] = FMath::Lerp(S, FLinearColor(FMath::Max(S.R, Seen.R * 0.8f), FMath::Max(S.G, Seen.G * 0.8f), FMath::Max(S.B, Seen.B * 0.8f)), T * 0.7f);
		}
	}
	// Bounce off the ground's cover: the weather's ambient from below was made for bare ground, so in snow or sand
	// (a world weather's especially) characters stood dark over a bright floor. The cover's light is the sun's on it
	// (the light's illuminance is pi x its colour, a matte floor gives back albedo / pi of it) and the sky's, times its
	// albedo; it lights from below, and from the sides as much as they see of the ground.
	if (const float Bounce = CVarGroundBounce.GetValueOnGameThread(); Bounce > 0.f)
	{
		const FLinearColor Sky = (Faces[4] * 2.f + Faces[0] + Faces[1] + Faces[2] + Faces[3]) / 6.f;
		const FLinearColor OnGround = Sunlight * (HorizonFade * Murk * FMath::Max(LightGame.Z, 0.f)) + Sky;
		const float Snow = FMath::Clamp(DriftAmount > 0.f && !bDriftSand ? FMath::Max(DriftAmount, SnowfallNow) : SnowfallNow, 0.f, 1.f);
		const float Sand = bDriftSand ? FMath::Clamp(DriftAmount, 0.f, 1.f) : 0.f;
		const FLinearColor Albedo = FLinearColor(0.8f, 0.82f, 0.86f) * Snow + FLinearColor(0.62f, 0.45f, 0.26f) * Sand;
		const float Share = FMath::Max(Snow, Sand);
		if (Share > 0.f)
		{
			const FLinearColor Ground = OnGround * Albedo * Bounce;
			const FLinearColor Down = Faces[5];
			// The cover's colour, at least as bright as the weather's own light from below (its data already brightens it
			// for an open floor, but grey: sand gave no ochre).
			const float Lum = FMath::Max(Ground.GetLuminance(), Down.GetLuminance());
			const FLinearColor Cover = Ground.GetLuminance() > 1e-4f ? Ground * (Lum / Ground.GetLuminance()) : Down;
			Faces[5] = Down * (1.f - Share) + Cover * Share;
			// The sides see half the ground.
			for (int32 Side = 0; Side < 4; ++Side) Faces[Side] = FMath::Lerp(Faces[Side], (Faces[Side] + Faces[5]) * 0.5f, Share * Bounce * 0.6f);
		}
	}
	for (FLinearColor& F : Faces) F.A = 1.f;
	if (SkyLight->bLowerHemisphereIsBlack == CVarLowerHemisphere.GetValueOnGameThread())
	{
		SkyLight->bLowerHemisphereIsBlack = !CVarLowerHemisphere.GetValueOnGameThread();
		bChanged = true;
		LastAmbientTime = 0.0;
	}
	for (int32 Face = 0; Face < 6 && !bChanged; ++Face)
	{
		bChanged = !Faces[Face].Equals(LastAmbient[Face], 0.002f);
	}
	const double Now = FPlatformTime::Seconds();
	if (bChanged && Now - LastAmbientTime > 0.5)
	{
		LastAmbientTime = Now;
		FMemory::Memcpy(LastAmbient, Faces, sizeof(Faces));
		if (CVarAmbientLog.GetValueOnGameThread())
		{
			FString Text;
			for (const FLinearColor& F : Faces) Text += FString::Printf(TEXT(" (%.3f %.3f %.3f)"), F.R, F.G, F.B);
			UE_LOG(LogCEWorld, Log, TEXT("Sky ambient:%s"), *Text);
		}
		// Not six flat faces: each direction blends them as the game's directional ambient does (by its squared
		// components), and below the horizon it's the ground (a flat side face reached 45 degrees down, so shiny
		// things' undersides reflected the bright horizon sky: pale sleeves and chins).
		constexpr int32 Size = 16;
		AmbientCube = UTextureCube::CreateTransient(Size, Size, PF_FloatRGBA, MakeUniqueObjectName(GetTransientPackage(), UTextureCube::StaticClass(), TEXT("SkyAmbient")));
		FTexture2DMipMap& Mip = AmbientCube->GetPlatformData()->Mips[0];
		FFloat16Color* Texels = static_cast<FFloat16Color*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
		for (int32 Face = 0; Face < 6; ++Face)
		{
			for (int32 y = 0; y < Size; ++y)
			{
				for (int32 x = 0; x < Size; ++x)
				{
					const float U = (x + 0.5f) / Size * 2.f - 1.f, V = (y + 0.5f) / Size * 2.f - 1.f;
					// (The cube's faces in their usual order and layout: +X -X +Y -Y +Z(up) -Z.)
					FVector3f D;
					switch (Face)
					{
					case 0: D = FVector3f(1.f, -V, -U); break;
					case 1: D = FVector3f(-1.f, -V, U); break;
					case 2: D = FVector3f(U, 1.f, V); break;
					case 3: D = FVector3f(U, -1.f, -V); break;
					case 4: D = FVector3f(U, -V, 1.f); break;
					default: D = FVector3f(-U, -V, -1.f); break;
					}
					D.Normalize();
					const FLinearColor& SideX = D.X > 0.f ? Faces[0] : Faces[1];
					const FLinearColor& SideY = D.Y > 0.f ? Faces[2] : Faces[3];
					FLinearColor C;
					if (D.Z >= 0.f) C = SideX * (D.X * D.X) + SideY * (D.Y * D.Y) + Faces[4] * (D.Z * D.Z);
					else
					{
						const float Flat = FMath::Max(D.X * D.X + D.Y * D.Y, 1e-4f);
						const FLinearColor Horizon = (SideX * (D.X * D.X) + SideY * (D.Y * D.Y)) / Flat;
						C = FMath::Lerp(Horizon, Faces[5], FMath::SmoothStep(0.f, 0.3f, -D.Z));
					}
					C.A = 1.f;
					Texels[(Face * Size + y) * Size + x] = FFloat16Color(C);
				}
			}
		}
		Mip.BulkData.Unlock();
		AmbientCube->SRGB = false;
		AmbientCube->UpdateResource();
		SkyLight->SetCubemap(AmbientCube);
		SkyLight->SetIntensity(1.f);
		SkyLight->RecaptureSky();
	}
}

bool ACEExteriorActor::FindWaterAt(const FVector& Location, double& OutSurface, const FWaterType*& OutType) const
{
	const FIntPoint Center = GridAt(Location);
	bool bFound = false;
	for (int32 dy = -1; dy <= 1; ++dy)
	{
		for (int32 dx = -1; dx <= 1; ++dx)
		{
			const TObjectPtr<ACECellActor>* Cell = Cells.Find(Center + FIntPoint(dx, dy));
			double Surface = 0.0;
			const FWaterType* Type = nullptr;
			if (Cell && *Cell && (*Cell)->FindWaterAt(Location, Surface, Type) && (!bFound || Surface > OutSurface))
			{
				OutSurface = Surface;
				OutType = Type;
				bFound = true;
			}
		}
	}
	return bFound;
}
