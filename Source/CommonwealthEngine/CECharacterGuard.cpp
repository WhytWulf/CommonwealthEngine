// SPDX-License-Identifier: MIT
// Guards (the Guard and GuardArea procedures): someone they're wary of (Suspicious Of; unset, the player) coming
// within the warn radius or area is told off (a trespass line, TRES, every fAITrespassWarningTimer seconds, facing
// them); still there after a few warnings, or into the attack radius or area, and they're attacked.

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEData/Packages.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEScriptSubsystem.h"

namespace
{
	TAutoConsoleVariable<int32> CVarGuardWarnings(TEXT("ce.AI.GuardWarnings"), 3, TEXT("Trespass warnings a guard gives before it attacks someone who stays in its warn zone (0: never attacks for staying)."));
	TAutoConsoleVariable<bool> CVarGuardLog(TEXT("ce.AI.GuardLog"), false, TEXT("Log guards' posts, warnings and attacks."));
}

void ACECharacter::SetUpGuardPost(const FPackageInfo& P)
{
	GuardPost = FGuardPost();
	auto Number = [&P](std::initializer_list<const TCHAR*> Names)
	{
		for (const TCHAR* N : Names)
		{
			if (const FPackageInput* In = P.FindInput(FString(N))) return In->Type == TEXT("Float") ? double(In->Number) : double(In->Integer);
		}
		return 0.0;
	};
	auto Place = [this, &P](std::initializer_list<const TCHAR*> Names, FVector& Centre, double& Radius)
	{
		for (const TCHAR* N : Names)
		{
			const FPackageInput* In = P.FindInput(FString(N));
			if (In && In->Location.Type != FPackageLocation::None && ResolveLocation(In->Location, Centre, Radius, P.OwnerQuest)) return true;
		}
		return false;
	};
	FVector Post = ActivityCentre.IsZero() ? GetActorLocation() : ActivityCentre;
	double Unused = 0.0;
	GuardPost.WarnAt = GuardPost.AttackAt = Post;
	Place({ TEXT("Warn From Location"), TEXT("WarnFromLocation") }, GuardPost.WarnAt, Unused);
	GuardPost.AttackAt = GuardPost.WarnAt;
	// Guard: radii (game units) about its post; GuardArea: areas (a location and its radius).
	GuardPost.WarnRadius = Number({ TEXT("Guard: Warn Only Radius"), TEXT("Warn Only Radius"), TEXT("WarnRadius") }) * CEWorld::UnitsToCm;
	GuardPost.AttackRadius = Number({ TEXT("Guard: Immediate Attack Radius"), TEXT("Immediate Attack Radius"), TEXT("AttackRadius") }) * CEWorld::UnitsToCm;
	Place({ TEXT("Warn Only Area"), TEXT("Restricted Area"), TEXT("RestrictedArea") }, GuardPost.WarnAt, GuardPost.WarnRadius);
	Place({ TEXT("Immediate Attack Area"), TEXT("Attack Immediately Area"), TEXT("Immediate Attack Location") }, GuardPost.AttackAt, GuardPost.AttackRadius);
	for (const TCHAR* N : { TEXT("Guard: Suspicious Of"), TEXT("Suspicious Of"), TEXT("SuspiciousOf"), TEXT("Search Criteria"), TEXT("PlayerFaction") })
	{
		const FPackageInput* In = P.FindInput(FString(N));
		if (In && In->Target.Type != FPackageTarget::None) { GuardPost.Suspicious = In->Target; GuardPost.bHasSuspicious = true; break; }
	}
	GuardPost.Quest = P.OwnerQuest;
	GuardPost.bActive = GuardPost.WarnRadius > 0.0 || GuardPost.AttackRadius > 0.0;
	if (CVarGuardLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Guard %s: post (%s): warns within %.0f cm, attacks within %.0f cm; wary of %s"), *GetScriptReference().ToString(),
			*P.EditorId, GuardPost.WarnRadius, GuardPost.AttackRadius, GuardPost.bHasSuspicious ? *GuardPost.Suspicious.Form.ToString() : TEXT("the player"));
	}
}

