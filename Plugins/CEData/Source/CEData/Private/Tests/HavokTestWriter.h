// SPDX-License-Identifier: MIT
// Test helper: writes a small Havok (hknp, 2014) binary packfile like those inside Fallout 4's bhkPhysicsSystem
// blocks: a physics system with a static body and a dynamic one on a limited hinge.
#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace CEDataTest
{
	class FHavokWriter
	{
	public:
		/** Lengths in Havok metres. */
		struct FHinge
		{
			FVector3f BodyPosition = FVector3f(1.f, 0.f, 0.f);
			float InverseMass = 0.1f;
			float LinearDamping = 0.1f;
			float AngularDamping = 0.05f;
			uint32 Filter = 0x8037;
			/** Convex shape of the dynamic body, in its frame. */
			TArray<FVector3f> Vertices = { { 0, 0, 0 }, { 0, -1, 0 }, { 0, -1, 0.2f }, { 0.02f, 0, 0.2f } };
			FVector3f Axis = FVector3f(0, 0, 1);
			FVector3f Perp = FVector3f(1, 0, 0);
			FVector3f PivotA = FVector3f(0, 0, 0.5f);
			FVector3f PivotB = FVector3f(1, 0, 0.5f);
			float MinAngle = -1.f;
			float MaxAngle = 0.5f;
			float FrictionTorque = 0.25f;
			/** The dynamic body's shape's Havok material id (its user data); 0 = none. */
			uint32 ShapeMaterial = 0;
		};

		static TArray<uint8> Build(const FHinge& H)
		{
			// __data__ layout (offsets within the section).
			constexpr int32 System = 0x000, Properties = 0x080, Motions = 0x0C0, Bodies = 0x130, Constraints = 0x1F0, Shape = 0x210,
				Vertices = Shape + 0x50, Hinge = 0x2A0, DataSize = 0x3D0;
			TArray<uint8> D;
			D.AddZeroed(DataSize);
			auto Set = [&D](int32 At, auto V) { FMemory::Memcpy(D.GetData() + At, &V, sizeof(V)); };
			auto SetVector = [&](int32 At, const FVector3f& V, float W = 0.f) { Set(At, V.X); Set(At + 4, V.Y); Set(At + 8, V.Z); Set(At + 12, W); };
			auto Array = [&](int32 At, int32 Num) { Set(At + 8, Num); Set(At + 12, uint32(Num) | 0x80000000u); };
			TArray<TPair<int32, int32>> Local;

			Array(System + 32, 1); Local.Add({ System + 32, Properties });
			Array(System + 48, 1); Local.Add({ System + 48, Motions });
			Array(System + 64, 2); Local.Add({ System + 64, Bodies });
			Array(System + 80, 1); Local.Add({ System + 80, Constraints });

			Set(Properties + 0x08, 1.f); // gravity factor
			Set(Properties + 0x18, H.LinearDamping);
			Set(Properties + 0x1c, H.AngularDamping);
			Set(Motions + 0, uint16(0));
			Set(Motions + 4, H.InverseMass);

			// Body 0: static, no shape. Body 1: dynamic, motion 0.
			for (int32 b = 0; b < 2; ++b)
			{
				const int32 At = Bodies + b * 96;
				Set(At + 8, 0x7FFFFFFFu);
				Set(At + 12, b == 0 ? 0x7FFFFFFFu : 0u);
				Set(At + 16, uint8(0xFF));
				Set(At + 20, b == 0 ? 1u : H.Filter);
				SetVector(At + 0x30, b == 0 ? FVector3f::ZeroVector : H.BodyPosition);
				SetVector(At + 0x40, FVector3f::ZeroVector, 1.f); // identity orientation (x y z w)
			}
			Local.Add({ Bodies + 96, Shape });

			Local.Add({ Constraints, Hinge });
			Set(Constraints + 8, 1);  // body A
			Set(Constraints + 12, 0); // body B

			Set(Shape + 0x14, 0.01f); // convex radius
			Set(Shape + 0x18, H.ShapeMaterial); // user data: the surface material
			Set(Shape + 0x30, uint16(H.Vertices.Num()));
			Set(Shape + 0x32, uint16(Vertices - (Shape + 0x30)));
			for (int32 v = 0; v < H.Vertices.Num(); ++v) SetVector(Vertices + v * 16, H.Vertices[v], 0.5f);

			// Limited hinge: local transforms (axis, perpendicular, their cross, pivot) per body, friction, limit.
			Set(Hinge + 0x20, uint16(2));
			for (int32 Side = 0; Side < 2; ++Side)
			{
				const int32 At = Hinge + 0x30 + Side * 64;
				SetVector(At, H.Axis);
				SetVector(At + 16, H.Perp);
				SetVector(At + 32, FVector3f::CrossProduct(H.Axis, H.Perp));
				SetVector(At + 48, Side == 0 ? H.PivotA : H.PivotB);
			}
			Set(Hinge + 0xb0, uint16(23));
			Set(Hinge + 0xc0, uint16(18));
			Set(Hinge + 0xe8, uint16(17)); Set(Hinge + 0xea, uint8(1)); Set(Hinge + 0xec, uint8(1)); Set(Hinge + 0xf0, H.FrictionTorque);
			Set(Hinge + 0xf8, uint16(14)); Set(Hinge + 0xfa, uint8(1)); Set(Hinge + 0xfc, H.MinAngle); Set(Hinge + 0x100, H.MaxAngle);
			Set(Hinge + 0x108, uint16(12));
			Set(Hinge + 0x118, uint16(5));

			// __classnames__: hash, 0x09, name.
			TArray<uint8> Names;
			auto AddName = [&Names](const char* Name)
			{
				Names.AddZeroed(4);
				Names.Add(0x09);
				const int32 At = Names.Num();
				Names.Append(reinterpret_cast<const uint8*>(Name), FCStringAnsi::Strlen(Name) + 1);
				return At;
			};
			const int32 SystemName = AddName("hknpPhysicsSystemData");
			const int32 ShapeName = AddName("hknpConvexPolytopeShape");
			const int32 HingeName = AddName("hkpLimitedHingeConstraintData");
			while (Names.Num() % 16) Names.Add(0xFF);

			// Fixup tables after the data.
			TArray<uint8> Section = D;
			auto Put = [&Section](auto V) { const int32 At = Section.AddUninitialized(sizeof(V)); FMemory::Memcpy(Section.GetData() + At, &V, sizeof(V)); };
			const int32 LocalAt = Section.Num();
			for (const TPair<int32, int32>& F : Local) { Put(F.Key); Put(F.Value); }
			const int32 GlobalAt = Section.Num();
			const int32 VirtualAt = Section.Num();
			Put(System); Put(0); Put(SystemName);
			Put(Shape); Put(0); Put(ShapeName);
			Put(Hinge); Put(0); Put(HingeName);
			const int32 ExportsAt = Section.Num();

			TArray<uint8> Out;
			auto Out32 = [&Out](uint32 V) { const int32 At = Out.AddUninitialized(4); FMemory::Memcpy(Out.GetData() + At, &V, 4); };
			Out32(0x57E0E057u); Out32(0x10C0C010u); Out32(0); Out32(11);
			Out.Append({ 8, 1, 0, 1 });
			Out32(3); Out32(2); Out32(0); Out32(0); Out32(0);
			const char Version[16] = "hk_2014.1.0-r1";
			Out.Append(reinterpret_cast<const uint8*>(Version), 16);
			Out32(0); Out32(0x0000FFFFu); // flags; max predicate -1, no predicate array
			const int32 Headers = Out.Num();
			Out.AddZeroed(3 * 64);
			auto Header = [&](int32 Index, const char* Tag, int32 Start, int32 LocalOff, int32 GlobalOff, int32 VirtualOff, int32 ExportsOff)
			{
				uint8* H = Out.GetData() + Headers + Index * 64;
				FMemory::Memcpy(H, Tag, FCStringAnsi::Strlen(Tag));
				const int32 Fields[7] = { Start, LocalOff, GlobalOff, VirtualOff, ExportsOff, ExportsOff, ExportsOff };
				FMemory::Memcpy(H + 20, Fields, sizeof(Fields));
			};
			const int32 NamesStart = Out.Num();
			Out.Append(Names);
			const int32 TypesStart = Out.Num();
			const int32 DataStart = Out.Num();
			Out.Append(Section);
			Header(0, "__classnames__", NamesStart, Names.Num(), Names.Num(), Names.Num(), Names.Num());
			Header(1, "__types__", TypesStart, 0, 0, 0, 0);
			Header(2, "__data__", DataStart, LocalAt, GlobalAt, VirtualAt, ExportsAt);
			return Out;
		}
	};
}

#endif
