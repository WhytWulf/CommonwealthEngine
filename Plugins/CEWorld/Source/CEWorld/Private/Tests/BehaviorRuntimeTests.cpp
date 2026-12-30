// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEAnimInstance.h"
#include "CEWorld/CEActorBehavior.h"
#include "Misc/AutomationTest.h"

namespace BehaviorRuntimeTests
{
	TSharedPtr<const FCEAnimClip> MakeClip(const TCHAR* Name, float Duration)
	{
		TSharedPtr<FCEAnimClip> Clip = MakeShared<FCEAnimClip>();
		Clip->Path = Name;
		Clip->Duration = Duration;
		Clip->NumFrames = 2;
		Clip->FrameDuration = Duration;
		return Clip;
	}

	FHkbNode Clip(const TCHAR* Animation, uint8 Mode = 1)
	{
		FHkbNode N;
		N.Type = EHkbNodeType::Clip;
		N.Name = Animation;
		N.Animation = Animation;
		N.Mode = Mode;
		return N;
	}

	FHkbTransition To(int32 Event, int32 State, float Blend)
	{
		FHkbTransition T;
		T.Event = Event;
		T.ToState = State;
		T.BlendDuration = Blend;
		return T;
	}

	float WeightOf(const FCEBehaviorPose& Pose, const TCHAR* Name)
	{
		float W = 0.f;
		for (const TPair<FString, float>& L : Pose.Leaves()) if (L.Key == Name) W += L.Value;
		return W;
	}

	float TimeOf(const FCEBehaviorPose& Pose, const TCHAR* Name)
	{
		for (const FCEBehaviorPose::FNode& N : Pose.Nodes) if (N.Clip && N.Clip->Path == Name) return N.Time;
		return -1.f;
	}

	/** Idle <-> Move (a synced walk / run blend on Speed), the idle clip raising a footstep at 0.5 s. */
	TSharedPtr<FHavokBehaviorGraph> Locomotion()
	{
		TSharedPtr<FHavokBehaviorGraph> G = MakeShared<FHavokBehaviorGraph>();
		G->Events = { TEXT("moveStart"), TEXT("moveStop"), TEXT("FootLeft") };
		G->Variables = { TEXT("Speed") };
		G->VariableTypes = { 4 };
		G->VariableInitialValues = { 0 };
		FHkbNode Root;
		Root.Type = EHkbNodeType::StateMachine;
		Root.Name = TEXT("Root");
		FHkbState& Idle = Root.States.AddDefaulted_GetRef();
		Idle.Id = 0;
		Idle.Name = TEXT("Idle");
		Idle.Generator = 1;
		Idle.Transitions.Add(To(0, 1, 0.2f));
		FHkbState& Move = Root.States.AddDefaulted_GetRef();
		Move.Id = 1;
		Move.Name = TEXT("Move");
		Move.Generator = 2;
		Move.Transitions.Add(To(1, 0, 0.f));
		G->Nodes.Add(Root);
		FHkbNode IdleClip = Clip(TEXT("Idle"));
		FHkbClipTrigger& Foot = IdleClip.Triggers.AddDefaulted_GetRef();
		Foot.LocalTime = 0.5f;
		Foot.Event = 2;
		G->Nodes.Add(IdleClip);
		FHkbNode Blend;
		Blend.Type = EHkbNodeType::Blender;
		Blend.Name = TEXT("WalkRun");
		Blend.BlenderFlags = 16 | 1;
		Blend.Bindings.Add({ TEXT("blendParameter"), 0, false });
		Blend.Children.AddDefaulted_GetRef().Generator = 3;
		Blend.Children.Last().Weight = 80.f;
		Blend.Children.AddDefaulted_GetRef().Generator = 4;
		Blend.Children.Last().Weight = 370.f;
		G->Nodes.Add(Blend);
		G->Nodes.Add(Clip(TEXT("Walk")));
		G->Nodes.Add(Clip(TEXT("Run")));
		G->Root = 0;
		return G;
	}

