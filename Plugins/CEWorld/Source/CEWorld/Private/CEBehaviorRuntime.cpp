// SPDX-License-Identifier: MIT
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEAnimInstance.h"

namespace
{
	// hkbStateMachineTransitionInfo flags.
	constexpr int16 TransitionDisabled = 32, TransitionAllowSelfFromAny = 512, TransitionFromNestedValid = 4096, TransitionToNestedValid = 8192;
	// hkbBlenderGenerator flags.
	constexpr int16 BlendSync = 1, BlendParametric = 16, BlendCyclic = 32;
	constexpr int32 MaxGraphDepth = 64;
	constexpr int32 MaxEventsPerUpdate = 256;

	FString NormalisePath(FString Path)
	{
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		Path.ToLowerInline();
		FPaths::CollapseRelativeDirectories(Path);
		return Path;
	}
}

bool FCEBehaviorRuntime::IsHeldBlockClip(const FString& Path)
{
	return Path.Contains(TEXT("_1stperson/")) && FPaths::GetBaseFilename(Path).StartsWith(TEXT("block"), ESearchCase::IgnoreCase);
}

bool FCEBehaviorRuntime::IsLocomotionClip(const FString& Path)
{
	const FString Name = FPaths::GetBaseFilename(Path).ToLower();
	return Name.Contains(TEXT("walk")) || Name.Contains(TEXT("run")) || Name.Contains(TEXT("jog")) || Name.Contains(TEXT("sprint"));
}

TArray<TPair<FString, float>> FCEBehaviorPose::Leaves() const
{
	TArray<TPair<FString, float>> Out;
	TFunction<void(int32, float)> Visit = [&](int32 Index, float Weight)
	{
		if (!Nodes.IsValidIndex(Index) || Weight <= 0.f) return;
		const FNode& N = Nodes[Index];
		if (N.Kind == EKind::Clip)
		{
			Out.Emplace(N.Clip ? N.Clip->Path : FString(TEXT("(missing)")), Weight);
			return;
		}
		float Total = 0.f;
		for (int32 i = 0; i < N.NumInputs; ++i) Total += Inputs[N.FirstInput + i].Weight;
		for (int32 i = 0; i < N.NumInputs; ++i)
		{
			const FInput& In = Inputs[N.FirstInput + i];
			Visit(In.Node, N.Kind == EKind::Blend && Total > 0.f ? Weight * In.Weight / Total : Weight * In.Weight);
		}
	};
	Visit(Root, 1.f);
	return Out;
}

bool FCEBehaviorRuntime::Init(const FString& RootGraph, const FString& ProjectFolder, FHooks InHooks, FString& OutError)
{
	Hooks = MoveTemp(InHooks);
	Project = NormalisePath(ProjectFolder);
	if (!Project.EndsWith(TEXT("/"))) Project += TEXT("/");
	Graphs.Reset();
	GraphByReference.Reset();
	SwapGraph = PreviousSwapGraph = INDEX_NONE;
	SwapBlendLeft = 0.f;
	SwapPath.Reset();
	RootPath = NormalisePath(RootGraph);
	Queue.Reset();
	Emitted.Reset();
	if (AddGraph(NormalisePath(RootGraph)) != 0)
	{
		OutError = FString::Printf(TEXT("root behaviour %s not found"), *RootGraph);
		Graphs.Reset();
		return false;
	}
	Activate({ 0, Graphs[0].Data->Root });
	return true;
}

int32 FCEBehaviorRuntime::AddGraph(const FString& DataPath, const FString& Key)
{
	if (const int32* Found = GraphByReference.Find(Key)) return *Found;
	// References that cycle back would make instances without end: past a bound, share by file.
	constexpr int32 MaxInstances = 256;
	if (Graphs.Num() >= MaxInstances && Key != DataPath) return AddGraph(DataPath, DataPath);
	const TSharedPtr<const FHavokBehaviorGraph> Data = Hooks.LoadGraph ? Hooks.LoadGraph(DataPath) : nullptr;
	if (!Data || !Data->Nodes.IsValidIndex(Data->Root)) return INDEX_NONE;
	const int32 Index = Graphs.AddDefaulted();
	FGraph& G = Graphs[Index];
	G.Data = Data;
	G.Path = DataPath;
	G.States.SetNum(Data->Nodes.Num());
	for (int32 i = 0; i < Data->Events.Num(); ++i)
	{
		G.Events.Add(FName(*Data->Events[i]));
		G.EventIndex.Add(G.Events.Last(), i);
	}
	for (int32 i = 0; i < Data->Variables.Num(); ++i)
	{
		const FName Name(*Data->Variables[i]);
		G.Variables.Add(Name);
		if (!Values.Contains(Name))
		{
			const bool bFloat = Data->VariableTypes.IsValidIndex(i) && Data->VariableTypes[i] == 4;
			Values.Add(Name, bFloat ? double(Data->InitialFloat(i)) : double(Data->VariableInitialValues.IsValidIndex(i) ? Data->VariableInitialValues[i] : 0));
		}
	}
	G.DynamicClips.Init(false, Data->Nodes.Num());
	for (const FHkbNode& N : Data->Nodes)
	{
		if (N.Class == TEXT("DynamicAnimationTaggingGenerator") && Data->Nodes.IsValidIndex(N.Child) && Data->Nodes[N.Child].Type == EHkbNodeType::Clip)
		{
			G.DynamicClips[N.Child] = true;
		}
	}
	GraphByReference.Add(Key, Index);
	return Index;
}

bool FCEBehaviorRuntime::IsGraphActive(const FString& AnyPath) const
{
	const FString Name = FPaths::GetCleanFilename(NormalisePath(AnyPath));
	return !Name.IsEmpty() && (Name == FPaths::GetCleanFilename(RootPath) || Name == FPaths::GetCleanFilename(SwapPath));
}

void FCEBehaviorRuntime::SetSwapGraph(const FString& DataPath)
{
	const FString Path = DataPath.IsEmpty() ? FString() : NormalisePath(DataPath);
	if (Path == SwapPath) return;
	SwapPath = Path;
	// Clip names resolve through the swapped-in subgraph's animation folders, which change with it: graphs both share
	// (DialogueBehavior's idles, standing or seated) look their clips up again when next started. Clips playing now
	// keep theirs: the transition out of them must blend from the standing idle, not its seated namesake.
	InvalidateClips();
	// The old subgraph's pose fades out under the new one (the game cross-fades graph swaps).
	const int32 Old = SwapGraph;
	SwapGraph = Path.IsEmpty() ? INDEX_NONE : AddGraph(Path, Path + TEXT("#swap"));
	// The old subgraph stops (its pose still fades out): what it raises on leaving (the furniture graph's
	// CameraOverrideStop) is raised now.
	if (Old != INDEX_NONE && Old != SwapGraph) Deactivate({ Old, Graphs[Old].Data->Root });
	if (Old != INDEX_NONE && Old != SwapGraph && SwapBlendDuration > 0.f)
	{
		if (PreviousSwapGraph != INDEX_NONE && SwapBlendLeft > 0.f) ++Discontinuities; // the one fading out is dropped
		PreviousSwapGraph = Old;
		SwapBlendTime = SwapBlendLeft = SwapBlendDuration;
	}
	else
	{
		PreviousSwapGraph = INDEX_NONE;
		SwapBlendLeft = 0.f;
	}
	if (SwapGraph != INDEX_NONE) Activate({ SwapGraph, Graphs[SwapGraph].Data->Root });
}

float FCEBehaviorRuntime::Bound(FRef R, const TArray<FHkbBinding>& Bindings, const TCHAR* Member, float Default) const
{
	for (const FHkbBinding& B : Bindings)
	{
		if (B.bCharacterProperty || B.MemberPath != Member || !Graphs[R.Graph].Variables.IsValidIndex(B.Variable)) continue;
		if (const double* V = Values.Find(Graphs[R.Graph].Variables[B.Variable])) return float(*V);
	}
	return Default;
}

bool FCEBehaviorRuntime::Condition(const FString& Text) const
{
	FString T = Text.TrimStartAndEnd();
	if (T.IsEmpty()) return true;
	auto Value = [&](FString S)
	{
		S = S.TrimStartAndEnd();
		if (S.Equals(TEXT("true"), ESearchCase::IgnoreCase)) return 1.0;
		if (S.Equals(TEXT("false"), ESearchCase::IgnoreCase)) return 0.0;
		if (S.IsNumeric()) return FCString::Atod(*S);
		return Get(FName(*S));
	};
	for (const TCHAR* Op : { TEXT("=="), TEXT("!="), TEXT(">="), TEXT("<="), TEXT(">"), TEXT("<") })
	{
		FString Left, Right;
		if (!T.Split(Op, &Left, &Right)) continue;
		const double A = Value(Left), B = Value(Right);
		const FString O(Op);
		if (O == TEXT("==")) return FMath::IsNearlyEqual(A, B);
		if (O == TEXT("!=")) return !FMath::IsNearlyEqual(A, B);
		if (O == TEXT(">=")) return A >= B;
		if (O == TEXT("<=")) return A <= B;
		if (O == TEXT(">")) return A > B;
		return A < B;
	}
	// A single '=' is the expression language's assignment, worth what it assigns: MTBehavior's sneak idle starts
	// walking on moveStart "if iSyncIdleLocomotion=18" (the game's own graph), which holds (18 isn't 0). Read as a
	// comparison it never did, and sneaking players slid along in the sneak idle.
	{
		FString Left, Right;
		if (T.Split(TEXT("="), &Left, &Right) && !Left.IsEmpty() && !Right.IsEmpty()) return Value(Right) != 0.0;
	}
	if (T.StartsWith(TEXT("!"))) return Value(T.Mid(1)) == 0.0;
	// Anything more elaborate (several clauses): don't block the transition.
	if (T.Contains(TEXT(" "))) return true;
	return Value(T) != 0.0;
}

const TArray<float>* FCEBehaviorRuntime::ChildBoneWeights(FRef R, const FHkbChild& Child) const
{
	for (const FHkbBinding& B : Child.Bindings)
	{
		if (!B.bCharacterProperty || B.MemberPath != TEXT("boneWeights")) continue;
		const TArray<FString>& Properties = Graphs[R.Graph].Data->CharacterProperties;
		if (const TArray<float>* W = Properties.IsValidIndex(B.Variable) ? CharacterBoneWeights.Find(Properties[B.Variable]) : nullptr) return W;
	}
	return &Child.BoneWeights;
}

