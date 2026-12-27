// SPDX-License-Identifier: MIT
// Hits: their damage worked out as the original game does, from the game data (settings, damage types, body parts,
// apparel and its mods, weapons' instances, perks), so a load order's changes to any of those count. See
// CEWorld/CEDamage.h for the resistance curve.
#include "CECharacter.h"
#include "CECombatSetup.h"
#include "CEPlayerController.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/IConsoleManager.h"
#include "CEData/Conditions.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/ActorRecords.h"
#include "CEData/ItemRecords.h"
#include "CEData/PerkRecords.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	FFormKey Av(uint32 Id) { return FFormKey(FName(TEXT("Fallout4.esm")), Id); }
	const FFormKey StrengthValue = Av(0x2C2);
	const FFormKey UnarmedDamageValue = Av(0x2DF);
	const FFormKey RadsValue = Av(0x2E1);
	const FFormKey HealthValueKey = Av(0x2D4);
	/** Survival mode's damage multipliers (1.5 and 2 unless it changes them). */
	const FFormKey OutgoingDamageMultValue = Av(0x849);
	const FFormKey IncomingDamageMultValue = Av(0x84A);
	constexpr uint32 FirstSpecialValue = 0x2C2;

	// Perk entry points (FO4's numbering) used here beyond EPerkEntryPoint's.
	enum : uint8
	{
		EpCritChance = 1, EpCritDamageMult = 2, EpIncomingLimbDamage = 4, EpEnemyCritChance = 17, EpSneakAttackMult = 18,
		EpPowerAttackDamage = 28, EpTargetDamageResistance = 37, EpTypedAttackDamage = 93, EpTypedIncomingDamage = 94,
		EpPlayerExplosionDamage = 99, EpOutgoingLimbDamage = 115, EpIncomingExplosionDamage = 124
	};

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

	/** The body part a shot's line passes nearest (its node's bone), of those a hit can land on; null: none known. */
	/** Deadeye (Deadeye.dll, its Deadeye.esp's race and ammo lists, its Deadeye.ini): one-shot headshots by race tier
	 *  against ammo tier (a helmet raises the tier), shotguns up close, criticals a tier up, and head destruction (a
	 *  head already crippled dies to the next head hit). The rules follow the mod's description and ini. */
	struct FCEDeadeye
	{
		bool bOn = false;
		TMap<FString, int32> Ini;
		TSet<FFormKey> Races[6]; // weak, moderate, strong, powerful, robot, ignore
		TSet<FFormKey> AmmoModerate, AmmoStrong;
		int32 Int(const TCHAR* Key, int32 Default) const { const int32* V = Ini.Find(Key); return V ? *V : Default; }
		bool Flag(const TCHAR* Key, bool bDefault) const { return Int(Key, bDefault ? 1 : 0) != 0; }
	};

	const FCEDeadeye& DeadeyeOf(const TSharedPtr<const FCEGameData>& DataPtr)
	{
		const FCEGameData& Data = *DataPtr;
		// Game thread only (hits are dealt there); rebuilt when the game data changes.
		static TWeakPtr<const FCEGameData> For;
		static TSharedPtr<FCEDeadeye> Cached;
		if (Cached && For.Pin() == DataPtr) return *Cached;
		Cached = MakeShared<FCEDeadeye>();
		For = DataPtr;
		if (!Data.HasF4sePlugin(TEXT("Deadeye.dll"))) return *Cached;
		auto List = [&Data](const TCHAR* EditorId, TSet<FFormKey>& Out)
		{
			const FFormKey Key = Data.GetDatabase().FindByEditorId(CEData::MakeTag("FLST"), EditorId);
			FRecordData R;
			FString Error;
			TArray<FFormKey> Forms;
			if (Key.IsNull() || !Data.GetDatabase().Read(Key, R, Error) || !CEData::DecodeFormList(R, Forms)) return false;
			Out.Append(Forms);
			return true;
		};
		static const TCHAR* RaceLists[] = { TEXT("Deadeye_Race_Weak"), TEXT("Deadeye_Race_Moderate"), TEXT("Deadeye_Race_Strong"), TEXT("Deadeye_Race_Powerful"),
			TEXT("Deadeye_Race_Robot"), TEXT("Deadeye_Race_Ignore") };
		bool bAny = false;
		for (int32 I = 0; I < 6; ++I) bAny |= List(RaceLists[I], Cached->Races[I]);
		List(TEXT("Deadeye_Ammo_Moderate"), Cached->AmmoModerate);
		List(TEXT("Deadeye_Ammo_Strong"), Cached->AmmoStrong);
		for (const TPair<FString, FString>& Pair : Data.ReadF4sePluginIni(TEXT("Deadeye.ini")))
		{
			FString Key = Pair.Key;
			if (Key.RemoveFromStart(TEXT("settings."))) Cached->Ini.Add(Key, FCString::Atoi(*Pair.Value));
		}
		Cached->bOn = bAny && Cached->Flag(TEXT("ienable"), true);
		UE_LOG(LogCEWorld, Log, TEXT("Deadeye: %s (%d weak, %d moderate, %d strong, %d powerful, %d robot races)"), Cached->bOn ? TEXT("on") : TEXT("off"),
			Cached->Races[0].Num(), Cached->Races[1].Num(), Cached->Races[2].Num(), Cached->Races[3].Num(), Cached->Races[4].Num());
		return *Cached;
	}

	const FBodyPartInfo* PartStruck(const ACECharacter& Victim, const TArray<FBodyPartInfo>& Parts, const FVector& From, const FVector& To)
	{
		const USkeletalMeshComponent* Mesh = Victim.GetMesh();
		if (!Mesh || !Mesh->GetSkeletalMeshAsset()) return nullptr;
		const FBodyPartInfo* Best = nullptr;
		double BestDistance = TNumericLimits<double>::Max();
		for (const FBodyPartInfo& P : Parts)
		{
			if (!P.IsTarget() || P.Node.IsEmpty()) continue;
			const FName Bone(*P.Node);
			if (Mesh->GetBoneIndex(Bone) == INDEX_NONE) continue;
			const FVector At = Mesh->GetBoneLocation(Bone);
			const double D = FMath::PointDistToSegment(At, From, To);
			if (D < BestDistance) { BestDistance = D; Best = &P; }
		}
		return Best;
	}
}

