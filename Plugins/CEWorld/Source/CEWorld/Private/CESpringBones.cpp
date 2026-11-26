// SPDX-License-Identifier: MIT
// Secondary motion on top of the animation (see CESpringBones.h): body physics configs' springs and cloth bone chains.
// Our own model, driven by the configs' settings as data; nothing of the game's or a plugin's simulation is used.
#include "CEWorld/CESpringBones.h"
#include "CEWorld/CECoordinates.h"
#include "HAL/IConsoleManager.h"
#include "ReferenceSkeleton.h"
#include "CEWorld/CEWorldLog.h"

static TAutoConsoleVariable<float> CVarOcbpStiffness(TEXT("ce.Physics.OcbpStiffnessScale"), 33.f,
	TEXT("A body physics config's stiffness to our spring's pull (1/s²): 33 makes 7.5 bounce about 2.5 times a second."));
static TAutoConsoleVariable<float> CVarOcbpDamping(TEXT("ce.Physics.OcbpDampingScale"), 5.f, TEXT("A body physics config's damping to ours (1/s)."));
static TAutoConsoleVariable<float> CVarOcbpRotation(TEXT("ce.Physics.OcbpRotationScale"), 4.f, TEXT("A body physics config's rotational factors to how far the bone turns with its trail."));
static TAutoConsoleVariable<float> CVarClothStiffness(TEXT("ce.Physics.ClothStiffness"), 30.f, TEXT("Cloth chains: pull back to the animated place (1/s²); lower swings more."));
static TAutoConsoleVariable<float> CVarClothDamping(TEXT("ce.Physics.ClothDamping"), 5.f, TEXT("Cloth chains: velocity damping (1/s)."));
static TAutoConsoleVariable<float> CVarClothMaxOffset(TEXT("ce.Physics.ClothMaxOffset"), 15.f, TEXT("Cloth chains: furthest a row trails its animated place (cm)."));
static TAutoConsoleVariable<bool> CVarSpringLog(TEXT("ce.Physics.SpringLog"), false, TEXT("Logs each second how far springs trail (cm)."));
static TAutoConsoleVariable<float> CVarClothGravity(TEXT("ce.Physics.ClothGravity"), 0.f, TEXT("Cloth chains: downward pull beyond the animated drape (cm/s²)."));

namespace
{
	float Value(const TMap<FString, float>& Values, const TCHAR* Name, float Default = 0.f)
	{
		const float* V = Values.Find(Name);
		return V ? *V : Default;
	}

	/** A config's per-axis value in the game's axes as ours (Y mirrored), in cm if it's a length. */
	FVector3f Axes(const TMap<FString, float>& Values, const FString& Name, bool bLength, bool bMirror)
	{
		const float Scale = bLength ? float(CEWorld::UnitsToCm) : 1.f;
		return FVector3f(Value(Values, *(Name + TEXT("x"))), Value(Values, *(Name + TEXT("y"))) * (bMirror ? -1.f : 1.f), Value(Values, *(Name + TEXT("z")))) * Scale;
	}

	TArray<FTransform> RefComponentSpace(const FReferenceSkeleton& Skeleton)
	{
		const TArray<FTransform>& Local = Skeleton.GetRefBonePose();
		TArray<FTransform> Out;
		Out.SetNum(Local.Num());
		for (int32 i = 0; i < Local.Num(); ++i)
		{
			const int32 Parent = Skeleton.GetParentIndex(i);
			Out[i] = Parent == INDEX_NONE ? Local[i] : Local[i] * Out[Parent];
		}
		return Out;
	}
}

