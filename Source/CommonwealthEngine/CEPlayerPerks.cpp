// SPDX-License-Identifier: MIT
// Perks and experience, the player controller's part: the perk chart's requests (checked here, on the server), the
// HUD's word of experience and levels, and console commands for testing.
#include "CECrime.h"
#include "CEData/FormKey.h"
#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CEFrontEnd.h"
#include "CEHud.h"
#include "CommonwealthEngine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "CEData/FormDatabase.h"
#include "CEData/PerkRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	FString PerkSetting(const UCEScriptSubsystem* Scripts, const TCHAR* Name, const TCHAR* Fallback)
	{
		const FString Text = Scripts ? Scripts->GetGameSettingString(Name) : FString();
		return Text.IsEmpty() ? FString(Fallback) : Text;
	}

	/** A perk by form ("Fallout4.esm:0523FF") or editor id ("Locksmith01"). */
	FFormKey FindPerk(const AActor& Actor, const FString& Text)
	{
		const FFormKey Key = CEData::ParseFormKey(Text);
		if (!Key.IsNull()) return Key;
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		return Data ? Data->GetDatabase().FindByEditorId(CEData::MakeTag("PERK"), Text) : FFormKey();
	}
}

void ACEPlayerController::ClientXPGained_Implementation(int32 Amount, int32 NewLevel)
{
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (Hud && Amount > 0) Hud->PushMessage(FString::Printf(TEXT("+%d %s"), Amount, *PerkSetting(Scripts, TEXT("sHUDXP"), TEXT("XP"))));
	if (NewLevel <= 0) return;
	// "Level up", the level-up sound, and a perk point to spend (the chart opens from the Pip-Boy's STAT page, or `perks`).
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->PlayEditorId(TEXT("UILevelUpText"));
	if (Hud) Hud->PushMessage(FString::Printf(TEXT("%s %d"), *PerkSetting(Scripts, TEXT("sHUDLevelUp"), TEXT("LEVEL UP")), NewLevel));
	UE_LOG(LogCommonwealth, Log, TEXT("Level up: %d"), NewLevel);
}

void ACEPlayerController::ServerTakePerk_Implementation(FCEFormRef Head)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	FString WhyNot;
	if (!Body || !Body->TakePerk(Head.ToKey(), WhyNot))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Perk %s not taken: %s"), *Head.ToKey().ToString(), *WhyNot);
		if (!WhyNot.IsEmpty()) ClientNotification(WhyNot);
	}
}

void ACEPlayerController::ServerRaiseSpecial_Implementation(int32 Index)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	FString WhyNot;
	if (!Body || !Body->RaiseSpecial(Index, WhyNot))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("S.P.E.C.I.A.L. %d not raised: %s"), Index, *WhyNot);
	}
}

void ACEPlayerController::perks(const FString& Select)
{
	if (FrontEnd) FrontEnd->OpenPerkChart(Select);
}

void ACEPlayerController::givexp(int32 Amount)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (Body && HasAuthority()) Body->AwardXP(float(Amount));
}

void ACEPlayerController::addperk(const FString& Perk, int32 bAdd)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Body || !Scripts || !HasAuthority()) return;
	if (!Perk.IsEmpty())
	{
		const FFormKey Key = FindPerk(*this, Perk);
		if (Key.IsNull() || !Scripts->GetPerkRecord(Key)) { UE_LOG(LogCommonwealth, Warning, TEXT("addperk: no perk %s"), *Perk); return; }
		Body->ChangePerk(Key, bAdd != 0);
	}
	const FCEProgression& P = Body->GetProgression();
	FString List;
	for (const FCEFormRef& Ref : P.Perks)
	{
		const FPerkRecord* R = Scripts->GetPerkRecord(Ref.ToKey());
		List += FString::Printf(TEXT("%s "), R ? *R->EditorId : *Ref.ToKey().ToString());
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Perks: level %d, %.0f XP, %d points: %s"), P.Level, P.XP, P.PerkPoints, *List);
}

void ACEPlayerController::takeperk(const FString& Perk)
{
	const FFormKey Key = FindPerk(*this, Perk);
	if (Key.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("takeperk: no perk %s"), *Perk); return; }
	ServerTakePerk(FCEFormRef(Key));
}

void ACEPlayerController::setspecial(int32 S, int32 P, int32 E, int32 C, int32 I, int32 A, int32 L)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body || !HasAuthority()) return;
	const int32 In[] = { S, P, E, C, I, A, L };
	TArray<uint8> Values;
	for (int32 V : In) Values.Add(uint8(FMath::Clamp(V, 1, 10)));
	Body->SetSpecial(Values);
	if (UCEScriptSubsystem* Scripts = IsLocalController() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
	{
		for (int32 i = 0; i < 7; ++i) Scripts->SetActorBaseValue(UCEScriptSubsystem::PlayerReference(), FFormKey(TEXT("Fallout4.esm"), 0x2C2 + i), Values[i]);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("setspecial: %d %d %d %d %d %d %d"), Values[0], Values[1], Values[2], Values[3], Values[4], Values[5], Values[6]);
}

void ACEPlayerController::crime(const FString& Command)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body || !HasAuthority()) return;
	if (Command.StartsWith(TEXT("own ")))
	{
		UCEWorldSubsystem* World = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		const FFormKey Key = CEData::ParseFormKey(Command.Mid(4).TrimStartAndEnd());
		CECrime::FOwnership Own;
		const bool bOwned = Data && CECrime::OwnershipOf(*Data, Key, Own);
		const bool bSteal = Data && CECrime::IsStealing(GetWorld(), *Data, Key);
		UE_LOG(LogCommonwealth, Log, TEXT("crime: %s owned %d by %s (%s%s), stealing %d"), *Key.ToString(), bOwned, *Own.Owner.ToString(),
			Own.bFaction ? TEXT("faction") : TEXT("npc"), Own.bNoCrime ? TEXT(", no crime") : TEXT(""), bSteal);
		return;
	}
	if (Command == TEXT("clear"))
	{
		const TArray<FCECrimeRecord> Crimes = Body->GetProgression().Crimes;
		for (const FCECrimeRecord& R : Crimes)
		{
			Body->SetCrimeGold(R.Faction.ToKey(), 0, 0, false);
			Body->SetCrimeEnemy(R.Faction.ToKey(), false);
		}
		UE_LOG(LogCommonwealth, Log, TEXT("crime: cleared %d"), Crimes.Num());
		return;
	}
	for (const FCECrimeRecord& R : Body->GetProgression().Crimes)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("crime: %s gold %d + %d violent%s, forgiven day %.2f"), *R.Faction.ToKey().ToString(), R.GoldNonViolent, R.GoldViolent,
			R.bEnemy ? TEXT(", enemy") : TEXT(""), R.ForgiveDay);
	}
	for (const FCEStolenItem& S : Body->GetProgression().Stolen)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("crime: stolen %d %s from %s"), S.Count, *S.Item.ToKey().ToString(), *S.Owner.ToKey().ToString());
	}
	UE_LOG(LogCommonwealth, Log, TEXT("crime: %d factions, %d stolen kinds"), Body->GetProgression().Crimes.Num(), Body->GetProgression().Stolen.Num());
}
