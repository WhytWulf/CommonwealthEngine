// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CECoordinates.h"
#include "GameFramework/Actor.h"
#include "CEData/FormKey.h"
#include "CEWorld/CECellActor.h"
#include "Async/Future.h"
#include "CEData/Weather.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEExteriorActor.generated.h"

struct FCEPreparedAssets;
class UStaticMeshComponent;
class UTexture2D;
class UTextureCube;
class UMaterialInstanceDynamic;

class UDirectionalLightComponent;
class USkyAtmosphereComponent;
class USkyLightComponent;
class UExponentialHeightFogComponent;
class UPostProcessComponent;

/**
 * The game world's weather setting (the host's, for everyone): the climate's own, or always one kind outside.
 * Winter: snow weathers only, lying snow everywhere, little green left, water frozen. Gloom: thick fog, bare trees,
 * still air, short sight. Storms: rain and thunderstorms.
 */
enum class ECEWorldWeather : uint8 { Climate = 0, Winter = 1, Gloom = 2, Storms = 3, Sand = 4, Num = 5 };
CEWORLD_API const TCHAR* WorldWeatherName(ECEWorldWeather Mode);
CEWORLD_API ECEWorldWeather ParseWorldWeather(const FString& Text);

/**
 * An exterior worldspace (the Commonwealth...): the grid cells around the viewer, each an
 * ACECellActor with its terrain and references, plus the sky, sun, fog and exposure they share.
 *
 * Cells stream in as the viewer moves (ce.Exterior.Radius cells each way) and out once they're
 * more than a cell beyond that.
 *
 * Sky: the worldspace's climate sets the sun's path and which weathers come up; the current weather's
 * colours (sky dome, sunlight, fog, directional ambient) blend between its eight time-of-day slots.
 * Whoever owns the clock (the game state) calls SetSky every frame.
 *
 * Beyond the loaded cells, the worldspace's distant LOD: pre-built terrain (.btr) and object (.bto)
 * chunks of 4, 8, 16 and 32 cells, in nested rings around the viewer. LOD materials hide themselves in
 * loaded cells via a mask texture with one texel per cell.
 */
UCLASS()
class CEWORLD_API ACEExteriorActor : public AActor
{
	GENERATED_BODY()

public:
	/** Snow falling now (0..1, not ash): characters out in it gather their own (ACECharacter::UpdateSnow). */
	float GetSnowfall() const { return SnowfallNow; }
	ACEExteriorActor();

	/**
	 * Starts the worldspace around Center (Unreal space). Blocking: loads the cells and distant LOD round it before
	 * returning. Otherwise they stream in over the next frames round Center (not the player, who may not be there
	 * yet) until ReleaseFocus; IsLoadedAround and IsLodReady tell when it's there.
	 */
	bool LoadWorld(const FFormKey& World, const FVector& Center, FString& OutError, bool bBlocking = true);
	void ReleaseFocus() { Focus.Reset(); }
	const TOptional<FVector>& GetFocus() const { return Focus; }
	bool IsLodReady() const { return LodLoads.Num() == 0; }
	const FFormKey& GetWorldSpace() const { return WorldForm; }

