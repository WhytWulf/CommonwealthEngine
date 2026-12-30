// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "../CEScriptIndexes.h"
#include "../../../../../CEData/Source/CEData/Private/Tests/PluginBuilder.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"

// The indexes alias and collection fills search: what each holds, from a small load order.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptIndexesTest, "CommonwealthEngine.World.Scripts.FillIndexes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEScriptIndexesTest::RunTest(const FString&)
{
	using CEDataTest::FPluginBuilder;
	using CEDataTest::FFieldWriter;
	const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEWorld"), TEXT("ScriptIndexes"));
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	IFileManager::Get().MakeDirectory(*Dir, true);

	const uint32 Workshop = 0x800, Race = 0x805, Settler = 0x810, Bench = 0x811, Crate = 0x812, Cell = 0x820;
	FPluginBuilder Base({}, 0x1);
	Base.BeginGroup(CEDataTest::Tag("KYWD"), 0);
	Base.Record("KYWD", Workshop, { CEDataTest::Str("EDID", TEXT("WorkshopKeyword")) });
	Base.Record("KYWD", 0x801, { CEDataTest::Str("EDID", TEXT("Other")) });
	Base.EndGroup();
	Base.BeginGroup(CEDataTest::Tag("RACE"), 0);
	Base.Record("RACE", Race, { CEDataTest::Str("EDID", TEXT("Human")), FFieldWriter("KSIZ").Add(uint32(1)), FFieldWriter("KWDA").Add(Workshop) });
	Base.EndGroup();
	Base.BeginGroup(CEDataTest::Tag("NPC_"), 0);
	Base.Record("NPC_", Settler, { CEDataTest::Str("EDID", TEXT("Settler")), CEDataTest::Form("RNAM", Race) });
	Base.EndGroup();
	Base.BeginGroup(CEDataTest::Tag("STAT"), 0);
	Base.Record("STAT", Bench, { CEDataTest::Str("EDID", TEXT("Bench")), FFieldWriter("KSIZ").Add(uint32(2)), FFieldWriter("KWDA").Add(uint32(0x801)).Add(Workshop) });
	Base.Record("STAT", Crate, { CEDataTest::Str("EDID", TEXT("Crate")) });
	Base.EndGroup();
	Base.BeginGroup(CEDataTest::Tag("CELL"), 0);
	Base.Record("CELL", Cell, { CEDataTest::Str("EDID", TEXT("Room")) });
	Base.BeginGroup(Cell, 6);
	Base.BeginGroup(Cell, 8);
	Base.Record("ACHR", 0x830, { CEDataTest::Form("NAME", Settler) }, 0x400);
	Base.Record("REFR", 0x831, { CEDataTest::Form("NAME", Bench), FFieldWriter("XLKR").Add(uint32(0)).Add(uint32(0x832)) }, 0x400);
	Base.Record("REFR", 0x832, { CEDataTest::Form("NAME", Crate) }, 0x400);
	Base.EndGroup();
	Base.BeginGroup(Cell, 9);
	Base.Record("REFR", 0x833, { CEDataTest::Form("NAME", Bench) });
	Base.Record("ACHR", 0x834, { CEDataTest::Form("NAME", Settler) });
	Base.EndGroup();
	Base.EndGroup();
	Base.EndGroup();
	verify(Base.Save(FPaths::Combine(Dir, TEXT("Base.esm"))));

	const FLoadOrder Order = FLoadOrder::Build({ TEXT("Base.esm") }, {}, [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		return FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Name), Out, Err);
	});
	FFormDatabase Db;
	FString Error;
	if (!TestTrue(TEXT("database"), Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error))) return false;

	const FName B(TEXT("Base.esm"));
	auto K = [&](uint32 Id) { return FFormKey(B, Id); };
	FCEScriptIndexes I;
	FCEScriptIndexes::Build(Db, I);
	TestEqual(TEXT("persistent references"), I.PersistentReferences.Num(), 3);
	TestTrue(TEXT("persistent actors"), I.PersistentActors == TArray<FFormKey>{ K(0x830) });
	const TArray<FFormKey>* Benches = I.PersistentByBase.Find(K(Bench));
	TestTrue(TEXT("by base: the persistent bench only"), Benches && *Benches == TArray<FFormKey>{ K(0x831) });
	const TArray<FFormKey>* Linked = I.PersistentLinkedTo.Find(K(0x832));
	TestTrue(TEXT("linked children"), Linked && *Linked == TArray<FFormKey>{ K(0x831) });
	const TArray<FFormKey>* Settlers = I.ActorsByBase.Find(K(Settler));
	TestTrue(TEXT("placed actors, persistent or not"), Settlers && Settlers->Num() == 2 && Settlers->Contains(K(0x830)) && Settlers->Contains(K(0x834)));
	TestEqual(TEXT("placed actors counted"), I.PlacedActors, 2);
	TArray<FFormKey> With = I.PersistentWithKeyword(K(Workshop));
	TestTrue(TEXT("keyword: the bench's own, the settler's race's"), With.Num() == 2 && With.Contains(K(0x830)) && With.Contains(K(0x831)));
	TestTrue(TEXT("a keyword nothing has"), I.PersistentWithKeyword(K(0x8FF)).IsEmpty());
	TestFalse(TEXT("bases without keywords aren't kept"), I.BaseKeywords.Contains(K(Crate)));
	return true;
}

#endif
