// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class FCEGameData;

/**
 * High Heels System (HHS, an F4SE plugin), done by the engine when the mod is installed: an actor wearing shoes with a
 * heel height stands that much higher, so the heels rest on the ground instead of sinking into it. Heights come from
 * text files named after the worn model (F4SE/Plugins/HHS/<model file name>.txt, "Height=11"), in game units, and
 * from scripts (HHS.psc's natives); the mod's settings (MCM/Config/FO4HHS/settings.ini, its MCM overrides) say who gets
 * them and when they're dropped (sitting in some furniture, swimming). Written from the mod's settings file, its
 * height files and its script declarations only.
 */
struct CEWORLD_API FCEHeelSettings
{
	/** The mod is installed (its HHS script is in the data). Off: nobody is raised. */
	bool bInstalled = false;
	bool bPlayer = true;
	bool bNPCs = true;
	/** 0 both, 1 female, 2 male. */
	int32 Gender = 0;
	/** 0 any race; 1 races listed; 2 human skeletons; 3 either. */
	int32 RaceMode = 3;
	/** Race editor IDs (lower case). */
	TSet<FString> Races;
	/** 0 never dropped in furniture; 1 dropped in furniture with one of FurnitureKeywords; 2 dropped in any. */
	int32 FurnitureMode = 1;
	/** Keyword editor IDs (lower case). */
	TSet<FString> FurnitureKeywords;
	/** Heights from the text files. */
	bool bTextFiles = true;
	/** Dropped while swimming. */
	bool bSwimming = true;

	/** Whether this actor gets heights at all. */
	bool Allows(bool bPlayerActor, bool bFemale, const FString& RaceEditorId, bool bHumanSkeleton) const;
	/** Whether sitting in this furniture (its keywords' editor IDs) drops the height. */
	bool DropsIn(bool bInFurniture, TConstArrayView<FString> Keywords) const;
};

namespace CEWorld
{
	/** The load order's HHS settings: the mod's defaults, its MCM settings file, then the player's changes (Saved/MCM). */
	CEWORLD_API FCEHeelSettings ReadHeelSettings(const FCEGameData& Data);
	/** The height (game units) the worn models raise an actor by: the largest of their text files; 0 for none. */
	CEWORLD_API float WornHeelHeight(const FCEGameData& Data, TConstArrayView<FString> Models);
	/** A height file's text ("Height=11.0", any case); false if it has none. */
	CEWORLD_API bool ParseHeelText(const FString& Text, float& OutHeight);
}
