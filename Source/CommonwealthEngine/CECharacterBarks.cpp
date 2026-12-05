// SPDX-License-Identifier: MIT
// What people say in a fight: spotting a foe (NOTC), attacking (ATCK), being hit (HIT_), taunts (TAUT), running (FLEE),
// dying (DETH), the fight over (COTN). Each a line of that dialogue subtype that holds for them (their voice, faction,
// quest conditions), at the game's chances and gaps (fCombatSpeak*, fCombatDialogue*).

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"

namespace
{
	TAutoConsoleVariable<float> CVarHelloDistance(TEXT("ce.AI.HelloDistance"), 400.f, TEXT("How near (cm) a player passes for people to say hello (HELO); 0: never."));
	/** Anyone's last hello: one at a time about the player. */
	double GLastHelloAt = -1000.0;
	TAutoConsoleVariable<bool> CVarCombatBarks(TEXT("ce.Combat.Barks"), true, TEXT("People say combat lines (spotting, attacking, hit, taunts, fleeing, dying)."));
}

bool ACECharacter::Bark(const TCHAR* Subtype, ACECharacter* Target, float Chance, float MinGap)
{
	if (!HasAuthority() || !IsNpc() || !CVarCombatBarks.GetValueOnGameThread()) return false;
	const bool bDying = FCString::Strcmp(Subtype, TEXT("DETH")) == 0;
	if (bDead && !bDying) return false;
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now - LastBarkAt < MinGap || FMath::FRand() >= Chance) return false;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || GetScriptReference().IsNull() || FCString::Strlen(Subtype) != 4) return false;
	// (Not over what they're already saying, but a death cry cuts in.)
	if (!bDying && Scripts->IsSpeaking(GetScriptReference())) return false;
	const uint32 Tag = uint32(uint8(Subtype[0])) | (uint32(uint8(Subtype[1])) << 8) | (uint32(uint8(Subtype[2])) << 16) | (uint32(uint8(Subtype[3])) << 24);
	if (!Scripts->SayBark(GetScriptReference(), Tag, Target ? Target->GetScriptReference() : FFormKey())) return false;
	LastBarkAt = Now;
	return true;
}

void ACECharacter::TickCombatBarks(double Now, ACECharacter* Target)
{
	if (!Target || bDead) return;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	auto G = [Scripts](const TCHAR* Name, float Default) { return Scripts ? Scripts->GetGameSettingFloat(Name, Default) : Default; };
	const float Min = G(TEXT("fCombatDialogueTauntMinElapsedTime"), 15.f), Max = G(TEXT("fCombatDialogueTauntMaxElapsedTime"), 30.f);
	if (NextTauntAt <= 0.0) { NextTauntAt = Now + FMath::FRandRange(Min, Max); return; }
	if (Now < NextTauntAt) return;
	NextTauntAt = Now + FMath::FRandRange(Min, Max);
	Bark(TEXT("TAUT"), Target, G(TEXT("fCombatSpeakTauntChance"), 0.3f), 3.f);
}

void ACECharacter::BarkAttack(ACECharacter* Target)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || !Target) return;
	Bark(TEXT("ATCK"), Target, Scripts->GetGameSettingFloat(TEXT("fCombatSpeakAttackChance"), 0.6f),
		Scripts->GetGameSettingFloat(TEXT("fCombatDialogueAttackMinElapsedTime"), 5.f));
}

void ACECharacter::TickHello(double Now)
{
	if (!HasAuthority() || !IsNpc() || bDead || Now < NextHelloCheckAt) return;
	NextHelloCheckAt = Now + 0.5 + FMath::FRand() * 0.25;
	const float Distance = CVarHelloDistance.GetValueOnGameThread();
	if (GLastHelloAt > Now) GLastHelloAt = -1000.0; // (a new world's clock)
	if (Distance <= 0.f || Now < NextHelloAt || Now - GLastHelloAt < 4.0 || CombatTarget.IsValid() || IsUsingFurniture() || bBleedingOut) return;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || Scripts->IsPlayerInConversation() || Scripts->IsSpeaking(GetScriptReference())) return;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Player = *It;
		if (Player->IsNpc() || Player->IsDead() || IsHostileTo(*Player)) continue;
		if (FVector::Dist(Player->GetActorLocation(), GetActorLocation()) > Distance) continue;
		// In sight, and noticed (not a sneaker unseen).
		const bool bSees = CanSee(*Player), bDetected = Player->IsDetectedBy(this);
		if (!bSees || !bDetected)
		{
			UE_LOG(LogCEWorld, VeryVerbose, TEXT("Dialogue: %s doesn't greet %s (sees %d, noticed %d)"), *GetScriptReference().ToString(), *Player->GetScriptReference().ToString(), bSees ? 1 : 0, bDetected ? 1 : 0);
			continue;
		}
		// Not each time they pass (fAIHelloTimer between).
		NextHelloAt = Now + Scripts->GetGameSettingFloat(TEXT("fAIHelloTimer"), 30.f) * FMath::FRandRange(1.f, 2.f);
		if (Bark(TEXT("HELO"), Player)) GLastHelloAt = Now;
		else UE_LOG(LogCEWorld, Verbose, TEXT("Dialogue: %s has no hello for %s"), *GetScriptReference().ToString(), *Player->GetScriptReference().ToString());
		return;
	}
}
