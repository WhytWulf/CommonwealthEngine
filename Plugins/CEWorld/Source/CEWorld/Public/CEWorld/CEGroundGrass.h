// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/LandRecords.h"

/** What an exterior cell's ground grows: its land (heights, painted layers), water, and each land texture's grasses. */
struct FCEGroundCover
{
	FLandData Land;
	float DefaultHeight = 0.f;
	FIntPoint Grid = FIntPoint::ZeroValue;
	bool bWater = false;
	float WaterHeight = 0.f;
	/** By land texture (LTEX): the grasses it scatters (GRAS). */
	TMap<FFormKey, TArray<FGrassInfo>> Grasses;
};

namespace CEWorld
{
	/** ce.Grass: 0 no ground grass, 1 Unreal-grown blades for grasses (the game's models for rubble, rocks, twigs),
	 *  2 the game's models for all. Any thread. */
	CEWORLD_API int32 GroundGrassStyle();
	/** Whether a grass record is grass (grown as blades) rather than ground clutter (rubble, rocks, twigs...). */
	CEWORLD_API bool IsGrassBlades(const FGrassInfo& Grass);
}
