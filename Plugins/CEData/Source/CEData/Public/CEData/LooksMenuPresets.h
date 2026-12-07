// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

/** A preset's face tint layer: the race's tint option index, its strength, and its colour (a template, or explicit). */
struct CEDATA_API FLooksPresetTint
{
	uint16 Index = 0;
	/** 1: a coloured layer; 2: a texture layer (strength only). */
	int32 Type = 1;
	float Percent = 100.f;
	/** The tint option's colour template ("ColorID"), or -1. */
	int32 ColorId = -1;
	/** Explicit colour (sRGB), when the template isn't found. */
	FColor Color = FColor::White;
};

/** A preset's skin overlay: by its id (FLooksOverlay::Id), with its drawing settings. */
struct CEDATA_API FLooksPresetOverlay
{
	FString Template;
	int32 Priority = 0;
	/** Tint colour and strength (A); A of 0: the overlay as it is. */
	FLinearColor Tint = FLinearColor::Transparent;
	FVector2f Offset = FVector2f::ZeroVector;
	FVector2f Scale = FVector2f(1.f, 1.f);
};

/**
 * A LooksMenu preset (F4SE/Plugins/F4EE/Presets/*.json): a whole character's look, as preset mods share them. Head
 * parts and hair colour are "Plugin|hexid" forms; face morph presets and sculpt regions by their ids (hex strings);
 * tints by option index; body shape as the three weights; body sliders by morph name; overlays by id; skin by a skin
 * override id. Read here only as data.
 */
struct CEDATA_API FLooksPreset
{
	FString Name;
	/** 0 male, 1 female. */
	int32 Gender = 1;
	TArray<FFormKey> HeadParts;
	FFormKey HairColor;
	/** Face morph preset and slider ids (as FCEAppearance::Morphs) and values. */
	TArray<TPair<uint32, float>> Morphs;
	/** Sculpt regions: id, then position (3), rotation (3), scale. */
	TArray<TPair<uint32, TArray<float>>> Regions;
	TArray<FLooksPresetTint> Tints;
	bool bHasWeight = false;
	/** Thin, muscular, large. */
	FVector3f Weight = FVector3f(1.f / 3.f, 1.f / 3.f, 1.f / 3.f);
	/** Whether it sets the body sliders (a null list leaves them be). */
	bool bHasBodyMorphs = false;
	TArray<TPair<FString, float>> BodyMorphs;
	bool bHasOverlays = false;
	TArray<FLooksPresetOverlay> Overlays;
	/** A skin override id (skin.json), or empty. */
	FString Skin;
};

/**
 * A skin override in LooksMenu's format (F4SE/Plugins/F4EE/Skin/<plugin>/skin.json, a list of these): a different skin
 * armour (body and hand models and their skin textures), rear-of-head part and face texture set. Forms as
 * "Plugin.esp|id" text, empty where it doesn't change one. Read here only as data.
 */
struct CEDATA_API FLooksSkin
{
	FString Id;
	FString Name;
	/** The plugin folder it came from. */
	FString Plugin;
	/** ARMO standing in for the race's skin. */
	FString Skin;
	/** TXST for the face, per sex (0 male, 1 female). */
	FString Face[2];
	/** HDPT standing in for the rear of the head, per sex. */
	FString HeadRear[2];
	/** 0 male, 1 female, 2 (or anything else) either. */
	int32 Gender = 2;
	int32 Sort = 0;

	bool Fits(bool bFemale) const { return Gender != (bFemale ? 0 : 1); }
	/** The id an appearance stores: "<plugin>|<id>". */
	FString Key() const { return Plugin + TEXT("|") + Id; }
};

namespace CEData
{
	/** Reads a skin.json (the plugin is its folder's name). Mods write comments in it ("//"), which are skipped. */
	CEDATA_API bool ParseLooksSkins(const FString& Json, const FString& Plugin, TArray<FLooksSkin>& Out, FString& OutError);
	/** JSON with the comments ("//" to the line's end, "/* ... * /") and trailing commas some mods write taken out. */
	CEDATA_API FString StripJsonComments(const FString& Json);
	/** Reads a preset file. False and OutError if it isn't a JSON object. */
	CEDATA_API bool ParseLooksPreset(const FString& Json, const FString& Name, FLooksPreset& Out, FString& OutError);
	/** "Plugin.esp|1A2B" as a form key (null if it isn't one). */
	CEDATA_API FFormKey ParseLooksForm(const FString& Text);
	/** A form key as presets write it: "Fallout4.esm|01EEBB". */
	CEDATA_API FString LooksFormText(const FFormKey& Form);
	/** A preset as LooksMenu writes its files (what ParseLooksPreset reads back): the parts a preset has, Weight,
	 *  BodyMorphs and Overlays where set, Skin when there's one. */
	CEDATA_API FString WriteLooksPreset(const FLooksPreset& Preset);
}
