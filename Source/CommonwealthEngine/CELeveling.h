// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FCEGameData;
class UWorld;

/**
 * Level scaling as the game does it, scaled to the players (the host's level, or the highest or average of everyone's:
 * Settings > Game world > Enemy levels from).
 *
 * - An encounter zone (ECZN, named by a reference or its cell) takes the players' level within its min/max the first
 *   time anything in it is leveled, and keeps it until the zone resets (iHoursToRespawnCell game hours without a visit;
 *   never for "never resets" zones). With "Zone levels: follow the players", a zone takes the players' level again on
 *   every visit (as Encounter Zone Recalculation does). No zone: the players' level, unclamped.
 * - A placed leveled actor's list picks by the zone's level times its reference's level modifier (XLCM: easy, medium,
 *   hard, very hard: fLeveledActorMult*), the entries at or below it.
 * - The actor picked has its own level (ACBS): fixed, or a multiple of the zone's level kept within its calc min/max.
 *   Its leveled items, its health (fNPCHealthLevelBonus a level when it follows the player) and the experience for
 *   killing it go by that.
 */
struct FCELeveling
{
	struct FZone
	{
		int32 Level = 1;
		/** The game hour it was last used (a visit): it resets after iHoursToRespawnCell without one. */
		float LastHour = 0.f;
	};
	TMap<FFormKey, FZone> Zones;

	/** The players' level the world scales to. */
	static int32 PlayersLevel(const UWorld* World);
	/** A reference's encounter zone: its own (XEZN), else its cell's. Null: none. */
	static FFormKey ZoneOf(const FCEGameData& Data, const FFormKey& Reference, const FFormKey& Cell);
	/** The level things in Zone are leveled at (locked on first use, until the zone resets). */
	int32 ZoneLevel(const FCEGameData& Data, const FFormKey& Zone, const UWorld* World);
	/** The level a placed actor's leveled list picks by: the zone's times its level modifier. */
	static int32 ListLevel(const FCEGameData& Data, const FFormKey& Reference, int32 ZoneLevel, const UWorld* World);
	/** The level of the actor a base gives (ACBS of its stats template). */
	static int32 ActorLevel(const FCEGameData& Data, const FFormKey& Base, uint32 Seed, int32 ListLevel, int32 ZoneLevel);
};
