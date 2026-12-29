// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEWorkshop.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEWorkshopSubsystem.generated.h"

class UInstancedStaticMeshComponent;
class UStaticMesh;
struct FCERecordEdits;

namespace CEWorkshop
{
	/**
	 * Scripts' record edits (FCERecordEdits) put into a catalog built from the records: components' scrap items, junk's
	 * components, and recipes' components, priority, what they make and their workbench type (menu recipes in place:
	 * the menu keeps its order). A recipe the menu doesn't list is read with ReadRecipe (what it makes, its category
	 * keywords): one in no category is a repair cost, one in the scrap category gives what its bases (ScrapBases: the
	 * base, or a form list's entries) scrap into.
	 */
	CEWORLD_API void ApplyRecordEdits(FCatalog& Catalog, const FCERecordEdits& Edits,
		TFunctionRef<bool(const FFormKey& Recipe, FFormKey& OutCreated, TArray<FFormKey>& OutCategories)> ReadRecipe,
		TFunctionRef<TArray<FFormKey>(const FFormKey& Created)> ScrapBases);
}

/** Something built in a settlement, as every machine draws it. */
struct FCEWorkshopItem
{
	FFormKey Reference;
	FFormKey Base;
	FFormKey Workbench;
	/** Game units, as references are placed (FPlacement). A wire's: its middle. */
	FPlacement Placement;
	/** A wire: the two things it joins (null for anything else). */
	FFormKey WireFrom, WireTo;
	/** Placed by a script, not built (no workbench): the worldspace or interior cell it's in. */
	FFormKey Space;
	bool IsWire() const { return !WireFrom.IsNull(); }
};

/**
 * Settlements in the world: what's built and what's scrapped, drawn the same on every machine.
 *
 * The host owns the state (it lives in the script state, so it's saved with the game and survives leaving and coming
 * back: UCEScriptSubsystem::WorkshopPlace...). Every machine keeps the same model here - the host from the scripts,
 * clients from replication (ACEGameState) - and draws it: built things as instanced meshes (one instanced component per
 * mesh for the whole world, so a big base is a few hundred draws, not tens of thousands), with collision; scrapped
 * references hidden in the cells (no collision, not activatable).
 */
