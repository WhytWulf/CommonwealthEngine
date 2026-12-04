// SPDX-License-Identifier: MIT
// Havok Behavior 2014 packfiles (64-bit). Member order follows the hkb class reflection names (the node classes'
// public member lists); offsets were worked out from the game's own files and are checked by the real-data tests.
#include "CEData/HavokBehavior.h"
#include "HavokPackfile.h"

using CEData::Havok::FPackfile;

namespace
{
	// hkbBindable: variable binding set.
	constexpr int32 BindableBindings = 16;
	// hkbVariableBindingSet: bindings (40 bytes: member path, ..., variable index @28, binding type @33).
	constexpr int32 BindingSetBindings = 16, BindingSize = 40, BindingVariable = 28, BindingType = 33;
	// hkbNode.
	constexpr int32 NodeName = 56;
	// hkbBehaviorGraph.
	constexpr int32 GraphRoot = 192, GraphData = 200;
	// hkbBehaviorGraphData / hkbBehaviorGraphStringData / hkbVariableValueSet.
	// hkbVariableInfo: role (int16), role flags (int16), type (int8), 6 bytes.
	constexpr int32 VariableInfoSize = 6;
	constexpr int32 DataVariableInfos = 32, DataInitialValues = 96, DataStrings = 104;
	constexpr int32 StringsEvents = 16, StringsVariables = 48, StringsCharacterProperties = 64;
	constexpr int32 ValueSetWords = 16, ValueSetVariants = 48;
	// hkbStateMachine.
	constexpr int32 MachineStartState = 168, MachineSyncVariable = 188, MachineStartStateMode = 198, MachineSelfTransitionMode = 199, MachineStates = 208, MachineWildcards = 224;
	// hkbStateMachineStateInfo.
	constexpr int32 StateEnterEvents = 64, StateExitEvents = 72, StateTransitions = 80, StateGenerator = 88, StateName = 96;
	constexpr int32 StateId = 104, StateProbability = 108, StateEnable = 112;
	// hkbStateMachineTransitionInfoArray (72-byte entries) and hkbStateMachineEventPropertyArray (16-byte entries).
	constexpr int32 TransitionsArray = 16, TransitionSize = 72, EventsArray = 16, EventPropertySize = 16;
	// hkbBlendingTransitionEffect.
	constexpr int32 EffectDuration = 168, EffectFlags = 176;
	// hkbClipGenerator.
	constexpr int32 ClipAnimation = 144, ClipTriggers = 152, ClipCropStart = 164, ClipCropEnd = 168, ClipStartTime = 172;
	constexpr int32 ClipPlaybackSpeed = 176, ClipEnforcedDuration = 180, ClipMode = 190, ClipFlags = 191;
	// hkbClipTriggerArray (32-byte entries).
	constexpr int32 TriggersArray = 16, TriggerSize = 32;
	// hkbBlenderGenerator and its children.
	constexpr int32 BlenderParameter = 140, BlenderMinCyclic = 144, BlenderMaxCyclic = 148, BlenderFlags = 154;
	constexpr int32 BlenderSubtractLast = 156, BlenderChildren = 160;
	constexpr int32 ChildGenerator = 48, ChildBoneWeights = 56, ChildWeight = 64;
	// hkbBoneWeightArray.
	constexpr int32 BoneWeightsArray = 48;
	// hkbManualSelectorGenerator.
	constexpr int32 SelectorGenerators = 136, SelectorIndex = 152;
	// hkbModifierGenerator.
	constexpr int32 ModifierGeneratorModifier = 136, ModifierGeneratorChild = 144;
	// Modifiers' own fields (after hkbModifier's): lists, event-driven wrappers, BSEventOnDeactivateModifier.
	constexpr int32 ModifierListModifiers = 88;
	constexpr int32 EventDrivenModifier = 88, EventDrivenActivate = 96, EventDrivenDeactivate = 100, EventDrivenByDefault = 104;
	constexpr int32 OnDeactivateEvent = 88;
	// hkbTimerModifier: alarm time (seconds) and the event it raises (an hkbEventProperty: id, payload).
	constexpr int32 TimerAlarmTime = 88, TimerAlarmEvent = 96;
	// BSLookAtModifier: its bone and eye bone arrays (96-byte BSLookAtModifierBoneData: index @0, forward axis @16,
	// enabled @48, limit, left, right, up, down @52.., on and off gains @72, 76).
	constexpr int32 LookAtBones = 624, LookAtEyeBones = 640, LookAtBoneSize = 96;
	// hkbVariableValueSet's quad variants (vector variables' values).
	constexpr int32 ValueSetQuads = 32;
	// hkbBehaviorReferenceGenerator.
	constexpr int32 ReferenceName = 136;
	// BGSGamebryoSequenceGenerator: the model's NIF sequence it plays.
	constexpr int32 GamebryoSequence = 136;
	// Bethesda's generators keep their wrapped generator at 144.
	constexpr int32 BSChild = 144;
	// BSCyclicBlendTransitionGenerator.
	constexpr int32 CyclicFreezeEvent = 152, CyclicCrossBlendEvent = 168, CyclicBlendParameter = 216, CyclicDuration = 220;
	// hkbLayerGenerator / hkbLayer.
	constexpr int32 LayerGeneratorLayers = 136, LayerFadeIn = 72, LayerFadeOut = 76, LayerOnEvent = 80, LayerOffEvent = 84;
	constexpr int32 LayerOnByDefault = 88;
	// BSBoneSwitchGenerator / BSBoneSwitchGeneratorBoneData.
	constexpr int32 BoneSwitchChildren = 152;
	// hkbExpressionCondition / hkbStringCondition.
	constexpr int32 ConditionText = 16;
	// hkbCharacterData / hkbCharacterStringData.
	constexpr int32 CharacterStrings = 176, CharacterPropertyNames = 80, CharacterName = 160, CharacterRig = 168;
	constexpr int32 CharacterBehavior = 184, CharacterPropertyInfos = 112, CharacterPropertyValues = 144;
	// hkbProjectData / hkbProjectStringData.
	constexpr int32 ProjectStrings = 32, ProjectCharacters = 48;

