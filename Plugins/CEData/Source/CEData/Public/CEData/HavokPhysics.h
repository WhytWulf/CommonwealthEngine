// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Rigid bodies and constraints of a NIF's bhkPhysicsSystem: Havok (hknp, 2014) data in a binary packfile.
 * Layouts were worked out from the vanilla meshes' data. Lengths are game units (Havok metres x 69.99).
 */

/** A convex piece of a body's shape: hull of its vertices, rounded by Radius (a sphere is one point, a capsule two). */
struct CEDATA_API FHavokConvex
{
	TArray<FVector3f> Vertices;
	float Radius = 0.f;
};

struct CEDATA_API FHavokBody
{
	/** Has a motion (moves under physics); static and keyframed-only bodies don't. */
	bool bDynamic = false;
	float Mass = 0.f;
	float LinearDamping = 0.f;
	float AngularDamping = 0.f;
	/** Collision layer (low 7 bits of the filter info). */
	uint8 Layer = 0;
	/** Placement in mesh space. */
	FVector3f Position = FVector3f::ZeroVector;
	FQuat4f Rotation = FQuat4f::Identity;
	/**
	 * The surface materials of its shape (Bethesda's Havok material ids, see CEData::HavokMaterialId; a MATT's is its
	 * name's): the shape's own first, then any its triangles use. Footsteps and impacts go by them.
	 */
	TArray<uint32> Materials;
	/** Shape pieces in the body's frame; ReadNif re-expresses them in the body's part frame (see Part). */
	TArray<FHavokConvex> Convexes;
	/** Every shape in the body was read (only convex pieces, spheres, capsules and compounds of them): Convexes is all of it. */
	bool bShapeComplete = true;
	/** Filled in by ReadNif: the node the body moves (via its bhkNPCollisionObject) and that node's moving part. */
	FString Node;
	int32 Part = INDEX_NONE;
};

enum class EHavokConstraint : uint8 { Hinge, LimitedHinge, BallAndSocket, Ragdoll, Unsupported };

/**
 * Joins body A to body B. Each side has a frame in its body (pivot, main axis, a perpendicular reference axis);
 * ReadNif re-expresses them in the part frames, or mesh space for a body without a part.
 * Hinges turn about Axis; the angle is A's reference axis measured from B's, about the axis (right-handed).
 * Ragdoll joints twist about Axis within [MinAngle, MaxAngle] and swing it within ConeAngle (and the plane limits).
 */
struct CEDATA_API FHavokConstraint
{
	EHavokConstraint Type = EHavokConstraint::Unsupported;
	/** Havok class name, for diagnostics. */
	FString Class;
	int32 BodyA = INDEX_NONE;
	int32 BodyB = INDEX_NONE;
	FVector3f PivotA = FVector3f::ZeroVector, AxisA = FVector3f::ForwardVector, PerpA = FVector3f::RightVector;
	FVector3f PivotB = FVector3f::ZeroVector, AxisB = FVector3f::ForwardVector, PerpB = FVector3f::RightVector;
	bool bLimited = false;
	/** Radians. */
	float MinAngle = -UE_PI;
	float MaxAngle = UE_PI;
	float ConeAngle = UE_PI;
	float PlaneMin = -UE_PI;
	float PlaneMax = UE_PI;
	/** Newton metres (Havok units). */
	float MaxFrictionTorque = 0.f;
};

struct CEDATA_API FHavokPhysics
{
	TArray<FHavokBody> Bodies;
	TArray<FHavokConstraint> Constraints;
};

namespace CEData
{
	/** Game units per Havok metre in Fallout 4. */
	constexpr float HavokToGame = 1.f / 0.0142875f;

	/** Reads the hknpPhysicsSystemData in a packfile. False (and OutError) if it isn't one this reader understands. */
	CEDATA_API bool ReadHavokPhysics(TConstArrayView<uint8> Packfile, FHavokPhysics& Out, FString& OutError);
}
