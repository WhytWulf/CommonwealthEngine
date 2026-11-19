// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * What combat needs from actor, race and faction records: how aggressive an actor is and how near others may come,
 * its factions and their reactions, its attacks (behaviour events with damage and chance) and unarmed weapon.
 * Layouts follow public community documentation (xEdit's FO4 definitions), checked against Fallout4.esm's radroaches.
 */

/** One attack (ATKD + ATKE): the behaviour event that starts it, its damage multiplier and how often it's picked. */
struct CEDATA_API FActorAttack
{
	FString Event;
	float DamageMult = 1.f;
	float Chance = 1.f;
	FFormKey Spell;
	uint32 Flags = 0;
	/** Degrees: how far off the attacker's facing the target may be when it starts, and when it lands. */
	float AttackAngle = 0.f;
	float StrikeAngle = 35.f;
	float Stagger = 0.f;
	FFormKey AttackType;
	float Knockdown = 0.f;
	float RecoveryTime = 1.f;
};

/** An actor base's combat side (NPC_). */
struct CEDATA_API FNpcCombatInfo
{
	/** AIDT: 0 unaggressive, 1 aggressive (attacks enemies), 2 very aggressive (and neutrals), 3 frenzied (anyone). */
	uint8 Aggression = 0;
	/** 0 cowardly .. 4 foolhardy. */
	uint8 Confidence = 2;
	/** 0 helps nobody, 1 allies, 2 friends and allies. */
	uint8 Assistance = 0;
	/** Aggro radius behaviour: warns others off, attacks those who come closer (game units), aggressive or not. */
	bool bAggroRadius = false;
	uint32 WarnRadius = 0, WarnAttackRadius = 0, AttackRadius = 0;
	/** SNAM: factions and ranks. */
	TArray<TPair<FFormKey, int8>> Factions;
	/** CRIF: the faction crimes it sees are reported to (a town's: CrimeDiamondCity). */
	FFormKey CrimeFaction;
	/** PRPS: actor values (health, SPECIAL...). */
	TArray<TPair<FFormKey, float>> Values;
	/** ACBS level (a multiplier of the player's, x1000, when bPcLevelMult). */
	int16 Level = 1;
	bool bPcLevelMult = false;
	bool bEssential = false;
	bool bProtected = false;
	/** DNAM: the health the editor worked out for it. */
	uint16 CalculatedHealth = 0;
	FFormKey Race;
	/** ATKR: the race whose attacks it uses (none: its own race's). */
	FFormKey AttackRace;
	/** Its own attacks (rare: most come from the race). */
	TArray<FActorAttack> Attacks;
};

/** A race's combat side. */
struct CEDATA_API FRaceCombatInfo
{
	/** UNWP: the weapon it fights with bare-handed (a radroach's bite). */
	FFormKey UnarmedWeapon;
	TArray<FActorAttack> Attacks;
	TArray<TPair<FFormKey, float>> Values;
};

enum class EFactionReaction : uint8 { Neutral = 0, Enemy = 1, Ally = 2, Friend = 3 };

/** Crimes, as factions tell them apart (CRVA's values, DATA's ignore flags; the game's sCrimeType* names). */
enum class ECrimeType : uint8 { Steal = 0, Pickpocket = 1, Trespass = 2, Assault = 3, Murder = 4 };

/** A faction's reactions to others (XNAM), and how it treats crime (DATA flags, CRVA). */
struct CEDATA_API FFactionInfo
{
	FFormKey Form;
	FString EditorId;
	TArray<TPair<FFormKey, EFactionReaction>> Relations;
	/** DATA: 0x40 tracks crime; 0x80 / 0x100 / 0x200 / 0x400 / 0x2000 ignore murder / assault / stealing / trespass / pickpocketing; 0x8000 can own things. */
	uint32 Flags = 0;
	/** CRVA: whether members arrest, attack on sight, and the crime gold each crime adds (stealing: the value times StealMult). */
	bool bArrest = false;
	bool bAttackOnSight = false;
	uint16 MurderGold = 0, AssaultGold = 0, TrespassGold = 0, PickpocketGold = 0, EscapeGold = 0;
	float StealMult = 0.f;
	bool TracksCrime() const { return (Flags & 0x40) != 0; }
	bool Ignores(ECrimeType Crime) const
	{
		static constexpr uint32 Bits[] = { 0x200, 0x2000, 0x400, 0x100, 0x80 };
		return (Flags & Bits[uint8(Crime)]) != 0;
	}
	/** The crime gold a crime adds (Value: what was stolen is worth). */
	int32 CrimeGold(ECrimeType Crime, int32 Value) const
	{
		switch (Crime)
		{
		case ECrimeType::Steal: return FMath::RoundToInt(float(Value) * StealMult);
		case ECrimeType::Pickpocket: return PickpocketGold;
		case ECrimeType::Trespass: return TrespassGold;
		case ECrimeType::Assault: return AssaultGold;
		default: return MurderGold;
		}
	}
	/** Its reaction to Other; Neutral if it has none. */
	EFactionReaction ReactionTo(const FFormKey& Other) const
	{
		for (const TPair<FFormKey, EFactionReaction>& R : Relations) if (R.Key == Other) return R.Value;
		return EFactionReaction::Neutral;
	}
};

namespace CEData
{
	CEDATA_API bool DecodeNpcCombat(const FRecordData& Record, FNpcCombatInfo& Out);
	CEDATA_API bool DecodeRaceCombat(const FRecordData& Record, FRaceCombatInfo& Out);
	CEDATA_API bool DecodeFaction(const FRecordData& Record, FFactionInfo& Out);
	/**
	 * XOWN (a reference's or a cell's): its owner (an NPC_ or a FACT) and whether taking it is no crime (the flags
	 * byte's bit 0). False if it has none.
	 */
	CEDATA_API bool DecodeOwnership(const FRecordData& Record, FFormKey& OutOwner, bool& bOutNoCrime);
	/** A value from PRPS pairs (Default if absent). */
	CEDATA_API float FindValue(const TArray<TPair<FFormKey, float>>& Values, const FFormKey& Value, float Default);
}