TArray<FCELookAtBone> FCEBehaviorRuntime::GetLookAtBones() const
{
	TArray<FCELookAtBone> Out;
	for (int32 g = 0; g < Graphs.Num(); ++g)
	{
		const FGraph& Graph = Graphs[g];
		if (!Graph.Data) continue;
		for (int32 n = 0; n < Graph.Data->Nodes.Num() && n < Graph.States.Num(); ++n)
		{
			const FHkbNode& N = Graph.Data->Nodes[n];
			if (N.Class != TEXT("BSLookAtModifier") || !Graph.States[n].bActive) continue;
			// Switched on by a variable (bAllowHeadTracking, bMidEyeTrackingOn): the binding of its enable member.
			bool bOn = true;
			for (const FHkbBinding& B : N.Bindings)
			{
				if (B.bCharacterProperty || B.MemberPath.StartsWith(TEXT("bones")) || B.MemberPath.StartsWith(TEXT("eyeBones")) || B.MemberPath.StartsWith(TEXT("lookAtCamera"))
					|| B.MemberPath.StartsWith(TEXT("limitAngle")) || B.MemberPath == TEXT("targetOutsideLimits") || !Graph.Variables.IsValidIndex(B.Variable)) continue;
				const double* V = Values.Find(Graph.Variables[B.Variable]);
				if (V && *V == 0.0) bOn = false;
			}
			if (!bOn) continue;
			const FRef R{ g, n };
			// The human chain: the game fills the modifier's bones from these variables.
			auto Var = [&](const FString& Name, float Default) { const double* V = Values.Find(FName(*Name)); return V ? float(*V) : Default; };
			if (Graph.Data->Variables.Contains(TEXT("LookAtHead_Enabled")))
			{
				static const TCHAR* const Chain[][2] = { { TEXT("Spine2"), TEXT("SPINE2") }, { TEXT("Chest"), TEXT("Chest") }, { TEXT("Neck"), TEXT("Neck") }, { TEXT("Head"), TEXT("Head") } };
				for (const auto& Link : Chain)
				{
					const FString P = FString::Printf(TEXT("LookAt%s_"), Link[0]);
					if (Var(P + TEXT("Enabled"), 0.f) == 0.f) continue;
					FCELookAtBone& L = Out.AddDefaulted_GetRef();
					L.Name = Link[1];
					const int32 Axis = Graph.Data->Variables.IndexOfByKey(P + TEXT("FwdAxisLS"));
					if (const FVector4f* F = Graph.Data->VariableInitialVectors.Find(Axis)) L.Forward = FVector3f(F->X, F->Y, F->Z);
					else L.Forward = FVector3f(0.f, 1.f, 0.f);
					L.Left = L.Right = Var(P + TEXT("LimitAngleDeg"), 20.f);
					L.Up = Var(P + TEXT("LimitAngleDegVert"), L.Left);
					L.Down = Var(P + TEXT("LimitAngleVert_Dwn"), L.Up);
					L.OnGain = Var(P + TEXT("OnGain"), 0.1f);
					L.OffGain = Var(P + TEXT("OffGain"), 0.05f);
				}
				continue;
			}
			auto Add = [&](const TArray<FHkbLookAtBone>& Bones, const TCHAR* Member)
			{
				for (int32 b = 0; b < Bones.Num(); ++b)
				{
					const FHkbLookAtBone& D = Bones[b];
					if (!D.bEnabled) continue;
					FCELookAtBone& L = Out.AddDefaulted_GetRef();
					L.Index = D.Index;
					const FString Prefix = FString::Printf(TEXT("%s:%d/"), Member, b);
					for (const FHkbBinding& B : N.Bindings)
					{
						if (!B.bCharacterProperty || B.MemberPath != Prefix + TEXT("index")) continue;
						const TArray<FString>& Properties = Graph.Data->CharacterProperties;
						if (const int32* V = Properties.IsValidIndex(B.Variable) ? CharacterProperties.Find(Properties[B.Variable]) : nullptr) L.Index = *V;
					}
					L.Forward = D.Forward;
					const float Limit = Bound(R, N.Bindings, *(Prefix + TEXT("limitAngleDegrees")), D.Limit);
					L.Left = FMath::Min(Limit, Bound(R, N.Bindings, *(Prefix + TEXT("limitAngleDegreesLeft")), D.LimitLeft));
					L.Right = FMath::Min(Limit, Bound(R, N.Bindings, *(Prefix + TEXT("limitAngleDegreesRight")), D.LimitRight));
					L.Up = Bound(R, N.Bindings, *(Prefix + TEXT("limitAngleDegreesUp")), D.LimitUp);
					L.Down = Bound(R, N.Bindings, *(Prefix + TEXT("limitAngleDegreesDown")), D.LimitDown);
					L.OnGain = D.OnGain;
					L.OffGain = D.OffGain;
				}
			};
			Add(N.LookAtBones, TEXT("bones"));
			Add(N.LookAtEyeBones, TEXT("eyeBones"));
		}
	}
	return Out;
}

FName FCEBehaviorRuntime::EventName(int32 Graph, int32 Event) const
{
	return Graphs[Graph].Events.IsValidIndex(Event) ? Graphs[Graph].Events[Event] : NAME_None;
}

void FCEBehaviorRuntime::Raise(int32 Graph, int32 Event, const FString& Payload)
{
	const FName Name = EventName(Graph, Event);
	if (Name.IsNone()) return;
	if (!Withheld(Name)) Queue.Add(Name);
	Emitted.Add(Name);
	// A payload rides along as "Event.Payload" (SoundPlay with NPCRobotMrHandyLocomotionForwardEnter: the sound to
	// play), as the game's annotations name them.
	if (!Payload.IsEmpty()) Emitted.Add(FName(*(Name.ToString() + TEXT(".") + Payload)));
}

float FCEBehaviorRuntime::Duration(FRef R)
{
	const FHkbNode& N = Node(R);
	FNodeState& S = State(R);
	switch (N.Type)
	{
	case EHkbNodeType::Clip:
	{
		if (!S.bClipLoaded)
		{
			const bool bDynamic = Graphs[R.Graph].DynamicClips[R.Node] && DynamicAnimation.IsValid();
			S.Clip = bDynamic ? DynamicAnimation : Hooks.LoadClip ? Hooks.LoadClip(N.Animation) : nullptr;
			S.bClipLoaded = true;
			S.ClipEpoch = FolderEpoch;
		}
		// User-controlled clips (time set by a variable, e.g. the camera pitch offset) don't play, so don't sync.
		if (N.Mode == 2) return 0.f;
		// Nor do one-shots (a stance's transition, an attack): only cycles keep step with each other; a synced blend
		// would stretch a 1 s stand-to-sneak over the 9.5 s camera idle beside it.
		if (N.Mode == 0) return 0.f;
		const float Length = S.Clip ? FMath::Max(0.f, S.Clip->Duration - N.CropStart - N.CropEnd) : 0.f;
		const float Speed = FMath::Abs(Bound(R, N.Bindings, TEXT("playbackSpeed"), N.PlaybackSpeed));
		return Speed > KINDA_SMALL_NUMBER ? Length / Speed : 0.f;
	}
	case EHkbNodeType::Blender:
	{
		TArray<float> W;
		ChildWeights(R, W);
		float Total = 0.f, Sum = 0.f;
		for (int32 i = 0; i < W.Num(); ++i)
		{
			if (W[i] <= 0.f || N.Children[i].Generator == INDEX_NONE) continue;
			// Children without a length of their own (posed by a variable) don't count towards the blend's.
			const float Own = Duration({ R.Graph, N.Children[i].Generator });
			if (Own <= 0.f) continue;
			Sum += W[i] * Own;
			Total += W[i];
		}
		return Total > 0.f ? Sum / Total : 0.f;
	}
	default:
	{
		TArray<FRef> Children;
		Active(R, Children);
		return Children.Num() ? Duration(Children[0]) : 0.f;
	}
	}
}

void FCEBehaviorRuntime::ChildWeights(FRef R, TArray<float>& Out) const
{
	const FHkbNode& N = Node(R);
	const FNodeState& S = State(R);
	Out.Init(0.f, N.Children.Num());
	if (N.Children.Num() == 0) return;
	if (N.bPoseMatching)
	{
		// One child, the one fitting the pose the body lies in (the owner says which); else the first.
		int32 Pick = 0;
		for (int32 i = 0; i < N.Children.Num() && !PoseMatchClip.IsEmpty(); ++i)
		{
			if (N.Children[i].Generator == INDEX_NONE) continue;
			const FHkbNode& C = Node({ R.Graph, N.Children[i].Generator });
			if (C.Type == EHkbNodeType::Clip && C.Animation.Equals(PoseMatchClip, ESearchCase::IgnoreCase)) { Pick = i; break; }
		}
		Out[Pick] = 1.f;
		return;
	}
	if (!(N.BlenderFlags & BlendParametric))
	{
		for (int32 i = 0; i < N.Children.Num(); ++i) Out[i] = FMath::Max(0.f, Bound(R, N.Children[i].Bindings, TEXT("weight"), N.Children[i].Weight));
		return;
	}
	// Parametric: each child's weight is its position on the blend parameter's axis; the two around the parameter mix.
	float P = S.bParameterOverride ? S.Parameter : Bound(R, N.Bindings, TEXT("blendParameter"), N.BlendParameter);
	TArray<int32> Order;
	for (int32 i = 0; i < N.Children.Num(); ++i) Order.Add(i);
	Order.Sort([&](int32 A, int32 B) { return N.Children[A].Weight < N.Children[B].Weight; });
	auto Pos = [&](int32 k) { return N.Children[Order[k]].Weight; };
	const int32 Last = Order.Num() - 1;
	if (N.BlenderFlags & BlendCyclic)
	{
		const float Min = N.MinCyclicBlendParameter, Range = N.MaxCyclicBlendParameter - N.MinCyclicBlendParameter;
		if (Range > KINDA_SMALL_NUMBER)
		{
			P = Min + FMath::Fmod(FMath::Fmod(P - Min, Range) + Range, Range);
			// Between the last child and the first one round the cycle.
			if (P >= Pos(Last) || P < Pos(0))
			{
				const float From = Pos(Last), To = Pos(0) + Range;
				const float Q = P < Pos(0) ? P + Range : P;
				const float A = To - From > KINDA_SMALL_NUMBER ? (Q - From) / (To - From) : 0.f;
				Out[Order[Last]] += 1.f - A;
				Out[Order[0]] += A;
				return;
			}
		}
	}
	if (P <= Pos(0)) { Out[Order[0]] = 1.f; return; }
	if (P >= Pos(Last)) { Out[Order[Last]] = 1.f; return; }
	for (int32 k = 0; k < Last; ++k)
	{
		if (P >= Pos(k) && P <= Pos(k + 1))
		{
			const float Span = Pos(k + 1) - Pos(k);
			const float A = Span > KINDA_SMALL_NUMBER ? (P - Pos(k)) / Span : 0.f;
			Out[Order[k]] += 1.f - A;
			Out[Order[k + 1]] += A;
			return;
		}
	}
}

