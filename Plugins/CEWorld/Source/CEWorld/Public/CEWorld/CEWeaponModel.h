// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/ItemRecords.h"
#include "CEData/FormKey.h"
#include "CEData/NifFile.h"

class FCEGameData;

/** A model of an assembled weapon and where it sits, in the weapon's frame (NIF space, game units). */
struct CEWORLD_API FCEWeaponPart
{
	FString Model;
	FNifTransform Transform;
};

namespace CEWorld
{
	/**
	 * How a weapon looks: Fallout 4 builds weapons from parts. The record's model (often an empty "dummy" with a
	 * receiver point) takes its default mods' models, each attached where one of its child points ("C-Barrel")
	 * meets an open parent point of the same name ("P-Barrel") on what's placed so far. Mods without a model, or
	 * with nowhere to go, are left out. False if the weapon can't be read.
	 */
	/** The weapon's default mods (collections: their first; mods: what they include), each read once, in order. */
	CEWORLD_API void ForEachWeaponMod(const FCEGameData& Data, const FItemRecordInfo& Weapon, TFunctionRef<void(const FObjectModInfo& Mod)> Visit);
	/**
	 * Mods put on a weapon (a scope fitted): each takes the place of the mods there that go on the same attach point
	 * (a weapon's iron sights), the rest are added.
	 */
	CEWORLD_API void AttachMods(const FCEGameData& Data, TArray<FFormKey>& Mods, TConstArrayView<FFormKey> Attached);
	/**
	 * A weapon as its default mods (and Attached ones, see AttachMods) make it: their sounds in place of the record's,
	 * the magazine, the ammo, and the zoom (its ZOOM record, then the mods' zoom properties).
	 */
	CEWORLD_API void ApplyWeaponMods(const FCEGameData& Data, FItemRecordInfo& Weapon, TConstArrayView<FFormKey> Attached = {});
	/** Apparel's mods (its default ones, Attached replacing those at the same points): rating and resistances. */
	CEWORLD_API void ApplyArmorMods(const FCEGameData& Data, FItemRecordInfo& Armor, TConstArrayView<FFormKey> Attached = {});
	/**
	 * The material swaps an item's mods bring (its default mods, Attached in their place): every mod property naming
	 * a material swap (MSWP; apparel property 13, weapons' own), added or set; in mod order, no repeats.
	 */
	CEWORLD_API TArray<FFormKey> MaterialSwapsOf(const FCEGameData& Data, const FFormKey& Item, TConstArrayView<FFormKey> Attached = {});
	/**
	 * What material swaps (MSWP) put in place of what: original material -> replacement, both as models name their
	 * materials (CEData::MaterialDataPath: "materials/...", lower case). Later swaps win.
	 */
	CEWORLD_API TMap<FString, FString> ReadMaterialSwaps(const FCEGameData& Data, TConstArrayView<FFormKey> Swaps);
	CEWORLD_API bool AssembleWeapon(const FCEGameData& Data, const FFormKey& Weapon, TArray<FCEWeaponPart>& OutParts, FString& OutError,
		TConstArrayView<FFormKey> Attached = {});
	/** The first-person version of a part's model: "<model>_1.nif" where the data has one (the game's convention; see-through scopes' lenses), else the model. */
	CEWORLD_API FString FirstPersonPartModel(const FCEGameData& Data, const FString& Model);

	/** The same, from already-read connect points (model -> its NIF's points): for tests. */
	CEWORLD_API void AssembleParts(const FString& Root, const TArray<FString>& ModModels,
		TFunctionRef<const FNifMesh*(const FString& Model)> Points, TArray<FCEWeaponPart>& OutParts);
}
