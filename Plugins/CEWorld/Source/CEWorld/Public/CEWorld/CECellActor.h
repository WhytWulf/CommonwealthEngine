// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CECoordinates.h"
#include "GameFramework/Actor.h"
#include "CEData/FormKey.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAssetCache.h"
#include "Async/Future.h"
#include "CECellActor.generated.h"

class UInstancedStaticMeshComponent;
class UMaterialInstanceDynamic;
class UPostProcessComponent;
class USkyLightComponent;
class UExponentialHeightFogComponent;
class UTextureCube;
class ULocalLightComponent;
struct FCellRenderList;
class FCEGameData;
/** A cell read and parsed off the game thread, waiting to be placed (see ACECellActor::BeginLoadExteriorCell). */
struct FCECellPrep;

/**
 * One loaded interior cell: instanced meshes and lights built from the cell's
 * render list, plus the cell's look: directional ambient (a sky light whose
 * cubemap holds the six face colours, so screen-space AO darkens it), fog and
 * the image space's eye adaptation and colour grading.
 *
 * Lighting mode (ce.Lighting): 0 = game-style (the cell's ambient light, no
 * dynamic GI, screen-space AO and reflections), 1 = Lumen (global
 * illumination from the lights; the cell ambient is scaled by
 * ce.LumenAmbientScale so it isn't counted twice).
 */
UCLASS()
class CEWORLD_API ACECellActor : public AActor
{
	GENERATED_BODY()

public:
	/** The ray tracing scene on only where it's used (hardware Lumen), unless ce.Render.RayTracing says otherwise. */
	static void UpdateRayTracing(bool bLumen);
	/** Screen-space ambient occlusion as the game has it (contact shading in corners, under furniture), off under Lumen. */
	static void ApplyAmbientOcclusion(struct FPostProcessSettings& Settings, bool bLumen);
	/** Whether Lumen GI is wanted (ce.Lighting 1; outdoors also ce.Lighting.LumenOutdoors). */
	static bool WantsLumen(bool bExterior);
	/** The GI and reflection methods (Lumen, screen-space GI or none, ce.Lighting.LumenReflections) and ambient occlusion. */
	static void ApplyLightingMethod(struct FPostProcessSettings& Settings, bool bLumen);
	/** Indoors under Lumen: the share of the cell's ambient kept (ce.LumenAmbientScale) as untraced sky light. */
	static void ApplyInteriorAmbient(struct FPostProcessSettings& Settings, bool bLumen);
	/** Re-lights the world's loaded interior cells after a lighting setting changed (ce.Lighting, ScreenGI, reflections);
	 *  the exterior follows by itself each frame. */
	static void RefreshLighting(UWorld* World);
	ACECellActor();
	/** Trigger volumes' collision object type ("Trigger" in DefaultEngine.ini): not world geometry, so traces for walls pass them. */
	static constexpr ECollisionChannel TriggerChannel = ECC_GameTraceChannel1;

	/** Builds the cell's contents. Blocks while meshes and textures load. */
	bool LoadCell(const FFormKey& Cell, FString& OutError);
	/**
	 * Multiplayer areas: the slot (CEWorld::AreaOrigin) the cell is laid out in; set before loading. Placements are
	 * measured from the slot's origin (PlacedTransform), and game positions read back snap to it.
	 */
	void SetAreaSlot(int32 Slot) { AreaSlot = Slot; SlotOrigin = CEWorld::AreaOrigin(Slot); }
	int32 GetAreaSlot() const { return AreaSlot; }
	/** Host with friends elsewhere: whether the local player is in this place. Unviewed, it's hidden and silent (its
	 *  sky light, fog and interior sound are the whole world's) but still collides and simulates. */
	void SetViewed(bool bInViewed);
	bool IsViewed() const { return bViewed; }
	const FVector& GetOrigin() const { return SlotOrigin; }
	/** A placed reference's game placement in this cell, in Unreal space (with the slot's origin). */
	FTransform PlacedTransform(const FPlacement& Placement) const { FTransform T = CEWorld::ToUnrealTransform(Placement); T.AddToTranslation(SlotOrigin); return T; }
	FVector PlacedPosition(const FVector3f& Position) const { return CEWorld::ToUnrealPosition(Position) + SlotOrigin; }

	/** How an exterior grid cell loads (see ACEExteriorActor, which supplies the sky and light). */
	struct FExteriorOptions
	{
		/** The worldspace's persistent references that fall in this cell's square. */
		TArray<FFormKey> PersistentReferences;
		/** The worldspace's water (WRLD DNAM / NAM2), for cells that don't set their own. */
		float DefaultWaterHeight = 0.f;
		FFormKey DefaultWaterType;
		/** Terrain height where the cell has no heights (game units). */
		float DefaultLandHeight = 0.f;
		/** The exterior's area slot (SetAreaSlot). */
		int32 AreaSlot = 0;
	};
	/** Loads an exterior grid cell: its references, persistent references and terrain; no interior lighting. */
	bool LoadExteriorCell(const FFormKey& Cell, const FExteriorOptions& Options, FString& OutError);

	/**
	 * Loads an exterior cell without stalling the game: reading and parsing run on a worker thread, then
	 * ContinueLoad creates the Unreal objects a slice at a time. Call ContinueLoad every frame until it
	 * stops returning Loading.
	 */
	void BeginLoadExteriorCell(const FFormKey& Cell, const FExteriorOptions& Options);
	enum class ELoadProgress : uint8 { Loading, Done, Failed };
	/** Works on the load until FPlatformTime::Seconds() passes Deadline (game thread). */
	ELoadProgress ContinueLoad(double Deadline, FString& OutError);
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;

