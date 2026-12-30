// SPDX-License-Identifier: MIT
#include "CEData/HavokPhysics.h"
#include "HavokPackfile.h"

using CEData::Havok::FPackfile;

namespace
{
	/** hkTransform: rotation columns (the w lanes carry other data), then the translation. */
	void ReadFrame(const FPackfile& P, int32 Offset, FVector3f& OutPivot, FVector3f& OutAxis, FVector3f& OutPerp)
	{
		OutAxis = P.Vector(Offset).GetSafeNormal();
		OutPerp = P.Vector(Offset + 16).GetSafeNormal();
		OutPivot = P.Vector(Offset + 48) * CEData::HavokToGame;
	}

	void ReadShape(const FPackfile& P, int32 Shape, const FTransform3f& Frame, TArray<FHavokConvex>& Out, bool& bComplete, int32 Depth = 0)
	{
		const FString& Class = P.Class(Shape);
		if (Shape == INDEX_NONE || Depth > 4)
		{
			bComplete = false;
			return;
		}
		if (Class == TEXT("hknpDynamicCompoundShape") || Class == TEXT("hknpStaticCompoundShape"))
		{
			// Instances: transform (64 bytes), scale, shape pointer; 128 bytes each.
			int32 Num = 0;
			const int32 Instances = P.ArrayData(Shape + 0x60, Num);
			for (int32 i = 0; i < Num && Instances != INDEX_NONE; ++i)
			{
				const int32 I = Instances + i * 128;
				FMatrix44f M = FMatrix44f::Identity;
				for (int32 c = 0; c < 3; ++c)
				{
					const FVector3f Col = P.Vector(I + c * 16);
					M.M[c][0] = Col.X; M.M[c][1] = Col.Y; M.M[c][2] = Col.Z;
				}
				const FVector3f Scale = P.Vector(I + 64);
				FTransform3f Local(FQuat4f(M.GetMatrixWithoutScale()).GetNormalized(), P.Vector(I + 48) * CEData::HavokToGame,
					Scale.IsNearlyZero() ? FVector3f::OneVector : Scale);
				ReadShape(P, P.Pointer(I + 80), Local * Frame, Out, bComplete, Depth + 1);
			}
			return;
		}
		if (!Class.StartsWith(TEXT("hknp")) || !(Class.Contains(TEXT("Convex")) || Class == TEXT("hknpSphereShape") || Class == TEXT("hknpCapsuleShape")))
		{
			bComplete = false; // a compressed mesh, height field, ...: not read
			return;
		}
		if (Class.Contains(TEXT("Scaled"))) bComplete = false; // a wrapper read as a convex: not trusted
		// hknpShape: ... convex radius at 0x14. hknpConvexShape: vertices as a relative array at 0x30 (count, offset
		// from the array itself); each vertex is a vector whose w lane holds its index.
		FHavokConvex Convex;
		Convex.Radius = P.Get<float>(Shape + 0x14) * CEData::HavokToGame;
		const uint16 Num = P.Get<uint16>(Shape + 0x30);
		const uint16 Offset = P.Get<uint16>(Shape + 0x32);
		for (int32 v = 0; v < Num && v < 1024; ++v)
		{
			const FVector3f V = P.Vector(Shape + 0x30 + Offset + v * 16) * CEData::HavokToGame;
			if (!V.ContainsNaN()) Convex.Vertices.AddUnique(Frame.TransformPosition(V));
		}
		if (Convex.Vertices.Num() > 0)
		{
			Out.Add(MoveTemp(Convex));
		}
	}

	/**
	 * The surface materials of a shape and the shapes it's made of (Bethesda's Havok material ids: CRC-32 of the
	 * material's lower-case name, see CEData::HavokMaterialId), the shape's own first. Worked out from the vanilla
	 * meshes: hknpShape's user data (0x18) holds the shape's material; a mesh shape whose triangles differ lists them in
	 * an hknpBSMaterialProperties among its properties (hkRefCountedProperties at 0x20: entries of an object pointer and
	 * a key, 16 bytes), an array at 0x10 of 24-byte entries whose material id sits at 0x14.
	 */
	void ReadShapeMaterials(const FPackfile& P, int32 Shape, TArray<uint32>& Out, int32 Depth = 0)
	{
		if (Shape == INDEX_NONE || Depth > 4 || !P.Class(Shape).StartsWith(TEXT("hknp"))) return;
		if (const uint32 Own = P.Get<uint32>(Shape + 0x18)) Out.AddUnique(Own);
		const int32 Properties = P.Pointer(Shape + 0x20);
		if (Properties != INDEX_NONE && P.Class(Properties) == TEXT("hkRefCountedProperties"))
		{
			int32 NumEntries = 0;
			const int32 Entries = P.ArrayData(Properties, NumEntries, 64);
			for (int32 e = 0; e < NumEntries && Entries != INDEX_NONE; ++e)
			{
				const int32 Object = P.Pointer(Entries + e * 16);
				if (Object == INDEX_NONE || P.Class(Object) != TEXT("hknpBSMaterialProperties")) continue;
				int32 NumMaterials = 0;
				const int32 Materials = P.ArrayData(Object + 0x10, NumMaterials, 256);
				for (int32 m = 0; m < NumMaterials && Materials != INDEX_NONE; ++m)
				{
					if (const uint32 Id = P.Get<uint32>(Materials + m * 24 + 0x14)) Out.AddUnique(Id);
				}
			}
		}
		const FString& Class = P.Class(Shape);
		if (Class == TEXT("hknpDynamicCompoundShape") || Class == TEXT("hknpStaticCompoundShape"))
		{
			int32 Num = 0;
			const int32 Instances = P.ArrayData(Shape + 0x60, Num);
			for (int32 i = 0; i < Num && Instances != INDEX_NONE; ++i) ReadShapeMaterials(P, P.Pointer(Instances + i * 128 + 80), Out, Depth + 1);
		}
	}

