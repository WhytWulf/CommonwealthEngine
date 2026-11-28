// SPDX-License-Identifier: MIT
// Hits: their damage worked out as the original game does, from the game data (settings, damage types, apparel,
// perks), so a load order's changes to any of those count. See CEWorld/CEDamage.h for the resistance curve.
#include "CECharacter.h"
#include "CECombatSetup.h"
#include "CEPlayerController.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEData/PerkRecords.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	FFormKey Av(uint32 Id) { return FFormKey(FName(TEXT("Fallout4.esm")), Id); }
	const FFormKey StrengthValue = Av(0x2C2);
	const FFormKey UnarmedDamageValue = Av(0x2DF);
	const FFormKey RadsValue = Av(0x2E1);
	/** Survival mode's damage multipliers (1 unless it changes them). */
	const FFormKey OutgoingDamageMultValue = Av(0x849);
	const FFormKey IncomingDamageMultValue = Av(0x84A);
	constexpr uint32 FirstSpecial = 0x2C2;

	bool DamageLog()
	{
		static IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.Log"));
		return Var && Var->GetBool();
	}

	TSharedPtr<const FCEGameData> DamageGameDataOf(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
}

float ACECharacter::CombatValue(const FFormKey& Value) const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FFormKey Me = GetScriptReference();
	// What scripts, effects and abilities changed (their current value over their base).
	const float Changed = Scripts ? Scripts->GetActorValue(Me, Value) - Scripts->GetActorBaseValue(Me, Value) : 0.f;
	if (!IsNpc() && Value.Plugin == FName(TEXT("Fallout4.esm")) && Value.LocalId >= FirstSpecial && Value.LocalId < FirstSpecial + 7)
	{
		const int32 Index = int32(Value.LocalId - FirstSpecial);
		return float(Special.IsValidIndex(Index) ? Special[Index] : 1) + Changed;
	}
	if (CombatSetup)
	{
		for (const TPair<FFormKey, float>& V : CombatSetup->Values) if (V.Key == Value) return V.Value + Changed;
	}
	return Scripts ? Scripts->GetActorValue(Me, Value) : 0.f;
}