void FCEBehaviorRuntime::Active(FRef R, TArray<FRef>& Out) const
{
	const FHkbNode& N = Node(R);
	const FNodeState& S = State(R);
	auto Add = [&](int32 Generator) { if (Generator != INDEX_NONE) Out.Add({ R.Graph, Generator }); };
	switch (N.Type)
	{
	case EHkbNodeType::StateMachine:
		if (N.States.IsValidIndex(S.State)) Add(N.States[S.State].Generator);
		if (N.States.IsValidIndex(S.FromState) && S.FromState != S.State) Add(N.States[S.FromState].Generator);
		break;
	case EHkbNodeType::Blender:
	{
		TArray<float> W;
		ChildWeights(R, W);
		for (int32 i = 0; i < N.Children.Num(); ++i) if (W[i] > 0.f) Add(N.Children[i].Generator);
		break;
	}
	case EHkbNodeType::Selector:
		if (N.Children.IsValidIndex(S.Selected)) Add(N.Children[S.Selected].Generator);
		break;
	case EHkbNodeType::Layers:
		for (int32 i = 0; i < N.Children.Num(); ++i) if (S.LayerWeight.IsValidIndex(i) && (S.LayerWeight[i] > 0.f || S.LayerOn[i])) Add(N.Children[i].Generator);
		break;
	case EHkbNodeType::BoneSwitch:
		Add(N.Child);
		for (const FHkbChild& C : N.Children) Add(C.Generator);
		break;
	case EHkbNodeType::BehaviorReference:
		if (Graphs.IsValidIndex(S.Graph)) Out.Add({ S.Graph, Graphs[S.Graph].Data->Root });
		break;
	case EHkbNodeType::Passthrough:
		if (N.Child == INDEX_NONE && N.Class == TEXT("BSBehaviorGraphSwapGenerator"))
		{
			if (Graphs.IsValidIndex(SwapGraph)) Out.Add({ SwapGraph, Graphs[SwapGraph].Data->Root });
			if (Graphs.IsValidIndex(PreviousSwapGraph) && SwapBlendLeft > 0.f) Out.Add({ PreviousSwapGraph, Graphs[PreviousSwapGraph].Data->Root });
		}
		else Add(N.Child);
		break;
	case EHkbNodeType::ModifierGenerator:
	case EHkbNodeType::CyclicBlend:
		Add(N.Child);
		break;
	default:
		break;
	}
}

namespace
{
	/** During a transition: the nodes the old state had running, which the new state takes on as they are (Havok
	 *  keeps a node shared by both going: Standing's and Sneaking's weapon states are one EquipBehavior). */
	thread_local const TSet<uint64>* KeepRunning = nullptr;
	uint64 RefKey(int32 Graph, int32 Node) { return (uint64(uint32(Graph)) << 32) | uint32(Node); }
}

void FCEBehaviorRuntime::CollectActive(FRef R, TSet<uint64>& Out) const
{
	if (R.Node == INDEX_NONE || !State(R).bActive) return;
	bool bAlready = false;
	Out.Add(RefKey(R.Graph, R.Node), &bAlready);
	if (bAlready) return;
	TArray<FRef> Children;
	Active(R, Children);
	for (const FRef C : Children) CollectActive(C, Out);
}

void FCEBehaviorRuntime::DeactivateExcept(FRef R, const TSet<uint64>& Keep)
{
	if (R.Node == INDEX_NONE || Keep.Contains(RefKey(R.Graph, R.Node))) return;
	TArray<FRef> Children;
	Active(R, Children);
	const FHkbNode& N = Node(R);
	if (N.Type == EHkbNodeType::ModifierGenerator && N.Modifier != INDEX_NONE) DeactivateModifier({ R.Graph, N.Modifier });
	State(R).bActive = false;
	for (const FRef C : Children) DeactivateExcept(C, Keep);
}

void FCEBehaviorRuntime::Activate(FRef R)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(R);
	FNodeState& S = State(R);
	if (KeepRunning && S.bActive && KeepRunning->Contains(RefKey(R.Graph, R.Node))) return;
	S.bActive = true;
	switch (N.Type)
	{
	case EHkbNodeType::Clip:
		if (Graphs[R.Graph].DynamicClips[R.Node]) S.bClipLoaded = false; // the dynamic animation set now
		if (S.ClipEpoch != FolderEpoch) S.bClipLoaded = false; // the folders changed since it last looked
		Duration(R); // loads the clip
		S.Time = N.StartTime;
		// The pose-matched get-up, from the moment fitting the body's pose.
		if (PoseMatchStart > 0.f && !PoseMatchClip.IsEmpty() && N.Animation.Equals(PoseMatchClip, ESearchCase::IgnoreCase)) S.Time = PoseMatchStart;
		return;
	case EHkbNodeType::StateMachine:
	{
		// Starts in its start state, or the state a bound currentStateId variable names (e.g. the melee graph's
		// iMeleeState: ready or relaxed).
		int32 Start = FMath::RoundToInt(Bound(R, N.Bindings, TEXT("startStateId"), float(N.StartState)));
		Start = FMath::RoundToInt(Bound(R, N.Bindings, TEXT("currentStateId"), float(Start)));
		// Synced: where its twin was (sneaking keeps the sights, the fire state, the idle the standing copy had).
		if (N.StartStateMode == 1 && Graphs[R.Graph].Variables.IsValidIndex(N.SyncVariable))
		{
			if (const double* Synced = Values.Find(Graphs[R.Graph].Variables[N.SyncVariable]))
			{
				const int32 Id = FMath::RoundToInt(*Synced);
				if (N.States.ContainsByPredicate([Id](const FHkbState& St) { return St.Id == Id; })) Start = Id;
			}
		}
		S.State = N.States.IndexOfByPredicate([&](const FHkbState& St) { return St.Id == Start; });
		if (S.State == INDEX_NONE && N.States.Num()) S.State = 0;
		WriteSync(R);
		S.StateSince = PoseSerial;
		S.FromState = INDEX_NONE;
		S.BlendLeft = 0.f;
		if (N.States.IsValidIndex(S.State))
		{
			for (int32 e = 0; e < N.States[S.State].EnterEvents.Num(); ++e) Raise(R.Graph, N.States[S.State].EnterEvents[e], PayloadAt(N.States[S.State].EnterPayloads, e));
			if (N.States[S.State].Generator != INDEX_NONE) Activate({ R.Graph, N.States[S.State].Generator });
		}
		return;
	}
	case EHkbNodeType::Selector:
		S.Selected = FMath::RoundToInt(Bound(R, N.Bindings, TEXT("selectedGeneratorIndex"), float(N.SelectedIndex)));
		break;
	case EHkbNodeType::Layers:
		S.LayerWeight.SetNum(N.Children.Num());
		S.LayerOn.SetNum(N.Children.Num());
		for (int32 i = 0; i < N.Children.Num(); ++i)
		{
			S.LayerOn[i] = N.Children[i].bOnByDefault || N.Children[i].OnEvent == INDEX_NONE;
			S.LayerWeight[i] = S.LayerOn[i] ? 1.f : 0.f;
		}
		break;
	case EHkbNodeType::BehaviorReference:
		if (S.Graph == INDEX_NONE)
		{
			const FString Path = NormalisePath(Project + N.BehaviorName);
			S.Graph = AddGraph(Path, FString::Printf(TEXT("%s#%d:%d"), *Path, R.Graph, R.Node));
			// Not in this project: in the referencing graph's own (power armour runs the character folder's weapon
			// wrappers, whose "Behaviors\WeaponBehavior.hkx" is the character's).
			if (S.Graph == INDEX_NONE && Graphs.IsValidIndex(R.Graph))
			{
				const FString& From = Graphs[R.Graph].Path;
				const int32 At = From.Find(TEXT("/behaviors/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
				if (At != INDEX_NONE)
				{
					const FString Other = NormalisePath(From.Left(At + 1) + N.BehaviorName);
					if (Other != Path) S.Graph = AddGraph(Other, FString::Printf(TEXT("%s#%d:%d"), *Other, R.Graph, R.Node));
				}
			}
		}
		break;
	default:
		break;
	}
	if (N.Type == EHkbNodeType::ModifierGenerator && N.Modifier != INDEX_NONE) ActivateModifier({ R.Graph, N.Modifier });
	TArray<FRef> Children;
	Active(R, Children);
	for (const FRef C : Children) Activate(C);
}

void FCEBehaviorRuntime::Deactivate(FRef R)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	TArray<FRef> Children;
	Active(R, Children);
	const FHkbNode& N = Node(R);
	if (N.Type == EHkbNodeType::ModifierGenerator && N.Modifier != INDEX_NONE) DeactivateModifier({ R.Graph, N.Modifier });
	State(R).bActive = false;
	for (const FRef C : Children) Deactivate(C);
}

void FCEBehaviorRuntime::ActivateModifier(FRef M)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth || M.Node == INDEX_NONE) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(M);
	FNodeState& S = State(M);
	if (S.bActive) return;
	S.bActive = true;
	S.Time = 0.f;
	S.bAlarmed = false;
	for (const int32 C : N.Modifiers) ActivateModifier({ M.Graph, C });
	if (N.Class == TEXT("hkbEventDrivenModifier"))
	{
		S.bDrivenOn = N.bActiveByDefault;
		if (S.bDrivenOn) ActivateModifier({ M.Graph, N.Modifier });
	}
}

void FCEBehaviorRuntime::DeactivateModifier(FRef M)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth || M.Node == INDEX_NONE) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(M);
	FNodeState& S = State(M);
	if (!S.bActive) return;
	S.bActive = false;
	for (const int32 C : N.Modifiers) DeactivateModifier({ M.Graph, C });
	if (N.Class == TEXT("hkbEventDrivenModifier") && S.bDrivenOn)
	{
		S.bDrivenOn = false;
		DeactivateModifier({ M.Graph, N.Modifier });
	}
	if (N.OnDeactivateEvent != INDEX_NONE) Raise(M.Graph, N.OnDeactivateEvent);
}

void FCEBehaviorRuntime::ModifierEvent(FRef M, FName Event)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth || M.Node == INDEX_NONE) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(M);
	FNodeState& S = State(M);
	if (!S.bActive) return;
	for (const int32 C : N.Modifiers) ModifierEvent({ M.Graph, C }, Event);
	if (N.Class != TEXT("hkbEventDrivenModifier")) return;
	if (!S.bDrivenOn && N.ActivateEvent != INDEX_NONE && EventName(M.Graph, N.ActivateEvent) == Event)
	{
		S.bDrivenOn = true;
		ActivateModifier({ M.Graph, N.Modifier });
	}
	else if (S.bDrivenOn && N.DeactivateEvent != INDEX_NONE && EventName(M.Graph, N.DeactivateEvent) == Event)
	{
		S.bDrivenOn = false;
		DeactivateModifier({ M.Graph, N.Modifier });
	}
	else if (S.bDrivenOn) ModifierEvent({ M.Graph, N.Modifier }, Event);
}

void FCEBehaviorRuntime::AdvanceModifier(FRef M, float Dt)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth || M.Node == INDEX_NONE) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(M);
	FNodeState& S = State(M);
	if (!S.bActive || S.AdvancedAt == PoseSerial) return;
	S.AdvancedAt = PoseSerial;
	for (const int32 C : N.Modifiers) AdvanceModifier({ M.Graph, C }, Dt);
	if (N.Class == TEXT("hkbEventDrivenModifier") && S.bDrivenOn) AdvanceModifier({ M.Graph, N.Modifier }, Dt);
	if (N.AlarmEvent != INDEX_NONE && !S.bAlarmed)
	{
		S.Time += Dt;
		if (S.Time >= N.AlarmTime)
		{
			S.bAlarmed = true;
			Raise(M.Graph, N.AlarmEvent);
		}
	}
}

