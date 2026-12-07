// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/NifFile.h"

namespace CEData::Havok
{
	/** A Havok cloth packfile's collidables (capsules and tapered capsules), in the mesh's space; Node left empty. */
	bool ReadClothColliders(TConstArrayView<uint8> Packfile, TArray<FNifClothCollider>& Out, FString& OutError);
}