	/** What activating something did. */
	struct FActivation
	{
		/** For logging; empty if nothing was in reach. */
		FString Description;
		/** A load door: the caller moves the player to TeleportDoor's cell, at Arrival (game placement). */
		bool bTeleport = false;
		FFormKey TeleportDoor;
		FPlacement Arrival;
		/** An object that started opening or closing (for replication). */
		FFormKey Toggled;
		bool bNowOpen = false;
		/** What was activated (door, lid, scripted object), for OnActivate; null if nothing. */
		FFormKey Reference;
		/** Furniture (FURN base) to sit on, and the placed object's transform (Unreal world); null base if not furniture. */
		FFormKey FurnitureBase;
		FTransform FurnitureTransform;
		/** An item lying about (weapon, ammo, food, junk...) to take: its base and how many; null base if none. */
		FFormKey PickupBase;
		int32 PickupCount = 0;
		/** A terminal (TERM base) to use; null if none. */
		FFormKey TerminalBase;
		/** A container (CONT base) to search, and where it is (Unreal world); null base if none. Its lid (if any) opens. */
		FFormKey ContainerBase;
		FVector ContainerLocation = FVector::ZeroVector;
		/** Reference is a locked door or container (shut): nothing opened; the caller unlocks it or offers to pick it. */
		bool bLocked = false;
		/** The moving parts (this cell's) that Toggled is, which ApplyActivation swings; none if nothing moves. */
		int32 AnimatedIndex = INDEX_NONE;
	};

	/**
	 * Uses whatever is in front of the viewer (the game's Activate): a door or lid within Reach (cm) along
	 * Direction opens or closes; a load door asks to travel. Server side.
	 */
	FActivation ActivateAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore);
	/**
	 * What ActivateAlong would do, changing nothing: what E uses there. The HUD's prompt asks this too, so the prompt
	 * names what activation uses (see CEActivation: what the crosshair is straight on wins over nearby guesses).
	 */
	FActivation ResolveActivation(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore) const;
	/** Does what a resolved activation moves (a door or lid swings). */
	void ApplyActivation(FActivation& Activation);
	/**
	 * ResolveActivation for a view in World, over the cells activation searches (an exterior's: the viewer's and its
	 * neighbours'; otherwise the cell the view hit). OutCell: the cell whose object it is (null if none).
	 */
	static FActivation ResolveActivationInWorld(UWorld* World, const FHitResult& Hit, const FVector& Start, const FVector& Direction, float Reach,
		const AActor* Ignore, const ACECellActor** OutCell);

	/** The reference a trace hit, if it's one of this cell's objects. */
	FFormKey ReferenceAt(const FHitResult& Hit) const;
	/** The model (mesh data path) of this cell's object a trace hit, as drawn (swaps, collections); null if not one of them. */
	const FString* MeshPathAt(const FHitResult& Hit) const;
	/**
	 * A named activator that is only a box (a primitive, no model: Conquest's "Camping Supplies" moved onto the
	 * player) the aim enters within Limit, or that the viewer stands in (then at Limit: anything else in reach goes
	 * first). Null if none.
	 */
	FFormKey ActivatorBoxAlong(const FVector& Start, const FVector& Direction, double Limit, double* OutDistance = nullptr) const;
	/** One shape this cell draws for a reference: a static mesh (Mesh) or a skinned plant species (Skinned), where. */
	struct FDrawnShape
	{
		UPrimitiveComponent* Source = nullptr; // what draws it (its materials; an instanced batch's are its instances')
		UStaticMesh* Mesh = nullptr;
		class USkeletalMesh* Skinned = nullptr;
		FTransform World;
	};
	/** What's drawn of a reference here now, as Unreal draws it (grown trees, plant species, look stand-ins, swaps);
	 *  nothing hidden. The workshop's highlight outlines these. */
	void GetDrawnShapes(const FFormKey& Reference, TArray<FDrawnShape>& Out) const;
	/** Debug: how a reference is drawn here (its components, shared or not, hidden, colliding). */
	void DescribeReference(const FFormKey& Reference, TArray<FString>& Lines) const;
	/**
	 * The nearest of this cell's placed objects that Accept takes whose model bounds the ray From + Direction * t
	 * (t up to MaxDistance) crosses: for things a trace passes through (bushes, plants, grown trees' leaves). Along gets t.
	 */
	FFormKey ReferenceAlong(const FVector& From, const FVector& Direction, double MaxDistance, TFunctionRef<bool(const FFormKey& Reference, const FFormKey& Base)> Accept, double& Along) const;
	/** Whether a trace hit one of this cell's trees (a TREE, or a model under landscape/trees). */
	bool IsTreeAt(const FHitResult& Hit) const;
	/** The light a shot or blow that hit here breaks, if any: the light's own model (a bulb), or a small fixture right
	 *  at a light (ce.Lights.BreakRadius). Null if none, or it's broken already. */
	FFormKey FindBreakableLight(const FHitResult& Hit) const;
	/** Where a light of this cell is (false if it has none). */
	bool GetLightLocation(const FFormKey& Reference, FVector& OutLocation) const;
	TConstArrayView<FFormKey> GetLightReferences() const { return LightReferences; }
	/** For the `lights` command: a light of this cell's reference and rooms ("" if not one of its lights). */
	FString DescribeLight(const class ULocalLightComponent* Light) const;
	/** The game's spark burst for a breaking light: its model and sound (null/empty when the data has none). */
	static void GetLightBreakEffect(const UWorld* World, FString& OutModel, FFormKey& OutSound);
	/** What a trace hit, if it's one of this cell's objects: reference, base, plugin, mesh, collision (the inspect command). */
	FString Describe(const FHitResult& Hit) const;
	/** Debugging (nearrefs): the placed items within Radius game units of a game position whose model path contains Filter, one line each. */
	void ListItemsNear(const FVector3f& GamePosition, float Radius, const FString& Filter, TArray<FString>& Out) const;
	/** For the console: a moving reference's parts, where each is now (game units) and whether it collides. */
	TArray<FString> DescribeAnimatedParts(const FFormKey& Reference) const;

	/** Opens or closes a door or lid by reference (animated, or jumping straight to the end pose). False if it has no moving parts. */
	bool SetDoorOpen(const FFormKey& Reference, bool bOpen, bool bAnimate);
	/** Poses doors and lids as UCEScriptSubsystem::SavedDoorState says they were left (no swing, no script events). */
	void ApplySavedDoors();
	/** (Debugging) the door or lid nearest a point (game world space), and how far it is; null if there's none. */
	FFormKey NearestDoor(const FVector& Point, double& OutDistance) const;
	/** Whether a door or lid is open (or opening); unset for objects without moving parts. */
	TOptional<bool> IsDoorOpen(const FFormKey& Reference) const;
	/** Doors that swing (not load doors) whose bounds come within Radius of Point: reference and bounds. */
	TArray<TPair<FFormKey, FBox>> FindDoorsNear(const FVector& Point, double Radius) const;
	/** Every door's bounds (load doors' too): what mustn't be blocked (drifts). */
	TArray<FBox> GetDoorBoxes() const;
	/** The cell's terrain (exteriors; null indoors). */
	UPrimitiveComponent* GetLandscape() const { return Landscape; }
	/** What its ground grows (exterior cells with grass; null otherwise). */
	TSharedPtr<const struct FCEGroundCover> GetGroundCover() const { return GroundCover; }
	/** A door's (or any animated object's) moving pieces, for an actor to pass through as it walks the doorway. */
	TArray<UPrimitiveComponent*> GetAnimatedComponents(const FFormKey& Reference) const;
	/** Whether this cell has the reference as an animated object (moving parts). */
	bool HasAnimated(const FFormKey& Reference) const;
	/**
	 * Plays one of the reference's NIF sequences by name (a script's PlayAnimation / PlayGamebryoAnimation): from the
	 * start, then holds the last frame (or loops, for looping sequences). Its text keys and its end are reported to
	 * the script system as animation events. False if the reference or the sequence isn't here. Skip: seconds already
	 * played elsewhere (a remote player catching up with the host; no events for them).
	 */
	bool PlayAnimation(const FFormKey& Reference, const FString& Sequence, float Skip = 0.f);
	/**
	 * Poses an animated object's parts by node name from bone-local transforms in Unreal space (an object graph's Havok
	 * clips: baby Shaun); parts not named keep their rest. False if the reference isn't here or no part was named.
	 */
	bool PoseParts(const FFormKey& Reference, const TMap<FName, FTransform>& Locals);
	/** An animated object's parts (its moving nodes), for logs. */
	TArray<FString> GetPartNames(const FFormKey& Reference) const;
	/** The sequence a script or the world start last posed a moving reference with (empty: none, or its own idle). */
	FString GetScriptedSequence(const FFormKey& Reference) const;
	/** The reference's animation sequences with their lengths, e.g. "Stage2 (43.3 s)"; empty if it has none here. */
	TArray<FString> GetAnimationNames(const FFormKey& Reference) const;
	const FFormKey& GetCell() const { return LoadedCell; }

	/** Removes the startup map's own lights and fog, which don't belong in a cell. */
	static void ClearStartupLighting(UWorld* World);
	/** Eye adaptation, grading and bloom from a game image space (IMGS), indoors and out. */
	static void ApplyImageSpace(struct FPostProcessSettings& Settings, const FImageSpace& Space, bool bLumen = false);

