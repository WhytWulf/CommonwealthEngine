// SPDX-License-Identifier: MIT
#include "CEGrab.h"

#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "PhysicsEngine/PhysicsHandleComponent.h"

namespace
{
	TAutoConsoleVariable<float> CVarGrabStrengthBase(TEXT("ce.Grab.StrengthBase"), 0.5f,
		TEXT("Holding E: how Strength scales what's lifted and dragged, Base + Per * Strength (1 at Strength 5)."));
	TAutoConsoleVariable<float> CVarGrabStrengthPer(TEXT("ce.Grab.StrengthPer"), 0.1f, TEXT("See ce.Grab.StrengthBase."));
	TAutoConsoleVariable<float> CVarGrabMaxDragKg(TEXT("ce.Grab.MaxDragKg"), 150.f,
		TEXT("Holding E: the heaviest (kg) an average arm (Strength 5) drags along the ground; lighter than fZKeyMaxForce / g is lifted."));
	TAutoConsoleVariable<float> CVarGrabBreakGap(TEXT("ce.Grab.BreakGap"), 100.f,
		TEXT("Holding E: let go when the held object is this far (cm) from where it's held (stuck, pushed away)."));
	TAutoConsoleVariable<float> CVarGrabReleaseSpeed(TEXT("ce.Grab.ReleaseSpeed"), 450.f,
		TEXT("Holding E: the fastest (cm/s) something let go keeps moving (no flinging it across the map)."));
	TAutoConsoleVariable<float> CVarGrabStiffness(TEXT("ce.Grab.Stiffness"), 900.f, TEXT("Holding E: the hold's pull on a lifted object (physics handle)."));
	TAutoConsoleVariable<float> CVarGrabDragStiffness(TEXT("ce.Grab.DragStiffness"), 250.f, TEXT("Holding E: the hold's pull on a dragged one."));

	/** The game's Strength actor value. */
	const FFormKey StrengthValue(FName(TEXT("Fallout4.esm")), 0x2C2);

	/** A ragdolled body (any machine): dead, its body loose (the host's simulates; a friend's follows). */
	bool IsBody(const AActor* Actor)
	{
		const ACECharacter* Who = Cast<ACECharacter>(Actor);
		return Who && Who->IsDead();
	}
}

namespace CEGrab
{
	float StrengthScale(float Strength, const FSettings& S)
	{
		return FMath::Max(0.1f, S.StrengthBase + S.StrengthPer * FMath::Max(0.f, Strength));
	}

	float LiftKg(float Strength, const FSettings& S)
	{
		return S.MaxForce / 9.81f * StrengthScale(Strength, S);
	}

	float DragKg(float Strength, const FSettings& S)
	{
		return FMath::Max(LiftKg(Strength, S), S.MaxDragKg * StrengthScale(Strength, S));
	}

	EHold HoldFor(float MassKg, float Strength, const FSettings& S)
	{
		if (!(MassKg > 0.f)) return EHold::None;
		if (MassKg <= LiftKg(Strength, S)) return EHold::Lift;
		if (MassKg <= DragKg(Strength, S)) return EHold::Drag;
		return EHold::None;
	}

	float HoldDistance(float PickedUpAtCm, const FSettings& S)
	{
		return FMath::Clamp(PickedUpAtCm, S.MinDistance, FMath::Max(S.MinDistance, S.MaxDistance));
	}

	FVector HoldTarget(const FVector& Eyes, const FVector& View, float Distance, EHold Mode, double StartZ, const FSettings& S)
	{
		FVector Target = Eyes + View.GetSafeNormal() * Distance;
		if (Mode == EHold::Drag) Target.Z = FMath::Min(Target.Z, StartZ + S.DragRise);
		return Target;
	}

	bool ShouldLetGo(float Gap, float EyesDistance, float StuckFor, const FSettings& S)
	{
		return EyesDistance > S.BreakReach || (Gap > S.BreakGap && StuckFor >= S.StuckSeconds);
	}
}

UCEGrabComponent::UCEGrabComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = false;
	PrimaryComponentTick.TickGroup = TG_PrePhysics;
	SetIsReplicatedByDefault(true); // (for the owner's requests)
}

