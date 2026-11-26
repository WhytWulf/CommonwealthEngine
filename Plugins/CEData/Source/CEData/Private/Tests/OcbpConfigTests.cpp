// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEData/OcbpConfig.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEOcbpConfigTest, "CommonwealthEngine.Data.OcbpConfig",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCEOcbpConfigTest::RunTest(const FString&)
{
	// Shaped like a modlist's preset (neutral bone names): attach sets, whitelist, sections, overrides.
	const FString Ini = TEXT(
		"; preset\n[General]\nplayerOnly=0\ndetectArmor=1\nuseWhitelist=1\n\n"
		"[Attach]\nTail_01=Tail\nTail_02=Tail\nSkirt_L=Skirt\n\n[Attach.A]\nTail_01=Tail.A\n\n"
		"[Whitelist]\nTail_01=TestRace:female,OtherRace\nTail_02=TestRace:male\n\n"
		"[Tail]\nstiffness=7.5\ndamping=1.8 ; comment\nmaxoffsetX=20\n\n[Tail.A]\nstiffness=3\n\n[Skirt]\nstiffness=2\n\n"
		"[Override:Tail_01]\ndamping=0.5\n");
	const FOcbpConfig C = CEData::ReadOcbpConfig(Ini);
	TestTrue(TEXT("general"), C.bDetectArmor && C.bUseWhitelist && !C.bPlayerOnly);
	TestEqual(TEXT("attach"), C.Attach.Num(), 3);
	TestEqual(TEXT("whitelist entries"), C.Whitelist.FindRef(TEXT("tail_01")).Num(), 2);

	const auto Female = C.BonesFor(TEXT("TestRace"), true, false, true);
	if (!TestEqual(TEXT("female: Tail_01 and the unlisted skirt"), Female.Num(), 2)) return false;
	TestEqual(TEXT("bone name as written"), Female[0].Key, FString(TEXT("Tail_01")));
	TestEqual(TEXT("section value"), Female[0].Value.FindRef(TEXT("stiffness")), 7.5f);
	TestEqual(TEXT("override"), Female[0].Value.FindRef(TEXT("damping")), 0.5f);
	TestEqual(TEXT("comment dropped"), C.Sections.FindRef(TEXT("tail")).FindRef(TEXT("damping")), 1.8f);

	const auto Male = C.BonesFor(TEXT("TestRace"), false, false, false);
	TestTrue(TEXT("male: Tail_02 and the skirt"), Male.Num() == 2 && Male[0].Key == TEXT("Tail_02"));
	TestEqual(TEXT("other race, either sex"), C.BonesFor(TEXT("OtherRace"), false, false, false).Num(), 2);

	const auto Armored = C.BonesFor(TEXT("TestRace"), true, true, false);
	TestTrue(TEXT("armoured set"), Armored.Num() == 1 && Armored[0].Value.FindRef(TEXT("stiffness")) == 3.f);
	return true;
}

#endif
