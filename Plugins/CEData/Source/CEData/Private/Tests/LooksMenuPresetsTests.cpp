// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/LooksMenuPresets.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELooksMenuPresetsTest, "CommonwealthEngine.Data.LooksMenuPresets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCELooksMenuPresetsTest::RunTest(const FString&)
{
	const FString Json = TEXT(R"({
		"BodyMorphs": { "Waist": 0.5 },
		"Gender": 1,
		"HairColor": "Fallout4.esm|19EE67",
		"HeadParts": [ "Fallout4.esm|14EC28", "MiscHairstyle.esp|000835", "nonsense" ],
		"Morphs": { "Presets": { "36EF34EF": 1, "36EF35D8": -0.5 }, "Regions": { "186A0": [ 0.1, 0.2, 0.3, 0, 0, 0, 1, 0 ] }, "Values": [ 0, 0, 0, 0, 0 ] },
		"Overlays": [ { "priority": 5, "template": "Anal_1", "tint": [ 1, 0.5, 0, 0.25 ] }, { "template": "ws_pubes", "scaleUV": [ 0, 0 ], "offsetUV": [ 0, -0.01 ] } ],
		"Skin": "FemaleSkinHiPolyHead_seamless",
		"TintOrder": [ "4DF" ],
		"Tints": { "4DF": { "Percent": 100, "Type": 2 }, "484": { "Color": 14211817, "ColorID": 1158, "Percent": 80, "Type": 1 } },
		"Weight": [ 0.5, 0.25, 0.25 ]
	})");
	FLooksPreset P;
	FString Error;
	if (!TestTrue(Error, CEData::ParseLooksPreset(Json, TEXT("Olivia"), P, Error))) return false;
	TestEqual(TEXT("name"), P.Name, FString(TEXT("Olivia")));
	TestEqual(TEXT("gender"), P.Gender, 1);
	TestTrue(TEXT("hair colour"), P.HairColor == FFormKey(FName(TEXT("Fallout4.esm")), 0x19EE67));
	TestEqual(TEXT("head parts (bad one skipped)"), P.HeadParts.Num(), 2);
	TestTrue(TEXT("mod part"), P.HeadParts.Num() == 2 && P.HeadParts[1] == FFormKey(FName(TEXT("MiscHairstyle.esp")), 0x835));
	TestEqual(TEXT("morphs"), P.Morphs.Num(), 2);
	TestTrue(TEXT("morph key"), P.Morphs.ContainsByPredicate([](const TPair<uint32, float>& M) { return M.Key == 0x36EF35D8 && M.Value == -0.5f; }));
	TestTrue(TEXT("region"), P.Regions.Num() == 1 && P.Regions[0].Key == 0x186A0 && FMath::IsNearlyEqual(P.Regions[0].Value[2], 0.3f));
	TestEqual(TEXT("tints"), P.Tints.Num(), 2);
	const FLooksPresetTint* Skin = P.Tints.FindByPredicate([](const FLooksPresetTint& T) { return T.Index == 0x484; });
	if (TestNotNull(TEXT("coloured tint"), Skin))
	{
		TestEqual(TEXT("template"), Skin->ColorId, 1158);
		TestEqual(TEXT("colour, red lowest"), Skin->Color, FColor(0xE9, 0xDA, 0xD8));
		TestEqual(TEXT("percent"), Skin->Percent, 80.f);
	}
	TestTrue(TEXT("weight"), P.bHasWeight && P.Weight == FVector3f(0.5f, 0.25f, 0.25f));
	TestTrue(TEXT("body"), P.bHasBodyMorphs && P.BodyMorphs.Num() == 1 && P.BodyMorphs[0].Value == 0.5f);
	if (TestEqual(TEXT("overlays"), P.Overlays.Num(), 2))
	{
		TestEqual(TEXT("priority"), P.Overlays[0].Priority, 5);
		TestEqual(TEXT("tint"), P.Overlays[0].Tint, FLinearColor(1.f, 0.5f, 0.f, 0.25f));
		TestEqual(TEXT("zero scale is unset"), P.Overlays[1].Scale, FVector2f(1.f, 1.f));
		TestEqual(TEXT("offset"), P.Overlays[1].Offset, FVector2f(0.f, -0.01f));
	}
	TestEqual(TEXT("skin"), P.Skin, FString(TEXT("FemaleSkinHiPolyHead_seamless")));
	FLooksPreset Null;
	TestTrue(TEXT("null body morphs"), CEData::ParseLooksPreset(TEXT("{\"BodyMorphs\": null}"), TEXT("x"), Null, Error) && !Null.bHasBodyMorphs);
	TestFalse(TEXT("not an object"), CEData::ParseLooksPreset(TEXT("[1]"), TEXT("x"), Null, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELooksMenuSkinsTest, "CommonwealthEngine.Data.LooksMenuSkins",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCELooksMenuSkinsTest::RunTest(const FString&)
{
	// As mods write them: comments after the values, a URL-like "//" inside a string, a trailing comma.
	const FString Json = TEXT(R"([
	{
		"id": "dirtyskin",				// Unique name of the entry
		"name": "Dirty // Skin",		/* block */
		"maleFace": null,
		"femaleHeadRear": "Fallout4.esm|4D0E9",
		"skin": "Fallout4.esm|ADA90",
		"gender": 1,
		"sort": 3,
	},
	{ "id": "numbered", "skin": 3 }
])");
	TArray<FLooksSkin> Skins;
	FString Error;
	if (!TestTrue(Error, CEData::ParseLooksSkins(Json, TEXT("RB_basicskins.esp"), Skins, Error))) return false;
	if (!TestEqual(TEXT("entries"), Skins.Num(), 2)) return false;
	TestEqual(TEXT("key"), Skins[0].Key(), FString(TEXT("RB_basicskins.esp|dirtyskin")));
	TestEqual(TEXT("slashes in a string kept"), Skins[0].Name, FString(TEXT("Dirty // Skin")));
	TestTrue(TEXT("null face"), Skins[0].Face[0].IsEmpty());
	TestTrue(TEXT("head rear"), CEData::ParseLooksForm(Skins[0].HeadRear[1]) == FFormKey(FName(TEXT("Fallout4.esm")), 0x4D0E9));
	TestTrue(TEXT("skin"), CEData::ParseLooksForm(Skins[0].Skin) == FFormKey(FName(TEXT("Fallout4.esm")), 0xADA90));
	TestTrue(TEXT("female only"), Skins[0].Fits(true) && !Skins[0].Fits(false));
	TestEqual(TEXT("sort"), Skins[0].Sort, 3);
	TestTrue(TEXT("a number isn't a form"), CEData::ParseLooksForm(Skins[1].Skin).IsNull());
	TestTrue(TEXT("both sexes by default"), Skins[1].Fits(true) && Skins[1].Fits(false));
	return true;
}

#endif
