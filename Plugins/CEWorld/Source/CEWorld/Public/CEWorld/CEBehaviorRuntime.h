// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/HavokBehavior.h"

struct FCEAnimClip;

/**
 * What a behaviour graph puts on the skeleton this frame: a small tree of clips (at a time), blends and layers. Node 0..N
 * in Nodes, each node's inputs a contiguous run of Inputs. Bone weights are per bone of the behaviour's skeleton
 * (HavokBones), empty for "every bone fully".
 */
struct CEWORLD_API FCEBehaviorPose
{
	enum class EKind : uint8
	{
		RefPose,
		Clip,
		/** Inputs blended by weight, per bone (bone weights scale each input's weight on that bone; normalised). */
		Blend,
		/** The first input, then each further input laid over it by weight times its bone weights. */
		Layers,
	};
	struct FNode
	{
		EKind Kind = EKind::RefPose;
		TSharedPtr<const FCEAnimClip> Clip;
		float Time = 0.f;
		int32 FirstInput = 0;
		int32 NumInputs = 0;
	};
	struct FInput
	{
		int32 Node = INDEX_NONE;
		float Weight = 1.f;
		/** Index into BoneWeights, or INDEX_NONE for all bones. */
		int32 BoneWeights = INDEX_NONE;
	};
	TArray<FNode> Nodes;
	TArray<FInput> Inputs;
	TArray<TArray<float>> BoneWeights;
	int32 Root = INDEX_NONE;
	/** The movement state the pose's graphs tag it with (the highest-priority BSiStateTaggingGenerator in it: its
	 *  iStateToSetAs, matched by the game against the graph's iState_<movement type name> variables); none if untagged. */
	int32 TaggedState = INDEX_NONE;
	int32 TaggedPriority = MIN_int32;

	/** Clips in the pose with their overall weight (for tests and debugging). */
	TArray<TPair<FString, float>> Leaves() const;
};

/**
 * Runs the game's behaviour graphs for one actor: state machines that change state on events, blenders driven by
 * variables (speed, direction, turn), selectors, layers, references to further behaviour files, and the root graph's
 * swap generator running the subgraph the actor's race picks (by role and keywords). The game side sets variables and
 * sends events; clips' triggers (footsteps, sounds, "next clip") are sent back into the graph and reported out.
 */
/** A bone a graph's look-at modifier turns towards what the actor looks at (degrees; gains a fraction a frame). */
struct CEWORLD_API FCELookAtBone
{
	/** The skeleton bone by index, or (the game's human chain, which it builds from graph variables) by name. */
	int32 Index = INDEX_NONE;
	FName Name;
	FVector3f Forward = FVector3f(1.f, 0.f, 0.f);
	float Left = 0.f, Right = 0.f, Up = 0.f, Down = 0.f;
	float OnGain = 0.1f, OffGain = 0.05f;
};

class CEWORLD_API FCEBehaviorRuntime
{
public:
	struct FHooks
	{
		/** A behaviour file by data path ("meshes/actors/character/behaviors/mtbehavior.hkx"); null if missing. */
		TFunction<TSharedPtr<const FHavokBehaviorGraph>(const FString& DataPath)> LoadGraph;
		/** A clip as a graph names it ("Animations\\\\MT\\\\Neutral\\\\WalkForward.hkt"); the owner resolves folders. Null if missing. */
		TFunction<TSharedPtr<const FCEAnimClip>(const FString& ClipName)> LoadClip;
	};

	/** Starts the root behaviour (data path); ProjectFolder is the folder its relative paths start in ("meshes/actors/character/"). */
	bool Init(const FString& RootGraph, const FString& ProjectFolder, FHooks InHooks, FString& OutError);
	bool IsValid() const { return Graphs.Num() > 0; }
	/** The character's bone weight properties (FHavokCharacter::PropertyBoneWeights), for children bound to them. */
	void SetCharacterBoneWeights(TMap<FString, TArray<float>> Weights) { CharacterBoneWeights = MoveTemp(Weights); }
	/** The character's integer properties (FHavokCharacter::PropertyValues: bone indices modifiers are bound to). */
	void SetCharacterProperties(TMap<FString, int32> Properties) { CharacterProperties = MoveTemp(Properties); }
	/**
	 * The bones the running look-at modifiers turn (BSLookAtModifier, active and switched on by its variable), parents
	 * first. Humans' come from the graph's LookAtSpine2/Chest/Neck/Head variables, as the game fills them in.
	 */
	TArray<FCELookAtBone> GetLookAtBones() const;
	/**
	 * The behaviour the root's swap generator runs (data path; empty for none). Restarts it when it changes, and every
	 * clip is loaded again (through LoadClip) when next played: callers change the folders clips resolve through first.
	 */
	void SetSwapGraph(const FString& DataPath);
	/**
	 * Is a behaviour file (as an IDLE record names it, any folder) the root or the swapped-in subgraph? Idles are for
	 * one graph: the game only picks those for graphs the actor is running.
	 */
	bool IsGraphActive(const FString& AnyPath) const;