	/** Activation across the loaded cells (see ACECellActor::ActivateAlong). */
	ACECellActor::FActivation ActivateAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore);
	/** What ActivateAlong would do (changing nothing), and the cell whose object it is (null if none). */
	ACECellActor::FActivation ResolveActivationAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore, ACECellActor** OutCell) const;
	/** Whether Cell is one of this exterior's loaded cells. */
	bool HasCell(const ACECellActor* Cell) const;
	/** The loaded cell containing a position (Unreal space), or null. */
	ACECellActor* FindCellAt(const FVector& Location) const;
	/** Water at a position from the loaded cells (its own and the neighbours', for placed water crossing a border). */
	bool FindWaterAt(const FVector& Location, double& OutSurface, const FWaterType*& OutType) const;
	int32 NumLoadedCells() const { return Cells.Num(); }
	int32 NumLoadingCells() const { return Loading.Num(); }
	/** Whether the cell at Location and its neighbours have finished loading (or have nothing to load). */
	bool IsLoadedAround(const FVector& Location) const;

	/** Time of day (hours; any value, wraps at 24) and weather, Previous fading into Weather as Blend goes 0 -> 1. */
	void SetSky(float Hour, const FFormKey& Weather, const FFormKey& Previous, float Blend);
	/** A weather from the worldspace's climate, by chance (Random in [0, 1)); null if it has none. */
	FFormKey PickWeather(float Random) const;
	/** The world weather setting: what SetSky's weathers are drawn with (snow cover, bare trees, fog...). */
	void SetWorldWeather(ECEWorldWeather Mode) { WorldWeather = Mode; }
	ECEWorldWeather GetWorldWeather() const { return WorldWeather; }
	/** Whether a weather is of the setting's kind (always for Climate). */
	bool FitsWorldWeather(ECEWorldWeather Mode, const FFormKey& Weather);
	/** A weather made for a story moment or place (quest memories, radiation storms, tests): scripts keep it whatever the setting. */
	bool IsStoryWeather(const FFormKey& Weather);
	/**
	 * A weather of the setting's kind, by chance: the climate's own that fit, else any in the load order that fit
	 * (not radiation storms or quest weathers); for Gloom the thickest fog. Null if none fit (Winter in the base game:
	 * its weathers have no snow) - then the climate's, with snow added over it.
	 */
	FFormKey PickWorldWeather(ECEWorldWeather Mode, float Random);
	/** The weathers PickWorldWeather draws from now (empty: none, the climate's go on). */
	TArray<FFormKey> WorldWeatherChoices(ECEWorldWeather Mode);
	/** Whether the setting is content with this weather (always for Climate, and when it has no choices of its own). */
	bool IsWorldWeatherChoice(ECEWorldWeather Mode, const FFormKey& Weather);
	/** How far one can see through the setting's weather now, game units (fog): unlimited unless Gloom. */
	float GetSightLimit() const { return SightLimit; }
	/** Cells or distant LOD still being built: what they asked for is held only by name until their components exist. */
	bool IsStreaming() const { return !Loading.IsEmpty() || !LodLoads.IsEmpty(); }
	/** Whether the climate here has that weather among its own. */
	bool ClimateHas(const FFormKey& Weather) const;
	/** A weather by editor ID (the climate's, case-insensitive) or form key text ("Fallout4.esm:02B52A"); null if none. */
	FFormKey FindWeather(const FString& Name);
	const FClimate& GetClimate() const { return Climate; }
	/** Editor ID of a weather (empty if it isn't one). */
	FString GetWeatherName(const FFormKey& Weather);

	/** For the console: the drifts built round the player. */
	FString DescribeDrifts() const;
	/** Grid square (game units / 4096) of an Unreal-space position. */
	static FIntPoint GridAt(const FVector& Location);
	/** Whether distant trees and buildings cast shadows (ce.Lod.Shadows = Mode) under a light this high (the sine of its angle up). */
	static bool LodObjectsCastShadows(int32 Mode, float LightHeight, bool bNow);
	/** How far (cm) the waves of a cell's own water reach above and below its level in this wind. */
	static double WaveReach(float WindStrength);
	/**
	 * Whether a camera this far (cm) below the water's level sees the underwater fog: only from below the waves' reach,
	 * as in their troughs it's in the open. bNow: whether it does already (it starts a little deeper than it ends).
	 */
	static bool IsViewUnderwater(double Depth, double Reach, bool bNow);

	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;

private:
	/** Unloads far cells and starts loading missing ones nearest Center (at most MaxStarts more in flight); the host
	 *  also keeps cells round Others (other players' squares, ce.Exterior.FriendRadius). */
	void UpdateCells(const FIntPoint& Center, int32 MaxStarts, TConstArrayView<FIntPoint> Others = {});
	/** Starts a grid square's background load; false if the worldspace has no cell there. */
	bool StartGridCell(const FIntPoint& Grid);
	/** Works on loading cells, nearest Center (or one of Others) first, until Deadline. */
	void ContinueLoads(const FIntPoint& Center, double Deadline, TConstArrayView<FIntPoint> Others = {});
	/** Whether an actor stands in this exterior (not in an interior elsewhere). */
	bool IsInThisArea(const AActor* Actor) const;
