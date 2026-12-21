// SPDX-License-Identifier: MIT
#include "CEWorld/CENavigation.h"
#include "CEWorld/CECoordinates.h"

namespace
{
	double Cross2D(const FVector& A, const FVector& B) { return A.X * B.Y - A.Y * B.X; }
	/** > 0: B is to the left of the ray O->A (in the XY plane, "left" being positive cross). */
	double Side(const FVector& O, const FVector& A, const FVector& B) { return Cross2D(A - O, B - O); }

	/** Barycentric weights of P (XY) in triangle V; false if outside (with a little slack). */
	bool Barycentric(const FVector V[3], const FVector& P, double& A, double& B, double& C)
	{
		const double Det = (V[1].Y - V[2].Y) * (V[0].X - V[2].X) + (V[2].X - V[1].X) * (V[0].Y - V[2].Y);
		if (FMath::Abs(Det) < 1e-6) return false;
		A = ((V[1].Y - V[2].Y) * (P.X - V[2].X) + (V[2].X - V[1].X) * (P.Y - V[2].Y)) / Det;
		B = ((V[2].Y - V[0].Y) * (P.X - V[2].X) + (V[0].X - V[2].X) * (P.Y - V[2].Y)) / Det;
		C = 1.0 - A - B;
		constexpr double Slack = -1e-4;
		return A >= Slack && B >= Slack && C >= Slack;
	}

	FVector ClosestOnSegment(const FVector& P, const FVector& A, const FVector& B)
	{
		const FVector AB = B - A;
		const double T = FMath::Clamp(((P - A) | AB) / FMath::Max(AB.SizeSquared(), 1e-9), 0.0, 1.0);
		return A + AB * T;
	}
}

void FCENavGraph::Reset()
{
	Meshes.Reset();
	MeshByForm.Reset();
	Triangles.Reset();
	Grid.Reset();
}

void FCENavGraph::Add(const FNavmesh& Navmesh, const FVector& Origin)
{
	if (MeshByForm.Contains(Navmesh.Form)) return;
	MeshByForm.Add(Navmesh.Form, Meshes.Num());
	Meshes.Add({ Navmesh, 0, Origin });
}

void FCENavGraph::Build()
{
	Triangles.Reset();
	Grid.Reset();
	for (FMesh& M : Meshes)
	{
		M.First = Triangles.Num();
		for (const FNavmesh::FTriangle& T : M.Data.Triangles)
		{
			FTri& Out = Triangles.AddDefaulted_GetRef();
			Out.bDeleted = T.IsDeleted();
			for (int32 i = 0; i < 3; ++i)
			{
				Out.V[i] = M.Data.Vertices.IsValidIndex(T.Vertex[i]) ? CEWorld::ToUnrealPosition(M.Data.Vertices[T.Vertex[i]]) + M.Origin : M.Origin;
			}
			Out.Centre = (Out.V[0] + Out.V[1] + Out.V[2]) / 3.0;
		}
	}
	for (const FMesh& M : Meshes)
	{
		for (int32 t = 0; t < M.Data.Triangles.Num(); ++t)
		{
			const FNavmesh::FTriangle& T = M.Data.Triangles[t];
			FTri& Out = Triangles[M.First + t];
			if (Out.bDeleted) continue;
			for (int32 e = 0; e < 3; ++e)
			{
				if (T.Edge[e] < 0) continue;
				if (!T.IsEdgeLink(e))
				{
					Out.Next[e] = M.First + T.Edge[e];
					continue;
				}
				// Into another navmesh: portals both ways; a ledge only down.
				const FNavmesh::FEdgeLink& Link = M.Data.EdgeLinks[T.Edge[e]];
				if (Link.Type == 1) continue;
				const int32* Other = MeshByForm.Find(Link.Navmesh);
				if (Other && Meshes[*Other].Data.Triangles.IsValidIndex(Link.Triangle)) Out.Next[e] = Meshes[*Other].First + Link.Triangle;
			}
		}
	}
	for (int32 i = 0; i < Triangles.Num(); ++i)
	{
		const FTri& T = Triangles[i];
		if (T.bDeleted) continue;
		for (int32 e = 0; e < 3; ++e)
		{
			if (Triangles.IsValidIndex(T.Next[e]) && Triangles[T.Next[e]].bDeleted) Triangles[i].Next[e] = INDEX_NONE;
		}
		FBox2D Bounds(ForceInit);
		for (const FVector& V : T.V) Bounds += FVector2D(V.X, V.Y);
		const FIntPoint Lo(FMath::FloorToInt(Bounds.Min.X / GridSize), FMath::FloorToInt(Bounds.Min.Y / GridSize));
		const FIntPoint Hi(FMath::FloorToInt(Bounds.Max.X / GridSize), FMath::FloorToInt(Bounds.Max.Y / GridSize));
		if ((Hi.X - Lo.X) * (Hi.Y - Lo.Y) > 4096) continue; // a degenerate giant: not worth indexing
		for (int32 X = Lo.X; X <= Hi.X; ++X)
		{
			for (int32 Y = Lo.Y; Y <= Hi.Y; ++Y) Grid.FindOrAdd(FIntPoint(X, Y)).Add(i);
		}
	}
}

