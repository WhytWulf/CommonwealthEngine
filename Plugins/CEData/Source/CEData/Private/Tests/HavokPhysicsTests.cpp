// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/HavokPhysics.h"
#include "CEData/NifFile.h"
#include "HavokTestWriter.h"
#include "NifTestWriter.h"
#include "Misc/AutomationTest.h"

namespace HavokPhysicsTests
{
	constexpr EAutomationTestFlags HavokTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;
	constexpr float HavokMetre = CEData::HavokToGame;
}

using HavokPhysicsTests::HavokMetre;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEHavokHingeTest, "CommonwealthEngine.Data.Assets.HavokHinge", HavokPhysicsTests::HavokTestFlags)
bool FCEHavokHingeTest::RunTest(const FString&)
{
	using CEDataTest::FHavokWriter;
	using CEDataTest::FNifWriter;
	// A flap: node "Flap" one metre along X carries a shape; Havok body 1 (10 kg) swings on a limited hinge about Z
	// against static body 0. Its body info's position is half a metre above the node, as the vanilla skeletons' limbs
	// have it (their centre of mass): shapes and joint frames are in the node's frame all the same.
	FHavokWriter::FHinge Hinge;
	Hinge.BodyPosition = FVector3f(1.f, 0.f, 0.5f);
	const TArray<uint8> Packfile = FHavokWriter::Build(Hinge);

	// The reader on its own.
	{
		FHavokPhysics Physics;
		FString Error;
		if (!TestTrue(FString::Printf(TEXT("packfile read: %s"), *Error), CEData::ReadHavokPhysics(Packfile, Physics, Error)))
		{
			return false;
		}
		if (TestEqual(TEXT("two bodies"), Physics.Bodies.Num(), 2))
		{
			TestFalse(TEXT("body 0 static"), Physics.Bodies[0].bDynamic);
			const FHavokBody& Flap = Physics.Bodies[1];
			TestTrue(TEXT("body 1 dynamic"), Flap.bDynamic);
			TestEqual(TEXT("mass from inverse mass"), Flap.Mass, 10.f, 1e-3f);
			TestEqual(TEXT("linear damping"), Flap.LinearDamping, 0.1f, 1e-5f);
			TestEqual(TEXT("angular damping"), Flap.AngularDamping, 0.05f, 1e-5f);
			TestEqual(TEXT("layer = low 7 bits of the filter"), int32(Flap.Layer), 0x37);
			TestTrue(TEXT("position in game units"), Flap.Position.Equals(FVector3f(HavokMetre, 0.f, 0.5f * HavokMetre), 0.01f));
			if (TestEqual(TEXT("one convex piece"), Flap.Convexes.Num(), 1))
			{
				TestEqual(TEXT("its vertices"), Flap.Convexes[0].Vertices.Num(), 4);
				TestTrue(TEXT("vertex in game units, body frame"), Flap.Convexes[0].Vertices[1].Equals(FVector3f(0.f, -HavokMetre, 0.f), 0.01f));
				TestEqual(TEXT("convex radius"), Flap.Convexes[0].Radius, 0.01f * HavokMetre, 1e-3f);
			}
		}
		if (TestEqual(TEXT("one constraint"), Physics.Constraints.Num(), 1))
		{
			const FHavokConstraint& C = Physics.Constraints[0];
			TestTrue(TEXT("limited hinge"), C.Type == EHavokConstraint::LimitedHinge);
			TestEqual(TEXT("body A"), C.BodyA, 1);
			TestEqual(TEXT("body B"), C.BodyB, 0);
			TestTrue(TEXT("limited"), C.bLimited);
			TestEqual(TEXT("min angle"), C.MinAngle, -1.f, 1e-5f);
			TestEqual(TEXT("max angle"), C.MaxAngle, 0.5f, 1e-5f);
			TestEqual(TEXT("friction torque"), C.MaxFrictionTorque, 0.25f, 1e-5f);
			TestTrue(TEXT("axis"), C.AxisA.Equals(FVector3f(0, 0, 1), 1e-4f));
			TestTrue(TEXT("reference axis"), C.PerpA.Equals(FVector3f(1, 0, 0), 1e-4f));
			TestTrue(TEXT("pivot in A, game units"), C.PivotA.Equals(FVector3f(0, 0, 0.5f * HavokMetre), 0.01f));
		}
	}

	// In a NIF: the body's node becomes a moving part, and shapes and frames are re-expressed in the part's frame.
	FNifWriter W;
	FNifWriter::FXform FlapX;
	FlapX.T = FVector3f(HavokMetre, 0.f, 0.f);
	W.Node(TEXT("Root"), FNifWriter::FXform(), { 1 });                    // 0
	W.Node(TEXT("Flap"), FlapX, { 2 });                                   // 1
	FNifWriter::FShape Board;                                             // 2
	Board.Name = TEXT("Board");
	Board.Positions = { { 0, 0, 0 }, { 0, -60, 0 }, { 0, -60, 10 } };
	Board.Indices = { 0, 1, 2 };
	Board.Shader = 3;
	Board.bFullPrecision = true;
	W.Shape(Board);
	W.LightingShader(FString(), -1);                                      // 3
	W.PhysicsData(Packfile);                                              // 4
	W.CollisionObject(1, 4, 1);                                           // 5
	W.CollisionObject(0, 4, 0);                                           // 6
	const TArray<uint8> Bytes = W.Build();
	FNifMesh Mesh;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), Mesh, Error)))
	{
		return false;
	}
	if (!TestEqual(TEXT("bodies read from the NIF"), Mesh.Physics.Bodies.Num(), 2) || !TestEqual(TEXT("one moving part"), Mesh.Parts.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("the part is the body's node"), Mesh.Parts[0].Node, FString(TEXT("Flap")));
	const FHavokBody& Flap = Mesh.Physics.Bodies[1];
	TestEqual(TEXT("body 1 moves node Flap"), Flap.Node, FString(TEXT("Flap")));
	TestEqual(TEXT("body 1's part"), Flap.Part, 0);
	TestEqual(TEXT("static body 0 has no part"), Mesh.Physics.Bodies[0].Part, int32(INDEX_NONE));
	TestTrue(TEXT("the shape is in the part"), Mesh.Shapes.Num() == 1 && Mesh.Shapes[0].Part == 0);
	if (Flap.Convexes.Num() == 1)
	{
		TestTrue(TEXT("vertex in the node's (part's) frame"), Flap.Convexes[0].Vertices[1].Equals(FVector3f(0.f, -HavokMetre, 0.f), 0.01f));
	}
	if (Mesh.Physics.Constraints.Num() == 1)
	{
		const FHavokConstraint& C = Mesh.Physics.Constraints[0];
		TestTrue(TEXT("pivot A in the part frame"), C.PivotA.Equals(FVector3f(0.f, 0.f, 0.5f * HavokMetre), 0.01f));
		TestTrue(TEXT("pivot B in mesh space (static body on the root node)"), C.PivotB.Equals(FVector3f(HavokMetre, 0.f, 0.5f * HavokMetre), 0.01f));
		TestTrue(TEXT("axis in the part frame"), C.AxisA.Equals(FVector3f(0, 0, 1), 1e-4f));
	}

	// Not a packfile (the collision-layer tests' stand-in): no bodies, no parts, no error.
	{
		FNifWriter L;
		L.Node(TEXT("Plant"), FNifWriter::FXform(), {});
		L.PhysicsSystem({ 15 });
		const TArray<uint8> Plant = L.Build();
		FNifMesh PlantMesh;
		TestTrue(TEXT("stand-in data parses"), CEData::ReadNif(TConstArrayView64<uint8>(Plant.GetData(), Plant.Num()), PlantMesh, Error));
		TestEqual(TEXT("stand-in data: no bodies"), PlantMesh.Physics.Bodies.Num(), 0);
	}
	return true;
}

#endif
