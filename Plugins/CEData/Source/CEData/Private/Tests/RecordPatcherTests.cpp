// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RecordPatcher.h"
#include "PluginBuilder.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERobCoIniTest, "CommonwealthEngine.Data.RobCoPatcher.Ini",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCERobCoIniTest::RunTest(const FString&)
{
	// Shaped like MAIM's, ECO's and a leveled list patch's files.
	const FString Ini = TEXT("// comment\n")
		TEXT("filterByAlchs=Fallout4.esm|23736:fullName=~[M_SP1] SP-1: Stimpak~\n")
		TEXT("LLI_Raider_Weapons [LVLI:0005E8E5]\n")
		TEXT("filterByLLs= Fallout4.esm|0005E8E5:addToLLs=MWIIGolf17.esp|EF000F9B~10~1~0\n");
	TArray<FString> Problems;
	const TArray<FRobCoRule> Rules = CEData::ParseRobCoIni(Ini, TEXT("ingestible"), TEXT("test.ini"), &Problems);
	if (!TestEqual(TEXT("rules"), Rules.Num(), 2)) return false;
	TestEqual(TEXT("problems"), Problems.Num(), 1);
	TestEqual(TEXT("quoted name keeps its colon"), Rules[0].Pairs[1].Value, FString(TEXT("[M_SP1] SP-1: Stimpak")));
	TestEqual(TEXT("value trimmed"), Rules[1].Pairs[0].Value, FString(TEXT("Fallout4.esm|0005E8E5")));

	FFormKey Key;
	TestTrue(TEXT("load order byte"), CEData::ParseRobCoFormRef(TEXT("MWIIGolf17.esp|EF000F9B"), Key));
	TestEqual(TEXT("load order byte dropped"), Key, FFormKey(FName(TEXT("MWIIGolf17.esp")), 0xF9B));
	TestTrue(TEXT("light id"), CEData::ParseRobCoFormRef(TEXT("Dank_LEO.esp|FE0001FF"), Key));
	TestEqual(TEXT("light slot dropped"), Key.LocalId, 0x1FFu);
	TestTrue(TEXT("short id"), CEData::ParseRobCoFormRef(TEXT(" Fallout4.esm|13746 "), Key));
	TestEqual(TEXT("short id key"), Key, FFormKey(FName(TEXT("Fallout4.esm")), 0x13746));
	TestFalse(TEXT("not a form"), CEData::ParseRobCoFormRef(TEXT("none"), Key));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERobCoApplyTest, "CommonwealthEngine.Data.RobCoPatcher.Apply",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCERobCoApplyTest::RunTest(const FString&)
{
	const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), TEXT("RobCo"));
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	IFileManager::Get().MakeDirectory(*Dir, true);

	FPluginBuilder Base({}, 0x1);
	Base.BeginGroup(Tag("KYWD"), 0);
	Base.Record("KYWD", 0x801, { Str("EDID", TEXT("ArmorTypeA")) });
	Base.Record("KYWD", 0x802, { Str("EDID", TEXT("Skip")) });
	Base.EndGroup();
	Base.BeginGroup(Tag("ARMO"), 0);
	Base.Record("ARMO", 0x810, { Str("EDID", TEXT("Shirt")), FFieldWriter("KSIZ").Add(uint32(1)), FFieldWriter("KWDA").Add(uint32(0x801)), FFieldWriter("FNAM").Add(uint16(5)).Zeros(6) });
	Base.Record("ARMO", 0x811, { Str("EDID", TEXT("Hat")), FFieldWriter("KSIZ").Add(uint32(2)), FFieldWriter("KWDA").Add(uint32(0x801)).Add(uint32(0x802)) });
	Base.Record("ARMO", 0x812, { Str("EDID", TEXT("Plain")) });
	Base.EndGroup();
	Base.BeginGroup(Tag("AMMO"), 0);
	Base.Record("AMMO", 0x820, { Str("EDID", TEXT("Round")), FFieldWriter("DNAM").Add(uint32(0)).Add(uint32(0)).Add(10.f).Add(uint32(0)) });
	Base.EndGroup();
	Base.BeginGroup(Tag("LVLI"), 0);
	Base.Record("LVLI", 0x830, { Str("EDID", TEXT("Loot")), FFieldWriter("LLCT").Add(uint8(1)),
		FFieldWriter("LVLO").Add(uint16(1)).Add(uint16(0)).Add(uint32(0x820)).Add(uint16(3)).Add(uint8(0)).Add(uint8(0)) });
	Base.EndGroup();
	Base.BeginGroup(Tag("FLST"), 0);
	Base.Record("FLST", 0x840, { Str("EDID", TEXT("List")), Form("LNAM", 0x820) });
	Base.EndGroup();
	verify(Base.Save(FPaths::Combine(Dir, TEXT("Base.esm"))));

	FPluginBuilder Mod({ TEXT("Base.esm") });
	Mod.BeginGroup(Tag("KYWD"), 0);
	Mod.Record("KYWD", 0x01000900, { Str("EDID", TEXT("Added")) });
	Mod.EndGroup();
	Mod.BeginGroup(Tag("MISC"), 0);
	Mod.Record("MISC", 0x01000901, { Str("EDID", TEXT("Gun")) });
	Mod.EndGroup();
	verify(Mod.Save(FPaths::Combine(Dir, TEXT("Mod.esp"))));

	const FLoadOrder Order = FLoadOrder::Build({ TEXT("Base.esm") }, { TEXT("Mod.esp") }, [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		return FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Name), Out, Err);
	});
	FFormDatabase Db;
	FString Error;
	if (!TestTrue(TEXT("database"), Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error))) return false;

	TArray<FRobCoRule> Rules;
	TArray<FString> Problems;
	Rules.Append(CEData::ParseRobCoIni(TEXT("filterByArmors=Base.esm|810:keywordsToAdd=Mod.esp|FE000900:damageResist=40\n")
		TEXT("filterByKeywordsOr=Base.esm|801:filterByKeywordsExcluded=Base.esm|802:attachParentSlotKeywordsToAdd=Base.esm|802\n")
		TEXT("filterByArmors=Gone.esp|800:keywordsToAdd=Mod.esp|900\n"), TEXT("armor"), TEXT("armor.ini"), &Problems));
	Rules.Append(CEData::ParseRobCoIni(TEXT("filterByAmmos=Base.esm|820:attackDamage=33.5\n"), TEXT("ammo"), TEXT("ammo.ini"), &Problems));
	Rules.Append(CEData::ParseRobCoIni(TEXT("filterByLLs=Base.esm|830:addToLLs=Mod.esp|01000901~10~2~25\n"), TEXT("leveledList"), TEXT("ll.ini"), &Problems));
	Rules.Append(CEData::ParseRobCoIni(TEXT("filterByFormLists=Base.esm|840:formsToAdd=Base.esm|820,Mod.esp|901\n"), TEXT("formList"), TEXT("fl.ini"), &Problems));
	FRecordPatcher Patcher;
	Patcher.Build(Db, Rules, &Problems);
	TestEqual(TEXT("rules kept (the one naming a missing plugin dropped)"), Patcher.NumRules(), 5);
	Db.SetRecordPatcher(MakeShared<FRecordPatcher>(MoveTemp(Patcher)));

	const FName B(TEXT("Base.esm")), M(TEXT("Mod.esp"));
	auto Keywords = [](const FRecordData& R)
	{
		TArray<FFormKey> Out;
		for (int32 At = 0; At + 4 <= R.Get(CEData::MakeTag("KWDA")).Num(); At += 4) { uint32 Id = 0; R.Read(CEData::MakeTag("KWDA"), At, Id); Out.Add(R.ResolveFormId(Id)); }
		return Out;
	};
	FRecordData R;
	if (!TestTrue(TEXT("shirt"), Db.Read(FFormKey(B, 0x810), R, Error))) return false;
	TestEqual(TEXT("keyword from a plugin that isn't a master"), Keywords(R), TArray<FFormKey>{ FFormKey(B, 0x801), FFormKey(M, 0x900) });
	uint32 Count = 0;
	TestTrue(TEXT("keyword count"), R.Read(CEData::MakeTag("KSIZ"), 0, Count) && Count == 2);
	uint16 Rating = 0;
	TestTrue(TEXT("armor rating"), R.Read(CEData::MakeTag("FNAM"), 0, Rating) && Rating == 40);
	TestEqual(TEXT("attach slot by keyword"), R.GetFormKey(CEData::MakeTag("APPR")), FFormKey(B, 0x802));

	TestTrue(TEXT("hat"), Db.Read(FFormKey(B, 0x811), R, Error));
	TestFalse(TEXT("excluded keyword"), R.Has(CEData::MakeTag("APPR")));
	TestTrue(TEXT("plain"), Db.Read(FFormKey(B, 0x812), R, Error));
	TestFalse(TEXT("no keyword"), R.Has(CEData::MakeTag("APPR")));

	TestTrue(TEXT("ammo"), Db.Read(FFormKey(B, 0x820), R, Error));
	float Damage = 0.f;
	TestTrue(TEXT("ammo damage"), R.Read(CEData::MakeTag("DNAM"), 8, Damage) && Damage == 33.5f);

	TestTrue(TEXT("leveled list"), Db.Read(FFormKey(B, 0x830), R, Error));
	if (TestEqual(TEXT("entries"), R.Count(CEData::MakeTag("LVLO")), 2))
	{
		uint16 Level = 0, Num = 0;
		uint8 Chance = 0;
		uint32 Id = 0;
		R.Read(CEData::MakeTag("LVLO"), 0, Level, 1);
		R.Read(CEData::MakeTag("LVLO"), 4, Id, 1);
		R.Read(CEData::MakeTag("LVLO"), 8, Num, 1);
		R.Read(CEData::MakeTag("LVLO"), 10, Chance, 1);
		TestEqual(TEXT("added entry"), R.ResolveFormId(Id), FFormKey(M, 0x901));
		TestTrue(TEXT("level, count, chance none"), Level == 10 && Num == 2 && Chance == 25);
		uint8 LLCount = 0;
		TestTrue(TEXT("list count"), R.Read(CEData::MakeTag("LLCT"), 0, LLCount) && LLCount == 2);
	}

	TestTrue(TEXT("form list"), Db.Read(FFormKey(B, 0x840), R, Error));
	TestEqual(TEXT("one added, one already there"), R.Count(CEData::MakeTag("LNAM")), 2);
	TestEqual(TEXT("added form"), R.GetFormKey(CEData::MakeTag("LNAM"), 0), FFormKey(B, 0x820));
	return true;
}

#endif