private:
	/** One mesh of sagging tubes for a cell's bendable splines. */
public:

	/** Where a player entering the cell stands (feet): the COC marker, else the middle of the geometry. */
	bool GetEntryPoint(FVector& OutLocation, FRotator& OutRotation) const;

	const FCEAssetLoadStats& GetLoadStats() const { return LoadStats; }
	int32 NumInstances() const { return InstanceCount; }
	int32 NumLights() const { return Lights.Num(); }

	virtual void Tick(float DeltaSeconds) override;

private:
	/** Cell ambient (sky light), exposure, grading and fog. */
	void ApplyCellLook(const FCellRenderList& List);

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPostProcessComponent> PostProcess;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> Fog;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USkyLightComponent> Ambient;

	/** Volumetric fog: a faint haze the cell's lights scatter in (halos, light shafts). Adds no colour of its own. */
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UExponentialHeightFogComponent> Haze;

	UPROPERTY(Transient)
	TObjectPtr<UTextureCube> AmbientCube;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> MeshComponents;
	/** Nanite foliage species drawn for trees and bushes (UCEAssetCache::GetFoliageSpecies), one per species. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UInstancedSkinnedMeshComponent>> FoliageComponents;
	/** Each foliage species instance (kept so the world weather can strip or restore leaves: SetFoliageBare). */
	struct FFoliagePlacement
	{
		class USkeletalMesh* Species = nullptr; // kept alive by the asset cache
		UMaterialInterface* Leaves = nullptr;
		FTransform World;
		/** 0..1 from the reference (the same on every machine): bare when below the bare share. */
		float Pick = 0.f;
		FFormKey Reference;
		bool bLeafy = false;
		/** Fire weather set it alight: leaves gone, bark charred (until the cell unloads). */
		bool bCharred = false;
		/** Its reference disabled (scrapped, a script's Disable): not drawn. */
		bool bHidden = false;
	};
	enum class EFoliageLook : uint8 { Leafy, Bare, Charred };
	EFoliageLook GetFoliageLook(const FFoliagePlacement& Placement) const;
	void RebuildFoliage();
	TArray<FFoliagePlacement> FoliagePlacements;
	/** Components by (species, other leaves, look); also in FoliageComponents. */
	TMap<TTuple<class USkeletalMesh*, UMaterialInterface*, uint8>, class UInstancedSkinnedMeshComponent*> FoliageByKey;
	float FoliageBare = 0.f;
	bool bFoliageRegistered = false;
	class UInstancedSkinnedMeshComponent* GetFoliageComponent(class USkeletalMesh* Species, UMaterialInterface* Leaves, EFoliageLook Look);
