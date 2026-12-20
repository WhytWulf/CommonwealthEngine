// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * Instance naming rules (INNR): how a weapon's or armour's name reads with the mods on it ("Furious Long Hunting
 * Rifle"). Rulesets in order; each gives the text of its first name whose keywords the item has, "*" standing for the
 * item's own name. Layout as read from the records (UNAM target; per ruleset VNAM count, then names: WNAM text,
 * KSIZ/KWDA keywords, XNAM property test, YNAM index).
 */
struct CEDATA_API FNamingRules
{
	struct FName
	{
		/** WNAM's field index (a localized plugin keeps a string id there: the game data reads its text). */
		int32 TextField = INDEX_NONE;
		/** Inline text (plain plugins). */
		FString Text;
		TArray<FFormKey> Keywords;
		/** XNAM: a property test (value, which property, 0 >= 1 > 2 <= 3 < 4 =). */
		bool bHasProperty = false;
		float PropertyValue = 0.f;
		uint8 Property = 0;
		uint8 Op = 0;
		uint16 Index = 0;
	};
	struct FRuleset
	{
		TArray<FName> Names;
	};

	FString EditorId;
	/** UNAM: 0x1D armour, 0x2B weapon, ... */
	uint32 Target = 0;
	TArray<FRuleset> Rulesets;
};

namespace CEData
{
	CEDATA_API bool DecodeNamingRules(const FRecordData& Record, FNamingRules& Out);
}
