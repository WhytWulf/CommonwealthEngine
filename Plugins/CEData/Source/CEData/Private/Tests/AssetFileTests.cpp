// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/DataVfs.h"
#include "CEData/DdsFile.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/MaterialFile.h"
#include "CEData/Mo2Instance.h"
#include "CEData/NifFile.h"
#include "CEData/PluginHeader.h"
#include "CEData/RenderRecords.h"
#include "NifTestWriter.h"

#include "Async/ParallelFor.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace AssetFileTests
{
	constexpr EAutomationTestFlags AssetTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	template <typename T> void Put(TArray64<uint8>& B, T V) { const int64 At = B.AddUninitialized(sizeof(T)); FMemory::Memcpy(B.GetData() + At, &V, sizeof(T)); }
	void PutString(TArray64<uint8>& B, const char* S) { const uint32 N = uint32(FCStringAnsi::Strlen(S)) + 1; Put(B, N); B.Append(reinterpret_cast<const uint8*>(S), N); }

	bool Near(const FVector3f& A, const FVector3f& B, float Tol = 0.02f) { return A.Equals(B, Tol); }
}

using namespace AssetFileTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCENifTest, "CommonwealthEngine.Data.Assets.Nif", AssetFileTests::AssetTestFlags)
bool FCENifTest::RunTest(const FString&)
{
	using CEDataTest::FNifWriter;
	FNifWriter W;

	// Root (block 0) -> Child node rotated 90° about Z, translated, scaled -> shapes.
	const int32 TexSet = 5, Alpha = 6;
	FNifWriter::FXform RootX;
	FNifWriter::FXform ChildX;
	ChildX.T = FVector3f(10, 0, 0);
	const float Rz[9] = { 0, -1, 0, 1, 0, 0, 0, 0, 1 }; // row-major, column vectors: X -> Y
	FMemory::Memcpy(ChildX.M, Rz, sizeof(Rz));
	ChildX.S = 2.f;

	W.Node(TEXT("Root"), RootX, { 1, 7, 8 });                       // 0
	W.Node(TEXT("Child"), ChildX, { 2, 3 });                        // 1
	FNifWriter::FShape Quad;                                         // 2
	Quad.Name = TEXT("Quad");
	Quad.Positions = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
	Quad.UVs = { { 0, 0 }, { 1, 0 }, { 0, 1 } };
	Quad.Indices = { 0, 1, 2 };
	Quad.Shader = 4;
	Quad.Alpha = Alpha;
	W.Shape(Quad);
	FNifWriter::FShape Lod;                                          // 3
	Lod.Name = TEXT("L1_Lod");
	Lod.Positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 } };
	Lod.Indices = { 0, 1, 2, 1, 3, 2 };
	Lod.Lod0 = 1;
	Lod.bFullPrecision = true;
	Lod.Shader = 4;
	W.Shape(Lod);
	W.LightingShader(TEXT("C:\\Projects\\Fallout4\\Build\\PC\\Data\\Materials\\Test\\Wall.BGSM"), TexSet, 0x31, 0x8C400201); // 4 (decal)
	W.TextureSet({ TEXT("Textures\\Test\\Wall_d.dds"), TEXT("test\\wall_n.dds"), TEXT("") });                    // 5
	W.AlphaProperty(0x12EC, 0x60);                                    // 6
	FNifWriter::FShape Hidden = Quad;                                 // 7: hidden flag
	Hidden.Name = TEXT("Hidden");
	Hidden.Flags = 0x0F;
	Hidden.Shader = -1;
	Hidden.Alpha = -1;
	W.Shape(Hidden);
	W.Node(TEXT("EditorMarker"), RootX, { 9 });                      // 8: editor-only subtree
	FNifWriter::FShape Marker = Hidden;                               // 9
	Marker.Name = TEXT("MarkerShape");
	Marker.Flags = 0x0E;
	W.Shape(Marker);
	W.Opaque(TEXT("bhkNPCollisionObject"), 12);                      // 10: unreferenced, ignored

	const TArray<uint8> Bytes = W.Build();
	FNifMesh Mesh;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), Mesh, Error)))
	{
		return false;
	}
	if (!TestEqual(TEXT("hidden and editor-marker shapes skipped"), Mesh.Shapes.Num(), 2))
	{
		return false;
	}

	const FNifShape& Q = Mesh.Shapes[0];
	TestEqual(TEXT("name"), Q.Name, FString(TEXT("Quad")));
	// Child: v' = (10,0,0) + 2 * Rz * v. Rz maps X->Y, Y->-X.
	TestTrue(TEXT("vertex 0 transformed"), Near(Q.Positions[0], FVector3f(10, 2, 0)));
	TestTrue(TEXT("vertex 1 transformed"), Near(Q.Positions[1], FVector3f(8, 0, 0)));
	TestTrue(TEXT("vertex 2 transformed"), Near(Q.Positions[2], FVector3f(10, 0, 2)));
	TestTrue(TEXT("normal rotated, unit"), Near(Q.Normals[0], FVector3f(0, 0, 1), 0.02f));
	TestTrue(TEXT("uv"), Near(FVector3f(Q.UVs[1].X, Q.UVs[1].Y, 0), FVector3f(1, 0, 0), 0.001f));
	TestEqual(TEXT("indices"), Q.Indices, TArray<uint32>({ 0, 1, 2 }));
	TestEqual(TEXT("material path from absolute build path"), Q.Shader.MaterialPath, FString(TEXT("materials/test/wall.bgsm")));
	TestEqual(TEXT("texture set"), Q.Shader.Textures, TArray<FString>({ TEXT("textures/test/wall_d.dds"), TEXT("textures/test/wall_n.dds"), FString() }));
	TestTrue(TEXT("two-sided flag"), Q.Shader.bTwoSided);
	TestTrue(TEXT("decal flag"), Q.Shader.IsDecal());
	TestFalse(TEXT("not refraction"), Q.Shader.IsRefraction());
	TestTrue(TEXT("vertex-colour flag"), Q.Shader.bVertexColors);
	TestTrue(TEXT("alpha test"), Q.Shader.bAlphaTest);
	TestFalse(TEXT("no alpha blend"), Q.Shader.bAlphaBlend);
	TestEqual(TEXT("alpha threshold"), int32(Q.Shader.AlphaThreshold), 0x60);

	const FNifShape& L = Mesh.Shapes[1];
	TestEqual(TEXT("LOD shape keeps only LOD0 triangles"), L.Indices.Num(), 3);
	TestTrue(TEXT("full precision position"), Near(L.Positions[3], FVector3f(10 - 2, 2, 0)));

	// Garbage and wrong versions are rejected, not crashed on.
	TArray<uint8> Bad = Bytes;
	Bad[40] ^= 0xFF;
	FNifMesh Ignored;
	TestFalse(TEXT("wrong version rejected"), CEData::ReadNif(TConstArrayView64<uint8>(Bad.GetData(), Bad.Num()), Ignored, Error));
	TArray<uint8> Truncated(Bytes.GetData(), Bytes.Num() / 2);
	TestFalse(TEXT("truncated rejected"), CEData::ReadNif(TConstArrayView64<uint8>(Truncated.GetData(), Truncated.Num()), Ignored, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEMaterialFileTest, "CommonwealthEngine.Data.Assets.MaterialFile", AssetFileTests::AssetTestFlags)
bool FCEMaterialFileTest::RunTest(const FString&)
{
	TArray64<uint8> B;
	Put<uint32>(B, 0x4D534742); Put<uint32>(B, 2); Put<uint32>(B, 3);
	Put<float>(B, 0.25f); Put<float>(B, 0.5f); Put<float>(B, 2.f); Put<float>(B, 3.f);
	Put<float>(B, 1.f);
	Put<uint8>(B, 0); Put<uint32>(B, 6); Put<uint32>(B, 7);
	Put<uint8>(B, 100);  // alpha test ref
	Put<uint8>(B, 1);    // alpha test
	Put<uint8>(B, 1); Put<uint8>(B, 1); Put<uint8>(B, 0); Put<uint8>(B, 0); // z write, z test, ssr, wet ssr
	Put<uint8>(B, 0);    // decal
	Put<uint8>(B, 1);    // two sided
	Put<uint8>(B, 0); Put<uint8>(B, 0); Put<uint8>(B, 1); Put<uint8>(B, 0); // decal no fade, non-occluder, refraction, falloff
	Put<float>(B, 0.f);  // refraction power
	Put<uint8>(B, 1); Put<float>(B, 1.f); // env mapping, mask scale
	Put<uint8>(B, 0);    // grayscale to palette
	PutString(B, "Architecture\\Wall_d.dds");
	PutString(B, "Architecture\\Wall_n.dds");
	PutString(B, "Architecture\\Wall_s.dds");
	PutString(B, "");
	PutString(B, "Shared\\Cubemaps\\x.dds");
	PutString(B, "Architecture\\Wall_g.dds");

	FMaterialFile M;
	FString Error;
	TestTrue(FString::Printf(TEXT("parse: %s"), *Error), CEData::ReadMaterialFile(B, M, Error));
	TestEqual(TEXT("version"), M.Version, 2u);
	TestEqual(TEXT("uv offset"), M.UVOffset, FVector2f(0.25f, 0.5f));
	TestEqual(TEXT("uv scale"), M.UVScale, FVector2f(2.f, 3.f));
	TestTrue(TEXT("alpha test"), M.bAlphaTest);
	TestEqual(TEXT("alpha ref"), int32(M.AlphaTestRef), 100);
	TestTrue(TEXT("two sided"), M.bTwoSided);
	TestTrue(TEXT("refraction"), M.bRefraction);
	TestEqual(TEXT("diffuse"), M.Diffuse, FString(TEXT("textures/architecture/wall_d.dds")));
	TestEqual(TEXT("normal"), M.Normal, FString(TEXT("textures/architecture/wall_n.dds")));
	TestEqual(TEXT("smooth/spec"), M.SmoothSpec, FString(TEXT("textures/architecture/wall_s.dds")));
	TestEqual(TEXT("glow"), M.Glow, FString(TEXT("textures/architecture/wall_g.dds")));

	TArray64<uint8> Effect;
	Put<uint32>(Effect, 0x4D454742);
	TestFalse(TEXT("effect material rejected with a reason"), CEData::ReadMaterialFile(Effect, M, Error));
	TArray64<uint8> Short(B.GetData(), 60);
	TestFalse(TEXT("truncated rejected"), CEData::ReadMaterialFile(Short, M, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDdsTest, "CommonwealthEngine.Data.Assets.Dds", AssetFileTests::AssetTestFlags)
bool FCEDdsTest::RunTest(const FString&)
{
	auto Header = [](uint32 W, uint32 H, uint32 Mips, uint32 PfFlags, uint32 FourCC, uint32 Bits, uint32 RMask)
	{
		TArray64<uint8> B;
		B.AddZeroed(128);
		auto Set = [&](int32 At, uint32 V) { FMemory::Memcpy(B.GetData() + At, &V, 4); };
		Set(0, 0x20534444); Set(4, 124); Set(12, H); Set(16, W); Set(28, Mips);
		Set(76, 32); Set(80, PfFlags); Set(84, FourCC); Set(88, Bits); Set(92, RMask);
		return B;
	};

	// Legacy DXT1, 16x8, full mip chain (16x8, 8x4, 4x2, 2x1, 1x1).
	{
		TArray64<uint8> B = Header(16, 8, 5, 0x4, 0x31545844, 0, 0);
		const int64 Sizes[] = { 64, 16, 8, 8, 8 };
		for (int64 S : Sizes) B.AddZeroed(S);
		FDdsImage Image;
		FString Error;
		TestTrue(FString::Printf(TEXT("DXT1: %s"), *Error), CEData::ReadDds(MoveTemp(B), Image, Error));
		TestEqual(TEXT("format"), Image.Format, EDdsFormat::BC1);
		TestEqual(TEXT("mips"), Image.Mips.Num(), 5);
		TestEqual(TEXT("mip 1 offset"), Image.Mips[1].Offset, int64(64));
		TestEqual(TEXT("data size"), Image.Data.Num(), int64(104));
	}
	// DX10 BC7 sRGB with a truncated last mip: keep the complete ones.
	{
		TArray64<uint8> B = Header(8, 8, 4, 0x4, 0x30315844, 0, 0);
		const uint32 Dx10[5] = { 99, 3, 0, 1, 0 };
		B.Append(reinterpret_cast<const uint8*>(Dx10), sizeof(Dx10));
		B.AddZeroed(64 + 16 + 4);
		FDdsImage Image;
		FString Error;
		TestTrue(FString::Printf(TEXT("BC7: %s"), *Error), CEData::ReadDds(MoveTemp(B), Image, Error));
		TestEqual(TEXT("format"), Image.Format, EDdsFormat::BC7);
		TestTrue(TEXT("srgb"), Image.bSRGB);
		TestEqual(TEXT("complete mips kept"), Image.Mips.Num(), 2);
	}
	// Uncompressed 24-bit BGR is expanded to BGRA.
	{
		TArray64<uint8> B = Header(2, 1, 1, 0x40, 0, 24, 0x00FF0000);
		B.Append({ 1, 2, 3, 4, 5, 6 });
		FDdsImage Image;
		FString Error;
		TestTrue(TEXT("24-bit"), CEData::ReadDds(MoveTemp(B), Image, Error));
		TestEqual(TEXT("expanded"), Image.Data, TArray64<uint8>({ 1, 2, 3, 255, 4, 5, 6, 255 }));
	}
	// Cube maps are rejected.
	{
		TArray64<uint8> B = Header(4, 4, 1, 0x4, 0x31545844, 0, 0);
		const uint32 Caps2 = 0x200;
		FMemory::Memcpy(B.GetData() + 112, &Caps2, 4);
		B.AddZeroed(8 * 6);
		FDdsImage Image;
		FString Error;
		TestFalse(TEXT("cube map rejected"), CEData::ReadDds(MoveTemp(B), Image, Error));
	}
	return true;
}

/**
 * Real data: parses the meshes and material files used by interior cells in
 * the configured MO2 setup (every 10th mesh unless ScanAll=true), plus the
 * diffuse textures of a sample of materials.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEAssetRealTest, "CommonwealthEngine.Data.Assets.RealData", AssetFileTests::AssetTestFlags)
bool FCEAssetRealTest::RunTest(const FString&)
{
	const FString IniPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("testdata.ini"));
	FString InstanceDir, Profile;
	bool bScanAll = false;
	if (IFileManager::Get().FileExists(*IniPath))
	{
		FConfigFile Ini;
		Ini.Read(IniPath);
		Ini.GetString(TEXT("Mo2"), TEXT("Instance"), InstanceDir);
		Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Profile);
		Ini.GetBool(TEXT("Mo2"), TEXT("ScanAll"), bScanAll);
	}
	if (InstanceDir.IsEmpty())
	{
		AddInfo(TEXT("No [Mo2] Instance in TestData/testdata.ini - skipped"));
		return true;
	}

	FMo2Instance Mo2;
	FString Error;
	if (!TestTrue(Error, FMo2Instance::Load(InstanceDir, Profile, Mo2, Error)))
	{
		return false;
	}
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();
	TArray<FString> Implicit = FLoadOrder::BaseGamePlugins();
	Implicit.Append(Mo2.ReadCccPlugins());
	const FLoadOrder Order = FLoadOrder::Build(Implicit, Mo2.ReadActivePlugins(), [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		const FString* Path = DataRoot.Find(Name.ToLower());
		return Path ? FPluginHeader::ReadFromFile(*Path, Out, Err) : (Err = TEXT("not found"), false);
	});
	FFormDatabase Db;
	Db.Build(Order, [&](const FString& Name) { return DataRoot.FindRef(Name.ToLower()); }, Error);
	TArray<FString> IniContents;
	for (const TCHAR* Name : { TEXT("Fallout4.ini"), TEXT("Fallout4Custom.ini") })
	{
		FString Content;
		if (FFileHelper::LoadFileToString(Content, *FPaths::Combine(Mo2.ProfileDir, Name))) IniContents.Add(Content);
	}
	FDataVfs Vfs;
	for (const FString& Archive : CEData::GetArchiveLoadList(IniContents, Order, [&](const FString& Name) { return DataRoot.Contains(Name.ToLower()); }))
	{
		Vfs.MountArchive(DataRoot[Archive.ToLower()], Error);
	}
	Vfs.SetLooseIndex(Mo2.BuildDataIndex());

	TSet<FString> MeshSet;
	for (const FFormKey& Cell : Db.GetCells())
	{
		FCellRenderList List;
		if (CEData::BuildCellRenderList(Db, Cell, List, Error, [&](const FString& P) { return Vfs.Exists(P); }) && List.Cell.bInterior)
		{
			for (const FCellRenderList::FItem& Item : List.Items)
			{
				if (!Item.MeshPath.IsEmpty() && Vfs.Exists(Item.MeshPath)) MeshSet.Add(Item.MeshPath);
			}
		}
	}
	TArray<FString> Meshes = MeshSet.Array();
	Meshes.Sort();
	if (!bScanAll)
	{
		TArray<FString> Sample;
		for (int32 i = 0; i < Meshes.Num(); i += 10) Sample.Add(Meshes[i]);
		Meshes = MoveTemp(Sample);
	}

	const double Start = FPlatformTime::Seconds();
	TArray<FString> Errors;
	Errors.SetNum(Meshes.Num());
	TArray<TArray<FString>> Materials;
	Materials.SetNum(Meshes.Num());
	TArray<int32> ShapeCounts;
	ShapeCounts.SetNumZeroed(Meshes.Num());
	ParallelFor(Meshes.Num(), [&](int32 i)
	{
		TArray64<uint8> Bytes;
		FNifMesh Mesh;
		if (!Vfs.ReadFile(Meshes[i], Bytes, Errors[i]) || !CEData::ReadNif(Bytes, Mesh, Errors[i]))
		{
			if (Errors[i].IsEmpty()) Errors[i] = TEXT("?");
			return;
		}
		ShapeCounts[i] = Mesh.Shapes.Num();
		for (const FNifShape& Shape : Mesh.Shapes)
		{
			if (!Shape.Shader.bEffect && !Shape.Shader.MaterialPath.IsEmpty()) Materials[i].AddUnique(Shape.Shader.MaterialPath);
		}
	});
	int32 Failed = 0, Empty = 0, Shapes = 0;
	TSet<FString> MaterialSet;
	for (int32 i = 0; i < Meshes.Num(); ++i)
	{
		if (!Errors[i].IsEmpty())
		{
			if (Failed++ < 10) AddInfo(FString::Printf(TEXT("  mesh failed: %s: %s"), *Meshes[i], *Errors[i]));
			continue;
		}
		Shapes += ShapeCounts[i];
		Empty += ShapeCounts[i] == 0 ? 1 : 0;
		MaterialSet.Append(Materials[i]);
	}
	AddInfo(FString::Printf(TEXT("Meshes: %d parsed (%s), %d failed, %d with no drawable shapes, %d shapes, %.1fs"),
		Meshes.Num(), bScanAll ? TEXT("all used by interiors") : TEXT("every 10th used by interiors"), Failed, Empty, Shapes, FPlatformTime::Seconds() - Start));
	TestTrue(TEXT("at most 0.5% of meshes fail to parse"), Failed * 200 <= Meshes.Num());

	TArray<FString> MaterialPaths = MaterialSet.Array();
	TArray<FString> MatErrors;
	MatErrors.SetNum(MaterialPaths.Num());
	TArray<FString> Diffuse;
	Diffuse.SetNum(MaterialPaths.Num());
	ParallelFor(MaterialPaths.Num(), [&](int32 i)
	{
		TArray64<uint8> Bytes;
		FMaterialFile File;
		if (!Vfs.ReadFile(MaterialPaths[i], Bytes, MatErrors[i]) || !CEData::ReadMaterialFile(Bytes, File, MatErrors[i]))
		{
			if (MatErrors[i].IsEmpty()) MatErrors[i] = TEXT("?");
			return;
		}
		Diffuse[i] = File.Diffuse;
	});
	int32 MatMissing = 0, MatFailed = 0;
	TSet<FString> Textures;
	for (int32 i = 0; i < MaterialPaths.Num(); ++i)
	{
		if (MatErrors[i].IsEmpty())
		{
			if (!Diffuse[i].IsEmpty()) Textures.Add(Diffuse[i]);
		}
		else if (!Vfs.Exists(MaterialPaths[i]))
		{
			++MatMissing;
		}
		else if (MatFailed++ < 10)
		{
			AddInfo(FString::Printf(TEXT("  material failed: %s: %s"), *MaterialPaths[i], *MatErrors[i]));
		}
	}
	AddInfo(FString::Printf(TEXT("Materials: %d referenced, %d missing, %d failed to parse"), MaterialPaths.Num(), MatMissing, MatFailed));
	TestTrue(TEXT("at most 1% of present material files fail to parse"), MatFailed * 100 <= MaterialPaths.Num());

	TArray<FString> TexturePaths = Textures.Array();
	TexturePaths.Sort();
	TArray<FString> TexSample;
	for (int32 i = 0; i < TexturePaths.Num(); i += 5) TexSample.Add(TexturePaths[i]);
	TArray<FString> TexErrors;
	TexErrors.SetNum(TexSample.Num());
	TArray<uint8> TexMissing;
	TexMissing.SetNumZeroed(TexSample.Num());
	ParallelFor(TexSample.Num(), [&](int32 i)
	{
		TArray64<uint8> Bytes;
		FDdsImage Image;
		if (!Vfs.ReadFile(TexSample[i], Bytes, TexErrors[i])) { TexMissing[i] = 1; return; }
		CEData::ReadDds(MoveTemp(Bytes), Image, TexErrors[i]);
	});
	int32 TexFailed = 0, TexAbsent = 0;
	for (int32 i = 0; i < TexSample.Num(); ++i)
	{
		if (TexMissing[i]) { ++TexAbsent; continue; }
		if (!TexErrors[i].IsEmpty() && TexFailed++ < 10) AddInfo(FString::Printf(TEXT("  texture failed: %s: %s"), *TexSample[i], *TexErrors[i]));
	}
	AddInfo(FString::Printf(TEXT("Diffuse textures: %d sampled, %d missing, %d failed to parse"), TexSample.Num(), TexAbsent, TexFailed));
	TestTrue(TEXT("at most 1% of present textures fail"), TexFailed * 100 <= TexSample.Num());
	return true;
}

#endif