public:
	/** The world weather's share of trees and bushes bare of leaves (MPC_CE_Weather World.x): foliage species follow. */
	void SetFoliageBare(float Bare);
	/** A placed tree or bush has caught fire (UCEWildfireComponent): its foliage species burns to a charred snag. */
	void SetFoliageCharred(const FFormKey& Reference);
	/** A placed reference's hash that's the same on every machine and in every session (FFormKey's own hash isn't:
	 *  its plugin is an FName). */
	static uint32 StableReferenceHash(const FFormKey& Reference);
private:
	/** For Describe: the placed items, and which item each component instance came from. */
	TArray<FCellRenderList::FItem> PlacedItems;
	TArray<FCellRenderList::FActor> PlacedActors;
	TArray<FCellRenderList::FMarker> PlacedMarkers;
	TSharedPtr<class FCENavGraph> Navigation;
public:
	/** Something an actor can use where it stands: furniture (FURN, visible or a sit/lean marker) or an idle marker (IDLM). */
	struct FUsable
	{
		FFormKey Reference;
		FFormKey Base;
		uint32 BaseType = 0;
		/** The placed object (Unreal world). */
		FTransform Transform;
	};
	/** The cell's usable objects within Radius (cm) of Near; furniture whose scripts block activation is left out. */
	TArray<FUsable> FindUsables(const FVector& Near, double Radius) const;
	/** The cell's placed things of a base type (WEAP: guns lying about) within Radius (cm) of Near, still in the world. */
	TArray<FUsable> FindPlacedOfType(const FVector& Near, double Radius, uint32 BaseType) const;

	/** A placed object fire can take hold on (a dead tree, stump, log, leaf pile, dead brush). */
	struct FFlammable
	{
		FFormKey Reference;
		/** The placed mesh's bounds (Unreal world). */
		FBox Box;
	};
	/**
	 * The cell's placed meshes whose model path holds one of Keywords (comma separated, lower case; a leading '-'
	 * excludes). Worked out once per keyword list.
	 */
	const TArray<FFlammable>& GetFlammables(const FString& Keywords);
	/** As GetFlammables, worked out each time (no cache): any placed meshes by model file name. */
	TArray<FFlammable> FindPlacedByModel(const FString& Keywords) const;
	/** A drawn placed object (its own, not part of a collection): where, its bounds (Unreal world), its base. */
	struct FPlacedObject
	{
		FFormKey Reference, Base;
		uint32 BaseType = 0;
		FTransform World;
		FBox Box = FBox(ForceInit);
		FString MeshPath;
	};
	/** Every drawn placed object of the cell (not collection parts), in no order. */
	TArray<FPlacedObject> GetPlacedObjects() const;
	bool GetPlacedObject(const FFormKey& Reference, FPlacedObject& Out) const;
	/**
	 * Destruction: the reference drawn as another model (a car's hulk) with that model's collision; an empty Model
	 * draws nothing there (blown to pieces). bRestore puts its own model back.
	 */
	void SetReferenceModel(const FFormKey& Reference, const FString& Model, bool bRestore = false);
	/** A component drawn for a reference (a broken prop's remaining piece): hits on it are hits on the reference. */
	void AddReferenceComponent(UPrimitiveComponent* Component, const FFormKey& Reference);
	/**
	 * Debugging: placed things near a point big enough to stop a character (knee high and up) that a character-sized
	 * sweep into passes through, each as "mesh (type ref): why".
	 */
	TArray<FString> FindWalkThrough(const FVector& Near, double Radius) const;

	/**
	 * A scripted trigger volume (a reference with a box primitive): characters walking in and out of it send its
	 * scripts OnTriggerEnter / OnTriggerLeave. Placement in game units, half extents too.
	 */
	/** An exterior cell's share of its worldspace's persistent references (those placed in its square). */
	TConstArrayView<FFormKey> GetPersistentReferences() const { return PersistentReferences; }

	void AddTriggerVolume(const FFormKey& Reference, const struct FPlacement& Placement, const FVector3f& Extents);
	/** A trigger box at a transform (cm), half extents in cm. */
	void AddTriggerBox(const FFormKey& Reference, const FTransform& World, const FVector& HalfExtentsCm);
	/** A trigger volume put somewhere else (a script moved it): its box moves (or one is made here). */
	void MoveTriggerVolume(const FFormKey& Reference, const struct FPlacement& Placement, const FVector3f& Extents);

	UFUNCTION()
	void OnTriggerBeginOverlap(UPrimitiveComponent* Component, AActor* Other, UPrimitiveComponent* OtherComponent, int32 BodyIndex, bool bFromSweep, const FHitResult& Sweep);
	UFUNCTION()
	void OnAutoDoorOverlap(UPrimitiveComponent* Component, AActor* Other, UPrimitiveComponent* OtherComponent, int32 BodyIndex, bool bFromSweep, const FHitResult& Sweep);
	/** A load door's way through (false if it isn't one here): for scripts activating it. */
	bool GetDoorTeleport(const FFormKey& Door, FFormKey& OutTeleportDoor, FPlacement& OutArrival) const;
	UFUNCTION()
	void OnTriggerEndOverlap(UPrimitiveComponent* Component, AActor* Other, UPrimitiveComponent* OtherComponent, int32 BodyIndex);
	/** Where actors can walk in this cell (its navmeshes); null or empty if it has none. */
	const class FCENavGraph* GetNavigation() const { return Navigation.Get(); }
	/** The cell's placed actors (enabled ones), for the game to spawn characters for. */
	const TArray<FCellRenderList::FActor>& GetPlacedActors() const { return PlacedActors; }
	const TArray<FCellRenderList::FItem>& GetPlacedItems() const { return PlacedItems; }
	/**
	 * Loose clutter (multiplayer): the server simulates it; clients draw it where the server's is. The host's: those
	 * moved from where they were placed. Clients': the host's places (others back where placed), moved there smoothly.
	 */
	void GetMovedLooseBodies(TArray<TPair<FFormKey, FTransform>>& Out) const;
	void SetHostLooseBodies(const TMap<FFormKey, FTransform>& Host);
	/**
	 * What scripts made of placed objects (the host's, on every machine): moved or scaled (TranslateTo, SetPosition,
	 * MoveTo, SetScale), another material swap (SetMaterialSwap), an effect shader on it (needs a component of its own).
	 * Such an object is drawn by stand-ins of its own (its placed copy hidden); animated objects and loose clutter keep
	 * their own drawing.
	 */
	struct FObjectLook
	{
		bool bPlaced = false;
		FPlacement Placement;
		TMap<FString, FString> MaterialSwaps;
		bool bOwnComponents = false;
		/** Gliding to Placement (TranslateTo): from where, since when (the server's world seconds), how long. */
		bool bGliding = false;
		FPlacement From;
		double GlideStart = 0.0;
		float GlideSeconds = 0.f;
		/** Where it is at a server time (part way while gliding). */
		FPlacement At(double ServerSeconds) const;
		/** The same object drawn the same way, apart from its glide (a new glide just moves the stand-ins). */
		bool SameDrawing(const FObjectLook& O) const
		{
			return bPlaced == O.bPlaced && MaterialSwaps.OrderIndependentCompareEqual(O.MaterialSwaps) && bOwnComponents == O.bOwnComponents;
		}
		bool operator==(const FObjectLook& O) const
		{
			return SameDrawing(O) && (!bPlaced || (Placement.Position == O.Placement.Position && Placement.Rotation == O.Placement.Rotation
				&& Placement.Scale == O.Placement.Scale)) && bGliding == O.bGliding && (!bGliding || (GlideStart == O.GlideStart
				&& GlideSeconds == O.GlideSeconds && From.Position == O.From.Position && From.Rotation == O.From.Rotation));
		}
	};
	void SetObjectLooks(const TMap<FFormKey, FObjectLook>& Looks);
	/** The stand-ins a reference is drawn with now (empty if it has none here). */
	void GetLookComponents(const FFormKey& Reference, TArray<UStaticMeshComponent*>& Out) const;
	/** A plain placed object here (a mesh of its own, not animated or loose), for tests: the Nth. */
	FFormKey GetPlainObjectReference(int32 Index) const;
	/** A loose clutter body by its reference (null if none here); Index: the Nth of them, for tests. */
	UStaticMeshComponent* FindLooseBody(const FFormKey& Reference) const;
	FFormKey GetLooseBodyReference(int32 Index) const { return LooseBodies.IsValidIndex(Index) ? LooseBodies[Index].Reference : FFormKey(); }
	/** An animated model here drawn by its parts alone (no physics parts), for tests: the Nth; and the frame it's posed in. */
	FFormKey GetAnimatedReference(int32 Index) const;
	bool GetAnimatedFrame(const FFormKey& Reference, FTransform& Out) const;
	/** Wires (splines) as one mesh, owned by Outer. Also the workshop's wires. */
	static UStaticMesh* BuildSplineMesh(UObject* Outer, const TArray<FCellRenderList::FSpline>& Splines, UCEAssetCache& Cache, FCEAssetLoadStats& Stats);
	/** Where a reference of this cell is placed (objects, markers, actors), with its base and the base's type. */
	bool FindReference(const FFormKey& Reference, FTransform& OutTransform, FFormKey* OutBase = nullptr, uint32* OutType = nullptr) const;
	/**
	 * A script enabled or disabled a reference (or its enable parent): its collision markers and own components follow;
	 * triggers and automatic load doors enabled with the player already inside them act at once, as the game's do.
	 */
	void OnReferenceEnableChanged(const FFormKey& Reference, bool bEnabled);
	/** A light broken (bLive: just now, so it flickers out in sparks; else it's just dark). */
	void ShowLightBroken(const FFormKey& Reference, bool bLive);
	void TickBrokenLights(double Now);
	FDelegateHandle LightBrokenHandle;
	struct FDyingLight { TWeakObjectPtr<class ULocalLightComponent> Light; float Intensity = 0.f; double Start = 0.0; };
	TArray<FDyingLight> DyingLights;
	TSet<FFormKey> BrokenShown;
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UCEParticleComponent>> Sparks;
	/** Per burst in Sparks: when it started, when it stops emitting, the model's sequence it plays (if any). */
	struct FSparkTiming { double Start = 0.0; double End = 0.0; FString Sequence; float SequenceStart = 0.f; bool bCounted = false; };
	TArray<FSparkTiming> SparkTimings;
	/**
	 * References shown or hidden (enabled or disabled): their components, their instances in batches, their lights.
	 * Hidden in game (not visibility, which the room culling sets).
	 */
	void ShowReferences(const TMap<FFormKey, bool>& Shown);
	/** SetObjectLooks: what's drawn now, the stand-ins by reference, and the set of stand-in components. */
	TMap<FFormKey, FObjectLook> AppliedLooks;
	TMap<FFormKey, TArray<TWeakObjectPtr<UStaticMeshComponent>>> LookStandIns;
	TSet<TObjectKey<UPrimitiveComponent>> StandInComponents;
	void BuildLook(const FFormKey& Reference, const FObjectLook& Look);
	void ClearLook(const FFormKey& Reference);
	/** A reference's stand-ins where its look says it is at that server time (gliding ones are moved each frame). */
	void PlaceLook(const FFormKey& Reference, const FObjectLook& Look, double Seconds);
	void TickLooks();
	/**
	 * Looks on references drawn by components of their own that move (animated models, loose clutter): applied to
	 * those, not to stand-ins. The transform each was first at (an animated model's frame, a loose body's place).
	 */
	TMap<FFormKey, FTransform> InPlaceLooks;
	/** Of those, the ones a script's material swap is on now. */
	TSet<FFormKey> InPlaceSwapped;
	/** Loose bodies: where scripts last put them (a new place moves them; only a new size leaves them where physics has them). */
	TMap<FFormKey, FPlacement> InPlaceMovedTo;
	/** Puts a reference's own components where (and as) Look says at that server time; null: back as placed. */
	void ApplyLookInPlace(const FFormKey& Reference, const FObjectLook* Look, double Seconds, bool bDrawing);
	/** The server's world seconds (glides are timed by them on every machine). */
	double ServerSeconds() const;
	/** Placed items' own material swaps (their model's MODS, their reference's XMSP): distinct sets, each item's (-1: none). */
	TArray<TMap<FString, FString>> ItemSwapSets;
	TArray<int32> ItemSwapSet;
	/** SetReferenceModel's stand-ins, by reference. */
	TMap<FFormKey, TWeakObjectPtr<UStaticMeshComponent>> ReplacedModels;
	/** What collision each hidden component had, to give back. */
	TMap<TObjectKey<UPrimitiveComponent>, ECollisionEnabled::Type> HiddenCollision;
