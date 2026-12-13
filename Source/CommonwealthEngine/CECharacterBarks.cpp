// SPDX-License-Identifier: MIT
// What people say in a fight: spotting a foe (NOTC), attacking (ATCK), being hit (HIT_), taunts (TAUT), running (FLEE),
// dying (DETH), the fight over (COTN). Each a line of that dialogue subtype that holds for them (their voice, faction,
// quest conditions), at the game's chances and gaps (fCombatSpeak*, fCombatDialogue*). Out of a fight: hellos as a
// player passes (HELO), and people near each other striking up a conversation (the story manager's Actor Dialogue
// event, whose quests' scenes are the conversations; fAISocial*).

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEData/PluginHeader.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"

namespace
{
	TAutoConsoleVariable<bool> CVarHelloLog(TEXT("ce.AI.HelloLog"), false, TEXT("Log passing hellos, and those To Your Face holds back."));
	TAutoConsoleVariable<float> CVarHelloDistance(TEXT("ce.AI.HelloDistance"), 400.f, TEXT("How near (cm) a player passes for people to say hello (HELO); 0: never."));
	/** Anyone's last hello: one at a time about the player. */
	double GLastHelloAt = -1000.0;
	TAutoConsoleVariable<bool> CVarConversations(TEXT("ce.AI.Conversations"), true, TEXT("People near each other strike up conversations (the story manager's Actor Dialogue event)."));
	TAutoConsoleVariable<float> CVarConversationGap(TEXT("ce.AI.ConversationGap"), 10.f, TEXT("Least seconds between anyone's tries at starting a conversation."));
	/** Anyone's last try at a conversation. */
	double GLastSocialAt = -1000.0;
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

float ACECharacter::HelloFacingCone(const UCEScriptSubsystem& Scripts)
{
	// ToYourFaceFO4.dll present: its MaxDeviationAngle (an INI beside it if one's there, else 20); 0: no such rule.
	const TSharedPtr<const FCEGameData> Data = Scripts.GameData();
	if (!Data || !Data->HasF4sePlugin(TEXT("ToYourFaceFO4.dll"))) return 0.f;
	float Angle = 20.f;
	for (const TPair<FString, FString>& KV : Data->ReadF4sePluginIni(TEXT("ToYourFaceFO4.ini")))
	{
		if (KV.Key.EndsWith(TEXT("maxdeviationangle")) && !KV.Value.IsEmpty()) Angle = FCString::Atof(*KV.Value);
	}
	return FMath::Clamp(Angle, 1.f, 180.f);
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
	// (Not someone playing their part in a scene: the spouse broke into the prologue's talk after signing with a hello.)
	if (!Scripts->SceneOfActor(GetScriptReference()).IsNull()) return;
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
		// To Your Face (ToYourFaceFO4.dll): only someone in front of the player, within MaxDeviationAngle (20) of where
		// they face, says a passing hello.
		if (const float Cone = HelloFacingCone(*Scripts); Cone > 0.f)
		{
			const FVector To = (GetActorLocation() - Player->GetActorLocation()).GetSafeNormal2D();
			const FVector Facing = FRotator(0.0, Player->GetControlRotation().Yaw, 0.0).Vector();
			const double Off = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector::DotProduct(To, Facing), -1.0, 1.0)));
			if (Off > Cone)
			{
				if (CVarHelloLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Hello: %s holds back to %s (%.0f deg aside of where they face, To Your Face %.0f)"), *GetScriptReference().ToString(), *Player->GetScriptReference().ToString(), Off, Cone);
				continue;
			}
		}
		// Not each time they pass (fAIHelloTimer between).
		NextHelloAt = Now + Scripts->GetGameSettingFloat(TEXT("fAIHelloTimer"), 30.f) * FMath::FRandRange(1.f, 2.f);
		if (Bark(TEXT("HELO"), Player))
		{
			if (CVarHelloLog.GetValueOnGameThread())
			{
				const FVector To = (GetActorLocation() - Player->GetActorLocation()).GetSafeNormal2D();
				const double Off = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector::DotProduct(To, FRotator(0.0, Player->GetControlRotation().Yaw, 0.0).Vector()), -1.0, 1.0)));
				UE_LOG(LogCEWorld, Log, TEXT("Hello: %s greets %s (%.0f deg aside of where they face)"), *GetScriptReference().ToString(), *Player->GetScriptReference().ToString(), Off);
			}
			GLastHelloAt = Now;
			// (The story manager hears of it: Actor Hello, the greeter and the greeted.)
			Scripts->SendActorStoryEvent(CEData::MakeTag("AHEL"), GetScriptReference(), Player->GetScriptReference());
		}
		else UE_LOG(LogCEWorld, Verbose, TEXT("Dialogue: %s has no hello for %s"), *GetScriptReference().ToString(), *Player->GetScriptReference().ToString());
		return;
	}
}

