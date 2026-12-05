// SPDX-License-Identifier: MIT
// Pickpocketing (as the game's: activate someone while sneaking; each thing taken or slipped in is a roll, a miss is
// a crime they always notice) and Slick Fingers (SlickFingers.dll: experience for what's stolen or pickpocketed and
// not caught, by its SlickFingers.ini).

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CECombatSetup.h"
#include "CEPlayerController.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEData/CombatRecords.h"
#include "CEData/ItemRecords.h"
#include "CEData/PerkRecords.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<float> CVarPickpocketLockout(TEXT("ce.Crime.PickpocketLockout"), 120.f, TEXT("Seconds someone who caught a pickpocket won't let them try again."));
	TAutoConsoleVariable<int32> CVarPickpocketForce(TEXT("ce.Crime.PickpocketForce"), -1, TEXT("Debug: -1 rolls pickpocket chances; 1 always succeeds; 0 always fails."));
	TAutoConsoleVariable<bool> CVarPickpocketLog(TEXT("ce.Crime.PickpocketLog"), false, TEXT("Log pickpocket chances and rolls."));

	TSharedPtr<const FCEGameData> TheftData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
	const FFormKey PerceptionValue(FName(TEXT("Fallout4.esm")), 0x2C3);
	const FFormKey AgilityValue(FName(TEXT("Fallout4.esm")), 0x2C7);
}

bool ACECharacter::IsPlayerCompanion() const
{
	for (const FFactionInfo& F : CurrentFactions()) if (F.EditorId.StartsWith(TEXT("CurrentCompanionFaction"))) return true;
	return false;
}

bool ACECharacter::IsInFaction(const FFormKey& Faction) const
{
	return CurrentFactions().ContainsByPredicate([&Faction](const FFactionInfo& F) { return F.Form == Faction; });
}

void ACECharacter::RewardTheft(const FFormKey& Item, int32 Count, bool bPickpocket)
{
	if (!HasAuthority() || IsNpc() || Count <= 0) return;
	const TSharedPtr<const FCEGameData> Data = TheftData(*this);
	if (!Data || !Data->HasF4sePlugin(TEXT("SlickFingers.dll"))) return;
	const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("SlickFingers.ini"));
	auto Num = [&Ini](const TCHAR* Key, float Default) { const FString* V = Ini.Find(Key); return V ? FCString::Atof(**V) : Default; };
	if (Num(TEXT("settings.ienableslickfingers"), 1.f) == 0.f) return;
	FItemRecordInfo Info;
	if (!CEWorld::ReadItem(*Data, Item, Info)) return;
	// Its kind's base, and a share of what it's worth; no more than the most one theft gives.
	const FString IniSection = bPickpocket ? TEXT("pickpocket.") : TEXT("steal.");
	const FString Kind = bPickpocket ? TEXT("pickpocket") : TEXT("steal");
	float Base;
	if (Info.Kind == EItemKind::Ammo) Base = Num(*(IniSection + TEXT("iexperience") + Kind + TEXT("ammobase")), bPickpocket ? 5.f : 1.f);
	else if (Info.Kind == EItemKind::Weapon || Info.Kind == EItemKind::Apparel) Base = Num(*(IniSection + TEXT("iexperience") + Kind + TEXT("weaparmobase")), bPickpocket ? 60.f : 15.f);
	else Base = Num(*(IniSection + TEXT("iexperience") + Kind + TEXT("base")), bPickpocket ? 20.f : 5.f);
	const float Mult = Num(*(IniSection + TEXT("fvalue") + Kind + TEXT("multiplier")), 0.25f);
	const float Max = Num(*(IniSection + TEXT("iexperience") + Kind + TEXT("max")), bPickpocket ? 300.f : 200.f);
	const int32 Xp = FMath::RoundToInt(FMath::Min(Max, Base + float(Info.Value) * Count * Mult));
	if (Xp <= 0) return;
	UE_LOG(LogCommonwealth, Log, TEXT("Slick Fingers: %s %d %s: %d XP"), bPickpocket ? TEXT("pickpocketed") : TEXT("stole"), Count, *Info.EditorId, Xp);
	// (What it says is what was given, after perks that change experience.)
	const int32 Gained = AwardXP(float(Xp), nullptr);
	if (Gained > 0 && Num(TEXT("settings.ienablexpmessage"), 1.f) != 0.f)
	{
		const FString* A = Ini.Find(TEXT("settings.smessagexppart1"));
		const FString* B = Ini.Find(TEXT("settings.smessagexppart2"));
		if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetController()))
		{
			PC->ClientNotification(FString::Printf(TEXT("%s %d %s"), A ? **A : TEXT("You gained"), Gained, B ? **B : TEXT("XP")));
		}
	}
}

