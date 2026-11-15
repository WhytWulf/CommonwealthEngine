// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEIdleTree.h"
#include "Misc/AutomationTest.h"

namespace IdleTreeTests
{
	FFormKey Key(uint32 Id) { return FFormKey(FName(TEXT("Test.esm")), Id); }
	FIdleInfo Idle(const TCHAR* Name, uint32 Parent, uint32 Previous, const TCHAR* Event, bool bParent = false)
	{
		FIdleInfo I;
		I.EditorId = Name;
		I.Parent = Key(Parent);
		I.PreviousSibling = Previous ? Key(Previous) : FFormKey();
		I.Event = Event;
		I.Flags = bParent ? 0x1 : 0x0;
		return I;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEIdleTreeTest, "CommonwealthEngine.World.IdleTree",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEIdleTreeTest::RunTest(const FString&)
{
	using namespace IdleTreeTests;
	// Action 0x100: Sit (needs "sit"), Group (a parent with no event: Low, then Wave), Fallback, added out of order.
	FCEIdleTree Tree;
	Tree.Add(Key(4), Idle(TEXT("Fallback"), 0x100, 2, TEXT("idleFallback")));
	Tree.Add(Key(22), Idle(TEXT("Wave"), 2, 21, TEXT("")));
	Tree.Add(Key(1), Idle(TEXT("Sit"), 0x100, 0, TEXT("sitStart")));
	Tree.Add(Key(2), Idle(TEXT("Group"), 0x100, 1, TEXT("dyn_Activation"), true));
	Tree.Add(Key(21), Idle(TEXT("Low"), 2, 0, TEXT("lowStart")));
	Tree.Finish();

	const TArray<FFormKey>* Kids = Tree.GetChildren(Key(0x100));
	TestTrue(TEXT("siblings in their chain's order"), Kids && *Kids == TArray<FFormKey>{ Key(1), Key(2), Key(4) });

	TSet<FString> Holds;
	auto Pick = [&](FCEIdleTree::FPick& Out)
	{
		return Tree.Pick(Key(0x100), [&](const FIdleInfo& I) { return Holds.Contains(I.EditorId); }, Out);
	};
	FCEIdleTree::FPick P;
	Holds = { TEXT("Sit"), TEXT("Group"), TEXT("Wave"), TEXT("Fallback") };
	TestTrue(TEXT("first that passes"), Pick(P) && P.Info->EditorId == TEXT("Sit") && P.Event == TEXT("sitStart"));
	Holds = { TEXT("Group"), TEXT("Wave"), TEXT("Fallback") };
	TestTrue(TEXT("into a parent; a child without an event takes the parent's"), Pick(P) && P.Info->EditorId == TEXT("Wave") && P.Event == TEXT("dyn_Activation"));
	Holds = { TEXT("Group"), TEXT("Fallback") };
	TestTrue(TEXT("a parent with nothing passing under it is passed over"), Pick(P) && P.Info->EditorId == TEXT("Fallback"));
	Holds = { TEXT("Wave"), TEXT("Fallback") };
	TestTrue(TEXT("a failing parent hides its children"), Pick(P) && P.Info->EditorId == TEXT("Fallback"));
	Holds = {};
	TestFalse(TEXT("nothing passes"), Pick(P));
	return true;
}

#endif