public:
	/** Multiplayer areas: the slot (CEWorld::AreaOrigin) this worldspace is laid out in; set before LoadWorld. */
	void SetAreaSlot(int32 Slot) { AreaSlot = Slot; SlotOrigin = CEWorld::AreaOrigin(Slot); }
	int32 GetAreaSlot() const { return AreaSlot; }
	const FVector& GetOrigin() const { return SlotOrigin; }
	/** Host with friends elsewhere: whether the local player is out here. Unviewed it streams round the players who
	 *  are, without sky, sun, grass, drifts, distant LOD or sound (see ACECellActor::SetViewed). */
	void SetViewed(bool bInViewed);
	bool IsViewed() const { return bViewed; }
private:
	int32 AreaSlot = 0;
	FVector SlotOrigin = FVector::ZeroVector;
	bool bViewed = true;

	/** Distant LOD: picks the chunks wanted around Center and starts loading missing ones. */
	void UpdateLod(const FIntPoint& Center);
	/** Turns loaded LOD chunks into components until Deadline; drops unwanted chunks once nothing is loading. */
	void ContinueLod(double Deadline);
	/** Turns the LOD chunks' shadows on or off, a few a frame, as the light's height or ce.Lod.Shadows changes. */
	void UpdateLodShadows();
	void SetCellLoaded(const FIntPoint& Grid, bool bLoaded);
	void FlushLodMask();
	/** Weather record, read and decoded on first use (null if it isn't a weather). */
	const FWeather* GetWeather(const FFormKey& Weather);
	/** Sun, sky dome, fog and ambient from the current time and weather. */
	void ApplySky(const FVector& Camera);
	FString LodPath(const FIntVector& Chunk, bool bObjects) const;
	/** The object chunk drawn with a terrain chunk (a coarser one for the finest levels), or X = 0 for none. */
	FIntVector LodObjectChunk(const FIntVector& Chunk) const;

	FFormKey WorldForm;
	/** Lower-case worldspace editor ID: the LOD files' folder and prefix. */
	FString WorldName;
	FString LodWaterNoise;
	float DefaultLandHeight = 0.f;
	FIntPoint LastCenter = FIntPoint(MAX_int32, MAX_int32);
	double LastUnloadMs = 0, LastLoadMs = 0;
	float DefaultWaterHeight = 0.f;
	FFormKey DefaultWaterType;

	UPROPERTY(Transient)
	TMap<FIntPoint, TObjectPtr<ACECellActor>> Cells;
	/** Cells still loading (not yet placed). */
	UPROPERTY(Transient)
	TMap<FIntPoint, TObjectPtr<ACECellActor>> Loading;
	/** Grid squares with no cell, or whose cell failed to load: not retried. */
	TSet<FIntPoint> Empty;

	/** LOD chunks (level, X, Y) on screen, terrain and objects. */
	UPROPERTY(Transient)
	TMap<FIntVector, TObjectPtr<UStaticMeshComponent>> LodTerrain;
	UPROPERTY(Transient)
	TMap<FIntVector, TObjectPtr<UStaticMeshComponent>> LodObjects;
	struct FLodLoad
	{
		FIntVector Chunk;
		TFuture<TSharedPtr<FCEPreparedAssets>> Task;
		TSharedPtr<FCEPreparedAssets> Prepared;
	};
	TArray<FLodLoad> LodLoads;
	TOptional<FVector> Focus;
	TSet<FIntVector> LodWanted;
	FIntPoint LodCenter = FIntPoint(MAX_int32, MAX_int32);
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LodMask;
	TArray<uint8> LodMaskData;
	bool bLodMaskDirty = false;
	bool bLodObjectShadows = false;

	/** Water surface heights of the loaded cells round the camera (one texel per cell) for the sun's light function. */
	static constexpr int32 WaterMapSize = 16;
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> WaterMap;
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> SunWaterMaterial;
	FIntPoint WaterMapOrigin = FIntPoint(MAX_int32, MAX_int32);
	bool bWaterMapDirty = true;
	/** The worldspace's water type (NAM2). */
	FWaterType DefaultWater;
	/** Rebuilds the water map round the camera when cells changed or the camera moved on, and feeds the sun. */
	void UpdateSunWater(const FVector& Camera);

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UDirectionalLightComponent> Sun;
	/** Lightning flashes: a second, shadowless directional light pulsed from the shared clock. */
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UDirectionalLightComponent> Lightning;

	/** Fires and embers in fire weather (CEWildfire.h). */
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<class UCEWildfireComponent> Wildfire;
	/** The flash's light this frame (colour x intensity on the sun's scale / pi), for lighting rain. */
	FLinearColor LightningNow = FLinearColor::Black;
	/** Wind for trees and plants (MPC_CE_Wind), from the weather. */
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialParameterCollection> WindCollection;
	/** Weather on surfaces and water (MPC_CE_Weather): wetness, snow cover, rain, the roof capture, splashes. */
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialParameterCollection> WeatherCollection;
	float SurfaceWet = 0.f;
	float SurfaceSnow = 0.f;
	/** Sand lying (0..1): blown in by sand storms (and dust weathers), blown off again after. */
	float SurfaceSand = 0.f;
	/** Drifts of snow or sand (CEDrifts.h), from the cover and the wind it came in. */
	TSharedPtr<class FCEDrifts> Drifts;
	float DriftAmount = 0.f;
	/** How much of the sky the fog hides this frame (0..1) and that fog's far colour: what the ambient from above is. */
	float AmbientSkyFog = 0.f;
	FLinearColor AmbientFogColor = FLinearColor::Black;
	bool bDriftSand = false;
	/** The sand storm's own blown sand (a particle type of ours: the game has none), and its streak texture. */
	UPROPERTY(Transient)
	TObjectPtr<class UTexture2D> SandTexture;
	UTexture2D* GetSandTexture();
	/** Snow falling now (0..1; not ash), for what gathers on characters. */
	float SnowfallNow = 0.f;
	/** Rain and blown sand/dust falling now (0..1), and how foggy the weather's own fog is (0..1): the fog clouds'. */
	float RainfallNow = 0.f;
	float SandfallNow = 0.f;
	float FogWeatherThickness = 0.f;
	/** Volumetric fog (CEWeatherFog.cpp): the cloud rolled in so far, and the drifting banks. */
	void UpdateVolumetricFog(const FVector& Camera, bool bGloom, bool bSand, const FLinearColor& FogColor, float DeltaSeconds);
	void HideVolumetricFog();
	/** How much the sun shines through the weather (1 clear, low overcast): its light shafts in the fog. */
	float SunThrough = 1.f;
	/** Ground grass (CEGroundGrass.cpp): built a cell at a time near the camera from the cells' ground cover. */
	void UpdateGroundGrass(const FVector& Camera);
	void BuildGroundGrass(const TSharedPtr<const struct FCEGroundCover>& Cover);
	/** Makes the pending cell's grass components until the time budget's spent; true when it's all made. */
	bool ContinueGroundGrass(double BudgetSeconds);
	void ClearGroundGrass();
