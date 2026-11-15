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

#endif
