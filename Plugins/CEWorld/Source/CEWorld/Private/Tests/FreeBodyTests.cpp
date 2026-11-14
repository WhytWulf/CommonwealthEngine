// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEAssetCache.h"
#include "CEData/NifFile.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEFreeBodyTest, "CommonwealthEngine.World.FreeBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEFreeBodyTest::RunTest(const FString&)
{
	// A bottle: one dynamic body with a shape, on the clutter layer, no joints.
	FNifMesh Bottle;
	FHavokBody& Body = Bottle.Physics.Bodies.AddDefaulted_GetRef();
	Body.bDynamic = true;
	Body.Mass = 0.5f;
	Body.Layer = 4;
	Body.Convexes.AddDefaulted_GetRef().Vertices = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
	TestTrue(TEXT("clutter body moves the whole mesh"), UCEAssetCache::FreeBodyOf(Bottle) == &Bottle.Physics.Bodies[0]);

	FNifMesh Building = Bottle;
	Building.Physics.Bodies[0].Layer = 2; // animated static: keyframed, not loose
	TestNull(TEXT("not on a clutter-like layer"), UCEAssetCache::FreeBodyOf(Building));

	FNifMesh Fixed = Bottle;
	Fixed.Physics.Bodies[0].bDynamic = false;
	TestNull(TEXT("static body"), UCEAssetCache::FreeBodyOf(Fixed));

	FNifMesh Debris = Bottle;
	Debris.Physics.Bodies.Add(Bottle.Physics.Bodies[0]);
	TestNull(TEXT("several bodies (debris, ragdolls) aren't one loose object"), UCEAssetCache::FreeBodyOf(Debris));

	FNifMesh Jointed = Bottle;
	Jointed.Physics.Constraints.AddDefaulted();
	TestNull(TEXT("jointed bodies are parts (StartPhysics)"), UCEAssetCache::FreeBodyOf(Jointed));

	FNifMesh Shapeless = Bottle;
	Shapeless.Physics.Bodies[0].Convexes.Reset();
	TestNull(TEXT("no shape to simulate"), UCEAssetCache::FreeBodyOf(Shapeless));
	return true;
}

#endif
