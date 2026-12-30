// SPDX-License-Identifier: MIT
// Lumen surface-cache cards for the meshes we build at load time. A cooked mesh gets its cards from the editor's
// mesh build; ours never go through it, so without these Lumen's surface cache is empty: rays that hit a wall find
// no light stored there (no sky light, no bounce), and a room lit by a window stays black past the sun patch.
//
// A card is a box looking down one of the six axes: it captures the surfaces inside it that face back at it. Every
// mesh gets one card per side of its bounds (its outside). Bigger ones (a house, a room's shell) also get up to 26
// more, from a grid of cells:
// for each direction, each slab of cells along it keeps the cells where enough surface faces that way, and those are
// merged into as few rectangles as cover them. So a floor under a roof, or the inside face of an outer wall, gets a
// card of its own instead of being hidden behind what's in front of it.

#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEWorldLog.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "MeshCardBuild.h"
#include "MeshCardRepresentation.h"
#include "MeshDescription.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshResources.h"

static TAutoConsoleVariable<int32> CVarLumenCards(TEXT("ce.Lighting.LumenCards"), 2,
	TEXT("Lumen surface-cache cards for meshes built at load time (read as each mesh is built): 0 none (Lumen then needs hit ")
	TEXT("lighting and still has no sky or bounce light at ray hits), 1 one card per side of each mesh's bounds, 2 cards fitted ")
	TEXT("to the surfaces of bigger meshes (rooms, houses), bounds for small ones."));
static TAutoConsoleVariable<int32> CVarLumenCardsMax(TEXT("ce.Lighting.LumenCards.Max"), 32,
	TEXT("Most cards one mesh gets (6-32: Lumen uses no more than 32); past it the grid coarsens, then the cards covering least surface go."));
static TAutoConsoleVariable<float> CVarLumenCardsCell(TEXT("ce.Lighting.LumenCards.Cell"), 120.f,
	TEXT("Smallest grid cell for fitted cards, cm (meshes under two cells across get bounds cards)."));
static TAutoConsoleVariable<bool> CVarLumenCardsLog(TEXT("ce.Lighting.LumenCards.Log"), false, TEXT("Log each fitted mesh's card count."));

namespace
{
	// A card for the part of a box that faces Direction (0 -X, 1 +X, 2 -Y, 3 +Y, 4 -Z, 5 +Z, as the engine numbers them).
	FLumenCardBuildData CardForBox(const FBox3f& Box, uint32 Direction, ELumenCardDilationMode Dilation)
	{
		FLumenCardOBBf OBB;
		OBB.AxisZ = MeshCardRepresentation::GetAxisAlignedDirection(Direction);
		OBB.AxisZ.FindBestAxisVectors(OBB.AxisX, OBB.AxisY);
		OBB.AxisX = FVector3f::CrossProduct(OBB.AxisZ, OBB.AxisY);
		OBB.AxisX.Normalize();
		const FVector3f Extent = Box.GetExtent();
		OBB.Extent = FVector3f(FMath::Abs(OBB.AxisX.Dot(Extent)), FMath::Abs(OBB.AxisY.Dot(Extent)), FMath::Max(FMath::Abs(OBB.AxisZ.Dot(Extent)), 1.f));
		OBB.Origin = Box.GetCenter();
		FLumenCardBuildData Card;
		Card.OBB = OBB;
		Card.AxisAlignedDirectionIndex = uint8(Direction);
		Card.DilationMode = Dilation;
		return Card;
	}

	struct FTri
	{
		FVector3f P[3];
		FVector3f Normal; // unit
		float Area;
	};

	struct FFitted
	{
		FLumenCardBuildData Card;
		float Surface; // how much surface it covers (facing-weighted area)
	};

