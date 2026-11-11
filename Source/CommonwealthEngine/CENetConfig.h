// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CESim/Protocol.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace CENet
{
	/**
	 * Shared (Tier 3) mods from "-CESharedMods=Name.esp:hash,Other.esm:hash".
	 * Temporary until the mod manager computes the list from the load order.
	 */
	inline TArray<CESim::FSharedMod> SharedModsFromCommandLine()
	{
		TArray<CESim::FSharedMod> Mods;
		FString Value;
		if (!FParse::Value(FCommandLine::Get(), TEXT("CESharedMods="), Value, false))
		{
			return Mods;
		}
		TArray<FString> Items;
		Value.ParseIntoArray(Items, TEXT(","));
		for (const FString& Item : Items)
		{
			FString Name, Hash;
			if (Item.Split(TEXT(":"), &Name, &Hash))
			{
				Mods.Add({ Name, FCString::Strtoui64(*Hash, nullptr, 10) });
			}
		}
		return Mods;
	}

	inline FString PlayerNameFromCommandLine(const TCHAR* Default)
	{
		FString Name;
		return FParse::Value(FCommandLine::Get(), TEXT("CEPlayerName="), Name) ? Name : FString(Default);
	}

	/** The value the scripted network test plays with. */
	inline CESim::FFieldKey TestQuestStage()
	{
		return { FFormKey(TEXT("Fallout4.esm"), 0x01ED75), CESim::Fields::QuestStage };
	}
}