public:
	/** A cell's drifts were (re)built or dropped: its ground grass is made again against them. */
	void DriftsChanged(const FIntPoint& Grid);
private:
	/** A cell's grass placed, its components still to make (a few a frame: 46-87 a cell took 5-30 ms at once). */
	TSharedPtr<struct FCEGrassPending> GrassPending;
	TMap<FIntPoint, TArray<TWeakObjectPtr<class UHierarchicalInstancedStaticMeshComponent>>> GrassCells;
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UHierarchicalInstancedStaticMeshComponent>> GrassComponents;
	float FogCloud = 0.f;
	float FogTime = 0.f;
	float FogLogAt = -100.f;
	struct FFogBank { FVector At = FVector::ZeroVector; float Size = 30.f, Life = -1.f, Age = 0.f, Strength = 1.f; };
	TArray<FFogBank> FogBankState;
	UPROPERTY(Transient)
	TArray<TObjectPtr<class ULocalFogVolumeComponent>> FogBanks;
	ECEWorldWeather WorldWeather = ECEWorldWeather::Climate;
	float SightLimit = TNumericLimits<float>::Max();
	/** The load order's weathers by kind (filled on first use), and a snow particle type for Winter over others. */
	TMap<uint8, TArray<FFormKey>> WorldWeatherCandidates;
	TOptional<FFormKey> FallbackSnow;
	FFormKey FindFallbackSnow();
	/** The setting's look on materials (MPC_CE_Weather World: bare trees, thinned ground plants, ice, frost). */
	void ApplyWorldLook();
	/** The wind now (direction it blows towards, Unreal xy; strength 0..1.5), and the wind the lying snow fell in. */
	FVector2D WindNow = FVector2D(1, 0);
	float WindNowStrength = 0.f;
	FVector2D SnowDrift = FVector2D(1, 0);
	float SnowDriftStrength = 0.f;
	void ApplySurfaceWeather(float Rain, float Snow, float Sand, const FLinearColor& OcclusionInfo, bool bOcclusion, const FVector& Camera);
	/** Multiplayer clients: the host's cover, eased towards (nothing builds or melts here on its own). */
	bool bFollowHostSurface = false;
	FCESurfaceState HostSurface;
	bool bSurfaceRestored = false;
