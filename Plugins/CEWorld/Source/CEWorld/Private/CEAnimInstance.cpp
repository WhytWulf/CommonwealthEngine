// SPDX-License-Identifier: MIT
#include "CEWorld/CEAnimInstance.h"
#include "TwoBoneIK.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEWorldLog.h"
#include "Animation/AnimNodeBase.h"
#include "BonePose.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<bool> CVarSpringBones(TEXT("ce.Physics.SpringBones"), true, TEXT("Secondary motion: body physics springs and cloth bone chains."));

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

FTransform FCEAnimClip::SampleRoot(float Time) const
{
	if (RootMotion.Num() < 2 || Duration <= 0.f) return FTransform::Identity;
	const float At = FMath::Clamp(Time / Duration, 0.f, 1.f) * float(RootMotion.Num() - 1);
	const int32 A = FMath::Min(int32(At), RootMotion.Num() - 1);
	const int32 B = FMath::Min(A + 1, RootMotion.Num() - 1);
	const FVector4f V = FMath::Lerp(RootMotion[A], RootMotion[B], At - float(A));
	const FVector4f& First = RootMotion[0];
	return FTransform(FRotator(0.0, double(V.W - First.W), 0.0), FVector(V.X - First.X, V.Y - First.Y, V.Z - First.Z));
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
	BoneScales = Instance->BoneScales;
	LookAt = Instance->LookAt;
	LeftHandIK = Instance->LeftHandIK;
	BoneRotations = Instance->BoneRotations;
	FlinchRotations = Instance->FlinchRotations;
	Springs = CVarSpringBones.GetValueOnGameThread() ? Instance->Springs : nullptr;
	LastDelta = DeltaSeconds;
	// Following a leader: its pose as it stands now (it ticks first), and its bones mapped to ours by name.
	USkeletalMeshComponent* Leader = Instance->FollowLeader.Get();
	const USkeletalMeshComponent* Own = Instance->GetSkelMeshComponent();
	bFollow = Leader && Leader->GetSkeletalMeshAsset() && Own && Own->GetSkeletalMeshAsset();
	if (bFollow)
	{
		FollowLocals = Leader->GetBoneSpaceTransforms();
		const void* LeaderMesh = Leader->GetSkeletalMeshAsset();
		const void* OwnMesh = Own->GetSkeletalMeshAsset();
		if (FollowMappedLeader != LeaderMesh || FollowMappedOwn != OwnMesh)
		{
			FollowMappedLeader = LeaderMesh;
			FollowMappedOwn = OwnMesh;
			const FReferenceSkeleton& LeaderRef = Leader->GetSkeletalMeshAsset()->GetRefSkeleton();
			const FReferenceSkeleton& OwnRef = Own->GetSkeletalMeshAsset()->GetRefSkeleton();
			FollowMap.SetNum(OwnRef.GetRawBoneNum());
			for (int32 i = 0; i < FollowMap.Num(); ++i) FollowMap[i] = LeaderRef.FindBoneIndex(OwnRef.GetBoneName(i));
		}
	}
	Behavior = Instance->BehaviorPose;
	if (Instance->PoseBlendRequest != SeenPoseBlendRequest)
	{
		SeenPoseBlendRequest = Instance->PoseBlendRequest;
		if (LastPose.Num() && Instance->PoseBlendSeconds > 0.f)
		{
			// (A fade already going on starts from where it's got to: the last pose shown includes it.)
			PoseSnapshot = LastPose;
			SnapTime = SnapLeft = Instance->PoseBlendSeconds;
		}
	}
	if (Instance->CarryRequest != SeenCarryRequest)
	{
		SeenCarryRequest = Instance->CarryRequest;
		PendingCarry = Instance->CarriedPose;
		PoseSnapshot.Reset();
		SnapTime = SnapLeft = Instance->CarrySeconds;
	}
	if (BehaviorBones != Instance->BehaviorBones || IKTargetChain != Instance->IKTargetChain)
	{
		BehaviorBones = Instance->BehaviorBones;
		IKTargetChain = Instance->IKTargetChain;
		BehaviorMappedFor = nullptr;
	}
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
	SnapLeft = FMath::Max(0.f, SnapLeft - DeltaSeconds);
	if (SnapLeft <= 0.f)
	{
		PoseSnapshot.Reset();
		PendingCarry.Reset();
	}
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

void FCEAnimInstanceProxy::MapBehavior(const FBoneContainer& Bones)
{
	const FReferenceSkeleton& RefSkeleton = Bones.GetReferenceSkeleton();
	const int32 NumBones = Bones.GetCompactPoseNumBones();
	if (BehaviorMappedFor == &RefSkeleton && BehaviorMappedBones == NumBones) return;
	BehaviorMappedFor = &RefSkeleton;
	BehaviorMappedBones = NumBones;
	ClipMaps.Reset();
	CompactToBehaviorBone.Init(INDEX_NONE, NumBones);
	for (int32 i = 0; i < NumBones && BehaviorBones; ++i)
	{
		const int32 Mesh = Bones.MakeMeshPoseIndex(FCompactPoseBoneIndex(i)).GetInt();
		CompactToBehaviorBone[i] = BehaviorBones->IndexOfByKey(RefSkeleton.GetBoneName(Mesh));
	}
	// The IK target and its ancestors the mesh hasn't, under the nearest one it has: extra slots after the compact bones.
	NumCompactMapped = NumBones;
	ExtraBones.Reset();
	ExtraLocals.Reset();
	if (IKTargetChain.IsValid() && BehaviorBones)
	{
		int32 Anchor = INDEX_NONE, AnchorAt = INDEX_NONE;
		for (int32 i = 0; i < IKTargetChain->Names.Num() && Anchor == INDEX_NONE; ++i)
		{
			const int32 Mesh = RefSkeleton.FindBoneIndex(IKTargetChain->Names[i]);
			const FCompactPoseBoneIndex Compact = Mesh == INDEX_NONE ? FCompactPoseBoneIndex(INDEX_NONE) : Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
			if (Compact.IsValid()) { Anchor = Compact.GetInt(); AnchorAt = i; }
		}
		for (int32 i = AnchorAt - 1; Anchor != INDEX_NONE && i >= 0; --i)
		{
			FExtraBone& E = ExtraBones.AddDefaulted_GetRef();
			E.Name = IKTargetChain->Names[i];
			E.Parent = ExtraBones.Num() == 1 ? Anchor : -2 - (ExtraBones.Num() - 2);
			E.Rest = IKTargetChain->Rest[i];
			CompactToBehaviorBone.Add(BehaviorBones->IndexOfByKey(E.Name));
		}
	}
}

namespace
{
	TAutoConsoleVariable<FString> CVarSkipAdditive(TEXT("ce.Anim.SkipAdditive"), TEXT(""), TEXT("Debug: leave out additive clips whose file name contains this."));
	TAutoConsoleVariable<bool> CVarLogAdditive(TEXT("ce.Anim.LogAdditive"), false, TEXT("Debug: log each additive clip laid over a pose, its mode and the biggest change it makes."));
	TAutoConsoleVariable<bool> CVarAdditiveClips(TEXT("ce.Anim.AdditiveClips"), true, TEXT("Lay additive clips (the binding's blend hint) over the pose; off: leave them out."));

	/** Lays an additive clip's change over a pose, by Weight (0..1). */
	void ApplyAdditive(FTransform& Base, const FTransform& Delta, float Weight, uint8 Mode)
	{
		FQuat R = Delta.GetRotation();
		const double Size = R.SizeSquared();
		if (!(Size > 1e-8) || Delta.ContainsNaN()) return; // a track with nothing in it
		R *= 1.0 / FMath::Sqrt(Size);
		const FQuat D = FQuat::Slerp(FQuat::Identity, R, double(Weight)).GetNormalized();
		const FQuat Q = Mode == 1 ? D * Base.GetRotation() : Base.GetRotation() * D;
		Base.SetRotation(Q.GetNormalized());
		Base.SetTranslation(Base.GetTranslation() + Delta.GetTranslation() * double(Weight));
		Base.SetScale3D(Base.GetScale3D() * FMath::Lerp(FVector::OneVector, Delta.GetScale3D(), double(Weight)));
	}
}

uint8 FCEAnimInstanceProxy::AdditiveModeOf(int32 Index, int32 Depth) const
{
	if (!Behavior->Nodes.IsValidIndex(Index) || Depth > 64) return 0;
	const FCEBehaviorPose::FNode& N = Behavior->Nodes[Index];
	switch (N.Kind)
	{
	case FCEBehaviorPose::EKind::Clip:
		return N.Clip ? N.Clip->AdditiveMode : 0;
	case FCEBehaviorPose::EKind::Blend:
	case FCEBehaviorPose::EKind::Layers:
	{
		// Additive when everything in it is.
		uint8 Mode = 0;
		for (int32 i = 0; i < N.NumInputs; ++i)
		{
			const uint8 M = AdditiveModeOf(Behavior->Inputs[N.FirstInput + i].Node, Depth + 1);
			if (M == 0) return 0;
			Mode = M;
		}
		return Mode;
	}
	default:
		return 0;
	}
}

void FCEAnimInstanceProxy::EvaluateBehavior(int32 Index, const FBoneContainer& Bones, const TArray<FTransform>& Ref, TArray<FTransform>& Out,
	TArray<bool>& Animated, int32 Depth)
{
	const int32 NumBones = Ref.Num();
	// An additive part of the tree gives changes, not a pose: nothing changes where it doesn't move a bone.
	const bool bDelta = AdditiveModeOf(Index, Depth) != 0;
	if (bDelta) Out.Init(FTransform::Identity, NumBones);
	else Out = Ref;
	Animated.Init(false, NumBones);
	if (!Behavior->Nodes.IsValidIndex(Index) || Depth > 64) return;
	const FCEBehaviorPose::FNode& N = Behavior->Nodes[Index];
	switch (N.Kind)
	{
	case FCEBehaviorPose::EKind::RefPose:
		Animated.Init(true, NumBones);
		return;
	case FCEBehaviorPose::EKind::Clip:
	{
		if (!N.Clip || N.Clip->NumFrames == 0) return;
		TArray<int32>* Map = ClipMaps.Find(N.Clip.Get());
		if (!Map || Map->Num() != NumBones)
		{
			Map = &ClipMaps.Add(N.Clip.Get());
			Map->Init(INDEX_NONE, NumBones);
			const FReferenceSkeleton& RefSkeleton = Bones.GetReferenceSkeleton();
			for (int32 Track = 0; Track < N.Clip->TrackBones.Num(); ++Track)
			{
				const int32 Mesh = RefSkeleton.FindBoneIndex(N.Clip->TrackBones[Track]);
				if (Mesh == INDEX_NONE)
				{
					UE_LOG(LogCEWorld, VeryVerbose, TEXT("Clip track %s: no such bone (of %d)"), *N.Clip->TrackBones[Track].ToString(), RefSkeleton.GetNum());
					continue;
				}
				const FCompactPoseBoneIndex Compact = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
				if (Compact.IsValid() && Compact.GetInt() < NumBones) (*Map)[Compact.GetInt()] = Track;
			}
			// The extra slots (bones the mesh hasn't), by name.
			for (int32 e = 0; e < ExtraBones.Num() && NumCompactMapped + e < NumBones; ++e)
			{
				const int32 Track = N.Clip->TrackBones.IndexOfByKey(ExtraBones[e].Name);
				if (Track != INDEX_NONE) (*Map)[NumCompactMapped + e] = Track;
			}
		}
		for (int32 b = 0; b < NumBones; ++b)
		{
			if ((*Map)[b] == INDEX_NONE) continue;
			Out[b] = N.Clip->Sample((*Map)[b], N.Time);
			Animated[b] = true;
		}
		return;
	}
	case FCEBehaviorPose::EKind::Blend:
	case FCEBehaviorPose::EKind::Layers:
	{
		auto BoneWeight = [&](const FCEBehaviorPose::FInput& In, int32 Bone)
		{
			if (In.BoneWeights == INDEX_NONE) return In.Weight;
			const TArray<float>& W = Behavior->BoneWeights[In.BoneWeights];
			const int32 Havok = CompactToBehaviorBone.IsValidIndex(Bone) ? CompactToBehaviorBone[Bone] : INDEX_NONE;
			return In.Weight * (W.IsValidIndex(Havok) ? W[Havok] : 0.f);
		};
		TArray<FTransform> Input;
		TArray<bool> InputAnimated;
		// In a pose (not itself additive), additive inputs are laid over what the others make, by their weight.
		auto LayAdditive = [&](const FCEBehaviorPose::FInput& In, uint8 Mode)
		{
			const FCEBehaviorPose::FNode& Laid = Behavior->Nodes[In.Node];
			const FString Skip = CVarSkipAdditive.GetValueOnAnyThread();
			if (!Skip.IsEmpty() && Laid.Kind == FCEBehaviorPose::EKind::Clip && Laid.Clip && FPaths::GetBaseFilename(Laid.Clip->Path).Contains(Skip)) return;
			EvaluateBehavior(In.Node, Bones, Ref, Input, InputAnimated, Depth + 1);
			if (CVarLogAdditive.GetValueOnAnyThread())
			{
				double Most = 0.0;
				TArray<TPair<double, int32>> Turns;
				for (int32 b = 0; b < NumBones; ++b)
				{
					if (!InputAnimated[b]) continue;
					Most = FMath::Max(Most, Input[b].GetTranslation().Size());
					Turns.Emplace(FMath::RadiansToDegrees(Input[b].GetRotation().GetNormalized().GetAngle()), b);
				}
				Turns.Sort([](const TPair<double, int32>& A, const TPair<double, int32>& B) { return A.Key > B.Key; });
				FString Top;
				for (int32 i = 0; i < Turns.Num() && i < 5; ++i)
				{
					if (Turns[i].Value >= NumCompactMapped) continue;
					const FCompactPoseBoneIndex Compact(Turns[i].Value);
					Top += FString::Printf(TEXT(" %s %.1f° (move %.2f)"), *Bones.GetReferenceSkeleton().GetBoneName(Bones.MakeMeshPoseIndex(Compact).GetInt()).ToString(), Turns[i].Key, Input[Turns[i].Value].GetTranslation().Size());
				}
				UE_LOG(LogCEWorld, Log, TEXT("Additive: %s mode %d, biggest move %.2f; most turned:%s"), Laid.Kind == FCEBehaviorPose::EKind::Clip && Laid.Clip ? *FPaths::GetBaseFilename(Laid.Clip->Path) : TEXT("(blend)"), Mode, Most, *Top);
			}
			for (int32 b = 0; b < NumBones; ++b)
			{
				const float Alpha = InputAnimated[b] ? FMath::Clamp(BoneWeight(In, b), 0.f, 1.f) : 0.f;
				if (Alpha <= 0.f) continue;
				ApplyAdditive(Out[b], Input[b], Alpha, Mode);
				Animated[b] = true;
			}
		};
		if (N.Kind == FCEBehaviorPose::EKind::Layers)
		{
			for (int32 i = 0; i < N.NumInputs; ++i)
			{
				const FCEBehaviorPose::FInput& In = Behavior->Inputs[N.FirstInput + i];
				const uint8 Mode = bDelta ? 0 : AdditiveModeOf(In.Node, Depth + 1);
				if (Mode != 0)
				{
					if (CVarAdditiveClips.GetValueOnAnyThread()) LayAdditive(In, Mode);
					continue;
				}
				EvaluateBehavior(In.Node, Bones, Ref, i == 0 ? Out : Input, i == 0 ? Animated : InputAnimated, Depth + 1);
				if (i == 0) continue;
				for (int32 b = 0; b < NumBones; ++b)
				{
					const float Alpha = InputAnimated[b] ? FMath::Clamp(BoneWeight(In, b), 0.f, 1.f) : 0.f;
					if (Alpha <= 0.f) continue;
					Out[b].BlendWith(Input[b], Alpha);
					Animated[b] = true;
				}
			}
			return;
		}
		// Blend: every (non-additive) input weighs in on every bone by weight times its bone weight; per bone, normalised.
		TArray<FVector> Translation;
		TArray<FVector4> Rotation;
		TArray<FVector> Scale;
		TArray<float> Total;
		Translation.Init(FVector::ZeroVector, NumBones);
		Rotation.Init(FVector4(0, 0, 0, 0), NumBones);
		Scale.Init(FVector::ZeroVector, NumBones);
		Total.Init(0.f, NumBones);
		TArray<FQuat> First;
		TArray<TPair<int32, uint8>, TInlineAllocator<4>> Additive;
		for (int32 i = 0; i < N.NumInputs; ++i)
		{
			const FCEBehaviorPose::FInput& In = Behavior->Inputs[N.FirstInput + i];
			const uint8 Mode = bDelta ? 0 : AdditiveModeOf(In.Node, Depth + 1);
			if (Mode != 0)
			{
				if (CVarAdditiveClips.GetValueOnAnyThread()) Additive.Emplace(N.FirstInput + i, Mode);
				continue;
			}
			EvaluateBehavior(In.Node, Bones, Ref, Input, InputAnimated, Depth + 1);
			if (First.IsEmpty()) { First.SetNum(NumBones); for (int32 b = 0; b < NumBones; ++b) First[b] = Input[b].GetRotation(); }
			for (int32 b = 0; b < NumBones; ++b)
			{
				const float W = InputAnimated[b] ? BoneWeight(In, b) : 0.f;
				if (W <= 0.f) continue;
				FQuat Q = Input[b].GetRotation();
				if ((Q | First[b]) < 0.0) Q = -Q;
				Translation[b] += Input[b].GetTranslation() * W;
				Rotation[b] += FVector4(Q.X, Q.Y, Q.Z, Q.W) * W;
				Scale[b] += Input[b].GetScale3D() * W;
				Total[b] += W;
			}
		}
		for (int32 b = 0; b < NumBones; ++b)
		{
			if (Total[b] <= KINDA_SMALL_NUMBER) continue; // no input moves it: rest pose (or no change)
			Animated[b] = true;
			const FVector4 R = Rotation[b] / Total[b];
			FQuat Q(R.X, R.Y, R.Z, R.W);
			Q.Normalize();
			Out[b] = FTransform(Q, Translation[b] / Total[b], Scale[b] / Total[b]);
		}
		for (const TPair<int32, uint8>& A : Additive) LayAdditive(Behavior->Inputs[A.Key], A.Value);
		return;
	}
	default:
		return;
	}
}

void FCEAnimInstanceProxy::ApplyLookAt(FPoseContext& Output) const
{
	// Each bone in turn (parents first), so a head turns by what its neck left: its facing axis yawed about the body's
	// up and pitched, towards the target, as far as its limits allow, by its weight.
	const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
	const FReferenceSkeleton& Ref = Bones.GetReferenceSkeleton();
	const FVector Target = GetComponentTransform().InverseTransformPosition(LookAt->Target);
	for (const FCELookAtPose::FBone& B : LookAt->Bones)
	{
		if (B.Weight <= 0.001f) continue;
		const int32 Mesh = Ref.FindBoneIndex(B.Name);
		if (Mesh == INDEX_NONE) continue;
		const FCompactPoseBoneIndex Index = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
		if (!Index.IsValid()) continue;
		FCSPose<FCompactPose> CS;
		CS.InitPose(Output.Pose);
		const FTransform Bone = CS.GetComponentSpaceTransform(Index);
		const FCompactPoseBoneIndex Parent = Output.Pose.GetParentBoneIndex(Index);
		const FQuat ParentRotation = Parent.IsValid() ? CS.GetComponentSpaceTransform(Parent).GetRotation() : FQuat::Identity;
		// The graph's facing axis is in the game's bone space; bones here are mirrored in Y (CECoordinates.h). Taken
		// as it is, a head facing +Y in game would face backwards here, and turn away from whoever it looks at.
		const FVector Facing = Bone.TransformVectorNoScale(FVector(CEWorld::ToUnrealDirection(B.Forward))).GetSafeNormal();
		const FVector Want = (Target - Bone.GetLocation()).GetSafeNormal();
		if (Facing.IsNearlyZero() || Want.IsNearlyZero()) continue;
		// Unreal's yaw grows to the right (+Y).
		const double YawNow = FMath::Atan2(Facing.Y, Facing.X), YawWant = FMath::Atan2(Want.Y, Want.X);
		const double Yaw = FMath::Clamp(FMath::RadiansToDegrees(FMath::UnwindRadians(YawWant - YawNow)), -double(B.Left), double(B.Right));
		const double Pitch = FMath::Clamp(FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(Want.Z, -1.0, 1.0)) - FMath::Asin(FMath::Clamp(Facing.Z, -1.0, 1.0))),
			-double(B.Down), double(B.Up));
		const FQuat Turn(FVector::UpVector, FMath::DegreesToRadians(Yaw * B.Weight));
		const FVector Turned = Turn.RotateVector(Facing);
		const FVector Axis = FVector::CrossProduct(Turned, FVector::UpVector).GetSafeNormal();
		const FQuat Tilt = Axis.IsNearlyZero() ? FQuat::Identity : FQuat(Axis, FMath::DegreesToRadians(Pitch * B.Weight));
		const FQuat Rotation = Tilt * Turn * Bone.GetRotation();
		Output.Pose[Index].SetRotation((ParentRotation.Inverse() * Rotation).GetNormalized());
	}
}

