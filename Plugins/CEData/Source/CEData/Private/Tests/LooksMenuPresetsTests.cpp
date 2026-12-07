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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELooksMenuPresetWriteTest, "CommonwealthEngine.Data.LooksMenuPresetWrite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCELooksMenuPresetWriteTest::RunTest(const FString&)
{
	// What WriteLooksPreset writes, ParseLooksPreset reads back the same.
	FLooksPreset In;
	In.Gender = 0;
	In.HeadParts = { FFormKey(TEXT("Fallout4.esm"), 0x1EEBB), FFormKey(TEXT("Lots More Male Hairstyles.esp"), 0x845) };
	In.HairColor = FFormKey(TEXT("Fallout4.esm"), 0x19EE5F);
	In.Morphs = { { 0x36EF34A0u, 1.f }, { 0x36EF35D3u, -0.5f } };
	In.Regions.Emplace(0x186A0u, TArray<float>{ 0.25f, -1.f, 0.5f, 0.f, 0.1f, 0.f, 0.75f });
	FLooksPresetTint Colour;
	Colour.Index = 0x616;
	Colour.Percent = 52.f;
	Colour.ColorId = 1658;
	Colour.Color = FColor(0x74, 0x43, 0x62);
	FLooksPresetTint Texture;
	Texture.Index = 0x4AB;
	Texture.Type = 2;
	In.Tints = { Colour, Texture };
	In.bHasWeight = true;
	In.Weight = FVector3f(0.5f, 0.25f, 0.25f);
	In.bHasBodyMorphs = true;
	In.BodyMorphs = { { TEXT("Waist"), 0.5f }, { TEXT("FG-BellySize"), -0.25f } };
	In.bHasOverlays = true;
	FLooksPresetOverlay Overlay;
	Overlay.Template = TEXT("ws_freckles");
	Overlay.Priority = 3;
	Overlay.Tint = FLinearColor(1.f, 0.5f, 0.f, 0.25f);
	Overlay.Offset = FVector2f(0.f, -0.01f);
	Overlay.Scale = FVector2f(1.5f, 1.f);
	In.Overlays.Add(Overlay);
	In.Skin = TEXT("Skins.esp|Tanned");

	const FString Json = CEData::WriteLooksPreset(In);
	TestTrue(TEXT("forms as presets write them"), Json.Contains(TEXT("\"Fallout4.esm|01EEBB\"")));
	TestTrue(TEXT("region ids in hex"), Json.Contains(TEXT("\"186A0\"")));
	FLooksPreset Out;
	FString Error;
	if (!TestTrue(TEXT("reads back"), CEData::ParseLooksPreset(Json, TEXT("Mine"), Out, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("name"), Out.Name, FString(TEXT("Mine")));
	TestEqual(TEXT("gender"), Out.Gender, 0);
	TestTrue(TEXT("head parts"), Out.HeadParts == In.HeadParts);
	TestTrue(TEXT("hair colour"), Out.HairColor == In.HairColor);
	TestEqual(TEXT("morphs"), Out.Morphs.Num(), 2);
	for (const TPair<uint32, float>& M : In.Morphs)
	{
		const TPair<uint32, float>* Found = Out.Morphs.FindByPredicate([&](const TPair<uint32, float>& O) { return O.Key == M.Key; });
		TestTrue(FString::Printf(TEXT("morph %08X"), M.Key), Found && FMath::IsNearlyEqual(Found->Value, M.Value));
	}
	if (TestEqual(TEXT("regions"), Out.Regions.Num(), 1))
	{
		TestEqual(TEXT("region id"), Out.Regions[0].Key, 0x186A0u);
		for (int32 i = 0; i < 7; ++i) TestTrue(FString::Printf(TEXT("region value %d"), i), FMath::IsNearlyEqual(Out.Regions[0].Value[i], In.Regions[0].Value[i]));
	}
	if (TestEqual(TEXT("tints"), Out.Tints.Num(), 2))
	{
		const FLooksPresetTint* C = Out.Tints.FindByPredicate([](const FLooksPresetTint& T) { return T.Index == 0x616; });
		TestTrue(TEXT("coloured tint"), C && C->Type == 1 && C->ColorId == 1658 && C->Color == Colour.Color && FMath::IsNearlyEqual(C->Percent, 52.f));
		const FLooksPresetTint* T = Out.Tints.FindByPredicate([](const FLooksPresetTint& T) { return T.Index == 0x4AB; });
		TestTrue(TEXT("texture tint"), T && T->Type == 2);
	}
	TestTrue(TEXT("weight"), Out.bHasWeight && Out.Weight.Equals(In.Weight));
	TestTrue(TEXT("body morphs"), Out.bHasBodyMorphs && Out.BodyMorphs.Num() == 2);
	if (TestTrue(TEXT("overlays"), Out.bHasOverlays && Out.Overlays.Num() == 1))
	{
		const FLooksPresetOverlay& O = Out.Overlays[0];
		TestTrue(TEXT("overlay"), O.Template == Overlay.Template && O.Priority == 3 && O.Tint.Equals(Overlay.Tint) && O.Offset.Equals(Overlay.Offset) && O.Scale.Equals(Overlay.Scale));
	}
	TestEqual(TEXT("skin"), Out.Skin, In.Skin);
	return true;
}

#endif
