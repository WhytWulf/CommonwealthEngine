// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/RecordFilter.h"

class FFormDatabase;
struct FRecordData;

/**
 * One line of a Spell Perk Item Distributor file (Data/*_DISTR.ini): a form handed to the NPCs the filters pick.
 *
 *   Perk = REP_NPCFactionIndexPerk_004|NONE|BrotherhoodofSteelFaction
 *   Outfit = 0x062~Wasteland of Depravity Outfit Tweaks.esp|ActorTypeNPC|0x2F1E|NONE||NONE|NONE
 *
 * Fields after the form: string filters (editor IDs, keywords), form filters (factions, races, classes...), level,
 * traits, count, chance. In a filter, ',' separates alternatives, '+' joins parts that must all hold and '-' excludes.
 * The format follows the mod's public documentation.
 */
struct CEDATA_API FSpidRule
{
	FString Type;
	FString Form;
	/** String filters, form filters, level, traits, count, chance ("NONE" and missing ones empty). */
	TArray<FString> Fields;
	FString Source;
	int32 Line = 0;
};

namespace CEData
{
	CEDATA_API TArray<FSpidRule> ParseSpidIni(const FString& Text, const FString& Source, TArray<FString>* OutProblems = nullptr);
}

/** The distributions of a load order, applied to NPC records as they are read. Thread-safe after Build. */
class CEDATA_API FSpidDistributor : public IRecordFilter
{
public:
	void Build(const FFormDatabase& Database, const TArray<FSpidRule>& Rules, TArray<FString>* OutProblems = nullptr);
	bool IsEmpty() const { return Rules.IsEmpty(); }
	int32 NumRules() const { return Rules.Num(); }
	virtual void Apply(const FFormDatabase& Database, FRecordData& Record) const override;

	enum class EKind : uint8 { Keyword, Faction, Spell, Perk, Item, Outfit, SleepOutfit, DeathItem, Skin };
	struct FTerm
	{
		/** A form filter's form (with its record type), or a string filter's keyword. */
		FFormKey Form;
		uint32 FormType = 0;
		/** A string filter matched against the NPC's editor ID ("*" for "contains"). */
		FString Text;
		bool bWildcard = false;
	};
	/** Alternatives (any one holds), each a list of parts that must all hold; and exclusions (none may hold). */
	struct FFilter
	{
		TArray<TArray<FTerm>> Any;
		TArray<FTerm> None;
		bool IsEmpty() const { return Any.IsEmpty() && None.IsEmpty(); }
	};

private:
	struct FRule
	{
		EKind Kind = EKind::Item;
		FFormKey Form;
		FFilter Strings;
		FFilter Forms;
		int32 MinLevel = 0;
		int32 MaxLevel = 0;
		/** Sex: 0 any, 1 male, 2 female. Unique/summonable/leveled: 0 any, 1 must, 2 must not. */
		uint8 Sex = 0;
		uint8 Unique = 0;
		uint8 Summonable = 0;
		uint8 Leveled = 0;
		int32 CountMin = 1;
		int32 CountMax = 1;
		float Chance = 100.f;
		int32 Index = 0;
	};
	TArray<FRule> Rules;

	struct FNpc;
	bool Matches(const FRule& Rule, const FNpc& Npc) const;
};
