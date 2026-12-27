// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWorkshop.h"
#include "Framework/Application/IInputProcessor.h"

class ACEPlayerController;
class UGameViewportClient;
class UMaterialInstanceDynamic;
class UStaticMeshComponent;
namespace CEUI { class FSwfLibrary; class FSwfNode; class SSwfView; }

/**
 * Workshop mode, one player's side (settlement building as the game plays it): walk about the settlement with the
 * build menu along the bottom (the game's Workshop.swf), pick something from it and place it where you look, or look
 * at what's there to move it, store it or scrap it. Everything done goes to the host (ACEPlayerController's
 * ServerWorkshop* calls), which checks it, takes the components and makes it real for every player.
 *
 * Keys are the game's workshop controls (its control map's Workshop context): arrows move about the menu (Down/Enter
 * into a category, Up back), E builds / places / grabs, R stores or scraps (or drops what's held), C and Q turn what's
 * held, the mouse wheel brings it nearer or further, Tab goes back (and leaves at the top), Esc leaves. Holding V
 * (Toggle POV) in a settlement enters workshop mode; so does activating its workbench.
 */
class FCEWorkshopMode
{
public:
	explicit FCEWorkshopMode(ACEPlayerController* InOwner);
	~FCEWorkshopMode();
	FCEWorkshopMode(const FCEWorkshopMode&) = delete;
	FCEWorkshopMode& operator=(const FCEWorkshopMode&) = delete;

	void Enter(const FFormKey& Workbench);
	void Exit();
	bool IsActive() const { return bActive; }
	double GetHeldYaw() const { return HeldYaw; }
	const FFormKey& GetWorkbench() const { return Workbench; }
	/** The workbench's stock, and its people and happiness (the host's scripts keep those). */
	void SetStock(const FFormKey& ForWorkbench, const TArray<FCEInventoryItem>& Items, float InPeople = 0.f, float InHappiness = 0.f);
	/** The workbench's broken things R repairs (the host's list). */
	void SetRepairable(const FFormKey& ForWorkbench, TSet<FFormKey>&& Broken);
	void Tick(float DeltaSeconds);
	/** Keys from the input pre-processor while active; true: used (the game doesn't see it). */
	bool OnKey(const FKey& Key, bool bDown);
	bool OnWheel(float Delta);
	/** Tests (the workshop console command). */
	void Command(const FString& Command, const FString& Arg);
	/** What's in the menu row now (sub-menus, then the category's recipes), and which is picked. */
	struct FEntry
	{
		const CEWorkshop::FMenuNode* Menu = nullptr;
		int32 Recipe = INDEX_NONE;
		FString Name;
	};
	TArray<FEntry> GetRow() const;

private:
	TWeakObjectPtr<ACEPlayerController> Owner;
	bool bActive = false;
	FFormKey Workbench;
	TMap<FFormKey, int32> Stock;
	/** Child indices of the menus entered, and the pick in the current row. */
	TArray<int32> Path;
	int32 Selected = 0;
	const CEWorkshop::FMenuNode* Current() const;
	const CEWorkshop::FCatalog* Catalog() const;
	const CEWorkshop::FWorkshop* Workshop() const;

	// ---------------------------------------------------------------- holding something
	enum class EHeld : uint8 { None, New, Existing };
	EHeld Held = EHeld::None;
	int32 HeldRecipe = INDEX_NONE;
	FFormKey HeldReference;
	FFormKey HeldBase;
	float Turn = 0.f;
	double Distance = 400.0;
	FVector HeldLocation = FVector::ZeroVector;
	double HeldYaw = 0.0;
	bool bHeldValid = false;
	bool bTurnLeft = false, bTurnRight = false, bMouseTurnLeft = false, bMouseTurnRight = false;
	TPair<FFormKey, bool> LoggedHangs;
	bool bSnap = true;
	void Hold(EHeld What, const FFormKey& Base, int32 Recipe, const FFormKey& Reference);
	void Drop();
	void Place();
	void UpdateHeld(float DeltaSeconds);
	/** Lines up with a built thing of the same kind nearby (its grid of its own size, quarter turns). */
	void Snap(FVector& Location, double& Yaw) const;
	/** Joins the held piece to a built one by their snap points (see UCEWorkshopSubsystem::SnapPointsOf); false if none near. */
	bool SnapToPoints(FVector& Location, double& Yaw) const;
	mutable bool bPointSnapped = false;

	// ---------------------------------------------------------------- wiring (T: the game's Attach Wire)
	/** A wire being run from this (null: none). */
	FFormKey WireFrom;
	TWeakObjectPtr<AActor> WireGhost;
	/** The wire looked at, outlined along its curve. */
	TWeakObjectPtr<AActor> WireMark;
	void ShowWireMark(const FFormKey& Wire);
	TWeakObjectPtr<UMaterialInstanceDynamic> WireTint;
	bool bWireValid = false;
	/** Whether what's looked at can take the wire now held (or start one). */
	bool CanWire(const FFormKey& Reference) const;
	void UpdateWire();
	void StopWire();

	// ---------------------------------------------------------------- what's looked at
	FFormKey Looked;
	FFormKey LookedBase;
	bool bLookedBuilt = false;
	/** What's looked at is broken and R repairs it (Repairable). */
	bool bLookedRepair = false;
	TSet<FFormKey> Repairable;
	/** R's question asked (a box is up): R isn't asked again till it's answered. */
	bool bAsking = false;
	/** R on the world's thing (asks first with ce.Workshop.ConfirmScrap), or on a broken one (repairs it, asking first). */
	void ScrapOrRepairLooked();
	void UpdateLooked();

