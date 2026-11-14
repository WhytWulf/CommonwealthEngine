// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "CEAnimInstance.generated.h"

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

	/** Track poses at Time (seconds, wrapped when looping), interpolated between frames. */
	FTransform Sample(int32 Track, float Time) const;
};

/** Runs on animation worker threads: plays the current clip, crossfading from the last one. */
struct CEWORLD_API FCEAnimInstanceProxy : public FAnimInstanceProxy
{
	FCEAnimInstanceProxy() = default;
	explicit FCEAnimInstanceProxy(UAnimInstance* Instance) : FAnimInstanceProxy(Instance) {}

	virtual void PreUpdate(UAnimInstance* InAnimInstance, float DeltaSeconds) override;
	virtual void Update(float DeltaSeconds) override;
	virtual bool Evaluate(FPoseContext& Output) override;

private:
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
	float BlendTime = 0.f;
	float BlendLeft = 0.f;
	float PlayRate = 1.f;
	uint32 SeenRequest = 0;
	void Map(FPlaying& Playing, const FReferenceSkeleton& RefSkeleton);
	bool Pose(FPlaying& Playing, FPoseContext& Output);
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
};
