// SPDX-License-Identifier: MIT
#include "CECharacter.h"
#include "AnimationRuntime.h"
#include "CESettings.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/Texture2D.h"
#include "Components/PointLightComponent.h"

#include "Components/CapsuleComponent.h"
#include "Components/InputComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "InputCoreTypes.h"
#include "Net/UnrealNetwork.h"
#include "GameFramework/PlayerController.h"
#include "CEPlayerController.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEInventory.h"
#include "CEData/ItemRecords.h"
#include "CEWorld/CESkeletalAdjustments.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEExteriorActor.h"
#include "EngineUtils.h"
#include "GameFramework/PhysicsVolume.h"
#include "Components/SkeletalMeshComponent.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "Engine/GameInstance.h"
#include "CEWorld/CEAnimInstance.h"
#include "CEWorld/CEActorBehavior.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CENafScenes.h"
#include "GameFramework/GameStateBase.h"
#include "CEGameState.h"
#include "CEGameMode.h"
#include "CEWorld/CEAudio.h"
#include "CEData/HavokBehavior.h"
#include "CEData/DataVfs.h"
#include "CEData/NifFile.h"
#include "CEData/RenderRecords.h"
#include "CEGrab.h"
#include "CESwimming.h"
#include "CEPlacedActors.h"
#include "Engine/OverlapResult.h"
#include "HAL/IConsoleManager.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/OcbpConfig.h"
#include "CEWorld/CESpringBones.h"
#include "CEData/Conditions.h"
#include "CEWorld/CENavigation.h"
#include "DrawDebugHelpers.h"
#include "CEData/PluginHeader.h"
#include "CEData/Weather.h"
#include "CEWorld/CEIdleTree.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEHighHeels.h"
#include "Engine/SkeletalMesh.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Engine/TextureRenderTarget2D.h"

namespace
{
	TAutoConsoleVariable<float> CVarBodyBuildBudget(TEXT("ce.Actors.BodyBuildBudget"), 25.f,
		TEXT("Milliseconds of people's first bodies built in a frame before the rest wait for the next (one always goes)."));
	/** This frame's first-body builds so far (the frame, the time spent). */
	uint64 GBodyBuildFrame = 0;
	double GBodyBuildSpent = 0.0;
}

namespace
{
	TAutoConsoleVariable<float> CVarGrabHoldSeconds(TEXT("ce.Grab.HoldSeconds"), 0.3f,
		TEXT("Holding E this long (s) on something loose picks it up and carries it (a shorter tap uses it)."));
	TAutoConsoleVariable<int32> CVarAILogConditions(TEXT("ce.AI.LogConditions"), 0, TEXT("Diagnostics: log actor values NPC package conditions read."));
	TAutoConsoleVariable<float> CVarPushForce(TEXT("ce.Physics.PushForce"), 300.f,
		TEXT("Most force (newtons) a walking character puts on a body it walks into; 0 = none."));
	TAutoConsoleVariable<bool> CVarFirstPersonArms(TEXT("ce.Camera.FirstPersonArms"), true,
		TEXT("First person as the game draws it: the first-person arms (and held weapon) at the view with their own field of view, the body's own arms hidden from its owner."));
	TAutoConsoleVariable<float> CVarFirstPersonFov(TEXT("ce.Camera.FirstPersonFOV"), 0.f, TEXT("Field of view the first-person arms and weapon are drawn with, as the game gives it (horizontal on a 4:3 screen, widened for wider ones); 0: the game's fDefault1stPersonFOV."));
	TAutoConsoleVariable<float> CVarPipboyWristFov(TEXT("ce.PipBoy.WristFOV"), 20.f, TEXT("Field of view (as the game's first-person one: horizontal on 4:3) while the Pip-Boy on the wrist is raised."));
	TAutoConsoleVariable<float> CVarFirstPersonScale(TEXT("ce.Camera.FirstPersonScale"), 0.5f,
		TEXT("First-person arms and weapon are drawn shrunk toward the eye by this much (looks the same; keeps them out of walls)."));
	TAutoConsoleVariable<int32> CVarFirstPersonDebug(TEXT("ce.Camera.FirstPersonDebug"), 0, TEXT("Debug (bits): 1 first-person arms drawn as ordinary primitives, 4 the weapon too, 2 copies always refresh bones, 8 the owner's body copy follows the body's pose."));
	TAutoConsoleVariable<float> CVarScopeOffsetScale(TEXT("ce.Camera.ScopeOffsetScale"), 1.f,
		TEXT("Aiming down sights: the weapon zoom's camera offset times this (0 = none; -1 = the other way)."));
	TAutoConsoleVariable<float> CVarAimFov(TEXT("ce.Camera.AimFov"), 0.8f, TEXT("Aiming down a gun's sights when its zoom data gives no magnification: the field of view times this."));

	/** A game field of view (horizontal on a 4:3 screen, as its ini files give it) for a screen of this shape. */
	float WidenedFov(float FourByThree, double Aspect)
	{
		const double Half = FMath::DegreesToRadians(0.5 * FMath::Clamp(FourByThree, 20.f, 150.f));
		return float(FMath::RadiansToDegrees(2.0 * FMath::Atan(FMath::Tan(Half) * 0.75 * Aspect)));
	}
	TAutoConsoleVariable<bool> CVarLookAt(TEXT("ce.AI.LookAt"), true, TEXT("NPCs turn their heads and eyes to a player near them (the behaviour graph's look-at modifiers)."));
	TAutoConsoleVariable<float> CVarLookAtRange(TEXT("ce.AI.LookAtRange"), 500.f, TEXT("How near (cm) a player must be for an NPC to look at them."));
	TAutoConsoleVariable<bool> CVarLookAtLog(TEXT("ce.AI.LookAtLog"), false, TEXT("Log the bones NPCs turn to look at the player (each second)."));
	TAutoConsoleVariable<float> CVarLookSway(TEXT("ce.Camera.LookSway"), 0.35f, TEXT("How much the weapon trails the view as it turns (scales the turn rate the graphs' look-offset blends see; 0 = none). Negative flips it."));
	TAutoConsoleVariable<float> CVarLookSwayDamp(TEXT("ce.Camera.LookSwayDamp"), 6.f, TEXT("How quickly the weapon's trail behind a turn follows the turn rate (per second)."));
	TAutoConsoleVariable<float> CVarFirstPersonBob(TEXT("ce.Camera.FirstPersonBob"), 0.f, TEXT("How much the first-person arms bob and sway with the body's chest as it walks and runs (0 = held still at the eye)."));
	TAutoConsoleVariable<float> CVarFallDelay(TEXT("ce.Anim.FallDelay"), 0.3f, TEXT("Seconds off the ground (not jumping) before the graphs are told of a fall."));
	TAutoConsoleVariable<bool> CVarFirstPersonCameraBone(TEXT("ce.Camera.FirstPersonCameraBone"), true, TEXT("First-person arms follow their rig's Camera node as animations turn it (the view stays put; the arms move)."));
	TAutoConsoleVariable<bool> CVarFirstPersonFurnitureCamera(TEXT("ce.Camera.FirstPersonFurnitureCamera"), true, TEXT("In furniture only the first person animates, look through the first-person rig's animated Camera node (as the game does)."));
	TAutoConsoleVariable<bool> CVarLogOverlays(TEXT("ce.Body.LogOverlays"), false, TEXT("Log each overlay (LooksMenu) drawn on a character."));
	TAutoConsoleVariable<int32> CVarSkipOverlay(TEXT("ce.Body.SkipOverlay"), -1, TEXT("Debug: leave out the overlay with this index (see ce.Body.LogOverlays)."));
	TAutoConsoleVariable<int32> CVarFirstPersonLog(TEXT("ce.Camera.FirstPersonLog"), 0, TEXT("Log where the first-person arms are placed: 1 each second, 2 the weapon every frame, 3 the eye, arms and walk-cycle phase every frame (FPFRAME/FPPHASE)."));
	TAutoConsoleVariable<bool> CVarDrawBody(TEXT("ce.Player.Body"), true, TEXT("Draw characters' bodies (from their appearance)."));
	TAutoConsoleVariable<bool> CVarBodyMorphs(TEXT("ce.Body.Morphs"), true, TEXT("Body sliders (LooksMenu body shapes) change the body and what's worn over it (off: as modelled). Takes effect when the body is rebuilt."));
	TAutoConsoleVariable<bool> CVarFaceBones(TEXT("ce.Face.Bones"), true, TEXT("Sculpted faces move their face bones (off: the head as modelled). Takes effect when the body is rebuilt."));
	TAutoConsoleVariable<float> CVarPortraitLight(TEXT("ce.CharGen.Light"), 6.f, TEXT("Character creation: the light on the character (candelas; 0 none)."));
	TAutoConsoleVariable<int32> CVarFaceTintSize(TEXT("ce.FaceTintSize"), 2048,
		TEXT("Size of the face texture tint layers are drawn into for your own character (others get half; never more than the face texture)."));
	TAutoConsoleVariable<int32> CVarFaceTints(TEXT("ce.Face.Tints"), -1,
		TEXT("Debug: draw only this many face tint layers (-1 all, 0 none)."));
	TAutoConsoleVariable<FString> CVarHideModel(TEXT("ce.Debug.HideModel"), TEXT(""),
		TEXT("Debug: don't draw characters' models whose path contains this."));
	TAutoConsoleVariable<float> CVarHairRow(TEXT("ce.Debug.HairRow"), -1.f, TEXT("Debug: every hair colour this gradient row (-1 off)."));
	TAutoConsoleVariable<bool> CVarSeeOwnHead(TEXT("ce.Player.SeeOwnHead"), false,
		TEXT("Show your own head in first person (normally hidden from you, though it still casts its shadow)."));
	TAutoConsoleVariable<bool> CVarWaterCeiling(TEXT("ce.Water.CeilingCheck"), true,
		TEXT("Water counts only when nothing solid lies between the character and its surface (no swimming under a pool upstairs)."));
	TAutoConsoleVariable<bool> CVarPhysicsLogCamera(TEXT("ce.Camera.Log"), false, TEXT("Log the first-person camera's head tracking every frame."));
	TAutoConsoleVariable<float> CVarFurnitureLookLimit(TEXT("ce.Furniture.LookLimit"), 110.f,
		TEXT("Using furniture, how far (degrees) the view turns either side of the way the body faces."));
	TAutoConsoleVariable<bool> CVarLogIdlePicks(TEXT("ce.Anim.LogIdlePicks"), false,
		TEXT("Log every idle considered when an action or idle group is picked from (graph, condition values)."));
	TAutoConsoleVariable<bool> CVarAnimate(TEXT("ce.Player.Animate"), true, TEXT("Animate characters' bodies (off: the rest pose)."));
	TAutoConsoleVariable<bool> CVarBehavior(TEXT("ce.Anim.Behavior"), true,
		TEXT("Run the game's behaviour graphs on bodies (off: a simple clip picker by speed and direction). Takes effect when the body is rebuilt."));
	TAutoConsoleVariable<int32> CVarPlayerStance(TEXT("ce.Anim.PlayerStance"), 1,
		TEXT("Players' behaviour: 0 holstered (movement type; the body turns toward travel), 1 fists up (8-way), 2 fists lowered (relaxed; 8-way sidesteps). Takes effect when the body is rebuilt."));
	TAutoConsoleVariable<int32> CVarBehaviorLog(TEXT("ce.Anim.Log"), 0, TEXT("Log the player's behaviour graph: active states and the events it raises (1: twice a second and on events, 2: every frame, 3: every frame for NPCs too)."));
	TAutoConsoleVariable<bool> CVarHeadCamera(TEXT("ce.Camera.FollowHead"), true,
		TEXT("First person: the camera goes where the body's head goes (leaning, crouching), smoothed; its rotation stays yours."));
	TAutoConsoleVariable<float> CVarHeadForward(TEXT("ce.Camera.EyeForward"), 12.f, TEXT("First person: cm in front of the head bone the camera sits (ahead of the face, so the body's inside isn't seen)."));
	TAutoConsoleVariable<float> CVarHeadUp(TEXT("ce.Camera.EyeUp"), 0.f, TEXT("First person: cm above the head bone the camera sits (the bone is at eye height)."));
	TAutoConsoleVariable<float> CVarLookDownPush(TEXT("ce.Camera.LookDownPush"), 14.f,
		TEXT("First person: extra cm forward when looking straight down (scaled by how far down), to look at the chest from outside."));
	TAutoConsoleVariable<bool> CVarHeelsInScenes(TEXT("ce.HighHeels.InScenes"), false,
		TEXT("Keep high heels' height during NAF/AAF scenes (their animations are made flat-footed, as High Heels System drops it for them)."));
	TAutoConsoleVariable<float> CVarFlyHeight(TEXT("ce.AI.FlyHeight"), 110.f, TEXT("cm flying creatures (races with a fly movement type) hover above the ground."));
	TAutoConsoleVariable<float> CVarChestClear(TEXT("ce.Camera.ChestClear"), 14.f,
		TEXT("First person: looking down, the camera keeps this many cm ahead of the chest's front-most bone (breasts, collar)."));
	TAutoConsoleVariable<float> CVarHeadSmooth(TEXT("ce.Camera.HeadSmooth"), 0.2f,
		TEXT("First person: seconds the camera takes to follow the head sideways/forwards (filters stride sway)."));
	TAutoConsoleVariable<float> CVarHeadSmoothMoving(TEXT("ce.Camera.HeadSmoothMoving"), 1.2f,
		TEXT("First person, on the move: seconds the camera takes to follow the head sideways/forwards. The body's strafe and run clips carry the head 20 cm about as they change over; the view drifts after it, never lurches."));
	TAutoConsoleVariable<float> CVarHeadMaxSideMoving(TEXT("ce.Camera.HeadMaxSideMoving"), 30.f,
		TEXT("First person, on the move: the most cm the camera may be off the head sideways or ahead of it (behind it, HeadMaxLag still holds)."));
	TAutoConsoleVariable<float> CVarHeadMaxBehindMoving(TEXT("ce.Camera.HeadMaxBehindMoving"), 8.f,
		TEXT("First person, on the move: the most cm the camera may trail behind the head (the run's forward bob; the eye sits EyeForward ahead of it)."));
	TAutoConsoleVariable<float> CVarArmsPhaseCatchUp(TEXT("ce.Anim.ArmsPhaseCatchUp"), 0.5f,
		TEXT("Seconds the first-person arms' walk/run cycle takes to come back into step with the body's after the body changes clips (it never jumps)."));
	TAutoConsoleVariable<float> CVarHeadSmoothUp(TEXT("ce.Camera.HeadSmoothUp"), 1.0f,
		TEXT("First person: seconds the camera takes to follow the head up/down (filters the walking bob)."));
	TAutoConsoleVariable<bool> CVarSandbox(TEXT("ce.AI.Sandbox"), true,
		TEXT("NPCs (until AI packages run): now and then walk to a free seat or idle marker near where they were placed, use it a while, then get up."));
	TAutoConsoleVariable<float> CVarSandboxRadius(TEXT("ce.AI.SandboxRadius"), 1000.f, TEXT("cm from home an NPC looks for something to use."));
	TAutoConsoleVariable<bool> CVarDrawPaths(TEXT("ce.AI.DrawPaths"), false, TEXT("Draw NPCs' walking routes."));
	TAutoConsoleVariable<bool> CVarSandboxLog(TEXT("ce.AI.Log"), false, TEXT("Log NPCs' sandbox choices."));
	TAutoConsoleVariable<float> CVarHeadMaxLag(TEXT("ce.Camera.HeadMaxLag"), 4.f,
		TEXT("First person: the most cm the smoothed camera may trail the head (sitting down, leaning), so it never ends up behind the face."));
	TAutoConsoleVariable<float> CVarHeadSmoothUpFast(TEXT("ce.Camera.HeadSmoothUpFast"), 0.12f,
		TEXT("Seconds the first-person eye takes to follow a big change of the head's height (sneaking, standing up): the slow filter is for the gait's bob only."));
	TAutoConsoleVariable<float> CVarHeadSmoothFurniture(TEXT("ce.Camera.HeadSmoothFurniture"), 0.04f,
		TEXT("First person: seconds the camera takes to follow the head while getting into, using or leaving furniture (no gait to filter)."));
	TAutoConsoleVariable<float> CVarFirstPersonBack(TEXT("ce.Player.FirstPersonBodyBack"), 0.f,
		TEXT("In first person your own body is drawn this many cm behind where it stands, so the eyes are in front of the neck."));
	TAutoConsoleVariable<bool> CVarLeftHandIK(TEXT("ce.Anim.LeftHandIK"), true, TEXT("The left hand is put on a held gun's grip (its WeaponIKTargetL) while the graph's hand IK is on."));
	TAutoConsoleVariable<bool> CVarLeftHandIKLog(TEXT("ce.Anim.LeftHandIKLog"), false, TEXT("Logs the left hand going onto and off a gun's grip."));
	TAutoConsoleVariable<bool> CVarLogClipPaths(TEXT("ce.Anim.LogClipPaths"), false, TEXT("Logs where each body behaviour clip is found (its folder) as it first loads."));
	TAutoConsoleVariable<float> CVarThirdPerson(TEXT("ce.Debug.ThirdPerson"), 0.f,
		TEXT("Camera this many cm behind the character (0 = first person), turned by ce.Debug.ThirdPersonYaw degrees round it."));
	TAutoConsoleVariable<float> CVarThirdPersonHeight(TEXT("ce.Debug.ThirdPersonHeight"), 30.f, TEXT("Cm above the character's origin (its middle) the debug third-person camera looks at (about 100 for the face)."));
	TAutoConsoleVariable<float> CVarThirdPersonYaw(TEXT("ce.Debug.ThirdPersonYaw"), 180.f, TEXT("Where the debug third-person camera sits round the character (0 = in front, looking at its face; 180 = behind it)."));
	TAutoConsoleVariable<FString> CVarTraceActor(TEXT("ce.Debug.TraceActor"), TEXT(""),
		TEXT("Diagnostics: log, every frame, where NPCs whose base editor ID contains this text are, how they move and where their body is drawn."));
	TAutoConsoleVariable<float> CVarPushShare(TEXT("ce.Physics.PushShare"), 0.6f,
		TEXT("How much of the character's speed a pushed body is brought up to (before the force limit)."));
}

namespace
{
	// Game units are 1/70 m (1.4286 cm). Player: ~128 units tall, eyes ~120 units up.
	constexpr float CapsuleRadius = 34.f;
	constexpr float CapsuleHalfHeight = 91.f;
	constexpr float EyesAboveFeet = 170.f;
	// Until the game's movement types are read (LoadMovementSpeeds): Player_Default_MT's run and sprint (373 and 500
	// units/s) and NPC_Sneaking's run (205), the speeds the run and sneak clips travel at.
	constexpr float WalkSpeed = 533.f;   // the game's default run
	constexpr float SprintSpeed = 714.f;
	constexpr float SneakSpeed = 293.f;  // the game's sneaking run
	constexpr float FlySpeed = 900.f;
	constexpr float FlySprintSpeed = 2400.f;
	// Swimming: slower than walking (how deep one floats and when one swims: CESwim).
	constexpr float SwimSpeed = 260.f;
	constexpr float SwimSprintSpeed = 400.f;

	/** A movement type (MOVT): its graph variable (iState_<MNAM>) and forward walk / run / sprint speeds, cm/s. */
	struct FCEMoveType
	{
		FName StateVariable;
		FString EditorId;
		float Walk = 0.f, Run = 0.f, Sprint = 0.f;
	};

	/** Every movement type in the load order (the winning records), read once per game data. */
	const TArray<FCEMoveType>& MovementTypes(const FCEGameData& Data)
	{
		static const FCEGameData* ReadFor = nullptr;
		static TArray<FCEMoveType> Types;
		if (ReadFor == &Data) return Types;
		ReadFor = &Data;
		Types.Reset();
		const uint32 MOVT = CEData::MakeTag("MOVT");
		for (const FFormKey& Key : Data.GetDatabase().GetFormsOfType(MOVT))
		{
			FRecordData R;
			FString Error;
			if (!Data.GetDatabase().Read(Key, R, Error)) continue;
			const FString Name = R.GetString(CEData::MakeTag("MNAM"));
			const FString EditorId = R.GetString(CEData::MakeTag("EDID"));
			if (Name.IsEmpty()) continue;
			FCEMoveType& T = Types.AddDefaulted_GetRef();
			T.StateVariable = FName(*(TEXT("iState_") + Name));
			T.EditorId = EditorId;
			float V = 0.f;
			// SPED: left, right, forward, back, each standing / walk / run / sprint (game units a second).
			if (R.Read(CEData::MakeTag("SPED"), 9 * 4, V)) T.Walk = float(V * CEWorld::UnitsToCm);
			if (R.Read(CEData::MakeTag("SPED"), 10 * 4, V)) T.Run = float(V * CEWorld::UnitsToCm);
			if (R.Read(CEData::MakeTag("SPED"), 11 * 4, V)) T.Sprint = float(V * CEWorld::UnitsToCm);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Movement types: %d"), Types.Num());
		return Types;
	}
}

ACECharacter::ACECharacter(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer.SetDefaultSubobjectClass<UCECharacterMovement>(ACharacter::CharacterMovementComponentName))
{
	GetCapsuleComponent()->InitCapsuleSize(CapsuleRadius, CapsuleHalfHeight);
	BaseEyeHeight = EyesAboveFeet - CapsuleHalfHeight;
	bUseControllerRotationYaw = true;

	UCharacterMovementComponent* Move = GetCharacterMovement();
	Move->MaxWalkSpeed = WalkSpeed;
	Move->MaxFlySpeed = FlySpeed;
	Move->BrakingDecelerationFlying = 4000.f;
	Move->MaxStepHeight = 45.f;  // stairs and door sills
	Move->SetWalkableFloorAngle(50.f);
	Move->JumpZVelocity = 480.f;
	Move->AirControl = 0.3f;
	Move->MaxSwimSpeed = SwimSpeed;
	CastChecked<UCECharacterMovement>(Move)->SetFloatImmersion(CESwim::PersonFloat);
	Move->GetNavAgentPropertiesRef().bCanSwim = true;
	Move->BrakingDecelerationSwimming = 150.f; // low, or it cancels the buoyancy when no key is held
	// Sneaking is Unreal's crouch (replicated, predicted) with the capsule left as it is: the graph's sneak pose
	// lowers the body (and the eye, which follows the head).
	Move->GetNavAgentPropertiesRef().bCanCrouch = true;
	Move->SetCrouchedHalfHeight(CapsuleHalfHeight);
	Move->MaxWalkSpeedCrouched = SneakBaseCm = SneakSpeed;
	CrouchedEyeHeight = BaseEyeHeight;
	Grab = CreateDefaultSubobject<UCEGrabComponent>(TEXT("Grab"));
}

void ACECharacter::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ACECharacter, bNoClip);
	DOREPLIFETIME(ACECharacter, AnimFlavor);
	DOREPLIFETIME(ACECharacter, BoneAdjustments);
	DOREPLIFETIME(ACECharacter, FaceExpression);
	DOREPLIFETIME(ACECharacter, WeaponEdit);
	DOREPLIFETIME(ACECharacter, SpeedMultValue);
	DOREPLIFETIME(ACECharacter, Dismembered);
	DOREPLIFETIME_CONDITION(ACECharacter, ItemNames, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(ACECharacter, ReadNotes, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(ACECharacter, MarkedNotes, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(ACECharacter, Favorites, COND_OwnerOnly);
	DOREPLIFETIME(ACECharacter, bLurking);
	DOREPLIFETIME(ACECharacter, bPipboyHidden);
	DOREPLIFETIME(ACECharacter, bPipboyLight);
	DOREPLIFETIME(ACECharacter, StealthState);
	DOREPLIFETIME(ACECharacter, SpottedBy);
	DOREPLIFETIME_CONDITION(ACECharacter, bInConversation, COND_OwnerOnly);
	DOREPLIFETIME(ACECharacter, HeelScriptHeight);
	DOREPLIFETIME_CONDITION(ACECharacter, LoadedRounds, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(ACECharacter, LoadedWeapon, COND_OwnerOnly);
	DOREPLIFETIME(ACECharacter, bReloading);
	DOREPLIFETIME(ACECharacter, bAiming);
	DOREPLIFETIME(ACECharacter, bAimIsSights);
	DOREPLIFETIME(ACECharacter, NafPart);
	DOREPLIFETIME(ACECharacter, bHeelStopped);
	DOREPLIFETIME(ACECharacter, Appearance);
	DOREPLIFETIME(ACECharacter, Special);
	DOREPLIFETIME_CONDITION(ACECharacter, Progression, COND_OwnerOnly);
	DOREPLIFETIME(ACECharacter, IdleEditorId);
	DOREPLIFETIME(ACECharacter, IdleSerial);
	DOREPLIFETIME(ACECharacter, FurnitureBase);
	DOREPLIFETIME(ACECharacter, ActorBase);
	DOREPLIFETIME(ACECharacter, ListLevel);
	DOREPLIFETIME(ACECharacter, NpcLevel);
	DOREPLIFETIME(ACECharacter, ActorReference);
	DOREPLIFETIME(ACECharacter, FurnitureMarker);
	DOREPLIFETIME(ACECharacter, FurnitureMarkerIndex);
	DOREPLIFETIME(ACECharacter, FurnitureSerial);
	DOREPLIFETIME(ACECharacter, FurnitureInUse);
	DOREPLIFETIME_CONDITION(ACECharacter, CorpsePose, COND_InitialOnly);
	DOREPLIFETIME(ACECharacter, HostRagdoll);
	DOREPLIFETIME(ACECharacter, ScriptGraphVariables);
	DOREPLIFETIME(ACECharacter, bKnockedState);
	DOREPLIFETIME(ACECharacter, PlayingShaders);
	DOREPLIFETIME(ACECharacter, PlayingArt);
	DOREPLIFETIME_CONDITION(ACECharacter, Inventory, COND_OwnerOnly);
	DOREPLIFETIME(ACECharacter, EquippedWeapon);
	DOREPLIFETIME(ACECharacter, WeaponMods);
	DOREPLIFETIME(ACECharacter, WeaponModsFor);
	DOREPLIFETIME(ACECharacter, CraftedMods);
	DOREPLIFETIME(ACECharacter, ScriptItemMods);
	DOREPLIFETIME(ACECharacter, ScriptPlayerId);
	DOREPLIFETIME(ACECharacter, ScriptScale);
	DOREPLIFETIME(ACECharacter, ScriptAlpha);
	DOREPLIFETIME(ACECharacter, bScriptInvisible);
	DOREPLIFETIME(ACECharacter, ScriptKeywordsAdded);
	DOREPLIFETIME(ACECharacter, ScriptKeywordsRemoved);
	DOREPLIFETIME(ACECharacter, Rads);
	DOREPLIFETIME(ACECharacter, bWeaponDrawn);
	DOREPLIFETIME(ACECharacter, Health);
	DOREPLIFETIME(ACECharacter, HealthMax);
	DOREPLIFETIME(ACECharacter, bDead);
	DOREPLIFETIME(ACECharacter, bBleedingOut);
	DOREPLIFETIME(ACECharacter, bOnFire);
}

void ACECharacter::SetupPlayerInputComponent(UInputComponent* PlayerInput)
{
	Super::SetupPlayerInputComponent(PlayerInput);
	// Fixed bindings for now (no rebinding UI yet): WASD move, mouse look, E activate, Space jump, Shift sprint;
	// in no-clip Space/E rise and C/Q sink. Movement keys are read every frame in Tick (keyboard keys
	// can't be axis bindings).
	PlayerInput->BindAxisKey(EKeys::MouseX, this, &ACECharacter::Turn);
	PlayerInput->BindAxisKey(EKeys::MouseY, this, &ACECharacter::LookUp);
	PlayerInput->BindKey(EKeys::SpaceBar, IE_Pressed, this, &ACECharacter::JumpOrRise);
	PlayerInput->BindKey(EKeys::SpaceBar, IE_Released, this, &ACECharacter::StopJumping2);
	PlayerInput->BindKey(EKeys::E, IE_Pressed, this, &ACECharacter::Activate);
	PlayerInput->BindKey(EKeys::E, IE_Released, this, &ACECharacter::ActivateReleased);
	PlayerInput->BindKey(EKeys::LeftMouseButton, IE_Pressed, this, &ACECharacter::AttackPressed);
	PlayerInput->BindKey(EKeys::LeftMouseButton, IE_Released, this, &ACECharacter::AttackReleased);
	PlayerInput->BindKey(EKeys::R, IE_Pressed, this, &ACECharacter::ReloadPressed);
	PlayerInput->BindKey(EKeys::R, IE_Released, this, &ACECharacter::ReloadReleased);
	PlayerInput->BindKey(EKeys::RightMouseButton, IE_Pressed, this, &ACECharacter::AimPressed);
	PlayerInput->BindKey(EKeys::RightMouseButton, IE_Released, this, &ACECharacter::AimReleased);
	PlayerInput->BindKey(EKeys::LeftShift, IE_Pressed, this, &ACECharacter::SprintPressed);
	PlayerInput->BindKey(EKeys::LeftShift, IE_Released, this, &ACECharacter::SprintReleased);
	PlayerInput->BindKey(EKeys::LeftControl, IE_Pressed, this, &ACECharacter::SneakPressed);
	PlayerInput->BindKey(EKeys::T, IE_Pressed, this, &ACECharacter::WaitPressed);
	PlayerInput->BindKey(EKeys::MouseScrollUp, IE_Pressed, this, &ACECharacter::ScopeZoomIn);
	PlayerInput->BindKey(EKeys::MouseScrollDown, IE_Pressed, this, &ACECharacter::ScopeZoomOut);
}

void ACECharacter::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	TickLipMovement(DeltaSeconds);
	// Without a physics asset a body's bounds are its mesh's where the actor stands, whatever the pose; furniture
	// clips can carry the body metres from its marker (the Kellogg memory's agent and Kellogg walk up to the pod
	// from theirs, 3 m down the hall): culled with their marker out of view, they vanished mid-scene. In furniture
	// the bounds take in that much round it.
	if (const float WantedBounds = IsUsingFurniture() ? 8.f : 1.f; WantedBounds != AppliedBoundsScale || WantedBounds != 1.f)
	{
		// Every skinned part: the body's, and the head's and worn ones built apart from them (Kellogg's head was
		// culled); parts rebuilt while seated get it too (only those in furniture look each frame).
		AppliedBoundsScale = WantedBounds;
		TInlineComponentArray<USkinnedMeshComponent*> Skinned(this);
		for (USkinnedMeshComponent* Part : Skinned) if (Part && Part->BoundsScale != WantedBounds) Part->SetBoundsScale(WantedBounds);
	}
	if (HasAuthority()) SyncRagdollPose(DeltaSeconds);
	else FollowHostRagdoll(DeltaSeconds);
	TickHitFlinches();
	if (HasAuthority()) SyncScriptItemMods();
	if (HasAuthority())
	{
		const ACEPlayerController* PC = Cast<ACEPlayerController>(GetController());
		const uint32 Id = PC ? PC->ScriptPlayerId : 0;
		if (PC && ScriptPlayerId != Id) ScriptPlayerId = Id;
	}
	else if (IsLocallyControlled())
	{
		// (Screen effects on this player's view: theirs, not the host's.)
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->SetViewingPlayer(GetScriptReference());
	}
	if (HasAuthority() && GetWorld()->GetTimeSeconds() >= NextScriptKeywordSync)
	{
		NextScriptKeywordSync = GetWorld()->GetTimeSeconds() + 0.5;
		SyncScriptKeywords();
		SyncScriptLooks();
		SyncScriptRace();
	}
	ApplyAlphaHidden();
	// A player's own base perks, once the game data can be read.
	if (!Progression.bSeeded && HasAuthority() && !IsNpc()) SeedProgression();
	if (HasAuthority() && !IsNpc() && GetWorld()->GetTimeSeconds() >= NextCrimeTick)
	{
		NextCrimeTick = GetWorld()->GetTimeSeconds() + 2.0;
		TickCrime();
	}
	if (HasAuthority() && !IsNpc())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		bInConversation = Scripts && Scripts->IsPlayerInConversation();
	}
	if (HasAuthority() && HeelSettings.IsValid() && HeelSettings->bInstalled)
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FCEHeelOverride* Heel = Scripts ? Scripts->FindHeelOverride(ScriptLookReference()) : nullptr;
		HeelScriptHeight = Heel ? Heel->Height : -1.f;
		bHeelStopped = Heel && Heel->bStopped;
	}
	// Skeletal adjustments scripts made for this actor (SAF), when they change.
	if (HasAuthority())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FCESafActor* Saf = Scripts ? Scripts->FindSafActor(ScriptLookReference()) : nullptr;
		const int32 Revision = Saf ? Saf->Revision : 0;
		if (Revision != BoneAdjustmentRevision)
		{
			BoneAdjustmentRevision = Revision;
			BoneAdjustments.Reset();
			if (Saf) for (const TPair<FName, FTransform3f>& Offset : Saf->BoneOffsets())
			{
				BoneAdjustments.Add({ Offset.Key, Offset.Value.GetTranslation(), Offset.Value.GetRotation(), Offset.Value.GetScale3D() });
			}
			UE_LOG(LogCEWorld, Log, TEXT("Body %s: %d skeletal adjustments (%d bone offsets)"), *GetName(), Saf ? Saf->Adjustments.Num() : 0, BoneAdjustments.Num());
			ApplyBoneAdjustments();
		}
	}
	// Face expression scripts set (Mfg), when it changes.
	if (HasAuthority())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FCEFaceExpression* Face = Scripts ? Scripts->FindFaceExpression(ScriptLookReference()) : nullptr;
		const int32 Revision = Face ? Face->Revision : 0;
		if (Revision != FaceExpressionRevision)
		{
			FaceExpressionRevision = Revision;
			FaceExpression = Face ? Face->Values : TArray<uint8>();
			UE_LOG(LogCEWorld, Verbose, TEXT("Body %s: face expression, %d morphs set"), *GetName(), FaceExpression.Num());
			ApplyFaceExpression();
		}
	}
	if (HasAuthority())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const int32 Revision = Scripts ? Scripts->GetWeaponEditRevision() : 0;
		if (Revision != WeaponEditRevision || GetEquippedWeapon() != WeaponEditFor)
		{
			WeaponEditRevision = Revision;
			WeaponEditFor = GetEquippedWeapon();
			const FCEWeaponEdit* Edit = Scripts && !WeaponEditFor.IsNull() ? Scripts->FindWeaponEdit(ScriptLookReference(), WeaponEditFor) : nullptr;
			FCEWeaponEditNet Net;
			if (Edit && !Edit->IsEmpty())
			{
				Net.Weapon = WeaponEditFor;
				Net.Edit = Edit->ToBytes();
				UE_LOG(LogCEWorld, Log, TEXT("Body %s: weapon %s edited by scripts (%s keywords, %d values, %d forms, flags +%X -%X%s)"), *GetName(), *WeaponEditFor.ToString(),
					Edit->bKeywords ? *FString::FromInt(Edit->Keywords.Num()) : TEXT("its"), Edit->Stats.Num(), Edit->Forms.Num(), Edit->FlagsOn, Edit->FlagsOff,
					Edit->bDamageTypes ? TEXT(", damage types") : TEXT(""));
			}
			WeaponEdit = Net;
		}
	}
	UpdateWater();
	UpdateSnow(DeltaSeconds);
	UpdateConsciousLoop();
	if (bDead && DeathFall >= 0.f) DeathFall = FMath::Min(1.f, DeathFall + DeltaSeconds / 0.7f);
	if (bKnockedDown || bGettingUp) TickKnockdown(DeltaSeconds);
	if (PoseWatch > 0.f) TickPoseWatch(DeltaSeconds);
	PushBodies(DeltaSeconds);
	UpdateBody();
	UpdateWeapon();
	UpdateCarriedLights();
	UpdatePipboy();
	if (PlayingShaders.Num() || ShaderOverlay) TickEffectShader();
	if (HasAuthority() && PlayingArt.Num())
	{
		const float Now = float(GetWorld()->GetTimeSeconds());
		if (PlayingArt.RemoveAll([Now](const FCEPlayingArt& P) { return P.EndTime >= 0.f && P.EndTime <= Now; }) > 0) ShowPlayingArt(false);
	}
	if (HasAuthority() && !IsNpc()) TickStealth(GetWorld()->GetTimeSeconds());
	UpdateCloak();
	// Out of sneaking to use furniture or while dead (the owner's wish travels with its moves).
	if (IsLocallyControlled() && GetCharacterMovement()->bWantsToCrouch && (IsUsingFurniture() || bDead || bNoClip)) UnCrouch();
	if (Controller && IsLocallyControlled() && FurnitureState != EFurnitureState::None)
	{
		// Sitting or lying, the head turns so far and no further (the view would end up inside the body).
		FRotator View = Controller->GetControlRotation();
		const double Off = FRotator::NormalizeAxis(View.Yaw - GetActorRotation().Yaw);
		const double Limit = CVarFurnitureLookLimit.GetValueOnGameThread();
		if (FMath::Abs(Off) > Limit)
		{
			View.Yaw = GetActorRotation().Yaw + FMath::Clamp(Off, -Limit, Limit);
			Controller->SetControlRotation(View);
		}
	}
	const double Now = GetWorld()->GetTimeSeconds();
	if (HasAuthority())
	{
		if (IsNpc() && !bDead) WatchFall(Now); // (fighting or not)
		// NAF scene actors are held by their scene: no fighting or wandering off.
		if (bOnFire) TickBurning(Now);
		if (!IsNpc() && !bDead) TickRadiation();
		// A script switched its AI off (EnableAI(false)): it stands as it is.
		// (Or every character's: Debug.EnableAI(false).)
		const UCEScriptSubsystem* ScriptsAI = IsNpc() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		const bool bThinks = !NafPart.bActive && !(IsNpc() && (bScriptAIOff || (ScriptsAI && ScriptsAI->IsGlobalAIOff())));
		const bool bFighting = bThinks && TickCombat(DeltaSeconds, Now);
		// A script's PathToReference it can't finish (dead, stuck, fighting all the while): given up.
		if (ScriptPathDone && (bDead || GetWorld()->GetTimeSeconds() >= ScriptPathGivesUpAt)) EndScriptPath(false);
		if (IsNpc() && !bFighting && !bDead && bThinks) TickSandbox(DeltaSeconds);
	}
	if (Controller && IsLocallyControlled()) TickAttackInput(Now);
	if (Controller && IsLocallyControlled() && !IsNpc()) TickActionPoints(DeltaSeconds);
	if (!IsNpc() && (HasAuthority() || IsLocallyControlled()) && GetWorld()->GetTimeSeconds() >= NextEncumbranceCheck) TickEncumbrance();
	if (HasAuthority() && NpcBlockUntil >= 0.0) TickNpcBlock(GetWorld()->GetTimeSeconds());
	TickWeaponHandling(Now);
	if (Controller && IsLocallyControlled() && !bDead)
	{
		MoveForward(0.f);
		MoveRight(0.f);
		MoveUp(0.f);
	}
	if (const FString Trace = CVarTraceActor.GetValueOnGameThread(); !Trace.IsEmpty() && IsNpc() && EditorIdOf(ActorBase.ToKey()).Contains(Trace))
	{
		const UCharacterMovementComponent* Move = GetCharacterMovement();
		const FVector Root = GetMesh()->GetBoneLocation(GetMesh()->GetBoneName(0));
		UE_LOG(LogCEWorld, Log, TEXT("Trace %s: at %s yaw %.1f vel %s mode %d floor %d mesh %s root %s accel %s"), *EditorIdOf(ActorBase.ToKey()),
			*GetActorLocation().ToString(), GetActorRotation().Yaw, *GetVelocity().ToString(), int32(Move->MovementMode),
			Move->CurrentFloor.bBlockingHit ? 1 : 0, *GetMesh()->GetRelativeLocation().ToString(), *Root.ToString(), *Move->GetCurrentAcceleration().ToString());
	}
}

bool ACECharacter::ScriptBlocks(uint32 Control) const
{
	// In a NAF scene the scene moves the body: no walking, fighting or using things until it ends.
	if (NafPart.bActive && (Control & (FCEInputDisabled::Movement | FCEInputDisabled::Fighting | FCEInputDisabled::Activate))) return true;
	const ACEPlayerController* PC = Cast<ACEPlayerController>(Controller);
	return PC && (PC->GetScriptInputDisabled() & Control) != 0;
}

void ACECharacter::Turn(float Value)
{
	if (bVanity)
	{
		// The mouse swings the vanity camera round the player, not the player.
		VanityYaw = FMath::UnwindDegrees(VanityYaw + Value * FCESettings::Get().MouseSensitivity);
		return;
	}
	if (IsSceneCamera())
	{
		SceneCamYaw = FMath::UnwindDegrees(SceneCamYaw + Value * FCESettings::Get().MouseSensitivity);
		return;
	}
	if (ScriptBlocks(FCEInputDisabled::Looking)) return;
	if (IsThirdPersonOrbit())
	{
		ThirdOrbitYaw = FMath::UnwindDegrees(ThirdOrbitYaw + Value * FCESettings::Get().MouseSensitivity);
		return;
	}
	AddControllerYawInput(Value * FCESettings::Get().MouseSensitivity);
}

bool ACECharacter::IsThirdPersonOrbit() const
{
	return bThirdPerson && IsLocallyControlled() && Controller && !bWeaponDrawn && !bPortrait && !bVanity && !NafPart.bActive && !bDead
		&& FurnitureState == EFurnitureState::None && GetCharacterMovement() && GetCharacterMovement()->GetCurrentAcceleration().IsNearlyZero()
		&& GetVelocity().Size2D() < 20.0;
}

void ACECharacter::FoldThirdOrbit(float Alpha)
{
	if (ThirdOrbitYaw == 0.f || !Controller) return;
	const float Step = FMath::Abs(ThirdOrbitYaw) < 0.5f ? ThirdOrbitYaw : ThirdOrbitYaw * FMath::Clamp(Alpha, 0.f, 1.f);
	FRotator Control = Controller->GetControlRotation();
	Control.Yaw = FMath::UnwindDegrees(Control.Yaw + Step);
	Controller->SetControlRotation(Control);
	ThirdOrbitYaw -= Step;
}

void ACECharacter::LookUp(float Value)
{
	const FCESettings& Settings = FCESettings::Get();
	if (bVanity)
	{
		VanityPitch = FMath::Clamp(VanityPitch + (Settings.bInvertY ? -Value : Value) * Settings.MouseSensitivity, -70.f, 60.f);
		return;
	}
	if (IsSceneCamera())
	{
		SceneCamPitch = FMath::Clamp(SceneCamPitch + (Settings.bInvertY ? Value : -Value) * Settings.MouseSensitivity, -80.f, 80.f);
		return;
	}
	if (ScriptBlocks(FCEInputDisabled::Looking)) return;
	AddControllerPitchInput((Settings.bInvertY ? Value : -Value) * Settings.MouseSensitivity);
}

void ACECharacter::ToggleVanityCamera()
{
	if (!IsLocallyControlled() || bPortrait) return;
	bVanity = !bVanity;
	if (bVanity)
	{
		// Starts in front of the player, a little above, looking back at them.
		VanityYaw = 180.f;
		VanityPitch = -10.f;
		VanityShown = 0.f;
	}
}

void ACECharacter::ZoomVanityCamera(float WheelDelta)
{
	VanityDistance = FMath::Clamp(VanityDistance - WheelDelta * 30.f, 80.f, 600.f);
}

bool ACECharacter::IsOutsideView() const
{
	return CVarThirdPerson.GetValueOnGameThread() > 0.f || ((bVanity || bThirdPerson) && IsLocallyControlled());
}

void ACECharacter::ScopeZoomIn() { WheelZoom(1.f); }
void ACECharacter::ScopeZoomOut() { WheelZoom(-1.f); }

void ACECharacter::WheelZoom(float Notches)
{
	if (!IsLocallyControlled() || bPortrait || bVanity || IsSceneCamera()) return;
	// On a scope the wheel steps its zoom (Scroll Zoom); otherwise it moves the camera.
	if (bScopeAimed && DrawnZoom.FovMult > 1.f)
	{
		StepScopeZoom(Notches);
		return;
	}
	if (ScriptBlocks(FCEInputDisabled::CamSwitch)) return;
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	const float Step = FMath::Max(0.005f, Data ? Data->GetGameIniFloat(TEXT("camera.fmousewheelzoomincrement"), 0.075f) : 0.075f);
	if (!bThirdPerson)
	{
		// Back from first person: third person, coming out from the head to the zoom last used.
		if (Notches < 0.f)
		{
			ThirdZoom = FMath::Max(ThirdZoom, 2.f * Step);
			SetThirdPerson(true, TEXT("wheel"));
		}
		return;
	}
	ThirdZoom = FMath::Clamp(ThirdZoom - Notches * Step, 0.f, 1.f);
	// All the way in: first person.
	if (ThirdZoom <= 0.f) SetThirdPerson(false, TEXT("wheel"));
}

void ACECharacter::SetThirdPerson(bool bThird, const TCHAR* Why)
{
	if (bThird == bThirdPerson || !IsLocallyControlled()) return;
	if (!bThird) FoldThirdOrbit(1.f); // first person looks where the camera did
	bThirdPerson = bThird;
	if (bThird)
	{
		ThirdZoom = FMath::Max(ThirdZoom, 0.15f);
		ThirdZoomShown = 0.f; // eases out from the head
		ThirdRoom = -1.f;
		ThirdAim = 0.f;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Camera: %s person (%s)"), bThird ? TEXT("third") : TEXT("first"), Why);
	if (bThird)
	{
		const UCEScriptSubsystem* Settings = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		if (const TSharedPtr<const FCEGameData> Data = Settings ? Settings->GameData() : nullptr)
		{
			auto G = [&Data](const TCHAR* Key, float Default) { return Data->GetGameIniFloat(FString(TEXT("camera.")) + Key, Default); };
			UE_LOG(LogCEWorld, Log, TEXT("Camera: over the shoulder %.0f/%.0f, combat %.0f/%.0f +%.0f, melee %.0f/%.0f +%.0f, zoom %.0f..%.0f, aim %.0f fov %.0f"),
				G(TEXT("fovershoulderposx"), 0.f), G(TEXT("fovershoulderposz"), 0.f), G(TEXT("fovershouldercombatposx"), 0.f), G(TEXT("fovershouldercombatposz"), 0.f),
				G(TEXT("fovershouldercombataddy"), 0.f), G(TEXT("fovershouldermeleecombatposx"), 0.f), G(TEXT("fovershouldermeleecombatposz"), 0.f),
				G(TEXT("fovershouldermeleecombataddy"), 0.f), G(TEXT("fvanitymodemindist"), 0.f), G(TEXT("fvanitymodemaxdist"), 150.f),
				G(TEXT("f3rdpersonaimdist"), 30.f), G(TEXT("f3rdpersonaimfov"), 50.f));
		}
	}
	// The host's view is the scripts' (Game.GetCameraState, OnPlayerCameraState).
	if (HasAuthority())
	{
		if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
		{
			Scripts->NotifyCameraState(bThird ? 0 : 8, bThird ? 8 : 0);
		}
	}
}

void ACECharacter::ThirdPersonView(float DeltaTime, FMinimalViewInfo& OutResult)
{
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	// The game's [Camera] settings (defaults: the game's own when no ini names them).
	auto Ini = [&Data](const TCHAR* Key, float Default) { return Data ? Data->GetGameIniFloat(FString(TEXT("camera.")) + Key, Default) : Default; };
	// The weapon's kind (a gun: the Combat offsets; else MeleeCombat), read when it changes.
	if (GetEquippedWeapon() != ThirdWeaponRead)
	{
		ThirdWeaponRead = GetEquippedWeapon();
		FItemRecordInfo Weapon;
		bThirdGun = Data && !ThirdWeaponRead.IsNull() && CEWorld::ReadItem(*Data, ThirdWeaponRead, Weapon) && Weapon.Animation == EWeaponAnimation::Gun;
	}
	// Where it sits (game units: right, forward, up), by what's in hand.
	FVector Want(Ini(TEXT("fovershoulderposx"), 0.f), 0.f, Ini(TEXT("fovershoulderposz"), 0.f));
	if (bWeaponDrawn)
	{
		const FString Kind = bThirdGun ? TEXT("fovershouldercombat") : TEXT("fovershouldermeleecombat");
		Want = FVector(Ini(*(Kind + TEXT("posx")), 0.f), Ini(*(Kind + TEXT("addy")), 0.f), Ini(*(Kind + TEXT("posz")), 0.f));
	}
	const float Dolly = FMath::Max(0.1f, Ini(TEXT("fshoulderdollyspeed"), 3.f));
	ThirdOffsetShown = DeltaTime > 0.f ? FMath::VInterpTo(ThirdOffsetShown, Want, DeltaTime, Dolly) : Want;
	// The wheel's zoom, eased, and the sights' distance and field of view.
	const float ZoomSpeed = FMath::Max(0.1f, Ini(TEXT("fmousewheelzoomspeed"), 3.f));
	ThirdZoomShown = ThirdZoomShown < 0.f || DeltaTime <= 0.f ? ThirdZoom : FMath::FInterpTo(ThirdZoomShown, ThirdZoom, DeltaTime, ZoomSpeed);
	const bool bSights = bAiming && bAimIsSights && bWeaponDrawn && bThirdGun && !bReloading;
	const float AimSeconds = FMath::Max(0.02f, Ini(TEXT("f3rdpersonaimfovanimatesec"), 0.15f));
	ThirdAim = FMath::FInterpConstantTo(ThirdAim, bSights ? 1.f : 0.f, DeltaTime, 1.f / AimSeconds);
	const float MinDist = Ini(TEXT("fvanitymodemindist"), 0.f);
	const float MaxDist = FMath::Max(MinDist, Ini(TEXT("fvanitymodemaxdist"), 150.f));
	// Moving, or a weapon out: the body comes round to the camera's heading (quickly, the camera staying put).
	if (!IsThirdPersonOrbit()) FoldThirdOrbit(DeltaTime > 0.f ? FMath::Min(1.f, DeltaTime * 8.f) : 1.f);
	FRotator View = GetControlRotation();
	View.Yaw += ThirdOrbitYaw;
	// Looking down: further out (up to fPitchZoomOutMaxDist straight down).
	const float PitchDown = FMath::Clamp(-float(FRotator::NormalizeAxis(View.Pitch)) / 90.f, 0.f, 1.f);
	float Back = FMath::Lerp(MinDist, MaxDist, ThirdZoomShown) + Ini(TEXT("fpitchzoomoutmaxdist"), 100.f) * PitchDown * ThirdZoomShown;
	Back = FMath::Lerp(Back, Ini(TEXT("f3rdpersonaimdist"), 30.f), FMath::SmoothStep(0.f, 1.f, ThirdAim));
	// The pivot: the skeleton's camera target (CamTarget), else the head's height over the middle.
	static const FName PivotBone(TEXT("CamTarget"));
	FVector Pivot = GetActorLocation() + FVector(0.0, 0.0, BaseEyeHeight);
	const USkeletalMeshComponent* Body = GetMesh();
	if (const int32 Bone = Body && Body->GetSkeletalMeshAsset() ? Body->GetBoneIndex(PivotBone) : INDEX_NONE; Bone != INDEX_NONE)
	{
		Pivot = Body->GetBoneLocation(PivotBone);
		if (!bThirdPivotLogged)
		{
			bThirdPivotLogged = true;
			const FVector Rel = GetActorTransform().InverseTransformPosition(Pivot);
			UE_LOG(LogCEWorld, Log, TEXT("Camera: third-person pivot CamTarget at %.0f %.0f %.0f cm from the middle (eye height %.0f)"), Rel.X, Rel.Y, Rel.Z, BaseEyeHeight);
		}
	}
	const double U = CEWorld::UnitsToCm;
	const FRotationMatrix Axes(View);
	const FVector Right = Axes.GetUnitAxis(EAxis::Y), Forward = Axes.GetUnitAxis(EAxis::X), Up = Axes.GetUnitAxis(EAxis::Z);
	const FVector Shoulder = Pivot + (Right * ThirdOffsetShown.X + Up * ThirdOffsetShown.Z) * U;
	const FVector Wanted = Shoulder + Forward * (ThirdOffsetShown.Y - Back) * U;
	// Walls in the way bring it in (eased back out).
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEThirdPersonCamera), false, this);
	FHitResult Hit;
	const double Full = FVector::Dist(Pivot, Wanted);
	double Room = Full;
	if (Full > 1.0 && GetWorld()->SweepSingleByChannel(Hit, Pivot, Wanted, FQuat::Identity, ECC_Camera, FCollisionShape::MakeSphere(10.f), Params))
	{
		Room = FMath::Max(0.0, Hit.Distance - 2.0);
	}
	ThirdRoom = ThirdRoom < 0.f || Room < ThirdRoom || DeltaTime <= 0.f ? float(Room) : FMath::FInterpTo(ThirdRoom, float(Room), DeltaTime, 4.f);
	OutResult.Location = Full > 1.0 ? Pivot + (Wanted - Pivot) / Full * FMath::Min(double(ThirdRoom), Full) : Wanted;
	OutResult.Rotation = View;
	// The sights' field of view (a 4:3 screen's, widened as the world's is).
	if (ThirdAim > 0.f)
	{
		double Aspect = 16.0 / 9.0;
		if (const APlayerController* PC = Cast<APlayerController>(GetController()))
		{
			int32 X = 0, Y = 0;
			PC->GetViewportSize(X, Y);
			if (X > 0 && Y > 0) Aspect = double(X) / double(Y);
		}
		OutResult.FOV = FMath::Lerp(OutResult.FOV, WidenedFov(Ini(TEXT("f3rdpersonaimfov"), 50.f), Aspect), FMath::SmoothStep(0.f, 1.f, ThirdAim));
	}
}

void ACECharacter::StepScopeZoom(float Direction)
{
	// Only a scope (magnifying at least fMinFovMult) on the sights, and not one a listed mod rules out.
	if (!IsLocallyControlled() || DrawnZoom.FovMult <= 1.f) return;
	if (Direction != 0.f && !bScopeAimed) return;
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	if (!Data || !Data->HasF4sePlugin(TEXT("ScrollZoom.dll"))) return;
	const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("ScrollZoom.ini"));
	auto Num = [&Ini](const TCHAR* Key, float Default) { const FString* V = Ini.Find(FString(TEXT("general.")) + Key); return V && !V->IsEmpty() ? FCString::Atof(**V) : Default; };
	const float Max = DrawnZoom.FovMult;
	if (Max < Num(TEXT("fminfovmult"), 3.f)) return;
	if (const FString* Excluded = Ini.Find(TEXT("general.sexcludedomods")))
	{
		TArray<FString> Parts;
		Excluded->ParseIntoArray(Parts, TEXT(","));
		const TArray<FFormKey> Mods = GetAttachedWeaponMods();
		for (const FString& Part : Parts)
		{
			FString Plugin, Id;
			if (!Part.TrimStartAndEnd().Split(TEXT(":"), &Plugin, &Id)) continue;
			if (Mods.Contains(FFormKey(FName(*Plugin), uint32(FCString::Strtoui64(*Id, nullptr, 16)) & 0xFFFFFF))) return;
		}
	}
	const float Min = FMath::Max(1.f, Max * FMath::Clamp(Num(TEXT("fminzoomratio"), 0.5f), 0.f, 1.f));
	if (Direction == 0.f)
	{
		const int32 Start = int32(Num(TEXT("istartzoom"), 1.f));
		ScopeMagnification = Start <= 0 ? Min : Start >= 2 ? Max : 0.5f * (Min + Max);
		return;
	}
	const float Now = ScopeMagnification > 1.f ? ScopeMagnification : Max;
	ScopeMagnification = FMath::Clamp(Now + Direction * Num(TEXT("fstepsize"), 0.5f), Min, Max);
}

void ACECharacter::CalcCamera(float DeltaTime, FMinimalViewInfo& OutResult)
{
	CalcCameraView(DeltaTime, OutResult);
	// Camera art follows the view.
	const FTransform View(OutResult.Rotation, OutResult.Location);
	for (int32 i = 0; i < CameraArtComponents.Num(); ++i)
	{
		if (!CameraArtComponents[i] || !CameraArtOffsets.IsValidIndex(i)) continue;
		CameraArtComponents[i]->SetWorldTransform(CameraArtTurns[i] ? CameraArtOffsets[i] * View : FTransform(OutResult.Location));
	}
}

void ACECharacter::CalcCameraView(float DeltaTime, FMinimalViewInfo& OutResult)
{
	Super::CalcCamera(DeltaTime, OutResult);
	// The view's shape: the game's fields of view are a 4:3 screen's, wider screens see more at the sides.
	double Aspect = 16.0 / 9.0;
	if (const APlayerController* PC = Cast<APlayerController>(GetController()))
	{
		int32 X = 0, Y = 0;
		PC->GetViewportSize(X, Y);
		if (X > 0 && Y > 0) Aspect = double(X) / double(Y);
	}
	const UCEScriptSubsystem* FovScripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> FovData = FovScripts ? FovScripts->GameData() : nullptr;
	// The settings' choice, or the game's own (fDefaultWorldFOV); character creation's portrait sets its own below.
	OutResult.FOV = FCESettings::Get().FieldOfView > 0.f ? FCESettings::Get().FieldOfView
		: WidenedFov(FovData ? FovData->GetGameIniFloat(TEXT("display.fdefaultworldfov"), 70.f) : 70.f, Aspect);
	{
		// Aiming down the sights (guns): the view narrows, easing in and out.
		const bool bZoom = bAiming && bWeaponDrawn && !bReloading && !IsOutsideView() && IsLocallyControlled()
			&& !EquippedWeapon.ToKey().IsNull() && bAimIsSights;
		// Onto the sights in the weapon's sighted transition time (its mods change it), eased.
		AimProgress = FMath::FInterpConstantTo(AimProgress, bZoom ? 1.f : 0.f, DeltaTime, 1.f / FMath::Max(DrawnSightedSeconds, 0.05f));
		AimZoom = FMath::SmoothStep(0.f, 1.f, AimProgress);
		// Plain sights narrow the view a little; a scope (its zoom's magnification, 4 = 4x) magnifies the world while
		// the gun in hand keeps its own field of view: down a see-through scope's tube, the lens shows the zoomed world.
		// The game's way: the weapon's zoom data (its FOV mult, 1.25 for most iron sights, 4 for a 4x scope) magnifies
		// the view, iron sights as much as scopes.
		const float Base = OutResult.FOV;
		float Aimed = Base * FMath::Clamp(CVarAimFov.GetValueOnGameThread(), 0.2f, 1.f);
		if (bZoom != bScopeAimed) ScopeMagnification = 0.f;
		if (bZoom && !bScopeAimed) StepScopeZoom(0.f); // Scroll Zoom's starting magnification
		const float Magnification = ScopeMagnification > 1.f ? ScopeMagnification : DrawnZoom.FovMult;
		if (Magnification > 0.f)
		{
			Aimed = FMath::RadiansToDegrees(2.f * FMath::Atan(FMath::Tan(FMath::DegreesToRadians(0.5f * Base)) / FMath::Max(Magnification, 1.f)));
		}
		OutResult.FOV = FMath::Lerp(Base, Aimed, AimZoom);
		// A scope (not iron sights: the game sways only scopes) drifts with the breath; held breath steadies it.
		// Iron sights too can be steadied (held breath stills their wobble).
		if (bScopeAimed && DrawnZoom.bHasScope && Magnification > 1.f) OutResult.Rotation += ScopeSway(DeltaTime) * AimZoom;
		if (!bZoom) bHoldingBreath = false;
		// The scope's parts: the lens view comes up as the sights do, and goes as they drop.
		if (bZoom != bScopeAimed)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Aim view: %s, field of view %.1f -> %.1f (zoom x%.2f)"), bZoom ? TEXT("sights") : TEXT("lowered"), Base, Aimed, DrawnZoom.FovMult);
			bScopeAimed = bZoom;
			PlayScopeSequence(bZoom ? TEXT("scopeStartAiming") : TEXT("scopeInit"));
			// The scope's own view (a night vision or recon scope's image space modifier).
			if (UCEScriptSubsystem* Scripts = IsLocallyControlled() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
			{
				Scripts->SetImageSpaceModifier(TEXT("scope"), bZoom && DrawnZoom.bHasScope ? DrawnZoom.ImageSpaceModifier : FFormKey());
			}
		}
		TickScopeParts(DeltaTime);
	}
	// A player in a NAF scene watches it from behind (as NAF's free camera starts).
	const bool bVanityView = bVanity && IsLocallyControlled() && !bPortrait;
	// Third person in play (not character creation's portrait, a NAF scene's free camera or the debug view).
	const bool bPlayThird = bThirdPerson && IsLocallyControlled() && !bPortrait && !bVanityView && !NafPart.bActive
		&& CVarThirdPerson.GetValueOnGameThread() <= 0.f;
	const float Distance = bVanityView ? VanityDistance : bPlayThird ? 1.f
		: NafPart.bActive ? FMath::Max(CVarThirdPerson.GetValueOnGameThread(), 300.f) : CVarThirdPerson.GetValueOnGameThread();
	// The own head is hidden only from the first-person view (its shadow stays): any view from outside shows it.
	ShowOwnHead(Distance > 0.f || bPortrait || bRagdoll || CVarSeeOwnHead.GetValueOnGameThread());
	// Photo Mode (FO4 Photo Mode): its free camera; the whole body seen from it.
	if (const ACEPlayerController* PhotoPC = Cast<ACEPlayerController>(GetController()); PhotoPC && PhotoPC->IsPhotoMode() && IsLocallyControlled())
	{
		ShowOwnHead(true);
		if (bFirstPersonShown) ShowFirstPerson(false);
		PhotoPC->PhotoView(OutResult);
		return;
	}
	static const FName HeadBone(TEXT("Head"));
	const bool bHeadView = Distance <= 0.f && CVarHeadCamera.GetValueOnGameThread() && GetMesh()->GetSkeletalMeshAsset() && GetMesh()->GetBoneIndex(HeadBone) != INDEX_NONE;
	if (!bHeadView && bFirstPersonShown) ShowFirstPerson(false);
	if (!bHeadView) WaterEyeLift = -1.f;
	if (bHeadView)
	{
		// The view hangs from the body's head, and the body is hidden from its owner: an unrendered mesh's bones are
		// never worked out (only its shadow draws it, and where it casts none, at first or under no shadowing light, the
		// head is at the mesh's origin and the view on the floor). The viewer's own body always works them out.
		if (GetMesh()->VisibilityBasedAnimTickOption != EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones)
		{
			GetMesh()->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
			GetMesh()->RefreshBoneTransforms();
		}
		// Position only: the head's place in the actor's (yaw-only) frame, low-pass filtered so the gait's bob and
		// sway don't reach the view; the view's rotation is the player's alone. Leans and crouches still carry it.
		const FTransform Frame(FRotator(0.0, GetActorRotation().Yaw, 0.0), GetActorLocation());
		// The head through the mesh's own space, not the world: the pose can be a frame older than the actor's
		// position, and a world-space bone would then lag behind by speed x frame time (into the neck when moving).
		const FVector Head = GetMesh()->GetRelativeTransform().TransformPosition(GetMesh()->GetSocketTransform(HeadBone, RTS_Component).GetLocation());
		const bool bViewStarts = !bHeadTracked || WaterEyeLift < 0.f;
		if (!bHeadTracked || DeltaTime <= 0.f)
		{
			SmoothedHead = Head;
			bHeadTracked = true;
		}
		else
		{
			// Smoothing filters the gait's bob and sway; in furniture the clips move the head on purpose, so follow closely.
			const bool bFurniture = FurnitureState != EFurnitureState::None;
			const float Furniture = CVarHeadSmoothFurniture.GetValueOnGameThread();
			// On the move the body's clips swing the head about (strafing changes over between run-sideways and
			// backpedal-sideways clips, the head 20 cm apart): the view follows slowly, as the game's own camera,
			// which doesn't hang from the body at all, never moves with it.
			// Eased in and out over half a second, so stopping doesn't snap the view back onto the head.
			const bool bMovingView = !bFurniture && GetVelocity().Size2D() > 50.f;
			HeadMovingBlend = bFurniture ? 0.f : FMath::FInterpConstantTo(HeadMovingBlend, bMovingView ? 1.f : 0.f, DeltaTime, 2.f);
			const float AcrossTime = bFurniture ? Furniture : FMath::Lerp(CVarHeadSmooth.GetValueOnGameThread(), CVarHeadSmoothMoving.GetValueOnGameThread(), HeadMovingBlend);
			const double Across = 1.0 - FMath::Exp(-DeltaTime / FMath::Max(0.005f, AcrossTime));
			// Up and down: the bob (a few cm) filtered slowly; a bigger change (sneaking down, standing up) followed fast.
			const float Off = float(FMath::Abs(Head.Z - SmoothedHead.Z));
			const float Big = FMath::Clamp((Off - 6.f) / 10.f, 0.f, 1.f); // (a run's bob stays under 6 cm)
			const float UpTime = FMath::Lerp(CVarHeadSmoothUp.GetValueOnGameThread(), CVarHeadSmoothUpFast.GetValueOnGameThread(), Big);
			const double Up = 1.0 - FMath::Exp(-DeltaTime / FMath::Max(0.005f, bFurniture ? Furniture : UpTime));
			SmoothedHead.X += (Head.X - SmoothedHead.X) * Across;
			SmoothedHead.Y += (Head.Y - SmoothedHead.Y) * Across;
			SmoothedHead.Z += (Head.Z - SmoothedHead.Z) * Up;
			// Never far behind: a lagging camera ends up at the back of the head, looking into the neck and body.
			const double MaxLag = FMath::Max(0.f, CVarHeadMaxLag.GetValueOnGameThread());
			const FVector Lag = SmoothedHead - Head;
			const FVector2D Flat(Lag.X, Lag.Y);
			if (HeadMovingBlend > 0.f)
			{
				// Sideways and ahead it may trail further; behind the face, no more than standing.
				const FVector2D Fwd = FVector2D(FRotator(0.0, BodyYaw, 0.0).Vector());
				const FVector2D Side(-Fwd.Y, Fwd.X);
				const double MaxSide = FMath::Lerp(MaxLag, FMath::Max(MaxLag, double(CVarHeadMaxSideMoving.GetValueOnGameThread())), double(HeadMovingBlend));
				const double MaxBehind = FMath::Lerp(MaxLag, FMath::Max(MaxLag, double(CVarHeadMaxBehindMoving.GetValueOnGameThread())), double(HeadMovingBlend));
				const double Ahead = FMath::Clamp(FVector2D::DotProduct(Flat, Fwd), -MaxBehind, MaxSide);
				const double Aside = FMath::Clamp(FVector2D::DotProduct(Flat, Side), -MaxSide, MaxSide);
				const FVector2D Clamped = Fwd * Ahead + Side * Aside;
				SmoothedHead.X = Head.X + Clamped.X;
				SmoothedHead.Y = Head.Y + Clamped.Y;
			}
			else if (Flat.Size() > MaxLag)
			{
				const FVector2D Clamped = Flat.GetSafeNormal() * MaxLag;
				SmoothedHead.X = Head.X + Clamped.X;
				SmoothedHead.Y = Head.Y + Clamped.Y;
			}
			SmoothedHead.Z = Head.Z + FMath::Clamp(Lag.Z, -MaxLag, MaxLag);
		}
		const double Down = FMath::Clamp(-OutResult.Rotation.Pitch / 90.0, 0.0, 1.0);
		// In front of the face, the way the body faces (it turns toward its travel in some stances; about this point).
		const FVector Eye = SmoothedHead + FRotator(0.0, BodyYaw, 0.0).RotateVector(FVector(CVarHeadForward.GetValueOnGameThread()
			+ CVarLookDownPush.GetValueOnGameThread() * Down, 0.0, CVarHeadUp.GetValueOnGameThread()));
		FVector EyeAt = Eye;
		if (Down > 0.0)
		{
			// Ahead of whatever stands out in front of the chest (a bust, a collar), however the body is built.
			const USkeletalMesh* BodyMesh = GetMesh()->GetSkeletalMeshAsset();
			if (FrontBonesMesh.Get() != BodyMesh)
			{
				FrontBonesMesh = BodyMesh;
				FrontBones.Reset();
				for (int32 b = 0; b < GetMesh()->GetNumBones(); ++b)
				{
					const FString Name = GetMesh()->GetBoneName(b).ToString();
					if (Name.Contains(TEXT("Breast")) || Name == TEXT("Chest") || Name == TEXT("Chest_Upper") || Name == TEXT("Neck")) FrontBones.Add(b);
				}
			}
			const FVector Forward = FRotator(0.0, BodyYaw, 0.0).Vector();
			const FTransform MeshRel = GetMesh()->GetRelativeTransform();
			double Front = -1e9;
			for (const int32 b : FrontBones)
			{
				const FVector P = MeshRel.TransformPosition(GetMesh()->GetBoneTransform(b, FTransform::Identity).GetLocation());
				Front = FMath::Max(Front, FVector::DotProduct(P - SmoothedHead, Forward));
			}
			const double Ahead = FVector::DotProduct(Eye - SmoothedHead, Forward);
			const double Want = Front + CVarChestClear.GetValueOnGameThread();
			if (FrontBones.Num() && Want > Ahead) EyeAt += Forward * (Want - Ahead) * Down;
		}
		OutResult.Location = Frame.TransformPosition(EyeAt);
		{
			// Floating, over the water: the swim pose holds the head low, and the view filled with the water's fog.
			const UCECharacterMovement* Move = CastChecked<UCECharacterMovement>(GetCharacterMovement());
			float Lift = 0.f;
			if (!bDead && Move->IsSwimming() && Move->WaterSurfaceZ.IsSet())
			{
				const double Half = GetCapsuleComponent()->GetScaledCapsuleHalfHeight(), Surface = Move->WaterSurfaceZ.GetValue();
				Lift = float(CESwim::EyeLift(Surface, OutResult.Location.Z, GetActorLocation().Z - Half, CESwim::FloatingFeet(Surface, 2.0 * Half, Move->GetFloatImmersion())));
			}
			WaterEyeLift = bViewStarts ? Lift : FMath::FInterpTo(WaterEyeLift, Lift, DeltaTime, 6.f);
			OutResult.Location.Z += WaterEyeLift;
			// Swimming, and just out of it: up a bank the body rises in steps as the swim pose lets go of the head, and the
			// view jumped with each. Eased in instead.
			EyeStepFor = Move->IsSwimming() || Move->IsClimbing() ? 1.5f : FMath::Max(0.f, EyeStepFor - DeltaTime);
			if (bViewStarts) EyeStep = 0.0;
			else
			{
				if (EyeStepFor > 0.f) EyeStep = FMath::Clamp(EyeStep - CESwim::EyeJump(OutResult.Location.Z - EyeLastZ, GetVelocity().Z * DeltaTime), -60.0, 60.0);
				EyeStep *= FMath::Exp(-DeltaTime * 8.0);
			}
			EyeLastZ = OutResult.Location.Z;
			OutResult.Location.Z += EyeStep;
			// The body its owner sees goes up with the eye, which would else look down into the open neck.
			if (USkeletalMeshComponent* Owned = OwnerBodyParts.Num() ? OwnerBodyParts[0].Get() : nullptr)
			{
				const FVector Raised = GetMesh()->GetComponentTransform().InverseTransformVector(FVector(0.0, 0.0, WaterEyeLift + EyeStep));
				if (!Owned->GetRelativeLocation().Equals(Raised, 0.01)) Owned->SetRelativeLocation(Raised);
			}
		}
		// The game's first person: its arms (and weapon) at the eye with their own field of view.
		const bool bArms = !bPortrait && !bDead && !bRagdoll && !bGettingUp && IsLocallyControlled() && FirstPersonParts.Num() > 0 && CVarFirstPersonArms.GetValueOnGameThread();
		if (bArms != bFirstPersonShown) ShowFirstPerson(bArms);
		if (bArms)
		{
			// Furniture only the first person animates (the cryopod, the Pip-Boy pickup, the Pip-Boy plug-in): the game
			// looks through the rig's Camera node as the animation moves it, the rig standing at the furniture.
			const bool bAnimatedView = (bFirstPersonPipboyGraph || (bFirstPersonFurniture && FurnitureState != EFurnitureState::None)) && CVarFirstPersonFurnitureCamera.GetValueOnGameThread();
			for (USkeletalMeshComponent* Part : OwnerBodyParts) if (Part) Part->SetVisibility(!bAnimatedView);
			if (!bAnimatedView || !ViewThroughFirstPersonCamera(OutResult)) PlaceFirstPerson(OutResult);
			OutResult.bUseFirstPersonParameters = true;
			// The arms and weapon: the game's fDefault1stPersonFOV (or the console's choice), widened as the world's is.
			const float ArmsFov = CVarFirstPersonFov.GetValueOnGameThread() > 0.f ? CVarFirstPersonFov.GetValueOnGameThread()
				: FovData ? FovData->GetGameIniFloat(TEXT("display.fdefault1stpersonfov"), 80.f) : 80.f;
			OutResult.FirstPersonFOV = WidenedFov(ArmsFov, Aspect);
			// The Pip-Boy raised: the view closes in on it (the world with it).
			PipboyZoom = FMath::FInterpConstantTo(PipboyZoom, bPipboyRaised ? 1.f : 0.f, GetWorld()->GetDeltaSeconds(), 2.5f);
			if (PipboyZoom > 0.f)
			{
				const float Wrist = WidenedFov(FMath::Clamp(CVarPipboyWristFov.GetValueOnGameThread(), 10.f, 120.f), Aspect);
				const float Ease = FMath::InterpEaseInOut(0.f, 1.f, PipboyZoom, 2.f);
				OutResult.FirstPersonFOV = FMath::Lerp(OutResult.FirstPersonFOV, Wrist, Ease);
				OutResult.FOV = FMath::Lerp(OutResult.FOV, Wrist, Ease);
			}
			OutResult.FirstPersonScale = FMath::Clamp(CVarFirstPersonScale.GetValueOnGameThread(), 0.05f, 1.f);
		}
		if (CVarPhysicsLogCamera.GetValueOnGameThread())
		{
			auto At = [&](const TCHAR* Bone) { return GetMesh()->GetBoneIndex(Bone) != INDEX_NONE ? Frame.InverseTransformPosition(GetMesh()->GetBoneLocation(Bone)) : FVector::ZeroVector; };
			// Bones near the eye (what might be seen from inside).
			FString Near;
			const FVector EyeWorld = Frame.TransformPosition(Eye);
			for (int32 b = 0; b < GetMesh()->GetNumBones(); ++b)
			{
				const FName Bone = GetMesh()->GetBoneName(b);
				const double D = FVector::Dist(GetMesh()->GetBoneLocation(Bone), EyeWorld);
				if (D < 15.0) Near += FString::Printf(TEXT(" %s=%.0f"), *Bone.ToString(), D);
			}
			if (!Near.IsEmpty()) UE_LOG(LogTemp, Log, TEXT("camera near (t %.2f):%s"), GetWorld()->GetTimeSeconds(), *Near);
			UE_LOG(LogTemp, Log, TEXT("camera world: actor %s head %s pelvis %s mesh rel %s furniture %d"), *GetActorLocation().ToCompactString(),
				*GetMesh()->GetBoneLocation(HeadBone).ToCompactString(), *GetMesh()->GetBoneLocation(TEXT("Pelvis")).ToCompactString(),
				*GetMesh()->GetRelativeLocation().ToCompactString(), int32(FurnitureState));
			UE_LOG(LogTemp, Log, TEXT("camera: head %s smoothed %s eye %s neck %s chest %s pitch %.0f body yaw %.0f actor yaw %.0f"), *Head.ToCompactString(), *SmoothedHead.ToCompactString(),
				*Eye.ToCompactString(), *At(TEXT("Neck")).ToCompactString(), *At(TEXT("Chest")).ToCompactString(), OutResult.Rotation.Pitch, BodyYaw, GetActorRotation().Yaw);
		}
	}
	if (IsLocallyControlled() && !bPortrait)
	{
		// Limp (knocked down, or dead): the view stands back from the body, round it at the player's angle, this side of
		// walls; getting up, it eases back to the eyes.
		if (bRagdoll)
		{
			const FVector Body = GetMesh()->Bounds.Origin + FVector(0.0, 0.0, 30.0);
			const FVector Back = -OutResult.Rotation.Vector();
			double Room = 260.0;
			FHitResult Hit;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(CERagdollCamera), false, this);
			if (GetWorld()->SweepSingleByChannel(Hit, Body, Body + Back * Room, FQuat::Identity, ECC_Camera, FCollisionShape::MakeSphere(12.f), Params))
			{
				Room = FMath::Max(20.0, Hit.Distance - 5.0);
			}
			const FVector Want = Body + Back * Room;
			RagdollViewAt = RagdollViewBlend <= 0.f || DeltaTime <= 0.f ? Want : FMath::VInterpTo(RagdollViewAt, Want, DeltaTime, 8.f);
			RagdollViewBlend = 1.f;
			OutResult.Location = RagdollViewAt;
			return;
		}
		if (RagdollViewBlend > 0.f)
		{
			RagdollViewBlend = FMath::Max(0.f, RagdollViewBlend - DeltaTime / 0.8f);
			const float A = FMath::SmoothStep(0.f, 1.f, RagdollViewBlend);
			OutResult.Location = FMath::Lerp(OutResult.Location, RagdollViewAt, double(A));
		}
	}
	if (bPortrait && GetMesh()->GetSkeletalMeshAsset())
	{
		// Character creation: in front of the character, the way its body faces, on the face or the whole body.
		const float Want = bPortraitFace ? 1.f : 0.f;
		PortraitBlend = DeltaTime > 0.f ? FMath::FInterpTo(PortraitBlend, Want, DeltaTime, 6.f) : Want;
		const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
		const FVector Face = GetMesh()->GetBoneIndex(HeadBone) != INDEX_NONE ? GetMesh()->GetBoneLocation(HeadBone) + FVector(0.0, 0.0, 3.0)
			: GetActorLocation() + FVector(0.0, 0.0, 70.0);
		const FVector Whole = FMath::Lerp(Feet, Face, 0.55);
		const FRotator Around(0.0, GetActorRotation().Yaw + BodyYaw + PortraitYaw, 0.0);
		// (Moved and zoomed by Looksmenu Player Rotation's mouse controls; none otherwise.)
		const FVector Target = FMath::Lerp(Whole, Face, double(PortraitBlend)) + FRotator(0.0, Around.Yaw - 90.0, 0.0).Vector() * PortraitPan.X + FVector(0.0, 0.0, PortraitPan.Y);
		const double Away = FMath::Lerp(520.0, 62.0, double(PortraitBlend)) * FMath::Clamp(double(PortraitZoom), 0.2, 3.0); // FOV is horizontal: whole body needs room
		const FVector Wanted = Target + Around.Vector() * Away + FVector(0.0, 0.0, FMath::Lerp(10.0, 2.0, double(PortraitBlend)));
		OutResult.Location = Wanted;
		OutResult.FOV = 40.f;
		// In a small room (the bathroom mirror) the camera stays this side of the walls, seeing as much with a wider
		// view. Measured at the face, over the sink or counter the character stands at, and never into the body itself.
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPortraitCamera), false, this);
		const FVector Ahead = Around.Vector();
		const double Clear = GetCapsuleComponent()->GetScaledCapsuleRadius() + 12.0;
		if (GetWorld()->SweepSingleByChannel(Hit, Face, Face + Ahead * Away, FQuat::Identity, ECC_Camera, FCollisionShape::MakeSphere(10.f), Params))
		{
			const double Room = FMath::Max(Clear, Hit.Distance - 5.0);
			OutResult.Location = Target + Ahead * Room + FVector(0.0, 0.0, Wanted.Z - Target.Z);
			const double Half = FMath::RadiansToDegrees(FMath::Atan(FMath::Tan(FMath::DegreesToRadians(20.0)) * FVector::Dist(Target, Wanted) / Room));
			OutResult.FOV = float(FMath::Min(100.0, 2.0 * Half));
		}
		OutResult.Rotation = (Target - OutResult.Location).Rotation();
		if (PortraitLight)
		{
			// A soft key light beside and above the camera.
			PortraitLight->SetWorldLocation(Target + FRotator(0.0, Around.Yaw + 35.0, 0.0).Vector() * (Away + 60.0) + FVector(0.0, 0.0, 50.0));
		}
		return;
	}
	if (bVanityView)
	{
		// The vanity camera: round the upper body at the player's angle, kept this side of walls (eased in and out).
		const FVector Chest = GetActorLocation() + FVector(0.0, 0.0, 45.0);
		const FRotator Around(VanityPitch, GetActorRotation().Yaw + VanityYaw, 0.0);
		const FVector Out = -Around.Vector();
		double Room = Distance;
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEVanityCamera), false, this);
		if (GetWorld()->SweepSingleByChannel(Hit, Chest, Chest + Out * Distance, FQuat::Identity, ECC_Camera, FCollisionShape::MakeSphere(12.f), Params))
		{
			Room = FMath::Max(30.0, Hit.Distance - 5.0);
		}
		VanityShown = VanityShown <= 0.f || Room < VanityShown || DeltaTime <= 0.f ? float(Room) : FMath::FInterpTo(VanityShown, float(Room), DeltaTime, 4.f);
		OutResult.Location = Chest + Out * VanityShown;
		OutResult.Rotation = Around;
		return;
	}
	// A NAF scene: the free camera, started behind the player as the fixed view below would be.
	const bool bSceneView = NafPart.bActive && IsLocallyControlled() && Distance > 0.f;
	if (bSceneView != bSceneCam)
	{
		bSceneCam = bSceneView;
		SceneCamYaw = FMath::UnwindDegrees(GetActorRotation().Yaw + CVarThirdPersonYaw.GetValueOnGameThread() + 180.f);
		SceneCamPitch = -10.f;
		SceneCamOffset = FVector::ZeroVector;
	}
	if (bSceneView)
	{
		const FVector Focus = GetActorLocation() + FVector(0.0, 0.0, 30.0) + SceneCamOffset;
		const FRotator View(SceneCamPitch, SceneCamYaw, 0.0);
		OutResult.Location = Focus - View.Vector() * Distance;
		OutResult.Rotation = View;
	}
	else if (bPlayThird)
	{
		ThirdPersonView(DeltaTime, OutResult);
	}
	else if (Distance > 0.f)
	{
		// Looks at the chest (or ce.Debug.ThirdPersonHeight) from Distance away, level, at an angle round the character.
		const FVector Chest = GetActorLocation() + FVector(0.0, 0.0, CVarThirdPersonHeight.GetValueOnGameThread());
		const FRotator Around(0.0, GetActorRotation().Yaw + CVarThirdPersonYaw.GetValueOnGameThread(), 0.0);
		OutResult.Location = Chest + Around.Vector() * Distance;
		OutResult.Rotation = (Chest - OutResult.Location).Rotation();
	}
	// A shake: the view jolts about, less as it fades.
	if (const double Now = GetWorld()->GetTimeSeconds(); Now < ShakeUntil && ShakeStrength > 0.f)
	{
		const float Left = float((ShakeUntil - Now) / FMath::Max(0.05, ShakeUntil - ShakeStart));
		const float T = float(Now) * 31.f;
		const float Amount = ShakeStrength * Left * 2.5f; // degrees at full strength
		OutResult.Rotation += FRotator(FMath::PerlinNoise1D(T) * Amount, FMath::PerlinNoise1D(T + 17.3f) * Amount, FMath::PerlinNoise1D(T + 41.7f) * Amount * 0.5f);
		OutResult.Location += FVector(0.0, 0.0, FMath::PerlinNoise1D(T + 7.1f) * Amount * 1.5f);
	}
}

void ACECharacter::ClientShakeCamera_Implementation(float Strength, float Seconds)
{
	const double Now = GetWorld()->GetTimeSeconds();
	// The stronger one wins while both last.
	if (Now < ShakeUntil && ShakeStrength > Strength) return;
	ShakeStrength = FMath::Clamp(Strength, 0.f, 1.f);
	ShakeStart = Now;
	ShakeUntil = Now + FMath::Max(Seconds, 0.4f);
}

void ACECharacter::InitAsNpc(const FFormKey& Base, const FFormKey& Reference)
{
	if (!HasAuthority()) return;
	const FFormKey OldReference = ActorReference.ToKey();
	ActorBase = FCEFormRef(Base);
	ActorReference = FCEFormRef(Reference);
	// Scripts find characters by reference through the game mode's index (FindCharacterByReference).
	if (ACEGameMode* Mode = GetWorld() ? GetWorld()->GetAuthGameMode<ACEGameMode>() : nullptr) Mode->ReindexCharacter(*this, OldReference);
	// No controller drives it yet (AI packages: later), but it still falls and stands on floors.
	GetCharacterMovement()->bRunPhysicsWithNoController = true;
	// Steer round each other (reciprocal velocity obstacles) rather than walk into one another.
	GetCharacterMovement()->bUseRVOAvoidance = true;
	GetCharacterMovement()->AvoidanceConsiderationRadius = 300.f;
	GetCharacterMovement()->AvoidanceWeight = 0.5f;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	if (const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr)
	{
		SetAppearance(CEWorld::AppearanceOf(*Data, Base, GetTypeHash(Reference), ListLevel));
		// What it carries: its inventory list, plus what it wears; its first weapon equipped (holstered).
		for (const FCEInventoryItem& Item : CEWorld::StartingInventory(*Data, Base, GetTypeHash(Reference), NpcLevel)) AddItem(Item.Item.ToKey(), Item.Count);
		// (Playable first; else its own: a robot's arms, a creature's built-in weapon.)
		for (const bool bPlayable : { true, false })
		{
			for (const FCEInventoryItem& Item : Inventory)
			{
				FItemRecordInfo Info;
				if (CEWorld::ReadItem(*Data, Item.Item.ToKey(), Info) && Info.Kind == EItemKind::Weapon && Info.bNonPlayable != bPlayable)
				{
					EquippedWeapon = Item.Item;
					bWeaponDirty = true;
					break;
				}
			}
			if (!EquippedWeapon.ToKey().IsNull()) break;
		}
		// What scripts changed on it before (ChangeHeadPart, SetOutfit): its records don't have it, the scripts' state does.
		if (const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
		{
			FCEAppearance Look = Appearance;
			if (Scripts->ApplyScriptLook(Reference, Look)) SetAppearance(Look);
			if (const FFormKey Outfit = Scripts->ScriptOutfitOf(Reference); !Outfit.IsNull()) SetOutfit(Outfit);
			AnimFlavor = FCEFormRef(Scripts->AnimFlavorOf(Reference));
		}
		FRecordData Record;
		FNpcInfo Npc;
		if (Data->GetDatabase().Read(Base, Record, Error) && CEData::DecodeNpc(Record, Npc))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("NPC %s: templates 0x%x (default %s), outfit %s, %d worn"), *Npc.EditorId, Npc.TemplateFlags,
				*Npc.DefaultTemplate.ToString(), *Npc.DefaultOutfit.ToString(), Appearance.Worn.Num());
		}
	}
}

void ACECharacter::ResolveActorKeywords()
{
	ActorKeywords.Reset();
	KeywordNpc = FFormKey();
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!IsNpc())
	{
		ActorKeywords.Add(TEXT("AnimArchetypePlayer"));
		KeywordNpc = FFormKey(FName(TEXT("Fallout4.esm")), 0x7);
	}
	else if (Data)
	{
		KeywordNpc = CEWorld::ResolveNpc(*Data, ActorBase.ToKey(), FNpcInfo::UseKeywords, GetTypeHash(ActorReference.ToKey()), GetListLevel());
		FRecordData Record;
		FNpcInfo Npc;
		if (Data->GetDatabase().Read(KeywordNpc, Record, Error) && CEData::DecodeNpc(Record, Npc))
		{
			for (const FFormKey& K : Npc.Keywords) ActorKeywords.Add(EditorIdOf(K));
		}
	}
	if (Appearance.bFemale) ActorKeywords.Add(TEXT("Female"));
	if (!AnimFlavor.ToKey().IsNull()) ActorKeywords.Add(EditorIdOf(AnimFlavor.ToKey()));
	// What scripts gave or took (AddKeyword, the quest aliases it fills): picks animations as the record's do (the
	// host's scripts; clients have the copy).
	if (HasAuthority()) SyncScriptKeywords();
	for (const FCEFormRef& K : ScriptKeywordsAdded) ActorKeywords.AddUnique(EditorIdOf(K.ToKey()));
	for (const FCEFormRef& K : ScriptKeywordsRemoved) ActorKeywords.Remove(EditorIdOf(K.ToKey()));
}

void ACECharacter::SyncScriptLooks()
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return;
	const FFormKey Me = GetScriptReference();
	FPlacement Moved;
	const float Scale = FMath::Clamp(Scripts->GetMovedPlacement(Me, Moved) ? Moved.Scale : PlacedScale, 0.05f, 20.f);
	if (!FMath::IsNearlyEqual(Scale, ScriptScale, 0.001f))
	{
		ScriptScale = Scale;
		OnRep_ScriptScale();
	}
	const float Alpha = Scripts->GetActorAlpha(Me);
	if (Alpha != ScriptAlpha) ScriptAlpha = Alpha;
	const bool bInvisible = Scripts->IsActorInvisible(Me);
	if (bInvisible != bScriptInvisible) bScriptInvisible = bInvisible;
}

void ACECharacter::OnRep_ScriptScale()
{
	// Grown or shrunk about its feet (capsule and body together).
	const UCapsuleComponent* Capsule = GetCapsuleComponent();
	if (!Capsule) return;
	const FVector Feet = GetActorLocation() - FVector(0, 0, Capsule->GetScaledCapsuleHalfHeight());
	SetActorScale3D(FVector(ScriptScale));
	SetActorLocation(Feet + FVector(0, 0, Capsule->GetScaledCapsuleHalfHeight()), false, nullptr, ETeleportType::TeleportPhysics);
	UE_LOG(LogCEWorld, Log, TEXT("%s: scale %.2f"), *GetScriptReference().ToString(), ScriptScale);
}

void ACECharacter::ApplyAlphaHidden()
{
	// SetAlpha 0: not drawn at all (what it carries neither), shadow included.
	const bool bHide = ScriptAlpha <= 0.01f && !bDead;
	if (bHide == bAlphaHidden && !bHide) return;
	if (bHide != bAlphaHidden) UE_LOG(LogCEWorld, Log, TEXT("%s: %s"), *GetScriptReference().ToString(), bHide ? TEXT("unseen (alpha 0)") : TEXT("seen again"));
	bAlphaHidden = bHide;
	if (IsHidden() != bHide) SetActorHiddenInGame(bHide);
	TArray<AActor*> Attached;
	GetAttachedActors(Attached, true, true);
	for (AActor* A : Attached) if (A && A->IsHidden() != bHide) A->SetActorHiddenInGame(bHide);
}

void ACECharacter::SyncScriptKeywords()
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return;
	TArray<FFormKey> Removed;
	const TArray<FFormKey> Added = Scripts->GetScriptKeywords(GetScriptReference(), &Removed);
	auto Same = [](const TArray<FCEFormRef>& Have, const TArray<FFormKey>& Want)
	{
		if (Have.Num() != Want.Num()) return false;
		for (int32 i = 0; i < Want.Num(); ++i) if (Have[i].ToKey() != Want[i]) return false;
		return true;
	};
	if (!Same(ScriptKeywordsAdded, Added)) { ScriptKeywordsAdded.Reset(); for (const FFormKey& K : Added) ScriptKeywordsAdded.Add(FCEFormRef(K)); }
	if (!Same(ScriptKeywordsRemoved, Removed)) { ScriptKeywordsRemoved.Reset(); for (const FFormKey& K : Removed) ScriptKeywordsRemoved.Add(FCEFormRef(K)); }
}

void ACECharacter::SetAnimFlavor(const FFormKey& Flavor)
{
	if (!HasAuthority() || AnimFlavor.ToKey() == Flavor) return;
	AnimFlavor = FCEFormRef(Flavor);
	UE_LOG(LogCEWorld, Log, TEXT("%s: animation flavor %s"), *GetScriptReference().ToString(), Flavor.IsNull() ? TEXT("none") : *EditorIdOf(Flavor));
	OnRep_AnimFlavor();
}

void ACECharacter::SetHeadHighlight(UMaterialInterface* Material)
{
	UMaterialInterface* Want = Material ? Material : ShaderOverlay.Get();
	for (const TPair<TWeakObjectPtr<USkeletalMeshComponent>, uint32>& P : OverlaySkinParts)
	{
		USkeletalMeshComponent* Part = P.Key.Get();
		if (!Part || !(P.Value & (1u << 2)) || Part->GetOverlayMaterial() == Want) continue;
		Part->SetOverlayMaterial(Want);
		UE_LOG(LogCEWorld, Verbose, TEXT("Body %s: head highlight %s on %s"), *GetName(), *GetNameSafe(Want), *GetNameSafe(Part->GetSkeletalMeshAsset()));
	}
}

void ACECharacter::SetPortrait(bool bOn, bool bFace, float Yaw)
{
	const bool bWas = bPortrait;
	bPortrait = bOn;
	bPortraitFace = bFace;
	PortraitYaw = Yaw;
	if (bOn && !bWas) PortraitBlend = bFace ? 1.f : 0.f;
	// The own head: shown while looking at it.
	ShowOwnHead(bOn || CVarSeeOwnHead.GetValueOnGameThread() || IsOutsideView() || NafPart.bActive);
	if (bOn && !PortraitLight && CVarPortraitLight.GetValueOnGameThread() > 0.f)
	{
		PortraitLight = NewObject<UPointLightComponent>(this);
		PortraitLight->SetIntensityUnits(ELightUnits::Candelas);
		PortraitLight->SetIntensity(CVarPortraitLight.GetValueOnGameThread());
		PortraitLight->SetAttenuationRadius(800.f);
		PortraitLight->SetSourceRadius(40.f);
		PortraitLight->SetCastShadows(false);
		PortraitLight->SetLightColor(FLinearColor(1.f, 0.95f, 0.88f));
		PortraitLight->RegisterComponent();
	}
	if (!bOn && PortraitLight)
	{
		PortraitLight->DestroyComponent();
		PortraitLight = nullptr;
	}
}

void ACECharacter::SetAppearance(const FCEAppearance& NewAppearance)
{
	if (!HasAuthority() || NewAppearance == Appearance) return;
	const FCEAppearance Previous = Appearance;
	Appearance = NewAppearance;
	AppearanceChanged(Previous);
	CarryWorn();
	++InventoryRevision;
	// Enchanted apparel (EITM): its effects while it's worn.
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString DataError;
	const TSharedPtr<const FCEGameData> Data = WorldData && WorldData->IsGameDataReady() ? WorldData->GetGameData(DataError) : nullptr;
	if (!Scripts || !Data) return;
	// The host's player changing sex at the mirror: the prologue swaps the spouse beside them.
	if (!IsNpc() && IsLocallyControlled() && Previous.IsSet() && Previous.bFemale != Appearance.bFemale) Scripts->OnPlayerSexChanged(Appearance.bFemale);
	// Its own and its mods' (a legendary's); effects that give a perk work through GetEquipmentEffects instead.
	auto EnchantmentsOf = [&](const FFormKey& Item)
	{
		FItemRecordInfo Info;
		TArray<FFormKey> Out;
		if (!CEWorld::ReadItem(*Data, Item, Info) || Info.Kind != EItemKind::Apparel) return Out;
		CEWorld::ApplyArmorMods(*Data, Info, ItemModsOf(Item));
		for (const FFormKey& E : Info.Enchantments) if (CEWorld::EnchantmentPerks(*Data, E).IsEmpty()) Out.Add(E);
		return Out;
	};
	for (const FCEFormRef& Was : Previous.Worn)
	{
		if (Appearance.Worn.Contains(Was)) continue;
		for (const FFormKey& E : EnchantmentsOf(Was.ToKey())) Scripts->DispelSpell(GetScriptReference(), E);
	}
	for (const FCEFormRef& Now : Appearance.Worn)
	{
		if (Previous.Worn.Contains(Now)) continue;
		for (const FFormKey& E : EnchantmentsOf(Now.ToKey())) Scripts->CastSpell(E, GetScriptReference(), GetScriptReference(), 1.f, true);
	}
}

void ACECharacter::OnRep_Appearance(const FCEAppearance& Previous)
{
	AppearanceChanged(Previous);
}

void ACECharacter::AppearanceChanged(const FCEAppearance& Previous)
{
	FCEAppearance Same = Appearance;
	Same.Overlays = Previous.Overlays;
	if (HasBody() && !bBodyDirty && Same == Previous) { bOverlaysDirty = true; return; }
	// Only body sliders moved (SAM's Body Morphs, LooksMenu's body natives): the built parts are re-shaped in place,
	// on the host and on clients (OnRep) alike, rather than the whole body built again for each step of a drag.
	Same.BodyMorphs = Previous.BodyMorphs;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (HasBody() && Same == Previous && Cache)
	{
		if (CVarBodyMorphs.GetValueOnGameThread())
		{
			// (As the look resolves them: a morph's values under each keyword add up.)
			TArray<TPair<FString, float>> Summed;
			for (const FCEBodyMorph& M : Appearance.BodyMorphs)
			{
				TPair<FString, float>* Sum = Summed.FindByPredicate([&](const TPair<FString, float>& P) { return P.Key.Equals(M.Name, ESearchCase::IgnoreCase); });
				if (Sum) Sum->Value += M.Value; else Summed.Emplace(M.Name, M.Value);
			}
			Cache->ReshapeBodyMorphs(*this, WornModels, Summed);
		}
		FCEAppearance Morphed = Previous;
		Morphed.BodyMorphs = Appearance.BodyMorphs;
		if (!(Morphed == Appearance)) bOverlaysDirty = true; // (the overlays changed too: drawn again over the new shapes)
		return;
	}
	bBodyDirty = true;
}

void ACECharacter::ServerSetAppearance_Implementation(const FCEAppearance& NewAppearance)
{
	// Character creation's result: any race and parts the host's data has (ResolveLook skips what it can't read).
	if (NewAppearance.IsSet() && NewAppearance.HeadParts.Num() <= 64)
	{
		SetAppearance(NewAppearance);
	}
}

float ACECharacter::HeelTarget() const
{
	if (!bHeelsApply || !HeelSettings.IsValid() || bHeelStopped || bDead || bRagdoll) return 0.f;
	if (HeelSettings->bSwimming && GetCharacterMovement() && GetCharacterMovement()->IsSwimming()) return 0.f;
	if (HeelSettings->DropsIn(IsUsingFurniture(), FurnitureKeywords)) return 0.f;
	// A scene's animation stands it where the scene says (made flat-footed): lifted, it floats over its partners.
	if (NafPart.bActive && !CVarHeelsInScenes.GetValueOnGameThread()) return 0.f;
	const float Height = HeelScriptHeight >= 0.f ? HeelScriptHeight : WornHeelHeight;
	return Height * float(CEWorld::UnitsToCm);
}

TArray<FFormKey> ACECharacter::WornMaterialSwaps(const FCEGameData& Data) const
{
	TArray<FFormKey> Out;
	auto Add = [&](const TArray<FCEFormRef>& Items) { for (const FCEFormRef& Item : Items) for (const FFormKey& Swap : CEWorld::MaterialSwapsOf(Data, Item.ToKey(), ItemModsOf(Item.ToKey()))) Out.AddUnique(Swap); };
	Add(Appearance.Worn);
	if (Appearance.bShowOutfit)
	{
		Add(Appearance.ShownOutfit);
		Add(Appearance.OutfitAlwaysShown);
	}
	return Out;
}

void ACECharacter::UpdateBody()
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!World || !World->IsGameDataReady()) return;
	if (HasAuthority() && !Appearance.IsSet() && !IsNpc())
	{
		// Until character creation exists: the Player record's look.
		FString Error;
		if (const TSharedPtr<const FCEGameData> Data = World->GetGameData(Error))
		{
			SetAppearance(CEWorld::AppearanceOf(*Data, FFormKey(FName(TEXT("Fallout4.esm")), 0x7)));
		}
	}
	if (bOverlaysDirty && !bBodyDirty)
	{
		bOverlaysDirty = false;
		RedrawOverlays();
	}
	// A worn item's mods changed (a suit recoloured at a workbench): built again if its material swaps did.
	if (HasBody() && !bBodyDirty)
	{
		uint64 Key = 0;
		for (const FCEItemMods& Set : ScriptItemMods) for (const FCEFormRef& Mod : Set.Mods) Key = Key * 1099511628211ull + GetTypeHash(Mod.ToKey()) + GetTypeHash(Set.Item.ToKey());
		for (const FCEItemMods& Set : CraftedMods) for (const FCEFormRef& Mod : Set.Mods) Key = Key * 1099511628211ull + GetTypeHash(Mod.ToKey()) + GetTypeHash(Set.Item.ToKey());
		for (const FCEFormRef& Worn : Appearance.Worn) Key = Key * 1099511628211ull + GetTypeHash(Worn.ToKey());
		if (Key != MaterialSwapsKey)
		{
			MaterialSwapsKey = Key;
			FString Error;
			if (const TSharedPtr<const FCEGameData> Data = World->GetGameData(Error); Data && WornMaterialSwaps(*Data) != BuiltMaterialSwaps) bBodyDirty = true;
		}
	}
	// People coming into the world a few a frame, by time (a quest enabling a street of neighbours built eight at
	// once, over a second); the player and rebuilds of a body already there don't wait.
	const bool bFirstBody = IsNpc() && BodyParts.Num() == 0;
	if (bBodyDirty && bFirstBody && GBodyBuildFrame == GFrameCounter && GBodyBuildSpent >= CVarBodyBuildBudget.GetValueOnGameThread())
	{
		// (Next frame.)
	}
	else if (bBodyDirty)
	{
		bBodyDirty = false;
		bOverlaysDirty = false;
		const double BuildStart = FPlatformTime::Seconds();
		BuildBody();
		if (bFirstBody)
		{
			if (GBodyBuildFrame != GFrameCounter) { GBodyBuildFrame = GFrameCounter; GBodyBuildSpent = 0.0; }
			GBodyBuildSpent += (FPlatformTime::Seconds() - BuildStart) * 1000.0;
		}
		if (ShaderOverlay) ShowEffectShader();
		// Died (or placed dead) before it had a body, or a corpse rebuilt: the ragdoll takes over (where the old one lay)
		// once the new body has been posed and placed (a couple of frames).
		if ((bDead || bKnockPending) && !bRagdoll) RagdollStartFrames = 2;
		// A placed corpse's first body lies as the reference saved it.
		if (bDead && !bRagdoll && !bCorpsePosed && CorpsePose.Num() > 0 && RagdollKeep.IsEmpty() && GetMesh()->GetSkeletalMeshAsset()) bCorpsePosed = PoseCorpse();
	}
	// (Started the frame its mesh is made, before it's ever been posed, the ragdoll falls through the ground.)
	const bool bRagdollDue = RagdollStartFrames > 0 && --RagdollStartFrames == 0;
	if (bRagdollDue && bKnockPending && !bDead && !bRagdoll)
	{
		// Came into view knocked down: limp now, where the host's body lies.
		bKnockPending = false;
		if (bKnockedState)
		{
			KeepHostRagdoll();
			BeginKnockDown(FVector::ZeroVector);
			for (FBodyInstance* Instance : GetMesh()->Bodies)
			{
				const FTransform* Kept = Instance ? RagdollKeep.Find(GetMesh()->GetBoneName(Instance->InstanceBoneIndex)) : nullptr;
				if (Kept) Instance->SetBodyTransform(*Kept, ETeleportType::TeleportPhysics);
			}
			RagdollKeep.Reset();
		}
	}
	if (bRagdollDue && bDead && !bRagdoll)
	{
		if (!HasAuthority() && RagdollKeep.IsEmpty()) KeepHostRagdoll();
		if (DeathFall >= 0.f) GetMesh()->SetRelativeTransform(MeshStanding);
		if (StartRagdoll())
		{
			DeathFall = -1.f;
			for (FBodyInstance* Instance : GetMesh()->Bodies)
			{
				const FTransform* Kept = Instance ? RagdollKeep.Find(GetMesh()->GetBoneName(Instance->InstanceBoneIndex)) : nullptr;
				if (!Kept) continue;
				Instance->SetBodyTransform(*Kept, ETeleportType::TeleportPhysics);
				Instance->SetLinearVelocity(FVector::ZeroVector, false);
				Instance->SetAngularVelocityInRadians(FVector::ZeroVector, false);
			}
		}
		RagdollKeep.Reset();
	}
	// Only the viewer's own body moves back, and only seen from inside it; everyone else sees it where it stands.
	const bool bOwnView = IsLocallyControlled() && !IsOutsideView();
	const double Back = bOwnView ? CVarFirstPersonBack.GetValueOnGameThread() : 0.0;
	if (bDead && !bMaterialsStilled)
	{
		bMaterialsStilled = true;
		StillMaterials();
	}
	if (bRagdoll) return; // physics moves it
	// Flying creatures are held up off the ground by the game, not their animations (a bloatfly's idle sits on the
	// floor), bobbing a little; killed, they fall (the ragdoll starts from where the body was; placed corpses lie as saved).
	double Hover = 0.0;
	// In a scene its clip places it (an AAF scene's creature clip holds its own height): no lift of ours on top.
	if (bFlies && !(bDead && CorpsePose.Num() > 0) && !bNafShown)
	{
		const double Seed = double(GetUniqueID() % 97);
		Hover = CVarFlyHeight.GetValueOnGameThread() + 8.0 * FMath::Sin(GetWorld()->GetTimeSeconds() * 1.7 + Seed);
	}
	// High heels: stood on them, not sunk into the ground.
	const float HeelNow = HeelTarget();
	if (!FMath::IsNearlyEqual(HeelNow, LastHeelTarget, 0.1f))
	{
		UE_LOG(LogCEWorld, Log, TEXT("High heels: %s now %.1f cm up (shoes %.1f, script %.1f, stopped %d, furniture %d)"), *GetName(), HeelNow, WornHeelHeight, HeelScriptHeight,
			bHeelStopped ? 1 : 0, IsUsingFurniture() ? 1 : 0);
		LastHeelTarget = HeelNow;
	}
	HeelLift = FMath::FInterpTo(HeelLift, HeelNow, GetWorld()->GetDeltaSeconds(), 6.f);
	GetMesh()->SetRelativeLocation(FVector(-Back, 0.0, -GetCapsuleComponent()->GetUnscaledCapsuleHalfHeight() + Hover + HeelLift));
	UpdateAnimation();
	if (bDead && DeathFall >= 0.f) GetMesh()->SetRelativeTransform(DeathFallTransform());
}

void ACECharacter::UpdateAnimation()
{
	UCEAnimInstance* Anim = Cast<UCEAnimInstance>(GetMesh()->GetAnimInstance());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Anim || !Cache || BodySkeleton.IsEmpty() || !CVarAnimate.GetValueOnGameThread()) return;

	// Until the game's behaviour graphs are read: clips by speed and by direction of travel relative to facing.
	// Forward uses the movement-type set (mt/neutral); the other seven directions the unarmed "relaxed" set.
	static const FString Root = TEXT("meshes/actors/character/animations/");
	const UCharacterMovementComponent* Move = GetCharacterMovement();
	const FVector Velocity = GetVelocity();
	const float Speed = float(Velocity.Size2D());
	if (Speed > 15.f)
	{
		const FRotator Facing(0.0, GetActorRotation().Yaw, 0.0);
		const double Angle = FMath::RadiansToDegrees(FMath::Atan2(Velocity | FRotationMatrix(Facing).GetUnitAxis(EAxis::Y),
			Velocity | Facing.Vector())); // 0 forward, +90 right
		// Keep the current direction until 10 degrees past its sector's edge.
		const double FromCurrent = FMath::Abs(FMath::FindDeltaAngleDegrees(MoveSector * 45.0, Angle));
		if (FromCurrent > 22.5 + 10.0) MoveSector = (FMath::RoundToInt(Angle / 45.0) % 8 + 8) % 8;
	}
	FString Name = TEXT("mt/neutral/posea_idle1");
	const bool bRun = Speed > 260.f;
	if (Move->IsSwimming()) Name = Speed > 30.f ? TEXT("mt/neutral/swimforward") : TEXT("mt/neutral/swimidle");
	else if (Move->IsFalling() && !bNoClip) Name = TEXT("mt/neutral/jumpinplacefall");
	else if (Speed > 15.f && MoveSector == 0) Name = Speed > 520.f ? TEXT("mt/neutral/sprintforward") : bRun ? TEXT("mt/neutral/jogforward") : TEXT("mt/neutral/walkforward");
	else if (Speed > 15.f)
	{
		static const TCHAR* Walk[8] = { nullptr, TEXT("wpnwalkforwardrightrelaxed"), TEXT("wpnwalkrightrelaxed"), TEXT("wpnwalkbackwardrightrelaxed"),
			TEXT("wpnwalkbackwardrelaxed"), TEXT("wpnwalkbackwardleftrelaxed"), TEXT("wpnwalkleftrelaxed"), TEXT("wpnwalkforwardleftrelaxed") };
		static const TCHAR* Run[8] = { nullptr, TEXT("wpnrunforwardrightrelaxed"), TEXT("wpnrunrightrelaxed"), TEXT("wpnrunbackpedalrightrelaxed"),
			TEXT("wpnrunbackpedalrelaxed"), TEXT("wpnrunbackpedalleftrelaxed"), TEXT("wpnrunleftrelaxed"), TEXT("wpnrunforwardleftrelaxed") };
		Name = (bRun ? Run : Walk)[MoveSector];
	}
	if (Behavior)
	{
		UpdateBehavior(*Anim, GetWorld()->GetDeltaSeconds());
		return;
	}
	const TSharedPtr<const FCEAnimClip> Clip = Cache->GetAnimation(Root + Name + TEXT(".hkx"), BodySkeleton);
	if (Clip && Clip != Anim->GetClip()) Anim->Play(Clip);
	// Feet keep pace with the ground: travelling clips play at the rate that matches the character's speed.
	const float Rate = Clip && Clip->Speed > 1.f && Speed > 15.f ? FMath::Clamp(Speed / Clip->Speed, 0.5f, 2.f) : 1.f;
	Anim->SetPlayRate(Rate);
}

void ACECharacter::BuildBehavior()
{
	Behavior.Reset();
	BehaviorBones.Reset();
	IKTargetChain.Reset();
	SeenBodyJumps = 0;
	// The new graph starts from its first state: the body fades there from the pose it had (a rebuild on equipping,
	// undressing or getting up was a snap, and a frame of rest pose while the graph was built).
	if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(GetMesh()->GetAnimInstance()))
	{
		Anim->RequestPoseBlend(0.3f);
		Anim->SetBehaviorPose(nullptr, nullptr);
	}
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (Data) LoadMovementSpeeds(*Data);
	if (!Data || !Cache || BodySkeleton.IsEmpty() || !CVarBehavior.GetValueOnGameThread()) return;

	// Players: the player archetype, relaxed (movement type) or unarmed (the weapon role with fists' keywords).
	FCEActorBehavior Setup;
	ResolveActorKeywords();
	// Holstered: the movement type. Drawn: the weapon role, with the equipped weapon's keywords (fists without one:
	// raised, or lowered as ce.Anim.PlayerStance 2 says).
	BehaviorWeapon = EquippedWeapon.ToKey();
	bBehaviorDrawn = bWeaponDrawn;
	const bool bWeapon = bWeaponDrawn;
	const bool bFists = BehaviorWeapon.IsNull();
	bRelaxedFists = bWeapon && bFists && !IsNpc() && CVarPlayerStance.GetValueOnGameThread() == 2;
	const TArray<FString> Unarmed{ TEXT("AnimsUnarmed"), TEXT("WeaponTypeUnarmed") };
	TArray<FString> Target = bWeapon ? (bFists ? Unarmed : WeaponKeywords()) : TArray<FString>();
	bool bResolved = CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, Target, bWeapon ? FRaceSubgraph::ERole::Weapon : FRaceSubgraph::ERole::MT,
		false, Setup, Error);
	if (!bResolved && bWeapon && !bFists)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Behaviour: no subgraph for weapon %s (%s); fists"), *BehaviorWeapon.ToString(), *FString::Join(Target, TEXT(",")));
		bResolved = CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, Unarmed, FRaceSubgraph::ERole::Weapon, false, Setup, Error);
	}
	if (!bResolved)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Behaviour: %s; using the simple clip picker"), *Error);
		return;
	}
	const TSharedPtr<const FHavokCharacter> Character = Cache->GetBehaviorCharacter(Setup.Project);
	if (!Character) return;
	// In water: the movement-type subgraph (it has the swim states; weapon graphs don't).
	FCEActorBehavior Swim = Setup;
	if (bWeapon)
	{
		FString SwimError;
		if (!CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, {}, FRaceSubgraph::ERole::MT, false, Swim, SwimError)) Swim = Setup;
	}
	StanceSubgraph = Setup.Subgraph;
	StanceFolders = Setup.AnimationFolders;
	BehaviorProjectFolder = Setup.ProjectFolder;
	SwimSubgraph = Swim.Subgraph;
	SwimFolders = Swim.AnimationFolders;
	ActiveFolders = MakeShared<TArray<FString>>(StanceFolders);
	const TSharedPtr<TArray<FString>> Folders = ActiveFolders;
	TWeakObjectPtr<UCEAssetCache> WeakCache(Cache);
	const FString Skeleton = BodySkeleton;
	const TSharedPtr<const FCEGameData> GameData = Data;
	FCEBehaviorRuntime::FHooks Hooks;
	Hooks.LoadGraph = [WeakCache](const FString& Path) -> TSharedPtr<const FHavokBehaviorGraph>
	{
		return WeakCache.IsValid() ? WeakCache->GetBehaviorGraph(Path) : nullptr;
	};
	// Clips load when their graph first plays them, so they resolve through the folders of the subgraph playing then.
	Hooks.LoadClip = [WeakCache, GameData, Skeleton, Project = Setup.ProjectFolder, Folders](const FString& Name) -> TSharedPtr<const FCEAnimClip>
	{
		if (!WeakCache.IsValid()) return nullptr;
		const FDataVfs& Vfs = GameData->GetVfs();
		const FString Path = CEWorld::ResolveClip(Name, Project, *Folders, [&Vfs](const FString& P) { return Vfs.Exists(P); });
		if (Path.IsEmpty())
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Behaviour clip %s: not found"), *Name);
			return nullptr;
		}
		static const IConsoleVariable* ClipLog = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Anim.LogClipPaths"));
		TSharedPtr<const FCEAnimClip> Clip = WeakCache->GetAnimation(Path, Skeleton);
		if (ClipLog && ClipLog->GetBool())
		{
			FString Bones;
			if (Clip) for (const FName& B : Clip->TrackBones) Bones += B.ToString() + TEXT(" ");
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour clip %s -> %s (additive %d, %d tracks: %s)"), *Name, *Path, Clip ? int32(Clip->AdditiveMode) : -1,
				Clip ? Clip->TrackBones.Num() : 0, *Bones.Left(1500));
		}
		return Clip;
	};
	// How fast the walk, jog and run clips travel: gaits change half way between them, and play at the actor's speed.
	const TCHAR* GaitClips[3] = { TEXT("Animations\\WalkForward.hkt"), TEXT("Animations\\JogForward.hkt"), TEXT("Animations\\RunForward.hkt") };
	for (int32 g = 0; g < 3; ++g)
	{
		const TSharedPtr<const FCEAnimClip> Clip = Hooks.LoadClip(GaitClips[g]);
		if (Clip && Clip->Speed > 1.f) GaitSpeeds[g] = float(Clip->Speed / CEWorld::UnitsToCm);
	}
	TSharedPtr<FCEBehaviorRuntime> Runtime = MakeShared<FCEBehaviorRuntime>();
	Runtime->SetCharacterBoneWeights(Character->PropertyBoneWeights);
	Runtime->SetCharacterProperties(Character->PropertyValues);
	if (!Runtime->Init(Character->BehaviorFilename, Setup.ProjectFolder, MoveTemp(Hooks), Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Behaviour: %s; using the simple clip picker"), *Error);
		return;
	}
	// Players' first-person graph: the same stance (its own subgraph for the weapon), and every variable and event the
	// body's graph gets, as the game drives both.
	if (!IsNpc() && EnsureFirstPersonGraph())
	{
		FCEActorBehavior FirstSetup;
		FString FirstError;
		bool bFirst = CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, Target, bWeapon ? FRaceSubgraph::ERole::Weapon : FRaceSubgraph::ERole::MT, true, FirstSetup, FirstError);
		if (!bFirst && bWeapon && !bFists)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour: no first-person subgraph for weapon %s (%s): %s; fists"), *BehaviorWeapon.ToString(), *FString::Join(Target, TEXT(",")), *FirstError);
			bFirst = CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, Unarmed, FRaceSubgraph::ERole::Weapon, true, FirstSetup, FirstError);
		}
		if (bFirst)
		{
			FirstPersonSubgraph = FirstSetup.Subgraph;
			FirstPersonDefaultFolders = FirstSetup.AnimationFolders;
			if (!bFirstPersonFurniture)
			{
				*FirstPersonFolders = FirstPersonDefaultFolders;
				FirstPerson->InvalidateClips();
				FirstPerson->SetSwapGraph(FirstPersonSubgraph);
			}
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour: first person subgraph %s (weapon %s drawn %d, keywords %s)"), *FirstPersonSubgraph, *BehaviorWeapon.ToString(), int32(bWeapon), *FString::Join(Target, TEXT(",")));
		}
		Runtime->SetFollower(FirstPerson);
	}
	Runtime->SetBool(TEXT("IsPlayer"), !IsNpc());
	Runtime->SetInt(TEXT("iIsPlayer"), IsNpc() ? 0 : 1);
	Runtime->SetBool(TEXT("IsNPC"), IsNpc());
	Runtime->SetSwapGraph(Setup.Subgraph);
	if (bRelaxedFists)
	{
		Runtime->SetInt(TEXT("iMeleeState"), 1); // the relaxed state, whenever the melee graph starts
		Runtime->SendEvent(TEXT("g_archetypeRelaxedStateStartInstant"));
	}
	Behavior = Runtime;
	BehaviorBones = Cache->GetAnimationBones(BodySkeleton);
	IKTargetChain = Cache->GetBoneChain(BodySkeleton, TEXT("WeaponIKTargetL"));
	// A new graph starts standing: a sneaker tells it again (it stood up and the key had to be pressed twice).
	bBehaviorMoving = bBehaviorSprinting = bBehaviorFalling = bBehaviorSwimming = bBehaviorSneaking = false;
	BehaviorYaw = float(GetActorRotation().Yaw);
	Gait = WeaponGait = 0;
	BodyYaw = 0.f;
	bBodyReversed = false;
	UE_LOG(LogCEWorld, Log, TEXT("Behaviour: %s -> %s, subgraph %s (%d animation folders); walk / jog / run %.0f / %.0f / %.0f units/s"), *Setup.Project,
		*Character->BehaviorFilename, *Setup.Subgraph, Setup.AnimationFolders.Num(), GaitSpeeds[0], GaitSpeeds[1], GaitSpeeds[2]);
	if (!IsNpc()) UE_LOG(LogCEWorld, Log, TEXT("Behaviour: player folders %s"), *FString::Join(Setup.AnimationFolders, TEXT(", ")));
	// Loaded with a flavor already (a save, a client, a cell coming in): what it holds.
	if (!AnimFlavor.ToKey().IsNull()) BringOutFlavorObjects();
}

void ACECharacter::PlayIdle(const FString& EditorId)
{
	if (!HasAuthority()) return;
	IdleEditorId = EditorId;
	++IdleSerial;
	bIdleDirty = true; // the server's own copy; clients get it through OnRep_Idle
}

void ACECharacter::StartIdle()
{
	if (!Behavior) return;
	if (IdleEditorId.IsEmpty())
	{
		if (bIdleActive) EndIdle(true);
		return;
	}
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Data || !Cache) return;
	const FFormKey Form = Data->GetDatabase().FindByEditorId(CEData::MakeTag("IDLE"), IdleEditorId);
	FRecordData Record;
	FIdleInfo Idle;
	if (Form.IsNull() || !Data->GetDatabase().Read(Form, Record, Error) || !CEData::DecodeIdle(Record, Idle))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Idle %s: no such idle"), *IdleEditorId);
		return;
	}
	ConditionRandom.Initialize(int32(IdleSerial) * 7919 + int32(GetTypeHash(IdleEditorId)));
	if (Idle.Event.IsEmpty() && !Data->GetIdleTree().GetChildren(Form))
	{
		// No event of its own and no idles under it: it plays with its nearest parent's event.
		for (const FIdleInfo* Up = Data->GetIdleTree().Find(Idle.Parent); Up && Idle.Event.IsEmpty(); Up = Data->GetIdleTree().Find(Up->Parent))
		{
			Idle.Event = Up->Event;
		}
	}
	if (Idle.Event.IsEmpty())
	{
		// A group: the game picks one of its idles by their conditions.
		FCEIdleTree::FPick Pick;
		if (!PickIdle(Form, Pick, false))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Idle %s: a group with no idle whose conditions hold"), *IdleEditorId);
			return;
		}
		UE_LOG(LogCEWorld, Log, TEXT("Idle %s: picked %s"), *IdleEditorId, *Pick.Info->EditorId);
		Idle = *Pick.Info;
		Idle.Event = Pick.Event;
	}
	TSharedPtr<const FCEAnimClip> Clip = LoadIdleAnimation(Idle.AnimationFile);
	if (!Idle.AnimationFile.IsEmpty() && !Clip) UE_LOG(LogCEWorld, Warning, TEXT("Idle %s: animation %s didn't load"), *IdleEditorId, *Idle.AnimationFile);
	if (Idle.AnimationFile.IsEmpty() && Idle.Event.StartsWith(TEXT("pa_"))) StartPairedIdle(Idle.Event, Clip);
	Behavior->SetDynamicAnimation(Clip);
	Behavior->SendEvent(*Idle.Event);
	// Looping idles (dyn_ActivationLoop and the like) play until stopped; the rest end after one play of their clip.
	bIdleActive = true;
	bIdleOneShot = Clip.IsValid() && !Idle.Event.Contains(TEXT("Loop")) && Idle.LoopMax == 0;
	bIdleClipSeen = false;
	IdleClipTime = 0.f;
	IdleWait = 0.f;
	UE_LOG(LogCEWorld, Log, TEXT("Idle %s: event %s, animation %s (%.2f s, %s)"), *IdleEditorId, *Idle.Event, *Idle.AnimationFile,
		Clip ? Clip->Duration : 0.f, bIdleOneShot ? TEXT("once") : TEXT("until stopped"));
}

FString ACECharacter::FindPairedClip(FName Event) const
{
	// The graphs running first; else the behaviour files of its project (a paired idle's half is in a graph only some
	// stances run: the synced-animation one, under the weapon graphs, not the relaxed one the player walks in).
	FString Animation = Behavior ? Behavior->FindEventClip(Event) : FString();
	if (!Animation.IsEmpty() || BehaviorProjectFolder.IsEmpty()) return Animation;
	// Per project and event, worked out once (strings only).
	static TMap<FString, FString> Known;
	const FString Key = BehaviorProjectFolder + TEXT("|") + Event.ToString();
	if (const FString* Found = Known.Find(Key)) return *Found;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Data || !Cache) return Animation;
	const double Start = FPlatformTime::Seconds();
	FString Folder = BehaviorProjectFolder.ToLower();
	Folder.ReplaceInline(TEXT("\\"), TEXT("/"));
	if (!Folder.EndsWith(TEXT("/"))) Folder += TEXT("/");
	TArray<FString> Files = Data->GetVfs().FindPaths(Folder + TEXT("behaviors/"), TEXT(".hkx"));
	Files.Sort();
	for (const FString& File : Files)
	{
		const TSharedPtr<const FHavokBehaviorGraph> Graph = Cache->GetBehaviorGraph(File);
		if (Graph) Animation = FCEBehaviorRuntime::EventClip(*Graph, Event);
		if (!Animation.IsEmpty()) break;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Paired idle %s: clip %s, from %d behaviour files (%.1f ms)"), *Event.ToString(), Animation.IsEmpty() ? TEXT("(none)") : *Animation,
		Files.Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
	Known.Add(Key, Animation);
	return Animation;
}

void ACECharacter::StartPairedIdle(FString& InOutEvent, TSharedPtr<const FCEAnimClip>& OutClip)
{
	const FName Event(*InOutEvent);
	const FString Animation = FindPairedClip(Event);
	if (Animation.IsEmpty()) return;
	// Its own half: through the graph if it answers the event now; else as a dynamic idle playing that clip.
	if (!Behavior->WouldAnswer(Event))
	{
		OutClip = Behavior->LoadClip(Animation);
		for (const TCHAR* Dynamic : { TEXT("dyn_Activation"), TEXT("dyn_ActivationNoTransition"), TEXT("dyn_ActivationLoop") })
		{
			if (OutClip && Behavior->WouldAnswer(Dynamic))
			{
				UE_LOG(LogCEWorld, Log, TEXT("Paired idle %s on %s: the graph doesn't answer it now; plays %s as %s"), *InOutEvent, *GetName(), *Animation, Dynamic);
				InOutEvent = Dynamic;
				break;
			}
		}
	}
	// The partner's half: the nearest character whose graph has the other role of the same paired clip (a script's
	// PlayIdleWithTarget names it in the game; this finds it the same on every machine).
	ACECharacter* Partner = nullptr;
	FName PartnerEvent;
	double Best = FMath::Square(600.0);
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Other = *It;
		if (Other == this || !Other->Behavior || Other->IsDead()) continue;
		const double D = FVector::DistSquared(Other->GetActorLocation(), GetActorLocation());
		if (D >= Best) continue;
		const FName Found = Other->Behavior->FindPairedEvent(Animation);
		if (Found.IsNone()) continue;
		Best = D;
		Partner = Other;
		PartnerEvent = Found;
	}
	if (!Partner)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Paired idle %s on %s: no partner near with its other half"), *InOutEvent, *GetName());
		return;
	}
	// Facing each other, as the pair's clips are made (the follower a couple of metres in front, turned round).
	const FVector Between = GetActorLocation() - Partner->GetActorLocation();
	if (Partner->HasAuthority() && Between.Size2D() > 1.0) Partner->SetActorRotation(FRotator(0.0, Between.Rotation().Yaw, 0.0));
	// Its graph's paired-animation machine isn't running (the game puts the graph there itself): into it first.
	const bool bAnswers = Partner->Behavior->EnterMachineFor(PartnerEvent);
	Partner->PendingGraphEvents.Add(PartnerEvent);
	UE_LOG(LogCEWorld, Log, TEXT("Paired idle %s on %s: partner %s plays %s (%.0f cm away%s)"), *Event.ToString(), *GetName(), *Partner->GetName(),
		*PartnerEvent.ToString(), FMath::Sqrt(Best), bAnswers ? TEXT("") : TEXT("; its graph has no way there now"));
}

bool ACECharacter::CanAnimateFurniture(const FFormKey& Base)
{
	if (const bool* Known = FurnitureAnimatable.Find(Base)) return *Known;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData Record;
	FFurnitureInfo Furniture;
	bool bCan = false;
	if (Data && Data->GetDatabase().Read(Base, Record, Error) && CEData::DecodeFurniture(Record, Furniture))
	{
		TArray<FString> Keywords;
		for (const FFormKey& Key : Furniture.Keywords)
		{
			FRecordData Keyword;
			if (Data->GetDatabase().Read(Key, Keyword, Error)) Keywords.Add(Keyword.GetString(CEData::MakeTag("EDID")));
		}
		FCEActorBehavior Setup;
		bCan = CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, Keywords, FRaceSubgraph::ERole::Furniture, false, Setup, Error);
	}
	FurnitureAnimatable.Add(Base, bCan);
	return bCan;
}

bool ACECharacter::UseFurnitureReference(const FFormKey& Reference, bool bFirstFree)
{
	FTransform Transform;
	FFormKey Base;
	uint32 Type = 0;
	if (!HasAuthority() || !FindPlacedReference(Reference, Transform, &Base, &Type) || Type != CEData::MakeTag("FURN")) return false;
	UseFurniture(Base, Transform, Reference, bFirstFree);
	return IsUsingFurniture();
}

void ACECharacter::PlayGraphEvent(FName Event)
{
	if (HasAuthority()) MulticastGraphEvent(Event);
}

void ACECharacter::MulticastGraphEvent_Implementation(FName Event)
{
	PendingGraphEvents.Add(Event);
}

bool ACECharacter::EnsureFirstPersonGraph()
{
	if (FirstPerson || bFirstPersonTried) return FirstPerson.IsValid();
	if (IsNpc() || BehaviorProjectFolder.IsEmpty()) return false;
	bFirstPersonTried = true;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Data || !Cache) return false;
	// The game names no first-person project in its data: it's the project file in "_1stperson" beside the
	// third-person one (character_firstpersonbase.hkx for humans), with its own skeleton.
	const FString Folder = BehaviorProjectFolder + TEXT("_1stperson/");
	TSharedPtr<const FHavokCharacter> Character;
	for (const FString& Path : Data->GetVfs().FindPaths(Folder, TEXT(".hkx")))
	{
		if (Path.Mid(Folder.Len()).Contains(TEXT("/"))) continue;
		Character = Cache->GetBehaviorCharacter(Path);
		if (Character) break;
	}
	FCEActorBehavior Setup;
	if (!Character || !CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, {}, FRaceSubgraph::ERole::MT, true, Setup, Error))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Behaviour: no first-person graph in %s (%s)"), *Folder, *Error);
		return false;
	}
	FirstPersonSkeleton = Folder + TEXT("characterassets/skeleton.nif");
	FirstPersonSubgraph = Setup.Subgraph;
	FirstPersonDefaultFolders = Setup.AnimationFolders;
	FirstPersonFolders = MakeShared<TArray<FString>>(FirstPersonDefaultFolders);
	TWeakObjectPtr<UCEAssetCache> WeakCache(Cache);
	FCEBehaviorRuntime::FHooks Hooks;
	Hooks.LoadGraph = [WeakCache](const FString& Path) -> TSharedPtr<const FHavokBehaviorGraph>
	{
		return WeakCache.IsValid() ? WeakCache->GetBehaviorGraph(Path) : nullptr;
	};
	Hooks.LoadClip = [WeakCache, Data, Skeleton = FirstPersonSkeleton, Project = Folder, Folders = FirstPersonFolders](const FString& Name) -> TSharedPtr<const FCEAnimClip>
	{
		if (!WeakCache.IsValid()) return nullptr;
		const FDataVfs& Vfs = Data->GetVfs();
		const FString Path = CEWorld::ResolveClip(Name, Project, *Folders, [&Vfs](const FString& P) { return Vfs.Exists(P); });
		static TSet<FString> Reported;
		if (Path.IsEmpty() && !Reported.Contains(Name))
		{
			Reported.Add(Name);
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour clip (first person) %s: not found in %s"), *Name, *FString::Join(*Folders, TEXT(", ")));
		}
		static const IConsoleVariable* ClipLog = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Anim.LogClipPaths"));
		TSharedPtr<const FCEAnimClip> Clip = Path.IsEmpty() ? nullptr : WeakCache->GetAnimation(Path, Skeleton);
		if (Clip && ClipLog && ClipLog->GetBool())
		{
			// How much each track moves over the clip (bone-local): the biggest movers.
			TArray<TPair<double, FString>> Movers;
			const int32 NumTracks = Clip->TrackBones.Num();
			for (int32 t = 0; t < NumTracks && Clip->NumFrames > 0; ++t)
			{
				FBox Box(ForceInit);
				double Turn = 0.0;
				const FQuat First = Clip->Frames[t].GetRotation();
				for (int32 f = 0; f < Clip->NumFrames; ++f)
				{
					const FTransform& T = Clip->Frames[f * NumTracks + t];
					Box += T.GetTranslation();
					Turn = FMath::Max(Turn, FMath::RadiansToDegrees(double(First.AngularDistance(T.GetRotation()))));
				}
				const double Move = Box.GetSize().Size();
				Movers.Emplace(Move + Turn, FString::Printf(TEXT("%s(%.1fcm %.1fdeg)"), *Clip->TrackBones[t].ToString(), Move, Turn));
			}
			Movers.Sort([](const TPair<double, FString>& A, const TPair<double, FString>& B) { return A.Key > B.Key; });
			FString Top;
			for (int32 i = 0; i < Movers.Num() && i < 8; ++i) Top += TEXT(" ") + Movers[i].Value;
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour clip (first person) %s -> %s (%d frames, %.2f s, additive %d):%s"), *Name, *Path, Clip->NumFrames, Clip->Duration, int32(Clip->AdditiveMode), *Top);
		}
		return Clip;
	};
	TSharedPtr<FCEBehaviorRuntime> Runtime = MakeShared<FCEBehaviorRuntime>();
	Runtime->SetCharacterBoneWeights(Character->PropertyBoneWeights);
	Runtime->SetCharacterProperties(Character->PropertyValues);
	if (!Runtime->Init(Character->BehaviorFilename, Folder, MoveTemp(Hooks), Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Behaviour: first person: %s"), *Error);
		return false;
	}
	Runtime->SetBool(TEXT("IsPlayer"), true);
	Runtime->SetInt(TEXT("iIsPlayer"), 1);
	Runtime->SetSwapGraph(FirstPersonSubgraph);
	if (FirstPerson.IsValid() && FirstPersonParts.Num() && FirstPersonParts[0])
	{
		if (UCEAnimInstance* Arms = Cast<UCEAnimInstance>(FirstPersonParts[0]->GetAnimInstance())) Arms->RequestPoseBlend(0.2f);
	}
	SeenFirstPersonJumps = 0;
	FirstPerson = Runtime;
	FirstMoveTag = INDEX_NONE;
	UE_LOG(LogCEWorld, Log, TEXT("Behaviour: first person %s, subgraph %s"), *Character->BehaviorFilename, *FirstPersonSubgraph);
	return true;
}

void ACECharacter::MirrorToFurniture(const FString& Event)
{
	if (!HasAuthority() || FurnitureReference.IsNull()) return;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->SendObjectGraphEvent(FurnitureReference, Event);
}

void ACECharacter::ForwardGraphEvents(const TArray<FName>& Raised)
{
	UCEScriptSubsystem* Scripts = Raised.Num() && HasAuthority() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return;
	// Every player is the player to scripts for now (see Activate).
	// The furniture in use runs its own graph in step with the user's: it gets what the user's graphs raise
	// (furnitureEnterSlave, furnitureIdleSlave...), and raises its own (the cryopod's exitStop) to scripts.
	if (!FurnitureReference.IsNull())
	{
		for (const FName& E : Raised) Scripts->SendObjectGraphEvent(FurnitureReference, E.ToString());
	}
	const FFormKey Self = IsNpc() || IsPlayerControlled() ? GetScriptReference() : FFormKey();
	const bool bSelf = !Self.IsNull() && Scripts->WantsAnimationEvents(Self);
	const bool bFurniture = !FurnitureReference.IsNull() && Scripts->WantsAnimationEvents(FurnitureReference);
	if (!bSelf && !bFurniture) return;
	// Once each in 40 ms: a shot's body clip and its weapon slave clip both carry weaponFire (in one frame or the
	// next), and scripts that toggle on it (PreWar Binoculars' zoom and night vision) flipped twice, back to where
	// they were. (The fastest automatics fire every 60 ms or so: each of their shots still comes through.)
	const double Now = GetWorld()->GetTimeSeconds();
	TArray<FName> Once;
	for (const FName& E : Raised)
	{
		double& Last = ScriptEventTimes.FindOrAdd(E, -1.0);
		if (Last >= 0.0 && Now - Last < 0.04) continue;
		Last = Now;
		Once.Add(E);
	}
	for (const FName& E : Once)
	{
		if (bSelf) Scripts->OnAnimationEvent(Self, E.ToString());
		if (bFurniture) Scripts->OnAnimationEvent(FurnitureReference, E.ToString());
	}
}

void ACECharacter::UseFurniture(const FFormKey& Base, const FTransform& Reference, const FFormKey& InFurnitureReference, bool bFirstFree)
{
	if (!HasAuthority() || IsUsingFurniture() || bNoClip) return;
	FurnitureReference = InFurnitureReference;
	FurnitureInUse = FCEFormRef(InFurnitureReference);
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData Record;
	FFurnitureInfo Furniture;
	if (!Data || !Data->GetDatabase().Read(Base, Record, Error) || !CEData::DecodeFurniture(Record, Furniture))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Furniture %s can't be read"), *Base.ToString());
		return;
	}
	// The free marker nearest the feet (one user at a time per piece for now).
	const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	int32 Best = INDEX_NONE;
	FTransform BestMarker;
	FString TakenBy;
	for (int32 i = 0; i < Furniture.Markers.Num(); ++i)
	{
		if (!Furniture.IsMarkerActive(i)) continue;
		// Snapped in by a script: the first free place. Scene furniture lists its main place first, the ones with
		// their own keyword after (the Kellogg memory's pod: the spouse inside at 0, Kellogg and the agent outside);
		// the nearest put the spouse on the agent's place and the agent then took the pod.
		if (bFirstFree && Best != INDEX_NONE) continue;
		const FFurnitureMarker& M = Furniture.Markers[i];
		// Marker heading: clockwise from the object's +Y (game), so facing (sin, cos); in Unreal (Y mirrored) that's yaw heading - 90.
		FTransform Marker = FTransform(FRotator(0.0, FMath::RadiansToDegrees(double(M.Heading)) - 90.0, 0.0), CEWorld::ToUnrealPosition(M.Offset)) * Reference;
		Marker.SetScale3D(FVector::OneVector);
		// Someone else is on this one. A player comes first: an NPC there gets up (the game seats the player before
		// anyone's package runs; here the spouse's mirror package could put them at the player's mirror first).
		bool bTaken = false;
		for (TActorIterator<ACECharacter> It(GetWorld()); It && !bTaken; ++It)
		{
			if (*It == this || It->FurnitureBase.ToKey().IsNull() || FVector::DistSquared(It->FurnitureMarker.GetLocation(), Marker.GetLocation()) >= 20.0 * 20.0) continue;
			if (!IsNpc() && It->IsNpc())
			{
				UE_LOG(LogCEWorld, Log, TEXT("Furniture %s: %s gets up for the player"), *Furniture.EditorId, *It->GetScriptReference().ToString());
				It->StandAsideFromFurniture();
				continue;
			}
			bTaken = true;
			TakenBy = It->GetScriptReference().ToString();
		}
		if (bTaken) continue;
		if (Best == INDEX_NONE || bFirstFree || FVector::DistSquared(Marker.GetLocation(), Feet) < FVector::DistSquared(BestMarker.GetLocation(), Feet))
		{
			Best = i;
			BestMarker = Marker;
		}
	}
	if (Best == INDEX_NONE)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Furniture %s (%s): no free marker%s"), *Furniture.EditorId, *Base.ToString(),
			TakenBy.IsEmpty() ? TEXT(" (none active)") : *FString::Printf(TEXT(" (%s is on it)"), *TakenBy));
		return;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Furniture %s: marker %d of %d (type %d) at %s yaw %.0f"), *Furniture.EditorId, Best, Furniture.Markers.Num(),
		int32(Furniture.Markers[Best].Type), *BestMarker.GetLocation().ToCompactString(), BestMarker.Rotator().Yaw);
	if (!IdleEditorId.IsEmpty()) IdleEditorId.Reset();
	FurnitureBase = FCEFormRef(Base);
	FurnitureMarker = BestMarker;
	FurnitureMarkerIndex = uint8(FMath::Clamp(Best, 0, 255));
	++FurnitureSerial;
	bFurnitureDirty = true; // the server's own copy; clients get it through OnRep_Furniture
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->NotifyFurniture(GetScriptReference(), FurnitureReference, true);
}

void ACECharacter::LeaveFurniture()
{
	if (!HasAuthority() || FurnitureBase.ToKey().IsNull()) return;
	FurnitureBase = FCEFormRef();
	++FurnitureSerial;
	bFurnitureDirty = true;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->NotifyFurniture(GetScriptReference(), FurnitureReference, false);
}

void ACECharacter::ServerLeaveFurniture_Implementation()
{
	LeaveFurniture();
}

void ACECharacter::StartFurniture()
{
	if (!Behavior) return;
	FCEBehaviorRuntime& B = *Behavior;
	if (FurnitureBase.ToKey().IsNull() && bFurnitureStatic)
	{
		// Getting up from furniture sat in without a third-person graph: its first-person exit plays out first (scripts
		// wait on what it raises), else straight out.
		if (bFirstPersonFurniture && FirstPerson)
		{
			if (FirstPersonExitTime < 0.f)
			{
				if (!PerformActionOn(*FirstPerson, TEXT("ActionInteractionExit"))) { FirstPerson->SendEvent(TEXT("standStart")); MirrorToFurniture(TEXT("standStart")); }
				FirstPersonExitTime = 0.f;
			}
			return;
		}
		FinishStaticFurniture();
		return;
	}
	if (FurnitureBase.ToKey().IsNull())
	{
		// Getting up: the furniture graph's exit (from sitting; an unfinished sit finishes first).
		if (FurnitureState == EFurnitureState::Entering) { B.SendEvent(TEXT("sitStop")); MirrorToFurniture(TEXT("sitStop")); }
		if (FurnitureState == EFurnitureState::Entering || FurnitureState == EFurnitureState::Seated)
		{
			B.Update(0.f); // let an unfinished sit settle before the exit is picked
			if (!PerformAction(TEXT("ActionInteractionExit"))) { B.SendEvent(TEXT("standStart")); MirrorToFurniture(TEXT("standStart")); }
			FurnitureState = EFurnitureState::Exiting;
			FurnitureTime = 0.f;
			bFurnitureAnchored = false;
		}
		return;
	}
	if (FurnitureState != EFurnitureState::None) return;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData Record;
	FFurnitureInfo Furniture;
	if (!Data || !Data->GetDatabase().Read(FurnitureBase.ToKey(), Record, Error) || !CEData::DecodeFurniture(Record, Furniture)) return;
	// The actor's keywords as they are now (a script or an alias may have given some since it was built).
	ResolveActorKeywords();
	// The race's furniture subgraph for this furniture's keywords (chairs, beds, workbenches...).
	TArray<FString> Keywords;
	for (const FFormKey& Key : Furniture.Keywords)
	{
		FRecordData Keyword;
		if (Data->GetDatabase().Read(Key, Keyword, Error)) Keywords.Add(Keyword.GetString(CEData::MakeTag("EDID")));
	}
	// The marker's own keyword too (which place it is: a chair's side, a scene pod's Kellogg or agent place).
	if (Furniture.Markers.IsValidIndex(FurnitureMarkerIndex) && !Furniture.Markers[FurnitureMarkerIndex].Keyword.IsNull())
	{
		FRecordData Keyword;
		if (Data->GetDatabase().Read(Furniture.Markers[FurnitureMarkerIndex].Keyword, Keyword, Error)) Keywords.AddUnique(Keyword.GetString(CEData::MakeTag("EDID")));
	}
	const TArray<FString>& Actor = ActorKeywords;
	FCEActorBehavior Setup;
	if (!CEWorld::ResolveBehavior(*Data, Appearance, Actor, Keywords, FRaceSubgraph::ERole::Furniture, false, Setup, Error))
	{
		if (IsNpc())
		{
			// An NPC whose race has no animation for it (a radroach and a chair, or the Pip-Boy pickup) doesn't use
			// it: sat in without animation it would only hold the marker the player needs.
			UE_LOG(LogCEWorld, Log, TEXT("Furniture %s: %s; not used"), *Furniture.EditorId, *Error);
			FurnitureAnimatable.Add(FurnitureBase.ToKey(), false);
			LeaveFurniture();
			return;
		}
		// No graph to play it with: sit at the marker as is, so scripts that seat the player (MQ101's cryopod) still
		// hold, and getting up still works.
		// Furniture only the first person animates (the cryopod, the Pip-Boy plug-in console): play it on the
		// first-person graph, whose events scripts wait on.
		FCEActorBehavior FirstSetup;
		FString FirstError;
		bFirstPersonFurniture = !IsNpc() && EnsureFirstPersonGraph()
			&& CEWorld::ResolveBehavior(*Data, Appearance, Actor, Keywords, FRaceSubgraph::ERole::Furniture, true, FirstSetup, FirstError);
		FirstPersonExitTime = -1.f;
		if (bFirstPersonFurniture)
		{
			*FirstPersonFolders = FirstSetup.AnimationFolders;
			FirstPerson->SetSwapGraph(FirstSetup.Subgraph);
			FirstPersonFurnitureGraph = FirstSetup.Subgraph;
			FurnitureKeywords = Keywords;
			if (!PerformActionOn(*FirstPerson, TEXT("ActionInteractionEnter"))) { FirstPerson->SendEvent(TEXT("sitStartFromStand")); MirrorToFurniture(TEXT("sitStartFromStand")); }
		}
		UE_LOG(LogCEWorld, Log, TEXT("Furniture %s: %s; seated without animation%s"), *Furniture.EditorId, *Error,
			bFirstPersonFurniture ? *FString::Printf(TEXT(", first-person subgraph %s (keywords %s; folders %s)"), *FirstSetup.Subgraph, *FString::Join(Keywords, TEXT(",")),
				*FString::Join(FirstSetup.AnimationFolders, TEXT(", "))) : TEXT(""));
		if (bIdleActive) EndIdle(true);
		GetCharacterMovement()->StopMovementImmediately();
		GetCharacterMovement()->DisableMovement();
		SetActorEnableCollision(false);
		SetFeetTransform(FurnitureMarker);
		bFurnitureStatic = true;
		FurnitureState = EFurnitureState::Seated;
		FurnitureTime = 0.f;
		return;
	}
	if (bIdleActive) EndIdle(true);
	FurnitureSubgraph = Setup.Subgraph;
	FurnitureFolders = Setup.AnimationFolders;
	*ActiveFolders = FurnitureFolders;
	B.SetSwapGraph(FurnitureSubgraph);
	FurnitureKeywords = Keywords;
	FurnitureEntryType = 0x10; // from standing (walk-in entries from the side or back: later)
	ConditionRandom.Initialize(int32(FurnitureSerial));
	if (!PerformAction(TEXT("ActionInteractionEnter"))) { B.SendEvent(TEXT("sitStartFromStand")); MirrorToFurniture(TEXT("sitStartFromStand")); }
	// The animation places the body from here on: no walking, no capsule in the furniture's way, the view free.
	UCharacterMovementComponent* Move = GetCharacterMovement();
	Move->StopMovementImmediately();
	Move->DisableMovement();
	SetActorEnableCollision(false);
	bUseControllerRotationYaw = false;
	FurnitureState = EFurnitureState::Entering;
	FurnitureTime = 0.f;
	bFurnitureAnchored = false;
	bFurnitureLeaveSent = false;
	UE_LOG(LogCEWorld, Log, TEXT("Furniture %s: subgraph %s (%d animation folders; keywords %s)"), *Furniture.EditorId, *Setup.Subgraph,
		Setup.AnimationFolders.Num(), *FString::Join(Keywords, TEXT(", ")));
}

void ACECharacter::SetFeetTransform(const FTransform& Feet)
{
	SetActorLocationAndRotation(Feet.GetLocation() + FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight()),
		FRotator(0.0, Feet.Rotator().Yaw, 0.0), false, nullptr, ETeleportType::TeleportPhysics);
}

void ACECharacter::UpdateFurniture(const FCEBehaviorPose& Pose, float DeltaSeconds)
{
	if (FurnitureState == EFurnitureState::None) return;
	FurnitureTime += DeltaSeconds;
	if (FurnitureState == EFurnitureState::Seated)
	{
		SetFeetTransform(FurnitureMarker);
		return;
	}
	// The enter or exit clip playing, which carries the body (its root motion) between standing and the marker.
	const bool bEntering = FurnitureState == EFurnitureState::Entering;
	const FCEAnimClip* Clip = nullptr;
	float Time = 0.f;
	for (const FCEBehaviorPose::FNode& Node : Pose.Nodes)
	{
		if (Node.Kind != FCEBehaviorPose::EKind::Clip || !Node.Clip || Node.Clip->RootMotion.Num() < 2) continue;
		const FString Name = FPaths::GetBaseFilename(Node.Clip->Path);
		if (Name.Contains(bEntering ? TEXT("Enter") : TEXT("Exit")))
		{
			Clip = Node.Clip.Get();
			Time = Node.Time;
			break;
		}
	}
	const FTransform Feet(FRotator(0.0, GetActorRotation().Yaw, 0.0),
		GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight()));
	if (Clip)
	{
		if (!bFurnitureAnchored)
		{
			// Entering ends on the marker: start where the clip's whole motion, undone, leads back from it. Exiting starts here.
			FurnitureAnchor = bEntering ? Clip->SampleRoot(Clip->Duration).Inverse() * FurnitureMarker : Feet;
			FurnitureEase = Feet.GetLocation() - FurnitureAnchor.GetLocation();
			FurnitureEase.Z = 0.0;
			bFurnitureAnchored = true;
		}
		FurnitureEase *= FMath::Exp(-DeltaSeconds * 8.f);
		FTransform Now = Clip->SampleRoot(Time) * FurnitureAnchor;
		Now.AddToTranslation(FurnitureEase);
		SetFeetTransform(Now);
		if (Time < Clip->Duration - 0.02f) return;
	}
	else if (FurnitureTime < 3.f)
	{
		return; // its clip hasn't started (or loaded) yet
	}
	if (bEntering)
	{
		SetFeetTransform(FurnitureMarker);
		Behavior->SendEvent(TEXT("sitStop"));
		MirrorToFurniture(TEXT("sitStop"));
		FurnitureState = EFurnitureState::Seated;
		StartFurnitureSyncIdle();
	}
	else EndFurniture();
}

void ACECharacter::StartFurnitureSyncIdle()
{
	// Furniture for several with an animation they play together (the Kellogg scene's cryopod: the spouse, Kellogg and
	// the Institute agent each have a syncidle): once every place is filled and everyone has sat down, all of them
	// start it at once (the furniture graph's syncIdleStart). What they raise along it drives the scene.
	if (!HasAuthority() || FurnitureReference.IsNull()) return;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData Record;
	FFurnitureInfo Furniture;
	if (!Data || !Data->GetDatabase().Read(FurnitureBase.ToKey(), Record, Error) || !CEData::DecodeFurniture(Record, Furniture)) return;
	int32 Places = 0;
	for (int32 i = 0; i < Furniture.Markers.Num(); ++i) Places += Furniture.IsMarkerActive(i) ? 1 : 0;
	if (Places < 2) return;
	TArray<ACECharacter*> Users;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (It->FurnitureReference != FurnitureReference || It->FurnitureBase.ToKey().IsNull()) continue;
		if (It->FurnitureState != EFurnitureState::Seated) return; // someone still getting in
		Users.Add(*It);
	}
	if (Users.Num() < Places) return;
	const FDataVfs& Vfs = Data->GetVfs();
	for (ACECharacter* User : Users)
	{
		bool bSync = false;
		for (const FString& Folder : User->FurnitureFolders) bSync |= Vfs.FindPaths(Folder, TEXT("/syncidle.hkx")).Num() > 0;
		if (!bSync) return; // not furniture that plays together
	}
	UE_LOG(LogCEWorld, Log, TEXT("Furniture %s (%s): all %d places filled; they start their synced idle"), *Furniture.EditorId, *FurnitureReference.ToString(), Users.Num());
	for (ACECharacter* User : Users) User->PlayGraphEvent(FName(TEXT("syncIdleStart")));
	MirrorToFurniture(TEXT("syncIdleStart"));
}

FVector ACECharacter::StandUpSpot(bool bAside) const
{
	// Out in front suits a seat (it faces the room); a marker facing a sink, mirror or counter has that in front of it.
	// The first place the body fits, reached from the marker without passing through anything.
	const FVector At = FurnitureMarker.GetLocation();
	const FVector Forward = FurnitureMarker.GetRotation().GetForwardVector();
	const FVector Right = FurnitureMarker.GetRotation().GetRightVector();
	const FVector Candidates[] = { At + Forward * 70.0, At, At - Forward * 50.0, At - Forward * 80.0, At + Right * 60.0, At - Right * 60.0,
		At - Forward * 60.0 + Right * 60.0, At - Forward * 60.0 - Right * 60.0 };
	const UCapsuleComponent* Capsule = GetCapsuleComponent();
	const float Half = Capsule->GetScaledCapsuleHalfHeight();
	const FCollisionShape Shape = FCollisionShape::MakeCapsule(Capsule->GetScaledCapsuleRadius() - 2.f, Half - 4.f);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEStandUp), false, this);
	FCollisionResponseParams Responses;
	Capsule->InitSweepCollisionParams(Params, Responses);
	const ECollisionChannel Channel = Capsule->GetCollisionObjectType();
	const FVector Waist(0.0, 0.0, Half);
	for (const FVector& Feet : Candidates)
	{
		if (bAside && Feet == At) continue;
		const FVector Centre = Feet + FVector(0.0, 0.0, Half + 4.0);
		if (GetWorld()->OverlapBlockingTestByChannel(Centre, FQuat::Identity, Channel, Shape, Params, Responses)) continue;
		if (Feet != At && GetWorld()->LineTraceTestByChannel(At + Waist, Feet + Waist, Channel, Params, Responses)) continue;
		return Feet;
	}
	return bAside ? At - Forward * 80.0 : At;
}

void ACECharacter::DropOutOfFurniture()
{
	if (!IsUsingFurniture()) return;
	LeaveFurniture();
	bFurnitureStatic = false;
	bFirstPersonFurniture = false;
	FirstPersonExitTime = -1.f;
	EndFurniture();
}

void ACECharacter::StandAsideFromFurniture()
{
	if (!HasAuthority() || !IsUsingFurniture()) return;
	const FVector Spot = StandUpSpot(true);
	LeaveFurniture();
	bFurnitureStatic = false;
	bFirstPersonFurniture = false;
	FirstPersonExitTime = -1.f;
	EndFurniture();
	SetFeetTransform(FTransform(FurnitureMarker.GetRotation(), Spot));
}

void ACECharacter::FinishStaticFurniture()
{
	SetFeetTransform(FTransform(FurnitureMarker.GetRotation(), StandUpSpot()));
	if (!bFirstPersonFurniture)
	{
		// No graph played it at all: give scripts the notifications a played exit raises (the cryopod's exitStop moves
		// MQ102 to stage 2; its first-person camera's CameraOverrideStop, after the exit as the camera's blend out
		// would end, on to stage 1).
		ForwardGraphEvents({ FName(TEXT("exitStart")), FName(TEXT("exitStop")) });
		FTimerHandle Handle;
		GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this]() { ForwardGraphEvents({ FName(TEXT("CameraOverrideStop")) }); }), 1.f, false);
	}
	else if (FirstPerson)
	{
		FirstPerson->SetSwapGraph(FirstPersonSubgraph);
		*FirstPersonFolders = FirstPersonDefaultFolders;
		// What the furniture graph raises on leaving (CameraOverrideStop: MQ102 gives the player back the controls on
		// it) goes to scripts now: from the next frame first-person events the body's graph also knows are dropped.
		const TArray<FName> Leaving = FirstPerson->TakeEmitted();
		if (Leaving.Num() && CVarBehaviorLog.GetValueOnGameThread())
		{
			FString List;
			for (const FName& E : Leaving) List += TEXT(" ") + E.ToString();
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour (first person): leaving the furniture graph | raised:%s"), *List);
		}
		ForwardGraphEvents(Leaving);
	}
	bFurnitureStatic = false;
	bFirstPersonFurniture = false;
	FirstPersonExitTime = -1.f;
	EndFurniture();
}

void ACECharacter::EndFurniture()
{
	FurnitureState = EFurnitureState::None;
	FurnitureReference = FFormKey();
	if (HasAuthority()) FurnitureInUse = FCEFormRef();
	FurnitureKeywords.Reset();
	bFurnitureAnchored = false;
	if (Behavior)
	{
		const bool bSwimming = GetCharacterMovement()->IsSwimming();
		*ActiveFolders = bSwimming ? SwimFolders : StanceFolders;
		Behavior->SetSwapGraph(bSwimming ? SwimSubgraph : StanceSubgraph);
		if (bRelaxedFists) Behavior->SendEvent(TEXT("g_archetypeRelaxedStateStartInstant"));
	}
	SetActorEnableCollision(true);
	// On the floor where the exit left the feet (a clip's last step can end a little under it: walking would find no
	// floor there and fall through the house).
	FVector Floor;
	if (FindFloorUnderFeet(Floor)) PlaceFeetAt(Floor);
	GetCharacterMovement()->SetMovementMode(MOVE_Walking);
	bUseControllerRotationYaw = true;
	// Stood up facing away from the furniture: the view turns with the body, so the player isn't left looking back at it.
	if (Controller && IsLocallyControlled())
	{
		FRotator View = Controller->GetControlRotation();
		View.Yaw = GetActorRotation().Yaw;
		Controller->SetControlRotation(View);
	}
}

void ACECharacter::SyncScriptRace()
{
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || !Appearance.IsSet()) return;
	const FFormKey Want = Scripts->GetScriptRace(ScriptLookReference());
	if (Want == AppliedScriptRace) return;
	if (AppliedScriptRace.IsNull()) OwnRace = Appearance.Race.ToKey();
	AppliedScriptRace = Want;
	FCEAppearance Look = Appearance;
	Look.Race = FCEFormRef(Want.IsNull() ? OwnRace : Want);
	UE_LOG(LogCEWorld, Log, TEXT("Body %s: race %s (scripts' SetRace)"), *GetScriptReference().ToString(), *Look.Race.ToKey().ToString());
	SetAppearance(Look);
	RefreshRaceCombat();
}

void ACECharacter::SetScriptGraphVariable(FName Variable, uint8 Type, float Value)
{
	if (!HasAuthority() || Variable.IsNone()) return;
	FCEScriptGraphVariable* Found = ScriptGraphVariables.FindByPredicate([&](const FCEScriptGraphVariable& V) { return V.Name == Variable; });
	if (!Found)
	{
		Found = &ScriptGraphVariables.AddDefaulted_GetRef();
		Found->Name = Variable;
	}
	Found->Type = Type;
	Found->Value = Value;
	++ScriptGraphSerial;
	// (Into the graph now, too: an event sent in the same breath reads it.)
	if (Behavior.IsValid())
	{
		if (Type == 0) Behavior->SetFloat(Variable, Value);
		else if (Type == 1) Behavior->SetInt(Variable, FMath::RoundToInt(Value));
		else Behavior->SetBool(Variable, Value != 0.f);
	}
}

TOptional<float> ACECharacter::GetGraphVariable(FName Variable) const
{
	if (!Behavior.IsValid() || !Behavior->Has(Variable)) return {};
	return float(Behavior->Get(Variable));
}

void ACECharacter::PlayAction(const FString& Action)
{
	if (!HasAuthority() || !Behavior) return;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	const FFormKey Key = Data->GetDatabase().FindByEditorId(CEData::MakeTag("AACT"), Action);
	ConditionRandom.Initialize(int32(FPlatformTime::Cycles()));
	FCEIdleTree::FPick Pick;
	if (Key.IsNull() || !PickIdle(Key, Pick))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Action %s: no idle for the running graphs"), *Action);
		return;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Action %s: picked %s"), *Action, *Pick.Info->EditorId);
	if (Pick.Info->EditorId.IsEmpty())
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Action %s: the picked idle %s has no editor ID to sync by"), *Action, *Pick.Idle.ToString());
		return;
	}
	PlayIdle(Pick.Info->EditorId); // everyone plays the server's pick
}

bool ACECharacter::PerformAction(const FString& Action)
{
	if (!Behavior) return false;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return false;
	const FFormKey Key = Data->GetDatabase().FindByEditorId(CEData::MakeTag("AACT"), Action);
	FCEIdleTree::FPick Pick;
	if (Key.IsNull() || !PickIdle(Key, Pick))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Action %s: no idle for the running graphs"), *Action);
		return false;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Action %s: %s (event %s)"), *Action, *Pick.Info->EditorId, *Pick.Event);
	ApplyIdle(Pick);
	return true;
}

bool ACECharacter::PerformActionOn(FCEBehaviorRuntime& Graph, const FString& Action)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	const FFormKey Key = Data ? Data->GetDatabase().FindByEditorId(CEData::MakeTag("AACT"), Action) : FFormKey();
	FCEIdleTree::FPick Pick;
	if (Key.IsNull() || !PickIdle(Key, Pick, true, &Graph)) return false;
	UE_LOG(LogCEWorld, Log, TEXT("Action %s (first person): %s (event %s)"), *Action, *Pick.Info->EditorId, *Pick.Event);
	Graph.SendEvent(*Pick.Event);
	MirrorToFurniture(Pick.Event);
	return true;
}

FName ACECharacter::ResolveActionEvent(const FString& Action)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	const FFormKey Key = Data ? Data->GetDatabase().FindByEditorId(CEData::MakeTag("AACT"), Action) : FFormKey();
	FCEIdleTree::FPick Pick;
	if (Key.IsNull() || !Behavior || !PickIdle(Key, Pick, true, Behavior.Get()) || Pick.Event.IsEmpty()) return NAME_None;
	return FName(*Pick.Event);
}

bool ACECharacter::PickIdle(const FFormKey& Root, FCEIdleTree::FPick& Out, bool bFilterGraphs, const FCEBehaviorRuntime* Graph)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data || !Behavior) return false;
	if (!Graph) Graph = Behavior.Get();
	const FFormDatabase& Db = Data->GetDatabase();
	return Data->GetIdleTree().Pick(Root, [&](const FIdleInfo& Idle)
	{
		// Idles are for one behaviour graph: only those for a graph this character runs.
		const bool bLog = CVarLogIdlePicks.GetValueOnGameThread();
		if (bFilterGraphs && !Idle.BehaviorGraph.IsEmpty() && !Graph->IsGraphActive(Idle.BehaviorGraph))
		{
			if (bLog) UE_LOG(LogCEWorld, Log, TEXT("  idle %s: for graph %s"), *Idle.EditorId, *FPaths::GetCleanFilename(Idle.BehaviorGraph));
			return false;
		}
		FString Values;
		const bool bHolds = CEData::EvaluateConditions(Idle.Conditions, [&](const FCondition& C)
		{
			const float V = ConditionValue(C);
			if (bLog) Values += FString::Printf(TEXT(" f%d(%s)=%g"), int32(C.Function), C.StringParam1.IsEmpty() ? *EditorIdOf(C.Param1Form) : *C.StringParam1, V);
			return V;
		},
			[&](const FFormKey& Global)
			{
				FRecordData Record;
				FString ReadError;
				float Value = 0.f;
				return Db.Read(Global, Record, ReadError) && CEData::DecodeGlobal(Record, Value) ? Value : 0.f;
			});
		if (bLog) UE_LOG(LogCEWorld, Log, TEXT("  idle %s: %s%s"), *Idle.EditorId, bHolds ? TEXT("holds") : TEXT("fails"), *Values);
		return bHolds;
	}, Out);
}

void ACECharacter::ApplyIdle(const FCEIdleTree::FPick& Pick)
{
	if (Pick.Info && !Pick.Info->AnimationFile.IsEmpty()) Behavior->SetDynamicAnimation(LoadIdleAnimation(Pick.Info->AnimationFile));
	Behavior->SendEvent(*Pick.Event);
	MirrorToFurniture(Pick.Event);
}

TSharedPtr<const FCEAnimClip> ACECharacter::LoadIdleAnimation(const FString& AnimationFile)
{
	if (AnimationFile.IsEmpty()) return nullptr;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Data || !Cache) return nullptr;
	const FDataVfs& Vfs = Data->GetVfs();
	const TArray<FString> Files = CEWorld::ResolveIdleAnimation(AnimationFile, ActiveFolders ? *ActiveFolders : TArray<FString>(),
		[&Vfs](const FString& Prefix, const FString& Suffix) { return Vfs.FindPaths(Prefix, Suffix); },
		[&Vfs](const FString& Path) { return Vfs.Exists(Path); });
	if (Files.IsEmpty())
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Idle animation %s: no such file"), *AnimationFile);
		return nullptr;
	}
	// One of the matches, the same on every machine (the stream is seeded from what replicates).
	return Cache->GetAnimation(Files[ConditionRandom.RandRange(0, Files.Num() - 1)], BodySkeleton);
}

FString ACECharacter::GetDisplayName(const FCEGameData& Data, bool bGivenName) const
{
	// A name scripts or the player gave it (Actor.SetName, Rename Anything's setname) first.
	if (const ACEGameState* State = bGivenName && GetWorld() ? GetWorld()->GetGameState<ACEGameState>() : nullptr)
	{
		const FString Given = State->GivenNameOf(GetActorReference(), IsNpc() ? GetActorBase() : FFormKey());
		if (!Given.IsEmpty()) return Given;
	}
	// The name is base data: from the template when the NPC uses its base data (the same pick as its looks).
	const uint32 Seed = GetTypeHash(GetActorReference());
	for (const uint16 Part : { uint16(FNpcInfo::UseBaseData), uint16(FNpcInfo::UseTraits), uint16(0) })
	{
		FRecordData Record;
		FString Error;
		const FFormKey Npc = CEWorld::ResolveNpc(Data, GetActorBase(), Part, Seed, GetListLevel());
		if (Npc.IsNull() || !Data.GetDatabase().Read(Npc, Record, Error)) continue;
		const FString Name = Data.GetText(Record, CEData::MakeTag("FULL"));
		if (!Name.IsEmpty()) return Name;
	}
	return FString();
}

const FString& ACECharacter::EditorIdOf(const FFormKey& Form)
{
	if (const FString* Found = FormEditorIds.Find(Form)) return *Found;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData Record;
	FString Name;
	if (Data && !Form.IsNull() && Data->GetDatabase().Read(Form, Record, Error)) Name = Record.GetString(CEData::MakeTag("EDID"));
	return FormEditorIds.Add(Form, Name);
}

float ACECharacter::ConditionValue(const FCondition& C)
{
	return BodyConditionValue(C).Get(0.f);
}

TOptional<float> ACECharacter::BodyConditionValue(const FCondition& C)
{
	// GetWithinPackageLocation(input): whether the subject (this, or the reference it's run on: the player, for
	// Codsworth's greeting) is within one of its current package's location inputs. Unknown before, it held always:
	// Codsworth set off from his hedges to greet the player wherever they were.
	if (C.Function == 325 && (C.RunOn == 0 || C.RunOn == 2) && AiPackages.IsValidIndex(ActivePackage))
	{
		const AActor* Who = this;
		if (C.RunOn == 2)
		{
			Who = nullptr;
			for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
			{
				if (It->GetScriptReference() == C.Reference) { Who = *It; break; }
			}
			if (!Who) return 0.f; // not here, so not there
		}
		const FPackageInfo& P = AiPackages[ActivePackage];
		const FPackageInput* In = P.Inputs.FindByPredicate([&](const FPackageInput& I) { return I.Index == int32(C.Param1); });
		FVector Centre;
		double Radius = 0.0;
		if (!In || In->Location.Type == FPackageLocation::None || !ResolveLocation(In->Location, Centre, Radius, P.OwnerQuest)) return {};
		return FVector::Dist(Who->GetActorLocation(), Centre) <= FMath::Max(Radius, 100.0) ? 1.f : 0.f;
	}
	// What the body itself knows of (on this character): unset for the rest, which the scripts' conditions answer.
	if (C.RunOn != 0) return {};
	const auto HasName = [&](const TArray<FString>& Names) { return Names.ContainsByPredicate([&](const FString& N) { return N.Equals(EditorIdOf(C.Param1Form), ESearchCase::IgnoreCase); }) ? 1.f : 0.f; };
	switch (EConditionFunction(C.Function))
	{
	case EConditionFunction::GetRandomPercent: return ConditionRandom.FRandRange(0.f, 100.f);
	case EConditionFunction::GetIsID:
		return C.Param1Form == (IsNpc() ? ActorBase.ToKey() : FFormKey(FName(TEXT("Fallout4.esm")), 0x7)) || C.Param1Form == KeywordNpc ? 1.f : 0.f;
	case EConditionFunction::GetIsRace: return C.Param1Form == Appearance.Race.ToKey() ? 1.f : 0.f;
	case EConditionFunction::HasKeyword: return HasName(ActorKeywords);
	case EConditionFunction::CurrentFurnitureHasKeyword: return HasName(FurnitureKeywords);
	case EConditionFunction::IsFurnitureEntryType:
	case EConditionFunction::IsFurnitureExitType: return (C.Param1 & FurnitureEntryType) ? 1.f : 0.f;
	case EConditionFunction::GetSitting:
		// 0 not sitting, 2 sitting down, 3 sitting, 4 getting up.
		return FurnitureState == EFurnitureState::Entering ? 2.f : FurnitureState == EFurnitureState::Seated ? 3.f : FurnitureState == EFurnitureState::Exiting ? 4.f : 0.f;
	case EConditionFunction::IsSwimming: return GetCharacterMovement()->IsSwimming() ? 1.f : 0.f;
	case EConditionFunction::IsSneaking: return IsSneaking() ? 1.f : 0.f;
	case EConditionFunction::IsWeaponMagicOut: return bWeaponDrawn && !bBehaviorSwimming && FurnitureState == EFurnitureState::None ? 1.f : 0.f;
	case EConditionFunction::GetValue:
	{
		// Limb conditions and action points aren't modelled: full. Health as combat has it; the rest (aggression, which
		// an ambusher's script raises when it's sprung; suspicion...) as scripts set them.
		const FString& Value = EditorIdOf(C.Param1Form);
		if (Value == TEXT("ActionPoints")) return ActionPointsNow();
		if (Value.EndsWith(TEXT("Condition"))) return 100.f;
		if (Value == TEXT("Health")) return Health;
		const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		const float V = Scripts ? Scripts->GetActorValue(GetScriptReference(), C.Param1Form) : 0.f;
		if (CVarAILogConditions.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: GetValue %s (%s) = %g"), *GetScriptReference().ToString(), *C.Param1Form.ToString(), *Value, V);
		return V;
	}
	case EConditionFunction::HasLinkedRef: return GetLinkedReference(C.Param1Form).IsNull() ? 0.f : 1.f;
	case EConditionFunction::GetGraphVariableInt:
	case EConditionFunction::GetGraphVariableFloat: return Behavior ? float(Behavior->Get(FName(*C.StringParam1))) : 0.f;
	default: return {};
	}
}

void ACECharacter::EndIdle(bool bSendStop)
{
	bIdleActive = false;
	if (Behavior)
	{
		if (bSendStop) Behavior->SendEvent(TEXT("idleStop"));
		Behavior->SetDynamicAnimation(nullptr);
	}
	if (HasAuthority() && !IdleEditorId.IsEmpty()) IdleEditorId.Reset(); // everyone's copy ends too
}

void ACECharacter::UpdateBehavior(UCEAnimInstance& Anim, float DeltaSeconds)
{
	FCEBehaviorRuntime& B = *Behavior;
	const UCharacterMovementComponent* Move = GetCharacterMovement();
	const FVector Velocity = GetVelocity();
	const float Speed = float(Velocity.Size2D() / CEWorld::UnitsToCm); // game units / s

	// Direction of travel relative to facing, a fraction of a turn clockwise (0 ahead, 0.25 right); kept while still.
	const FRotator Facing(0.0, GetActorRotation().Yaw, 0.0);
	if (Speed > 5.f)
	{
		const double Angle = FMath::RadiansToDegrees(FMath::Atan2(Velocity | FRotationMatrix(Facing).GetUnitAxis(EAxis::Y), Velocity | Facing.Vector()));
		BehaviorDirection = float(FMath::Fmod(Angle / 360.0 + 1.0, 1.0));
	}
	// Turning: degrees a second, positive to the left (the game's sense), smoothed for the leaning blends.
	const float Yaw = float(GetActorRotation().Yaw);
	const float TurnRate = DeltaSeconds > 0.f ? -FMath::FindDeltaAngleDegrees(BehaviorYaw, Yaw) / DeltaSeconds : 0.f;
	BehaviorYaw = Yaw;
	BehaviorTurn = FMath::FInterpTo(BehaviorTurn, FMath::Clamp(TurnRate, -360.f, 360.f), DeltaSeconds, 6.f);
	// The look's (the aim's pitch too), damped: the weapon trails a turn and settles after it (the graphs' look-offset
	// blends run -800..800). Positive: turning right, looking down (the game's angles: a right turn plays its
	// WPNTurnRight additive, the weapon trailing to the left).
	{
		const float Pitch = float(FRotator::NormalizeAxis(GetBaseAimRotation().Pitch));
		const float PitchRate = DeltaSeconds > 0.f ? -FMath::FindDeltaAngleDegrees(BehaviorPitch, Pitch) / DeltaSeconds : 0.f;
		BehaviorPitch = Pitch;
		const float Damp = CVarLookSwayDamp.GetValueOnGameThread(), Gain = CVarLookSway.GetValueOnGameThread();
		BehaviorTurnDamped = FMath::FInterpTo(BehaviorTurnDamped, FMath::Clamp(-TurnRate * Gain, -800.f, 800.f), DeltaSeconds, Damp);
		BehaviorPitchDamped = FMath::FInterpTo(BehaviorPitchDamped, FMath::Clamp(PitchRate * Gain, -800.f, 800.f), DeltaSeconds, Damp);
	}

	// Movement-type graphs (relaxed, swimming) have forward clips only: the body turns toward where it's going, and
	// going backwards it faces forward and plays them in reverse. Standing, it faces the way the player does.
	const bool bTurnToTravel = Move->IsSwimming() || StanceSubgraph == SwimSubgraph;
	float Rate = 1.f;
	{
		float Target = 0.f;
		if (bTurnToTravel && Speed > 15.f)
		{
			const float Travel = BehaviorDirection > 0.5f ? (BehaviorDirection - 1.f) * 360.f : BehaviorDirection * 360.f; // -180..180, + right
			bBodyReversed = FMath::Abs(Travel) > (bBodyReversed ? 105.f : 125.f); // strafing (90) never reverses
			Target = bBodyReversed ? FRotator::NormalizeAxis(Travel + 180.f) : Travel;
		}
		else if (Speed <= 15.f) bBodyReversed = false;
		if (!bTurnToTravel) bBodyReversed = false;
		BodyYaw = FRotator::NormalizeAxis(BodyYaw + FRotator::NormalizeAxis(Target - BodyYaw) * float(1.0 - FMath::Exp(-DeltaSeconds * 10.0)));
		if (bBodyReversed) Rate = -1.f;
	}
	// Seen from inside (first person), the body turns about the eye, so no part of it comes nearer the camera than when
	// it faces forward; seen from outside, about its feet.
	FVector MeshAt = GetMesh()->GetRelativeLocation();
	if (IsLocallyControlled() && !IsOutsideView())
	{
		const FVector Pivot(CVarHeadForward.GetValueOnGameThread(), 0.0, MeshAt.Z);
		MeshAt = Pivot + FRotator(0.0, BodyYaw, 0.0).RotateVector(MeshAt - Pivot);
	}
	GetMesh()->SetRelativeLocationAndRotation(MeshAt, FRotator(0.0, 90.0 + BodyYaw, 0.0));

	{
		// Round the shortest way (a quarter turn from ahead to the right, not three quarters through behind).
		const float Delta = FMath::Fmod(BehaviorDirection - DirectionShown + 1.5f, 1.f) - 0.5f;
		DirectionShown = FMath::Fmod(DirectionShown + Delta * float(1.0 - FMath::Exp(-DeltaSeconds * 12.0)) + 1.f, 1.f);
		SpeedShown = DeltaSeconds > 0.f ? FMath::FInterpTo(SpeedShown, Speed, DeltaSeconds, 8.f) : Speed;
	}
	B.SetFloat(TEXT("Speed"), Speed);
	B.SetFloat(TEXT("SpeedSmoothed"), SpeedShown);
	B.SetFloat(TEXT("Direction"), bTurnToTravel ? 0.f : DirectionShown);
	B.SetFloat(TEXT("TurnDeltaSmoothed"), BehaviorTurn);
	B.SetFloat(TEXT("TurnDeltaSmoothedDamped"), BehaviorTurnDamped);
	B.SetFloat(TEXT("PitchDeltaSmoothedDamped"), BehaviorPitchDamped);
	// The arms' walk-to-run blend (slow walk, walk, run at 0, 50 and 200 units a second).
	B.SetFloat(TEXT("FirstPersonSpeedSmoothed"), SpeedShown);
	B.SetFloat(TEXT("AimWobble"), SightsWobble());

	// Events on changes of state, as the game's movement sends them.
	const bool bSwimming = Move->IsSwimming();
	// Off the ground: a jump at once; a drop only once it lasts (stepping off a kerb, or put down a hand's width above
	// the floor on arriving somewhere, is no fall: a fall and landing there was the "jump" a player saw on spawning).
	const bool bAirborne = Move->IsFalling() && !bNoClip;
	AirborneFor = bAirborne ? AirborneFor + FMath::Min(DeltaSeconds, 0.05f) : 0.f; // (a loading hitch is one frame, not a fall)
	const bool bFalling = bAirborne && (bBehaviorFalling || Velocity.Z > 100.0 || AirborneFor >= CVarFallDelay.GetValueOnGameThread());
	const bool bMoving = Speed > (bBehaviorMoving ? 5.f : 15.f);
	const bool bSprinting = bMoving && Speed > (bBehaviorSprinting ? 380.f : 420.f);
	B.SetInt(TEXT("iSyncIdleLocomotion"), bMoving ? 1 : 0);
	if (bSwimming != bBehaviorSwimming)
	{
		// Into the water: the movement-type graph's swim state (weapon holstered); out: back to the stance's graph.
		*ActiveFolders = bSwimming ? SwimFolders : StanceFolders;
		B.SetSwapGraph(bSwimming ? SwimSubgraph : StanceSubgraph);
		// (Creatures' graphs, a dog's: SwimStart.)
		const FName SwimStart = CESwim::StartEvent([&B](FName Event) { return B.KnowsEvent(Event); });
		if (!bSwimming) B.SendEvent(TEXT("SwimStop"));
		else if (!SwimStart.IsNone()) B.SendEvent(SwimStart);
		SwimCheck = 0.75f;
		SwamFor = 5.f;
		// The movement-type graph's swim state has no way out on SwimStop: the game re-evaluates the graph after it,
		// back to the base state. Without this, unarmed (the swim graph is the stance's own) it swam on dry land.
		if (!bSwimming) B.SendEvent(TEXT("g_archetypeBaseStateStart"));
		if (!bSwimming && bRelaxedFists) B.SendEvent(TEXT("g_archetypeRelaxedStateStartInstant"));
	}
	else if (IsNpc() && (bSwimming || (SwamFor -= DeltaSeconds) > 0.f) && !bIdleActive && FurnitureState == EFurnitureState::None && (SwimCheck -= DeltaSeconds) <= 0.f)
	{
		// Sent while the graph was busy (an idle, a blow): the dog stood in the water, or swam on dry land. Told again
		// while it would take it.
		SwimCheck = 0.5f;
		const FString Playing = B.GetActiveAnimation();
		const bool bShown = CESwim::IsSwimState(B.DescribeActive());
		if (bSwimming || bShown) SwamFor = 5.f; // (on land, until it's been out of it a while)
		FName Again;
		if (bSwimming && !bShown) Again = CESwim::StartEvent([&B](FName Event) { return B.KnowsEvent(Event); });
		else if (!bSwimming && bShown) Again = B.WouldAnswer(TEXT("SwimStop")) ? TEXT("SwimStop") : TEXT("g_archetypeBaseStateStart"); // (people's: as above)
		else if (bSwimming && Playing.Contains(TEXT("idle"), ESearchCase::IgnoreCase) == bMoving) Again = bMoving ? TEXT("moveStart") : TEXT("moveStop");
		if (!Again.IsNone() && B.WouldAnswer(Again)) B.SendEvent(Again);
	}
	if (bFalling != bBehaviorFalling)
	{
		if (bFalling) B.SendEvent(Velocity.Z > 100.0 ? (bMoving ? TEXT("jumpStartFromRun") : TEXT("jumpStart")) : TEXT("jumpFall"));
		else B.SendEvent(bMoving ? TEXT("jumpLandToRun") : TEXT("jumpLand"));
		LandRetry = bFalling ? 0.f : 2.f;
	}
	else if (!bFalling && LandRetry > 0.f)
	{
		// A landing sent while the graph was busy (mid-swing, or still blending into the jump) is dropped, leaving it
		// in the fall pose on the ground (the arms drifting up): told again while it's still in a jump or fall state.
		LandRetry -= DeltaSeconds;
		const FName Land(bMoving ? TEXT("jumpLandToRun") : TEXT("jumpLand"));
		auto InAir = [](const FCEBehaviorRuntime& G)
		{
			// (Already landing is landed: told again, the landing starts over each frame and never plays.)
			const FString Active = G.DescribeActive();
			return (Active.Contains(TEXT("jump"), ESearchCase::IgnoreCase) || Active.Contains(TEXT("fall"), ESearchCase::IgnoreCase))
				&& !Active.Contains(TEXT("land"), ESearchCase::IgnoreCase);
		};
		if (InAir(B) && B.WouldAnswer(Land)) B.SendEvent(Land);
		else if (FirstPerson && InAir(*FirstPerson) && FirstPerson->WouldAnswer(Land)) FirstPerson->SendEvent(Land);
	}
	// Sneaking: the graphs' sneak states (the body's and the arms'), out of them in water and furniture.
	{
		const bool bSneak = (IsSneaking() && !bSwimming && FurnitureState == EFurnitureState::None && !bDead) || bCrouchForFurniture;
		auto Sneak = [bSneak](FCEBehaviorRuntime& G)
		{
			G.SetInt(TEXT("iIsInSneak"), bSneak ? 1 : 0);
			G.SetBool(TEXT("IsSneaking"), bSneak);
			G.SetBool(TEXT("bIsSneaking"), bSneak);
		};
		Sneak(B);
		if (FirstPerson) Sneak(*FirstPerson);
		if (bSneak != bBehaviorSneaking)
		{
			const TCHAR* Event = bSneak ? TEXT("sneakStart") : TEXT("sneakStop");
			B.SendEvent(Event);
			if (FirstPerson) FirstPerson->SendEvent(Event);
			bBehaviorSneaking = bSneak;
			SneakRetry = bSneak ? 2.f : 0.f;
		}
		else if (bSneak)
		{
			// Sent while a graph was busy (mid-draw, landing), or a graph rebuilt or knocked out of its sneak states
			// since (the body stood while still sneaking): each is told again until it's in its sneak state. Right after
			// the change every quarter second; after that twice a second, only while nothing else is going on (no swing,
			// jump, idle, draw or holster, which have states of their own).
			SneakRetry = FMath::Max(0.f, SneakRetry - DeltaSeconds);
			SneakCheck -= DeltaSeconds;
			const bool bQuiet = !Melee.bSwinging && !bFalling && !bIdleActive && !bDrawPending && !bHolstering && AttackBusyUntil < 0.0 && !bCrouchForFurniture;
			if (SneakCheck <= 0.f && (SneakRetry > 0.f || bQuiet))
			{
				SneakCheck = SneakRetry > 0.f ? 0.25f : 0.5f;
				auto Resend = [](FCEBehaviorRuntime& G, const TCHAR* Who)
				{
					if (G.DescribeActive().Contains(TEXT("sneak"), ESearchCase::IgnoreCase) || !G.WouldAnswer(TEXT("sneakStart"))) return;
					UE_LOG(LogCEWorld, Log, TEXT("Behaviour: %s graph out of sneak while sneaking: sneakStart again"), Who);
					G.SendEvent(TEXT("sneakStart"));
				};
				Resend(B, TEXT("body"));
				if (FirstPerson) Resend(*FirstPerson, TEXT("first person"));
			}
		}
	}
	if (bMoving != bBehaviorMoving && !bFalling) B.SendEvent(bMoving ? TEXT("moveStart") : TEXT("moveStop"));
	else if (IsNpc() && bMoving && !bFalling && !bSwimming && !bIdleActive && FurnitureState == EFurnitureState::None)
	{
		// A moveStart the graph was too busy for (sent while it got up from furniture, or in a scene's idle) left it
		// standing while it moved (Dogmeat slid round Red Rocket on his idle): told again while it would take it.
		MoveCheck -= DeltaSeconds;
		static const FName MoveStart(TEXT("moveStart"));
		if (MoveCheck <= 0.f)
		{
			MoveCheck = 0.5f;
			if (!FCEBehaviorRuntime::IsLocomotionClip(B.GetActiveAnimation()) && B.WouldAnswer(MoveStart))
			{
				UE_LOG(LogCEWorld, Verbose, TEXT("Behaviour: %s moving but standing: moveStart again"), *GetName());
				B.SendEvent(MoveStart);
			}
		}
	}
	if (bSprinting != bBehaviorSprinting) B.SendEvent(bSprinting ? TEXT("sprintStart") : TEXT("sprintStop"));
	// Gait: up a step past the midpoint to the next one's speed, down a step 10% below it.
	int32 NewGait = Gait;
	while (NewGait < 2 && Speed > 0.5f * (GaitSpeeds[NewGait] + GaitSpeeds[NewGait + 1])) ++NewGait;
	while (NewGait > 0 && Speed < 0.45f * (GaitSpeeds[NewGait - 1] + GaitSpeeds[NewGait])) --NewGait;
	if (bMoving && NewGait != Gait)
	{
		static const TCHAR* GaitEvents[3] = { TEXT("Walk"), TEXT("Jog"), TEXT("Run") };
		B.SendEvent(GaitEvents[NewGait]);
		Gait = NewGait;
	}
	B.SetInt(TEXT("iSyncLocomotionSpeed"), Gait);
	// Graphs with no Walk / Jog / Run of their own (a dog's: walk, trot, fast trot and run states the game's movement
	// steps between on events of their own) pick the gait whose clip travels at the speed moved, and play it at that
	// speed: without, the dog walked at a run's speed, sliding.
	{
		static const FName JogEvent(TEXT("Jog")), RunEvent(TEXT("Run"));
		const bool bOwnGaits = !B.KnowsEvent(JogEvent) && !B.KnowsEvent(RunEvent);
		B.SetAutoGaitSpeed(bOwnGaits && bMoving && !bFalling && !bSwimming ? float(Velocity.Size2D()) : -1.f);
	}
	static const TCHAR* GaitRates[3] = { TEXT("WalkSpeedMult"), TEXT("JogSpeedMult"), TEXT("RunSpeedMult") };
	for (int32 g = 0; g < 3; ++g) B.SetFloat(GaitRates[g], Rate * (bMoving ? FMath::Clamp(Speed / GaitSpeeds[g], 0.5f, 2.f) : 1.f));
	// Weapon graphs: walk and run only (their locomotion's events and variables).
	const float WalkRun = 0.5f * (GaitSpeeds[0] + GaitSpeeds[2]);
	const int32 NewWeaponGait = Speed > WalkRun * (WeaponGait ? 0.9f : 1.f) ? 1 : 0;
	if (bMoving && NewWeaponGait != WeaponGait)
	{
		B.SendEvent(NewWeaponGait ? TEXT("runStart") : TEXT("walkStart"));
		WeaponGait = NewWeaponGait;
	}
	B.SetInt(TEXT("iLocomotionSpeedState"), WeaponGait);
	B.SetFloat(TEXT("fLocomotionWalkPlaybackSpeed"), bMoving ? FMath::Clamp(Speed / GaitSpeeds[0], 0.5f, 2.f) : 1.f);
	B.SetFloat(TEXT("fLocomotionRunPlaybackSpeed"), bMoving ? FMath::Clamp(Speed / GaitSpeeds[2], 0.5f, 2.f) : 1.f);
	B.SetBool(TEXT("bInJumpState"), bFalling);
	B.SetBool(TEXT("IsSprinting"), bSprinting);
	B.SetHoldingBlock(bAiming && !bAimIsSights && bWeaponDrawn);
	bBehaviorSwimming = bSwimming;
	bBehaviorFalling = bFalling;
	if (!bFalling) bBehaviorMoving = bMoving;
	bBehaviorSprinting = bSprinting;

	if (bFurnitureDirty)
	{
		bFurnitureDirty = false;
		StartFurniture();
	}
	// Variables scripts set (before their events: a script sets one, then plays the idle that reads it), again for a
	// graph built since.
	if (HasAuthority() && !bScriptGraphSeeded)
	{
		bScriptGraphSeeded = true;
		TArray<TTuple<FName, uint8, float>> Saved;
		if (const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->GetAnimationVariables(ScriptLookReference(), Saved);
		for (const TTuple<FName, uint8, float>& V : Saved) SetScriptGraphVariable(V.Get<0>(), V.Get<1>(), V.Get<2>());
	}
	if (ScriptGraphApplied != ScriptGraphSerial || ScriptGraphAppliedTo != &B)
	{
		ScriptGraphApplied = ScriptGraphSerial;
		ScriptGraphAppliedTo = &B;
		for (const FCEScriptGraphVariable& V : ScriptGraphVariables)
		{
			if (V.Type == 0) B.SetFloat(V.Name, V.Value);
			else if (V.Type == 1) B.SetInt(V.Name, FMath::RoundToInt(V.Value));
			else B.SetBool(V.Name, V.Value != 0.f);
		}
	}
	// Scripts' graph events, once a furniture use begun alongside them has its graph (MQ101 seats the player in the
	// cryopod and plays its sit-instantly event in the same breath).
	for (const FName& Event : PendingGraphEvents)
	{
		B.SendEvent(Event); // and the first-person graph, its follower
	}
	PendingGraphEvents.Reset();
	// Idles: start the replicated one; end one-shot ones after a play of their clip, and any when the player moves.
	if (bIdleDirty)
	{
		bIdleDirty = false;
		StartIdle();
	}
	if (bIdleActive)
	{
		TSharedPtr<const FCEAnimClip> Playing;
		float Time = 0.f;
		IdleWait += DeltaSeconds;
		if (B.GetPlayingDynamicClip(Playing, Time))
		{
			const bool bWrapped = bIdleClipSeen && Time + 0.001f < IdleClipTime;
			bIdleClipSeen = true;
			IdleClipTime = Time;
			if (bIdleOneShot && (bWrapped || Time >= Playing->Duration - 0.001f)) EndIdle(true);
		}
		else if (bIdleClipSeen || (bIdleOneShot && IdleWait > 1.f)) EndIdle(false); // the graph left it (or never went)
		if (bIdleActive && bMoving) EndIdle(true); // every machine sees it move, so all end it
	}

	UpdateNafPart(B);
	B.Update(DeltaSeconds);
	if (B.GetDiscontinuities() != SeenBodyJumps)
	{
		SeenBodyJumps = B.GetDiscontinuities();
		Anim.RequestPoseBlend(0.2f);
		if (bFirstPersonShown && OwnerBodyParts.Num() && OwnerBodyParts[0])
		{
			if (UCEAnimInstance* Owned = Cast<UCEAnimInstance>(OwnerBodyParts[0]->GetAnimInstance())) Owned->RequestPoseBlend(0.2f);
		}
	}
	TSharedRef<FCEBehaviorPose> Pose = MakeShared<FCEBehaviorPose>();
	B.BuildPose(*Pose);
	BodyMoveTag = Pose->TaggedState;
	{
		// The first person's tag wins (the game's player moves by it); standing still the graphs tag nothing, and the
		// type last moved with stays (no flip back to the default for the first step).
		const bool bFirst = FirstPerson && FirstMoveTag != INDEX_NONE;
		const int32 Tag = bFirst ? FirstMoveTag : BodyMoveTag;
		const bool bStill = GetVelocity().Size2D() < 10.f;
		if (Tag != ShownMoveState && (Tag != INDEX_NONE || !bStill))
		{
			ShownMoveState = Tag;
			ApplyMovementState(Tag, bFirst ? FirstPerson.Get() : &B);
		}
	}
	Anim.SetBehaviorPose(Pose, BehaviorBones);
	Anim.SetIKTargetChain(IKTargetChain);
	UpdateLookAt(B, Anim, DeltaSeconds);
	UpdateLeftHandIK(B, Anim, DeltaSeconds);
	if (bFirstPersonShown && OwnerBodyParts.Num() && OwnerBodyParts[0])
	{
		if (UCEAnimInstance* Owned = Cast<UCEAnimInstance>(OwnerBodyParts[0]->GetAnimInstance())) Owned->SetBehaviorPose(Pose, BehaviorBones);
	}
	UpdateFurniture(*Pose, DeltaSeconds);

	const TArray<FName> Raised = B.TakeEmitted();
	ForwardGraphEvents(Raised);
	// The get-up clip near its end asks the game to pick the graph's state again: back to its usual one.
	if (bGettingUp && Raised.Contains(FName(TEXT("ReevaluateGraphState")))) EndGetUp();
	{
		// Draw and holster clips: the hand has the weapon (shown) / has put it away (hidden, the stance changes soon after).
		static const FName WeaponDraw(TEXT("weaponDraw")), WeaponSheathe(TEXT("weaponSheathe"));
		const double Now = GetWorld()->GetTimeSeconds();
		if (bDrawPending && Raised.Contains(WeaponDraw)) { DrawShowAt = Now; bWeaponDirty = true; }
		if (bHolstering)
		{
			if (HolsterSheathedAt < 0.0 && Raised.Contains(WeaponSheathe)) HolsterSheathedAt = Now;
			// (First person's clip raises it in its own graph: that's looked for where its events are taken.)
			if ((HolsterSheathedAt >= 0.0 && Now - HolsterSheathedAt > 0.3) || Now > HolsterUntil)
			{
				bHolsterDone = true;
				bWeaponDirty = true;
			}
		}
	}
	if (bReloading && HasAuthority()) TickWeaponHandling(GetWorld()->GetTimeSeconds(), &Raised);
	HandlePipboyEvents(Raised);
	HandleAnimObjectEvents(Raised, false);
	TArray<FName> SoundEvents = Raised;
	// An attack lands on its swing's hit frame.
	static const FName HitFrame(TEXT("HitFrame"));
	if (HasAuthority() && AttackLandsAt >= 0.0 && Raised.Contains(HitFrame)) LandAttack();
	// Its swing's over (the hit landed first: an attackStop before it is the last swing's, blending out).
	static const FName AttackStop(TEXT("attackStop"));
	if (HasAuthority() && AttackBusyUntil >= 0.0 && AttackLandsAt < 0.0 && Raised.Contains(AttackStop))
	{
		static IConsoleVariable* CombatLogVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.Log"));
		if (CombatLogVar && CombatLogVar->GetBool()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: swing over (attackStop) after %.2f s"), *GetScriptReference().ToString(), GetWorld()->GetTimeSeconds() - (AttackBusyUntil - 2.0));
		AttackBusyUntil = -1.0;
	}
	if (HasAuthority()) TickMeleeSwing(Raised, GetWorld()->GetTimeSeconds(), B);
	if (FirstPerson)
	{
		// The arms' walk and run cycles follow the legs': the phase of the body's strongest locomotion clip.
		float Phase = -1.f;
		float Best = 0.f;
		FString PhaseClip;
		float PhaseDuration = 0.f;
		if (bMoving)
		{
			const TArray<TPair<FString, float>> Leaves = Pose->Leaves();
			for (const FCEBehaviorPose::FNode& Node : Pose->Nodes)
			{
				if (!Node.Clip || Node.Clip->IsAdditive() || Node.Clip->Duration <= 0.f) continue;
				if (!FCEBehaviorRuntime::IsLocomotionClip(Node.Clip->Path)) continue;
				const TPair<FString, float>* Leaf = Leaves.FindByPredicate([&](const TPair<FString, float>& L) { return L.Key == Node.Clip->Path; });
				const float Weight = Leaf ? Leaf->Value : 0.f;
				if (Weight <= Best) continue;
				Best = Weight;
				Phase = FMath::Fmod(FMath::Max(0.f, Node.Time), Node.Clip->Duration) / Node.Clip->Duration;
				PhaseClip = Node.Clip->Path;
				PhaseDuration = Node.Clip->Duration;
			}
		}
		// The arms keep their own cycle going at the body's pace: when the body changes clips (walk to run, run-right to
		// backpedal-right) its phase jumps, and the arms' would with it; they ease back into step instead.
		float ArmsPhase = -1.f;
		if (Phase >= 0.f)
		{
			auto Wrap = [](float P) { return P - FMath::FloorToFloat(P); };
			auto Diff = [](float A, float B) { float D = A - B; D -= FMath::RoundToFloat(D); return D; }; // A - B in [-0.5, 0.5]
			if (ArmsSyncPhase < 0.f) ArmsSyncPhase = Phase;
			else
			{
				if (PhaseClip == ArmsSyncClip && ArmsSyncLeader >= 0.f) ArmsSyncRate = Diff(Phase, ArmsSyncLeader) / FMath::Max(DeltaSeconds, 1e-3f);
				ArmsSyncPhase = Wrap(ArmsSyncPhase + ArmsSyncRate * DeltaSeconds);
				const float CatchUp = FMath::Max(0.01f, CVarArmsPhaseCatchUp.GetValueOnGameThread());
				ArmsSyncPhase = Wrap(ArmsSyncPhase + Diff(Phase, ArmsSyncPhase) * FMath::Min(1.f, DeltaSeconds / CatchUp));
			}
			ArmsSyncLeader = Phase;
			ArmsSyncClip = PhaseClip;
			ArmsPhase = ArmsSyncPhase;
		}
		else
		{
			ArmsSyncPhase = ArmsSyncLeader = -1.f;
			ArmsSyncRate = 0.f;
		}
		if (CVarFirstPersonLog.GetValueOnGameThread() == 3 && IsLocallyControlled())
		{
			UE_LOG(LogCEWorld, Log, TEXT("FPPHASE t=%.4f phase=%.3f arms=%.3f weight=%.2f clip=%s"), GetWorld()->GetTimeSeconds(), Phase, ArmsPhase, Best, *FPaths::GetBaseFilename(PhaseClip));
		}
		FirstPerson->SetSyncPhase(ArmsPhase, PhaseDuration);
		FirstPerson->Update(DeltaSeconds);
		if (!bFirstPersonShown && (FirstMoveTagCheck -= DeltaSeconds) <= 0.f)
		{
			// Third person: the arms' pose isn't built; their movement tag is looked at four times a second.
			FirstMoveTagCheck = 0.25f;
			FCEBehaviorPose Probe;
			FirstPerson->BuildPose(Probe);
			FirstMoveTag = Probe.TaggedState;
		}
		if (bFirstPersonShown && FirstPersonParts.Num() && FirstPersonParts[0])
		{
			if (UCEAnimInstance* Arms = Cast<UCEAnimInstance>(FirstPersonParts[0]->GetAnimInstance()))
			{
				if (FirstPerson->GetDiscontinuities() != SeenFirstPersonJumps)
				{
					SeenFirstPersonJumps = FirstPerson->GetDiscontinuities();
					Arms->RequestPoseBlend(0.15f);
				}
				TSharedRef<FCEBehaviorPose> FirstPose = MakeShared<FCEBehaviorPose>();
				FirstPerson->BuildPose(*FirstPose);
				FirstMoveTag = FirstPose->TaggedState;
				Arms->SetBehaviorPose(FirstPose, FirstPersonBones);
				if (CVarFirstPersonLog.GetValueOnGameThread() == 3 && IsLocallyControlled())
				{
					// Every frame: the arms' strongest clips and where the gun is in view.
					TArray<TPair<FString, float>> Leaves = FirstPose->Leaves();
					Leaves.Sort([](const TPair<FString, float>& A, const TPair<FString, float>& B) { return A.Value > B.Value; });
					FString Top;
					for (int32 i = 0; i < Leaves.Num() && i < 3; ++i) Top += FString::Printf(TEXT(" %s=%.2f"), *FPaths::GetBaseFilename(Leaves[i].Key), Leaves[i].Value);
					FVector Gun = FVector::ZeroVector;
					FRotator GunTurn = FRotator::ZeroRotator;
					if (const APlayerController* PC = Cast<APlayerController>(GetController()); PC && PC->PlayerCameraManager && Arms->GetOwningComponent()->DoesSocketExist(TEXT("WEAPON")))
					{
						const FQuat View = PC->PlayerCameraManager->GetCameraRotation().Quaternion();
						const FTransform Socket = Arms->GetOwningComponent()->GetSocketTransform(TEXT("WEAPON"));
						Gun = View.UnrotateVector(Socket.GetLocation() - PC->PlayerCameraManager->GetCameraLocation());
						GunTurn = (View.Inverse() * Socket.GetRotation()).Rotator();
					}
					{
						// The rig's own (component-space) motion: its Camera node and its weapon node, as authored.
						USkeletalMeshComponent* Rig = FirstPersonParts[0];
						const int32 CamBone = Rig->GetBoneIndex(TEXT("Camera")), WpnBone = Rig->GetBoneIndex(TEXT("Weapon"));
						if (CamBone != INDEX_NONE && WpnBone != INDEX_NONE)
						{
							const FTransform C = Rig->GetBoneTransform(CamBone, FTransform::Identity), W = Rig->GetBoneTransform(WpnBone, FTransform::Identity);
							const FRotator CR = C.Rotator(), WR = W.Rotator();
							UE_LOG(LogCEWorld, Log, TEXT("FPRIG t=%.4f cam=%.2f,%.2f,%.2f camrot=%.2f,%.2f,%.2f wpn=%.2f,%.2f,%.2f wpnrot=%.2f,%.2f,%.2f"), GetWorld()->GetTimeSeconds(),
								C.GetLocation().X, C.GetLocation().Y, C.GetLocation().Z, CR.Pitch, CR.Yaw, CR.Roll, W.GetLocation().X, W.GetLocation().Y, W.GetLocation().Z, WR.Pitch, WR.Yaw, WR.Roll);
						}
					}
					UE_LOG(LogCEWorld, Log, TEXT("FPARMS t=%.4f gun=%.2f,%.2f,%.2f rot=%.2f,%.2f,%.2f jumps=%d%s | %s"), GetWorld()->GetTimeSeconds(), Gun.X, Gun.Y, Gun.Z,
						GunTurn.Pitch, GunTurn.Yaw, GunTurn.Roll, FirstPerson->GetDiscontinuities(), *Top, *FirstPerson->DescribeActive());
				}
				// ce.Anim.Log 2: the clips the arms play, twice a second.
				static double FirstLeavesAt = 0.0;
				if (CVarBehaviorLog.GetValueOnGameThread() > 1 && IsLocallyControlled() && FPlatformTime::Seconds() - FirstLeavesAt > 0.5)
				{
					FirstLeavesAt = FPlatformTime::Seconds();
					FString Leaves;
					for (const TPair<FString, float>& L : FirstPose->Leaves()) Leaves += FString::Printf(TEXT(" %s=%.2f"), *L.Key, L.Value);
					UE_LOG(LogCEWorld, Log, TEXT("Behaviour (first person) clips:%s | %s%s"), *Leaves, *FirstPerson->DescribeActive(), *FirstPerson->DescribeTransitions());
					static TSet<FString> AnnotatedClips;
					for (const FCEBehaviorPose::FNode& Node : FirstPose->Nodes)
					{
						if (!Node.Clip || AnnotatedClips.Contains(Node.Clip->Path)) continue;
						AnnotatedClips.Add(Node.Clip->Path);
						FString Notes;
						for (const TPair<float, FName>& A : Node.Clip->Annotations) Notes += FString::Printf(TEXT(" %.2f:%s"), A.Key, *A.Value.ToString());
						UE_LOG(LogCEWorld, Log, TEXT("Behaviour (first person) clip %s (%.2f s):%s"), *Node.Clip->Path, Node.Clip->Duration, *Notes);
					}
				}
			}
		}
		static double FirstLogAt = 0.0;
		if (CVarFirstPersonLog.GetValueOnGameThread() && FPlatformTime::Seconds() - FirstLogAt > 0.25)
		{
			FirstLogAt = FPlatformTime::Seconds();
			if (const USkeletalMeshComponent* Rig = FirstPersonParts.Num() ? FirstPersonParts[0].Get() : nullptr)
			{
				// Where the right hand is in view space (forward, right, up): moving while walking means the arms bob.
				if (const APlayerController* PC = Cast<APlayerController>(GetController()); PC && PC->PlayerCameraManager)
				{
					const FVector Eye = PC->PlayerCameraManager->GetCameraLocation();
					UE_LOG(LogCEWorld, Log, TEXT("First person hand in view: %s"), *PC->PlayerCameraManager->GetCameraRotation().UnrotateVector(Rig->GetSocketLocation(TEXT("RArm_Hand")) - Eye).ToCompactString());
				}
			}
			FCEBehaviorPose Probe;
			FirstPerson->BuildPose(Probe);
			FString Leaves;
			for (const TPair<FString, float>& L : Probe.Leaves()) Leaves += FString::Printf(TEXT(" %s=%.2f"), *FPaths::GetBaseFilename(L.Key), L.Value);
			FString Tracks;
			for (const FCEBehaviorPose::FNode& Node : Probe.Nodes)
			{
				if (!Node.Clip) continue;
				Tracks += FString::Printf(TEXT(" [%s %d tracks"), *FPaths::GetBaseFilename(Node.Clip->Path), Node.Clip->TrackBones.Num());
				{
					// The tracks the clip moves most over its length (what makes it look like walking).
					TArray<TPair<float, FString>> Moving;
					for (int32 T = 0; T < Node.Clip->TrackBones.Num(); ++T)
					{
						const FTransform A = Node.Clip->Sample(T, 0.f);
						float Most = 0.f;
						for (int32 q = 1; q < 8; ++q)
						{
							const FTransform Q = Node.Clip->Sample(T, Node.Clip->Duration * q / 8.f);
							Most = FMath::Max(Most, FMath::Max(FMath::RadiansToDegrees(A.GetRotation().AngularDistance(Q.GetRotation())), float(FVector::Dist(A.GetLocation(), Q.GetLocation())) * 3.f));
						}
						if (Most > 0.5f) Moving.Emplace(Most, Node.Clip->TrackBones[T].ToString());
					}
					Moving.Sort([](const TPair<float, FString>& X, const TPair<float, FString>& Y) { return X.Key > Y.Key; });
					for (int32 m = 0; m < FMath::Min(8, Moving.Num()); ++m) Tracks += FString::Printf(TEXT(" ~%s %.1f"), *Moving[m].Value, Moving[m].Key);
				}
				for (int32 T = 0; T < Node.Clip->TrackBones.Num(); ++T)
				{
					const FString Name = Node.Clip->TrackBones[T].ToString();
					if (Name.Contains(TEXT("Camera")) || Name.StartsWith(TEXT("AnimObject")) || Name == TEXT("Root") || Name == TEXT("COM")) Tracks += FString::Printf(TEXT(" %s=%s"), *Name, *Node.Clip->Sample(T, Node.Time).ToString());
				}
				Tracks += TEXT("]");
			}
			UE_LOG(LogCEWorld, Log, TEXT("First person graph (speed %.0f, body %s): %s | clip %s, leaves:%s;%s"), Speed, *B.DescribeActive().Right(160), *FirstPerson->DescribeActive(), *FirstPerson->GetActiveAnimation(), *Leaves, *Tracks);
			for (const FCEHeldAnimObject& Held : AnimObjects)
			{
				for (const UPrimitiveComponent* Part : Held.Parts)
				{
					if (!Part) continue;
					const USkeletalMeshComponent* Rig = FirstPersonParts.Num() ? FirstPersonParts[0].Get() : nullptr;
					UE_LOG(LogCEWorld, Log, TEXT("First person anim object %s: bounds %s radius %.1f, visible %d hidden %d; left hand at %s, AnimObjectL1 at %s"), *Held.EditorId,
						*Part->Bounds.Origin.ToCompactString(), Part->Bounds.SphereRadius, Part->IsVisible(), Part->bHiddenInGame,
						Rig ? *Rig->GetSocketLocation(TEXT("LArm_Hand")).ToCompactString() : TEXT("-"), Rig ? *Rig->GetSocketLocation(TEXT("AnimObjectL1")).ToCompactString() : TEXT("-"));
				}
			}
		}
		// What only the first-person graph says (its furniture, the Pip-Boy); the rest the body's graph says too.
		TArray<FName> FirstRaised = FirstPerson->TakeEmitted();
		static const FName FirstSheathe(TEXT("weaponSheathe"));
		if (bHolstering && HolsterSheathedAt < 0.0 && FirstRaised.Contains(FirstSheathe))
		{
			HolsterSheathedAt = GetWorld()->GetTimeSeconds();
			bWeaponDirty = true;
		}
		HandleAnimObjectEvents(FirstRaised, true);
		if (FirstRaised.Num() && CVarBehaviorLog.GetValueOnGameThread() > 1)
		{
			FString All;
			for (const FName& E : FirstRaised) All += TEXT(" ") + E.ToString();
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour (first person) emitted:%s"), *All);
		}
		if (!bFirstPersonFurniture) FirstRaised.RemoveAll([&B](const FName& E) { return B.KnowsEvent(E); });
		if (FirstRaised.Num() && CVarBehaviorLog.GetValueOnGameThread())
		{
			FString List;
			for (const FName& E : FirstRaised) List += TEXT(" ") + E.ToString();
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour (first person): %s | raised:%s"), *FirstPerson->DescribeActive(), *List);
		}
		ForwardGraphEvents(FirstRaised);
		HandlePipboyEvents(FirstRaised);
		for (const FName& E : FirstRaised) SoundEvents.AddUnique(E);
		// Furniture whose animation plays out by itself (the Pip-Boy pickup's single-animation furniture) ends when
		// its graph asks for the subgraph to be picked again, with no getting up.
		if (bFirstPersonFurniture && FirstPersonExitTime < 0.f && FurnitureState == EFurnitureState::Seated
			&& FirstRaised.Contains(FName(TEXT("ReevaluateGraphState"))))
		{
			FirstPersonExitTime = 0.f;
			LeaveFurniture(); // (the server: no longer in it, for everyone)
		}
		if (bFirstPersonFurniture && FirstPersonExitTime >= 0.f)
		{
			// The exit plays out on the first-person graph (the cryopod's is a 23 s wake-up); the body steps out once the
			// graph has left the furniture subgraph, or when the exit asks the game to pick the subgraph again
			// (ReevaluateGraphState, at the end of the exit clip: no longer in furniture, so the default). A minute at most.
			FirstPersonExitTime += DeltaSeconds;
			const bool bReevaluate = FirstRaised.Contains(FName(TEXT("ReevaluateGraphState")));
			const bool bLeft = (FirstPersonExitTime > 0.5f || bReevaluate) && (bReevaluate || !FirstPerson->IsGraphActive(FirstPersonFurnitureGraph));
			if (bLeft || FirstPersonExitTime > 60.f) FinishStaticFurniture();
		}
	}
	PoseFromFirstPerson(Anim);
	PlayAnimationSounds(SoundEvents);
	BehaviorLogTime += DeltaSeconds;
	const int32 AnimLog = CVarBehaviorLog.GetValueOnGameThread();
	const FString Traced = CVarTraceActor.GetValueOnGameThread();
	const bool bTraced = !Traced.IsEmpty() && IsNpc() && EditorIdOf(ActorBase.ToKey()).Contains(Traced);
	if (AnimLog && (bTraced || (Traced.IsEmpty() && (IsLocallyControlled() || AnimLog > 2))) && (BehaviorLogTime > 0.5f || Raised.Num() || AnimLog > 1))
	{
		BehaviorLogTime = 0.f;
		FString Leaves;
		for (const TPair<FString, float>& L : Pose->Leaves()) Leaves += FString::Printf(TEXT(" %s=%.2f"), *FPaths::GetBaseFilename(L.Key), L.Value);
		FString Events;
		for (const FName& E : Raised) Events += TEXT(" ") + E.ToString();
		UE_LOG(LogCEWorld, Log, TEXT("Behaviour: speed %.0f dir %.2f turn %.0f | %s |%s | raised:%s"), Speed, BehaviorDirection, BehaviorTurn,
			*B.DescribeActive(), *Leaves, *Events);
		UE_LOG(LogCEWorld, Log, TEXT("Behaviour: movement states:%s"), *B.DescribeValues(TEXT("State")));
	}
}

void ACECharacter::PoseFromFirstPerson(UCEAnimInstance& Anim)
{
	// Furniture with no third-person animation (the game forces first person for it: the Pip-Boy pickup, the cryopod)
	// leaves the body standing at the marker for anyone looking from outside. The arms follow the first-person clip
	// instead (the same bones by name, their local turns), and a pickup from the ground is done crouching.
	const bool bOutside = !IsLocallyControlled() || IsOutsideView();
	const bool bWant = bOutside && bFirstPersonFurniture && bFurnitureStatic && FirstPerson && FurnitureState != EFurnitureState::None;
	if (!bWant)
	{
		if (bFirstPersonPoseShown)
		{
			Anim.SetBoneRotations(nullptr);
			bFirstPersonPoseShown = false;
			bCrouchForFurniture = false;
			FirstPersonPoseClip.Reset();
		}
		return;
	}
	FCEBehaviorPose FirstPose;
	FirstPerson->BuildPose(FirstPose);
	// The clip weighing most (single-animation furniture plays one at a time).
	const TArray<TPair<FString, float>> Leaves = FirstPose.Leaves();
	const FCEBehaviorPose::FNode* Best = nullptr;
	float BestWeight = 0.f;
	for (const FCEBehaviorPose::FNode& Node : FirstPose.Nodes)
	{
		if (!Node.Clip || Node.Clip->IsAdditive() || Node.Clip->NumFrames == 0) continue;
		const TPair<FString, float>* Leaf = Leaves.FindByPredicate([&](const TPair<FString, float>& L) { return L.Key == Node.Clip->Path; });
		const float Weight = Leaf ? Leaf->Value : 0.f;
		if (Weight > BestWeight) { BestWeight = Weight; Best = &Node; }
	}
	TSharedRef<TArray<TPair<FName, FQuat>>> Rotations = MakeShared<TArray<TPair<FName, FQuat>>>();
	if (Best)
	{
		for (int32 Track = 0; Track < Best->Clip->TrackBones.Num(); ++Track)
		{
			const FString Name = Best->Clip->TrackBones[Track].ToString();
			// From the upper arm out: the collarbones stay the body's (the first-person chest is set for the camera).
			if (!(Name.StartsWith(TEXT("LArm_")) || Name.StartsWith(TEXT("RArm_"))) || Name.Contains(TEXT("Collarbone"))) continue;
			Rotations->Emplace(Best->Clip->TrackBones[Track], Best->Clip->Sample(Track, Best->Time).GetRotation());
		}
	}
	Anim.SetBoneRotations(Rotations);
	bool bGround = false;
	for (const FString& Keyword : FurnitureKeywords) bGround |= Keyword.Contains(TEXT("Ground"));
	bCrouchForFurniture = bGround;
	const FString Clip = Best ? Best->Clip->Path : FString();
	if (!bFirstPersonPoseShown || Clip != FirstPersonPoseClip)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Furniture seen from outside: %s's arms follow first-person clip %s (%d bones)%s"), *GetName(),
			Clip.IsEmpty() ? TEXT("(none)") : *Clip, Rotations->Num(), bGround ? TEXT(", crouched") : TEXT(""));
	}
	FirstPersonPoseClip = Clip;
	bFirstPersonPoseShown = true;
}

namespace
{
	/**
	 * The part's own copy of a slot's material, to set this character's parameters on (hair colour, face tint, skin
	 * tone). Not CreateDynamicMaterialInstance: the asset cache's materials are already dynamic instances, shared by
	 * every model using them, and it would hand back the shared one.
	 */
	UMaterialInstanceDynamic* OwnMaterial(USkeletalMeshComponent* Part, int32 Slot, UCEAssetCache& Cache)
	{
		UMaterialInterface* Current = Part->GetMaterial(Slot);
		if (!Current) return nullptr;
		UMaterialInstanceDynamic* Shared = Cast<UMaterialInstanceDynamic>(Current);
		if (Shared && Shared->GetOuter() == Part) return Shared;
		// A dynamic instance can't be another's parent: copy the shared one's settings onto a new one of its material.
		UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(Shared ? Shared->Parent.Get() : Current, Part);
		if (Shared) Mid->CopyParameterOverrides(Shared);
		Cache.InheritSkinFlags(Current, Mid);
		Part->SetMaterial(Slot, Mid);
		return Mid;
	}
}

void ACECharacter::StillMaterials()
{
	// Effects a living body keeps moving with its materials' UV scroll (a bloatfly's wing blur) stop with it.
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Cache) return;
	for (USkeletalMeshComponent* Part : BodyParts)
	{
		for (int32 Slot = 0; Part && Slot < Part->GetNumMaterials(); ++Slot)
		{
			FLinearColor Scroll = FLinearColor::Black;
			const UMaterialInterface* M = Part->GetMaterial(Slot);
			if (!M || !M->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("UVScroll")), Scroll) || (Scroll.R == 0.f && Scroll.G == 0.f)) continue;
			if (UMaterialInstanceDynamic* Mid = OwnMaterial(Part, Slot, *Cache)) Mid->SetVectorParameterValue(TEXT("UVScroll"), FLinearColor::Black);
		}
	}
}

void ACECharacter::BuildBody()
{
	bMaterialsStilled = false;
	// A corpse rebuilt (worn things changed): its parts' places are kept for the new body's ragdoll.
	if (bRagdoll)
	{
		RagdollKeep.Reset();
		USkeletalMeshComponent* Body = GetMesh();
		for (const FBodyInstance* Instance : Body->Bodies)
		{
			if (Instance && Instance->IsValidBodyInstance()) RagdollKeep.Add(Body->GetBoneName(Instance->InstanceBoneIndex), Instance->GetUnrealWorldTransform());
		}
		Body->SetSimulatePhysics(false);
		Body->SetPhysicsAsset(nullptr, true);
		bRagdoll = false;
	}
	// What the body shows now, for the new one to fade from (a new mesh is a new animation instance, which would
	// start from rest for a frame: the pop on changing clothes).
	TArray<TPair<FName, FTransform>> ShownPose;
	if (UCEAnimInstance* Old = GetMesh()->GetSkeletalMeshAsset() ? Cast<UCEAnimInstance>(GetMesh()->GetAnimInstance()) : nullptr) ShownPose = Old->GetShownPose();
	for (USkeletalMeshComponent* Part : BodyParts)
	{
		if (Part && Part != GetMesh()) Part->DestroyComponent();
	}
	BodyParts.Reset();
	AppliedBoundsScale = 1.f; // (new parts start at 1, the kept leader is put back to it; Tick applies the furniture scale again)
	GetMesh()->SetBoundsScale(1.f);
	HeadWornParts.Reset();
	OverlayLayers.Reset();
	OverlaySkinParts.Reset();
	GetMesh()->SetSkeletalMesh(nullptr);
	// The leader is the one part kept: its own materials (skin tone, a skin's texture set, the face tint) went with the
	// model it had, not with whatever is first next time. Left on, clothes put on after character creation (the
	// first part then, where the naked body had been) were drawn with the body's skin and tattoos.
	GetMesh()->EmptyOverrideMaterials();
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Data || !Cache || !Appearance.IsSet() || !CVarDrawBody.GetValueOnGameThread()) return;
	// (Where the build's time goes, for the log line at the end.)
	double Mark = FPlatformTime::Seconds();
	TArray<TPair<const TCHAR*, double>> Took;
	auto Lap = [&Mark, &Took](const TCHAR* What) { const double Now = FPlatformTime::Seconds(); Took.Emplace(What, (Now - Mark) * 1000.0); Mark = Now; };
	FCEActorLook Look;
	if (!CEWorld::ResolveLook(*Data, Appearance, Look, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Body: %s"), *Error);
		return;
	}
	BodySkeleton = Look.AnimationSkeleton.IsEmpty() ? Look.Skeleton : Look.AnimationSkeleton;
	FString RaceId;
	{
		// High heels (HHS): the worn shoes' height, if HHS gives this actor heights.
		TSharedRef<FCEHeelSettings> Heels = MakeShared<FCEHeelSettings>(CEWorld::ReadHeelSettings(*Data));
		FRecordData Race;
		FString RaceError;
		RaceId = Data->GetDatabase().Read(Appearance.Race.ToKey(), Race, RaceError) ? Race.GetString(CEData::MakeTag("EDID")) : FString();
		const bool bHuman = BodySkeleton.Contains(TEXT("actors/character/characterassets/skeleton"));
		bHeelsApply = Heels->Allows(!IsNpc(), Appearance.bFemale, RaceId, bHuman);
		WornHeelHeight = bHeelsApply && Heels->bTextFiles ? CEWorld::WornHeelHeight(*Data, Look.Body) : 0.f;
		if (Heels->bInstalled && WornHeelHeight != 0.f) UE_LOG(LogCEWorld, Log, TEXT("High heels: %s stands %.1f higher"), *GetName(), WornHeelHeight);
		HeelSettings = Heels;
	}
	WornModels = Look.Body;
	bLightDirty = true;
	BuiltMaterialSwaps = WornMaterialSwaps(*Data);
	BodyMaterialSwaps = CEWorld::ReadMaterialSwaps(*Data, BuiltMaterialSwaps);
	const TMap<FString, FString>& MaterialSwaps = BodyMaterialSwaps;
	TArray<FString> Paths = Look.Body;
	Paths.Append(Look.Head);
	Paths.Add(Look.Skeleton);
	if (!Look.AnimationSkeleton.IsEmpty()) Paths.AddUnique(Look.AnimationSkeleton);
	Lap(TEXT("look"));
	FCEAssetLoadStats Stats;
	Cache->LoadActorModels(Paths, Stats);
	Lap(TEXT("models"));
	FitCapsuleToSkeleton(Look.Skeleton, Look.bFlies);
	ReadRaceInWater();
	// A robot's parts, snapped together (on a skeleton of their own; animation still goes by BodySkeleton's bones).
	Look.Skeleton = Cache->AssembleActorParts(Look.Skeleton, Look.Body);
	bFlies = Look.bFlies;
	MeshSkeleton = Look.Skeleton;
	for (int32 i = 0; i < Look.Head.Num(); ++i)
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Body: %s head model %s%s"), *GetName(), *Look.Head[i], Look.HeadIsHair.IsValidIndex(i) && Look.HeadIsHair[i] ? TEXT(" (hair)") : TEXT(""));
	}
	for (const FString& Path : Look.Body) UE_LOG(LogCEWorld, Verbose, TEXT("Body: %s body model %s"), *GetName(), *Path);

	// The body leads the pose; hands and head parts follow it. Feet on the capsule's floor, facing forward (the
	// game's actors face +Y, which is Unreal's -Y: a quarter turn).
	USkeletalMeshComponent* Leader = GetMesh();
	Leader->SetRelativeLocationAndRotation(FVector(0.0, 0.0, -GetCapsuleComponent()->GetUnscaledCapsuleHalfHeight()), FRotator(0.0, 90.0, 0.0));
	Leader->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	bOwnHeadShown = bOwnHeadShown || bPortrait || CVarSeeOwnHead.GetValueOnGameThread();
	TMap<USkeletalMeshComponent*, FString> PartModels; // each part's model (its cloth colliders)
	auto Add = [&](const FString& Path, bool bHead, const FString& MorphFile = FString(), const FString& ExpressionFile = FString()) -> USkeletalMeshComponent*
	{
		// Body sliders move the body and whatever's worn over it (models built with them have a body morph file).
		if (const FString Hide = CVarHideModel.GetValueOnGameThread(); !Hide.IsEmpty() && Path.Contains(Hide)) return nullptr;
		const TConstArrayView<TPair<FString, float>> BodyMorphs = bHead || !CVarBodyMorphs.GetValueOnGameThread() ? TConstArrayView<TPair<FString, float>>() : TConstArrayView<TPair<FString, float>>(Look.BodyMorphs);
		USkeletalMesh* Mesh = (MorphFile.IsEmpty() || Look.FaceMorphs.Num() == 0) && BodyMorphs.Num() == 0
			? Cache->GetSkeletalMesh(Path, Look.Skeleton, ExpressionFile)
			: Cache->GetMorphedSkeletalMesh(Path, Look.Skeleton, MorphFile, Look.FaceMorphs, BodyMorphs, ExpressionFile);
		if (!Mesh) return nullptr;
		USkeletalMeshComponent* Part = nullptr;
		if (!Leader->GetSkeletalMeshAsset())
		{
			Part = Leader;
			Leader->SetAnimInstanceClass(UCEAnimInstance::StaticClass());
		}
		else
		{
			Part = NewObject<USkeletalMeshComponent>(this);
			Part->SetupAttachment(Leader);
			Part->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Part->RegisterComponent();
			Part->SetLeaderPoseComponent(Leader);
		}
		Part->SetSkeletalMeshAsset(Mesh);
		// Your own head isn't in your way in first person, but its shadow is still yours.
		Part->SetOwnerNoSee(bHead && !bOwnHeadShown);
		Part->bCastHiddenShadow = bHead;
		BodyParts.Add(Part);
		PartModels.Add(Part, Path);
		return Part;
	};
	TArray<TPair<USkeletalMeshComponent*, uint32>> SkinParts; // part and its biped slots (bit 2 for head parts)
	TArray<TPair<USkeletalMeshComponent*, const FCETextureSwap*>> Swaps; // texture sets for parts' skin
	// Head gear (slots 30-32 hair/head, 46 headband, 47 eyes, 48 beard, 49 mouth) that covers nothing of the body
	// (33-45): a whole suit with its hood stays, or the arms would go with it.
	auto IsHeadGear = [&Look](int32 i)
	{
		constexpr uint32 HeadSlots = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 16) | (1u << 17) | (1u << 18) | (1u << 19);
		constexpr uint32 BodySlotMask = ((1u << 16) - 1u) & ~((1u << 3) - 1u);
		const uint32 Slots = Look.BodySlots.IsValidIndex(i) ? Look.BodySlots[i] : 0u;
		return (Slots & HeadSlots) && !(Slots & BodySlotMask);
	};
	// The rest of the body first: the first part built leads the pose, and head gear mustn't (it's hidden from its
	// wearer, which would freeze everything that follows it).
	TArray<int32> Order;
	for (int32 i = 0; i < Look.Body.Num(); ++i) if (!IsHeadGear(i)) Order.Add(i);
	for (int32 i = 0; i < Look.Body.Num(); ++i) if (IsHeadGear(i)) Order.Add(i);
	for (const int32 i : Order)
	{
		USkeletalMeshComponent* Part = Add(Look.Body[i], false);
		if (!Part) continue;
		if (MaterialSwaps.Num() && Cache->ApplyMaterialSwaps(*Part, MaterialSwaps)) UE_LOG(LogCEWorld, Log, TEXT("Body %s: %s drawn with material swaps"), *GetName(), *Look.Body[i]);
		const uint32 Slots = Look.BodySlots.IsValidIndex(i) ? Look.BodySlots[i] : 0u;
		SkinParts.Emplace(Part, Slots);
		if (IsHeadGear(i) && Part != Leader)
		{
			Part->SetOwnerNoSee(!bOwnHeadShown);
			Part->bCastHiddenShadow = true;
			HeadWornParts.Add(Part);
			UE_LOG(LogCEWorld, Log, TEXT("Body %s: %s worn on the head (slots %x): unseen by its owner in first person"), *GetName(), *Look.Body[i], Slots);
		}
		if (Look.BodySkinTextures.IsValidIndex(i) && !Look.BodySkinTextures[i].IsEmpty()) Swaps.Emplace(Part, &Look.BodySkinTextures[i]);
	}
	NumBodyOnlyParts = BodyParts.Num();
	Lap(TEXT("body"));
	if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(Leader->GetAnimInstance()))
	{
		if (ShownPose.Num()) UE_LOG(LogCEWorld, Log, TEXT("Body %s: rebuilt, fading from the pose shown (%d bones)"), *GetName(), ShownPose.Num());
		Anim->CarryPose(MoveTemp(ShownPose), 0.25f);
		TArray<TPair<FName, FTransform3f>> Offsets;
		for (const TPair<FName, FVector3f>& Scale : Look.BoneScales) Offsets.Emplace(Scale.Key, FTransform3f(FQuat4f::Identity, FVector3f::ZeroVector, Scale.Value));
		if (CVarFaceBones.GetValueOnGameThread()) Offsets.Append(Look.FaceBones);
		for (const TPair<FName, FTransform3f>& F : Look.FaceBones)
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Body: %s face bone %s move %s turn %s scale %s"), *GetName(), *F.Key.ToString(), *F.Value.GetTranslation().ToString(),
				*F.Value.Rotator().ToString(), *F.Value.GetScale3D().ToString());
		}
		Anim->SetBoneOffsets(MoveTemp(Offsets));
	}
	ApplyBoneAdjustments();
	TArray<USkeletalMeshComponent*> HairParts;
	for (int32 i = 0; i < Look.Head.Num(); ++i)
	{
		USkeletalMeshComponent* Part = Add(Look.Head[i], true, Look.HeadMorphFiles.IsValidIndex(i) ? Look.HeadMorphFiles[i] : FString(),
			Look.HeadExpressionFiles.IsValidIndex(i) ? Look.HeadExpressionFiles[i] : FString());
		// Hair by its part type, or by its material (beards and hairlines added as other part types are coloured
		// through the hair gradient all the same).
		bool bHairMaterial = false;
		for (int32 Slot = 0; Part && Slot < Part->GetNumMaterials(); ++Slot) bHairMaterial |= (Cache->GetSkinFlags(Part->GetMaterial(Slot)) & 4) != 0;
		if (Part && ((Look.HeadIsHair.IsValidIndex(i) && Look.HeadIsHair[i]) || bHairMaterial)) HairParts.Add(Part);
		else if (Part) SkinParts.Emplace(Part, 1u << 2);
		if (Part && Look.HeadTextures.IsValidIndex(i) && !Look.HeadTextures[i].IsEmpty()) Swaps.Emplace(Part, &Look.HeadTextures[i]);
	}
	Lap(TEXT("head"));
	// Swinging cloth and hair (physics hairstyles' bone chains) once every part is there.
	SetUpSpringBones(Data, RaceId, Leader, PartModels, *Cache);
	Lap(TEXT("springs"));
	ApplyFaceExpression();
	// Texture sets (a skin armour's skin textures, a head part's own, a skin override's): on the skin materials, before
	// the face tint is drawn over the diffuse.
	if (Swaps.Num())
	{
		TArray<FString> Colors, Normals, Linear;
		for (const TPair<USkeletalMeshComponent*, const FCETextureSwap*>& S : Swaps)
		{
			if (!S.Value->Diffuse.IsEmpty()) Colors.AddUnique(S.Value->Diffuse);
			if (!S.Value->Normal.IsEmpty()) Normals.AddUnique(S.Value->Normal);
			if (!S.Value->SmoothSpec.IsEmpty()) Linear.AddUnique(S.Value->SmoothSpec);
		}
		Cache->LoadTextures(Colors, Normals, Stats, Linear);
		int32 Swapped = 0;
		for (const TPair<USkeletalMeshComponent*, const FCETextureSwap*>& S : Swaps)
		{
			for (int32 Slot = 0; Slot < S.Key->GetNumMaterials(); ++Slot)
			{
				if (!(Cache->GetSkinFlags(S.Key->GetMaterial(Slot)) & 3)) continue;
				UMaterialInstanceDynamic* Mid = OwnMaterial(S.Key, Slot, *Cache);
				if (!Mid) continue;
				if (UTexture2D* T = Cache->FindTexture(S.Value->Diffuse)) Mid->SetTextureParameterValue(TEXT("Diffuse"), T);
				if (UTexture2D* T = Cache->FindTexture(S.Value->Normal)) Mid->SetTextureParameterValue(TEXT("Normal"), T);
				if (UTexture2D* T = Cache->FindTexture(S.Value->SmoothSpec)) Mid->SetTextureParameterValue(TEXT("SmoothSpec"), T);
				UE_LOG(LogCEWorld, Verbose, TEXT("Body: texture set %s / %s / %s on %s slot %d (%s)"), *S.Value->Diffuse, *S.Value->Normal, *S.Value->SmoothSpec,
					*GetNameSafe(S.Key->GetSkeletalMeshAsset()), Slot, *S.Key->GetMaterialSlotNames()[Slot].ToString());
				++Swapped;
			}
		}
		UE_LOG(LogCEWorld, Verbose, TEXT("Body: %s texture sets on %d skin materials"), *GetName(), Swapped);
	}
	// Hair colour: hair, beards and brows look their colour up in the hair gradient.
	UE_LOG(LogCEWorld, Verbose, TEXT("Body: %s hair colour %s row %.3f in %s on %d parts"), *GetName(), *Appearance.HairColor.ToKey().ToString(), Look.HairRow, *Look.HairLut, HairParts.Num());
	if (!Look.HairLut.IsEmpty() && HairParts.Num())
	{
		Cache->LoadTextures({ Look.HairLut }, {}, Stats);
		if (UTexture2D* Lut = Cache->FindTexture(Look.HairLut))
		{
			for (USkeletalMeshComponent* Part : HairParts)
			{
				for (int32 Slot = 0; Slot < Part->GetNumMaterials(); ++Slot)
				{
					if (UMaterialInstanceDynamic* Mid = OwnMaterial(Part, Slot, *Cache))
					{
						const float ForcedRow = CVarHairRow.GetValueOnGameThread();
						Mid->SetVectorParameterValue(TEXT("HairRemap"), FLinearColor(1.f, ForcedRow >= 0.f ? ForcedRow : Look.HairRow, 0.f, 0.f));
						Mid->SetTextureParameterValue(TEXT("HairLUT"), Lut);
					}
				}
			}
		}
		else
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Body: hair colour gradient %s missing"), *Look.HairLut);
		}
	}
	ApplySkin(Look, *Cache, SkinParts);
	Lap(TEXT("skin"));
	{
		TArray<TPair<FName, FTransform3f>> BodyOffsets;
		for (const TPair<FName, FVector3f>& Scale : Look.BoneScales) BodyOffsets.Emplace(Scale.Key, FTransform3f(FQuat4f::Identity, FVector3f::ZeroVector, Scale.Value));
		BuildFirstPersonBody(Look, *Cache, BodyOffsets);
	}
	Lap(TEXT("1st person"));
	// Overlays (bruises, tattoos) on the body, and on the first-person arms where they cover the same slots.
	for (int32 i = 0; i < FirstPersonParts.Num(); ++i)
	{
		if (FirstPersonParts[i]) SkinParts.Emplace(FirstPersonParts[i], FirstPersonPartSlots.IsValidIndex(i) ? FirstPersonPartSlots[i] : 0u);
	}
	DrawOverlays(Look, *Cache, SkinParts);
	Lap(TEXT("overlays"));
	for (const TPair<USkeletalMeshComponent*, uint32>& P : SkinParts) OverlaySkinParts.Emplace(P.Key, P.Value);
	BuildArtObjects(Look, *Cache);
	Lap(TEXT("art"));
	BuildBehavior();
	Lap(TEXT("behaviour"));
	// Posed now, before the new parts are first drawn: unposed, every bone sits at the feet and the body is a heap on
	// the floor for a frame (and for as long as rebuilds come every frame: a slider dragged, hairstyles flicked through).
	if (Leader && Leader->GetSkeletalMeshAsset())
	{
		Leader->TickAnimation(0.f, false);
		Leader->RefreshBoneTransforms();
		TArray<USkeletalMeshComponent*> Followers(BodyParts);
		for (const auto& Copy : OwnerBodyParts) Followers.Add(Copy.Get()); // (the owner's own copies of the head)
		for (USkeletalMeshComponent* Part : Followers)
		{
			if (!Part || Part == Leader || !Part->GetSkeletalMeshAsset() || !Part->IsRegistered()) continue;
			Part->TickAnimation(0.f, false);
			Part->RefreshBoneTransforms();
		}
	}
	BuiltWeapon = FFormKey();
	bWeaponDirty = true; // the weapon goes back on the rebuilt body
	Lap(TEXT("pose"));
	FString Times;
	double Total = 0.0;
	for (const TPair<const TCHAR*, double>& T : Took) { Total += T.Value; if (T.Value >= 1.0) Times += FString::Printf(TEXT(", %s %.0f"), T.Key, T.Value); }
	UE_LOG(LogCEWorld, Log, TEXT("Body %s: %s %s, %d worn, %d models on %s (%.0f ms%s)"), *GetName(), *Appearance.Race.ToKey().ToString(), Appearance.bFemale ? TEXT("female") : TEXT("male"),
		Appearance.Worn.Num(), BodyParts.Num(), *Look.Skeleton, Total, *Times);
}


void ACECharacter::ApplyFaceExpression()
{
	// Set on the rigs the face parts follow: followers take their leader's morph weights for targets they have.
	for (USkeletalMeshComponent* Leader : { GetMesh(), OwnerBodyParts.Num() ? OwnerBodyParts[0].Get() : nullptr })
	{
		if (!Leader) continue;
		for (int32 Id = 0; Id < CEWorld::NumMfgMorphs; ++Id)
		{
			Leader->SetMorphTarget(CEWorld::MfgMorphName(Id), FaceExpression.IsValidIndex(Id) ? FaceExpression[Id] / 100.f : 0.f);
		}
	}
}

void ACECharacter::TickLipMovement(float DeltaSeconds)
{
	const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
	FCEMouthShape Shape;
	const bool bSpeaking = State && !GetScriptReference().IsNull() && State->VoiceMouthOf(GetScriptReference(), Shape);
	if (!bSpeaking && !bLipsMoving) return;
	static const IConsoleVariable* LipLog = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Anim.LipLog"));
	if (bSpeaking && !bLipsMoving && LipLog && LipLog->GetInt() > 0)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Lips: %s (%s) speaks; %d heads to move"), *GetName(), *GetScriptReference().ToString(), OwnerBodyParts.Num() ? 2 : 1);
	}
	// Quick to a new shape, a little slower out of one, as a mouth does; shut once the line is over.
	const float Target[6] = { Shape.Loud, Shape.Open, Shape.Wide, Shape.Round, Shape.Closed, Shape.Hiss };
	float Most = 0.f;
	for (int32 i = 0; i < 6; ++i)
	{
		Mouth[i] = FMath::FInterpTo(Mouth[i], Target[i], DeltaSeconds, Target[i] > Mouth[i] ? 30.f : 16.f);
		Most = FMath::Max(Most, Mouth[i]);
	}
	if (!bSpeaking && Most < 0.02f)
	{
		bLipsMoving = false;
		for (float& M : Mouth) M = 0.f;
		ApplyFaceExpression();
		return;
	}
	bLipsMoving = true;
	if (!WasRecentlyRendered(0.5f)) return;
	const float Loud = Mouth[0], Open = Mouth[1], Wide = Mouth[2], Round = Mouth[3], Closed = Mouth[4], Hiss = Mouth[5];
	// Some opening with any sound; more for an open vowel, a little for rounding; none as the lips meet.
	const float Jaw = FMath::Clamp((0.3f * Loud + 0.5f * Open + 0.15f * Round + 0.05f * Hiss) * (1.f - Closed), 0.f, 0.8f);
	const float Part = (1.f - Closed) * (1.f - 0.6f * Round);
	struct FShape { const TCHAR* Name; float Weight; };
	const FShape Shapes[] = {
		{ TEXT("JawOpen"), Jaw },
		{ TEXT("LLwrLipDn"), (0.3f * Open + 0.15f * Loud + 0.25f * Hiss) * Part }, { TEXT("RLwrLipDn"), (0.3f * Open + 0.15f * Loud + 0.25f * Hiss) * Part },
		{ TEXT("LUprLipUp"), (0.2f * Open + 0.25f * Wide + 0.3f * Hiss) * Part }, { TEXT("RUprLipUp"), (0.2f * Open + 0.25f * Wide + 0.3f * Hiss) * Part },
		{ TEXT("LLipCornerOut"), 0.45f * Wide + 0.15f * Hiss }, { TEXT("RLipCornerOut"), 0.45f * Wide + 0.15f * Hiss },
		{ TEXT("LLipCornerIn"), 0.45f * Round }, { TEXT("RLipCornerIn"), 0.45f * Round },
		{ TEXT("Pucker"), 0.7f * Round }, { TEXT("UprLipFunnel"), 0.45f * Round }, { TEXT("LwrLipFunnel"), 0.45f * Round },
		{ TEXT("UprLipRollIn"), 0.35f * Closed }, { TEXT("LwrLipRollIn"), 0.35f * Closed } };
	auto Base = [this](const FName& Name)
	{
		for (int32 Id = 0; Id < CEWorld::NumMfgMorphs; ++Id)
			if (CEWorld::MfgMorphName(Id) == Name) return FaceExpression.IsValidIndex(Id) ? FaceExpression[Id] / 100.f : 0.f;
		return 0.f;
	};
	for (USkeletalMeshComponent* Leader : { GetMesh(), OwnerBodyParts.Num() ? OwnerBodyParts[0].Get() : nullptr })
	{
		if (!Leader) continue;
		for (const FShape& S : Shapes)
		{
			const FName Name(S.Name);
			Leader->SetMorphTarget(Name, FMath::Min(1.f, Base(Name) + S.Weight));
		}
	}
}

void ACECharacter::ApplyBoneAdjustments()
{
	TArray<TPair<FName, FTransform3f>> Offsets;
	for (const FCEBoneAdjustment& A : BoneAdjustments) Offsets.Emplace(A.Bone, FTransform3f(A.Turn, A.Move, A.Scale));
	for (USkeletalMeshComponent* Leader : { GetMesh(), OwnerBodyParts.Num() ? OwnerBodyParts[0].Get() : nullptr })
	{
		if (UCEAnimInstance* Anim = Leader ? Cast<UCEAnimInstance>(Leader->GetAnimInstance()) : nullptr) Anim->SetAdjustments(Offsets);
	}
}

void ACECharacter::BuildFirstPersonBody(const FCEActorLook& Look, UCEAssetCache& Cache, const TArray<TPair<FName, FTransform3f>>& BodyOffsets)
{
	TArray<TPair<FName, FTransform>> ShownArms;
	if (UCEAnimInstance* Old = FirstPersonParts.Num() && FirstPersonParts[0] ? Cast<UCEAnimInstance>(FirstPersonParts[0]->GetAnimInstance()) : nullptr) ShownArms = Old->GetShownPose();
	for (USkeletalMeshComponent* Part : FirstPersonParts) if (Part) Part->DestroyComponent();
	for (USkeletalMeshComponent* Part : OwnerBodyParts) if (Part) Part->DestroyComponent();
	for (UStaticMeshComponent* Part : FirstPersonWeaponParts) if (Part) Part->DestroyComponent();
	for (UStaticMeshComponent* Part : FirstPersonScopeComponents) if (Part) Part->DestroyComponent();
	FirstPersonParts.Reset();
	FirstPersonPartSlots.Reset();
	OwnerBodyParts.Reset();
	FirstPersonWeaponParts.Reset();
	FirstPersonScopeComponents.Reset();
	FirstPersonScopeParts.Reset();
	FirstPersonBones.Reset();
	bFirstPersonShown = false;
	bPipboyDirty = true;
	ClearAnimObjects();
	if (IsNpc() || bPortrait || !CVarFirstPersonArms.GetValueOnGameThread() || Look.FirstPersonBody.IsEmpty()) return;
	// The first-person skeleton sits in "_1stperson" beside the body's ("meshes/actors/character/characterassets/skeleton.nif").
	const FString BodySkeletonPath = Look.AnimationSkeleton.IsEmpty() ? Look.Skeleton : Look.AnimationSkeleton;
	FirstPersonMeshSkeleton = FPaths::GetPath(FPaths::GetPath(BodySkeletonPath)) + TEXT("/_1stperson/characterassets/skeleton.nif");
	TArray<FString> Paths = Look.FirstPersonBody;
	Paths.Add(FirstPersonMeshSkeleton);
	FCEAssetLoadStats Stats;
	Cache.LoadActorModels(Paths, Stats);
	USkeletalMeshComponent* Leader = nullptr;
	TArray<TPair<USkeletalMeshComponent*, uint32>> SkinParts;
	TArray<TPair<USkeletalMeshComponent*, const FCETextureSwap*>> Swaps;
	for (int32 i = 0; i < Look.FirstPersonBody.Num(); ++i)
	{
		if (const FString Hide = CVarHideModel.GetValueOnGameThread(); !Hide.IsEmpty() && Look.FirstPersonBody[i].Contains(Hide)) continue;
		USkeletalMesh* PartMesh = Cache.GetSkeletalMesh(Look.FirstPersonBody[i], FirstPersonMeshSkeleton);
		if (!PartMesh)
		{
			const FCEActorModel* Model = Cache.FindActorModel(Look.FirstPersonBody[i]);
			UE_LOG(LogCEWorld, Log, TEXT("Body %s: first person model %s not built (%s)"), *GetName(), *Look.FirstPersonBody[i],
				!Model ? TEXT("not loaded") : Model->Sections.IsEmpty() ? TEXT("no skinned shapes") : TEXT("doesn't fit the skeleton"));
			continue;
		}
		USkeletalMeshComponent* Part = NewObject<USkeletalMeshComponent>(this);
		Part->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Part->SetCastShadow(false);
		Part->SetOnlyOwnerSee(true);
		Part->SetFirstPersonPrimitiveType(EFirstPersonPrimitiveType::FirstPerson);
		// Always posed: placed where it isn't drawn (furniture's views), a pose that waited to be seen would never come.
		Part->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		if (!Leader)
		{
			// Placed at the view each frame (PlaceFirstPerson), whatever the body does.
			Part->SetupAttachment(GetRootComponent());
			Part->SetUsingAbsoluteLocation(true);
			Part->SetUsingAbsoluteRotation(true);
			Part->SetAnimInstanceClass(UCEAnimInstance::StaticClass());
			Leader = Part;
		}
		else
		{
			Part->SetupAttachment(Leader);
			Part->SetLeaderPoseComponent(Leader);
		}
		// Its bounds are the model at rest on the whole-body skeleton, where the arms hang nowhere near the eye (the
		// hands' sat a metre above it, so they were culled as off-screen): grown to everything the rig can reach.
		if (PartMesh->GetPositiveBoundsExtension().IsNearlyZero())
		{
			PartMesh->SetPositiveBoundsExtension(FVector(250.0));
			PartMesh->SetNegativeBoundsExtension(FVector(250.0));
		}
		Part->SetSkeletalMeshAsset(PartMesh);
		Part->SetHiddenInGame(true);
		Part->RegisterComponent();
		Cache.ApplyMaterialSwaps(*Part, BodyMaterialSwaps);
		FirstPersonParts.Add(Part);
		FirstPersonPartSlots.Add(Look.FirstPersonSlots.IsValidIndex(i) ? Look.FirstPersonSlots[i] : 0u);
		SkinParts.Emplace(Part, 0u);
		if (Look.FirstPersonSkinTextures.IsValidIndex(i) && !Look.FirstPersonSkinTextures[i].IsEmpty()) Swaps.Emplace(Part, &Look.FirstPersonSkinTextures[i]);
	}
	if (!Leader) return;
	FirstPersonBones = Cache.GetAnimationBones(FirstPersonMeshSkeleton);
	// The rig's origin moved up to its Camera node: the first-person scale (ce.Camera.FirstPersonScale) shrinks a
	// skinned part about its origin, which at the feet would pull the arms down out of view.
	if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(Leader->GetAnimInstance())) Anim->CarryPose(MoveTemp(ShownArms), 0.2f);
	if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(Leader->GetAnimInstance()); Anim && Leader->GetSkeletalMeshAsset())
	{
		const FReferenceSkeleton& RefSkeleton = Leader->GetSkeletalMeshAsset()->GetRefSkeleton();
		const int32 CameraBone = RefSkeleton.FindBoneIndex(TEXT("Camera"));
		if (CameraBone != INDEX_NONE && RefSkeleton.GetNum() > 0)
		{
			const FVector Eye = FAnimationRuntime::GetComponentSpaceTransformRefPose(RefSkeleton, CameraBone).GetLocation();
			const FVector Shift = RefSkeleton.GetRefBonePose()[0].GetRotation().UnrotateVector(-Eye);
			Anim->SetBoneOffsets({ TPair<FName, FTransform3f>(RefSkeleton.GetBoneName(0), FTransform3f(FQuat4f::Identity, FVector3f(Shift), FVector3f::OneVector)) });
		}
	}
	if (Swaps.Num())
	{
		TArray<FString> Colors, Normals, Linear;
		for (const TPair<USkeletalMeshComponent*, const FCETextureSwap*>& S : Swaps)
		{
			if (!S.Value->Diffuse.IsEmpty()) Colors.AddUnique(S.Value->Diffuse);
			if (!S.Value->Normal.IsEmpty()) Normals.AddUnique(S.Value->Normal);
			if (!S.Value->SmoothSpec.IsEmpty()) Linear.AddUnique(S.Value->SmoothSpec);
		}
		Cache.LoadTextures(Colors, Normals, Stats, Linear);
		for (const TPair<USkeletalMeshComponent*, const FCETextureSwap*>& S : Swaps)
		{
			for (int32 Slot = 0; Slot < S.Key->GetNumMaterials(); ++Slot)
			{
				if (!(Cache.GetSkinFlags(S.Key->GetMaterial(Slot)) & 3)) continue;
				UMaterialInstanceDynamic* Mid = OwnMaterial(S.Key, Slot, Cache);
				if (!Mid) continue;
				if (UTexture2D* T = Cache.FindTexture(S.Value->Diffuse)) Mid->SetTextureParameterValue(TEXT("Diffuse"), T);
				if (UTexture2D* T = Cache.FindTexture(S.Value->Normal)) Mid->SetTextureParameterValue(TEXT("Normal"), T);
				if (UTexture2D* T = Cache.FindTexture(S.Value->SmoothSpec)) Mid->SetTextureParameterValue(TEXT("SmoothSpec"), T);
			}
		}
	}
	ApplySkin(Look, Cache, SkinParts);

	// The body as its owner sees it: the same parts and materials with the arms folded into the shoulders.
	USkeletalMeshComponent* OwnerLeader = nullptr;
	for (int32 i = 0; i < NumBodyOnlyParts && i < BodyParts.Num(); ++i)
	{
		USkeletalMeshComponent* Source = BodyParts[i];
		if (!Source || !Source->GetSkeletalMeshAsset() || HeadWornParts.Contains(Source)) continue;
		USkeletalMeshComponent* Copy = NewObject<USkeletalMeshComponent>(this);
		Copy->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Copy->SetCastShadow(false);
		Copy->SetOnlyOwnerSee(true);
		if (!OwnerLeader)
		{
			Copy->SetupAttachment(GetMesh());
			Copy->SetAnimInstanceClass(UCEAnimInstance::StaticClass());
			OwnerLeader = Copy;
		}
		else
		{
			Copy->SetupAttachment(OwnerLeader);
			Copy->SetLeaderPoseComponent(OwnerLeader);
		}
		Copy->SetSkeletalMeshAsset(Source->GetSkeletalMeshAsset());
		for (int32 Slot = 0; Slot < Source->GetNumMaterials(); ++Slot) Copy->SetMaterial(Slot, Source->GetMaterial(Slot));
		Copy->SetHiddenInGame(true);
		Copy->RegisterComponent();
		OwnerBodyParts.Add(Copy);
	}
	if (UCEAnimInstance* Anim = OwnerLeader ? Cast<UCEAnimInstance>(OwnerLeader->GetAnimInstance()) : nullptr)
	{
		TArray<TPair<FName, FTransform3f>> Offsets = BodyOffsets;
		const FTransform3f Folded(FQuat4f::Identity, FVector3f::ZeroVector, FVector3f(0.001f));
		Offsets.Emplace(FName(TEXT("LArm_UpperArm")), Folded);
		Offsets.Emplace(FName(TEXT("RArm_UpperArm")), Folded);
		Anim->SetBoneOffsets(MoveTemp(Offsets));
	}
	ApplyBoneAdjustments();
	UE_LOG(LogCEWorld, Log, TEXT("Body %s: first person %d models on %s (%s), owner's body copy %d parts"), *GetName(), FirstPersonParts.Num(), *FirstPersonMeshSkeleton,
		*FString::Join(Look.FirstPersonBody, TEXT(", ")), OwnerBodyParts.Num());
}

void ACECharacter::BuildFirstPersonWeapon(const TArray<FCEWeaponPart>& Parts, UCEAssetCache& Cache, const FCEGameData& Data)
{
	for (UStaticMeshComponent* Part : FirstPersonWeaponParts) if (Part) Part->DestroyComponent();
	for (UStaticMeshComponent* Part : FirstPersonScopeComponents) if (Part) Part->DestroyComponent();
	FirstPersonWeaponParts.Reset();
	FirstPersonScopeComponents.Reset();
	FirstPersonScopeParts.Reset();
	ScopeSequence.Reset();
	if (bScopeAimed && IsLocallyControlled()) if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->SetImageSpaceModifier(TEXT("scope"), FFormKey());
	bScopeAimed = false;
	if (FirstPersonParts.IsEmpty() || !FirstPersonParts[0]) return;
	USkeletalMeshComponent* Arms = FirstPersonParts[0];
	const FName Socket = Arms->DoesSocketExist(TEXT("WEAPON")) ? FName(TEXT("WEAPON")) : FName(TEXT("RArm_Hand"));
	// The game's first-person parts: a mod's "_1" model where there is one (a see-through scope's, with its lens).
	TArray<FString> Models;
	for (const FCEWeaponPart& Part : Parts)
	{
		Models.Add(CEWorld::FirstPersonPartModel(Data, Part.Model));
		UE_LOG(LogCEWorld, Log, TEXT("First-person weapon part %s -> %s"), *Part.Model, *Models.Last());
	}
	{
		TArray<FString> Load;
		for (int32 i = 0; i < Parts.Num(); ++i) if (Models[i] != Parts[i].Model) Load.AddUnique(Models[i]);
		FCEAssetLoadStats Stats;
		if (Load.Num()) Cache.LoadMeshes(Load, Stats);
	}
	auto Add = [&](UStaticMesh* PartMesh, const FTransform& At, bool bScope)
	{
		UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(this);
		Component->SetStaticMesh(PartMesh);
		Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Component->SetCastShadow(false);
		Component->SetOnlyOwnerSee(true);
		Component->SetFirstPersonPrimitiveType(EFirstPersonPrimitiveType::FirstPerson);
		Component->SetupAttachment(Arms, Socket);
		Component->SetRelativeTransform(At);
		Component->SetHiddenInGame(!bFirstPersonShown);
		Component->RegisterComponent();
		(bScope ? FirstPersonScopeComponents : FirstPersonWeaponParts).Add(Component);
	};
	for (int32 i = 0; i < Parts.Num(); ++i)
	{
		const FCEWeaponPart& Part = Parts[i];
		FString Model = Models[i];
		if (!Cache.FindMesh(Model) && !Cache.FindAnimated(Model)) Model = Part.Model;
		const FTransform PartAt = CEWorld::ToUnrealTransform(Part.Transform.Rotation, Part.Transform.Translation, Part.Transform.Scale);
		if (UStaticMesh* PartMesh = Cache.FindMesh(Model)) Add(PartMesh, PartAt, false);
		// Its nodes switched by its sequences (the plain scope; the lens and reticle seen down it): each its own mesh.
		const FCEAnimatedModel* Animated = Cache.FindAnimated(Model);
		if (Model != Part.Model || Animated)
		{
			UE_LOG(LogCEWorld, Log, TEXT("First-person weapon part %s: %s, %d switched nodes, %d sequences"), *Model, Cache.FindMesh(Model) ? TEXT("mesh") : TEXT("no mesh"),
				Animated ? Animated->Parts.Num() : 0, Animated ? Animated->Sequences.Num() : 0);
		}
		if (!Animated || Animated->Sequences.IsEmpty()) continue;
		for (int32 p = 0; p < Animated->Parts.Num(); ++p)
		{
			UStaticMesh* SwitchedMesh = Animated->PartMeshes.IsValidIndex(p) ? Animated->PartMeshes[p] : nullptr;
			if (!SwitchedMesh || (Animated->HiddenParts.IsValidIndex(p) && Animated->HiddenParts[p])) continue;
			const FNifTransform Local = Animated->PartToMesh(p, nullptr, 0.f);
			Add(SwitchedMesh, CEWorld::ToUnrealTransform(Local.Rotation, Local.Translation, Local.Scale) * PartAt, true);
			FirstPersonScopeParts.Add({ Animated, p, Animated->Parts[p].bStartsHidden });
		}
	}
	if (FirstPersonScopeParts.Num())
	{
		PlayScopeSequence(TEXT("scopeInit"));
		UE_LOG(LogCEWorld, Log, TEXT("First-person weapon: %d switched scope parts; zoom x%.2f offset %s, sighted in %.2fs%s"), FirstPersonScopeParts.Num(),
			DrawnZoom.FovMult, *DrawnZoom.CameraOffset.ToString(), DrawnSightedSeconds, DrawnZoom.bHasScope ? TEXT(", has scope screen") : TEXT(""));
	}
}

void ACECharacter::PlayScopeSequence(const FString& Name)
{
	if (FirstPersonScopeParts.IsEmpty()) return;
	ScopeSequence = Name;
	ScopeTime = 0.f;
	TickScopeParts(0.f);
}

void ACECharacter::TickScopeParts(float DeltaTime)
{
	if (FirstPersonScopeParts.IsEmpty() || ScopeSequence.IsEmpty()) return;
	ScopeTime += DeltaTime;
	static IConsoleVariable* const DrawWeapon = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Weapon.Draw"));
	const bool bShow = bWeaponDrawn && (!DrawWeapon || DrawWeapon->GetBool());
	for (int32 i = 0; i < FirstPersonScopeParts.Num(); ++i)
	{
		FScopePart& S = FirstPersonScopeParts[i];
		const FNifSequence* Sequence = S.Model ? S.Model->FindSequence(ScopeSequence) : nullptr;
		if (!Sequence) continue; // a model without it keeps its last state
		const float Time = FMath::Clamp(Sequence->StartTime + ScopeTime, Sequence->StartTime, Sequence->StopTime);
		// Hidden when its own node's keys or any enclosing node's say so.
		bool bOff = false;
		for (int32 Node = S.Part; Node != INDEX_NONE && !bOff; Node = S.Model->Parts.IsValidIndex(Node) ? S.Model->Parts[Node].Parent : INDEX_NONE)
		{
			for (const FNifTrack& Track : Sequence->Tracks)
			{
				if (Track.Part == Node && Track.Visible.Num() && !Track.SampleVisible(Time)) { bOff = true; break; }
			}
		}
		if (bOff == S.bHidden && DeltaTime > 0.f) continue;
		S.bHidden = bOff;
		if (UStaticMeshComponent* Component = FirstPersonScopeComponents.IsValidIndex(i) ? FirstPersonScopeComponents[i].Get() : nullptr)
		{
			Component->SetVisibility(bShow && !bOff);
		}
	}
}

void ACECharacter::SetPipboyHidden(bool bOff)
{
	if (!HasAuthority() || IsNpc()) return;
	PipboyLocal = -1;
	if (bPipboyHidden == bOff) return;
	bPipboyHidden = bOff;
	UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy: %s %s"), *GetName(), bOff ? TEXT("off the arm") : TEXT("on the arm"));
	ShowPipboy();
}

void ACECharacter::HandlePipboyEvents(const TArray<FName>& Raised)
{
	if (IsNpc()) return;
	static const FName Cull(TEXT("CullBone.PipboyBone")), Uncull(TEXT("UncullBone.PipboyBone"));
	for (const FName& E : Raised)
	{
		if (E != Cull && E != Uncull) continue;
		const bool bHide = E == Cull;
		if (HasAuthority()) SetPipboyHidden(bHide);
		else
		{
			PipboyLocal = bHide ? 1 : 0;
			ShowPipboy();
		}
	}
}

void ACECharacter::UpdatePipboy()
{
	if (!bPipboyDirty || IsNpc() || !HasBody()) return;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Cache || !Data) return;
	bPipboyDirty = false;
	for (UPrimitiveComponent* Part : PipboyParts) if (Part) Part->DestroyComponent();
	PipboyParts.Reset();
	// The game's Pip-Boy (an armour the engine gives the player): its addon's models, third and first person.
	static const FFormKey Pipboy = CEData::ParseFormKey(TEXT("Fallout4.esm:021B3B"));
	const FFormDatabase& Db = Data->GetDatabase();
	FRecordData Armor, Addon;
	if (Pipboy.IsNull() || !Db.Read(Pipboy, Armor, Error)) return;
	const FFormKey AddonKey = Armor.GetFormKey(CEData::MakeTag("MODL"));
	if (AddonKey.IsNull() || !Db.Read(AddonKey, Addon, Error)) return;
	const bool bFemale = Appearance.bFemale;
	auto Model = [&](uint32 Female, uint32 Male) -> FString
	{
		FString M = bFemale ? Addon.GetString(Female) : FString();
		if (M.IsEmpty()) M = Addon.GetString(Male);
		return M.IsEmpty() ? M : CEData::MeshDataPath(M);
	};
	const FString Third = Model(CEData::MakeTag("MOD3"), CEData::MakeTag("MOD2")), First = Model(CEData::MakeTag("MOD5"), CEData::MakeTag("MOD4"));
	// Worn like the vault's NPCs wear theirs: a model on the skeleton, its own nodes (hinge, clasps, plug) added
	// under PipboyBone, following the arm's pose.
	auto Attach = [&](const FString& Path, USkeletalMeshComponent* Leader, const FString& Skeleton, bool bFirst) -> bool
	{
		if (Path.IsEmpty() || !Leader || Skeleton.IsEmpty()) return false;
		FCEAssetLoadStats Stats;
		Cache->LoadActorModels({ Path, Skeleton }, Stats);
		const FCEActorModel* Actor = Cache->FindActorModel(Path);
		// (First person: always its pieces on the bone - its shapes hang off its own nodes, which the arms' skeleton
		// lacks, so skinned to it they went nowhere to be seen; and its screen is a piece of its own to draw on.)
		USkeletalMesh* Mesh = !bFirst && Actor && Actor->Sections.Num() ? Cache->GetSkeletalMesh(Path, Skeleton) : nullptr;
		if (!Mesh)
		{
			// Rigid (the game's own Pip-Boy models): its pieces as they rest, on the bone.
			static const FName Bone(TEXT("PipboyBone"));
			if (!Leader->DoesSocketExist(Bone))
			{
				UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy %s: %s has no PipboyBone"), *Path, *Skeleton);
				return false;
			}
			// (Loaded as a mesh here: unless something else had loaded it already, it wasn't, and the Pip-Boy went undrawn.)
			Cache->LoadMeshes({ Path }, Stats);
			TArray<TPair<UStaticMesh*, FTransform>> Pieces;
			if (UStaticMesh* Whole = Cache->FindMesh(Path)) Pieces.Emplace(Whole, FTransform::Identity);
			if (const FCEAnimatedModel* Model = Cache->FindAnimated(Path))
			{
				for (int32 p = 0; p < Model->Parts.Num() && p < Model->PartMeshes.Num(); ++p)
				{
					if (!Model->PartMeshes[p] || (Model->HiddenParts.IsValidIndex(p) && Model->HiddenParts[p])) continue;
					const FNifTransform Rest = Model->PartToMesh(p, nullptr, 0.f);
					Pieces.Emplace(Model->PartMeshes[p], CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale));
				}
			}
			if (Pieces.IsEmpty()) UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy %s: nothing to draw (actor model %d sections)"), *Path, Actor ? Actor->Sections.Num() : -1);
			for (const TPair<UStaticMesh*, FTransform>& Piece : Pieces)
			{
				UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
				C->SetStaticMesh(Piece.Key);
				C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				if (bFirst)
				{
					C->SetCastShadow(false);
					C->SetOnlyOwnerSee(true);
					C->SetFirstPersonPrimitiveType(EFirstPersonPrimitiveType::FirstPerson);
				}
				else C->bCastHiddenShadow = true;
				C->SetupAttachment(Leader, Bone);
				C->SetRelativeTransform(Piece.Value);
				C->RegisterComponent();
				PipboyParts.Add(C);
				PipboyFirst.Add(bFirst);
			}
			return Pieces.Num() > 0;
		}
		USkeletalMeshComponent* C = NewObject<USkeletalMeshComponent>(this);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		if (bFirst)
		{
			C->SetCastShadow(false);
			C->SetOnlyOwnerSee(true);
			C->SetFirstPersonPrimitiveType(EFirstPersonPrimitiveType::FirstPerson);
			C->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		}
		else C->bCastHiddenShadow = true;
		C->SetupAttachment(Leader);
		C->SetSkeletalMeshAsset(Mesh);
		C->SetLeaderPoseComponent(Leader);
		C->RegisterComponent();
		PipboyParts.Add(C);
		PipboyFirst.Add(bFirst);
		return true;
	};
	PipboyFirst.Reset();
	const bool bThird = Attach(Third, GetMesh(), MeshSkeleton, false);
	const bool bFirstDrawn = Attach(First, FirstPersonParts.Num() ? FirstPersonParts[0].Get() : nullptr, FirstPersonMeshSkeleton, true);
	PipboyFirstModel = First;
	bPipboyScreenSearched = false;
	PipboyScreenPart.Reset();
	PipboyScreenSlot = INDEX_NONE;
	PipboyScreenCovers.Reset();
	PipboyScreenOriginal = nullptr;
	UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy on %s: %s (%s), first person %s (%s)%s"), *GetName(), *Third, bThird ? TEXT("drawn") : TEXT("not drawn"),
		*First, bFirstDrawn ? TEXT("drawn") : TEXT("not drawn"), HasPipboy() ? TEXT("") : TEXT(", off the arm for now"));
	ShowPipboy();
}

void ACECharacter::ShowPipboy()
{
	const bool bOn = HasPipboy();
	for (int32 i = 0; i < PipboyParts.Num(); ++i)
	{
		UPrimitiveComponent* Part = PipboyParts[i];
		if (!Part) continue;
		if (PipboyFirst.IsValidIndex(i) && PipboyFirst[i]) Part->SetHiddenInGame(!bOn || !bFirstPersonShown);
		else
		{
			Part->SetHiddenInGame(!bOn);
			Part->SetOwnerNoSee(bFirstPersonShown);
		}
	}
}

void ACECharacter::ShowFirstPerson(bool bShow)
{
	bFirstPersonShown = bShow;
	// (A menu showing something where they'd be hides the arms and weapon; the view stays the first person's.)
	const bool bArmsSeen = bShow && !bHideFirstPersonForMenu;
	// (The Pip-Boy raised: the weapon's put away meanwhile, as the game's.)
	const bool bWeaponSeen = bArmsSeen && !bFirstPersonPipboyGraph;
	for (USkeletalMeshComponent* Part : FirstPersonParts) if (Part) Part->SetHiddenInGame(!bArmsSeen);
	for (UStaticMeshComponent* Part : FirstPersonWeaponParts) if (Part) Part->SetHiddenInGame(!bWeaponSeen);
	for (UStaticMeshComponent* Part : FirstPersonScopeComponents) if (Part) Part->SetHiddenInGame(!bWeaponSeen);
	for (USkeletalMeshComponent* Part : OwnerBodyParts) if (Part) Part->SetHiddenInGame(!bShow);
	// The body itself: everyone else's, and its shadow (the owner's too).
	for (int32 i = 0; i < NumBodyOnlyParts && i < BodyParts.Num(); ++i)
	{
		if (!BodyParts[i]) continue;
		BodyParts[i]->bCastHiddenShadow = true;
		BodyParts[i]->SetOwnerNoSee(bShow || (!bOwnHeadShown && HeadWornParts.Contains(BodyParts[i])));
	}
	// Overlays: a body layer is seen by its owner when its part is (made while the arms were hidden, a bruise hung in
	// front of the first-person view where the body's arm was); the arms' layers show with the arms.
	for (int32 i = 0; i < OverlayLayers.Num(); ++i)
	{
		USkeletalMeshComponent* Layer = OverlayLayers[i];
		USkeletalMeshComponent* Source = OverlaySources.IsValidIndex(i) ? OverlaySources[i].Get() : nullptr;
		if (!Layer || !Source) continue;
		if (FirstPersonParts.Contains(Source)) Layer->SetHiddenInGame(!bShow);
		else Layer->SetOwnerNoSee(Source->bOwnerNoSee);
	}
	for (UStaticMeshComponent* Part : WeaponParts)
	{
		if (!Part) continue;
		Part->SetCastHiddenShadow(Part->IsVisible()); // (a holstered weapon's parts are hidden: no shadow of it in the hand)
		Part->SetOwnerNoSee(bShow);
	}
	ShowPipboy();
	ShowAnimObjects();
}

bool ACECharacter::ViewThroughFirstPersonCamera(FMinimalViewInfo& View)
{
	USkeletalMeshComponent* Arms = FirstPersonParts.Num() ? FirstPersonParts[0].Get() : nullptr;
	static const FName CameraBone(TEXT("Camera"));
	const int32 Bone = Arms && Arms->GetSkeletalMeshAsset() ? Arms->GetBoneIndex(CameraBone) : INDEX_NONE;
	if (Bone == INDEX_NONE) return false;
	// The rig's root at the feet, facing the way the body does (its origin is at the rest eye: BuildFirstPersonBody).
	const FReferenceSkeleton& RefSkeleton = Arms->GetSkeletalMeshAsset()->GetRefSkeleton();
	const FTransform Rest = FAnimationRuntime::GetComponentSpaceTransformRefPose(RefSkeleton, Bone);
	const FQuat Facing = FRotator(0.0, GetActorRotation().Yaw, 0.0).Quaternion() * FRotator(0.0, 90.0, 0.0).Quaternion();
	const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	Arms->SetWorldLocationAndRotation(Feet + Facing.RotateVector(Rest.GetLocation()), Facing);
	// The view: the Camera node as posed, its rest orientation being the rig's forward.
	const FTransform Camera = Arms->GetBoneTransform(Bone, Arms->GetComponentTransform());
	View.Location = Camera.GetLocation();
	View.Rotation = (Camera.GetRotation() * Rest.GetRotation().Inverse() * FRotator(0.0, 90.0, 0.0).Quaternion().Inverse()).Rotator();
	static double LastLog = 0.0;
	if (CVarFirstPersonLog.GetValueOnGameThread() && FPlatformTime::Seconds() - LastLog > 0.5)
	{
		LastLog = FPlatformTime::Seconds();
		const int32 Control = Arms->GetBoneIndex(TEXT("Camera Control"));
		UE_LOG(LogCEWorld, Log, TEXT("First person furniture view: at %s %s (camera node CS %s, camera control CS %s local %s)"), *View.Location.ToCompactString(), *View.Rotation.ToCompactString(),
			*Arms->GetBoneTransform(Bone, FTransform::Identity).ToString(), Control != INDEX_NONE ? *Arms->GetBoneTransform(Control, FTransform::Identity).ToString() : TEXT("-"),
			Control != INDEX_NONE ? *Arms->GetBoneSpaceTransforms()[Control].ToString() : TEXT("-"));
	}
	return true;
}

void ACECharacter::UpdateLeftHandIK(const FCEBehaviorRuntime& Graph, UCEAnimInstance& Anim, float DeltaSeconds)
{
	// The graph switches the left hand's IK on while a gun is held in both hands (off for reloads, holstering, a
	// one-handed pose): the hand eases onto the gun's grip and off it again. Only with a weapon out: the switch can be
	// left on in the unarmed graph, and an idle's grip target (where a gun would be: by the right hand in a replaced
	// female idle) then pulled the left arm through the body.
	const bool bOn = CVarLeftHandIK.GetValueOnGameThread() && !bDead && bWeaponDrawn && !EquippedWeapon.ToKey().IsNull()
		&& Graph.Get(TEXT("LeftHandIKOn")) > 0.5;
	const float Was = LeftHandIKWeight;
	LeftHandIKWeight = FMath::FInterpConstantTo(LeftHandIKWeight, bOn ? 1.f : 0.f, DeltaSeconds, 5.f);
	if (CVarLeftHandIKLog.GetValueOnGameThread() && (Was > 0.f) != (LeftHandIKWeight > 0.f))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Hand IK %s: left hand %s"), *GetName(), LeftHandIKWeight > 0.f ? TEXT("onto the grip") : TEXT("off it"));
	}
	Anim.SetLeftHandIK(LeftHandIKWeight);
}

void ACECharacter::UpdateLookAt(const FCEBehaviorRuntime& Graph, UCEAnimInstance& Anim, float DeltaSeconds)
{
	// What it looks at: a player near it (the one talking with it, or passing close), at their eyes. The graph says
	// which bones turn and how far (its look-at modifiers, while running and switched on: not mid-attack, not asleep).
	const TArray<FCELookAtBone> Bones = IsNpc() && !bDead && CVarLookAt.GetValueOnGameThread() ? Graph.GetLookAtBones() : TArray<FCELookAtBone>();
	FVector Target = FVector::ZeroVector;
	bool bTarget = false;
	// A script's look-at wins (SetLookAt: a scene's speaker turning to whom it talks to).
	if (Bones.Num() && (ScriptLookAtActor.IsValid() || !ScriptLookAtPoint.IsZero()))
	{
		const APawn* Pawn = Cast<APawn>(ScriptLookAtActor.Get());
		Target = Pawn ? Pawn->GetPawnViewLocation() : ScriptLookAtActor.IsValid() ? ScriptLookAtActor->GetActorLocation() : ScriptLookAtPoint;
		bTarget = true;
	}
	else if (Bones.Num())
	{
		double Best = CVarLookAtRange.GetValueOnGameThread();
		const FVector Forward = GetActorForwardVector();
		// As far round as its bones turn between them (a person's spine to head, a robot's eye stalk), and a little more.
		float Reach = 0.f;
		for (const FCELookAtBone& L : Bones) Reach = FMath::Max(Reach, L.Name.IsNone() ? FMath::Max(L.Left, L.Right) : Reach + FMath::Max(L.Left, L.Right));
		Reach = FMath::Min(Reach + 15.f, 175.f);
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			const APawn* Player = It->Get() ? It->Get()->GetPawn() : nullptr;
			if (!Player || Player == this) continue;
			const FVector Eye = Player->GetPawnViewLocation();
			const FVector To = Eye - GetActorLocation();
			const double Distance = To.Size2D();
			// Not behind it: past what it can turn to it lets go.
			if (Distance >= Best || FVector::DotProduct(To.GetSafeNormal2D(), Forward.GetSafeNormal2D()) < FMath::Cos(FMath::DegreesToRadians(double(Reach)))) continue;
			Best = Distance;
			Target = Eye;
			bTarget = true;
		}
	}
	TSharedRef<FCELookAtPose> Look = MakeShared<FCELookAtPose>();
	Look->Target = Target.IsZero() ? LastLookAtTarget : Target;
	if (bTarget) LastLookAtTarget = Target;
	const float Frames = DeltaSeconds * 30.f;
	TSet<FName> Seen;
	for (const FCELookAtBone& L : Bones)
	{
		FName Name = L.Name;
		if (Name.IsNone() && BehaviorBones.IsValid() && BehaviorBones->IsValidIndex(L.Index)) Name = (*BehaviorBones)[L.Index];
		if (Name.IsNone() || Seen.Contains(Name)) continue;
		Seen.Add(Name);
		// The gains: a fraction of the way each (thirtieth of a second) frame.
		float& W = LookAtWeights.FindOrAdd(Name);
		const float Gain = FMath::Clamp(bTarget ? L.OnGain : L.OffGain, 0.001f, 1.f);
		W = FMath::Lerp(W, bTarget ? 1.f : 0.f, 1.f - FMath::Pow(1.f - Gain, Frames));
		FCELookAtPose::FBone& Out = Look->Bones.AddDefaulted_GetRef();
		Out.Name = Name;
		Out.Forward = L.Forward;
		Out.Left = L.Left;
		Out.Right = L.Right;
		Out.Up = L.Up;
		Out.Down = L.Down;
		Out.Weight = W;
	}
	// Bones the graph stopped turning ease back.
	for (auto It = LookAtWeights.CreateIterator(); It; ++It)
	{
		if (Seen.Contains(It.Key())) continue;
		It.Value() = FMath::Lerp(It.Value(), 0.f, 1.f - FMath::Pow(0.9f, Frames));
		if (It.Value() < 0.01f) It.RemoveCurrent();
	}
	Anim.SetLookAt(Look->Bones.Num() ? TSharedPtr<const FCELookAtPose>(Look) : nullptr);
	static double LastLog = 0.0;
	if (CVarLookAtLog.GetValueOnGameThread() && Bones.Num() && FPlatformTime::Seconds() - LastLog > 1.0)
	{
		LastLog = FPlatformTime::Seconds();
		FString List;
		for (const FCELookAtPose::FBone& B : Look->Bones) List += FString::Printf(TEXT(" %s(w%.2f L%.0f R%.0f U%.0f D%.0f fwd %s)"), *B.Name.ToString(), B.Weight, B.Left, B.Right, B.Up, B.Down, *B.Forward.ToString());
		UE_LOG(LogCEWorld, Log, TEXT("Look at %s: target %s %s;%s"), *ActorReference.ToKey().ToString(), bTarget ? TEXT("player") : TEXT("none"), *Look->Target.ToCompactString(), *List);
	}
}

void ACECharacter::PlaceFirstPerson(const FMinimalViewInfo& View)
{
	USkeletalMeshComponent* Arms = FirstPersonParts.Num() ? FirstPersonParts[0].Get() : nullptr;
	if (!Arms) return;
	// The rig's Camera node at the eye, the rig turned with the view (yaw and pitch); the skeleton faces the game's +Y,
	// a quarter turn from Unreal's forward, as the body's does.
	static const FName CameraBone(TEXT("Camera"));
	const int32 Bone = Arms->GetBoneIndex(CameraBone);
	const FTransform CameraPose = Bone != INDEX_NONE ? Arms->GetBoneTransform(Bone, FTransform::Identity) : FTransform(FVector(0.0, 0.0, 172.0));
	const FVector Camera = CameraPose.GetLocation();
	// The game looks through the Camera node as the animation moves it (a weapon's idle tips it down onto the sights,
	// recoil kicks it): turned back by that, so the view stays the player's and the arms move instead.
	FQuat Turn = FQuat::Identity;
	if (Bone != INDEX_NONE && CVarFirstPersonCameraBone.GetValueOnGameThread() && Arms->GetSkeletalMeshAsset())
	{
		const FTransform Rest = FAnimationRuntime::GetComponentSpaceTransformRefPose(Arms->GetSkeletalMeshAsset()->GetRefSkeleton(), Bone);
		Turn = Rest.GetRotation() * CameraPose.GetRotation().Inverse();
	}
	FQuat Rotation = View.Rotation.Quaternion() * FRotator(0.0, 90.0, 0.0).Quaternion() * Turn;
	// On the sights, the eye moves by the weapon zoom's camera offset (game units, the rig's frame): z up lifts it to a
	// scope mounted high; negative y brings the eyepiece toward it (see-through scopes' high-FOV patch: more so, as a
	// wider view shows the scope smaller).
	const FVector3f ZoomOffset = DrawnZoom.CameraOffset * CVarScopeOffsetScale.GetValueOnGameThread();
	const FVector Eye = Camera + CEWorld::ToUnrealPosition(FVector3f(ZoomOffset.X, -ZoomOffset.Y, ZoomOffset.Z)) * AimZoom;
	FVector Location = View.Location - Rotation.RotateVector(Eye);
	// The arms hang from the chest, and the eye is held steady: as the body's chest bobs and sways with the stride
	// (its own clips move little, the body's a lot), the arms move with it about the eye. The chest's slow drift (its
	// stance, a weapon's pose) is followed, so only the stride's motion shows.
	static const FName ChestBone(TEXT("Chest"));
	const float Bob = CVarFirstPersonBob.GetValueOnGameThread();
	if (const int32 Chest = GetMesh()->GetBoneIndex(ChestBone); Chest != INDEX_NONE && Bob > 0.f)
	{
		const FTransform Now = GetMesh()->GetBoneTransform(Chest, FTransform::Identity);
		const float Dt = FMath::Min(GetWorld()->GetDeltaSeconds(), 0.1f);
		if (!bFirstPersonChestRest || FVector::Dist(Now.GetLocation(), FirstPersonChestRest.GetLocation()) > 60.0)
		{
			FirstPersonChestRest = Now;
			bFirstPersonChestRest = true;
		}
		const float Follow = 1.f - FMath::Exp(-Dt / 0.4f);
		FirstPersonChestRest.SetLocation(FMath::Lerp(FirstPersonChestRest.GetLocation(), Now.GetLocation(), double(Follow)));
		FirstPersonChestRest.SetRotation(FQuat::Slerp(FirstPersonChestRest.GetRotation(), Now.GetRotation(), Follow));
		// In the body's mesh space, then the world's; kept to a stride's worth.
		const FQuat MeshRotation = GetMesh()->GetComponentQuat();
		const FVector Offset = MeshRotation.RotateVector(Now.GetLocation() - FirstPersonChestRest.GetLocation()).GetClampedToMaxSize(8.0) * Bob;
		FQuat Sway = MeshRotation * (Now.GetRotation() * FirstPersonChestRest.GetRotation().Inverse()) * MeshRotation.Inverse();
		FVector Axis;
		float Angle;
		Sway.ToAxisAndAngle(Axis, Angle);
		Sway = FQuat(Axis, FMath::Clamp(FMath::UnwindRadians(Angle), -0.12f, 0.12f) * Bob * 0.5f);
		// Turned about the eye, so the view's centre stays.
		Rotation = Sway * Rotation;
		Location = View.Location + Sway.RotateVector(Location - View.Location) + Offset;
	}
	Arms->SetWorldLocationAndRotation(Location, Rotation);
	if (CVarFirstPersonLog.GetValueOnGameThread() == 3)
	{
		// Every frame: the eye in the actor's frame, and the arms' place and turn relative to the view.
		const FTransform Frame(FRotator(0.0, GetActorRotation().Yaw, 0.0), GetActorLocation());
		const FVector EyeLocal = Frame.InverseTransformPosition(View.Location);
		const FVector ArmsInView = View.Rotation.UnrotateVector(Location - View.Location);
		const FRotator ArmsTurn = (View.Rotation.Quaternion().Inverse() * Rotation).Rotator();
		UE_LOG(LogCEWorld, Log, TEXT("FPFRAME t=%.4f eye=%.2f,%.2f,%.2f arms=%.2f,%.2f,%.2f turn=%.2f,%.2f,%.2f bodyyaw=%.1f speed=%.0f"), GetWorld()->GetTimeSeconds(),
			EyeLocal.X, EyeLocal.Y, EyeLocal.Z, ArmsInView.X, ArmsInView.Y, ArmsInView.Z, ArmsTurn.Pitch, ArmsTurn.Yaw, ArmsTurn.Roll, BodyYaw, GetVelocity().Size2D());
	}
	static int32 AppliedDebug = 0;
	if (const int32 Debug = CVarFirstPersonDebug.GetValueOnGameThread(); Debug != AppliedDebug)
	{
		AppliedDebug = Debug;
		UE_LOG(LogCEWorld, Log, TEXT("First person debug %d"), Debug);
		for (USkeletalMeshComponent* Part : FirstPersonParts)
		{
			if (!Part) continue;
			Part->SetFirstPersonPrimitiveType((Debug & 1) ? EFirstPersonPrimitiveType::None : EFirstPersonPrimitiveType::FirstPerson);
		}
		for (USkeletalMeshComponent* Part : OwnerBodyParts)
		{
			if (!Part) continue;
			Part->VisibilityBasedAnimTickOption = (Debug & 2) ? EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones : EVisibilityBasedAnimTickOption::AlwaysTickPose;
		}
		if (OwnerBodyParts.Num() && OwnerBodyParts[0]) OwnerBodyParts[0]->SetLeaderPoseComponent((Debug & 8) ? GetMesh() : nullptr);
		for (UStaticMeshComponent* Part : FirstPersonWeaponParts)
		{
			if (Part) Part->SetFirstPersonPrimitiveType((Debug & 4) ? EFirstPersonPrimitiveType::None : EFirstPersonPrimitiveType::FirstPerson);
		}
	}
	// 3: the rig's bone chains (once).
	static bool bChainsLogged = false;
	if (CVarFirstPersonLog.GetValueOnGameThread() == 3 && !bChainsLogged && Arms->GetSkeletalMeshAsset())
	{
		bChainsLogged = true;
		const FReferenceSkeleton& Skel = Arms->GetSkeletalMeshAsset()->GetRefSkeleton();
		for (const TCHAR* Start : { TEXT("Camera"), TEXT("WEAPON"), TEXT("RArm_Hand"), TEXT("COM") })
		{
			FString Chain;
			for (int32 b = Skel.FindBoneIndex(Start); b != INDEX_NONE; b = Skel.GetParentIndex(b))
			{
				const FTransform C = Arms->GetBoneTransform(b, FTransform::Identity);
				Chain += FString::Printf(TEXT(" < %s %s"), *Skel.GetBoneName(b).ToString(), *C.GetLocation().ToCompactString());
			}
			UE_LOG(LogCEWorld, Log, TEXT("First person chain:%s"), *Chain);
		}
	}
	// 2: the weapon's place in view every frame (shaking).
	if (CVarFirstPersonLog.GetValueOnGameThread() == 2 && Arms->DoesSocketExist(TEXT("WEAPON")))
	{
		const FTransform W = Arms->GetSocketTransform(TEXT("WEAPON"));
		const FVector At = View.Rotation.UnrotateVector(W.GetLocation() - View.Location);
		const FVector Fwd = View.Rotation.UnrotateVector(W.GetUnitAxis(EAxis::Y));
		UE_LOG(LogCEWorld, Log, TEXT("FPW %.2f %.2f %.2f | %.3f %.3f %.3f | view %s | arms %s"), At.X, At.Y, At.Z, Fwd.X, Fwd.Y, Fwd.Z,
			*View.Location.ToCompactString(), *View.Rotation.UnrotateVector(Arms->GetComponentLocation() - View.Location).ToCompactString());
	}
	static double LastLog = 0.0;
	if (CVarFirstPersonLog.GetValueOnGameThread() == 1 && FPlatformTime::Seconds() - LastLog > 1.0)
	{
		LastLog = FPlatformTime::Seconds();
		const int32 Hand = Arms->GetBoneIndex(TEXT("RArm_Hand"));
		if (Arms->DoesSocketExist(TEXT("WEAPON")))
		{
			const FTransform W = Arms->GetSocketTransform(TEXT("WEAPON"));
			auto V = [&](const FVector& A) { return View.Rotation.UnrotateVector(A).ToCompactString(); };
			UE_LOG(LogCEWorld, Log, TEXT("First person: WEAPON in view space at %s, X %s, Y %s, Z %s; hand X %s"), *V(W.GetLocation() - View.Location),
				*V(W.GetUnitAxis(EAxis::X)), *V(W.GetUnitAxis(EAxis::Y)), *V(W.GetUnitAxis(EAxis::Z)), *V(Arms->GetSocketTransform(TEXT("RArm_Hand")).GetUnitAxis(EAxis::X)));
		}
		for (USkeletalMeshComponent* Part : FirstPersonParts)
		{
			if (!Part) continue;
			UE_LOG(LogCEWorld, Log, TEXT("First person part %s: bounds centre in view %s extent %s, visible %d rendered %d, materials %d"), Part->GetSkeletalMeshAsset() ? *Part->GetSkeletalMeshAsset()->GetName() : TEXT("-"),
				*View.Rotation.UnrotateVector(Part->Bounds.Origin - View.Location).ToCompactString(), *Part->Bounds.BoxExtent.ToCompactString(), int32(Part->IsVisible()), int32(Part->WasRecentlyRendered()), Part->GetNumMaterials());
		}
		const APlayerController* PC = Cast<APlayerController>(GetController());
		const APlayerCameraManager* CM = PC ? PC->PlayerCameraManager.Get() : nullptr;
		UE_LOG(LogCEWorld, Log, TEXT("First person: camera node turn %s; fade %d amount %.2f (%.2f -> %.2f, %.1f s left)"), *Turn.Rotator().ToCompactString(),
			CM ? int32(CM->bEnableFading) : -1, CM ? CM->FadeAmount : -1.f, CM ? CM->FadeAlpha.X : 0.f, CM ? CM->FadeAlpha.Y : 0.f, CM ? CM->FadeTimeRemaining : 0.f);
		UE_LOG(LogCEWorld, Log, TEXT("First person: view %s %s, camera bone %s (index %d), arms at %s, hand in view space (fwd,right,up) %s, hidden %d visible %d rendered %d, bones %d, owner copy hidden %d rendered %d"),
			*View.Location.ToCompactString(), *View.Rotation.ToCompactString(), *Camera.ToCompactString(), Bone, *Arms->GetComponentLocation().ToCompactString(),
			Hand != INDEX_NONE ? *View.Rotation.UnrotateVector(Arms->GetBoneLocation(TEXT("RArm_Hand")) - View.Location).ToCompactString() : TEXT("-"), int32(Arms->bHiddenInGame), int32(Arms->IsVisible()), int32(Arms->WasRecentlyRendered()),
			Arms->GetNumBones(), OwnerBodyParts.Num() && OwnerBodyParts[0] ? int32(OwnerBodyParts[0]->bHiddenInGame) : -1, OwnerBodyParts.Num() && OwnerBodyParts[0] ? int32(OwnerBodyParts[0]->WasRecentlyRendered()) : -1);
	}
}

void ACECharacter::ApplySkin(const FCEActorLook& Look, UCEAssetCache& Cache, const TArray<TPair<USkeletalMeshComponent*, uint32>>& SkinParts)
{
	// Faces (their "facegen" material) take the tint layers drawn over the face texture; the rest of the skin (the
	// "skin tint" materials) the skin tone.
	TMap<UTexture*, UTexture*> Tinted;
	const int32 Wanted = IsLocallyControlled() ? CVarFaceTintSize.GetValueOnGameThread() : CVarFaceTintSize.GetValueOnGameThread() / 2;
	for (const TPair<USkeletalMeshComponent*, uint32>& P : SkinParts)
	{
		USkeletalMeshComponent* Part = P.Key;
		for (int32 Slot = 0; Slot < Part->GetNumMaterials(); ++Slot)
		{
			UMaterialInterface* Material = Part->GetMaterial(Slot);
			const uint8 Flags = Cache.GetSkinFlags(Material);
			if ((Flags & 1) && Look.FaceTint.Num())
			{
				UTexture* Face = nullptr;
				if (!Material->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("Diffuse")), Face) || !Face) continue;
				UTexture*& Done = Tinted.FindOrAdd(Face);
				if (!Done)
				{
					const int32 Size = FMath::Clamp(FMath::Min(Wanted, int32(Face->GetSurfaceWidth())), 256, 4096);
					const int32 Limit = CVarFaceTints.GetValueOnGameThread();
					TConstArrayView<FCETintLayer> TintLayers(Look.FaceTint);
					if (Limit >= 0) TintLayers = TintLayers.Left(Limit);
					for (const FCETintLayer& L : TintLayers)
					{
						UE_LOG(LogCEWorld, Verbose, TEXT("Body: %s tint %s colour %s amount %.2f blend %d%s"), *GetName(), *L.Texture, *L.Color.ToString(), L.Amount, L.Blend, L.bDetail ? TEXT(" detail") : TEXT(""));
					}
					Done = TintLayers.Num() ? Cache.BakeFaceTint(this, Face, TintLayers, Size) : Face;
				}
				if (!Done) continue;
				if (UMaterialInstanceDynamic* Mid = OwnMaterial(Part, Slot, Cache)) Mid->SetTextureParameterValue(TEXT("Diffuse"), Done);
			}
			else if ((Flags & 2) && Look.SkinTone.A > 0.f)
			{
				if (UMaterialInstanceDynamic* Mid = OwnMaterial(Part, Slot, Cache)) Mid->SetVectorParameterValue(TEXT("SkinTint"), Look.SkinTone);
			}
		}
	}

	if (Look.FaceTint.Num())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Body: %s skin with %d tint layers (%d faces), skin tone %s"), *GetName(), Look.FaceTint.Num(), Tinted.Num(), *Look.SkinTone.ToString());
	}
}

void ACECharacter::RedrawOverlays()
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	FCEActorLook Look;
	if (!Data || !Cache || !CEWorld::ResolveLook(*Data, Appearance, Look, Error))
	{
		bBodyDirty = true;
		return;
	}
	TArray<TPair<USkeletalMeshComponent*, uint32>> SkinParts;
	for (const TPair<TWeakObjectPtr<USkeletalMeshComponent>, uint32>& P : OverlaySkinParts)
	{
		if (USkeletalMeshComponent* Part = P.Key.Get()) SkinParts.Emplace(Part, P.Value);
	}
	DrawOverlays(Look, *Cache, SkinParts);
	if (ShaderOverlay) ShowEffectShader();
}

void ACECharacter::DrawOverlays(const FCEActorLook& Look, UCEAssetCache& Cache, const TArray<TPair<USkeletalMeshComponent*, uint32>>& SkinParts)
{
	for (USkeletalMeshComponent* Layer : OverlayLayers)
	{
		if (!Layer) continue;
		BodyParts.Remove(Layer);
		Layer->DestroyComponent();
	}
	OverlayLayers.Reset();
	OverlaySources.Reset();
	// Overlays (tattoos...): a copy of each skin part in their slot, following its pose, drawing only its skin sections
	// with the overlay's material. Head overlays lie on the face; others on the skin of the parts covering their slot.
	USkeletalMeshComponent* Leader = GetMesh();
	int32 Drawn = 0;
	for (int32 Index = 0; Index < Look.Overlays.Num(); ++Index)
	{
		const FCEOverlayDraw& Overlay = Look.Overlays[Index];
		if (CVarSkipOverlay.GetValueOnGameThread() == Index) continue;
		UMaterialInterface* Material = Cache.GetOverlayMaterial(Overlay.Material);
		if (CVarLogOverlays.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Body: %s overlay %d: %s slot %d tint %s offset %s scale %s -> %s"), *GetName(), Index, *Overlay.Material, Overlay.Slot,
				*Overlay.Tint.ToString(), *Overlay.Offset.ToString(), *Overlay.Scale.ToString(), Material ? *Material->GetPathName() : TEXT("none"));
		}
		if (!Material) continue;
		// This character's settings for it, on its own copy.
		const bool bTinted = Overlay.Tint.A > 0.f;
		if (bTinted || !Overlay.Offset.IsNearlyZero() || !Overlay.Scale.Equals(FVector2f(1.f, 1.f)))
		{
			UMaterialInstanceDynamic* Shared = Cast<UMaterialInstanceDynamic>(Material);
			UMaterialInstanceDynamic* Own = UMaterialInstanceDynamic::Create(Shared ? Shared->Parent.Get() : Material, this);
			if (Shared) Own->CopyParameterOverrides(Shared);
			if (bTinted) Own->SetVectorParameterValue(TEXT("Tint"), Overlay.Tint);
			// Moved by Offset (in the skin's UVs), then scaled about the texture's centre:
			// t = ((uv - Offset) * S0 + O0 - 0.5) / Scale + 0.5, with the material file's own S0, O0.
			FLinearColor Xf(0, 0, 1, 1);
			if (Shared) Shared->GetVectorParameterValue(FHashedMaterialParameterInfo(TEXT("UVTransform")), Xf);
			const FVector2f K(FMath::Max(Overlay.Scale.X, 0.01f), FMath::Max(Overlay.Scale.Y, 0.01f));
			const FVector2f Scale(Xf.B / K.X, Xf.A / K.Y);
			const FVector2f Offset((Xf.R - Overlay.Offset.X * Xf.B - 0.5f) / K.X + 0.5f, (Xf.G - Overlay.Offset.Y * Xf.A - 0.5f) / K.Y + 0.5f);
			Own->SetVectorParameterValue(TEXT("UVTransform"), FLinearColor(Offset.X, Offset.Y, Scale.X, Scale.Y));
			Material = Own;
		}
		const bool bHead = Overlay.Slot <= 2;
		for (const TPair<USkeletalMeshComponent*, uint32>& P : SkinParts)
		{
			if (!(P.Value & (1u << (bHead ? 2 : FMath::Clamp(Overlay.Slot, 0, 31))))) continue;
			USkeletalMesh* PartMesh = P.Key->GetSkeletalMeshAsset();
			const FSkeletalMeshRenderData* Render = PartMesh ? PartMesh->GetResourceForRendering() : nullptr;
			if (!Render || Render->LODRenderData.IsEmpty()) continue;
			const TArray<FSkelMeshRenderSection>& Sections = Render->LODRenderData[0].RenderSections;
			// The mesh's own materials (the part's may be its dynamic copies by now).
			auto IsSkin = [&](int32 Index)
			{
				const TArray<FSkeletalMaterial>& Materials = PartMesh->GetMaterials();
				return Materials.IsValidIndex(Index) && (Cache.GetSkinFlags(Materials[Index].MaterialInterface) & (bHead ? 1 : 2)) != 0;
			};
			bool bAny = false;
			for (const FSkelMeshRenderSection& Section : Sections) bAny |= IsSkin(Section.MaterialIndex);
			if (!bAny) continue;
			// The first-person arms' layers follow the arms (seen only by their owner, while the arms are shown).
			const bool bFirstPerson = FirstPersonParts.Contains(P.Key);
			USkeletalMeshComponent* Follow = bFirstPerson ? FirstPersonParts[0].Get() : Leader;
			if (!Follow) continue;
			USkeletalMeshComponent* Layer = NewObject<USkeletalMeshComponent>(this);
			Layer->SetupAttachment(Follow);
			Layer->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Layer->SetCastShadow(false);
			Layer->SetSkeletalMeshAsset(PartMesh);
			if (bFirstPerson)
			{
				Layer->SetOnlyOwnerSee(true);
				Layer->SetFirstPersonPrimitiveType(EFirstPersonPrimitiveType::FirstPerson);
				Layer->SetHiddenInGame(!bFirstPersonShown);
			}
			Layer->RegisterComponent();
			Layer->SetLeaderPoseComponent(Follow);
			if (!bFirstPerson) Layer->SetOwnerNoSee(P.Key->bOwnerNoSee);
			for (int32 i = 0; i < Sections.Num(); ++i)
			{
				const bool bSkin = IsSkin(Sections[i].MaterialIndex);
				if (bSkin) Layer->SetMaterial(Sections[i].MaterialIndex, Material);
				Layer->ShowMaterialSection(Sections[i].MaterialIndex, i, bSkin, 0);
			}
			if (!bFirstPerson) BodyParts.Add(Layer);
			OverlayLayers.Add(Layer);
			OverlaySources.Add(P.Key);
			++Drawn;
		}
	}
	if (Look.Overlays.Num() || Drawn)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Body: %s %d of %d overlays drawn"), *GetName(), Drawn, Look.Overlays.Num());
	}
}

void ACECharacter::PushBodies(float DeltaSeconds)
{
	const float MaxForce = CVarPushForce.GetValueOnGameThread() * 100.f; // kg cm / s^2
	if (bNoClip || !HasAuthority() || MaxForce <= 0.f || DeltaSeconds <= 0.f)
	{
		return; // physics runs on the server
	}
	FVector Velocity = GetVelocity();
	Velocity.Z = 0.0;
	const double Speed = Velocity.Size();
	if (Speed < 10.0)
	{
		return;
	}
	const FVector Heading = Velocity / Speed;
	const UCapsuleComponent* Capsule = GetCapsuleComponent();
	const FVector Center = Capsule->GetComponentLocation();
	FCollisionObjectQueryParams Types;
	Types.AddObjectTypesToQuery(ECC_PhysicsBody);
	Types.AddObjectTypesToQuery(ECC_Destructible);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPushBodies), false, this);
	TArray<FOverlapResult> Overlaps;
	const FCollisionShape Shape = FCollisionShape::MakeCapsule(Capsule->GetScaledCapsuleRadius() + 4.f, Capsule->GetScaledCapsuleHalfHeight());
	if (!GetWorld()->OverlapMultiByObjectType(Overlaps, Center, Capsule->GetComponentQuat(), Types, Shape, Params))
	{
		return;
	}
	const float Share = CVarPushShare.GetValueOnGameThread();
	for (const FOverlapResult& O : Overlaps)
	{
		UPrimitiveComponent* Body = O.GetComponent();
		if (!Body || !Body->IsSimulatingPhysics())
		{
			continue;
		}
		FVector Contact;
		if (Body->GetClosestPointOnCollision(Center, Contact) < 0.f)
		{
			Contact = Body->GetComponentLocation();
		}
		FVector Away = Contact - Center;
		Away.Z = 0.0;
		Away = Away.GetSafeNormal(UE_SMALL_NUMBER, Heading);
		if (FVector::DotProduct(Away, Heading) <= 0.2)
		{
			continue; // beside or behind: walking past, not into it
		}
		// Shove along the walking direction, leaning out to the side the body is on.
		const FVector Direction = (Heading + Away).GetSafeNormal();
		const double Wanted = Speed * Share * FVector::DotProduct(Direction, Heading);
		const double Has = FVector::DotProduct(Body->GetPhysicsLinearVelocity(), Direction);
		if (Has >= Wanted)
		{
			continue;
		}
		const double Mass = Body->GetMass();
		const double Impulse = FMath::Min((Wanted - Has) * Mass, double(MaxForce) * DeltaSeconds);
		Body->AddImpulseAtLocation(Direction * Impulse, Contact);
		UE_LOG(LogTemp, Verbose, TEXT("push %s: %.0f kg, %.0f -> %.0f cm/s"), *Body->GetName(), Mass, Has, Wanted);
	}
}

float ACECharacter::KeyAxis(const FKey& Positive, const FKey& Negative) const
{
	const APlayerController* PC = Cast<APlayerController>(Controller);
	if (!PC)
	{
		return 0.f;
	}
	return (PC->IsInputKeyDown(Positive) ? 1.f : 0.f) - (PC->IsInputKeyDown(Negative) ? 1.f : 0.f);
}

void ACECharacter::MoveForward(float)
{
	const float Amount = KeyAxis(EKeys::W, EKeys::S);
	if (Amount != 0.f && IsSceneCamera())
	{
		MoveSceneCamera(FVector(Amount, 0.0, 0.0));
		return;
	}
	if (Amount == 0.f || ScriptBlocks(FCEInputDisabled::Movement) || bBleedingOut || IsKnockedDown())
	{
		return;
	}
	bVanity = false; // moving goes back to the view before
	if (FurnitureState == EFurnitureState::Seated)
	{
		// Moving gets up, as in the game.
		if (!bFurnitureLeaveSent) ServerLeaveFurniture();
		bFurnitureLeaveSent = true;
		return;
	}
	FRotator Rotation = Controller->GetControlRotation();
	Rotation.Yaw += ThirdOrbitYaw; // where the third-person camera looks (the body is coming round to it)
	if (!bNoClip && !GetCharacterMovement()->IsSwimming())
	{
		Rotation.Pitch = 0.f; // walk along the floor; fly and swim where you look
	}
	AddMovementInput(Rotation.Vector(), Amount);
}

void ACECharacter::MoveRight(float)
{
	const float Amount = KeyAxis(EKeys::D, EKeys::A);
	if (Amount != 0.f && IsSceneCamera())
	{
		MoveSceneCamera(FVector(0.0, Amount, 0.0));
		return;
	}
	if (Amount != 0.f && !ScriptBlocks(FCEInputDisabled::Movement) && !bBleedingOut && !IsKnockedDown())
	{
		bVanity = false;
		AddMovementInput(FRotationMatrix(FRotator(0, Controller->GetControlRotation().Yaw + ThirdOrbitYaw, 0)).GetUnitAxis(EAxis::Y), Amount);
	}
}

bool ACECharacter::IsSceneCamera() const
{
	return bSceneCam && NafPart.bActive && IsLocallyControlled() && !bVanity;
}

void ACECharacter::MoveSceneCamera(const FVector& Local)
{
	// Along the view (forward flies where it looks), 3 m a second, kept within 15 m of the player.
	const FRotator View(SceneCamPitch, SceneCamYaw, 0.0);
	const FVector Move = (View.RotateVector(FVector(Local.X, Local.Y, 0.0)) + FVector(0.0, 0.0, Local.Z)) * 300.0 * GetWorld()->GetDeltaSeconds();
	SceneCamOffset = (SceneCamOffset + Move).GetClampedToMaxSize(1500.0);
}

void ACECharacter::MoveUp(float)
{
	if (IsSceneCamera())
	{
		const float Up = FMath::Clamp(KeyAxis(EKeys::E, EKeys::Q) + KeyAxis(EKeys::SpaceBar, EKeys::C), -1.f, 1.f);
		if (Up != 0.f) MoveSceneCamera(FVector(0.0, 0.0, Up));
		return;
	}
	if (!bNoClip && !GetCharacterMovement()->IsSwimming())
	{
		return;
	}
	const float Amount = FMath::Clamp(KeyAxis(EKeys::E, EKeys::Q) + KeyAxis(EKeys::SpaceBar, EKeys::C), -1.f, 1.f);
	if (Amount != 0.f)
	{
		AddMovementInput(FVector::UpVector, Amount);
	}
}

bool ACECharacter::IsInPowerArmor() const
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	return Data && Appearance.IsSet() && CEWorld::BodyRaceOf(*Data, Appearance) != Appearance.Race.ToKey();
}

void ACECharacter::ActivateReleased()
{
	const double Held = ActivatePressedAt >= 0.0 ? GetWorld()->GetTimeSeconds() - ActivatePressedAt : 0.0;
	ActivatePressedAt = -1.0;
	GetWorldTimerManager().ClearTimer(ActivateHoldTimer);
	// A tap on something loose: used now (an item taken, a body searched).
	if (bActivateTapPending)
	{
		bActivateTapPending = false;
		if (!bDead && !ScriptBlocks(FCEInputDisabled::Activate)) ActivateAlongView();
		return;
	}
	if (bGrabRequested)
	{
		bGrabRequested = false;
		if (Grab) Grab->RequestRelease();
		return;
	}
	static IConsoleVariable* HoldVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.PowerArmor.ExitHold"));
	if (bDead || Held < (HoldVar ? HoldVar->GetFloat() : 0.6f) || !IsInPowerArmor()) return;
	if (ACEPlayerController* PC = Cast<ACEPlayerController>(Controller)) PC->ServerExitPowerArmor();
}

void ACECharacter::Activate()
{
	ActivatePressedAt = GetWorld()->GetTimeSeconds();
	if (bDead || ScriptBlocks(FCEInputDisabled::Activate)) return;
	if (ACEPlayerController* PC = Cast<ACEPlayerController>(Controller))
	{
		// A perk's choice that replaces the default activation there.
		if (!PC->RolloverDefaultPerk.IsNull())
		{
			PC->ServerPerkActivate(FCEFormRef(PC->RolloverPerkTarget), FCEFormRef(PC->RolloverDefaultPerk), PC->RolloverDefaultPerkEntry);
			return;
		}
		FVector Eyes;
		FRotator View;
		PC->GetPlayerViewPoint(Eyes, View);
		// Something loose (clutter, a body): a hold picks it up (the game's), so a tap is only known when E is let go.
		FHitResult Loose;
		if (Grab && !IsInPowerArmor() && !IsUsingFurniture() && UCEGrabComponent::FindGrabbable(this, Eyes, View.Vector(), Loose))
		{
			bActivateTapPending = true;
			GetWorldTimerManager().SetTimer(ActivateHoldTimer, this, &ACECharacter::ActivateHeld, FMath::Max(0.05f, CVarGrabHoldSeconds.GetValueOnGameThread()), false);
			return;
		}
		PC->ServerActivate(Eyes, View.Vector());
	}
}

void ACECharacter::ActivateAlongView()
{
	if (ACEPlayerController* PC = Cast<ACEPlayerController>(Controller))
	{
		FVector Eyes;
		FRotator View;
		PC->GetPlayerViewPoint(Eyes, View);
		PC->ServerActivate(Eyes, View.Vector());
	}
}

void ACECharacter::ActivateHeld()
{
	if (!bActivateTapPending) return;
	bActivateTapPending = false;
	ACEPlayerController* PC = Cast<ACEPlayerController>(Controller);
	if (!PC || !Grab || bDead) return;
	FVector Eyes;
	FRotator View;
	PC->GetPlayerViewPoint(Eyes, View);
	Grab->RequestGrab(Eyes, View.Vector());
	bGrabRequested = true;
}

void ACECharacter::JumpOrRise()
{
	if (!bNoClip && !bDead && !IsKnockedDown() && !ScriptBlocks(FCEInputDisabled::Movement | FCEInputDisabled::Jumping))
	{
		Jump();
	}
}

bool ACECharacter::IsSprintingNow() const
{
	const UCharacterMovementComponent* Move = GetCharacterMovement();
	return Move && bSprintGait && GetVelocity().Size2D() > FMath::Min(RunCm * 1.05f, GaitCm(true) * 0.9f);
}

void ACECharacter::LoadMovementSpeeds(const FCEGameData& Data)
{
	// The game's movement types (MOVT SPED: per direction left, right, forward, back, each standing / walk / run /
	// sprint, game units a second): the player's default for running and sprinting, NPC_Sneaking for sneaking (the
	// game has no player sneak type of its own). The winning records, so mods that change them count.
	auto Forward = [&Data](uint32 Id, int32 Column, float Default)
	{
		FRecordData R;
		FString Error;
		float V = 0.f;
		if (Data.GetDatabase().Read(FFormKey(FName(TEXT("Fallout4.esm")), Id), R, Error) && R.Read(CEData::MakeTag("SPED"), (8 + Column) * 4, V) && V > 10.f)
		{
			return float(V * CEWorld::UnitsToCm);
		}
		return Default;
	};
	UCharacterMovementComponent* Move = GetCharacterMovement();
	const bool bSprintingNow = bSprintGait;
	WalkCm = DefaultWalkCm = Forward(0x0A02B9, 1, WalkCm);
	RunCm = DefaultRunCm = Forward(0x0A02B9, 2, WalkSpeed);
	SprintCm = DefaultSprintCm = FMath::Max(Forward(0x0A02B9, 3, SprintSpeed), RunCm);
	SneakBaseCm = DefaultSneakCm = Forward(0x018A58, 2, SneakSpeed);
	SetGait(bSprintingNow);
	ShownMoveState = MIN_int32; // the graph's tag is looked at afresh
}

void ACECharacter::ApplyMovementState(int32 State, const FCEBehaviorRuntime* Graph)
{
	// The game's movement type is the one whose graph variable iState_<name> holds the state the graph tags its pose
	// with (BSiStateTaggingGenerator): a knife out runs at Player_Melee_MT's speed, sneaking at NPC_Sneaking's...
	const FCEMoveType* Type = nullptr;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (Data && Graph && State != INDEX_NONE)
	{
		for (const FCEMoveType& T : MovementTypes(*Data))
		{
			if (T.Run > 10.f && Graph->Has(T.StateVariable) && FMath::RoundToInt(Graph->Get(T.StateVariable)) == State) { Type = &T; break; }
		}
	}
	UCharacterMovementComponent* Move = GetCharacterMovement();
	const bool bSprintingNow = bSprintGait;
	if (Type)
	{
		// Sneaking types set the sneaking speed; the rest the run and sprint (sneaking keeps the last sneak speed).
		if (IsSneaking()) SneakBaseCm = FMath::Max(Type->Run, 100.f);
		else
		{
			RunCm = Type->Run;
			SprintCm = FMath::Max(Type->Sprint, Type->Run);
			WalkCm = Type->Walk > 10.f ? FMath::Min(Type->Walk, Type->Run) : DefaultWalkCm;
			// (PaceInput is a share of the run: swimming, of the swimming type's.)
			if (IsNpc() && Move->IsSwimming()) Move->MaxSwimSpeed = Type->Run;
		}
	}
	else
	{
		RunCm = DefaultRunCm;
		SprintCm = DefaultSprintCm;
		WalkCm = DefaultWalkCm;
		SneakBaseCm = DefaultSneakCm;
	}
	SetGait(bSprintingNow);
	const FString Name = Type ? Type->EditorId : FString(TEXT("default"));
	if (Name != ShownMoveType && !IsNpc())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Movement: %s (state %d): run %.0f, sprint %.0f, sneak %.0f units/s"), *Name, State,
			RunCm / CEWorld::UnitsToCm, SprintCm / CEWorld::UnitsToCm, Move->MaxWalkSpeedCrouched / CEWorld::UnitsToCm);
	}
	ShownMoveType = Name;
}

void ACECharacter::SetGait(bool bSprint)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	bSprintGait = bSprint;
	Move->MaxWalkSpeed = GaitCm(bSprint);
	Move->MaxWalkSpeedCrouched = SneakBaseCm * SpeedScale;
}

void ACECharacter::UpdateSpeedMult()
{
	// The server: what scripts, effects and equipment made of it (the game's base is 100).
	if (HasAuthority())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FFormKey SpeedMult(FName(TEXT("Fallout4.esm")), 0x2DA);
		const float Changed = (Scripts ? Scripts->GetActorValue(GetScriptReference(), SpeedMult) - Scripts->GetActorBaseValue(GetScriptReference(), SpeedMult) : 0.f)
			+ GetEquipmentEffects().ValueOf(SpeedMult);
		SpeedMultValue = FMath::Clamp(100.f + Changed, 10.f, 500.f);
	}
	const float Scale = SpeedMultValue / 100.f;
	// Sprinting: with SprintSpeedController.dll always; without, the game's way - not in third person. (Which view a
	// remote player has isn't sent, so theirs gets the first-person rule on both machines, keeping them agreed.)
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const bool bFixed = Data && Data->HasF4sePlugin(TEXT("SprintSpeedController.dll"));
	const bool bViewKnown = IsLocallyControlled() && HasAuthority();
	const float Sprint = bFixed || !bViewKnown || bFirstPersonShown ? Scale : 1.f;
	if (Scale == SpeedScale && Sprint == SprintScale) return;
	SpeedScale = Scale;
	SprintScale = Sprint;
	SetGait(bSprintGait);
	UE_LOG(LogCEWorld, Log, TEXT("Movement: SpeedMult %.0f (sprint x%.2f%s)"), SpeedMultValue, SprintScale, bFixed ? TEXT(", SprintSpeedController") : TEXT(""));
}

void ACECharacter::SetSprint(bool bOn)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (bOn && Move->bWantsToCrouch) UnCrouch(); // sprinting stands up, as in the game
	ApplySprint(bOn); // (the host's copy: by the moves' flags)
}

void ACECharacter::ApplySprint(bool bOn)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	SetGait(bOn);
	Move->MaxFlySpeed = bOn ? FlySprintSpeed : FlySpeed;
	Move->MaxSwimSpeed = bOn ? SwimSprintSpeed : SwimSpeed;
}

FString ACECharacter::DescribeBehavior() const
{
	return Behavior ? Behavior->DescribeActive() + Behavior->DescribeTransitions() : FString();
}

static TAutoConsoleVariable<bool> CVarWaterContact(TEXT("ce.Water.Contact"), true, TEXT("Water casts its touching spell (WATR YNAM: dirty water's rads) on those in it, once a second."));

TOptional<double> ACECharacter::WaterSurface(FFormKey* OutContactSpell) const
{
	// Asked at the feet: water whose surface is above them (cell water, or a placed pond, creek or indoor pool).
	const FVector Feet = GetActorLocation() - FVector(0, 0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight() - 1.0);
	double Surface = 0.0;
	const FWaterType* Type = nullptr;
	if (!FindWaterOver(Feet, Surface, Type))
	{
		return {};
	}
	if (OutContactSpell) *OutContactSpell = Type ? Type->ContactSpell : FFormKey();
	// Water over a floor or ceiling isn't ours (a pool upstairs, a flooded room over a corridor): nothing solid may lie
	// between the feet and the surface. Water shapes don't collide, so the surface itself doesn't block.
	if (Surface - Feet.Z > 250.0 && CVarWaterCeiling.GetValueOnGameThread()) // over the head: floating at a surface under a pier still swims
	{
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWaterCeiling), false, this);
		FHitResult Hit;
		if (GetWorld()->LineTraceSingleByObjectType(Hit, Feet + FVector(0, 0, 20.0), FVector(Feet.X, Feet.Y, Surface), FCollisionObjectQueryParams(ECC_WorldStatic), Params))
		{
			return {};
		}
	}
	return Surface;
}

void ACECharacter::UpdateWater()
{
	UCECharacterMovement* Move = Cast<UCECharacterMovement>(GetCharacterMovement());
	if (!Move || !GetWorld())
	{
		return;
	}
	// Its moves find the water (UpdateWaterForMove); looked for here when it has made none lately.
	if (GFrameCounter > WaterFoundFrame + 1) FindWaterNow();
	else Move->WaterImmersion = Move->ImmersionDepth();
	// Another machine's character swims when the host says so.
	if (GetLocalRole() == ROLE_SimulatedProxy) SetInWaterVolume(Move->IsSwimming());
	const TOptional<double> Surface = Move->WaterSurfaceZ;
	// In it (wading or swimming): the water's touching spell, once a second (the game's dirty water: rads, by the
	// spell's own conditions). Server only; the dead feel nothing.
	if (HasAuthority() && Move->WaterImmersion > 0.f && !WaterContactSpell.IsNull() && !bDead && CVarWaterContact.GetValueOnGameThread())
	{
		const double Now = GetWorld()->GetTimeSeconds();
		if (Now >= NextWaterContact)
		{
			NextWaterContact = Now + 1.0;
			if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->CastSpell(WaterContactSpell, FFormKey(), GetScriptReference());
		}
	}
	if (Surface.IsSet() && Move->WaterImmersion > 0.f && Move->WaterImmersion < 0.9f)
	{
		const double Now = GetWorld()->GetTimeSeconds();
		const FVector At(GetActorLocation().X, GetActorLocation().Y, Surface.GetValue());
		const bool bEntered = LastImmersion <= 0.f && GetVelocity().Z < -200.f;
		if (bEntered || (GetVelocity().Size2D() > 80.f && Now >= NextSplash))
		{
			ACEExteriorActor::AddSplash(GetWorld(), At);
			NextSplash = Now + 0.45;
		}
	}
	LastImmersion = Move->WaterImmersion;
}

void ACECharacter::SetNoClip(bool bOn)
{
	bNoClip = bOn;
	ApplyNoClip();
}

void ACECharacter::ApplyNoClip()
{
	SetActorEnableCollision(!bNoClip);
	GetCharacterMovement()->SetMovementMode(bNoClip ? MOVE_Flying : MOVE_Falling);
}

void ACECharacter::PlaceFeetAt(const FVector& Floor)
{
	// A little above the floor so the capsule never starts embedded in it.
	SetActorLocation(Floor + FVector(0, 0, GetCapsuleComponent()->GetUnscaledCapsuleHalfHeight() + 2.f), false, nullptr, ETeleportType::TeleportPhysics);
	NotePlaced();
}

void ACECharacter::FitCapsuleToSkeleton(const FString& Skeleton, bool bFlying)
{
	// The character controller's size is the skeleton's bounding box (BSBound "BBX", game units). People keep the
	// standard capsule; creatures (a radroach, a bloatfly, a deathclaw) get theirs, so they're hit, blocked and seen
	// where their bodies are rather than in a person-sized column.
	static TMap<FString, FVector3f> Bounds; // half extents by skeleton (zero: none)
	FVector3f* Known = Bounds.Find(Skeleton);
	if (!Known)
	{
		FVector3f Half = FVector3f::ZeroVector;
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		TArray64<uint8> Bytes;
		FNifMesh Nif;
		if (const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
			Data && Data->GetVfs().ReadFile(CEData::MeshDataPath(Skeleton), Bytes, Error) && CEData::ReadNif(Bytes, Nif, Error)) Half = Nif.BoundHalfExtents;
		Known = &Bounds.Add(Skeleton, Half);
	}
	const FVector3f Half = *Known;
	float Radius = CapsuleRadius, HalfHeight = CapsuleHalfHeight;
	// A person's box is about 128 units tall: the standard capsule.
	if (Half.Z > 0.f && (Half.Z < 55.f || Half.Z > 75.f))
	{
		const float Scale = float(CEWorld::UnitsToCm);
		// Its narrower side: a capsule as wide as its longest reach (Codsworth's arms, a roach's length) won't fit
		// through doors it walks through in the game.
		Radius = FMath::Clamp(FMath::Min(Half.X, Half.Y) * Scale, 8.f, 200.f);
		HalfHeight = FMath::Max(Half.Z * Scale, Radius);
		// Flyers are held up off the floor (ce.AI.FlyHeight): the capsule reaches up to where they fly.
		if (bFlying) HalfHeight = FMath::Max(HalfHeight, 0.5f * (CVarFlyHeight.GetValueOnGameThread() + 2.f * Half.Z * Scale));
	}
	UCapsuleComponent* Capsule = GetCapsuleComponent();
	if (FMath::IsNearlyEqual(Capsule->GetUnscaledCapsuleRadius(), Radius, 0.5f) && FMath::IsNearlyEqual(Capsule->GetUnscaledCapsuleHalfHeight(), HalfHeight, 0.5f)) return;
	// Same feet.
	const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, Capsule->GetScaledCapsuleHalfHeight());
	Capsule->SetCapsuleSize(Radius, HalfHeight);
	BaseEyeHeight = FMath::Max(HalfHeight * 0.6f, 2.f * HalfHeight * 0.85f - HalfHeight);
	SetActorLocation(Feet + FVector(0.0, 0.0, Capsule->GetScaledCapsuleHalfHeight()), false, nullptr, ETeleportType::TeleportPhysics);
	UE_LOG(LogCEWorld, Log, TEXT("Body %s: capsule radius %.0f, half height %.0f (skeleton bound %s)"), *GetName(), Radius, HalfHeight, *Half.ToString());
}

void ACECharacter::PlaceEyesAt(const FVector& Eyes)
{
	SetActorLocation(Eyes - FVector(0, 0, BaseEyeHeight), false, nullptr, ETeleportType::TeleportPhysics);
}

int32 ACECharacter::FurnitureKind(const FFurnitureInfo& Furniture)
{
	auto IsAny = [&](const FString& Name, std::initializer_list<const TCHAR*> Words)
	{
		for (const TCHAR* W : Words) if (Name.Contains(W)) return true;
		return false;
	};
	bool bBed = IsAny(Furniture.EditorId, { TEXT("Bed"), TEXT("Sleep") });
	for (const FFormKey& Keyword : Furniture.Keywords) bBed |= IsAny(EditorIdOf(Keyword), { TEXT("Bed"), TEXT("Sleep") });
	if (bBed) return 1;
	if (IsAny(Furniture.EditorId, { TEXT("Broom"), TEXT("Bartender"), TEXT("Workbench"), TEXT("Terminal") })) return 2;
	for (const FFormKey& Keyword : Furniture.Keywords)
	{
		if (IsAny(EditorIdOf(Keyword), { TEXT("Workbench"), TEXT("Crafting") })) return 2;
	}
	return 0;
}

bool ACECharacter::SandboxApproach(const FFormKey& Base, uint32 Type, const FTransform& Transform, FVector& OutFeet, float& OutYaw)
{
	if (Type == CEData::MakeTag("IDLM"))
	{
		// Stand on it, facing the way it does (placed things face +Y: a quarter turn from the transform).
		OutFeet = Transform.GetLocation();
		OutYaw = float(Transform.Rotator().Yaw - 90.0);
		return true;
	}
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData Record;
	FFurnitureInfo Furniture;
	if (!Data || !Data->GetDatabase().Read(Base, Record, Error) || !CEData::DecodeFurniture(Record, Furniture)) return false;
	// Somewhere to sit and pass the time: not beds (sleeping is for packages and the time of day) nor work stations
	// (brooms, bars, workbenches: their own graphs and props), nor marker-less pieces (newspapers: NIF markers, later).
	// A package that names what to use gets that, whatever kind it is (the cryo dead sleep in their pods).
	const bool bNamed = ActivityTargets.Num() > 0 && Activity == EActivity::UseTarget;
	if (!bNamed)
	{
		const int32 Kind = FurnitureKind(Furniture);
		// Beds only when a package says to sleep (and then only beds).
		if (Kind == 1 && !bAllowBeds) return false;
		if (Kind != 1 && bAllowBeds && Activity == EActivity::UseTarget) return false; // to sleep, a bed
		if (Kind == 2) return false;
	}
	for (int32 i = 0; i < Furniture.Markers.Num(); ++i)
	{
		const FFurnitureMarker& M = Furniture.Markers[i];
		if (!Furniture.IsMarkerActive(i) || !(M.EntryTypes & 0x1)) continue;
		FTransform Marker = FTransform(FRotator(0.0, FMath::RadiansToDegrees(double(M.Heading)) - 90.0, 0.0), CEWorld::ToUnrealPosition(M.Offset)) * Transform;
		// Standing in front of the seat, facing away from it as the sit-down starts.
		OutFeet = Marker.GetLocation() + Marker.GetRotation().GetForwardVector() * 45.0;
		OutFeet.Z = Transform.GetLocation().Z;
		OutYaw = float(Marker.Rotator().Yaw);
		return true;
	}
	// None entered from the front (beds: got into from a side): beside it on a side it's entered from, facing it.
	// (Unreal's right of the marker is the game's right too: both the facing and the side are mirrored.)
	for (int32 i = 0; i < Furniture.Markers.Num(); ++i)
	{
		const FFurnitureMarker& M = Furniture.Markers[i];
		if (!Furniture.IsMarkerActive(i) || !(M.EntryTypes & 0xE)) continue;
		const FTransform Marker = FTransform(FRotator(0.0, FMath::RadiansToDegrees(double(M.Heading)) - 90.0, 0.0), CEWorld::ToUnrealPosition(M.Offset)) * Transform;
		const FVector Right = Marker.GetRotation().GetRightVector(), Forward = Marker.GetRotation().GetForwardVector();
		const FVector Side = (M.EntryTypes & 0x4) ? Right * 70.0 : (M.EntryTypes & 0x8) ? -Right * 70.0 : -Forward * 70.0;
		OutFeet = Marker.GetLocation() + Side;
		OutFeet.Z = Transform.GetLocation().Z;
		OutYaw = float((-Side).Rotation().Yaw);
		return true;
	}
	return false;
}

bool ACECharacter::FindNavPath(const FVector& FromFeet, const FVector& ToFeet, TArray<FVector>& OutPath) const
{
	const double Radius = GetCapsuleComponent()->GetScaledCapsuleRadius() + 5.0;
	uint32 Signature = 0;
	int32 NumGraphs = 0;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		const FCENavGraph* Nav = It->GetNavigation();
		if (!Nav || !Nav->NumTriangles()) continue;
		if (Nav->FindPath(FromFeet, ToFeet, Radius, OutPath)) return true;
		Signature = HashCombine(Signature, HashCombine(GetTypeHash(Nav), GetTypeHash(Nav->NumTriangles())));
		++NumGraphs;
	}
	if (NumGraphs < 2) return false;
	// Across cells: the loaded cells' navmeshes joined (their edge links meet), rebuilt when the loaded cells change.
	static TWeakObjectPtr<UWorld> JoinedWorld;
	static uint32 JoinedSignature = 0;
	static TSharedPtr<FCENavGraph> Joined;
	if (!Joined || JoinedWorld.Get() != GetWorld() || JoinedSignature != Signature)
	{
		Joined = MakeShared<FCENavGraph>();
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
		{
			if (const FCENavGraph* Nav = It->GetNavigation()) Joined->AddAll(*Nav);
		}
		Joined->Build();
		JoinedWorld = GetWorld();
		JoinedSignature = Signature;
	}
	return Joined->FindPath(FromFeet, ToFeet, Radius, OutPath, 60000);
}

void ACECharacter::IgnoreDoorParts(const TArray<UPrimitiveComponent*>& Parts, bool bIgnore)
{
	for (UPrimitiveComponent* Part : Parts)
	{
		GetCapsuleComponent()->IgnoreComponentWhenMoving(Part, bIgnore);
		if (bIgnore) DoorPartsIgnored.AddUnique(Part);
		else DoorPartsIgnored.Remove(Part);
	}
}

bool ACECharacter::HandleDoorsAhead(const FVector& Feet, double Now, bool bAhead)
{
	const double Radius = GetCapsuleComponent()->GetScaledCapsuleRadius();
	const FVector Chest = Feet + FVector(0.0, 0.0, 100.0);
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		// Behind it: close what it opened once it's well clear and nobody's in the doorway.
		for (int32 i = SandboxOpenedDoors.Num() - 1; i >= 0; --i)
		{
			if (!It->IsDoorOpen(SandboxOpenedDoors[i]).IsSet()) continue;
			const TArray<TPair<FFormKey, FBox>> Near = It->FindDoorsNear(Feet, 250.0);
			if (Near.ContainsByPredicate([&](const TPair<FFormKey, FBox>& D) { return D.Key == SandboxOpenedDoors[i]; })) continue;
			bool bOccupied = false;
			for (const TPair<FFormKey, FBox>& D : It->FindDoorsNear(Feet, 1e6))
			{
				if (D.Key != SandboxOpenedDoors[i]) continue;
				for (TActorIterator<APawn> P(GetWorld()); P && !bOccupied; ++P) bOccupied = D.Value.ExpandBy(120.0).IsInside(P->GetActorLocation());
			}
			// Only a door it opened itself: one it found open stays open (the nursery door a script opened and blocked).
			if (!bOccupied && !SandboxFoundOpenDoors.Contains(SandboxOpenedDoors[i]))
			{
				It->SetDoorOpen(SandboxOpenedDoors[i], false, true);
				if (CVarSandboxLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: closes door %s behind it"), *ActorReference.ToKey().ToString(), *SandboxOpenedDoors[i].ToString());
			}
			IgnoreDoorParts(It->GetAnimatedComponents(SandboxOpenedDoors[i]), false);
			SandboxFoundOpenDoors.Remove(SandboxOpenedDoors[i]);
			SandboxOpenedDoors.RemoveAt(i);
		}
		// Ahead: the route's next 2.5 m crossing a door.
		if (bAhead) for (const TPair<FFormKey, FBox>& Door : It->FindDoorsNear(Feet, 250.0))
		{
			const TOptional<bool> Open = It->IsDoorOpen(Door.Key);
			if (!Open.IsSet() || SandboxOpenedDoors.Contains(Door.Key)) continue;
			const FBox Box = Door.Value.ExpandBy(Radius);
			FVector From = Chest;
			double Left = 250.0;
			bool bCrosses = false;
			for (int32 i = SandboxPathIndex; i < SandboxPath.Num() && Left > 0.0 && !bCrosses; ++i)
			{
				FVector To = SandboxPath[i] + FVector(0.0, 0.0, 100.0);
				const double Length = FVector::Dist(From, To);
				if (Length > Left) To = From + (To - From) * (Left / Length);
				bCrosses = FMath::LineBoxIntersection(Box, From, To, To - From);
				Left -= Length;
				From = To;
			}
			if (!bCrosses) continue;
			// Through it (opening it if it's shut), passing its leaf wherever it swings.
			if (*Open || It->SetDoorOpen(Door.Key, true, true))
			{
				SandboxOpenedDoors.AddUnique(Door.Key);
				if (*Open) SandboxFoundOpenDoors.Add(Door.Key);
				IgnoreDoorParts(It->GetAnimatedComponents(Door.Key), true);
				if (!*Open) SandboxDoorWaitUntil = Now + 0.8;
				if (CVarSandboxLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: %s door %s"), *ActorReference.ToKey().ToString(), *Open ? TEXT("goes through open") : TEXT("opens"), *Door.Key.ToString());
			}
		}
	}
	return Now < SandboxDoorWaitUntil;
}

bool ACECharacter::PlanRoute(const FVector& Feet, TArray<FVector>& OutPath)
{
	// A route over the navmesh; where a cell has none, a clear straight walk (the capsule swept to the spot).
	const double HalfHeight = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const FVector From = GetActorLocation();
	OutPath.Reset();
	// The game's navmesh crosses water along its bed: swimmers (and spots at the surface) are looked up under where
	// they float, or there was no route to or from deep water and followers stopped in it.
	if (!FindNavPath(OnWaterBed(From - FVector(0.0, 0.0, HalfHeight)), OnWaterBed(Feet), OutPath))
	{
		if (IsClearSwimTo(Feet))
		{
			OutPath = { Feet };
			return true;
		}
		bool bHasNav = false;
		for (TActorIterator<ACECellActor> It(GetWorld()); It && !bHasNav; ++It) bHasNav = It->GetNavigation() && It->GetNavigation()->NumTriangles() > 0;
		const FVector To = Feet + FVector(0.0, 0.0, HalfHeight + 10.0);
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CESandboxPath), false, this);
		const FCollisionShape Shape = FCollisionShape::MakeCapsule(GetCapsuleComponent()->GetScaledCapsuleRadius() * 0.8f, HalfHeight - 20.0);
		FHitResult Hit;
		if (bHasNav || (GetWorld()->SweepSingleByChannel(Hit, From + FVector(0.0, 0.0, 10.0), To, FQuat::Identity, ECC_Pawn, Shape, Params)
			&& FVector::Dist2D(Hit.Location, To) > 30.0)) return false;
		OutPath = { Feet };
	}
	// The navmesh's end point is on its surface; the spot itself is where the seat wants the feet.
	OutPath.Last() = Feet;
	return true;
}

bool ACECharacter::PickSandboxTarget()
{
	// Within the activity's area (the package's location), or anywhere loaded for named targets.
	const bool bNamed = ActivityTargets.Num() > 0 || !ActivityTargetBase.IsNull();
	TArray<ACECellActor::FUsable> Candidates;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) Candidates.Append(It->FindUsables(bNamed ? GetActorLocation() : ActivityCentre, bNamed ? 1e7 : ActivityRadius));
	Candidates.RemoveAll([&](const ACECellActor::FUsable& U)
	{
		if (ActivityTargets.Num() && !ActivityTargets.Contains(U.Reference)) return true;
		if (!ActivityTargetBase.IsNull() && U.Base != ActivityTargetBase) return true;
		if (U.BaseType == CEData::MakeTag("FURN") && !bAllowSitting && !bAllowBeds) return true;
		if (U.BaseType == CEData::MakeTag("FURN") && !CanAnimateFurniture(U.Base)) return true;
		if (U.BaseType == CEData::MakeTag("IDLM") && !bAllowIdleMarkers) return true;
		return false;
	});
	// Not what someone else is using or heading for.
	TSet<FFormKey> Taken;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (*It != this && !It->GetSandboxTarget().IsNull()) Taken.Add(It->GetSandboxTarget());
	}
	const double Now = GetWorld()->GetTimeSeconds();
	const int32 Found = Candidates.Num();
	int32 NumTaken = 0, NumNoSpot = 0, NumBlocked = 0, NumUnreachable = 0;
	ON_SCOPE_EXIT
	{
		if (CVarSandboxLog.GetValueOnGameThread() && SandboxTarget.IsNull())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: nothing to use (%d near: %d taken, %d without a front seat or idles, %d blocked, %d unreachable before)"),
				*ActorReference.ToKey().ToString(), Found, NumTaken, NumNoSpot, NumBlocked, NumUnreachable);
		}
	};
	while (Candidates.Num())
	{
		const int32 Index = SandboxRandom.RandRange(0, Candidates.Num() - 1);
		const ACECellActor::FUsable Usable = Candidates[Index];
		Candidates.RemoveAtSwap(Index);
		// (A package naming this very piece: it's meant for them, a place each on furniture made for several, the
		// Kellogg scene's pod for the spouse, Kellogg and the scientist.)
		if (Taken.Contains(Usable.Reference) && !ActivityTargets.Contains(Usable.Reference)) { ++NumTaken; continue; }
		if (const double* Until = SandboxUnreachable.Find(Usable.Reference); Until && Now < *Until) { ++NumUnreachable; continue; }
		FVector Feet;
		float Yaw = 0.f;
		if (!SandboxApproach(Usable.Base, Usable.BaseType, Usable.Transform, Feet, Yaw)) { ++NumNoSpot; continue; }
		TArray<FVector> Path;
		if (!PlanRoute(Feet, Path)) { ++NumBlocked; continue; }
		SandboxPath = MoveTemp(Path);
		SandboxPathIndex = 0;
		SandboxDetours = 0;
		SandboxTarget = Usable.Reference;
		SandboxBase = Usable.Base;
		SandboxType = Usable.BaseType;
		SandboxTransform = Usable.Transform;
		SandboxStand = Feet;
		SandboxStandYaw = Yaw;
		return true;
	}
	return false;
}

bool ACECharacter::RequestStepAside(const FVector& Walker, const FVector& Direction)
{
	const double Now = GetWorld()->GetTimeSeconds();
	if (!IsNpc() || Sandbox != ESandbox::Waiting || IsUsingFurniture() || Now < StepAsideUntil || GetCharacterMovement()->IsFalling()) return false;
	const FVector Dir = Direction.GetSafeNormal2D();
	FVector Side(-Dir.Y, Dir.X, 0.0);
	if (((GetActorLocation() - Walker) | Side) < 0.0) Side = -Side; // the side of their line it's already on
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEStepAside), false, this);
	const FCollisionShape Shape = FCollisionShape::MakeCapsule(GetCapsuleComponent()->GetScaledCapsuleRadius(), GetCapsuleComponent()->GetScaledCapsuleHalfHeight() - 25.f);
	const FVector Body = GetActorLocation() + FVector(0.0, 0.0, 20.0);
	// Off their line, a little ahead of them; failing that the other side; failing that on ahead of them.
	for (const FVector& Way : { Side * 90.0 + Dir * 30.0, -Side * 90.0 + Dir * 30.0, Dir * 160.0 })
	{
		FHitResult Hit;
		if (GetWorld()->SweepSingleByChannel(Hit, Body, Body + Way, FQuat::Identity, ECC_Pawn, Shape, Params)) continue;
		StepAsideTo = GetActorLocation() + Way;
		StepAsideUntil = Now + 4.0;
		SandboxUntil = FMath::Max(SandboxUntil, Now + 6.0);
		if (CVarSandboxLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: steps aside"), *ActorReference.ToKey().ToString());
		return true;
	}
	return false;
}

namespace
{
	TAutoConsoleVariable<float> CVarCharacterSnowSeconds(TEXT("ce.Weather.CharacterSnowSeconds"), 150.f,
		TEXT("Seconds standing in full snowfall for a character to be fully covered."));
	TAutoConsoleVariable<float> CVarCharacterSnowShed(TEXT("ce.Weather.CharacterSnowShed"), 12.f,
		TEXT("Seconds of walking (about 2 m/s) to shake off a full cover; running sheds faster."));
	TAutoConsoleVariable<bool> CVarCharacterSnowLog(TEXT("ce.Weather.LogCharacterSnow"), false, TEXT("Logs the player's own snow cover every few seconds."));
	TAutoConsoleVariable<float> CVarCharacterSnowMelt(TEXT("ce.Weather.CharacterSnowMelt"), 240.f,
		TEXT("Seconds for a full cover to melt once the snow stops (a third of that under cover or indoors)."));
}

void ACECharacter::UpdateSnow(float DeltaSeconds)
{
	if (GetNetMode() == NM_DedicatedServer) return;
	if (!SnowWorld.IsValid())
	{
		for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) { SnowWorld = *It; break; }
	}
	const ACEExteriorActor* Outside = SnowWorld.Get();
	const float Falling = Outside ? Outside->GetSnowfall() : 0.f;
	const double Now = GetWorld()->GetTimeSeconds();
	if (Falling > 0.f && Now >= NextCoverCheck)
	{
		// Something solid overhead (a roof, a bridge, a tree's canopy counts too) keeps the snow off.
		NextCoverCheck = Now + 0.5 + FMath::FRand() * 0.25;
		const FVector Head = GetActorLocation() + FVector(0, 0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CESnowCover), false, this);
		bUnderCover = GetWorld()->LineTraceTestByChannel(Head, Head + FVector(0, 0, 5000.0), ECC_Visibility, Params);
	}
	const float Speed = float(GetVelocity().Size2D());
	const float Moving = FMath::Clamp(Speed / 200.f, 0.f, 3.f); // 1 = walking pace
	float Cover = SnowCover;
	if (Falling > 0.f && !bUnderCover)
	{
		// Gathers, less while moving (it shakes off as it lands).
		Cover += DeltaSeconds * Falling / FMath::Max(1.f, CVarCharacterSnowSeconds.GetValueOnGameThread()) / (1.f + 2.f * Moving);
	}
	else
	{
		const float Melt = CVarCharacterSnowMelt.GetValueOnGameThread() * (bUnderCover || !Outside ? 1.f / 3.f : 1.f);
		Cover -= DeltaSeconds / FMath::Max(1.f, Melt);
	}
	Cover -= DeltaSeconds * Moving / FMath::Max(0.5f, CVarCharacterSnowShed.GetValueOnGameThread());
	SnowCover = FMath::Clamp(Cover, 0.f, 1.f);
	if (CVarCharacterSnowLog.GetValueOnGameThread() && IsLocallyControlled() && FMath::FloorToInt(Now / 3.0) != FMath::FloorToInt((Now - DeltaSeconds) / 3.0))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Snow on player: %.2f (falling %.2f, %s, %.0f cm/s)"), SnowCover, Falling, bUnderCover ? TEXT("under cover") : TEXT("open"), Speed);
	}
	// To the materials when it shows (every primitive: body, head, hair, worn clothes, weapon).
	// (Also once a second: worn things put on since get it too.)
	const bool bChanged = FMath::Abs(SnowCover - ShownSnow) >= 0.01f || (SnowCover == 0.f && ShownSnow != 0.f);
	if (!bChanged && Now < NextSnowRefresh) return;
	NextSnowRefresh = Now + 1.0;
	ShownSnow = SnowCover;
	TArray<UPrimitiveComponent*> Parts;
	GetComponents<UPrimitiveComponent>(Parts);
	for (UPrimitiveComponent* Part : Parts)
	{
		if (Part && Part != GetCapsuleComponent()) Part->SetCustomPrimitiveDataFloat(0, 1.f + SnowCover);
	}
}

bool ACECharacter::FindFloorUnderFeet(FVector& OutFloor) const
{
	const float Half = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, Half);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEFloorUnderFeet), false, this);
	FHitResult Hit;
	if (!GetWorld()->LineTraceSingleByChannel(Hit, Feet + FVector(0.0, 0.0, Half), Feet - FVector(0.0, 0.0, 60.0), ECC_Visibility, Params)) return false;
	if (Hit.ImpactNormal.Z < 0.7f) return false;
	OutFloor = Hit.ImpactPoint;
	return true;
}

void ACECharacter::NotePlaced()
{
	const UCapsuleComponent* Capsule = GetCapsuleComponent();
	PlacedFeet = GetActorLocation() - FVector(0.0, 0.0, Capsule ? Capsule->GetScaledCapsuleHalfHeight() : 0.f);
	bHasPlacedFeet = true;
	bHasGrounded = false;
	LooksSincePlaced = 0;
	StandingSince = -1.0;
	FallReturns = 0;
	bFallGivenUp = false;
	if (!bAwaitingGround) return;
	// Moved while it was held: let go of there.
	bAwaitingGround = false;
	if (!bDead && GetCharacterMovement()->MovementMode == MOVE_None) GetCharacterMovement()->SetMovementMode(MOVE_Falling);
}

void ACECharacter::TeleportSucceeded(bool bIsATest)
{
	Super::TeleportSucceeded(bIsATest);
	if (!bIsATest) NotePlaced();
}

FVector ACECharacter::GetFeetToKeep() const
{
	const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	return IsNpc() && bHasPlacedFeet ? CEPlacedActors::FeetToKeep(bHasGrounded, PlacedFeet, Feet) : Feet;
}

void ACECharacter::RestoreDeadAt(const FVector& Feet)
{
	const FVector Half(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	SetActorLocation(Feet + Half, false, nullptr, ETeleportType::TeleportPhysics);
	FVector Floor;
	const double Z = CEPlacedActors::FeetOfDead(Feet.Z, FindFloorUnderFeet(Floor) ? TOptional<double>(Floor.Z) : TOptional<double>());
	if (Z != Feet.Z) SetActorLocation(FVector(Feet.X, Feet.Y, Z) + Half, false, nullptr, ETeleportType::TeleportPhysics);
	NotePlaced();
}

void ACECharacter::WatchFall(double Now)
{
	using CEPlacedActors::EFall;
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (bKnockedDown || bGettingUp) return; // (limp: its body falls, not this)
	const FVector Half(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	if (bAwaitingGround && Move->MovementMode != MOVE_None) bAwaitingGround = false; // (something else has it moving)
	if (LooksSincePlaced < 2) ++LooksSincePlaced;
	const bool bCarried = NafPart.bActive || FurnitureState != EFurnitureState::None;
	if (bCarried || Activity == EActivity::Fly || (!Move->IsFalling() && !Move->IsMovingOnGround() && !bAwaitingGround))
	{
		// Seated, in a scene, in flight, in the water or held still: a fall would start from here.
		PlacedFeet = GetActorLocation() - Half;
		bHasPlacedFeet = true;
		if (!CEPlacedActors::KeepsLastFloor(bCarried, FVector::Dist(GetActorLocation(), LastGroundedAt))) bHasGrounded = false;
		bAwaitingGround = false;
		StandingSince = -1.0;
		return;
	}
	if (!Move->IsMovingOnGround()) StandingSince = -1.0;
	else
	{
		// (Only once it has moved since it was put there: it's walking before it has looked for a floor.)
		if (LooksSincePlaced < 2 || !Move->CurrentFloor.IsWalkableFloor()) return;
		LastGroundedAt = GetActorLocation();
		bHasGrounded = true;
		if (StandingSince < 0.0) StandingSince = Now;
		if (CEPlacedActors::HasSettled(Now - StandingSince))
		{
			FallReturns = 0;
			bFallGivenUp = false;
		}
		const UPrimitiveComponent* On = Move->CurrentFloor.HitResult.GetComponent();
		if (On != LastGround.Get())
		{
			LastGround = On;
			LastGroundName = On ? FString::Printf(TEXT("%s.%s"), *GetNameSafe(On->GetOwner()), *On->GetName()) : TEXT("?");
		}
		return;
	}
	if (!bHasPlacedFeet) NotePlaced();
	auto IsGroundBelow = [this](const FVector& At)
	{
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEFellThrough), false, this);
		FHitResult Below;
		// (Further than any drop there is: nothing is under the ground.)
		return GetWorld()->LineTraceSingleByChannel(Below, At, At - FVector(0.0, 0.0, 100000.0), ECC_Visibility, Params);
	};
	// Indoors it's all there. Outside, a cell that failed counts as loaded too.
	auto IsPlaceLoaded = [this](const FVector& At)
	{
		const int32 Slot = CEWorld::AreaSlotAt(At);
		for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It)
		{
			if (It->GetAreaSlot() == Slot && !It->GetWorldSpace().IsNull()) return It->IsLoadedAround(At);
		}
		return true;
	};
	const FVector Place = PlacedFeet + Half;
	if (bAwaitingGround)
	{
		const bool bLoaded = IsPlaceLoaded(Place);
		if (!bLoaded) PlaceLoadedSince = -1.0;
		else if (PlaceLoadedSince < 0.0) PlaceLoadedSince = Now;
		const EFall Next = CEPlacedActors::WhileHeld(bLoaded, bLoaded && IsGroundBelow(Place), bLoaded ? Now - PlaceLoadedSince : 0.0);
		if (Next == EFall::Hold) return;
		bAwaitingGround = false;
		bFallGivenUp = Next == EFall::GiveUp;
		Move->SetMovementMode(MOVE_Falling);
		UE_LOG(LogCEWorld, Log, TEXT("Body %s (%s): %s"), *GetName(), *ActorReference.ToKey().ToString(),
			bFallGivenUp ? TEXT("no ground came under it; let go of") : TEXT("ground under it now"));
		return;
	}
	if (!Move->IsFalling() || bFallGivenUp) return;
	if (!bHasGrounded)
	{
		// Never stood since it was put there and dropping through where the ground isn't built (the vault gate's
		// soldiers after a load fell for ever): back there, held if need be until something is under it.
		const double Dropped = Place.Z - GetActorLocation().Z;
		if (Dropped < CEPlacedActors::LongFall || IsGroundBelow(GetActorLocation())) return;
		const bool bLoaded = IsPlaceLoaded(Place);
		const EFall Next = CEPlacedActors::FallenFrom(Dropped, false, bLoaded, bLoaded && IsGroundBelow(Place), FallReturns);
		if (Next == EFall::GiveUp) bFallGivenUp = true;
		UE_LOG(LogCEWorld, Log, TEXT("Body %s (%s): fell before ever standing; %s (%s)"), *GetName(), *ActorReference.ToKey().ToString(),
			Next == EFall::Hold ? TEXT("held where it started until there's ground") : Next == EFall::Return ? TEXT("back where it started") : TEXT("let go of"),
			*Place.ToCompactString());
		if (Next != EFall::Hold && Next != EFall::Return) return;
		++FallReturns;
		SetActorLocation(Place, false, nullptr, ETeleportType::TeleportPhysics);
		Move->StopMovementImmediately();
		StuckFallingSince = -1.0;
		if (Next == EFall::Return) return;
		Move->SetMovementMode(MOVE_None);
		bAwaitingGround = true;
		PlaceLoadedSince = -1.0;
		return;
	}
	// Through the world (out of furniture a little under the floor, the floor's collision not there yet): back where it
	// last stood, once it's well below that with nothing under it.
	if (GetActorLocation().Z < LastGroundedAt.Z - CEPlacedActors::LongFall && !IsGroundBelow(GetActorLocation()))
	{
		// (Tries are counted once it's loaded there: until then the floor may still be coming.)
		const bool bLoaded = IsPlaceLoaded(LastGroundedAt);
		if (CEPlacedActors::FallenFrom(LastGroundedAt.Z - GetActorLocation().Z, false, bLoaded, true, bLoaded ? FallReturns : 0) == EFall::GiveUp)
		{
			// Remembered and saved where it last stood, for all that.
			bFallGivenUp = true;
			bHasGrounded = false;
			PlacedFeet = LastGroundedAt - Half;
			UE_LOG(LogCEWorld, Log, TEXT("Body %s (%s): the floor it last stood on doesn't hold it; let go of (%s)"), *GetName(), *ActorReference.ToKey().ToString(),
				*LastGroundedAt.ToCompactString());
			return;
		}
		if (bLoaded) ++FallReturns;
		UE_LOG(LogCEWorld, Log, TEXT("Body %s (%s): fell through the world; back where it last stood (%s, on %s)"), *GetName(), *ActorReference.ToKey().ToString(),
			*LastGroundedAt.ToCompactString(), *LastGroundName);
		SetActorLocation(LastGroundedAt + FVector(0.0, 0.0, 2.0), false, nullptr, ETeleportType::TeleportPhysics);
		Move->StopMovementImmediately();
		Move->SetMovementMode(MOVE_Walking);
		StuckFallingSince = -1.0;
	}
}

void ACECharacter::UnstickFall(double Now)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	// (Its velocity may say it falls fast: what counts is that it goes nowhere.)
	if (!Move->IsFalling() || FurnitureState != EFurnitureState::None || Activity == EActivity::Fly
		|| (StuckFallingSince >= 0.0 && FVector::DistSquared(GetActorLocation(), StuckFallingAt) > 4.0))
	{
		StuckFallingSince = -1.0;
		return;
	}
	if (StuckFallingSince < 0.0) { StuckFallingSince = Now; StuckFallingAt = GetActorLocation(); return; }
	if (Now - StuckFallingSince < 1.0) return;
	StuckFallingSince = -1.0;
	// (A fall that isn't falling: the capsule caught in something it can't stand on, the AI waiting for it to land.)
	const float Half = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const FVector Top = GetActorLocation() + FVector(0.0, 0.0, Half);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(UnstickFall), false, this);
	FHitResult Floor;
	if (GetWorld()->LineTraceSingleByChannel(Floor, Top, Top - FVector(0.0, 0.0, 2.0 * Half + 150.0), ECC_Visibility, Params) && Floor.ImpactNormal.Z > 0.7)
	{
		PlaceFeetAt(Floor.ImpactPoint);
	}
	Move->SetMovementMode(MOVE_Walking);
	UE_LOG(LogCEWorld, Log, TEXT("Body %s (%s): hung in a fall; set down on its feet%s"), *GetName(), *ActorReference.ToKey().ToString(),
		Floor.bBlockingHit ? *FString::Printf(TEXT(" on %s"), *GetNameSafe(Floor.GetActor())) : TEXT(""));
}

void ACECharacter::TickSandbox(float DeltaSeconds)
{
	const double Now = GetWorld()->GetTimeSeconds();
	if (!bSandboxHomeSet)
	{
		bSandboxHomeSet = true;
		SandboxHome = GetActorLocation();
		SandboxRandom.Initialize(int32(GetTypeHash(ActorReference.ToKey())));
		SandboxSteerSide = (GetTypeHash(ActorReference.ToKey()) & 1) ? 1.f : -1.f;
		SandboxUntil = Now + SandboxRandom.FRandRange(3.f, 15.f);
	}
	TickPackages(Now);
	if (GuardPost.bActive) TickGuardPost(Now);
	TickHello(Now);
	TickSocial(Now);
	if (Activity == EActivity::Shoot && Sandbox != ESandbox::Walking)
	{
		TickPackageShooting(DeltaSeconds, Now);
		return;
	}
	if (Activity == EActivity::Fly)
	{
		TickPackageFlight(DeltaSeconds, Now);
		return;
	}
	UnstickFall(Now);
	const bool bLog = CVarSandboxLog.GetValueOnGameThread();
	auto Done = [&](float MinWait, float MaxWait)
	{
		Sandbox = ESandbox::Waiting;
		SandboxTarget = FFormKey();
		SandboxUntil = Now + SandboxRandom.FRandRange(MinWait, MaxWait);
	};
	if (Sandbox != ESandbox::Walking && SandboxOpenedDoors.Num())
	{
		HandleDoorsAhead(GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight()), Now, false);
	}
	switch (Sandbox)
	{
	case ESandbox::Waiting:
		if (Now < StepAsideUntil)
		{
			FVector ToGo = StepAsideTo - GetActorLocation();
			ToGo.Z = 0.0;
			if (ToGo.Size() > 15.0) AddMovementInput(ToGo.GetSafeNormal(), PaceInput(0.28f));
			else StepAsideUntil = FMath::Min(StepAsideUntil, Now + 1.5); // there: hold a moment while they pass
			return;
		}
		if (!CVarSandbox.GetValueOnGameThread() || Now < SandboxUntil || !Behavior || GetCharacterMovement()->IsFalling()) return;
		if (Activity == EActivity::Wait) return;
		if (Activity == EActivity::Follow)
		{
			// Near enough to whom it follows: wait a moment and look again.
			if (!FollowTarget.IsValid()) { Done(1.f, 2.f); return; }
			const double Apart = FVector::Dist2D(FollowTarget->GetActorLocation(), GetActorLocation());
			if (Apart <= FollowNear + 120.0) { Done(0.4f, 0.8f); return; }
			ActivityCentre = FollowTarget->GetActorLocation();
			ActivityRadius = FollowNear;
			// Left far behind: run; a way off: jog; close: walk.
			TravelPace = Apart > 900.0 ? 1.f : Apart > 500.0 ? 0.65f : 0.32f;
		}
		if (Activity == EActivity::Travel && EscortLagging())
		{
			// Leading someone who has fallen behind: wait here for them, facing them.
			const FVector ToThem = EscortTarget->GetActorLocation() - GetActorLocation();
			SetActorRotation(FRotator(0.0, ToThem.Rotation().Yaw, 0.0));
			if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: waits for %s (%.0f cm behind, waits beyond %.0f)"), *ActorReference.ToKey().ToString(),
				*EscortTarget->GetName(), FVector::Dist2D(EscortTarget->GetActorLocation(), GetActorLocation()), EscortWait);
			Done(0.4f, 0.8f);
			return;
		}
		if (Activity == EActivity::Travel || Activity == EActivity::Follow)
		{
			// To the package's place: a route there, then on with the package when it arrives.
			TArray<FVector> Path;
			if (!PlanRoute(ActivityCentre, Path))
			{
				if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: no route for travel"), *ActorReference.ToKey().ToString());
				Done(5.f, 10.f);
				return;
			}
			SandboxPath = MoveTemp(Path);
			SandboxPathIndex = 0;
			SandboxDetours = 0;
			SandboxTarget = FFormKey();
			SandboxBase = FFormKey();
			SandboxType = 0;
			SandboxStand = ActivityCentre;
			SandboxStandYaw = float(GetActorRotation().Yaw);
		}
		else if (!PickSandboxTarget())
		{
			Done(10.f, 25.f);
			return;
		}
		Sandbox = ESandbox::Walking;
		{
			// Gives up if it can't get there: time enough to walk the route (at about 1 m/s) and then some.
			double Length = 0.0;
			FVector From = GetActorLocation();
			for (const FVector& P : SandboxPath) { Length += FVector::Dist2D(From, P); From = P; }
			SandboxUntil = Now + FMath::Max(25.0, Length / 100.0 * 1.5 + 10.0);
		}
		SandboxBestDistance = TNumericLimits<double>::Max();
		SandboxProgressTime = Now;
		if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: walking to %s (%s)"), *ActorReference.ToKey().ToString(), *SandboxTarget.ToString(), *EditorIdOf(SandboxBase));
		return;
	case ESandbox::Walking:
	{
		const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
		// Corner by corner: on to the next once near one (starting the turn a little early, as people cut corners).
		while (SandboxPathIndex + 1 < SandboxPath.Num() && FVector::Dist2D(Feet, SandboxPath[SandboxPathIndex]) < 45.0) ++SandboxPathIndex;
		// And past a corner once the one after it is in clear view (a corner the navmesh put inside clutter it runs under).
		if (SandboxPathIndex + 1 < SandboxPath.Num() && Now >= SandboxShortcutCheck)
		{
			SandboxShortcutCheck = Now + 0.25;
			const float HalfHeight = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
			const FVector Next = SandboxPath[SandboxPathIndex + 1] + FVector(0.0, 0.0, HalfHeight + 20.0);
			FCollisionQueryParams Params(SCENE_QUERY_STAT(CESandboxShortcut), false, this);
				for (const TWeakObjectPtr<UPrimitiveComponent>& Part : DoorPartsIgnored) if (Part.IsValid()) Params.AddIgnoredComponent(Part.Get());
			FCollisionObjectQueryParams Objects;
			Objects.AddObjectTypesToQuery(ECC_WorldStatic);
			Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
			FHitResult Hit;
			const FCollisionShape Shape = FCollisionShape::MakeCapsule(GetCapsuleComponent()->GetScaledCapsuleRadius(), HalfHeight - 25.f);
			if (FMath::Abs(Next.Z - (Feet.Z + HalfHeight + 20.0)) < 60.0
				&& !GetWorld()->SweepSingleByObjectType(Hit, GetActorLocation() + FVector(0.0, 0.0, 20.0), Next, FQuat::Identity, Objects, Shape, Params))
			{
				++SandboxPathIndex;
			}
		}
		if (CVarDrawPaths.GetValueOnGameThread())
		{
			FVector From = Feet;
			for (int32 i = SandboxPathIndex; i < SandboxPath.Num(); ++i)
			{
				DrawDebugLine(GetWorld(), From + FVector(0, 0, 5), SandboxPath[i] + FVector(0, 0, 5), FColor::Cyan, false, -1.f, 0, 2.f);
				From = SandboxPath[i];
			}
		}
		const FVector Corner = SandboxPath.IsValidIndex(SandboxPathIndex) ? SandboxPath[SandboxPathIndex] : SandboxStand;
		const bool bLastLeg = SandboxPathIndex + 1 >= SandboxPath.Num();
		FVector ToGo = (bLastLeg ? SandboxStand : Corner) - Feet;
		ToGo.Z = 0.0;
		const double Distance = bLastLeg ? ToGo.Size() : FVector::Dist2D(Feet, SandboxStand);
		// Close enough when the seat itself is what stops it (the furniture puts it on the marker).
		const bool bTravel = SandboxType == 0;
		const bool bThere = bLastLeg && (Distance <= (bTravel ? FMath::Clamp(ActivityRadius * 0.5, 60.0, 150.0) : 20.0) || (Distance < 120.0 && Now - SandboxProgressTime > 1.0));
		if (!bThere)
		{
			if (HandleDoorsAhead(Feet, Now))
			{
				SandboxProgressTime = Now;
				return;
			}
			if (Distance < SandboxBestDistance - 5.0)
			{
				SandboxBestDistance = Distance;
				SandboxProgressTime = Now;
			}
			// Held at a low edge for a moment (a step the movement won't take: a mod's steps not where the navmesh
			// has them, a sill): lifted onto it if there's room above and beyond.
			if (Now - SandboxProgressTime > 0.75 && Now >= StepAssistAt && GetCharacterMovement()->IsMovingOnGround())
			{
				StepAssistAt = Now + 0.5;
				const FVector Ahead = ToGo.GetSafeNormal2D();
				const UCapsuleComponent* Capsule = GetCapsuleComponent();
				const float R = Capsule->GetScaledCapsuleRadius(), H = Capsule->GetScaledCapsuleHalfHeight();
				FCollisionQueryParams Params(SCENE_QUERY_STAT(CEStepAssist), false, this);
				for (const TWeakObjectPtr<UPrimitiveComponent>& Part : DoorPartsIgnored) if (Part.IsValid()) Params.AddIgnoredComponent(Part.Get());
				FCollisionObjectQueryParams Objects;
				Objects.AddObjectTypesToQuery(ECC_WorldStatic);
				Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
				FHitResult Low;
				// What's at the feet ahead: a thin sweep just above the floor (higher for a pile whose foot is set back).
				bool bLow = false;
				for (const double Up : { 8.0, 25.0, 42.0 })
				{
					const FVector Shin = Feet + FVector(0.0, 0.0, Up);
					if (!Ahead.IsZero() && GetWorld()->SweepSingleByObjectType(Low, Shin, Shin + Ahead * (R + 30.0), FQuat::Identity, Objects, FCollisionShape::MakeSphere(6.f), Params)) { bLow = true; break; }
				}
				if (bLow)
				{
					// The top of it: down from above, just past where it was met.
					FHitResult Top;
					const FVector Over = Low.ImpactPoint + Ahead * 8.0;
					if (GetWorld()->LineTraceSingleByObjectType(Top, FVector(Over.X, Over.Y, Feet.Z + 80.0), FVector(Over.X, Over.Y, Feet.Z - 5.0), Objects, Params)
						&& Top.ImpactNormal.Z > 0.6)
					{
						const double Rise = Top.ImpactPoint.Z - Feet.Z;
						const FVector Lifted = GetActorLocation() + FVector(0.0, 0.0, Rise + 4.0);
						const FVector Onto = Lifted + Ahead * FMath::Min(R + 10.0, 40.0);
						FHitResult Block;
						const FCollisionShape Body = FCollisionShape::MakeCapsule(R, H);
						if (Rise > 5.0 && Rise < 70.0
							&& !GetWorld()->SweepSingleByObjectType(Block, GetActorLocation(), Lifted, FQuat::Identity, Objects, Body, Params)
							&& !GetWorld()->SweepSingleByObjectType(Block, Lifted, Onto, FQuat::Identity, Objects, Body, Params))
						{
							SetActorLocation(Onto);
							SandboxProgressTime = Now;
							if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: stepped up %.0f cm"), *ActorReference.ToKey().ToString(), Rise);
						}
					}
				}
			}
			if (Now > SandboxUntil || Now - SandboxProgressTime > 3.0)
			{
				// A package's travel stuck short of the spot but inside its radius (someone standing at the crib): there.
				if (bTravel && Activity == EActivity::Travel && !bForceGreetOnArrival
					&& FVector::Dist2D(GetActorLocation(), ActivityCentre) <= FMath::Max(ActivityRadius, 150.0))
				{
					if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: arrived (inside the package's radius, the last step blocked)"), *ActorReference.ToKey().ToString());
					Done(0.5f, 1.f);
					if (ArriveThen != EArrive::Complete) ArriveForPackage();
					else CompleteProcedure();
					return;
				}
				// Held up by something the route doesn't know about (clutter, a mod's additions): a side step round it.
				// (The corner it was making for may be on the thing itself: one a little further on, past it, will do.)
				FVector Step;
				int32 Rejoin = INDEX_NONE;
				if (Now - SandboxProgressTime > 3.0 && SandboxDetours < 3)
				{
					for (int32 i = SandboxPathIndex; i < FMath::Min(SandboxPath.Num(), SandboxPathIndex + 4) && Rejoin == INDEX_NONE; ++i)
					{
						if (FindDetour(SandboxPath[i], Step)) Rejoin = i;
					}
				}
				if (Rejoin != INDEX_NONE)
				{
					SandboxPath.RemoveAt(SandboxPathIndex, Rejoin - SandboxPathIndex);
					SandboxPath.Insert(Step, SandboxPathIndex);
					++SandboxDetours;
					SandboxProgressTime = Now;
					SandboxBestDistance = TNumericLimits<double>::Max();
					if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: blocked on its way, steps round"), *ActorReference.ToKey().ToString());
					return;
				}
				if (SandboxType == CEData::MakeTag("FURN") && ActivityTargets.Contains(SandboxTarget)
					&& FVector::Dist2D(GetActorLocation(), SandboxStand) <= 300.0)
				{
					// The very furniture its package names, held off the last steps by the thing itself (a scene's
					// cryopod and its glass): into it from here, as the game slides actors on.
					if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: blocked %.0f cm short of %s; gets in from here"), *ActorReference.ToKey().ToString(),
						FVector::Dist2D(GetActorLocation(), SandboxStand), *SandboxTarget.ToString());
					Sandbox = ESandbox::Using;
					UseFurniture(SandboxBase, SandboxTransform, SandboxTarget);
					SandboxUntil = bActivityStays ? Now + 1e9 : Now + SandboxRandom.FRandRange(20.f, 60.f);
					return;
				}
				if (bLog)
				{
					// What's in the way: a short sweep ahead.
					FHitResult Hit;
					FCollisionQueryParams Params(SCENE_QUERY_STAT(CESandboxStuck), false, this);
					const FVector Ahead = ToGo.GetSafeNormal();
					const bool bHit = GetWorld()->SweepSingleByChannel(Hit, GetActorLocation(), GetActorLocation() + Ahead * 60.0, FQuat::Identity, ECC_Pawn,
						GetCapsuleComponent()->GetCollisionShape(), Params);
					FString What = bHit ? (Hit.GetActor() ? Hit.GetActor()->GetName() : FString(TEXT("?"))) : FString(TEXT("nothing"));
					if (bHit)
					{
						for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) if (*It == Hit.GetActor()) What = It->Describe(Hit).Left(400);
					}
					{
						FString Route;
						for (const FVector& P : SandboxPath) Route += FString::Printf(TEXT(" (%.0f %.0f)"), P.X / CEWorld::UnitsToCm, -P.Y / CEWorld::UnitsToCm);
						bool bOverNav = false;
						for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
						{
							if (It->GetNavigation() && bHit) bOverNav |= It->GetNavigation()->FindTriangle(Hit.ImpactPoint, 300.0, 0.0) != INDEX_NONE;
						}
						UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: at (%.0f %.0f), route (game units)%s; hit (%.0f %.0f) %s the navmesh"), *ActorReference.ToKey().ToString(),
							Feet.X / CEWorld::UnitsToCm, -Feet.Y / CEWorld::UnitsToCm, *Route, Hit.ImpactPoint.X / CEWorld::UnitsToCm, -Hit.ImpactPoint.Y / CEWorld::UnitsToCm,
							bOverNav ? TEXT("over") : TEXT("off"));
					}
					UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: couldn't reach %s (corner %d of %d, %.0f cm to it, %.0f to the spot; blocked by %s at %.0f cm up)"),
						*ActorReference.ToKey().ToString(), *SandboxTarget.ToString(), SandboxPathIndex + 1, SandboxPath.Num(), FVector::Dist2D(Feet, Corner), Distance,
						*What, bHit ? Hit.ImpactPoint.Z - Feet.Z : 0.0);
				}
				if (bTravel && Activity == EActivity::Travel && ArriveThen == EArrive::Patrol)
				{
					// A patrol point it can't get to (something put in the way): on to the next one.
					Done(0.5f, 1.f);
					ArriveThen = EArrive::Complete;
					ContinuePatrol();
					return;
				}
				SandboxUnreachable.Add(SandboxTarget, Now + 180.0);
				Done(10.f, 20.f);
				return;
			}
			// Walk (the game's walk is about 82 units/s; the movement's top speed is the run), turning toward the spot.
			FVector Dir = ToGo.GetSafeNormal();
			{
				// Steer round what the navmesh doesn't know about (clutter it runs under, a corner clipped): the body swept
				// ahead; if something solid is there, the smallest turn either side that's clear. Other people: avoidance.
				const double Look = FMath::Min(80.0, (bLastLeg ? Distance : FVector::Dist2D(Feet, Corner)) + 20.0);
				FCollisionQueryParams Params(SCENE_QUERY_STAT(CESandboxSteer), false, this);
				for (const TWeakObjectPtr<UPrimitiveComponent>& Part : DoorPartsIgnored) if (Part.IsValid()) Params.AddIgnoredComponent(Part.Get());
				FCollisionObjectQueryParams Objects;
				Objects.AddObjectTypesToQuery(ECC_WorldStatic);
				Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
				Objects.AddObjectTypesToQuery(ECC_Pawn); // people standing about (moving ones avoid each other)
				const FCollisionShape Shape = FCollisionShape::MakeCapsule(GetCapsuleComponent()->GetScaledCapsuleRadius() * 0.9f,
					GetCapsuleComponent()->GetScaledCapsuleHalfHeight() - 25.f);
				const FVector Body = GetActorLocation() + FVector(0.0, 0.0, 20.0);
				FHitResult Hit;
				auto Clear = [&](const FVector& D)
				{
					return !GetWorld()->SweepSingleByObjectType(Hit, Body, Body + D * Look, FQuat::Identity, Objects, Shape, Params);
				};
				if (!Clear(Dir))
				{
					// Someone standing in the way: ask them to make room (and keep trying to get round meanwhile).
					ACECharacter* Other = Cast<ACECharacter>(Hit.GetActor());
					if (Other && Now - StepAsideAskedAt > 1.5 && Other->RequestStepAside(GetActorLocation(), Dir))
					{
						StepAsideAskedAt = Now;
						SandboxProgressTime = Now;
					}
					for (const float Angle : { 20.f, -20.f, 40.f, -40.f, 60.f, -60.f, 80.f, -80.f, 110.f, -110.f, 145.f, -145.f, 180.f })
					{
						const FVector Try = Dir.RotateAngleAxis(SandboxSteerSide * Angle, FVector::UpVector);
						if (Clear(Try)) { Dir = Try; break; }
					}
				}
			}
			const float Yaw = float(Dir.Rotation().Yaw);
			SetActorRotation(FRotator(0.0, FMath::FixedTurn(float(GetActorRotation().Yaw), Yaw, 360.f * FMath::Min(DeltaSeconds, 0.05f)), 0.0));
			// Walk (sandboxing), or the package's pace on the way somewhere; slowing for the last few steps.
			const bool bGoing = bTravel && (Activity == EActivity::Travel || Activity == EActivity::Follow);
			float Pace = bGoing ? TravelPace : 0.28f;
			if (bLastLeg && Distance < 60.0) Pace = 0.18f;
			else if (bLastLeg && bGoing && Distance < 200.0) Pace = FMath::Min(Pace, 0.4f);
			AddMovementInput(Dir, PaceInput(Pace));
			if (Activity == EActivity::Travel && EscortLagging())
			{
				// Whom it leads fell behind: stop and wait for them.
				Sandbox = ESandbox::Waiting;
				SandboxUntil = Now;
				return;
			}
			if (Activity == EActivity::Follow && FollowTarget.IsValid())
			{
				// Whom it follows moved on: after them, from here.
				const double Moved = FVector::Dist2D(FollowTarget->GetActorLocation(), SandboxStand);
				if (Moved > 250.0) { Sandbox = ESandbox::Waiting; SandboxUntil = Now; }
				else if (FVector::Dist2D(FollowTarget->GetActorLocation(), GetActorLocation()) <= FollowNear) { Done(0.4f, 0.8f); }
			}
			return;
		}
		if (bTravel && bForceGreetOnArrival)
		{
			// Up to whom it's to talk to: unless they've moved off meanwhile (then after them again), the greeting.
			Done(0.5f, 1.f);
			if (ForceGreetTarget.IsValid() && FVector::Dist2D(ForceGreetTarget->GetActorLocation(), GetActorLocation()) > 300.0) SetUpActivity();
			else StartForceGreet();
			return;
		}
		if (bTravel && Activity == EActivity::Follow)
		{
			Done(0.4f, 0.8f); // caught up: keeps following
			return;
		}
		if (bTravel)
		{
			// Arrived: on with the package.
			if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: arrived"), *ActorReference.ToKey().ToString());
			Done(0.5f, 1.f);
			if (ArriveThen != EArrive::Complete) ArriveForPackage();
			else CompleteProcedure();
			return;
		}
		// There: face the way the seat or marker wants, then use it.
		const float Facing = float(GetActorRotation().Yaw);
		if (FMath::Abs(FRotator::NormalizeAxis(SandboxStandYaw - Facing)) > 5.f)
		{
			SetActorRotation(FRotator(0.0, FMath::FixedTurn(Facing, SandboxStandYaw, 270.f * FMath::Min(DeltaSeconds, 0.05f)), 0.0));
			return;
		}
		Sandbox = ESandbox::Using;
		if (SandboxType == CEData::MakeTag("FURN"))
		{
			UseFurniture(SandboxBase, SandboxTransform, SandboxTarget);
			// A package's sit or sleep holds it there until the package changes; sandboxing, a while.
			SandboxUntil = bActivityStays ? Now + 1e9 : Now + SandboxRandom.FRandRange(20.f, 60.f);
		}
		else
		{
			UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
			FRecordData Record;
			FIdleMarkerInfo Marker;
			if (!Data || !Data->GetDatabase().Read(SandboxBase, Record, Error) || !CEData::DecodeIdleMarker(Record, Marker) || Marker.Idles.IsEmpty())
			{
				Done(5.f, 10.f);
				return;
			}
			const FString Idle = EditorIdOf(Marker.Idles[SandboxRandom.RandRange(0, Marker.Idles.Num() - 1)]);
			PlayIdle(Idle);
			SandboxUntil = Now + (Marker.Timer > 0.f ? Marker.Timer : SandboxRandom.FRandRange(10.f, 25.f));
			if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Sandbox %s: idle marker %s plays %s"), *ActorReference.ToKey().ToString(), *Marker.EditorId, *Idle);
		}
		return;
	}
	case ESandbox::Using:
		if (SandboxType == CEData::MakeTag("FURN"))
		{
			// Got up (or never got on: the seat was taken), or time to.
			if (!IsUsingFurniture())
			{
				Done(15.f, 45.f);
				return;
			}
			if (Now > SandboxUntil && FurnitureState == EFurnitureState::Seated) LeaveFurniture();
			return;
		}
		if (Now > SandboxUntil)
		{
			PlayIdle(FString());
			Done(15.f, 45.f);
		}
		return;
	}
}


FString ACECharacter::DescribeGraphTree(bool bFirstPerson) const
{
	const FCEBehaviorRuntime* Graph = bFirstPerson ? FirstPerson.Get() : Behavior.Get();
	return Graph ? Graph->DescribeTree() + TEXT("\nTransitions:") + Graph->DescribeTransitions() : FString(TEXT("(no graph)"));
}

FString ACECharacter::DescribeGraphEvents(const FString& Filter) const
{
	if (!Behavior) return TEXT("(no graph)");
	// "?Event": where the loaded graphs take it.
	if (Filter.StartsWith(TEXT("?"))) return Behavior->DescribeEventUses(FName(*Filter.Mid(1)));
	TArray<FName> Events = Behavior->KnownEvents();
	Events.Sort(FNameLexicalLess());
	FString Out;
	for (const FName& E : Events) if (Filter.IsEmpty() || E.ToString().Contains(Filter)) Out += E.ToString() + TEXT(" ");
	return Out;
}

// ---------------------------------------------------------------- NAF scenes

void ACECharacter::SetNafPart(const FCENafPlay* Play)
{
	if (!HasAuthority()) return;
	if (!Play)
	{
		NafPart.bActive = false;
		return;
	}
	NafPart.bActive = true;
	NafPart.File = Play->File;
	NafPart.Feet = CEWorld::ToUnrealPositionNear(Play->Position, GetActorLocation()); // (a scene here, in this area)
	NafPart.Yaw = float(CEWorld::ToUnrealYaw(Play->Heading));
	NafPart.StartEvent = Play->StartEvent;
	NafPart.StopEvent = Play->StopEvent;
	NafPart.StartTime = Play->StartTime;
	NafPart.Speed = Play->Speed;
	++NafPart.Serial;
}

void ACECharacter::UpdateNafPart(FCEBehaviorRuntime& B)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (!NafPart.bActive)
	{
		if (!bNafShown) return;
		// The scene's over: back to standing, walking and bumping into things.
		bNafShown = false;
		NafClip.Reset();
		B.SetDynamicAnimation(nullptr);
		B.SendEvent(*(NafStopEvent.IsEmpty() ? FString(TEXT("IdleForceDefaultState")) : NafStopEvent));
		if (Move) Move->SetMovementMode(MOVE_Walking);
		GetCapsuleComponent()->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block);
		UE_LOG(LogCEWorld, Log, TEXT("NAF: %s leaves its scene"), *GetName());
		return;
	}
	if (!bNafShown || NafShownSerial != NafPart.Serial)
	{
		// A new part: its clip as the graph's dynamic animation, started with the race's event.
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
		NafClip = Data && Cache && Data->GetVfs().Exists(NafPart.File) ? Cache->GetAnimation(NafPart.File, BodySkeleton) : nullptr;
		if (!NafClip) UE_LOG(LogCEWorld, Warning, TEXT("NAF: %s: clip %s didn't load"), *GetName(), *NafPart.File);
		if (bIdleActive) EndIdle(false);
		B.SetDynamicAnimation(NafClip);
		B.SendEvent(*NafPart.StartEvent);
		NafStopEvent = NafPart.StopEvent;
		NafShownSerial = NafPart.Serial;
		if (!bNafShown)
		{
			if (Move) Move->DisableMovement();
			// Scene partners stand inside each other's capsules.
			GetCapsuleComponent()->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		}
		bNafShown = true;
		UE_LOG(LogCEWorld, Log, TEXT("NAF: %s plays %s (%.2f s, event %s)"), *GetName(), *NafPart.File, NafClip ? NafClip->Duration : 0.f, *NafPart.StartEvent);
	}
	SetFeetTransform(FTransform(FRotator(0.0, NafPart.Yaw, 0.0), NafPart.Feet));
	if (Move) Move->StopMovementImmediately();
	// Every actor's clip at the scene's time (the server's clock), so partners stay in step on every machine.
	if (NafClip && NafClip->Duration > 0.f)
	{
		const AGameStateBase* State = GetWorld()->GetGameState();
		const double ServerNow = State ? State->GetServerWorldTimeSeconds() : GetWorld()->GetTimeSeconds();
		const double Played = FMath::Max(0.0, (ServerNow - NafPart.StartTime) * NafPart.Speed);
		B.SetDynamicClipTime(float(FMath::Fmod(Played, double(NafClip->Duration))));
	}
}

void ACECharacter::ApplyNafEquipmentSet(const CENaf::FEquipmentSet& Set, const CENaf::FData& NafData)
{
	if (!HasAuthority()) return;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	const FString Skeleton = NafData.SkeletonOf(Appearance.Race.ToKey());
	auto SlotsOf = [&](const FFormKey& Item, FItemRecordInfo& Info) { return CEWorld::ReadItem(*Data, Item, Info) && Info.Kind == EItemKind::Apparel ? Info.Slots : 0u; };
	for (const CENaf::FEquipmentRule& Rule : Set.Rules)
	{
		if (Rule.Female >= 0 && (Rule.Female == 1) != Appearance.bFemale) continue;
		if (!Rule.Skeleton.IsEmpty() && !Rule.Skeleton.Equals(Skeleton, ESearchCase::IgnoreCase)) continue;
		uint32 Off = 0, On = 0;
		for (const int32 Slot : Rule.UnEquipSlots) Off |= 1u << (Slot - 30);
		for (const int32 Slot : Rule.ReEquipSlots) On |= 1u << (Slot - 30);
		if (Off)
		{
			// Worn items on those slots come off, unless a protected keyword keeps them on.
			TArray<FFormKey> Worn;
			for (const FCEInventoryItem& I : Inventory) if (IsEquipped(I.Item.ToKey())) Worn.Add(I.Item.ToKey());
			const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			for (const FFormKey& Item : Worn)
			{
				FItemRecordInfo Info;
				if (!(SlotsOf(Item, Info) & Off)) continue;
				// (Keywords scripts put on the item's form count: Rogg No-Strip Items Manager marks items so.)
				auto Has = [&](const FFormKey& K)
				{
					const TOptional<bool> FromScripts = Scripts ? Scripts->FormKeywordFromScripts(Item, K) : TOptional<bool>();
					return FromScripts.IsSet() ? *FromScripts : Info.Keywords.Contains(K);
				};
				if (NafData.ProtectedKeywords.ContainsByPredicate(Has)) continue;
				UnequipItem(Item);
				NafTakenOff.AddUnique(Item);
			}
		}
		if (On || Rule.bReEquipAll)
		{
			TArray<FFormKey> Back;
			for (const FFormKey& Item : NafTakenOff)
			{
				FItemRecordInfo Info;
				if (Rule.bReEquipAll || (SlotsOf(Item, Info) & On)) Back.Add(Item);
			}
			for (const FFormKey& Item : Back)
			{
				NafTakenOff.Remove(Item);
				if (CEWorld::InventoryCount(Inventory, Item) > 0) EquipItem(Item);
			}
		}
		for (const FFormKey& Item : Rule.Add)
		{
			if (CEWorld::InventoryCount(Inventory, Item) <= 0) AddItem(Item, 1);
			EquipItem(Item);
		}
		for (const FFormKey& Item : Rule.Remove)
		{
			UnequipItem(Item);
			RemoveItem(Item, 1);
		}
	}
}

void ACECharacter::ShowOwnHead(bool bShow)
{
	if (bShow == bOwnHeadShown) return;
	bOwnHeadShown = bShow;
	// The head's parts and what's worn on it (the body's own parts follow the first person arms instead).
	for (int32 i = NumBodyOnlyParts; i < BodyParts.Num(); ++i)
	{
		if (BodyParts[i]) BodyParts[i]->SetOwnerNoSee(!bShow);
	}
	for (USkeletalMeshComponent* Part : HeadWornParts)
	{
		if (Part) Part->SetOwnerNoSee(!bShow || bFirstPersonShown);
	}
}

namespace
{
	/** The load order's body physics config (F4SE/Plugins/ocbp.ini, the winning one), read once per game data. */
	TSharedPtr<const FOcbpConfig> OcbpConfigFor(const TSharedPtr<const FCEGameData>& Data)
	{
		static TWeakPtr<const FCEGameData> ReadFor;
		static TSharedPtr<const FOcbpConfig> Config;
		if (ReadFor.Pin() != Data)
		{
			ReadFor = Data;
			Config.Reset();
			TArray64<uint8> Bytes;
			FString Error, Text;
			if (Data && Data->GetVfs().ReadFile(TEXT("f4se/plugins/ocbp.ini"), Bytes, Error))
			{
				FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
				Config = MakeShared<const FOcbpConfig>(CEData::ReadOcbpConfig(Text));
				UE_LOG(LogCEWorld, Log, TEXT("Spring bones: body physics config with %d bones (%d with armour)"), Config->Attach.Num(), Config->AttachArmored.Num());
			}
		}
		return Config;
	}
}

void ACECharacter::SetUpSpringBones(const TSharedPtr<const FCEGameData>& Data, const FString& RaceId, USkeletalMeshComponent* Leader,
	const TMap<USkeletalMeshComponent*, FString>& PartModels, UCEAssetCache& Cache)
{
	// A part's cloth colliders (from its model's cloth data), on the bones its skeleton has.
	// A part's authored cloth, if it has any (what the game simulates); else its cloth bones swing as chains.
	auto AddClothOf = [&](USkeletalMeshComponent* Part, const FReferenceSkeleton* LeaderSkeleton, FCESpringBoneSet& Set)
	{
		const FString* Path = PartModels.Find(Part);
		const FCEActorModel* Model = Path ? Cache.FindActorModel(*Path) : nullptr;
		const FReferenceSkeleton& Skeleton = Part->GetSkeletalMeshAsset()->GetRefSkeleton();
		int32 Moved = 0;
		for (const FNifCloth& Cloth : Model ? Model->Cloth : TArray<FNifCloth>()) Moved += CEWorld::AddCloth(Cloth, Model->Nodes, Model->Bones, Skeleton, Set);
		if (Moved)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Spring bones: %s %s simulates its cloth (%d bones)"), *GetName(), **Path, Moved);
			return;
		}
		CEWorld::AddClothChains(Skeleton, LeaderSkeleton, Set);
	};
	auto AddColliders = [&](USkeletalMeshComponent* Part, FCESpringBoneSet& Set)
	{
		const FString* Path = PartModels.Find(Part);
		const FCEActorModel* Model = Path ? Cache.FindActorModel(*Path) : nullptr;
		if (!Model || Model->ClothColliders.IsEmpty()) return;
		CEWorld::AddClothColliders(Model->ClothColliders, Model->Nodes, Part->GetSkeletalMeshAsset()->GetRefSkeleton(), Set);
		UE_LOG(LogCEWorld, Log, TEXT("Spring bones: %s %s keeps out of %d of its %d cloth colliders"), *GetName(), **Path, Set.Colliders.Num(), Model->ClothColliders.Num());
	};
	if (!Data || !Leader || !Leader->GetSkeletalMeshAsset()) return;
	const FReferenceSkeleton& LeaderSkeleton = Leader->GetSkeletalMeshAsset()->GetRefSkeleton();
	// The leading mesh (the body, or what's worn over it when that comes first): the config's bones for this actor
	// (armour: anything worn over the body, slot 33), and its own cloth chains.
	TSharedRef<FCESpringBoneSet> Body = MakeShared<FCESpringBoneSet>();
	if (const TSharedPtr<const FOcbpConfig> Ocbp = OcbpConfigFor(Data))
	{
		bool bArmored = false;
		for (const FCEFormRef& Item : Appearance.Worn)
		{
			FRecordData R;
			FString Error;
			uint32 Slots = 0;
			if (Data->GetDatabase().Read(Item.ToKey(), R, Error) && R.Read(CEData::MakeTag("BOD2"), 0, Slots) && (Slots & (1u << 3))) { bArmored = true; break; }
		}
		CEWorld::AddOcbpSprings(Ocbp->BonesFor(RaceId, Appearance.bFemale, bArmored, !IsNpc()), LeaderSkeleton, Body.Get());
		if (Body->Bones.Num()) UE_LOG(LogCEWorld, Verbose, TEXT("Spring bones: %s body %d%s"), *GetName(), Body->Bones.Num(), bArmored ? TEXT(" (armoured)") : TEXT(""));
	}
	const int32 BodySprings = Body->Bones.Num();
	AddClothOf(Leader, nullptr, Body.Get());
	if (Body->Bones.Num() > BodySprings || Body->Cloth.Num())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Spring bones: %s %s swings %d cloth bones"), *GetName(), *GetNameSafe(Leader->GetSkeletalMeshAsset()), Body->Bones.Num() - BodySprings);
		AddColliders(Leader, Body.Get());
	}
	if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(Leader->GetAnimInstance())) Anim->SetSpringBones(!Body->IsEmpty() ? TSharedPtr<const FCESpringBoneSet>(Body) : nullptr);
	// Worn parts with cloth bone chains of their own: posed after the body, their chains swinging.
	for (USkeletalMeshComponent* Part : BodyParts)
	{
		if (!Part || Part == Leader || !Part->GetSkeletalMeshAsset()) continue;
		TSharedRef<FCESpringBoneSet> Cloth = MakeShared<FCESpringBoneSet>();
		AddClothOf(Part, &LeaderSkeleton, Cloth.Get());
		if (Cloth->IsEmpty()) continue;
		AddColliders(Part, Cloth.Get());
		Part->SetLeaderPoseComponent(nullptr);
		Part->SetAnimInstanceClass(UCEAnimInstance::StaticClass());
		Part->AddTickPrerequisiteComponent(Leader);
		// After physics: it copies the body's pose as it stands, and a ragdoll's is only there once physics has run
		// (before, the hair trailed a falling body by a frame).
		Part->SetTickGroup(TG_PostPhysics);
		if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(Part->GetAnimInstance()))
		{
			Anim->SetFollow(Leader);
			Anim->SetSpringBones(Cloth);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Spring bones: %s %s swings %d cloth bones"), *GetName(), *GetNameSafe(Part->GetSkeletalMeshAsset()), Cloth->Bones.Num());
	}
}

void ACECharacter::SendFirstPersonEvents(const FString& Events)
{
	if (!FirstPerson) { UE_LOG(LogCEWorld, Warning, TEXT("fpevent: no first-person graph")); return; }
	// "@event": where any loaded graph takes it.
	if (Events.StartsWith(TEXT("@")))
	{
		UE_LOG(LogCEWorld, Log, TEXT("fpevent uses of %s:%s"), *Events.Mid(1), *FirstPerson->DescribeEventUses(FName(*Events.Mid(1))));
		return;
	}
	// "!filter": the active state machines' ways out (lines containing filter).
	if (Events.StartsWith(TEXT("!")))
	{
		TArray<FString> Lines;
		FirstPerson->DescribeTransitions().ParseIntoArrayLines(Lines);
		for (const FString& L : Lines) if (L.Contains(Events.Mid(1))) UE_LOG(LogCEWorld, Log, TEXT("fpevent way: %s"), *L);
		return;
	}
	// "?filter": the events it knows (containing filter).
	if (Events.StartsWith(TEXT("?")))
	{
		TArray<FName> Known = FirstPerson->KnownEvents();
		Known.Sort(FNameLexicalLess());
		FString Out;
		for (const FName& E : Known) if (E.ToString().Contains(Events.Mid(1))) Out += E.ToString() + TEXT(" ");
		UE_LOG(LogCEWorld, Log, TEXT("fpevent known: %s"), *Out);
		return;
	}
	TArray<FString> Names;
	Events.ParseIntoArray(Names, TEXT(","));
	for (const FString& Name : Names)
	{
		const FName Event(*Name.TrimStartAndEnd());
		UE_LOG(LogCEWorld, Log, TEXT("fpevent %s: %s"), *Event.ToString(), FirstPerson->WouldAnswer(Event) ? TEXT("answered") : TEXT("not answered"));
		FirstPerson->SendEvent(Event);
	}
}

bool ACECharacter::SwapFirstPersonPipboy(bool bIn)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString DataError;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(DataError) : nullptr;
	if (!Data || IsNpc() || !EnsureFirstPersonGraph()) return false;
	if (!bIn)
	{
		FirstPerson->SetSwapGraph(FirstPersonSubgraph);
		*FirstPersonFolders = FirstPersonDefaultFolders;
		bFirstPersonPipboyGraph = false;
		ShowFirstPerson(bFirstPersonShown);
		UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy: first-person subgraph back to %s"), *FirstPersonSubgraph);
		return true;
	}
	FCEActorBehavior Setup;
	FString Error;
	if (!CEWorld::ResolveBehavior(*Data, Appearance, ActorKeywords, {}, FRaceSubgraph::ERole::Pipboy, true, Setup, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Pip-Boy: no first-person Pip-Boy subgraph: %s"), *Error);
		return false;
	}
	*FirstPersonFolders = Setup.AnimationFolders;
	FirstPerson->SetSwapGraph(Setup.Subgraph);
	bFirstPersonPipboyGraph = true;
	ShowFirstPerson(bFirstPersonShown);
	UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy: first-person subgraph %s (folders %s)"), *Setup.Subgraph, *FString::Join(Setup.AnimationFolders, TEXT(", ")));
	return true;
}

void ACECharacter::ApplyEquippedWeaponMods(const FCEGameData& Data, FItemRecordInfo& Info) const
{
	CEWorld::ApplyWeaponMods(Data, Info, GetAttachedWeaponMods());
	ApplyWeaponEdit(GetEquippedWeapon(), Info);
}

void ACECharacter::ApplyWeaponEdit(const FFormKey& Weapon, FItemRecordInfo& Info) const
{
	if (Weapon.IsNull() || WeaponEdit.Weapon.ToKey() != Weapon || WeaponEdit.Edit.IsEmpty()) return;
	FCEItemEdit::FromBytes(WeaponEdit.Edit).ApplyTo(Info);
}
