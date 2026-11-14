// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/NifFile.h"
#include "NifTestWriter.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESkinnedNifTest, "CommonwealthEngine.Data.Assets.SkinnedBones",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESkinnedNifTest::RunTest(const FString&)
{
	using CEDataTest::FNifWriter;
	// A body NIF: root, a pelvis bone 50 up, a thigh bone 10 to the side of it, and a shape skinned to both.
	FNifWriter W;
	FNifWriter::FXform PelvisX, ThighX;
	PelvisX.T = FVector3f(0.f, 0.f, 50.f);
	ThighX.T = FVector3f(10.f, 0.f, 0.f);
	W.Node(TEXT("Body"), FNifWriter::FXform(), { 1, 3 });               // 0
	W.Node(TEXT("Pelvis"), PelvisX, { 2 });                             // 1
	W.Node(TEXT("Thigh"), ThighX, {});                                  // 2
	FNifWriter::FShape Skin;                                            // 3
	Skin.Name = TEXT("BaseMaleBody");
	Skin.Positions = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
	Skin.Indices = { 0, 1, 2 };
	Skin.Shader = 4;
	Skin.bFullPrecision = true;
	Skin.Skin = 5;
	Skin.Weights = { { { 0, 1.f } }, { { 1, 2.f } }, { { 0, 0.25f }, { 1, 0.25f } } };
	W.Shape(Skin);
	W.LightingShader(FString(), -1);                                    // 4
	W.SkinInstance(6, { 1, 2 });                                        // 5
	W.SkinBoneData(2);                                                  // 6
	const TArray<uint8> Bytes = W.Build();
	FNifMesh Mesh;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), Mesh, Error))
		|| !TestEqual(TEXT("three nodes"), Mesh.Nodes.Num(), 3) || !TestEqual(TEXT("one shape"), Mesh.Shapes.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("root first"), Mesh.Nodes[0].Name, FString(TEXT("Body")));
	TestEqual(TEXT("root has no parent"), Mesh.Nodes[0].Parent, int32(INDEX_NONE));
	TestEqual(TEXT("pelvis under the root"), Mesh.Nodes[1].Parent, 0);
	TestEqual(TEXT("thigh under the pelvis"), Mesh.Nodes[2].Parent, 1);
	TestTrue(TEXT("thigh local"), Mesh.Nodes[2].Local.Translation.Equals(FVector3f(10.f, 0.f, 0.f)));
	TestTrue(TEXT("thigh world"), Mesh.Nodes[2].World.Translation.Equals(FVector3f(10.f, 0.f, 50.f)));

	const FNifShape& Shape = Mesh.Shapes[0];
	if (!TestEqual(TEXT("bone names"), Shape.Bones.Num(), 2) || !TestEqual(TEXT("weights per vertex"), Shape.BoneWeights.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("bone 0"), Shape.Bones[0], FString(TEXT("Pelvis")));
	TestEqual(TEXT("bone 1"), Shape.Bones[1], FString(TEXT("Thigh")));
	TestEqual(TEXT("vertex 1: bone 1"), int32(Shape.BoneWeights[1].Bones[0]), 1);
	TestEqual(TEXT("vertex 1: normalised"), Shape.BoneWeights[1].Weights[0], 1.f, 1e-3f);
	TestEqual(TEXT("vertex 2: halves"), Shape.BoneWeights[2].Weights[0], 0.5f, 1e-3f);
	TestEqual(TEXT("vertex 2: second bone"), int32(Shape.BoneWeights[2].Bones[1]), 1);
	// Posed by the file's bones (identity skin-to-bone): on the thigh = at the thigh.
	TestTrue(TEXT("posed position"), Shape.Positions[1].Equals(FVector3f(10.f, 0.f, 50.f), 0.01f));
	return true;
}

#endif