public:
	/** What lies on surfaces now (the host's, to send). */
	FCESurfaceState GetSurfaceState() const;
	/** Sets what lies now at once (tests, the console). */
	void SetSurfaceState(const FCESurfaceState& State);
	/** A client: follow the host's cover from now on. */
	void SetHostSurfaceState(const FCESurfaceState& State) { HostSurface = State; bFollowHostSurface = true; }
	/** Rings on the water from something entering or moving through it (world position at the surface). */
	static void AddSplash(UWorld* World, const FVector& Location);
private:
	void ApplyWind(const FVector& Camera, const FWeather& Current, const FWeather* Previous, float Blend);
	void SetWind(const FVector2D& Direction, float Strength, const FVector& Camera);
	FClimate Climate;
	TMap<FFormKey, TOptional<FWeather>> Weathers;
	TMap<FFormKey, TOptional<FImageSpace>> ImageSpaces;
	/** The weather's image space at the current hour (blended between its time slots). */
	FImageSpace WeatherImageSpace(const FWeather& Weather);
	/** The weather's god rays at the sky's hour (its GDRY records, blended between times of day); false if it names none. */
	bool WeatherGodRays(const FWeather& Weather, FGodRays& Out);
public:
	/** Logs the climate's weathers' god rays (ce.Sky.GodRaysSurvey). */
	void SurveyGodRays();