	FCEBehaviorRuntime::FHooks Hooks(TMap<FString, TSharedPtr<FHavokBehaviorGraph>> Graphs)
	{
		FCEBehaviorRuntime::FHooks H;
		H.LoadGraph = [Graphs](const FString& Path) -> TSharedPtr<const FHavokBehaviorGraph> { const TSharedPtr<FHavokBehaviorGraph>* G = Graphs.Find(Path); return G ? *G : nullptr; };
		H.LoadClip = [](const FString& Name) -> TSharedPtr<const FCEAnimClip>
		{
			const float Duration = Name == TEXT("Idle") ? 2.f : Name == TEXT("Walk") ? 1.f : 0.5f;
			return MakeClip(*Name, Duration);
		};
		return H;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBehaviorRuntimeTest, "CommonwealthEngine.World.BehaviorRuntime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEBehaviorRuntimeTest::RunTest(const FString&)
{
	using namespace BehaviorRuntimeTests;
	{
		FCEBehaviorRuntime Runtime;
		FString Error;
		if (!TestTrue(TEXT("starts"), Runtime.Init(TEXT("Meshes\\Actors\\Test\\Root.hkx"), TEXT("meshes/actors/test"),
			Hooks({ { TEXT("meshes/actors/test/root.hkx"), Locomotion() } }), Error))) return false;
		FCEBehaviorPose Pose;
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("idles at first"), WeightOf(Pose, TEXT("Idle")), 1.f);

		Runtime.Update(0.6f);
		TestTrue(TEXT("the idle's footstep trigger is raised"), Runtime.TakeEmitted().Contains(FName(TEXT("FootLeft"))));
		TestEqual(TEXT("raised once"), Runtime.TakeEmitted().Num(), 0);

		Runtime.SetFloat(TEXT("Speed"), 225.f); // half way from walk (80) to run (370)
		Runtime.SendEvent(TEXT("moveStart"));
		Runtime.Update(0.1f);
		Runtime.BuildPose(Pose);
		TestTrue(TEXT("Move after moveStart"), Runtime.DescribeActive().Contains(TEXT("Root/Move")));
		TestEqual(TEXT("half way through the 0.2 s blend: idle"), WeightOf(Pose, TEXT("Idle")), 0.5f, 0.01f);
		TestEqual(TEXT("walk"), WeightOf(Pose, TEXT("Walk")), 0.25f, 0.01f);
		TestEqual(TEXT("run"), WeightOf(Pose, TEXT("Run")), 0.25f, 0.01f);

		Runtime.Update(0.2f);
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("blend over"), WeightOf(Pose, TEXT("Idle")), 0.f);
		// Synced: walk (1 s) and run (0.5 s) keep the same phase.
		const float Walk = TimeOf(Pose, TEXT("Walk")), Run = TimeOf(Pose, TEXT("Run"));
		TestTrue(FString::Printf(TEXT("walk and run in phase (%.3f / 1, %.3f / 0.5)"), Walk, Run), Walk > 0.f && FMath::IsNearlyEqual(Walk / 1.f, Run / 0.5f, 0.01f));

		Runtime.SetFloat(TEXT("Speed"), 370.f);
		Runtime.Update(0.05f);
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("all run at run speed"), WeightOf(Pose, TEXT("Run")), 1.f);

