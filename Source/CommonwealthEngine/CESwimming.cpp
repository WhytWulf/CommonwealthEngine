// SPDX-License-Identifier: MIT
// Swimming: the rules (CESwim), and the character movement's side of them. The surface over the character is found at the
// start of every move, replayed ones too (ACECharacter::UpdateWaterForMove: a lookup in the cells round it, and one line
// trace when well under), and holds for that move.
#include "CESwimming.h"
#include "CECharacter.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PhysicsVolume.h"

bool CESwim::StaysUp(uint32 RaceFlags, bool bFlies, bool bPlayer)
{
	return bPlayer || bFlies || (RaceFlags & RaceSwims) != 0;
}

float CESwim::FloatImmersion(uint32 RaceFlags, bool bPersonSized)
{
	return !bPersonSized && (RaceFlags & RaceSwims) ? CreatureFloat : PersonFloat;
}

float CESwim::Immersion(double Surface, double Feet, double Height)
{
	return Height > 0.0 ? float(FMath::Clamp((Surface - Feet) / Height, 0.0, 1.0)) : 0.f;
}

bool CESwim::IsDeepEnough(bool bWasSwimming, float Depth)
{
	return Depth > (bWasSwimming ? LeaveImmersion : EnterImmersion);
}

bool CESwim::IsHeld(bool bStaysUp, bool bSwimming, bool bRisingInAir, float Depth)
{
	return bStaysUp && !bRisingInAir && IsDeepEnough(bSwimming, Depth);
}

EMovementMode CESwim::ModeFor(bool bHeld, EMovementMode Now)
{
	if (bHeld && (Now == MOVE_Walking || Now == MOVE_NavWalking || Now == MOVE_Falling)) return MOVE_Swimming;
	return !bHeld && Now == MOVE_Swimming ? MOVE_Falling : Now;
}

double CESwim::FloatingFeet(double Surface, double Height, float Fraction)
{
	return Surface - Height * Fraction;
}

double CESwim::LimitRise(double SpeedUp, double Feet, double Floating, double DeltaSeconds)
{
	if (SpeedUp <= 0.0 || DeltaSeconds <= 0.0) return SpeedUp;
	return FMath::Min(SpeedUp, FMath::Max(0.0, Floating - Feet) / DeltaSeconds);
}

double CESwim::SettleSpeed(double Feet, double Floating)
{
	return FMath::Clamp((Floating - Feet) * 3.0, -100.0, 100.0);
}

bool CESwim::CanClimbTo(double Ledge, double Feet, double Surface, double StepHeight)
{
	return Ledge - Feet > StepHeight && Ledge - Surface <= MaxClimbAboveWater;
}

bool CESwim::IsPushedAt(const FVector& Push, const FVector& Into, bool bAsking)
{
	return (Push | Into) >= (bAsking ? ClimbAskFacing : ClimbFacing);
}

bool CESwim::IsShallowLedge(double Ledge, double Surface, double Height, bool bAsking)
{
	return !IsDeepEnough(false, Immersion(Surface, Ledge - (bAsking ? ClimbAskShallower : 0.0), Height));
}

double CESwim::ClimbSpeed(double Rise, double Gravity)
{
	return FMath::Sqrt(2.0 * FMath::Max(Gravity, 0.0) * (FMath::Max(Rise, 0.0) + ClimbClearance));
}

bool CESwim::FClimb::Step(const FVector& Feet, double Gravity, float DeltaSeconds, FVector& Velocity)
{
	const double Ahead = To - (Into | Feet), Up = Ledge - Feet.Z;
	Left -= DeltaSeconds;
	// (Far from it: moved elsewhere meanwhile.)
	if (!bOn || Left <= 0.f || Ahead <= 0.0 || Ahead > 250.0 || Up > 400.0 || Up < -100.0)
	{
		bOn = false;
		return false;
	}
	bOver = -Up >= (bOver ? -2.0 : ClimbOver);
	if (!bOver) Velocity = FVector(0.0, 0.0, ClimbSpeed(Up, Gravity));
	else
	{
		// No slower upward than keeps the feet over the ledge until it's across.
		const double Seconds = FMath::Max(Ahead / ClimbAcross, 0.001);
		const double Least = FMath::Min((0.5 * ClimbOver + Up) / Seconds + 0.5 * Gravity * Seconds, ClimbSpeed(0.0, Gravity));
		Velocity = Into * ClimbAcross + FVector(0.0, 0.0, FMath::Max(Velocity.Z, Least));
	}
	return true;
}

