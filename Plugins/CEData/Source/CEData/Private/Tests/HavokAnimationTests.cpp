// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/Ba2Archive.h"
#include "CEData/HavokAnimation.h"
#include "CEData/HavokBehavior.h"
#include "CEData/Mo2Instance.h"
#include "CEData/DataVfs.h"
#include "CEData/LoadOrder.h"
#include "CEData/RenderRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/Ba2Archive.h"
#include "Misc/FileHelper.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "Async/ParallelFor.h"
#include <atomic>

namespace HavokAnimationTests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	/** The game's own animation archive, from the MO2 setup in TestData/testdata.ini (null when not configured). */
	TUniquePtr<FBa2Archive> OpenAnimations(FAutomationTestBase& Test)
	{
		const FString IniPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("testdata.ini"));
		FString InstanceDir, Profile;
		if (IFileManager::Get().FileExists(*IniPath))
		{
			FConfigFile Ini;
			Ini.Read(IniPath);
			Ini.GetString(TEXT("Mo2"), TEXT("Instance"), InstanceDir);
			Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Profile);
		}
		FMo2Instance Mo2;
		FString Error;
		if (InstanceDir.IsEmpty() || !FMo2Instance::Load(InstanceDir, Profile, Mo2, Error))
		{
			Test.AddWarning(TEXT("No [Mo2] Instance in TestData/testdata.ini - skipped"));
			return nullptr;
		}
		const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();
		const FString* Path = DataRoot.Find(TEXT("fallout4 - animations.ba2"));
		TUniquePtr<FBa2Archive> Archive = Path ? FBa2Archive::Open(*Path, Error) : nullptr;
		if (!Archive) Test.AddWarning(FString::Printf(TEXT("Fallout4 - Animations.ba2 not found (%s) - skipped"), *Error));
		return Archive;
	}

	bool Read(const FBa2Archive& Archive, const TCHAR* Path, TArray64<uint8>& Out)
	{
		FString Error;
		const int32 Index = Archive.Find(Path);
		return Index != INDEX_NONE && Archive.ReadFile(Index, Out, Error);
	}

	TConstArrayView<uint8> View(const TArray64<uint8>& Bytes) { return TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())); }
}

