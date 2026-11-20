// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FCEGameData;

/** A placed map marker (a persistent reference with XMRK) of a worldspace. */
struct FCEMapMarker
{
	FFormKey Reference;
	/** Game units. */
	FVector Position = FVector::ZeroVector;
	/** FNAM: 0x1 visible from the start, 0x2 can be travelled to, 0x4 shows all hidden. */
	uint8 Flags = 0;
	/** TNAM: the icon (cave, city, vault...). */
	uint16 Type = 0;
	/** XRDS: how near (game units) finds it; 0 if the reference doesn't say. */
	float Radius = 0.f;
	FString Name;
};

namespace CEMapMarkers
{
	/** A worldspace's map markers (read once, then kept). */
	const TArray<FCEMapMarker>& ForWorld(const FCEGameData& Data, const FFormKey& World);
	/** The Pip-Boy map page's linkage class for a marker type (TNAM), "POIMarker" for ones it has no picture for. */
	FString ClassFor(uint16 Type);
}
