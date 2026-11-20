// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEData/BaseObjectSwap.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEBaseObjectSwapIniTest, "CommonwealthEngine.Data.BaseObjectSwapIni",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCEBaseObjectSwapIniTest::RunTest(const FString&)
{
	// Shaped like Ketaros Framework's and Less Dungeon Loot's files.
	const FString Ini = TEXT("\xFEFF[Forms]\n")
		TEXT(";_KTF_ActMarker_RandomBoardGame_100\n")
		TEXT("0x2BB46~[A0] KT_Framework.esm|_KT_DLC_BoardGame001, _KT_DLC_BoardGame002|NONE|chanceR(100)\n")
		TEXT("\n[Forms|LocTypeClearable,-LocTypeSettlement]\n")
		TEXT("000330EE~Fallout4.esm|0x067396~Fallout4.esm|NONE|chance(75)\n")
		TEXT("[Transforms]\n0x1~Fallout4.esm|pos(1,2,3)\n")
		TEXT("[References]\nBadLine\n0xABC~Mod.esl|SomeStatic\n");
	TArray<FString> Problems;
	const TArray<FBaseSwapRule> Rules = CEData::ParseBaseSwapIni(Ini, TEXT("test_SWAP.ini"), &Problems);
	if (!TestEqual(TEXT("rules"), Rules.Num(), 3)) return false;
	TestEqual(TEXT("problems"), Problems.Num(), 1);
	TestEqual(TEXT("original"), Rules[0].Original, FString(TEXT("0x2BB46~[A0] KT_Framework.esm")));
	TestEqual(TEXT("swap list"), Rules[0].Swaps.Num(), 2);
	TestEqual(TEXT("second swap trimmed"), Rules[0].Swaps[1], FString(TEXT("_KT_DLC_BoardGame002")));
	TestEqual(TEXT("chanceR"), Rules[0].Chance, 100.f);
	TestTrue(TEXT("no conditions"), Rules[0].Conditions.IsEmpty());
	TestEqual(TEXT("chance"), Rules[1].Chance, 75.f);
	TestEqual(TEXT("conditions"), Rules[1].Conditions, TArray<FString>{ TEXT("LocTypeClearable"), TEXT("-LocTypeSettlement") });
	TestTrue(TEXT("reference rule"), Rules[2].bReference);
	TestEqual(TEXT("default chance"), Rules[2].Chance, 100.f);

	FFormKey Key;
	TestTrue(TEXT("0x id"), CEData::ParseSwapFormRef(TEXT("0x2BB46~[A0] KT_Framework.esm"), Key));
	TestEqual(TEXT("0x id key"), Key, FFormKey(FName(TEXT("[A0] KT_Framework.esm")), 0x2BB46));
	TestTrue(TEXT("bare hex id"), CEData::ParseSwapFormRef(TEXT("000330EE~Fallout4.esm"), Key));
	TestEqual(TEXT("bare hex key"), Key, FFormKey(FName(TEXT("Fallout4.esm")), 0x330EE));
	TestFalse(TEXT("editor id"), CEData::ParseSwapFormRef(TEXT("_KT_DLC_BoardGame001"), Key));
	TestFalse(TEXT("not hex"), CEData::ParseSwapFormRef(TEXT("0xZZ~Fallout4.esm"), Key));
	return true;
}

#endif
