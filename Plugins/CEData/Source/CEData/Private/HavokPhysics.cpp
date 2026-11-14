// SPDX-License-Identifier: MIT
#include "CEData/HavokPhysics.h"

namespace
{
	/**
	 * A Havok binary packfile (64-bit layout): a 64-byte header, section headers, then the sections. Objects live in
	 * __data__; its fixup tables say where pointers point (local: same section, global: another section) and which
	 * class each object is (virtual fixups name a string in __classnames__).
	 */
	struct FPackfile
	{
		TConstArrayView<uint8> Bytes;
		int64 DataStart = 0;
		int64 DataSize = 0;
		/** Pointer slot offset -> target offset, both relative to __data__. */
		TMap<int32, int32> Pointers;
		/** Object offset -> class name. */
		TMap<int32, FString> Classes;

		bool Parse(FString& OutError)
		{
			if (Bytes.Num() < 64 || Read<uint32>(0) != 0x57E0E057u || Read<uint32>(4) != 0x10C0C010u)
			{
				OutError = TEXT("not a Havok packfile");
				return false;
			}
			const int32 FileVersion = Read<int32>(12);
			// Layout rules: pointer size, little endian, reuse padding, empty base class optimisation.
			if (Bytes[16] != 8 || Bytes[17] != 1)
			{
				OutError = FString::Printf(TEXT("unsupported packfile layout (pointer size %d, little endian %d)"), Bytes[16], Bytes[17]);
				return false;
			}
			const int32 NumSections = Read<int32>(20);
			const uint16 MaxPredicate = Read<uint16>(60);
			const uint16 PredicateBytes = Read<uint16>(62);
			int64 At = 64 + (FileVersion >= 11 && MaxPredicate != 0xFFFF ? PredicateBytes : 0);
			const int64 HeaderSize = 48 + (FileVersion >= 11 ? 16 : 0);
			struct FSection { FString Tag; uint32 Start, Local, Global, Virtual, Exports; };
			TArray<FSection> Sections;
			for (int32 i = 0; i < NumSections && i < 16; ++i, At += HeaderSize)
			{
				if (At + 48 > Bytes.Num()) break;
				FSection S;
				const char* Tag = reinterpret_cast<const char*>(Bytes.GetData() + At);
				S.Tag = FString(FCStringAnsi::Strnlen(Tag, 19), Tag);
				S.Start = Read<uint32>(At + 20);
				S.Local = Read<uint32>(At + 24);
				S.Global = Read<uint32>(At + 28);
				S.Virtual = Read<uint32>(At + 32);
				S.Exports = Read<uint32>(At + 36);
				Sections.Add(S);
			}
			const int32 Data = Sections.IndexOfByPredicate([](const FSection& S) { return S.Tag == TEXT("__data__"); });
			const int32 Names = Sections.IndexOfByPredicate([](const FSection& S) { return S.Tag == TEXT("__classnames__"); });
			if (Data == INDEX_NONE || Names == INDEX_NONE)
			{
				OutError = TEXT("packfile has no data or class name section");
				return false;
			}
			const FSection& D = Sections[Data];
			if (int64(D.Start) + D.Exports > Bytes.Num() || D.Local > D.Global || D.Global > D.Virtual || D.Virtual > D.Exports)
			{
				OutError = TEXT("packfile data section out of range");
				return false;
			}
			DataStart = D.Start;
			DataSize = D.Local;
			for (int64 F = D.Start + D.Local; F + 8 <= int64(D.Start) + D.Global; F += 8)
			{
				const int32 Slot = Read<int32>(F);
				if (Slot != -1) Pointers.Add(Slot, Read<int32>(F + 4));
			}
			for (int64 F = D.Start + D.Global; F + 12 <= int64(D.Start) + D.Virtual; F += 12)
			{
				const int32 Slot = Read<int32>(F);
				if (Slot != -1 && Read<int32>(F + 4) == Data) Pointers.Add(Slot, Read<int32>(F + 8));
			}
			const FSection& N = Sections[Names];
			for (int64 F = D.Start + D.Virtual; F + 12 <= int64(D.Start) + D.Exports; F += 12)
			{
				const int32 Object = Read<int32>(F);
				const int64 Name = int64(N.Start) + Read<int32>(F + 8);
				if (Object == -1 || Name < 0 || Name >= Bytes.Num()) continue;
				const char* Text = reinterpret_cast<const char*>(Bytes.GetData() + Name);
				Classes.Add(Object, FString(FCStringAnsi::Strnlen(Text, int32(Bytes.Num() - Name)), Text));
			}
			return true;
		}

		template <typename T>
		T Read(int64 Offset) const
		{
			T Value{};
			if (Offset >= 0 && Offset + int64(sizeof(T)) <= Bytes.Num()) FMemory::Memcpy(&Value, Bytes.GetData() + Offset, sizeof(T));
			return Value;
		}
		/** Reads at an offset in __data__. */
		template <typename T>
		T Get(int32 Offset) const
		{
			return Offset >= 0 && Offset + int64(sizeof(T)) <= DataSize ? Read<T>(DataStart + Offset) : T{};
		}
		FVector3f Vector(int32 Offset) const { return FVector3f(Get<float>(Offset), Get<float>(Offset + 4), Get<float>(Offset + 8)); }
		int32 Pointer(int32 Slot) const { const int32* P = Pointers.Find(Slot); return P ? *P : INDEX_NONE; }
		const FString& Class(int32 Object) const { static const FString None; const FString* C = Classes.Find(Object); return C ? *C : None; }
		/** hkArray: pointer, size, capacity and flags. */
		int32 ArrayData(int32 Offset, int32& OutNum) const
		{
			OutNum = FMath::Clamp(Get<int32>(Offset + 8), 0, 4096);
			return Pointer(Offset);
		}
	};

	/** hkTransform: rotation columns (the w lanes carry other data), then the translation. */
	void ReadFrame(const FPackfile& P, int32 Offset, FVector3f& OutPivot, FVector3f& OutAxis, FVector3f& OutPerp)
	{
		OutAxis = P.Vector(Offset).GetSafeNormal();
		OutPerp = P.Vector(Offset + 16).GetSafeNormal();
		OutPivot = P.Vector(Offset + 48) * CEData::HavokToGame;
	}

	void ReadShape(const FPackfile& P, int32 Shape, const FTransform3f& Frame, TArray<FHavokConvex>& Out, int32 Depth = 0)
	{
		const FString& Class = P.Class(Shape);
		if (Shape == INDEX_NONE || Depth > 4)
		{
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
				ReadShape(P, P.Pointer(I + 80), Local * Frame, Out, Depth + 1);
			}
			return;
		}
		if (!Class.StartsWith(TEXT("hknp")) || !(Class.Contains(TEXT("Convex")) || Class == TEXT("hknpSphereShape") || Class == TEXT("hknpCapsuleShape")))
		{
			return;
		}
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
		if (Object.Value == TEXT("hknpPhysicsSystemData")) { System = &Object.Key; break; }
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
		ReadShape(P, P.Pointer(I), FTransform3f::Identity, Body.Convexes);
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
