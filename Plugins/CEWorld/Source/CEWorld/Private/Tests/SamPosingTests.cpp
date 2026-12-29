// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEWorld/CESamPosing.h"
#include "CEWorld/CESkeletalAdjustments.h"
#include "CESamPrivate.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace CESamPosingTestsLocal
{
	FCESafTransform Turn(float Yaw, float Pitch = 0.f, float Roll = 0.f)
	{
		FCESafTransform T;
		T.Yaw = Yaw;
		T.Pitch = Pitch;
		T.Roll = Roll;
		return T;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamMenuFileTest, "CommonwealthEngine.World.SamPosing.MenuFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamMenuFileTest::RunTest(const FString& Parameters)
{
	// As the mod ships them: tab-separated header, then categories with node<tab>label lines, CRLF, blank lines between.
	const FString Pose = TEXT("Race\t00013746\r\nMod\tFallout4.esm\r\nSex\tmale\r\nType\tpose\r\n\r\n")
		TEXT("Category\t$BONE_Main\r\nCOM\t$BONE_COM\r\nPelvis\t$BONE_Pelvis\r\n\r\n")
		TEXT("Category\t$BONE_LArm\r\nLArm_Hand\t$BONE_LHand\r\n\r\n")
		TEXT("Category\tEmpty\r\n");
	CESam::FMenuFile File;
	TestTrue(TEXT("pose file reads"), CESam::ParseMenuFile(Pose, File));
	TestEqual(TEXT("race"), File.Race, FString(TEXT("00013746")));
	TestEqual(TEXT("mod"), File.Mod, FString(TEXT("Fallout4.esm")));
	TestEqual(TEXT("sex"), File.Sex, FString(TEXT("male")));
	TestEqual(TEXT("type"), File.Type, FString(TEXT("pose")));
	TestEqual(TEXT("two categories (the empty one dropped)"), File.Categories.Num(), 2);
	if (File.Categories.Num() == 2)
	{
		const CESam::FBoneCategory& Main = File.Categories[0];
		TestEqual(TEXT("label"), Main.Label, FString(TEXT("$BONE_Main")));
		TestTrue(TEXT("bones and labels"), Main.Bones.Num() == 2 && Main.Bones[1] == TEXT("Pelvis") && Main.BoneLabels.Num() == 2
			&& Main.BoneLabels[1] == TEXT("$BONE_Pelvis"));
		TestEqual(TEXT("no CR left"), File.Categories[1].Bones[0], FString(TEXT("LArm_Hand")));
	}

	// Filter / groups files: bare node names (the label is the node), LF only.
	const FString Groups = TEXT("Race\t00013746\nType\tgroups\n\nCategory\tHead\nNeck\nHEAD\n");
	TestTrue(TEXT("groups file reads"), CESam::ParseMenuFile(Groups, File));
	TestTrue(TEXT("no sex is either"), File.Sex.IsEmpty() && File.Mod.IsEmpty());
	TestTrue(TEXT("bare names"), File.Categories.Num() == 1 && File.Categories[0].Bones.Num() == 2 && File.Categories[0].BoneLabels[1] == TEXT("HEAD"));

	// A header only (or not a menu file at all).
	TestFalse(TEXT("no categories"), CESam::ParseMenuFile(TEXT("Type\tpose\r\n"), File));
	TestFalse(TEXT("empty"), CESam::ParseMenuFile(FString(), File));

	// Path helpers (SAM.GetFilename / GetRelativePath).
	TestEqual(TEXT("filename"), CESamDetail::GetFilename(TEXT("Data\\F4SE\\Plugins\\SAF\\Adjustments\\Sub\\Mine.json")), FString(TEXT("Mine")));
	TestEqual(TEXT("relative"), CESamDetail::GetRelativePath(TEXT("Data\\F4SE\\Plugins\\SAF\\Adjustments"), TEXT(".json"),
		TEXT("Data\\F4SE\\Plugins\\SAF\\Adjustments\\Sub\\Mine.json")), FString(TEXT("Sub\\Mine")));
	TestEqual(TEXT("relative, other root"), CESamDetail::GetRelativePath(TEXT("Data\\Other"), TEXT(".json"), TEXT("Data\\F4SE\\Mine.json")),
		FString(TEXT("Data\\F4SE\\Mine")));
	TestEqual(TEXT("data folder"), CESamDetail::DataFolder(TEXT("Data\\F4SE\\Plugins\\SAF\\Poses\\")), FString(TEXT("f4se/plugins/saf/poses")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamPoseTest, "CommonwealthEngine.World.SamPosing.Pose",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamPoseTest::RunTest(const FString& Parameters)
{
	using namespace CESamPosingTestsLocal;
	// An actor with two adjustments, one at half strength, both moving HEAD.
	FCESafActor Actor;
	FCESafAdjustment& A = Actor.Adjustments.AddDefaulted_GetRef();
	A.Handle = 1;
	A.Nodes.Emplace(TEXT("HEAD"), Turn(20.f));
	FCESafTransform Lean = Turn(0.f, 10.f);
	Lean.Position = FVector3f(0.f, 0.f, 2.f);
	A.Nodes.Emplace(TEXT("SPINE1"), Lean);
	FCESafAdjustment& B = Actor.Adjustments.AddDefaulted_GetRef();
	B.Handle = 2;
	B.Scale = 0.5f;
	B.Nodes.Emplace(TEXT("head"), Turn(10.f, 0.f, 4.f));

	const CESamDetail::FNodes Composed = CESamDetail::ComposedNodes(Actor);
	TestEqual(TEXT("one per node"), Composed.Num(), 2);
	if (Composed.Num() == 2)
	{
		TestTrue(TEXT("first-seen order"), Composed[0].Key == TEXT("HEAD") && Composed[1].Key == TEXT("SPINE1"));
		TestTrue(TEXT("weighted sum"), FMath::IsNearlyEqual(Composed[0].Value.Yaw, 25.f) && FMath::IsNearlyEqual(Composed[0].Value.Roll, 2.f));
		TestTrue(TEXT("position kept"), FMath::IsNearlyEqual(Composed[1].Value.Position.Z, 2.f));
	}

	// Written as a pose and read back.
	const FString Json = CESam::WritePose(TEXT("Wave"), Composed);
	TestTrue(TEXT("marked as a pose"), Json.Contains(TEXT("\"type\"")) && Json.Contains(TEXT("\"pose\"")));
	FString Name;
	CESamDetail::FNodes Read;
	TestTrue(TEXT("reads back"), CESam::ParsePose(Json, Name, Read));
	TestEqual(TEXT("name"), Name, FString(TEXT("Wave")));
	TestTrue(TEXT("same nodes"), CESamDetail::SameNodes(Composed, Read));
	// (An adjustment reader takes a pose file too.)
	TestTrue(TEXT("as an adjustment"), CESaf::Parse(Json, Name, Read) && Read.Num() == 2);

	// Applied: one "pose" adjustment, a second load replacing it.
	const int32 Before = Actor.Revision;
	CESamDetail::ApplyPose(Actor, 3, TEXT("Wave"), TEXT("wave"), Read);
	TestEqual(TEXT("added"), Actor.Adjustments.Num(), 3);
	TestTrue(TEXT("drawn again"), Actor.Revision != Before);
	CESamDetail::ApplyPose(Actor, 4, TEXT("Wave 2"), TEXT("wave2"), Read);
	TestEqual(TEXT("replaced"), Actor.Adjustments.Num(), 3);
	TestTrue(TEXT("the new one"), Actor.Find(4) && !Actor.Find(3) && Actor.Find(4)->Type == TEXT("pose"));

	// Saves keep the adjustments.
	TArray<uint8> Bytes;
	{
		FMemoryWriter W(Bytes);
		W << Actor;
	}
	FCESafActor Loaded;
	{
		FMemoryReader R(Bytes);
		R << Loaded;
	}
	TestEqual(TEXT("saved adjustments"), Loaded.Adjustments.Num(), 3);
	if (Loaded.Adjustments.Num() == 3)
	{
		TestTrue(TEXT("saved fields"), Loaded.Adjustments[1].Scale == 0.5f && Loaded.Adjustments[2].Type == TEXT("pose") && Loaded.Adjustments[2].Handle == 4
			&& CESamDetail::SameNodes(Loaded.Adjustments[0].Nodes, Actor.Adjustments[0].Nodes));
	}

	// Negating undoes an offset.
	const FCESafTransform N = CESamDetail::Negated(Lean);
	TestTrue(TEXT("negated"), FMath::IsNearlyEqual(N.Pitch, -10.f) && FMath::IsNearlyEqual(N.Position.Z, -2.f) && FMath::IsNearlyEqual(N.Scale, 1.f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamUndoTest, "CommonwealthEngine.World.SamPosing.UndoRedo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamUndoTest::RunTest(const FString& Parameters)
{
	using namespace CESamPosingTestsLocal;
	FCESafActor Actor;
	FCESafAdjustment& A = Actor.Adjustments.AddDefaulted_GetRef();
	A.Handle = 7;
	CESamDetail::FHistory H;
	auto Yaw = [&]() { const FCESafTransform* T = Actor.Find(7)->Find(TEXT("HEAD")); return T ? T->Yaw : 0.f; };

	// Two slider drags, each many small sets between Begin and End: two steps.
	H.Begin(Actor, 7);
	for (float Y = 1.f; Y <= 10.f; Y += 1.f) Actor.Find(7)->Set(TEXT("HEAD"), Turn(Y));
	TestTrue(TEXT("first drag recorded"), H.End(Actor));
	H.Begin(Actor, 7);
	Actor.Find(7)->Set(TEXT("HEAD"), Turn(30.f));
	TestTrue(TEXT("second drag recorded"), H.End(Actor));
	TestEqual(TEXT("two steps"), H.Undo.Num(), 2);

	// A drag that ends where it began isn't a step.
	H.Begin(Actor, 7);
	TestFalse(TEXT("no change, no step"), H.End(Actor));

	TestTrue(TEXT("undo"), H.StepUndo(Actor));
	TestTrue(TEXT("back to 10"), FMath::IsNearlyEqual(Yaw(), 10.f));
	TestTrue(TEXT("undo again"), H.StepUndo(Actor));
	TestTrue(TEXT("back to none"), FMath::IsNearlyEqual(Yaw(), 0.f));
	TestFalse(TEXT("nothing more"), H.StepUndo(Actor));
	TestTrue(TEXT("redo"), H.StepRedo(Actor) && FMath::IsNearlyEqual(Yaw(), 10.f));
	TestTrue(TEXT("redo again"), H.StepRedo(Actor) && FMath::IsNearlyEqual(Yaw(), 30.f));
	TestFalse(TEXT("nothing to redo"), H.StepRedo(Actor));

	// A new change drops what could be redone.
	TestTrue(TEXT("undo once more"), H.StepUndo(Actor));
	H.Record(7, Actor.Find(7)->Nodes, { TPair<FString, FCESafTransform>(TEXT("HEAD"), Turn(-5.f)) });
	TestEqual(TEXT("redo cleared"), H.Redo.Num(), 0);

	// A step whose adjustment is gone is passed over.
	Actor.Adjustments.Reset();
	TestFalse(TEXT("gone adjustment"), H.StepUndo(Actor));
	TestEqual(TEXT("dropped"), H.Undo.Num(), 0);

	// The history is bounded.
	FCESafActor Other;
	Other.Adjustments.AddDefaulted_GetRef().Handle = 1;
	CESamDetail::FHistory Long;
	for (int32 i = 0; i < CESamDetail::FHistory::MaxSteps + 20; ++i) Long.Record(1, {}, { TPair<FString, FCESafTransform>(TEXT("HEAD"), Turn(float(i))) });
	TestEqual(TEXT("bounded"), Long.Undo.Num(), CESamDetail::FHistory::MaxSteps);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamPathTest, "CommonwealthEngine.World.SamPosing.SavedPaths",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamPathTest::RunTest(const FString& Parameters)
{
	// Names scripts and the menu give for files to write or read: only ones that stay in Saved's SAF/<folder>.
	const FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Setups"), TEXT("Test"), TEXT("SAF")));
	TestTrue(TEXT("plain"), CESaf::IsSafeName(TEXT("Mine")));
	TestTrue(TEXT("sub folder"), CESaf::IsSafeName(TEXT("Sub\\Mine.json")));
	for (const TCHAR* Bad : { TEXT("..\\..\\..\\Config\\x"), TEXT("../x"), TEXT("Sub\\..\\..\\x"), TEXT("Sub/../x"), TEXT("C:\\Windows\\x"),
		TEXT("C:x"), TEXT("\\x"), TEXT("/x"), TEXT(""), TEXT(" .. "), TEXT("a/./b"), TEXT("x*") })
	{
		TestFalse(FString::Printf(TEXT("refused name %s"), Bad), CESaf::IsSafeName(Bad));
		TestTrue(FString::Printf(TEXT("no path for %s"), Bad), CESaf::SavedFilePath(Root, Bad, TEXT("poses")).IsEmpty());
	}
	const FString Good = CESaf::SavedFilePath(Root, TEXT("Sub\\Mine"), TEXT("poses"));
	TestFalse(TEXT("a path for a good name"), Good.IsEmpty());
	TestTrue(TEXT("under SAF/poses"), FPaths::IsUnderDirectory(Good, FPaths::Combine(Root, TEXT("poses"))) && Good.EndsWith(TEXT("sub/mine.json")));
	TestTrue(TEXT("a saved file"), CESaf::IsSavedFile(Root, Good, TEXT("poses")));
	TestFalse(TEXT("other folder"), CESaf::IsSavedFile(Root, Good, TEXT("adjustments")));
	TestFalse(TEXT("climbing out"), CESaf::IsSavedFile(Root, FPaths::Combine(Root, TEXT("poses/../../../x.json")), TEXT("poses")));
	TestFalse(TEXT("elsewhere"), CESaf::IsSavedFile(Root, FPaths::ConvertRelativePathToFull(FPaths::ProjectConfigDir() / TEXT("x.json")), TEXT("poses")));
	TestFalse(TEXT("the folder itself"), CESaf::IsSavedFile(Root, FPaths::Combine(Root, TEXT("poses")), TEXT("poses")));
	return true;
}

#endif
