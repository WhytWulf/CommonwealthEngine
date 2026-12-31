// SPDX-License-Identifier: MIT
// Scripts pushing characters about (Actor Velocity Framework's SetVelocity: Enhanced Movement's slides and dodges), and
// what a player's moves carry to the host (sprinting, climbing out of water).
#include "CECharacter.h"
#include "CESwimming.h"
#include "CEWorld/CEScriptSubsystem.h"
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
	if (IsClimbing()) return; // (its velocity is set: no steering, no braking)
	FVector Pushed;
	if (!ScriptVelocityNow(Pushed) || IsSwimming() || IsFlying())
	{
		Super::CalcVelocity(DeltaTime, Friction, bFluid, BrakingDeceleration);
		if (bFluid && IsSwimming()) HoldAtSurface(DeltaTime);
		return;
	}
	// The push is the velocity (input, friction and the speed cap don't apply while it lasts); the fall's own vertical
	// speed stays with gravity.
	Velocity.X = Pushed.X;
	Velocity.Y = Pushed.Y;
	if (!bScriptGravity) Velocity.Z = Pushed.Z;
}

uint8 CEMoveFlags::Pack(bool bSprint, bool bClimb)
{
	return uint8((bSprint ? Sprint : 0) | (bClimb ? Climb : 0));
}

float CEMoveFlags::SprintPoints(float Points, float Max, bool bSprinting, bool bInAir, float Drain, float Restore, float DeltaSeconds)
{
	// In the air neither: a sprint's jump costs nothing with some mods, so the host doesn't count it.
	const float Rate = !bSprinting ? Restore : bInAir ? 0.f : -Drain;
	return FMath::Clamp(Points + Rate * DeltaSeconds, -Slack(Max), Max);
}

bool CEMoveFlags::MaySprint(float Points, float Max, bool bRefused)
{
	return Points > (bRefused ? -0.5f : -1.f) * Slack(Max);
}

void FCESavedMove::Clear()
{
	Super::Clear();
	bSprint = bClimb = false;
	Climb = CESwim::FClimb();
}

bool FCESavedMove::CanCombineWith(const FSavedMovePtr& NewMove, ACharacter* Character, float MaxDelta) const
{
	// (Combining goes back to the older move's start, which the climb wouldn't.)
	return !Climb.bOn && !static_cast<const FCESavedMove*>(NewMove.Get())->Climb.bOn && Super::CanCombineWith(NewMove, Character, MaxDelta);
}

void FCESavedMove::PrepMoveFor(ACharacter* Character)
{
	Super::PrepMoveFor(Character);
	if (UCECharacterMovement* Move = Cast<UCECharacterMovement>(Character->GetCharacterMovement())) Move->Climb = Climb;
}

void FCESavedMove::SetMoveFor(ACharacter* Character, float InDeltaTime, FVector const& NewAccel, FNetworkPredictionData_Client_Character& ClientData)
{
	Super::SetMoveFor(Character, InDeltaTime, NewAccel, ClientData);
	const ACECharacter* Body = Cast<ACECharacter>(Character);
	const UCECharacterMovement* Move = Body ? Cast<UCECharacterMovement>(Body->GetCharacterMovement()) : nullptr;
	bSprint = Body && Body->IsSprintGait();
	bClimb = Move && Move->IsClimbWanted();
	Climb = Move ? Move->Climb : CESwim::FClimb();
}

uint8 FCESavedMove::GetCompressedFlags() const
{
	return uint8(Super::GetCompressedFlags() | CEMoveFlags::Pack(bSprint, bClimb));
}

FNetworkPredictionData_Client* UCECharacterMovement::GetPredictionData_Client() const
{
	if (!ClientPredictionData) const_cast<UCECharacterMovement*>(this)->ClientPredictionData = new FCEPredictionData(*this);
	return ClientPredictionData;
}

void UCECharacterMovement::UpdateFromCompressedFlags(uint8 Flags)
{
	// The host, for each move that arrives; the owning client, for each it replays.
	Super::UpdateFromCompressedFlags(Flags);
	bClimbWanted = (Flags & CEMoveFlags::Climb) != 0;
	if (ACECharacter* Body = Cast<ACECharacter>(CharacterOwner))
	{
		const bool bSprint = (Flags & CEMoveFlags::Sprint) != 0 && (!Body->HasAuthority() || Body->MaySprint());
		if (bSprint != Body->IsSprintGait()) Body->ApplySprint(bSprint);
	}
}

bool UCECharacterMovement::ClientUpdatePositionAfterServerUpdate()
{
	// Replaying sets both as each move had them: back to what the player wants now.
	ACECharacter* Body = Cast<ACECharacter>(CharacterOwner);
	const bool bSprint = Body && Body->IsSprintGait(), bClimb = bClimbWanted;
	const bool bReplayed = Super::ClientUpdatePositionAfterServerUpdate();
	if (Body && Body->IsSprintGait() != bSprint) Body->ApplySprint(bSprint);
	bClimbWanted = bClimb;
	return bReplayed;
}

void ACECharacter::CountSprint(float DeltaSeconds)
{
	const float Max = GetActionPointsMax();
	const bool bSprinting = IsSprintingNow() && !IsGodMode();
	const double Now = GetWorld()->GetTimeSeconds();
	const double Still = SprintCountedAt >= 0.0 ? Now - SprintCountedAt : 0.0;
	SprintCountedAt = Now;
	if (!HostSprintPoints.IsSet() || (!bSprinting && HostSprintPoints.GetValue() >= Max))
	{
		HostSprintPoints = Max;
		bSprintRefused = false;
		if (!bSprinting) return;
	}
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const float Drain = Scripts ? Scripts->GetGameSettingFloat(TEXT("fSprintActionPointsDrainMult"), 12.f) : 12.f;
	const float Restore = Scripts ? Scripts->GetGameSettingFloat(TEXT("fActionPointsRestoreRate"), 4.f) : 4.f;
	float Points = HostSprintPoints.GetValue();
	// (Seated or down it makes no moves, and its machine goes on restoring them.)
	if (Still > 1.0) Points = CEMoveFlags::SprintPoints(Points, Max, false, false, Drain, Restore, float(Still));
	Points = CEMoveFlags::SprintPoints(Points, Max, bSprinting, GetCharacterMovement()->IsFalling(), Drain, Restore, DeltaSeconds);
	HostSprintPoints = Points;
	const bool bRefused = !CEMoveFlags::MaySprint(Points, Max, bSprintRefused);
	if (bRefused && !bSprintRefused) UE_LOG(LogCommonwealth, Log, TEXT("Sprint: %s has no action points left to sprint with, by the host's count"), *GetName());
	bSprintRefused = bRefused;
}

bool ACECharacter::MaySprint() const
{
	return IsGodMode() || !bSprintRefused;
}

void ACECharacter::RefillSprint()
{
	HostSprintPoints.Reset();
	bSprintRefused = false;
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