void FCEAnimInstanceProxy::ApplyLeftHandIK(FPoseContext& Output) const
{
	// The game's hand IK: the weapon's assembly pose puts WeaponIKTargetL where that gun's foregrip is, and the left arm
	// (upper arm, forearm, hand) is bent to reach it, the elbow bending the way the animation has it, the hand turned to
	// the target's orientation.
	const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
	const FReferenceSkeleton& Ref = Bones.GetReferenceSkeleton();
	auto Find = [&](const TCHAR* Name)
	{
		const int32 Mesh = Ref.FindBoneIndex(FName(Name));
		return Mesh == INDEX_NONE ? FCompactPoseBoneIndex(INDEX_NONE) : Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
	};
	const FCompactPoseBoneIndex Upper = Find(TEXT("LArm_UpperArm")), Fore = Find(TEXT("LArm_ForeArm1")), Hand = Find(TEXT("LArm_Hand"));
	if (!Upper.IsValid() || !Fore.IsValid() || !Hand.IsValid()) return;
	FCSPose<FCompactPose> CS;
	CS.InitPose(Output.Pose);
	// The target: the mesh's own bone if it has one, else built up from the extra slots the graph's pose carried.
	FTransform TargetCS;
	const FCompactPoseBoneIndex Target = Find(TEXT("WeaponIKTargetL"));
	if (Target.IsValid()) TargetCS = CS.GetComponentSpaceTransform(Target);
	else
	{
		if (ExtraLocals.Num() != ExtraBones.Num() || ExtraBones.IsEmpty() || ExtraBones.Last().Name != FName(TEXT("WeaponIKTargetL"))) return;
		TArray<FTransform, TInlineAllocator<8>> ExtraCS;
		for (int32 e = 0; e < ExtraBones.Num(); ++e)
		{
			const int32 P = ExtraBones[e].Parent;
			const FTransform Parent = P >= 0 ? CS.GetComponentSpaceTransform(FCompactPoseBoneIndex(P)) : ExtraCS[-2 - P];
			ExtraCS.Add(ExtraLocals[e] * Parent);
		}
		TargetCS = ExtraCS.Last();
	}
	FTransform UpperCS = CS.GetComponentSpaceTransform(Upper), ForeCS = CS.GetComponentSpaceTransform(Fore), HandCS = CS.GetComponentSpaceTransform(Hand);
	static const IConsoleVariable* IKLog = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Anim.LeftHandIKLog"));
	static int32 LogCount = 0;
	if (IKLog && IKLog->GetBool() && (++LogCount % 120) == 0)
	{
		const FCompactPoseBoneIndex Weapon = Find(TEXT("Weapon"));
		const FVector InWeapon = Weapon.IsValid() ? CS.GetComponentSpaceTransform(Weapon).InverseTransformPosition(TargetCS.GetLocation()) : FVector::ZeroVector;
		const FVector HandInWeapon = Weapon.IsValid() ? CS.GetComponentSpaceTransform(Weapon).InverseTransformPosition(HandCS.GetLocation()) : FVector::ZeroVector;
		UE_LOG(LogCEWorld, Log, TEXT("Hand IK: weight %.2f, hand %.1f cm from the target; target in weapon space %s, hand %s"), LeftHandIK,
			FVector::Dist(TargetCS.GetLocation(), HandCS.GetLocation()), *InWeapon.ToCompactString(), *HandInWeapon.ToCompactString());
	}
	// A target that isn't near the hand isn't a grip (a clip that doesn't place it): left as it is.
	if (FVector::Dist(TargetCS.GetLocation(), HandCS.GetLocation()) > 60.0) return;
	const FVector Root = UpperCS.GetLocation(), Elbow = ForeCS.GetLocation(), Wrist = HandCS.GetLocation();
	const FVector Bend = Elbow + (Elbow - 0.5 * (Root + Wrist));
	const FVector Goal = FMath::Lerp(Wrist, TargetCS.GetLocation(), double(LeftHandIK));
	const FQuat HandGoal = FQuat::Slerp(HandCS.GetRotation(), TargetCS.GetRotation(), double(LeftHandIK));
	AnimationCore::SolveTwoBoneIK(UpperCS, ForeCS, HandCS, Bend, Goal, false, 1.0, 1.0);
	HandCS.SetLocation(Goal);
	HandCS.SetRotation(HandGoal.GetNormalized());
	// Parents first; each bone's children keep their own local pose (the forearm twists follow the forearm).
	TArray<FBoneTransform> Solved;
	Solved.Emplace(Upper, UpperCS);
	Solved.Emplace(Fore, ForeCS);
	Solved.Emplace(Hand, HandCS);
	CS.SafeSetCSBoneTransforms(Solved);
	FCSPose<FCompactPose>::ConvertComponentPosesToLocalPoses(MoveTemp(CS), Output.Pose);
}

