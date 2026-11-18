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
	 * What an actor base carries to begin with: its (inventory template's) CNTO entries, leveled item lists picked by
	 * Seed (all of a "use all" list), and what it wears. Only item forms are kept.
	 */
	CEWORLD_API TArray<FCEInventoryItem> StartingInventory(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed);
	/**
	 * A record's own inventory list (CNTO: an NPC_ or a container, CONT) rolled: leveled item lists picked by Seed
	 * (all of a "use all" list), their chances of nothing rolled too. Only item forms are kept.
	 */
	CEWORLD_API TArray<FCEInventoryItem> RollInventory(const FCEGameData& Data, const FFormKey& Form, uint32 Seed);
}
