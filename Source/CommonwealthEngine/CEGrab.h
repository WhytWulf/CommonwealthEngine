// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Engine/EngineTypes.h"
#include "Engine/NetSerialization.h"
#include "CEGrab.generated.h"

class UPhysicsHandleComponent;
class UPrimitiveComponent;

/**
 * Holding E on something loose (the game's "Z-key" grab): picked up and carried in front of the view, or dragged along
 * the ground when it's too heavy to lift, by how heavy it is for the holder's Strength. Pure rules here; the component
 * below does it.
 */
namespace CEGrab
{
	enum class EHold : uint8 { None, Lift, Drag };

	struct FSettings
	{
		/** The game's fZKeyMaxForce: the hold's pull; MaxForce / g kg is what an average (Strength 5) arm lifts. */
		float MaxForce = 175.f;
		/** The heaviest (kg) an average arm drags at all (ce.Grab.MaxDragKg). */
		float MaxDragKg = 150.f;
		/** How Strength scales both: StrengthBase + StrengthPer * Strength (1 at Strength 5 by default). */
		float StrengthBase = 0.5f;
		float StrengthPer = 0.1f;
		/** Held this far (cm) in front of the eyes: where it was picked up, within these. */
		float MinDistance = 60.f;
		float MaxDistance = 180.f;
		/** Let go when the held point stays this far (cm) from where it's held for StuckSeconds (stuck behind something,
		 *  pushed off; a quick flick of the view it catches up with). */
		float BreakGap = 100.f;
		float StuckSeconds = 0.5f;
		/** ... or this far (cm) from the eyes. */
		float BreakReach = 320.f;
		/** Dragged: held no higher than this (cm) over where it was picked up (it slides along the ground). */
		float DragRise = 15.f;
	};

	/** How much Strength (an actor value) scales the hold. Never below a little. */
	COMMONWEALTHENGINE_API float StrengthScale(float Strength, const FSettings& S);
	/** The heaviest (kg) lifted, and dragged, at a Strength. */
	COMMONWEALTHENGINE_API float LiftKg(float Strength, const FSettings& S);
	COMMONWEALTHENGINE_API float DragKg(float Strength, const FSettings& S);
	/** How a body of MassKg is held by someone of Strength: lifted, dragged, or not at all (too heavy, or no mass). */
	COMMONWEALTHENGINE_API EHold HoldFor(float MassKg, float Strength, const FSettings& S);
	/** How far in front of the eyes it's held, from how far away it was picked up. */
	COMMONWEALTHENGINE_API float HoldDistance(float PickedUpAtCm, const FSettings& S);
	/** Where it's held: along the view; dragged, no higher than DragRise over where it was picked up (StartZ). */
	COMMONWEALTHENGINE_API FVector HoldTarget(const FVector& Eyes, const FVector& View, float Distance, EHold Mode, double StartZ, const FSettings& S);
	/** Whether it's let go: the held point EyesDistance cm from the eyes, and Gap cm from where it should be for
	 *  StuckFor seconds (counted up while it's over BreakGap). */
	COMMONWEALTHENGINE_API bool ShouldLetGo(float Gap, float EyesDistance, float StuckFor, const FSettings& S);
}

/**
 * A player's hold on a loose physics object (clutter, a ragdolled body). The host is authoritative: the owner asks
 * (ServerGrab / ServerRelease), the host holds it with a physics handle and moves it; clients see it where the host's
 * is (loose clutter follows the host's, ACECellActor::SetHostLooseBodies).
 */
UCLASS()
class COMMONWEALTHENGINE_API UCEGrabComponent : public UActorComponent
{
	GENERATED_BODY()
public:
	UCEGrabComponent();

	/** Something a hold of E could pick up along this view: a loose physics object or a ragdolled body (any machine). */
	static bool FindGrabbable(const AActor* Viewer, const FVector& Start, const FVector& Direction, FHitResult& OutHit);
	/** The owner: asks to pick up what's looked at (the host picks it up, if it's light enough), or to let go. */
	void RequestGrab(const FVector& Start, const FVector& Direction);
	void RequestRelease();
	/** Host: what's held now (null if nothing). */
	UPrimitiveComponent* GetHeld() const { return Held.Get(); }
	CEGrab::EHold GetHoldMode() const { return Mode; }

	/** Host: picks up what's along the view (false: nothing loose there, or too heavy). */
	bool BeginGrab(const FVector& Start, const FVector& Direction);
	/** Host: lets go. */
	void EndGrab(const TCHAR* Why);

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;

	/** The hold's settings: the game's settings where it has them, the ce.Grab.* console variables otherwise. */
	CEGrab::FSettings ReadSettings() const;

protected:
	UFUNCTION(Server, Reliable)
	void ServerGrab(FVector_NetQuantize Start, FVector_NetQuantizeNormal Direction);
	UFUNCTION(Server, Reliable)
	void ServerRelease();

private:
	/** Where the holder looks from, on the host (the local view; a friend's eyes and aim). */
	bool GetView(FVector& OutEyes, FRotator& OutRotation) const;

	UPROPERTY()
	TObjectPtr<UPhysicsHandleComponent> Handle;
	TWeakObjectPtr<UPrimitiveComponent> Held;
	FName HeldBone;
	CEGrab::EHold Mode = CEGrab::EHold::None;
	CEGrab::FSettings Settings;
	float Distance = 100.f;
	double StartZ = 0.0;
	/** How long the held point has been more than BreakGap from where it's held. */
	float StuckFor = 0.f;
	/** The held point, in the held body's frame (the bone's, for a body). */
	FVector LocalPoint = FVector::ZeroVector;
	/** Lifted: its turn relative to the view's yaw when picked up (it turns with the holder). */
	FQuat StartRotation = FQuat::Identity;
	float StartYaw = 0.f;
	/** Its response to characters before it was held (it doesn't shove its holder while held). */
	TEnumAsByte<ECollisionResponse> OldPawnResponse = ECR_Block;
};
