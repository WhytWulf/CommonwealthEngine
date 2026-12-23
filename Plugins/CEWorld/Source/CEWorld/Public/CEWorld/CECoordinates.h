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
	/**
	 * Areas: in multiplayer the host can hold several places at once (friends in different interiors), each laid out
	 * in its own slot along Unreal X so they never touch. Slot 0 (single player, and the first place loaded) is at the
	 * origin. 100 km apart: far more than any worldspace or interior reaches either way.
	 */
	inline constexpr double AreaSpacing = 1.0e7;
	inline int32 AreaSlotAt(const FVector& UnrealPosition) { return int32(FMath::RoundToDouble(UnrealPosition.X / AreaSpacing)); }
	inline FVector AreaOrigin(int32 Slot) { return FVector(Slot * AreaSpacing, 0.0, 0.0); }

	/** Game-space positions are measured from their area's origin: an Unreal position in slot N reads as if in slot 0. */
	inline FVector3f ToGamePosition(const FVector& P)
	{
		const double X = P.X - AreaSlotAt(P) * AreaSpacing;
		return FVector3f(float(X), float(-P.Y), float(P.Z)) / float(UnitsToCm);
	}
	inline FVector3f ToUnrealDirection(const FVector3f& D) { return FVector3f(D.X, -D.Y, D.Z); }
	/** Game position in the area round Near (an Unreal position there, such as the actor it concerns). */
	inline FVector ToUnrealPositionNear(const FVector3f& P, const FVector& Near) { return ToUnrealPosition(P) + AreaOrigin(AreaSlotAt(Near)); }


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
	/**
	 * A directional ambient colour's face (DALC, a cell's or lighting template's) as an Unreal cube face. Its vertical
	 * pair runs the other way round from the axis: the game's Z- colour is the light from above (every weather and
	 * interior has it the brighter, a weather's Z- the sky's blue-white and Z+ the ground's tan; its environment cube
	 * maps have the sky on -Z too). Read as the axis, things were lit from below by the sky and from above by the ground.
	 */
	inline constexpr int32 ToUnrealAmbientFace(int32 GameFace, bool bSkyOnZNeg = true)
	{
		return bSkyOnZNeg && GameFace >= 4 ? 9 - GameFace : ToUnrealFace(GameFace);
	}

	/** Game reference rotation (radians) as an Unreal rotation. */
	/** ce.Lighting.AmbientSkyOnZNeg: read directional ambient the game's way round (true) or as the axis (false). */
	CEWORLD_API bool AmbientSkyOnZNeg();

	CEWORLD_API FQuat ToUnrealRotation(const FVector3f& RadiansXYZ);
	/** The other way: an Unreal rotation as a game reference rotation (radians), ToUnrealRotation's inverse. */
	CEWORLD_API FVector3f ToGameRotation(const FQuat& Rotation);

	/** Game placement (position, rotation, uniform scale) as an Unreal transform for meshes converted with ToUnrealPosition. */
	CEWORLD_API FTransform ToUnrealTransform(const FPlacement& Placement);

	/**
	 * Part way (Alpha 0..1) from one placement to another, as TranslateTo glides: position and scale in a line, each
	 * rotation angle the short way round.
	 */
	CEWORLD_API FPlacement GlidePlacement(const FPlacement& From, const FPlacement& To, float Alpha);
	/** How long a glide takes: distance / speed, or the largest turn / rotation speed if longer (0: no limit). */
	CEWORLD_API float GlideSeconds(const FPlacement& From, const FPlacement& To, float Speed, float RotationSpeedDegrees);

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