private:
	TMap<FFormKey, TOptional<FGodRays>> GodRaysCache;
	/** The god rays now (blended through a weather transition), when the weathers name them: the fog's light shafts. */
	FGodRays SkyGodRays;
	bool bSkyGodRays = false;
	/** Lumen GI outdoors as last applied (ce.Lighting 1, ce.Lighting.LumenOutdoors). */
	bool bLumenLook = false;
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> FogMaterial;
	/** The underwater fog (M_CE_Underwater), weighted 1 while the camera is under water (IsViewUnderwater). */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> UnderwaterMaterial;
	bool bUnderwater = false;
	/** Sky textures (cloud layers) asked for, and their loads in flight. */
	TSet<FString> SkyTexturesRequested;
	TArray<FLodLoad> SkyLoads;
	/** Starts loading a weather's cloud textures in the background (once). */
	void RequestSkyTextures(const FWeather& Weather);
	void RequestTextures(const TArray<FString>& Paths);

	/** Precipitation: two layers so one weather's rain can fade out while the next one's snow fades in. */
	static constexpr int32 MaxPrecipitation = 32768;
	struct FPrecipitationType
	{
		FPrecipitation Data;
		FString Texture;
	};
	TMap<FFormKey, TOptional<FPrecipitationType>> Precipitations;
	const FPrecipitationType* GetPrecipitation(const FFormKey& Form);
	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> PrecipitationMesh;
	/** Per layer, nested boxes (cascades) of 1x, 3x and 9x the game's box, so precipitation shows into the distance. */
	static constexpr int32 PrecipCascades = 3;
	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> PrecipitationLayers[2 * PrecipCascades];
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> PrecipitationMaterials[2 * PrecipCascades];
	FFormKey PrecipitationShown[2];
	FVector PrecipitationPhase[2 * PrecipCascades];
	UStaticMesh* BuildPrecipitationMesh();
	/** Top-down depth round the camera: precipitation below the highest surface (roofs, bridges) is hidden. */
	UPROPERTY(Transient)
	TObjectPtr<class USceneCaptureComponent2D> PrecipitationCapture;
	UPROPERTY(Transient)
	TObjectPtr<class UTextureRenderTarget2D> PrecipitationDepth;
	FVector PrecipitationCaptureAt = FVector(1e30);
	double PrecipitationCaptureTime = -1.0;
	/** Updates the capture if needed; false if occlusion is off. Out = centre x, y relative to the camera, width, capture height relative to the camera. */
	bool UpdatePrecipitationOcclusion(const FVector& Camera, FLinearColor& OutInfo);
	void UpdatePrecipitation(const FVector& Camera, const FWeather& Current, const FWeather* Previous, const FWeatherSample& Sample);
	float SkyHour = 10.f;
	FFormKey SkyWeather;
	FFormKey SkyPrevious;
	float SkyBlend = 1.f;
	/** Weather sounds (rain, wind) for SoundWeather, and when thunder next rolls. */
	FFormKey SoundWeather;
	TArray<int32> WeatherSoundHandles;
	FFormKey ThunderSound;
	double NextThunderAt = 0.0;
	/** Thunder follows the lightning (which comes from the shared clock), so every player hears it alike: due at
	 *  (platform seconds; negative: none), how loud, and whether the last frame flashed. Weathers with thunder but
	 *  no lightning roll it from the shared clock too (one chance per 20 s slot). */
	double PendingThunderAt = -1.0;
	float PendingThunderVolume = 1.f;
	bool bWasFlashing = false;
	float LightningAmountNow = 0.f;
	int64 LastThunderSlot = -1;
	FFormKey WorldMusic;
	/** The grid cell whose acoustic space (XCAS: reverb and ambient loop) the player hears; and that space. */
	FIntPoint AudioGrid = FIntPoint(MAX_int32, MAX_int32);
	FFormKey AudioSpace;
	FFormKey AudioCell;
	void UpdateAcousticSpace(const FIntPoint& Grid);
	void TickWeatherSounds();
	double LastAmbientTime = -1.0;
	FLinearColor LastAmbient[6];
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UStaticMeshComponent> SkyDome;
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> SkyMaterial;
	/** Unreal's sky (CESkyAtmosphere.cpp, ce.Sky.Mode 1-2): the atmosphere, the dome's clouds-only material over it,
	 *  volumetric clouds and their material. Made when first wanted. */
	UPROPERTY(Transient)
	TObjectPtr<class USkyAtmosphereComponent> Atmosphere;
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> SkyOverMaterial;
	UPROPERTY(Transient)
	TObjectPtr<class UVolumetricCloudComponent> CloudVolume;
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> CloudMaterial;
	float CloudCoverageNow = 0.4f;
	double UnrealSkyLogAt = -100.0;
	void UpdateUnrealSky(const FWeatherSample& Sample, float Bright, float Coverage, float Rain);
	/** How much of the sky a weather's clouds cover now (0..1): its painted layers, floored or capped by its kind. */
	static float WeatherCloudCover(const FWeather& Weather, const FWeatherSample& Sample);
public:
	/** The Sky setting (ce.Sky.Mode): 0 the game's dome, 1 Unreal's atmosphere, 2 and volumetric clouds. */
	static int32 UnrealSkyMode();
private:
	UPROPERTY(Transient)
	TObjectPtr<UTextureCube> AmbientCube;
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USkyLightComponent> SkyLight;
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UExponentialHeightFogComponent> Fog;
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPostProcessComponent> PostProcess;
	/** Cells were unloaded since the asset cache was last trimmed. */
	bool bUnloadedSinceTrim = false;
};