double CESwim::EyeJump(double Moved, double Expected)
{
	const double Jump = Moved - Expected;
	return FMath::Abs(Jump) > 3.0 && FMath::Abs(Jump) < 80.0 ? Jump : 0.0;
}

double CESwim::EyeLift(double Surface, double Eye, double Feet, double Floating)
{
	return FMath::Max(0.0, Surface + EyeAboveWater - Eye) * (1.0 - FMath::SmoothStep(10.0, 40.0, Floating - Feet));
}

FName CESwim::StartEvent(TFunctionRef<bool(FName Event)> Knows)
{
	static const FName Person(TEXT("g_SwimStart_MT")), Creature(TEXT("SwimStart"));
	return Knows(Person) ? Person : Knows(Creature) ? Creature : NAME_None;
}

bool CESwim::IsSwimState(const FString& ActiveStates)
{
	return ActiveStates.Contains(TEXT("swim"), ESearchCase::IgnoreCase);
}

double UCECharacterMovement::FeetZ() const
{
	return UpdatedComponent->GetComponentLocation().Z - CharacterOwner->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
}

double UCECharacterMovement::BodyHeight() const
{
	return 2.0 * CharacterOwner->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
}

float UCECharacterMovement::ImmersionDepth() const
{
	// Where the body is now, not where the move began.
	if (!WaterSurfaceZ.IsSet() || !UpdatedComponent || !CharacterOwner) return WaterImmersion;
	return CESwim::Immersion(WaterSurfaceZ.GetValue(), FeetZ(), BodyHeight());
}

void UCECharacterMovement::SetFloatImmersion(float Fraction)
{
	FloatImmersion = FMath::Clamp(Fraction, 0.1f, 1.f);
	Buoyancy = 1.f / FloatImmersion; // weightless exactly at the floating height
}

void UCECharacterMovement::HoldAtSurface(float DeltaTime)
{
	// (Not a simulated proxy: its velocity is the host's.)
	if (!WaterSurfaceZ.IsSet() || !CharacterOwner || !UpdatedComponent || DeltaTime <= 0.f || CharacterOwner->GetLocalRole() == ROLE_SimulatedProxy) return;
	const double Feet = FeetZ();
	const double Floating = CESwim::FloatingFeet(WaterSurfaceZ.GetValue(), BodyHeight(), FloatImmersion);
	const float Depth = ImmersionDepth();
	// PhysSwimming adds this after CalcVelocity (which this runs at the end of): the rise it's held to counts it.
	const double Lift = GetGravityZ() * DeltaTime * (1.0 - Buoyancy * Depth);
	double Up = Velocity.Z + Lift;
	// Someone the AI moves steers only along the surface: up to it and held there (braking would hang them under it).
	if (!CharacterOwner->IsPlayerControlled() && Depth < 1.f) Up = CESwim::SettleSpeed(Feet, Floating);
	Velocity.Z = CESwim::LimitRise(Up, Feet, Floating, DeltaTime) - Lift;
}

void UCECharacterMovement::HandleSwimmingWallHit(const FHitResult& Hit, float DeltaTime)
{
	Super::HandleSwimmingWallHit(Hit, DeltaTime);
	// (Players ask for it: UpdateCharacterStateBeforeMovement.)
	CESwim::FClimb Found;
	FVector Back;
	if (CharacterOwner && !CharacterOwner->IsPlayerControlled() && Hit.ImpactNormal.Z <= 0.5 && FindClimb(CESwim::ClimbAskReach, Found, Back)) bClimbWanted = true;
}

