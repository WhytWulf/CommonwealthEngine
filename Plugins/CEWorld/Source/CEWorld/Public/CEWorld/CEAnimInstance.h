// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "CEWorld/CESpringBones.h"
#include "CEAnimInstance.generated.h"

struct FCEBehaviorPose;

/**
 * A bone of the animation skeleton and its ancestors to the root (Names[0] the bone, Names[i + 1] Names[i]'s parent),
 * with their rest transforms (bone-local, Unreal space): the graph animates bones a mesh hasn't (a gun's hand IK
 * targets), carried through the pose from the nearest one it has.
 */
struct CEWORLD_API FCEBoneChain
{
	TArray<FName> Names;
	TArray<FTransform> Rest;
};

/** An animation ready to play on our skeletal meshes: each track's bone-local transform per frame, in Unreal space. */
struct CEWORLD_API FCEAnimClip
{
	FString Path;
	float Duration = 0.f;
	float FrameDuration = 1.f / 30.f;
	int32 NumFrames = 0;
	/** The bone each track moves. */
	TArray<FName> TrackBones;
	/** Frames[Frame * TrackBones.Num() + Track]. */
	TArray<FTransform> Frames;
	/** How fast the clip itself travels (root motion, cm/s; 0 = in place). */
	float Speed = 0.f;
	/** Events the clip raises as it plays past them (seconds, name), by time. */
	TArray<TPair<float, FName>> Annotations;
	/**
	 * Root motion: where the clip carries the actor, in the actor's space at the clip's start (cm, X forward, and yaw in
	 * degrees in W), sampled evenly over Duration. Empty if the clip has none.
	 */
	TArray<FVector4f> RootMotion;
	/**
	 * An additive clip (its binding's blend hint): its tracks are changes to lay over a pose, not a pose ("...Add" clips:
	 * breathing, jiggle, recoil). 0 not, 1 rotation applied before the pose's (deprecated), 2 after it.
	 */
	uint8 AdditiveMode = 0;
	bool IsAdditive() const { return AdditiveMode != 0; }

	/** Track poses at Time (seconds, wrapped when looping), interpolated between frames. */
	FTransform Sample(int32 Track, float Time) const;
	/** The root motion at Time (clamped), relative to the clip's start; identity if none. */
	FTransform SampleRoot(float Time) const;
};

/** Runs on animation worker threads: plays the current clip, crossfading from the last one. */
/** Bones turned towards a point (an actor's head and eyes on what it looks at), each by its weight, within its limits. */
struct CEWORLD_API FCELookAtPose
{
	/** World space. */
	FVector Target = FVector::ZeroVector;
	struct FBone
	{
		FName Name;
		/** Which way the bone faces in its own space. */
		FVector3f Forward = FVector3f(1.f, 0.f, 0.f);
		/** Degrees it may turn each way (left/right about the body's up, up/down). */
		float Left = 0.f, Right = 0.f, Up = 0.f, Down = 0.f;
		float Weight = 0.f;
	};
	TArray<FBone> Bones;
};

struct CEWORLD_API FCEAnimInstanceProxy : public FAnimInstanceProxy
{
	FCEAnimInstanceProxy() = default;
	explicit FCEAnimInstanceProxy(UAnimInstance* Instance) : FAnimInstanceProxy(Instance) {}

