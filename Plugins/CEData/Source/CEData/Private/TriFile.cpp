// SPDX-License-Identifier: MIT
#include "CEData/TriFile.h"

bool CEData::ReadTri(TConstArrayView64<uint8> Bytes, FTriMorphs& Out, FString& OutError)
{
	Out = FTriMorphs();
	if (Bytes.Num() < 64 || FMemory::Memcmp(Bytes.GetData(), "FRTRI003", 8) != 0)
	{
		OutError = TEXT("not a FRTRI003 file");
		return false;
	}
	int32 H[11];
	FMemory::Memcpy(H, Bytes.GetData() + 8, sizeof(H));
	const int32 V = H[0], T = H[1], Q = H[2], LabelledVerts = H[3], LabelledSurf = H[4], UVs = H[5], DiffMorphs = H[7], StatMorphs = H[8], StatVerts = H[9];
	if (V < 0 || T < 0 || Q < 0 || UVs < 0 || DiffMorphs < 0 || StatVerts < 0 || V > 1000000)
	{
		OutError = TEXT("bad header");
		return false;
	}
	if (LabelledVerts != 0 || LabelledSurf != 0)
	{
		OutError = TEXT("labelled points aren't supported");
		return false;
	}
	int64 At = 64 + int64(V) * 12 + int64(StatVerts) * 12 + int64(T) * 12 + int64(Q) * 16;
	if (UVs > 0) At += int64(UVs) * 8 + int64(T) * 12 + int64(Q) * 16;
	auto Need = [&](int64 N) { return At + N <= Bytes.Num(); };
	Out.NumVertices = V;
	for (int32 m = 0; m < DiffMorphs; ++m)
	{
		int32 Length = 0;
		if (!Need(4)) break;
		FMemory::Memcpy(&Length, Bytes.GetData() + At, 4);
		At += 4;
		if (Length < 0 || !Need(int64(Length) + 4 + int64(V) * 6))
		{
			OutError = FString::Printf(TEXT("morph %d runs past the end"), m);
			return false;
		}
		const ANSICHAR* Chars = reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + At);
		int32 NameLength = 0;
		while (NameLength < Length && Chars[NameLength]) ++NameLength;
		const FString Name(NameLength, Chars);
		At += Length;
		float Scale = 0.f;
		FMemory::Memcpy(&Scale, Bytes.GetData() + At, 4);
		At += 4;
		TArray<FVector3f>& Deltas = Out.Morphs.Add(Name);
		Deltas.SetNumUninitialized(V);
		const int16* D = reinterpret_cast<const int16*>(Bytes.GetData() + At);
		for (int32 v = 0; v < V; ++v)
		{
			int16 C[3];
			FMemory::Memcpy(C, D + v * 3, 6);
			Deltas[v] = FVector3f(C[0], C[1], C[2]) * Scale;
		}
		At += int64(V) * 6;
	}
	(void)StatMorphs; // stat morphs (vertex subsets) aren't used by the chargen files
	return true;
}

bool CEData::ReadBodyTri(TConstArrayView64<uint8> Bytes, FBodyTriMorphs& Out, FString& OutError)
{
	Out = FBodyTriMorphs();
	if (Bytes.Num() < 6 || FMemory::Memcmp(Bytes.GetData(), "PIRT", 4) != 0)
	{
		OutError = TEXT("not a PIRT file");
		return false;
	}
	int64 At = 4;
	bool bOk = true;
	auto U8 = [&]() -> uint8 { if (At + 1 > Bytes.Num()) { bOk = false; return 0; } return Bytes[At++]; };
	auto U16 = [&]() -> uint16 { if (At + 2 > Bytes.Num()) { bOk = false; return 0; } uint16 V; FMemory::Memcpy(&V, Bytes.GetData() + At, 2); At += 2; return V; };
	auto Name = [&]() -> FString
	{
		const uint8 N = U8();
		if (!bOk || At + N > Bytes.Num()) { bOk = false; return FString(); }
		FString V(N, reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + At));
		At += N;
		return V;
	};
	const uint16 NumShapes = U16();
	for (uint16 sh = 0; sh < NumShapes && bOk; ++sh)
	{
		TMap<FString, FBodyTriMorph>& Shape = Out.Shapes.FindOrAdd(Name());
		const uint16 NumMorphs = U16();
		for (uint16 m = 0; m < NumMorphs && bOk; ++m)
		{
			const FString Morph = Name();
			float Scale = 0.f;
			if (At + 4 > Bytes.Num()) { bOk = false; break; }
			FMemory::Memcpy(&Scale, Bytes.GetData() + At, 4);
			At += 4;
			const uint16 Count = U16();
			if (!bOk || At + int64(Count) * 8 > Bytes.Num()) { bOk = false; break; }
			FBodyTriMorph& Out1 = Shape.FindOrAdd(Morph);
			Out1.Vertices.SetNum(Count);
			Out1.Offsets.SetNum(Count);
			for (int32 v = 0; v < Count; ++v)
			{
				uint16 Index;
				int16 D[3];
				FMemory::Memcpy(&Index, Bytes.GetData() + At, 2);
				FMemory::Memcpy(D, Bytes.GetData() + At + 2, 6);
				At += 8;
				Out1.Vertices[v] = Index;
				Out1.Offsets[v] = FVector3f(D[0], D[1], D[2]) * Scale;
			}
		}
	}
	if (!bOk)
	{
		OutError = FString::Printf(TEXT("runs past the end at %lld"), At);
		return false;
	}
	return true;
}
