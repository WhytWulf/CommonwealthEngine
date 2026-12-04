// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Havok Behavior graphs (hkb*, Havok 2014 packfiles) as the game ships them: a project names a character, the
 * character names its skeleton and root behaviour, and behaviours are node graphs (state machines, blenders, clips,
 * references to other behaviour files) driven by events and variables. These structs are the data only; running a
 * graph is the animation system's job.
 */

/** What a node does. Classes without their own runtime meaning map to Passthrough (play Child) or Unsupported. */
enum class EHkbNodeType : uint8
{
	Unsupported,
	StateMachine,
	Clip,
	/** hkbBlenderGenerator and hkbPoseMatchingGenerator: Children blended by weight / blend parameter. */
	Blender,
	/** hkbManualSelectorGenerator: plays Children[SelectedIndex]. */
	Selector,
	/** hkbModifierGenerator: Child with Modifier applied. */
	ModifierGenerator,
	/** hkbBehaviorReferenceGenerator: the root of another behaviour file (BehaviorName). */
	BehaviorReference,
	/** BSCyclicBlendTransitionGenerator: Child (a blender), cross-blended on events. */
	CyclicBlend,
	/** hkbLayerGenerator: Children layered over each other by bone weights. */
	Layers,
	/** BSBoneSwitchGenerator: Child, with Children replacing it on their bone weights. */
	BoneSwitch,
	/** Wrappers that only tag or offset (BSiStateTaggingGenerator, DynamicAnimationTaggingGenerator, ...): play Child. */
	Passthrough,
	/** hkbReferencePoseGenerator and similar: the skeleton's rest pose. */
	ReferencePose,
	/** Any hkbModifier (BSIsActiveModifier, hkbEventDrivenModifier, ...): Class says which. */
	Modifier,
};

/** A node member driven by a behaviour variable (or a character property, for bone weights). */
struct CEDATA_API FHkbBinding
{
	/** e.g. "blendParameter", "playbackSpeed", "hands:0/enable". */
	FString MemberPath;
	int32 Variable = INDEX_NONE;
	bool bCharacterProperty = false;
};

struct CEDATA_API FHkbTransition
{
	/** Event that triggers it (index into the graph's events). */
	int32 Event = INDEX_NONE;
	int32 ToState = 0;
	int32 FromNestedState = 0;
	int32 ToNestedState = 0;
	int16 Priority = 0;
	/** hkbStateMachineTransitionInfo flags (1 trigger interval, 2 initiate interval, 1024 global wildcard, 2048 local wildcard, ...). */
	int16 Flags = 0;
	/** Blend time of its hkbBlendingTransitionEffect (0 = cut). */
	float BlendDuration = 0.f;
	/** Blending effect flags (2 = sync the generators). */
	int16 BlendFlags = 0;
	/** Its blend curve: 0 smooth (ease in and out), 1 linear, 2 linear to smooth, 3 smooth to linear. */
	int8 BlendCurve = 0;
	/** Condition, if any (hkbExpressionCondition / hkbStringCondition text). */
	FString Condition;
	/** Trigger interval: the transition may only fire between EnterEvent/EnterTime and ExitEvent/ExitTime. */
	int32 TriggerEnterEvent = INDEX_NONE, TriggerExitEvent = INDEX_NONE;
	float TriggerEnterTime = 0.f, TriggerExitTime = 0.f;
	/** Initiate interval (when the transition starts once triggered). */
	int32 InitiateEnterEvent = INDEX_NONE, InitiateExitEvent = INDEX_NONE;
	float InitiateEnterTime = 0.f, InitiateExitTime = 0.f;
};

struct CEDATA_API FHkbState
{
	int32 Id = 0;
	FString Name;
	int32 Generator = INDEX_NONE;
	float Probability = 1.f;
	bool bEnable = true;
	TArray<FHkbTransition> Transitions;
	/** Events sent when the state is entered / left, and their string payloads ("" none: a SoundPlay event's sound). */
	TArray<int32> EnterEvents, ExitEvents;
	TArray<FString> EnterPayloads, ExitPayloads;
};

/** A blender child, layer or bone switch entry. */
struct CEDATA_API FHkbChild
{
	int32 Generator = INDEX_NONE;
	float Weight = 1.f;
	/** Bone weights per skeleton bone (empty = all bones 1); bound ones come from a character property instead. */
	TArray<float> BoneWeights;
	TArray<FHkbBinding> Bindings;
	/** Layers: fade times and on/off events. */
	float FadeIn = 0.f, FadeOut = 0.f;
	int32 OnEvent = INDEX_NONE, OffEvent = INDEX_NONE;
	bool bOnByDefault = true;
};

struct CEDATA_API FHkbClipTrigger
{
	float LocalTime = 0.f;
	int32 Event = INDEX_NONE;
	/** Its string payload (hkbStringEventPayload), "" if none: the sound a SoundPlay trigger plays. */
	FString Payload;
	bool bRelativeToEnd = false;
};

/** One bone of a BSLookAtModifier: turned towards what the actor looks at, within limits (degrees). */
struct CEDATA_API FHkbLookAtBone
{
	/** The skeleton bone (unless a binding to a character property says which). */
	int32 Index = INDEX_NONE;
	/** Which way the bone faces, in its own space. */
	FVector3f Forward = FVector3f(1.f, 0.f, 0.f);
	bool bEnabled = false;
	float Limit = 0.f, LimitLeft = 0.f, LimitRight = 0.f, LimitUp = 0.f, LimitDown = 0.f;
	/** How fast it turns on and off (a fraction of the way each frame). */
	float OnGain = 0.f, OffGain = 0.f;
};

