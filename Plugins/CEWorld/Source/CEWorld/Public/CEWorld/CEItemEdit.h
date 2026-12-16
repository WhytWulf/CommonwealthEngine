// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FItemRecordInfo;
class FCEGameData;

/**
 * Scripts' edits to an item (F4SE's InstanceData and Form setters), on top of its record and mods: per holder for the
 * one they hold or wear, or on the base form for every copy. Only what was set is kept; the rest stays the record's.
 */
struct CEWORLD_API FCEItemEdit
{
	enum EStat : uint8
	{
		Damage, Speed, Reach, Capacity, MinRange, MaxRange, AttackDelay, CritMult, CritChargeBonus, SightedTransition,
		Weight, Value, ArmorRating, ArmorHealth, NumProjectiles, OutOfRangeMult, ReloadSpeed, Stagger, Accuracy, ActionPointCost,
		NumStats
	};
	enum EForm : uint8 { Ammo, Projectile, AddAmmoList, Skill, Resist, Enchantment, EquipType, NumForms };

	/** Keywords: the whole set, once set. */
	bool bKeywords = false;
	TArray<FFormKey> Keywords;
	TMap<uint8, float> Stats;
	TMap<uint8, FFormKey> Forms;
	/** Weapon flags (WEAP DNAM) turned on and off. */
	uint32 FlagsOn = 0, FlagsOff = 0;
	/** Damage (or for apparel resistance) by type: the whole set, once set. */
	bool bDamageTypes = false;
	TArray<TPair<FFormKey, int32>> DamageTypes;

	bool IsEmpty() const { return !bKeywords && Stats.IsEmpty() && Forms.IsEmpty() && !FlagsOn && !FlagsOff && !bDamageTypes; }
	const float* Stat(EStat S) const { return Stats.Find(uint8(S)); }
	const FFormKey* Form(EForm F) const { return Forms.Find(uint8(F)); }
	/** What's set, applied to an item read from its record (and its mods). */
	void ApplyTo(FItemRecordInfo& Info) const;
	/** Changes since another (for caches): a hash of everything set. */
	uint32 Hash() const;
	friend CEWORLD_API FArchive& operator<<(FArchive& Ar, FCEItemEdit& Edit);
	/** As bytes and back (replicated to clients this way). */
	TArray<uint8> ToBytes() const;
	static FCEItemEdit FromBytes(const TArray<uint8>& Bytes);
};

/** Before this name was general. */
using FCEWeaponEdit = FCEItemEdit;

namespace CEWorld
{
	/** The base forms' edits (Form.SetWeight, InstanceData on a base): ReadItem applies them. The host's scripts set them. */
	CEWORLD_API void SetBaseItemEdits(const TMap<FFormKey, FCEItemEdit>& Edits);
	CEWORLD_API bool ApplyBaseItemEdit(const FFormKey& Item, FItemRecordInfo& Info);
	CEWORLD_API int32 GetBaseItemEditRevision();
}