bool UCECharacterMovement::FindClimb(double Reach, CESwim::FClimb& Out, FVector& OutBack) const
{
	if (!IsSwimming() || !WaterSurfaceZ.IsSet() || !CharacterOwner || !UpdatedComponent) return false;
	// At the surface, pushing at something; a player asks for the climb (Space, or looking up at it). Not only at the
	// floating height: a low dock's underside holds the body well below that.
	const FVector Push = Acceleration.GetSafeNormal2D();
	if (Push.IsZero() || ImmersionDepth() >= 1.f) return false;
	if (CharacterOwner->IsPlayerControlled() && Acceleration.Z < 0.1 * GetMaxAcceleration()) return false;
	// Straight ahead, then to either side: a post at a dock's edge isn't climbed, what's beside it may be.
	for (const double Turn : { 0.0, 25.0, -25.0, 50.0, -50.0 })
	{
		const FVector Toward = Push.RotateAngleAxis(Turn, FVector::UpVector);
		if (FindClimbToward(Push, Toward, false, Reach, Out, OutBack) || FindClimbToward(Push, Toward, true, Reach, Out, OutBack)) return true;
	}
	return false;
}

bool UCECharacterMovement::FindClimbToward(const FVector& Push, const FVector& Toward, bool bThin, double Reach, CESwim::FClimb& Out, FVector& OutBack) const
{
	const UCapsuleComponent* Capsule = CharacterOwner->GetCapsuleComponent();
	const double Radius = Capsule->GetScaledCapsuleRadius(), Half = Capsule->GetScaledCapsuleHalfHeight();
	const double Surface = WaterSurfaceZ.GetValue(), Feet = FeetZ();
	const FVector At = UpdatedComponent->GetComponentLocation();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEClimbOut), false, CharacterOwner);
	FCollisionResponseParams Responses;
	InitCollisionParams(Params, Responses);
	Responses.CollisionResponse.SetResponse(ECC_Pawn, ECR_Ignore); // (nobody climbs onto somebody)
	const ECollisionChannel Channel = UpdatedComponent->GetCollisionObjectType();
	auto Sweep = [&](FHitResult& Hit, const FVector& From, const FVector& To, const FCollisionShape& Shape)
	{
		return GetWorld()->SweepSingleByChannel(Hit, From, To, FQuat::Identity, Channel, Shape, Params, Responses);
	};
	const FCollisionShape Body = FCollisionShape::MakeCapsule(Radius * 0.9, Half * 0.98);
	// The wall it pushes at, within reach, and how far off that is from the body's middle.
	FHitResult Wall, Block, Top;
	double Thick = Radius * 0.9;
	if (!bThin)
	{
		if (!Sweep(Wall, At, At + Toward * (Radius * 0.1 + Reach), Body)) return false;
	}
	else
	{
		// Or the edge of something thin above the water (a dock's boards): the body's round top meets that from below, or
		// goes under it. Felt for with a pole as high as a ledge may be.
		Thick = FMath::Min(10.0, Radius * 0.5);
		const double Low = Surface - 10.0 - Thick, High = Surface + CESwim::MaxClimbAboveWater + Thick;
		const FVector From(At.X, At.Y, 0.5 * (Low + High));
		if (!Sweep(Wall, From, From + Toward * (Radius - Thick + Reach), FCollisionShape::MakeCapsule(Thick, 0.5 * (High - Low)))) return false;
	}
	if (Wall.bStartPenetrating || FMath::Abs(Wall.ImpactNormal.Z) > 0.5 || Cast<APawn>(Wall.GetActor()) || !CanStepUp(Wall)) return false;
	const FVector Into = -FVector(Wall.ImpactNormal.X, Wall.ImpactNormal.Y, 0.0).GetSafeNormal();
	if (Into.IsZero() || !CESwim::IsPushedAt(Push, Into, Reach <= CESwim::ClimbAskReach) || (Toward | Into) < 0.3) return false;
	const double Away = Thick + Wall.Distance * (Toward | Into);
	// Out from under its edge first, if it's partly under; then up beside it, and across onto its top: room all the way.
	OutBack = -Into * FMath::Max(0.0, Radius + 1.0 - Away);
	const FVector Beside = At + OutBack;
	if (!OutBack.IsZero() && Sweep(Block, At, Beside, Body)) return false;
	const double Highest = Surface + CESwim::MaxClimbAboveWater + CESwim::ClimbClearance;
	for (const double Past : { 20.0, 35.0 }) // (further on, if that meets a gap between boards)
	{
		const FVector Over = Beside + Into * (FMath::Max(Away, Radius + 1.0) + Past);
		if (!Sweep(Top, FVector(Over.X, Over.Y, Highest + Half), FVector(Over.X, Over.Y, Feet + Half), Body)
			|| Top.bStartPenetrating || Cast<APawn>(Top.GetActor()) || !IsWalkable(Top)) continue;
		const double Ledge = Top.ImpactPoint.Z;
		if (!CESwim::CanClimbTo(Ledge, Feet, Surface, MaxStepHeight) || !CESwim::IsShallowLedge(Ledge, Surface, 2.0 * Half, Reach <= CESwim::ClimbAskReach)) continue;
		if (Sweep(Block, Beside, FVector(Beside.X, Beside.Y, Ledge + CESwim::ClimbClearance + Half), Body)) continue;
		const double Across = Ledge + CESwim::ClimbOver + Half;
		if (Sweep(Block, FVector(Beside.X, Beside.Y, Across), FVector(Over.X, Over.Y, Across), Body)) continue;
		Out = CESwim::FClimb();
		Out.bOn = true;
		Out.Into = Into;
		Out.Ledge = Ledge;
		Out.To = Into | Over;
		Out.Left = CESwim::ClimbSeconds;
		return true;
	}
	return false;
}

