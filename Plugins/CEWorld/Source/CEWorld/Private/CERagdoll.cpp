// SPDX-License-Identifier: MIT
// Ragdolls: a skeleton's Havok ragdoll (bhkRagdollSystem) as an Unreal physics asset.
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEGameData.h"
#include "CEData/DataVfs.h"
#include "CEData/NifFile.h"
#include "CEData/HavokPhysics.h"
#include "Engine/SkeletalMesh.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "ReferenceSkeleton.h"

namespace
{
	TAutoConsoleVariable<float> CVarRagdollLinearDamping(TEXT("ce.Ragdoll.LinearDamping"), 0.1f, TEXT("Ragdoll bodies' linear damping (built ragdolls keep theirs)."));
	TAutoConsoleVariable<float> CVarRagdollAngularDamping(TEXT("ce.Ragdoll.AngularDamping"), 0.6f, TEXT("Least angular damping of ragdoll bodies: joints settle instead of wobbling."));
	TAutoConsoleVariable<bool> CVarRagdollLog(TEXT("ce.Ragdoll.Log"), false, TEXT("Logs each ragdoll's bodies and joints as they're built."));

	/**
	 * The frame a body's shapes and joint frames are in, in component space. ReadNif has already put them in the frame
	 * of the body's moving part (its node's) or, a skeleton's bones being no parts, in mesh space through the bone's node
	 * (the body info's own placement is a centre of mass, not where its joints meet): applying that placement again put
	 * every limb's pivot a metre from its parent's and the solver tore creatures apart.
	 */
	FTransform BodyTransform(const FHavokBody& B, const TArray<FTransform>& BoneSpace, int32 Bone)
	{
		return B.Part != INDEX_NONE && BoneSpace.IsValidIndex(Bone) ? BoneSpace[Bone] : FTransform::Identity;
	}

	/** A joint side's frame (pivot, main axis, reference axis) in its body's frame, as an Unreal transform. */
	FTransform JointFrame(const FVector3f& Pivot, const FVector3f& Axis, const FVector3f& Perp)
	{
		const FVector X = FVector(CEWorld::ToUnrealDirection(Axis)).GetSafeNormal();
		FVector Y = FVector(CEWorld::ToUnrealDirection(Perp));
		Y = (Y - X * FVector::DotProduct(X, Y)).GetSafeNormal();
		if (Y.IsNearlyZero()) Y = X.GetUnsafeNormal().ToOrientationQuat().GetAxisY();
		const FVector Z = FVector::CrossProduct(X, Y);
		return FTransform(FMatrix(X, Y, Z, FVector::ZeroVector).ToQuat(), CEWorld::ToUnrealPosition(Pivot));
	}
}

