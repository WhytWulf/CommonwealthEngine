// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Saved sets of every mod's MCM settings, in the form MCM Settings Manager keeps them (its slots in
 * MCM/Settings/_MCMSettingsManager.ini, as modlists ship their own presets): per slot a name and the data, written
 * "<[chars=N;bytes=M]{Mod:{ini:{Section:{name:value}},glb:{Plugin.esp:{hex id:value}},prp:{Plugin.esp:{hex id:{Property:value}}},hot:{id:"key;mods"}}}>"
 * and split over sSettingsSlot<n>_0, _1... when long. Values are numbers, or quoted strings with \ escapes.
 */
struct CEDATA_API FMcmPresetNode
{
	FString Key;
	/** A value's text (unescaped); empty for an object. */
	FString Value;
	bool bString = false;
	bool bObject = false;
	/** An object's members, in order. */
	TArray<FMcmPresetNode> Children;

	const FMcmPresetNode* Find(const FString& Name) const
	{
		return Children.FindByPredicate([&Name](const FMcmPresetNode& N) { return N.Key.Equals(Name, ESearchCase::IgnoreCase); });
	}
	FMcmPresetNode& FindOrAdd(const FString& Name);
};

struct CEDATA_API FMcmPreset
{
	int32 Slot = 0;
	FString Name;
	/** Seconds since 1970 (iSettingsSlotTime<n>; 0 if not kept). */
	int64 Time = 0;
	/** One child per mod (by MCM mod name). */
	FMcmPresetNode Mods;
};

namespace CEData
{
	/** "<[chars=..;bytes=..]{...}>" (the header and brackets optional). False (with a reason) if it isn't one. */
	CEDATA_API bool ParseMcmPresetData(const FString& Text, FMcmPresetNode& OutMods, FString& OutError);
	/** The same form back, header included. */
	CEDATA_API FString WriteMcmPresetData(const FMcmPresetNode& Mods);
	/**
	 * The slots in MCM Settings Manager's settings, keyed as MCM's ini settings are ("ssettingsslot1_0:mcmsettingsmanager",
	 * any case). Slots without data are left out; ordered by slot.
	 */
	CEDATA_API TArray<FMcmPreset> ReadMcmPresets(const TMap<FString, FString>& Settings);
	/** A slot as settings to write (name, time, the data in parts, emptied parts after them): "sSettingsSlot1_0" -> text. */
	CEDATA_API TArray<TPair<FString, FString>> WriteMcmPreset(const FMcmPreset& Preset, int32 OldParts);
	/** MCM's "Plugin.esp|800": the plugin and local id. False if it isn't one. */
	CEDATA_API bool ParseMcmForm(const FString& Text, FString& OutPlugin, uint32& OutId);
}