float ACECharacter::CombatValue(const FFormKey& Value) const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FFormKey Me = GetScriptReference();
	// What scripts, effects and abilities changed (their current value over their base), and what its equipment
	// gives (armour piercing's ArmorPenetration, a legendary's value).
	const float Changed = (Scripts ? Scripts->GetActorValue(Me, Value) - Scripts->GetActorBaseValue(Me, Value) : 0.f) + GetEquipmentEffects().ValueOf(Value);
	if (!IsNpc() && Value.Plugin == FName(TEXT("Fallout4.esm")) && Value.LocalId >= FirstSpecialValue && Value.LocalId < FirstSpecialValue + 7)
	{
		const int32 Index = int32(Value.LocalId - FirstSpecialValue);
		return float(Special.IsValidIndex(Index) ? Special[Index] : 1) + Changed;
	}
	if (CombatSetup)
	{
		for (const TPair<FFormKey, float>& V : CombatSetup->Values) if (V.Key == Value) return V.Value + Changed;
	}
	return (Scripts ? Scripts->GetActorBaseValue(Me, Value) : 0.f) + Changed;
}

TOptional<float> ACECharacter::CombatConditionValue(const FCondition& C) const
{
	switch (C.Function)
	{
	case 14: if (IsActionPointsValue(C.Param1Form)) return ActionPointsNow(); return CombatValue(C.Param1Form); // GetValue
	case 277: return IsActionPointsValue(C.Param1Form) ? GetActionPointsMax() : CombatValue(C.Param1Form); // GetBaseValue
	case 682: return GetEquipmentEffects().Keywords.Contains(C.Param1Form) ? 1.f : 0.f; // WornHasKeyword (a legendary's)
	case 286: return IsSneaking() ? 1.f : 0.f; // IsSneaking
	case 25: return GetVelocity().Size2D() > 10.0 ? 1.f : 0.f; // IsMoving
	case 568: return IsSprintingNow() ? 1.f : 0.f; // IsSprinting
	case 569: return IsAiming() && !IsAimingDownSights() ? 1.f : 0.f; // IsBlocking
	case 430: return HealthMax > 0.f ? Health / HealthMax : 0.f; // GetHealthPercentage
	case 289: return (IsNpc() ? CombatTarget.IsValid() : IsPlayerInCombat()) ? 1.f : 0.f; // IsInCombat
	default: return TOptional<float>();
	}
}