	void SetFloat(FName Variable, float Value) { Values.Add(Variable, Value); Written.Add(Variable); if (Follower) Follower->SetFloat(Variable, Value); }
	void SetInt(FName Variable, int32 Value) { Values.Add(Variable, double(Value)); Written.Add(Variable); if (Follower) Follower->SetInt(Variable, Value); }
	void SetBool(FName Variable, bool bValue) { Values.Add(Variable, bValue ? 1.0 : 0.0); Written.Add(Variable); if (Follower) Follower->SetBool(Variable, bValue); }
	/**
	 * Another graph told what this one is (the player's first-person graph, which the game drives with the same
	 * variables and events as the body's): each variable set and event sent here goes to it too. Null: none.
	 */
	void SetFollower(TSharedPtr<FCEBehaviorRuntime> InFollower) { Follower = MoveTemp(InFollower); }
	/**
	 * The player is holding the block (the right button with a melee weapon or fists): the block lasts until they let
	 * go (blockStop sent), not until the block clip raises its own blockStop at its end. Passed on to the follower.
	 */
	void SetHoldingBlock(bool bHolding) { bHoldingBlock = bHolding; if (Follower) Follower->SetHoldingBlock(bHolding); }
	/**
	 * Where its leader's walk or run cycle is (0..1), or -1 when it isn't moving. The first-person graph's locomotion
	 * clips are user-controlled with nothing bound to them: the game keeps them in step with the body's legs.
	 */
	void SetSyncPhase(float Phase, float LeaderDuration = 0.f) { SyncPhase = Phase; SyncLeaderDuration = LeaderDuration; }
	/**
	 * A clip's time kept in step with the leader's cycle: a clip several of the leader's strides long (a gun's 3 s run
	 * holding four of the body's 0.7 s strides) goes through one of its strides per leader cycle, the one nearest where
	 * it is, not all of itself at four times its speed.
	 */
	float SyncedTime(float Length, float Before, float Dt) const;
	/**
	 * Graphs whose locomotion steps between gaits on events the game's movement sends (a dog's walk, trot, fast trot and
	 * run states, each a forward clip, entered on ToTrotForward, ToRunForward...): moving at this speed (cm/s; negative:
	 * not moving, or the caller drives the gaits itself), the runtime sends the event into the state whose forward clip
	 * travels nearest it, and sets the playback-speed variables of the forward clips playing in such a state, so the
	 * feet keep to the ground (fWalkClipMult). Off until called.
	 */
	void SetAutoGaitSpeed(float SpeedCmPerSecond) { AutoGaitSpeed = SpeedCmPerSecond; }
	/** Whether an animation (as a graph names it) is a forward walk, trot, run... cycle: what SetAutoGaitSpeed steps between. */
	static bool IsForwardGaitClip(const FString& Animation);
	/**
	 * Paired animations (pa_ events: a dog's greeting, a kill move): the clip a transition taken on the event leads to,
	 * in a graph (as the graph names it; empty if no transition there takes it). The loaded graphs: FindEventClip.
	 */
	static FString EventClip(const FHavokBehaviorGraph& Graph, FName Event);
	FString FindEventClip(FName Event) const;
	/**
	 * The pa_ event of the loaded graphs whose clip is the partner's half of a paired clip (the same name but for the
	 * role after its last underscore: "..._HumanLead" and "..._DogFollow"); none if no such.
	 */
	FName FindPairedEvent(const FString& PartnerAnimation) const;
	/**
	 * Makes an event answerable that only a state machine not running now takes (a dog's paired-animation machine,
	 * which the game puts its graph in itself: no event leads there): switches the running machines above it into the
	 * states it's under, as a cut. True if the event would now be answered.
	 */
	bool EnterMachineFor(FName Event);
	/** A paired clip's name without its role ("paireddogmeatandhumankneelpetgreet"); empty if it has none. */
	static FString PairedClipStem(const FString& Animation);
	/** Whether a clip is a walk, run, jog or sprint cycle (by its file name), the ones SetSyncPhase keeps in step. */
	/** A first-person block clip (held at HeldBlockAt seconds, the top of its swing, while the player blocks). */
	static bool IsHeldBlockClip(const FString& Path);
	static constexpr float HeldBlockAt = 0.3f;
	static bool IsLocomotionClip(const FString& Path);
	double Get(FName Variable) const { const double* V = Values.Find(Variable); return V ? *V : 0.0; }
	bool Has(FName Variable) const { return Values.Contains(Variable); }
	/** Every variable and its value now (debugging; Filter: a substring of the name). */
	FString DescribeValues(const FString& Filter) const
	{
		FString Out;
		for (const TPair<FName, double>& V : Values) if (V.Key.ToString().Contains(Filter)) Out += FString::Printf(TEXT(" %s=%g"), *V.Key.ToString(), V.Value);
		return Out;
	}

