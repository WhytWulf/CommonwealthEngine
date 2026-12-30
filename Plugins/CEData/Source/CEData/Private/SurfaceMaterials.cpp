// SPDX-License-Identifier: MIT
#include "CEData/SurfaceMaterials.h"
#include "CEData/FormDatabase.h"
#include "CEData/HavokPhysics.h"
#include "CEData/LandRecords.h"
#include "CEData/NifFile.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

uint32 CEData::HavokMaterialId(FStringView Name)
{
	uint32 Crc = 0;
	for (const TCHAR C : Name)
	{
		Crc ^= uint8(FChar::ToLower(C));
		for (int32 b = 0; b < 8; ++b) Crc = (Crc >> 1) ^ ((Crc & 1u) ? 0xEDB88320u : 0u);
	}
	return Crc;
}

void FSurfaceMaterials::Add(const FMaterial& Material)
{
	ByForm.Add(Material.Form, Material);
	if (Material.HavokId) ByHavokId.FindOrAdd(Material.HavokId, Material.Form);
}

void FSurfaceMaterials::Build(const FFormDatabase& Database)
{
	ByForm.Reset();
	ByHavokId.Reset();
	for (const FFormKey& Form : Database.GetFormsOfType(CEData::MakeTag("MATT")))
	{
		FRecordData R;
		FString Error;
		if (!Database.Read(Form, R, Error)) continue;
		FMaterial M;
		M.Form = Form;
		M.Parent = R.GetFormKey(CEData::MakeTag("PNAM"));
		M.EditorId = R.GetString(CEData::MakeTag("EDID"));
		M.Name = R.GetString(CEData::MakeTag("MNAM"));
		M.HavokId = M.Name.IsEmpty() ? 0 : CEData::HavokMaterialId(M.Name);
		Add(M);
	}
}

FFormKey FSurfaceMaterials::FindByName(FStringView Name) const
{
	const uint32 Id = CEData::HavokMaterialId(Name);
	const FFormKey Found = FindByHavokId(Id);
	if (!Found.IsNull()) return Found;
	for (const TPair<FFormKey, FMaterial>& M : ByForm)
	{
		if (FStringView(M.Value.Name).Equals(Name, ESearchCase::IgnoreCase)) return M.Key;
	}
	return FFormKey();
}

FFormKey FSurfaceMaterials::FindByEditorIdPart(const FString& Part) const
{
	if (Part.IsEmpty()) return FFormKey();
	for (const TPair<FFormKey, FMaterial>& M : ByForm)
	{
		if (M.Value.EditorId.Equals(Part, ESearchCase::IgnoreCase) || M.Value.Name.Equals(Part, ESearchCase::IgnoreCase)) return M.Key;
	}
	// The shortest editor ID containing it (Metal -> Material_Metal rather than MaterialMetalVertibirdChassisLarge).
	FFormKey Best;
	int32 BestLength = MAX_int32;
	for (const TPair<FFormKey, FMaterial>& M : ByForm)
	{
		if (M.Value.EditorId.Contains(Part) && M.Value.EditorId.Len() < BestLength) { Best = M.Key; BestLength = M.Value.EditorId.Len(); }
	}
	return Best;
}

FString FSurfaceMaterials::Describe(const FFormKey& Material) const
{
	if (Material.IsNull()) return TEXT("none");
	const FMaterial* M = Find(Material);
	return M ? M->EditorId : FString::Printf(TEXT("? (%s)"), *Material.ToString());
}

int32 FSurfaceMaterials::PickListed(TConstArrayView<FFormKey> Listed, const FFormKey& Surface) const
{
	FFormKey At = Surface;
	for (int32 Depth = 0; Depth < 16 && !At.IsNull(); ++Depth)
	{
		const int32 Index = Listed.IndexOfByKey(At);
		if (Index != INDEX_NONE) return Index;
		At = ParentOf(At);
	}
	return INDEX_NONE;
}

FFormKey FSurfaceMaterials::NamedInPath(const FString& Path, TConstArrayView<FFormKey> Among) const
{
	FFormKey Best;
	int32 BestLength = 0;
	auto Try = [&](const FFormKey& Candidate, const FMaterial& Named)
	{
		// The root (no parent: "Generic") names nothing.
		if (Named.Parent.IsNull() || Named.Name.Len() < 4 || Named.Name.Len() <= BestLength) return;
		if (Path.Contains(Named.Name, ESearchCase::IgnoreCase)) { Best = Candidate; BestLength = Named.Name.Len(); }
	};
	if (Among.Num() == 0)
	{
		for (const TPair<FFormKey, FMaterial>& M : ByForm) Try(M.Key, M.Value);
		return Best;
	}
	for (const FFormKey& Candidate : Among)
	{
		// The candidate's own name, or a parent's (Concrete is a Stone).
		FFormKey At = Candidate;
		for (int32 Depth = 0; Depth < 16 && !At.IsNull(); ++Depth)
		{
			const FMaterial* M = Find(At);
			if (!M) break;
			Try(Candidate, *M);
			At = M->Parent;
		}
	}
	return Best;
}

