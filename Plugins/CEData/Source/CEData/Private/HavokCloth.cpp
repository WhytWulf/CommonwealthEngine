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

bool CEData::Havok::ReadCloth(TConstArrayView<uint8> Bytes, FNifCloth& Out, FString& OutError)
{
	FPackfile P;
	P.Bytes = Bytes;
	if (!P.Parse(OutError)) return false;
	const TArray<int32> Sims = P.ObjectsOf(TEXT("hclSimClothData"));
	const TArray<int32> Poses = P.ObjectsOf(TEXT("hclSimClothPose"));
	const TArray<int32> Skeletons = P.ObjectsOf(TEXT("hkaSkeleton"));
	if (Sims.IsEmpty() || Poses.IsEmpty() || Skeletons.IsEmpty()) { OutError = TEXT("no simulation, pose or skeleton"); return false; }
	constexpr int32 MaxParticles = 8192;
	// hclSimClothData: gravity at 16; particle data (mass, inverse mass, radius, friction) at 56; fixed particles at 72;
	// triangle indices at 88.
	const int32 Sim = Sims[0];
	Out.Gravity = P.Vector(Sim + 16);
	int32 NumData = 0, NumTriangles = 0, NumPose = 0;
	const int32 Data = P.ArrayData(Sim + 56, NumData, MaxParticles);
	const int32 Triangles = P.ArrayData(Sim + 88, NumTriangles, MaxParticles * 6);
	// hclSimClothPose: rest positions (four floats each) at 24.
	const int32 Pose = P.ArrayData(Poses[0] + 24, NumPose, MaxParticles);
	if (Data < 0 || Pose < 0 || Triangles < 0 || NumPose == 0 || NumData != NumPose) { OutError = TEXT("particles unreadable"); return false; }
	Out.Particles.SetNum(NumPose);
	for (int32 i = 0; i < NumPose; ++i)
	{
		FNifCloth::FParticle& Particle = Out.Particles[i];
		Particle.Rest = P.Vector(Pose + i * 16);
		Particle.InvMass = FMath::Max(P.Get<float>(Data + i * 16 + 4), 0.f);
		Particle.Radius = FMath::Clamp(P.Get<float>(Data + i * 16 + 8), 0.f, 50.f);
	}
	Out.Triangles.SetNum(NumTriangles - NumTriangles % 3);
	for (int32 i = 0; i < Out.Triangles.Num(); ++i)
	{
		Out.Triangles[i] = P.Get<uint16>(Triangles + i * 2);
		if (Out.Triangles[i] >= NumPose) { OutError = TEXT("triangle index out of range"); return false; }
	}
	auto Valid = [NumPose](int32 A, int32 B) { return A < NumPose && B < NumPose && A != B; };
	// Link sets: particles A, B, rest length, then (compressible) the length it may shrink to, then stiffness.
	auto ReadLinks = [&](const TCHAR* Class, int32 Stride, bool bStretchOnly, bool bCompressible)
	{
		for (const int32 Set : P.ObjectsOf(Class))
		{
			int32 Num = 0;
			const int32 At = P.ArrayData(Set + 32, Num, MaxParticles * 16);
			for (int32 i = 0; At >= 0 && i < Num; ++i)
			{
				const int32 E = At + i * Stride;
				FNifCloth::FLink L;
				L.A = P.Get<uint16>(E);
				L.B = P.Get<uint16>(E + 2);
				L.Rest = P.Get<float>(E + 4);
				L.MinLength = bStretchOnly ? 0.f : bCompressible ? P.Get<float>(E + 8) : L.Rest;
				L.Stiffness = FMath::Clamp(P.Get<float>(E + (bCompressible ? 12 : 8)), 0.f, 1.f);
				if (Valid(L.A, L.B) && L.Rest > 0.f && L.Rest < 1000.f) Out.Links.Add(L);
			}
		}
	};
	ReadLinks(TEXT("hclStandardLinkConstraintSet"), 12, false, false);
	ReadLinks(TEXT("hclStretchLinkConstraintSet"), 12, true, false);
	ReadLinks(TEXT("hclCompressibleLinkConstraintSet"), 16, false, true);
	// Reach: particle, reference vertex, how far it may stray from where the body carries it (then the normal limits);
	// the set's stiffness at 52.
	for (const int32 Set : P.ObjectsOf(TEXT("hclLocalRangeConstraintSet")))
	{
		int32 Num = 0;
		const int32 At = P.ArrayData(Set + 32, Num, MaxParticles);
		Out.RangeStiffness = FMath::Clamp(P.Get<float>(Set + 52), 0.f, 1.f);
		for (int32 i = 0; At >= 0 && i < Num; ++i)
		{
			FNifCloth::FRange R;
			R.Particle = P.Get<uint16>(At + i * 16);
			R.MaxDistance = P.Get<float>(At + i * 16 + 4);
			R.MaxNormal = P.Get<float>(At + i * 16 + 8);
			R.MinNormal = P.Get<float>(At + i * 16 + 12);
			if (!(R.MinNormal <= R.MaxNormal)) { R.MaxNormal = R.MaxDistance; R.MinNormal = -R.MaxDistance; }
			if (R.Particle < NumPose && R.MaxDistance >= 0.f && R.MaxDistance < 1000.f) Out.Ranges.Add(R);
		}
	}
	// The bones it moves: hclSimpleMeshBoneDeformOperator's (bone, triangle) pairs at 40, as byte offsets (bones 64
	// apart in the transform set, the skeleton's bones; triangle corners 2 apart).
	int32 NumBones = 0;
	const int32 BoneNames = P.ArrayData(Skeletons[0] + 40, NumBones, 4096);
	for (const int32 Op : P.ObjectsOf(TEXT("hclSimpleMeshBoneDeformOperator")))
	{
		int32 Num = 0;
		const int32 At = P.ArrayData(Op + 40, Num, 4096);
		for (int32 i = 0; At >= 0 && i < Num; ++i)
		{
			const int32 Bone = P.Get<uint16>(At + i * 4) / 64;
			const int32 Corner = P.Get<uint16>(At + i * 4 + 2) / 2;
			if (Bone >= NumBones || Corner + 2 >= Out.Triangles.Num()) continue;
			FNifCloth::FBone B;
			B.Name = P.String(BoneNames + Bone * 16);
			B.Corner = Corner;
			if (!B.Name.IsEmpty()) Out.Bones.Add(MoveTemp(B));
		}
	}
	if (Out.Bones.IsEmpty()) { OutError = TEXT("moves no bones"); return false; }

	// Where the body carries the particles: hclObjectSpaceSkinPNOperator skins a reference mesh on the body's bones.
	// Its transform subset (bone indices) at 48 with each bone's skin-to-bone matrix at 32 (column-major 4x4); blocks
	// of 16 vertices blended on 4, 3, 2 or 1 bones (arrays at 72, 88, 104, 120; which comes next by the control bytes
	// at 136): the vertices, then bone indices and weights (out of 255) vertex by vertex. Particles with reach limits
	// take their reference vertex's weights; fixed ones their vertex in hclMoveParticlesOperator's (vertex, particle).
	struct FSkinned { TArray<int32, TInlineAllocator<4>> Bones; TArray<float, TInlineAllocator<4>> Weights; };
	struct FSkin { TArray<FString> Names; TArray<FMatrix44f> SkinToBone; TArray<FVector3f> BonePlaces; TMap<int32, FSkinned> Vertices; };
	TArray<FSkin> Skins;
	for (const int32 Op : P.ObjectsOf(TEXT("hclObjectSpaceSkinPNOperator")))
	{
		FSkin& Skin = Skins.AddDefaulted_GetRef();
		int32 NumSubset = 0, NumMatrices = 0, NumControl = 0;
		const int32 Subset = P.ArrayData(Op + 48, NumSubset, 1024);
		const int32 Matrices = P.ArrayData(Op + 32, NumMatrices, 1024);
		const int32 Control = P.ArrayData(Op + 136, NumControl, 4096);
		if (Subset < 0 || Matrices < 0 || Control < 0 || NumSubset != NumMatrices) { Skins.Pop(); continue; }
		for (int32 b = 0; b < NumSubset; ++b)
		{
			const int32 Bone = P.Get<uint16>(Subset + b * 2);
			Skin.Names.Add(Bone < NumBones ? P.String(BoneNames + Bone * 16) : FString());
			FMatrix44f M;
			for (int32 Col = 0; Col < 4; ++Col) for (int32 Row = 0; Row < 4; ++Row) M.M[Col][Row] = P.Get<float>(Matrices + b * 64 + Col * 16 + Row * 4);
			Skin.SkinToBone.Add(M);
			Skin.BonePlaces.Add(M.Inverse().GetOrigin());
		}
		int32 Taken[4] = { 0, 0, 0, 0 };
		for (int32 c = 0; c < NumControl; ++c)
		{
			const int32 Kind = P.Get<uint8>(Control + c);
			if (Kind > 3) break;
			const int32 Blend = 4 - Kind;
			int32 NumBlocks = 0;
			const int32 Blocks = P.ArrayData(Op + 72 + Kind * 16, NumBlocks, 4096);
			if (Blocks < 0 || Taken[Kind] >= NumBlocks) break;
			const int32 Size = 32 + 32 * Blend + (Blend > 1 ? 16 * Blend : 0);
			const int32 Block = Blocks + Size * Taken[Kind]++;
			for (int32 v = 0; v < 16; ++v)
			{
				const int32 Vertex = P.Get<uint16>(Block + v * 2);
				if (Skin.Vertices.Contains(Vertex)) continue;
				FSkinned& W = Skin.Vertices.Add(Vertex);
				for (int32 k = 0; k < Blend; ++k)
				{
					const int32 Bone = P.Get<uint16>(Block + 32 + (v * Blend + k) * 2);
					const float Weight = Blend > 1 ? P.Get<uint8>(Block + 32 + 32 * Blend + v * Blend + k) / 255.f : 1.f;
					if (Weight > 0.f && Bone < NumSubset) { W.Bones.Add(Bone); W.Weights.Add(Weight); }
				}
			}
		}
	}
	auto Carry = [&](int32 Particle, int32 Vertex)
	{
		// The skin whose bones for that vertex lie nearest the particle (the reference mesh it belongs to).
		FNifCloth::FParticle& Particle_ = Out.Particles[Particle];
		const FSkin* Best = nullptr;
		const FSkinned* BestW = nullptr;
		float BestDistance = TNumericLimits<float>::Max();
		for (const FSkin& Skin : Skins)
		{
			const FSkinned* W = Skin.Vertices.Find(Vertex);
			if (!W || W->Bones.IsEmpty()) continue;
			FVector3f Centre = FVector3f::ZeroVector;
			float Sum = 0.f;
			for (int32 k = 0; k < W->Bones.Num(); ++k) { Centre += Skin.BonePlaces[W->Bones[k]] * W->Weights[k]; Sum += W->Weights[k]; }
			const float D = FVector3f::Dist(Centre / FMath::Max(Sum, 1e-3f), Particle_.Rest);
			if (D < BestDistance) { BestDistance = D; Best = &Skin; BestW = W; }
		}
		if (!Best) return;
		Particle_.Carriers.Reset();
		for (int32 k = 0; k < BestW->Bones.Num() && k < 4; ++k)
		{
			const int32 b = BestW->Bones[k];
			if (Best->Names[b].IsEmpty()) continue;
			const FVector4f L = Best->SkinToBone[b].TransformFVector4(FVector4f(Particle_.Rest, 1.f));
			Particle_.Carriers.Add({ Best->Names[b], FVector3f(L.X, L.Y, L.Z), BestW->Weights[k] });
		}
	};
	if (Skins.Num())
	{
		for (const int32 Op : P.ObjectsOf(TEXT("hclMoveParticlesOperator")))
		{
			int32 Num = 0;
			const int32 At = P.ArrayData(Op + 32, Num, MaxParticles);
			for (int32 i = 0; At >= 0 && i < Num; ++i)
			{
				const int32 Vertex = P.Get<uint16>(At + i * 4), Particle = P.Get<uint16>(At + i * 4 + 2);
				if (Particle < NumPose) Carry(Particle, Vertex);
			}
		}
		for (const int32 Set : P.ObjectsOf(TEXT("hclLocalRangeConstraintSet")))
		{
			int32 Num = 0;
			const int32 At = P.ArrayData(Set + 32, Num, MaxParticles);
			for (int32 i = 0; At >= 0 && i < Num; ++i)
			{
				const int32 Particle = P.Get<uint16>(At + i * 16), Vertex = P.Get<uint16>(At + i * 16 + 2);
				if (Particle < NumPose && Out.Particles[Particle].Carriers.IsEmpty()) Carry(Particle, Vertex);
			}
		}
	}
	return true;
}
