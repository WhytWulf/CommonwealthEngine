// SPDX-License-Identifier: MIT
// Action points, and a scope's sway: holding breath steadies it at the cost of AP.

#include "CECharacter.h"
#include "CEPlayerController.h"
#include "CECombatSetup.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/IConsoleManager.h"
#include "CEData/CombatRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<float> CVarScopeSway(TEXT("ce.Aim.ScopeSway"), 0.35f,
		TEXT("Degrees a scope drifts at aim model stability 1 (less with steadier weapons; 0: none)."));
	TAutoConsoleVariable<float> CVarSightsWobble(TEXT("ce.Aim.SightsWobble"), 0.3f,
		TEXT("How much of the sights' idle wobble animation plays at aim model stability 1 (less with steadier weapons; 0: none, 1: all)."));
	TAutoConsoleVariable<float> CVarHoldBreathDrain(TEXT("ce.Aim.HoldBreathDrain"), 12.f, TEXT("AP a second holding breath on a scope spends."));

	TSharedPtr<const FCEGameData> SteadyDataOf(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
	float Gmst(const UCEScriptSubsystem* Scripts, const TCHAR* Name, float Default) { return Scripts ? Scripts->GetGameSettingFloat(Name, Default) : Default; }
}

float ACECharacter::GetActionPointsMax() const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const float Agility = FMath::Max(1.f, CombatValue(FFormKey(FName(TEXT("Fallout4.esm")), 0x2C7)));
	return Gmst(Scripts, TEXT("fAVDActionPointsBase"), 60.f) + Gmst(Scripts, TEXT("fAVDActionPointsMult"), 10.f) * Agility;
}

void ACECharacter::SprintPressed()
{
	bSprintHeld = true;
	// On the sights, Shift holds the breath instead (not with none left).
	if (bScopeAimed && ActionPoints > 0.f && GetWorld()->GetTimeSeconds() >= OutOfBreathUntil) { bHoldingBreath = true; return; }
	if (ActionPoints == 0.f) return; // too tired to sprint
	// Carrying too much: no sprinting (said each time it's tried, as the game does).
	if (bOverEncumbered)
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FString Text = Scripts ? Scripts->GetGameSettingString(TEXT("sOverEncumbered")) : FString();
		if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetController()))
		{
			PC->ClientNotification(Text.IsEmpty() || Text == TEXT("?") ? TEXT("You are carrying too much to be able to run.") : Text);
		}
	}
	SetSprint(true);
}

void ACECharacter::SprintReleased()
{
	bSprintHeld = false;
	bHoldingBreath = false;
	SetSprint(false);
}

void ACECharacter::TickActionPoints(float DeltaSeconds)
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const float Max = GetActionPointsMax();
	if (ActionPoints < 0.f) ActionPoints = Max;
	float Spend = 0.f;
	// Sprinting drains AP, in the air after a sprint jump too as in the game; Sprint Jump AP Fix
	// (GLXRM_SprintJumpAPFix.dll) stops it there (nor does any come back until the feet are down).
	bool bHold = false;
	if (IsSprintingNow())
	{
		const UCharacterMovementComponent* Move = GetCharacterMovement();
		const TSharedPtr<const FCEGameData> Data = Move && Move->IsFalling() ? SteadyDataOf(*this) : nullptr;
		if (Data && Data->HasF4sePlugin(TEXT("GLXRM_SprintJumpAPFix.dll"))) bHold = true;
		else Spend += Gmst(Scripts, TEXT("fSprintActionPointsDrainMult"), 12.f);
	}
	if (bHoldingBreath)
	{
		float Drain = CVarHoldBreathDrain.GetValueOnGameThread();
		// Easier Crouched Steadying (GLXRM_EasierCrouchedSteadying.dll): crouched, its fCrouchedSteadyMult of that.
		if (IsSneaking())
		{
			const TSharedPtr<const FCEGameData> Data = SteadyDataOf(*this);
			if (Data && Data->HasF4sePlugin(TEXT("GLXRM_EasierCrouchedSteadying.dll")))
			{
				const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("GLXRM_EasierCrouchedSteadying.ini"));
				const FString* Mult = Ini.Find(TEXT("general.fcrouchedsteadymult"));
				Drain *= Mult ? FMath::Max(0.f, FCString::Atof(**Mult)) : 1.f;
			}
		}
		Spend += Drain;
	}
	if (bHold && Spend <= 0.f) {}
	else if (Spend > 0.f && !(!IsNpc() && IsGodMode())) ActionPoints = FMath::Max(0.f, ActionPoints - Spend * DeltaSeconds);
	else ActionPoints = FMath::Min(Max, ActionPoints + Gmst(Scripts, TEXT("fActionPointsRestoreRate"), 4.f) * DeltaSeconds);
	ActionPoints = FMath::Min(ActionPoints, Max);
	// A remote player's: the server judges their blocks by it.
	if (!HasAuthority() && GetWorld()->GetTimeSeconds() >= NextActionPointsReport)
	{
		NextActionPointsReport = GetWorld()->GetTimeSeconds() + 0.25;
		ServerReportActionPoints(ActionPoints);
	}
	if (ActionPoints <= 0.f)
	{
		// Out of breath: the scope shakes harder for a few seconds; out of AP: no more sprinting.
		if (bHoldingBreath) OutOfBreathUntil = GetWorld()->GetTimeSeconds() + 4.0;
		bHoldingBreath = false;
		if (IsSprintingNow()) SetSprint(false);
	}
}

