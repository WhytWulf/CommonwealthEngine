// SPDX-License-Identifier: MIT
// Scripts pushing characters about (Actor Velocity Framework's SetVelocity: Enhanced Movement's slides and dodges).
#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "Engine/World.h"

void UCECharacterMovement::SetScriptVelocity(const FVector& Start, const FVector& End, float Seconds, bool bGravity)
{
	ScriptStart = Start;
	ScriptEnd = End;
	ScriptSeconds = FMath::Max(Seconds, 0.f);
	bScriptGravity = bGravity;
	ScriptFrom = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	// Without gravity it can lift off: the walk would hold it to the ground.
	if (!bGravity && Start.Z > 0.f && IsMovingOnGround()) SetMovementMode(MOVE_Falling);
}

bool UCECharacterMovement::ScriptVelocityNow(FVector& Out) const
{
	if (ScriptFrom < 0.0 || !GetWorld()) return false;
	const double Elapsed = GetWorld()->GetTimeSeconds() - ScriptFrom;
	if (Elapsed > ScriptSeconds) return false;
	const float Alpha = ScriptSeconds > 0.f ? float(Elapsed / ScriptSeconds) : 1.f;
	Out = FMath::Lerp(ScriptStart, ScriptEnd, FMath::Clamp(Alpha, 0.f, 1.f));
	return true;
}

bool UCECharacterMovement::HasScriptVelocity() const
{
	FVector V;
	return ScriptVelocityNow(V);
}

void UCECharacterMovement::CalcVelocity(float DeltaTime, float Friction, bool bFluid, float BrakingDeceleration)
{
	FVector Pushed;
	if (!ScriptVelocityNow(Pushed) || IsSwimming() || IsFlying())
	{
		Super::CalcVelocity(DeltaTime, Friction, bFluid, BrakingDeceleration);
		return;
	}
	// The push is the velocity (input, friction and the speed cap don't apply while it lasts); the fall's own vertical
	// speed stays with gravity.
	Velocity.X = Pushed.X;
	Velocity.Y = Pushed.Y;
	if (!bScriptGravity) Velocity.Z = Pushed.Z;
}

void ACECharacter::PushVelocity(const FVector& Start, const FVector& End, float Seconds, bool bGravity)
{
	UE_LOG(LogCommonwealth, Verbose, TEXT("Body %s: pushed %s -> %s cm/s over %.2f s%s"), *GetName(), *Start.ToCompactString(), *End.ToCompactString(), Seconds,
		bGravity ? TEXT("") : TEXT(" (no gravity)"));
	if (UCECharacterMovement* Move = Cast<UCECharacterMovement>(GetCharacterMovement())) Move->SetScriptVelocity(Start, End, Seconds, bGravity);
	if (HasAuthority() && !IsLocallyControlled() && IsPlayerControlled()) ClientPushVelocity(Start, End, Seconds, bGravity);
}

void ACECharacter::ClientPushVelocity_Implementation(FVector Start, FVector End, float Seconds, bool bGravity)
{
	if (UCECharacterMovement* Move = Cast<UCECharacterMovement>(GetCharacterMovement())) Move->SetScriptVelocity(Start, End, Seconds, bGravity);
}
