// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/TriFile.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

/** FaceGen morph files: a built one (layout), and the game's head chargen morphs if TestData has them. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCETriFileTest, "CommonwealthEngine.Data.TriFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCETriFileTest::RunTest(const FString&)
{
	TArray<uint8> B;
	auto I = [&](int32 V) { B.Append(reinterpret_cast<const uint8*>(&V), 4); };
	auto F = [&](float V) { B.Append(reinterpret_cast<const uint8*>(&V), 4); };
	B.Append(reinterpret_cast<const uint8*>("FRTRI003"), 8);
	// 3 vertices, 1 triangle, no quads/labels, 3 UVs, flags 1, 1 diff morph, 0 stat.
	for (const int32 V : { 3, 1, 0, 0, 0, 3, 1, 1, 0, 0, 0 }) I(V);
	while (B.Num() < 64) B.Add(0);
	for (int32 k = 0; k < 9; ++k) F(float(k));      // vertices
	I(0); I(1); I(2);                               // triangle
	for (int32 k = 0; k < 6; ++k) F(0.5f);          // UVs
	I(0); I(1); I(2);                               // UV triangle
	I(5); B.Append(reinterpret_cast<const uint8*>("Nose\0"), 5);
	F(0.5f);
	for (const int16 C : { int16(2), int16(0), int16(0), int16(0), int16(-4), int16(0), int16(0), int16(0), int16(6) })
		B.Append(reinterpret_cast<const uint8*>(&C), 2);
	FTriMorphs Tri;
	FString Error;
	if (!TestTrue(Error, CEData::ReadTri(TArrayView64<const uint8>(B.GetData(), B.Num()), Tri, Error))) return false;
	TestEqual(TEXT("vertices"), Tri.NumVertices, 3);
	const TArray<FVector3f>* Nose = Tri.Morphs.Find(TEXT("Nose"));
	if (TestNotNull(TEXT("named morph"), Nose))
	{
		TestEqual(TEXT("scaled delta"), (*Nose)[0], FVector3f(1.f, 0.f, 0.f));
		TestEqual(TEXT("negative"), (*Nose)[1], FVector3f(0.f, -2.f, 0.f));
		TestEqual(TEXT("z"), (*Nose)[2], FVector3f(0.f, 0.f, 3.f));
	}
	B.SetNum(B.Num() - 4);
	TestFalse(TEXT("truncated"), CEData::ReadTri(TArrayView64<const uint8>(B.GetData(), B.Num()), Tri, Error));

	TArray<uint8> Game;
	const FString Path = FPaths::ProjectDir() / TEXT("TestData/Tri/basemaleheadchargen.tri");
	if (FFileHelper::LoadFileToArray(Game, *Path, FILEREAD_Silent))
	{
		TestTrue(TEXT("game file"), CEData::ReadTri(TArrayView64<const uint8>(Game.GetData(), Game.Num()), Tri, Error));
		TestEqual(TEXT("head vertices"), Tri.NumVertices, 1690);
		TestEqual(TEXT("morphs"), Tri.Morphs.Num(), 43);
		TestTrue(TEXT("EyesFeature1"), Tri.Morphs.Contains(TEXT("EyesFeature1")));
	}
	return true;
}

#endif