private:
	TMap<TObjectKey<UPrimitiveComponent>, TArray<int32>> ComponentItems;
	/** Trigger volumes and the references they stand for. */
	TMap<TObjectKey<UPrimitiveComponent>, FFormKey> TriggerReferences;
	/** Collision markers by reference (scripts enable and disable them). */
	TMap<FFormKey, TArray<TWeakObjectPtr<UPrimitiveComponent>>> CollisionMarkers;
	/** Batched instances of disabled references (picked-up items): their transforms, to put back if enabled again. */
	TMap<TPair<TObjectKey<UPrimitiveComponent>, int32>, FTransform> HiddenInstances;
	/** Item types taken by activating them. */
	static bool IsPickupType(uint32 BaseType);
	FDelegateHandle EnableChangedHandle;
	TArray<FFormKey> PersistentReferences;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> Landscape;
	TSharedPtr<const struct FCEGroundCover> GroundCover;
	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> Water;
	/** World Z of the water surface (cm), when the cell has water. */
	TOptional<double> WaterHeightCm;
	/** Water depth at each land point (game units) and the cell's south-west corner (game units), for HasWaterAt. */
	TArray<float> WaterDepths;
	FVector2f WaterOrigin = FVector2f::ZeroVector;
	FWaterType WaterType;
	/** Placed water surfaces: the instance transform, the mesh's local bounds (flat surface at its top), the type. */
	struct FPlacedWaterSurface
	{
		FTransform Transform;
		FBox LocalBox;
		FWaterType Type;
		/** The activator it is (ACTI with a water type: its ATTX names drinking it). */
		FFormKey Base;
	};
	TArray<FPlacedWaterSurface> PlacedWaterSurfaces;
	/** Frozen (the world weather's Winter): solid ice over the water (made on first freeze), and no water to swim in. */
	bool bWaterFrozen = false;
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UBoxComponent>> IceBoxes;
	bool bIceBuilt = false;
