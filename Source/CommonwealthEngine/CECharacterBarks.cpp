// SPDX-License-Identifier: MIT
// What people say in a fight: spotting a foe (NOTC), attacking (ATCK), being hit (HIT_), taunts (TAUT), running (FLEE),
// dying (DETH), the fight over (COTN). Each a line of that dialogue subtype that holds for them (their voice, faction,
// quest conditions), at the game's chances and gaps (fCombatSpeak*, fCombatDialogue*).

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CEScriptSubsystem.h"

namespace
{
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
