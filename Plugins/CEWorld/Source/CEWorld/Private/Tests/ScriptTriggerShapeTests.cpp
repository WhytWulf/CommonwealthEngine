// SPDX-License-Identifier: MIT
// Trigger boxes of script-placed collider objects (CEScriptTrigger): the model's trigger-layer Havok shape, placed
// by the reference's rotation and scale.
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/NifFile.h"
#include "CEScriptTriggerShape.h"
#include "Misc/AutomationTest.h"

namespace ScriptTriggerShapeTests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	/** A body on Layer whose one convex piece is the box Min..Max (mesh space). */
	FHavokBody MakeBody(uint8 Layer, const FVector3f& Min, const FVector3f& Max, float Radius = 0.f)
	{
		FHavokBody Body;
		Body.Layer = Layer;
		FHavokConvex Convex;
		for (int32 i = 0; i < 8; ++i) Convex.Vertices.Add(FVector3f(i & 1 ? Max.X : Min.X, i & 2 ? Max.Y : Min.Y, i & 4 ? Max.Z : Min.Z));
		Convex.Radius = Radius;
		Body.Convexes.Add(Convex);
		return Body;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptTriggerShapeTest, "CommonwealthEngine.World.Scripts.TriggerShape", ScriptTriggerShapeTests::Flags)

bool FCEScriptTriggerShapeTest::RunTest(const FString&)
{
	using namespace ScriptTriggerShapeTests;
	FVector3f Center, Half;

	// No bodies: no box (the caller falls back on the base's bounds).
	{
		FNifMesh Empty;
		TestFalse(TEXT("no bodies, no box"), CEScriptTrigger::BoxOfModel(Empty, Center, Half));
	}

	// A collider model: a small drawn shape, an 80 x 80 x 134 unit trigger-layer body standing on the origin, and a
	// solid body elsewhere that isn't part of the trigger.
	{
		FNifMesh Mesh;
		Mesh.Physics.Bodies.Add(MakeBody(1, FVector3f(200.f, 200.f, 0.f), FVector3f(300.f, 300.f, 10.f)));
		Mesh.Physics.Bodies.Add(MakeBody(CEScriptTrigger::TriggerLayer, FVector3f(-40.f, -40.f, 0.f), FVector3f(40.f, 40.f, 134.f)));
		TestTrue(TEXT("trigger body found"), CEScriptTrigger::BoxOfModel(Mesh, Center, Half));
		TestTrue(TEXT("centre half way up the trigger body"), Center.Equals(FVector3f(0.f, 0.f, 67.f), 0.01f));
		TestTrue(TEXT("half extents of the trigger body only"), Half.Equals(FVector3f(40.f, 40.f, 67.f), 0.01f));
	}

	// No trigger-layer body: every body's shape (a collider authored on another layer), convex radius included.
	{
		FNifMesh Mesh;
		Mesh.Physics.Bodies.Add(MakeBody(15, FVector3f(-10.f, -10.f, 0.f), FVector3f(10.f, 10.f, 20.f), 5.f));
		TestTrue(TEXT("any body when no trigger body"), CEScriptTrigger::BoxOfModel(Mesh, Center, Half));
		TestTrue(TEXT("rounded by the convex radius"), Half.Equals(FVector3f(15.f, 15.f, 15.f), 0.01f));
		TestTrue(TEXT("centre"), Center.Equals(FVector3f(0.f, 0.f, 10.f), 0.01f));
	}

	// The box's centre goes where the reference puts it: turned by its rotation, scaled by its scale.
	{
		FPlacement Ref;
		Ref.Position = FVector3f(1000.f, 2000.f, 50.f);
		const FPlacement Up = CEScriptTrigger::PlacementOfBox(Ref, FVector3f(0.f, 0.f, 67.f));
		TestTrue(TEXT("raised by the centre"), Up.Position.Equals(FVector3f(1000.f, 2000.f, 117.f), 0.01f));
		TestTrue(TEXT("rotation kept"), Up.Rotation.Equals(Ref.Rotation));

		// Heading 90 degrees faces east (+X): the model's +Y goes east, its +X south.
		Ref.Rotation = FVector3f(0.f, 0.f, UE_HALF_PI);
		Ref.Scale = 2.f;
		const FPlacement Ahead = CEScriptTrigger::PlacementOfBox(Ref, FVector3f(0.f, 10.f, 0.f));
		TestTrue(TEXT("model forward turned east and scaled"), Ahead.Position.Equals(FVector3f(1020.f, 2000.f, 50.f), 0.01f));
		const FPlacement Side = CEScriptTrigger::PlacementOfBox(Ref, FVector3f(10.f, 0.f, 0.f));
		TestTrue(TEXT("model right turned south and scaled"), Side.Position.Equals(FVector3f(1000.f, 1980.f, 50.f), 0.01f));
		TestEqual(TEXT("scale kept"), Side.Scale, 2.f);
	}
	return true;
}

#endif
