// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CEAppearance.h"
#include "CEData/ItemRecords.h"
#include "CEInventory.generated.h"

class FCEGameData;

/** Some of one item a character carries (replicates). */
USTRUCT()
struct CEWORLD_API FCEInventoryItem
{
	GENERATED_BODY()

	UPROPERTY()
	FCEFormRef Item;
	UPROPERTY()
	int32 Count = 0;
};

/** A name given to a form or reference (Form.SetName, Rename Anything), or by a player to an item they carry. */
USTRUCT()
struct CEWORLD_API FCEGivenName
{
	GENERATED_BODY()

	UPROPERTY()
	FCEFormRef Form;
	UPROPERTY()
	FString Name;
};

/** The mods a player fitted to a kind of item they carry at a workbench (over its default mods, by attach point). */
USTRUCT()
struct CEWORLD_API FCEItemMods
{
	GENERATED_BODY()

	UPROPERTY()
	FCEFormRef Item;
	UPROPERTY()
	TArray<FCEFormRef> Mods;
};

namespace CEWorld
{
	/** Adds Count of Item; returns how many there are now. */
	CEWORLD_API int32 AddToInventory(TArray<FCEInventoryItem>& Items, const FFormKey& Item, int32 Count);
	/** Takes up to Count of Item away (entries reaching 0 go); returns how many were taken. */
	CEWORLD_API int32 RemoveFromInventory(TArray<FCEInventoryItem>& Items, const FFormKey& Item, int32 Count);
	CEWORLD_API int32 InventoryCount(const TArray<FCEInventoryItem>& Items, const FFormKey& Item);

	/**
	 * Puts apparel on as the game does: whatever is worn on any of its biped slots comes off first. SlotsOf gives a
	 * worn item's slots (ARMO BOD2). Returns what came off.
	 */
	CEWORLD_API TArray<FCEFormRef> WearApparel(TArray<FCEFormRef>& Worn, const FFormKey& Item, TFunctionRef<uint32(const FFormKey&)> SlotsOf);

	/** An item form's record, decoded (any of the item types); false if it isn't one. */
	CEWORLD_API bool ReadItem(const FCEGameData& Data, const FFormKey& Item, FItemRecordInfo& Out);
	/**
	 * An item's name with its mods on (its default ones, Attached in their places), by its instance naming rules
	 * (INRD): each ruleset gives its first name (by index) whose keywords the item has, "*" its own name, joined by
	 * spaces ("[Rifle] Hunting Rifle | Hitman's" in a Complex Sorter list). Items without rules: their own name.
	 */
	CEWORLD_API FString InstanceName(const FCEGameData& Data, const FFormKey& Item, TConstArrayView<FFormKey> Attached = {});

	/**
	 * What an actor base carries to begin with: its (inventory template's) CNTO entries, leveled item lists picked by
	 * Seed (all of a "use all" list), and what it wears. Only item forms are kept.
	 */
	CEWORLD_API TArray<FCEInventoryItem> StartingInventory(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed, int32 Level = 0);
	/**
	 * A record's own inventory list (CNTO: an NPC_ or a container, CONT) rolled: leveled item lists picked by Seed
	 * (all of a "use all" list), their chances of nothing rolled too. Only item forms are kept.
	 */
	CEWORLD_API TArray<FCEInventoryItem> RollInventory(const FCEGameData& Data, const FFormKey& Form, uint32 Seed, int32 Level = 0);
	/** How a weapon is fought with (an NPC's choice of weapon, its range and rate of fire). */
	struct FCEWeaponUse
	{
		FFormKey Weapon;
		FItemRecordInfo Info;
		/** Fires (a gun, a flamer, a laser): else it's swung or thrown. */
		bool bRanged = false;
		/** A flamer's stream (a cone of fire close up), not shots. */
		bool bFlame = false;
		/** Its round flies (a bloatfly's maggot, a missile, a syringe): seen on its way, on an arc, landing later.
		 *  Else it's a beam (bullets, lasers): there at once, a tracer drawn along it. */
		bool bFlies = false;
		/** Flying rounds: cm/s, gravity (cm/s², downward), and the model that flies. */
		double Speed = 0.0, Gravity = 0.0;
		FString ProjectileModel;
		/** Thrown (a grenade, a molotov): lobbed, it goes off where it lands. */
		bool bThrown = false;
		/** What its round does where it lands (EXPL), and its fuse (seconds; 0 on impact). */
		FFormKey Explosion;
		double Fuse = 0.0;
		/** Cm: how far its projectile carries (a flamer's stream ~7 m; a gun's round 140 m). */
		double Range = 0.0;
		/** Seconds between shots as an NPC fires it (automatic ones fast), and the rounds a magazine holds. */
		double ShotInterval = 0.5;
		int32 Capacity = 0;
		float Damage = 0.f;
	};
	/** What an actor's parts carry (a robot's arms: its saw, pincer, flamer): part of StartingInventory, and always there. */
	CEWORLD_API TArray<FCEInventoryItem> BuiltInItems(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed, int32 Level = 0);
	/** Seconds between a player's shots with a weapon (its mods applied): automatic ones held, others as fast as they
	 *  can be fired; the Pip-Boy's fire rate shows it. */
	inline double PlayerShotInterval(const FItemRecordInfo& Weapon) { return (Weapon.IsAutomatic() ? 0.09 : 0.25) / FMath::Max(double(Weapon.Speed), 0.2); }
	/** False if Weapon isn't one (its mods applied). */
	CEWORLD_API bool DescribeWeaponUse(const FCEGameData& Data, const FFormKey& Weapon, FCEWeaponUse& Out, TConstArrayView<FFormKey> Attached = {});
	/** One inventory entry (an item or leveled list) rolled as RollInventory would. */
	CEWORLD_API TArray<FCEInventoryItem> RollInventoryEntry(const FCEGameData& Data, const FFormKey& Item, int32 Count, uint32 Seed, int32 Level = 0);
	/** Level: what leveled lists pick by (the actor's, or the encounter zone's for a container); 0 = their lowest entries. */
	CEWORLD_API TArray<FCEInventoryItem> RollEntries(const FCEGameData& Data, const TArray<FInventoryEntry>& Entries, uint32 Seed, int32 Level = 0);
}
