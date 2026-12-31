// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CESwimming.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEIdleTree.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEPackageRunner.h"
#include "CEWorld/CENafData.h"
#include "CEData/CombatRecords.h"
#include "InputCoreTypes.h"
#include "CEProgression.h"
#include "CECharacter.generated.h"

enum class ECrimeType : uint8;

class FCEBehaviorRuntime;
struct FFurnitureInfo;

/**
 * The player's body: a human-sized capsule that walks, jumps and collides with the level.
 *
 * No-clip (the game's `tcl` console command) flies through everything; screenshot and
 * -CEView runs start in it so the camera stays exactly where it was put.
 *
 * Sizes are the game's: about 128 units (1.83 m) tall, eyes about 120 units (1.71 m) up.
 * Movement is server-authoritative (Unreal character movement with client prediction).
 */
/**
 * Character movement that swims in the game's water: Unreal swims only inside a water physics volume, so the
 * character moves itself into one while its body is below the water surface and reports how deep it is.
 */
/** A hit's damage (ACECharacter::TakeHit): by type (null: physical), what dealt it and how. */
struct FCEHit
{
	TArray<TPair<FFormKey, float>> Damage;
	/** The weapon (an unarmed attack's too: a race's claws), null if none. */
	FFormKey Weapon;
	/** Swung or struck (Strength adds to it), not fired; unarmed: fists or claws. */
	bool bMelee = false;
	bool bUnarmed = false;
	bool bExplosion = false;
	/** Burning, poison: no sneak attack, no hit reaction. */
	bool bOverTime = false;
	/** A share of a weapon's damage (a flamer's moment of fire, an explosion's falloff): its parts scaled by this. */
	float Scale = 1.f;
	/** A power attack (Mod Power Attack Damage perks). */
	bool bPowerAttack = false;
	/** A critical hit whatever the odds (VATS's, a console's `crit`). */
	bool bCritical = false;
	/** The shot's line (a round, a beam): where on the body it lands (its body part's damage multiplier, limb). */
	bool bHasLine = false;
	FVector LineFrom = FVector::ZeroVector, LineTo = FVector::ZeroVector;
};

/** One a round went on to hit after going through something (Commonwealth Ballistics). */
struct FCEShotThrough
{
	TWeakObjectPtr<class ACECharacter> Who;
	float Scale = 1.f;
	FVector At = FVector::ZeroVector;
	bool bThroughCover = false;
};

struct FEffectShader;
class UMaterialInstanceDynamic;
class UCEGrabComponent;
namespace CEEffects
{
	/** An effect shader's membrane as an overlay material (null if it has none or can't be read); OnWhat for the log. */
	UMaterialInstanceDynamic* MakeShaderOverlay(UObject* Outer, const FFormKey& Shader, TSharedPtr<FEffectShader>& OutShader, const TCHAR* OnWhat);
	/** Its colours T seconds in (the shader's envelopes). */
	void TickShaderOverlay(UMaterialInstanceDynamic& Overlay, const FEffectShader& Shader, float T);
	bool AreShadersOn();
}

UCLASS()
class COMMONWEALTHENGINE_API UCECharacterMovement : public UCharacterMovementComponent
{
	GENERATED_BODY()
public:
	/** 0 (dry) .. 1 (fully under): the capsule's fraction below the water surface, set by the character each move and tick. */
	float WaterImmersion = 0.f;
	/** World Z of the water over the character (unset: none), found at the start of each move (CESwimming.cpp). */
	TOptional<double> WaterSurfaceZ;
	/** How much of the body is under, now. */
	virtual float ImmersionDepth() const override;
	/** How much of the body floats under the surface (its buoyancy follows). */
	void SetFloatImmersion(float Fraction);
	float GetFloatImmersion() const { return FloatImmersion; }
	/** Each move, replayed ones too, starts by finding the water, and with the climb out of it that was asked for. */
	virtual void UpdateCharacterStateBeforeMovement(float DeltaSeconds) override;
	/** A push along the water (a blow) doesn't take a swimmer out of it; a throw upwards does. */
	virtual bool HandlePendingLaunch() override;
	/** An NPC pushing at a low ledge at the surface climbs onto it, from the next move. */
	virtual void HandleSwimmingWallHit(const FHitResult& Hit, float DeltaTime) override;
	bool IsClimbWanted() const { return bClimbWanted; }
	/** The climb out of the water under way, from its first move until it's landed. */
	CESwim::FClimb Climb;
	bool IsClimbing() const { return Climb.bOn && IsFalling(); }
	/** A player's sprint and climb travel in its moves' flags (FCESavedMove, CEMoveFlags). */
	virtual class FNetworkPredictionData_Client* GetPredictionData_Client() const override;
	virtual void UpdateFromCompressedFlags(uint8 Flags) override;
	virtual bool ClientUpdatePositionAfterServerUpdate() override;
	/** Never Unreal's leap from the water at any wall ahead: HandleSwimmingWallHit's climb, which looks for a ledge. */
	virtual bool ShouldJumpOutOfWater(FVector& JumpDir) override { return false; }

	/**
	 * A velocity a script set (Actor Velocity Framework's SetVelocity: a slide, a dodge): from Start to End (cm/s)
	 * over Seconds, past the usual speed cap and braking; with gravity it's the ground velocity only (the fall goes on),
	 * else up and down too. Ends by itself.
	 */
	void SetScriptVelocity(const FVector& Start, const FVector& End, float Seconds, bool bGravity);
	bool HasScriptVelocity() const;
	virtual void CalcVelocity(float DeltaTime, float Friction, bool bFluid, float BrakingDeceleration) override;

private:
	FVector ScriptStart = FVector::ZeroVector, ScriptEnd = FVector::ZeroVector;
	double ScriptFrom = -1.0;
	float ScriptSeconds = 0.f;
	bool bScriptGravity = true;
	/** The script velocity now (false: none). */
	bool ScriptVelocityNow(FVector& Out) const;
	/** The end of CalcVelocity, swimming: the speed up held to what reaches the floating height. */
	void HoldAtSurface(float DeltaTime);
	double FeetZ() const;
	double BodyHeight() const;
	float FloatImmersion = 0.769f;
	/** The climb onto the ledge it's pushing at, no more than Reach (cm) ahead, and the step back out from under its edge
	 *  to start from (false: no ledge there, or not asked for). */
	bool FindClimb(double Reach, CESwim::FClimb& Out, FVector& OutBack) const;
	/** The same looking one way, for a wall the body meets or (bThin) a thin edge over the water. */
	bool FindClimbToward(const FVector& Push, const FVector& Toward, bool bThin, double Reach, CESwim::FClimb& Out, FVector& OutBack) const;
	/** The next move starts with a climb. */
	bool bClimbWanted = false;
};

/** An effect shader playing on a character (EffectShader.Play). */
USTRUCT()
struct FCEPlayingShader
{
	GENERATED_BODY()
	UPROPERTY()
	FCEFormRef Shader;
	/** Server world time it ends (< 0: until stopped); only the server reads it. */
	UPROPERTY()
	float EndTime = -1.f;
};

/** An art object playing on a character (VisualEffect.Play, magic effects' hit art). */
USTRUCT()
struct FCEPlayingArt
{
	GENERATED_BODY()
	UPROPERTY()
	FCEFormRef Art;
	/** Server world time it ends (< 0: until stopped); only the server reads it. */
	UPROPERTY()
	float EndTime = -1.f;
};

/** One bone's offset from skeletal adjustments (SAF): on top of the animation, as body shape offsets are. */
/** Script edits to the equipped weapon (InstanceData setters, see FCEWeaponEdit), as the host's script state has them. */
USTRUCT()
struct FCEWeaponEditNet
{
	GENERATED_BODY()
	UPROPERTY()
	FCEFormRef Weapon;
	/** The edit (FCEItemEdit::ToBytes). */
	UPROPERTY()
	TArray<uint8> Edit;
};

USTRUCT()
struct FCEBoneAdjustment
{
	GENERATED_BODY()
	UPROPERTY()
	FName Bone;
	UPROPERTY()
	FVector3f Move = FVector3f::ZeroVector;
	UPROPERTY()
	FQuat4f Turn = FQuat4f::Identity;
	UPROPERTY()
	FVector3f Scale = FVector3f::OneVector;
};

/** A behaviour graph variable scripts set on a character (SetAnimationVariable*): Type 0 float, 1 int, 2 bool. */
USTRUCT()
struct FCEScriptGraphVariable
{
	GENERATED_BODY()
	UPROPERTY()
	FName Name;
	UPROPERTY()
	uint8 Type = 0;
	UPROPERTY()
	float Value = 0.f;
};

/** One ragdoll body as the host's lies: its bone (mesh index) and where it is. */
USTRUCT()
struct FCENetRagdollBody
{
	GENERATED_BODY()
	UPROPERTY()
	uint16 Bone = 0;
	UPROPERTY()
	FVector_NetQuantize Location = FVector::ZeroVector;
	UPROPERTY()
	FRotator Rotation = FRotator::ZeroRotator;
};

/** A limp body's pose on the host (its ragdoll's bodies, 10 times a second while it moves); bAtRest once it lies still. */
USTRUCT()
struct FCENetRagdoll
{
	GENERATED_BODY()
	UPROPERTY()
	TArray<FCENetRagdollBody> Bodies;
	UPROPERTY()
	bool bAtRest = false;
};

/** A character's part in a NAF scene (CENafScenes.h): a clip played in step with the scene's other actors, in place. */
USTRUCT()
struct FCENafPart
{
	GENERATED_BODY()
	UPROPERTY()
	bool bActive = false;
	/** The clip (data path, "meshes/actors/...hkx"). */
	UPROPERTY()
	FString File;
	/** Where the feet go and the way it faces (Unreal space). */
	UPROPERTY()
	FVector Feet = FVector::ZeroVector;
	UPROPERTY()
	float Yaw = 0.f;
	UPROPERTY()
	FString StartEvent;
	UPROPERTY()
	FString StopEvent;
	/** Server world time of the clip's time 0, and its rate. */
	UPROPERTY()
	double StartTime = 0.0;
	UPROPERTY()
	float Speed = 1.f;
	/** Changes each time a new part is given (a stage, a new position), so the clip restarts. */
	UPROPERTY()
	uint8 Serial = 0;
};

UCLASS()
class COMMONWEALTHENGINE_API ACECharacter : public ACharacter
{
	GENERATED_BODY()

public:
	ACECharacter(const FObjectInitializer& ObjectInitializer);

	virtual void SetupPlayerInputComponent(UInputComponent* PlayerInput) override;
	virtual void Tick(float DeltaSeconds) override;
	/** Sneaking keeps the capsule's size; the body is placed by UpdateBody, not moved by Unreal's crouch (which puts the
	 *  mesh where the class default has it: at the capsule's middle, 91 cm up, until the next crouch). */
	virtual void OnStartCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;
	virtual void OnEndCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust) override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	virtual void CalcCamera(float DeltaTime, struct FMinimalViewInfo& OutResult) override;
	void CalcCameraView(float DeltaTime, struct FMinimalViewInfo& OutResult);
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Server: switch no-clip on or off (replicates to the owning client). */
	void SetNoClip(bool bOn);
	bool IsNoClip() const { return bNoClip; }

	/** The behaviour graph's active states (for logs). */
	FString DescribeBehavior() const;
	/** The behaviour graphs' events containing Filter (for logs). */
	FString DescribeGraphEvents(const FString& Filter) const;
	/** The body's (or first-person) graph's active tree, for the console. */
	FString DescribeGraphTree(bool bFirstPerson) const;
	/** Debug: sends Events (comma separated) to the first-person graph, logging which it would answer first. */
	void SendFirstPersonEvents(const FString& Events);
	/**
	 * The Pip-Boy on the wrist (CEPipBoyWrist.cpp; local players): the race's first-person Pip-Boy subgraph raises
	 * the arm (g_pipboyOpen) and the view goes through the rig's camera, zoomed in (ce.PipBoy.WristFOV); lowering plays
	 * pipboyClose, then the usual graph comes back. The weapon is put away meanwhile.
	 */
	void RaisePipboy(bool bUp);
	bool IsPipboyRaised() const { return bPipboyRaised; }
	/** The first-person Pip-Boy's screen (its model's Screen:0) shows Texture, glowing; null: its own again. */
	void SetPipboyScreen(class UTexture* Texture);
	/** Whether the first-person Pip-Boy has a screen to show the menu on (a mod may replace the model with none). */
	bool HasPipboyScreen();
	/** Swaps the race's first-person Pip-Boy subgraph in (or the usual one back). */
	bool SwapFirstPersonPipboy(bool bIn);
	bool bFirstPersonPipboyGraph = false;