CEGrab::FSettings UCEGrabComponent::ReadSettings() const
{
	CEGrab::FSettings S;
	if (const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
	{
		S.MaxForce = Scripts->GetGameSettingFloat(TEXT("fZKeyMaxForce"), S.MaxForce);
	}
	S.StrengthBase = CVarGrabStrengthBase.GetValueOnGameThread();
	S.StrengthPer = CVarGrabStrengthPer.GetValueOnGameThread();
	S.MaxDragKg = CVarGrabMaxDragKg.GetValueOnGameThread();
	S.BreakGap = CVarGrabBreakGap.GetValueOnGameThread();
	return S;
}

bool UCEGrabComponent::FindGrabbable(const AActor* Viewer, const FVector& Start, const FVector& Direction, FHitResult& OutHit)
{
	UWorld* World = Viewer ? Viewer->GetWorld() : nullptr;
	if (!World) return false;
	// The game's activation reach.
	constexpr float Reach = 180.f * 1.4286f;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEGrab), true, Viewer);
	if (!World->LineTraceSingleByChannel(OutHit, Start, Start + Direction.GetSafeNormal() * Reach, ECC_Visibility, Params)) return false;
	UPrimitiveComponent* Component = OutHit.GetComponent();
	const AActor* Owner = OutHit.GetActor();
	if (!Component) return false;
	if (IsBody(Owner)) return true;
	// Not the living (they're talked to), nor anything fixed in place.
	if (Cast<ACECharacter>(Owner)) return false;
	if (Component->IsSimulatingPhysics(OutHit.BoneName)) return true;
	// A friend's loose clutter doesn't simulate (the host's does): it's loose all the same.
	if (const ACECellActor* Cell = Cast<ACECellActor>(Owner))
	{
		const FFormKey Reference = Cell->ReferenceAt(OutHit);
		return !Reference.IsNull() && Cell->FindLooseBody(Reference) == Component;
	}
	return false;
}

void UCEGrabComponent::RequestGrab(const FVector& Start, const FVector& Direction)
{
	ServerGrab(Start, Direction); // (on the host, straight away)
}

void UCEGrabComponent::RequestRelease()
{
	ServerRelease();
}

void UCEGrabComponent::ServerGrab_Implementation(FVector_NetQuantize Start, FVector_NetQuantizeNormal Direction)
{
	// Don't trust a start far from the holder's body (as activation doesn't).
	if (!GetOwner() || FVector::Dist(Start, GetOwner()->GetActorLocation()) > 300.f) return;
	BeginGrab(Start, Direction);
}

void UCEGrabComponent::ServerRelease_Implementation()
{
	EndGrab(TEXT("let go"));
}

bool UCEGrabComponent::GetView(FVector& OutEyes, FRotator& OutRotation) const
{
	const APawn* Pawn = Cast<APawn>(GetOwner());
	if (!Pawn) return false;
	if (const APlayerController* PC = Cast<APlayerController>(Pawn->GetController()); PC && PC->IsLocalController())
	{
		PC->GetPlayerViewPoint(OutEyes, OutRotation);
		return true;
	}
	FRotator Unused;
	Pawn->GetActorEyesViewPoint(OutEyes, Unused);
	OutRotation = Pawn->GetController() ? Pawn->GetController()->GetControlRotation() : Pawn->GetActorRotation();
	return true;
}

bool UCEGrabComponent::BeginGrab(const FVector& Start, const FVector& Direction)
{
	if (!GetOwner() || !GetOwner()->HasAuthority()) return false;
	if (Held.IsValid()) EndGrab(TEXT("picking up another"));
	FHitResult Hit;
	if (!FindGrabbable(GetOwner(), Start, Direction, Hit)) return false;
	UPrimitiveComponent* Target = Hit.GetComponent();
	FName Bone = Hit.BoneName;
	// A body: by the nearest of its bones (the ray may have met its capsule).
	if (ACECharacter* Body = Cast<ACECharacter>(Hit.GetActor()))
	{
		USkeletalMeshComponent* Mesh = Body->GetMesh();
		if (!Mesh || !Mesh->IsSimulatingPhysics()) return false; // (not ragdolled: lying still in a pose)
		Target = Mesh;
		if (Bone.IsNone() || Hit.GetComponent() != Mesh) Bone = Mesh->FindClosestBone(Hit.ImpactPoint, nullptr, 0.f, true);
	}
	if (!Target || !Target->IsSimulatingPhysics(Bone))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Grab: %s isn't loose here"), *GetNameSafe(Target));
		return false;
	}
	Settings = ReadSettings();
	const ACECharacter* Holder = Cast<ACECharacter>(GetOwner());
	const float Strength = Holder ? Holder->CombatValue(StrengthValue) : 5.f;
	const float Mass = Target->GetMass();
	Mode = CEGrab::HoldFor(Mass, Strength, Settings);
	const FString What = Cast<ACECellActor>(Hit.GetActor()) ? Cast<ACECellActor>(Hit.GetActor())->ReferenceAt(Hit).ToString() : GetNameSafe(Hit.GetActor());
	if (Mode == CEGrab::EHold::None)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Grab: %s (%.1f kg) is too heavy at Strength %.0f (lifts %.0f kg, drags %.0f kg)"), *What, Mass, Strength,
			CEGrab::LiftKg(Strength, Settings), CEGrab::DragKg(Strength, Settings));
		return false;
	}
	if (!Handle)
	{
		Handle = NewObject<UPhysicsHandleComponent>(GetOwner(), TEXT("GrabHandle"));
		Handle->RegisterComponent();
	}
	const bool bLift = Mode == CEGrab::EHold::Lift;
	Handle->SetLinearStiffness(bLift ? CVarGrabStiffness.GetValueOnGameThread() : CVarGrabDragStiffness.GetValueOnGameThread());
	Handle->SetLinearDamping(bLift ? 200.f : 120.f);
	Handle->SetAngularStiffness(1500.f);
	Handle->SetAngularDamping(500.f);
	Handle->SetInterpolationSpeed(bLift ? 50.f : 20.f);
	FVector Eyes;
	FRotator View;
	if (!GetView(Eyes, View)) return false;
	Target->WakeAllRigidBodies();
	const FTransform Frame = Bone.IsNone() ? Target->GetComponentTransform() : Target->GetSocketTransform(Bone);
	LocalPoint = Frame.InverseTransformPosition(Hit.ImpactPoint);
	Distance = CEGrab::HoldDistance(FVector::Dist(Eyes, Hit.ImpactPoint), Settings);
	StartZ = Hit.ImpactPoint.Z;
	StartRotation = Frame.GetRotation();
	StartYaw = View.Yaw;
	StuckFor = 0.f;
	if (bLift) Handle->GrabComponentAtLocationWithRotation(Target, Bone, Hit.ImpactPoint, Frame.Rotator());
	else Handle->GrabComponentAtLocation(Target, Bone, Hit.ImpactPoint); // (free to swing as it's dragged)
	// It doesn't shove its holder about (the game's held objects pass through the player).
	OldPawnResponse = Target->GetCollisionResponseToChannel(ECC_Pawn);
	Target->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
	Held = Target;
	HeldBone = Bone;
	SetComponentTickEnabled(true);
	UE_LOG(LogCommonwealth, Log, TEXT("Grab: %s %s (%.1f kg at Strength %.0f: lifts %.0f kg, drags %.0f kg), held %.0f cm out, from %s"), bLift ? TEXT("picked up") : TEXT("dragging"),
		*What, Mass, Strength, CEGrab::LiftKg(Strength, Settings), CEGrab::DragKg(Strength, Settings), Distance, *Target->GetComponentLocation().ToString());
	// TODO(theft): moving someone else's belongings doesn't count as stealing yet.
	return true;
}

