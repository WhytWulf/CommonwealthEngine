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

	// The root's own transform is ignored: the game replaces it with the reference's placement.
	FNifWriter::FXform IgnoredRootX;
	IgnoredRootX.T = FVector3f(1000, 0, 0);
	FMemory::Memcpy(IgnoredRootX.M, Rz, sizeof(Rz));
	IgnoredRootX.S = 3.f;
	W.Node(TEXT("Root"), IgnoredRootX, { 1, 7, 8 });                // 0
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
	Lod.Lod0 = 0; // as in most game meshes: first group empty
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
	W.Opaque(TEXT("bhkNPCollisionObject"), 12);                      // 10: not drawn; marks the mesh as solid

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

	TestTrue(TEXT("Havok collision object present"), Mesh.bHasCollision);
	TestTrue(TEXT("Havok data not read: assume solid"), Mesh.BlocksCharacters());

	// Collision layers decide whether characters bump into a mesh (plants are on the non-collidable layer).
	{
		auto WithLayers = [&](const TArray<uint32>& Filters)
		{
			FNifWriter L;
			L.Node(TEXT("Plant"), FNifWriter::FXform(), { 1 });
			FNifWriter::FShape Leaf = Quad;
			Leaf.Name = TEXT("Leaf");
			Leaf.Shader = -1;
			Leaf.Alpha = -1;
			L.Shape(Leaf);
			L.Opaque(TEXT("bhkNPCollisionObject"), 12);
			L.PhysicsSystem(Filters);
			FNifMesh Out;
			FString LayerError;
			const TArray<uint8> LayerBytes = L.Build();
			TestTrue(TEXT("layer test mesh reads"), CEData::ReadNif(TConstArrayView64<uint8>(LayerBytes.GetData(), LayerBytes.Num()), Out, LayerError));
			return Out;
		};
		const FNifMesh Plant = WithLayers({ 15 });
		TestEqual(TEXT("plant layer read"), Plant.CollisionLayers, TArray<uint8>({ 15 }));
		TestFalse(TEXT("non-collidable plant: walk through"), Plant.BlocksCharacters());
		TestTrue(TEXT("static layer: solid"), WithLayers({ 0x00010001 }).BlocksCharacters());
		TestTrue(TEXT("any blocking body makes it solid"), WithLayers({ 15, 1 }).BlocksCharacters());
		TestTrue(TEXT("layer 0 matches are ignored (unread: solid)"), WithLayers({ 0 }).BlocksCharacters());
	}

	const FNifShape& Q = Mesh.Shapes[0];
	TestEqual(TEXT("name"), Q.Name, FString(TEXT("Quad")));
	// Child: v' = (10,0,0) + 2 * Rz * v. Rz maps X->Y, Y->-X. (The root's transform doesn't apply.)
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

	// Effect shader with inline parameters and additive blending (source alpha, one).
	{
		FNifWriter E;
		E.Node(TEXT("Root"), FNifWriter::FXform(), { 1 });                  // 0
		FNifWriter::FShape Card;                                            // 1
		Card.Name = TEXT("Glow");
		Card.Positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
		Card.Indices = { 0, 1, 2 };
		Card.Shader = 2;
		Card.Alpha = 3;
		E.Shape(Card);
		FNifWriter::FEffect Fx;                                             // 2
		Fx.Flags1 = 0x80000050; // palette colour, falloff
		Fx.Flags2 = 0x30;       // two-sided, vertex colours
		Fx.Texture = TEXT("Effects\\Glow01.dds");
		Fx.Palette = TEXT("Effects\\Gradients\\Blue.dds");
		Fx.Falloff[0] = 0.9f; Fx.Falloff[1] = 0.2f; Fx.Falloff[2] = 1.f; Fx.Falloff[3] = 0.f;
		Fx.Color = FLinearColor(0.5f, 0.75f, 1.f, 1.f);
		Fx.ColorScale = 3.f;
		Fx.ClampMode = 0;
		Fx.LightingInfluence = 51;
		Fx.Controller = 4;
		E.EffectShader(Fx);
		E.AlphaProperty(0x0001 | (6 << 1) | (0 << 5), 0);                   // 3
		// V offset scrolls 2 units in 4 s at frequency 1.5 -> 0.75/s; an alpha controller is counted but not applied.
		E.FloatController(TEXT("BSEffectShaderPropertyFloatController"), 7, 5, 8, 1.5f);   // 4
		E.FloatInterpolator(6);                                             // 5
		E.FloatData({ { 0.f, 0.f }, { 2.f, 1.f }, { 4.f, 2.f } });         // 6
		E.FloatController(TEXT("BSEffectShaderPropertyFloatController"), 11, 5, 5);       // 7: alpha
		// U offset through a blend interpolator: the keys come from a looping sequence at frequency 2 -> 1.0/s.
		E.Opaque(TEXT("NiBlendFloatInterpolator"), 12);                    // 8
		E.ControllerSequence({ { 10, 11 } }, 0, 2.f);                       // 9
		E.FloatInterpolator(6);                                             // 10
		E.FloatController(TEXT("BSEffectShaderPropertyFloatController"), -1, 8, 6);       // 11
		const TArray<uint8> EBytes = E.Build();
		FNifMesh EMesh;
		if (TestTrue(FString::Printf(TEXT("effect parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(EBytes.GetData(), EBytes.Num()), EMesh, Error))
			&& TestEqual(TEXT("effect shape kept"), EMesh.Shapes.Num(), 1))
		{
			TestFalse(TEXT("no collision object: not solid"), EMesh.bHasCollision);
			const FNifShader& S = EMesh.Shapes[0].Shader;
			TestTrue(TEXT("effect"), S.bEffect);
			TestTrue(TEXT("effect block read exactly"), S.bEffectBlockExact);
			TestTrue(TEXT("no material file"), S.MaterialPath.IsEmpty());
			TestEqual(TEXT("effect texture"), S.EffectTexture, FString(TEXT("textures/effects/glow01.dds")));
			TestEqual(TEXT("effect palette"), S.EffectPalette, FString(TEXT("textures/effects/gradients/blue.dds")));
			TestEqual(TEXT("effect colour"), S.EffectColor, Fx.Color);
			TestEqual(TEXT("effect colour scale"), S.EffectColorScale, 3.f);
			TestEqual(TEXT("falloff stop angle"), S.FalloffStopAngle, 0.2f);
			TestEqual(TEXT("falloff stop opacity"), S.FalloffStopOpacity, 0.f);
			TestEqual(TEXT("soft depth"), S.EffectSoftDepth, 100.f);
			TestEqual(TEXT("clamp mode"), int32(S.EffectClampMode), 0);
			TestEqual(TEXT("lighting influence"), S.EffectLightingInfluence, 0.2f);
			TestEqual(TEXT("controllers"), S.NumControllers, 3);
			TestEqual(TEXT("scroll controllers"), S.NumScrollControllers, 2);
			TestEqual(TEXT("V scroll rate"), S.UVScroll.Y, 0.75f);
			TestEqual(TEXT("U scroll rate from the sequence"), S.UVScroll.X, 1.f);
			TestFalse(TEXT("changing alpha isn't held"), S.HeldAlpha.IsSet());
			TestTrue(TEXT("palette colour flag"), (S.Flags1 & FNifShader::Flags1PaletteColor) != 0);
			TestTrue(TEXT("effect two-sided"), S.bTwoSided);
			TestTrue(TEXT("effect vertex colours"), S.bVertexColors);
			TestTrue(TEXT("blended"), S.bAlphaBlend);
			TestEqual(TEXT("source blend"), int32(S.SourceBlend), 6);
			TestEqual(TEXT("destination blend (one: additive)"), int32(S.DestinationBlend), 0);
		}
	}

	// Refraction (lighting shader): static strength, and values held by the resting animation.
	{
		FNifWriter E;
		E.Node(TEXT("Root"), FNifWriter::FXform(), { 1 });                  // 0
		FNifWriter::FShape Stream;                                          // 1
		Stream.Name = TEXT("RefractStream");
		Stream.Positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
		Stream.Indices = { 0, 1, 2 };
		Stream.Shader = 2;
		E.Shape(Stream);
		E.LightingShader(FString(), -1, 0x1, 0x80408000, 0.05f, 3);        // 2: refraction flag, strength 0.05
		// Refraction strength through a blend interpolator: a one-shot start pose holds 0.9, the looping
		// sequence (what the object settles into) holds 0.25.
		E.FloatController(TEXT("BSLightingShaderPropertyFloatController"), 4, 5, 0);      // 3
		E.FloatController(TEXT("BSLightingShaderPropertyFloatController"), -1, 12, 12);   // 4: alpha, held at 0
		E.Opaque(TEXT("NiBlendFloatInterpolator"), 12);                    // 5
		E.ControllerSequence({ { 7, 3 } }, 2, 1.f);                         // 6
		E.FloatInterpolator(8);                                             // 7
		E.FloatData({ { 0.f, 0.9f }, { 1.f, 0.9f } });                     // 8
		E.ControllerSequence({ { 10, 3 } }, 0, 1.f);                        // 9
		E.FloatInterpolator(11);                                            // 10
		E.FloatData({ { 0.f, 0.25f }, { 2.f, 0.25f } });                   // 11
		E.FloatInterpolator(13);                                            // 12
		E.FloatData({ { 0.f, 0.f }, { 1.f, 0.f } });                       // 13
		const TArray<uint8> RBytes = E.Build();
		FNifMesh RMesh;
		if (TestTrue(FString::Printf(TEXT("refraction parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(RBytes.GetData(), RBytes.Num()), RMesh, Error))
			&& TestEqual(TEXT("refraction shape kept"), RMesh.Shapes.Num(), 1))
		{
			const FNifShader& S = RMesh.Shapes[0].Shader;
			TestTrue(TEXT("refraction flag"), S.IsRefraction());
			TestEqual(TEXT("lighting alpha"), S.Alpha, 1.f);
			TestEqual(TEXT("static refraction strength"), S.RefractionStrength, 0.05f);
			TestTrue(TEXT("refraction held"), S.HeldRefraction.IsSet());
			TestEqual(TEXT("held refraction comes from the looping sequence"), S.HeldRefraction.Get(-1.f), 0.25f);
			TestEqual(TEXT("held alpha"), S.HeldAlpha.Get(-1.f), 0.f);
			TestEqual(TEXT("controllers"), S.NumControllers, 2);
			TestEqual(TEXT("no scroll"), S.NumScrollControllers, 0);
		}
	}

	const FNifShape& L = Mesh.Shapes[1];
	TestEqual(TEXT("LOD shape draws every LOD group's triangles"), L.Indices.Num(), 6);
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

// A particle system's emitter shape (a copy of the plate it throws dust off) isn't drawn; the real plate is.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCENifEmitterMeshTest, "CommonwealthEngine.Data.Assets.NifEmitterMesh", AssetFileTests::AssetTestFlags)
bool FCENifEmitterMeshTest::RunTest(const FString&)
{
	using CEDataTest::FNifWriter;
	FNifWriter W;
	W.Node(TEXT("Root"), FNifWriter::FXform(), { 1, 2 });            // 0
	FNifWriter::FShape Plate;                                         // 1
	Plate.Name = TEXT("Steel Plate 01:20");
	Plate.Positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
	Plate.UVs = { { 0, 0 }, { 1, 0 }, { 0, 1 } };
	Plate.Indices = { 0, 1, 2 };
	W.Shape(Plate);
	FNifWriter::FShape Emitter = Plate;                               // 2
	Emitter.Name = TEXT("e_Plate01:0");
	W.Shape(Emitter);
	W.MeshEmitter({ 2 });                                             // 3
	const TArray<uint8> Bytes = W.Build();
	FNifMesh Mesh;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), Mesh, Error)))
	{
		return false;
	}
	TestEqual(TEXT("one shape drawn"), Mesh.Shapes.Num(), 1);
	if (Mesh.Shapes.Num() == 1) TestEqual(TEXT("the plate, not the emitter's copy"), Mesh.Shapes[0].Name, FString(TEXT("Steel Plate 01:20")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCENifDoorTest, "CommonwealthEngine.Data.Assets.NifDoor", AssetFileTests::AssetTestFlags)
bool FCENifDoorTest::RunTest(const FString&)
{
	using CEDataTest::FNifWriter;
	// A door: "Slab" under node "Door" (at z = 10) slides up 100 and turns 90 degrees about X in "Open";
	// "Frame" stays put.
	FNifWriter W;
	FNifWriter::FXform DoorX;
	DoorX.T = FVector3f(0, 0, 10);
	W.Node(TEXT("Root"), FNifWriter::FXform(), { 1, 4 });                // 0
	W.Node(TEXT("Door"), DoorX, { 2 });                                  // 1
	FNifWriter::FShape Slab;                                              // 2
	Slab.Name = TEXT("Slab");
	Slab.Positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
	Slab.Indices = { 0, 1, 2 };
	Slab.Shader = 3;
	Slab.bFullPrecision = true;
	W.Shape(Slab);
	W.LightingShader(FString(), -1);                                      // 3
	FNifWriter::FShape Frame = Slab;                                      // 4
	Frame.Name = TEXT("Frame");
	Frame.X.T = FVector3f(5, 0, 0);
	W.Shape(Frame);
	W.TransformData({ { 0.f, 0.f }, { 1.f, UE_HALF_PI } }, { { 0.f, FVector3f(0, 0, 10) }, { 1.f, FVector3f(0, 0, 110) } }); // 5
	W.TransformInterpolator(5);                                           // 6
	W.ControllerSequence({ { 6, -1 } }, 2, 1.f, TEXT("Open"), { TEXT("Door") }, 1.f); // 7

	const TArray<uint8> Bytes = W.Build();
	FNifMesh Mesh;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), Mesh, Error))
		|| !TestEqual(TEXT("shapes"), Mesh.Shapes.Num(), 2) || !TestEqual(TEXT("one moving part"), Mesh.Parts.Num(), 1)
		|| !TestEqual(TEXT("one sequence"), Mesh.Sequences.Num(), 1))
	{
		return false;
	}
	const FNifShape* SlabShape = Mesh.Shapes.FindByPredicate([](const FNifShape& S) { return S.Name == TEXT("Slab"); });
	const FNifShape* FrameShape = Mesh.Shapes.FindByPredicate([](const FNifShape& S) { return S.Name == TEXT("Frame"); });
	if (!TestNotNull(TEXT("slab"), SlabShape) || !TestNotNull(TEXT("frame"), FrameShape))
	{
		return false;
	}
	TestEqual(TEXT("slab is in the part"), SlabShape->Part, 0);
	TestEqual(TEXT("frame is static"), FrameShape->Part, INDEX_NONE);
	TestTrue(TEXT("frame baked in mesh space"), FrameShape->Positions[0].Equals(FVector3f(5, 0, 0), 1e-4f));
	TestTrue(TEXT("slab stored in the part's frame"), SlabShape->Positions[1].Equals(FVector3f(1, 0, 0), 1e-4f));
	TestEqual(TEXT("part node"), Mesh.Parts[0].Node, FString(TEXT("Door")));

	const FNifSequence* Open = Mesh.FindSequence(TEXT("open"));
	if (!TestNotNull(TEXT("Open sequence"), Open))
	{
		return false;
	}
	TestEqual(TEXT("open stop time"), Open->StopTime, 1.f);
	TestEqual(TEXT("clamp cycle"), Open->Cycle, 2u);
	// Rest: the node's own transform (z = 10).
	const FVector3f RestY = Mesh.PartToMesh(0, nullptr, 0.f).Apply(FVector3f(0, 1, 0));
	TestTrue(FString::Printf(TEXT("rest pose %s"), *RestY.ToString()), RestY.Equals(FVector3f(0, 1, 10), 1e-4f));
	// Halfway: z = 60, turned 45 degrees about X.
	const FVector3f HalfY = Mesh.PartToMesh(0, Open, 0.5f).Apply(FVector3f(0, 1, 0));
	TestTrue(FString::Printf(TEXT("halfway %s"), *HalfY.ToString()), HalfY.Equals(FVector3f(0, UE_INV_SQRT_2, 60 + UE_INV_SQRT_2), 1e-3f));
	// Open: z = 110, +Y turned onto +Z (right-handed rotation about X, as the stored matrices are).
	const FVector3f OpenY = Mesh.PartToMesh(0, Open, 1.f).Apply(FVector3f(0, 1, 0));
	TestTrue(FString::Printf(TEXT("open %s"), *OpenY.ToString()), OpenY.Equals(FVector3f(0, 0, 111), 1e-3f));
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
	Put<float>(B, 0.3f); // refraction power
	Put<uint8>(B, 1); Put<float>(B, 1.f); // env mapping, mask scale
	Put<uint8>(B, 0);    // grayscale to palette
	PutString(B, "Architecture\\Wall_d.dds");
	PutString(B, "Architecture\\Wall_n.dds");
	PutString(B, "Architecture\\Wall_s.dds");
	PutString(B, "");
	PutString(B, "Shared\\Cubemaps\\x.dds");
	PutString(B, "Architecture\\Wall_g.dds");
	PutString(B, ""); PutString(B, ""); PutString(B, ""); // inner layer, wrinkles, displacement
	Put<uint8>(B, 0);                                   // editor alpha ref
	Put<uint8>(B, 0); Put<float>(B, 2.f); Put<float>(B, 0.f); // rim lighting, rim power, back light power
	Put<uint8>(B, 0); Put<float>(B, 0.3f);              // subsurface, rolloff
	Put<uint8>(B, 1); Put<float>(B, 1.f); Put<float>(B, 1.f); Put<float>(B, 1.f); // specular, colour
	Put<float>(B, 1.f); Put<float>(B, 1.f); Put<float>(B, 5.f); // spec mult, smoothness, fresnel power
	for (int32 i = 0; i < 6; ++i) Put<float>(B, 0.f);   // wetness
	PutString(B, "");                                   // root material
	Put<uint8>(B, 0);                                   // anisotropic
	Put<uint8>(B, 1); Put<float>(B, 1.f); Put<float>(B, 0.5f); Put<float>(B, 0.25f); // emit, colour
	Put<float>(B, 2.5f);                                // emittance multiplier
	Put<uint8>(B, 0); Put<uint8>(B, 0); Put<uint8>(B, 0); // model-space normals, external emittance, back lighting
	for (int32 i = 0; i < 5; ++i) Put<uint8>(B, 1);     // receive shadows ... assume shadowmask
	Put<uint8>(B, 1);                                   // glow map
	Put<uint8>(B, 0); Put<uint8>(B, 0); Put<uint8>(B, 0); // env window, eye, hair
	Put<float>(B, 0.f); Put<float>(B, 0.f); Put<float>(B, 0.f); // hair tint
	for (int32 i = 0; i < 4; ++i) Put<uint8>(B, 0);     // tree, facegen, skin tint, tessellate
	for (int32 i = 0; i < 6; ++i) Put<float>(B, 1.f);   // displacement/tessellation, grayscale-to-palette scale
	Put<uint8>(B, 0);                                   // skew specular alpha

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
	TestEqual(TEXT("refraction power"), M.RefractionPower, 0.3f);
	TestTrue(TEXT("emit enabled"), M.bEmitEnabled);
	TestEqual(TEXT("emittance colour"), M.EmittanceColor, FLinearColor(1.f, 0.5f, 0.25f));
	TestEqual(TEXT("emittance multiplier"), M.EmittanceMult, 2.5f);
	TestTrue(TEXT("glow map"), M.bGlowMap);
	TestEqual(TEXT("read to the end"), M.UnreadBytes, int64(0));
	TestEqual(TEXT("diffuse"), M.Diffuse, FString(TEXT("textures/architecture/wall_d.dds")));
	TestEqual(TEXT("normal"), M.Normal, FString(TEXT("textures/architecture/wall_n.dds")));
	TestEqual(TEXT("smooth/spec"), M.SmoothSpec, FString(TEXT("textures/architecture/wall_s.dds")));
	TestEqual(TEXT("glow"), M.Glow, FString(TEXT("textures/architecture/wall_g.dds")));

	// Effect material (BGEM, version 2): shared header, then the effect part.
	{
		TArray64<uint8> E;
		Put<uint32>(E, 0x4D454742); Put<uint32>(E, 2); Put<uint32>(E, 2); // tile U only
		Put<float>(E, 0.f); Put<float>(E, 0.f); Put<float>(E, 1.f); Put<float>(E, 1.f);
		Put<float>(E, 0.75f);
		Put<uint8>(E, 1); Put<uint32>(E, 6); Put<uint32>(E, 0); // blend on, src alpha, dest one (additive)
		Put<uint8>(E, 128); Put<uint8>(E, 0);
		Put<uint8>(E, 0); Put<uint8>(E, 1); Put<uint8>(E, 0); Put<uint8>(E, 0); // z write off, z test
		Put<uint8>(E, 0); Put<uint8>(E, 1); // decal, two sided
		Put<uint8>(E, 0); Put<uint8>(E, 0); Put<uint8>(E, 0); Put<uint8>(E, 0);
		Put<float>(E, 0.f);
		Put<uint8>(E, 0); Put<float>(E, 1.f);
		Put<uint8>(E, 0);
		PutString(E, "Effects\\Glow_d.dds");
		PutString(E, "Effects\\Gradient.dds");
		PutString(E, "");
		PutString(E, "");
		PutString(E, "");
		Put<uint8>(E, 0); Put<uint8>(E, 0); Put<uint8>(E, 1); Put<uint8>(E, 0); Put<uint8>(E, 1); Put<uint8>(E, 0); // blood, lighting, falloff, falloff colour, palette alpha, soft
		Put<float>(E, 1.f); Put<float>(E, 0.5f); Put<float>(E, 0.25f); Put<float>(E, 4.f); // base colour, scale
		Put<float>(E, 0.9f); Put<float>(E, 0.1f); Put<float>(E, 1.f); Put<float>(E, 0.f); // falloff
		Put<float>(E, 0.3f); Put<uint8>(E, 0); Put<float>(E, 50.f); // lighting influence, env min LOD, soft depth

		FEffectMaterialFile Fx;
		TestTrue(FString::Printf(TEXT("effect parse: %s"), *Error), CEData::ReadEffectMaterialFile(E, Fx, Error));
		TestEqual(TEXT("effect alpha"), Fx.Alpha, 0.75f);
		TestTrue(TEXT("effect tiles U"), Fx.bTileU);
		TestFalse(TEXT("effect clamps V"), Fx.bTileV);
		TestEqual(TEXT("effect blend"), Fx.DestinationBlend, 0u);
		TestFalse(TEXT("effect z write"), Fx.bZWrite);
		TestTrue(TEXT("effect two sided"), Fx.bTwoSided);
		TestEqual(TEXT("effect base"), Fx.BaseTexture, FString(TEXT("textures/effects/glow_d.dds")));
		TestEqual(TEXT("effect gradient"), Fx.GrayscaleTexture, FString(TEXT("textures/effects/gradient.dds")));
		TestTrue(TEXT("effect falloff"), Fx.bFalloff);
		TestTrue(TEXT("effect palette alpha"), Fx.bGrayscaleToPaletteAlpha);
		TestEqual(TEXT("effect colour"), Fx.BaseColor, FLinearColor(1.f, 0.5f, 0.25f));
		TestEqual(TEXT("effect colour scale"), Fx.BaseColorScale, 4.f);
		TestEqual(TEXT("effect falloff stop opacity"), Fx.FalloffStopOpacity, 0.f);
		TestEqual(TEXT("effect soft depth"), Fx.SoftDepth, 50.f);
		TestEqual(TEXT("effect fully read"), Fx.UnreadBytes, int64(0));
		FEffectMaterialFile Ignored;
		TArray64<uint8> Short(E.GetData(), E.Num() - 3);
		TestFalse(TEXT("truncated effect rejected"), CEData::ReadEffectMaterialFile(Short, Ignored, Error));
		TestFalse(TEXT("BGSM is not an effect"), CEData::ReadEffectMaterialFile(B, Ignored, Error));
	}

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
	// Cube maps: six faces, each with its mips; a face's missing last mip drops that mip for all.
	{
		TArray64<uint8> B = Header(8, 8, 2, 0x4, 0x31545844, 0, 0);
		const uint32 Caps2 = 0x200 | 0xFC00;
		FMemory::Memcpy(B.GetData() + 112, &Caps2, 4);
		B.AddZeroed((32 + 8) * 6 - 4);
		FDdsImage Image;
		FString Error;
		TestTrue(FString::Printf(TEXT("cube: %s"), *Error), CEData::ReadDds(MoveTemp(B), Image, Error));
		TestEqual(TEXT("faces"), Image.Faces, 6);
		TestEqual(TEXT("face stride"), Image.FaceStride, int64(40));
		TestEqual(TEXT("complete mips kept"), Image.Mips.Num(), 1);
	}
	// A cube map missing faces is rejected.
	{
		TArray64<uint8> B = Header(4, 4, 1, 0x4, 0x31545844, 0, 0);
		const uint32 Caps2 = 0x200 | 0x400;
		FMemory::Memcpy(B.GetData() + 112, &Caps2, 4);
		B.AddZeroed(8);
		FDdsImage Image;
		FString Error;
		TestFalse(TEXT("partial cube map rejected"), CEData::ReadDds(MoveTemp(B), Image, Error));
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
	TArray<TArray<FString>> Materials, EffectMaterials;
	Materials.SetNum(Meshes.Num());
	EffectMaterials.SetNum(Meshes.Num());
	TArray<int32> ShapeCounts, EffectShapes, InexactEffects, Controlled, Scrolling;
	ShapeCounts.SetNumZeroed(Meshes.Num());
	EffectShapes.SetNumZeroed(Meshes.Num());
	InexactEffects.SetNumZeroed(Meshes.Num());
	Controlled.SetNumZeroed(Meshes.Num());
	Scrolling.SetNumZeroed(Meshes.Num());
	// Per mesh: lighting shapes, of which with an alpha outside 0-1 (layout check), refraction shapes, shapes with held values.
	TArray<FIntVector4> LightingStats;
	LightingStats.SetNumZeroed(Meshes.Num());
	TArray<FString> OddAlpha;
	OddAlpha.SetNum(Meshes.Num());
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
			EffectShapes[i] += Shape.Shader.bEffect ? 1 : 0;
			Controlled[i] += Shape.Shader.NumControllers > 0 ? 1 : 0;
			Scrolling[i] += Shape.Shader.NumScrollControllers > 0 ? 1 : 0;
			InexactEffects[i] += Shape.Shader.bEffect && !Shape.Shader.bEffectBlockExact ? 1 : 0;
			if (!Shape.Shader.bEffect)
			{
				LightingStats[i].X += 1;
				const bool bOddAlpha = !(Shape.Shader.Alpha >= 0.f && Shape.Shader.Alpha <= 1.f);
				LightingStats[i].Y += bOddAlpha ? 1 : 0;
				if (bOddAlpha && LightingStats[i].Y == 1) OddAlpha[i] = FString::Printf(TEXT("%s [%s] alpha=%g refraction=%g"), *Meshes[i], *Shape.Name, Shape.Shader.Alpha, Shape.Shader.RefractionStrength);
				LightingStats[i].Z += Shape.Shader.IsRefraction() ? 1 : 0;
			}
			LightingStats[i].W += Shape.Shader.HeldAlpha.IsSet() || Shape.Shader.HeldRefraction.IsSet() ? 1 : 0;
			if (!Shape.Shader.MaterialPath.IsEmpty()) (Shape.Shader.bEffect ? EffectMaterials[i] : Materials[i]).AddUnique(Shape.Shader.MaterialPath);
		}
	});
	int32 Failed = 0, Empty = 0, Shapes = 0;
	TSet<FString> MaterialSet, EffectSet;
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
		EffectSet.Append(EffectMaterials[i]);
	}
	AddInfo(FString::Printf(TEXT("Meshes: %d parsed (%s), %d failed, %d with no drawable shapes, %d shapes, %.1fs"),
		Meshes.Num(), bScanAll ? TEXT("all used by interiors") : TEXT("every 10th used by interiors"), Failed, Empty, Shapes, FPlatformTime::Seconds() - Start));
	TestTrue(TEXT("at most 0.5% of meshes fail to parse"), Failed * 200 <= Meshes.Num());
	{
		int32 NumEffects = 0, NumInexact = 0, NumControlled = 0, NumScrolling = 0;
		for (int32 i = 0; i < Meshes.Num(); ++i)
		{
			NumEffects += EffectShapes[i];
			NumInexact += InexactEffects[i];
			NumControlled += Controlled[i];
			NumScrolling += Scrolling[i];
			if (InexactEffects[i] && NumInexact <= 5) AddInfo(FString::Printf(TEXT("  effect shader block not read exactly: %s"), *Meshes[i]));
		}
		AddInfo(FString::Printf(TEXT("Effect shapes: %d, %d with effect shader blocks not read exactly; shapes with animated shaders: %d, of which scrolling: %d"),
			NumEffects, NumInexact, NumControlled, NumScrolling));
		TestEqual(TEXT("effect shader blocks read exactly"), NumInexact, 0);
		FIntVector4 L(0);
		for (const FIntVector4& M : LightingStats) L += M;
		AddInfo(FString::Printf(TEXT("Lighting shapes: %d, %d with alpha outside 0-1; refraction shapes: %d; shapes with values held by their resting animation: %d"),
			L.X, L.Y, L.Z, L.W));
		int32 Shown = 0;
		for (const FString& Odd : OddAlpha) if (!Odd.IsEmpty() && Shown++ < 5) AddInfo(TEXT("  odd lighting alpha: ") + Odd);
		TestTrue(TEXT("lighting shader alpha read from the right place"), L.Y * 100 <= L.X);
	}

	TArray<FString> MaterialPaths = MaterialSet.Array();
	TArray<FString> MatErrors;
	MatErrors.SetNum(MaterialPaths.Num());
	TArray<FString> Diffuse;
	Diffuse.SetNum(MaterialPaths.Num());
	TArray<int64> MatUnread;
	MatUnread.SetNumZeroed(MaterialPaths.Num());
	TArray<bool> MatEmit;
	MatEmit.SetNumZeroed(MaterialPaths.Num());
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
		MatUnread[i] = File.Version <= 2 ? File.UnreadBytes : 0;
		MatEmit[i] = File.bEmitEnabled;
	});
	int32 MatMissing = 0, MatFailed = 0, MatInexact = 0, MatEmitting = 0;
	TSet<FString> Textures;
	for (int32 i = 0; i < MaterialPaths.Num(); ++i)
	{
		if (MatErrors[i].IsEmpty())
		{
			if (!Diffuse[i].IsEmpty()) Textures.Add(Diffuse[i]);
			MatEmitting += MatEmit[i] ? 1 : 0;
			if (MatUnread[i] != 0 && MatInexact++ < 5) AddInfo(FString::Printf(TEXT("  material has %lld unread bytes: %s"), MatUnread[i], *MaterialPaths[i]));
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
	AddInfo(FString::Printf(TEXT("Materials: %d referenced, %d missing, %d failed to parse, %d not read to the end; %d emit light"), MaterialPaths.Num(), MatMissing, MatFailed, MatInexact, MatEmitting));
	TestEqual(TEXT("Fallout 4 material files read to the last byte"), MatInexact, 0);
	TestTrue(TEXT("at most 1% of present material files fail to parse"), MatFailed * 100 <= MaterialPaths.Num());

	// Effect materials: Fallout 4's own (version <= 2) must be read to the last byte.
	{
		TArray<FString> Paths = EffectSet.Array();
		TArray<FString> Errs;
		Errs.SetNum(Paths.Num());
		TArray<int64> Unread;
		Unread.SetNumZeroed(Paths.Num());
		TArray<uint32> Versions;
		Versions.SetNumZeroed(Paths.Num());
		ParallelFor(Paths.Num(), [&](int32 i)
		{
			TArray64<uint8> Bytes;
			FEffectMaterialFile File;
			if (!Vfs.ReadFile(Paths[i], Bytes, Errs[i]))
			{
				Errs[i] = TEXT("missing");
				return;
			}
			if (!CEData::ReadEffectMaterialFile(Bytes, File, Errs[i]) && Errs[i].IsEmpty()) Errs[i] = TEXT("?");
			Unread[i] = File.UnreadBytes;
			Versions[i] = File.Version;
		});
		int32 Missing = 0, Bad = 0, Leftover = 0;
		for (int32 i = 0; i < Paths.Num(); ++i)
		{
			if (Errs[i] == TEXT("missing")) { ++Missing; continue; }
			if (!Errs[i].IsEmpty())
			{
				if (Bad++ < 10) AddInfo(FString::Printf(TEXT("  effect material failed: %s: %s"), *Paths[i], *Errs[i]));
				continue;
			}
			if (Versions[i] <= 2 && Unread[i] != 0 && Leftover++ < 10)
			{
				AddInfo(FString::Printf(TEXT("  effect material v%u has %lld unread bytes: %s"), Versions[i], Unread[i], *Paths[i]));
			}
		}
		AddInfo(FString::Printf(TEXT("Effect materials: %d referenced, %d missing, %d failed, %d with unread bytes"), Paths.Num(), Missing, Bad, Leftover));
		TestTrue(TEXT("effect materials parse"), Bad * 100 <= Paths.Num());
		TestEqual(TEXT("Fallout 4 effect materials read exactly"), Leftover, 0);
	}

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