private:
	bool bPipboyRaised = false;
	/** 0..1: how far the view has zoomed to the raised Pip-Boy. */
	float PipboyZoom = 0.f;
	uint32 PipboyLowerSerial = 0;
	/** The first-person Pip-Boy's model, and its screen: the part and its material slot (found once per build). */
	FString PipboyFirstModel;
	TWeakObjectPtr<class UStaticMeshComponent> PipboyScreenPart;
	int32 PipboyScreenSlot = INDEX_NONE;
	/** Slots over the screen made plain while the menu's on it (the Stealth Boy's layer), and their own materials. */
	UPROPERTY(Transient)
	TMap<int32, TObjectPtr<class UMaterialInterface>> PipboyScreenCovers;
	bool bPipboyScreenSearched = false;
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialInterface> PipboyScreenOriginal;
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialInstanceDynamic> PipboyScreenMaterial;
public:

	/** Water surface Z (cm) over the character's position, if it stands in loaded cell water. */
	/** (OutContactSpell: the water's touching spell, WATR YNAM, when there's water.) */
	TOptional<double> WaterSurface(FFormKey* OutContactSpell = nullptr) const;
	/** Water keeps it up (it swims) rather than letting it walk the bed: its race's to say (CESwim::StaysUp). */
	bool StaysUpInWater() const;
	/** The start of a move: finds the water over it and puts it in or out of the water volume (swimming or not). */
	void UpdateWaterForMove();
	/** Its part once the water is found (Move->WaterSurfaceZ, WaterImmersion): the volume, and the movement mode to match. */
	void HoldByWater();

	/** Server: how this character looks (replicates; every machine builds the body from it). */
	void SetAppearance(const FCEAppearance& NewAppearance);
	/** Saved games (CESaveGame.cpp): what a save keeps of this character, and putting it back (server). */
	void SaveTo(struct FCESavedCharacter& Out) const;
	void RestoreFrom(const struct FCESavedCharacter& In);
	const FCEAppearance& GetAppearance() const { return Appearance; }
	/** S.P.E.C.I.A.L. (7 values, Strength..Luck) as the player chose them; empty until chosen (the scripts' actor values hold them on the server). */
	const TArray<uint8>& GetSpecial() const { return Special; }
	void SetSpecial(const TArray<uint8>& Values) { Special = Values; ++ProgressionRevision; UpdatePlayerHealth(); }
	// ---------------------------------------------------------------- progression (CECharacterProgression.cpp)
	const FCEProgression& GetProgression() const { return Progression; }
	/** Bumps on every machine whenever the progression changes (or replicates): screens refresh on it. */
	int32 GetProgressionRevision() const { return ProgressionRevision; }
	TSet<FFormKey> GetPerkSet() const;
	/** The experience a level takes in all (the game's iXPBase and iXPBumpBase: 200 for level 2, 475 for 3...). */
	static int32 XPForLevel(int32 Level, const class UCEScriptSubsystem* Scripts);
	/** Server: experience earned (perks change it: Mod Exp, and Mod Kill Experience for a kill of Victim); levels up. */
	int32 AwardXP(float Amount, const ACECharacter* Victim = nullptr);
	/** Server: an entry point's value for this player (their perks; tab subjects after the owner). */
	float ApplyPerks(uint8 EntryPoint, float Value, TConstArrayView<FFormKey> Tabs = {}, const TArray<FFormKey>* WeaponKeywords = nullptr) const;
	/** Conditions about this player answered from the player itself: S.P.E.C.I.A.L., level, perks (unset: ask the scripts). */
	TOptional<float> OwnConditionValue(const struct FCondition& C) const;
	/** Whether this player may take a perk rank: its level and its conditions (WhyNot: what's missing). */
	bool PerkRequirementsMet(const FFormKey& Rank, FString* WhyNot = nullptr) const;
	/** Game.AddPerkPoints: more points to spend (server). */
	void AddPerkPoints(int32 Points);
	/** Server: takes the next rank of the perk whose first rank is Head with a perk point. */
	bool TakePerk(const FFormKey& Head, FString& WhyNot);
	/** Server: a perk point on S.P.E.C.I.A.L. Index (0..6), up to 10. */
	bool RaiseSpecial(int32 Index, FString& WhyNot);
	/** Server: a perk added or taken away (scripts' AddPerk / RemovePerk, the console). */
	void ChangePerk(const FFormKey& Perk, bool bAdd);
	/** Server: gives a new player the game player's own perks (once). */
	void SeedProgression();
	/** Saves. */
	void SetProgression(const FCEProgression& In);
	/** Server: what killing this NPC is worth to a player of a level (XP). */
	float KillExperience(int32 PlayerLevel) const;
	/** Server: health for S.P.E.C.I.A.L. and level (80 + 5 per Endurance, 2.5 + Endurance / 2 a level), as full as it was. */
	void UpdatePlayerHealth();

	// Crime (CECharacterCrime.cpp): the player's, as the game's: seen by those who care, reported to crime factions.
	/**
	 * Server: this player committed a crime: against Owner's things (stealing, trespass; an NPC_ or a FACT) or
	 * Victim (assault, murder). Value: what was stolen is worth. Returns whether anyone who cares saw it.
	 */
	bool CommitCrime(ECrimeType Type, const FFormKey& ThingsOwner, ACECharacter* Victim, int32 Value);
	/** Server: this player's crimes make this NPC's crime faction (or one of its factions) attack them. */
	bool IsCrimeEnemyOf(const ACECharacter& Npc) const;
	int32 GetCrimeGold(const FFormKey& Faction, int32 Kind) const;
	void SetCrimeGold(const FFormKey& Faction, int32 Gold, int32 Kind, bool bAdd);
	bool IsCrimeEnemy(const FFormKey& Faction) const;
	void SetCrimeEnemy(const FFormKey& Faction, bool bEnemy);
	/** Server: stolen things now carried (from whom). */
	void NoteStolen(const FFormKey& Item, const FFormKey& From, int32 Count);
	/** Server: experience for something stolen (or pickpocketed) and not caught: Slick Fingers (CETheft.cpp). */
	void RewardTheft(const FFormKey& Item, int32 Count, bool bPickpocket);
	/** Whether it's following the player as a companion (CurrentCompanionFaction). */
	bool IsPlayerCompanion() const;
	/** In a faction now (its own, as levelled, and as scripts have changed them). */
	bool IsInFaction(const FFormKey& Faction) const;
	/** Server: until when (world seconds) it won't let a pickpocket who failed on it try again. */
	double PickpocketLockedUntil = 0.0;
	/** Server: lets off factions whose time is up (ce.Crime.ForgiveDays). */
	void TickCrime();
	/** The owning player's choice (character creation): the server checks it and applies it. */
	UFUNCTION(Server, Reliable)
	void ServerSetAppearance(const FCEAppearance& NewAppearance);
	/** True once the body for the current appearance is built (on this machine). */
	bool HasBody() const { return !bBodyDirty && BodyParts.Num() > 0; }

	/**
	 * Character creation's view (this machine only): the camera faces the character, on its face or whole body,
	 * turned Yaw degrees round it, with its own head shown and a light on it.
	 */
	void SetPortrait(bool bOn, bool bFace = true, float Yaw = 0.f);
	/** Draws Material over the head's skin parts (face, eyes; not hair): character creation's lit face region. Null takes
	 *  it off (the effect shader's membrane, if one is playing, comes back). */
	void SetHeadHighlight(class UMaterialInterface* Material);
	/** A menu shows something in the world where the first-person arms and weapon would be (a workbench's item): hidden meanwhile. */
	bool bHideFirstPersonForMenu = false;
	void SetHideFirstPersonForMenu(bool bHide) { if (bHide != bHideFirstPersonForMenu) { bHideFirstPersonForMenu = bHide; ShowFirstPerson(bFirstPersonShown); } }
	/** Character creation's view moved (cm right and up of what it looks at) and brought nearer (<1) or further. */
	void SetPortraitView(FVector2D Pan, float Zoom) { PortraitPan = Pan; PortraitZoom = Zoom; }
	/**
	 * The vanity camera (the vanity console command): the view swings round the player at a distance, the mouse turning it round them and
	 * the wheel bringing it nearer or further; moving, or V again, goes back to the view before. Local to this player.
	 */
	void ToggleVanityCamera();
	bool IsVanityCamera() const { return bVanity; }
	void ZoomVanityCamera(float WheelDelta);
	void SetVanityAngles(float Yaw, float Distance) { VanityYaw = Yaw; if (Distance > 0.f) VanityDistance = Distance; }
	/**
	 * Third person, the game's way (V tapped, the wheel turned back in first person, Game.ForceThirdPerson): the view
	 * over the shoulder from behind the skeleton's CamTarget node, placed by the game's [Camera] settings (as its ini
	 * files have them, or a script's Utility.SetINIFloat: Camera Tweaks): fOverShoulderPosX/PosZ (and the Combat /
	 * MeleeCombat ones with a weapon out, their AddY bringing it nearer), the wheel's zoom between fVanityModeMinDist and
	 * fVanityModeMaxDist (all the way in: first person), f3rdPersonAimDist and f3rdPersonAimFOV on the sights,
	 * fPitchZoomOutMaxDist further looking down, eased by fShoulderDollySpeed.
	 * Local to this player; the host's tells the scripts (OnPlayerCameraState).
	 */
	void SetThirdPerson(bool bThird, const TCHAR* Why);
	/** Turns the free third-person camera (standing, weapon away) by this much yaw; false (nothing done) when it isn't free. */
	bool AddThirdOrbit(float Degrees) { if (!IsThirdPersonOrbit()) return false; ThirdOrbitYaw = FMath::UnwindDegrees(ThirdOrbitYaw + Degrees); return true; }
	bool IsThirdPerson() const { return bThirdPerson; }
	/** The wheel: Notches > 0 nearer (a scope's zoom first when on one), < 0 further; first person <-> third. */
	void WheelZoom(float Notches);
	/** Seen from outside the own body now (third person, the vanity camera, the debug third person). */
	bool IsOutsideView() const;
	bool IsPortrait() const { return bPortrait; }

	/**
	 * Server: plays an idle (IDLE editor ID) on this character, as the game's PlayIdle: its event goes to the behaviour
	 * graph and its animation file to the graph's dynamic animation clips. Replicates; empty stops the current one.
	 */
	void PlayIdle(const FString& EditorId);
	const FString& GetIdle() const { return IdleEditorId; }
	/** Server: performs an action (AACT editor ID): picks the idle its tree gives and plays it (PlayIdle). */
	void PlayAction(const FString& Action);

	/**
	 * Server: sits (lies, leans) on a piece of furniture (FURN Base) placed at Reference (Unreal world transform of the
	 * object), at its free marker nearest the character. Replicates; everyone plays the furniture's graph and moves the
	 * body into place by the animation's own motion.
	 */
	/** bFirstFree: the first free marker in the furniture's order, not the one nearest the feet (a script's snap). */
	void UseFurniture(const FFormKey& Base, const FTransform& Reference, const FFormKey& FurnitureReference = FFormKey(), bool bFirstFree = false);
	/** Server: uses a placed piece of furniture by its reference (a script's Activate). False if it isn't one. */
	bool UseFurnitureReference(const FFormKey& FurnitureReference, bool bFirstFree = false);
	/** Whether this actor's race has a third-person graph for the furniture (NPCs only use what they can animate). */
	bool CanAnimateFurniture(const FFormKey& Base);
	/** Server: gets up from the furniture in use. */
	void LeaveFurniture();
	/** Out of any furniture at once, no exit played (a script moving it elsewhere): collision and walking back on. */
	void DropOutOfFurniture();
	/** The placed furniture in use, until its exit is done (null if none, or used by base only). Server. */
	const FFormKey& GetFurnitureReference() const { return FurnitureReference; }
	/** The placed furniture in use, as every machine knows it (null when none or not a placed one). */
	FFormKey GetFurnitureInUse() const { return FurnitureInUse.ToKey(); }
	/**
	 * Server: an event for this character's behaviour graph from a script (PlayAnimation on the actor, or on the
	 * furniture it uses). Played on every machine, after a furniture use that's just begun has set its graph up.
	 */
	void PlayGraphEvent(FName Event);
	bool IsUsingFurniture() const { return !FurnitureBase.ToKey().IsNull() || FurnitureState != EFurnitureState::None; }

	/**
	 * Makes this a placed actor (ACHR) rather than a player: Base is its NPC_ or leveled list, Reference the placed
	 * reference (its leveled pick and look are seeded from it). Server, before the first tick.
	 */
	void InitAsNpc(const FFormKey& Base, const FFormKey& Reference);
	/** NPCs, before InitAsNpc: the level its leveled list picks by, and its own (FCELeveling). */
	void SetLevels(int32 InListLevel, int32 InActorLevel) { ListLevel = FMath::Max(1, InListLevel); NpcLevel = FMath::Max(1, InActorLevel); }
	/** What its leveled base picks by (the same on every machine, so its looks and keywords agree). */
	int32 GetListLevel() const { return ListLevel; }
	/** Its level: an NPC's from its record and where it stands, a player's from their progression. */
	int32 GetActorLevel() const { return IsNpc() ? NpcLevel : FMath::Max(1, Progression.Level); }
	/** Built in a settlement (a turret): on the player's side whatever its record's factions (set before spawning finishes). */
	void SetOnPlayerSide(bool bOn) { bOnPlayerSide = bOn; }
	bool IsOnPlayerSide() const { return bOnPlayerSide; }
	bool IsNpc() const { return !ActorBase.ToKey().IsNull(); }
	const FFormKey GetActorReference() const { return ActorReference.ToKey(); }
	/** The NPC_ (or leveled list) a placed actor was made from; null for players. */
	const FFormKey GetActorBase() const { return ActorBase.ToKey(); }
	/** The name the game shows for it (the HUD, its corpse): its own, else its templates' ("LvlBloatflyAggro512" is a
	 *  Bloatfly through its leveled list); empty if none has one. */
	FString GetDisplayName(const class FCEGameData& Data, bool bGivenName = true) const;

	/**
	 * Inventory (CECharacterInventory.cpp). The server owns it; it replicates to the owning player only, while what
	 * others see of it (worn apparel in the appearance, the equipped weapon and whether it's drawn) replicates to all.
	 */
	const TArray<FCEInventoryItem>& GetInventory() const { return Inventory; }
	/** Bumped whenever the inventory or what's equipped changes on this machine (for UI to refresh). */
	int32 GetInventoryRevision() const { return InventoryRevision; }
	/** Server: adds Count of an item form. */
	void AddItem(const FFormKey& Item, int32 Count = 1);
	/** Server: takes up to Count away (unequipping it once none are left); returns how many. */
	int32 RemoveItem(const FFormKey& Item, int32 Count = 1);
	/** Server: equips a carried item (apparel goes on, replacing what shares its slots; a weapon is equipped and drawn). */
	bool EquipItem(const FFormKey& Item, FString* OutError = nullptr);
	/** The game's Pip-Boy item (Fallout4.esm:021B3B): equipping it puts it on a player's arm. */
	static const FFormKey& PipboyItem();
	/** Server: takes a worn item off, or unequips the weapon. */
	void UnequipItem(const FFormKey& Item);
	/** Takes off everything worn and holsters the weapon away (Actor.UnequipAll). */
	void UnequipAll();
	/** Dresses in an outfit (OTFT) instead of what it wears now: its items added if it hasn't them (Actor.SetOutfit). */
	void SetOutfit(const FFormKey& Outfit);
	/** Moving at sprint speed now. */
	bool IsSprintingNow() const;
	/** Set to sprint (the owner's wish; on the host, a remote player's as their moves say), moving or not. */
	bool IsSprintGait() const { return bSprintGait; }
	/** Sets the top speeds, on land, in water and flying, for sprinting or not. */
	void ApplySprint(bool bOn);
	/** Server, a remote player: keeps count of what their sprinting costs, and whether they can have any left (their
	 *  machine keeps the action points themselves). */
	void CountSprint(float DeltaSeconds);
	bool MaySprint() const;
	/** Server: action points back (slept). */
	void RefillSprint();
	/** Whether it would fight Other (attacked by it, a crime, faction relations, aggression). */
	/** Why (for logs), if hostile: "hurt by it", "crime", "helps its foe", "aggro radius", "aggression N", "enemy faction". */
	bool IsHostileTo(const ACECharacter& Other, FString* Why = nullptr) const;
	/** Its factions' relation to Other's (GetFactionRelation): 0 neutral, 1 enemy, 2 ally or friend. */
	int32 FactionRelationTo(const ACECharacter& Other) const;
	/** Server: draws or holsters the weapon (fists if none). */
	void SetWeaponDrawn(bool bDrawn);
	/** Players: whether the Pip-Boy is on the arm (see bPipboyHidden). */
	bool HasPipboy() const { return !IsNpc() && !(PipboyLocal >= 0 ? PipboyLocal == 1 : bPipboyHidden); }
	/** Server: takes the Pip-Boy off the arm, or puts it on. */
	void SetPipboyHidden(bool bOff);
	/**
	 * Players: the Pip-Boy light (hold Tab), as the game's: the light record defaultPipboyLight at the wrist (an omni
	 * glow in the game, a spot with a beam pattern under flashlight mods), unless something carried has lights of its
	 * own to take its place: a drawn weapon's flashlight attachments (spot add-on nodes in its parts' models) or a
	 * helmet's lamp (add-on node lights in a worn model). Set by the owner, at once here and then by the server.
	 */
	bool IsPipboyLightOn() const { return bPipboyLight; }
	void SetPipboyLight(bool bOn);

	// ---------------------------------------------------------------- sneaking (CECharacterStealth.cpp)
	/**
	 * Sneaking, as the game's (Ctrl toggles it for players): Unreal's crouch underneath (replicated and predicted), the
	 * capsule kept its size; the graphs get sneakStart / sneakStop and the body walks slower.
	 */
	bool IsSneaking() const { return bIsCrouched; }
	void SetSneaking(bool bOn);
	/**
	 * Server: how far Observer has noticed this sneaking character, 0 (unaware) to 1 (detected). Everyone detects a
	 * character who isn't sneaking.
	 */
	float GetAwarenessOf(const ACECharacter* Observer) const;
	/** Whether Observer has detected this character (always, unless sneaking). Server: anyone; every machine: players. */
	bool IsDetectedBy(const ACECharacter* Observer) const;
	/** What the sneaker's HUD says: 0 hidden, 1 caution, 2 detected, 3 danger (someone fights them). */
	uint8 GetStealthState() const { return StealthState; }
	/** Every machine: whether this body is drawn shimmering (a sneaker the local player hasn't spotted). */
	bool IsCloaked() const { return bCloaked; }
	/** Server: a noise was made here now (a shot): those near enough notice a sneaker. */
	void MakeNoise(float Loudness);
	/** Owning client: the view shakes (Strength 0..1) for Seconds, fading out (a blast, Game.ShakeCamera). */
	UFUNCTION(Client, Unreliable)
	void ClientShakeCamera(float Strength, float Seconds);
	/** Server: breaks the light a shot or blow that hit here lands on, or Light itself (not null): it goes dark
	 *  everywhere, in sparks, with the game's sound. False if there was none to break. */
	bool BreakLight(const FHitResult* Hit, FFormKey Light = FFormKey());
	/** Server: Observer has noticed this sneaker at least this far (0..1), as when struck by them. */
	void Alert(ACECharacter* Observer, float Amount);
	/** Server, players: how lit they are, 0 (dark) to 1 (daylight, their own light on), for being seen. */
	/** How lit they stand, 0 dark to 1 daylight; with their own light (the Pip-Boy's) counted as giving them away (stealth), or not (scripts' GetLightLevel, which asks how dark the place is). */
	float GetLightLevel(bool bCountOwnLight = true);
	/** The surroundings' light where they stand (sun or moon, lamps not behind walls; their own carried lights left out). */
	float AmbientLightLevel() const;
	bool IsEquipped(const FFormKey& Item) const;
	FFormKey GetEquippedWeapon() const { return EquippedWeapon.ToKey(); }
	/** Mods put on the equipped weapon (a scope fitted; console attachmod), taking the place of its own at their attach points. */
	/** Scroll Zoom (ScrollZoom.dll): the mouse wheel steps a scope's magnification while aiming (its ScrollZoom.ini). */
	void StepScopeZoom(float Direction);
	/** Action points (the local player's, CECharacterSteady.cpp): 60 + 10 per Agility as the game's fAVDActionPoints*
	 *  say, restored at fActionPointsRestoreRate a second; sprinting and holding breath on a scope spend them. */
	float GetActionPoints() const { return ActionPoints; }
	float GetActionPointsMax() const;
	/** Carry weight (CECharacterInventory.cpp): what everything carried weighs (worn things too), and how much can be:
	 *  the CarryWeight value, fAVDCarryWeightBase + fAVDCarryWeightMult per Strength with what perks, effects and
	 *  equipment add. Over it a player can only walk (no running or sprinting), as in the game. */
	float GetCarriedWeight() const;
	float GetCarryCapacity() const;
	bool IsOverEncumbered() const { return bOverEncumbered; }
	/** Shift: sprint, or hold breath while looking down a scope. */
	void SprintPressed();
	void SprintReleased();
	/** T: wait (seated) or sleep (in bed), through the controller. */
	void WaitPressed();
	/** Blocking (CEBlocking.cpp). Action points now: the local player's as ticked, a remote player's as their machine
	 *  last reported, an NPC's restored since it last spent some. */
	float ActionPointsNow() const;
	static bool IsActionPointsValue(const FFormKey& Value);
	/** Server: spends action points (holding a block); a remote player's machine is told. */
	void SpendActionPoints(float Amount);
	/** The game's tgm: players take no damage and fire, run, carry and build for free. */
	static bool IsGodMode();
	/** Server: a melee blow from Attacker lands about LandsAt: an NPC that can block may raise it. */
	void NotifyIncomingMelee(ACECharacter* Attacker, double LandsAt);
	/** Server: this one swings (a player): the one ahead within reach may block. */
	void NotifyMeleeSwing(double LandsAt);
	/** Server: a melee blow struck it while it blocked: Blocking Overhaul's AP cost and recoil. */
	void ResolveBlockedBlow(const FCEHit& Hit, ACECharacter* Source);
	/** Whether Blocking Overhaul's rules are on (its DLL and plugin, its Alternative Blocking setting). */
	bool BlockingOverhaulActive() const;
	/** Debug (strike): a melee blow on Target with what this one holds, else its unarmed attack. */
	void DebugMeleeStrike(ACECharacter* Target, bool bPower);
	void TickNpcBlock(double Now);
	double ActionPointsStamp = 0.0;
	double NpcBlockUntil = -1.0;
	double NextActionPointsReport = 0.0;
	UFUNCTION(Server, Unreliable)
	void ServerReportActionPoints(float Value);
	UFUNCTION(Client, Reliable)
	void ClientSpendActionPoints(float Amount);
	/** A script's push (Actor Velocity Framework): on the body here and, for a player playing elsewhere, on theirs
	 *  (their movement is theirs to predict). Velocities in cm/s. */
	void PushVelocity(const FVector& Start, const FVector& End, float Seconds, bool bGravity);
	UFUNCTION(Client, Reliable)
	void ClientPushVelocity(FVector Start, FVector End, float Seconds, bool bGravity);
	/** Swinging, or the player holding the attack button (IsAttacking). */
	bool IsAttackingNow() const { return Melee.bSwinging || bAttackHeld; }
	/** A menu came up: a held attack button is let go without swinging or firing, and aiming stops. */
	void ReleaseCombatInput();
	float ActionPoints = -1.f;
	/** Holding breath on a scope (Shift): still, spending AP; out of AP, the scope shakes harder for a while. */
	bool bHoldingBreath = false;
	bool bSprintHeld = false;
	double OutOfBreathUntil = 0.0;
	double SwayTime = 0.0;
	FFormKey StabilityWeapon;
	float WeaponStability = 1.f;
	void TickActionPoints(float DeltaSeconds);
	/** How far the scope's view drifts now (pitch, yaw degrees): the weapon's aim model stability, crouching,
	 *  crippled arms, held breath. */
	FRotator ScopeSway(float DeltaSeconds);
	/** The weapon's aim model stability, with crouching and crippled arms (higher: steadier). */
	float AimStability();
	/** How much of the sights' idle wobble animation shows (0..1). */
	float SightsWobble();
	/** Dismemberment (CECharacterGore.cpp): a body part (index into its race's parts) cut off, or blown apart: its bones
	 *  hidden on everything drawn, its gore model put on, its debris thrown. Server; everyone sees it. */
	void Dismember(int32 PartIndex, bool bExplode);
	/** By part type ("Head1", "LeftArm1"...: Actor.Dismember's names) or node name; false if it has none such. */
	bool DismemberByName(const FString& Part, bool bExplode);
	/** A killing blow on Part: cut off or burst by the part's data and chances. */
	bool MaybeDismemberOnDeath(const struct FBodyPartInfo* Part, bool bExplosion, float Damage, uint8 WeaponOnHit = 0);
	/** Dynamic Dismember System (DynamicDismemberSystem.dll, its ini and lists): what a hit breaking a limb does. -1
	 *  if it isn't installed (the game's rules then), 0 nothing, 1 cut off, 2 burst; bOutKills: a head destroyed kills. */
	int32 DynamicDismemberOutcome(const struct FBodyPartInfo& Part, const struct FCEHit& Hit, const struct FItemRecordInfo* Weapon, bool bCrit, bool bLimbBroken, bool& bOutKills) const;
	/** DDS after the hit: the part taken (alive or dead, per its ini and lists), bleeding started. */
	void ApplyDynamicDismember(int32 PartIndex, int32 Outcome, ACECharacter* Source);
	/** Parts taken (index, 0x80: burst), in order. */
	UPROPERTY(ReplicatedUsing = OnRep_Dismembered)
	TArray<uint8> Dismembered;
	UFUNCTION()
	void OnRep_Dismembered();
	void ShowDismember(uint8 Entry);
	int32 DismemberedShown = 0;
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UPrimitiveComponent>> GoreParts;
	/** The magnification Scroll Zoom left the scope at (0: the scope's own); set again each time the sights come up. */
	float ScopeMagnification = 0.f;
	TArray<FFormKey> GetAttachedWeaponMods() const;
	/** The equipped weapon's fitted mods and script edits (InstanceData) on Info, read from its record. */
	void ApplyEquippedWeaponMods(const class FCEGameData& Data, struct FItemRecordInfo& Info) const;
	/** Script edits (InstanceData) on Info, if Weapon is the one they're for. */
	void ApplyWeaponEdit(const FFormKey& Weapon, struct FItemRecordInfo& Info) const;
	/** Server: fits a mod on the equipped weapon (null: takes them all off again). */
	void AttachWeaponMod(const FFormKey& Mod);
	/** The rounds in the drawn gun's magazine (-1: none loaded yet, it fills from what's carried); reloading; aiming. */
	int32 GetLoadedRounds() const { return LoadedWeapon.ToKey() == EquippedWeapon.ToKey() ? LoadedRounds : -1; }
	bool IsReloading() const { return bReloading; }
	bool IsAiming() const { return bAiming; }
	/** Aiming down a gun's sights (not a melee block). */
	bool IsAimingDownSights() const { return bAiming && bAimIsSights; }
	/** Server: plays (Play set) or ends (null) this character's part in a NAF scene. */
	void SetNafPart(const struct FCENafPlay* Play);
	bool IsInNafScene() const { return NafPart.bActive; }
	/** Server: a NAF equipment set (undressing by biped slot, redressing what it took off, items added or removed). */
	void ApplyNafEquipmentSet(const CENaf::FEquipmentSet& Set, const CENaf::FData& Data);
	/** Console: as R tapped (reload, or draw), and the right button pressed or let go. */
	void ConsoleReload() { if (!bWeaponDrawn) ToggleWeapon(); else ServerReload(); }
	void ConsoleAim(bool bOn) { ServerSetAiming(bOn); }
	bool IsWeaponDrawn() const { return bWeaponDrawn; }
	/** The owning player's requests. */
	UFUNCTION(Server, Reliable)
	void ServerEquipItem(FCEFormRef Item, bool bEquip);
	/** Fits an object mod on the equipped weapon (null: removes the fitted ones). */
	UFUNCTION(Server, Reliable)
	void ServerAttachWeaponMod(FCEFormRef Mod);
	UFUNCTION(Server, Reliable)
	void ServerSetWeaponDrawn(bool bDrawn);
	UFUNCTION(Server, Reliable)
	void ServerDropItem(FCEFormRef Item, int32 Count);

	/**
	 * Combat (CECharacterCombat.cpp). The server decides: health, damage, death, who fights whom. Health and death
	 * replicate to everyone; scripts see them as the actor's Health value and IsDead, and hear OnHit, OnDeath,
	 * OnCombatStateChanged.
	 */
	float GetHealth() const { return Health; }
	float GetHealthMax() const { return HealthMax; }
	bool IsDead() const { return bDead; }
	/** Whether nothing solid stands between its eyes and Other (no view cone). */
	bool HasLineOfSightTo(const ACECharacter& Other) const { return CanSee(Other); }
	/** Server: placed as a corpse (ACHR "starts dead"): dead without dying (no death events), limp where it lies. */
	void StartDead();
	/**
	 * Server, before StartDead: the pose a placed corpse lies in (ACHR XRGD), one entry per ragdoll body in the
	 * skeleton's depth-first order: the first (the body's root) relative to the reference, the rest in their parent
	 * bone's frame. The ragdoll starts from it instead of the standing pose.
	 */
	void SetCorpsePose(const struct FPlacement& Reference, const TArray<struct FPlacement>& Pose);
	/**
	 * Server: a hit, its damage worked out as the game does (CECharacterDamage.cpp): the attacker's side (Strength for
	 * melee, its perks, sneak attacks, difficulty), then each damage type against this one's resistance (its actor
	 * value plus what it wears; perks that pierce armour), then this one's perks. Then ApplyDamage.
	 */
	void TakeHit(const struct FCEHit& Hit, ACECharacter* Source);
	/** Server: takes damage (already worked out) from Source (null: none) with Weapon (null: unarmed); dies at 0. */
	void ApplyDamage(float Amount, ACECharacter* Source, const FFormKey& Weapon = FFormKey(), bool bOverTime = false);
	/** An actor value as combat reads it: its base (players' S.P.E.C.I.A.L.; NPCs' record or race), plus what scripts,
	 *  effects and perks changed. */
	float CombatValue(const FFormKey& Value) const;
	/** A harmful effect's magnitude after this one resists it: ResistValue (an MGEF's, e.g. RadResistExposure) is the
	 *  resistance of one of the game's damage types; its actor value plus worn apparel's, on that type's curve. */
	float ResistedMagnitude(const FFormKey& ResistValue, float Magnitude) const;
	/** What its equipped weapon and worn apparel give it (their mods and enchantments: legendaries, armour piercing). */
	const CEWorld::FCEEquipmentEffects& GetEquipmentEffects() const;
	/** The mods on an item it carries: the workbench's (its equipped weapon) and scripts' (a legendary's). */
	TArray<FFormKey> ItemModsOf(const FFormKey& Item) const;
	/** Its own answer to a condition on it (perks' owner conditions): values, worn keywords, what it's doing. */
	TOptional<float> CombatConditionValue(const struct FCondition& C) const;
	/** Rads (the Rads actor value): the player's maximum health is less by a thousandth of it per rad. */
	float GetRads() const { return Rads; }
	/** Server: when it last lost health, and last took rads (waiting isn't allowed just after either). */
	double LastDamagedTime = -100.0;
	double LastIrradiatedTime = -100.0;
	/** Sitting or lying in furniture (the game lets the player wait there), and whether it's a bed (to sleep). */
	bool IsSeatedInFurniture() const { return FurnitureState == EFurnitureState::Seated; }
	bool IsInBed() const;
	/** Server, players: Rads kept in step with the actor value; health no higher than radiation leaves; 1000 kills. */
	void TickRadiation();
	/** Health it can heal up to now (its maximum less what radiation took). */
	float GetHealthCeiling() const { return FMath::Max(0.f, HealthMax * (1.f - FMath::Clamp(Rads, 0.f, 1000.f) / 1000.f)); }
	/** The player's next hit lands as a critical (console `crit`, until VATS gives one). */
	bool bNextHitCritical = false;
	/** Server: dies (Killer may be null). */
	void Kill(ACECharacter* Killer);
	/** Server: a dead player comes back at full health. */
	void Revive();
	/**
	 * Server: thrown off its feet (a blast, a script's PushActorAway): limp in its ragdoll, flung at Velocity (cm/s),
	 * until it comes to rest, then up again through its graph's get-up (the clip fitting how it lies). Every machine.
	 */
	void KnockDown(const FVector& Velocity);
	/** Server: rocked back by a push from From (Strength 0..1: a small stagger to a large one) without falling. */
	void Stagger(const FVector& From, float Strength);
	/** Down from a knock (limp) or getting back up. */
	bool IsKnockedDown() const { return bKnockedDown || bGettingUp; }
	/** Server: set alight (a flamer, a molotov, fire on the ground) for Seconds, Dps damage a second; longer if already
	 *  burning. Water puts it out. Every machine shows the flames and their light (bOnFire replicates). */
	void SetOnFire(float Seconds, float Dps, ACECharacter* Source);
	/** Server: flames shown on it for Seconds (0: until stopped; < 0: stop), no harm of their own (a fire effect does that). */
	void ShowOnFire(float Seconds);
	/** Server: health back (a stimpak, food), up to its most. */
	void Heal(float Amount);
	bool IsOnFire() const { return bOnFire; }
	/**
	 * Friendly fire, by the game's rules: a hit from a friend (faction reaction Friend) or an ally (Ally, the same
	 * side, whom it follows or who follows it) is forgiven while the hits within fFriendHitTimer seconds stay within
	 * iFriendHit/iAllyHit Combat/NonCombat Allowed (game settings). True if this one is (no anger, no crime). Damage
	 * over time (burning, a poison: bCount false) isn't a hit: from a friend or ally it's always forgiven.
	 */
	bool ForgivesHit(ACECharacter& Source, bool bCount = true);
	/** On Other's side: their factions' reaction Ally or Friend, one following the other, or a player and their teammate. */
	bool IsOnSideOf(const ACECharacter& Other) const;
	/**
	 * Bleedout (essential actors, by their record or a script's SetEssential): at no health they go down instead of dying
	 * (ActionBleedoutStart; scripts hear OnEnterBleedout), out of the fight, and get up again after a while with some
	 * health back, unless a script said SetNoBleedoutRecovery. Down, a player can't move.
	 */
	bool IsBleedingOut() const { return bBleedingOut; }
	void EnterBleedout(ACECharacter* Source);
	void EndBleedout();
	void SetNoBleedoutRecovery(bool bNo) { bNoBleedoutRecovery = bNo; }
	bool GetNoBleedoutRecovery() const { return bNoBleedoutRecovery; }
	/** Scripts' EnableAI(false): it stays put (no packages, no fighting) until switched on again; still animates. */
	void SetScriptAI(bool bOn) { bScriptAIOff = !bOn; }
	/** Actor.ChangeAnimFlavor: a keyword (AnimFlavorHoldingBaby) the race's subgraphs pick animations by; null clears. */
	void SetAnimFlavor(const FFormKey& Flavor);
	bool IsScriptAIOff() const { return bScriptAIOff; }
	/** Scripts' SetLookAt: it looks at Who (a character, its eyes) or at Where; neither: back to its own choice. */
	void SetScriptLookAt(AActor* Who, const FVector& Where) { ScriptLookAtActor = Who; ScriptLookAtPoint = Where; }
	/** Server: fights Target (null: stops fighting). */
	void StartCombatWith(ACECharacter* Target);
	ACECharacter* GetCombatTarget() const { return CombatTarget.Get(); }
	/** A player is in combat while a living NPC fights it (the game's player combat state: IsInCombat, and the
	 *  OnCombatStateChanged defeat mods arm themselves on); Opponent: one of them. */
	bool IsPlayerInCombat(ACECharacter** Opponent = nullptr) const;
	/** Who this is to scripts: an NPC's placed reference, or the player. */
	FFormKey GetScriptReference() const;
	/** Whose script state (face expression, bone adjustments, heels, weapon edits, item mods) this character shows:
	 *  its own for NPCs; PlayerRef's for the host's character only; none for other players. */
	FFormKey ScriptLookReference() const;
	mutable FFormKey ScriptPlayerKey;
	/** The player's id to scripts (the server's, from its controller; copied so clients know whose character it is). */
	UPROPERTY(Replicated)
	uint32 ScriptPlayerId = 0;
	/** The owning player's attack (the mouse button): fires or swings the equipped weapon, punches without one. */
	UFUNCTION(Server, Reliable)
	void ServerAttack();

	/** Teleports so the feet stand at Floor. */
	void PlaceFeetAt(const FVector& Floor);
	/** A corpse back with its feet exactly there (PlaceFeetAt's gap above the floor would add up, visit by visit). */
	void RestoreDeadAt(const FVector& Feet);
	/** Its feet as they're to be remembered and saved: not where it has fallen to without ever standing. */
	FVector GetFeetToKeep() const;
	/** (However a script or a package teleports it, a fall starts from there.) */
	virtual void TeleportSucceeded(bool bIsATest) override;

	/** Server: an item's pick-up (or put-down) sound, from this character, for everyone. */
	void PlayItemSound(const FFormKey& Item, bool bPickUp);
	/** Sounds the animations call for (footfalls, "SoundPlay.<sound>"), played here: every machine animates (CECharacterAudio.cpp). */
	void PlayAnimationSounds(const TArray<FName>& Raised);
	/** Teleports so the eyes are at Eyes. */
	void PlaceEyesAt(const FVector& Eyes);

	/**
	 * Effect shaders (CECharacterEffects.cpp): server, an EFSH starts (Seconds < 0: until stopped) or stops (Seconds == 0).
	 * Every machine draws the latest one as a membrane over the body's meshes.
	 */
	void PlayEffectShader(const FFormKey& Shader, float Seconds);
	/** Server: an art object (ARTO) starts on the body (Seconds < 0: until stopped) or stops (0). Every machine draws it. */
	void PlayArtObject(const FFormKey& Art, float Seconds);
	TArray<FFormKey> GetPlayingArt() const;

