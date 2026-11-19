// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FCEGameData;
class UWorld;

/** Ownership as the game has it (CECharacterCrime.cpp): placed things and containers are owned (XOWN) or their cell is. */
namespace CECrime
{
	struct FOwnership
	{
		/** An NPC_ or a FACT. */
		FFormKey Owner;
		bool bFaction = false;
		/** Taking it is no crime (XOWN's flag). */
		bool bNoCrime = false;
	};

	/** A reference's owner: its own XOWN, else its cell's. False if no one owns it. */
	bool OwnershipOf(const FCEGameData& Data, const FFormKey& Reference, FOwnership& Out);
	/**
	 * Whether taking (or opening) the reference is stealing for the player: someone owns it, it isn't marked no-crime,
	 * and it isn't the player's (the player, PlayerFaction, a faction the player is in).
	 */
	bool IsStealing(UWorld* World, const FCEGameData& Data, const FFormKey& Reference, FOwnership* OutOwnership = nullptr);
}
