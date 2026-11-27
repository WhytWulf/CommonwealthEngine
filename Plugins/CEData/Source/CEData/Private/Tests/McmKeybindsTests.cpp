// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEData/McmConfig.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEMcmKeybindsTest, "CommonwealthEngine.Data.McmKeybinds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCEMcmKeybindsTest::RunTest(const FString&)
{
	// A mod's keybinds.json as mods write them: a comment after a value, a trailing comma, the action kinds.
	const FString Mod = TEXT(R"({
		"modName": "ModA",
		"keybinds": [
			{ "id": "Undo", "desc": "Undo", "action": { "type": "CallFunction", "form": "ModA.esp|F99", //ActionManager
				"function": "Hotkey_Undo", "params": [1, "x", true] } },
			{ "id": "Fire", "action": { "type": "SendEvent", "form": "ModA.esp|704" } },
			{ "id": "Menu", "action": { "type": "CallGlobalFunction", "script": "ModA:Menu", "function": "Open" } },
		]
	})");
	FString ModName, Error;
	TArray<FMcmKeybind> Keys;
	TestTrue(TEXT("reads"), CEData::ReadMcmKeybinds(Mod, ModName, Keys, Error));
	TestEqual(TEXT("mod"), ModName, FString(TEXT("ModA")));
	if (!TestEqual(TEXT("count"), Keys.Num(), 3)) return false;
	TestEqual(TEXT("form past the comment"), Keys[0].Action.Form, FString(TEXT("ModA.esp|F99")));
	TestEqual(TEXT("function"), Keys[0].Action.Function, FString(TEXT("Hotkey_Undo")));
	TestEqual(TEXT("params"), Keys[0].Action.Params.Num(), 3);
	TestEqual(TEXT("send event"), Keys[1].Action.Type, FString(TEXT("SendEvent")));
	TestEqual(TEXT("global script"), Keys[2].Action.Script, FString(TEXT("ModA:Menu")));

	// The keys bound, and back as MCM writes them.
	TArray<FMcmKeyBinding> Bound;
	TestTrue(TEXT("bindings"), CEData::ReadMcmKeyBindings(TEXT(R"({"keybinds":[{"id":"Undo","keycode":90,"modName":"ModA","modifiers":2},{"id":"x","keycode":0,"modName":"B","modifiers":0}],"version":1})"), Bound));
	if (!TestEqual(TEXT("unbound dropped"), Bound.Num(), 1)) return false;
	TestEqual(TEXT("code"), Bound[0].KeyCode, 90);
	TestEqual(TEXT("ctrl"), Bound[0].Modifiers, 2);
	TArray<FMcmKeyBinding> Again;
	TestTrue(TEXT("round trip"), CEData::ReadMcmKeyBindings(CEData::WriteMcmKeyBindings(Bound), Again) && Again.Num() == 1 && Again[0].Id == TEXT("Undo"));
	// A "//" inside a string stays.
	FString M2;
	TArray<FMcmKeybind> K2;
	TestTrue(TEXT("slashes in strings"), CEData::ReadMcmKeybinds(TEXT(R"({"keybinds":[{"id":"a","action":{"type":"RunConsoleCommand","command":"say //hi"}}]})"), M2, K2, Error)
		&& K2.Num() == 1 && K2[0].Action.Command == TEXT("say //hi"));
	return true;
}

#endif