bool FCEBehaviorRuntime::NestedStateIs(FRef R, int32 Generator, int32 StateId) const
{
	// The state machine the state runs, through the wrappers Bethesda's graphs put round it (a dog's standing state runs
	// a modifier generator over its idle state machine: read as no machine, its moveStart never took it walking).
	int32 Inner = Generator;
	for (int32 Depth = 0; Depth < 8 && Inner != INDEX_NONE; ++Depth)
	{
		const FHkbNode& Wrapped = Node({ R.Graph, Inner });
		if (Wrapped.Type == EHkbNodeType::StateMachine) break;
		if (Wrapped.Type != EHkbNodeType::ModifierGenerator && Wrapped.Type != EHkbNodeType::Passthrough) return false;
		Inner = Wrapped.Child;
	}
	if (Inner == INDEX_NONE || Node({ R.Graph, Inner }).Type != EHkbNodeType::StateMachine) return false;
	const FHkbNode& InnerNode = Node({ R.Graph, Inner });
	const int32 InnerState = State({ R.Graph, Inner }).State;
	return InnerNode.States.IsValidIndex(InnerState) && InnerNode.States[InnerState].Id == StateId;
}

bool FCEBehaviorRuntime::HandleEvent(FRef R, FName Event)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth) return false;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(R);
	FNodeState& S = State(R);
	if (N.Type == EHkbNodeType::StateMachine && N.States.IsValidIndex(S.State))
	{
		auto Matches = [&](const FHkbTransition& T, bool bWildcard)
		{
			if (T.Flags & TransitionDisabled || EventName(R.Graph, T.Event) != Event || !Condition(T.Condition)) return false;
			if (bWildcard && T.ToState == N.States[S.State].Id && !(T.Flags & TransitionAllowSelfFromAny)) return false;
			// Only from one state of the state machine inside this one (sighted idle -> hip idle, sighted auto fire ->
			// hip auto fire: the same event out of the sighted state, each for its own nested state).
			if (!bWildcard && (T.Flags & TransitionFromNestedValid) && !NestedStateIs(R, N.States[S.State].Generator, T.FromNestedState)) return false;
			return N.States.ContainsByPredicate([&](const FHkbState& St) { return St.Id == T.ToState; });
		};
		const FHkbTransition* Fire = N.States[S.State].Transitions.FindByPredicate([&](const FHkbTransition& T) { return Matches(T, false); });
		if (!Fire) Fire = N.WildcardTransitions.FindByPredicate([&](const FHkbTransition& T) { return Matches(T, true); });
		if (Fire)
		{
			const FHkbTransition T = *Fire;
			const int32 To = N.States.IndexOfByPredicate([&](const FHkbState& St) { return St.Id == T.ToState; });
			const int32 Old = S.State;
			for (int32 e = 0; e < N.States[Old].ExitEvents.Num(); ++e) Raise(R.Graph, N.States[Old].ExitEvents[e], PayloadAt(N.States[Old].ExitPayloads, e));
			const int32 OldGenerator = N.States[Old].Generator, NewGenerator = N.States[To].Generator;
			// What the old state has running: whatever the new state shares carries on rather than starting over.
			TSet<uint64> Running;
			if (OldGenerator != NewGenerator && OldGenerator != INDEX_NONE) CollectActive({ R.Graph, OldGenerator }, Running);
			if (S.FromState != INDEX_NONE && S.FromState != To && N.States[S.FromState].Generator != NewGenerator)
			{
				DeactivateExcept({ R.Graph, N.States[S.FromState].Generator }, Running);
			}
			// No blend out of a state no pose has shown yet (entered this update, e.g. a graph's start state the
			// event that activated it leaves at once): blending from it would flash a pose that was never there.
			const bool bShown = S.StateSince != PoseSerial;
			// Cutting into a blend still going: the mix shown so far is dropped for the old state alone (a pop).
			if (bShown && S.FromState != INDEX_NONE && S.BlendLeft > 0.f && OldGenerator != NewGenerator) ++Discontinuities;
			const bool bBlend = bShown && T.BlendDuration > 0.f && OldGenerator != NewGenerator && OldGenerator != INDEX_NONE;
			S.FromState = bBlend ? Old : INDEX_NONE;
			S.BlendTime = S.BlendLeft = bBlend ? T.BlendDuration : 0.f;
			S.BlendCurve = T.BlendCurve;
			S.State = To;
			WriteSync(R);
			S.StateSince = PoseSerial;
			if (NewGenerator != INDEX_NONE)
			{
				{
					TGuardValue<const TSet<uint64>*> Keep(KeepRunning, &Running);
					Activate({ R.Graph, NewGenerator });
				}
				const FHkbNode& Target = Node({ R.Graph, NewGenerator });
				if (T.Flags & TransitionToNestedValid && Target.Type == EHkbNodeType::StateMachine)
				{
					FNodeState& Nested = State({ R.Graph, NewGenerator });
					const int32 NestedIndex = Target.States.IndexOfByPredicate([&](const FHkbState& St) { return St.Id == T.ToNestedState; });
					if (NestedIndex != INDEX_NONE && NestedIndex != Nested.State)
					{
						Nested.State = NestedIndex;
						WriteSync({ R.Graph, NewGenerator });
						if (Target.States[NestedIndex].Generator != INDEX_NONE) Activate({ R.Graph, Target.States[NestedIndex].Generator });
					}
				}
			}
			// Cut: the old state stops, but for what the new one took on.
			if (!bBlend && OldGenerator != NewGenerator && OldGenerator != INDEX_NONE)
			{
				TSet<uint64> Reached;
				if (NewGenerator != INDEX_NONE) CollectActive({ R.Graph, NewGenerator }, Reached);
				DeactivateExcept({ R.Graph, OldGenerator }, Reached);
			}
			for (int32 e = 0; e < N.States[To].EnterEvents.Num(); ++e) Raise(R.Graph, N.States[To].EnterEvents[e], PayloadAt(N.States[To].EnterPayloads, e));
			return true;
		}
		// Not ours: the current state's generator may want it.
		const int32 Generator = N.States[S.State].Generator;
		return Generator != INDEX_NONE && HandleEvent({ R.Graph, Generator }, Event);
	}
	if (N.Type == EHkbNodeType::Layers)
	{
		for (int32 i = 0; i < N.Children.Num() && i < S.LayerOn.Num(); ++i)
		{
			const FName On = EventName(R.Graph, N.Children[i].OnEvent), Off = EventName(R.Graph, N.Children[i].OffEvent);
			if (!On.IsNone() && On == Event && !S.LayerOn[i])
			{
				S.LayerOn[i] = true;
				if (S.LayerWeight[i] <= 0.f && N.Children[i].Generator != INDEX_NONE) Activate({ R.Graph, N.Children[i].Generator });
			}
			if (!Off.IsNone() && Off == Event) S.LayerOn[i] = false;
		}
	}
	if (N.Type == EHkbNodeType::ModifierGenerator && N.Modifier != INDEX_NONE) ModifierEvent({ R.Graph, N.Modifier }, Event);
	TArray<FRef> Children;
	Active(R, Children);
	if (N.Type == EHkbNodeType::StateMachine) return false;
	bool bHandled = false;
	for (const FRef C : Children) bHandled |= HandleEvent(C, Event);
	return bHandled;
}

void FCEBehaviorRuntime::Advance(FRef R, float Dt)
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(R);
	FNodeState& S = State(R);
	if (S.AdvancedAt == PoseSerial) return;
	S.AdvancedAt = PoseSerial;
	switch (N.Type)
	{
	case EHkbNodeType::Clip:
	{
		Duration(R);
		const float Length = S.Clip ? FMath::Max(0.f, S.Clip->Duration - N.CropStart - N.CropEnd) : 0.f;
		if (Length <= 0.f) return;
		if (N.Mode == 2)
		{
			const bool bBound = N.Bindings.ContainsByPredicate([](const FHkbBinding& B) { return B.MemberPath == TEXT("userControlledTimeFraction"); });
			// Nothing drives it but the game: a locomotion clip kept in step with the leader's (the body's) cycle.
			if (!bBound && SyncPhase >= 0.f && S.Clip && !S.Clip->IsAdditive())
			{
				S.Time = SyncedTime(Length, S.Time, Dt);
				return;
			}
			const float Fraction = Bound(R, N.Bindings, TEXT("userControlledTimeFraction"), 0.f);
			S.Time = FMath::Clamp(Fraction, 0.f, 1.f) * Length;
			return;
		}
		const float Speed = Bound(R, N.Bindings, TEXT("playbackSpeed"), N.PlaybackSpeed);
		const float Before = S.Time;
		float After = Before + Dt * Speed;
		const bool bLoop = N.Mode == 1 || N.Mode == 3;
		bool bWrapped = false;
		if (bLoop && SyncPhase >= 0.f && S.Clip && !S.Clip->IsAdditive() && IsLocomotionClip(S.Clip->Path))
		{
			// A walk or run cycle kept in step with the leader's legs (the first-person arms' with the body's): the game
			// syncs them, and at their own rate (the guns' 0.2) a stride takes seconds and the arms look frozen.
			After = SyncedTime(Length, Before, Dt);
			bWrapped = After < Before - Length * 0.5f;
		}
		else if (bLoop)
		{
			if (After >= Length) { After = FMath::Fmod(After, Length); bWrapped = true; }
			if (After < 0.f) After += Length;
		}
		else After = FMath::Clamp(After, 0.f, Length);
		// The first-person arms' block is a raise and a return in one clip (the graph leaves the block at its end):
		// while the player holds the block it stays raised, at the top of the swing.
		if (bHoldingBlock && !bLoop && S.Clip && IsHeldBlockClip(S.Clip->Path)) After = FMath::Min(After, FMath::Max(Before, HeldBlockAt));
		for (const FHkbClipTrigger& T : N.Triggers)
		{
			const float At = T.bRelativeToEnd ? Length + T.LocalTime : T.LocalTime;
			const bool bHit = bWrapped ? (At > Before || At <= After) : (At > Before && At <= After) || (Before == 0.f && At == 0.f && Dt > 0.f);
			if (bHit) Raise(R.Graph, T.Event, T.Payload);
		}
		// The animation's own annotations, raised by name (footsteps, "idleStop", sounds...).
		if (S.Clip && Dt * Speed > 0.f)
		{
			for (const TPair<float, FName>& A : S.Clip->Annotations)
			{
				const float At = A.Key - N.CropStart;
				const bool bHit = bWrapped ? (At > Before || At <= After) : (At > Before && At <= After) || (Before == 0.f && At <= 0.f);
				if (bHit) RaiseName(A.Value);
			}
		}
		S.Time = After;
		return;
	}
	case EHkbNodeType::StateMachine:
		if (N.States.IsValidIndex(S.State) && N.States[S.State].Generator != INDEX_NONE) Advance({ R.Graph, N.States[S.State].Generator }, Dt);
		if (N.States.IsValidIndex(S.FromState))
		{
			if (N.States[S.FromState].Generator != INDEX_NONE) Advance({ R.Graph, N.States[S.FromState].Generator }, Dt);
			S.BlendLeft -= Dt;
			if (S.BlendLeft <= 0.f)
			{
				if (N.States[S.FromState].Generator != INDEX_NONE)
				{
					// Blended out: it stops, but for what the state now showing shares with it.
					TSet<uint64> Reached;
					if (N.States.IsValidIndex(S.State) && N.States[S.State].Generator != INDEX_NONE) CollectActive({ R.Graph, N.States[S.State].Generator }, Reached);
					DeactivateExcept({ R.Graph, N.States[S.FromState].Generator }, Reached);
				}
				S.FromState = INDEX_NONE;
			}
		}
		return;
	case EHkbNodeType::Blender:
	{
		TArray<float> W;
		ChildWeights(R, W);
		// Children that start mattering start from the beginning.
		for (int32 i = 0; i < N.Children.Num(); ++i)
		{
			const FRef C{ R.Graph, N.Children[i].Generator };
			if (W[i] > 0.f && C.Node != INDEX_NONE && !State(C).bActive) Activate(C);
		}
		float Synced = 0.f;
		if (N.BlenderFlags & BlendSync) Synced = Duration(R);
		for (int32 i = 0; i < N.Children.Num(); ++i)
		{
			if (W[i] <= 0.f || N.Children[i].Generator == INDEX_NONE) continue;
			const FRef C{ R.Graph, N.Children[i].Generator };
			// Synced children keep the same phase: each runs at its length over the blend's weighted length.
			const float Own = Synced > 0.f ? Duration(C) : 0.f;
			Advance(C, Synced > 0.f && Own > 0.f ? Dt * Own / Synced : Dt);
		}
		return;
	}
	case EHkbNodeType::Selector:
	{
		const int32 Want = FMath::RoundToInt(Bound(R, N.Bindings, TEXT("selectedGeneratorIndex"), float(S.Selected)));
		if (Want != S.Selected && N.Children.IsValidIndex(Want))
		{
			S.Selected = Want;
			if (N.Children[Want].Generator != INDEX_NONE) Activate({ R.Graph, N.Children[Want].Generator });
		}
		break;
	}
	case EHkbNodeType::CyclicBlend:
		if (N.Child != INDEX_NONE)
		{
			FNodeState& Blender = State({ R.Graph, N.Child });
			Blender.bParameterOverride = true;
			Blender.Parameter = Bound(R, N.Bindings, TEXT("fBlendParameter"), N.BlendParameter);
		}
		break;
	case EHkbNodeType::Layers:
		for (int32 i = 0; i < S.LayerWeight.Num(); ++i)
		{
			const float Fade = S.LayerOn[i] ? N.Children[i].FadeIn : N.Children[i].FadeOut;
			const float Target = S.LayerOn[i] ? 1.f : 0.f;
			S.LayerWeight[i] = Fade > 0.f ? FMath::FInterpConstantTo(S.LayerWeight[i], Target, Dt, 1.f / Fade) : Target;
		}
		break;
	case EHkbNodeType::ModifierGenerator:
		if (N.Modifier != INDEX_NONE) AdvanceModifier({ R.Graph, N.Modifier }, Dt);
		break;
	default:
		break;
	}
	TArray<FRef> Children;
	Active(R, Children);
	for (const FRef C : Children) Advance(C, Dt);
}