public:
	/** Freezes (or thaws) the cell's water: walkable ice at the surface, no swimming. Cheap when unchanged. */
	void SetWaterFrozen(bool bFrozen);
	bool IsWaterFrozen() const { return bWaterFrozen; }
	const TOptional<double>& GetWaterHeight() const { return WaterHeightCm; }
	/** The cell water's type (colours, fog, flow); meaningful when GetWaterHeight is set. */
	const FWaterType& GetWaterType() const { return WaterType; }
	/** Whether the cell's water covers this world XY (not a dry quad). */
	bool HasWaterAt(const FVector& Location) const;
	/**
	 * The water at a position: the cell's own water or one of its placed water objects (ponds, creeks, indoor pools)
	 * whose surface covers this XY and lies above the position (within MaxDepth cm). Surface Z in cm; Type is that
	 * water's type. Waves not included.
	 */
	bool FindWaterAt(const FVector& Location, double& OutSurface, const FWaterType*& OutType, double MaxDepth = 3000.0) const;
	/**
	 * Where a ray first meets water here (the cell's water or a placed water surface, from above), within MaxDistance
	 * cm: the distance along it, the water's type and, for placed water, the activator it is. Nothing solid checked.
	 */
	bool WaterAlong(const FVector& Start, const FVector& Direction, double MaxDistance, double& OutDistance, const FWaterType*& OutType, FFormKey* OutBase = nullptr) const;
	/** Placed hazards here (radiation, lingering fire): where (Unreal world) and the reference's scale. */
	struct FCellHazard
	{
		FFormKey Reference;
		FFormKey Base;
		FVector Location = FVector::ZeroVector;
		float Scale = 1.f;
	};
	const TArray<FCellHazard>& GetHazards() const { return Hazards; }
