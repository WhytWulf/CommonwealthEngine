// SPDX-License-Identifier: MIT
#include "CEData/Navmesh.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"

namespace
{
	struct FNavReader
	{
		TConstArrayView<uint8> Data;
		int32 At = 0;
		bool bOk = true;
		template <typename T> T Get()
		{
			T V{};
			if (At + int32(sizeof(T)) > Data.Num()) { bOk = false; return V; }
			FMemory::Memcpy(&V, Data.GetData() + At, sizeof(T));
			At += sizeof(T);
			return V;
		}
		/** An array's u32 count, sanity-bounded by the bytes left (each element at least MinSize). */
		int32 Count(int32 MinSize)
		{
			const uint32 N = Get<uint32>();
			if (!bOk || int64(N) * MinSize > Data.Num() - At) { bOk = false; return 0; }
			return int32(N);
		}
	};
}

bool CEData::DecodeNavmesh(const FRecordData& R, FNavmesh& Out, FString* OutError)
{
	auto Fail = [&](const TCHAR* Why) { if (OutError) *OutError = Why; return false; };
	if (R.Type != MakeTag("NAVM")) return Fail(TEXT("not a NAVM"));
	Out = FNavmesh();
	Out.Form = R.Form;
	FNavReader In{ R.Get(MakeTag("NVNM")) };
	if (In.Data.IsEmpty()) return Fail(TEXT("no NVNM"));
	const uint32 Version = In.Get<uint32>();
	if (Version != 15) return Fail(TEXT("not version 15"));
	In.Get<uint32>(); // CRC of "PathingCell"
	const uint32 World = In.Get<uint32>();
	if (World)
	{
		Out.World = R.ResolveFormId(World);
		const int16 GridY = In.Get<int16>();
		const int16 GridX = In.Get<int16>();
		Out.Grid = FIntPoint(GridX, GridY);
	}
	else
	{
		const uint32 Cell = In.Get<uint32>();
		if (Cell) Out.Cell = R.ResolveFormId(Cell);
	}
	const int32 NumVertices = In.Count(12);
	Out.Vertices.Reserve(NumVertices);
	for (int32 i = 0; i < NumVertices; ++i)
	{
		const float X = In.Get<float>(), Y = In.Get<float>(), Z = In.Get<float>();
		Out.Vertices.Emplace(X, Y, Z);
	}
	const int32 NumTriangles = In.Count(21);
	Out.Triangles.Reserve(NumTriangles);
	for (int32 i = 0; i < NumTriangles; ++i)
	{
		FNavmesh::FTriangle& T = Out.Triangles.AddDefaulted_GetRef();
		for (uint16& V : T.Vertex) V = In.Get<uint16>();
		for (int16& E : T.Edge) E = In.Get<int16>();
		In.Get<float>(); // height
		In.Get<uint8>();
		T.Flags = In.Get<uint16>();
		T.Cover = In.Get<uint16>();
	}
	const int32 NumLinks = In.Count(11);
	for (int32 i = 0; i < NumLinks; ++i)
	{
		FNavmesh::FEdgeLink& L = Out.EdgeLinks.AddDefaulted_GetRef();
		L.Type = In.Get<uint32>();
		const uint32 Mesh = In.Get<uint32>();
		if (Mesh) L.Navmesh = R.ResolveFormId(Mesh);
		L.Triangle = In.Get<int16>();
		L.Edge = In.Get<uint8>();
	}
	const int32 NumDoors = In.Count(10);
	for (int32 i = 0; i < NumDoors; ++i)
	{
		FNavmesh::FDoorLink& D = Out.DoorLinks.AddDefaulted_GetRef();
		D.Triangle = In.Get<int16>();
		In.Get<uint32>(); // CRC of "PathingDoor"
		const uint32 Door = In.Get<uint32>();
		if (Door) D.Door = R.ResolveFormId(Door);
	}
	// Cover, waypoints and the lookup grid follow; the world builds its own lookup.
	if (!In.bOk) return Fail(TEXT("cut short"));
	// Drop references to vertices or triangles that don't exist.
	for (FNavmesh::FTriangle& T : Out.Triangles)
	{
		for (int32 e = 0; e < 3; ++e)
		{
			if (T.Vertex[e] >= Out.Vertices.Num()) T.Flags |= FNavmesh::FTriangle::Deleted;
			if (T.IsEdgeLink(e) ? !Out.EdgeLinks.IsValidIndex(T.Edge[e]) : (T.Edge[e] >= Out.Triangles.Num())) { T.Edge[e] = -1; T.Flags &= ~(1 << e); }
		}
	}
	return true;
}