private:
	UPROPERTY(ReplicatedUsing = OnRep_PlayingShaders)
	TArray<FCEPlayingShader> PlayingShaders;
	UFUNCTION()
	void OnRep_PlayingShaders() { ShowEffectShader(); }
	/** Every machine: the membrane for the latest playing shader (none: taken off), on every mesh of the body. */
	void ShowEffectShader();
	/** Fades the membrane by the shader's envelopes; the server ends timed shaders. */
	void TickEffectShader();
	FFormKey ShaderShown;
	double ShaderStarted = 0.0;
	TSharedPtr<struct FEffectShader> ShaderData;
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialInstanceDynamic> ShaderOverlay;

	UPROPERTY(ReplicatedUsing = OnRep_NoClip)
	bool bNoClip = false;

	/** The animation flavor scripts gave it (ChangeAnimFlavor), from the host's script state: one more actor keyword. */
	UPROPERTY(ReplicatedUsing = OnRep_AnimFlavor)
	FCEFormRef AnimFlavor;

	/** Face expression scripts set (Mfg morphs, per id 0-100), from the host's script state. */
	UPROPERTY(ReplicatedUsing = OnRep_FaceExpression)
	TArray<uint8> FaceExpression;
	int32 FaceExpressionRevision = 0;

	/** Skeletal adjustments scripts put on this actor (SAF natives), from the host's script state. */
	UPROPERTY(ReplicatedUsing = OnRep_BoneAdjustments)
	TArray<FCEBoneAdjustment> BoneAdjustments;
	int32 BoneAdjustmentRevision = 0;

	/** Script edits to the equipped weapon (InstanceData), from the host's script state (polled in Tick). */
	UPROPERTY(Replicated)
	FCEWeaponEditNet WeaponEdit;
	int32 WeaponEditRevision = -1;
	FFormKey WeaponEditFor;

	/**
	 * Players: the Pip-Boy isn't on the arm (the prologue, before it's taken from the vault's floor). The animations
	 * say so too: CullBone.PipboyBone takes it off, UncullBone.PipboyBone puts it on (the pickup's clip).
	 */
	UPROPERTY(ReplicatedUsing = OnRep_Pipboy)
	bool bPipboyHidden = false;
	/** Players (to their owner): in a conversation, where the attack button clicks through the lines instead. */
	UPROPERTY(Replicated)
	bool bInConversation = false;
	/** High heels (HHS, when installed): its settings as of the body's build, whether they apply to this actor, the
	 *  worn shoes' height (game units), and the lift now (cm, easing between heights). */
	TSharedPtr<const struct FCEHeelSettings> HeelSettings;
	bool bHeelsApply = false;
	float WornHeelHeight = 0.f;
	float HeelLift = 0.f;
	float LastHeelTarget = 0.f;
	/** Scripts' changes (HHS natives), from the server: their height (game units, negative: the shoes'), and stopped. */
	UPROPERTY(Replicated)
	float HeelScriptHeight = -1.f;
	UPROPERTY(Replicated)
	bool bHeelStopped = false;
	/** The height to stand at now (cm): none in furniture that drops it, swimming, stopped, dead. */
	float HeelTarget() const;
public:
	bool IsInConversation() const { return bInConversation; }
	/** The AI package it's running now (Actor.GetCurrentPackage), null if none. */
	FFormKey GetCurrentPackageForm() const { return AiPackages.IsValidIndex(ActivePackage) ? AiPackages[ActivePackage].Form : FFormKey(); }
	/** Actor.MoveToPackageLocation: straight to where its current package happens (its first location input). */
	bool MoveToPackageLocation();
	/** A condition's value as this body knows it (unset: the scripts' conditions answer), for surveys. */
	TOptional<float> SurveyConditionValue(const struct FCondition& Condition) { return BodyConditionValue(Condition); }
	/** Running from a fight now. */
	bool IsFleeingNow() const { return bFleeing; }
	/** The height (game units) its worn shoes give it under HHS (0: none, or HHS doesn't apply to it). */
	float GetWornHeelHeight() const { return bHeelsApply ? WornHeelHeight : 0.f; }
	/** The attack button pressed and let go, as a left click (the click command). */
	void ClickAttack() { AttackPressed(); AttackReleased(); }