bool FCEBehaviorRuntime::GetPlayingDynamicClip(TSharedPtr<const FCEAnimClip>& OutClip, float& OutTime) const
{
	for (const FGraph& G : Graphs)
	{
		for (TConstSetBitIterator<> It(G.DynamicClips); It; ++It)
		{
			const FNodeState& S = G.States[It.GetIndex()];
			if (S.bActive && S.Clip && S.Clip == DynamicAnimation)
			{
				OutClip = S.Clip;
				OutTime = S.Time;
				return true;
			}
		}
	}
	return false;
}

bool FCEBehaviorRuntime::SetDynamicClipTime(float Time)
{
	bool bSet = false;
	for (FGraph& G : Graphs)
	{
		for (TConstSetBitIterator<> It(G.DynamicClips); It; ++It)
		{
			FNodeState& S = G.States[It.GetIndex()];
			if (S.bActive && S.Clip && S.Clip == DynamicAnimation)
			{
				S.Time = FMath::Clamp(Time, 0.f, FMath::Max(S.Clip->Duration, 0.f));
				bSet = true;
			}
		}
	}
	return bSet;
}

namespace
{
	/** The clip a generator starts with (through wrappers, start states, first children); INDEX_NONE if none. */
	int32 FirstClipUnder(const FHavokBehaviorGraph& G, int32 At)
	{
		for (int32 Depth = 0; Depth < 32 && G.Nodes.IsValidIndex(At); ++Depth)
		{
			const FHkbNode& N = G.Nodes[At];
			switch (N.Type)
			{
			case EHkbNodeType::Clip: return At;
			case EHkbNodeType::StateMachine:
			{
				const FHkbState* Start = N.States.FindByPredicate([&](const FHkbState& St) { return St.Id == N.StartState; });
				if (!Start && N.States.Num()) Start = &N.States[0];
				At = Start ? Start->Generator : INDEX_NONE;
				break;
			}
			case EHkbNodeType::Blender:
			case EHkbNodeType::Selector:
			case EHkbNodeType::Layers:
				At = N.Children.Num() ? N.Children[0].Generator : INDEX_NONE;
				break;
			default:
				At = N.Child;
				break;
			}
		}
		return INDEX_NONE;
	}

	/** Each transition of the graph's state machines on an event (by name), with the state it goes to. */
	template <typename F>
	void ForEachTransitionTo(const FHavokBehaviorGraph& G, F&& Visit)
	{
		for (const FHkbNode& N : G.Nodes)
		{
			if (N.Type != EHkbNodeType::StateMachine) continue;
			auto Take = [&](const FHkbTransition& T)
			{
				if (!G.Events.IsValidIndex(T.Event)) return;
				const FHkbState* To = N.States.FindByPredicate([&](const FHkbState& St) { return St.Id == T.ToState; });
				if (To) Visit(FName(*G.Events[T.Event]), *To);
			};
			for (const FHkbState& S : N.States) for (const FHkbTransition& T : S.Transitions) Take(T);
			for (const FHkbTransition& T : N.WildcardTransitions) Take(T);
		}
	}
}

FString FCEBehaviorRuntime::EventClip(const FHavokBehaviorGraph& Graph, FName Event)
{
	FString Out;
	ForEachTransitionTo(Graph, [&](FName Name, const FHkbState& To)
	{
		if (!Out.IsEmpty() || Name != Event) return;
		const int32 Clip = FirstClipUnder(Graph, To.Generator);
		if (Clip != INDEX_NONE) Out = Graph.Nodes[Clip].Animation;
	});
	return Out;
}

FString FCEBehaviorRuntime::FindEventClip(FName Event) const
{
	for (const FGraph& G : Graphs)
	{
		if (!G.Data) continue;
		const FString Clip = EventClip(*G.Data, Event);
		if (!Clip.IsEmpty()) return Clip;
	}
	return FString();
}

namespace
{
	/** Whether node At's generators (every child, running or not, in its own graph) lead to node Target. */
	bool LeadsTo(const FHavokBehaviorGraph& G, int32 At, int32 Target, int32 Depth = 0)
	{
		if (At == Target) return true;
		if (!G.Nodes.IsValidIndex(At) || Depth > 64) return false;
		const FHkbNode& N = G.Nodes[At];
		if (N.Child != INDEX_NONE && LeadsTo(G, N.Child, Target, Depth + 1)) return true;
		for (const FHkbChild& C : N.Children) if (C.Generator != INDEX_NONE && LeadsTo(G, C.Generator, Target, Depth + 1)) return true;
		for (const FHkbState& St : N.States) if (St.Generator != INDEX_NONE && LeadsTo(G, St.Generator, Target, Depth + 1)) return true;
		return false;
	}
}

bool FCEBehaviorRuntime::EnterMachineFor(FName Event)
{
	if (WouldAnswer(Event)) return true;
	for (int32 g = 0; g < Graphs.Num(); ++g)
	{
		const TSharedPtr<const FHavokBehaviorGraph>& Data = Graphs[g].Data;
		if (!Data || !Graphs[g].States.IsValidIndex(Data->Root) || !Graphs[g].States[Data->Root].bActive) continue;
		// The machines taking the event.
		for (int32 m = 0; m < Data->Nodes.Num(); ++m)
		{
			const FHkbNode& M = Data->Nodes[m];
			if (M.Type != EHkbNodeType::StateMachine) continue;
			auto On = [&](const FHkbTransition& T) { return Data->Events.IsValidIndex(T.Event) && FName(*Data->Events[T.Event]) == Event; };
			bool bTakes = M.WildcardTransitions.ContainsByPredicate(On);
			for (const FHkbState& St : M.States) bTakes = bTakes || St.Transitions.ContainsByPredicate(On);
			if (!bTakes) continue;
			// Down from the running machines: each step into the state the machine is under, until it runs.
			for (int32 Step = 0; Step < 8 && !Graphs[g].States[m].bActive; ++Step)
			{
				bool bMoved = false;
				for (int32 a = 0; a < Data->Nodes.Num() && !bMoved; ++a)
				{
					const FHkbNode& A = Data->Nodes[a];
					const FNodeState& AS = Graphs[g].States[a];
					if (A.Type != EHkbNodeType::StateMachine || !AS.bActive || a == m || !A.States.IsValidIndex(AS.State)) continue;
					if (LeadsTo(*Data, A.States[AS.State].Generator, m)) continue; // already in the right state: further down
					for (int32 t = 0; t < A.States.Num(); ++t)
					{
						if (t == AS.State || !LeadsTo(*Data, A.States[t].Generator, m)) continue;
						SwitchState({ g, a }, t);
						bMoved = true;
						break;
					}
				}
				if (!bMoved) break;
			}
			if (WouldAnswer(Event)) return true;
		}
	}
	return false;
}

FString FCEBehaviorRuntime::PairedClipStem(const FString& Animation)
{
	FString Name = Animation;
	Name.ReplaceInline(TEXT("\\"), TEXT("/"));
	Name = FPaths::GetBaseFilename(Name).ToLower();
	int32 At;
	return Name.FindLastChar(TEXT('_'), At) && At > 0 ? Name.Left(At) : FString();
}

