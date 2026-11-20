// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "HAL/CriticalSection.h"

class FFormDatabase;
struct FRecordData;

/**
 * One line of a Base Object Swapper file (Data/*_SWAP.ini): placed references of a base object (or one placed
 * reference) get another base, picked from a list, maybe only by chance and only in some places.
 *
 *   [Forms|LocTypeClearable]
 *   0x2BB46~[A0] KT_Framework.esm|_KT_DLC_BoardGame001,_KT_DLC_BoardGame002|NONE|chanceR(100)
 *
 * Forms are "0xID~Plugin" (the ID local to that plugin; "0x" optional) or editor IDs. The format follows the mod's
 * public documentation.
 */
struct CEDATA_API FBaseSwapRule
{
	/** [References] (one placed reference) rather than [Forms] (every reference of a base). */
	bool bReference = false;
	FString Original;
	TArray<FString> Swaps;
	/** Third field: transform changes ("NONE" for none). Not applied yet. */
	FString Properties;
	/** Percent (100 = always). chance(N) and chanceR(N) both roll per reference, the same way every load. */
	float Chance = 100.f;
	/** The section's conditions ("[Forms|A,B]"): the reference's cell, worldspace, location or location keyword
	 *  editor IDs; any one listed matches ("-X": not where X). */
	TArray<FString> Conditions;
	FString Source;
	int32 Line = 0;
};

namespace CEData
{
	/** Every rule of one *_SWAP.ini file's text; lines it can't read go to OutProblems. */
	CEDATA_API TArray<FBaseSwapRule> ParseBaseSwapIni(const FString& Text, const FString& Source, TArray<FString>* OutProblems = nullptr);
	/** "0x2BB46~Plugin.esm" / "0002FBE4~Fallout4.esm" as a form key; false for anything else (an editor ID). */
	CEDATA_API bool ParseSwapFormRef(const FString& Text, FFormKey& Out);
}

/** The swaps of a load order, ready to answer "what base does this placed reference use". Thread-safe. */
class CEDATA_API FBaseObjectSwapper
{
public:
	/** Resolves the rules' forms against the database (rules naming forms that aren't loaded are dropped). */
	void Build(const FFormDatabase& Database, const TArray<FBaseSwapRule>& Rules, TArray<FString>* OutProblems = nullptr);
	bool IsEmpty() const { return ByBase.IsEmpty() && ByReference.IsEmpty(); }
	int32 NumRules() const { return Rules.Num(); }
	/** The base a placed reference record uses instead of its own, null for its own. */
	FFormKey Swap(const FFormDatabase& Database, const FRecordData& Reference, const FFormKey& Base) const;

private:
	struct FRule
	{
		TArray<FFormKey> Swaps;
		float Chance = 100.f;
		TArray<FString> Required;
		TArray<FString> Excluded;
		int32 Index = 0;
	};
	TArray<FRule> Rules;
	TMap<FFormKey, TArray<int32>> ByBase;
	TMap<FFormKey, TArray<int32>> ByReference;

	/** Editor IDs (lower case) describing where a cell is: itself, its worldspace, its locations and their keywords. */
	TSharedRef<const TSet<FString>> PlaceOf(const FFormDatabase& Database, const FFormKey& Cell) const;
	mutable FCriticalSection Lock;
	mutable TMap<FFormKey, TSharedRef<const TSet<FString>>> Places;
};
