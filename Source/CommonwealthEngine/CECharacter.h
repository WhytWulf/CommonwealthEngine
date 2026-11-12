// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Character.h"
#include "InputCoreTypes.h"
#include "CECharacter.generated.h"

/**
 * The player's body: a human-sized capsule that walks, jumps and collides with the level.
 *
 * No-clip (the game's `tcl` console command) flies through everything; screenshot and
 * -CEView runs start in it so the camera stays exactly where it was put.
 *
 * Sizes are the game's: about 128 units (1.83 m) tall, eyes about 120 units (1.71 m) up.
 * Movement is server-authoritative (Unreal character movement with client prediction).
 */
UCLASS()
class COMMONWEALTHENGINE_API ACECharacter : public ACharacter
{
	GENERATED_BODY()

public:
	ACECharacter();

	virtual void SetupPlayerInputComponent(UInputComponent* PlayerInput) override;
	virtual void Tick(float DeltaSeconds) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Server: switch no-clip on or off (replicates to the owning client). */
	void SetNoClip(bool bOn);
	bool IsNoClip() const { return bNoClip; }

	/** Teleports so the feet stand at Floor. */
	void PlaceFeetAt(const FVector& Floor);
	/** Teleports so the eyes are at Eyes. */
	void PlaceEyesAt(const FVector& Eyes);

private:
	UPROPERTY(ReplicatedUsing = OnRep_NoClip)
	bool bNoClip = false;

	UFUNCTION()
	void OnRep_NoClip() { ApplyNoClip(); }
	void ApplyNoClip();

	/** +1 / -1 / 0 from two keys held on the controlling player's keyboard. */
	float KeyAxis(const FKey& Positive, const FKey& Negative) const;
	void MoveForward(float Value);
	void MoveRight(float Value);
	void MoveUp(float Value);
	void Turn(float Value) { AddControllerYawInput(Value); }
	void LookUp(float Value) { AddControllerPitchInput(-Value); }
	void SprintPressed() { SetSprint(true); }
	void SprintReleased() { SetSprint(false); }
	void SetSprint(bool bOn);
	void JumpOrRise();
	/** E: the game's Activate. */
	void Activate();
	void StopJumping2() { StopJumping(); }
};