private:
	TArray<FCellHazard> Hazards;
public:
	/** World Z (cm) of the water surface over this XY, if the cell's water covers it (waves not included). */
	TOptional<double> WaterSurfaceAt(const FVector& Location) const
	{
		return WaterHeightCm.IsSet() && HasWaterAt(Location) ? WaterHeightCm : TOptional<double>();
	}
private:
	/** Bendable splines (power lines, wires), all of the cell's in one mesh. */
	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> Wires;

	bool LoadCellImpl(const FFormKey& Cell, const FExteriorOptions* Exterior, FString& OutError);
	/** Everything about a cell that needs no Unreal objects: safe on any thread. */
	static TSharedRef<FCECellPrep> PrepareCell(const TSharedRef<const FCEGameData>& Data, const UCEAssetCache& Cache, const FFormKey& Cell,
		const FExteriorOptions* Exterior, int32 AreaSlot = 0);
	/** Places a prepared cell whose assets are committed (game thread). */
	bool FinishCell(FCECellPrep& Prep, FString& OutError);
	/** Tells the script system the cell is ready (always true, for chaining after FinishCell). */
	bool NotifyScripts();
	TSharedPtr<FCECellPrep> Pending;
	TFuture<TSharedPtr<FCECellPrep>> PendingTask;

	UPROPERTY(Transient)
	TArray<TObjectPtr<ULocalLightComponent>> Lights;
	/** The reference each light is (as Lights). */
	TArray<FFormKey> LightReferences;
	/** Placed objects' particle systems, and whose they are. */
	UPROPERTY()
	TArray<TObjectPtr<class UCEParticleComponent>> ParticleComponents;
	TArray<FFormKey> ParticleReferences;

	/**
	 * Room and portal visibility, as the game does it: only rooms seen from the
	 * camera's room through portals are drawn. Meshes and lights are grouped by
	 * the set of rooms they touch (a bit mask; 0 = outside every room, always drawn).
	 */
	struct FCullRoom
	{
		FTransform ToWorld;
		FVector Extents;
		double Volume = 0;
		/** Rooms open to this one without a portal. */
		TArray<int32> Linked;
	};
	struct FCullPortal
	{
		FVector Corners[4];
		FVector Center;
		FVector Normal;
		double HalfWidth = 0, HalfHeight = 0;
		int32 RoomA = INDEX_NONE;
		int32 RoomB = INDEX_NONE;
	};
	uint64 RoomMask(const FBox& WorldBox) const;
	int32 FindCameraRoom(const FVector& Location) const;
	/** Rooms visible from the camera, as a mask; all bits when the camera is outside every room. */
	uint64 ComputeVisibleRooms(const FVector& Location, const FMatrix& ViewProjection) const;
	void ApplyRoomVisibility(uint64 Visible);

	TArray<FCullRoom> CullRooms;
	TArray<FCullPortal> CullPortals;
	TArray<uint64> MeshComponentRooms;

	/** A placed object with moving parts (door, container lid) and its animation state. */
	struct FAnimatedInstance
	{
		const struct FCEAnimatedModel* Model = nullptr;
		FFormKey Reference;
		FTransform World;
		TArray<UStaticMeshComponent*> Parts; // parallel to Model->Parts (null where nothing is drawn)
		/** Parts its sequence's visibility keys hide (parallel to Parts; empty until one does). */
		TArray<bool> KeyedHidden;
		/** What each part's own visibility keys last said (hidden), before its parents are taken into account. */
		TArray<bool> OwnHidden;
		/** Texture offsets the sequence's keys last set on parts (by part), so they're only set when they change. */
		TMap<int32, FVector2f> PartUV;
		bool bOpen = false;
		/** Sequence and time the parts are posed at (null = rest pose, i.e. closed). */
		const struct FNifSequence* Pose = nullptr;
		float Time = 0.f;
		bool bPlaying = false;
		bool bReverse = false;
		/** Played by a script: holds its last frame (or loops) rather than the door logic's rest pose. */
		bool bScripted = false;
		/** Some parts are Havok bodies simulated by physics (gates, flaps, swings); StartPhysics joins them up. */
		bool bPhysics = false;
		TArray<class UPhysicsConstraintComponent*> Joints;
		/** The model's parts with this reference's saved ragdoll pose (XRGD) as their rest; empty = the model's own. */
		TArray<struct FNifPart> PosedParts;
		/** The model's skinned shapes (FCEAnimatedModel::Skinned), bent by the parts on the CPU. */
		class UProceduralMeshComponent* Skin = nullptr;
		/** Its particle systems, if it has any. */
		class UCEParticleComponent* Particles = nullptr;
		/**
		 * A light whose model moves its light node (an animated "Omni..." / "AttachLight" part: Vault 111's spinning klaxon
		 * glows): the light rides that part, LightLocal (its own turn, a spot's direction) on top.
		 */
		class ULocalLightComponent* Light = nullptr;
		int32 LightPart = INDEX_NONE;
		FTransform LightLocal;
		/** Per part: from its rest frame back to mesh space (where the skin's vertices are), and the last skinning matrix. */
		TArray<FMatrix44f> SkinRestInverse;
		TArray<FMatrix44f> SkinMatrices;
		/** A part's frame in mesh space: the model's, or this reference's posed one. */
		struct FNifTransform PartToMesh(int32 Part, const struct FNifSequence* Sequence, float At) const;
	};
	TArray<FAnimatedInstance> Animated;
	FFormKey LoadedCell;

	/** Doors, for activation: drawn ones by their mesh bounds, invisible load doors by a door-sized box. */
	struct FDoorTarget
	{
		FFormKey Reference;
		FBox Box;
		int32 AnimatedIndex = INDEX_NONE;
		bool bHasTeleport = false;
		FFormKey TeleportDoor;
		FPlacement TeleportPlacement;
		bool bAutomatic = false;
	};
	TArray<FDoorTarget> Doors;
	/** Doors' open and close sounds, by reference. */
	TMap<FFormKey, TPair<FFormKey, FFormKey>> DoorSounds;
	/** Placed sounds: what plays (handles in the audio subsystem), and repeating ones' next time. */
	struct FPlacedSound
	{
		FFormKey Descriptor;
		FVector Location = FVector::ZeroVector;
		bool bRepeats = false;
		float RepeatMin = 0.f, RepeatMax = 0.f;
		double NextAt = 0.0;
		int32 Handle = 0;
		/** Heard within (cm; 0 = everywhere). Started when the listener comes within it and stopped a little past it. */
		float Range = -1.f;
		bool bLoops = true;
		/** A one-shot that has played: again only after the listener has left and come back. */
		bool bPlayedOnce = false;
	};
	TArray<FPlacedSound> PlacedSounds;
	void StartCellAudio(const struct FCellRenderList& List);
	void TickCellAudio();
	void StopCellAudio();
	/** Automatic load doors' walk-in volumes -> index in Doors. */
	TMap<TObjectKey<UPrimitiveComponent>, int32> AutoDoorVolumes;