float ACECharacter::AimStability()
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	// The weapon's aim model (WAMD -> AMDL DNAM: base stability, the last float).
	const FFormKey Weapon = GetEquippedWeapon();
	if (Weapon != StabilityWeapon)
	{
		StabilityWeapon = Weapon;
		WeaponStability = 1.f;
		if (const TSharedPtr<const FCEGameData> Data = SteadyDataOf(*this))
		{
			FRecordData R;
			FString Error;
			float Stability = 0.f;
			if (Data->GetDatabase().Read(Weapon, R, Error))
			{
				const FFormKey Model = R.GetFormKey(CEData::MakeTag("WAMD"));
				if (!Model.IsNull() && Data->GetDatabase().Read(Model, R, Error) && R.Read(CEData::MakeTag("DNAM"), 60, Stability) && Stability > 0.f) WeaponStability = Stability;
			}
		}
	}
	float Stability = WeaponStability;
	if (IsSneaking()) Stability *= Gmst(Scripts, TEXT("fAimStabilityCrouchedScopeMult"), 1.05f);
	// A crippled arm wobbles it badly.
	if (CombatSetup && Scripts)
	{
		for (const FBodyPartInfo& Part : CombatSetup->BodyParts)
		{
			if (Part.PartType >= 6 && Part.PartType <= 9 && !Part.Condition.IsNull() && Scripts->GetActorValue(GetScriptReference(), Part.Condition) <= 0.f)
			{
				Stability *= FMath::Max(0.05f, Gmst(Scripts, TEXT("fAimCrippleWobbleScopeMult"), 0.1f));
				break;
			}
		}
	}
	return FMath::Max(Stability, 0.05f);
}

float ACECharacter::SightsWobble()
{
	// The sights' idle wobble (the graph's WPNIdleSightedWobble, by AimWobble): as much as the weapon is unsteady;
	// held breath all but stills it, running out of it shakes it the more.
	float Weight = FMath::Clamp(CVarSightsWobble.GetValueOnGameThread() / AimStability(), 0.f, 1.f);
	if (bHoldingBreath) Weight *= 0.1f;
	else if (GetWorld()->GetTimeSeconds() < OutOfBreathUntil) Weight = FMath::Min(1.f, Weight * 2.f);
	return Weight;
}

FRotator ACECharacter::ScopeSway(float DeltaSeconds)
{
	SwayTime += DeltaSeconds;
	float Amount = CVarScopeSway.GetValueOnGameThread() / AimStability();
	if (bHoldingBreath) Amount *= 0.05f;
	else if (GetWorld()->GetTimeSeconds() < OutOfBreathUntil) Amount *= 2.f;
	// A slow figure of eight, as breathing moves a rifle.
	const double T = SwayTime;
	return FRotator(Amount * (0.6 * FMath::Sin(T * 1.3) + 0.25 * FMath::Sin(T * 2.9 + 1.0)), Amount * (0.8 * FMath::Sin(T * 0.65 + 0.4) + 0.2 * FMath::Sin(T * 1.7)), 0.0);
}