	// Fitted cards over a grid of Cell-sized cells, as many as it takes.
	void FitCards(const TArray<FTri>& Tris, const FBox3f& Bounds, float Cell, ELumenCardDilationMode Dilation, TArray<FFitted>& Out)
	{
		const FVector3f Origin = Bounds.Min - FVector3f(1.f);
		const FVector3f Size = Bounds.GetSize() + FVector3f(2.f);
		const FIntVector Dims(FMath::Max(1, FMath::CeilToInt(Size.X / Cell)), FMath::Max(1, FMath::CeilToInt(Size.Y / Cell)), FMath::Max(1, FMath::CeilToInt(Size.Z / Cell)));
		const int32 NumCells = Dims.X * Dims.Y * Dims.Z;
		// Surface facing each direction, per cell (area weighted by how squarely it faces).
		TArray<float> Facing[6];
		for (TArray<float>& F : Facing) F.SetNumZeroed(NumCells);
		auto CellOf = [&](const FVector3f& P)
		{
			const FVector3f L = (P - Origin) / Cell;
			const int32 X = FMath::Clamp(FMath::FloorToInt(L.X), 0, Dims.X - 1);
			const int32 Y = FMath::Clamp(FMath::FloorToInt(L.Y), 0, Dims.Y - 1);
			const int32 Z = FMath::Clamp(FMath::FloorToInt(L.Z), 0, Dims.Z - 1);
			return (Z * Dims.Y + Y) * Dims.X + X;
		};
		for (const FTri& T : Tris)
		{
			float Weights[6];
			bool bAny = false;
			for (uint32 d = 0; d < 6; ++d)
			{
				const float Dot = T.Normal.Dot(MeshCardRepresentation::GetAxisAlignedDirection(d));
				Weights[d] = Dot > 0.35f ? Dot : 0.f;
				bAny |= Weights[d] > 0.f;
			}
			if (!bAny) continue;
			// Spread the triangle over the cells it crosses: a barycentric grid of samples about half a cell apart.
			const float Longest = FMath::Max3((T.P[1] - T.P[0]).Size(), (T.P[2] - T.P[1]).Size(), (T.P[0] - T.P[2]).Size());
			const int32 N = FMath::Clamp(FMath::CeilToInt(Longest / (Cell * 0.5f)), 1, 12);
			const float Share = T.Area / float(N * (N + 1) / 2);
			for (int32 i = 0; i < N; ++i)
			{
				for (int32 j = 0; j < N - i; ++j)
				{
					const float U = (i + 1.f / 3.f) / N, V = (j + 1.f / 3.f) / N;
					const int32 Index = CellOf(T.P[0] + (T.P[1] - T.P[0]) * U + (T.P[2] - T.P[0]) * V);
					for (uint32 d = 0; d < 6; ++d)
					{
						if (Weights[d] > 0.f) Facing[d][Index] += Share * Weights[d];
					}
				}
			}
		}

		// A cell counts for a direction when a few percent of its face is surface facing that way.
		const float Threshold = Cell * Cell * 0.04f;
		Out.Reset();
		for (uint32 d = 0; d < 6; ++d)
		{
			const int32 Axis = d / 2;
			const int32 UAxis = (Axis + 1) % 3, VAxis = (Axis + 2) % 3;
			const int32 NU = Dims[UAxis], NV = Dims[VAxis];
			TArray<bool> Free;
			for (int32 k = 0; k < Dims[Axis]; ++k)
			{
				Free.SetNumUninitialized(NU * NV);
				bool bAnyInSlab = false;
				for (int32 v = 0; v < NV; ++v)
				{
					for (int32 u = 0; u < NU; ++u)
					{
						FIntVector C;
						C[Axis] = k; C[UAxis] = u; C[VAxis] = v;
						const bool bOn = Facing[d][(C.Z * Dims.Y + C.Y) * Dims.X + C.X] >= Threshold;
						Free[v * NU + u] = bOn;
						bAnyInSlab |= bOn;
					}
				}
				if (!bAnyInSlab) continue;
				// Greedy rectangles: from each free cell, as wide as the row runs, then as tall as whole rows allow.
				for (int32 v = 0; v < NV; ++v)
				{
					for (int32 u = 0; u < NU; ++u)
					{
						if (!Free[v * NU + u]) continue;
						int32 U1 = u;
						while (U1 + 1 < NU && Free[v * NU + U1 + 1]) ++U1;
						int32 V1 = v;
						for (bool bGrow = true; bGrow && V1 + 1 < NV; )
						{
							for (int32 x = u; x <= U1; ++x) bGrow &= Free[(V1 + 1) * NU + x];
							if (bGrow) ++V1;
						}
						float Surface = 0.f;
						for (int32 y = v; y <= V1; ++y)
						{
							for (int32 x = u; x <= U1; ++x)
							{
								Free[y * NU + x] = false;
								FIntVector C;
								C[Axis] = k; C[UAxis] = x; C[VAxis] = y;
								Surface += Facing[d][(C.Z * Dims.Y + C.Y) * Dims.X + C.X];
							}
						}
						// The rectangle's cells, a little bigger (surfaces on a cell's edge), inside the mesh's bounds;
						// the depth a quarter cell past the slab both ways.
						FVector3f Min, Max;
						Min[Axis] = Origin[Axis] + (k - 0.25f) * Cell;
						Max[Axis] = Origin[Axis] + (k + 1.25f) * Cell;
						Min[UAxis] = Origin[UAxis] + (u - 0.1f) * Cell;
						Max[UAxis] = Origin[UAxis] + (U1 + 1.1f) * Cell;
						Min[VAxis] = Origin[VAxis] + (v - 0.1f) * Cell;
						Max[VAxis] = Origin[VAxis] + (V1 + 1.1f) * Cell;
						FBox3f Box(Min, Max);
						Box = Box.Overlap(Bounds.ExpandBy(5.f));
						if (!Box.IsValid) continue;
						Out.Add({ CardForBox(Box, d, Dilation), Surface });
					}
				}
			}
		}
	}
}