float ACECharacter::ResistedMagnitude(const FFormKey& ResistValue, float Magnitude) const
{
	const TSharedPtr<const FCEGameData> Data = DamageGameDataOf(*this);
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Data || !Scripts || ResistValue.IsNull() || Magnitude <= 0.f) return Magnitude;
	// The game's damage types (dtElectrical..dtPhysical): the one resisted by this value.
	for (uint32 Id = 0x60A80; Id <= 0x60A87; ++Id)
	{
		const CEWorld::FCEDamageTypeInfo Type = CEWorld::DescribeDamageType(*Data, Av(Id));
		if (Type.Resistance != ResistValue || Type.SettingName.IsEmpty()) continue;
		auto Setting = [Scripts](const FString& Name, float Default) { return Scripts->GetGameSettingFloat(Name, Default); };
		const FString& N = Type.SettingName;
		const CEWorld::FCEResistCurve Curve{ Setting(TEXT("f") + N + TEXT("DamageFactor"), 0.15f), Setting(TEXT("f") + N + TEXT("ArmorDmgReductionExp"), 0.365f),
			Setting(TEXT("f") + N + TEXT("MinDamageReduction"), 0.05f), Setting(TEXT("f") + N + TEXT("MaxDamageReduction"), 0.99f) };
		const float Resist = CombatValue(ResistValue) + GetEquipmentEffects().ResistanceTo(Type.Type);
		const float Through = CEWorld::ResistedDamage(Magnitude, Resist, Curve);
		if (DamageLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: effect %s %.2f vs %.0f -> %.2f"), *GetScriptReference().ToString(), *N, Magnitude, Resist, Through);
		return Through;
	}
	return Magnitude;
}