private:
	UFUNCTION(Server, Reliable)
	void ServerSkipLine();

	UPROPERTY(ReplicatedUsing = OnRep_Progression)
	FCEProgression Progression;
	UFUNCTION()
	void OnRep_Progression() { ++ProgressionRevision; }
	int32 ProgressionRevision = 0;

	// Combat (CECharacterCombat.cpp).
	UPROPERTY(ReplicatedUsing = OnRep_Progression)
	TArray<uint8> Special;
	UPROPERTY(Replicated)
	float Health = 100.f;
	UPROPERTY(Replicated)
	float HealthMax = 100.f;
	UPROPERTY(ReplicatedUsing = OnRep_Dead)
	bool bDead = false;
	UPROPERTY(Replicated)
	bool bBleedingOut = false;
	UPROPERTY(ReplicatedUsing = OnRep_OnFire)
	bool bOnFire = false;
	double BurnUntil = 0.0, NextBurnTick = 0.0;
	float BurnDps = 0.f;
	TWeakObjectPtr<ACECharacter> BurnSource;
	UFUNCTION()
	void OnRep_OnFire();
	/** Server: burning hurts, and stops (its time up, in water, dead). */
	void TickBurning(double Now);
	bool bNoBleedoutRecovery = false;
	double BleedoutRecoverAt = -1.0;
	UFUNCTION()
	void OnRep_Dead();
	/** Every machine: lies the body down (or stands it back up) as bDead says. */
	void ApplyDeathState();
	bool bDeathShown = false;
	/**
	 * Every machine: the body falls as it dies (until there are ragdolls): people topple backwards from the feet,
	 * creatures flip onto their backs. FallTime runs 0..1; the mesh's own placement is kept to stand it back up.
	 */
	FTransform DeathFallTransform() const;
	float DeathFall = -1.f;
	/** Dead and limp: the skeleton's ragdoll moves the body (no fall placeholder, no animation). */
	bool bRagdoll = false;
	/** While a corpse's body is rebuilt: where its ragdoll's parts lay (bone -> world). */
	TMap<FName, FTransform> RagdollKeep;
	/** A placed corpse's saved pose (SetCorpsePose): the root's world transform, then bones in their parents' frames. */
	UPROPERTY(Replicated)
	TArray<FTransform> CorpsePose;
	/** The saved pose has been laid out once (a body rebuilt later keeps where its parts lie instead). */
	bool bCorpsePosed = false;
	/** Fills RagdollKeep from CorpsePose for the body just built; false if the pose doesn't fit its ragdoll. */
	bool PoseCorpse();
	/** Frames until a body built dead goes into its ragdoll. */
	int32 RagdollStartFrames = 0;
	/** Hands the body to its ragdoll; false if its skeleton has none. */
	bool StartRagdoll();
	void StopRagdoll();
	/**
	 * Multiplayer: the host's ragdoll is the one that counts (a body lies where the host's lies, for everyone and for
	 * searching it). The host sends its bodies' places while they move (SyncRagdollPose); clients steer theirs onto
	 * them (FollowHostRagdoll), and a body built limp later (a late joiner, a corpse coming into view) starts there.
	 */
	UPROPERTY(ReplicatedUsing = OnRep_HostRagdoll)
	FCENetRagdoll HostRagdoll;
	UFUNCTION()
	void OnRep_HostRagdoll();
	void SyncRagdollPose(float DeltaSeconds);
	void FollowHostRagdoll(float DeltaSeconds);
	/** Client: RagdollKeep from the host's pose (a body about to go limp starts where the host's lies). */
	void KeepHostRagdoll();
	double NextRagdollSync = 0.0;
	/** Client: when the host's pose last changed (still for a moment: the bodies are put exactly there). */
	double HostRagdollChanged = 0.0;
	float RagdollStill = 0.f;
	/** Knocked down: limp, how long, how long it's lain still (server decides when it gets up). */
	bool bKnockedDown = false;
	float KnockTime = 0.f, KnockStill = 0.f;
	/** Getting up through the graph's get-up state (back to the graph's usual state when its clip asks, or in time). */
	bool bGettingUp = false;
	float GetUpTime = 0.f, GetUpLength = 0.f;
	UFUNCTION(NetMulticast, Reliable)
	void MulticastKnockDown(FVector_NetQuantize10 Velocity);
	/**
	 * A hit's flinch, seen by everyone: the struck bone (and the one above it, less) bent away from the blow for a
	 * moment, on top of whatever the body plays. Strength 0..1.
	 */
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastHitFlinch(FName Bone, FVector_NetQuantizeNormal Direction, float Strength);
	struct FHitFlinch { FName Bone; FVector Direction = FVector::ZeroVector; float Strength = 0.f; double Start = 0.0; };
	TArray<FHitFlinch> HitFlinches;
	bool bFlinchShown = false;
	void TickHitFlinches();
	/**
	 * Server: how it reacts to a direct hit (not burning or poison): its graph's hit reaction if where it is takes one,
	 * else (and on hard hits) a stagger the way the blow pushed it, sized by how much of its health it took; and a
	 * flinch of the part struck. Not more than once a second (no stun lock).
	 */
	void ReactToHit(const struct FCEHit& Hit, ACECharacter* Source, const struct FBodyPartInfo* Part, float Share);
	double NextHitReactionAt = 0.0;
public:
	/** Tests: hit reactions this character has had (staggers, graph reactions) and flinches shown here. */
	int32 HitReactionCount = 0, HitFlinchCount = 0;
private:
	/** Down from a knock, as state (the multicast is for those watching): a body coming into view down lies down. */
	UPROPERTY(ReplicatedUsing = OnRep_KnockedState)
	bool bKnockedState = false;
	UFUNCTION()
	void OnRep_KnockedState();
	/** Client: came into view down before its body was built: limp once it is. */
	bool bKnockPending = false;
	UFUNCTION(NetMulticast, Reliable)
	void MulticastGetUp();
	/** Every machine: limp, flung. */
	void BeginKnockDown(const FVector& Velocity);
	/**
	 * Every machine: out of the ragdoll and up. The get-up clip whose first frame fits how the body lies (face up or
	 * down) is picked, the actor put where that clip lies the body as it is (its pelvis on the ragdoll's, turned to match),
	 * and the pose fades from the ragdoll's into the clip. Without a get-up in the graph, just the fade. False if not limp.
	 */
	bool GetUpFromRagdoll();
	void TickKnockdown(float DeltaSeconds);
	/** Every machine: the get-up is done; the graph goes back to its usual state. */
	void EndGetUp();
	/** Debug (watchpose): seconds left logging how far the body's bones move each frame (a pop is one big jump). */
	float PoseWatch = 0.f;
	TArray<FVector> PoseWatchLast;
	double PoseWatchYaw = 0.0;
	void TickPoseWatch(float DeltaSeconds);
public:
	void WatchPose(float Seconds) { PoseWatch = Seconds; PoseWatchLast.Reset(); }
	/** Tests (server): a knocked-down character stays down until this is cleared. */
	bool bTestStayDown = false;
	/** Server: a graph variable scripts set (SetAnimationVariable*): into its graph here and on every machine, and kept
	 *  for a graph built later (a body rebuilt, a late joiner). */
	void SetScriptGraphVariable(FName Variable, uint8 Type, float Value);
	/** Its behaviour graph's variable as it is now (unset: no graph, or no such variable). */
	TOptional<float> GetGraphVariable(FName Variable) const;
private:
	UPROPERTY(ReplicatedUsing = OnRep_ScriptGraphVariables)
	TArray<FCEScriptGraphVariable> ScriptGraphVariables;
	UFUNCTION()
	void OnRep_ScriptGraphVariables() { ++ScriptGraphSerial; }
	/** Bumped when the list changes; applied to the graph (UpdateBehavior) when it or the graph differs. */
	uint32 ScriptGraphSerial = 1, ScriptGraphApplied = 0;
	const void* ScriptGraphAppliedTo = nullptr;
	/** Server: the variables scripts set before (a loaded game's) taken from the scripts once. */
	bool bScriptGraphSeeded = false;
public:
	/** Limp in its ragdoll. */
	bool IsLimp() const { return bRagdoll; }
	/** A limp body moved by a script (MoveTo a corpse): its bodies go there together, lying on the spot, still. */
	void PlaceLimpBody(const FVector& Feet);
	/** Client: the farthest any of its ragdoll's bodies is from the host's (cm); -1 without the host's pose. */
	float HostRagdollGap() const;
	/** The host's pose's first body (its root), where it lies; zero without one. */
	bool IsHostRagdollAtRest() const { return HostRagdoll.bAtRest && HostRagdoll.Bodies.Num() > 0; }
	FVector HostRagdollRoot() const { return HostRagdoll.Bodies.Num() ? FVector(HostRagdoll.Bodies[0].Location) : FVector::ZeroVector; }
	/** Client: host poses received (tests). */
	int32 HostRagdollUpdates = 0;
private:
	/** The owner's view while limp (round the body), and easing back to the eyes after. */
	FVector RagdollViewAt = FVector::ZeroVector;
	float RagdollViewBlend = 0.f;
	/** The body's bones' world transforms now (for a pose to fade from), by mesh bone index. */
	TArray<FTransform> CaptureBoneWorld() const;
	FTransform MeshStanding;
	/** The body's standing height (cm) when it died: tall bodies topple, low ones roll onto their backs. */
	float DeathHeight = 0.f;
	/** What the records say about how it fights (server; loaded once). */
	TSharedPtr<struct FCECombatSetup> CombatSetup;
	/** GetEquipmentEffects's, and what it was worked out for. */
	mutable TSharedPtr<CEWorld::FCEEquipmentEffects> EquipmentCache;
	mutable uint64 EquipmentCacheKey = 0;
	/** The Rads actor value as everyone sees it (the server keeps it in step). */
	UPROPERTY(Replicated)
	float Rads = 0.f;
	/** Rads read once since this body appeared or a save came back (until then a rise is no rads taken). */
	bool bRadsSynced = false;
	/** Its factions as they are now: its records' (CombatSetup), with what scripts and quest aliases changed. */
	const TArray<FFactionInfo>& CurrentFactions() const;
	mutable TArray<FFactionInfo> FactionCache;
	mutable uint32 FactionCacheGeneration = MAX_uint32;
	mutable const void* FactionCacheSetup = nullptr;
	bool bOnPlayerSide = false;
	void LoadCombat();
	/** The race CombatSetup was worked out for, and that race's abilities (as cast); RefreshRaceCombat on SetRace. */
	FFormKey CombatRace;
	TArray<FFormKey> CombatRaceAbilities;
	void RefreshRaceCombat();
public:
	/** Tests: the race its combat follows, and how many body parts that race gives. */
	FFormKey GetCombatRace() { if (!CombatSetup) LoadCombat(); return CombatRace; }
	int32 GetCombatBodyPartCount() const;
	FFormKey GetCombatUnarmedWeapon() const;
private:
	TWeakObjectPtr<ACECharacter> CombatTarget;
	/** A player's combat state as last told to scripts. */
	bool bPlayerInCombat = false;
	/** A player: tells scripts when it goes into or out of combat (an NPC took it on or gave it up). */
	void UpdatePlayerCombatState();
	/** Who hurt it: it fights back whatever its aggression. */
	TArray<TWeakObjectPtr<ACECharacter>> Attackers;
	/** Friendly hits taken (ForgivesHit): from whom, how many, the last when. */
	struct FFriendHits { TWeakObjectPtr<ACECharacter> From; int32 Count = 0; double Last = 0.0; };
	TArray<FFriendHits> FriendHits;
	/** Players who attacked this NPC unprovoked (assault): killing it is murder. */
	TArray<TWeakObjectPtr<ACECharacter>> WrongedBy;
	/** Whether this NPC would see what Criminal does now (in range, in view, nothing in the way). */
	bool CanWitness(const ACECharacter& Criminal) const;
	FCECrimeRecord& CrimeRecord(const FFormKey& Faction);
	double NextCrimeTick = 0.0;
	/** An NPC's swing plays out until its graph's attackStop (or this time): it doesn't walk off or flinch out of it. */
	double AttackBusyUntil = -1.0;
	double NextAttackAt = 0.0, AttackLandsAt = -1.0, NextDetectAt = 0.0, ChaseRepathAt = 0.0, LastSeenTarget = 0.0, ReviveAt = -1.0, ReviveGraceUntil = -1.0, NextMeleeLogAt = 0.0, NextStanceAt = 0.0, FleeSafeSince = -1.0, FleeStuckSince = -1.0, FightCorneredUntil = 0.0;
	bool bFleeing = false;
	/** We sent its graph weapEquip (a creature's combat stance): weapUnequip when the fight's over. */
	bool bCombatStance = false;
	int32 PendingAttack = INDEX_NONE;
	TArray<FVector> ChasePath;
	int32 ChaseIndex = 0;
	/** Server, each tick: finds someone to fight, closes in and attacks. True while it's fighting (the sandbox waits). */
	bool TickCombat(float DeltaSeconds, double Now);

	/**
	 * NPCs' weapons in a fight (CECharacterTactics.cpp). Whoever carries a gun or flamer fires it (melee weapons, and fists,
	 * up close); robots and creatures simply keep to their weapon's range. People (humans, ghouls, super mutants, synths)
	 * fight as a squad with those beside them against the same foe: they take cover and fire from it, advance from cover
	 * to cover one at a time while the others keep up covering fire, send one round a flank, and fall back hurt.
	 */
	struct FCombatTactics
	{
		enum class EState : uint8 { Engage, ToCover, InCover, Advance, Flank, Retreat };
		EState State = EState::Engage;
		double StateSince = 0.0, NextThink = 0.0, NextShot = 0.0, ReloadEnds = -1.0, NextCoverSearch = 0.0;
		double PeekUntil = 0.0, HideUntil = 0.0, LastFlameFx = 0.0, LastFlameSound = 0.0, FightSince = 0.0, LastShotAtMe = -100.0;
		int32 Burst = 0, Magazine = -1;
		/** Rounds flying close: rises as they pass, fades a second or two after (keeps it down behind cover). */
		float Suppression = 0.f;
		bool bPeeking = false, bCrouched = false;
		/** The cover it holds or heads for (feet), and the route there. */
		FVector Cover = FVector::ZeroVector;
		/** Cover a shot came through (Commonwealth Ballistics): not taken again. */
		FVector UnsafeCover = FVector::ZeroVector;
		/** Cover it couldn't get to (stuck on the way: a ledge, clutter): not tried again till then. */
		TArray<TPair<FVector, double>> BadCover;
		/** Getting on along its route: the nearest it's been to the next point, and when it last got nearer. */
		FVector ProgressAt3 = FVector::ZeroVector;
		double ProgressAt = 0.0, LastStuckCheck = -100.0;
		int32 Detours = 0;
		TArray<FVector> Path;
		int32 PathIndex = 0;
		/** Where the foe was last seen (covering fire goes there when they're out of sight). */
		FVector TargetSeenAt = FVector::ZeroVector;
		double TargetSeenTime = 0.0;
		/** Its best gun or flamer and best melee weapon (from what it carries; re-read when that changes). */
		CEWorld::FCEWeaponUse Ranged, Melee;
		bool bHasRanged = false, bHasMelee = false;
		uint32 WeaponsRevision = MAX_uint32;
		TWeakObjectPtr<ACECharacter> Against;
		/** Its rounds in flight (server): a bloatfly's maggot, a missile; they hit what they reach. */
		struct FFlight
		{
			FVector At = FVector::ZeroVector, Velocity = FVector::ZeroVector;
			double Gravity = 0.0, Until = 0.0;
			float Damage = 0.f;
			/** Its damage by type (CEWorld::WeaponDamageByType); empty: Damage, physical. */
			TArray<TPair<FFormKey, float>> Typed;
			FFormKey Weapon;
			/** Goes off where it lands, or when its fuse runs out (a grenade, a molotov). */
			FFormKey Explosion;
			double FuseAt = 0.0;
		};
		TArray<FFlight> Flights;
		/** What it throws (a molotov, a grenade; the best it carries), and when it may throw again. */
		CEWorld::FCEWeaponUse Thrown;
		bool bHasThrown = false;
		double NextThrow = 0.0;
		/** Whether its race (or itself) is people (ActorTypeNPC, SuperMutant, Synth): -1 not looked up yet. */
		mutable int8 Tactician = -1;
		/** Flushing a foe out of cover: when it last threw for that; squadmates watch the spot (fire as they break) till then. */
		double LastFlushAt = -100.0, FlushWatchUntil = 0.0;
	} Tactics;
	/** True while it fights with its weapons here (else the melee code goes on: no gun, or the foe is in its face). */
	bool TickWeaponCombat(float DeltaSeconds, double Now, ACECharacter* Target);
	void TickTactician(float DeltaSeconds, double Now, ACECharacter* Target, const CEWorld::FCEWeaponUse& Use, double Distance, bool bSees);
public:
	/** Whether it fights as people do (cover, squads, flanking): humans, ghouls, super mutants, synths with a gun. */
	bool IsTactician() const;

	// ---- Party scaling and ambushes (CECharacterAmbush.cpp)
	/** Server: how many players fight near here (1 alone, or with scaling off). Enemies grow tougher, more and smarter with it. */
	int32 PartySize() const;
	/** Server: what a player's hit does to this NPC, for the party near it (1 alone). */
	float PartyDamageScale() const;
	/** Whether it stalks its prey unseen before it strikes: creatures, animals, feral ghouls (not people, robots or turrets), hand to hand. */
	bool IsAmbusher() const;
	/** Server, with a target: stalks it (a shimmer to players who haven't spotted it) till close, seen or hurt. True while it does. */
	bool TickLurk(float DeltaSeconds, double Now, ACECharacter* Target);
	/**
	 * In a fight (CECharacterSearch.cpp), people look about them, as the game's do: one with no weapon for a gun or
	 * blade lying near, anyone not in power armour for an empty frame near. They go and take it (into the frame), then
	 * fight on. Improved Combat AI Search (ImprovedCombatAISearch.dll) narrows who does, by its ini. True while going.
	 */
	bool TickCombatSearch(float DeltaSeconds, double Now, ACECharacter* Target);
	/** A Guard / GuardArea package's post: who it's wary of, and how near they may come (warned, then attacked). */
	struct FGuardPost
	{
		bool bActive = false;
		/** Warned from here (Warn From Location, else its post); the attack zone's own centre. */
		FVector WarnAt = FVector::ZeroVector, AttackAt = FVector::ZeroVector;
		double WarnRadius = 0.0, AttackRadius = 0.0;
		/** Suspicious Of (a selector): unset, any player. */
		FPackageTarget Suspicious;
		bool bHasSuspicious = false;
		FFormKey Quest;
		/** Warnings each trespasser has had, and when the next may be. */
		TMap<TWeakObjectPtr<ACECharacter>, int32> Warned;
		double NextWarnAt = 0.0, NextCheckAt = 0.0;
	} GuardPost;
	void SetUpGuardPost(const struct FPackageInfo& P);
	void TickGuardPost(double Now);
	bool IsSuspiciousOf(const ACECharacter& Other) const;
	/** Whether it's stopped getting nearer its route's next point (1.5 s); Detour then puts a way round in front of it. */
	bool IsStuckOnRoute(double Now);
	/** A clear sidestep (a capsule's sweep) round what blocks the route, put in as its next point. False if none. */
	bool DetourOnRoute(double Now);
	/** A side step round what blocks the way to Next (feet height on the ground), from which Next is clear; false if none. */
	bool FindDetour(const FVector& Next, FVector& OutStep, double* OutAngle = nullptr, double* OutLength = nullptr) const;
	/** A combat line of a dialogue subtype (NOTC, ATCK, HIT_, DETH, FLEE, TAUT, COTN...) to Target, at Chance, no sooner than
	 *  MinGap seconds after this one's last line (the game's fCombatSpeak* and fCombatDialogue* settings). True if said. */
	bool Bark(const TCHAR* Subtype, ACECharacter* Target, float Chance = 1.f, float MinGap = 0.f);
	/** Taunts now and then in a fight (TAUT). */
	void TickCombatBarks(double Now, ACECharacter* Target);
	/** Attacking (a swing, a shot): ATCK now and then (fCombatSpeakAttackChance, fCombatDialogueAttackMinElapsedTime). */
	void BarkAttack(ACECharacter* Target);
	double LastBarkAt = -1000.0;
	/** A passer-by greeted now and then (HELO): the player near, in sight, not in a fight or conversation. */
	void TickHello(double Now);
	/** To Your Face (ToYourFaceFO4.dll): how far aside of the player's facing (degrees) someone may be to say a passing hello; 0: anywhere. */
	static float HelloFacingCone(const class UCEScriptSubsystem& Scripts);
	/** Now and then, striking up a conversation with someone near (the story manager's Actor Dialogue event). */
	void TickSocial(double Now);
	/** Free to be in a conversation: alive, out of a fight, not a companion, in no scene, not talking. */
	bool CanSocialize() const;
	double NextHelloAt = 0.0, NextHelloCheckAt = 0.0, NextSocialAt = 0.0;
	double NextTauntAt = 0.0;
	struct FCombatSearch
	{
		FFormKey Goal, Base;
		bool bArmor = false, bDropped = false;
		FVector At = FVector::ZeroVector;
		double NextLook = 0.0, GiveUpAt = 0.0;
		/** Things it tried and couldn't reach, until when. */
		TMap<FFormKey, double> Unreachable;
	} CombatSearch;
	/** Whether it runs from this fight (its confidence and how hurt it is). */
	bool WantsToFlee(const ACECharacter& Target) const;
	/** Runs from its foe over the navmesh; well clear and left alone a while, it lets the fight go. */
	void TickFlee(float DeltaSeconds, double Now, ACECharacter* Target);
	/** Server: stops stalking and strikes, and the pack stalking with it. */
	void Spring(const TCHAR* Why);
	/** Server: whom a tactician fights when several players are about (the exposed, the isolated, the less fought). */
	ACECharacter* RethinkTarget(ACECharacter* Current, double Now);