UCLASS()
class CEWORLD_API UCEWorkshopSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void OnWorldBeginPlay(UWorld& World) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaSeconds) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UCEWorkshopSubsystem, STATGROUP_Tickables); }
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }

	/** What can be built and scrapped (read on first use; the host's includes scripts' additions to the menu lists). */
	const CEWorkshop::FCatalog* GetCatalog();
	/** Forgets the catalog (the menu lists changed). */
	void RefreshCatalog() { Catalog.Reset(); }
	/** The settlement whose build area holds Point (its area read on first use), or null. */
	const CEWorkshop::FWorkshop* FindWorkshopAt(const FVector& Point);
	const CEWorkshop::FWorkshop* GetWorkshop(const FFormKey& Workbench);
	/** The outdoor settlement whose workbench is nearest Point (within 30 km, in Point's slot); tests. */
	const CEWorkshop::FWorkshop* NearestOutdoorWorkshop(const FVector& Point);
	/** Where a settlement's place is laid out now (its area slot: CEWorld::AreaOrigin; zero in single player). Built
	 *  things' placements are measured in the place; these give them in Unreal space. */
	FVector OriginOf(const FFormKey& Workbench);
	FVector OriginOf(const FCEWorkshopItem& Item);
	FTransform ItemTransform(const FCEWorkshopItem& Item);
	FVector ItemPosition(const FCEWorkshopItem& Item);

	// ---------------------------------------------------------------- the model (every machine)
	void SetItem(const FCEWorkshopItem& Item);
	void RemoveItem(const FFormKey& Reference);
	void SetScrapped(const FFormKey& Reference, bool bScrapped);
	const TMap<FFormKey, FCEWorkshopItem>& GetItems() const { return Items; }
	/** What a trace hit, if it's a built or script-placed thing's model or its glow: reference, base, editor id and the
	 *  models drawn (the `inspect` console command); empty if not one of ours. */
	FString DescribeHit(const FHitResult& Hit);
	/**
	 * A script's look on an item (built or script-placed): a material swap over its model's own (SetMaterialSwap; null:
	 * none) and an effect shader's overlay (null: none). Kept for when it's drawn; redrawn now if it is. Looked items
	 * are drawn in batches of their own (per mesh, swaps and overlay).
	 */
	void SetItemLook(const FFormKey& Reference, const FFormKey& Swap, class UMaterialInterface* Overlay);
	/** References with a look set (to clear those no longer looked). */
	void GetLookedItems(TArray<FFormKey>& Out) const { ItemLooks.GetKeys(Out); }
	/**
	 * Tests: the script swap an item is drawn with (its first part's batch), whether it has an overlay, and whether any
	 * of its materials differ from its mesh's own; false if it isn't drawn.
	 */
	bool GetDrawnLook(const FFormKey& Reference, FFormKey& OutSwap, bool& bOutOverlay, bool& bOutSwapped) const;
	bool IsScrapped(const FFormKey& Reference) const { return Scrapped.Contains(Reference); }
	int32 NumScrapped() const { return Scrapped.Num(); }
	static bool IsScrappedIn(const UWorld* World, const FFormKey& Reference);
	/** The built thing a trace hit (null reference if it hit something else). */
	FFormKey ItemAt(const FHitResult& Hit) const;
	/**
	 * What built thing a line of sight meets first: the one whose collision Hit is (if any), else the nearest whose
	 * bounds the line crosses before Hit (chairs and lamps built without collision). Wires are left out.
	 */
	FFormKey ItemAlong(const FVector& Start, const FVector& Direction, double Reach, const FHitResult* Hit = nullptr);
	/** A base's record type (DOOR, FURN, ...; a form list's first entry's), 0 if unknown. What using a built thing does. */
	uint32 TypeOf(const FFormKey& Base);
	/**
	 * Built doors: open or shut, played with their model's Open (and Close, or Open backwards) as the game's doors.
	 * Unset / false for anything that isn't a built door with moving parts. Everyone's copy follows the host's (door
	 * states replicate as other doors').
	 */
	TOptional<bool> IsDoorOpen(const FFormKey& Reference) const;
	bool SetDoorOpen(const FFormKey& Reference, bool bOpen, bool bAnimate = true);
	/** Something drawn here with moving parts (a script-placed generator, fan, sign...). */
	bool HasAnimated(const FFormKey& Reference);
	/**
	 * A script's PlayAnimation on it: one of its models' sequences from the start (Skip seconds in), looping if the
	 * sequence cycles, else holding its last frame; text keys passed go to scripts as animation events. False if it has
	 * no such sequence.
	 */
	bool PlayAnimation(const FFormKey& Reference, const FString& Name, float Skip = 0.f);
	/** The meshes something is drawn with (an item's base: its model, or a static collection's parts), loaded. */
	/** Moving: a part of the model's animated parts (Path's FCEAnimatedModel), MeshLocal where that model sits in the base. */
	struct FPart { UStaticMesh* Mesh = nullptr; FTransform Local; FString Path; int32 Moving = INDEX_NONE; FTransform MeshLocal; };
	const TArray<FPart>& PartsOf(const FFormKey& Base);
	/** A light its model hangs on an add-on node (ADDN with a LIGH): lit while the thing has power (or needs none). */
	struct FAddOnLight { FTransform Local; FLightInfo Light; };
	const TArray<FAddOnLight>& LightsOf(const FFormKey& Base);
	/** The light an add-on node (a model's BSValueNode, by its index) shows: its ADDN's light, if it has one. */
	bool LightOfAddOn(int32 Index, FLightInfo& Out);
	/** A base's bounds in its own space (its solid parts': not beams or glows); invalid if nothing is drawn. */
	FBox LocalBoundsOf(const FFormKey& Base);
	/** A named node of a base's model, in the base's own space (Unreal units); false if its model has none by that name. */
	bool NodeOf(const FFormKey& Base, const FString& Node, FTransform& OutLocal);
	/** How heavy a thing of this base is (its model's Havok body, kg; 1 without one), as scripts' GetMass reads it. */
	float MassOf(const FFormKey& Base);
	/**
	 * Host: a push on a thing scripts placed (a game-space direction, a Havok impulse: mass x speed in metres a second).
	 * It becomes a simulated body until it settles, carried by running conveyor belts and heard by the trigger boxes of
	 * machines it passes through (OnTriggerEnter / Leave). False if it isn't one drawn here.
	 */
	bool PushItem(const FFormKey& Reference, const FVector3f& Direction, float Magnitude);
	/** Host: a script-placed item picked up (gone from the world; the taker has its count). */
	void HostTake(const FFormKey& Reference);
	/** Built or script-placed, drawn near a player (its 3D loaded, as Is3DLoaded asks). */
	bool IsItemLoaded(const FFormKey& Reference) const { return Loaded3D.Contains(Reference) || InMotion.Contains(Reference); }
	/** Tests: whether a thing is simulating now. */
	bool IsItemMoving(const FFormKey& Reference) const { return InMotion.Contains(Reference); }
	/**
	 * A base's snap points (its models' BSConnectPoint::Parents), in its own space (Unreal units): "P-Floor" on a
	 * floor's edges, "P-Floor-Dif" along a wall's foot... Two join when their names match without "-Dif" (not both
	 * "-Dif"), facing each other. "P-WS-*" points are the game's own placement hints, not joints.
	 */
	struct FSnapPoint { FString Name; FTransform Local; };
	const TArray<FSnapPoint>& SnapPointsOf(const FFormKey& Base);
	/** Whether two snap points join (see SnapPointsOf). */
	static bool SnapPointsJoin(const FString& A, const FString& B);
	/** Where a piece goes so its point Own (in its space) sits on a built piece's point (Theirs, world), facing it. */
	static FTransform JoinedAt(const FTransform& Own, const FTransform& Theirs) { return Own.Inverse() * FTransform(FRotator(0.0, 180.0, 0.0)) * Theirs; }
	/**
	 * A settlement's object ratings (food, water, safety, beds, power; not people or happiness, the scripts' own): what's
	 * built for it, and the world's own objects in its build area that aren't scrapped (in loaded cells). Plus
	 * Extra's, if given (something held, not yet built).
	 */
	CEWorkshop::FRatings RatingsOf(const FFormKey& Workbench, const FFormKey& Extra = FFormKey());
	/** A base's rating actor values (PRPS; empty if it gives none). */
	const TArray<TPair<FFormKey, float>>& RatingValuesOf(const FFormKey& Base);
	/** Whether a base is an actor (NPC_, LVLN: turrets): built as a character the game mode places, not drawn here. */
	bool IsActorBase(const FFormKey& Base);
	// ---------------------------------------------------------------- power (every machine, from the items)
	/** What a base does with power (its actor values and keywords; see CEWorkshop::ComputePower). */
	struct FPowerTraits
	{
		float Generated = 0.f, Required = 0.f, Radius = 0.f;
		bool bNeedsPower = false;
		/** Takes wires (keyword PowerConnection). */
		bool bTakesWires = false;
		bool Matters() const { return Generated > 0.f || Required > 0.f || Radius > 0.f || bNeedsPower || bTakesWires; }
	};
	const FPowerTraits& PowerTraitsOf(const FFormKey& Base);
	bool IsPowered(const FFormKey& Reference) const { return Powered.Contains(Reference); }
	/** The power grids at a workbench (what wires and connectors join): each thing built there that takes part in power, and its grid (0..). */
	TMap<FFormKey, int32> PowerGridsAt(const FFormKey& Workbench);
	/**
	 * What a built terminal reaches: the things on its power grid whose base carries Keyword (Contraptions: a terminal
	 * on the same grid as a builder gets at its options), or with no keyword, those with a native terminal (NTRM).
	 * Empty if Terminal isn't something built on a grid.
	 */
	TArray<FFormKey> TerminalReaches(const FFormKey& Terminal, const FFormKey& Keyword);
	/** The other way: a built terminal on Thing's power grid if Thing's base carries Keyword (its terminal link), or none. */
	FFormKey TerminalLinkedFrom(const FFormKey& Thing, const FFormKey& Keyword);
	/** A base object's native terminal (NTRM: a machine's own control panel), or none. */
	FFormKey NativeTerminalOf(const FFormKey& Base);
	/** Works out what has power now (rather than next tick). */
	void RecomputePower() { UpdatePower(); }
	/** Where a wire attaches to something built (its "P-WS-Snap" point, else the top of its bounds), Unreal space. */
	FVector WireAttachPoint(const FFormKey& Reference);
	/** A wire as it hangs (the curve it's drawn along), Segments + 1 points from end to end; false if it isn't one. */
	bool WireCurve(const FFormKey& Wire, TArray<FVector>& OutPoints, int32 Segments = 16) const;
	/**
	 * The wire of Workbench the view (Start, unit Direction) passes nearest, within Tolerance cm (plus a little per metre
	 * away) and before Nearest cm along the view (lowered to it); null if none.
	 */
	FFormKey WireAlong(const FVector& Start, const FVector& Direction, const FFormKey& Workbench, double& Nearest, double Tolerance = 8.0) const;
	/** Wires on something built. */
	TArray<FFormKey> WiresOn(const FFormKey& Reference) const;
	/** Something built gained or lost power. */
	TMulticastDelegate<void(const FFormKey& Reference, bool bPowered)> OnPowerChanged;
	/** The workshop's wire base (WorkshopSplineObject). */
	static FFormKey WireBase();
	/** Debugging: how what's built is being drawn. */
	void DescribeDrawing(TArray<FString>& Lines) const;

	// ---------------------------------------------------------------- the host
	/** Joins two things built with a wire; null if it can't (not both built there, not both taking wires, joined already). */
	FFormKey HostWire(const FFormKey& From, const FFormKey& To, const FFormKey& Workbench);
	/** Builds Base (placed at Placement) for a workbench: a new reference, drawn and announced. */
	FFormKey HostBuild(const FFormKey& Base, const FPlacement& Placement, const FFormKey& Workbench);
	/** What a recipe's created form builds: a form list (vanilla raider tents, Oasis' trees) gives one of its entries
	 *  at random each time (lists in lists followed); anything else is itself. */
	FFormKey PickBuiltBase(const FFormKey& Created) const;
	/** Count of an item dropped at Placement: drawn, saved and sent to everyone as built things are, until picked up. */
	FFormKey HostDrop(const FFormKey& Item, int32 Count, const FPlacement& Placement);
	void HostMove(const FFormKey& Reference, const FPlacement& Placement);
	/** Stores something built, or scraps a reference of the world. */
	void HostRemove(const FFormKey& Reference);
	/**
	 * Scraps something built at a workbench (or a scrappable reference of the world) as the player would: its
	 * components into the workbench; bStore puts the item itself there instead. False if it isn't there to take.
	 */
	bool HostScrapOrStore(const FFormKey& Reference, const FFormKey& Workbench, bool bStore);
	/**
	 * Things scripts placed (PlaceAtMe of anything but an actor) that are near a player now: drawn, activatable and sent
	 * to everyone as built things are (no workbench); ones no longer wanted (gone, disabled, far) taken away. Markers
	 * aren't drawn. The scripts' state keeps them (saved), not the workshop.
	 */
	void HostSyncScriptPlaced(TConstArrayView<FCEWorkshopItem> Wanted);
	bool IsScriptPlaced(const FFormKey& Reference) const { return ScriptPlaced.Contains(Reference); }
	/**
	 * Host: script additions (AddForm) to the form lists the build menu reads, against the records. Re-read by
	 * HostRefreshListAdditions, which rebuilds the menu if they changed (a mod added its menu after it was first made).
	 */
	const TMap<FFormKey, TArray<FFormKey>>& GetListAdditions() const { return ListAdditions; }
	void HostRefreshListAdditions();
	/** Client: the host's additions (ACEGameState::WorkshopLists); the menu is made again with them. */
	void SetRemoteListAdditions(TMap<FFormKey, TArray<FFormKey>>&& Lists);
	/** The model from the scripts' state (after loading a game). */
	void SyncFromScripts();
	/** The host's model changed (for replication): an item (bGone: removed), or a reference scrapped / unscrapped. */
	TMulticastDelegate<void(const FCEWorkshopItem& Item, bool bGone)> OnItemChanged;
	TMulticastDelegate<void(const FFormKey& Reference, bool bScrapped)> OnScrappedChanged;
	TMulticastDelegate<void()> OnReset;

