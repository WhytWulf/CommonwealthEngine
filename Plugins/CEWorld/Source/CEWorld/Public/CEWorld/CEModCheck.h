// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CEGameData.h"

/**
 * What the setup screen shows before any game data loads: each enabled mod of a setup and how well this engine can
 * play it. Read from the mod folders alone (plugin headers, F4SE plugin DLLs, compiled scripts' native declarations),
 * so it takes seconds, not the minutes a full load takes.
 *
 * - A plugin whose masters aren't in the load order is a problem (the original game won't start with it either).
 * - An F4SE plugin DLL can't run here. Those this engine has built in (Config: [CommonwealthEngine.ModSupport]
 *   BuiltIn=) or doesn't need (NotNeeded=: fixes and tweaks for the original engine) are fine. Any other is judged by
 *   the native functions its scripts declare, against those this build implements (written by the script VM to
 *   ImplementedNativesFile each time scripts start): all of them is fine, some is partly supported, none (or a DLL
 *   with no scripts) is unsupported.
 * - Scripts that declare natives without a DLL (an extender's scripts packaged apart) are judged the same way; a
 *   mod's copies of the base game's scripts count only the natives the base game's own copy lacks.
 * - The last mod audit of the setup (modaudit) adds its findings as notes.
 */
struct CEWORLD_API FCEModCheck
{
	enum class EStatus : uint8 { Ok, BuiltIn, NotNeeded, Partial, Unsupported, Problem, Num };
	static const TCHAR* StatusName(EStatus Status);

	struct FMod
	{
		FString Name;
		EStatus Status = EStatus::Ok;
		FString Note;
		TArray<FString> Plugins;
		TArray<FString> Dlls;
		/** Native functions its scripts add, and how many of them this build implements. */
		int32 Natives = 0;
		int32 ImplementedNatives = 0;
		/** Its plugins had script errors or never-started quests in the setup's last mod audit. */
		bool bAuditIssues = false;
		/** The audit found only the mod's own known script problems (ones the original game has too): not a problem here. */
		bool bAuditOwnOnly = false;
	};

	/** "MyFallout4Instance, profile Default", or "Fallout 4". */
	FString SetupName;
	FString Error;
	/** In Mod Organizer's list order (lowest priority first, as its window shows them). */
	TArray<FMod> Mods;
	int32 ActivePlugins = 0;
	/** Load-order troubles not owned by one mod: active plugins no mod or the game provides. */
	TArray<FString> LoadOrderProblems;
	/** Whether this build's natives list was there to judge scripts by (it's written the first time scripts run). */
	bool bNativesKnown = false;

	int32 Count(EStatus Status) const;

	/** Saved/ImplementedNatives.txt: "class.function" per line. */
	static FString ImplementedNativesFile();

	/** Any thread. Progress(done, total) as mods are read; stops early (partial result) when *Cancel turns true. */
	static FCEModCheck Run(const FCEGameData::FSource& Source, TFunction<void(int32, int32)> Progress = nullptr, const TAtomic<bool>* Cancel = nullptr);
};