public:
	/** Server: where its reinforcements come from: a navmesh spot behind it (away from the players), out of their sight, with a way to it. */
	bool FindReinforcementSpot(FVector& OutFeet) const;
	/** Whether it may be sent for again (reinforcements): a leveled actor, or an NPC who isn't unique. */
	bool IsGeneric() const;
private:
	/** Whether it's stalking unseen (every machine: drawn as a shimmer to players who haven't spotted it). */
	bool IsLurking() const { return bLurking; }
	UPROPERTY(Replicated)
	bool bLurking = false;
	double LurkSince = 0.0, NextLurkSpot = 0.0, NextRethink = 0.0;
	mutable double PartyAt = -10.0;
	mutable int32 PartyCached = 1;
	TWeakObjectPtr<ACECharacter> LurkTarget;
	/** Players noticing it as it stalks: how far (1: spotted). */
	TMap<TWeakObjectPtr<ACECharacter>, float> LurkNotice;
	mutable int8 Ambusher = -1;
	void KnowWeapons();
	/** In hand (an NPC's own: robots' built-in arms too, which players can't equip). */
	void Wield(const FFormKey& Weapon);
	/** One round (or a flamer's moment of fire) at Target; covering fire goes where they were last seen. */
	void FireWeapon(ACECharacter* Target, const CEWorld::FCEWeaponUse& Use, double Now, bool bCovering);
	/** Server: the player's flamer, a moment of it (the stream where they look). */
	void PlayerFlame(const CEWorld::FCEWeaponUse& Use, double Now);
	/** Server: lobs what it throws (Tactics.Thrown) at Target, if it has one, now is a good time, and it's in reach. */
	bool TryThrow(ACECharacter* Target, double Now, const FVector* FlushAt = nullptr);
	/** Someone it doesn't fight standing between it and Aim (it holds fire); null if the line is clear. */
	const ACECharacter* FriendInLineOfFire(const FVector& Aim, const ACECharacter* Target) const;
	/** Fires when the pace, the magazine and its facing let it; reloads when empty. */
	void TryFire(ACECharacter* Target, const CEWorld::FCEWeaponUse& Use, double Now, bool bCovering);
	struct FCoverQuery
	{
		FVector Centre = FVector::ZeroVector;
		double Radius = 900.0, MinToTarget = 400.0, MaxToTarget = 3000.0;
		/** Flanking: the side to come from (unit, flat); zero for none. */
		FVector FlankDir = FVector::ZeroVector;
		/** Must be nearer the foe than this (advancing); 0 for no limit. */
		double CloserThan = 0.0;
		/** Must be farther from the foe than this (falling back). */
		double FartherThan = 0.0;
	};
	/** A spot (feet, on the navmesh) the foe can't see a crouched body at, but it can stand (or lean) and shoot from. */
	bool FindCoverSpot(const ACECharacter& Target, const FCoverQuery& Query, FVector& OutFeet);
	/** Whether a crouched body at Feet is hidden from Target's eyes by something solid close by. */
	bool CoverHides(const ACECharacter& Target, const FVector& Feet) const;
public:
	// Commonwealth Ballistics (CEBallistics.cpp)
	/** How far this weapon's rounds go through things (cm of wood; 0: not at all, or the mod isn't installed). */
	float PenetrationPower(const FItemRecordInfo& Weapon) const;
	/** Cm of wood each cm of this body is worth to a round. */
	float BodyResistance() const;
	bool RoundGoesThrough(const FHitResult& Wall, const FVector& Dir, float Power) const;
	/** On from where a shot first struck: who else it goes through and at what share of its damage; where it stops. */
	FVector ShotThrough(const FVector& From, const FVector& Dir, double Range, const FHitResult& First, float Power, TArray<struct FCEShotThrough>& Out) const;
	void ApplyShotThrough(const TArray<struct FCEShotThrough>& Through, const FVector& From, const FVector& Dir, const FItemRecordInfo& Weapon, const FFormKey& WeaponKey);
	void ShotThroughCover();
	bool CoverStopsRounds(const ACECharacter& Target, const FHitResult& Wall, const FVector& Dir) const;
private:
	/** Heads for Spot (feet): plans the route; false if there's none. */
	bool HeadFor(const FVector& Spot, double Now);
	/** Follows the route; false once there (or lost). */
	bool StepAlong();
	void SetTacticsState(FCombatTactics::EState State, double Now);
	void CrouchForCover(bool bOn);
	/** Those fighting the same foe beside it (people with guns, within 40 m). */
	void GatherSquad(const ACECharacter* Target, TArray<ACECharacter*>& Out) const;
public:
	/** A round passed close by (or hit near): keeps its head down, and an NPC who wasn't fighting turns on the shooter. */
	void NotifyShotPassed(ACECharacter* Shooter);
	/** Everyone near the line From..To but the shooter and whoever was hit: rounds passed them. */
	static void SuppressAlong(ACECharacter* Shooter, const FVector& From, const FVector& To, const ACECharacter* Hit);
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastShot(FVector_NetQuantize From, FVector_NetQuantize To);
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastProjectile(FVector_NetQuantize From, FVector_NetQuantize Velocity, float Gravity, const FString& Model, float Seconds);
	/** Server: its flying rounds move on, and land. */
	void TickFlights(float DeltaSeconds, double Now);
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastFlame(FVector_NetQuantize From, FVector_NetQuantizeNormal Dir);
private:
	bool CanSee(const ACECharacter& Other) const;
	/** Whether it comes to Other's help in a fight (its assistance and how it feels about them; whom it follows). */
	bool Helps(const ACECharacter* Other) const;
	/** An attack lands (its HitFrame, or its time): the target takes the damage if it's still in reach. */
	void LandAttack();
	void SetCombatTarget(ACECharacter* Target);
	/** The player's attack button: held, automatic weapons keep firing. */
	void AttackPressed();
	void AttackReleased();
	bool bAttackHeld = false;
	/** Melee: when the button went down (held long enough, a power attack), and whether this press has swung yet. */
	double AttackPressedAt = 0.0;
	bool bPressSwung = false;
	/** Server: the attack coming is a power attack. */
	bool bPowerAttackNext = false;
	UFUNCTION(Server, Reliable)
	void ServerPowerAttack();
	double NextLocalAttack = 0.0, NextServerAttack = 0.0;
	/**
	 * The player's melee swing (server), timed by the graph as the game's is: a press waits for the graph to take an attack
	 * (a swing's end: attackStop, just after its combo window opens, then out of its blend), and the blow lands on its
	 * HitFrame. Times stand in
	 * where the graph says nothing.
	 */
	struct FMeleeSwing
	{
		bool bSwinging = false, bQueued = false, bHitPending = false, bSoundPending = false;
		/** The queued swing, and the one swinging, are power attacks. */
		bool bPowerQueued = false, bPower = false;
		/** This body's graph has taken an attack (then a swing waits for it, never forced: forced, the graph ignored it
		 *  and the blow landed, swing sound and all, with no animation). */
		bool bGraphTakes = false;
		/** The swinging one's graph event (its attack data: a power attack's multiplier). */
		FName Event;
		double Since = 0.0, QueuedAt = 0.0;
	} Melee;
	void StartMeleeSwing(FName Event, double Now);
	void LandMeleeSwing();
	/** Each tick the body's graph runs (server), with what it raised: lands, ends and starts swings. */
	void TickMeleeSwing(const TArray<FName>& Raised, double Now, const class FCEBehaviorRuntime& Graph);
	/** The player's shot or blow hits what's in front of their view, in the weapon's reach. */
	void LandPlayerAttack(bool bGun, const struct FItemRecordInfo& Weapon, bool bWeapon);

	/**
	 * NPCs' sandbox, until AI packages run (server): now and then walk to a free seat or idle marker near home, use it
	 * a while, then get up. ce.AI.Sandbox.
	 */
	enum class ESandbox : uint8 { Waiting, Walking, Using };
	ESandbox Sandbox = ESandbox::Waiting;
	double SandboxUntil = 0.0;
	/** Since when it has hung in a fall without moving (wedged in furniture it got up from), or -1. */
	double StuckFallingSince = -1.0;
	FVector StuckFallingAt = FVector::ZeroVector;
	/** Where it last stood on the ground (a fall through the world puts it back there). */
	FVector LastGroundedAt = FVector::ZeroVector;
	bool bHasGrounded = false;
	/** Where its feet were last put (spawned, teleported), or were in flight, in water or seated; bHasGrounded: it has
	 *  stood since. And whether it waits there, held, for ground to come under it. */
	FVector PlacedFeet = FVector::ZeroVector;
	bool bHasPlacedFeet = false;
	bool bAwaitingGround = false;
	/** Since when that place has been loaded with no ground under it, or -1. */
	double PlaceLoadedSince = -1.0;
	/** Since when it has stood without falling, or -1. */
	double StandingSince = -1.0;
	/** Times put back since it stood properly; and no more of that (no ground is coming). */
	uint8 FallReturns = 0;
	bool bFallGivenUp = false;
	/** Ticks since it was put there, up to 2. */
	uint8 LooksSincePlaced = 0;
	TWeakObjectPtr<const UPrimitiveComponent> LastGround;
	FString LastGroundName;
	/** It's where it was put, now. */
	void NotePlaced();
	/** Server, NPCs, each tick: notes where it stands, and puts back one that fell where there's no ground. */
	void WatchFall(double Now);
	/** The floor under the feet (from the waist down to a little below them), or false. */
	bool FindFloorUnderFeet(FVector& OutFloor) const;
	/** Hung in a fall without moving for a second: set down on the floor under it, walking. */
	void UnstickFall(double Now);
	FVector SandboxHome = FVector::ZeroVector;
	bool bSandboxHomeSet = false;
	FFormKey SandboxTarget;
	FFormKey SandboxBase;
	uint32 SandboxType = 0;
	FTransform SandboxTransform;
	FVector SandboxStand = FVector::ZeroVector;
	float SandboxStandYaw = 0.f;
	FRandomStream SandboxRandom;
	/** Walking: the nearest it has got, and when it last got nearer (stuck on something: give up). */
	double SandboxBestDistance = 0.0, SandboxProgressTime = 0.0;
	/** The route there (navmesh corners, then the spot); PathIndex the corner it's heading for. */
	TArray<FVector> SandboxPath;
	int32 SandboxPathIndex = 0;
	/** Side steps taken round things in the way on the current route. */
	int32 SandboxDetours = 0;
	/** A route over the loaded cells' navmeshes (feet to feet); false if none have one that connects them. */
	bool FindNavPath(const FVector& FromFeet, const FVector& ToFeet, TArray<FVector>& OutPath) const;
	/** Opens closed doors the route ahead goes through (true while one is still swinging open: wait); closes ones left behind. */
	bool HandleDoorsAhead(const FVector& Feet, double Now, bool bAhead = true);
	/** Doors it went through (their leaves passed through), to close once well past them if it opened them itself. */
	TArray<FFormKey> SandboxOpenedDoors;
	TSet<FFormKey> SandboxFoundOpenDoors;
	double SandboxDoorWaitUntil = 0.0;
	/** The moving pieces of doors it's walking through: its capsule and steering pass them (as the game's actors do). */
	TArray<TWeakObjectPtr<UPrimitiveComponent>> DoorPartsIgnored;
	void IgnoreDoorParts(const TArray<UPrimitiveComponent*>& Parts, bool bIgnore);
	double SandboxShortcutCheck = 0.0;
	/** Stepping aside for someone: where to, until when; and when it last asked someone else to. */
	FVector StepAsideTo = FVector::ZeroVector;
	double StepAsideUntil = 0.0;
	double StepAsideAskedAt = -10.0;
	/** Which way it tries first when steering round something (set per character, so two don't mirror each other). */
	float SandboxSteerSide = 1.f;
	/** Targets it couldn't reach, and when it may try them again. */
	TMap<FFormKey, double> SandboxUnreachable;

	/**
	 * AI packages (server; CECharacterAI.cpp): the NPC's own (or its template's) in priority order, each resolved
	 * against its template. The first whose schedule and conditions hold runs; its current procedure sets the activity
	 * the sandbox machinery carries out (where, what it may use, what to walk to). None: the default, sandbox round home.
	 */
	TArray<FPackageInfo> AiPackages;
	/** How many of AiPackages (at the front) a scene gave it. */
	int32 ScenePackageCount = 0;
public:
	/** A scene's packages, run before its own while the scene's action lasts (empty: its own again). */
	void SetScenePackages(const TArray<FFormKey>& Packages);
	/** On its way somewhere its package sends it (scenes wait for it to arrive). */
	bool IsTravellingForPackage() const { return Activity == EActivity::Travel; }
	/** Debugging: what its AI is doing (activity, sandbox state and timer, furniture, where it's making for). */
	FString DescribeAI() const;
	/** The game's EvaluatePackage: picks its package again and walks its procedure tree afresh. */
	void EvaluatePackageNow();
	/** Debug: runs a package of its own before all others (npcproc builds one for a single procedure). */
	void DebugRunPackage(const FPackageInfo& Package);
	/** Takes up the packages its quest aliases give it now (between a scene's and its own). */
	void RefreshAliasPackages();
	/** Scripts' PathToReference: walks (WalkRunPercent 0 walk .. 1 run) to the reference with a travel package of its
	 *  own, run before all others; OnDone(true) on arriving, false if it can't (gives up after two minutes, dies, a
	 *  scene takes it over, another path replaces it). False now if there's nowhere to go. */
	bool PathToReference(const FFormKey& Target, float WalkRunPercent, TFunction<void(bool)> OnDone);
private:
	TFunction<void(bool)> ScriptPathDone;
	double ScriptPathGivesUpAt = 0.0;
	/** Ends a PathToReference: its package out of the list, the script told. */
	void EndScriptPath(bool bArrived);
	bool bPackagesLoaded = false;
	int32 ActivePackage = INDEX_NONE;
	/** The weapon is out because the package says so (PKDT Weapon Drawn): put away again when another package takes over. */
	bool bPackageDrewWeapon = false;
	FCEPackageRunner PackageRunner;
	/** When its package's stacked branch is next looked at again (FCEPackageRunner::GetStackedChoice). */
	double StackedCheckAt = 0.0;
	double PackageCheckAt = 0.0;
	/** The procedure (tree node) the activity was set up for; -2 for none yet. */
	int32 SetUpProcedure = -2;
	FVector PackageStartLocation = FVector::ZeroVector;
	enum class EActivity : uint8 { Sandbox, Travel, UseTarget, Wait, Follow, Shoot, Fly };
	/** What a package's travel does on arriving (besides going on with the package): stays there (Guard, HoldPosition,
	 *  Flee), activates its target (Activate), or starts shooting (UseWeapon). */
	enum class EArrive : uint8 { Complete, Hold, Activate, Shoot, Acquire, Patrol };
	EArrive ArriveThen = EArrive::Complete;
	/** A procedure that lasts a while (Eat): done at this time (0: when it's done otherwise). */
	double ProcedureEndsAt = 0.0;
	/** Keeps the seat it's in through this procedure (eating where it sat down). */
	bool bKeepSeat = false;
	/** Activate: the reference it goes to use. */
	FFormKey ActivateTarget;
	/** UseWeapon: at whom or what, and how (volleys of shots, the waits between, no damage, aim only, always hit). */
	struct FPackageShooting
	{
		TWeakObjectPtr<ACECharacter> Victim;
		FFormKey Placed;
		FVector At = FVector::ZeroVector;
		int32 VolleysLeft = 0;
		int32 ShotsMin = 1, ShotsMax = 1, ShotsLeft = 0;
		float WaitMin = 1.f, WaitMax = 3.f;
		bool bHarmless = false, bAimOnly = false, bAlwaysHit = false;
		double NextShot = 0.0;
	} PackageShooting;
	/** Arrived where a package's travel was going: whatever it was to do there. */
	void ArriveForPackage();
	/** Where a reference a package names is: placed in a loaded cell, or (made or put down since) where the scripts have it. */
	bool FindPackageReference(const FFormKey& Reference, FTransform& OutTransform, FFormKey* OutBase = nullptr, uint32* OutType = nullptr) const;
	/** Activate: uses (or gets into, a power armour frame) the reference. */
	void ActivateForPackage(const FFormKey& Reference);
	/** Acquire: picks up the item lying there (placed or dropped) into its inventory; false if it isn't an item still there. */
	bool TakeForPackage(const FFormKey& Reference);
	/** Patrol: the marker it's heading for along its chain of linked markers, and how it carries on. */
	struct FPackagePatrol
	{
		int32 Package = INDEX_NONE, Node = INDEX_NONE;
		FFormKey Start, Point;
		TSet<FFormKey> Visited;
		bool bRepeat = true;
		float DefaultWait = 0.f;
		double PointRadius = 90.0;
		/** Waiting at a marker until then (0: not waiting). */
		double ResumeAt = 0.0;
	} PackagePatrol;
	/** At a patrol marker: waits there as long as it says, then on to the next. */
	void ArriveAtPatrolPoint();
	/** On to the patrol's next marker (round again, or the package's next step, at the end). */
	void ContinuePatrol();
	/** Hover / Orbit (vertibirds): flies to a point Height above its location and holds there, or circles it at Radius. */
	struct FPackageFlight
	{
		FVector Centre = FVector::ZeroVector;
		double Height = 0.0, Radius = 0.0, Angle = 0.0, Turn = 1.0;
		bool bThere = false;
		double StartedAt = 0.0;
	} PackageFlight;
	void TickPackageFlight(float DeltaSeconds, double Now);
	/** UseWeapon: faces its target and fires its volleys. */
	void TickPackageShooting(float DeltaSeconds, double Now);
	/** A package's shot (UseWeapon): the drawn gun fired at a point, harmless if the package says so. */
	void FirePackageShot(const FVector& Aim, ACECharacter* Victim);
	EActivity Activity = EActivity::Sandbox;
	/** Movement input while travelling for its package (its preferred speed: walk, fast walk, jog, run). */
	float TravelPace = 0.28f;
	/** Follow: whom, and how near it keeps (cm). */
	TWeakObjectPtr<ACECharacter> FollowTarget;
	double FollowNear = 250.0;
	/** Escort: whom it leads to its package's place, waiting for them whenever they fall further behind than this (cm). */
	TWeakObjectPtr<ACECharacter> EscortTarget;
	double EscortWait = 500.0;
	/** Whether the escorted one is too far behind to lead on (stand and wait for them). */
	bool EscortLagging() const;
	FVector ActivityCentre = FVector::ZeroVector;
	double ActivityRadius = 0.0;
	bool bAllowSitting = true, bAllowIdleMarkers = true, bAllowBeds = false;
	/** UseTarget: these references, or any of this base; and whether it stays there (sitting, sleeping) rather than moving on. */
	TArray<FFormKey> ActivityTargets;
	FFormKey ActivityTargetBase;
	/** Find: what it found, by the ObjectList input it fills (read by the procedures after it); cleared with each new package. */
	TMap<int32, TArray<FFormKey>> FoundLists;
	/** Find: the loaded references its target selector picks out within the activity's area, nearest first (or shuffled). */
	TArray<FFormKey> FindForPackage(const FPackageTarget& Target, bool bRandomize);
	/** A piece of furniture: 1 a bed, 2 a work station (brooms, bars, benches, terminals), 0 somewhere to sit. */
	int32 FurnitureKind(const FFurnitureInfo& Furniture);
	bool bActivityStays = false;
	/** The first activity since it was placed has been set up (and it was put straight into its furniture, if any). */
	bool bFirstActivitySet = false;
	/** Puts it straight into the one piece of furniture its activity names; false if there isn't one. */
	bool SnapIntoActivityTarget();
	/** Its reference's linked reference with this keyword (none: the unkeyworded link). */
	FFormKey GetLinkedReference(const FFormKey& Keyword) const;
	void LoadPackages();
	void TickPackages(double Now);
	void SetUpActivity();
	/** The current procedure is done (arrived, ...): on to the package's next. */
	void CompleteProcedure();
	bool ConditionsHold(TConstArrayView<FCondition> Conditions);
	bool ResolveLocation(const FPackageLocation& Location, FVector& OutCentre, double& OutRadius, const FFormKey& Quest = FFormKey()) const;
	bool FindPlacedReference(const FFormKey& Reference, FTransform& OutTransform, FFormKey* OutBase = nullptr, uint32* OutType = nullptr) const;
	FString DescribeActivity() const;
	void TickSandbox(float DeltaSeconds);
	/** A walking route to a spot (feet): over the navmesh, or straight where there's none. False if there's no way. */
	bool PlanRoute(const FVector& Feet, TArray<FVector>& OutPath);
	/** Picks something to use near home; false if nothing free is in reach. */
	bool PickSandboxTarget();
	/** Where to stand (feet) to start using it, and which way to face. */
	bool SandboxApproach(const FFormKey& Base, uint32 Type, const FTransform& Transform, FVector& OutFeet, float& OutYaw);