bool ACECharacter::IsSuspiciousOf(const ACECharacter& Other) const
{
	if (&Other == this || Other.IsDead()) return false;
	// Its own side's let by (a guard of a faction they're allied with, a companion of theirs).
	if (Other.IsNpc()) return false;
	// Nor a player it's allied or friends with, or follows (Codsworth's hedge-trimming post at Sanctuary is a guard
	// package with a 1000-unit attack radius, wary of the player's faction he's in himself: he set on the player as
	// they came home).
	if (IsOnSideOf(Other)) return false;
	if (!GuardPost.bHasSuspicious) return true;
	const FPackageTarget& T = GuardPost.Suspicious;
	switch (T.Type)
	{
	case FPackageTarget::Reference:
		return T.Form == Other.GetScriptReference();
	case FPackageTarget::ObjectId:
	{
		// The player's base, or a faction they're in.
		if (T.Form.LocalId == 0x7 && T.Form.Plugin == FName(TEXT("Fallout4.esm"))) return true;
		for (const FFactionInfo& F : Other.CurrentFactions()) if (F.Form == T.Form) return true;
		return false;
	}
	default:
		// (Object types, keywords, linked references: people in general.)
		return true;
	}
}

void ACECharacter::TickGuardPost(double Now)
{
	if (!HasAuthority() || bDead || CombatTarget.IsValid() || Now < GuardPost.NextCheckAt) return;
	GuardPost.NextCheckAt = Now + 0.5;
	const bool bLog = CVarGuardLog.GetValueOnGameThread();
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Other = *It;
		if (!IsSuspiciousOf(*Other)) continue;
		const FVector At = Other->GetActorLocation();
		const bool bAttackZone = GuardPost.AttackRadius > 0.0 && FVector::Dist2D(At, GuardPost.AttackAt) <= GuardPost.AttackRadius;
		const bool bWarnZone = GuardPost.WarnRadius > 0.0 && FVector::Dist2D(At, GuardPost.WarnAt) <= GuardPost.WarnRadius;
		if (!bAttackZone && !bWarnZone)
		{
			// Gone: a while out of the zone and the warnings start over.
			if (int32* W = GuardPost.Warned.Find(Other); W && Now >= GuardPost.NextWarnAt + 20.0) GuardPost.Warned.Remove(Other);
			continue;
		}
		// Not one it can't see (a sneaker unnoticed).
		if (!CanSee(*Other) || !Other->IsDetectedBy(this)) continue;
		int32& Warnings = GuardPost.Warned.FindOrAdd(Other);
		const int32 MaxWarnings = CVarGuardWarnings.GetValueOnGameThread();
		if (bAttackZone || (MaxWarnings > 0 && Warnings >= MaxWarnings))
		{
			if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Guard %s: attacks %s (%s)"), *GetScriptReference().ToString(), *Other->GetScriptReference().ToString(),
				bAttackZone ? TEXT("into the attack zone") : TEXT("stayed after its warnings"));
			if (!Attackers.Contains(Other)) Attackers.Add(Other);
			SetCombatTarget(Other);
			return;
		}
		if (Now < GuardPost.NextWarnAt) continue;
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		GuardPost.NextWarnAt = Now + (Scripts ? Scripts->GetGameSettingFloat(TEXT("fAITrespassWarningTimer"), 5.f) : 5.f);
		++Warnings;
		// Faces them, and says so.
		const FVector To = At - GetActorLocation();
		SetActorRotation(FRotator(0.0, To.Rotation().Yaw, 0.0));
		const bool bSaid = Bark(TEXT("TRES"), Other);
		if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Guard %s: warns %s (%d of %d)%s, %.0f cm from where it warns from"), *GetScriptReference().ToString(),
			*Other->GetScriptReference().ToString(), Warnings, MaxWarnings, bSaid ? TEXT("") : TEXT(" (no line holds)"), FVector::Dist2D(At, GuardPost.WarnAt));
	}
}