bool FCEAnimInstanceProxy::Evaluate(FPoseContext& Output)
{
	if (bFollow)
	{
		// The leader's pose (its body shape, look-at and all), bone by bone; then only our own springs.
		Output.ResetToRefPose();
		const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
		for (const FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex())
		{
			const int32 Mesh = Bones.MakeMeshPoseIndex(Index).GetInt();
			const int32 From = FollowMap.IsValidIndex(Mesh) ? FollowMap[Mesh] : INDEX_NONE;
			if (FollowLocals.IsValidIndex(From)) Output.Pose[Index] = FollowLocals[From];
		}
		if (Springs.IsValid()) SpringSim.Apply(*Springs, Output.Pose, GetComponentTransform(), LastDelta);
		return true;
	}
	const bool bResult = EvaluateAnimation(Output);
	if (BoneRotations.IsValid() && BoneRotations->Num())
	{
		const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
		const void* RotationSkeleton = &Bones.GetReferenceSkeleton();
		if (RotationsMappedList != BoneRotations.Get() || RotationsMappedFor != RotationSkeleton || RotationsMappedBones != Output.Pose.GetNumBones())
		{
			RotationsMappedList = BoneRotations.Get();
			RotationsMappedFor = RotationSkeleton;
			RotationsMappedBones = Output.Pose.GetNumBones();
			CompactBoneRotations.Reset();
			for (const TPair<FName, FQuat>& R : *BoneRotations)
			{
				const int32 Mesh = Bones.GetReferenceSkeleton().FindBoneIndex(R.Key);
				const FCompactPoseBoneIndex Compact = Mesh == INDEX_NONE ? FCompactPoseBoneIndex(INDEX_NONE) : Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
				if (Compact.IsValid()) CompactBoneRotations.Emplace(Compact.GetInt(), R.Value);
			}
		}
		for (const TPair<int32, FQuat>& R : CompactBoneRotations) Output.Pose[FCompactPoseBoneIndex(R.Key)].SetRotation(R.Value);
	}
	if (FlinchRotations.IsValid() && FlinchRotations->Num())
	{
		// (A few bones for a moment: looked up each frame.)
		const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
		for (const TPair<FName, FQuat>& R : *FlinchRotations)
		{
			const int32 Mesh = Bones.GetReferenceSkeleton().FindBoneIndex(R.Key);
			const FCompactPoseBoneIndex Compact = Mesh == INDEX_NONE ? FCompactPoseBoneIndex(INDEX_NONE) : Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
			if (!Compact.IsValid()) continue;
			FTransform& T = Output.Pose[Compact];
			T.SetRotation((R.Value * T.GetRotation()).GetNormalized());
		}
	}
	if (LookAt.IsValid() && LookAt->Bones.Num()) ApplyLookAt(Output);
	if (LeftHandIK > 0.001f) ApplyLeftHandIK(Output);
	if (BoneScales.IsValid() && BoneScales->Num())
	{
		const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
		const void* ScaleSkeleton = Bones.GetSkeletonAsset();
		if (ScalesMappedFor != ScaleSkeleton || ScalesMappedBones != Output.Pose.GetNumBones() || ScalesMappedList != BoneScales.Get())
		{
			ScalesMappedFor = ScaleSkeleton;
			ScalesMappedBones = Output.Pose.GetNumBones();
			ScalesMappedList = BoneScales.Get();
			CompactBoneScales.Reset();
			const FReferenceSkeleton& Ref = Bones.GetReferenceSkeleton();
			for (const TPair<FName, FTransform3f>& Offset : *BoneScales)
			{
				// Face regions name the bones "bone_C_Nose"; skeletons have them as "skin_bone_C_Nose".
				int32 Mesh = Ref.FindBoneIndex(Offset.Key);
				if (Mesh == INDEX_NONE) Mesh = Ref.FindBoneIndex(FName(*(TEXT("skin_") + Offset.Key.ToString())));
				if (Mesh == INDEX_NONE) continue;
				const FCompactPoseBoneIndex Compact = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
				if (!Compact.IsValid()) continue;
				// Face sculpt moves, turns and scales are in each face bone's own frame (its z out of the skin: cheeks
				// puff out along it, ears turn about its y); the pose adds offsets in the parent's frame, so the move and
				// turn are taken into it through the bone's rest orientation. (Face region bones are named "bone_...";
				// the race's body scales need nothing.)
				FTransform Local(Offset.Value);
				if (Offset.Key.ToString().StartsWith(TEXT("bone_")))
				{
					const FQuat Own = Ref.GetRefBonePose()[Mesh].GetRotation();
					Local.SetTranslation(Own.RotateVector(Local.GetTranslation()));
					Local.SetRotation((Own * Local.GetRotation() * Own.Inverse()).GetNormalized());
				}
				CompactBoneScales.Emplace(Compact.GetInt(), Local);
			}
		}
		for (const TPair<int32, FTransform>& Offset : CompactBoneScales)
		{
			FTransform& T = Output.Pose[FCompactPoseBoneIndex(Offset.Key)];
			T.SetTranslation(T.GetTranslation() + Offset.Value.GetTranslation());
			T.SetRotation((Offset.Value.GetRotation() * T.GetRotation()).GetNormalized());
			T.SetScale3D(T.GetScale3D() * Offset.Value.GetScale3D());
		}
	}
	if (Springs.IsValid()) SpringSim.Apply(*Springs, Output.Pose, GetComponentTransform(), LastDelta);
	return bResult;
}