	struct FBehaviorReader
	{
		const FPackfile& P;
		FHavokBehaviorGraph& G;
		TMap<int32, int32> NodeOf;
		TArray<int32> Pending;
		FString Error;

		TArray<int32> PointerArray(int32 Field) const
		{
			TArray<int32> Out;
			int32 Num = 0;
			const int32 At = P.ArrayData(Field, Num, 1 << 16);
			for (int32 i = 0; At != INDEX_NONE && i < Num; ++i) Out.Add(P.Pointer(At + i * 8));
			return Out;
		}
		TArray<FString> Strings(int32 Field) const
		{
			TArray<FString> Out;
			int32 Num = 0;
			const int32 At = P.ArrayData(Field, Num, 1 << 16);
			for (int32 i = 0; At != INDEX_NONE && i < Num; ++i) Out.Add(P.String(At + i * 8));
			return Out;
		}
		/** The node for an object, queued for reading on first sight. */
		int32 Node(int32 Object)
		{
			if (Object == INDEX_NONE) return INDEX_NONE;
			if (const int32* Found = NodeOf.Find(Object)) return *Found;
			const int32 Index = G.Nodes.AddDefaulted();
			NodeOf.Add(Object, Index);
			Pending.Add(Object);
			return Index;
		}
		void Event(int32 Id, const TCHAR* What)
		{
			if (Id != INDEX_NONE && !G.Events.IsValidIndex(Id) && Error.IsEmpty()) Error = FString::Printf(TEXT("%s event %d out of range"), What, Id);
		}
		TArray<FHkbBinding> Bindings(int32 Object)
		{
			TArray<FHkbBinding> Out;
			const int32 Set = P.Pointer(Object + BindableBindings);
			if (Set == INDEX_NONE || P.Class(Set) != TEXT("hkbVariableBindingSet")) return Out;
			int32 Num = 0;
			const int32 At = P.ArrayData(Set + BindingSetBindings, Num);
			for (int32 i = 0; At != INDEX_NONE && i < Num; ++i)
			{
				const int32 B = At + i * BindingSize;
				FHkbBinding Binding;
				Binding.MemberPath = P.String(B);
				Binding.Variable = P.Get<int32>(B + BindingVariable);
				Binding.bCharacterProperty = P.Get<int8>(B + BindingType) == 1;
				// Character properties are the character's (its file lists them), so only variables are checked here.
				if (!Binding.bCharacterProperty && !G.Variables.IsValidIndex(Binding.Variable))
				{
					G.Warnings.Add(FString::Printf(TEXT("%s: binding %s -> variable %d out of range (dropped)"), *P.String(Object + NodeName), *Binding.MemberPath, Binding.Variable));
					continue;
				}
				Out.Add(MoveTemp(Binding));
			}
			return Out;
		}
		TArray<float> BoneWeights(int32 Object) const
		{
			TArray<float> Out;
			if (Object == INDEX_NONE) return Out;
			int32 Num = 0;
			const int32 At = P.ArrayData(Object + BoneWeightsArray, Num, 1024);
			for (int32 i = 0; At != INDEX_NONE && i < Num; ++i) Out.Add(P.Get<float>(At + i * 4));
			return Out;
		}
		/** An hkbEventProperty's payload (the pointer slot after its id): a string payload's text, else "". */
		FString Payload(int32 Slot) const
		{
			const int32 Object = P.Pointer(Slot);
			return Object != INDEX_NONE && P.Class(Object) == TEXT("hkbStringEventPayload") ? P.String(Object + 16) : FString();
		}
		TArray<int32> EventList(int32 Object, TArray<FString>& OutPayloads)
		{
			TArray<int32> Out;
			OutPayloads.Reset();
			if (Object == INDEX_NONE) return Out;
			int32 Num = 0;
			const int32 At = P.ArrayData(Object + EventsArray, Num);
			for (int32 i = 0; At != INDEX_NONE && i < Num; ++i)
			{
				Out.Add(P.Get<int32>(At + i * EventPropertySize));
				OutPayloads.Add(Payload(At + i * EventPropertySize + 8));
				Event(Out.Last(), TEXT("state notify"));
			}
			return Out;
		}
		TArray<FHkbTransition> Transitions(int32 Object)
		{
			TArray<FHkbTransition> Out;
			if (Object == INDEX_NONE) return Out;
			int32 Num = 0;
			const int32 At = P.ArrayData(Object + TransitionsArray, Num);
			for (int32 i = 0; At != INDEX_NONE && i < Num; ++i)
			{
				const int32 T = At + i * TransitionSize;
				FHkbTransition& Tr = Out.AddDefaulted_GetRef();
				Tr.TriggerEnterEvent = P.Get<int32>(T);
				Tr.TriggerExitEvent = P.Get<int32>(T + 4);
				Tr.TriggerEnterTime = P.Get<float>(T + 8);
				Tr.TriggerExitTime = P.Get<float>(T + 12);
				Tr.InitiateEnterEvent = P.Get<int32>(T + 16);
				Tr.InitiateExitEvent = P.Get<int32>(T + 20);
				Tr.InitiateEnterTime = P.Get<float>(T + 24);
				Tr.InitiateExitTime = P.Get<float>(T + 28);
				const int32 Effect = P.Pointer(T + 32);
				if (Effect != INDEX_NONE && P.Class(Effect) == TEXT("hkbBlendingTransitionEffect"))
				{
					Tr.BlendDuration = P.Get<float>(Effect + EffectDuration);
					Tr.BlendFlags = P.Get<int16>(Effect + EffectFlags);
					// (flags, then endMode and blendCurve, a byte each.)
					const int8 Curve = P.Get<int8>(Effect + EffectFlags + 3);
					Tr.BlendCurve = Curve >= 0 && Curve <= 3 ? Curve : 0;
				}
				const int32 Condition = P.Pointer(T + 40);
				if (Condition != INDEX_NONE) Tr.Condition = P.String(Condition + ConditionText);
				Tr.Event = P.Get<int32>(T + 48);
				Tr.ToState = P.Get<int32>(T + 52);
				Tr.FromNestedState = P.Get<int32>(T + 56);
				Tr.ToNestedState = P.Get<int32>(T + 60);
				Tr.Priority = P.Get<int16>(T + 64);
				Tr.Flags = P.Get<int16>(T + 66);
				Event(Tr.Event, TEXT("transition"));
			}
			return Out;
		}