FName FCEBehaviorRuntime::FindPairedEvent(const FString& PartnerAnimation) const
{
	const FString Stem = PairedClipStem(PartnerAnimation);
	const FString Partner = FPaths::GetBaseFilename(PartnerAnimation.Replace(TEXT("\\"), TEXT("/")));
	if (Stem.IsEmpty()) return NAME_None;
	FName Found;
	for (const FGraph& G : Graphs)
	{
		if (!G.Data || !Found.IsNone()) continue;
		ForEachTransitionTo(*G.Data, [&](FName Name, const FHkbState& To)
		{
			if (!Found.IsNone() || !Name.ToString().StartsWith(TEXT("pa_"))) return;
			const int32 Clip = FirstClipUnder(*G.Data, To.Generator);
			if (Clip == INDEX_NONE) return;
			const FString& Animation = G.Data->Nodes[Clip].Animation;
			// Its own half, not the partner's (a graph with both roles of a kill move).
			if (PairedClipStem(Animation) == Stem && !FPaths::GetBaseFilename(Animation.Replace(TEXT("\\"), TEXT("/"))).Equals(Partner, ESearchCase::IgnoreCase)) Found = Name;
		});
	}
	return Found;
}

bool FCEBehaviorRuntime::IsForwardGaitClip(const FString& Animation)
{
	FString Name = Animation;
	Name.ReplaceInline(TEXT("\\"), TEXT("/"));
	Name = FPaths::GetBaseFilename(Name).ToLower();
	// Not a turn, start, stop, sidestep or backwards one (a dog's TrotFast is forward without saying so).
	for (const TCHAR* Not : { TEXT("back"), TEXT("left"), TEXT("right"), TEXT("turn"), TEXT("start"), TEXT("stop"), TEXT("strafe"), TEXT("pivot"), TEXT("_to") })
	{
		if (Name.Contains(Not)) return false;
	}
	for (const TCHAR* Gait : { TEXT("walk"), TEXT("trot"), TEXT("jog"), TEXT("run"), TEXT("sprint"), TEXT("gallop"), TEXT("canter") })
	{
		if (Name.Contains(Gait)) return true;
	}
	return false;
}

float FCEBehaviorRuntime::GaitSpeedOf(FRef R) const
{
	if (R.Node == INDEX_NONE) return 0.f;
	const uint64 Key = RefKey(R.Graph, R.Node);
	if (const float* Known = GaitSpeeds.Find(Key)) return *Known;
	float Speed = 0.f;
	// Down the way the generator starts: wrappers, a state machine's start state, to one clip (blends aren't one gait).
	FRef At = R;
	for (int32 Depth = 0; Depth < 16 && At.Node != INDEX_NONE; ++Depth)
	{
		const FHkbNode& N = Node(At);
		if (N.Type == EHkbNodeType::Clip)
		{
			if (IsForwardGaitClip(N.Animation))
			{
				const TSharedPtr<const FCEAnimClip> Clip = LoadClip(N.Animation);
				if (Clip && Clip->Speed > 1.f) Speed = Clip->Speed;
			}
			break;
		}
		if (N.Type == EHkbNodeType::StateMachine)
		{
			const FHkbState* Start = N.States.FindByPredicate([&](const FHkbState& St) { return St.Id == N.StartState; });
			if (!Start && N.States.Num()) Start = &N.States[0];
			At = { At.Graph, Start ? Start->Generator : INDEX_NONE };
		}
		else if (N.Type == EHkbNodeType::ModifierGenerator || N.Type == EHkbNodeType::Passthrough) At = { At.Graph, N.Child };
		else break;
	}
	GaitSpeeds.Add(Key, Speed);
	return Speed;
}

void FCEBehaviorRuntime::MatchGait(FRef R)
{
	const FHkbNode& N = Node(R);
	const FNodeState& S = State(R);
	const float Current = GaitSpeedOf({ R.Graph, N.States[S.State].Generator });
	if (Current <= 0.f) return; // not in a gait: standing, turning, attacking...
	auto Error = [this](float ClipSpeed) { return FMath::Abs(FMath::Loge(AutoGaitSpeed / ClipSpeed)); };
	// Another gait only once it fits clearly better (a sixth or so), so a speed between two doesn't flicker.
	float Best = Error(Current) - 0.15f;
	FName BestEvent;
	auto Consider = [&](const FHkbTransition& T)
	{
		if (T.Flags & TransitionDisabled || T.Event == INDEX_NONE || !Condition(T.Condition)) return;
		const int32 To = N.States.IndexOfByPredicate([&](const FHkbState& St) { return St.Id == T.ToState; });
		if (To == INDEX_NONE || To == S.State) return;
		const float Speed = GaitSpeedOf({ R.Graph, N.States[To].Generator });
		if (Speed <= 0.f) return;
		const float E = Error(Speed);
		if (E < Best)
		{
			Best = E;
			BestEvent = EventName(R.Graph, T.Event);
		}
	};
	for (const FHkbTransition& T : N.States[S.State].Transitions) Consider(T);
	for (const FHkbTransition& T : N.WildcardTransitions) Consider(T);
	if (!BestEvent.IsNone())
	{
		Queue.Add(BestEvent);
		return;
	}
	// Staying: the forward clips playing in this gait run at the speed travelled (their playback variables, which the
	// game's movement fills in; ones a caller sets are its own).
	TSet<uint64> Running;
	CollectActive({ R.Graph, N.States[S.State].Generator }, Running);
	for (const uint64 Key : Running)
	{
		const FRef C{ int32(Key >> 32), int32(uint32(Key)) };
		const FHkbNode& Clip = Node(C);
		const FNodeState& CS = State(C);
		if (Clip.Type != EHkbNodeType::Clip || !CS.Clip || CS.Clip->Speed <= 1.f || !IsForwardGaitClip(Clip.Animation)) continue;
		for (const FHkbBinding& B : Clip.Bindings)
		{
			if (B.bCharacterProperty || B.MemberPath != TEXT("playbackSpeed") || !Graphs[C.Graph].Variables.IsValidIndex(B.Variable)) continue;
			const FName Variable = Graphs[C.Graph].Variables[B.Variable];
			if (!Written.Contains(Variable)) Values.Add(Variable, FMath::Clamp(AutoGaitSpeed / CS.Clip->Speed, 0.5, 2.0));
		}
	}
}

void FCEBehaviorRuntime::MatchGaits()
{
	if (AutoGaitSpeed < 1.f || Graphs.Num() == 0) return;
	// Each active state machine settled in a gait (not still blending into one: the event that took it there stands).
	TArray<FRef> Open{ FRef{ 0, Graphs[0].Data->Root } };
	TSet<uint64> Seen;
	for (int32 Guard = 0; Open.Num() && Guard < 4096; ++Guard)
	{
		const FRef R = Open.Pop();
		if (R.Node == INDEX_NONE || !State(R).bActive) continue;
		bool bSeen = false;
		Seen.Add(RefKey(R.Graph, R.Node), &bSeen);
		if (bSeen) continue;
		const FHkbNode& N = Node(R);
		const FNodeState& S = State(R);
		if (N.Type == EHkbNodeType::StateMachine && N.States.IsValidIndex(S.State) && S.FromState == INDEX_NONE) MatchGait(R);
		TArray<FRef> Children;
		Active(R, Children);
		Open.Append(Children);
	}
}

void FCEBehaviorRuntime::Update(float DeltaSeconds)
{
	if (Graphs.Num() == 0) return;
	const FRef Root{ 0, Graphs[0].Data->Root };
	MatchGaits();
	for (int32 Handled = 0; Queue.Num() && Handled < MaxEventsPerUpdate; ++Handled)
	{
		const FName Event = Queue[0];
		Queue.RemoveAt(0);
		HandleEvent(Root, Event);
	}
	if (Queue.Num() >= MaxEventsPerUpdate) Queue.Reset(); // a loop of events raising events
	Advance(Root, DeltaSeconds);
	if (SwapBlendLeft > 0.f)
	{
		SwapBlendLeft = FMath::Max(0.f, SwapBlendLeft - DeltaSeconds);
		if (SwapBlendLeft <= 0.f) PreviousSwapGraph = INDEX_NONE;
	}
	++PoseSerial; // what's active now is what the next pose shows
}

int32 FCEBehaviorRuntime::Build(FRef R, FCEBehaviorPose& Out) const
{
	static thread_local int32 Depth = 0;
	auto RefPose = [&] { Out.Nodes.AddDefaulted(); return Out.Nodes.Num() - 1; };
	if (Depth > MaxGraphDepth) return RefPose();
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(R);
	const FNodeState& S = State(R);
	using EKind = FCEBehaviorPose::EKind;
	auto Combine = [&](EKind Kind, const TArray<TTuple<FRef, float, const TArray<float>*>>& Parts)
	{
		if (Parts.Num() == 1 && Kind == EKind::Blend) return Build(Parts[0].Get<0>(), Out);
		TArray<FCEBehaviorPose::FInput> Inputs;
		for (const TTuple<FRef, float, const TArray<float>*>& P : Parts)
		{
			FCEBehaviorPose::FInput& In = Inputs.AddDefaulted_GetRef();
			In.Node = Build(P.Get<0>(), Out);
			In.Weight = P.Get<1>();
			if (P.Get<2>() && P.Get<2>()->Num()) In.BoneWeights = Out.BoneWeights.Add(*P.Get<2>());
		}
		FCEBehaviorPose::FNode& Node = Out.Nodes.AddDefaulted_GetRef();
		Node.Kind = Kind;
		Node.FirstInput = Out.Inputs.Num();
		Node.NumInputs = Inputs.Num();
		Out.Inputs.Append(Inputs);
		return Out.Nodes.Num() - 1;
	};
	switch (N.Type)
	{
	case EHkbNodeType::Clip:
	{
		if (!S.Clip) return RefPose();
		FCEBehaviorPose::FNode& Node = Out.Nodes.AddDefaulted_GetRef();
		Node.Kind = EKind::Clip;
		Node.Clip = S.Clip;
		Node.Time = S.Time + N.CropStart;
		return Out.Nodes.Num() - 1;
	}
	case EHkbNodeType::StateMachine:
	{
		if (!N.States.IsValidIndex(S.State) || N.States[S.State].Generator == INDEX_NONE) return RefPose();
		const FRef Current{ R.Graph, N.States[S.State].Generator };
		if (!N.States.IsValidIndex(S.FromState) || N.States[S.FromState].Generator == INDEX_NONE || S.BlendTime <= 0.f) return Build(Current, Out);
		// Havok's blend curves over the transition's progress (smooth, the default, eases in and out).
		const float T = 1.f - FMath::Clamp(S.BlendLeft / S.BlendTime, 0.f, 1.f);
		const float In = S.BlendCurve == 1 ? T : S.BlendCurve == 2 ? 1.f - FMath::Square(1.f - T) : S.BlendCurve == 3 ? T * T : T * T * (3.f - 2.f * T);
		const float Old = 1.f - In;
		return Combine(EKind::Blend, { { Current, 1.f - Old, nullptr }, { FRef{ R.Graph, N.States[S.FromState].Generator }, Old, nullptr } });
	}
	case EHkbNodeType::Blender:
	{
		TArray<float> W;
		ChildWeights(R, W);
		TArray<TTuple<FRef, float, const TArray<float>*>> Parts;
		for (int32 i = 0; i < N.Children.Num(); ++i)
		{
			if (W[i] > 0.f && N.Children[i].Generator != INDEX_NONE) Parts.Emplace(FRef{ R.Graph, N.Children[i].Generator }, W[i], ChildBoneWeights(R, N.Children[i]));
		}
		return Parts.Num() ? Combine(EKind::Blend, Parts) : RefPose();
	}
	case EHkbNodeType::Layers:
	{
		TArray<TTuple<FRef, float, const TArray<float>*>> Parts;
		for (int32 i = 0; i < N.Children.Num(); ++i)
		{
			const float Weight = S.LayerWeight.IsValidIndex(i) ? S.LayerWeight[i] : 0.f;
			if (Weight > 0.f && N.Children[i].Generator != INDEX_NONE) Parts.Emplace(FRef{ R.Graph, N.Children[i].Generator }, Weight, ChildBoneWeights(R, N.Children[i]));
		}
		return Parts.Num() ? Combine(EKind::Layers, Parts) : RefPose();
	}
	case EHkbNodeType::BoneSwitch:
	{
		TArray<TTuple<FRef, float, const TArray<float>*>> Parts;
		if (N.Child != INDEX_NONE) Parts.Emplace(FRef{ R.Graph, N.Child }, 1.f, nullptr);
		for (const FHkbChild& C : N.Children) if (C.Generator != INDEX_NONE) Parts.Emplace(FRef{ R.Graph, C.Generator }, 1.f, ChildBoneWeights(R, C));
		return Parts.Num() ? Combine(EKind::Layers, Parts) : RefPose();
	}
	case EHkbNodeType::Passthrough:
		if (N.Class == TEXT("BSiStateTaggingGenerator") && N.StatePriority > Out.TaggedPriority)
		{
			Out.TaggedPriority = N.StatePriority;
			Out.TaggedState = FMath::RoundToInt(Bound(R, N.Bindings, TEXT("iStateToSetAs"), float(N.StateToSetAs)));
		}
		if (N.Child == INDEX_NONE && N.Class == TEXT("BSBehaviorGraphSwapGenerator"))
		{
			if (!Graphs.IsValidIndex(SwapGraph)) return RefPose();
			const FRef Current{ SwapGraph, Graphs[SwapGraph].Data->Root };
			if (!Graphs.IsValidIndex(PreviousSwapGraph) || SwapBlendLeft <= 0.f || SwapBlendTime <= 0.f) return Build(Current, Out);
			const float Linear = FMath::Clamp(SwapBlendLeft / SwapBlendTime, 0.f, 1.f);
			const float Old = Linear * Linear * (3.f - 2.f * Linear); // eased
			return Combine(EKind::Blend, { { Current, 1.f - Old, nullptr }, { FRef{ PreviousSwapGraph, Graphs[PreviousSwapGraph].Data->Root }, Old, nullptr } });
		}
		return N.Child != INDEX_NONE ? Build({ R.Graph, N.Child }, Out) : RefPose();
	case EHkbNodeType::ReferencePose:
	case EHkbNodeType::Unsupported:
	case EHkbNodeType::Modifier:
		return RefPose();
	default:
	{
		TArray<FRef> Children;
		Active(R, Children);
		return Children.Num() ? Build(Children[0], Out) : RefPose();
	}
	}
}

