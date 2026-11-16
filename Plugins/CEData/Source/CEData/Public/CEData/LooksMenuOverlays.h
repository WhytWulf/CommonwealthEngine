// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/** Where an overlay goes: a biped slot (minus 30: 2 the head, 3 the body, 4/5 the hands...) and its material. */
struct CEDATA_API FLooksOverlaySlot
{
	int32 Slot = 3;
	/** Effect material (.bgem), data path ("materials/overlays/..."). */
	FString Material;
};

/**
 * A skin overlay (a tattoo, freckles on the body, a skin detail) in the LooksMenu format that overlay mods ship:
 * F4SE/Plugins/F4EE/Overlays/<plugin>/overlays.json, a list of these. The name may be a "$key" looked up in the
 * plugin's translation file (Interface/Translations/<plugin minus extension>_en.txt). Read here only as data: the
 * engine draws them itself.
 */
struct CEDATA_API FLooksOverlay
{
	/** The id the file gives it (unique within its plugin). */
	FString Id;
	FString Name;
	/** The plugin folder it came from ("RutahTattooPack_FO4.esp"). */
	FString Plugin;
	/** 0 male, 1 female, anything else either. */
	int32 Gender = -1;
	bool bPlayable = true;
	TArray<FLooksOverlaySlot> Slots;

	bool Fits(bool bFemale) const { return Gender != (bFemale ? 0 : 1); }
	/** The id an appearance stores: "<plugin>|<id>". */
	FString Key() const { return Plugin + TEXT("|") + Id; }
};

namespace CEData
{
	/** Reads an overlays.json (the plugin is its folder's name). False and OutError if it isn't the expected JSON. */
	CEDATA_API bool ParseLooksOverlays(const FString& Json, const FString& Plugin, TArray<FLooksOverlay>& Out, FString& OutError);
	/** Reads a translation file (UTF-16 or UTF-8 text, a "$key<tab>text" per line) into Out. */
	CEDATA_API void ParseTranslations(TConstArrayView<uint8> Bytes, TMap<FString, FString>& Out);
}
