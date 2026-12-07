// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/NifFile.h"

namespace CEData::Havok
{
	/** A Havok cloth packfile's collidables (capsules and tapered capsules), in the mesh's space; Node left empty. */
	bool ReadClothColliders(TConstArrayView<uint8> Packfile, TArray<FNifClothCollider>& Out, FString& OutError);
	/** A Havok cloth packfile's simulation: particles, links, reach and the bones it moves. False if it has none. */
	bool ReadCloth(TConstArrayView<uint8> Packfile, FNifCloth& Out, FString& OutError);
}