void ACECharacter::TickRadiation()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const float Stored = Scripts->GetActorValue(GetScriptReference(), RadsValue);
	// (Saves from before Rads was taken the right way round can have it below 0: RadAway added, food took away.)
	if (Stored < 0.f) Scripts->SetActorCurrentValue(GetScriptReference(), RadsValue, 0.f);
	const float NewRads = FMath::Max(0.f, Stored);
	const float Taken = bRadsSynced ? NewRads - Rads : 0.f;
	if (Taken > 0.f) LastIrradiatedTime = GetWorld()->GetTimeSeconds();
	Rads = NewRads;
	bRadsSynced = true;
	if (Rads >= 1000.f)
	{
		Health = 0.f;
		Kill(nullptr);
		return;
	}
	const float Ceiling = GetHealthCeiling();
	// Ghoulish (Set Rads To Heal): radiation taken mends that share of it in health, up to what the rads leave.
	if (Taken > 0.f && Health < Ceiling)
	{
		const FFormKey Self[] = { GetScriptReference() };
		const float Share = ApplyPerks(uint8(EPerkEntryPoint::SetRadsToHeal), 0.f, Self);
		if (Share > 0.f)
		{
			const float Healed = FMath::Min(Ceiling, Health + Taken * Share);
			if (DamageLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %.2f rads taken heal %.2f (x%.2f)"), *GetScriptReference().ToString(), Taken, Healed - Health, Share);
			Health = Healed;
			Scripts->SetActorCurrentValue(GetScriptReference(), HealthValueKey, Health);
		}
	}
	if (Health > Ceiling)
	{
		if (DamageLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %.0f rads: health %.1f down to %.1f of %.0f"), *GetScriptReference().ToString(), Rads, Health, Ceiling, HealthMax);
		Health = Ceiling;
		Scripts->SetActorCurrentValue(GetScriptReference(), HealthValueKey, Health);
	}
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
	const FFormKey IncomingTabs[] = { Attacker, Hit.Weapon };
	auto Total = [&Parts]() { float T = 0.f; for (const TPair<FFormKey, float>& P : Parts) T += P.Value; return T; };
	const float Base = Total();
	// The weapon as its wielder has it: its mods (keywords for perks on it, critical multiplier and effect, enchantments).
	FItemRecordInfo Weapon;
	const bool bWeapon = bAttacker && Data && !Hit.Weapon.IsNull() && CEWorld::ReadItem(*Data, Hit.Weapon, Weapon) && Weapon.Kind == EItemKind::Weapon;
	if (bWeapon) CEWorld::ApplyWeaponMods(*Data, Weapon, Source->ItemModsOf(Hit.Weapon));
	if (bWeapon) Source->ApplyWeaponEdit(Hit.Weapon, Weapon);
	const TArray<FFormKey>* WeaponKeywords = bWeapon ? &Weapon.Keywords : nullptr;

	// ---- the attacker's side: everything that scales what it deals
	float Mult = 1.f;
	bool bSneak = false, bCrit = false;
	float SneakMult = 1.f;
	FString Factors;
	auto Note = [&Factors](const TCHAR* What, float By) { if (By != 1.f) Factors += FString::Printf(TEXT(" %s x%.2f"), What, By); };
	auto ScaleBy = [&](uint8 EntryPoint, const TCHAR* What)
	{
		const float Was = Total() * Mult;
		if (Was <= 0.f) return;
		const float By = Source->ApplyPerks(EntryPoint, Was, AttackTabs, WeaponKeywords) / Was;
		Mult *= By;
		Note(What, By);
	};
	if (bAttacker)
	{
		// Fists and claws: the attacker's Unarmed Damage value on top (perks raise it).
		if (Hit.bUnarmed)
		{
			const float Unarmed = Source->CombatValue(UnarmedDamageValue);
			if (Unarmed > 0.f)
			{
				Parts[0].Value += Unarmed;
				Factors += FString::Printf(TEXT(" unarmed +%.1f"), Unarmed);
			}
		}
		// Melee and unarmed: Strength (fDamageStrengthBase + Strength * fDamageStrengthMult: +10% a point).
		if (Hit.bMelee)
		{
			const float Strength = FMath::Max(0.f, Setting(TEXT("fDamageStrengthBase"), 1.f) + Source->CombatValue(StrengthValue) * Setting(TEXT("fDamageStrengthMult"), 0.1f));
			Mult *= Strength;
			Note(TEXT("strength"), Strength);
		}
		// Perks (Mod Weapon Attack Damage, tabs: the weapon, the target): Gunslinger, Rifleman, Big Leagues, Iron Fist,
		// legendaries (through their perk), creatures' perks...
		ScaleBy(uint8(EPerkEntryPoint::ModWeaponAttackDamage), TEXT("perks"));
		if (Hit.bPowerAttack) ScaleBy(EpPowerAttackDamage, TEXT("power attack perks"));
		if (Hit.bExplosion && !Source->IsNpc()) ScaleBy(EpPlayerExplosionDamage, TEXT("explosion perks"));
		// A sneak attack (struck by a sneaker it hadn't noticed): the game's multiplier for the attack, then Ninja's.
		if (!Hit.bOverTime && !Hit.bExplosion && Source->IsSneaking() && !Source->IsDetectedBy(this))
		{
			float Sneak = !Hit.bMelee ? Setting(TEXT("fCombatSneakGunMult"), 2.f)
				: Hit.bUnarmed ? Setting(TEXT("fCombatSneakHandMult"), 3.f) : Setting(TEXT("fCombatDamageBonusMeleeSneakingMult"), 3.f);
			Sneak = FMath::Max(1.f, Source->ApplyPerks(EpSneakAttackMult, Sneak, AttackTabs, WeaponKeywords));
			Mult *= Sneak;
			Note(TEXT("sneak"), Sneak);
			bSneak = true;
			SneakMult = Sneak;
		}
		// A critical: one asked for (VATS's, `crit`), else the chance perks and chems give (Mod My Critical Hit Chance on
		// the attacker, Mod Enemy Critical Hit Chance on this one; percent). Its damage: the weapon's critical multiplier
		// (CRDT, mods), raised by Better Criticals (Mod My Critical Hit Damage Mult).
		if (!Hit.bOverTime && !Hit.bExplosion)
		{
			bCrit = Hit.bCritical || Source->bNextHitCritical;
			Source->bNextHitCritical = false;
			if (!bCrit)
			{
				const float Chance = Source->ApplyPerks(EpCritChance, 0.f, AttackTabs, WeaponKeywords) + ApplyPerks(EpEnemyCritChance, 0.f, IncomingTabs);
				bCrit = Chance > 0.f && FMath::FRand() * 100.f < Chance;
			}
			if (bCrit)
			{
				const float Crit = FMath::Max(1.f, Source->ApplyPerks(EpCritDamageMult, bWeapon ? Weapon.CritDamageMult : 2.f, AttackTabs, WeaponKeywords));
				Mult *= Crit;
				Note(TEXT("critical"), Crit);
			}
		}
	}
	// Difficulty: what the player deals to others, what others (and the world) deal to the player. Survival mode (6)
	// uses the players' HC_OutgoingDamageMult / HC_IncomingDamageMult values instead.
	const int32 Difficulty = CEWorld::GetDifficulty();
	const FString Suffix = CEWorld::DifficultySuffix(Difficulty);
	const bool bByPlayer = bAttacker && !Source->IsNpc() && IsNpc(), bToPlayer = !IsNpc() && (!Source || Source->IsNpc());
	if (bByPlayer) { const float D = Setting(TEXT("fDiffMultHPByPC") + Suffix, CEWorld::DefaultDifficultyMult(Difficulty, true)); Mult *= D; Note(TEXT("difficulty"), D); }
	if (bToPlayer) { const float D = Setting(TEXT("fDiffMultHPToPC") + Suffix, CEWorld::DefaultDifficultyMult(Difficulty, false)); Mult *= D; Note(TEXT("difficulty"), D); }
	if (Difficulty == 6)
	{
		if (bByPlayer) { const float Out = Source->CombatValue(OutgoingDamageMultValue); if (Out > 0.f) { Mult *= Out; Note(TEXT("survival"), Out); } }
		if (bToPlayer) { const float In = CombatValue(IncomingDamageMultValue); if (In > 0.f) { Mult *= In; Note(TEXT("survival"), In); } }
	}
	// Where it lands (a shot's line; blows and blasts strike the body): the part's damage multiplier (a head's).
	const FBodyPartInfo* Part = Hit.bHasLine && CombatSetup ? PartStruck(*this, CombatSetup->BodyParts, Hit.LineFrom, Hit.LineTo) : nullptr;
	if (Part && Part->DamageMult > 0.f)
	{
		Mult *= Part->DamageMult;
		Note(*Part->Node, Part->DamageMult);
	}

	// ---- this one's side: each type against its resistance (actor value + apparel), on the game's curve
	const CEWorld::FCEEquipmentEffects& Worn = GetEquipmentEffects();
	const CEWorld::FCEResistCurve Physical{ Setting(TEXT("fPhysicalDamageFactor"), 0.15f), Setting(TEXT("fPhysicalArmorDmgReductionExp"), 0.365f),
		Setting(TEXT("fPhysicalMinDamageReduction"), 0.05f), Setting(TEXT("fPhysicalMaxDamageReduction"), 0.99f) };
	float HealthDamage = 0.f, RadsTaken = 0.f;
	FString Detail;
	for (const TPair<FFormKey, float>& P : Parts)
	{
		float Dealt = P.Value * Mult;
		CEWorld::FCEDamageTypeInfo Type;
		float Resist = 0.f;
		if (Data)
		{
			Type = CEWorld::DescribeDamageType(*Data, P.Key);
			Resist = CombatValue(Type.Resistance) + Worn.ResistanceTo(P.Key);
		}
		if (bAttacker)
		{
			// Perks on one type (Mod Typed Weapon Attack Damage, tabs: the weapon, the type, the target: Nuclear
			// Physicist's radiation), and those that pierce armour (Mod Target Damage Resistance: Rifleman, armour
			// piercing mods' ArmorPenetration, Penetrator...).
			const FFormKey TypedTabs[] = { Hit.Weapon, Type.Type, Me };
			Dealt = FMath::Max(0.f, Source->ApplyPerks(EpTypedAttackDamage, Dealt, TypedTabs, WeaponKeywords));
			Resist = Source->ApplyPerks(EpTargetDamageResistance, Resist, AttackTabs, WeaponKeywords);
		}
		const FString& N = Type.SettingName;
		const CEWorld::FCEResistCurve Curve{ Setting(TEXT("f") + N + TEXT("DamageFactor"), Physical.Factor), Setting(TEXT("f") + N + TEXT("ArmorDmgReductionExp"), Physical.Exponent),
			Setting(TEXT("f") + N + TEXT("MinDamageReduction"), Physical.MinReduction), Setting(TEXT("f") + N + TEXT("MaxDamageReduction"), Physical.MaxReduction) };
		float Through = CEWorld::ResistedDamage(Dealt, Resist, Curve);
		// This one's perks on the type (Mod Typed Incoming Weapon Damage, tabs: the attacker, the weapon, the type).
		const FFormKey TypedIncomingTabs[] = { Attacker, Hit.Weapon, Type.Type };
		Through = FMath::Max(0.f, ApplyPerks(EpTypedIncomingDamage, Through, TypedIncomingTabs));
		// Power armour keeping a type out entirely (Bastion's Other Damage Shielding).
		if (Through > 0.f && PowerArmorBlocksDamageType(Type.Type, N)) Through = 0.f;
		// Radiation gives a player rads; others (who keep none) lose health to it.
		if (Type.bRadiation && !IsNpc()) RadsTaken += Through; else HealthDamage += Through;
		if (DamageLog()) Detail += FString::Printf(TEXT(" %s %.1f vs %.0f -> %.1f;"), *N, Dealt, Resist, Through);
	}
	// This one's perks (Mod Incoming Weapon Damage, tabs: the attacker, the weapon; explosions their own).
	if (HealthDamage > 0.f) HealthDamage = FMath::Max(0.f, ApplyPerks(uint8(EPerkEntryPoint::ModIncomingWeaponDamage), HealthDamage, IncomingTabs));
	if (Hit.bExplosion && HealthDamage > 0.f) HealthDamage = FMath::Max(0.f, ApplyPerks(EpIncomingExplosionDamage, HealthDamage, IncomingTabs));
	// Power armour: the piece struck wears down; Bastion's shielding.
	{
		// (Penetration goes by the weapon fired even with no one firing it: a trap's, a test's.)
		FItemRecordInfo Fired;
		const FItemRecordInfo* ByWeapon = bWeapon ? &Weapon : Data && !Hit.Weapon.IsNull() && CEWorld::ReadItem(*Data, Hit.Weapon, Fired) && Fired.Kind == EItemKind::Weapon ? &Fired : nullptr;
		HealthDamage = PowerArmorTakeHit(HealthDamage, Part, ByWeapon);
	}
	if (DamageLog())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: struck by %s with %s: %.1f base x%.2f (%s)%s%s -> %.1f health, %.1f rads"), *Me.ToString(),
			Source ? *Attacker.ToString() : TEXT("nothing"), Hit.Weapon.IsNull() ? TEXT("-") : *Hit.Weapon.ToString(), Base, Mult, *Factors.TrimStart(),
			bSneak ? TEXT(" (sneak attack)") : TEXT(""), *Detail, HealthDamage, RadsTaken);
	}
	ACEPlayerController* SourcePC = bAttacker && !Source->IsNpc() ? Cast<ACEPlayerController>(Source->GetController()) : nullptr;
	// The game's notices for the attacker (its sSuccessfulSneakAttack* and sCriticalStrike texts), unless No Attack
	// Messages (GLXRM_NoAttackMessages.dll) is installed.
	if (SourcePC && (bSneak || bCrit) && Scripts)
	{
		const TSharedPtr<const FCEGameData> Game = Scripts->GameData();
		if (Game && Game->HasF4sePlugin(TEXT("GLXRM_NoAttackMessages.dll"))) SourcePC = nullptr;
	}
	auto Text = [Scripts](const TCHAR* Name, const TCHAR* Fallback) { const FString T = Scripts ? Scripts->GetGameSettingString(Name) : FString(); return T.IsEmpty() ? FString(Fallback) : T; };
	if (bSneak)
	{
		Source->Alert(this, 0.6f);
		if (SourcePC) SourcePC->ClientNotification(FString::Printf(TEXT("%s %.1f%s"), *Text(TEXT("sSuccessfulSneakAttackMain"), TEXT("Sneak attack!")), SneakMult,
			*Text(TEXT("sSuccessfulSneakAttackEnd"), TEXT("x damage"))));
	}
	if (bCrit && SourcePC) SourcePC->ClientNotification(Text(TEXT("sCriticalStrike"), TEXT("Critical hit!")));
	if (RadsTaken > 0.f && Scripts)
	{
		Scripts->SetActorCurrentValue(Me, RadsValue, Scripts->GetActorValue(Me, RadsValue) + RadsTaken);
		TickRadiation();
	}
	// Deadeye: a deadly headshot (see FCEDeadeye).
	bool bDeadeyeBurst = false;
	if (bAttacker && bWeapon && Part && Part->IsHead() && HealthDamage > 0.f && Data && (IsNpc() || DeadeyeOf(Data).Flag(TEXT("iplayerheadshot"), false)))
	{
		const FCEDeadeye& Dead = DeadeyeOf(Data);
		const FFormKey Race = Appearance.Race.ToKey();
		int32 Tier = -1;
		for (int32 I = 0; I < 5; ++I) if (Dead.Races[I].Contains(Race)) { Tier = I; break; }
		auto Has = [&Weapon](uint32 Id) { return Weapon.Keywords.Contains(FFormKey(FName(TEXT("Fallout4.esm")), Id)); };
		const bool bEnergy = Has(0x092A84) || Has(0x092A85);
		const bool bBallistic = !bEnergy && Has(0x092A86);
		const bool bShotgun = Has(0x226454), bGauss = Has(0x226456);
		if (Dead.bOn && !Dead.Races[5].Contains(Race) && (bEnergy || bBallistic))
		{
			if (Tier < 0 && Dead.Flag(bEnergy ? TEXT("iallownonegroupedracesasweakenergy") : TEXT("iallownonegroupedracesasweakballistic"), true)) Tier = 0;
			const bool bRobot = Tier == 4, bPowerful = Tier == 3;
			// A helmet (slot 30) rated over the threshold against this weapon's kind puts a race a tier up.
			bool bHelmet = false;
			if (Dead.Flag(TEXT("ihelmetprotection"), true))
			{
				for (const FCEFormRef& Apparel : Appearance.Worn)
				{
					FItemRecordInfo Item;
					if (!CEWorld::ReadItem(*Data, Apparel.ToKey(), Item) || !(Item.Slots & 1)) continue;
					int32 Rating = Item.ArmorRating;
					if (bEnergy)
					{
						Rating = 0;
						for (const TPair<FFormKey, int32>& T : Item.DamageTypes) if (T.Key == FFormKey(FName(TEXT("Fallout4.esm")), 0x060A81)) Rating += T.Value;
					}
					bHelmet |= Rating >= Dead.Int(bEnergy ? TEXT("ihelmetthresholdenergy") : TEXT("ihelmetthresholdrating"), 7);
				}
			}
			const int32 RaceTier = Tier + (bHelmet && Tier < 3 ? 1 : 0);
			int32 AmmoTier = Dead.AmmoStrong.Contains(Weapon.Ammo) ? 2 : Dead.AmmoModerate.Contains(Weapon.Ammo) ? 1 : 0;
			if (bCrit && Dead.Flag(TEXT("icriticalheadshots"), true) && (!bPowerful || Dead.Flag(TEXT("icriticalheadshotsallowpowerful"), false))) ++AmmoTier;
			const TCHAR* Kind = bEnergy ? TEXT("energy") : TEXT("ballistic");
			bool bKill = false;
			FString Why;
			// One shot.
			if (Tier >= 0 && !bRobot && Dead.Flag(*FString::Printf(TEXT("iheadshot%s"), Kind), true)
				&& (!bPowerful || Dead.Flag(*FString::Printf(TEXT("iheadshot%sallowpowerful"), Kind), false)))
			{
				const float Range = Hit.bHasLine ? FVector::Dist(Hit.LineFrom, GetActorLocation()) : 0.f;
				bKill = bPowerful ? AmmoTier >= 3 || (AmmoTier >= 2 && !bHelmet) : AmmoTier >= RaceTier;
				if (!bKill && bShotgun && Hit.bHasLine) bKill = (RaceTier == 0 && Range <= 800.f) || (RaceTier == 1 && Range <= 330.f);
				// A helmet still saves its wearer now and then.
				if (bKill && bHelmet && FMath::RandRange(0, 99) < Dead.Int(TEXT("iheadshotprotectedchance"), 15)) bKill = false;
				if (bKill) Why = TEXT("headshot");
			}
			// Head destruction: the head was already crippled.
			if (!bKill && !Part->Condition.IsNull() && Scripts && Scripts->GetActorValue(Me, Part->Condition) <= 0.f
				&& Dead.Flag(*FString::Printf(TEXT("iheaddestruction%s"), Kind), !bBallistic)
				&& (!bPowerful || Dead.Flag(*FString::Printf(TEXT("iheaddestruction%sallowpowerful"), Kind), false))
				&& (!bRobot || bEnergy || (bGauss ? Dead.Flag(TEXT("iheaddestructionballisticgaussallowrobots"), true) : Dead.Flag(TEXT("iheaddestructionballisticallowrobots"), false))))
			{
				bKill = true;
				Why = TEXT("head destroyed");
			}
			if (bKill)
			{
				HealthDamage = FMath::Max(HealthDamage, Health + 1.f);
				// Its dismember effect (iDismember): head destruction always; headshots by lasers, strong rounds on weak
				// races, shotguns up close.
				bDeadeyeBurst = Dead.Flag(TEXT("idismember"), true) && Part->CanSever()
					&& (Why != TEXT("headshot") || bEnergy || (AmmoTier >= 2 && Tier == 0) || bShotgun);
				if (DamageLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: Deadeye %s (race tier %d%s, ammo tier %d)"), *Me.ToString(), *Why, Tier, bHelmet ? TEXT(" +helmet") : TEXT(""), AmmoTier);
			}
		}
	}
	// The limb struck: its condition (the part's actor value, 100 whole) wears down by the damage over its share of
	// health; at 0 it's crippled (perks: Mod Outgoing / Incoming Limb Damage; players' fCombatPlayerLimbDamageMult).
	bool bLimbBroken = false;
	if (Part && !Part->Condition.IsNull() && Part->HealthPercent > 0 && HealthDamage > 0.f && Scripts && HealthMax > 0.f)
	{
		float Limb = HealthDamage * (IsNpc() ? 1.f : Setting(TEXT("fCombatPlayerLimbDamageMult"), 1.f));
		if (bAttacker) Limb = Source->ApplyPerks(EpOutgoingLimbDamage, Limb, AttackTabs, WeaponKeywords);
		Limb = ApplyPerks(EpIncomingLimbDamage, Limb, IncomingTabs);
		const float Was = Scripts->GetActorValue(Me, Part->Condition);
		const float Now = FMath::Max(0.f, Was - Limb * 100.f / (HealthMax * Part->HealthPercent / 100.f));
		Scripts->SetActorCurrentValue(Me, Part->Condition, Now);
		bLimbBroken = Now <= 0.f;
		if (Was > 0.f && Now <= 0.f)
		{
			if (DamageLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %s crippled"), *Me.ToString(), *Part->Node);
			if (!IsNpc())
			{
				if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetController())) PC->ClientNotification(FString::Printf(TEXT("Crippled: %s"), *Part->Node));
			}
		}
	}
	// Dynamic Dismember System, if installed: what breaking this limb does (a destroyed head can kill). Not on players:
	// the game never takes a player's limbs (they're crippled), and the mod's bleeding (15 a second for 999 s) then
	// killed the player again each time they got up (Save 0029, a bloatfly's bite).
	int32 DdsOutcome = -1;
	if (Part && bAttacker && IsNpc())
	{
		bool bKills = false;
		DdsOutcome = DynamicDismemberOutcome(*Part, Hit, bWeapon ? &Weapon : nullptr, bCrit, bLimbBroken, bKills);
		if (bKills) HealthDamage = FMath::Max(HealthDamage, Health + 1.f);
	}
	// A blow struck into a block: Blocking Overhaul's AP cost and recoil (its perk lessened the damage above).
	if (bAttacker) ResolveBlockedBlow(Hit, Source);
	// Even a hit armour stops entirely is a hit (it angers, scripts hear of it).
	ApplyDamage(FMath::Max(HealthDamage, 0.01f), Source, Hit.Weapon, Hit.bOverTime);
	if (!bDead && HealthDamage > 0.f) ReactToHit(Hit, Source, Part, HealthDamage / FMath::Max(HealthMax, 1.f));
	// A killing blow: Deadeye's burst head, else the part maybe cut off or blown apart.
	if (Part && CombatSetup)
	{
		const int32 PartIndex = int32(Part - CombatSetup->BodyParts.GetData());
		if (bDead && bDeadeyeBurst) Dismember(PartIndex, true);
		else if (DdsOutcome >= 0) ApplyDynamicDismember(PartIndex, DdsOutcome, Source);
		else if (bDead) MaybeDismemberOnDeath(Part, Hit.bExplosion, HealthDamage, bWeapon ? Weapon.OnHit : 0);
	}
	if (bDead || !Scripts || !bWeapon) return;
	// The weapon's enchantments (its own, its mods': a legendary's explosive or freezing rounds) on whoever it strikes;
	// those that give a perk work through the wielder's perks instead. A critical's effect too.
	for (const FFormKey& Ench : Weapon.Enchantments)
	{
		if (CEWorld::EnchantmentPerks(*Data, Ench).IsEmpty()) Scripts->CastSpell(Ench, Attacker, Me);
	}
	if (bCrit && !Weapon.CritEffect.IsNull()) Scripts->CastSpell(Weapon.CritEffect, Attacker, Me);
}