public:
	/** For checking joints: each joint of the object a physics part belongs to, its current angles and its limits (degrees). */
	TArray<FString> DescribeJoints(const UPrimitiveComponent* Part) const;
private:
	/** The scripted activator (button, switch) nearest along the ray whose bounds it enters within Limit, if any. */
	FFormKey NearestScriptedActivator(const FVector& Start, const FVector& Direction, double Limit, const class UCEScriptSubsystem& Scripts) const;
	/** Starts or reverses the open/close animation. */
	void ToggleAnimated(FAnimatedInstance& Instance);
	void PoseAnimated(FAnimatedInstance& Instance) const;
	/** Bends the skin to the parts' current places (nothing to do while they're still). */
	void UpdateSkin(FAnimatedInstance& Instance) const;
	/** Loose clutter bodies, once registered: their references and where they were placed (lifted clear). */
	struct FLooseBody
	{
		TWeakObjectPtr<UStaticMeshComponent> Component;
		FFormKey Reference;
		FTransform Placed;
		FTransform Target;
		bool bMoving = false;
	};
	TArray<FLooseBody> LooseBodies;
	void TickLooseBodies(float DeltaSeconds);
	/** Loose clutter bodies made by the last build (lifted clear of the floor once registered), with their mesh paths. */
	TArray<TPair<UStaticMeshComponent*, FString>> FreeComponents;
	/** How far up (cm) the bodies must go so none starts in the floor (0 if they're clear). */
	double LiftClear(TConstArrayView<TPair<UStaticMeshComponent*, const struct FHavokBody*>> Bodies, TConstArrayView<UStaticMeshComponent*> Ignore) const;
	/** Once the parts are registered: a physics joint per Havok constraint; parts left without one stop simulating. */
	void StartPhysics(FAnimatedInstance& Instance);
	/**
	 * Moved (a script's SetPosition, SetScale...): its physics parts start again from their rest at the new place, joined
	 * up there (the old joints held them where it was).
	 */
	void RestartPhysics(FAnimatedInstance& Instance);
public:
	/** Tests: an animated reference's first physics part's distance from where its rest pose puts it now (cm); -1 if none. */
	double GetPhysicsPartDrift(const FFormKey& Reference, FVector* Offset = nullptr) const;
	/** Tests: a placed animated reference with physics parts in this cell (null if none). */
	FFormKey GetPhysicsAnimatedReference(const FFormKey& Skip = FFormKey()) const;
	/** Tests: its physics parts started again where it is, unmoved (a control for a move). */
	void TestRestartPhysics(const FFormKey& Reference);
private:
	void TickAnimated(float DeltaSeconds);
	TArray<uint64> LightRooms;
	uint64 AppliedVisibleRooms = 0;
	mutable bool bVisibilityApplied = false;
	/** Animated parts their sequence's visibility keys hide: room culling leaves them hidden (PoseAnimated). */
	mutable TSet<TObjectKey<UPrimitiveComponent>> KeyedHiddenParts;
	int32 LastCameraRoom = -2;

	FCEAssetLoadStats LoadStats;
	int32 InstanceCount = 0;
	bool bHasEntry = false;
	FVector EntryLocation = FVector::ZeroVector;
	FRotator EntryRotation = FRotator::ZeroRotator;
	FBox Bounds = FBox(ForceInit);
	TArray<FFlammable> Flammables;
	FString FlammableKeywords;
	bool bFlammablesBuilt = false;
	/** Interiors: the cell's image space, for image space modifiers to change frame by frame. */
	FImageSpace CellImageSpace;
	bool bImageSpaceModified = false;
	int32 AreaSlot = 0;
	FVector SlotOrigin = FVector::ZeroVector;
	bool bViewed = true;
	/** Interiors: the cell's own post-process settings apply (when viewed). */
	bool bPostProcessOn = false;
	/** The cell as its sound needs it (set again when the place comes back into view). */
	FCellInfo AudioCell;
	void ApplyInteriorAudio();
};
