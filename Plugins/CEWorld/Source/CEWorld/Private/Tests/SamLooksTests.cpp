// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEWorld/CESamLooks.h"
#include "CEData/LooksMenuBody.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamLooksMorphPagesTest, "CommonwealthEngine.World.SamLooks.MorphPages",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamLooksMorphPagesTest::RunTest(const FString& Parameters)
{
	const FString A = TEXT("<?xml version=\"1.0\"?>\r\n<SliderCategories>\r\n")
		TEXT("\t<Category name=\"Torso\" defaultHidden=\"false\">\r\n")
		TEXT("\t\t<Slider name=\"Waist\" displayname=\"Waist Size\" />\r\n")
		TEXT("\t\t<Slider name=\"NotInBody\" displayname=\"Missing\" />\r\n")
		TEXT("\t</Category>\r\n<!-- <Category name=\"Commented\"> -->\r\n")
		TEXT("\t<Category name=\"Legs\">\r\n\t\t<Slider name=\"Thighs\" displayname=\"Thighs &amp; Hips\"/>\r\n\t</Category>\r\n</SliderCategories>\r\n");
	const FString B = TEXT("<SliderCategories><Category name=\"torso\"><Slider name=\"Belly\"/><Slider name=\"waist\" displayname=\"Dup\"/></Category></SliderCategories>");
	TArray<CESam::FBodyMorphCategory> Categories;
	CESam::ParseSliderCategories(A, Categories);
	CESam::ParseSliderCategories(B, Categories);
	if (!TestEqual(TEXT("two categories (same names merge, comments skipped)"), Categories.Num(), 2)) return false;
	TestEqual(TEXT("torso sliders"), Categories[0].Morphs.Num(), 3);
	TestEqual(TEXT("display name"), Categories[0].Labels[0], FString(TEXT("Waist Size")));
	TestEqual(TEXT("entities"), Categories[1].Labels[0], FString(TEXT("Thighs & Hips")));

	auto Slider = [](const TCHAR* Morph, const TCHAR* Name, int32 Gender)
	{
		FLooksSlider S;
		S.Morph = Morph;
		S.Name = Name;
		S.Gender = Gender;
		return S;
	};
	const TArray<FLooksSlider> Sliders = { Slider(TEXT("Waist"), TEXT("Waist"), 1), Slider(TEXT("Belly"), TEXT("Belly LM"), -1),
		Slider(TEXT("Thighs"), TEXT("Thighs"), 0), Slider(TEXT("Extra"), TEXT("Extra Thing"), 1) };
	const TArray<CESam::FBodyMorphCategory> Female = CESam::BodyMorphCategories(Categories, Sliders, true);
	if (!TestEqual(TEXT("female: torso and other"), Female.Num(), 2)) return false;
	TestEqual(TEXT("torso first"), Female[0].Name, FString(TEXT("Torso")));
	TestEqual(TEXT("only sliders the body has"), Female[0].Morphs.Num(), 2);
	TestEqual(TEXT("label from the slider when the category has none"), Female[0].Labels[1], FString(TEXT("Belly LM")));
	TestEqual(TEXT("the rest under Other"), Female[1].Name, FString(TEXT("Other")));
	TestEqual(TEXT("other holds Extra"), Female[1].Morphs[0], FString(TEXT("Extra")));
	const TArray<CESam::FBodyMorphCategory> Male = CESam::BodyMorphCategories(Categories, Sliders, false);
	TestEqual(TEXT("male: torso (belly) and legs"), Male.Num(), 2);
	const TArray<CESam::FBodyMorphCategory> NoCategories = CESam::BodyMorphCategories({}, Sliders, true);
	if (TestEqual(TEXT("no categories: one page"), NoCategories.Num(), 1)) TestEqual(TEXT("All"), NoCategories[0].Name, FString(TEXT("All")));
	TestEqual(TEXT("no sliders: no pages"), CESam::BodyMorphCategories(Categories, {}, true).Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamLooksPresetTest, "CommonwealthEngine.World.SamLooks.BodySlidePreset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamLooksPresetTest::RunTest(const FString& Parameters)
{
	const FString Xml = TEXT("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<SliderPresets>\n")
		TEXT("\t<Preset name=\"First\" set=\"Body\">\n\t\t<Group name=\"G\"/>\n")
		TEXT("\t\t<SetSlider name=\"Waist\" size=\"small\" value=\"20\"/>\n\t\t<SetSlider name=\"Waist\" size=\"big\" value=\"60\"/>\n")
		TEXT("\t\t<SetSlider name=\"Belly\" size=\"big\" value=\"-30\"/>\n\t</Preset>\n")
		TEXT("\t<Preset name=\"Second\"><SetSlider name=\"Other\" size=\"big\" value=\"100\"/></Preset>\n</SliderPresets>\n");
	CESam::FBodySlidePreset P;
	if (!TestTrue(TEXT("reads"), CESam::ParseBodySlidePreset(Xml, P))) return false;
	TestEqual(TEXT("first preset"), P.Name, FString(TEXT("First")));
	if (!TestEqual(TEXT("big values only"), P.Sliders.Num(), 2)) return false;
	TestEqual(TEXT("waist"), P.Sliders[0].Value, 60.f);
	TestEqual(TEXT("negative"), P.Sliders[1].Value, -30.f);
	TestFalse(TEXT("no preset"), CESam::ParseBodySlidePreset(TEXT("<SliderPresets/>"), P));

	CESam::FBodySlidePreset Made;
	Made.Name = TEXT("Mine & \"yours\"");
	Made.Sliders = { { TEXT("Waist"), 45.f }, { TEXT("Belly Big"), 120.f } };
	CESam::FBodySlidePreset Back;
	TestTrue(TEXT("round trip"), CESam::ParseBodySlidePreset(CESam::WriteBodySlidePreset(Made), Back));
	TestEqual(TEXT("name escaped and back"), Back.Name, Made.Name);
	if (TestEqual(TEXT("sliders back"), Back.Sliders.Num(), 2)) TestEqual(TEXT("spaced name"), Back.Sliders[1].Key, FString(TEXT("Belly Big")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamLooksHairFavoritesTest, "CommonwealthEngine.World.SamLooks.HairFavorites",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamLooksHairFavoritesTest::RunTest(const FString& Parameters)
{
	const TArray<CESam::FHairFavorite> List = {
		{ FFormKey(FName(TEXT("Fallout4.esm")), 0x2A1B), FFormKey() },
		{ FFormKey(FName(TEXT("Hair.esp")), 0x800), FFormKey(FName(TEXT("Fallout4.esm")), 0x1234) } };
	const TArray<CESam::FHairFavorite> Back = CESam::ParseHairFavorites(CESam::WriteHairFavorites(List));
	if (!TestEqual(TEXT("two back"), Back.Num(), 2)) return false;
	TestTrue(TEXT("same"), Back[0] == List[0] && Back[1] == List[1]);
	TestEqual(TEXT("junk reads as none"), CESam::ParseHairFavorites(TEXT("{\"x\":1}")).Num(), 0);
	return true;
}

#endif