FString FCEBehaviorRuntime::DescribeTree() const
{
	FString Out;
	if (Graphs.Num() == 0) return Out;
	TFunction<void(FRef, int32)> Visit = [&](FRef R, int32 Depth)
	{
		if (Depth > 40) return;
		const FHkbNode& N = Node(R);
		const FNodeState& S = State(R);
		FString Line = FString::Printf(TEXT("\n%s%s '%s'"), *FString::ChrN(Depth * 2, TEXT(' ')), *N.Class, *N.Name);
		if (N.Type == EHkbNodeType::Clip) Line += FString::Printf(TEXT(" %s mode %d at %.2f/%.2f%s"), *FPaths::GetBaseFilename(N.Animation), N.Mode, S.Time, S.Clip ? S.Clip->Duration : 0.f,
			S.Clip && S.Clip->IsAdditive() ? TEXT(" (additive)") : TEXT(""));
		if (N.Type == EHkbNodeType::Blender)
		{
			TArray<float> W;
			ChildWeights(R, W);
			Line += FString::Printf(TEXT(" flags %d weights"), N.BlenderFlags);
			for (int32 i = 0; i < W.Num(); ++i) Line += FString::Printf(TEXT(" %.2f%s"), W[i], N.Children.IsValidIndex(i) && N.Children[i].BoneWeights.Num() ? TEXT("(bw)") : TEXT(""));
			if (N.BlenderFlags & BlendParametric)
			{
				Line += TEXT(" at");
				for (const auto& C : N.Children) Line += FString::Printf(TEXT(" %.2f"), C.Weight);
			}
		}
		if (N.Type == EHkbNodeType::Layers)
		{
			Line += TEXT(" layers");
			for (int32 i = 0; i < N.Children.Num(); ++i) Line += FString::Printf(TEXT(" %.2f%s"), S.LayerWeight.IsValidIndex(i) ? S.LayerWeight[i] : -1.f, N.Children[i].BoneWeights.Num() ? TEXT("(bw)") : TEXT(""));
		}
		for (const FHkbBinding& B : N.Bindings)
		{
			if (B.bCharacterProperty || !Graphs[R.Graph].Variables.IsValidIndex(B.Variable)) continue;
			const FName Var = Graphs[R.Graph].Variables[B.Variable];
			const double* V = Values.Find(Var);
			Line += FString::Printf(TEXT(" {%s=%s %.2f}"), *B.MemberPath, *Var.ToString(), V ? *V : 0.0);
		}
		for (int32 c = 0; c < N.Children.Num(); ++c)
		{
			for (const FHkbBinding& B : N.Children[c].Bindings)
			{
				if (B.bCharacterProperty || !Graphs[R.Graph].Variables.IsValidIndex(B.Variable)) continue;
				const FName Var = Graphs[R.Graph].Variables[B.Variable];
				const double* V = Values.Find(Var);
				Line += FString::Printf(TEXT(" {child %d %s=%s %.2f}"), c, *B.MemberPath, *Var.ToString(), V ? *V : 0.0);
			}
		}
		if (N.Type == EHkbNodeType::StateMachine && N.States.IsValidIndex(S.State)) Line += TEXT(" -> ") + N.States[S.State].Name;
		if (N.Type == EHkbNodeType::StateMachine && (N.SyncVariable != INDEX_NONE || N.StartStateMode))
		{
			Line += FString::Printf(TEXT(" (start mode %d, sync %s, start %d)"), N.StartStateMode,
				Graphs[R.Graph].Variables.IsValidIndex(N.SyncVariable) ? *Graphs[R.Graph].Variables[N.SyncVariable].ToString() : *FString::FromInt(N.SyncVariable), N.StartState);
		}
		Out += Line;
		TArray<FRef> Children;
		Active(R, Children);
		for (const FRef C : Children) Visit(C, Depth + 1);
	};
	Visit({ 0, Graphs[0].Data->Root }, 0);
	// What the graphs read that nothing sets (they keep their start values).
	TSet<FName> Unset;
	for (const FGraph& G : Graphs) for (const FName& V : G.Variables) if (!Written.Contains(V)) Unset.Add(V);
	TArray<FName> List = Unset.Array();
	List.Sort(FNameLexicalLess());
	Out += TEXT("\nNever set:");
	for (const FName& V : List) Out += TEXT(" ") + V.ToString();
	return Out;
}

void FCEBehaviorRuntime::BuildPose(FCEBehaviorPose& Out) const
{
	Out = FCEBehaviorPose();
	if (Graphs.Num() == 0) return;
	Out.Root = Build({ 0, Graphs[0].Data->Root }, Out);
}

void FCEBehaviorRuntime::Describe(FRef R, FString& Out) const
{
	static thread_local int32 Depth = 0;
	if (Depth > MaxGraphDepth) return;
	TGuardValue<int32> Guard(Depth, Depth + 1);
	const FHkbNode& N = Node(R);
	const FNodeState& S = State(R);
	if (N.Type == EHkbNodeType::StateMachine && N.States.IsValidIndex(S.State))
	{
		Out += FString::Printf(TEXT("%s%s/%s"), Out.IsEmpty() ? TEXT("") : TEXT(" > "), *N.Name, *N.States[S.State].Name);
	}
	else if (N.Type == EHkbNodeType::Clip)
	{
		// The rate, and the variable it's bound to (when there is one) for when it isn't what was meant.
		FString RateVariable;
		for (const FHkbBinding& B : N.Bindings)
		{
			if (!B.bCharacterProperty && B.MemberPath == TEXT("playbackSpeed") && Graphs[R.Graph].Variables.IsValidIndex(B.Variable)) RateVariable = TEXT(" ") + Graphs[R.Graph].Variables[B.Variable].ToString();
			else if (N.PlaybackSpeed == 0.f) RateVariable += FString::Printf(TEXT(" %s%s=%d"), B.bCharacterProperty ? TEXT("prop:") : TEXT(""), *B.MemberPath, B.Variable);
		}
		if (N.PlaybackSpeed == 0.f) RateVariable += FString::Printf(TEXT(" mode %d flags %d"), N.Mode, N.ClipFlags);
		Out += FString::Printf(TEXT(" [%s %.2f/%.2f x%.2f%s]"), *FPaths::GetBaseFilename(S.Clip ? S.Clip->Path : N.Animation), S.Time, S.Clip ? S.Clip->Duration : 0.f,
			Bound(R, N.Bindings, TEXT("playbackSpeed"), N.PlaybackSpeed), *RateVariable);
		return;
	}
	TArray<FRef> Children;
	Active(R, Children);
	if (N.Type == EHkbNodeType::StateMachine && Children.Num() > 1) Children.SetNum(1); // not the state blending out
	for (const FRef C : Children) Describe(C, Out);
}

bool FCEBehaviorRuntime::WouldAnswer(FName Event) const
{
	TArray<FRef> Open;
	if (Graphs.Num()) Open.Add(FRef{ 0, Graphs[0].Data->Root });
	for (int32 Guard = 0; Open.Num() && Guard < 4096; ++Guard)
	{
		const FRef R = Open.Pop();
		if (R.Node == INDEX_NONE) continue;
		const FHkbNode& N = Node(R);
		const FNodeState& S = State(R);
		if (N.Type == EHkbNodeType::StateMachine && N.States.IsValidIndex(S.State))
		{
			// As HandleEvent takes them.
			auto Matches = [&](const FHkbTransition& T, bool bWildcard)
			{
				if (T.Flags & TransitionDisabled || EventName(R.Graph, T.Event) != Event || !Condition(T.Condition)) return false;
				if (bWildcard && T.ToState == N.States[S.State].Id && !(T.Flags & TransitionAllowSelfFromAny)) return false;
				if (!bWildcard && (T.Flags & TransitionFromNestedValid) && !NestedStateIs(R, N.States[S.State].Generator, T.FromNestedState)) return false;
				return N.States.ContainsByPredicate([&](const FHkbState& St) { return St.Id == T.ToState; });
			};
			if (N.States[S.State].Transitions.ContainsByPredicate([&](const FHkbTransition& T) { return Matches(T, false); })) return true;
			if (N.WildcardTransitions.ContainsByPredicate([&](const FHkbTransition& T) { return Matches(T, true); })) return true;
		}
		TArray<FRef> Children;
		Active(R, Children);
		Open.Append(Children);
	}
	return false;
}