void ACECharacter::TakeHit(const FCEHit& Hit, ACECharacter* Source)
{
	if (!HasAuthority() || bDead) return;
	if (!CombatSetup) LoadCombat();
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = DamageGameDataOf(*this);
	auto Setting = [Scripts](const FString& Name, float Default) { return Scripts ? Scripts->GetGameSettingFloat(Name, Default) : Default; };
	TArray<TPair<FFormKey, float>> Parts;
	for (const TPair<FFormKey, float>& P : Hit.Damage)
	{
		if (P.Value * Hit.Scale > 0.f) Parts.Emplace(P.Key.IsNull() ? CEWorld::PhysicalDamageType() : P.Key, P.Value * Hit.Scale);
	}
	if (Parts.IsEmpty()) return;
	const FFormKey Me = GetScriptReference();
	const bool bAttacker = Source && Source != this;
	const FFormKey Attacker = Source ? Source->GetScriptReference() : FFormKey();
	const FFormKey AttackTabs[] = { Hit.Weapon, Me };
	auto Total = [&Parts]() { float T = 0.f; for (const TPair<FFormKey, float>& P : Parts) T += P.Value; return T; };
	const float Base = Total();

	// ---- the attacker's side: everything that scales what it deals
	float Mult = 1.f;
	bool bSneak = false;
	FString Factors;
	auto Note = [&Factors](const TCHAR* What, float By) { if (By != 1.f) Factors += FString::Printf(TEXT(" %s x%.2f"), What, By); };
	if (bAttacker)
	{
		// Fists and claws: the attacker's Unarmed Damage value on top (perks raise it).
		if (Hit.bUnarmed)
		{
			const float Unarmed = Source->CombatValue(UnarmedDamageValue);
			if (Unarmed > 0.f) Parts[0].Value += Unarmed;
		}
		// Melee and unarmed: Strength (fDamageStrengthBase + Strength * fDamageStrengthMult: +10% a point).
		if (Hit.bMelee)
		{
			const float Strength = FMath::Max(0.f, Setting(TEXT("fDamageStrengthBase"), 1.f) + Source->CombatValue(StrengthValue) * Setting(TEXT("fDamageStrengthMult"), 0.1f));
			Mult *= Strength;
			Note(TEXT("strength"), Strength);
		}
		// Perks (Mod Weapon Attack Damage, tabs: the weapon, the target): Gunslinger, Rifleman, Big Leagues, Iron Fist,
		// creatures' level perks...
		const float Before = Total() * Mult;
		if (Before > 0.f)
		{
			const float Perks = Source->ApplyPerks(uint8(EPerkEntryPoint::ModWeaponAttackDamage), Before, AttackTabs) / Before;
			Mult *= Perks;
			Note(TEXT("perks"), Perks);
		}
		if (Hit.bExplosion && !Source->IsNpc())
		{
			const float Was = Total() * Mult;
			if (Was > 0.f) Mult *= Source->ApplyPerks(99 /* Mod Player Explosion Damage */, Was, AttackTabs) / Was;
		}
		// A sneak attack (struck by a sneaker it hadn't noticed): the game's multiplier for the attack, then Ninja's.
		if (!Hit.bOverTime && !Hit.bExplosion && Source->IsSneaking() && !Source->IsDetectedBy(this))
		{
			float Sneak = !Hit.bMelee ? Setting(TEXT("fCombatSneakGunMult"), 2.f)
				: Hit.bUnarmed ? Setting(TEXT("fCombatSneakHandMult"), 3.f) : Setting(TEXT("fCombatDamageBonusMeleeSneakingMult"), 3.f);
			Sneak = Source->ApplyPerks(18 /* Mod Sneak Attack Mult */, Sneak, AttackTabs);
			Mult *= FMath::Max(1.f, Sneak);
			Note(TEXT("sneak"), FMath::Max(1.f, Sneak));
			bSneak = true;
		}
	}
	// Difficulty: what the player deals to others, what others (and the world) deal to the player. Survival mode (6)
	// uses the players' HC_OutgoingDamageMult / HC_IncomingDamageMult values instead (1.5 and 2 unless a mod or its
	// scripts change them).
	const int32 Difficulty = CEWorld::GetDifficulty();
	const FString Suffix = CEWorld::DifficultySuffix(Difficulty);
	const bool bByPlayer = bAttacker && !Source->IsNpc() && IsNpc(), bToPlayer = !IsNpc() && (!Source || Source->IsNpc());
	if (bByPlayer) { const float D = Setting(TEXT("fDiffMultHPByPC") + Suffix, CEWorld::DefaultDifficultyMult(Difficulty, true)); Mult *= D; Note(TEXT("difficulty"), D); }
	if (bToPlayer) { const float D = Setting(TEXT("fDiffMultHPToPC") + Suffix, CEWorld::DefaultDifficultyMult(Difficulty, false)); Mult *= D; Note(TEXT("difficulty"), D); }
	if (Difficulty == 6)
	{
		if (bByPlayer) { const float Out = Source->CombatValue(OutgoingDamageMultValue); if (Out > 0.f) Mult *= Out; }
		if (bToPlayer) { const float In = CombatValue(IncomingDamageMultValue); if (In > 0.f) Mult *= In; }
	}

	// ---- this one's side: each type against its resistance (actor value + apparel), on the game's curve
	TArray<FFormKey> Worn;
	for (const FCEFormRef& W : Appearance.Worn) Worn.Add(W.ToKey());
	const CEWorld::FCEResistCurve Physical{ Setting(TEXT("fPhysicalDamageFactor"), 0.15f), Setting(TEXT("fPhysicalArmorDmgReductionExp"), 0.365f),
		Setting(TEXT("fPhysicalMinDamageReduction"), 0.05f), Setting(TEXT("fPhysicalMaxDamageReduction"), 0.99f) };
	float HealthDamage = 0.f, Rads = 0.f;
	FString Detail;
	for (const TPair<FFormKey, float>& P : Parts)
	{
		const float Dealt = P.Value * Mult;
		CEWorld::FCEDamageTypeInfo Type;
		float Resist = 0.f;
		if (Data)
		{
			Type = CEWorld::DescribeDamageType(*Data, P.Key);
			Resist = CombatValue(Type.Resistance) + CEWorld::WornResistance(*Data, Worn, P.Key);
		}
		// Perks that pierce armour (Mod Target Damage Resistance: Rifleman, Gunslinger's ranks, Penetrator...).
		if (bAttacker) Resist = Source->ApplyPerks(37 /* Mod Target Damage Resistance */, Resist, AttackTabs);
		const FString& N = Type.SettingName;
		const CEWorld::FCEResistCurve Curve{ Setting(TEXT("f") + N + TEXT("DamageFactor"), Physical.Factor), Setting(TEXT("f") + N + TEXT("ArmorDmgReductionExp"), Physical.Exponent),
			Setting(TEXT("f") + N + TEXT("MinDamageReduction"), Physical.MinReduction), Setting(TEXT("f") + N + TEXT("MaxDamageReduction"), Physical.MaxReduction) };
		const float Through = CEWorld::ResistedDamage(Dealt, Resist, Curve);
		if (Type.bRadiation) Rads += Through; else HealthDamage += Through;
		if (DamageLog()) Detail += FString::Printf(TEXT(" %s %.1f vs %.0f -> %.1f;"), *N, Dealt, Resist, Through);
	}
	// This one's perks (Mod Incoming Weapon Damage, tabs: the attacker, the weapon; explosions their own).
	const FFormKey IncomingTabs[] = { Attacker, Hit.Weapon };
	if (HealthDamage > 0.f) HealthDamage = FMath::Max(0.f, ApplyPerks(uint8(EPerkEntryPoint::ModIncomingWeaponDamage), HealthDamage, IncomingTabs));
	if (Hit.bExplosion && HealthDamage > 0.f) HealthDamage = FMath::Max(0.f, ApplyPerks(124 /* Mod Incoming Explosion Damage */, HealthDamage, IncomingTabs));
	if (DamageLog())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: struck by %s with %s: %.1f base x%.2f (%s)%s%s -> %.1f health, %.1f rads"), *Me.ToString(),
			Source ? *Attacker.ToString() : TEXT("nothing"), Hit.Weapon.IsNull() ? TEXT("-") : *Hit.Weapon.ToString(), Base, Mult, *Factors.TrimStart(),
			bSneak ? TEXT(" (sneak attack)") : TEXT(""), *Detail, HealthDamage, Rads);
	}
	if (bSneak)
	{
		Source->Alert(this, 0.6f);
		if (!Source->IsNpc())
		{
			if (ACEPlayerController* SourcePC = Cast<ACEPlayerController>(Source->GetController())) SourcePC->ClientNotification(TEXT("Sneak attack!"));
		}
	}
	if (Rads > 0.f && Scripts) Scripts->SetActorCurrentValue(Me, RadsValue, Scripts->GetActorValue(Me, RadsValue) + Rads);
	// Even a hit armour stops entirely is a hit (it angers, scripts hear of it).
	ApplyDamage(FMath::Max(HealthDamage, 0.01f), Source, Hit.Weapon, Hit.bOverTime);
}
