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

struct FLooksPreset;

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
	/** Its types: the index of the face group (FCECharGenOptions::FaceGroups) whose presets it takes, else INDEX_NONE. */
	int32 FaceGroup = INDEX_NONE;
	/** The face sliders it moves (FCECharGenSlider::Key). */
	TArray<uint32> Sliders;
	/** The head part kind it colours (EHeadPartType: 2 eyes), else -1. */
	int32 HeadPart = -1;
	/** The tint group it colours (an index in FCECharGenOptions::TintGroups), else INDEX_NONE (the skin tone). */
	int32 TintGroup = INDEX_NONE;
	/** The face bones it moves (where it is on the face, for picking it with the mouse). */
	TArray<FName> Bones;
};

/** A colour a tint option can take: its template index (FCETint::Template), name and colour (sRGB). */
struct CEWORLD_API FCECharGenTintColor
{
	int16 Template = -1;
	FString Name;
	FLinearColor Color = FLinearColor::White;
};

/** A tint option in a group: its index (FCETint::Index), name, colours (none for details), and whether it's on/off only. */
struct CEWORLD_API FCECharGenTintOption
{
	uint16 Index = 0;
	FString Name;
	TArray<FCECharGenTintColor> Colors;
	bool bOnOff = false;
	/** What a newly set option starts at. */
	float Default = 1.f;
};

/** A tint group ("Skin Tone", "Makeup - Lips", "Dirt", "Face Tattoos"...). Several of its options can be set at once. */
struct CEWORLD_API FCECharGenTintGroup
{
	FString Name;
	TArray<FCECharGenTintOption> Options;
};

/** A skin overlay (FLooksOverlay) on offer: its key (FCEAppearance::Overlays) and name. */
struct CEWORLD_API FCECharGenOverlay
{
	FString Key;
	FString Name;
};

/** A body slider on offer (FLooksSlider): the morph it sets, its name, range and step. */
struct CEWORLD_API FCECharGenBodySlider
{
	FString Morph;
	FString Name;
	float Minimum = 0.f;
	float Maximum = 1.f;
	float Step = 0.01f;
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
	/** The race's face tint groups for the sex (skin tone first). */
	TArray<FCECharGenTintGroup> TintGroups;
	/** Playable skin overlays for the sex from the loaded overlay mods, by name. */
	TArray<FCECharGenOverlay> Overlays;
	/** LooksMenu skin overrides for the sex (skin.json): keys (FCEAppearance::Skin) and names, in their sort order. */
	TArray<TPair<FString, FString>> Skins;
	/** LooksMenu presets for the sex: their names, and their index in FCEGameData::GetLooksPresets. */
	TArray<TPair<FString, int32>> LooksPresets;
	/** Body sliders for the sex (LooksMenu sliders.json), by name. */
	TArray<FCECharGenBodySlider> BodySliders;
};

namespace CEWorld
{
	CEWORLD_API FCECharGenOptions CharGenOptions(const FCEGameData& Data, const FFormKey& Race, bool bFemale);
	/** An appearance from a race's preset face (its head parts, body shape, hair colour), keeping what's worn. */
	CEWORLD_API FCEAppearance ApplyPreset(const FCEGameData& Data, const FCEAppearance& Current, const FFormKey& Preset);
	/**
	 * A LooksMenu preset applied to an appearance (its race and sex kept): head parts, hair colour, face shape and
	 * sculpt, tints, body shape and sliders, overlays. Forms and overlays from mods this machine lacks are skipped.
	 */
	CEWORLD_API FCEAppearance ApplyLooksPreset(const FCEGameData& Data, const FCEAppearance& Current, const FLooksPreset& Preset);
	/** The other way: an appearance as a LooksMenu preset named Name (what ApplyLooksPreset gives back the same). */
	CEWORLD_API FLooksPreset MakeLooksPreset(const FCEAppearance& Appearance, const FString& Name);
	/** Swaps in a head part: replaces the current part of its kind (or adds it); a null Part removes that kind. */
	CEWORLD_API void SetHeadPart(const FCEGameData& Data, FCEAppearance& Appearance, uint8 Type, const FFormKey& Part);
	/**
	 * The sculpt region under the cursor: of the face bones in reach (Distances: bone to its distance from the cursor,
	 * those facing the camera only), the nearest within MaxDistance, then of the regions moving it the one moving
	 * fewest bones ("Mouth - Bottom" rather than "Mouth - Corners"), the first listed of equals. INDEX_NONE if none.
	 */
	CEWORLD_API int32 PickFaceRegion(TConstArrayView<FCECharGenSculptRegion> Regions, const TMap<FName, float>& Distances, float MaxDistance);
	/** Picks a face group's preset (INDEX_NONE: none), clearing the group's others. */
	CEWORLD_API void SetFacePreset(const FCECharGenFaceGroup& Group, FCEAppearance& Appearance, int32 Preset);
	/** The face group's preset that's set, or INDEX_NONE. */
	CEWORLD_API int32 GetFacePreset(const FCECharGenFaceGroup& Group, const FCEAppearance& Appearance);
	/**
	 * Sets a tint option: a strength (0 removes it) and a colour (a template index from FCECharGenTintOption::Colors, or
	 * -1 to keep the current one, else the option's first).
	 */
	CEWORLD_API void SetTint(const FCECharGenTintOption& Option, FCEAppearance& Appearance, float Value, int16 Template = -1);
	/** Adds or removes a skin overlay. */
	CEWORLD_API void SetOverlay(FCEAppearance& Appearance, const FString& Key, bool bOn);
	/** The kind of a head part (EHeadPartType), or 0xFF if it can't be read. */
	CEWORLD_API uint8 HeadPartType(const FCEGameData& Data, const FFormKey& Part);
}