	/**
	 * The animation dynamic animation generators play (DynamicAnimationTaggingGenerator: the clip an idle record names,
	 * in place of the graph's placeholder clip); null for the placeholder. Taken when such a clip next starts.
	 */
	void SetDynamicAnimation(TSharedPtr<const FCEAnimClip> Clip) { DynamicAnimation = MoveTemp(Clip); }
	/** Counts the times the pose jumped rather than blended (a transition cutting into one still blending, a graph swap
	 *  over one still fading): whoever shows the pose cross-fades from the last one shown when it changes. */
	uint32 GetDiscontinuities() const { return Discontinuities; }
	/** Is a dynamic animation generator's clip playing (an idle under way)? Its clip, length and time if so. */
	bool GetPlayingDynamicClip(TSharedPtr<const FCEAnimClip>& OutClip, float& OutTime) const;
	/** Puts the playing dynamic animation at a time (seconds; NAF scenes keep their actors' clips in step). False if none plays. */
	bool SetDynamicClipTime(float Time);

	/**
	 * Getting up from a ragdoll: the graph's pose-matching generators (hkbPoseMatchingGenerator: face-up and face-down
	 * get-ups) play the child clip with this animation (as the graph names it), chosen by whoever knows the pose the
	 * body lies in, from StartTime (seconds: partway, a body already half sitting up); empty (or none matching) plays the first.
	 */
	void SetPoseMatchClip(const FString& Animation, float StartTime = 0.f) { PoseMatchClip = Animation; PoseMatchStart = StartTime; }
	/** The clips pose-matching generators under the state of that name may play (each once, as the graph names them). */
	TArray<FString> PoseMatchClipsUnder(const FString& StateName) const;
	/** A clip as the graph names it, through the owner's loader (null if missing). */
	TSharedPtr<const FCEAnimClip> LoadClip(const FString& Animation) const { return Hooks.LoadClip ? Hooks.LoadClip(Animation) : nullptr; }
	/**
	 * Switches an active state machine of the root graph straight to its state of this name (the game puts the root in
	 * its ragdoll / get-up state itself; no event leads there). A cut: the caller fades the pose. False if none has it.
	 */
	bool ForceState(const FString& StateName);
	/** The state machine holding the state of this name goes back to its start state (the game "re-evaluating" the graph). */
	bool ForceStartStateOf(const FString& StateName);