FVector FCENavGraph::OnSurface(int32 Index, const FVector& Point) const
{
	if (!Triangles.IsValidIndex(Index)) return Point;
	const FTri& T = Triangles[Index];
	double A, B, C;
	Barycentric(T.V, Point, A, B, C);
	A = FMath::Clamp(A, 0.0, 1.0); B = FMath::Clamp(B, 0.0, 1.0); C = FMath::Clamp(C, 0.0, 1.0);
	const double Sum = FMath::Max(A + B + C, 1e-9);
	return FVector(Point.X, Point.Y, (T.V[0].Z * A + T.V[1].Z * B + T.V[2].Z * C) / Sum);
}

bool FCENavGraph::NearestPoint(const FVector& Point, double MaxDistance, FVector& Out) const
{
	const int32 Index = FindTriangle(Point, 120.0, MaxDistance);
	if (Index == INDEX_NONE) return false;
	const FTri& T = Triangles[Index];
	double A, B, C;
	if (Barycentric(T.V, Point, A, B, C)) { Out = OnSurface(Index, Point); return true; }
	double Best = TNumericLimits<double>::Max();
	for (int32 e = 0; e < 3; ++e)
	{
		const FVector P = ClosestOnSegment(Point, T.V[e], T.V[(e + 1) % 3]);
		if (const double D = FVector::DistSquared(Point, P); D < Best) { Best = D; Out = P; }
	}
	return true;
}

int32 FCENavGraph::FindTriangle(const FVector& Point, double MaxVertical, double MaxSnap) const
{
	int32 Best = INDEX_NONE;
	double BestHeight = MaxVertical;
	int32 Nearest = INDEX_NONE;
	double NearestDistance = MaxSnap * MaxSnap;
	const FIntPoint Here(FMath::FloorToInt(Point.X / GridSize), FMath::FloorToInt(Point.Y / GridSize));
	const int32 Reach = FMath::CeilToInt(MaxSnap / GridSize);
	for (int32 X = Here.X - Reach; X <= Here.X + Reach; ++X)
	{
		for (int32 Y = Here.Y - Reach; Y <= Here.Y + Reach; ++Y)
		{
			const TArray<int32>* Cell = Grid.Find(FIntPoint(X, Y));
			if (!Cell) continue;
			for (const int32 i : *Cell)
			{
				const FTri& T = Triangles[i];
				double A, B, C;
				if (X == Here.X && Y == Here.Y && Barycentric(T.V, Point, A, B, C))
				{
					const double Height = FMath::Abs(Point.Z - (T.V[0].Z * A + T.V[1].Z * B + T.V[2].Z * C));
					if (Height < BestHeight) { BestHeight = Height; Best = i; }
					continue;
				}
				if (Best != INDEX_NONE) continue;
				for (int32 e = 0; e < 3; ++e)
				{
					const double D = FVector::DistSquared(Point, ClosestOnSegment(Point, T.V[e], T.V[(e + 1) % 3]));
					if (D < NearestDistance) { NearestDistance = D; Nearest = i; }
				}
			}
		}
	}
	return Best != INDEX_NONE ? Best : Nearest;
}

int32 FCENavGraph::EdgeTo(int32 A, int32 B) const
{
	for (int32 e = 0; e < 3; ++e) if (Triangles[A].Next[e] == B) return e;
	return INDEX_NONE;
}

