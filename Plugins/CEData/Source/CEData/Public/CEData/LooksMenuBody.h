// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * A body slider in the LooksMenu format (F4SE/Plugins/F4EE/Sliders/<plugin>/sliders.json, a list of these): the body
 * morph it sets (a morph name in the body's .tri files), its range and step, and the sex it's for. The name may be a
 * "$key" from any translation file.
 */
struct CEDATA_API FLooksSlider
{
	FString Name;
	FString Morph;
	float Minimum = 0.f;
	float Maximum = 1.f;
	float Interval = 0.01f;
	/** 0 male, 1 female, anything else either. */
	int32 Gender = -1;
	FString Plugin;

	bool Fits(bool bFemale) const { return Gender != (bFemale ? 0 : 1); }
};

/** A BodyGen template's morph: set to a random value between Minimum and Maximum (equal for a fixed one). */
struct CEDATA_API FBodyGenMorph
{
	FString Morph;
	float Minimum = 0.f;
	float Maximum = 0.f;
};

/**
 * BodyGen (F4SE/Plugins/F4EE/BodyGen/<plugin>/): templates.ini names sets of body morphs ("Name=Morph@0.1:0.3,
 * Morph2@1"); morphs.ini says which NPCs get which templates, one picked at random per NPC: "All|Female|HumanRace=A|B"
 * (every NPC of a sex and race, by the race's editor id) or "Plugin.esp|1A2B=A" (one NPC). '#' starts a comment.
 */
struct CEDATA_API FBodyGenRule
{
	/** For one NPC (Plugin + FormId, the id within the plugin) or for all of a sex and race. */
	bool bAll = true;
	/** 0 male, 1 female, -1 either. */
	int32 Gender = -1;
	/** Race editor id; empty for any. */
	FString Race;
	FString Plugin;
	uint32 FormId = 0;
	TArray<FString> Templates;
};

struct CEDATA_API FBodyGen
{
	TMap<FString, TArray<FBodyGenMorph>> Templates;
	/** In load order; rules for one NPC win over rules for all. */
	TArray<FBodyGenRule> Rules;

	/**
	 * The morphs BodyGen gives an NPC (its plugin and id within it, sex, race editor id): one template from the rules
	 * that match (all matching "all" rules pooled), its values picked by Seed. Empty if no rule matches.
	 */
	TArray<TPair<FString, float>> Pick(const FString& Plugin, uint32 FormId, bool bFemale, const FString& RaceEditorId, uint32 Seed) const;
};

namespace CEData
{
	/** Reads a sliders.json. False and OutError if it isn't the expected JSON. */
	CEDATA_API bool ParseLooksSliders(const FString& Json, const FString& Plugin, TArray<FLooksSlider>& Out, FString& OutError);
	/** Adds a templates.ini's templates (later files replace templates of the same name). */
	CEDATA_API void ParseBodyGenTemplates(const FString& Text, TMap<FString, TArray<FBodyGenMorph>>& Out);
	/** Adds a morphs.ini's rules. */
	CEDATA_API void ParseBodyGenMorphs(const FString& Text, TArray<FBodyGenRule>& Out);
}