	virtual void PreUpdate(UAnimInstance* InAnimInstance, float DeltaSeconds) override;
	virtual void Update(float DeltaSeconds) override;
	virtual bool Evaluate(FPoseContext& Output) override;

private:
	friend class UCEAnimInstance;
	struct FPlaying
	{
		TSharedPtr<const FCEAnimClip> Clip;
		float Time = 0.f;
		bool bLoop = true;
		/** Mesh bone index -> track (INDEX_NONE: rest pose), for the skeleton it was built for. */
		TArray<int32> BoneToTrack;
		const void* MappedFor = nullptr;
	};
	FPlaying Current;
	FPlaying Previous;
	// Behaviour graph poses (when set, they replace the single clip).
	TSharedPtr<const FCEBehaviorPose> Behavior;
	TSharedPtr<const TArray<FName>> BehaviorBones;
	/** Per clip: compact bone -> track; compact bone -> behaviour skeleton bone (for bone weights). */
	TMap<const FCEAnimClip*, TArray<int32>> ClipMaps;
	TArray<int32> CompactToBehaviorBone;
	/** Bones the mesh hasn't, evaluated after the compact ones (parents first): each one's parent (a compact bone, or
	 *  an earlier extra as -2 - its index), rest transform, and its last evaluated local transform. */
	TSharedPtr<const FCEBoneChain> IKTargetChain;
	struct FExtraBone { FName Name; int32 Parent = INDEX_NONE; FTransform Rest; };
	TArray<FExtraBone> ExtraBones;
	TArray<FTransform> ExtraLocals;
	int32 NumCompactMapped = 0;
	const void* BehaviorMappedFor = nullptr;
	int32 BehaviorMappedBones = 0;
	void MapBehavior(const FBoneContainer& Bones);
	/** A behaviour pose node into Out; Animated says which bones it sets (a clip only the bones it has tracks for, as in
	 *  Havok: in blends and layers, bones an input doesn't animate don't count, rather than counting as the rest pose). */
	void EvaluateBehavior(int32 Node, const FBoneContainer& Bones, const TArray<FTransform>& Ref, TArray<FTransform>& Out, TArray<bool>& Animated, int32 Depth);
	/** A pose node's additive mode (FCEAnimClip::AdditiveMode) when all of it is additive; 0 if it makes a pose. */
	uint8 AdditiveModeOf(int32 Node, int32 Depth) const;
	float BlendTime = 0.f;
	float BlendLeft = 0.f;
	float PlayRate = 1.f;
	uint32 SeenRequest = 0;
	void Map(FPlaying& Playing, const FReferenceSkeleton& RefSkeleton);
	bool Pose(FPlaying& Playing, FPoseContext& Output);
	bool EvaluateAnimation(FPoseContext& Output);
	/** The behaviour pose last shown (local, by compact bone), and the one being faded out from after a jump. */
	TArray<FTransform> LastPose, PoseSnapshot;
	float SnapTime = 0.f, SnapLeft = 0.f;
	uint32 SeenPoseBlendRequest = 0;
	/** A pose carried over from the instance this one replaced (by bone name): made the snapshot once bones are known. */
	TSharedPtr<const TArray<TPair<FName, FTransform>>> PendingCarry;
	uint32 SeenCarryRequest = 0;
	/** Body shape and face sculpt (see UCEAnimInstance::SetBoneOffsets), mapped to compact bones for the skeleton it was built for. */
	TSharedPtr<const TArray<TPair<FName, FTransform3f>>> BoneScales;
	TArray<TPair<FName, FTransform3f>> BodyOffsets, AdjustmentOffsets;
	void CombineOffsets()
	{
		TArray<TPair<FName, FTransform3f>> All = BodyOffsets;
		All.Append(AdjustmentOffsets);
		BoneScales = MakeShared<const TArray<TPair<FName, FTransform3f>>>(MoveTemp(All));
	}
	TSharedPtr<const FCELookAtPose> LookAt;
	void ApplyLookAt(FPoseContext& Output) const;
	/** Left-hand IK (the graph's LeftHandIKOn): the left arm bent so the hand is on the weapon's WeaponIKTargetL. */
	float LeftHandIK = 0.f;
	void ApplyLeftHandIK(FPoseContext& Output) const;
	TSharedPtr<const TArray<TPair<FName, FQuat>>> BoneRotations;
	TSharedPtr<const TArray<TPair<FName, FQuat>>> FlinchRotations;
	TArray<TPair<int32, FQuat>> CompactBoneRotations;
	const void* RotationsMappedList = nullptr;
	const void* RotationsMappedFor = nullptr;
	int32 RotationsMappedBones = 0;
	// Secondary motion (CESpringBones.h), after everything else.
	TSharedPtr<const FCESpringBoneSet> Springs;
	FCESpringSim SpringSim;
	float LastDelta = 0.f;
	// Following another mesh's pose (a part with bones of its own): the leader's local transforms by its bone index,
	// and ours (mesh bone index) to its.
	bool bFollow = false;
	TArray<FTransform> FollowLocals;
	TArray<int32> FollowMap;
	const void* FollowMappedLeader = nullptr;
	const void* FollowMappedOwn = nullptr;
	TArray<TPair<int32, FTransform>> CompactBoneScales;
	const void* ScalesMappedFor = nullptr;
	int32 ScalesMappedBones = 0;
	const void* ScalesMappedList = nullptr;
};

/**
 * Drives an actor's body from the game's animations, without an animation blueprint: Play() a clip and the body
 * loops it, crossfading from what it played before. Bones a clip doesn't move keep their rest pose.
 */
