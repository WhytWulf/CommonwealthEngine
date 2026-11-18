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
	/** A weapon as its default mods make it: their sounds in place of the record's. */
	CEWORLD_API void ApplyWeaponMods(const FCEGameData& Data, FItemRecordInfo& Weapon);
	CEWORLD_API bool AssembleWeapon(const FCEGameData& Data, const FFormKey& Weapon, TArray<FCEWeaponPart>& OutParts, FString& OutError);

	/** The same, from already-read connect points (model -> its NIF's points): for tests. */
	CEWORLD_API void AssembleParts(const FString& Root, const TArray<FString>& ModModels,
		TFunctionRef<const FNifMesh*(const FString& Model)> Points, TArray<FCEWeaponPart>& OutParts);
}