bool ACEPlayerController::StartPickpocket(ACECharacter* Target)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!HasAuthority() || !Me || !Target || !Target->IsNpc() || Target->IsDead() || !Me->IsSneaking()) return false;
	// Not someone fighting them, or a companion (who'd rather trade).
	if (Target->IsHostileTo(*Me) || Target->GetCombatTarget() || Target->IsPlayerCompanion()) return false;
	if (GetWorld()->GetTimeSeconds() < Target->PickpocketLockedUntil)
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FString Text = Scripts ? Scripts->GetGameSettingString(TEXT("sNoPickPocketAgain")) : FString();
		ClientNotification(Text.IsEmpty() || Text == TEXT("?") ? TEXT("You can't pickpocket this person again.") : Text);
		return true;
	}
	OpenContainer(Target, true);
	if (OpenedId == 0) return false;
	bOpenedPickpocket = true;
	UE_LOG(LogCommonwealth, Log, TEXT("Pickpocket: %s on %s"), *GetName(), *Target->GetScriptReference().ToString());
	SendContainer();
	return true;
}

int32 ACEPlayerController::PickpocketChance(const FFormKey& Item, int32 Count) const
{
	const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const ACECharacter* Target = OpenedBody.Get();
	const TSharedPtr<const FCEGameData> Data = TheftData(*this);
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FItemRecordInfo Info;
	if (!Me || !Target || !Data || !Scripts || !CEWorld::ReadItem(*Data, Item, Info)) return 0;
	auto G = [Scripts](const TCHAR* Name, float Default) { return Scripts->GetGameSettingFloat(Name, Default); };
	// The game's terms, each added: the thief's skill (Agility, as a 0-100 skill), the mark's (Perception) against
	// it, and what's taken (its worth and weight, all of a stack); between the least and most chance there is.
	const float Skill = Me->CombatValue(AgilityValue) * 10.f, Guard = Target->CombatValue(PerceptionValue) * 10.f;
	float Chance = G(TEXT("fPickPocketActorSkillBase"), 20.f) + G(TEXT("fPickPocketActorSkillMult"), 1.f) * Skill
		+ G(TEXT("fPickPocketTargetSkillBase"), 20.f) + G(TEXT("fPickPocketTargetSkillMult"), -0.5f) * Guard
		+ G(TEXT("fPickPocketAmountMult"), -0.1f) * float(Info.Value) * Count + G(TEXT("fPickPocketWeightMult"), -4.f) * Info.Weight * Count;
	// Perks (Mod Pickpocket Chance, tabs: the mark, the item): Pickpocket's ranks.
	const FFormKey Tabs[] = { Target->GetScriptReference(), Item };
	Chance = Me->ApplyPerks(uint8(EPerkEntryPoint::ModPickpocketChance), Chance, Tabs, &Info.Keywords);
	return FMath::RoundToInt(FMath::Clamp(Chance, G(TEXT("fPickPocketMinChance"), 0.f), G(TEXT("fPickPocketMaxChance"), 90.f)));
}

bool ACEPlayerController::RollPickpocket(const FFormKey& Item, int32 Count, bool bTake)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	ACECharacter* Target = OpenedBody.Get();
	if (!Me || !Target) return false;
	const int32 Chance = PickpocketChance(Item, Count);
	const int32 Force = CVarPickpocketForce.GetValueOnGameThread();
	const int32 Roll = Force == 1 ? -1 : Force == 0 ? 100 : FMath::RandRange(0, 99);
	if (CVarPickpocketLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Pickpocket: %s %d %s: %d%% chance, rolled %d"), bTake ? TEXT("takes") : TEXT("plants"), Count, *Item.ToString(), Chance, Roll);
	if (Roll < Chance) return true;
	// Caught: they always notice (a crime against them), and won't let them try again for a while.
	const TSharedPtr<const FCEGameData> Data = TheftData(*this);
	FItemRecordInfo Info;
	const int32 Value = Data && CEWorld::ReadItem(*Data, Item, Info) ? Info.Value * Count : 0;
	Target->PickpocketLockedUntil = GetWorld()->GetTimeSeconds() + CVarPickpocketLockout.GetValueOnGameThread();
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FString Text = Scripts ? Scripts->GetGameSettingString(TEXT("sPickpocketFail")) : FString();
	ClientNotification(Text.IsEmpty() || Text == TEXT("?") ? TEXT("Pickpocket failed.") : Text);
	UE_LOG(LogCommonwealth, Log, TEXT("Pickpocket: caught by %s (%d%% chance)"), *Target->GetScriptReference().ToString(), Chance);
	CloseOpenedContainer(TEXT("caught pickpocketing"));
	Me->CommitCrime(ECrimeType::Pickpocket, FFormKey(), Target, Value);
	return false;
}
