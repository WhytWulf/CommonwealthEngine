// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/Conditions.h"

struct FRecordData;

/** Perk entry points this engine applies (the game's index, from public xEdit definitions). */
enum class EPerkEntryPoint : uint8
{
	ModExperience = 22,
	ModWeaponAttackDamage = 35,
	ModIncomingWeaponDamage = 36,
	ModBuyPrices = 8,
	ModLockpickSweetSpot = 59,
	ModSellPrices = 60,
	SetPlayerGateLockpick = 62,
	SetLockpickStartingArc = 63,
	SetLockpicksUnbreakable = 65,
	ModKillExperience = 82,
	ModLockpickingCrimeChance = 86,
	ModPickpocketChance = 56,
};

/**
 * One rank of a perk (PERK; each rank is a record of its own, NNAM the next). Its requirements are the record's own
 * conditions (CTDA before DATA) and the player level in DATA; what it does is its effects (PRKE...PRKF).
 */
struct CEDATA_API FPerkRecord
{
	struct FEffect
	{
		/** PRKE: 0 quest stage, 1 ability (a spell), 2 entry point. */
		uint8 Type = 0;
		uint8 Rank = 0;
		uint8 Priority = 0;
		/** Quest stage: the quest and stage; ability: the spell. */
		FFormKey Form;
		uint16 Stage = 0;
		/** Entry point: which, its function (1 set, 2 add, 3 multiply, 4 add range, 5 add actor value x, ...). */
		uint8 EntryPoint = 0;
		uint8 Function = 0;
		/** PRKC: conditions per tab (tab 0 the perk's owner; the others what the entry point names: a weapon, a target...). */
		TArray<TArray<FCondition>> Tabs;
		/** EPFT: 0 none, 1 float, 2 actor value + float / two floats, 3 leveled item, 4/5 spell, 6/7 text, 8 actor value + float. */
		uint8 ParamType = 0;
		float Value = 0.f;
		float Value2 = 0.f;
		/** A form parameter (actor value, spell, leveled item). */
		FFormKey ParamForm;
	};

	FString EditorId;
	/** DATA. */
	bool bTrait = false;
	uint8 Level = 0;
	uint8 NumRanks = 1;
	bool bPlayable = false;
	bool bHidden = false;
	/** Requirements (CTDA before DATA). */
	TArray<FCondition> Conditions;
	FFormKey Next;
	FFormKey Sound;
	/** FNAM: the Vault Boy movie (Components/VaultBoys/Perks/...). */
	FString Swf;
	/** The DESC field's index (localized plugins keep a string id there; the game data resolves it). */
	int32 DescriptionField = INDEX_NONE;
	TArray<FEffect> Effects;
};

namespace CEData
{
	CEDATA_API bool DecodePerk(const FRecordData& Record, FPerkRecord& Out);
}