void UCECharacterMovement::UpdateCharacterStateBeforeMovement(float DeltaSeconds)
{
	Super::UpdateCharacterStateBeforeMovement(DeltaSeconds);
	ACECharacter* Body = Cast<ACECharacter>(CharacterOwner);
	// (A simulated proxy's mode is the host's.)
	if (!Body || Body->GetLocalRole() == ROLE_SimulatedProxy) return;
	Body->UpdateWaterForMove();
	const bool bClimb = bClimbWanted;
	bClimbWanted = false;
	const bool bWasOn = Climb.bOn;
	// (Landed, knocked down, or corrected to swimming: over.)
	if (!IsFalling()) Climb.bOn = false;
	CESwim::FClimb Found;
	FVector Back;
	if (bClimb && FindClimb(CESwim::ClimbReach, Found, Back))
	{
		if (!Back.IsZero())
		{
			FHitResult Hit;
			SafeMoveUpdatedComponent(Back, UpdatedComponent->GetComponentQuat(), true, Hit);
		}
		Climb = Found;
		SetMovementMode(MOVE_Falling);
		if (!Body->bClientUpdating) UE_LOG(LogCEWorld, Log, TEXT("%s climbs out: a ledge %.0f cm over the water, %.0f over the feet"), *Body->GetName(), Climb.Ledge - WaterSurfaceZ.Get(0.0), Climb.Ledge - FeetZ());
	}
	if (Climb.bOn)
	{
		const FVector At = UpdatedComponent->GetComponentLocation();
		Climb.Step(FVector(At.X, At.Y, FeetZ()), -GetGravityZ(), DeltaSeconds, Velocity);
	}
	if (bWasOn && !Climb.bOn && !Body->bClientUpdating)
	{
		UE_LOG(LogCEWorld, Log, TEXT("%s ends its climb: feet %.0f cm over the ledge, movement mode %d, %.2f s left"), *Body->GetName(), FeetZ() - Climb.Ledge, int32(MovementMode.GetValue()), Climb.Left);
	}
	// A player's own machine decides to climb, and the next move starts with it and says so in its flags. (Left to each
	// machine, the host met the wall a move sooner or later than the client, or not at all, and one climbed alone.)
	if (!bClimb && Body->IsPlayerControlled() && Body->IsLocallyControlled() && !Body->bClientUpdating)
	{
		bClimbWanted = FindClimb(CESwim::ClimbAskReach, Found, Back);
	}
	if (Body->HasAuthority() && Body->IsPlayerControlled() && !Body->IsLocallyControlled()) Body->CountSprint(DeltaSeconds);
}