	bool AtomIs(const FPackfile& P, int32 Offset, uint16 Type) { return P.Get<uint16>(Offset) == Type; }

	/** Atom types used here (hkpConstraintAtom). */
	enum : uint16 { SetLocalTransforms = 2, SetLocalTranslations = 3, TwistLimit = 15, ConeLimit = 16, AngFriction = 17, AngLimit = 14 };

	void ReadConstraint(const FPackfile& P, int32 Data, FHavokConstraint& C)
	{
		C.Class = P.Class(Data);
		// hkpConstraintData: referenced object (16 bytes), user data; atoms start at 0x20.
		const int32 Atoms = Data + 0x20;
		if (C.Class == TEXT("hkpHingeConstraintData") && AtomIs(P, Atoms, SetLocalTransforms))
		{
			C.Type = EHavokConstraint::Hinge;
			ReadFrame(P, Atoms + 0x10, C.PivotA, C.AxisA, C.PerpA);
			ReadFrame(P, Atoms + 0x50, C.PivotB, C.AxisB, C.PerpB);
		}
		else if (C.Class == TEXT("hkpLimitedHingeConstraintData") && AtomIs(P, Atoms, SetLocalTransforms))
		{
			// Transforms, stabilisation, motor, friction (0xe8), angle limit (0xf8), 2D angle, ball and socket.
			C.Type = EHavokConstraint::LimitedHinge;
			ReadFrame(P, Atoms + 0x10, C.PivotA, C.AxisA, C.PerpA);
			ReadFrame(P, Atoms + 0x50, C.PivotB, C.AxisB, C.PerpB);
			if (AtomIs(P, Data + 0xe8, AngFriction) && P.Get<uint8>(Data + 0xea) != 0)
			{
				C.MaxFrictionTorque = P.Get<float>(Data + 0xf0);
			}
			if (AtomIs(P, Data + 0xf8, AngLimit) && P.Get<uint8>(Data + 0xfa) != 0)
			{
				C.bLimited = true;
				C.MinAngle = P.Get<float>(Data + 0xfc);
				C.MaxAngle = P.Get<float>(Data + 0x100);
			}
		}
		else if (C.Class == TEXT("hkpRagdollConstraintData") && AtomIs(P, Atoms, SetLocalTransforms))
		{
			// Transforms, stabilisation, motors, friction (0x120), twist (0x130), cone (0x150), planes (0x170), ball and socket.
			C.Type = EHavokConstraint::Ragdoll;
			ReadFrame(P, Atoms + 0x10, C.PivotA, C.AxisA, C.PerpA);
			ReadFrame(P, Atoms + 0x50, C.PivotB, C.AxisB, C.PerpB);
			if (AtomIs(P, Data + 0x120, AngFriction)) C.MaxFrictionTorque = P.Get<float>(Data + 0x128);
			if (AtomIs(P, Data + 0x130, TwistLimit) && P.Get<uint8>(Data + 0x132) != 0)
			{
				C.bLimited = true;
				C.MinAngle = P.Get<float>(Data + 0x138);
				C.MaxAngle = P.Get<float>(Data + 0x13c);
			}
			if (AtomIs(P, Data + 0x150, ConeLimit) && P.Get<uint8>(Data + 0x152) != 0)
			{
				C.bLimited = true;
				C.ConeAngle = P.Get<float>(Data + 0x15c);
			}
			if (AtomIs(P, Data + 0x170, ConeLimit) && P.Get<uint8>(Data + 0x172) != 0)
			{
				C.PlaneMin = P.Get<float>(Data + 0x178);
				C.PlaneMax = P.Get<float>(Data + 0x17c);
			}
		}
		else if (C.Class == TEXT("hkpBallAndSocketConstraintData") && AtomIs(P, Atoms, SetLocalTranslations))
		{
			C.Type = EHavokConstraint::BallAndSocket;
			C.PivotA = P.Vector(Atoms + 0x10) * CEData::HavokToGame;
			C.PivotB = P.Vector(Atoms + 0x20) * CEData::HavokToGame;
		}
	}
}