struct CEDATA_API FHkbNode
{
	EHkbNodeType Type = EHkbNodeType::Unsupported;
	FString Class;
	FString Name;
	TArray<FHkbBinding> Bindings;
	/** Wrapped generator (modifier generators, tagging wrappers, cyclic blends, bone switches' default). */
	int32 Child = INDEX_NONE;
	int32 Modifier = INDEX_NONE;
	TArray<FHkbChild> Children;

	// State machines.
	TArray<FHkbState> States;
	TArray<FHkbTransition> WildcardTransitions;
	int32 StartState = 0;
	/** State machines kept in step (Standing's and Sneaking's copies of the same weapon states): the variable each
	 *  writes its state's id to (-1 none), and the start mode (0 its start state, 1 the synced variable's, 2 random, 3 chooser). */
	int32 SyncVariable = INDEX_NONE;
	uint8 StartStateMode = 0;
	/** BSiStateTaggingGenerator: the movement state it tags (iStateToSetAs, often bound to an iState_ variable) and its priority. */
	int32 StateToSetAs = 0, StatePriority = 0;
	uint8 SelfTransitionMode = 0;

	// Clips: the animation path relative to the project's folder ("Animations\\...hkt": the game's files are .hkx).
	FString Animation;
	TArray<FHkbClipTrigger> Triggers;
	float CropStart = 0.f, CropEnd = 0.f, StartTime = 0.f, PlaybackSpeed = 1.f, EnforcedDuration = 0.f;
	/** 0 single play, 1 looping, 2 user controlled, 3 ping pong. */
	uint8 Mode = 0;
	uint8 ClipFlags = 0;

	// Blenders (and cyclic blends: BlendParameter, TransitionDuration, FreezeEvent / CrossBlendEvent).
	// Modifiers with events: a list's members; an event-driven modifier's Modifier, switched on and off by its
	// events; BSEventOnDeactivateModifier's event, raised when it stops (its modifier generator's state left).
	TArray<int32> Modifiers;
	int32 ActivateEvent = INDEX_NONE, DeactivateEvent = INDEX_NONE;
	bool bActiveByDefault = false;
	int32 OnDeactivateEvent = INDEX_NONE;
	/** hkbTimerModifier: raises AlarmEvent once, AlarmTime seconds after it starts (a TV's commercials moving on). */
	float AlarmTime = 0.f;
	int32 AlarmEvent = INDEX_NONE;
	/** BSLookAtModifier: the bones it turns (spine to head, or an eye) and the eye bones. */
	TArray<FHkbLookAtBone> LookAtBones;
	TArray<FHkbLookAtBone> LookAtEyeBones;

	float BlendParameter = 1.f;
	float MinCyclicBlendParameter = 0.f, MaxCyclicBlendParameter = 1.f;
	/** 1 sync, 4 smooth weights, 8 keep zero-weight children active, 16 parametric, 32 cyclic parametric. */
	int16 BlenderFlags = 0;
	bool bSubtractLastChild = false;
	/** hkbPoseMatchingGenerator: one child plays, the one whose start best fits the pose the body is in (getting up from a ragdoll). */
	bool bPoseMatching = false;
	float TransitionDuration = 0.f;
	int32 FreezeEvent = INDEX_NONE, CrossBlendEvent = INDEX_NONE;

	// Selectors.
	int32 SelectedIndex = 0;

	// Behaviour references.
	FString BehaviorName;
};

struct CEDATA_API FHavokBehaviorGraph
{
	FString Name;
	TArray<FString> Events;
	TArray<FString> Variables;
	/** Each variable's type (0 bool, 1 int8, 2 int16, 3 int32, 4 float, 5 pointer, 6 vector3, 7 vector4, 8 quaternion). */
	TArray<uint8> VariableTypes;
	/** Each variable's initial value word (bits of the int or float). */
	TArray<int32> VariableInitialValues;
	/** Vector and quaternion variables' initial values (by variable index). */
	TMap<int32, FVector4f> VariableInitialVectors;
	TArray<FString> CharacterProperties;
	TArray<FHkbNode> Nodes;
	int32 Root = INDEX_NONE;
	/** Problems the graph can run with (e.g. a mod's binding to a variable that doesn't exist, dropped). */
	TArray<FString> Warnings;

	float InitialFloat(int32 Variable) const { const int32 W = VariableInitialValues.IsValidIndex(Variable) ? VariableInitialValues[Variable] : 0; float F; FMemory::Memcpy(&F, &W, 4); return F; }
};

/** hkbCharacterData: an actor type's skeleton, root behaviour (empty for some test characters) and character properties. */
struct CEDATA_API FHavokCharacter
{
	FString Name;
	FString RigName;
	FString BehaviorFilename;
	TArray<FString> CharacterProperties;
	/** Bone weight properties (e.g. "UpperBodyOnly"): a weight per skeleton bone (bones past the end: 0), which graphs bind layers and blends to. */
	TMap<FString, TArray<float>> PropertyBoneWeights;
	/** Integer properties (a bone index, "MidEyeBone"), which graphs bind modifiers' members to. */
	TMap<FString, int32> PropertyValues;
};

namespace CEData
{
	/** Reads a behaviour graph file and the nodes reachable from its root. Fails on structural inconsistencies. */
	CEDATA_API bool ReadHavokBehavior(TConstArrayView<uint8> Packfile, FHavokBehaviorGraph& Out, FString& OutError);
	/** Reads a character file (hkbCharacterData). */
	CEDATA_API bool ReadHavokCharacter(TConstArrayView<uint8> Packfile, FHavokCharacter& Out, FString& OutError);
	/** Reads a project file (hkbProjectData): its character files (possibly none), relative to the project's folder. */
	CEDATA_API bool ReadHavokProject(TConstArrayView<uint8> Packfile, TArray<FString>& OutCharacterFiles, FString& OutError);
}