public:
	/** The reference this NPC is using or heading for (others leave it be); null if none. */
	const FFormKey& GetSandboxTarget() const { return SandboxTarget; }
	/**
	 * Someone walking (Walker, heading Direction) is blocked by this NPC: if it's only standing about, it steps off
	 * their line (to the side it's already on) and lets them by. False if it's busy (walking, seated, the player).
	 */
	bool RequestStepAside(const FVector& Walker, const FVector& Direction);
	/** Multi-actor furniture with a synced animation: everyone in it starts it once all its places are filled. */
	void StartFurnitureSyncIdle();
private:

	/** NPCs: the actor base (NPC_ or LVLN) and placed reference; null for players. */
	UPROPERTY(Replicated)
	FCEFormRef ActorBase;
	UPROPERTY(Replicated)
	FCEFormRef ActorReference;
	UPROPERTY(Replicated)
	int32 ListLevel = 1;
	UPROPERTY(Replicated)
	int32 NpcLevel = 1;
	/** The NPC_ giving this actor's keywords (templates and leveled lists followed), and their editor IDs. */
	FFormKey KeywordNpc;
	TArray<FString> ActorKeywords;
	void ResolveActorKeywords();

	/** The idle playing (editor ID; empty for none) and a count that restarts it when the same one plays again. */
	/** Furniture in use (null when none), the marker the feet go to (Unreal world, facing X), and a count of uses. */
	UPROPERTY(ReplicatedUsing = OnRep_Furniture)
	FCEFormRef FurnitureBase;
	UPROPERTY(ReplicatedUsing = OnRep_Furniture)
	FTransform FurnitureMarker;
	/** Which of the furniture's markers that is (its keyword picks the animations: the Kellogg scene's pod has one
	 *  place for the spouse, one for Kellogg, one for the Institute agent). */
	UPROPERTY(ReplicatedUsing = OnRep_Furniture)
	uint8 FurnitureMarkerIndex = 0;
	UPROPERTY(ReplicatedUsing = OnRep_Furniture)
	uint8 FurnitureSerial = 0;
	UPROPERTY(Replicated)
	FCEFormRef FurnitureInUse;
	UFUNCTION()
	void OnRep_Furniture() { bFurnitureDirty = true; }
	bool bFurnitureDirty = false;
	enum class EFurnitureState : uint8 { None, Entering, Seated, Exiting };
	EFurnitureState FurnitureState = EFurnitureState::None;
	/** Where the playing enter / exit clip's motion starts from (feet, world), and the body's offset easing to it. */
	FTransform FurnitureAnchor;
	FVector FurnitureEase = FVector::ZeroVector;
	float FurnitureTime = 0.f;
	bool bFurnitureAnchored = false, bFurnitureLeaveSent = false;
	/** Seated without a graph (the race has no subgraph for it, e.g. first-person-only furniture like the cryopod). */
	bool bFurnitureStatic = false;
	UFUNCTION(Server, Reliable)
	void ServerLeaveFurniture();
	UFUNCTION(NetMulticast, Reliable)
	void MulticastGraphEvent(FName Event);
	/** A shot that struck something solid: its impact (IPCT: mark, sound, puff) and, in the ground, a small crater. */
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastShotImpact(FVector_NetQuantize Where, FVector_NetQuantizeNormal Normal, FCEFormRef Impact, bool bOnActor = false);
	/** A round striking a character: the impact its race's material gets from this one's weapon (blood, a bug's ichor), on every machine. */
public:
	/**
	 * A round along a line meets a body where it's drawn, not only its capsule: a flying creature's (a bloatfly's body
	 * hovers half a metre over its capsule). The nearest living character, other than Ignore, whose drawn bounds the
	 * line crosses within MaxDistance and passes within a bone's width of one of its bones; Out gets where.
	 */
	static ACECharacter* BodyAlongLine(UWorld* World, const AActor* Ignore, const FVector& Start, const FVector& Dir, double MaxDistance, FHitResult& Out);
private:
	/** Weapon: whose impact set (null: the one held). */
	void ShotImpactOn(const ACECharacter* Victim, const FVector& Where, const FVector& Normal, const FFormKey& Weapon = FFormKey());
	/** Graph events from scripts waiting for the furniture graph (sent the tick after a use starts). */
	TArray<FName> PendingGraphEvents;
	FFormKey FurnitureReference;
	/** Passes the graph's raised events to scripts: as this actor's, and as the furniture's in use. Server. */
	void ForwardGraphEvents(const TArray<FName>& Raised);
	/** When each graph event last went to scripts (repeats within 40 ms held back: see ForwardGraphEvents). */
	TMap<FName, double> ScriptEventTimes;
	/** An event sent to this character's graphs goes to the furniture in use's graph too (they run in step). Server. */
	void MirrorToFurniture(const FString& Event);
	FString FurnitureSubgraph;
	/** CanAnimateFurniture's answers by furniture base. */
	TMap<FFormKey, bool> FurnitureAnimatable;
	TArray<FString> FurnitureFolders;
	/** How the furniture is entered and left, as IsFurnitureEntryType / ExitType test it: 0x10 from / to standing. */
	uint8 FurnitureEntryType = 0x10;
	/** The furniture's keywords (editor IDs), for CurrentFurnitureHasKeyword. */
	TArray<FString> FurnitureKeywords;
	void StartFurniture();
	void UpdateFurniture(const struct FCEBehaviorPose& Pose, float DeltaSeconds);
	void EndFurniture();
	/** The feet (capsule bottom) placed at Feet, facing its X. */
	void SetFeetTransform(const FTransform& Feet);

	UPROPERTY(Replicated)
	FCENafPart NafPart;
	/** Local: the part being shown (its serial), the clip, and how the character was before (movement, collision). */
	uint8 NafShownSerial = 0;
	bool bNafShown = false;
	TSharedPtr<const struct FCEAnimClip> NafClip;
	FString NafStopEvent;
	/** Local: whether the own head parts are shown to their owner now (third person, a portrait) and setting it. */
	bool bOwnHeadShown = false;
	void ShowOwnHead(bool bShow);
	/** Server: what NAF equipment sets took off (to put back). */
	TArray<FFormKey> NafTakenOff;
	/** Local: starts, keeps in step and ends the NAF part as it replicates. */
	void UpdateNafPart(class FCEBehaviorRuntime& B);

	UPROPERTY(ReplicatedUsing = OnRep_Idle)
	FString IdleEditorId;
	UPROPERTY(ReplicatedUsing = OnRep_Idle)
	uint8 IdleSerial = 0;
	UFUNCTION()
	void OnRep_Idle() { bIdleDirty = true; }
	bool bIdleDirty = false;
	/** Local: an idle is under way; one-shot ones end after one play of their clip (idleStop). */
	bool bIdleActive = false, bIdleOneShot = false, bIdleClipSeen = false;
	float IdleClipTime = 0.f, IdleWait = 0.f;
	/** Sends the replicated idle to the local behaviour graph (or stops it). */
	void StartIdle();
	/**
	 * A paired idle (a pa_ event with no clip of its own: Dogmeat's greeting): plays its half (as a dynamic idle if the
	 * graph running can't take the event now) and sends the partner near with the other half its event.
	 */
	void StartPairedIdle(FString& InOutEvent, TSharedPtr<const struct FCEAnimClip>& OutClip);
	/** The clip a pa_ event leads to in this character's graphs, or its project's other behaviour files. */
	FString FindPairedClip(FName Event) const;
	/**
	 * Performs an action (AACT editor ID, e.g. ActionInteractionEnter) as the game does: picks from its idle tree the
	 * first idle for a running graph whose conditions hold, then sends its event (and sets its animation). False if none.
	 */
	bool PerformAction(const FString& Action);
	bool PickIdle(const FFormKey& Root, FCEIdleTree::FPick& Out, bool bFilterGraphs = true, const FCEBehaviorRuntime* Graph = nullptr);
	/** Sends an action's idle event to a graph (the first-person one); false if no idle fits. */
	/** The graph event an action (AACT editor ID) picks for this character now; None if no idle under it fits. */
	FName ResolveActionEvent(const FString& Action);
	bool PerformActionOn(FCEBehaviorRuntime& Graph, const FString& Action);
	void ApplyIdle(const FCEIdleTree::FPick& Pick);
	/** An idle's animation (its $(subgraph) and wildcards resolved, one picked); null if it names none or none exist. */
	TSharedPtr<const struct FCEAnimClip> LoadIdleAnimation(const FString& AnimationFile);
	/** A condition function the body answers itself (unset: not one it knows; the scripts' conditions answer those). */
	TOptional<float> BodyConditionValue(const struct FCondition& Condition);
	/** A condition function's value for this character (0 for functions not modelled yet). */
	float ConditionValue(const struct FCondition& Condition);
	/** Editor IDs of forms conditions name (keywords), cached. */
	const FString& EditorIdOf(const FFormKey& Form);
	TMap<FFormKey, FString> FormEditorIds;
	/** GetRandomPercent's numbers: seeded from what replicates, so every machine picks the same idle. */
	FRandomStream ConditionRandom;
	void EndIdle(bool bSendStop);

	UPROPERTY(ReplicatedUsing = OnRep_Inventory)
	TArray<FCEInventoryItem> Inventory;
public:
	/** Players: names they gave the things they carry (Rename Anything; by kind of item, the inventory being so kept). */
	UPROPERTY(Replicated)
	TArray<FCEGivenName> ItemNames;
	FString ItemNameOf(const FFormKey& Item) const;
	/** What a carried item is called: the name the player gave it, else its instance name with its mods on (INNR). */
	FString DisplayNameOf(const FFormKey& Item) const;
	/** Workbench mods: what's been fitted to a kind of item (over its defaults), and (server) setting them. */
	TArray<FFormKey> CraftedModsOf(const FFormKey& Item) const;
	void SetCraftedMods(const FFormKey& Item, TConstArrayView<FFormKey> Mods);
	const TArray<FCEItemMods>& GetCraftedMods() const { return CraftedMods; }
	void RestoreCraftedMods(const TArray<FCEItemMods>& Mods) { CraftedMods = Mods; bWeaponDirty = true; ++InventoryRevision; }
	/** What the Pip-Boy's lists show changed: the inventory, item names, notes' read states. */
	int32 GetPipRevision() const
	{
		uint32 Hash = GetTypeHash(int32(GetInventoryRevision()));
		for (const FCEGivenName& N : ItemNames) Hash = HashCombine(Hash, GetTypeHash(N.Name));
		for (const FCEFormRef& N : ReadNotes) Hash = HashCombine(Hash, GetTypeHash(N.ToKey()));
		for (const FCEFormRef& N : MarkedNotes) Hash = HashCombine(Hash, GetTypeHash(N.ToKey()) ^ 0x9E3779B9u);
		for (const FCEFormRef& N : Favorites) Hash = HashCombine(Hash, GetTypeHash(N.ToKey()) ^ 0x7F4A7C15u);
		return int32(Hash & 0x7FFFFFFF);
	}
	/** Players: notes and holotapes read through the Pip-Boy, and ones marked to keep bright (Unread Notes). */
	UPROPERTY(Replicated)
	TArray<FCEFormRef> ReadNotes;
	UPROPERTY(Replicated)
	TArray<FCEFormRef> MarkedNotes;
	/** Owning player: an item's state: 0 unread, 1 read, 2 marked. */
	UFUNCTION(Server, Reliable)
	void ServerSetNoteState(const FCEFormRef& Item, uint8 State);

	// ---------------------------------------------------------------- Favourites (CEFavorites.cpp)
	static constexpr int32 FavoriteSlots = 12;
	/** Players: the favourites, one item a slot (quick keys 1-9, 0, -, =); null where empty. */
	UPROPERTY(Replicated)
	TArray<FCEFormRef> Favorites;
	/** The slot an item is a favourite in, else INDEX_NONE. */
	int32 FavoriteSlotOf(const FFormKey& Item) const;
	FFormKey FavoriteAt(int32 Slot) const;
	/** The first free slot, else INDEX_NONE. */
	int32 FreeFavoriteSlot() const;
	/** Owning player: Item made the favourite in Slot (out of any other slot); null clears the slot. */
	UFUNCTION(Server, Reliable)
	void ServerSetFavorite(int32 Slot, const FCEFormRef& Item);
	/** Owning player: play a holotape's scene or terminal (the server's part of it). */
	UFUNCTION(Server, Reliable)
	void ServerPlayHolotape(const FCEFormRef& Item);
	/** Owning player: name (or with an empty name, unname) a kind of item it carries. */
	UFUNCTION(Server, Reliable)
	void ServerRenameItem(const FCEFormRef& Item, const FString& Name);
private:
	UPROPERTY(ReplicatedUsing = OnRep_Weapon)
	FCEFormRef EquippedWeapon;
	UPROPERTY(ReplicatedUsing = OnRep_Weapon)
	bool bWeaponDrawn = false;
	/** Mods fitted to the weapon WeaponModsFor (see GetAttachedWeaponMods); another weapon equipped has none. */
	UPROPERTY(ReplicatedUsing = OnRep_Weapon)
	TArray<FCEFormRef> WeaponMods;
	UPROPERTY(ReplicatedUsing = OnRep_Weapon)
	FCEFormRef WeaponModsFor;
	/** Mods fitted at workbenches, by kind of item (CEModBench.cpp; saved). */
	UPROPERTY(ReplicatedUsing = OnRep_Weapon)
	TArray<FCEItemMods> CraftedMods;
	/** Mods scripts fitted to items this actor carries (AttachModToInventoryItem, legendaries): the host's script
	 *  state, copied here so every machine draws them (Tick). */
	UPROPERTY(ReplicatedUsing = OnRep_Weapon)
	TArray<FCEItemMods> ScriptItemMods;
	/** Keywords scripts gave and took (AddKeyword, aliases): the host's script state, copied for clients' animation
	 *  picks (ResolveActorKeywords). */
	UPROPERTY(Replicated)
	TArray<FCEFormRef> ScriptKeywordsAdded;
	UPROPERTY(Replicated)
	TArray<FCEFormRef> ScriptKeywordsRemoved;
	double NextScriptKeywordSync = 0.0;
	void SyncScriptKeywords();
	/** What scripts and magic make of how the actor looks (host state, copied): its scale (SetScale, the reference's
	 *  own), how see-through it is (SetAlpha: 0 unseen, between: a shimmer) and invisibility (a Stealth Boy: a shimmer). */
	UPROPERTY(ReplicatedUsing = OnRep_ScriptScale)
	float ScriptScale = 1.f;
	UPROPERTY(Replicated)
	float ScriptAlpha = 1.f;
	UPROPERTY(Replicated)
	bool bScriptInvisible = false;
	UFUNCTION()
	void OnRep_ScriptScale();
	void SyncScriptLooks();
	/** Server: the race scripts gave it (SetRace) into its look, so every machine builds that body; none: its own again. */
	void SyncScriptRace();
	FFormKey AppliedScriptRace, OwnRace;
	void ApplyAlphaHidden();
	bool bAlphaHidden = false;
public:
	/** The reference's own scale (XSCL), as placed. */
	float PlacedScale = 1.f;
	float GetScriptScale() const { return ScriptScale; }
	float GetScriptAlpha() const { return ScriptAlpha; }
	bool IsScriptInvisible() const { return bScriptInvisible; }
private:
	uint32 ScriptItemModsRevision = 0;
	void SyncScriptItemMods();
public:
	/** Scripts' mods on a kind of item: the script state on the host, the copy on clients. */
	TArray<FFormKey> ScriptModsOf(const FFormKey& Item) const;
	const TArray<FCEItemMods>& GetScriptItemMods() const { return ScriptItemMods; }
	const TArray<uint8>& GetFaceExpressionValues() const { return FaceExpression; }