void UCEGrabComponent::EndGrab(const TCHAR* Why)
{
	UPrimitiveComponent* Target = Held.Get();
	if (Handle && Handle->GetGrabbedComponent()) Handle->ReleaseComponent();
	if (Target)
	{
		Target->SetCollisionResponseToChannel(ECC_Pawn, OldPawnResponse);
		// Not flung: what's let go keeps no more than a gentle speed.
		const float MaxSpeed = CVarGrabReleaseSpeed.GetValueOnGameThread();
		const FVector Velocity = Target->GetPhysicsLinearVelocity(HeldBone);
		if (Velocity.Size() > MaxSpeed) Target->SetPhysicsLinearVelocity(Velocity.GetClampedToMaxSize(MaxSpeed), false, HeldBone);
		UE_LOG(LogCommonwealth, Log, TEXT("Grab: let go of %s (%s) at %s"), *GetNameSafe(Target->GetOwner()), Why, *Target->GetComponentLocation().ToString());
	}
	Held.Reset();
	HeldBone = NAME_None;
	Mode = CEGrab::EHold::None;
	SetComponentTickEnabled(false);
}

void UCEGrabComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	UPrimitiveComponent* Target = Held.Get();
	if (!Target || !Handle || Handle->GetGrabbedComponent() != Target || !Target->IsSimulatingPhysics(HeldBone))
	{
		EndGrab(TEXT("gone"));
		return;
	}
	const ACECharacter* Holder = Cast<ACECharacter>(GetOwner());
	if (Holder && Holder->IsDead())
	{
		EndGrab(TEXT("holder died"));
		return;
	}
	FVector Eyes;
	FRotator View;
	if (!GetView(Eyes, View)) return;
	const FVector Goal = CEGrab::HoldTarget(Eyes, View.Vector(), Distance, Mode, StartZ, Settings);
	const FTransform Frame = HeldBone.IsNone() ? Target->GetComponentTransform() : Target->GetSocketTransform(HeldBone);
	const FVector Point = Frame.TransformPosition(LocalPoint);
	const float Gap = FVector::Dist(Point, Goal);
	StuckFor = Gap > Settings.BreakGap ? StuckFor + DeltaTime : 0.f;
	if (CEGrab::ShouldLetGo(Gap, FVector::Dist(Point, Eyes), StuckFor, Settings))
	{
		EndGrab(TEXT("pulled away"));
		return;
	}
	// Lifted: it turns with the holder (as picked up, relative to where they face).
	const FQuat Turn = FQuat(FVector::UpVector, FMath::DegreesToRadians(FRotator::NormalizeAxis(View.Yaw - StartYaw))) * StartRotation;
	Handle->SetTargetLocationAndRotation(Goal, Turn.Rotator());
}

void UCEGrabComponent::EndPlay(const EEndPlayReason::Type Reason)
{
	if (Held.IsValid()) EndGrab(TEXT("ended"));
	Super::EndPlay(Reason);
}
