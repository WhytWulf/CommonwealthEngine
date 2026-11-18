// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/** What kind of thing an item is (its record type, and for MISC whether it breaks down into components). */
enum class EItemKind : uint8 { None, Weapon, Apparel, Aid, Ammo, Misc, Junk, Note, Key, Book };

/** Weapon animation types (WEAP DNAM). */
enum class EWeaponAnimation : uint8 { HandToHand = 0, OneHandSword, OneHandDagger, OneHandAxe, OneHandMace, TwoHandSword, TwoHandAxe, Bow, Staff, Gun, Grenade, Mine };

/**
 * An item that can be carried (WEAP, ARMO, ALCH, AMMO, MISC, NOTE, KEYM, BOOK): what an inventory shows and what
 * equipping it needs. The name is the record's FULL, which may be a localized string id (FCEGameData resolves names).
 */
struct CEDATA_API FItemRecordInfo
{
	EItemKind Kind = EItemKind::None;
	FString EditorId;
	/** The model it has in the world (dropped, on a shelf); for apparel the male world model. Mesh data path. */
	FString Model;
	float Weight = 0.f;
	int32 Value = 0;
	/** Not shown or usable by players (record flag 0x4 on WEAP/ARMO/AMMO, or the weapon's "not playable" flag). */
	bool bNonPlayable = false;
	TArray<FFormKey> Keywords;
	/** Equip slot type (ETYP: either hand, both hands, grenade slot...), null if none. */
	FFormKey EquipType;

	// Weapons.
	FFormKey Ammo;
	int32 Damage = 0;
	EWeaponAnimation Animation = EWeaponAnimation::HandToHand;
	float Speed = 1.f;
	float Reach = 1.f;
	int32 Capacity = 0;
	/** DNAM flags (0x8000 automatic, 0x20000 can't drop, 0x80000 embedded...). */
	uint32 WeaponFlags = 0;
	/** Sounds (SNDR): picking it up and putting it down (YNAM/ZNAM, any item); a weapon's attack (positional, and the
	 *  2D one its wielder hears), attack loop (automatic), dry fire, equip and unequip (DNAM). */
	FFormKey PickUpSound;
	FFormKey PutDownSound;
	FFormKey AttackSound;
	FFormKey Attack2DSound;
	FFormKey AttackLoopSound;
	FFormKey AttackFailSound;
	FFormKey EquipSound;
	FFormKey UnequipSound;
	/** The first-person model (MOD4), if it has one of its own. */
	FString FirstPersonModel;
	/** Mods it comes with by default (its object template's default combination: OMOD forms). */
	TArray<FFormKey> DefaultMods;

	// Apparel.
	/** Biped slots it covers (bit n = slot 30 + n). */
	uint32 Slots = 0;
	int32 ArmorRating = 0;

	bool IsEquippable() const { return Kind == EItemKind::Weapon || Kind == EItemKind::Apparel; }
	bool IsAutomatic() const { return (WeaponFlags & 0x8000) != 0; }
};

/** One entry of an inventory list (CNTO): an item, or a leveled list to pick from, and how many. */
/** An object mod (OMOD): a weapon or armour part, or a collection to pick one mod from. */
struct CEDATA_API FObjectModInfo
{
	struct FInclude { FFormKey Mod; bool bOptional = false; };
	FString EditorId;
	/** Its part's model (meshes/...), if it adds one. */
	FString Model;
	/** A mod collection: Includes are alternatives (one of them applies), not additions. */
	bool bCollection = false;
	FFormKey AttachPoint;
	TArray<FInclude> Includes;
	/** What it changes on the item (DATA properties): a property id (weapons: 52 AttackSound, 53 AttackSound2D, 54
	 *  AttackLoop, 55 AttackFailSound, 57 EquipSound, 58 UnEquipSound, 61 Ammo...), how, and the value. Form values are
	 *  resolved into Form. */
	struct FProperty
	{
		uint16 Property = 0;
		/** 0 int, 1 float, 2 bool, 3 string, 4 form+int, 5 enum, 6 form+float. */
		uint8 ValueType = 0;
		/** Float: 0 set, 1 mul+add, 2 add; bool: set/and/or; form: 0 set, 1 remove, 2 add. */
		uint8 Function = 0;
		uint32 Value1 = 0;
		uint32 Value2 = 0;
		FFormKey Form;
	};
	TArray<FProperty> Properties;
};

struct CEDATA_API FInventoryEntry
{
	FFormKey Item;
	int32 Count = 1;
};

namespace CEData
{
	/** Whether a record type is an item DecodeItem reads. */
	CEDATA_API bool IsItemType(uint32 Type);
	/** Reads an item record of any of the carried types; false if it isn't one. */
	CEDATA_API bool DecodeItem(const FRecordData& Record, FItemRecordInfo& Out);
	/** A record's inventory list (CNTO entries: NPC_, CONT). */
	CEDATA_API bool DecodeObjectMod(const FRecordData& Record, FObjectModInfo& Out);
	/** A weapon's or NPC's object template (OBTE/OBTS): the mods its default combination includes. */
	CEDATA_API void DecodeDefaultTemplateMods(const FRecordData& Record, TArray<FFormKey>& Out);
	CEDATA_API void DecodeInventory(const FRecordData& Record, TArray<FInventoryEntry>& Out);
}