bool UCECharacterMovement::HandlePendingLaunch()
{
	const bool bSwam = IsSwimming();
	const double Up = Velocity.Z;
	if (!Super::HandlePendingLaunch()) return false;
	Climb.bOn = false;
	// (Unreal's always falls; a move spent falling showed as the swimming stopping and starting again.)
	if (bSwam && Velocity.Z <= Up + 50.0) SetMovementMode(MOVE_Swimming);
	return true;
}

bool ACECharacter::FindWaterOver(const FVector& Point, double& OutSurface, const FWaterType*& OutType) const
{
	// In the place it's in: the host holds several at once (friends elsewhere), each in its own slot.
	const int32 Slot = CEWorld::AreaSlotAt(Point);
	const ACEExteriorActor* World = Exterior.Get();
	if (!World || World->GetAreaSlot() != Slot)
	{
		World = nullptr;
		for (TActorIterator<ACEExteriorActor> It(GetWorld()); It && !World; ++It) if (It->GetAreaSlot() == Slot) World = *It;
		Exterior = World;
	}
	if (World) return World->FindWaterAt(Point, OutSurface, OutType);
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->GetAreaSlot() == Slot && It->FindWaterAt(Point, OutSurface, OutType)) return true;
	}
	return false;
}

void ACECharacter::FindWaterNow()
{
	UCECharacterMovement* Move = CastChecked<UCECharacterMovement>(GetCharacterMovement());
	WaterContactSpell = FFormKey();
	Move->WaterSurfaceZ = bNoClip ? TOptional<double>() : WaterSurface(&WaterContactSpell);
	Move->WaterImmersion = 0.f; // (what ImmersionDepth says with no water)
	Move->WaterImmersion = Move->ImmersionDepth();
	WaterFoundFrame = GFrameCounter;
}

void ACECharacter::UpdateWaterForMove()
{
	FindWaterNow();
	if (IsNpc() && !RaceStaysUp.IsSet() && CastChecked<UCECharacterMovement>(GetCharacterMovement())->WaterImmersion > 0.f) ReadRaceInWater();
	HoldByWater();
}

void ACECharacter::HoldByWater()
{
	UCECharacterMovement* Move = CastChecked<UCECharacterMovement>(GetCharacterMovement());
	const bool bRising = Move->IsFalling() && (Move->Velocity.Z > 0.0 || Move->IsClimbing()); // (a climb that grazed something is still one)
	const bool bHeld = CESwim::IsHeld(StaysUpInWater(), Move->IsSwimming(), bRising, Move->WaterImmersion);
	SetInWaterVolume(bHeld);
	// (The volume sets the mode only as it changes.)
	const EMovementMode Mode = CESwim::ModeFor(bHeld, Move->MovementMode.GetValue());
	if (Mode != Move->MovementMode) Move->SetMovementMode(Mode);
}

void ACECharacter::SetInWaterVolume(bool bIn)
{
	UCapsuleComponent* Capsule = GetCapsuleComponent();
	const bool bWasIn = WaterVolume && Capsule->GetPhysicsVolume() == WaterVolume;
	if (bIn == bWasIn) return;
	if (bIn && !WaterVolume)
	{
		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		WaterVolume = GetWorld()->SpawnActor<APhysicsVolume>(Params);
		if (!WaterVolume) return;
		WaterVolume->bWaterVolume = true;
		WaterVolume->FluidFriction = 0.3f;
		WaterVolume->TerminalVelocity = 400.f;
		WaterVolume->SetReplicates(false);
	}
	const UCECharacterMovement* Move = CastChecked<UCECharacterMovement>(GetCharacterMovement());
	if (!bClientUpdating) // (a replay goes over the same ground)
	{
		UE_LOG(LogCEWorld, Log, TEXT("%s %s the water at %s (immersion %.2f%s)"), *GetName(), bIn ? TEXT("enters") : TEXT("leaves"),
			*GetActorLocation().ToCompactString(), Move->WaterImmersion, Move->WaterSurfaceZ.IsSet() ? *FString::Printf(TEXT(", surface %.0f"), Move->WaterSurfaceZ.GetValue()) : TEXT(""));
	}
	// The movement component follows overlapping volumes by default; we decide instead.
	Capsule->SetShouldUpdatePhysicsVolume(false);
	Capsule->SetPhysicsVolume(bIn ? WaterVolume.Get() : GetWorld()->GetDefaultPhysicsVolume(), true);
}