		void Read(int32 Object, FHkbNode& N)
		{
			const FString& Class = P.Class(Object);
			N.Class = Class;
			N.Name = P.String(Object + NodeName);
			N.Bindings = Bindings(Object);
			if (Class == TEXT("hkbStateMachine"))
			{
				N.Type = EHkbNodeType::StateMachine;
				N.StartState = P.Get<int32>(Object + MachineStartState);
				N.SelfTransitionMode = P.Get<uint8>(Object + MachineSelfTransitionMode);
				N.SyncVariable = P.Get<int32>(Object + MachineSyncVariable);
				N.StartStateMode = P.Get<uint8>(Object + MachineStartStateMode);
				for (const int32 S : PointerArray(Object + MachineStates))
				{
					if (S == INDEX_NONE) continue;
					FHkbState& State = N.States.AddDefaulted_GetRef();
					State.Id = P.Get<int32>(S + StateId);
					State.Name = P.String(S + StateName);
					State.Probability = P.Get<float>(S + StateProbability);
					State.bEnable = P.Get<uint8>(S + StateEnable) != 0;
					State.EnterEvents = EventList(P.Pointer(S + StateEnterEvents), State.EnterPayloads);
					State.ExitEvents = EventList(P.Pointer(S + StateExitEvents), State.ExitPayloads);
					State.Transitions = Transitions(P.Pointer(S + StateTransitions));
					State.Generator = Node(P.Pointer(S + StateGenerator));
				}
				N.WildcardTransitions = Transitions(P.Pointer(Object + MachineWildcards));
			}
			else if (Class == TEXT("hkbClipGenerator"))
			{
				N.Type = EHkbNodeType::Clip;
				N.Animation = P.String(Object + ClipAnimation);
				N.CropStart = P.Get<float>(Object + ClipCropStart);
				N.CropEnd = P.Get<float>(Object + ClipCropEnd);
				N.StartTime = P.Get<float>(Object + ClipStartTime);
				N.PlaybackSpeed = P.Get<float>(Object + ClipPlaybackSpeed);
				N.EnforcedDuration = P.Get<float>(Object + ClipEnforcedDuration);
				N.Mode = P.Get<uint8>(Object + ClipMode);
				N.ClipFlags = P.Get<uint8>(Object + ClipFlags);
				const int32 Triggers = P.Pointer(Object + ClipTriggers);
				int32 Num = 0;
				const int32 At = Triggers != INDEX_NONE ? P.ArrayData(Triggers + TriggersArray, Num) : INDEX_NONE;
				for (int32 i = 0; At != INDEX_NONE && i < Num; ++i)
				{
					const int32 T = At + i * TriggerSize;
					FHkbClipTrigger& Trigger = N.Triggers.AddDefaulted_GetRef();
					Trigger.LocalTime = P.Get<float>(T);
					Trigger.Event = P.Get<int32>(T + 8);
					Trigger.Payload = Payload(T + 16);
					Trigger.bRelativeToEnd = P.Get<uint8>(T + 24) != 0;
					Event(Trigger.Event, TEXT("clip trigger"));
				}
			}
			else if (Class == TEXT("hkbBlenderGenerator") || Class == TEXT("hkbPoseMatchingGenerator"))
			{
				N.Type = EHkbNodeType::Blender;
				N.BlendParameter = P.Get<float>(Object + BlenderParameter);
				N.MinCyclicBlendParameter = P.Get<float>(Object + BlenderMinCyclic);
				N.MaxCyclicBlendParameter = P.Get<float>(Object + BlenderMaxCyclic);
				N.BlenderFlags = P.Get<int16>(Object + BlenderFlags);
				N.bSubtractLastChild = P.Get<uint8>(Object + BlenderSubtractLast) != 0;
				N.bPoseMatching = Class == TEXT("hkbPoseMatchingGenerator");
				for (const int32 C : PointerArray(Object + BlenderChildren))
				{
					if (C == INDEX_NONE) continue;
					FHkbChild& Child = N.Children.AddDefaulted_GetRef();
					Child.Weight = P.Get<float>(C + ChildWeight);
					Child.BoneWeights = BoneWeights(P.Pointer(C + ChildBoneWeights));
					Child.Bindings = Bindings(C);
					Child.Generator = Node(P.Pointer(C + ChildGenerator));
				}
			}
			else if (Class == TEXT("hkbManualSelectorGenerator"))
			{
				N.Type = EHkbNodeType::Selector;
				N.SelectedIndex = P.Get<int16>(Object + SelectorIndex);
				for (const int32 C : PointerArray(Object + SelectorGenerators)) N.Children.AddDefaulted_GetRef().Generator = Node(C);
			}
			else if (Class == TEXT("hkbModifierGenerator"))
			{
				N.Type = EHkbNodeType::ModifierGenerator;
				N.Modifier = Node(P.Pointer(Object + ModifierGeneratorModifier));
				N.Child = Node(P.Pointer(Object + ModifierGeneratorChild));
			}
			else if (Class == TEXT("hkbBehaviorReferenceGenerator"))
			{
				N.Type = EHkbNodeType::BehaviorReference;
				N.BehaviorName = P.String(Object + ReferenceName);
			}
			else if (Class == TEXT("BSCyclicBlendTransitionGenerator"))
			{
				N.Type = EHkbNodeType::CyclicBlend;
				N.Child = Node(P.Pointer(Object + BSChild));
				N.FreezeEvent = P.Get<int32>(Object + CyclicFreezeEvent);
				N.CrossBlendEvent = P.Get<int32>(Object + CyclicCrossBlendEvent);
				N.BlendParameter = P.Get<float>(Object + CyclicBlendParameter);
				N.TransitionDuration = P.Get<float>(Object + CyclicDuration);
				Event(N.FreezeEvent, TEXT("cyclic freeze"));
				Event(N.CrossBlendEvent, TEXT("cyclic cross blend"));
			}
			else if (Class == TEXT("hkbLayerGenerator"))
			{
				N.Type = EHkbNodeType::Layers;
				for (const int32 L : PointerArray(Object + LayerGeneratorLayers))
				{
					if (L == INDEX_NONE) continue;
					FHkbChild& Layer = N.Children.AddDefaulted_GetRef();
					Layer.BoneWeights = BoneWeights(P.Pointer(L + ChildBoneWeights));
					Layer.Bindings = Bindings(L);
					Layer.FadeIn = P.Get<float>(L + LayerFadeIn);
					Layer.FadeOut = P.Get<float>(L + LayerFadeOut);
					Layer.OnEvent = P.Get<int32>(L + LayerOnEvent);
					Layer.OffEvent = P.Get<int32>(L + LayerOffEvent);
					Layer.bOnByDefault = P.Get<uint8>(L + LayerOnByDefault) != 0;
					Layer.Generator = Node(P.Pointer(L + ChildGenerator));
					Event(Layer.OnEvent, TEXT("layer on"));
					Event(Layer.OffEvent, TEXT("layer off"));
				}
			}
			else if (Class == TEXT("BSBoneSwitchGenerator"))
			{
				N.Type = EHkbNodeType::BoneSwitch;
				N.Child = Node(P.Pointer(Object + BSChild));
				for (const int32 C : PointerArray(Object + BoneSwitchChildren))
				{
					if (C == INDEX_NONE) continue;
					FHkbChild& Child = N.Children.AddDefaulted_GetRef();
					Child.BoneWeights = BoneWeights(P.Pointer(C + ChildBoneWeights));
					Child.Bindings = Bindings(C);
					Child.Generator = Node(P.Pointer(C + ChildGenerator));
				}
			}
			else if (Class == TEXT("BSiStateTaggingGenerator") || Class == TEXT("DynamicAnimationTaggingGenerator")
				|| Class == TEXT("BSOffsetAnimationGenerator") || Class == TEXT("BSBehaviorGraphSwapGenerator"))
			{
				N.Type = EHkbNodeType::Passthrough;
				N.Child = Node(P.Pointer(Object + BSChild));
				if (Class == TEXT("BSiStateTaggingGenerator"))
				{
					// pDefaultGenerator, then iStateToSetAs and iPriority.
					N.StateToSetAs = P.Get<int32>(Object + BSChild + 8);
					N.StatePriority = P.Get<int32>(Object + BSChild + 12);
				}
			}
			else if (Class == TEXT("BGSGamebryoSequenceGenerator"))
			{
				// One of the model's own NIF sequences (objects' graphs: the cryopod's "Exit", whose text key exitStop
				// scripts wait on): a clip named "nif:<sequence>", which the graph's clip loader makes from the NIF.
				const FString Sequence = P.String(Object + GamebryoSequence);
				N.Type = Sequence.IsEmpty() ? EHkbNodeType::ReferencePose : EHkbNodeType::Clip;
				if (!Sequence.IsEmpty()) N.Animation = TEXT("nif:") + Sequence;
			}
			else if (Class == TEXT("hkbReferencePoseGenerator"))
			{
				N.Type = EHkbNodeType::ReferencePose;
			}
			else if (Class.EndsWith(TEXT("Modifier")) || Class == TEXT("hkbModifierList"))
			{
				N.Type = EHkbNodeType::Modifier;
				if (Class == TEXT("hkbModifierList"))
				{
					for (const int32 M : PointerArray(Object + ModifierListModifiers)) if (M != INDEX_NONE) N.Modifiers.Add(Node(M));
				}
				else if (Class == TEXT("hkbEventDrivenModifier"))
				{
					N.Modifier = Node(P.Pointer(Object + EventDrivenModifier));
					N.ActivateEvent = P.Get<int32>(Object + EventDrivenActivate);
					N.DeactivateEvent = P.Get<int32>(Object + EventDrivenDeactivate);
					N.bActiveByDefault = P.Get<uint8>(Object + EventDrivenByDefault) != 0;
					if (!G.Events.IsValidIndex(N.ActivateEvent)) N.ActivateEvent = INDEX_NONE;
					if (!G.Events.IsValidIndex(N.DeactivateEvent)) N.DeactivateEvent = INDEX_NONE;
				}
				else if (Class == TEXT("BSLookAtModifier"))
				{
					auto Bones = [&](int32 Field, TArray<FHkbLookAtBone>& Out)
					{
						int32 Num = 0;
						const int32 At = P.ArrayData(Object + Field, Num, 64);
						for (int32 b = 0; At != INDEX_NONE && b < Num; ++b)
						{
							const int32 E = At + b * LookAtBoneSize;
							FHkbLookAtBone& L = Out.AddDefaulted_GetRef();
							L.Index = P.Get<int16>(E);
							L.Forward = P.Vector(E + 16);
							L.bEnabled = P.Get<uint8>(E + 48) != 0;
							L.Limit = P.Get<float>(E + 52);
							L.LimitLeft = P.Get<float>(E + 56);
							L.LimitRight = P.Get<float>(E + 60);
							L.LimitUp = P.Get<float>(E + 64);
							L.LimitDown = P.Get<float>(E + 68);
							L.OnGain = P.Get<float>(E + 72);
							L.OffGain = P.Get<float>(E + 76);
						}
					};
					Bones(LookAtBones, N.LookAtBones);
					Bones(LookAtEyeBones, N.LookAtEyeBones);
				}
				else if (Class == TEXT("hkbTimerModifier"))
				{
					N.AlarmTime = P.Get<float>(Object + TimerAlarmTime);
					N.AlarmEvent = P.Get<int32>(Object + TimerAlarmEvent);
					if (!G.Events.IsValidIndex(N.AlarmEvent) || !FMath::IsFinite(N.AlarmTime)) N.AlarmEvent = INDEX_NONE;
				}
				else if (Class == TEXT("BSEventOnDeactivateModifier"))
				{
					N.OnDeactivateEvent = P.Get<int32>(Object + OnDeactivateEvent);
					if (!G.Events.IsValidIndex(N.OnDeactivateEvent)) N.OnDeactivateEvent = INDEX_NONE;
				}
			}
		}
	};
}

