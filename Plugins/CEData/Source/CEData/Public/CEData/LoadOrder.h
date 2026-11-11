// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/PluginHeader.h"
#include "Templates/Function.h"

/** A problem found while building a load order. */
struct CEDATA_API FLoadOrderIssue
{
	enum class ESeverity : uint8
	{
		Warning,
		/** The plugin was not loaded. */
		Disabled,
	};

	ESeverity Severity = ESeverity::Warning;
	FString Plugin;
	FString Message;
};

/**
 * The resolved list of plugins the game loads, in order, with each plugin's
 * load-order slot. Built from any source (MO2 profile, the game's own
 * plugins.txt, or an explicit list), so it works for anyone's setup.
 *
 * Rules (matching the original game):
 *  - Implicit plugins (base game, DLC, installed Creation Club content) load
 *    first, in their fixed order, if present. Missing ones are skipped.
 *  - Then the active list, in its order. Duplicates are ignored.
 *  - Master plugins (ESM flag, .esm, .esl) load before non-masters; the
 *    order within each group is kept.
 *  - A plugin whose master is missing, disabled or loads after it is not
 *    loaded, and the reason is reported. This cascades to its dependents.
 *  - Full plugins get slots 00-FD; light plugins share FE with 4096 sub-slots.
 */
class CEDATA_API FLoadOrder
{
public:
	struct FEntry
	{
		FPluginHeader Header;
		FName Name;
		bool bImplicit = false;
		/** 0x00-0xFD for full plugins, otherwise INDEX_NONE. */
		int32 FullIndex = INDEX_NONE;
		/** 0x000-0xFFF for light plugins, otherwise INDEX_NONE. */
		int32 LightIndex = INDEX_NONE;

		bool IsLight() const { return LightIndex != INDEX_NONE; }
	};

	/** Reads a plugin's header by file name. Returns false if missing or unreadable. */
	using FHeaderReader = TFunctionRef<bool(const FString& FileName, FPluginHeader& Out, FString& OutError)>;

	/** Base game and DLC masters, in the game's fixed order. */
	static const TArray<FString>& BaseGamePlugins();

	/** Active plugins from a plugins.txt ("*Name.esp" = active). */
	static TArray<FString> ParsePluginsTxt(const FString& Content);

	/** Creation Club plugin list from Fallout4.ccc (one name per line). */
	static TArray<FString> ParseCccFile(const FString& Content);

	static FLoadOrder Build(const TArray<FString>& Implicit, const TArray<FString>& Active, FHeaderReader ReadHeader);

	int32 Num() const { return Entries.Num(); }
	const FEntry& operator[](int32 Index) const { return Entries[Index]; }
	const TArray<FEntry>& GetEntries() const { return Entries; }
	const TArray<FLoadOrderIssue>& GetIssues() const { return Issues; }
	int32 NumFull() const { return FullCount; }
	int32 NumLight() const { return LightCount; }

	/** Entry for a plugin file name (any case), or null if not loaded. */
	const FEntry* Find(FName Plugin) const;

	/** Runtime form ID (load-order slot in the top byte), or 0 if the plugin isn't loaded. */
	uint32 ToRuntimeId(const FFormKey& Key) const;
	/** Inverse of ToRuntimeId. Null key if the slot is unused. */
	FFormKey FromRuntimeId(uint32 RuntimeId) const;

private:
	TArray<FEntry> Entries;
	TArray<FLoadOrderIssue> Issues;
	TMap<FName, int32> ByName;
	TMap<int32, int32> ByFullIndex;
	TMap<int32, int32> ByLightIndex;
	int32 FullCount = 0;
	int32 LightCount = 0;
};