void UCEAssetCache::BuildLumenCards(UStaticMesh& Mesh, const FMeshDescription& Description, ELumenCards Kind, bool bMostlyTwoSided)
{
	const int32 Mode = CVarLumenCards.GetValueOnGameThread();
	FStaticMeshRenderData* RenderData = Mesh.GetRenderData();
	if (Mode <= 0 || !RenderData || RenderData->LODResources.Num() == 0) return;
	FStaticMeshLODResources& LOD = RenderData->LODResources[0];
	if (LOD.CardRepresentationData) return; // (built from an asset that has its own)

	FStaticMeshConstAttributes Attributes(Description);
	const TVertexAttributesConstRef<FVector3f> Positions = Attributes.GetVertexPositions();
	FBox3f Bounds(ForceInit);
	for (const FVertexID Vertex : Description.Vertices().GetElementIDs()) Bounds += Positions[Vertex];
	if (!Bounds.IsValid) return;

	TUniquePtr<FCardRepresentationData> Cards = MakeUnique<FCardRepresentationData>();
	FMeshCardsBuildData& Data = Cards->MeshCardsBuildData;
	Data.Bounds = FBox(Bounds);
	Data.bMostlyTwoSided = bMostlyTwoSided;
	const ELumenCardDilationMode Dilation = bMostlyTwoSided ? ELumenCardDilationMode::DilateOneTexel : ELumenCardDilationMode::Disabled;

	const float MinCell = FMath::Max(25.f, CVarLumenCardsCell.GetValueOnGameThread());
	const float Largest = Bounds.GetSize().GetMax();
	bool bFitted = false;
	if (Mode >= 2 && Kind == ELumenCards::Fitted && Largest >= MinCell * 2.f)
	{
		TArray<FTri> Tris;
		Tris.Reserve(Description.Triangles().Num());
		const TVertexInstanceAttributesConstRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
		for (const FTriangleID Triangle : Description.Triangles().GetElementIDs())
		{
			const TArrayView<const FVertexID> V = Description.GetTriangleVertices(Triangle);
			const TArrayView<const FVertexInstanceID> I = Description.GetTriangleVertexInstances(Triangle);
			FTri T;
			for (int32 i = 0; i < 3; ++i) T.P[i] = Positions[V[i]];
			const FVector3f Cross = FVector3f::CrossProduct(T.P[1] - T.P[0], T.P[2] - T.P[0]);
			const float Length = Cross.Size();
			if (Length < 1e-3f) continue;
			// Facing: the way the shading normals point (whichever way the triangle winds).
			const FVector3f Shading = Normals.IsValid() ? Normals[I[0]] + Normals[I[1]] + Normals[I[2]] : FVector3f::ZeroVector;
			T.Normal = Cross / Length;
			if (Shading.SizeSquared() > 1e-4f && T.Normal.Dot(Shading) < 0.f) T.Normal = -T.Normal;
			T.Area = Length * 0.5f;
			Tris.Add(T);
		}
		// The bounds' six cards first, as a small mesh gets (they see its outside whole), then the fitted ones for
		// what they can't see. (Lumen looks a mesh's cards up through a 32-bit mask: past 32 it drops the rest.)
		MeshCardRepresentation::SetCardsFromBounds(Data, Dilation);
		const int32 MaxCards = FMath::Clamp(CVarLumenCardsMax.GetValueOnGameThread(), 6, 32) - Data.CardBuildData.Num();
		// At most 24 cells along the longest side; coarser while that's too many cards, and in the end the ones
		// covering the most surface.
		float Cell = FMath::Max(MinCell, Largest / 24.f);
		TArray<FFitted> Fitted;
		for (int32 Try = 0; Try < 6; ++Try, Cell *= 1.4f)
		{
			if (Try > 0 && Largest < Cell * 3.f) break;
			FitCards(Tris, Bounds, Cell, Dilation, Fitted);
			if (Fitted.Num() <= MaxCards) break;
		}
		if (Fitted.Num() > MaxCards && MaxCards > 0)
		{
			Fitted.Sort([](const FFitted& A, const FFitted& B) { return A.Surface > B.Surface; });
			Fitted.SetNum(MaxCards);
		}
		bFitted = Fitted.Num() > 0 && MaxCards > 0;
		if (bFitted)
		{
			for (const FFitted& F : Fitted) Data.CardBuildData.Add(F.Card);
			// (Grouped by direction, as the engine's own builds are.)
			Data.CardBuildData.StableSort([](const FLumenCardBuildData& A, const FLumenCardBuildData& B) { return A.AxisAlignedDirectionIndex < B.AxisAlignedDirectionIndex; });
		}
		if (bFitted && CVarLumenCardsLog.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Lumen cards: %s %d cards (%.0f x %.0f x %.0f cm, cell %.0f cm, %d triangles)"), *Mesh.GetName(), Data.CardBuildData.Num(),
				Bounds.GetSize().X, Bounds.GetSize().Y, Bounds.GetSize().Z, Cell, Tris.Num());
		}
	}
	if (!bFitted)
	{
		if (Mode >= 2 && Kind == ELumenCards::Fitted && Largest >= MinCell * 2.f && CVarLumenCardsLog.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Lumen cards: %s fell back to its bounds (%.0f x %.0f x %.0f cm)"), *Mesh.GetName(), Bounds.GetSize().X, Bounds.GetSize().Y, Bounds.GetSize().Z);
		}
		MeshCardRepresentation::SetCardsFromBounds(Data, Dilation);
	}
	LOD.CardRepresentationData = Cards.Release(); // (the LOD deletes it)
}