	/** Queues an event for the next Update. */
	void SendEvent(FName Event) { Queue.Add(Event); if (Follower) Follower->SendEvent(Event); }
	/** Handles queued events (and the ones they cause), then advances time. */
	void Update(float DeltaSeconds);
	void BuildPose(FCEBehaviorPose& Out) const;
	/** Events the graph raised since the last call (clip triggers, state notifications), in order. */
	TArray<FName> TakeEmitted() { return MoveTemp(Emitted); }
	/**
	 * The animation folders clip names resolve through changed (a subgraph swapped in): clips look their files up
	 * again when they next start. Those already playing keep theirs, so a transition blends out of what was showing.
	 */
	void InvalidateClips() { ++FolderEpoch; GaitSpeeds.Reset(); }
	/** Seconds a swapped-out subgraph's pose takes to fade under the new one (SetSwapGraph). */
	float SwapBlendDuration = 0.25f;
	/** Active state path, e.g. "RootBehavior/RaiderRoot > MTRoot_SM/Locomotion > ...", for logs. */
	FString DescribeActive() const;
	/** The active generators as a tree (class, name, blend flags, child weights, bone weights), one line each, for logs. */
	FString DescribeTree() const;
	/** Every event the loaded graphs know (for logs and for picking an event a graph answers to). */
	TArray<FName> KnownEvents() const
	{
		TSet<FName> All;
		for (const FGraph& G : Graphs) All.Append(G.Events);
		return All.Array();
	}
	/** Does any loaded graph know this event? */
	bool KnowsEvent(FName Event) const
	{
		for (const FGraph& G : Graphs) if (G.EventIndex.Contains(Event)) return true;
		return false;
	}
	/** The animation of the clip the active states lead to (as the graph names it: "nif:Stage2" for a model's sequence). */
	FString GetActiveAnimation() const;
	/** The active state machines' ways out of their current states (for logs). */
	FString DescribeTransitions() const;
	/** Debug: every transition in every loaded graph taken on Event (active or not): machine/state -> target, condition. */
	FString DescribeEventUses(FName Event) const;
	/**
	 * Would the event, sent now, take one of the active state machines somewhere (a transition out of its state, or a
	 * wildcard one)? An attack sent while the graph is still leaving the last one does nothing.
	 */
	bool WouldAnswer(FName Event) const;

private:
	int32 FolderEpoch = 0;
	float AutoGaitSpeed = -1.f;
	/** Forward gait clips' travel speeds (cm/s, 0: not one) by the generator leading to them (RefKey). */
	mutable TMap<uint64, float> GaitSpeeds;
	TSharedPtr<FCEBehaviorRuntime> Follower;
	float SyncPhase = -1.f;
	float SyncLeaderDuration = 0.f;
	struct FNodeState
	{
		bool bActive = false;
		// Clips.
		float Time = 0.f;
		TSharedPtr<const FCEAnimClip> Clip;
		bool bClipLoaded = false;
		/** FolderEpoch the clip was looked up in; a clip starting after the folders changed looks it up again. */
		int32 ClipEpoch = 0;
		// State machines: index in the node's States, and the state being blended out.
		int32 State = INDEX_NONE;
		int32 FromState = INDEX_NONE;
		float BlendTime = 0.f, BlendLeft = 0.f;
		/** The transition's blend curve (FHkbTransition::BlendCurve). */
		int8 BlendCurve = 0;
		/** PoseSerial when State was entered: equal to the current one, no pose has shown it, so nothing blends out of it. */
		int32 StateSince = -1;
		/** PoseSerial of the update that last advanced it: a node several parents share (a robot's idle clip under its
		 *  body, each arm, each shoulder and the head) moves on once an update, not once for each parent. */
		int32 AdvancedAt = -1;
		// Timer modifiers: whether the alarm has gone off (Time counts since it started).
		bool bAlarmed = false;
		// Selectors.
		int32 Selected = INDEX_NONE;
		// Layers: current weight and target (on/off).
		TArray<float> LayerWeight;
		TArray<bool> LayerOn;
		// A cyclic blend's parameter for its blender.
		bool bParameterOverride = false;
		float Parameter = 0.f;
		// Behaviour references and the swap generator: the graph they run.
		int32 Graph = INDEX_NONE;
		// Event-driven modifiers: switched on by their events.
		bool bDrivenOn = false;
	};
	struct FGraph
	{
		TSharedPtr<const FHavokBehaviorGraph> Data;
		/** The file it was read from. */
		FString Path;
		TArray<FNodeState> States;
		TArray<FName> Events;
		TArray<FName> Variables;
		TMap<FName, int32> EventIndex;
		/** Clip nodes under a DynamicAnimationTaggingGenerator. */
		TBitArray<> DynamicClips;
	};
	struct FRef { int32 Graph; int32 Node; };
	/** Is the state machine a state's generator runs (through modifier and tagging wrappers) in the state of this id? */
	bool NestedStateIs(FRef R, int32 Generator, int32 StateId) const;
	/** SetAutoGaitSpeed's work, before the queued events are handled. */
	void MatchGaits();
	void MatchGait(FRef Machine);
	/** The travel speed of the forward gait clip a generator starts (through wrappers and start states); 0 if none. */
	float GaitSpeedOf(FRef Generator) const;

