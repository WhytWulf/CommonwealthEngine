// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEData/McmPresets.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEMcmPresetsTest, "CommonwealthEngine.Data.McmPresets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCEMcmPresetsTest::RunTest(const FString&)
{
	// Shaped like a modlist's shipped slot: ini, globals, properties, hotkeys, strings with escapes and ';', split in two.
	const FString Data = TEXT(R"(<[chars=0;bytes=0]{ModA:{glb:{Mod A.esp:{F21:0,1B1A8:1.5}},hot:{Key:"103;0"},ini:{Main:{bEnabled:1,sText:"a\"b\\c"}},prp:{ModA.esp:{F99:{Speed:2}}}},ModB:{ini:{X:{iY:3}}}}>)");
	TMap<FString, FString> Settings;
	Settings.Add(TEXT("ssettingsslotname1:mcmsettingsmanager"), TEXT("Modlist preset"));
	Settings.Add(TEXT("ssettingsslot1_0:mcmsettingsmanager"), Data.Left(40));
	Settings.Add(TEXT("ssettingsslot1_1:mcmsettingsmanager"), Data.Mid(40));
	Settings.Add(TEXT("ssettingsslot2_0:mcmsettingsmanager"), TEXT(""));
	const TArray<FMcmPreset> Presets = CEData::ReadMcmPresets(Settings);
	if (!TestEqual(TEXT("one slot with data"), Presets.Num(), 1)) return false;
	const FMcmPreset& P = Presets[0];
	TestTrue(TEXT("slot and name"), P.Slot == 1 && P.Name == TEXT("Modlist preset"));
	if (!TestEqual(TEXT("two mods"), P.Mods.Children.Num(), 2)) return false;
	const FMcmPresetNode& A = P.Mods.Children[0];
	const FMcmPresetNode* Glb = A.Find(TEXT("glb"));
	TestTrue(TEXT("globals by plugin (spaces kept)"), Glb && Glb->Find(TEXT("Mod A.esp")) && Glb->Find(TEXT("Mod A.esp"))->Find(TEXT("1B1A8"))->Value == TEXT("1.5"));
	TestTrue(TEXT("hotkey string keeps ;"), A.Find(TEXT("hot"))->Find(TEXT("Key"))->Value == TEXT("103;0"));
	const FMcmPresetNode* Text = A.Find(TEXT("ini"))->Find(TEXT("Main"))->Find(TEXT("sText"));
	TestTrue(TEXT("escapes undone"), Text && Text->bString && Text->Value == TEXT("a\"b\\c"));
	TestTrue(TEXT("properties"), A.Find(TEXT("prp"))->Find(TEXT("ModA.esp"))->Find(TEXT("F99"))->Find(TEXT("Speed"))->Value == TEXT("2"));

	// Round trip, header counted.
	const FString Written = CEData::WriteMcmPresetData(P.Mods);
	TestTrue(TEXT("header counts"), Written.StartsWith(FString::Printf(TEXT("<[chars=%d;bytes=%d]{"), Written.Len() - 1 - Written.Find(TEXT("]")) - 1, Written.Len() - 1 - Written.Find(TEXT("]")) - 1)));
	FMcmPresetNode Again;
	FString Error;
	TestTrue(TEXT("reads back"), CEData::ParseMcmPresetData(Written, Again, Error) && CEData::WriteMcmPresetData(Again) == Written);

	// Writing a slot: name, time, parts, and old parts emptied.
	FMcmPreset Saved = P;
	Saved.Slot = 4;
	const TArray<TPair<FString, FString>> Lines = CEData::WriteMcmPreset(Saved, 3);
	TestEqual(TEXT("name, time, one part, two emptied"), Lines.Num(), 5);
	TestTrue(TEXT("emptied part"), Lines.Last().Key == TEXT("sSettingsSlot4_2") && Lines.Last().Value.IsEmpty());

	FString Plugin;
	uint32 Id = 0;
	TestTrue(TEXT("form"), CEData::ParseMcmForm(TEXT("Mod A.esp|0x00F21"), Plugin, Id) && Plugin == TEXT("Mod A.esp") && Id == 0xF21);
	TestFalse(TEXT("bad data"), CEData::ParseMcmPresetData(TEXT("{a:{b:1}"), Again, Error));
	return true;
}

#endif