bool CEData::ReadHavokPhysics(TConstArrayView<uint8> Packfile, FHavokPhysics& Out, FString& OutError)
{
	FPackfile P;
	P.Bytes = Packfile;
	if (!P.Parse(OutError))
	{
		return false;
	}
	const int32* System = nullptr;
	for (const TPair<int32, FString>& Object : P.Classes)
	{
		// A skeleton's ragdoll (hknpRagdollData) extends the system data: the same fields first.
		if (Object.Value == TEXT("hknpPhysicsSystemData") || Object.Value == TEXT("hknpRagdollData")) { System = &Object.Key; break; }
	}
	if (!System)
	{
		OutError = TEXT("no hknpPhysicsSystemData");
		return false;
	}
	// hknpPhysicsSystemData: referenced object, then arrays of materials, motion properties, motion infos, body
	// infos, constraint infos, referenced objects; a name.
	const int32 S = *System;
	int32 NumProperties = 0, NumMotions = 0, NumBodies = 0, NumConstraints = 0;
	const int32 Properties = P.ArrayData(S + 32, NumProperties);   // 64 bytes each
	const int32 Motions = P.ArrayData(S + 48, NumMotions);         // 112 bytes each
	const int32 Bodies = P.ArrayData(S + 64, NumBodies);           // 96 bytes each
	const int32 Constraints = P.ArrayData(S + 80, NumConstraints); // 24 bytes each
	for (int32 b = 0; b < NumBodies && Bodies != INDEX_NONE; ++b)
	{
		// hknpBodyCinfo: shape pointer, reserved body id, motion id, quality, material, collision filter info,
		// ..., position (0x30), orientation (0x40, x y z w).
		const int32 I = Bodies + b * 96;
		FHavokBody& Body = Out.Bodies.AddDefaulted_GetRef();
		const uint32 Motion = P.Get<uint32>(I + 12);
		Body.Layer = uint8(P.Get<uint32>(I + 20) & 0x7F);
		Body.Position = P.Vector(I + 0x30) * HavokToGame;
		Body.Rotation = FQuat4f(P.Get<float>(I + 0x40), P.Get<float>(I + 0x44), P.Get<float>(I + 0x48), P.Get<float>(I + 0x4c));
		Body.Rotation = Body.Rotation.SizeSquared() > 0.25f ? Body.Rotation.GetNormalized() : FQuat4f::Identity;
		if (Motion != 0x7FFFFFFFu && int32(Motion) < NumMotions && Motions != INDEX_NONE)
		{
			// hknpMotionCinfo: motion properties id (uint16), deactivation flag, inverse mass.
			const int32 M = Motions + int32(Motion) * 112;
			const float InverseMass = P.Get<float>(M + 4);
			Body.bDynamic = InverseMass > 0.f;
			Body.Mass = InverseMass > 0.f ? 1.f / InverseMass : 0.f;
			const int32 Props = P.Get<uint16>(M);
			if (Props < NumProperties && Properties != INDEX_NONE)
			{
				// hknpMotionProperties: ..., linear damping (0x18), angular damping (0x1c).
				Body.LinearDamping = P.Get<float>(Properties + Props * 64 + 0x18);
				Body.AngularDamping = P.Get<float>(Properties + Props * 64 + 0x1c);
			}
		}
		ReadShape(P, P.Pointer(I), FTransform3f::Identity, Body.Convexes, Body.bShapeComplete);
		ReadShapeMaterials(P, P.Pointer(I), Body.Materials);
	}
	for (int32 c = 0; c < NumConstraints && Constraints != INDEX_NONE; ++c)
	{
		// hknpConstraintCinfo: constraint data pointer, body A, body B, flags.
		const int32 I = Constraints + c * 24;
		FHavokConstraint& C = Out.Constraints.AddDefaulted_GetRef();
		C.BodyA = P.Get<int32>(I + 8);
		C.BodyB = P.Get<int32>(I + 12);
		if (!Out.Bodies.IsValidIndex(C.BodyA) || !Out.Bodies.IsValidIndex(C.BodyB))
		{
			C.BodyA = C.BodyB = INDEX_NONE;
			continue;
		}
		ReadConstraint(P, P.Pointer(I), C);
	}
	return true;
}
