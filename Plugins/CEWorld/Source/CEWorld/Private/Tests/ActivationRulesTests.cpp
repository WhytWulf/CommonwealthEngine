// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEActivationRules.h"
#include "CEData/PluginHeader.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEActivationRulesTest, "CommonwealthEngine.World.ActivationTarget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEActivationRulesTest::RunTest(const FString&)
{
	using namespace CEActivation;
	using CEData::MakeTag;
	const uint32 MISC = MakeTag("MISC"), ACTI = MakeTag("ACTI"), CONT = MakeTag("CONT"), STAT = MakeTag("STAT"), FURN = MakeTag("FURN");

	TestTrue(TEXT("junk is taken"), IsPickupType(MISC));
	TestFalse(TEXT("a desk isn't"), IsPickupType(CONT));

	// A caps stash (a scripted activator) on a desk (a container with drawers): the stash is what E uses.
	TestTrue(TEXT("a scripted activator is used when looked at"), IsDirectlyUsable(ACTI, true));
	TestFalse(TEXT("the desk's lid can't be guessed over the stash"), MayGuessOver(ACTI, true, CONT));
	TestFalse(TEXT("nor a chair near the line of sight"), MayGuessOver(ACTI, true, FURN));
	// An item on a shelf beats a box beside it, and a container looked at beats an item beside it.
	TestFalse(TEXT("an item looked at isn't lost to a box near it"), MayGuessOver(MISC, false, CONT));
	TestFalse(TEXT("a box looked at isn't lost to an item near it"), MayGuessOver(CONT, false, MISC));
	// Looking at a wall, a shelf, or a sign (an activator nothing runs on): guesses are what E finds.
	TestTrue(TEXT("a wall: the door whose box the ray enters"), MayGuessOver(STAT, false, MakeTag("DOOR")));
	TestTrue(TEXT("nothing of the cell hit"), MayGuessOver(0, false, MISC));
	TestFalse(TEXT("an unscripted activator is scenery"), IsDirectlyUsable(ACTI, false));
	TestTrue(TEXT("so things near it may be used"), MayGuessOver(ACTI, false, MISC));
	return true;
}

#endif
