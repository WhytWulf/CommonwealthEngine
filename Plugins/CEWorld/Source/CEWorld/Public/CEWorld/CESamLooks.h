// SPDX-License-Identifier: MIT
#pragma once

// The Screen Archer Menu's Looks pages, the data side: body morph categories (BodySlide's slider categories over the
// LooksMenu body sliders the load order offers), BodySlide slider presets (read from the data, written under
// Saved/Setups/<setup>/BodySlide), and hair favourites (Saved/Setups/<setup>/SAM). The menu (CESamMenu.cpp) applies
// them to the target's appearance. Written from the file formats as BodySlide and the menu's JSON use them.

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FCEGameData;
struct FLooksSlider;

namespace CESam
{
	/** A body morph page: its sliders' morph names (as the body's .tri files name them) and the labels shown. */
	struct FBodyMorphCategory
	{
		FString Name;
		TArray<FString> Morphs;
		TArray<FString> Labels;
	};

	/**
	 * Adds a BodySlide SliderCategories file (Tools/BodySlide/SliderCategories/*.xml: <Category name> holding
	 * <Slider name displayname>) to InOut; categories of the same name merge, a slider already listed isn't added twice.
	 */
	CEWORLD_API void ParseSliderCategories(const FString& Xml, TArray<FBodyMorphCategory>& InOut);
	/**
	 * The pages for a sex: each category's sliders that a LooksMenu body slider for the sex sets (labels from the
	 * category, else the slider's name), then the sliders no category names under "Other" ("All" when there are no
	 * categories at all). Empty pages are dropped; a morph is on one page only (its first).
	 */
	CEWORLD_API TArray<FBodyMorphCategory> BodyMorphCategories(TConstArrayView<FBodyMorphCategory> Categories, TConstArrayView<FLooksSlider> Sliders, bool bFemale);
	/** The same from the load order (its SliderCategories files and FCEGameData::GetBodySliders). */
	CEWORLD_API TArray<FBodyMorphCategory> BodyMorphCategories(const FCEGameData& Data, bool bFemale);

	/** A BodySlide slider preset: its name and each slider's "big" value (percent; a body morph's value times 100). */
	struct FBodySlidePreset
	{
		FString Name;
		TArray<TPair<FString, float>> Sliders;
	};
	/** The first preset in a SliderPresets file (<Preset name> holding <SetSlider name size value>). False if none. */
	CEWORLD_API bool ParseBodySlidePreset(const FString& Xml, FBodySlidePreset& Out);
	/** A SliderPresets file holding Preset (every slider as size="big"). */
	CEWORLD_API FString WriteBodySlidePreset(const FBodySlidePreset& Preset);
	/** Where presets are saved: Saved/Setups/<setup>/BodySlide/SliderPresets (full path). */
	CEWORLD_API FString SavedBodySlidePresetDir();
	/** The saved presets (full paths), sorted. */
	CEWORLD_API TArray<FString> SavedBodySlidePresets();
	/** A file by the menu's path: "Data\..." through the game data, anything else as a file under Saved/Setups. */
	CEWORLD_API bool ReadMenuFile(const FCEGameData& Data, const FString& Path, FString& Out);

	/** A favourite hairstyle: the hair (HDPT) and its colour (CLFM; null: the hair's own). */
	struct FHairFavorite
	{
		FFormKey Hair;
		FFormKey Color;
		friend bool operator==(const FHairFavorite& A, const FHairFavorite& B) { return A.Hair == B.Hair && A.Color == B.Color; }
	};
	CEWORLD_API TArray<FHairFavorite> ParseHairFavorites(const FString& Json);
	CEWORLD_API FString WriteHairFavorites(TConstArrayView<FHairFavorite> Favorites);
	/** Saved/Setups/<setup>/SAM/HairFavorites.json. */
	CEWORLD_API TArray<FHairFavorite> LoadHairFavorites();
	CEWORLD_API bool SaveHairFavorites(TConstArrayView<FHairFavorite> Favorites);
}
