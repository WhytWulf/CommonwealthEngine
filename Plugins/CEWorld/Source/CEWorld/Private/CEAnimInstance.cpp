// SPDX-License-Identifier: MIT
#include "CEWorld/CEAnimInstance.h"
#include "Animation/AnimNodeBase.h"
#include "BonePose.h"

FTransform FCEAnimClip::Sample(int32 Track, float Time) const
{
	const int32 NumTracks = TrackBones.Num();
	if (NumFrames <= 0 || !TrackBones.IsValidIndex(Track)) return FTransform::Identity;
	const float Frame = FMath::Clamp(Time / FrameDuration, 0.f, float(NumFrames - 1));
	const int32 A = FMath::Min(int32(Frame), NumFrames - 1);
	const int32 B = FMath::Min(A + 1, NumFrames - 1);
	const float Alpha = Frame - float(A);
	const FTransform& TA = Frames[A * NumTracks + Track];
	if (A == B || Alpha <= 0.f) return TA;
	const FTransform& TB = Frames[B * NumTracks + Track];
	FTransform Out;
	Out.SetTranslation(FMath::Lerp(TA.GetTranslation(), TB.GetTranslation(), double(Alpha)));
	Out.SetRotation(FQuat::Slerp(TA.GetRotation(), TB.GetRotation(), double(Alpha)));
	Out.SetScale3D(FMath::Lerp(TA.GetScale3D(), TB.GetScale3D(), double(Alpha)));
	return Out;
}

void UCEAnimInstance::Play(const TSharedPtr<const FCEAnimClip>& Clip, bool bLoop, float BlendSeconds)
{
	Requested = Clip;
	bRequestedLoop = bLoop;
	RequestedBlend = BlendSeconds;
	++Request;
}

void FCEAnimInstanceProxy::PreUpdate(UAnimInstance* InAnimInstance, float DeltaSeconds)
{
	FAnimInstanceProxy::PreUpdate(InAnimInstance, DeltaSeconds);
	const UCEAnimInstance* Instance = CastChecked<UCEAnimInstance>(InAnimInstance);
	PlayRate = Instance->PlayRate;
	if (Instance->Request != SeenRequest)
	{
		SeenRequest = Instance->Request;
		Previous = MoveTemp(Current);
		Current = FPlaying();
		Current.Clip = Instance->Requested;
		Current.bLoop = Instance->bRequestedLoop;
		BlendTime = Previous.Clip.IsValid() ? Instance->RequestedBlend : 0.f;
		BlendLeft = BlendTime;
	}
}

void FCEAnimInstanceProxy::Update(float DeltaSeconds)
{
	auto Advance = [Step = DeltaSeconds * PlayRate](FPlaying& P)
	{
		if (!P.Clip.IsValid() || P.Clip->Duration <= 0.f) return;
		P.Time += Step;
		P.Time = P.bLoop ? FMath::Fmod(P.Time, P.Clip->Duration) : FMath::Min(P.Time, P.Clip->Duration);
	};
	Advance(Current);
	Advance(Previous);
	BlendLeft = FMath::Max(0.f, BlendLeft - DeltaSeconds);
	if (BlendLeft <= 0.f) Previous = FPlaying();
}

void FCEAnimInstanceProxy::Map(FPlaying& Playing, const FReferenceSkeleton& RefSkeleton)
{
	if (Playing.MappedFor == &RefSkeleton) return;
	Playing.MappedFor = &RefSkeleton;
	Playing.BoneToTrack.Init(INDEX_NONE, RefSkeleton.GetNum());
	for (int32 Track = 0; Track < Playing.Clip->TrackBones.Num(); ++Track)
	{
		const int32 Bone = RefSkeleton.FindBoneIndex(Playing.Clip->TrackBones[Track]);
		if (Bone != INDEX_NONE) Playing.BoneToTrack[Bone] = Track;
	}
}

bool FCEAnimInstanceProxy::Pose(FPlaying& Playing, FPoseContext& Output)
{
	Output.ResetToRefPose();
	if (!Playing.Clip.IsValid() || Playing.Clip->NumFrames == 0) return false;
	const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
	Map(Playing, Bones.GetReferenceSkeleton());
	for (const FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex())
	{
		const int32 Mesh = Bones.MakeMeshPoseIndex(Index).GetInt();
		const int32 Track = Playing.BoneToTrack.IsValidIndex(Mesh) ? Playing.BoneToTrack[Mesh] : INDEX_NONE;
		if (Track != INDEX_NONE) Output.Pose[Index] = Playing.Clip->Sample(Track, Playing.Time);
	}
	return true;
}

bool FCEAnimInstanceProxy::Evaluate(FPoseContext& Output)
{
	if (!Pose(Current, Output)) return true; // rest pose
	if (Previous.Clip.IsValid() && BlendTime > 0.f && BlendLeft > 0.f)
	{
		FPoseContext From(Output);
		Pose(Previous, From);
		const float Alpha = BlendLeft / BlendTime; // weight of the old pose
		for (const FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex())
		{
			FTransform& To = Output.Pose[Index];
			const FTransform& Old = From.Pose[Index];
			To.SetTranslation(FMath::Lerp(To.GetTranslation(), Old.GetTranslation(), double(Alpha)));
			To.SetRotation(FQuat::Slerp(To.GetRotation(), Old.GetRotation(), double(Alpha)));
			To.SetScale3D(FMath::Lerp(To.GetScale3D(), Old.GetScale3D(), double(Alpha)));
		}
	}
	return true;
}
