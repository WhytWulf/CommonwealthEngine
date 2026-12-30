// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/RenderRecords.h"

struct FNifMesh;

/**
 * The trigger box of an object a script places (PlaceAtMe of an activator whose script handles OnTriggerEnter/Leave):
 * the game's trigger is the model's trigger-layer collision, not the base's bounds (OBND), which for a collider model
 * can be far smaller than its Havok shape.
 */
namespace CEScriptTrigger
{
	/** Havok layer of trigger volumes (L_TRIGGER). */
	inline constexpr uint8 TriggerLayer = 12;

	/**
	 * The box a model's collision fills, in mesh space (game units): its trigger-layer bodies, or all its bodies when
	 * none is on that layer. False (outputs untouched) when it has no body with a shape.
	 */
	bool BoxOfModel(const FNifMesh& Mesh, FVector3f& OutCenter, FVector3f& OutHalfExtents);

	/** Placement of a box centred at Center in a reference's model space: the reference's, moved to the box's centre. */
	FPlacement PlacementOfBox(const FPlacement& Reference, const FVector3f& Center);
}
