// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "../CEGrab.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEGrabRulesTest, "CommonwealthEngine.Gameplay.GrabRules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEGrabRulesTest::RunTest(const FString&)
{
	using namespace CEGrab;
	const FSettings S; // the game's fZKeyMaxForce 175; drags up to 150 kg

	// Strength 5 is the average arm: MaxForce / g lifted, MaxDragKg dragged.
	TestEqual(TEXT("Strength 5 scales by 1"), StrengthScale(5.f, S), 1.f, 1e-4f);
	TestEqual(TEXT("lifts about 17.8 kg at Strength 5"), LiftKg(5.f, S), 175.f / 9.81f, 1e-3f);
	TestEqual(TEXT("drags 150 kg at Strength 5"), DragKg(5.f, S), 150.f, 1e-3f);
	TestTrue(TEXT("stronger lifts more"), LiftKg(10.f, S) > LiftKg(5.f, S) && LiftKg(5.f, S) > LiftKg(1.f, S));
	TestTrue(TEXT("no Strength still lifts a little"), LiftKg(0.f, S) > 0.f);

	// A bottle, a toolbox, a body, an engine block.
	TestEqual(TEXT("a bottle is lifted"), HoldFor(0.5f, 1.f, S), EHold::Lift);
	TestEqual(TEXT("20 kg is dragged by the average arm"), HoldFor(20.f, 5.f, S), EHold::Drag);
	TestEqual(TEXT("20 kg is lifted by the strongest"), HoldFor(20.f, 10.f, S), EHold::Lift);
	TestEqual(TEXT("a body (80 kg) is dragged"), HoldFor(80.f, 5.f, S), EHold::Drag);
	TestEqual(TEXT("a 100 kg body is too heavy for Strength 1 (drags 90 kg)"), HoldFor(100.f, 1.f, S), EHold::None);
	TestEqual(TEXT("300 kg can't be moved at Strength 5"), HoldFor(300.f, 5.f, S), EHold::None);
	TestEqual(TEXT("massless isn't held"), HoldFor(0.f, 5.f, S), EHold::None);

	// Held where it was picked up, within reason.
	TestEqual(TEXT("picked up close: held a little out"), HoldDistance(10.f, S), S.MinDistance);
	TestEqual(TEXT("picked up far: pulled in"), HoldDistance(400.f, S), S.MaxDistance);
	TestEqual(TEXT("picked up in between: held there"), HoldDistance(120.f, S), 120.f);

	// Lifted: along the view; dragged: kept low.
	const FVector Eyes(0, 0, 170);
	const FVector Up = FVector(1, 0, 1).GetSafeNormal();
	const FVector Lifted = HoldTarget(Eyes, Up, 100.f, EHold::Lift, 0.0, S);
	TestEqual(TEXT("lifted follows the view up"), Lifted.Z, 170.0 + 100.0 * Up.Z, 1e-3);
	const FVector Dragged = HoldTarget(Eyes, Up, 100.f, EHold::Drag, 0.0, S);
	TestEqual(TEXT("dragged stays near the ground"), Dragged.Z, double(S.DragRise), 1e-3);
	TestEqual(TEXT("dragged still follows the view across"), Dragged.X, Lifted.X, 1e-3);

	// Let go when stuck or pulled away, not when a quick turn of the view leaves it behind for a moment.
	TestFalse(TEXT("close to where it's held"), ShouldLetGo(20.f, 120.f, 0.f, S));
	TestFalse(TEXT("a flick of the view: catching up"), ShouldLetGo(S.BreakGap + 50.f, 120.f, S.StuckSeconds * 0.5f, S));
	TestTrue(TEXT("stuck behind something"), ShouldLetGo(S.BreakGap + 1.f, 120.f, S.StuckSeconds, S));
	TestTrue(TEXT("left far behind (a teleport)"), ShouldLetGo(10.f, S.BreakReach + 1.f, 0.f, S));
	return true;
}

#endif