void CEWorld::AddOcbpSprings(const TArray<TPair<FString, TMap<FString, float>>>& Bones, const FReferenceSkeleton& Skeleton, FCESpringBoneSet& Out)
{
	for (const TPair<FString, TMap<FString, float>>& Entry : Bones)
	{
		const FName Name(*Entry.Key);
		if (Skeleton.FindBoneIndex(Name) == INDEX_NONE) continue;
		const TMap<FString, float>& V = Entry.Value;
		FCESpringBone B;
		B.Bone = Name;
		B.Stiffness = FMath::Max(0.f, Value(V, TEXT("stiffness"))) * CVarOcbpStiffness.GetValueOnAnyThread();
		B.Stiffness2 = FMath::Max(0.f, Value(V, TEXT("stiffness2"))) * CVarOcbpStiffness.GetValueOnAnyThread() * 0.1f;
		B.Damping = FMath::Max(0.f, Value(V, TEXT("damping"))) * CVarOcbpDamping.GetValueOnAnyThread();
		B.MaxOffset = Axes(V, TEXT("maxoffset"), true, false).GetAbs();
		B.CenterOfMass = Axes(V, TEXT("cogoffset"), true, true);
		B.Linear = Axes(V, TEXT("linear"), false, false).GetAbs();
		// Which way it turns follows from where the trail is (below); the config's per-axis factors only say how much.
		B.Rotational = Axes(V, TEXT("rotational"), false, false).GetAbs() * CVarOcbpRotation.GetValueOnAnyThread();
		if (B.Stiffness <= 0.f) continue;
		Out.Bones.Add(B);
	}
}

void CEWorld::AddClothChains(const FReferenceSkeleton& Skeleton, const FReferenceSkeleton* Leader, FCESpringBoneSet& Out)
{
	struct FRow { int32 Bone; int32 Row; FVector Position; };
	TMap<FString, TArray<FRow>> Groups;
	TArray<FTransform> Rest;
	for (int32 i = 0; i < Skeleton.GetRawBoneNum(); ++i)
	{
		const FName Name = Skeleton.GetBoneName(i);
		const FString S = Name.ToString();
		if (!S.StartsWith(TEXT("CLOTH_"), ESearchCase::IgnoreCase) || (Leader && Leader->FindBoneIndex(Name) != INDEX_NONE)) continue;
		int32 Under;
		if (!S.FindLastChar('_', Under) || Under + 1 >= S.Len() || !S.Mid(Under + 1).IsNumeric()) continue;
		if (Rest.IsEmpty()) Rest = RefComponentSpace(Skeleton);
		Groups.FindOrAdd(S.Left(Under).ToLower()).Add({ i, FCString::Atoi(*S.Mid(Under + 1)), Rest[i].GetLocation() });
	}
	const float Stiffness = CVarClothStiffness.GetValueOnAnyThread();
	const float Damping = CVarClothDamping.GetValueOnAnyThread();
	const float MaxOffset = CVarClothMaxOffset.GetValueOnAnyThread();
	const float Gravity = CVarClothGravity.GetValueOnAnyThread();
	for (TPair<FString, TArray<FRow>>& Group : Groups)
	{
		if (Group.Value.Num() < 2) continue;
		Group.Value.Sort([](const FRow& A, const FRow& B) { return A.Row < B.Row; });
		const int32 First = Out.Bones.Num();
		for (const FRow& R : Group.Value)
		{
			// The row above: an earlier-numbered one higher up, the nearest within a hand's breadth or so.
			int32 Above = INDEX_NONE;
			double Best = 25.0 * 25.0;
			for (int32 j = First; j < Out.Bones.Num(); ++j)
			{
				const FRow& Other = Group.Value[j - First];
				if (Other.Position.Z <= R.Position.Z + 0.5) continue;
				const double D = FVector::DistSquared(Other.Position, R.Position);
				if (D < Best) { Best = D; Above = j; }
			}
			FCESpringBone B;
			B.Bone = Skeleton.GetBoneName(R.Bone);
			B.bSwing = true;
			B.ChainParent = Above;
			B.Stiffness = Stiffness;
			B.Damping = Damping;
			B.Gravity = Gravity;
			B.MaxOffset = FVector3f(MaxOffset);
			Out.Bones.Add(B);
		}
	}
}