		Runtime.SendEvent(TEXT("moveStop"));
		Runtime.SendEvent(TEXT("noSuchEvent"));
		Runtime.Update(0.f);
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("moveStop cuts back to idle"), WeightOf(Pose, TEXT("Idle")), 1.f);
	}
	{
		// A cyclic direction blend (positions 0, 0.25, 0.5, 0.75), behind a reference to another behaviour file.
		TSharedPtr<FHavokBehaviorGraph> Top = MakeShared<FHavokBehaviorGraph>();
		FHkbNode Reference;
		Reference.Type = EHkbNodeType::BehaviorReference;
		Reference.BehaviorName = TEXT("Behaviors\\Directions.hkx");
		Top->Nodes.Add(Reference);
		Top->Root = 0;
		TSharedPtr<FHavokBehaviorGraph> Directions = MakeShared<FHavokBehaviorGraph>();
		Directions->Variables = { TEXT("Direction") };
		Directions->VariableTypes = { 4 };
		Directions->VariableInitialValues = { 0 };
		FHkbNode Cyclic;
		Cyclic.Type = EHkbNodeType::CyclicBlend;
		Cyclic.Child = 1;
		Cyclic.Bindings.Add({ TEXT("fBlendParameter"), 0, false });
		Directions->Nodes.Add(Cyclic);
		FHkbNode Blend;
		Blend.Type = EHkbNodeType::Blender;
		Blend.BlenderFlags = 16 | 32;
		const TCHAR* Names[] = { TEXT("Forward"), TEXT("Right"), TEXT("Back"), TEXT("Left") };
		for (int32 i = 0; i < 4; ++i)
		{
			Blend.Children.AddDefaulted_GetRef().Generator = 2 + i;
			Blend.Children.Last().Weight = 0.25f * i;
		}
		Directions->Nodes.Add(Blend);
		for (const TCHAR* Name : Names) Directions->Nodes.Add(Clip(Name));
		Directions->Root = 0;

		FCEBehaviorRuntime Runtime;
		FString Error;
		TestTrue(TEXT("starts with a reference"), Runtime.Init(TEXT("meshes/actors/test/top.hkx"), TEXT("meshes\\actors\\test\\"),
			Hooks({ { TEXT("meshes/actors/test/top.hkx"), Top }, { TEXT("meshes/actors/test/behaviors/directions.hkx"), Directions } }), Error));
		FCEBehaviorPose Pose;
		Runtime.SetFloat(TEXT("Direction"), 0.875f);
		Runtime.Update(0.f);
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("between left and forward (round the cycle): left"), WeightOf(Pose, TEXT("Left")), 0.5f, 0.01f);
		TestEqual(TEXT("forward"), WeightOf(Pose, TEXT("Forward")), 0.5f, 0.01f);
		Runtime.SetFloat(TEXT("Direction"), 0.3f);
		Runtime.Update(0.f);
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("mostly right"), WeightOf(Pose, TEXT("Right")), 0.8f, 0.01f);
		TestEqual(TEXT("a little back"), WeightOf(Pose, TEXT("Back")), 0.2f, 0.01f);
	}
	{
		// The root graph's synced blend of the body with the camera pitch pose (a user-controlled clip): the pose has
		// no playing length, so the body plays at its own rate.
		TSharedPtr<FHavokBehaviorGraph> G = MakeShared<FHavokBehaviorGraph>();
		FHkbNode Blend;
		Blend.Type = EHkbNodeType::Blender;
		Blend.BlenderFlags = 1;
		Blend.Children.AddDefaulted_GetRef().Generator = 1;
		Blend.Children.AddDefaulted_GetRef().Generator = 2;
		G->Nodes.Add(Blend);
		G->Nodes.Add(Clip(TEXT("Walk")));
		G->Nodes.Add(Clip(TEXT("Idle"), 2)); // 2 s long, user controlled
		G->Root = 0;
		FCEBehaviorRuntime Runtime;
		FString Error;
		TestTrue(TEXT("starts"), Runtime.Init(TEXT("meshes/actors/test/root.hkx"), TEXT("meshes/actors/test/"),
			Hooks({ { TEXT("meshes/actors/test/root.hkx"), G } }), Error));
		Runtime.Update(0.25f);
		FCEBehaviorPose Pose;
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("walk plays in real time beside a user-controlled clip"), TimeOf(Pose, TEXT("Walk")), 0.25f, 0.001f);
	}
	{
		// Idles: a dynamic animation generator's clip plays the animation the idle names, and the animation's own
		// annotations come out as events.
		TSharedPtr<FHavokBehaviorGraph> G = MakeShared<FHavokBehaviorGraph>();
		FHkbNode Tagging;
		Tagging.Type = EHkbNodeType::Passthrough;
		Tagging.Class = TEXT("DynamicAnimationTaggingGenerator");
		Tagging.Child = 1;
		G->Nodes.Add(Tagging);
		G->Nodes.Add(Clip(TEXT("Idle")));
		G->Root = 0;
		TSharedPtr<FCEAnimClip> Pointing = MakeShared<FCEAnimClip>();
		Pointing->Path = TEXT("Pointing");
		Pointing->Duration = 2.f;
		Pointing->NumFrames = 2;
		Pointing->FrameDuration = 2.f;
		Pointing->Annotations.Emplace(1.5f, FName(TEXT("idleStop")));
		FCEBehaviorRuntime Runtime;
		FString Error;
		Runtime.SetDynamicAnimation(Pointing);
		TestTrue(TEXT("starts"), Runtime.Init(TEXT("meshes/actors/test/root.hkx"), TEXT("meshes/actors/test/"),
			Hooks({ { TEXT("meshes/actors/test/root.hkx"), G } }), Error));
		Runtime.Update(1.f);
		FCEBehaviorPose Pose;
		Runtime.BuildPose(Pose);
		TestEqual(TEXT("the idle's animation plays, not the placeholder"), WeightOf(Pose, TEXT("Pointing")), 1.f);
		TestFalse(TEXT("no annotation yet"), Runtime.TakeEmitted().Contains(FName(TEXT("idleStop"))));
		TSharedPtr<const FCEAnimClip> Playing;
		float Time = 0.f;
		TestTrue(TEXT("reported as the playing dynamic clip"), Runtime.GetPlayingDynamicClip(Playing, Time) && Playing == Pointing && FMath::IsNearlyEqual(Time, 1.f));
		Runtime.Update(1.f);
		TestTrue(TEXT("its annotation is raised as it plays past"), Runtime.TakeEmitted().Contains(FName(TEXT("idleStop"))));
	}
	return true;
}