UCLASS(Transient, NotBlueprintable)
class CEWORLD_API UCEAnimInstance : public UAnimInstance
{
	GENERATED_BODY()

public:
	void Play(const TSharedPtr<const FCEAnimClip>& Clip, bool bLoop = true, float BlendSeconds = 0.25f);
	const TSharedPtr<const FCEAnimClip>& GetClip() const { return Requested; }
	/** Speeds the clip up or down (1 = as authored); the clip being faded out keeps pace. */
	void SetPlayRate(float Rate) { PlayRate = Rate; }
	/**
	 * Poses the body from a behaviour graph's pose tree instead of Play()'s clip (null to go back to clips). Bones names
	 * the behaviour skeleton's bones, which the pose's bone weights index.
	 */
	void SetBehaviorPose(TSharedPtr<const FCEBehaviorPose> Pose, TSharedPtr<const TArray<FName>> Bones) { BehaviorPose = MoveTemp(Pose); BehaviorBones = MoveTemp(Bones); }
	/** The pose about to jump (a graph rebuilt, a transition cutting into a blend): fade from the one shown now over
	 *  Seconds, and hold it meanwhile if no behaviour pose comes (a graph being built). */
	void RequestPoseBlend(float Seconds) { PoseBlendSeconds = Seconds; ++PoseBlendRequest; }
	/** The behaviour pose shown now (local transforms by bone name, before body shape offsets); empty if none. */
	TArray<TPair<FName, FTransform>> GetShownPose();
	/** Start from a pose shown by the instance this one replaces (the body rebuilt for an outfit change), fading
	 *  from it over Seconds; bones it lacks start from rest. */
	void CarryPose(TArray<TPair<FName, FTransform>> Pose, float Seconds)
	{
		if (Pose.IsEmpty()) return;
		CarriedPose = MakeShared<const TArray<TPair<FName, FTransform>>>(MoveTemp(Pose));
		CarrySeconds = Seconds;
		++CarryRequest;
	}
	/**
	 * Body shape and face sculpt, applied to these bones' local transforms after animating: translation added (parent
	 * space), rotation applied on top, scale multiplied. A bone listed twice gets both. Empty: none.
	 */
	void SetBoneOffsets(TArray<TPair<FName, FTransform3f>> Offsets) { BodyOffsets = MoveTemp(Offsets); CombineOffsets(); }
	/** Skeleton adjustments (SAF, CESkeletalAdjustments.h): more offsets of the same kind, after the body's. */
	void SetAdjustments(TArray<TPair<FName, FTransform3f>> Offsets) { AdjustmentOffsets = MoveTemp(Offsets); CombineOffsets(); }
	/** Head, spine and eyes turned towards a point after animating (null: none). */
	void SetLookAt(TSharedPtr<const FCELookAtPose> Pose) { LookAt = MoveTemp(Pose); }
	/** How far (0-1) the left hand is pulled onto the held weapon's grip (its WeaponIKTargetL bone). */
	void SetLeftHandIK(float Weight) { LeftHandIK = Weight; }
	/** The left hand IK target's bone chain in the animation skeleton (WeaponIKTargetL to the root). */
	void SetIKTargetChain(TSharedPtr<const FCEBoneChain> Chain) { IKTargetChain = MoveTemp(Chain); }
	/** These bones' local rotations replaced after animating (another rig's clip laid over the arms); null: none. */
	void SetBoneRotations(TSharedPtr<const TArray<TPair<FName, FQuat>>> Rotations) { BoneRotations = MoveTemp(Rotations); }
	/** Rotations added on top of the pose (in each bone's parent space, before its own): a hit's flinch. Null: none. */
	void SetFlinchRotations(TSharedPtr<const TArray<TPair<FName, FQuat>>> Rotations) { FlinchRotations = MoveTemp(Rotations); }
	/** Bones that lag, bounce and swing on top of the pose (null: none). */
	void SetSpringBones(TSharedPtr<const FCESpringBoneSet> Set) { Springs = MoveTemp(Set); }
	/**
	 * Poses this mesh as Leader is posed, bone by bone by name (the rest pose for bones Leader doesn't have), then adds
	 * its own springs: for a part with bones of its own to move (a coat's cloth bones), which following Leader's pose
	 * outright would leave at rest. Null: back to animating itself.
	 */
	void SetFollow(class USkeletalMeshComponent* Leader) { FollowLeader = Leader; }

protected:
	virtual FAnimInstanceProxy* CreateAnimInstanceProxy() override { return new FCEAnimInstanceProxy(this); }

private:
	friend struct FCEAnimInstanceProxy;
	TSharedPtr<const FCEAnimClip> Requested;
	bool bRequestedLoop = true;
	float RequestedBlend = 0.25f;
	/** Bumped by each Play, so the proxy notices a replay of the same clip. */
	uint32 Request = 0;
	float PlayRate = 1.f;
	uint32 PoseBlendRequest = 0;
	float PoseBlendSeconds = 0.f;
	TSharedPtr<const TArray<TPair<FName, FTransform>>> CarriedPose;
	float CarrySeconds = 0.f;
	uint32 CarryRequest = 0;
	TSharedPtr<const FCEBehaviorPose> BehaviorPose;
	TSharedPtr<const TArray<FName>> BehaviorBones;
	TSharedPtr<const TArray<TPair<FName, FTransform3f>>> BoneScales;
	TArray<TPair<FName, FTransform3f>> BodyOffsets, AdjustmentOffsets;
	void CombineOffsets()
	{
		TArray<TPair<FName, FTransform3f>> All = BodyOffsets;
		All.Append(AdjustmentOffsets);
		BoneScales = MakeShared<const TArray<TPair<FName, FTransform3f>>>(MoveTemp(All));
	}
	TSharedPtr<const FCELookAtPose> LookAt;
	TSharedPtr<const TArray<TPair<FName, FQuat>>> BoneRotations;
	TSharedPtr<const TArray<TPair<FName, FQuat>>> FlinchRotations;
	TSharedPtr<const FCESpringBoneSet> Springs;
	TWeakObjectPtr<class USkeletalMeshComponent> FollowLeader;
	float LeftHandIK = 0.f;
	TSharedPtr<const FCEBoneChain> IKTargetChain;
};
