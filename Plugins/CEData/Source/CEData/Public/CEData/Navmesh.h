// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * A navmesh (NAVM's NVNM geometry): where actors can walk, as triangles over vertices (game units, cell space is
 * world space). Neighbours across each edge are a triangle of this mesh, or (Flags' edge-link bits) an entry in
 * EdgeLinks: a triangle of another navmesh (the next cell over, a ledge to drop down).
 */
struct CEDATA_API FNavmesh
{
	FFormKey Form;
	/** Interiors: the cell; exteriors: the worldspace and grid square. */
	FFormKey Cell;
	FFormKey World;
	FIntPoint Grid = FIntPoint::ZeroValue;

	struct FTriangle
	{
		uint16 Vertex[3] = { 0, 0, 0 };
		/** Per edge (0-1, 1-2, 2-0): a triangle of this mesh, -1 for none, or (edge-link flag) an index into EdgeLinks. */
		int16 Edge[3] = { -1, -1, -1 };
		uint16 Flags = 0;
		uint16 Cover = 0;

		enum : uint16 { EdgeLink0 = 0x1, EdgeLink1 = 0x2, EdgeLink2 = 0x4, Deleted = 0x8, NoLargeCreatures = 0x10, Preferred = 0x40, Water = 0x200, Door = 0x400 };
		bool IsEdgeLink(int32 E) const { return (Flags & (1 << E)) != 0; }
		bool IsDeleted() const { return (Flags & Deleted) != 0; }
	};

	struct FEdgeLink
	{
		/** 0 portal (walk across), 1 ledge up, 2 ledge down, 3 portal that enable state can close. */
		uint32 Type = 0;
		FFormKey Navmesh;
		int16 Triangle = -1;
		uint8 Edge = 0;
	};

	struct FDoorLink
	{
		int16 Triangle = -1;
		FFormKey Door;
	};

	TArray<FVector3f> Vertices;
	TArray<FTriangle> Triangles;
	TArray<FEdgeLink> EdgeLinks;
	TArray<FDoorLink> DoorLinks;
};

namespace CEData
{
	/** False if Record isn't a NAVM, has no NVNM, or it's a version other than FO4's (15) or cut short. */
	CEDATA_API bool DecodeNavmesh(const FRecordData& Record, FNavmesh& Out, FString* OutError = nullptr);
}