bool ACECharacter::CanSocialize() const
{
	if (!IsNpc() || bDead || bBleedingOut || CombatTarget.IsValid() || IsPlayerCompanion() || GetScriptReference().IsNull()) return false;
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	return Scripts && Scripts->SceneOfActor(GetScriptReference()).IsNull() && !Scripts->IsSpeaking(GetScriptReference())
		&& !Scripts->PlayerConversationActors().Contains(GetScriptReference());
}

void ACECharacter::TickSocial(double Now)
{
	if (!HasAuthority() || !IsNpc() || !CVarConversations.GetValueOnGameThread()) return;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	auto G = [Scripts](const TCHAR* Name, float Default) { return Scripts->GetGameSettingFloat(Name, Default); };
	// Each by its own timer (fAISocialTimerForConversations*), the first some way into it.
	const float Min = G(TEXT("fAISocialTimerForConversationsMin"), 45.f), Max = FMath::Max(Min, G(TEXT("fAISocialTimerForConversationsMax"), 90.f));
	if (NextSocialAt <= 0.0) { NextSocialAt = Now + FMath::FRandRange(0.25f, 1.f) * FMath::FRandRange(Min, Max); return; }
	if (GLastSocialAt > Now) GLastSocialAt = -1000.0; // (a new world's clock)
	if (Now < NextSocialAt || Now - GLastSocialAt < CVarConversationGap.GetValueOnGameThread()) return;
	NextSocialAt = Now + FMath::FRandRange(Min, Max);
	if (!CanSocialize() || FMath::FRand() * 100.f >= G(TEXT("fAISocialchanceForConversation"), 100.f)) return;
	GLastSocialAt = Now;
	// Whoever's near (fAISocialRadiusToTriggerConversation, game units) and free to talk, the nearest first.
	const float Radius = G(TEXT("fAISocialRadiusToTriggerConversation"), 1500.f) * float(CEWorld::UnitsToCm);
	TArray<TPair<float, ACECharacter*>> Near;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Other = *It;
		if (Other == this || IsHostileTo(*Other)) continue;
		const float D = FVector::Dist(Other->GetActorLocation(), GetActorLocation());
		if (D <= Radius && Other->CanSocialize()) Near.Emplace(D, Other);
	}
	Near.Sort([](const TPair<float, ACECharacter*>& A, const TPair<float, ACECharacter*>& B) { return A.Key < B.Key; });
	const double Started = FPlatformTime::Seconds();
	for (int32 i = 0; i < FMath::Min(3, Near.Num()); ++i)
	{
		if (Scripts->SendActorStoryEvent(CEData::MakeTag("ADIA"), GetScriptReference(), Near[i].Value->GetScriptReference()))
		{
			UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s strikes up a conversation with %s (%.1f ms)"), *GetScriptReference().ToString(),
				*Near[i].Value->GetScriptReference().ToString(), (FPlatformTime::Seconds() - Started) * 1000.0);
			return;
		}
	}
	const double Ms = (FPlatformTime::Seconds() - Started) * 1000.0;
	if (Ms > 10.0) UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s has nothing to talk about with %d near (%.1f ms)"), *GetScriptReference().ToString(), Near.Num(), Ms);
}