bool FCEAnimInstanceProxy::EvaluateAnimation(FPoseContext& Output)
{
	if (PendingCarry.IsValid())
	{
		// The pose carried over, onto this skeleton's bones (the rest of them from rest).
		Output.ResetToRefPose();
		const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
		const FReferenceSkeleton& RefSkeleton = Bones.GetReferenceSkeleton();
		PoseSnapshot.SetNum(Output.Pose.GetNumBones());
		for (const FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex()) PoseSnapshot[Index.GetInt()] = Output.Pose[Index];
		for (const TPair<FName, FTransform>& Bone : *PendingCarry)
		{
			const int32 Mesh = RefSkeleton.FindBoneIndex(Bone.Key);
			if (Mesh == INDEX_NONE) continue;
			const FCompactPoseBoneIndex Compact = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
			if (Compact.IsValid()) PoseSnapshot[Compact.GetInt()] = Bone.Value;
		}
		PendingCarry.Reset();
	}
	if (Behavior.IsValid() && Behavior->Nodes.IsValidIndex(Behavior->Root))
	{
		Output.ResetToRefPose();
		const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
		MapBehavior(Bones);
		TArray<FTransform> Ref, Pose;
		TArray<bool> Animated;
		Ref.SetNum(Output.Pose.GetNumBones());
		for (const FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex()) Ref[Index.GetInt()] = Output.Pose[Index];
		const int32 NumCompact = Ref.Num();
		const bool bExtras = ExtraBones.Num() && NumCompactMapped == NumCompact;
		if (bExtras) for (const FExtraBone& E : ExtraBones) Ref.Add(E.Rest);
		EvaluateBehavior(Behavior->Root, Bones, Ref, Pose, Animated, 0);
		// The extra slots kept apart (for the hand IK); the mesh's own bones are the pose.
		if (bExtras && Pose.Num() == Ref.Num())
		{
			ExtraLocals.SetNum(ExtraBones.Num());
			for (int32 e = 0; e < ExtraBones.Num(); ++e) ExtraLocals[e] = Pose[NumCompact + e];
		}
		else ExtraLocals.Reset();
		Pose.SetNum(NumCompact);
		// After a jump: from the pose shown before it, eased.
		if (SnapLeft > 0.f && SnapTime > 0.f && PoseSnapshot.Num() == Pose.Num())
		{
			const float L = FMath::Clamp(SnapLeft / SnapTime, 0.f, 1.f);
			const double Old = double(L * L * (3.f - 2.f * L));
			for (int32 i = 0; i < Pose.Num(); ++i)
			{
				FTransform& To = Pose[i];
				const FTransform& From = PoseSnapshot[i];
				To.SetTranslation(FMath::Lerp(To.GetTranslation(), From.GetTranslation(), Old));
				To.SetRotation(FQuat::Slerp(To.GetRotation(), From.GetRotation(), Old));
				To.SetScale3D(FMath::Lerp(To.GetScale3D(), From.GetScale3D(), Old));
			}
		}
		for (const FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex()) Output.Pose[Index] = Pose[Index.GetInt()];
		LastPose = MoveTemp(Pose);
		return true;
	}
	// No behaviour pose for a moment (the graph being rebuilt): the last one holds while the fade lasts, not the rest pose.
	if (SnapLeft > 0.f && PoseSnapshot.Num() == Output.Pose.GetNumBones())
	{
		for (const FCompactPoseBoneIndex Index : Output.Pose.ForEachBoneIndex()) Output.Pose[Index] = PoseSnapshot[Index.GetInt()];
		return true;
	}
	LastPose.Reset();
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

TArray<TPair<FName, FTransform>> UCEAnimInstance::GetShownPose()
{
	TArray<TPair<FName, FTransform>> Out;
	FCEAnimInstanceProxy& Proxy = GetProxyOnGameThread<FCEAnimInstanceProxy>();
	const FBoneContainer& Bones = Proxy.GetRequiredBones();
	// Mid-fade (or holding through a rebuild), what's shown includes the snapshot: the last pose has it blended in.
	const TArray<FTransform>& Shown = Proxy.LastPose.Num() ? Proxy.LastPose : Proxy.PoseSnapshot;
	if (!Bones.IsValid() || Shown.Num() != Bones.GetCompactPoseNumBones()) return Out;
	const FReferenceSkeleton& RefSkeleton = Bones.GetReferenceSkeleton();
	Out.Reserve(Shown.Num());
	for (int32 i = 0; i < Shown.Num(); ++i)
	{
		const FMeshPoseBoneIndex Mesh = Bones.MakeMeshPoseIndex(FCompactPoseBoneIndex(i));
		if (RefSkeleton.IsValidIndex(Mesh.GetInt())) Out.Emplace(RefSkeleton.GetBoneName(Mesh.GetInt()), Shown[i]);
	}
	return Out;
}