bool FCENavGraph::FindPath(const FVector& Start, const FVector& End, double Radius, TArray<FVector>& OutPoints, int32 MaxNodes) const
{
	OutPoints.Reset();
	const int32 From = FindTriangle(Start), To = FindTriangle(End);
	if (From == INDEX_NONE || To == INDEX_NONE) return false;
	const FVector Begin = OnSurface(From, Start), Goal = OnSurface(To, End);
	if (From == To)
	{
		OutPoints.Add(Goal);
		return true;
	}

	// A* over triangles; a triangle's position is where the path entered it (the crossed edge's midpoint).
	struct FNode { double G; int32 Parent; FVector At; bool bClosed; };
	TMap<int32, FNode> Nodes;
	struct FOpen { double F; int32 Tri; bool operator<(const FOpen& O) const { return F < O.F; } };
	TArray<FOpen> Open;
	Nodes.Add(From, { 0.0, INDEX_NONE, Begin, false });
	Open.HeapPush({ FVector::Dist(Begin, Goal), From });
	bool bFound = false;
	int32 Searched = 0;
	while (Open.Num() && Searched < MaxNodes)
	{
		FOpen Top;
		Open.HeapPop(Top);
		FNode& Current = Nodes[Top.Tri];
		if (Current.bClosed) continue;
		Current.bClosed = true;
		++Searched;
		if (Top.Tri == To) { bFound = true; break; }
		const FTri& T = Triangles[Top.Tri];
		const double G = Current.G;
		const FVector At = Current.At;
		for (int32 e = 0; e < 3; ++e)
		{
			const int32 N = T.Next[e];
			if (N == INDEX_NONE) continue;
			const FVector Mid = N == To ? Goal : (T.V[e] + T.V[(e + 1) % 3]) * 0.5;
			const double Cost = G + FVector::Dist(At, Mid);
			FNode* Known = Nodes.Find(N);
			if (Known && (Known->bClosed || Known->G <= Cost)) continue;
			Nodes.Add(N, { Cost, Top.Tri, Mid, false });
			Open.HeapPush({ Cost + FVector::Dist(Mid, Goal), N });
		}
	}
	if (!bFound) return false;

	TArray<int32> Corridor;
	for (int32 At = To; At != INDEX_NONE; At = Nodes[At].Parent) Corridor.Add(At);
	Algo::Reverse(Corridor);

	// Portals (left, right as seen walking through), narrowed by the radius; then the funnel pulls the path taut.
	TArray<TPair<FVector, FVector>> Portals;
	Portals.Emplace(Begin, Begin);
	for (int32 i = 0; i + 1 < Corridor.Num(); ++i)
	{
		const FTri& A = Triangles[Corridor[i]];
		const int32 Edge = EdgeTo(Corridor[i], Corridor[i + 1]);
		FVector P = A.V[Edge], Q = A.V[(Edge + 1) % 3];
		const FTri& B = Triangles[Corridor[i + 1]];
		const FVector Ahead = B.Centre - A.Centre;
		if (Cross2D(Ahead, P - (P + Q) * 0.5) < 0.0) Swap(P, Q); // P on the left
		const double Width = FVector::Dist2D(P, Q);
		if (Width > 2.0 * Radius)
		{
			const FVector Along = (Q - P) / Width;
			P += Along * Radius;
			Q -= Along * Radius;
		}
		else P = Q = (P + Q) * 0.5;
		Portals.Emplace(P, Q);
	}
	Portals.Emplace(Goal, Goal);

	FVector Apex = Portals[0].Key, Left = Apex, Right = Apex;
	int32 ApexIndex = 0, LeftIndex = 0, RightIndex = 0;
	for (int32 i = 1; i < Portals.Num(); ++i)
	{
		const FVector& L = Portals[i].Key;
		const FVector& R = Portals[i].Value;
		// The right side closes in (R no further right than the funnel's right edge).
		if (Side(Apex, Right, R) >= 0.0)
		{
			if (Apex.Equals(Right) || Side(Apex, Left, R) < 0.0)
			{
				Right = R;
				RightIndex = i;
			}
			else
			{
				// R crossed the left edge: the left corner is a turn.
				OutPoints.Add(Left);
				Apex = Left;
				ApexIndex = LeftIndex;
				Left = Right = Apex;
				LeftIndex = RightIndex = ApexIndex;
				i = ApexIndex;
				continue;
			}
		}
		if (Side(Apex, Left, L) <= 0.0)
		{
			if (Apex.Equals(Left) || Side(Apex, Right, L) > 0.0)
			{
				Left = L;
				LeftIndex = i;
			}
			else
			{
				OutPoints.Add(Right);
				Apex = Right;
				ApexIndex = RightIndex;
				Left = Right = Apex;
				LeftIndex = RightIndex = ApexIndex;
				i = ApexIndex;
				continue;
			}
		}
	}
	if (OutPoints.IsEmpty() || !OutPoints.Last().Equals(Goal)) OutPoints.Add(Goal);
	return true;
}