/**
 * Real data: the human skeleton and two walking clips decode to poses on that skeleton, and every animation in the
 * game's archive decodes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEHavokAnimationRealTest, "CommonwealthEngine.Data.Assets.HavokAnimation", HavokAnimationTests::Flags)
bool FCEHavokAnimationRealTest::RunTest(const FString&)
{
	using namespace HavokAnimationTests;
	const TUniquePtr<FBa2Archive> Archive = OpenAnimations(*this);
	if (!Archive) return true;

	TArray64<uint8> Bytes;
	FString Error;
	FHavokSkeleton Skeleton;
	if (!TestTrue(TEXT("human skeleton.hkx read"), Read(*Archive, TEXT("meshes/actors/character/characterassets/skeleton.hkx"), Bytes))
		|| !TestTrue(FString::Printf(TEXT("skeleton decodes: %s"), *Error), CEData::ReadHavokSkeleton(View(Bytes), Skeleton, Error)))
	{
		return false;
	}
	TestEqual(TEXT("95 bones"), Skeleton.Bones.Num(), 95);
	const int32 Thigh = Skeleton.Bones.IndexOfByKey(TEXT("LLeg_Thigh"));
	const int32 Calf = Skeleton.Bones.IndexOfByKey(TEXT("LLeg_Calf"));
	if (!TestTrue(TEXT("leg bones"), Thigh != INDEX_NONE && Calf != INDEX_NONE)) return false;
	TestEqual(TEXT("calf's parent is the thigh"), Skeleton.Parents[Calf], Thigh);
	TestEqual(TEXT("calf 31.6 units down the thigh"), Skeleton.ReferencePose[Calf].GetTranslation().X, 31.595f, 0.01f);

	// Starting to walk: begins in the rest pose's proportions.
	FHavokAnimation Start;
	if (TestTrue(TEXT("stand_to_walk read"), Read(*Archive, TEXT("meshes/actors/character/animations/stand_to_walk.hkx"), Bytes))
		&& TestTrue(FString::Printf(TEXT("stand_to_walk decodes: %s"), *Error), CEData::ReadHavokAnimation(View(Bytes), Start, Error)))
	{
		TestEqual(TEXT("frames cover the duration"), Start.FrameDuration * float(Start.NumFrames - 1), Start.Duration, 0.01f);
		const int32 Track = Start.TrackToBone.IndexOfByKey(Calf);
		if (TestTrue(TEXT("a track moves the calf"), Track != INDEX_NONE))
		{
			TestTrue(TEXT("calf translation as the skeleton's"), Start.Pose(0, Track).GetTranslation().Equals(Skeleton.ReferencePose[Calf].GetTranslation(), 0.05f));
		}
	}

	// A walk cycle loops: first and last frames hold the same pose.
	FHavokAnimation Walk;
	if (TestTrue(TEXT("walkforward read"), Read(*Archive, TEXT("meshes/actors/character/animations/mt/neutral/walkforward.hkx"), Bytes))
		&& TestTrue(FString::Printf(TEXT("walkforward decodes: %s"), *Error), CEData::ReadHavokAnimation(View(Bytes), Walk, Error)))
	{
		TestEqual(TEXT("38 frames"), Walk.NumFrames, 38);
		TestEqual(TEXT("one root motion sample a frame"), Walk.RootMotion.Num(), Walk.NumFrames);
		const int32 Track = Walk.TrackToBone.IndexOfByKey(Calf);
		if (Track != INDEX_NONE)
		{
			TestTrue(TEXT("walking keeps the skeleton's leg lengths"), Walk.Pose(0, Track).GetTranslation().Equals(Skeleton.ReferencePose[Calf].GetTranslation(), 0.05f));
		}
		float Worst = 0.f;
		for (int32 t = 0; t < Walk.NumTracks; ++t)
		{
			Worst = FMath::Max(Worst, Walk.Pose(0, t).GetRotation().AngularDistance(Walk.Pose(Walk.NumFrames - 1, t).GetRotation()));
		}
		TestTrue(FString::Printf(TEXT("loops (worst track %.4f rad apart)"), Worst), Worst < 0.02f);
		float Swing = 0.f;
		for (int32 f = 0; Track != INDEX_NONE && f < Walk.NumFrames; ++f)
		{
			Swing = FMath::Max(Swing, Walk.Pose(f, Track).GetRotation().AngularDistance(Walk.Pose(0, Track).GetRotation()));
		}
		TestTrue(FString::Printf(TEXT("the knee bends while walking (%.2f rad)"), Swing), Swing > 0.3f);
	}

	// Lossless-compressed (first person): constant components as the skeleton's, animated ones moving.
	FHavokAnimation Lossless;
	if (TestTrue(TEXT("lossless clip read"), Read(*Archive, TEXT("meshes/actors/character/_1stperson/animations/44pistol/wpnidlereadyd.hkx"), Bytes))
		&& TestTrue(FString::Printf(TEXT("lossless clip decodes: %s"), *Error), CEData::ReadHavokAnimation(View(Bytes), Lossless, Error)))
	{
		TestEqual(TEXT("71 frames"), Lossless.NumFrames, 71);
		const int32 Track = Lossless.TrackToBone.IndexOfByKey(Calf);
		if (TestTrue(TEXT("a track moves the calf"), Track != INDEX_NONE))
		{
			TestTrue(TEXT("lossless: calf keeps the skeleton's length"), Lossless.Pose(0, Track).GetTranslation().Equals(Skeleton.ReferencePose[Calf].GetTranslation(), 0.05f));
		}
		float Moved = 0.f;
		for (int32 t = 0; t < Lossless.NumTracks; ++t)
		{
			Moved = FMath::Max(Moved, Lossless.Pose(0, t).GetRotation().AngularDistance(Lossless.Pose(Lossless.NumFrames / 2, t).GetRotation()));
		}
		TestTrue(FString::Printf(TEXT("lossless: something moves (%.3f rad)"), Moved), Moved > 0.01f);
	}

	// Every animation in the archive (behaviour graphs and skeletons have no binding and are passed over).
	TArray<int32> Entries;
	for (int32 i = 0; i < Archive->Num(); ++i)
	{
		if (Archive->GetEntry(i).Path.EndsWith(TEXT(".hkx"))) Entries.Add(i);
	}
	TArray<FString> Failures;
	Failures.SetNum(Entries.Num());
	TArray<uint8> IsAnimation;
	IsAnimation.SetNumZeroed(Entries.Num());
	const double Begin = FPlatformTime::Seconds();
	ParallelFor(Entries.Num(), [&](int32 i)
	{
		TArray64<uint8> File;
		FString E;
		FHavokAnimation Anim;
		if (!Archive->ReadFile(Entries[i], File, E)) { Failures[i] = E; return; }
		if (CEData::ReadHavokAnimation(View(File), Anim, E)) { IsAnimation[i] = 1; return; }
		if (E != TEXT("no hkaAnimationBinding")) Failures[i] = E;
	});
	int32 NumAnimations = 0, NumFailed = 0;
	for (int32 i = 0; i < Entries.Num(); ++i)
	{
		NumAnimations += IsAnimation[i];
		if (!Failures[i].IsEmpty() && ++NumFailed <= 10) AddError(FString::Printf(TEXT("%s: %s"), *Archive->GetEntry(Entries[i]).Path, *Failures[i]));
	}
	AddInfo(FString::Printf(TEXT("%d animations decoded, %d failed, of %d .hkx files, in %.1f s"), NumAnimations, NumFailed, Entries.Num(),
		FPlatformTime::Seconds() - Begin));
	TestTrue(TEXT("thousands of animations"), NumAnimations > 10000);
	return NumFailed == 0;
}

/**
 * Real data survey (writes Saved/HavokSurvey.txt; fails if any animation or behaviour file doesn't read): every .hkx the configured modlist provides, by
 * format and version, what it holds, and whether its animation decodes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEHavokSurveyTest, "CommonwealthEngine.Data.Assets.HavokSurvey", HavokAnimationTests::Flags)
bool FCEHavokSurveyTest::RunTest(const FString&)
{
	const FString IniPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("testdata.ini"));
	FString InstanceDir, Profile;
	if (IFileManager::Get().FileExists(*IniPath))
	{
		FConfigFile Ini;
		Ini.Read(IniPath);
		Ini.GetString(TEXT("Mo2"), TEXT("Instance"), InstanceDir);
		Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Profile);
	}
	FMo2Instance Mo2;
	FString Error;
	if (InstanceDir.IsEmpty() || !FMo2Instance::Load(InstanceDir, Profile, Mo2, Error))
	{
		AddWarning(TEXT("No [Mo2] Instance in TestData/testdata.ini - skipped"));
		return true;
	}
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();
	TArray<FString> Implicit = FLoadOrder::BaseGamePlugins();
	Implicit.Append(Mo2.ReadCccPlugins());
	const FLoadOrder Order = FLoadOrder::Build(Implicit, Mo2.ReadActivePlugins(), [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		const FString* Path = DataRoot.Find(Name.ToLower());
		return Path ? FPluginHeader::ReadFromFile(*Path, Out, Err) : (Err = TEXT("not found"), false);
	});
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

	const TArray<FString> Paths = Vfs.FindPaths(TEXT(""), TEXT(".hkx"));
	struct FResult { FString Kind; FString Detail; TArray<FString> Classes; TArray<FString> NodeClasses; };
	TArray<FResult> Results;
	Results.SetNum(Paths.Num());
	const double Begin = FPlatformTime::Seconds();
	ParallelFor(Paths.Num(), [&](int32 i)
	{
		TArray64<uint8> Bytes;
		FString E;
		FResult& R = Results[i];
		if (!Vfs.ReadFile(Paths[i], Bytes, E)) { R.Kind = TEXT("unreadable"); R.Detail = E; return; }
		const TConstArrayView<uint8> View(Bytes.GetData(), int32(Bytes.Num()));
		FHavokFileInfo Info;
		CEData::DescribeHavokFile(View, Info);
		const FString Head = FString::Printf(TEXT("%s %s %d"), *Info.Format, *Info.Version, Info.PointerSize);
		if (Info.Format != TEXT("packfile")) { R.Kind = Head; return; }
		if (Info.Classes.Contains(TEXT("hkaAnimationBinding")))
		{
			FHavokAnimation Anim;
			R.Kind = Head + (CEData::ReadHavokAnimation(View, Anim, E) ? TEXT(" animation ok") : TEXT(" animation FAILED"));
			R.Detail = E;
		}
		else if (Info.Classes.Contains(TEXT("hkbBehaviorGraph")))
		{
			FHavokBehaviorGraph Graph;
			R.Kind = Head + (CEData::ReadHavokBehavior(View, Graph, E) ? TEXT(" behavior graph ok") : TEXT(" behavior graph FAILED"));
			R.Detail = E;
			R.Classes = Info.Classes;
			for (const FHkbNode& N : Graph.Nodes) if (N.Type == EHkbNodeType::Unsupported) R.NodeClasses.Add(N.Class);
		}
		else if (Info.Classes.Contains(TEXT("hkbProjectData")))
		{
			TArray<FString> Characters;
			R.Kind = Head + (CEData::ReadHavokProject(View, Characters, E) ? TEXT(" project ok") : TEXT(" project FAILED"));
			R.Detail = E;
		}
		else if (Info.Classes.Contains(TEXT("hkbCharacterData")))
		{
			FHavokCharacter Character;
			R.Kind = Head + (CEData::ReadHavokCharacter(View, Character, E) ? TEXT(" character ok") : TEXT(" character FAILED"));
			R.Detail = E;
		}
		else if (Info.Classes.Contains(TEXT("hkaSkeleton"))) R.Kind = Head + TEXT(" skeleton");
		else R.Kind = Head + TEXT(" other: ") + FString::Join(TSet<FString>(Info.Classes).Array(), TEXT(","));
	});
	TMap<FString, int32> Kinds, Errors;
	FString Report;
	for (int32 i = 0; i < Paths.Num(); ++i)
	{
		Kinds.FindOrAdd(Results[i].Kind.Left(120))++;
		if (Results[i].Kind.Contains(TEXT("FAILED")) || Results[i].Kind.StartsWith(TEXT("unreadable")) || !Results[i].Kind.StartsWith(TEXT("packfile")))
		{
			Errors.FindOrAdd(Results[i].Kind + TEXT(" | ") + Results[i].Detail)++;
			Report += FString::Printf(TEXT("%s\t%s\t%s\n"), *Paths[i], *Results[i].Kind, *Results[i].Detail);
		}
	}
	FString Summary = FString::Printf(TEXT("%d .hkx files surveyed in %.1f s\n"), Paths.Num(), FPlatformTime::Seconds() - Begin);
	Kinds.ValueSort(TGreater<int32>());
	for (const TPair<FString, int32>& K : Kinds) Summary += FString::Printf(TEXT("%7d  %s\n"), K.Value, *K.Key);
	Summary += TEXT("\nProblems by kind:\n");
	Errors.ValueSort(TGreater<int32>());
	for (const TPair<FString, int32>& K : Errors) Summary += FString::Printf(TEXT("%7d  %s\n"), K.Value, *K.Key);
	// Behaviour graph classes: how many graphs use each, and how many objects in all.
	TMap<FString, int32> GraphsUsing, Objects;
	for (const FResult& R : Results)
	{
		for (const FString& C : TSet<FString>(R.Classes)) GraphsUsing.FindOrAdd(C)++;
		for (const FString& C : R.Classes) Objects.FindOrAdd(C)++;
	}
	GraphsUsing.ValueSort(TGreater<int32>());
	Summary += TEXT("\nBehaviour graph classes (graphs using, objects):\n");
	for (const TPair<FString, int32>& C : GraphsUsing) Summary += FString::Printf(TEXT("%7d %8d  %s\n"), C.Value, Objects[C.Key], *C.Key);
	TMap<FString, int32> Unsupported;
	for (const FResult& R : Results) for (const FString& C : R.NodeClasses) Unsupported.FindOrAdd(C)++;
	Unsupported.ValueSort(TGreater<int32>());
	Summary += TEXT("\nGenerators reached but not understood (nodes):\n");
	for (const TPair<FString, int32>& C : Unsupported) Summary += FString::Printf(TEXT("%8d  %s\n"), C.Value, *C.Key);
	FFileHelper::SaveStringToFile(Summary + TEXT("\nFiles:\n") + Report, *FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("HavokSurvey.txt")));
	AddInfo(Summary);
	int32 Failed = 0;
	for (const FResult& R : Results) Failed += R.Kind.Contains(TEXT("FAILED")) ? 1 : 0;
	return TestEqual(TEXT("animations, behaviour graphs, projects and characters that fail to read (see Saved/HavokSurvey.txt)"), Failed, 0);
}

/** Real data: the human project, character and root behaviour read with the structure the game's files have. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEHavokBehaviorRealTest, "CommonwealthEngine.Data.Assets.HavokBehavior", HavokAnimationTests::Flags)
bool FCEHavokBehaviorRealTest::RunTest(const FString&)
{
	using namespace HavokAnimationTests;
	const TUniquePtr<FBa2Archive> Archive = OpenAnimations(*this);
	if (!Archive) return true;
	TArray64<uint8> Bytes;
	FString Error;
	auto View = [&] { return TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())); };

	TArray<FString> Characters;
	if (TestTrue(TEXT("project read"), Read(*Archive, TEXT("meshes/actors/character/raiderproject.hkx"), Bytes))
		&& TestTrue(FString::Printf(TEXT("project parses: %s"), *Error), CEData::ReadHavokProject(View(), Characters, Error)))
	{
		TestEqual(TEXT("project's character"), Characters, TArray<FString>{ TEXT("Characters\\RaiderCharacter.hkx") });
	}
	FHavokCharacter Character;
	if (TestTrue(TEXT("character read"), Read(*Archive, TEXT("meshes/actors/character/characters/raidercharacter.hkx"), Bytes))
		&& TestTrue(FString::Printf(TEXT("character parses: %s"), *Error), CEData::ReadHavokCharacter(View(), Character, Error)))
	{
		TestEqual(TEXT("character's root behaviour"), Character.BehaviorFilename, FString(TEXT("Behaviors\\RaiderRootBehavior.hkx")));
		TestEqual(TEXT("character's rig"), Character.RigName, FString(TEXT("CharacterAssets\\skeleton.HKT")));
		TestTrue(TEXT("character properties"), Character.CharacterProperties.Contains(TEXT("UpperBodyOnly")));
		const TArray<float>* Upper = Character.PropertyBoneWeights.Find(TEXT("UpperBodyOnly"));
		if (TestNotNull(TEXT("upper body bone weights"), Upper))
		{
			float Sum = 0.f;
			for (const float W : *Upper) Sum += W;
			TestTrue(FString::Printf(TEXT("upper body weights some bones (%d bones, sum %.1f)"), Upper->Num(), Sum), Upper->Num() > 40 && Sum > 5.f && Sum < Upper->Num());
		}
	}
	FHavokBehaviorGraph Root;
	if (TestTrue(TEXT("root behaviour read"), Read(*Archive, TEXT("meshes/actors/character/behaviors/raiderrootbehavior.hkx"), Bytes))
		&& TestTrue(FString::Printf(TEXT("root behaviour parses: %s"), *Error), CEData::ReadHavokBehavior(View(), Root, Error)))
	{
		TestEqual(TEXT("events"), Root.Events.Num(), 1058);
		TestEqual(TEXT("variables"), Root.Variables.Num(), 299);
		TestEqual(TEXT("first event"), Root.Events[0], FString(TEXT("moveStart")));
		TestEqual(TEXT("first variable"), Root.Variables[0], FString(TEXT("fSpeedWalk")));
		TestEqual(TEXT("fSpeedWalk is a float"), Root.VariableTypes[0], uint8(4));
		const int32 State = Root.Variables.IndexOfByKey(TEXT("iState"));
		if (TestTrue(TEXT("iState variable"), State != INDEX_NONE)) TestEqual(TEXT("iState is an int32"), Root.VariableTypes[State], uint8(3));
		const FHkbNode& Top = Root.Nodes[Root.Root];
		TestEqual(TEXT("root is a state machine"), Top.Type, EHkbNodeType::StateMachine);
		TestEqual(TEXT("root name"), Top.Name, FString(TEXT("RootBehavior")));
		TestEqual(TEXT("root states"), Top.States.Num(), 4);
		if (Top.States.Num() > 0) TestEqual(TEXT("first state"), Top.States[0].Name, FString(TEXT("RaiderRoot")));
		int32 Clips = 0, Swaps = 0, Machines = 0;
		bool bTransitionBlend = false;
		for (const FHkbNode& N : Root.Nodes)
		{
			Clips += N.Type == EHkbNodeType::Clip;
			Swaps += N.Class == TEXT("BSBehaviorGraphSwapGenerator");
			Machines += N.Type == EHkbNodeType::StateMachine;
			for (const FHkbState& S : N.States) for (const FHkbTransition& T : S.Transitions) bTransitionBlend |= T.BlendDuration > 0.f;
			for (const FHkbTransition& T : N.WildcardTransitions) bTransitionBlend |= T.BlendDuration > 0.f;
		}
		AddInfo(FString::Printf(TEXT("root behaviour: %d nodes, %d machines, %d clips"), Root.Nodes.Num(), Machines, Clips));
		TestEqual(TEXT("the root swaps in the actor's subgraphs (one swap generator)"), Swaps, 1);
		TestEqual(TEXT("vanilla root behaviour has no warnings"), Root.Warnings.Num(), 0);
		TestTrue(TEXT("has state machines"), Machines > 1);
		TestTrue(TEXT("some transitions blend"), bTransitionBlend);
	}
	FHavokBehaviorGraph Mt;
	if (TestTrue(TEXT("mt behaviour read"), Read(*Archive, TEXT("meshes/actors/character/behaviors/mtbehavior.hkx"), Bytes))
		&& TestTrue(FString::Printf(TEXT("mt behaviour parses: %s"), *Error), CEData::ReadHavokBehavior(View(), Mt, Error)))
	{
		const FHkbNode* Clip = Mt.Nodes.FindByPredicate([](const FHkbNode& N) { return N.Name == TEXT("LegsHeal"); });
		if (TestNotNull(TEXT("LegsHeal clip"), Clip))
		{
			TestEqual(TEXT("clip animation"), Clip->Animation, FString(TEXT("Animations\\EssentialDownExit.hkt")));
			TestEqual(TEXT("clip speed"), Clip->PlaybackSpeed, 1.f);
			TestEqual(TEXT("one trigger"), Clip->Triggers.Num(), 1);
			if (Clip->Triggers.Num() == 1)
			{
				TestTrue(TEXT("trigger relative to end"), Clip->Triggers[0].bRelativeToEnd);
				TestEqual(TEXT("trigger event"), Clip->Triggers[0].Event, 24);
			}
		}
		int32 Looping = 0, Bound = 0;
		for (const FHkbNode& N : Mt.Nodes)
		{
			Looping += N.Type == EHkbNodeType::Clip && N.Mode == 1;
			for (const FHkbBinding& B : N.Bindings) Bound += B.MemberPath == TEXT("blendParameter");
		}
		TestTrue(TEXT("looping clips"), Looping > 0);
		TestTrue(TEXT("references other behaviour files"), Mt.Nodes.ContainsByPredicate([](const FHkbNode& N) { return N.Type == EHkbNodeType::BehaviorReference && !N.BehaviorName.IsEmpty(); }));
		TestTrue(TEXT("blend parameters bound to variables"), Bound > 0);
	}
	return true;
}

#endif
