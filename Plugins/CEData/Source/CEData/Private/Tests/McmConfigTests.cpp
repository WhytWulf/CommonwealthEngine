// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEData/McmConfig.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEMcmConfigTest, "CommonwealthEngine.Data.McmConfig",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCEMcmConfigTest::RunTest(const FString&)
{
	// Shaped like real configs (Better Companions, Camera Tweaks): landing text, pages, every value source, groups, actions.
	const FString Json = TEXT(R"({"modName":"TestMod","displayName":"$TestMod","pluginRequirements":["TestMod.esp"],
		"content":[{"type":"image","$fallUILanguageFile":"../MCM/Config/TestMod/Translation/MCM_TestMod_${LANGUAGE_CODE}.txt"},{"type":"text","html":true,"text":"<p align='center'><font size='40'>Test&nbsp;Mod</font></p><br>Line two"}],
		"pages":[{"pageDisplayName":"$Settings","content":[
			{"type":"section","text":"General"},
			{"type":"switcher","text":"Enabled","id":"bEnabled:Main","help":"On or off","groupControl":1,
			 "valueOptions":{"sourceType":"ModSettingBool"}},
			{"type":"slider","text":"Speed","id":"fSpeed:Main","groupCondition":1,
			 "valueOptions":{"min":0.5,"max":3,"step":0.25,"sourceType":"PropertyValueFloat","sourceForm":"TestMod.esp|800","propertyName":"Speed"}},
			{"type":"dropdown","text":"Mode","groupCondition":{"OR":[1,2]},
			 "valueOptions":{"options":["Off","Low","High"],"sourceType":"GlobalValue","sourceForm":"TestMod.esp|801"}},
			{"type":"switcher","text":"Feature","groupCondition":[1,2],
			 "valueOptions":{"sourceType":"PropertyValueBool","sourceForm":"TestMod.esp|802","propertyName":"bFeature"},
			 "action":{"type":"CallFunction","form":"TestMod.esp|802","scriptName":"TestQuestScript","function":"Toggle","params":["UA","{i}{value}",3]},
			 "refreshMenu":true},
			{"type":"button","text":"Reset","action":{"type":"CallGlobalFunction","script":"TestUtil","function":"Reset","params":[]}},
			{"type":"section","textFromStringProperty":{"form":"TestMod.esp|000F99","scriptName":"TestMod:Mcm","propertyName":"TargetName"}}
		]}]})");
	FMcmMod Mod;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("parses: %s"), *Error), CEData::ReadMcmConfig(Json, Mod, Error))) return false;
	TestEqual(TEXT("mod name"), Mod.ModName, FString(TEXT("TestMod")));
	TestEqual(TEXT("display name"), Mod.DisplayName, FString(TEXT("$TestMod")));
	TestEqual(TEXT("plugin requirement"), Mod.PluginRequirements.Num(), 1);
	if (!TestEqual(TEXT("landing + one page"), Mod.Pages.Num(), 2)) return false;
	TestTrue(TEXT("landing is unnamed html text"), Mod.Pages[0].Name.IsEmpty() && Mod.Pages[0].Controls[1].bHtml);
	TestEqual(TEXT("html made plain"), CEData::McmPlainText(Mod.Pages[0].Controls[1].Text), FString(TEXT("Test Mod\n\nLine two")));
	TestEqual(TEXT("own translation file"), Mod.LanguageFile, FString(TEXT("../MCM/Config/TestMod/Translation/MCM_TestMod_${LANGUAGE_CODE}.txt")));
	const TArray<FMcmControl>& C = Mod.Pages[1].Controls;
	if (!TestEqual(TEXT("controls"), C.Num(), 7)) return false;
	TestTrue(TEXT("text from a string property"), C[6].HasScriptText() && C[6].TextForm == TEXT("TestMod.esp|000F99") && C[6].TextScript == TEXT("TestMod:Mcm")
		&& C[6].TextProperty == TEXT("TargetName") && !C[5].HasScriptText());
	TestEqual(TEXT("page name"), Mod.Pages[1].Name, FString(TEXT("$Settings")));
	TestTrue(TEXT("switcher: an ini setting, controlling group 1"), C[1].SourceType == TEXT("ModSettingBool") && C[1].Id == TEXT("bEnabled:Main") && C[1].GroupControl == 1);
	TestTrue(TEXT("slider: a float property, range and step"), C[2].SourceType == TEXT("PropertyValueFloat") && C[2].PropertyName == TEXT("Speed")
		&& C[2].Min == 0.5f && C[2].Max == 3.f && C[2].Step == 0.25f && C[2].SourceForm == TEXT("TestMod.esp|800"));
	TestTrue(TEXT("plain group condition"), C[2].GroupCondition == TArray<int32>({ 1 }) && !C[2].bGroupConditionAll);
	TestTrue(TEXT("dropdown: options, a global, OR condition"), C[3].Options.Num() == 3 && C[3].SourceType == TEXT("GlobalValue")
		&& C[3].GroupCondition.Num() == 2 && !C[3].bGroupConditionAll);
	TestTrue(TEXT("list condition: all"), C[4].bGroupConditionAll && C[4].GroupCondition.Num() == 2);
	TestTrue(TEXT("action read"), C[4].bHasAction && C[4].Action.Type == TEXT("CallFunction") && C[4].Action.Script == TEXT("TestQuestScript")
		&& C[4].Action.Function == TEXT("Toggle") && C[4].Action.Params.Num() == 3 && C[4].bRefreshMenu);
	TestTrue(TEXT("global function action"), C[5].Action.Type == TEXT("CallGlobalFunction") && C[5].Action.Script == TEXT("TestUtil"));
	const TArray<TPair<TCHAR, FString>> Params = CEData::McmActionParams(C[4].Action.Params, TEXT("1"));
	TestTrue(TEXT("params typed and filled"), Params.Num() == 3 && Params[0].Key == 0 && Params[0].Value == TEXT("UA")
		&& Params[1].Key == 'i' && Params[1].Value == TEXT("1") && Params[2].Value == TEXT("3"));
	FMcmMod Bad;
	TestFalse(TEXT("not json"), CEData::ReadMcmConfig(TEXT("{nope"), Bad, Error));
	return true;
}

#endif
