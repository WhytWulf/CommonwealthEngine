// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FaceBoneRegions.h"
#include "Misc/AutomationTest.h"

/** Face sculpt regions: the regions file's JSON, and settings turned into bone offsets within the ranges. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEFaceBoneRegionsTest, "CommonwealthEngine.Data.FaceBoneRegions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEFaceBoneRegionsTest::RunTest(const FString&)
{
	const FString Json = TEXT(R"([
		{ "ID" : 9, "Name" : "Nose - Full", "IsNeckRegion" : false, "BonesA" : [ { "Bone" : "bone_C_MasterNose",
			"Maxima" : { "Position" : { "x" : 0.2, "y" : 0.4, "z" : 0.5 }, "Rotation" : { "x" : 15.0, "y" : 0.0, "z" : 0.0 }, "Scale" : { "x" : 0.25, "y" : 0.0, "z" : 0.0 } },
			"Minima" : { "Position" : { "x" : -0.1, "y" : -0.2, "z" : -0.3 }, "Rotation" : { "x" : -10.0, "y" : 0.0, "z" : 0.0 }, "Scale" : { "x" : -0.5, "y" : 0.0, "z" : 0.0 } } } ] },
		{ "ID" : 921646269, "Name" : "Chin", "BonesA" : [ { "Bone" : "bone_C_Chin",
			"Maxima" : { "Position" : { "x" : 1, "y" : 1, "z" : 1 } }, "Minima" : { "Position" : { "x" : -1, "y" : -1, "z" : -1 } } },
			{ "Bone" : "bone_C_MasterNose", "Maxima" : { "Position" : { "x" : 1, "y" : 0, "z" : 0 } }, "Minima" : {} } ] }
	])");
	TArray<FFaceRegion> Regions;
	FString Error;
	if (!TestTrue(Error, CEData::ParseFaceRegions(Json, Regions, Error))) return false;
	if (!TestEqual(TEXT("regions"), Regions.Num(), 2)) return false;
	TestEqual(TEXT("big id"), Regions[1].Id, 921646269u);
	TestEqual(TEXT("name"), Regions[0].Name, FString(TEXT("Nose - Full")));
	TestEqual(TEXT("max pos"), Regions[0].Bones[0].MaxPosition, FVector3f(0.2f, 0.4f, 0.5f));

	FFaceRegionValue Nose;
	Nose.Id = 9;
	Nose.Position = FVector3f(1.f, -0.5f, 0.f);
	Nose.Rotation = FVector3f(-1.f, 0.f, 0.f);
	Nose.Scale = 0.5f;
	FFaceRegionValue Chin;
	Chin.Id = 921646269;
	Chin.Position = FVector3f(0.5f, 0.f, 0.f);
	FFaceRegionValue Unknown;
	Unknown.Id = 1234;
	Unknown.Position = FVector3f(1.f);
	const TArray<FFaceRegionValue> Values = { Nose, Chin, Unknown };
	const TArray<FFaceBoneOffset> Offsets = CEData::FaceBoneOffsets(Regions, Values);
	TestEqual(TEXT("two bones"), Offsets.Num(), 2);
	const FFaceBoneOffset* N = Offsets.FindByPredicate([](const FFaceBoneOffset& O) { return O.Bone == TEXT("bone_C_MasterNose"); });
	if (TestNotNull(TEXT("nose"), N))
	{
		// x: +1 * 0.2 from the nose, +0.5 * 1 from the chin; y: -0.5 of the -0.2 minimum.
		TestTrue(TEXT("summed and ranged"), N->Translation.Equals(FVector3f(0.7f, -0.1f, 0.f)));
		TestTrue(TEXT("rotation to the minimum"), N->RotationDegrees.Equals(FVector3f(-10.f, 0.f, 0.f)));
		TestTrue(TEXT("scale"), N->Scale.Equals(FVector3f(0.125f, 0.f, 0.f)));
	}
	TestEqual(TEXT("path"), CEData::FaceRegionsPath(TEXT("HumanRace"), true), FString(TEXT("meshes/actors/character/characterassets/humanracefacialboneregionsfemale.txt")));
	return true;
}

#endif