private:
	UFUNCTION()
	void OnRep_Inventory() { ++InventoryRevision; }
	UFUNCTION()
	void OnRep_Weapon() { bWeaponDirty = true; ++InventoryRevision; }
	int32 InventoryRevision = 0;
	bool bWeaponDirty = false;
	/** NPCs: their starting inventory has been given (server). */
	bool bInventorySeeded = false;
	/** The weapon's parts, on the hand's WEAPON bone. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UStaticMeshComponent>> WeaponParts;
	FFormKey BuiltWeapon;
	TArray<FFormKey> BuiltWeaponMods;
	/** What the behaviour graph was set up for: the weapon (null: fists) and whether it was drawn. */
	FFormKey BehaviorWeapon;
	bool bBehaviorDrawn = false;
	/** Drawing (until the clip's weaponDraw, when the hand has it: the weapon shows) and holstering (the drawn graph's
	 *  unequip clip plays before the stance changes; past its weaponSheathe the weapon's hidden), each with a deadline
	 *  for graphs without them. */
	bool bDrawPending = false;
	bool bHolstering = false;
	bool bHolsterDone = false;
	double DrawShowAt = 0.0;
	double HolsterUntil = 0.0;
	double HolsterSheathedAt = -1.0;
	double HolsterStartedAt = 0.0;
	/** Builds the weapon's model when it changed, shows it while drawn, and switches the behaviour to match. */
	void UpdateWeapon();
	/** The equipped weapon's keywords' editor IDs (behaviour target keywords); empty for fists. */
	TArray<FString> WeaponKeywords();
	/** Server: every worn item is also carried. */
	void CarryWorn();
public:
	/** Server: carried items it was dressed in (its outfit), not given: hidden from its trade while it lives. */
	TArray<FFormKey> OutfitPieces;
private:

	UPROPERTY(ReplicatedUsing = OnRep_Appearance)
	FCEAppearance Appearance;
	UFUNCTION()
	void OnRep_Appearance(const FCEAppearance& Previous);
	/** Marks the body for a rebuild, or only its overlays when nothing else changed (scripts add a bruise a second). */
	void AppearanceChanged(const FCEAppearance& Previous);
	/** The appearance changed and the body hasn't been rebuilt yet (waits for the game data). */
	bool bBodyDirty = false;
	/** Only the overlays changed: they're redrawn on the built body. */
	bool bOverlaysDirty = false;
	/** The overlay layers drawn (also in BodyParts), and the skin parts they were drawn on (each with its biped slots). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class USkeletalMeshComponent>> OverlayLayers;
	/** Parallel to OverlayLayers: the skin part each lies on (a body layer is seen by its owner when that part is). */
	TArray<TWeakObjectPtr<USkeletalMeshComponent>> OverlaySources;
	TArray<TPair<TWeakObjectPtr<USkeletalMeshComponent>, uint32>> OverlaySkinParts;
	/** Body (the character's own mesh, which leads the pose) and the parts following it (hands, head parts). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class USkeletalMeshComponent>> BodyParts;
	/** The bounds scale on BodyParts now (larger in furniture: see Tick). */
	float AppliedBoundsScale = 1.f;
	/** How many of BodyParts are the body (the rest are head parts). */
	int32 NumBodyOnlyParts = 0;
	/** Of the body's parts, what's worn on the head only (hats, helmets, glasses, masks): hidden from its owner in first
	 *  person like the head, its shadow kept. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class USkeletalMeshComponent>> HeadWornParts;
	/**
	 * First person, as the game draws it (the local player): the arms and what's worn on them on the first-person skeleton,
	 * posed by the first-person graph, placed at the view and drawn with the first-person field of view; the first leads.
	 */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class USkeletalMeshComponent>> FirstPersonParts;
	/** Parallel to FirstPersonParts: the biped slots each covers (for overlays). */
	TArray<uint32> FirstPersonPartSlots;
	/** The held weapon on the first-person hand. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UStaticMeshComponent>> FirstPersonWeaponParts;
	/**
	 * The body as its owner sees it in first person: a copy of the body parts with the arms folded away (the first-person
	 * arms take their place); everyone else, and the shadow, see the body itself. The first leads.
	 */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class USkeletalMeshComponent>> OwnerBodyParts;
	TSharedPtr<const TArray<FName>> FirstPersonBones;
	FString FirstPersonMeshSkeleton;
	/** The first-person view is showing (first-person parts drawn, the owner's body copy in place of the body). */
	bool bFirstPersonShown = false;
	/** The body's chest (mesh space), slowly following it: the first-person arms bob by how far the chest is from it. */
	FTransform FirstPersonChestRest;
	bool bFirstPersonChestRest = false;
	void BuildFirstPersonBody(const struct FCEActorLook& Look, class UCEAssetCache& Cache, const TArray<TPair<FName, FTransform3f>>& BodyOffsets);
	void BuildFirstPersonWeapon(const TArray<struct FCEWeaponPart>& Parts, class UCEAssetCache& Cache, const class FCEGameData& Data);
	/**
	 * The first-person weapon's switched parts (see-through scopes: the plain scope, and the lens and reticle seen
	 * when aiming), shown and hidden by the part model's own sequences (scopeInit, scopeStartAiming, scopeFire,
	 * scopeRechamber) as the player aims and fires.
	 */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UStaticMeshComponent>> FirstPersonScopeComponents;
	struct FScopePart { const struct FCEAnimatedModel* Model = nullptr; int32 Part = INDEX_NONE; bool bHidden = false; };
	/** Parallel to FirstPersonScopeComponents. */
	TArray<FScopePart> FirstPersonScopeParts;
	FString ScopeSequence;
	float ScopeTime = 0.f;
	bool bScopeAimed = false;
	/** Plays a sequence on the switched parts (those whose model has it). */
	void PlayScopeSequence(const FString& Name);
	void TickScopeParts(float DeltaTime);
	/** The drawn weapon's zoom (local; read when it's built). */
	FWeaponZoom DrawnZoom;
	float DrawnSightedSeconds = 0.25f;
	bool bDrawnBoltAction = false;
	/** The Pip-Boy on the arm (players): its parts on the body's PipboyBone, and (PipboyFirst) on the first-person one. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UPrimitiveComponent>> PipboyParts;
	TArray<bool> PipboyFirst;
	bool bPipboyDirty = true;
	/** Cull events seen here, ahead of the server's word (so the animation and the model agree at once). */
	int8 PipboyLocal = -1;
	void UpdatePipboy();
	void ShowPipboy();
	void HandlePipboyEvents(const TArray<FName>& Raised);
	// Sneaking: who has noticed whom (server), and what each machine shows.
	UPROPERTY(Replicated)
	uint8 StealthState = 0;
	/** The players who have spotted this sneaker (only they see it as it is; the rest, a shimmer). */
	UPROPERTY(Replicated)
	TArray<TObjectPtr<ACECharacter>> SpottedBy;
	struct FAwareness { float Amount = 0.f; bool bDetected = false; };
	TMap<TWeakObjectPtr<ACECharacter>, FAwareness> Awareness;
	double NextStealthAt = 0.0, LightLevelAt = -10.0, NoiseAt = -100.0, StealthLogAt = 0.0;
	float CachedLightLevel = 0.f, NoiseLoudness = 0.f;
	/** The surroundings' light alone, kept with CachedLightLevel. */
	float CachedAmbientLight = 0.f;
	bool bBehaviorSneaking = false;
	float SneakRetry = 0.f, SneakCheck = 0.f;
	/** Moving, but the graph still standing (its moveStart came while it was busy: getting up, an idle): told again. */
	float MoveCheck = 0.f;
	/** Server: sneakers notice and are noticed, a few times a second. */
	void TickStealth(double Now);
	/** Server: how fast (per second) Observer comes to notice this sneaker now. */
	float DetectionRate(const ACECharacter& Observer);
	/** Every machine: the shimmer on (materials swapped for the stealth one) or off (put back). */
	void UpdateCloak();
	bool bCloaked = false;
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialInstanceDynamic> CloakMaterial;
	/** The meshes cloaked and what each slot had. */
	struct FCloaked { TWeakObjectPtr<class UMeshComponent> Mesh; TArray<TWeakObjectPtr<class UMaterialInterface>> Slots; bool bShadow = true; };
	TArray<FCloaked> CloakedMeshes;
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UMaterialInterface>> CloakKeepAlive;
	void SneakPressed();
	/** Furniture only first person animates, seen from outside: the arms follow the first-person clip (and a ground
	 *  pickup crouches). */
	void PoseFromFirstPerson(class UCEAnimInstance& Anim);
	bool bFirstPersonPoseShown = false, bCrouchForFurniture = false;
	FString FirstPersonPoseClip;
public:
	/** Seen from outside, the body is following first-person-only furniture's clip (the Pip-Boy pickup). */
	bool IsShowingFirstPersonPose() const { return bFirstPersonPoseShown; }
	const FString& GetFirstPersonPoseClip() const { return FirstPersonPoseClip; }