FString FCEBehaviorRuntime::DescribeTransitions() const
{
	// Each active state machine on the main path: its state's ways out and its wildcards (event, condition, target).
	FString Out;
	FRef R = Graphs.Num() ? FRef{ 0, Graphs[0].Data->Root } : FRef{ 0, INDEX_NONE };
	for (int32 Guard = 0; R.Node != INDEX_NONE && Guard < 64; ++Guard)
	{
		const FHkbNode& N = Node(R);
		const FNodeState& S = State(R);
		if (N.Type == EHkbNodeType::StateMachine && N.States.IsValidIndex(S.State))
		{
			auto Name = [&](int32 Id) { const FHkbState* St = N.States.FindByPredicate([Id](const FHkbState& X) { return X.Id == Id; }); return St ? St->Name : FString(TEXT("?")); };
			Out += FString::Printf(TEXT("\n  %s/%s:"), *N.Name, *N.States[S.State].Name);
			for (const FHkbTransition& T : N.States[S.State].Transitions)
				Out += FString::Printf(TEXT(" [%s -> %s%s%s%s%s]"), *EventName(R.Graph, T.Event).ToString(), *Name(T.ToState), T.Condition.IsEmpty() ? TEXT("") : TEXT(" if "), *T.Condition,
					(T.Flags & TransitionFromNestedValid) ? *FString::Printf(TEXT(" from nested %d"), T.FromNestedState) : TEXT(""), T.BlendDuration > 0.f ? *FString::Printf(TEXT(" blend %.2f"), T.BlendDuration) : TEXT(""));
			Out += TEXT(" | any:");
			for (const FHkbTransition& T : N.WildcardTransitions)
				Out += FString::Printf(TEXT(" [%s -> %s%s%s%s%s]"), *EventName(R.Graph, T.Event).ToString(), *Name(T.ToState), T.Condition.IsEmpty() ? TEXT("") : TEXT(" if "), *T.Condition,
					(T.Flags & TransitionFromNestedValid) ? *FString::Printf(TEXT(" from nested %d"), T.FromNestedState) : TEXT(""), T.BlendDuration > 0.f ? *FString::Printf(TEXT(" blend %.2f"), T.BlendDuration) : TEXT(""));
		}
		TArray<FRef> Children;
		Active(R, Children);
		R = Children.Num() ? Children[0] : FRef{ 0, INDEX_NONE };
	}
	return Out;
}

FString FCEBehaviorRuntime::DescribeEventUses(FName Event) const
{
	FString Out;
	for (int32 g = 0; g < Graphs.Num(); ++g)
	{
		if (!Graphs[g].Data) continue;
		for (const FHkbNode& N : Graphs[g].Data->Nodes)
		{
			if (N.Type != EHkbNodeType::StateMachine) continue;
			auto Name = [&](int32 Id) { const FHkbState* St = N.States.FindByPredicate([Id](const FHkbState& X) { return X.Id == Id; }); return St ? St->Name : FString(TEXT("?")); };
			auto Add = [&](const FString& From, const FHkbTransition& T)
			{
				if (EventName(g, T.Event) != Event) return;
				Out += FString::Printf(TEXT("\n  [%s] %s/%s -> %s%s%s"), *FPaths::GetBaseFilename(Graphs[g].Path), *N.Name, *From, *Name(T.ToState),
					T.Condition.IsEmpty() ? TEXT("") : TEXT(" if "), *T.Condition);
			};
			for (const FHkbState& St : N.States) for (const FHkbTransition& T : St.Transitions) Add(St.Name, T);
			for (const FHkbTransition& T : N.WildcardTransitions) Add(TEXT("*"), T);
		}
	}
	return Out;
}

FString FCEBehaviorRuntime::GetActiveAnimation() const
{
	if (Graphs.Num() == 0) return FString();
	FRef R{ 0, Graphs[0].Data->Root };
	for (int32 Depth = 0; Depth <= MaxGraphDepth; ++Depth)
	{
		const FHkbNode& N = Node(R);
		if (N.Type == EHkbNodeType::Clip) return N.Animation;
		TArray<FRef> Children;
		Active(R, Children);
		if (Children.Num() == 0) return FString();
		R = Children[0]; // a state machine's current state first (not the one blending out)
	}
	return FString();
}

FString FCEBehaviorRuntime::DescribeActive() const
{
	FString Out;
	if (Graphs.Num()) Describe({ 0, Graphs[0].Data->Root }, Out);
	return Out;
}

bool FCEBehaviorRuntime::FindStateNamed(const FString& StateName, FRef& OutMachine, int32& OutState) const
{
	if (Graphs.Num() == 0) return false;
	const TArray<FHkbNode>& Nodes = Graphs[0].Data->Nodes;
	for (int32 n = 0; n < Nodes.Num(); ++n)
	{
		if (Nodes[n].Type != EHkbNodeType::StateMachine) continue;
		const int32 Index = Nodes[n].States.IndexOfByPredicate([&](const FHkbState& St) { return St.Name.Equals(StateName, ESearchCase::IgnoreCase); });
		if (Index == INDEX_NONE) continue;
		OutMachine = { 0, n };
		OutState = Index;
		return true;
	}
	return false;
}

void FCEBehaviorRuntime::WriteSync(FRef R)
{
	const FHkbNode& N = Node(R);
	const FNodeState& S = State(R);
	if (!Graphs[R.Graph].Variables.IsValidIndex(N.SyncVariable) || !N.States.IsValidIndex(S.State)) return;
	Values.Add(Graphs[R.Graph].Variables[N.SyncVariable], double(N.States[S.State].Id));
}

void FCEBehaviorRuntime::SwitchState(FRef R, int32 To)
{
	const FHkbNode& N = Node(R);
	FNodeState& S = State(R);
	if (!N.States.IsValidIndex(To)) return;
	if (S.FromState != INDEX_NONE && N.States.IsValidIndex(S.FromState) && N.States[S.FromState].Generator != INDEX_NONE) Deactivate({ R.Graph, N.States[S.FromState].Generator });
	S.FromState = INDEX_NONE;
	S.BlendLeft = 0.f;
	if (N.States.IsValidIndex(S.State))
	{
		const FHkbState& Old = N.States[S.State];
		for (int32 e = 0; e < Old.ExitEvents.Num(); ++e) Raise(R.Graph, Old.ExitEvents[e], PayloadAt(Old.ExitPayloads, e));
		if (Old.Generator != INDEX_NONE) Deactivate({ R.Graph, Old.Generator });
	}
	S.State = To;
	WriteSync(R);
	S.StateSince = PoseSerial;
	const FHkbState& New = N.States[To];
	if (New.Generator != INDEX_NONE) Activate({ R.Graph, New.Generator });
	for (int32 e = 0; e < New.EnterEvents.Num(); ++e) Raise(R.Graph, New.EnterEvents[e], PayloadAt(New.EnterPayloads, e));
}

bool FCEBehaviorRuntime::ForceState(const FString& StateName)
{
	FRef Machine{ 0, 0 };
	int32 To = INDEX_NONE;
	if (!FindStateNamed(StateName, Machine, To) || !State(Machine).bActive) return false;
	SwitchState(Machine, To);
	return true;
}

bool FCEBehaviorRuntime::ForceStartStateOf(const FString& StateName)
{
	FRef Machine{ 0, 0 };
	int32 Named = INDEX_NONE;
	if (!FindStateNamed(StateName, Machine, Named) || !State(Machine).bActive) return false;
	const FHkbNode& N = Node(Machine);
	int32 Start = N.States.IndexOfByPredicate([&](const FHkbState& St) { return St.Id == N.StartState; });
	if (Start == INDEX_NONE) Start = 0;
	if (State(Machine).State != Start) SwitchState(Machine, Start);
	return true;
}

TArray<FString> FCEBehaviorRuntime::PoseMatchClipsUnder(const FString& StateName) const
{
	TArray<FString> Out;
	FRef Machine{ 0, 0 };
	int32 Index = INDEX_NONE;
	if (!FindStateNamed(StateName, Machine, Index)) return Out;
	// Every generator under the state (whatever is active), into the pose matchers' clips.
	TSet<int32> Seen;
	TArray<int32> Open{ Node(Machine).States[Index].Generator };
	while (Open.Num())
	{
		const int32 At = Open.Pop();
		if (At == INDEX_NONE || Seen.Contains(At)) continue;
		Seen.Add(At);
		const FHkbNode& N = Node({ 0, At });
		if (N.Child != INDEX_NONE) Open.Add(N.Child);
		for (const FHkbState& St : N.States) Open.Add(St.Generator);
		for (const FHkbChild& C : N.Children)
		{
			Open.Add(C.Generator);
			if (!N.bPoseMatching || C.Generator == INDEX_NONE) continue;
			const FHkbNode& Clip = Node({ 0, C.Generator });
			if (Clip.Type == EHkbNodeType::Clip && !Clip.Animation.IsEmpty()) Out.AddUnique(Clip.Animation);
		}
	}
	// The state's pose matchers also pick death poses (a body going limp for good): getting up, only the get-ups.
	TArray<FString> GetUps = Out.FilterByPredicate([](const FString& A) { return A.Contains(TEXT("GetUp")) || A.Contains(TEXT("Get_Up")); });
	return GetUps.Num() ? GetUps : Out;
}

float FCEBehaviorRuntime::SyncedTime(float Length, float Before, float Dt) const
{
	const float Phase = FMath::Clamp(SyncPhase, 0.f, 1.f);
	if (SyncLeaderDuration <= 0.f || Length <= 0.f) return Phase * Length;
	// How many of the leader's cycles the clip holds (at least one).
	const int32 Cycles = FMath::Clamp(FMath::RoundToInt(Length / SyncLeaderDuration), 1, 16);
	// The cycle nearest where the clip is (it moves on a little each frame, so this follows on round the clip).
	const float At = Length > 0.f ? FMath::Clamp(Before / Length, 0.f, 1.f) : 0.f;
	float Best = Phase / Cycles, BestDist = 2.f;
	for (int32 k = 0; k < Cycles; ++k)
	{
		const float Candidate = (k + Phase) / Cycles;
		float D = FMath::Abs(Candidate - At);
		D = FMath::Min(D, 1.f - D);
		if (D < BestDist) { BestDist = D; Best = Candidate; }
	}
	// Played on at the pace that keeps step, the gap to that place eased out: never a jump (the leader changing
	// clips, walk to run, changes how many of its cycles the clip holds and so where in the clip that is).
	const float Rate = Length / (Cycles * SyncLeaderDuration);
	const float Expected = Before + Dt * Rate;
	float Gap = Best * Length - Expected;
	Gap -= Length * FMath::RoundToFloat(Gap / Length);
	float After = Expected + Gap * FMath::Min(1.f, Dt / 0.25f);
	After -= Length * FMath::FloorToFloat(After / Length);
	return After;
}