bool CEData::ReadHavokBehavior(TConstArrayView<uint8> Packfile, FHavokBehaviorGraph& Out, FString& OutError)
{
	Out = FHavokBehaviorGraph();
	FPackfile P;
	P.Bytes = Packfile;
	if (!P.Parse(OutError)) return false;
	const TArray<int32> Graphs = P.ObjectsOf(TEXT("hkbBehaviorGraph"));
	if (Graphs.Num() == 0)
	{
		OutError = TEXT("no hkbBehaviorGraph");
		return false;
	}
	const int32 Graph = Graphs[0];
	Out.Name = P.String(Graph + NodeName);
	const int32 Data = P.Pointer(Graph + GraphData);
	const int32 Strings = Data != INDEX_NONE ? P.Pointer(Data + DataStrings) : INDEX_NONE;
	if (Data == INDEX_NONE || Strings == INDEX_NONE)
	{
		OutError = TEXT("behaviour graph has no data");
		return false;
	}
	FBehaviorReader R{ P, Out };
	Out.Events = R.Strings(Strings + StringsEvents);
	Out.Variables = R.Strings(Strings + StringsVariables);
	Out.CharacterProperties = R.Strings(Strings + StringsCharacterProperties);
	int32 NumInfos = 0;
	const int32 Infos = P.ArrayData(Data + DataVariableInfos, NumInfos, 1 << 16);
	for (int32 i = 0; i < Out.Variables.Num(); ++i) Out.VariableTypes.Add(Infos != INDEX_NONE && i < NumInfos ? P.Get<uint8>(Infos + i * VariableInfoSize + 4) : 4);
	const int32 Values = P.Pointer(Data + DataInitialValues);
	int32 NumWords = 0;
	const int32 Words = Values != INDEX_NONE ? P.ArrayData(Values + ValueSetWords, NumWords, 1 << 16) : INDEX_NONE;
	for (int32 i = 0; i < Out.Variables.Num(); ++i) Out.VariableInitialValues.Add(Words != INDEX_NONE && i < NumWords ? P.Get<int32>(Words + i * 4) : 0);
	int32 NumQuads = 0;
	const int32 Quads = Values != INDEX_NONE ? P.ArrayData(Values + ValueSetQuads, NumQuads, 1 << 16) : INDEX_NONE;
	for (int32 i = 0; Quads != INDEX_NONE && i < Out.Variables.Num(); ++i)
	{
		// Vector and quaternion variables (types 6-8): their word is the quad's index.
		const uint8 Type = Out.VariableTypes[i];
		const int32 Q = Out.VariableInitialValues[i];
		if (Type >= 6 && Type <= 8 && Q >= 0 && Q < NumQuads)
		{
			const int32 At = Quads + Q * 16;
			Out.VariableInitialVectors.Add(i, FVector4f(P.Get<float>(At), P.Get<float>(At + 4), P.Get<float>(At + 8), P.Get<float>(At + 12)));
		}
	}

	Out.Root = R.Node(P.Pointer(Graph + GraphRoot));
	if (Out.Root == INDEX_NONE)
	{
		OutError = TEXT("behaviour graph has no root");
		return false;
	}
	for (int32 i = 0; i < R.Pending.Num(); ++i)
	{
		// Reading a node can add nodes (and move the array), so fill a copy.
		FHkbNode Node;
		R.Read(R.Pending[i], Node);
		Out.Nodes[R.NodeOf[R.Pending[i]]] = MoveTemp(Node);
	}

	// Transitions must reach a state of their machine.
	for (const FHkbNode& N : Out.Nodes)
	{
		if (N.Type != EHkbNodeType::StateMachine) continue;
		auto Check = [&](const FHkbTransition& T)
		{
			if (R.Error.IsEmpty() && !N.States.ContainsByPredicate([&](const FHkbState& S) { return S.Id == T.ToState; }))
			{
				R.Error = FString::Printf(TEXT("%s: transition to missing state %d"), *N.Name, T.ToState);
			}
		};
		for (const FHkbState& S : N.States) for (const FHkbTransition& T : S.Transitions) Check(T);
		for (const FHkbTransition& T : N.WildcardTransitions) Check(T);
	}
	if (!R.Error.IsEmpty())
	{
		OutError = R.Error;
		return false;
	}
	return true;
}