FFormKey FSurfaceMaterials::ChooseForMesh(TConstArrayView<uint32> HavokIds, const FString& MeshPath) const
{
	TArray<FFormKey, TInlineAllocator<8>> Known;
	int32 Unknown = 0;
	for (const uint32 Id : HavokIds)
	{
		const FFormKey M = FindByHavokId(Id);
		if (M.IsNull()) ++Unknown;
		else Known.AddUnique(M);
	}
	// The path without its folders' common start.
	FString Path = MeshPath;
	Path.RemoveFromStart(TEXT("meshes/"), ESearchCase::IgnoreCase);
	if (Known.Num() == 1 && Unknown == 0) return Known[0];
	if (Known.Num() > 0)
	{
		// Never one the collision doesn't have: a "metal" building's floor is concrete and carpet.
		const FFormKey Named = NamedInPath(Path, Known);
		return Named.IsNull() ? Known[0] : Named;
	}
	return NamedInPath(Path, {});
}

void CEData::ReadNifSurfaceMaterials(TConstArrayView64<uint8> Nif, TArray<uint32>& Out)
{
	// bhkPhysicsSystem: a byte count, then a Havok packfile (it starts with this signature).
	static const uint8 Signature[8] = { 0x57, 0xE0, 0xE0, 0x57, 0x10, 0xC0, 0xC0, 0x10 };
	for (int64 At = 4; At + 8 <= Nif.Num(); ++At)
	{
		if (Nif[At] != Signature[0] || FMemory::Memcmp(Nif.GetData() + At, Signature, 8) != 0) continue;
		uint32 Size = 0;
		FMemory::Memcpy(&Size, Nif.GetData() + At - 4, 4);
		if (Size < 64 || At + int64(Size) > Nif.Num() || Size > uint32(MAX_int32)) continue;
		FHavokPhysics Physics;
		FString Error;
		if (CEData::ReadHavokPhysics(TConstArrayView<uint8>(Nif.GetData() + At, int32(Size)), Physics, Error))
		{
			for (const FHavokBody& Body : Physics.Bodies)
			{
				if (FNifMesh::IsLayerPassable(Body.Layer)) continue;
				for (const uint32 Id : Body.Materials) Out.AddUnique(Id);
			}
		}
		At += Size - 1;
	}
}

FFormKey CEData::DominantLandTexture(const FLandData& Land, float X, float Y)
{
	constexpr int32 Q = FLandData::QuadrantSize;
	const float Col = FMath::Clamp(X / FLandData::Spacing, 0.f, float(FLandData::Size - 1));
	const float Row = FMath::Clamp(Y / FLandData::Spacing, 0.f, float(FLandData::Size - 1));
	const int32 Quadrant = (Row >= Q - 1 ? 2 : 0) | (Col >= Q - 1 ? 1 : 0);
	const float R = Row - ((Quadrant & 2) ? Q - 1 : 0), C = Col - ((Quadrant & 1) ? Q - 1 : 0);
	const int32 R0 = FMath::Clamp(FMath::FloorToInt(R), 0, Q - 2), C0 = FMath::Clamp(FMath::FloorToInt(C), 0, Q - 2);
	const float Fr = FMath::Clamp(R - R0, 0.f, 1.f), Fc = FMath::Clamp(C - C0, 0.f, 1.f);
	const FLandData::FQuadrant& Quad = Land.Quadrants[Quadrant];
	// Each layer is painted over those before it (as the terrain draws and ground grass grows).
	TArray<TPair<FFormKey, float>, TInlineAllocator<8>> Shown;
	Shown.Emplace(Quad.Base, 1.f);
	for (const FLandData::FLayer& Layer : Quad.Layers)
	{
		if (Layer.Weights.Num() != Q * Q) continue;
		auto W = [&](int32 r, int32 c) { return Layer.Weights[r * Q + c]; };
		const float Weight = FMath::Lerp(FMath::Lerp(W(R0, C0), W(R0, C0 + 1), Fc), FMath::Lerp(W(R0 + 1, C0), W(R0 + 1, C0 + 1), Fc), Fr);
		if (Weight <= 0.f) continue;
		for (TPair<FFormKey, float>& S : Shown) S.Value *= 1.f - Weight;
		Shown.Emplace(Layer.Texture, Weight);
	}
	// The same texture painted twice adds up.
	FFormKey Best;
	float BestWeight = -1.f;
	for (int32 i = 0; i < Shown.Num(); ++i)
	{
		float Total = 0.f;
		for (const TPair<FFormKey, float>& S : Shown) if (S.Key == Shown[i].Key) Total += S.Value;
		if (Total > BestWeight) { BestWeight = Total; Best = Shown[i].Key; }
	}
	return Best;
}

FFormKey CEData::ReadLandTextureMaterial(const FFormDatabase& Database, const FFormKey& LandTexture)
{
	FRecordData R;
	FString Error;
	if (LandTexture.IsNull() || !Database.Read(LandTexture, R, Error) || R.Type != CEData::MakeTag("LTEX")) return FFormKey();
	return R.GetFormKey(CEData::MakeTag("MNAM"));
}