	FHooks Hooks;
	FString Project;
	TArray<FGraph> Graphs;
	TMap<FString, int32> GraphByReference;
	int32 SwapGraph = INDEX_NONE;
	FString SwapPath;
	/** The subgraph swapped out, blending out (its last pose fading under the new one) for SwapBlendLeft seconds. */
	int32 PreviousSwapGraph = INDEX_NONE;
	float SwapBlendTime = 0.f, SwapBlendLeft = 0.f;
	/** Counts updates; a state entered in the current one hasn't been shown in a pose yet (see FNodeState::StateSince). */
	int32 PoseSerial = 0;
	uint32 Discontinuities = 0;
	FString RootPath;
	TMap<FName, double> Values;
	/** The variables the game's side has set (the rest keep their graphs' start values): for graphtree. */
	TSet<FName> Written;
	TMap<FString, TArray<float>> CharacterBoneWeights;
	TMap<FString, int32> CharacterProperties;
	/** A child's bone weights: its own, or the character property it's bound to. */
	const TArray<float>* ChildBoneWeights(FRef R, const FHkbChild& Child) const;
	TArray<FName> Queue;
	bool bHoldingBlock = false;
	TSharedPtr<const FCEAnimClip> DynamicAnimation;
	FString PoseMatchClip;
	float PoseMatchStart = 0.f;
	/** Puts a state machine in one of its states (by index), as a cut, raising the exit and enter events. */
	void SwitchState(FRef Machine, int32 To);
	/** Finds the state machine of the root graph with a state of this name, and the state's index. */
	bool FindStateNamed(const FString& StateName, FRef& OutMachine, int32& OutState) const;
	void RaiseName(FName Event) { if (!Withheld(Event)) Queue.Add(Event); Emitted.Add(Event); }
	/** While the player holds the block, the graph's own blockStop (its block clip's end) doesn't end it. */
	bool Withheld(FName Event) const { static const FName BlockStop(TEXT("blockStop")); return bHoldingBlock && Event == BlockStop; }
	TArray<FName> Emitted;

	/** An instance of a behaviour file: one per Key (each reference site runs its own, as Havok's references do). */
	int32 AddGraph(const FString& DataPath, const FString& Key);
	int32 AddGraph(const FString& DataPath) { return AddGraph(DataPath, DataPath); }
	const FHkbNode& Node(FRef R) const { return Graphs[R.Graph].Data->Nodes[R.Node]; }
	FNodeState& State(FRef R) { return Graphs[R.Graph].States[R.Node]; }
	const FNodeState& State(FRef R) const { return Graphs[R.Graph].States[R.Node]; }
	float Bound(FRef R, const TArray<FHkbBinding>& Bindings, const TCHAR* Member, float Default) const;
	bool Condition(const FString& Text) const;
	FName EventName(int32 Graph, int32 Event) const;
	void Raise(int32 Graph, int32 Event, const FString& Payload = FString());
	static const FString& PayloadAt(const TArray<FString>& Payloads, int32 Index) { static const FString None; return Payloads.IsValidIndex(Index) ? Payloads[Index] : None; }
	float Duration(FRef R);
	void ChildWeights(FRef R, TArray<float>& Out) const;

	void Activate(FRef R);
	/** The nodes running under R (it included), by RefKey. */
	void CollectActive(FRef R, TSet<uint64>& Out) const;
	/** Stops R and what runs under it, but for the nodes in Keep (and what's under them). */
	void DeactivateExcept(FRef R, const TSet<uint64>& Keep);
	/** A synced state machine's state, into its sync variable (its twins start there). */
	void WriteSync(FRef R);
	void Deactivate(FRef R);
	/** Modifiers (under modifier generators): started and stopped with them, and the events that switch them. */
	void ActivateModifier(FRef M);
	void DeactivateModifier(FRef M);
	void ModifierEvent(FRef M, FName Event);
	/** Runs active modifiers' clocks (timer modifiers' alarms). */
	void AdvanceModifier(FRef M, float Dt);
	/** Children a node runs now (generators). */
	void Active(FRef R, TArray<FRef>& Out) const;
	bool HandleEvent(FRef R, FName Event);
	void Advance(FRef R, float DeltaSeconds);
	int32 Build(FRef R, FCEBehaviorPose& Out) const;
	void Describe(FRef R, FString& Out) const;
};
