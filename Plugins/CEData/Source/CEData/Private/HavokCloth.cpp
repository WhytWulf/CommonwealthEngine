// SPDX-License-Identifier: MIT
// Havok cloth (hcl) packfiles, as NIFs carry them in BSClothExtraData: only the collidables (body capsules the cloth
// keeps out of) are read. The simulation itself is ours (CEWorld's spring bones).
#include "HavokCloth.h"
#include "HavokPackfile.h"

bool CEData::Havok::ReadClothColliders(TConstArrayView<uint8> Bytes, TArray<FNifClothCollider>& Out, FString& OutError)
{
	FPackfile P;
	P.Bytes = Bytes;
	if (!P.Parse(OutError)) return false;
	for (const int32 C : P.ObjectsOf(TEXT("hclCollidable")))
	{
		// hclCollidable: name at 16; transform at 32 (three rotation columns of four floats, then the translation);
		// the shape at 136.
		const FVector3f Cols[3] = { P.Vector(C + 32), P.Vector(C + 48), P.Vector(C + 64) };
		const FVector3f T = P.Vector(C + 80);
		auto ToMesh = [&](const FVector3f& L) { return T + Cols[0] * L.X + Cols[1] * L.Y + Cols[2] * L.Z; };
		const int32 Shape = P.Pointer(C + 136);
		const FString& Class = P.Class(Shape);
		FNifClothCollider Collider;
		Collider.Name = P.String(C + 16);
		Collider.Origin = T;
		if (Class == TEXT("hclCapsuleShape"))
		{
			// Start, end, direction, radius.
			Collider.Start = ToMesh(P.Vector(Shape + 32));
			Collider.End = ToMesh(P.Vector(Shape + 48));
			Collider.StartRadius = Collider.EndRadius = P.Get<float>(Shape + 80);
		}
		else if (Class == TEXT("hclTaperedCapsuleShape"))
		{
			// Small end, big end, ... their radii at 144 and 148.
			Collider.Start = ToMesh(P.Vector(Shape + 32));
			Collider.End = ToMesh(P.Vector(Shape + 48));
			Collider.StartRadius = P.Get<float>(Shape + 144);
			Collider.EndRadius = P.Get<float>(Shape + 148);
		}
		else continue;
		const float MaxRadius = FMath::Max(Collider.StartRadius, Collider.EndRadius);
		if (!(MaxRadius > 0.f && MaxRadius < 100.f) || Collider.Start.ContainsNaN() || Collider.End.ContainsNaN() || FVector3f::Dist(Collider.Start, T) > 200.f) continue;
		Out.Add(MoveTemp(Collider));
	}
	return true;
}