void FCESpringSim::Apply(const FCESpringBoneSet& Set, FCompactPose& Pose, const FTransform& ComponentToWorld, float DeltaSeconds)
{
	if (Set.Bones.IsEmpty()) return;
	const FBoneContainer& Container = Pose.GetBoneContainer();
	const FReferenceSkeleton& Ref = Container.GetReferenceSkeleton();
	const int32 NumBones = Pose.GetNumBones();
	if (MappedSet != &Set || MappedSkeleton != &Ref || MappedBones != NumBones)
	{
		MappedSet = &Set;
		MappedSkeleton = &Ref;
		MappedBones = NumBones;
		Compact.Init(INDEX_NONE, Set.Bones.Num());
		for (int32 k = 0; k < Set.Bones.Num(); ++k)
		{
			const int32 Mesh = Ref.FindBoneIndex(Set.Bones[k].Bone);
			const FCompactPoseBoneIndex C = Mesh == INDEX_NONE ? FCompactPoseBoneIndex(INDEX_NONE) : Container.MakeCompactPoseIndex(FMeshPoseBoneIndex(Mesh));
			if (C.IsValid()) Compact[k] = C.GetInt();
		}
		Points.Reset();
		Points.SetNum(Set.Bones.Num());
	}
	const float Dt = FMath::Clamp(DeltaSeconds, 0.f, 0.1f);

	// One point's spring, sub-stepped (the target eased from where it was), then kept within reach.
	auto Step = [Dt](FPoint& P, const FCESpringBone& B, const FVector& Target, const FQuat& Frame)
	{
		if (!P.bStarted || FVector::DistSquared(P.Position, Target) > 200.0 * 200.0) // first time, or teleported
		{
			P.Position = P.LastTarget = Target;
			P.Velocity = FVector::ZeroVector;
			P.bStarted = true;
			return;
		}
		if (Dt > 0.f)
		{
			// Damped against the body's own motion, not the air's: walking steadily leaves things where they hang;
			// starting, stopping and turning swing them.
			const FVector TargetVelocity = (Target - P.LastTarget) / Dt;
			const int32 Steps = FMath::Clamp(FMath::CeilToInt(Dt * 120.f), 1, 12);
			const double H = Dt / Steps;
			for (int32 s = 1; s <= Steps; ++s)
			{
				const FVector T = FMath::Lerp(P.LastTarget, Target, double(s) / Steps);
				const FVector D = T - P.Position;
				const FVector A = D * (B.Stiffness + B.Stiffness2 * D.Size()) - (P.Velocity - TargetVelocity) * B.Damping - FVector(0.0, 0.0, B.Gravity);
				P.Velocity += A * H;
				P.Position += P.Velocity * H;
			}
		}
		P.LastTarget = Target;
		const FVector Off = Frame.UnrotateVector(P.Position - Target);
		const FVector Max(B.MaxOffset);
		const FVector Clamped(FMath::Clamp(Off.X, -Max.X, Max.X), FMath::Clamp(Off.Y, -Max.Y, Max.Y), FMath::Clamp(Off.Z, -Max.Z, Max.Z));
		if (!Clamped.Equals(Off, 1e-3))
		{
			P.Position = Target + Frame.RotateVector(Clamped);
			P.Velocity *= 0.5;
		}
	};

	// Component space, parents first; jiggle bones moved as they come (their children ride along).
	ComponentSpace.SetNum(NumBones);
	TArray<int32, TInlineAllocator<64>> SpringAt;
	SpringAt.Init(INDEX_NONE, NumBones);
	for (int32 k = 0; k < Compact.Num(); ++k) if (Compact[k] != INDEX_NONE) SpringAt[Compact[k]] = k;
	for (const FCompactPoseBoneIndex Index : Pose.ForEachBoneIndex())
	{
		const int32 i = Index.GetInt();
		const FCompactPoseBoneIndex Parent = Pose.GetParentBoneIndex(Index);
		ComponentSpace[i] = Parent.IsValid() ? Pose[Index] * ComponentSpace[Parent.GetInt()] : Pose[Index];
		const int32 k = SpringAt[i];
		if (k == INDEX_NONE || Set.Bones[k].bSwing) continue;
		const FCESpringBone& B = Set.Bones[k];
		const FTransform World = ComponentSpace[i] * ComponentToWorld;
		const FVector Target = World.TransformPosition(FVector(B.CenterOfMass));
		FPoint& P = Points[k];
		Step(P, B, Target, World.GetRotation());
		// The trail in the bone's own frame: moves it (Linear) and turns it as a body swung by its centre of mass would.
		const FVector Trail = World.GetRotation().UnrotateVector(P.Position - Target);
		const FVector Com(B.CenterOfMass);
		FVector Turn = FVector::CrossProduct(Com, Trail) / FMath::Max(Com.SizeSquared(), 1.0);
		Turn *= FVector(B.Rotational);
		FTransform& Local = Pose[Index];
		Local.SetTranslation(Local.GetTranslation() + Local.GetRotation().RotateVector(Trail * FVector(B.Linear)));
		if (Trail.Size() > MaxTrail) { MaxTrail = Trail.Size(); MaxBone = B.Bone; }
		const double Angle = Turn.Size();
		if (Angle > 1e-5) Local.SetRotation((Local.GetRotation() * FQuat(Turn / Angle, FMath::Min(Angle, 0.6))).GetNormalized());
		ComponentSpace[i] = Parent.IsValid() ? Local * ComponentSpace[Parent.GetInt()] : Local;
	}

	// Cloth rows, top rows first: each trails its place, hangs its link's length from the row above, and turns its
	// cloth from the animated link's direction to the simulated one.
	for (int32 k = 0; k < Set.Bones.Num(); ++k)
	{
		const FCESpringBone& B = Set.Bones[k];
		const int32 i = Compact[k];
		if (!B.bSwing || i == INDEX_NONE) continue;
		const FTransform World = ComponentSpace[i] * ComponentToWorld;
		const FVector Target = World.GetLocation();
		FPoint& P = Points[k];
		const int32 Up = B.ChainParent;
		if (Up == INDEX_NONE || !Set.Bones.IsValidIndex(Up) || Compact[Up] == INDEX_NONE)
		{
			P.Position = P.LastTarget = Target;
			P.Velocity = FVector::ZeroVector;
			P.bStarted = true;
			continue;
		}
		Step(P, B, Target, World.GetRotation());
		const FPoint& Above = Points[Up];
		const FVector AboveTarget = (ComponentSpace[Compact[Up]] * ComponentToWorld).GetLocation();
		const FVector AnimLink = Target - AboveTarget;
		FVector Link = P.Position - Above.Position;
		const double Length = AnimLink.Size();
		if (Length < 1e-3 || Link.Size() < 1e-3) { ++Degenerate; continue; }
		Link = Link.GetSafeNormal() * Length;
		P.Position = Above.Position + Link;
		const FVector Along = Link.GetSafeNormal();
		P.Velocity -= Along * FVector::DotProduct(P.Velocity, Along);
		const FQuat Swing = FQuat::FindBetweenVectors(AnimLink, Link);
		FTransform NewWorld = World;
		NewWorld.SetRotation((Swing * World.GetRotation()).GetNormalized());
		NewWorld.SetLocation(P.Position);
		const FTransform NewComponent = NewWorld.GetRelativeTransform(ComponentToWorld);
		const FCompactPoseBoneIndex Index(i);
		const FCompactPoseBoneIndex Parent = Pose.GetParentBoneIndex(Index);
		FTransform Local = Parent.IsValid() ? NewComponent.GetRelativeTransform(ComponentSpace[Parent.GetInt()]) : NewComponent;
		Local.SetScale3D(Pose[Index].GetScale3D());
		Pose[Index] = Local;
		ComponentSpace[i] = NewComponent;
		if (FVector::Dist(P.Position, Target) > MaxTrail) { MaxTrail = FVector::Dist(P.Position, Target); MaxBone = B.Bone; }
	}
	if (CVarSpringLog.GetValueOnAnyThread() && (LogClock += Dt) >= 1.f)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Spring bones: %d bones, furthest trail %.1f cm (%s)"), Set.Bones.Num(), MaxTrail, *MaxBone.ToString());
		if (Degenerate) UE_LOG(LogCEWorld, Log, TEXT("Spring bones: %d degenerate links"), Degenerate);
		LogClock = 0.f;
		MaxTrail = 0.f;
		Degenerate = 0;
	}
}
