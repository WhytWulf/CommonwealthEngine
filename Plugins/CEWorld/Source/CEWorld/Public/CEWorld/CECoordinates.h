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
	inline FVector3f ToGamePosition(const FVector& P) { return FVector3f(float(P.X), float(-P.Y), float(P.Z)) / float(UnitsToCm); }
	inline FVector3f ToUnrealDirection(const FVector3f& D) { return FVector3f(D.X, -D.Y, D.Z); }

	/**
	 * Index-buffer positions of a game triangle starting at First, in the order
	 * Unreal needs. The game's front face is counter-clockwise in its
	 * right-handed space ((v1-v0) x (v2-v0) is the outward normal, checked
	 * against the stored normals of real meshes). Unreal's front face normal is
	 * (p2-p0) x (p1-p0) in its left-handed space (StaticMeshOperations.cpp).
	 * Mirroring Y already turns one into the other, so the order is kept.
	 */
	inline void ToUnrealTriangle(int32 First, int32 OutCorners[3]) { OutCorners[0] = First; OutCorners[1] = First + 1; OutCorners[2] = First + 2; }

	/**
	 * Axis-face index (X+, X-, Y+, Y-, Z+, Z-) in Unreal space for a face in
	 * game space, e.g. directional ambient colours. Mirroring Y swaps Y+ and Y-.
	 */
	inline constexpr int32 ToUnrealFace(int32 GameFace) { return GameFace == 2 ? 3 : GameFace == 3 ? 2 : GameFace; }

	/** Game reference rotation (radians) as an Unreal rotation. */
	CEWORLD_API FQuat ToUnrealRotation(const FVector3f& RadiansXYZ);

	/** Game placement (position, rotation, uniform scale) as an Unreal transform for meshes converted with ToUnrealPosition. */
	CEWORLD_API FTransform ToUnrealTransform(const FPlacement& Placement);

	/**
	 * The way a placed actor or marker faces, as an Unreal yaw (degrees). The game's heading is the Z
	 * rotation: 0 faces north (+Y), turning clockwise (90 faces east, +X).
	 */
	inline double ToUnrealYaw(float HeadingRadians)
	{
		const FVector Forward(FMath::Sin(HeadingRadians), -FMath::Cos(HeadingRadians), 0.0); // game (sin, cos), Y mirrored
		return FMath::RadiansToDegrees(FMath::Atan2(Forward.Y, Forward.X));
	}

	/** A NIF-space transform (FNifTransform) for meshes converted with ToUnrealPosition: mirrored in Y. */
	inline FTransform ToUnrealTransform(const FQuat4f& Rotation, const FVector3f& Translation, float Scale)
	{
		// Mirroring Y reverses rotations about X and Z and keeps those about Y.
		return FTransform(FQuat(-Rotation.X, Rotation.Y, -Rotation.Z, Rotation.W), ToUnrealPosition(Translation), FVector(Scale));
	}

	/** The game-space rotation matrix itself (row r, column c), for tests and tools. */
	CEWORLD_API void GameRotationMatrix(const FVector3f& RadiansXYZ, double OutM[3][3]);
}
