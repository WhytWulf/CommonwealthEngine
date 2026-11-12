// SPDX-License-Identifier: MIT
#include "CECharacter.h"

#include "Components/CapsuleComponent.h"
#include "Components/InputComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "InputCoreTypes.h"
#include "Net/UnrealNetwork.h"
#include "GameFramework/PlayerController.h"
#include "CEPlayerController.h"

namespace
{
	// Game units are 1/70 m (1.4286 cm). Player: ~128 units tall, eyes ~120 units up.
	constexpr float CapsuleRadius = 34.f;
	constexpr float CapsuleHalfHeight = 91.f;
	constexpr float EyesAboveFeet = 170.f;
	constexpr float WalkSpeed = 420.f;   // the game's default run
	constexpr float SprintSpeed = 680.f;
	constexpr float FlySpeed = 900.f;
	constexpr float FlySprintSpeed = 2400.f;
}

ACECharacter::ACECharacter()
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
}

void ACECharacter::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ACECharacter, bNoClip);
}

void ACECharacter::SetupPlayerInputComponent(UInputComponent* PlayerInput)
{
	Super::SetupPlayerInputComponent(PlayerInput);
	// Fixed bindings for now (no rebinding UI yet): WASD move, mouse look, E activate, Space jump, Shift sprint;
	// in no-clip Space/E rise and C/Q sink. One axis binding drives each direction (they run every
	// frame); the keys themselves are read in the handlers.
	PlayerInput->BindAxisKey(EKeys::W, this, &ACECharacter::MoveForward);
	PlayerInput->BindAxisKey(EKeys::D, this, &ACECharacter::MoveRight);
	PlayerInput->BindAxisKey(EKeys::E, this, &ACECharacter::MoveUp);
	PlayerInput->BindAxisKey(EKeys::MouseX, this, &ACECharacter::Turn);
	PlayerInput->BindAxisKey(EKeys::MouseY, this, &ACECharacter::LookUp);
	PlayerInput->BindKey(EKeys::SpaceBar, IE_Pressed, this, &ACECharacter::JumpOrRise);
	PlayerInput->BindKey(EKeys::SpaceBar, IE_Released, this, &ACECharacter::StopJumping2);
	PlayerInput->BindKey(EKeys::E, IE_Pressed, this, &ACECharacter::Activate);
	PlayerInput->BindKey(EKeys::LeftShift, IE_Pressed, this, &ACECharacter::SprintPressed);
	PlayerInput->BindKey(EKeys::LeftShift, IE_Released, this, &ACECharacter::SprintReleased);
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
	if (Amount == 0.f)
	{
		return;
	}
	FRotator Rotation = Controller->GetControlRotation();
	if (!bNoClip)
	{
		Rotation.Pitch = 0.f; // walk along the floor; fly where you look
	}
	AddMovementInput(Rotation.Vector(), Amount);
}

void ACECharacter::MoveRight(float)
{
	const float Amount = KeyAxis(EKeys::D, EKeys::A);
	if (Amount != 0.f)
	{
		AddMovementInput(FRotationMatrix(FRotator(0, Controller->GetControlRotation().Yaw, 0)).GetUnitAxis(EAxis::Y), Amount);
	}
}

void ACECharacter::MoveUp(float)
{
	if (!bNoClip)
	{
		return;
	}
	const float Amount = FMath::Clamp(KeyAxis(EKeys::E, EKeys::Q) + KeyAxis(EKeys::SpaceBar, EKeys::C), -1.f, 1.f);
	if (Amount != 0.f)
	{
		AddMovementInput(FVector::UpVector, Amount);
	}
}

void ACECharacter::Activate()
{
	if (ACEPlayerController* PC = Cast<ACEPlayerController>(Controller))
	{
		FVector Eyes;
		FRotator View;
		PC->GetPlayerViewPoint(Eyes, View);
		PC->ServerActivate(Eyes, View.Vector());
	}
}

void ACECharacter::JumpOrRise()
{
	if (!bNoClip)
	{
		Jump();
	}
}

void ACECharacter::SetSprint(bool bOn)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	Move->MaxWalkSpeed = bOn ? SprintSpeed : WalkSpeed;
	Move->MaxFlySpeed = bOn ? FlySprintSpeed : FlySpeed;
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
	SetActorLocation(Floor + FVector(0, 0, CapsuleHalfHeight + 2.f), false, nullptr, ETeleportType::TeleportPhysics);
}

void ACECharacter::PlaceEyesAt(const FVector& Eyes)
{
	SetActorLocation(Eyes - FVector(0, 0, BaseEyeHeight), false, nullptr, ETeleportType::TeleportPhysics);
}
