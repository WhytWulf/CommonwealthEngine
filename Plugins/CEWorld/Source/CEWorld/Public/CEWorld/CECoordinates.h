// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

struct FPlacement;

/**
 * The one place game space is converted to Unreal space.
 *
 * Game: Z up, right-handed (X east, Y north), 70 units per metre, reference
 * rotations in radians applied as Rx(-x) * Ry(-y) * Rz(-z) to column vectors
 * (verified against the game's baked static-collection meshes).
 * Unreal: Z up, left-handed, centimetres. The conversion mirrors Y.
 */
namespace CEWorld
{
	inline constexpr double UnitsToCm = 100.0 / 70.0;

	inline FVector ToUnrealPosition(const FVector3f& P) { return FVector(P.X, -P.Y, P.Z) * UnitsToCm; }
	inline FVector3f ToUnrealDirection(const FVector3f& D) { return FVector3f(D.X, -D.Y, D.Z); }

	/**
	 * Axis-face index (X+, X-, Y+, Y-, Z+, Z-) in Unreal space for a face in
	 * game space, e.g. directional ambient colours. Mirroring Y swaps Y+ and Y-.
	 */
	inline constexpr int32 ToUnrealFace(int32 GameFace) { return GameFace == 2 ? 3 : GameFace == 3 ? 2 : GameFace; }

	/** Game reference rotation (radians) as an Unreal rotation. */
	CEWORLD_API FQuat ToUnrealRotation(const FVector3f& RadiansXYZ);

	/** Game placement (position, rotation, uniform scale) as an Unreal transform for meshes converted with ToUnrealPosition. */
	CEWORLD_API FTransform ToUnrealTransform(const FPlacement& Placement);

	/** The game-space rotation matrix itself (row r, column c), for tests and tools. */
	CEWORLD_API void GameRotationMatrix(const FVector3f& RadiansXYZ, double OutM[3][3]);
}