	/** Ghost: what's held (its own look, tinted); Mark: what's looked at (tinted shell). */
	TWeakObjectPtr<AActor> Ghost, Mark;
	FFormKey GhostBase, MarkReference;
	TWeakObjectPtr<UMaterialInstanceDynamic> GhostTint, MarkTint;
	AActor* ShowParts(TWeakObjectPtr<AActor>& Slot, FFormKey& Shown, const FFormKey& Base, const FTransform& At, bool bShell,
		TWeakObjectPtr<UMaterialInstanceDynamic>& Tint);
	/** Mark as an outline (ce.Workshop.Outline): unseen copies of what's drawn of the reference (a cell's shapes, or a
	 *  built thing's parts at At), drawn only into custom depth, edged by a post process. False if nothing's drawn. */
	bool ShowOutline(const FFormKey& Reference, const FFormKey& Base, const FTransform& At, bool bBuilt, const FLinearColor& Color);
	void HideActor(TWeakObjectPtr<AActor>& Slot);

	// ---------------------------------------------------------------- the menu movie
	TSharedPtr<CEUI::FSwfLibrary> Library;
	TSharedPtr<CEUI::FSwfNode> Root;
	TSharedPtr<CEUI::SSwfView> View;
	TWeakObjectPtr<UGameViewportClient> Viewport;
	bool bLoggedBase = false;
	bool bShown = false;
	bool InitMovie();
	void Refresh();
	void SetText(const TCHAR* Path, const FString& Text);
	TArray<CEUI::FSwfNode*> RowNodes;
	/** The row's pictures (rendered from each thing's model) over the movie, and what stands for a category. */
	TUniquePtr<class FCEWorkshopIcons> Icons;
	TSharedPtr<class SCEWorkshopRow> RowView;
	int32 IconsShown = 0;
	FFormKey PictureOf(const FEntry& Entry) const;
	TArray<CEUI::FSwfNode*> RequirementNodes;
	/** The perk panels (the game's two): the pick's perks (HasPerk conditions), each its rank, picture, and a lock if not held. */
	void RefreshPerks(const TArray<FFormKey>& Perks);
	/** Perk ranks shown in each panel (to reload a picture only when it changes). */
	FFormKey PerkShown[2];
	/** The ratings bar (see UCEWorkshopSubsystem::RatingsOf), counted at most twice a second. */
	void RefreshRatings();
	CEWorkshop::FRatings Ratings;
	float People = 0.f, Happiness = 0.f;
	double RatingsAt = -1.0;
	FFormKey RatingsExtra;
	TMap<const CEUI::FSwfNode*, FString> RatingTemplates;

	// ---------------------------------------------------------------- the game's placing rules, or Place Everywhere's
	/**
	 * Place Everywhere (place.dll, its place.ini) when installed; null without it. Without it the game's rules: what's
	 * held turns red sitting inside something else, snapping is always on, and nothing leaves the build area. With it:
	 * its mode (F8 if togglable) lifts the "inside something" rule; F1/F2/F3 toggle snap points / setting down on the
	 * ground / the grid; F5 freezes the out-of-workshop timeout (things moved may leave the area); the numpad moves,
	 * scales and turns what's outlined (Ctrl the axis, ,/. turn), Backspace undoes, '=' remembers and 0-7 apply.
	 */
	TSharedPtr<const struct FCEPlaceSettings> PlaceEverywhere;
	bool bPlaceOn = false, bGround = true, bGrid = true, bTimeoutFrozen = false, bGlobalMove = false;
	int32 RotateStep = 0, MoveStep = 0, ScaleStep = 0, Axis = 2;
	struct FAdjusted { FFormKey Reference; FPlacement Before; };
	TArray<FAdjusted> Undo;
	TOptional<FPlacement> Remembered;
	void LoadPlace();
	/** The game's rule: held at At, it would sit inside something (other than what it stands on or snaps to). */
	bool HeldOverlaps(const FTransform& At) const;
	bool OnPlaceKey(const FKey& Key);
	/** Changes the outlined thing's placement (and remembers how it was, for undo). */
	void Adjust(const FFormKey& Reference, const FPlacement& To);
	void Note(const TCHAR* Message, const FString& Arg = FString()) const;

	TSharedPtr<IInputProcessor> Keys;
	friend class FCEWorkshopKeys;
};

/** Watches the keys for workshop mode (registered first, so Tab and Esc are its own while active) and V held in play. */
class FCEWorkshopKeys : public IInputProcessor
{
public:
	explicit FCEWorkshopKeys(ACEPlayerController* InOwner) : Owner(InOwner) {}
	virtual void Tick(const float DeltaTime, FSlateApplication& App, TSharedRef<ICursor> Cursor) override;
	virtual bool HandleKeyDownEvent(FSlateApplication& App, const FKeyEvent& Event) override;
	virtual bool HandleKeyUpEvent(FSlateApplication& App, const FKeyEvent& Event) override;
	virtual bool HandleMouseWheelOrGestureEvent(FSlateApplication& App, const FPointerEvent& Event, const FPointerEvent* Gesture) override;
	virtual bool HandleMouseButtonDownEvent(FSlateApplication& App, const FPointerEvent& Event) override;
	virtual bool HandleMouseButtonUpEvent(FSlateApplication& App, const FPointerEvent& Event) override;
	virtual const TCHAR* GetDebugName() const override { return TEXT("CEWorkshopKeys"); }
private:
	TWeakObjectPtr<ACEPlayerController> Owner;
	double VDown = -1.0;
	/** V held outside a settlement: the vanity camera, swung round the player while it's held (let go: back). */
	bool bVanityHeld = false;
	FCEWorkshopMode* Mode() const;
};
