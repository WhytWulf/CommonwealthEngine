// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEWorld/CESkeletalAdjustments.h"
#include "CEWorld/CECoordinates.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESkeletalAdjustmentTest, "CommonwealthEngine.World.SkeletalAdjustments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESkeletalAdjustmentTest::RunTest(const FString& Parameters)
{
	// Version 1, numbers in strings (as SAM writes them).
	FString Name;
	TArray<TPair<FString, FCESafTransform>> Nodes;
	TestTrue(TEXT("version 1"), CESaf::Parse(TEXT(R"({"name":"Lean","version":1,"transforms":{"HEAD":{"pitch":"0.00","roll":"-0.00","scale":"1.200000","x":"-1.3","y":"0","yaw":"13.00","z":"0.5"}}})"), Name, Nodes));
	TestEqual(TEXT("name"), Name, FString(TEXT("Lean")));
	TestTrue(TEXT("one node"), Nodes.Num() == 1 && Nodes[0].Key == TEXT("HEAD"));
	if (Nodes.Num() == 1)
	{
		const FCESafTransform& T = Nodes[0].Value;
		TestTrue(TEXT("values"), FMath::IsNearlyEqual(T.Position.X, -1.3f) && FMath::IsNearlyEqual(T.Position.Z, 0.5f) && FMath::IsNearlyEqual(T.Yaw, 13.f)
			&& FMath::IsNearlyEqual(T.Scale, 1.2f));
	}
	// The older files: nodes at the top, numbers as numbers, fields missing.
	TestTrue(TEXT("version 0"), CESaf::Parse(TEXT(R"({"Spine1":{"x":2,"scale":1},"Spine2":{"roll":10}})"), Name, Nodes));
	TestTrue(TEXT("no name"), Name.IsEmpty() && Nodes.Num() == 2);
	if (Nodes.Num() == 2) TestTrue(TEXT("missing scale is 1"), FMath::IsNearlyEqual(Nodes[1].Value.Scale, 1.f) && FMath::IsNearlyEqual(Nodes[1].Value.Roll, 10.f));
	TestFalse(TEXT("not json"), CESaf::Parse(TEXT("nope"), Name, Nodes));

	// Round trip.
	FCESafTransform T;
	T.Position = FVector3f(1.f, 2.f, 3.f);
	T.Pitch = 20.f;
	T.Scale = 0.5f;
	const TArray<TPair<FString, FCESafTransform>> Written = { TPair<FString, FCESafTransform>(TEXT("LArm_Hand"), T) };
	TestTrue(TEXT("written reads back"), CESaf::Parse(CESaf::Write(TEXT("Mine"), Written), Name, Nodes) && Name == TEXT("Mine") && Nodes.Num() == 1
		&& Nodes[0].Value == T);

	// As a bone offset: game units to cm with Y mirrored; a turn about game Y (pitch) is kept, about Z (yaw) reversed.
	const FTransform3f Offset = T.ToBoneOffset();
	TestTrue(TEXT("move"), Offset.GetTranslation().Equals(FVector3f(CEWorld::ToUnrealPosition(FVector3f(1.f, 2.f, 3.f))), 1e-3f));
	TestTrue(TEXT("scale"), FMath::IsNearlyEqual(Offset.GetScale3D().X, 0.5f));
	TestTrue(TEXT("pitch kept"), FMath::IsNearlyEqual(Offset.GetRotation().GetTwistAngle(FVector3f::UnitY()), FMath::DegreesToRadians(20.f), 1e-3f));
	FCESafTransform Y;
	Y.Yaw = 30.f;
	TestTrue(TEXT("yaw reversed"), FMath::IsNearlyEqual(Y.ToBoneOffset().GetRotation().Z, -FMath::Sin(FMath::DegreesToRadians(15.f)), 1e-4f));
	// Half the adjustment: half the way.
	TestTrue(TEXT("weighted"), FMath::IsNearlyEqual(T.ToBoneOffset(0.5f).GetScale3D().X, 0.75f));

	// An actor's adjustments in order, identity nodes and zero-scale adjustments left out.
	FCESafActor A;
	FCESafAdjustment& First = A.Adjustments.AddDefaulted_GetRef();
	First.Handle = 1;
	First.Set(TEXT("HEAD"), T);
	First.Set(TEXT("Neck"), FCESafTransform());
	FCESafAdjustment& Off = A.Adjustments.AddDefaulted_GetRef();
	Off.Handle = 2;
	Off.Scale = 0.f;
	Off.Set(TEXT("Pelvis"), T);
	const TArray<TPair<FName, FTransform3f>> Bones = A.BoneOffsets();
	TestTrue(TEXT("only HEAD"), Bones.Num() == 1 && Bones[0].Key == FName(TEXT("HEAD")));
	First.Set(TEXT("head"), FCESafTransform());
	TestTrue(TEXT("set again replaces (any case)"), First.Nodes.Num() == 2 && A.BoneOffsets().Num() == 0);

	TestEqual(TEXT("path"), CESaf::AdjustmentPath(TEXT("Sub\\My Adjust")), FString(TEXT("f4se/plugins/saf/adjustments/sub/my adjust.json")));
	TestEqual(TEXT("path with .json"), CESaf::AdjustmentPath(TEXT("A.json")), FString(TEXT("f4se/plugins/saf/adjustments/a.json")));
	return true;
}

#endif
