// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FCEGameData;

/**
 * Pipboy Tabs (PipboyTabs.dll): extra Pip-Boy tabs other mods describe in PBT/*.ini - a list of forms on the STAT
 * page (PageNumberToInsert 0) or DATA (2), each row's text, value, description and Vault Boy picture from the forms.
 * Without the DLL there are none, whatever .ini files lie about.
 *
 * Tab types: 1, forms (an AVIF its name, description and the player's value; a GLOB its value, its text and
 * description from SecondList's entry at the same place); 2, the same with the value shown as StringArray's entry;
 * 3, notes (messages: a list and their text). Type 0 is the SKILLS tab Pipboy Tabs makes itself for LevelUpMenuEx
 * (PRKF.dll): the skills (AVIFs) PRKF/*.ini SkillsList names, the player's values (out of overrideMaxSkillsValue if set). FilterList (actor values or globals, entry for entry): 0 hides an
 * entry, 2 marks it. MaxValueList shows "value/max"; Precision the decimals.
 */
namespace CEPipBoyTabs
{
	struct FTab
	{
		FString Id, Name;
		int32 Page = 0;
		int32 Type = 1;
		bool bListOnly = false;
		FFormKey First, Second, Filter, MaxValues;
		/** Further lists read as FirstList, after it (the skills tab: every PRKF file's SkillsList). */
		TArray<FFormKey> MoreFirst;
		/** A maximum shown after every value ("value/max"), 0 for none. */
		int32 FixedMax = 0;
		TArray<FString> Strings;
		int32 Precision = -1;
	};

	struct FRow
	{
		FString Text, Value, Description;
		/** Its picture's movie (Interface/Components/VaultBoys/...), empty if there's none. */
		FString Picture;
		bool bMarked = false;
	};

	/** The tabs for a page (0 STAT, 2 DATA), in the order their files sort; empty without PipboyTabs.dll. */
	TArray<const FTab*> TabsFor(const FCEGameData& Data, int32 Page);
	/** A tab's rows now. ValueOf: an actor value's (the player's) or a global's value. */
	TArray<FRow> RowsOf(const FCEGameData& Data, const FTab& Tab, TFunctionRef<float(const FFormKey& Form, bool bActorValue)> ValueOf);
}
