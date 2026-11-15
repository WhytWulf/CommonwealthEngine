// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEWorld/CEAppearance.h"

class FCEGameData;

/** One choice in character creation: a form and the name shown for it. */
struct CEWORLD_API FCECharGenOption
{
	FFormKey Form;
	FString Name;
};

/** A face feature group ("Nose", "Eyes"...): its presets, each a morph key (FCEAppearance::Morphs) and a name. */
struct CEWORLD_API FCECharGenFaceGroup
{
	FString Name;
	TArray<uint32> Keys;
	TArray<FString> Names;
};

/** A two-way face slider: its morph key and a name. */
struct CEWORLD_API FCECharGenSlider
{
	uint32 Key = 0;
	FString Name;
};

/** A face sculpt region: its id, name, and which of its seven settings (position xyz, rotation xyz, scale) do anything. */
struct CEWORLD_API FCECharGenSculptRegion
{
	uint32 Id = 0;
	FString Name;
	bool bAxis[7] = {};
};

/**
 * What character creation offers, read from the load order (so races, presets, hairstyles and the like that mods add
 * are offered alongside the game's): playable races; for the chosen race and sex its presets, the playable head parts
 * of each kind that fit them, and its hair colours.
 */
struct CEWORLD_API FCECharGenOptions
{
	TArray<FCECharGenOption> Races;
	TArray<FCECharGenOption> Presets;
	/** By EHeadPartType (hair, facial hair, eyes, eyebrows, scars, face...). */
	TArray<FCECharGenOption> HeadParts[10];
	TArray<FCECharGenOption> HairColors;
	/** The race's face presets for the sex (one at most per group is set), and its sliders. */
	TArray<FCECharGenFaceGroup> FaceGroups;
	TArray<FCECharGenSlider> FaceSliders;
	/** The race's face sculpt regions for the sex (empty if it has no regions file). */
	TArray<FCECharGenSculptRegion> SculptRegions;
};

namespace CEWorld
{
	CEWORLD_API FCECharGenOptions CharGenOptions(const FCEGameData& Data, const FFormKey& Race, bool bFemale);
	/** An appearance from a race's preset face (its head parts, body shape, hair colour), keeping what's worn. */
	CEWORLD_API FCEAppearance ApplyPreset(const FCEGameData& Data, const FCEAppearance& Current, const FFormKey& Preset);
	/** Swaps in a head part: replaces the current part of its kind (or adds it); a null Part removes that kind. */
	CEWORLD_API void SetHeadPart(const FCEGameData& Data, FCEAppearance& Appearance, uint8 Type, const FFormKey& Part);
	/** Picks a face group's preset (INDEX_NONE: none), clearing the group's others. */
	CEWORLD_API void SetFacePreset(const FCECharGenFaceGroup& Group, FCEAppearance& Appearance, int32 Preset);
	/** The face group's preset that's set, or INDEX_NONE. */
	CEWORLD_API int32 GetFacePreset(const FCECharGenFaceGroup& Group, const FCEAppearance& Appearance);
	/** The kind of a head part (EHeadPartType), or 0xFF if it can't be read. */
	CEWORLD_API uint8 HeadPartType(const FCEGameData& Data, const FFormKey& Part);
}