FVector ACECharacter::OnWaterBed(const FVector& Point) const
{
	double Surface = 0.0;
	const FWaterType* Type = nullptr;
	if (!FindWaterOver(Point, Surface, Type)) return Point;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWaterBed), false, this);
	FHitResult Bed;
	return GetWorld()->LineTraceSingleByObjectType(Bed, Point + FVector(0.0, 0.0, 20.0), Point - FVector(0.0, 0.0, 10000.0), FCollisionObjectQueryParams(ECC_WorldStatic), Params)
		? Bed.ImpactPoint : Point;
}

bool ACECharacter::IsClearSwimTo(const FVector& Feet) const
{
	const UCECharacterMovement* Move = Cast<UCECharacterMovement>(GetCharacterMovement());
	if (!Move || !StaysUpInWater()) return false;
	double Surface = 0.0;
	const FWaterType* Type = nullptr;
	if (Move->WaterSurfaceZ.IsSet() && Move->IsSwimming()) Surface = Move->WaterSurfaceZ.GetValue();
	else if (!FindWaterOver(Feet, Surface, Type) || CESwim::Immersion(Surface, Feet.Z, 2.0 * GetCapsuleComponent()->GetScaledCapsuleHalfHeight()) < CESwim::EnterImmersion) return false;
	// Just over the water, from here to there.
	const FVector Here = GetActorLocation();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CESwimAcross), false, this);
	FHitResult Hit;
	return !GetWorld()->SweepSingleByObjectType(Hit, FVector(Here.X, Here.Y, FMath::Max(Here.Z, Surface + 30.0)), FVector(Feet.X, Feet.Y, FMath::Max(Feet.Z, Surface) + 30.0),
		FQuat::Identity, FCollisionObjectQueryParams(ECC_WorldStatic), FCollisionShape::MakeSphere(20.f), Params);
}

bool ACECharacter::StaysUpInWater() const
{
	// (Not known yet: on its feet, rather than a super mutant bobbing up until its body is there.)
	return !IsNpc() || RaceStaysUp.Get(false);
}

void ACECharacter::ReadRaceInWater()
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Data || !Appearance.IsSet()) return;
	// In power armour, the frame's race: too heavy to swim, as its record says.
	FRecordData Race;
	uint32 RaceFlags = CESwim::RaceSwims; // (unreadable: as people)
	bool bRaceFlies = false;
	if (Data->GetDatabase().Read(CEWorld::BodyRaceOf(*Data, Appearance), Race, Error))
	{
		Race.Read(CEData::MakeTag("DATA"), 32, RaceFlags);
		bRaceFlies = !Race.GetFormKey(CEData::MakeTag("FLMV")).IsNull();
	}
	SetRaceInWater(RaceFlags, bRaceFlies);
}

void ACECharacter::SetRaceInWater(uint32 RaceFlags, bool bRaceFlies)
{
	const bool bPersonSized = FMath::IsNearlyEqual(GetCapsuleComponent()->GetUnscaledCapsuleHalfHeight(), GetDefault<ACECharacter>()->GetCapsuleComponent()->GetUnscaledCapsuleHalfHeight(), 0.5f);
	RaceStaysUp = CESwim::StaysUp(RaceFlags, bRaceFlies, !IsNpc());
	if (UCECharacterMovement* Move = Cast<UCECharacterMovement>(GetCharacterMovement())) Move->SetFloatImmersion(CESwim::FloatImmersion(RaceFlags, bPersonSized || !IsNpc()));
	if (IsNpc()) UE_LOG(LogCEWorld, Verbose, TEXT("Body %s: %s in deep water (race flags %08X)"), *GetName(), RaceStaysUp.GetValue() ? TEXT("swims") : TEXT("walks the bed"), RaceFlags);
}
