// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/SpidDistributor.h"
#include "PluginBuilder.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESpidTest, "CommonwealthEngine.Data.SpellPerkItemDistributor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESpidTest::RunTest(const FString&)
{
	const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), TEXT("Spid"));
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	IFileManager::Get().MakeDirectory(*Dir, true);

	FPluginBuilder Base({}, 0x1);
	Base.BeginGroup(Tag("KYWD"), 0);
	Base.Record("KYWD", 0x800, { Str("EDID", TEXT("ActorTypeNPC")) });
	Base.EndGroup();
	Base.BeginGroup(Tag("FACT"), 0);
	Base.Record("FACT", 0x801, { Str("EDID", TEXT("Raiders")) });
	Base.Record("FACT", 0x802, { Str("EDID", TEXT("Grouped")) });
	Base.EndGroup();
	Base.BeginGroup(Tag("PERK"), 0);
	Base.Record("PERK", 0x803, { Str("EDID", TEXT("IndexPerk")) });
	Base.EndGroup();
	Base.BeginGroup(Tag("OTFT"), 0);
	Base.Record("OTFT", 0x804, { Str("EDID", TEXT("NewOutfit")) });
	Base.EndGroup();
	Base.BeginGroup(Tag("RACE"), 0);
	Base.Record("RACE", 0x805, { Str("EDID", TEXT("Human")), FFieldWriter("KSIZ").Add(uint32(1)), FFieldWriter("KWDA").Add(uint32(0x800)) });
	Base.Record("RACE", 0x806, { Str("EDID", TEXT("Dog")) });
	Base.EndGroup();
	Base.BeginGroup(Tag("NPC_"), 0);
	Base.Record("NPC_", 0x810, { Str("EDID", TEXT("RaiderBoss")), FFieldWriter("ACBS").Add(uint32(0x1)).Add(int16(0)).Add(uint16(10)).Zeros(12),
		Form("RNAM", 0x805), FFieldWriter("SNAM").Add(uint32(0x801)).Zeros(1) });
	Base.Record("NPC_", 0x811, { Str("EDID", TEXT("Settler")), FFieldWriter("ACBS").Add(uint32(0)).Add(int16(0)).Add(uint16(3)).Zeros(12), Form("RNAM", 0x805) });
	Base.Record("NPC_", 0x812, { Str("EDID", TEXT("Dogmeat")), Form("RNAM", 0x806) });
	Base.EndGroup();
	verify(Base.Save(FPaths::Combine(Dir, TEXT("Base.esm"))));

	const FLoadOrder Order = FLoadOrder::Build({ TEXT("Base.esm") }, {}, [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		return FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Name), Out, Err);
	});
	FFormDatabase Db;
	FString Error;
	if (!TestTrue(TEXT("database"), Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error))) return false;

	TArray<FString> Problems;
	const TArray<FSpidRule> Rules = CEData::ParseSpidIni(TEXT("; comment\n")
		TEXT("Perk = IndexPerk|NONE|Grouped\n")
		TEXT("Faction = Grouped|NONE|Raiders,Missing\n")
		TEXT("Outfit = 0x804~Base.esm|ActorTypeNPC|NONE|5/20|F||NONE\n")
		TEXT("Perk = IndexPerk|NONE|OnlyInAnotherMod\n")
		TEXT("Item = 0x804~Gone.esp\n"), TEXT("test_DISTR.ini"), &Problems);
	TestEqual(TEXT("lines"), Rules.Num(), 5);
	FSpidDistributor Spid;
	Spid.Build(Db, Rules, &Problems);
	TestEqual(TEXT("lines kept (missing forms dropped)"), Spid.NumRules(), 3);
	Db.AddRecordFilter(MakeShared<FSpidDistributor>(MoveTemp(Spid)));

	const FName B(TEXT("Base.esm"));
	FRecordData R;
	if (!TestTrue(TEXT("boss"), Db.Read(FFormKey(B, 0x810), R, Error))) return false;
	TestEqual(TEXT("faction added"), R.Count(CEData::MakeTag("SNAM")), 2);
	TestEqual(TEXT("perk from the faction it was just given"), R.GetFormKey(CEData::MakeTag("PRKR")), FFormKey(B, 0x803));
	TestEqual(TEXT("outfit (female, level 10, race keyword)"), R.GetFormKey(CEData::MakeTag("DOFT")), FFormKey(B, 0x804));

	TestTrue(TEXT("settler"), Db.Read(FFormKey(B, 0x811), R, Error));
	TestFalse(TEXT("not in the faction"), R.Has(CEData::MakeTag("PRKR")));
	TestFalse(TEXT("male, level 3: no outfit"), R.Has(CEData::MakeTag("DOFT")));
	TestTrue(TEXT("dog"), Db.Read(FFormKey(B, 0x812), R, Error));
	TestFalse(TEXT("no keyword"), R.Has(CEData::MakeTag("DOFT")));
	return true;
}

#endif