/** Changing the animation folders (a subgraph swap) re-resolves clips as they start, never the ones still playing. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBehaviorClipFoldersTest, "CommonwealthEngine.World.BehaviorClipFolders",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEBehaviorClipFoldersTest::RunTest(const FString&)
{
	using namespace BehaviorRuntimeTests;
	TSharedRef<FString> Folder = MakeShared<FString>(TEXT("standing/"));
	FCEBehaviorRuntime::FHooks H = Hooks({ { TEXT("meshes/actors/test/root.hkx"), Locomotion() } });
	H.LoadClip = [Folder](const FString& Name) -> TSharedPtr<const FCEAnimClip> { return MakeClip(*(*Folder + Name), 2.f); };
	FCEBehaviorRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("starts"), Runtime.Init(TEXT("meshes/actors/test/root.hkx"), TEXT("meshes/actors/test/"), H, Error))) return false;
	Runtime.Update(0.1f);

	*Folder = TEXT("seated/");
	Runtime.InvalidateClips();
	Runtime.SetFloat(TEXT("Speed"), 80.f);
	Runtime.SendEvent(TEXT("moveStart"));
	Runtime.Update(0.1f);
	FCEBehaviorPose Pose;
	Runtime.BuildPose(Pose);
	TestEqual(TEXT("the idle blending out is still the one that was showing"), WeightOf(Pose, TEXT("standing/Idle")), 0.5f, 0.01f);
	TestEqual(TEXT("not its namesake in the new folders"), WeightOf(Pose, TEXT("seated/Idle")), 0.f);
	TestEqual(TEXT("what starts now resolves through the new folders"), WeightOf(Pose, TEXT("seated/Walk")), 0.5f, 0.01f);

	Runtime.SendEvent(TEXT("moveStop"));
	Runtime.Update(0.f);
	Runtime.BuildPose(Pose);
	TestEqual(TEXT("the idle, started again, resolves anew"), WeightOf(Pose, TEXT("seated/Idle")), 1.f);
	return true;
}

/**
 * Swapping subgraphs cross-fades from the old one's pose; and a state machine its activating event leaves at once
 * (its start state never shown) cuts to the new state rather than blending out of a pose nobody saw.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBehaviorSwapBlendTest, "CommonwealthEngine.World.BehaviorSwapBlend",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEBehaviorSwapBlendTest::RunTest(const FString&)
{
	using namespace BehaviorRuntimeTests;
	TSharedPtr<FHavokBehaviorGraph> Root = MakeShared<FHavokBehaviorGraph>();
	FHkbNode Swap;
	Swap.Type = EHkbNodeType::Passthrough;
	Swap.Class = TEXT("BSBehaviorGraphSwapGenerator");
	Root->Nodes.Add(Swap);
	Root->Root = 0;
	// The "stand" subgraph idles; the "sit" one starts seated and sitStart blends (0.5 s) into Enter.
	TSharedPtr<FHavokBehaviorGraph> Stand = MakeShared<FHavokBehaviorGraph>();
	Stand->Nodes.Add(Clip(TEXT("StandIdle")));
	Stand->Root = 0;
	TSharedPtr<FHavokBehaviorGraph> Sit = MakeShared<FHavokBehaviorGraph>();
	Sit->Events = { TEXT("sitStart") };
	FHkbNode Machine;
	Machine.Type = EHkbNodeType::StateMachine;
	Machine.Name = TEXT("Sit");
	FHkbState& Seated = Machine.States.AddDefaulted_GetRef();
	Seated.Id = 0;
	Seated.Name = TEXT("Seated");
	Seated.Generator = 1;
	Seated.Transitions.Add(To(0, 1, 0.5f));
	FHkbState& Enter = Machine.States.AddDefaulted_GetRef();
	Enter.Id = 1;
	Enter.Name = TEXT("Enter");
	Enter.Generator = 2;
	Sit->Nodes.Add(Machine);
	Sit->Nodes.Add(Clip(TEXT("SeatedIdle")));
	Sit->Nodes.Add(Clip(TEXT("Enter")));
	Sit->Root = 0;

	FCEBehaviorRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("starts"), Runtime.Init(TEXT("meshes/actors/test/root.hkx"), TEXT("meshes/actors/test/"),
		Hooks({ { TEXT("meshes/actors/test/root.hkx"), Root }, { TEXT("meshes/actors/test/stand.hkx"), Stand }, { TEXT("meshes/actors/test/sit.hkx"), Sit } }), Error))) return false;
	Runtime.SwapBlendDuration = 0.2f;
	Runtime.SetSwapGraph(TEXT("meshes/actors/test/stand.hkx"));
	Runtime.Update(0.1f);
	FCEBehaviorPose Pose;
	Runtime.BuildPose(Pose);
	TestEqual(TEXT("standing"), WeightOf(Pose, TEXT("StandIdle")), 1.f);

	Runtime.SetSwapGraph(TEXT("meshes/actors/test/sit.hkx"));
	Runtime.SendEvent(TEXT("sitStart"));
	Runtime.Update(0.f);
	Runtime.BuildPose(Pose);
	TestEqual(TEXT("the swap starts from the old pose"), WeightOf(Pose, TEXT("StandIdle")), 1.f, 0.01f);
	TestEqual(TEXT("the start state the event left at once never shows"), WeightOf(Pose, TEXT("SeatedIdle")), 0.f);

	Runtime.Update(0.1f);
	Runtime.BuildPose(Pose);
	TestEqual(TEXT("half way through the swap: the old pose"), WeightOf(Pose, TEXT("StandIdle")), 0.5f, 0.01f);
	TestEqual(TEXT("half way: the new state"), WeightOf(Pose, TEXT("Enter")), 0.5f, 0.01f);

	Runtime.Update(0.15f);
	Runtime.BuildPose(Pose);
	TestEqual(TEXT("swap over"), WeightOf(Pose, TEXT("Enter")), 1.f, 0.01f);

	// Once shown, leaving a state blends as the transition says.
	Runtime.SetSwapGraph(TEXT("meshes/actors/test/stand.hkx"));
	Runtime.Update(0.5f);
	Runtime.SetSwapGraph(TEXT("meshes/actors/test/sit.hkx"));
	Runtime.Update(0.5f);
	Runtime.SendEvent(TEXT("sitStart"));
	Runtime.Update(0.25f);
	Runtime.BuildPose(Pose);
	TestEqual(TEXT("a seen state blends out"), WeightOf(Pose, TEXT("SeatedIdle")), 0.5f, 0.01f);
	return true;
}

/** Clips by file name through the subgraph's folders, most specific first; else as written from the project folder. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEResolveClipTest, "CommonwealthEngine.World.ResolveClip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEResolveClipTest::RunTest(const FString&)
{
	const TSet<FString> Files = {
		TEXT("meshes/actors/character/animations/mt/player/walkforward.hkx"),
		TEXT("meshes/actors/character/animations/mt/neutral/walkforward.hkx"),
		TEXT("meshes/actors/character/animations/mt/neutral/jogforward.hkx"),
		TEXT("meshes/actors/character/animations/1hm/idle.hkx"),
		TEXT("meshes/actors/powerarmor/animations/1hm/sprintpaintrain.hkx"),
	};
	auto Exists = [&](const FString& Path) { return Files.Contains(Path); };
	const TArray<FString> Folders = { TEXT("meshes/actors/character/animations/mt/player/"), TEXT("meshes/actors/character/animations/mt/neutral/") };
	const FString Project = TEXT("meshes/actors/character/");
	TestEqual(TEXT("the player's own walk"), CEWorld::ResolveClip(TEXT("Animations\\1HM\\WalkForward.hkt"), Project, Folders, Exists),
		FString(TEXT("meshes/actors/character/animations/mt/player/walkforward.hkx")));
	TestEqual(TEXT("the next folder's jog"), CEWorld::ResolveClip(TEXT("Animations\\MT\\Neutral\\JogForward.hkt"), Project, Folders, Exists),
		FString(TEXT("meshes/actors/character/animations/mt/neutral/jogforward.hkx")));
	TestEqual(TEXT("as written when no folder has it"), CEWorld::ResolveClip(TEXT("Animations\\1HM\\Idle.hkt"), Project, Folders, Exists),
		FString(TEXT("meshes/actors/character/animations/1hm/idle.hkx")));
	TestEqual(TEXT("up a folder"), CEWorld::ResolveClip(TEXT("..\\PowerArmor\\Animations\\1HM\\SprintPainTrain.HKT"), Project, Folders, Exists),
		FString(TEXT("meshes/actors/powerarmor/animations/1hm/sprintpaintrain.hkx")));
	TestEqual(TEXT("missing"), CEWorld::ResolveClip(TEXT("Animations\\Nothing.hkt"), Project, Folders, Exists), FString());
	return true;
}

/** Idle animation files: $(subgraph) through the subgraph's folders (first with a match), "*" any run of characters. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEResolveIdleAnimationTest, "CommonwealthEngine.World.ResolveIdleAnimation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEResolveIdleAnimationTest::RunTest(const FString&)
{
	const TArray<FString> Files = {
		TEXT("meshes/actors/character/animations/1hm/posea_idledialogue1.hkx"),
		TEXT("meshes/actors/character/animations/1hm/posea_idledialogue2.hkx"),
		TEXT("meshes/actors/character/animations/1hm/posea_idleflavor1.hkx"),
		TEXT("meshes/actors/character/animations/furniture/chair/neutral/posea_idledialogue1.hkx"),
		TEXT("meshes/actors/character/animations/pointing01.hkx"),
	};
	auto Find = [&](const FString& Prefix, const FString& Suffix)
	{
		return Files.FilterByPredicate([&](const FString& F) { return F.StartsWith(Prefix) && F.EndsWith(Suffix); });
	};
	auto Exists = [&](const FString& Path) { return Files.Contains(Path); };
	const TArray<FString> Melee = { TEXT("meshes/actors/character/animations/1hm/female/"), TEXT("meshes/actors/character/animations/1hm/") };
	TestEqual(TEXT("wildcard through the subgraph's folders"),
		CEWorld::ResolveIdleAnimation(TEXT("meshes/$(subgraph)/posea_idledialogue*.hkx"), Melee, Find, Exists),
		TArray<FString>{ Files[0], Files[1] });
	TestEqual(TEXT("the subgraph decides which"),
		CEWorld::ResolveIdleAnimation(TEXT("meshes/$(subgraph)/posea_idledialogue*.hkx"), { TEXT("meshes/actors/character/animations/furniture/chair/neutral/") }, Find, Exists),
		TArray<FString>{ Files[3] });
	TestEqual(TEXT("a plain file"), CEWorld::ResolveIdleAnimation(TEXT("meshes/actors/character/animations/pointing01.hkx"), Melee, Find, Exists),
		TArray<FString>{ Files[4] });
	TestEqual(TEXT("nothing matches"), CEWorld::ResolveIdleAnimation(TEXT("meshes/$(subgraph)/posea_talk*.hkx"), Melee, Find, Exists).Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBehaviorAutoGaitTest, "CommonwealthEngine.World.BehaviorAutoGait",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEBehaviorAutoGaitTest::RunTest(const FString&)
{
	using namespace BehaviorRuntimeTests;
	// A dog's locomotion: walk, trot and run states entered on events of their own (wildcards), each clip's playback
	// speed bound to a variable the game's movement sets; plus a standing state with an idle.
	TSharedPtr<FHavokBehaviorGraph> G = MakeShared<FHavokBehaviorGraph>();
	G->Events = { TEXT("ToWalkForward"), TEXT("ToTrotForward"), TEXT("ToRunForward") };
	G->Variables = { TEXT("fWalkClipMult"), TEXT("fTrotClipMult"), TEXT("fRunClipMult") };
	G->VariableTypes = { 4, 4, 4 };
	G->VariableInitialValues = { 1, 1, 1 };
	FHkbNode Root;
	Root.Type = EHkbNodeType::StateMachine;
	Root.Name = TEXT("Moving");
	const TCHAR* Names[3] = { TEXT("Walk"), TEXT("Trot"), TEXT("Run") };
	for (int32 i = 0; i < 3; ++i)
	{
		FHkbState& S = Root.States.AddDefaulted_GetRef();
		S.Id = i;
		S.Name = Names[i];
		S.Generator = 1 + i;
		Root.WildcardTransitions.Add(To(i, i, 0.f));
	}
	G->Nodes.Add(Root);
	const TCHAR* Clips[3] = { TEXT("Animations\\Neutral\\WalkForward.hkt"), TEXT("Animations\\Neutral\\TrotForward.hkt"), TEXT("Animations\\Neutral\\TrotFast.hkt") };
	for (int32 i = 0; i < 3; ++i)
	{
		FHkbNode C = Clip(Clips[i]);
		C.Bindings.Add({ TEXT("playbackSpeed"), i, false });
		G->Nodes.Add(C);
	}
	G->Root = 0;
	FCEBehaviorRuntime::FHooks H = Hooks({ { TEXT("meshes/actors/dog/root.hkx"), G } });
	H.LoadClip = [](const FString& Name) -> TSharedPtr<const FCEAnimClip>
	{
		TSharedPtr<FCEAnimClip> C = MakeShared<FCEAnimClip>();
		C->Path = Name;
		C->Duration = 1.f;
		C->NumFrames = 2;
		C->FrameDuration = 1.f;
		C->Speed = Name.Contains(TEXT("WalkForward")) ? 130.f : Name.Contains(TEXT("TrotForward")) ? 280.f : 600.f;
		return C;
	};
	FCEBehaviorRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("starts"), Runtime.Init(TEXT("Meshes\\Actors\\Dog\\Root.hkx"), TEXT("meshes/actors/dog"), H, Error))) return false;
	TestTrue(TEXT("forward gait clips"), FCEBehaviorRuntime::IsForwardGaitClip(TEXT("Animations\\Default\\Neutral\\TrotFast.hkt")));
	TestFalse(TEXT("not backwards"), FCEBehaviorRuntime::IsForwardGaitClip(TEXT("Animations\\Default\\Neutral\\WalkBackwards.hkt")));
	TestFalse(TEXT("not a turn"), FCEBehaviorRuntime::IsForwardGaitClip(TEXT("Animations\\Default\\Neutral\\Turns\\TurnL90_ToWalk.hkt")));

	Runtime.Update(0.1f);
	TestTrue(TEXT("walks at first"), Runtime.DescribeActive().Contains(TEXT("Moving/Walk")));
	// Off: nothing changes however fast it goes.
	Runtime.Update(0.1f);
	TestTrue(TEXT("off until asked"), Runtime.DescribeActive().Contains(TEXT("Moving/Walk")));

	Runtime.SetAutoGaitSpeed(300.f);
	Runtime.Update(0.1f);
	Runtime.Update(0.1f);
	TestTrue(TEXT("trots at 300 cm/s"), Runtime.DescribeActive().Contains(TEXT("Moving/Trot")));
	TestEqual(TEXT("the trot plays at the speed moved"), float(Runtime.Get(TEXT("fTrotClipMult"))), 300.f / 280.f, 0.01f);

	Runtime.SetAutoGaitSpeed(560.f);
	Runtime.Update(0.1f);
	Runtime.Update(0.1f);
	TestTrue(TEXT("runs at 560 cm/s"), Runtime.DescribeActive().Contains(TEXT("Moving/Run")));

	// Between trot and run, nearer the run: stays (no flicker on the way down).
	Runtime.SetAutoGaitSpeed(440.f);
	Runtime.Update(0.1f);
	Runtime.Update(0.1f);
	TestTrue(TEXT("stays running a little under"), Runtime.DescribeActive().Contains(TEXT("Moving/Run")));
	TestEqual(TEXT("slowed to fit"), float(Runtime.Get(TEXT("fRunClipMult"))), 440.f / 600.f, 0.01f);

	// A multiplier the caller sets is the caller's.
	Runtime.SetFloat(TEXT("fRunClipMult"), 1.5f);
	Runtime.Update(0.1f);
	TestEqual(TEXT("caller's value kept"), float(Runtime.Get(TEXT("fRunClipMult"))), 1.5f);

	Runtime.SetAutoGaitSpeed(120.f);
	Runtime.Update(0.1f);
	Runtime.Update(0.1f);
	TestTrue(TEXT("walks at 120 cm/s"), Runtime.DescribeActive().Contains(TEXT("Moving/Walk")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBehaviorPairedEventTest, "CommonwealthEngine.World.BehaviorPairedEvent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEBehaviorPairedEventTest::RunTest(const FString&)
{
	using namespace BehaviorRuntimeTests;
	// The human's synced graph: pa_Greet leads (through a wrapper) to the lead's clip.
	TSharedPtr<FHavokBehaviorGraph> Human = MakeShared<FHavokBehaviorGraph>();
	Human->Events = { TEXT("pa_PairedGreet"), TEXT("Other") };
	FHkbNode HumanRoot;
	HumanRoot.Type = EHkbNodeType::StateMachine;
	HumanRoot.Name = TEXT("Synced");
	HumanRoot.States.AddDefaulted_GetRef().Id = 0;
	HumanRoot.States[0].Generator = 1;
	HumanRoot.States.AddDefaulted_GetRef().Id = 1;
	HumanRoot.States[1].Generator = 2;
	HumanRoot.WildcardTransitions.Add(To(0, 1, 0.f));
	Human->Nodes.Add(HumanRoot);
	Human->Nodes.Add(Clip(TEXT("Animations\\Idle.hkt")));
	FHkbNode Wrap;
	Wrap.Type = EHkbNodeType::Passthrough;
	Wrap.Child = 3;
	Human->Nodes.Add(Wrap);
	Human->Nodes.Add(Clip(TEXT("Animations\\Paired\\PairedDogAndHumanGreet_HumanLead.hkt"), 0));
	Human->Root = 0;
	TestEqual(TEXT("the event's clip"), FCEBehaviorRuntime::EventClip(*Human, TEXT("pa_PairedGreet")), FString(TEXT("Animations\\Paired\\PairedDogAndHumanGreet_HumanLead.hkt")));
	TestTrue(TEXT("none for an event no transition takes"), FCEBehaviorRuntime::EventClip(*Human, TEXT("Other")).IsEmpty());
	TestEqual(TEXT("stem"), FCEBehaviorRuntime::PairedClipStem(TEXT("Animations\\Paired\\PairedDogAndHumanGreet_HumanLead.hkt")), FString(TEXT("paireddogandhumangreet")));

	// The dog's: its own event for its half, under another name.
	TSharedPtr<FHavokBehaviorGraph> Dog = MakeShared<FHavokBehaviorGraph>();
	Dog->Events = { TEXT("pa_DogHumanGreet"), TEXT("pa_DogBite") };
	FHkbNode DogRoot = HumanRoot;
	DogRoot.States.AddDefaulted_GetRef().Id = 2;
	DogRoot.States[2].Generator = 3;
	DogRoot.WildcardTransitions = { To(1, 1, 0.f), To(0, 2, 0.f) };
	Dog->Nodes.Add(DogRoot);
	Dog->Nodes.Add(Clip(TEXT("Animations\\Idle.hkt")));
	Dog->Nodes.Add(Clip(TEXT("Animations\\PairedDogBiteHuman_DogLead.hkt"), 0));
	Dog->Nodes.Add(Clip(TEXT("Animations\\PairedDogAndHumanGreet_DogFollow.hkt"), 0));
	Dog->Root = 0;
	FCEBehaviorRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("starts"), Runtime.Init(TEXT("Meshes\\Actors\\Dog\\Root.hkx"), TEXT("meshes/actors/dog"), Hooks({ { TEXT("meshes/actors/dog/root.hkx"), Dog } }), Error))) return false;
	TestEqual(TEXT("the partner's event, by the paired clip"), Runtime.FindPairedEvent(TEXT("Animations\\Paired\\PairedDogAndHumanGreet_HumanLead.hkt")), FName(TEXT("pa_DogHumanGreet")));
	TestTrue(TEXT("no partner event for another pair"), Runtime.FindPairedEvent(TEXT("Animations\\PairedSomethingElse_HumanLead.hkt")).IsNone());
	TestTrue(TEXT("not its own half"), Runtime.FindPairedEvent(TEXT("Animations\\PairedDogAndHumanGreet_DogFollow.hkt")).IsNone());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBehaviorNestedWrappedTest, "CommonwealthEngine.World.BehaviorNestedWrapped",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEBehaviorNestedWrappedTest::RunTest(const FString&)
{
	using namespace BehaviorRuntimeTests;
	// Standing -> Moving on moveStart, only from the standing machine's idle state (id 1), which a modifier generator
	// wraps (a dog's NonCombatStandingState).
	TSharedPtr<FHavokBehaviorGraph> G = MakeShared<FHavokBehaviorGraph>();
	G->Events = { TEXT("moveStart") };
	FHkbNode Root;
	Root.Type = EHkbNodeType::StateMachine;
	Root.Name = TEXT("Root");
	FHkbState& Standing = Root.States.AddDefaulted_GetRef();
	Standing.Id = 0;
	Standing.Name = TEXT("Standing");
	Standing.Generator = 1;
	FHkbTransition Move = To(0, 1, 0.f);
	Move.Flags = 4096; // from nested valid
	Move.FromNestedState = 1;
	Standing.Transitions.Add(Move);
	FHkbState& Moving = Root.States.AddDefaulted_GetRef();
	Moving.Id = 1;
	Moving.Name = TEXT("Moving");
	Moving.Generator = 4;
	G->Nodes.Add(Root);
	FHkbNode Wrap;
	Wrap.Type = EHkbNodeType::ModifierGenerator;
	Wrap.Child = 2;
	G->Nodes.Add(Wrap);
	FHkbNode Inner;
	Inner.Type = EHkbNodeType::StateMachine;
	Inner.Name = TEXT("StandingMachine");
	Inner.StartState = 1;
	Inner.States.AddDefaulted_GetRef().Id = 1;
	Inner.States[0].Name = TEXT("Idle");
	Inner.States[0].Generator = 3;
	G->Nodes.Add(Inner);
	G->Nodes.Add(Clip(TEXT("Idle")));
	G->Nodes.Add(Clip(TEXT("Walk")));
	G->Root = 0;
	FCEBehaviorRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("starts"), Runtime.Init(TEXT("Meshes\\Actors\\Dog\\Root.hkx"), TEXT("meshes/actors/dog"), Hooks({ { TEXT("meshes/actors/dog/root.hkx"), G } }), Error))) return false;
	TestTrue(TEXT("would answer"), Runtime.WouldAnswer(TEXT("moveStart")));
	Runtime.SendEvent(TEXT("moveStart"));
	Runtime.Update(0.1f);
	TestTrue(TEXT("moves, through the wrapper round the nested machine"), Runtime.DescribeActive().Contains(TEXT("Root/Moving")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBehaviorEnterMachineTest, "CommonwealthEngine.World.BehaviorEnterMachine",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEBehaviorEnterMachineTest::RunTest(const FString&)
{
	using namespace BehaviorRuntimeTests;
	// Root: Default (an idle) and Paired (a machine taking pa_Greet on a wildcard); no event leads from one to the other.
	TSharedPtr<FHavokBehaviorGraph> G = MakeShared<FHavokBehaviorGraph>();
	G->Events = { TEXT("pa_Greet") };
	FHkbNode Root;
	Root.Type = EHkbNodeType::StateMachine;
	Root.Name = TEXT("Root");
	Root.States.AddDefaulted_GetRef().Id = 0;
	Root.States[0].Name = TEXT("Default");
	Root.States[0].Generator = 1;
	Root.States.AddDefaulted_GetRef().Id = 1;
	Root.States[1].Name = TEXT("Paired");
	Root.States[1].Generator = 2;
	G->Nodes.Add(Root);
	G->Nodes.Add(Clip(TEXT("Idle")));
	FHkbNode Paired;
	Paired.Type = EHkbNodeType::StateMachine;
	Paired.Name = TEXT("PairedRoot");
	Paired.States.AddDefaulted_GetRef().Id = 0;
	Paired.States[0].Name = TEXT("Wait");
	Paired.States[0].Generator = 3;
	Paired.States.AddDefaulted_GetRef().Id = 1;
	Paired.States[1].Name = TEXT("Greet");
	Paired.States[1].Generator = 4;
	Paired.WildcardTransitions.Add(To(0, 1, 0.f));
	G->Nodes.Add(Paired);
	G->Nodes.Add(Clip(TEXT("Idle")));
	G->Nodes.Add(Clip(TEXT("Greet"), 0));
	G->Root = 0;
	FCEBehaviorRuntime Runtime;
	FString Error;
	if (!TestTrue(TEXT("starts"), Runtime.Init(TEXT("Meshes\\Actors\\Dog\\Root.hkx"), TEXT("meshes/actors/dog"), Hooks({ { TEXT("meshes/actors/dog/root.hkx"), G } }), Error))) return false;
	TestFalse(TEXT("not answered from the default state"), Runtime.WouldAnswer(TEXT("pa_Greet")));
	TestTrue(TEXT("into the paired machine"), Runtime.EnterMachineFor(TEXT("pa_Greet")));
	Runtime.SendEvent(TEXT("pa_Greet"));
	Runtime.Update(0.1f);
	TestTrue(TEXT("greets"), Runtime.DescribeActive().Contains(TEXT("PairedRoot/Greet")));
	return true;
}

#endif
