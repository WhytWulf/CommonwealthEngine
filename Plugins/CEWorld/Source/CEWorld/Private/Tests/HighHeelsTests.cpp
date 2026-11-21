// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEWorld/CEHighHeels.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEHighHeelsTest, "CommonwealthEngine.World.HighHeels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCEHighHeelsTest::RunTest(const FString& Parameters)
{
	// Height files as mods ship them: any case, Windows line ends, a trailing newline or none.
	float H = 0.f;
	TestTrue(TEXT("Height="), CEWorld::ParseHeelText(TEXT("Height=11.0"), H) && FMath::IsNearlyEqual(H, 11.f));
	TestTrue(TEXT("height= with CRLF"), CEWorld::ParseHeelText(TEXT("height=0\r\n"), H) && H == 0.f);
	TestTrue(TEXT("blank line first"), CEWorld::ParseHeelText(TEXT("\nheight=18\n"), H) && FMath::IsNearlyEqual(H, 18.f));
	TestFalse(TEXT("no height"), CEWorld::ParseHeelText(TEXT("Something=3"), H));
	TestFalse(TEXT("not a number"), CEWorld::ParseHeelText(TEXT("Height=tall"), H));

	FCEHeelSettings S;
	S.bInstalled = true;
	S.Races = { TEXT("humanrace") };
	S.FurnitureKeywords = { TEXT("animfurnwalllean") };
	TestTrue(TEXT("listed race"), S.Allows(false, true, TEXT("HumanRace"), false));
	TestTrue(TEXT("human skeleton, unlisted race"), S.Allows(false, true, TEXT("ModRace"), true));
	TestFalse(TEXT("neither"), S.Allows(false, true, TEXT("ModRace"), false));
	S.Gender = 1;
	TestFalse(TEXT("female only"), S.Allows(false, false, TEXT("HumanRace"), true));
	S.Gender = 0;
	S.bNPCs = false;
	TestFalse(TEXT("NPCs off"), S.Allows(false, true, TEXT("HumanRace"), true));
	TestTrue(TEXT("player still on"), S.Allows(true, true, TEXT("HumanRace"), true));
	S.bInstalled = false;
	TestFalse(TEXT("not installed"), S.Allows(true, true, TEXT("HumanRace"), true));

	const TArray<FString> Lean = { TEXT("AnimFurnWallLean") }, Chair = { TEXT("AnimFurnChairSitAnims") };
	TestTrue(TEXT("keyword furniture drops it"), S.DropsIn(true, Lean));
	TestFalse(TEXT("other furniture keeps it"), S.DropsIn(true, Chair));
	TestFalse(TEXT("not in furniture"), S.DropsIn(false, Lean));
	S.FurnitureMode = 2;
	TestTrue(TEXT("always"), S.DropsIn(true, Chair));
	S.FurnitureMode = 0;
	TestFalse(TEXT("never"), S.DropsIn(true, Lean));
	return true;
}

#endif