private:

	UPROPERTY(ReplicatedUsing = OnRep_PipboyLight)
	bool bPipboyLight = false;
	UFUNCTION()
	void OnRep_PipboyLight() { bLightDirty = true; }
	UFUNCTION(Server, Reliable)
	void ServerSetPipboyLight(bool bOn);
	/** The Pip-Boy light's lights now (CECharacterLight.cpp), and where each follows: 0 wrist, 1 head, 2 weapon (Local: on its WEAPON node). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class ULocalLightComponent>> CarriedLights;
	struct FCarriedLightAt { uint8 Kind = 0; FTransform Local; TWeakObjectPtr<class UTexture2D> Gobo; float TanHalf = 0.f; int32 Frames = 0; bool bPatternSet = false; float FullIntensity = 0.f; double WarmUntil = 0.0; };
	TArray<FCarriedLightAt> CarriedLightsAt;
	/** The weapon's add-on nodes (index, on the WEAPON node), from its parts' models; the worn models (for helmet lamps). */
	TArray<TPair<int32, FTransform>> WeaponLightNodes;
	TArray<FString> WornModels;
	/** Material swaps the worn items' mods bring (a suit's colour), as the body was built; what changes them (a mod
	 *  fitted at a workbench, a script's AttachMod) is checked by MaterialSwapsKey. */
	TArray<FFormKey> BuiltMaterialSwaps;
	TMap<FString, FString> BodyMaterialSwaps; // (what they put in place of what: CEWorld::ReadMaterialSwaps)
	uint64 MaterialSwapsKey = 0;
	TArray<FFormKey> WornMaterialSwaps(const class FCEGameData& Data) const;
	bool bLightDirty = true;
	bool bLightShown = false;
	/** The owner's own parts kept from shadowing their carried light (the game draws no body in first person). */
	TArray<TWeakObjectPtr<class UPrimitiveComponent>> LightShadowsOff;
	uint32 LightKey = 0;
	void UpdateCarriedLights();
	/** Animation objects held now (CECharacterAnimObjects.cpp). */
	struct FCEHeldAnimObject
	{
		FString EditorId;
		bool bFirstPerson = false;
		FName Unequip;
		TArray<TObjectPtr<class UPrimitiveComponent>> Parts;
	};
	TArray<FCEHeldAnimObject> AnimObjects;
	/** Same components as AnimObjects' parts, kept for the garbage collector. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UPrimitiveComponent>> AnimObjectComponents;
	/** Worn art objects (FCEActorLook::ArtObjects: Mr. Handy's thruster flame), each part on the bone its AttachT names. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UPrimitiveComponent>> ArtObjectComponents;
	bool bArtObjectsShown = true;
	void BuildArtObjects(const struct FCEActorLook& Look, class UCEAssetCache& Cache);
	/** An art object model's parts on the rig (each on the bone its AttachT names, else the root), its particles too.
	 *  Returns the parts made. */
	int32 AttachArtModel(const FString& Path, class UCEAssetCache& Cache, TArray<TObjectPtr<class UPrimitiveComponent>>& Out, bool bShadow, bool bLooseOnRoot = false);
	/** Art objects scripts and effects play (PlayingArt), on the rig as it is now. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UPrimitiveComponent>> PlayingArtComponents;
	TArray<FFormKey> PlayingArtShown;
	/** Art on the camera (visual effects flagged so: NAC's camera vignette), placed in the view each frame; its place
	 *  in the camera's frame per component. Only the machine whose player this is draws them. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UPrimitiveComponent>> CameraArtComponents;
	TArray<FTransform> CameraArtOffsets;
	/** Parallel: turns with the view (else keeps the world's rotation, only following where the camera is: rain splashes). */
	TArray<bool> CameraArtTurns;
	/** Server: effect shaders started for playing visual effects (stopped with them). */
	TSet<FFormKey> ArtShaders;
	void ShowPlayingArt(bool bForce);
	UPROPERTY(ReplicatedUsing = OnRep_PlayingArt)
	TArray<FCEPlayingArt> PlayingArt;
	UFUNCTION()
	void OnRep_PlayingArt() { ShowPlayingArt(false); }
	void HandleAnimObjectEvents(const TArray<FName>& Raised, bool bFirstPersonRig);
	void DrawAnimObject(const FString& EditorId, bool bFirstPersonRig);
	void ClearAnimObjects();
	void ShowAnimObjects();
	void ShowFirstPerson(bool bShow);
	void PlaceFirstPerson(const FMinimalViewInfo& View);
	/** In first-person-only furniture: the rig at the feet, the view its animated Camera node's. False if it can't. */
	bool ViewThroughFirstPersonCamera(FMinimalViewInfo& View);
	/** Server: gives a character without one the default look; everyone: builds the body when it changed. */
	void UpdateBody();
	void BuildBody();
	/** Face tint, skin tone and skin overlays onto the built parts (SkinParts: each with its biped slots, head parts bit 2). */
	void ApplySkin(const struct FCEActorLook& Look, class UCEAssetCache& Cache, const TArray<TPair<USkeletalMeshComponent*, uint32>>& SkinParts);
	/** Overlays (tattoos, bruises): replaces the drawn layers with Look's on SkinParts. */
	void DrawOverlays(const struct FCEActorLook& Look, class UCEAssetCache& Cache, const TArray<TPair<USkeletalMeshComponent*, uint32>>& SkinParts);
	/** Redraws only the overlays on the built body. */
	void RedrawOverlays();
	/** Picks the body's animation from how the character moves (idle, walk, jog, sprint, swim, fall). */
	void UpdateAnimation();
	float ShakeStrength = 0.f;
	double ShakeStart = 0.0, ShakeUntil = 0.0;
	/** First-person camera: the head's position in the actor's frame, smoothed (see CalcCamera). */
	FVector SmoothedHead = FVector::ZeroVector;
	bool bHeadTracked = false;
	/** How far (cm) the first-person view is raised to be over the water, floating (CESwim::EyeLift, eased; under 0: not in
	 *  first person, so at once when it is). The view only. */
	float WaterEyeLift = 0.f;
	/** The first-person eye's jumps coming out of the water (CESwim::EyeJump): what's left of them to ease in (cm), its
	 *  height last frame before that, and how much longer (s) they're looked for. */
	double EyeStep = 0.0, EyeLastZ = 0.0;
	float EyeStepFor = 0.f;
	/** 0 standing, 1 on the move: how loosely the first-person view follows the body's head. */
	float HeadMovingBlend = 0.f;
	/** The first-person arms' walk/run phase: the body's, but never jumping when the body changes clips. */
	float ArmsSyncPhase = -1.f;
	float ArmsSyncLeader = -1.f;
	float ArmsSyncRate = 0.f;
	FString ArmsSyncClip;
	bool bScriptAIOff = false;
	TWeakObjectPtr<AActor> ScriptLookAtActor;
	FVector ScriptLookAtPoint = FVector::ZeroVector;
	/** Dead: its materials' scrolling (wing blur) stopped. */
	bool bMaterialsStilled = false;
	/** Its race flies: the body hovers above the capsule's feet. */
	bool bFlies = false;
	void StillMaterials();
	/** First person: the bones furthest out in front of the upper body (chest, breasts, neck), found once per body mesh;
	 * looking down, the camera keeps ahead of them so it never looks down into the collar. */
	TArray<int32> FrontBones;
	TWeakObjectPtr<const USkeletalMesh> FrontBonesMesh;
	bool bPortrait = false;
	bool bVanity = false;
	/** Third person (SetThirdPerson): the zoom wanted (0..1 of fVanityModeMinDist..MaxDist) and the camera's eased
	 *  place (game units: right, forward, up from the pivot; distance back), the sights' share, V's press. */
	bool bThirdPerson = false;
	float ThirdZoom = 1.f, ThirdZoomShown = -1.f, ThirdAim = 0.f, ThirdRoom = -1.f;
	FVector ThirdOffsetShown = FVector::ZeroVector;
	/** Whether the weapon in hand is a gun (Combat offsets) or not (MeleeCombat), read when it changes. */
	FFormKey ThirdWeaponRead;
	bool bThirdGun = false;
	bool bThirdPivotLogged = false;
	/**
	 * Third person standing still, weapon away: the mouse swings the camera round the player (this much yaw past the
	 * body's), as in the game; moving or drawing turns the body to where the camera looks (FoldThirdOrbit).
	 */
	float ThirdOrbitYaw = 0.f;
	bool IsThirdPersonOrbit() const;
	/** Turns the view's yaw (and with it the body) onto the camera's: Alpha of what's left, 1 at once. */
	void FoldThirdOrbit(float Alpha);
	/** The third-person view this frame (OutResult's place, rotation and field of view). */
	void ThirdPersonView(float DeltaTime, struct FMinimalViewInfo& OutResult);
	float VanityYaw = 180.f, VanityPitch = -10.f, VanityDistance = 260.f;
	/** The vanity camera's distance after walls (eased, so it doesn't jump in and out). */
	float VanityShown = 0.f;
	/** A NAF scene's free camera (the player's own, in the scene): the mouse turns it round the scene, the movement
	 *  keys (and E/Q, space/C) carry it about. Starts behind the player each scene. */
	/** Run and sprint speeds (cm/s), the game's movement types' (LoadMovementSpeeds); sneaking is MaxWalkSpeedCrouched. */
	float RunCm = 533.f, SprintCm = 714.f, WalkCm = 183.f;
	/** The ground speed for running or sprinting now: a walk when carrying too much. */
	float GaitCm(bool bSprint) const { return bOverEncumbered ? WalkCm * SpeedScale : bSprint ? SprintCm * SprintScale : RunCm * SpeedScale; }
	/** Sets the walking speed for a gait (and the sneaking speed), SpeedMult applied. */
	void SetGait(bool bSprint);
	bool bSprintGait = false;
	/** Server: the action points a remote player can have left for sprinting (unset: all). */
	TOptional<float> HostSprintPoints;
	double SprintCountedAt = -1.0;
	bool bSprintRefused = false;
	/** The SpeedMult actor value (100: as the movement type says), worked out by the server and sent to all. The game
	 *  applies it to walking, running and sneaking, but in third person not to sprinting; 3rd Person Behavior Fixes
	 *  (SprintSpeedController.dll) applies it there too. */
	UPROPERTY(Replicated)
	float SpeedMultValue = 100.f;
	float SpeedScale = 1.f, SprintScale = 1.f;
	/** The sneaking speed before SpeedMult. */
	float SneakBaseCm = 293.f;
	void UpdateSpeedMult();
	/** Over capacity (server and owning machine each work it out from the inventory, every half second). */
	bool bOverEncumbered = false;
	double NextEncumbranceCheck = 0.0;
	void TickEncumbrance();
	/** Items' weights, read once each. */
	mutable TMap<FFormKey, float> ItemWeights;
	/** Untagged (no movement state in the graph): the player's default movement type and NPC_Sneaking. */
	float DefaultRunCm = 533.f, DefaultSprintCm = 714.f, DefaultSneakCm = 293.f, DefaultWalkCm = 183.f;
	/** The movement state the graph last tagged its pose with (INDEX_NONE: none), and the type it picked. */
	int32 ShownMoveState = MIN_int32;
	FString ShownMoveType;
	/** The tags the body and first-person graphs last gave their poses (the first person's carries the player's
	 *  per-weapon types: Player1HM, PlayerPistol...; the body's only default / melee / sneaking). */
	int32 BodyMoveTag = INDEX_NONE, FirstMoveTag = INDEX_NONE;
	float FirstMoveTagCheck = 0.f;
	void ApplyMovementState(int32 State, const class FCEBehaviorRuntime* Graph);
	void LoadMovementSpeeds(const class FCEGameData& Data);
	/** NPC paces are tuned as fractions of a 420 cm/s run (0.28: the walk clip's speed): the input scale for one now
	 *  the run is the game's own; a full run (1) stays the run. */
	float PaceInput(float Pace) const { return Pace >= 1.f ? 1.f : FMath::Min(1.f, Pace * 420.f / FMath::Max(RunCm, 1.f)); }
	/** Direction (a fraction of a turn) and speed as the graph is given them: eased, so a change of keys turns the
	 *  legs' directional blend round rather than snapping it, and the smoothed speed is smooth. */
	float DirectionShown = 0.f, SpeedShown = 0.f;
	bool bSceneCam = false;
	/** The graphs' jump counts last seen (FCEBehaviorRuntime::GetDiscontinuities): the pose cross-fades on a change. */
	uint32 SeenBodyJumps = 0, SeenFirstPersonJumps = 0;
	float SceneCamYaw = 0.f, SceneCamPitch = -10.f;
	FVector SceneCamOffset = FVector::ZeroVector;
	bool IsSceneCamera() const;
	void MoveSceneCamera(const FVector& Local);
	bool bPortraitFace = true;
	float PortraitYaw = 0.f;
	FVector2D PortraitPan = FVector2D::ZeroVector;
	float PortraitZoom = 1.f;
	/** Smoothed: the camera glides between face and body. */
	float PortraitBlend = 1.f;
	UPROPERTY(Transient)
	TObjectPtr<class UPointLightComponent> PortraitLight;
	/** Which of 8 directions (0 forward, 2 right, 4 back, 6 left) the body's walk/run clip is for. */
	int32 MoveSector = 0;
	/** The skeleton the body was built on (its animations' skeleton). */
	FString BodySkeleton;
	/** The skeleton the body's meshes are built on (its ragdoll comes from it). */
	FString MeshSkeleton;
	/** The game's behaviour graphs running the body (null: the simple clip picker). */
	TSharedPtr<class FCEBehaviorRuntime> Behavior;
	TSharedPtr<const TArray<FName>> BehaviorBones;
	/** Head and eyes on what it's looking at: each look-at bone's weight, easing in and out by the graph's gains. */
	TMap<FName, float> LookAtWeights;
	FVector LastLookAtTarget = FVector::ZeroVector;
	void UpdateLookAt(const class FCEBehaviorRuntime& Graph, class UCEAnimInstance& Anim, float DeltaSeconds);
	/** The graph's left-hand IK (on a gun's foregrip), eased in and out. */
	void UpdateLeftHandIK(const class FCEBehaviorRuntime& Graph, class UCEAnimInstance& Anim, float DeltaSeconds);
	float LeftHandIKWeight = 0.f;
	/** The animation skeleton's WeaponIKTargetL and its ancestors (the body mesh hasn't them). */
	TSharedPtr<const struct FCEBoneChain> IKTargetChain;
	/** What the behaviour was last told, to send events on changes. */
	bool bBehaviorMoving = false, bBehaviorSprinting = false, bBehaviorFalling = false, bBehaviorSwimming = false;
	/** Sizes the capsule from the skeleton's bounding box (creatures); people keep the standard one. Keeps the feet where they are. */
	void FitCapsuleToSkeleton(const FString& Skeleton, bool bFlying);
	/** Seconds after landing in which a graph still in its jump or fall state is told again that it landed. */
	float LandRetry = 0.f;
	/** Seconds off the ground (a short drop is no fall: see UpdateAnimation). */
	float AirborneFor = 0.f;
	/** When a walking NPC held at a low edge may next be lifted onto it. */
	double StepAssistAt = 0.0;
	/** The packages its quest aliases gave it (in AiPackages after the scene's), as forms and how many resolved. */
	TArray<FFormKey> AliasPackageForms;
	int32 AliasPackageCount = 0;
	/** ForceGreet: whom to talk to, and whether reaching them (a travel) starts the greeting. */
	TWeakObjectPtr<ACECharacter> ForceGreetTarget;
	bool bForceGreetOnArrival = false;
	TWeakObjectPtr<ACECharacter> FindForceGreetTarget(const struct FPackageTarget* Target, const FFormKey& Quest) const;
	void StartForceGreet();
	float BehaviorYaw = 0.f, BehaviorTurn = 0.f, BehaviorDirection = 0.f, BehaviorLogTime = 0.f;
	/** The look's turn and pitch rates (degrees a second), damped, for the graphs' look-offset blends (the arms lag a turn). */
	float BehaviorPitch = 0.f, BehaviorTurnDamped = 0.f, BehaviorPitchDamped = 0.f;
	/** Walk, jog and run: how fast the actor's forward clips travel (game units / s), and which one it's in. */
	float GaitSpeeds[3] = { 80.f, 200.f, 370.f };
	int32 Gait = 0;
	/** Weapon graphs' gait: walk (0) or run (1). */
	int32 WeaponGait = 0;
	/** The stance's subgraph and the movement-type one used in water (weapon graphs have no swimming), with the
	 *  animation folders of each; the clip loader looks in ActiveFolders. */
	FString StanceSubgraph, SwimSubgraph;
	TArray<FString> StanceFolders, SwimFolders;
	TSharedPtr<TArray<FString>> ActiveFolders;
	/** The third-person project's folder ("meshes/actors/character/"); the first-person project is in its "_1stperson". */
	FString BehaviorProjectFolder;
	/**
	 * Players: the first-person behaviour graph, run for its events only (not drawn: the view shows the body). Scripts
	 * wait on what it raises - furniture only the first person animates (the cryopod, the Pip-Boy plug-in console)
	 * and the Pip-Boy's own animations. Made when first needed; FirstPersonFolders are where its clips are looked up.
	 */
	TSharedPtr<FCEBehaviorRuntime> FirstPerson;
	TSharedPtr<TArray<FString>> FirstPersonFolders;
	FString FirstPersonSubgraph, FirstPersonSkeleton;
	TArray<FString> FirstPersonDefaultFolders;
	bool bFirstPersonTried = false;
	bool EnsureFirstPersonGraph();
	/** Seated furniture is being played on the first-person graph (the body sits still); its exit's progress. */
	bool bFirstPersonFurniture = false;
	FString FirstPersonFurnitureGraph;
	/** Out of furniture sat in without a third-person graph: stands at the first clear spot by the marker. */
	void FinishStaticFurniture();
	/** Where to stand on getting up from furniture without an exit animation: the first spot near the marker the body fits
	 * (bAside: not the marker itself, which someone else is about to take). */
	FVector StandUpSpot(bool bAside = false) const;
	/** Out of its furniture at once, standing clear of the marker (a player is taking it). */
	void StandAsideFromFurniture();
	float FirstPersonExitTime = -1.f;
	/** Movement-type graphs only walk forwards: the body turns toward the way it travels (degrees, + right), and going
	 *  backwards faces forward with the clips played in reverse. */
	float BodyYaw = 0.f;
	bool bBodyReversed = false;
	/** Unarmed with the fists lowered (the weapon graph's relaxed state): sent to the graph whenever it (re)starts. */
	bool bRelaxedFists = false;
	void BuildBehavior();
	void UpdateBehavior(class UCEAnimInstance& Anim, float DeltaSeconds);
	/** Secondary motion (CESpringBones.h): the body physics config's springs on the body, cloth chains on worn parts. */
	void SetUpSpringBones(const TSharedPtr<const class FCEGameData>& Data, const FString& RaceId, USkeletalMeshComponent* Leader,
		const TMap<USkeletalMeshComponent*, FString>& PartModels, class UCEAssetCache& Cache);

	UFUNCTION()
	void OnRep_NoClip() { ApplyNoClip(); }
	UFUNCTION()
	void OnRep_AnimFlavor();
	/** Anim objects the current animation flavor brought out (its "To_<flavor>" clip: the Vault-Tec rep's clipboard). */
	TArray<FString> FlavorAnimObjects;
	bool bFlavorObjectsOut = false;
	/** Brings out the current flavor's anim objects once there are stance folders to find its transition clip in. */
	void BringOutFlavorObjects();
	UFUNCTION()
	void OnRep_BoneAdjustments() { ApplyBoneAdjustments(); }
	UFUNCTION()
	void OnRep_FaceExpression() { ApplyFaceExpression(); }
	/** FaceExpression onto the face parts' expression morph targets (through the body rigs they follow). */
	void ApplyFaceExpression();
	/** Lips with the voice: the jaw and lips open with how loud the line is where it's playing (on every machine). */
	void TickLipMovement(float DeltaSeconds);
	/** The mouth as it moves to what the voice asks (smoothed): loud, open, wide, round, closed, hiss. */
	float Mouth[6] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
	bool bLipsMoving = false;
	/** BoneAdjustments onto the body's rigs (third person and the owner's own body). */
	void ApplyBoneAdjustments();
	UFUNCTION()
	void OnRep_Pipboy() { ShowPipboy(); }
	void ApplyNoClip();
	/**
	 * Nudges what the character walks into among the bodies it passes through (clutter, corpses, props), as the game's
	 * character controller does: towards the walking speed, up to a force limit (heavy things barely move).
	 */
	void PushBodies(float DeltaSeconds);
	/** Each tick: what being in water does besides moving (splashes, the water's spell); a proxy's water volume. */
	void UpdateWater();
	/** Finds the water over the character, for its movement component. */
	void FindWaterNow();
	void SetInWaterVolume(bool bIn);
	/** The touching spell of the water it's in, and the frame that was last looked for. */
	FFormKey WaterContactSpell;
	uint64 WaterFoundFrame = 0;
	/** The highest water surface above a point, in the area (slot) the point is in. */
	bool FindWaterOver(const FVector& Point, double& OutSurface, const struct FWaterType*& OutType) const;
	/** A point in water put on the bed under it, where the game's navmesh runs; any other as it is. */
	FVector OnWaterBed(const FVector& Point) const;
	/** Swimming straight there over the water, nothing in the way (water the navmesh doesn't cover). */
	bool IsClearSwimTo(const FVector& Feet) const;
	/** The body's race, as it is in water: each time the body is built, or sooner if it's in water by then. */
	void ReadRaceInWater();
	void SetRaceInWater(uint32 RaceFlags, bool bRaceFlies);
	/** Unset until the race is known (an NPC walks the bed until then). */
	TOptional<bool> RaceStaysUp;
	/** When a swimming (or landed) NPC's graph is next checked to be in its swim state (or out of it). */
	float SwimCheck = 0.f;
	/** How much longer a landed one's is checked. */
	float SwamFor = 0.f;
	/**
	 * Snow on this character (its own, not the ground's): gathers while snow falls on it, most standing still, shaken
	 * off by moving, melting under cover or once the snow stops. Shown through its meshes' custom primitive data 0
	 * (1 + cover; 0 = the world's cover, see CreateMaterials.py). Cosmetic: each machine works it out.
	 */
	void UpdateSnow(float DeltaSeconds);
	float SnowCover = 0.f;
	float ShownSnow = -1.f;
	bool bUnderCover = false;
	double NextCoverCheck = 0.0;
	double NextSnowRefresh = 0.0;
	TWeakObjectPtr<class ACEExteriorActor> SnowWorld;
	/** Splash rings: entering the water, and wading or swimming at the surface. */
	float LastImmersion = 0.f;
	double NextSplash = 0.0;
	/** Server: when the water one stands in next casts its touching spell (rads from dirty water). */
	double NextWaterContact = 0.0;

	UPROPERTY(Transient)
	TObjectPtr<class APhysicsVolume> WaterVolume;
	/** The worldspace it's in (FindWaterOver keeps it). */
	mutable TWeakObjectPtr<const class ACEExteriorActor> Exterior;

	/** +1 / -1 / 0 from two keys held on the controlling player's keyboard. */
	float KeyAxis(const FKey& Positive, const FKey& Negative) const;
	void MoveForward(float Value);
	void MoveRight(float Value);
	void MoveUp(float Value);
	/** Mouse look, scaled and (up/down) inverted as the player's settings say. */
	/** Scripts' input enable layers turn this control off for the player (FCEInputDisabled flags). */
	bool ScriptBlocks(uint32 Control) const;
	void Turn(float Value);
	void LookUp(float Value);
	void SetSprint(bool bOn);
	void JumpOrRise();
	/** Local player: repeats the attack while the button's held with an automatic weapon. */
	void TickAttackInput(double Now);
	/** R: a tap reloads (or draws a holstered weapon), held it holsters. Local. */
	void ReloadPressed();
	void ReloadReleased();
	double ReloadPressedAt = -1.0;
	bool bReloadKeyUsed = false;
	/** Right button: aim down the sights with a gun, block with anything else (the game's ActionSighted). */
	void AimPressed();
	void ScopeZoomIn();
	void ScopeZoomOut();
	void AimReleased();
	UFUNCTION(Server, Reliable)
	void ServerReload();
	UFUNCTION(Server, Reliable)
	void ServerSetAiming(bool bOn);
	/** Server: starts reloading the drawn gun if its magazine isn't full and there's ammo; false if not. */
	bool StartReload();
	/** Server: the reload ends (the magazine filled) when the graph says so or its time is up; local: R held. */
	void TickWeaponHandling(double Now, const TArray<FName>* Raised = nullptr);
	/** The drawn gun's record with its mods applied; false for no gun (melee, fists) or none drawn. */
	bool ReadDrawnGun(struct FItemRecordInfo& Out) const;
	/** Guns: the rounds in the magazine (the game counts them inside the ammo carried), of which weapon; reloading. */
	UPROPERTY(Replicated)
	int32 LoadedRounds = 0;
	UPROPERTY(Replicated)
	FCEFormRef LoadedWeapon;
	UPROPERTY(Replicated)
	bool bReloading = false;
	double ReloadEnds = 0.0;
	/** This reload loads a round at a time (Bullet Counted Reload); rounds put in since its clip (re)started. */
	bool bBulletCountedReload = false;
	int32 ReloadRoundsThisPass = 0;
	void TickBulletCountedReload(double Now, const TArray<FName>* Raised);
	/** Ends a reload with the magazine as it is; bStopClip: the graph's reload is cut short (reloadEnd). */
	void EndReload(bool bStopClip, const TCHAR* Why);
	UPROPERTY(Replicated)
	bool bAiming = false;
	/** Local: how far the view has zoomed in for aiming (0-1); the aim is down a gun's sights (not a block). */
	float AimZoom = 0.f;
	/** Local: AimZoom before easing, moving at the weapon's sighted transition rate. */
	float AimProgress = 0.f;
	UPROPERTY(Replicated)
	bool bAimIsSights = false;
	/** E: the game's Activate. On something loose, waits to see if it's a tap (used when let go) or a hold (picked up). */
	void Activate();
	/** E let go: a tap on something loose is used now; something held is let go; held long enough in power armour,
	 *  out of it (as the game's hold-to-exit). */
	void ActivateReleased();
	/** E held on something loose long enough (ce.Grab.HoldSeconds): picked up instead of used. */
	void ActivateHeld();
	/** Sends the activation along the current view (ServerActivate). */
	void ActivateAlongView();
	double ActivatePressedAt = -1.0;
	/** E went down on something loose: whether it's a tap or a hold isn't known yet. */
	bool bActivateTapPending = false;
	/** This player asked to hold something (let go when E is). */
	bool bGrabRequested = false;
	FTimerHandle ActivateHoldTimer;
	/** Holding E on loose objects (players'; idle on NPCs). */
	UPROPERTY()
	TObjectPtr<UCEGrabComponent> Grab;
public:
	UCEGrabComponent* GetGrab() const { return Grab; }
private:
public:
	/** Wearing a power armour frame (the body stands in it). */
	bool IsInPowerArmor() const;
	/** An NPC whose record has its own power armour frame (PFRN) starts in it (once). */
	void GetIntoOwnPowerArmor(const class FCEGameData& Data);
	/** A worn power armour piece: its slots (BOD2) and whole health (DATA). */
	struct FPowerArmorPiece { FFormKey Item; uint32 Slots = 0; float MaxHealth = 0.f; };
	TArray<FPowerArmorPiece> WornPowerArmorPieces() const;
	/** What a worn piece's health is kept on: the frame worn, else this one. */
	FFormKey PowerArmorHolder() const;
	float PowerArmorPieceHealth(const FPowerArmorPiece& Piece) const;
	/** A worn piece at no health: no armour from it (the game's broken piece). */
	bool IsPowerArmorPieceBroken(const FFormKey& Item) const;
	/**
	 * A hit on someone in power armour, once its damage to them is known: the struck piece (or, with no place struck,
	 * every piece) wears down by it, and with Bastion (Bastion.dll) the armour shields them: nothing gets through while
	 * no piece is broken but what penetrates (its lists' rounds and launchers, a share by tier). The damage left.
	 */
	float PowerArmorTakeHit(float HealthDamage, const struct FBodyPartInfo* Part, const struct FItemRecordInfo* Weapon);
	/** Bastion's Other Damage Shielding: fire, poison, acid and radiation kept out while every piece is over 25%. */
	bool PowerArmorBlocksDamageType(const FFormKey& Type, const FString& SettingName) const;
	/** Bumped when a piece breaks or is mended (the equipment effects' cache key). */
	int32 PowerArmorConditionRevision = 0;
private:
	/** R: draw or holster the weapon. */
	void ToggleWeapon();
	void StopJumping2() { StopJumping(); }
private:
	void PlayFootstep(FName Tag);
	/** A print where a foot came down (CEPrintsSubsystem). */
	void LeaveFootprint();
	/** The skeleton's foot bones (found once per mesh) and whether they're a person's (boot prints) or a creature's. */
	TWeakObjectPtr<const USkeletalMesh> FootBonesFor;
	TArray<int32> FootBones;
	bool bBootedFeet = false;
	FVector LastFootprint = FVector::ZeroVector;
	double LastFootprintAt = -1.0;
	/** The NPC's own sound while it's conscious (its actor sounds' keyword-less one: a Mr. Handy's hover hum), started
	 *  when first known and stopped when it dies or goes. Every machine plays it itself. */
	void UpdateConsciousLoop();
	int32 ConsciousLoop = 0;
	double ConsciousLoopRetryAt = 0.0;
	bool bConsciousLoopKnown = false;
	FFormKey ConsciousLoopSound;
	bool IsIndoors() const;
	FFormKey FootstepSet;
	uint32 FootstepSetFor = 0;
	bool bFootstepSetKnown = false;
};
