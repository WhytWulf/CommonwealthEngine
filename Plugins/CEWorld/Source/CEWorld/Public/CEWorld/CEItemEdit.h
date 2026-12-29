// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FItemRecordInfo;
class FCEGameData;
class UObject;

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

/**
 * Scripts' edits to records (F4SE's ConstructibleObject, Component, MiscObject, ObjectMod, Weapon and Location setters):
 * only what was set is kept. The host's scripts keep them (saved with the game); CEWorld::PushRecordEdits hands them to
 * the game data, where single fields (a recipe's created object and workbench, its count and priority, a component's
 * scrap item and scalar, a mod's max rank, a weapon's embedded mod, a location's parent) are laid over the records as
 * they're read (FCEFieldEdits), so every reader sees them; the lists (a recipe's components, junk's components) are
 * read through RecipeComponents / ItemComponents by the crafting and workshop catalogs.
 */
struct CEWORLD_API FCERecordEdits
{
	using FCounts = TArray<TPair<FFormKey, int32>>;
	/** The most entries a component list keeps (as set, saved and sent). */
	static constexpr int32 MaxCounts = 4096;
	/** A recipe (COBJ): its components (FVPA), what it makes (CNAM), where (BNAM), how many (INTV +0), its order (INTV +2). */
	struct FRecipe
	{
		TOptional<FCounts> Components;
		TOptional<FFormKey> Created;
		TOptional<FFormKey> Workbench;
		TOptional<int32> Count;
		TOptional<int32> Priority;
	};
	TMap<FFormKey, FRecipe> Recipes;
	/** Components (CMPO): the scrap item (MNAM) and the scrap scalar global (GNAM). */
	TMap<FFormKey, FFormKey> ScrapItems;
	TMap<FFormKey, FFormKey> ScrapScalars;
	/** Junk (MISC): what it's made of (CVPA). */
	TMap<FFormKey, FCounts> MiscComponents;
	/** Object mods (OMOD): priority (no record field read for it: answered to scripts only) and max rank (DATA +14). */
	TMap<FFormKey, int32> ModPriorities;
	TMap<FFormKey, int32> ModMaxRanks;
	/** Weapons (WEAP): the embedded mod (NNAM; null: none). */
	TMap<FFormKey, FFormKey> EmbeddedMods;
	/** Locations (LCTN): the parent (PNAM; null: none). */
	TMap<FFormKey, FFormKey> LocationParents;

	bool IsEmpty() const;
	/** The recipe's components as set (null: the record's). */
	const FCounts* RecipeComponents(const FFormKey& Recipe) const;
	/** Junk's components as set (null: the record's). */
	const FCounts* ItemComponents(const FFormKey& Item) const { return MiscComponents.Find(Item); }

	/** One field laid over a record: a form field (Value), or Bytes at Offset of the field. */
	struct FField
	{
		FFormKey Form;
		uint32 Field = 0;
		int32 Offset = 0;
		bool bForm = false;
		FFormKey Value;
		TArray<uint8> Bytes;
		bool SameValue(const FField& Other) const { return bForm == Other.bForm && Value == Other.Value && Bytes == Other.Bytes; }
	};
	/** The single fields what's set lays over records. */
	TArray<FField> RecordFields() const;

	friend CEWORLD_API FArchive& operator<<(FArchive& Ar, FCERecordEdits& Edits);
	/** As bytes and back (for a client: the host's edits, replicated this way). */
	TArray<uint8> ToBytes() const;
	static FCERecordEdits FromBytes(const TArray<uint8>& Bytes);
};

/** Before this name was general. */
using FCEWeaponEdit = FCEItemEdit;

namespace CEWorld
{
	/** The base forms' edits (Form.SetWeight, InstanceData on a base): ReadItem applies them. The host's scripts set them. */
	CEWORLD_API void SetBaseItemEdits(const TMap<FFormKey, FCEItemEdit>& Edits);
	CEWORLD_API bool ApplyBaseItemEdit(const FFormKey& Item, FItemRecordInfo& Info);
	CEWORLD_API int32 GetBaseItemEditRevision();

	/**
	 * Scripts' record edits from now on (the host after every change, a load or a new game; a client with the host's):
	 * their single fields laid over Data's records (and those no longer set put back as the record had them), and the
	 * edits kept for the catalogs (GetRecordEdits). Returns the forms whose records read differently now. Game thread.
	 */
	CEWORLD_API TArray<FFormKey> PushRecordEdits(const TSharedPtr<const FCEGameData>& Data, const FCERecordEdits& Edits);
	/**
	 * A client: the host's record edits (FCERecordEdits::ToBytes, replicated) pushed the same way. From then on, while
	 * Owner (the replicating actor) lives, this machine's own PushRecordEdits does nothing, so its idle script state
	 * can't put the records back over them. Game thread.
	 */
	CEWORLD_API TArray<FFormKey> PushHostRecordEdits(const TSharedPtr<const FCEGameData>& Data, const TArray<uint8>& Bytes, const UObject* Owner);
	/** The record edits pushed last to Data (none if nothing was; any thread). */
	CEWORLD_API TSharedRef<const FCERecordEdits> GetRecordEdits(const FCEGameData& Data);
	/** Counts changes to the record edits (catalogs made from records build again when it moves). */
	CEWORLD_API int32 GetRecordEditRevision();
}
