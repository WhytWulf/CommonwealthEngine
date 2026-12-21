// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/Navmesh.h"

/**
 * Where actors can walk, from the game's own navmeshes (NAVM: the data and mods decide), in Unreal space. Paths are
 * found over the triangles (A* through shared edges and edge links between navmeshes), then pulled taut through the
 * edges crossed (a funnel), kept a body's radius off the walls: the straightest route the navmesh allows rather than
 * hops between triangle centres.
 */
class CEWORLD_API FCENavGraph
{
public:
	/** Adds a navmesh (call Build after adding them all; a form added again replaces nothing). */
	/** Origin: where the navmesh's place is laid out (its area slot, CEWorld::AreaOrigin). */
	void Add(const FNavmesh& Navmesh, const FVector& Origin = FVector::ZeroVector);
	/** Adds every navmesh of another graph (to join loaded cells' navmeshes into one; call Build after). */
	void AddAll(const FCENavGraph& Other) { for (const FMesh& M : Other.Meshes) Add(M.Data, M.Origin); }
	/** Links the triangles (within and across the added navmeshes) and builds the lookup. */
	void Build();
	void Reset();
	int32 NumTriangles() const { return Triangles.Num(); }
	int32 NumNavmeshes() const { return Meshes.Num(); }

	/**
	 * The triangle under (or nearest) a point: one it lies over within MaxVertical cm of the surface, else the nearest
	 * within MaxSnap cm. INDEX_NONE if none.
	 */
	int32 FindTriangle(const FVector& Point, double MaxVertical = 120.0, double MaxSnap = 150.0) const;
	/** The point on the navmesh's surface for a point over triangle Index (its plane's height there). */
	FVector OnSurface(int32 Index, const FVector& Point) const;
	/** The navmesh's nearest point to Point (on the triangle under it, else the nearest edge), within MaxDistance cm. */
	bool NearestPoint(const FVector& Point, double MaxDistance, FVector& Out) const;

	/**
	 * A walkable route from Start to End (both put on the navmesh): corner points after Start, ending at End, kept
	 * Radius cm clear of edges where the way is wide enough. False if either end is off the navmesh or nothing
	 * connects them (within MaxNodes triangles searched).
	 */
	bool FindPath(const FVector& Start, const FVector& End, double Radius, TArray<FVector>& OutPoints, int32 MaxNodes = 20000) const;

private:
	struct FTri
	{
		FVector V[3];
		FVector Centre;
		/** Neighbour across each edge (global triangle index), INDEX_NONE if none. */
		int32 Next[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
		bool bDeleted = false;
	};
	struct FMesh
	{
		FNavmesh Data;
		int32 First = 0;
		FVector Origin = FVector::ZeroVector;
	};
	TArray<FMesh> Meshes;
	TMap<FFormKey, int32> MeshByForm;
	TArray<FTri> Triangles;
	// Lookup: triangles by the grid squares (GridSize cm) their bounds touch.
	static constexpr double GridSize = 300.0;
	TMap<FIntPoint, TArray<int32>> Grid;

	/** The edge of A that borders B (A's Next index), INDEX_NONE if they don't. */
	int32 EdgeTo(int32 A, int32 B) const;
};