UPhysicsAsset* UCEAssetCache::GetRagdoll(const FString& SkeletonPath, const USkeletalMesh& Mesh, const FHavokPhysics** OutPhysics)
{
	if (OutPhysics) *OutPhysics = nullptr;
	if (const TObjectPtr<UPhysicsAsset>* Found = Ragdolls.Find(SkeletonPath))
	{
		if (OutPhysics && *Found) *OutPhysics = RagdollPhysics.FindRef(SkeletonPath).Get();
		return *Found;
	}
	Ragdolls.Add(SkeletonPath, nullptr); // tried once
	TSharedPtr<FHavokPhysics> Physics = MakeShared<FHavokPhysics>();
	auto ReadPhysics = [&](const FString& Path, FHavokPhysics& Out)
	{
		TArray64<uint8> Bytes;
		FString Error;
		TSharedPtr<FNifMesh> Nif = MakeShared<FNifMesh>();
		if (!GameData || !GameData->GetVfs().ReadFile(Path, Bytes, Error) || !CEData::ReadNif(Bytes, *Nif, Error))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Ragdoll %s: %s"), *Path, *Error);
			return false;
		}
		Out = MoveTemp(Nif->Physics);
		return true;
	};
	if (const TArray<TPair<FString, FString>>* Parts = AssembledPartSlots.Find(SkeletonPath))
	{
		// A robot's parts, snapped together: the skeleton has no ragdoll, each part brings its own bodies (Mr Handy's
		// torso, arms, eye stalks), named as the assembly named its bones. A body on a bone an earlier part already
		// has a body on is that body (where two parts' ragdolls meet).
		TMap<FString, int32> BodyOn;
		for (const TPair<FString, FString>& Part : *Parts)
		{
			FHavokPhysics Own;
			if (!ReadPhysics(Part.Key, Own)) continue;
			const FString& Slot = Part.Value;
			TArray<int32> Map;
			Map.SetNum(Own.Bodies.Num());
			for (int32 b = 0; b < Own.Bodies.Num(); ++b)
			{
				FHavokBody& B = Own.Bodies[b];
				if (!Slot.IsEmpty() && B.Node.EndsWith(TEXT("|0"))) B.Node = B.Node.LeftChop(1) + Slot;
				const int32* Have = B.Node.IsEmpty() ? nullptr : BodyOn.Find(B.Node);
				if (Have && Physics->Bodies[*Have].bDynamic) { Map[b] = *Have; continue; }
				Map[b] = Physics->Bodies.Add(MoveTemp(B));
				if (!Physics->Bodies[Map[b]].Node.IsEmpty() && !Have) BodyOn.Add(Physics->Bodies[Map[b]].Node, Map[b]);
			}
			for (FHavokConstraint C : Own.Constraints)
			{
				if (!Map.IsValidIndex(C.BodyA) || !Map.IsValidIndex(C.BodyB) || Map[C.BodyA] == Map[C.BodyB]) continue;
				C.BodyA = Map[C.BodyA];
				C.BodyB = Map[C.BodyB];
				Physics->Constraints.Add(C);
			}
		}
	}
	else if (!ReadPhysics(SkeletonPath, *Physics)) return nullptr;
	if (Physics->Bodies.Num() == 0) return nullptr;

	// Bones' rest transforms in component space.
	const FReferenceSkeleton& Ref = Mesh.GetRefSkeleton();
	TArray<FTransform> BoneSpace;
	BoneSpace.SetNum(Ref.GetRawBoneNum());
	for (int32 i = 0; i < BoneSpace.Num(); ++i)
	{
		const int32 Parent = Ref.GetRawParentIndex(i);
		BoneSpace[i] = Parent == INDEX_NONE ? Ref.GetRawRefBonePose()[i] : Ref.GetRawRefBonePose()[i] * BoneSpace[Parent];
	}

	const bool bLog = CVarRagdollLog.GetValueOnGameThread();
	UPhysicsAsset* New = NewObject<UPhysicsAsset>(this, NAME_None, RF_Transient);
	// Per Havok body: its body setup's index, and the body frame in its bone's frame.
	TArray<int32> SetupOf;
	TArray<FTransform> BodyInBone;
	SetupOf.Init(INDEX_NONE, Physics->Bodies.Num());
	BodyInBone.SetNum(Physics->Bodies.Num());
	for (int32 b = 0; b < Physics->Bodies.Num(); ++b)
	{
		const FHavokBody& B = Physics->Bodies[b];
		const int32 Bone = B.Node.IsEmpty() ? INDEX_NONE : Ref.FindRawBoneIndex(FName(*B.Node));
		if (Bone == INDEX_NONE || !B.bDynamic || B.Convexes.Num() == 0) continue;
		if (New->FindBodyIndex(FName(*B.Node)) != INDEX_NONE) continue; // two bodies on one bone: the first
		BodyInBone[b] = BodyTransform(B, BoneSpace, Bone) * BoneSpace[Bone].Inverse();
		USkeletalBodySetup* Setup = NewObject<USkeletalBodySetup>(New, NAME_None, RF_Transient);
		Setup->BoneName = FName(*B.Node);
		Setup->PhysicsType = PhysType_Default;
		Setup->CollisionTraceFlag = CTF_UseSimpleAsComplex;
		for (const FHavokConvex& C : B.Convexes)
		{
			// Ragdoll shapes are rounded boxes (a thin core and a radius): a capsule along the core's longest side.
			FBox3f Core(ForceInit);
			for (const FVector3f& V : C.Vertices) Core += V;
			if (!Core.IsValid) continue;
			const FVector3f Size = Core.GetSize();
			const int32 Long = Size.X >= Size.Y && Size.X >= Size.Z ? 0 : Size.Y >= Size.Z ? 1 : 2;
			FVector3f Axis = FVector3f::ZeroVector;
			Axis[Long] = 1.f;
			const float Thick = FMath::Max(Size[(Long + 1) % 3], Size[(Long + 2) % 3]) * 0.5f;
			const float Radius = float((C.Radius + Thick) * CEWorld::UnitsToCm);
			const float Length = float(Size[Long] * CEWorld::UnitsToCm);
			const FVector Center = BodyInBone[b].TransformPosition(CEWorld::ToUnrealPosition(Core.GetCenter()));
			const FVector Dir = BodyInBone[b].TransformVectorNoScale(FVector(CEWorld::ToUnrealDirection(Axis)));
			if (Radius < 0.5f && Length < 1.f) continue;
			FKSphylElem Capsule(FMath::Max(Radius, 1.f), Length);
			Capsule.Center = Center;
			Capsule.Rotation = FRotationMatrix::MakeFromZ(Dir).Rotator();
			Setup->AggGeom.SphylElems.Add(Capsule);
		}
		if (Setup->AggGeom.GetElementCount() == 0) continue;
		Setup->DefaultInstance.SetMassOverride(FMath::Max(B.Mass, 0.5f), true);
		Setup->DefaultInstance.LinearDamping = CVarRagdollLinearDamping.GetValueOnGameThread();
		Setup->DefaultInstance.AngularDamping = FMath::Max(B.AngularDamping, CVarRagdollAngularDamping.GetValueOnGameThread());
		SetupOf[b] = New->SkeletalBodySetups.Add(Setup);
		if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Ragdoll %s: body %d on %s, %.1f kg, %d capsules"), *SkeletonPath, b, *B.Node, B.Mass, Setup->AggGeom.SphylElems.Num());
	}
	if (New->SkeletalBodySetups.Num() < 2)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Ragdoll %s: only %d of %d bodies are on the mesh's bones"), *SkeletonPath, New->SkeletalBodySetups.Num(), Physics->Bodies.Num());
		return nullptr;
	}
	New->UpdateBodySetupIndexMap();
	New->UpdateBoundsBodiesArray();
	// Bodies don't collide with each other (Havok's overlap at the joints; self-collision makes them jitter).
	for (int32 i = 0; i < New->SkeletalBodySetups.Num(); ++i)
		for (int32 j = i + 1; j < New->SkeletalBodySetups.Num(); ++j)
			New->DisableCollision(i, j);

	for (const FHavokConstraint& C : Physics->Constraints)
	{
		if (C.Type == EHavokConstraint::Unsupported || !SetupOf.IsValidIndex(C.BodyA) || !SetupOf.IsValidIndex(C.BodyB)) continue;
		if (SetupOf[C.BodyA] == INDEX_NONE || SetupOf[C.BodyB] == INDEX_NONE) continue;
		const FName Child(*Physics->Bodies[C.BodyA].Node), Parent(*Physics->Bodies[C.BodyB].Node);
		UPhysicsConstraintTemplate* Template = NewObject<UPhysicsConstraintTemplate>(New, NAME_None, RF_Transient);
		FConstraintInstance& J = Template->DefaultInstance;
		J.JointName = Child;
		J.ConstraintBone1 = Child;
		J.ConstraintBone2 = Parent;
		// Frames in the bones' frames: 1 the child's (Havok's A), 2 the parent's (B).
		FTransform Frame1 = JointFrame(C.PivotA, C.AxisA, C.PerpA) * BodyInBone[C.BodyA];
		FTransform Frame2 = JointFrame(C.PivotB, C.AxisB, C.PerpB) * BodyInBone[C.BodyB];
		J.SetLinearXLimit(LCM_Locked, 0.f);
		J.SetLinearYLimit(LCM_Locked, 0.f);
		J.SetLinearZLimit(LCM_Locked, 0.f);
		J.SetDisableCollision(true);
		// Twist (and hinges' turn) about the main axis within [Min, Max]: Unreal's limit is symmetric, so the parent's
		// frame turns to the middle of the range. Mirrored into Unreal's coordinates the angles change sign.
		const bool bHinge = C.Type == EHavokConstraint::Hinge || C.Type == EHavokConstraint::LimitedHinge;
		float Twist = 180.f;
		if (C.bLimited && C.MaxAngle > C.MinAngle && (C.MaxAngle - C.MinAngle) < 2.f * UE_PI - 0.01f)
		{
			const float Mid = -(C.MinAngle + C.MaxAngle) * 0.5f;
			Frame2 = FTransform(FQuat(FVector::XAxisVector, Mid)) * Frame2;
			Twist = FMath::RadiansToDegrees(C.MaxAngle - C.MinAngle) * 0.5f;
		}
		J.SetRefFrame(EConstraintFrame::Frame1, Frame1);
		J.SetRefFrame(EConstraintFrame::Frame2, Frame2);
		J.SetAngularTwistLimit(Twist >= 179.f ? ACM_Free : ACM_Limited, FMath::Min(Twist, 179.f));
		if (bHinge || C.Type == EHavokConstraint::BallAndSocket)
		{
			const EAngularConstraintMotion Swing = bHinge ? ACM_Locked : ACM_Free;
			J.SetAngularSwing1Limit(Swing, 0.f);
			J.SetAngularSwing2Limit(Swing, 0.f);
			if (C.Type == EHavokConstraint::BallAndSocket) J.SetAngularTwistLimit(ACM_Free, 0.f);
		}
		else
		{
			const float Cone = FMath::Clamp(FMath::RadiansToDegrees(C.ConeAngle), 1.f, 179.f);
			J.SetAngularSwing1Limit(ACM_Limited, Cone);
			J.SetAngularSwing2Limit(ACM_Limited, Cone);
		}
#if WITH_EDITOR
		Template->UpdateProfileInstance(); // editor builds keep a copy of the settings as the default profile
#endif
		New->ConstraintSetup.Add(Template);
		if (bLog)
		{
			// Where the two sides' pivots are at rest (component space): apart, the solver tears the bodies about at the start.
			const int32 ChildBone = Ref.FindRawBoneIndex(Child), ParentBone = Ref.FindRawBoneIndex(Parent);
			const FVector P1 = (Frame1 * BoneSpace[ChildBone]).GetLocation(), P2 = (Frame2 * BoneSpace[ParentBone]).GetLocation();
			UE_LOG(LogCEWorld, Log, TEXT("Ragdoll %s: joint %s -> %s (%s), twist %.0f, cone %.0f, pivots %.1f cm apart (%s / %s)"), *SkeletonPath, *Child.ToString(), *Parent.ToString(),
				*C.Class, Twist, FMath::RadiansToDegrees(C.ConeAngle), FVector::Dist(P1, P2), *P1.ToCompactString(), *P2.ToCompactString());
		}
	}
	// Assembled parts: a part's ragdoll that no joint ties to the rest hangs from the body of the nearest bone above it
	// (else the heaviest unjoined body), stiffly: the game holds a robot's pieces together until they're shot off.
	if (AssembledPartSlots.Contains(SkeletonPath))
	{
		TSet<FName> Joined;
		for (const UPhysicsConstraintTemplate* T : New->ConstraintSetup) Joined.Add(T->DefaultInstance.ConstraintBone1);
		TArray<int32> Roots; // bone indices of bodies without a parent joint
		for (const USkeletalBodySetup* Setup : New->SkeletalBodySetups)
		{
			if (!Joined.Contains(Setup->BoneName)) Roots.Add(Ref.FindRawBoneIndex(Setup->BoneName));
		}
		auto BodyIndexOf = [&](int32 Bone) { return Bone == INDEX_NONE ? INDEX_NONE : New->FindBodyIndex(Ref.GetBoneName(Bone)); };
		int32 Main = INDEX_NONE;
		float MainMass = -1.f;
		for (const int32 Bone : Roots)
		{
			const int32 Body = BodyIndexOf(Bone);
			if (Body == INDEX_NONE) continue;
			int32 Up = Ref.GetRawParentIndex(Bone);
			while (Up != INDEX_NONE && BodyIndexOf(Up) == INDEX_NONE) Up = Ref.GetRawParentIndex(Up);
			const float Mass = New->SkeletalBodySetups[Body]->DefaultInstance.GetMassOverride();
			if (Up == INDEX_NONE && Mass > MainMass) { Main = Bone; MainMass = Mass; }
		}
		for (const int32 Bone : Roots)
		{
			if (Bone == Main || Bone == INDEX_NONE) continue;
			int32 Up = Ref.GetRawParentIndex(Bone);
			while (Up != INDEX_NONE && BodyIndexOf(Up) == INDEX_NONE) Up = Ref.GetRawParentIndex(Up);
			if (Up == INDEX_NONE) Up = Main;
			if (Up == INDEX_NONE) continue;
			UPhysicsConstraintTemplate* Template = NewObject<UPhysicsConstraintTemplate>(New, NAME_None, RF_Transient);
			FConstraintInstance& J = Template->DefaultInstance;
			J.JointName = Ref.GetBoneName(Bone);
			J.ConstraintBone1 = Ref.GetBoneName(Bone);
			J.ConstraintBone2 = Ref.GetBoneName(Up);
			J.SetRefFrame(EConstraintFrame::Frame1, FTransform::Identity);
			J.SetRefFrame(EConstraintFrame::Frame2, BoneSpace[Bone] * BoneSpace[Up].Inverse());
			J.SetLinearXLimit(LCM_Locked, 0.f);
			J.SetLinearYLimit(LCM_Locked, 0.f);
			J.SetLinearZLimit(LCM_Locked, 0.f);
			J.SetAngularSwing1Limit(ACM_Limited, 5.f);
			J.SetAngularSwing2Limit(ACM_Limited, 5.f);
			J.SetAngularTwistLimit(ACM_Limited, 5.f);
			J.SetDisableCollision(true);
#if WITH_EDITOR
			Template->UpdateProfileInstance();
#endif
			New->ConstraintSetup.Add(Template);
			if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Ragdoll %s: part joint %s -> %s"), *SkeletonPath, *J.ConstraintBone1.ToString(), *J.ConstraintBone2.ToString());
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Ragdoll %s: %d bodies, %d joints"), *SkeletonPath, New->SkeletalBodySetups.Num(), New->ConstraintSetup.Num());
	Ragdolls.Add(SkeletonPath, New);
	RagdollPhysics.Add(SkeletonPath, Physics);
	if (OutPhysics) *OutPhysics = Physics.Get();
	return New;
}
