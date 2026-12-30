// SPDX-License-Identifier: MIT
#include "CEScriptTriggerShape.h"

#include "CEData/NifFile.h"
#include "CEWorld/CECoordinates.h"

bool CEScriptTrigger::BoxOfModel(const FNifMesh& Mesh, FVector3f& OutCenter, FVector3f& OutHalfExtents)
{
	auto Collect = [&Mesh](bool bTriggersOnly)
	{
		FBox3f Box(ForceInit);
		for (const FHavokBody& Body : Mesh.Physics.Bodies)
		{
			if (bTriggersOnly && Body.Layer != TriggerLayer) continue;
			// (Shapes are in the body's part frame; mesh space without one.)
			const FNifTransform ToMesh = Body.Part != INDEX_NONE ? Mesh.PartToMesh(Body.Part, nullptr, 0.f) : FNifTransform();
			for (const FHavokConvex& Convex : Body.Convexes)
			{
				FBox3f Piece(ForceInit);
				for (const FVector3f& V : Convex.Vertices) Piece += ToMesh.Apply(V);
				if (Piece.IsValid) Box += Piece.ExpandBy(Convex.Radius * ToMesh.Scale);
			}
		}
		return Box;
	};
	FBox3f Box = Collect(true);
	if (!Box.IsValid) Box = Collect(false);
	if (!Box.IsValid) return false;
	OutCenter = Box.GetCenter();
	OutHalfExtents = Box.GetExtent();
	return true;
}

FPlacement CEScriptTrigger::PlacementOfBox(const FPlacement& Reference, const FVector3f& Center)
{
	const float Scale = Reference.Scale > 0.f ? Reference.Scale : 1.f;
	double M[3][3];
	CEWorld::GameRotationMatrix(Reference.Rotation, M);
	const FVector3f C = Center * Scale;
	FPlacement Out = Reference;
	for (int32 r = 0; r < 3; ++r) Out.Position[r] += float(M[r][0] * C.X + M[r][1] * C.Y + M[r][2] * C.Z);
	return Out;
}
