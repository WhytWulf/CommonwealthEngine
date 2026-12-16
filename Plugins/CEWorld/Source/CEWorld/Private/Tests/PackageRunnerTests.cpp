// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEPackageRunner.h"
#include "Misc/AutomationTest.h"

namespace PackageRunnerTests
{
	FPackageBranch Branch(const TCHAR* Type, int32 Children, uint32 Flags = 0)
	{
		FPackageBranch B;
		B.Type = Type;
		B.ChildCount = Children;
		B.BranchFlags = Flags;
		return B;
	}
	FPackageBranch Procedure(const TCHAR* Name, bool bFails = false)
	{
		FPackageBranch B;
		B.Type = TEXT("Procedure");
		B.Procedure = Name;
		if (bFails) B.Conditions.AddDefaulted(); // the check below fails any branch with conditions
		return B;
	}
	FString Name(const FCEPackageRunner& R) { return R.GetCurrentProcedure() ? R.GetCurrentProcedure()->Procedure : FString(TEXT("(done)")); }
}

/** The procedure trees packages (and their templates) have: a sandbox's sequence, selectors, failing conditions, nesting. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPackageRunnerTest, "CommonwealthEngine.World.PackageRunner",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEPackageRunnerTest::RunTest(const FString&)
{
	using namespace PackageRunnerTests;
	auto Check = [](TConstArrayView<FCondition> Conditions) { return Conditions.IsEmpty(); };
	{
		// The Sandbox template: Sequence { Travel (conditioned: skipped here), UnlockDoors, Sandbox }.
		FPackageInfo P;
		P.Tree = { Branch(TEXT("Sequence"), 3), Procedure(TEXT("Travel"), true), Procedure(TEXT("UnlockDoors")), Procedure(TEXT("Sandbox")) };
		FCEPackageRunner R;
		R.Start(P, Check);
		TestEqual(TEXT("travel's conditions fail: unlock doors"), Name(R), FString(TEXT("UnlockDoors")));
		R.Complete(Check);
		TestEqual(TEXT("then sandbox"), Name(R), FString(TEXT("Sandbox")));
		R.Complete(Check);
		TestTrue(TEXT("then done"), R.IsComplete());
	}
	{
		// Sequence { Travel, Selector { Sleep (fails), Sit, Wait }, Wait }; nested.
		FPackageInfo P;
		P.Tree = { Branch(TEXT("Sequence"), 3), Procedure(TEXT("Travel")), Branch(TEXT("Selector"), 3), Procedure(TEXT("Sleep"), true),
			Procedure(TEXT("Sit")), Procedure(TEXT("Wait")), Procedure(TEXT("Eat")) };
		FCEPackageRunner R;
		R.Start(P, Check);
		TestEqual(TEXT("travel first"), Name(R), FString(TEXT("Travel")));
		R.Complete(Check);
		TestEqual(TEXT("the selector's first that holds"), Name(R), FString(TEXT("Sit")));
		R.Complete(Check);
		TestEqual(TEXT("a selector runs one child, then the sequence goes on"), Name(R), FString(TEXT("Eat")));
	}
	{
		// Simultaneous { Headtrack, Patrol }: the activity is the patrol.
		FPackageInfo P;
		P.Tree = { Branch(TEXT("Simultaneous"), 2), Procedure(TEXT("Headtrack")), Procedure(TEXT("Patrol")) };
		FCEPackageRunner R;
		R.Start(P, Check);
		TestEqual(TEXT("patrol, not head tracking"), Name(R), FString(TEXT("Patrol")));
	}
	{
		// Simultaneous { GuardArea, Sequence { Travel, ForceGreet } } (ForceGreetPatrolGuardArea): it walks up and
		// greets, guarding meanwhile; with nothing else it can do, it guards.
		FPackageInfo P;
		P.Tree = { Branch(TEXT("Simultaneous"), 2), Procedure(TEXT("GuardArea")), Branch(TEXT("Sequence"), 2), Procedure(TEXT("Travel")), Procedure(TEXT("ForceGreet")) };
		FCEPackageRunner R;
		R.Start(P, Check);
		TestEqual(TEXT("travels, not just guarding"), Name(R), FString(TEXT("Travel")));
		TestEqual(TEXT("the guard runs alongside"), R.GetBackground(), 1);
		R.Complete(Check);
		TestEqual(TEXT("then greets"), Name(R), FString(TEXT("ForceGreet")));
		R.Complete(Check);
		TestTrue(TEXT("done with the branch"), R.IsComplete());
		TestEqual(TEXT("no guard once the branch is done"), R.GetBackground(), int32(INDEX_NONE));
		FPackageInfo Alone;
		Alone.Tree = { Branch(TEXT("Simultaneous"), 2), Procedure(TEXT("GuardArea")), Procedure(TEXT("Headtrack")) };
		R.Start(Alone, Check);
		TestEqual(TEXT("a guard with only head tracking beside it guards"), Name(R), FString(TEXT("GuardArea")));
	}
	{
		// Stacked { Patrol, Sandbox }: which child it runs is reported, for looking at it again later.
		FPackageInfo P;
		P.Tree = { Branch(TEXT("Stacked"), 2), Procedure(TEXT("Patrol")), Procedure(TEXT("Sandbox")) };
		FCEPackageRunner R;
		R.Start(P, Check);
		TestTrue(TEXT("has a stacked branch"), R.HasStacked());
		TestEqual(TEXT("stacked runs its first child"), R.GetStackedChoice(), 1);
	}
	{
		// A repeating sequence goes round again.
		FPackageInfo P;
		P.Tree = { Branch(TEXT("Sequence"), 2, 0x1), Procedure(TEXT("Travel")), Procedure(TEXT("Wait")) };
		FCEPackageRunner R;
		R.Start(P, Check);
		R.Complete(Check);
		R.Complete(Check);
		TestEqual(TEXT("round again"), Name(R), FString(TEXT("Travel")));
	}
	{
		// A package whose root conditions fail does nothing; a lone procedure is the package.
		FPackageInfo P;
		P.Tree = { Procedure(TEXT("Sandbox")) };
		FCEPackageRunner R;
		R.Start(P, Check);
		TestEqual(TEXT("a lone procedure"), Name(R), FString(TEXT("Sandbox")));
		P.Tree = { Procedure(TEXT("Sandbox"), true) };
		R.Start(P, Check);
		TestTrue(TEXT("conditions fail: complete at once"), R.IsComplete());
	}
	return true;
}

#endif
