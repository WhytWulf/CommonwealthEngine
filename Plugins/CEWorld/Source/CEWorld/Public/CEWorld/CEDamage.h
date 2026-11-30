// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FCEGameData;
struct FItemRecordInfo;

/**
 * Damage as the original game works it out, every constant from the game data (game settings, damage type records,
 * the items), so mods that change those change this too.
 *
 * A hit carries damage of one or more types: physical (a weapon's DNAM) and its DAMA types (energy, fire, cryo,
 * poison, radiation...). Each type is resisted by its own actor value (the damage type's DNAM): the victim's value
 * (its base, perks' and effects' changes) plus what it wears (apparel's rating against physical, DAMA against the
 * rest). What gets through follows the game's curve: (damage * f<Type>DamageFactor / resistance) ^
 * f<Type>ArmorDmgReductionExp, the reduction kept between f<Type>MinDamageReduction and f<Type>MaxDamageReduction.
 */
namespace CEWorld
{
	/** A damage type: the actor value that resists it, and the game settings' name for it (Physical, Energy, Fire,
	 *  Frost, Poison, Shock, Rads). bRadiation: it gives rads, not lost health. */
	struct FCEDamageTypeInfo
	{
		FFormKey Type;
		FFormKey Resistance;
		FString SettingName = TEXT("Physical");
		bool bRadiation = false;
	};
	/** dtPhysical (Fallout4.esm 060A87): the type of a weapon's DNAM damage and apparel's rating. */
	CEWORLD_API FFormKey PhysicalDamageType();
	/** A damage type's record (null: physical). Unknown ones (a mod's) are resisted as physical. */
	CEWORLD_API FCEDamageTypeInfo DescribeDamageType(const FCEGameData& Data, const FFormKey& Type);

	/** The resistance curve's constants for one type (the game settings', see the namespace comment). */
	struct FCEResistCurve
	{
		float Factor = 0.15f;
		float Exponent = 0.365f;
		float MinReduction = 0.05f;
		float MaxReduction = 0.99f;
	};
	/** How much of Damage gets through Resistance (none or less: all of it). */
	CEWORLD_API float ResistedDamage(float Damage, float Resistance, const FCEResistCurve& Curve);

	/** A weapon's damage by type, its mods applied (ApplyWeaponMods): physical first, then its DAMA types. */
	CEWORLD_API TArray<TPair<FFormKey, float>> WeaponDamageByType(const FItemRecordInfo& Weapon);
	/** What worn apparel adds to resisting a type (its default mods applied): rating for physical, DAMA for others. */
	CEWORLD_API float WornResistance(const FCEGameData& Data, TConstArrayView<FFormKey> Worn, const FFormKey& Type);

	/**
	 * What someone's equipment gives them, as the game applies an equipped weapon's and worn apparel's instance data:
	 * keywords (WornHasKeyword: a legendary's, armour's), actor values (mods' ActorValues: ArmorPenetration, a
	 * legendary's value), perks (enchantments whose effects give one: legendaries, armour piercing), and the
	 * resistances worn apparel adds per damage type (physical: their ratings).
	 */
	struct CEWORLD_API FCEEquipmentEffects
	{
		TArray<FFormKey> Keywords;
		TArray<TPair<FFormKey, float>> Values;
		TSet<FFormKey> Perks;
		TArray<TPair<FFormKey, float>> Resistances;
		float ValueOf(const FFormKey& Value) const;
		float ResistanceTo(const FFormKey& Type) const;
	};
	/** Adds an item's (its mods applied: ApplyWeaponMods / ApplyArmorMods) to Out; apparel adds its resistances. */
	CEWORLD_API void AddEquipmentEffects(const FCEGameData& Data, const FItemRecordInfo& Item, FCEEquipmentEffects& Out);
	/** The perks an enchantment's effects give (MGEF DATA's perk). */
	CEWORLD_API TArray<FFormKey> EnchantmentPerks(const FCEGameData& Data, const FFormKey& Enchantment);

	/**
	 * The difficulty (Game.GetDifficulty: 0 very easy, 1 easy, 2 normal, 3 hard, 4 very hard, 5 survival, 6 the
	 * survival mode's own, whose damage comes from the players' HC_ damage multiplier values): ce.Difficulty. Its game settings' suffix (VE E N H VH SV TSV) and the original values of
	 * fDiffMultHPByPC / fDiffMultHPToPC for when the data has no such setting (only the survival ones are in the ESM).
	 */
	CEWORLD_API int32 GetDifficulty();
	CEWORLD_API const TCHAR* DifficultySuffix(int32 Difficulty);
	CEWORLD_API float DefaultDifficultyMult(int32 Difficulty, bool bByPlayer);
	/** Game settings the engine has built in but no data file carries (the difficulty multipliers fDiffMultHPByPC* and
	 *  fDiffMultHPToPC*): true and their value for those (a script asking gets what the game would give, not 0). */
	CEWORLD_API bool BuiltInGameSetting(const FString& Name, float& Out);
}
