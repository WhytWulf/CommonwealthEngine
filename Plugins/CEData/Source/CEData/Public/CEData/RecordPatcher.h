// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/RecordFilter.h"

class FFormDatabase;
struct FRecordData;

/**
 * One line of a RobCo Patcher config (F4SE/Plugins/RobCo_Patcher/<type>/*.ini): filters choosing records of one kind,
 * then changes to make to them, as "key=value" pairs joined by ':'.
 *
 *   filterByArmors=ASA.esp|0000864:keywordsToAdd=SkimpyArmorKeywordResource.esm|000026B1
 *   filterByLLs=Fallout4.esm|0005E8E5:addToLLs=MWIIGolf17.esp|EF000F9B~10~1~0
 *
 * Forms are "Plugin|hexid"; a load-order byte in the id is ignored (FE-prefixed ids are light plugin ids). The format
 * follows the mod's public documentation and its example files.
 */
struct CEDATA_API FRobCoRule
{
	/** The config folder: ammo, armor, formList, ingestible, leveledList, misc, npc, objectModification, race, weapon. */
	FString Type;
	TArray<TPair<FString, FString>> Pairs;
	FString Source;
	int32 Line = 0;
};

namespace CEData
{
	/** Every rule of one config file's text; lines it can't read go to OutProblems. Type: the config folder's name, or
	 *  empty to tell it from each line's filter. */
	CEDATA_API TArray<FRobCoRule> ParseRobCoIni(const FString& Text, const FString& Type, const FString& Source, TArray<FString>* OutProblems = nullptr);
	/** "Fallout4.esm|0001F276" as a form key; false for anything else. */
	CEDATA_API bool ParseRobCoFormRef(const FString& Text, FFormKey& Out);
}

/**
 * The RobCo Patcher configs of a load order, applied to records as they are read: every system reading a patched
 * armour, leveled list or race sees it as the patcher left it. Thread-safe after Build.
 */
class CEDATA_API FRecordPatcher : public IRecordFilter
{
public:
	/** Resolves the rules' forms (rules and entries naming forms that aren't loaded are dropped). */
	void Build(const FFormDatabase& Database, const TArray<FRobCoRule>& Rules, TArray<FString>* OutProblems = nullptr);
	bool IsEmpty() const { return Rules.IsEmpty(); }
	/** The most entries a leveled list may grow to (the game's 255 unless an engine fix lifts it). */
	int32 MaxLeveledEntries = 255;
	int32 NumRules() const { return Rules.Num(); }
	/** Changes a record read from its plugin the way the rules that pick it say. */
	virtual void Apply(const FFormDatabase& Database, FRecordData& Record) const override;

	enum class EOp : uint8
	{
		AddKeywords, AddAttachSlots, AddSpells, AddObjects, AddToLeveledList, AddToContainer, AddForms, RemoveForms,
		SetActorValues, AmmoDamage, AmmoProjectile, WeaponDamage, WeaponBashDamage, WeaponOutOfRangeMult, WeaponAmmo,
		WeaponProjectile, ArmorRating, FullName, WeightMultiply, OModReplaceForm,
	};
	struct FEntry
	{
		FFormKey Form;
		int32 Level = 1;
		int32 Count = 1;
		int32 ChanceNone = 0;
		float Min = 0.f;
		float Max = 0.f;
	};
	struct FOp
	{
		EOp Kind = EOp::AddKeywords;
		TArray<FEntry> Entries;
		float Value = 0.f;
		FString Text;
		FFormKey From;
		FFormKey To;
	};

private:
	struct FRule
	{
		TArray<uint32> Types;
		TSet<FFormKey> Forms;
		TSet<FFormKey> Excluded;
		TArray<FFormKey> KeywordsAll;
		TArray<FFormKey> KeywordsAny;
		TArray<FFormKey> KeywordsExcluded;
		TArray<FFormKey> Races;
		FFormKey AttachPoint;
		bool bHasComponent = false;
		bool bSkipNonPlayable = false;
		TArray<FOp> Ops;
	};
	TArray<FRule> Rules;
	TMap<FFormKey, TArray<int32>> ByForm;
	/** Rules choosing by something other than a form list (keywords, race, attach point) or picking every record. */
	TMap<uint32, TArray<int32>> ByType;

	bool Matches(const FRule& Rule, const FRecordData& Record) const;
};
