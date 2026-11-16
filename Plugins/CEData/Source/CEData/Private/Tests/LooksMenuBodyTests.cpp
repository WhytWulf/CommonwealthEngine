// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/LooksMenuBody.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELooksMenuBodyTest, "CommonwealthEngine.Data.LooksMenuBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCELooksMenuBodyTest::RunTest(const FString&)
{
	TArray<FLooksSlider> Sliders;
	FString Error;
	const FString Json = TEXT("[{\"name\":\"$FG-Waist\",\"morph\":\"Waist\",\"minimum\":-2.5,\"maximum\":2.5,\"interval\":0.01,\"gender\":1},")
		TEXT("{\"name\":\"NoMorph\"},{\"morph\":\"Arms\",\"minimum\":1,\"maximum\":0}]");
	if (!TestTrue(Error, CEData::ParseLooksSliders(Json, TEXT("Sliders.esp"), Sliders, Error))) return false;
	if (!TestEqual(TEXT("sliders with a morph"), Sliders.Num(), 2)) return false;
	TestEqual(TEXT("name"), Sliders[0].Name, FString(TEXT("$FG-Waist")));
	TestEqual(TEXT("minimum"), Sliders[0].Minimum, -2.5f);
	TestTrue(TEXT("female only"), Sliders[0].Fits(true) && !Sliders[0].Fits(false));
	TestEqual(TEXT("name defaults to the morph"), Sliders[1].Name, FString(TEXT("Arms")));
	TestTrue(TEXT("range ordered"), Sliders[1].Minimum == 0.f && Sliders[1].Maximum == 1.f);
	TestTrue(TEXT("either sex"), Sliders[1].Fits(true) && Sliders[1].Fits(false));

	FBodyGen Gen;
	CEData::ParseBodyGenTemplates(TEXT("# comment\nCurvy=Waist@0.5:1.0, Boobs Big@0.3\nFlat=Waist@0\n"), Gen.Templates);
	CEData::ParseBodyGenMorphs(TEXT("All|Female|HumanRace=Curvy|Missing\nAll|Male|HumanRace=Flat\nFallout4.esm|2F1E=Flat # Piper\n"), Gen.Rules);
	TestEqual(TEXT("templates"), Gen.Templates.Num(), 2);
	TestEqual(TEXT("rules"), Gen.Rules.Num(), 3);
	for (uint32 Seed = 1; Seed < 20; ++Seed)
	{
		const TArray<TPair<FString, float>> Picked = Gen.Pick(TEXT("Some.esp"), 0x800, true, TEXT("HumanRace"), Seed);
		if (!TestEqual(TEXT("curvy picked (missing template skipped)"), Picked.Num(), 2)) break;
		TestTrue(TEXT("in range"), Picked[0].Key == TEXT("Waist") && Picked[0].Value >= 0.5f && Picked[0].Value <= 1.f);
		TestEqual(TEXT("fixed"), Picked[1].Value, 0.3f);
	}
	TestEqual(TEXT("same seed, same body"), Gen.Pick(TEXT("Some.esp"), 0x800, true, TEXT("HumanRace"), 7)[0].Value,
		Gen.Pick(TEXT("Some.esp"), 0x800, true, TEXT("HumanRace"), 7)[0].Value);
	const TArray<TPair<FString, float>> Piper = Gen.Pick(TEXT("fallout4.esm"), 0x2F1E, true, TEXT("HumanRace"), 3);
	TestTrue(TEXT("an NPC's own rule wins"), Piper.Num() == 1 && Piper[0].Key == TEXT("Waist") && Piper[0].Value == 0.f);
	TestEqual(TEXT("no rule for the race"), Gen.Pick(TEXT("Some.esp"), 0x800, true, TEXT("GhoulRace"), 3).Num(), 0);
	return true;
}

#endif