private:
	/** Things simulating (pushed, or on a running belt): a box body with its meshes on it; Centre is the box's middle in the thing's space. */
	struct FMovingItem
	{
		TWeakObjectPtr<class UBoxComponent> Body;
		FVector Centre = FVector::ZeroVector;
		float Mass = 1.f;
		double StillFor = 0.0;
		double NextWrite = 0.0;
		bool bOnBelt = false;
		TSet<FFormKey> Inside;
		/** Where it was last told scripts it is: a different place there means a script moved it (a sorter's MoveToNode). */
		FPlacement Written;
	};
	TMap<FFormKey, FMovingItem> InMotion;
	bool StartMoving(const FFormKey& Reference);
	/** Back to drawn in place (bRedraw) where physics left it, or gone with the thing. */
	void StopMoving(const FFormKey& Reference, bool bRedraw);
	/** Placement of a moving thing from its body (game units). */
	FPlacement MovingPlacement(const FCEWorkshopItem& Item, const FMovingItem& M) const;
	void TickMachines(float DeltaSeconds);
	/** Trigger boxes of a base's models (a machine's intake), in its own space; things drawn with any. */
	const TArray<FBox>& TriggersOf(const FFormKey& Base);
	TMap<FFormKey, TArray<FBox>> TriggerCache;
	/** A belt's surfaces (its solid bodies under the belt node) in the item's own space; empty if its model has none. */
	struct FBeltSurface { FBox Box; FTransform Frame; };
	const TArray<FBeltSurface>& BeltSurfacesOf(const FFormKey& Base, const FString& Node);
	TMap<FFormKey, TArray<FBeltSurface>> BeltSurfaceCache;
	TSet<FFormKey> TriggerItems;
	double NextBeltScan = 0.0;
	/** Characters in built machines' trigger boxes (machine -> who, and whether they were down - dead, unconscious -
	 *  when they came in: one who falls there comes in again, as the body that falls is a new one to Havok). */
	TMap<FFormKey, TMap<FFormKey, bool>> CharactersInside;
	double NextCharacterScan = 0.0;
	/** Fallen bodies (ragdolls) near belts: a running belt carries them as it does things. */
	TArray<TWeakObjectPtr<class USkeletalMeshComponent>> Ragdolls;
	void ScanCharactersInMachines(class UCEScriptSubsystem* Scripts);
	double NextLoadedCheck = 0.0;
	/** The next power count is the one a loaded game starts with: no OnPowerOn / Off for it. */
	bool bQuietPower = true;
	TSet<FFormKey> Loaded3D;
	TMap<FFormKey, FCEWorkshopItem> Items;
	TSet<FFormKey> Scrapped;
	TSet<FFormKey> ScriptPlaced;
	TMap<FFormKey, bool> MarkerBases;
	TSharedPtr<const CEWorkshop::FCatalog> Catalog;
	/** The scripts' record edits the catalog has (CEWorld::GetRecordEditRevision): it's made again when they change. */
	int32 CatalogEdits = -1;
	/** Lists the menu was made from; additions to them (host: the scripts'; client: the host's, bRemoteLists). */
	TSet<FFormKey> CatalogLists;
	TMap<FFormKey, TArray<FFormKey>> ListAdditions;
	bool bRemoteLists = false;
	TArray<FFormKey> RecordListContents(const FFormKey& List) const;
	TMap<FFormKey, TArray<FFormKey>> ComputeListAdditions() const;
	/** Adds Now's to ListAdditions; whether any were new. */
	bool MergeListAdditions(const TMap<FFormKey, TArray<FFormKey>>& Now);
	/** bPortable: a workbench no location lists, which scripts move about (Conquest's campsite workshop): it's where they put it. */
	struct FBench { FFormKey Workbench; FFormKey World; FVector Location; bool bRead = false; CEWorkshop::FWorkshop Workshop; bool bPortable = false; };
	TArray<FBench> Benches;
	/** Portable workbenches found since (each its own allocation: workshops handed out stay where they are). */
	TArray<TUniquePtr<FBench>> PortableBenches;
	/** Every bench: those locations list, then the portable ones. */
	template <typename F> void ForEachBench(F&& Fn) { for (FBench& B : Benches) Fn(B); for (TUniquePtr<FBench>& B : PortableBenches) Fn(*B); }
	bool bBenchesFound = false;
	void FindBenches();
	CEWorkshop::FWorkshop* ReadBench(FBench& Bench);
	CEWorkshop::FWorkshop* ReadBenchOnce(FBench& Bench);

	UPROPERTY(Transient)
	TObjectPtr<AActor> Holder;
	/** One instanced component per mesh. */
	UPROPERTY(Transient)
	TMap<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>> Batches;
	/** Batches of items drawn with swaps or an overlay: (mesh, swaps, overlay) -> component (held by LookBatchList). */
	struct FItemLook { FFormKey Swap; TWeakObjectPtr<UMaterialInterface> Overlay; };
	TMap<FFormKey, FItemLook> ItemLooks;
	TMap<FFormKey, FFormKey> ModelSwaps; // base -> its model's MODS (null: none)
	TMap<uint32, TMap<FString, FString>> SwapSets;
	TMap<uint32, TWeakObjectPtr<UInstancedStaticMeshComponent>> LookBatches;
	TMap<TWeakObjectPtr<UInstancedStaticMeshComponent>, TPair<FFormKey, TWeakObjectPtr<UMaterialInterface>>> LookBatchLooks;
	UPROPERTY(Transient)
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> LookBatchList;
	FFormKey ModelSwapOf(const FFormKey& Base);
	/** The component an item's part is drawn in: the plain per-mesh batch, or one for its look. */
	UInstancedStaticMeshComponent* BatchFor(UStaticMesh* Mesh, const FFormKey& Base, const FFormKey& Reference, bool bGlow);
	/** Each item's instances (component, instance id). */
	TMap<FFormKey, TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>> Drawn;
	TMap<FFormKey, TArray<FPart>> PartsCache;
	TMap<FFormKey, TArray<FSnapPoint>> SnapCache;
	TMap<FFormKey, TArray<TPair<FFormKey, float>>> RatingCache;
	TMap<FFormKey, bool> ActorBases;
	TMap<FFormKey, FBox> BoundsCache;
	TMap<FFormKey, uint32> TypeCache;
	/** Bases' water types (activators with WNAM), none for the rest. */
	TMap<FFormKey, FFormKey> WaterTypes;
	FFormKey WaterTypeOf(const FFormKey& Base);
	void ApplyWater(class UInstancedStaticMeshComponent& Batch, const FFormKey& WaterType);
	/** A door's swing, or (bScripted) any sequence a script played. */
	struct FDoor { bool bOpen = false; bool bPlaying = false; bool bReverse = false; bool bScripted = false; const struct FNifSequence* Pose = nullptr; float Time = 0.f; };
	TMap<FFormKey, FDoor> Doors;
	/** Built doors' moving parts as their sequence has them now. */
	void PoseDoor(const FFormKey& Reference, const FDoor& Door);
	void TickScripted(const FFormKey& Reference, FDoor& Door, float DeltaSeconds);
	const struct FCEAnimatedModel* DoorModel(const FFormKey& Base);
	/** Add-on nodes of each base's parts (ADDN index, in the base's space), found with its parts. */
	TMap<FFormKey, TArray<TPair<int32, FTransform>>> AddOnCache;
	TMap<FFormKey, TArray<FAddOnLight>> LightCache;
	/** ADDN index (its DATA) -> its light (LNAM), over the load order; built on first use. */
	TMap<int32, FFormKey> AddOnLightIndex;
	bool bAddOnIndexBuilt = false;
	void BuildAddOnIndex();
	/** Lights lit on built things (components of Holder). */
	TMap<FFormKey, TArray<TWeakObjectPtr<class ULocalLightComponent>>> LitLights;
	void SetLit(const FCEWorkshopItem& Item, bool bLit);
	/** Glow its model's states switch (a bulb's halo), per base: the mesh, where it sits, lit in the "On" state. */
	struct FGlowPart { TWeakObjectPtr<UStaticMesh> Mesh; FTransform Local; bool bLitWhenOn = true; };
	TMap<FFormKey, TArray<FGlowPart>> GlowCache;
	const TArray<FGlowPart>& GlowsOf(const FFormKey& Base) { PartsOf(Base); static const TArray<FGlowPart> None; const TArray<FGlowPart>* G = GlowCache.Find(Base); return G ? *G : None; }
	/** Glow instances shown per item (as Drawn). */
	TMap<FFormKey, TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>> GlowDrawn;
	void SetGlow(const FCEWorkshopItem& Item, bool bLit);
	AActor* EnsureHolder();
	TMap<FFormKey, FPowerTraits> PowerCache;
	TSet<FFormKey> Powered;
	bool bPowerDirty = false;
	/** Wires to (re)build next tick (an end was drawn or moved). */
	TSet<FFormKey> DirtyWires;
	/** Each wire's mesh (components of Holder, which keeps them). */
	TMap<FFormKey, TWeakObjectPtr<class UStaticMeshComponent>> WireComponents;
	void DrawWire(const FCEWorkshopItem& Wire);
	void UpdatePower();
	void Draw(const FCEWorkshopItem& Item);
	void Undraw(const FFormKey& Reference);
	void ShowInCells(const FFormKey& Reference, bool bShown);
	FDelegateHandle RestoredHandle;
};