bool CEData::ReadHavokCharacter(TConstArrayView<uint8> Packfile, FHavokCharacter& Out, FString& OutError)
{
	Out = FHavokCharacter();
	FPackfile P;
	P.Bytes = Packfile;
	if (!P.Parse(OutError)) return false;
	const TArray<int32> Characters = P.ObjectsOf(TEXT("hkbCharacterData"));
	const int32 Strings = Characters.Num() ? P.Pointer(Characters[0] + CharacterStrings) : INDEX_NONE;
	if (Strings == INDEX_NONE)
	{
		OutError = TEXT("no hkbCharacterData strings");
		return false;
	}
	Out.Name = P.String(Strings + CharacterName);
	Out.RigName = P.String(Strings + CharacterRig);
	Out.BehaviorFilename = P.String(Strings + CharacterBehavior);
	int32 Num = 0;
	const int32 At = P.ArrayData(Strings + CharacterPropertyNames, Num);
	for (int32 i = 0; At != INDEX_NONE && i < Num; ++i) Out.CharacterProperties.Add(P.String(At + i * 8));
	// Pointer-typed properties' values index the value set's variants; the bone weight ones are hkbBoneWeightArrays.
	int32 NumInfos = 0, NumWords = 0, NumVariants = 0;
	const int32 Infos = P.ArrayData(Characters[0] + CharacterPropertyInfos, NumInfos);
	const int32 Values = P.Pointer(Characters[0] + CharacterPropertyValues);
	const int32 Words = Values != INDEX_NONE ? P.ArrayData(Values + ValueSetWords, NumWords) : INDEX_NONE;
	const int32 Variants = Values != INDEX_NONE ? P.ArrayData(Values + ValueSetVariants, NumVariants) : INDEX_NONE;
	for (int32 i = 0; Infos != INDEX_NONE && Words != INDEX_NONE && i < Out.CharacterProperties.Num() && i < NumInfos && i < NumWords; ++i)
	{
		const uint8 Type = P.Get<uint8>(Infos + i * VariableInfoSize + 4);
		if (Type >= 1 && Type <= 3) Out.PropertyValues.Add(Out.CharacterProperties[i], P.Get<int32>(Words + i * 4));
		if (Type != 5 || Variants == INDEX_NONE) continue;
		const int32 Variant = P.Get<int32>(Words + i * 4);
		const int32 Array = Variant >= 0 && Variant < NumVariants ? P.Pointer(Variants + Variant * 8) : INDEX_NONE;
		if (Array == INDEX_NONE || P.Class(Array) != TEXT("hkbBoneWeightArray")) continue;
		int32 NumWeights = 0;
		const int32 Weights = P.ArrayData(Array + BoneWeightsArray, NumWeights, 1024);
		TArray<float>& Weighted = Out.PropertyBoneWeights.Add(Out.CharacterProperties[i]);
		for (int32 b = 0; Weights != INDEX_NONE && b < NumWeights; ++b) Weighted.Add(P.Get<float>(Weights + b * 4));
	}
	return true;
}

bool CEData::ReadHavokProject(TConstArrayView<uint8> Packfile, TArray<FString>& OutCharacterFiles, FString& OutError)
{
	OutCharacterFiles.Reset();
	FPackfile P;
	P.Bytes = Packfile;
	if (!P.Parse(OutError)) return false;
	const TArray<int32> Projects = P.ObjectsOf(TEXT("hkbProjectData"));
	const int32 Strings = Projects.Num() ? P.Pointer(Projects[0] + ProjectStrings) : INDEX_NONE;
	if (Strings == INDEX_NONE)
	{
		OutError = TEXT("no hkbProjectData strings");
		return false;
	}
	int32 Num = 0;
	const int32 At = P.ArrayData(Strings + ProjectCharacters, Num);
	for (int32 i = 0; At != INDEX_NONE && i < Num; ++i) OutCharacterFiles.Add(P.String(At + i * 8));
	return true;
}
