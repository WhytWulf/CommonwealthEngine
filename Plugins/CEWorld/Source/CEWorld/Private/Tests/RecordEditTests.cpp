// SPDX-License-Identifier: MIT
// Scripts' record edits (FCERecordEdits): kept, saved and given to the crafting and workshop catalogs.
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEItemEdit.h"
#include "CEWorld/CEModCrafting.h"
#include "CEWorld/CEWorkshop.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "Misc/AutomationTest.h"

namespace
{
	FFormKey RecordEditKey(uint32 Id) { return FFormKey(FName(TEXT("Test.esm")), Id); }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERecordEditsBytesTest, "CommonwealthEngine.World.RecordEdits.Bytes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCERecordEditsBytesTest::RunTest(const FString&)
{
	auto K = RecordEditKey;
	FCERecordEdits E;
	TestTrue(TEXT("new: empty"), E.IsEmpty());
	FCERecordEdits::FRecipe& R = E.Recipes.Add(K(1));
	R.Components = FCERecordEdits::FCounts{ { K(10), 3 }, { K(11), 1 } };
	R.Created = K(2);
	R.Priority = 7;
	E.Recipes.Add(K(3)).Count = 5;
	E.ScrapItems.Add(K(20), K(21));
	E.ScrapScalars.Add(K(20), K(22));
	E.MiscComponents.Add(K(30), { { K(10), 2 } });
	E.ModPriorities.Add(K(40), 3);
	E.ModMaxRanks.Add(K(40), 4);
	E.EmbeddedMods.Add(K(50), FFormKey());
	E.LocationParents.Add(K(60), K(61));
	TestFalse(TEXT("set: not empty"), E.IsEmpty());

	const TArray<uint8> Bytes = E.ToBytes();
	const FCERecordEdits Back = FCERecordEdits::FromBytes(Bytes);
	TestTrue(TEXT("round trip"), Back.ToBytes() == Bytes);
	if (const FCERecordEdits::FRecipe* B = Back.Recipes.Find(K(1)); TestNotNull(TEXT("recipe kept"), B))
	{
		TestTrue(TEXT("components kept"), B->Components.IsSet() && B->Components.GetValue().Num() == 2 && B->Components.GetValue()[0].Value == 3);
		TestTrue(TEXT("created kept"), B->Created.IsSet() && B->Created.GetValue() == K(2));
		TestFalse(TEXT("workbench never set stays unset"), B->Workbench.IsSet());
		TestFalse(TEXT("count never set stays unset"), B->Count.IsSet());
	}
	if (const FCERecordEdits::FRecipe* B = Back.Recipes.Find(K(3)); TestNotNull(TEXT("count-only recipe kept"), B))
	{
		TestFalse(TEXT("its components are the record's"), B->Components.IsSet());
		TestEqual(TEXT("its count"), B->Count.Get(0), 5);
	}
	TestNull(TEXT("no components for a recipe without an edit"), Back.RecipeComponents(K(3)));
	TestNotNull(TEXT("components for the edited one"), Back.RecipeComponents(K(1)));
	TestTrue(TEXT("embedded mod cleared (None) kept as an edit"), Back.EmbeddedMods.Contains(K(50)) && Back.EmbeddedMods[K(50)].IsNull());
	TestEqual(TEXT("junk components"), Back.ItemComponents(K(30)) ? Back.ItemComponents(K(30))->Num() : 0, 1);

	// A list past the limit: saved to the limit, and what follows it still reads.
	{
		FCERecordEdits Long;
		FCERecordEdits::FCounts Many;
		for (int32 i = 0; i < FCERecordEdits::MaxCounts + 10; ++i) Many.Emplace(K(1000 + i), 1);
		Long.MiscComponents.Add(K(30), MoveTemp(Many));
		Long.LocationParents.Add(K(60), K(61));
		const FCERecordEdits LongBack = FCERecordEdits::FromBytes(Long.ToBytes());
		TestEqual(TEXT("kept to the limit"), LongBack.ItemComponents(K(30)) ? LongBack.ItemComponents(K(30))->Num() : 0, FCERecordEdits::MaxCounts);
		TestTrue(TEXT("what follows still reads"), LongBack.LocationParents.FindRef(K(60)) == K(61));
	}
	TestTrue(TEXT("nothing from nothing"), FCERecordEdits::FromBytes({}).IsEmpty());
	TArray<uint8> Bad = Bytes;
	Bad[0] = 99; // an unknown version
	TestTrue(TEXT("unknown version: nothing"), FCERecordEdits::FromBytes(Bad).IsEmpty());
	TArray<uint8> Short(Bytes.GetData(), Bytes.Num() / 2);
	TestTrue(TEXT("cut short: nothing"), FCERecordEdits::FromBytes(Short).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERecordEditsFieldsTest, "CommonwealthEngine.World.RecordEdits.Fields",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCERecordEditsFieldsTest::RunTest(const FString&)
{
	auto K = RecordEditKey;
	using CEData::MakeTag;
	FCERecordEdits E;
	FCERecordEdits::FRecipe& R = E.Recipes.Add(K(1));
	R.Components = FCERecordEdits::FCounts{ { K(10), 3 } };
	R.Workbench = K(5);
	R.Count = 0x0102;
	R.Priority = 70000; // more than INTV holds
	E.ModMaxRanks.Add(K(40), 3);
	E.LocationParents.Add(K(60), FFormKey());
	const TArray<FCERecordEdits::FField> Fields = E.RecordFields();
	auto Find = [&](const FFormKey& Form, uint32 Field, int32 Offset) { return Fields.FindByPredicate([&](const FCERecordEdits::FField& F) { return F.Form == Form && F.Field == Field && F.Offset == Offset; }); };

	TestEqual(TEXT("bench, count, priority, rank, parent: five fields (components aren't one)"), Fields.Num(), 5);
	const FCERecordEdits::FField* Bench = Find(K(1), MakeTag("BNAM"), 0);
	TestTrue(TEXT("workbench: a form field"), Bench && Bench->bForm && Bench->Value == K(5));
	const FCERecordEdits::FField* Count = Find(K(1), MakeTag("INTV"), 0);
	TestTrue(TEXT("count: INTV's first uint16"), Count && !Count->bForm && Count->Bytes == TArray<uint8>({ 0x02, 0x01 }));
	const FCERecordEdits::FField* Priority = Find(K(1), MakeTag("INTV"), 2);
	TestTrue(TEXT("priority: INTV's second, held to its range"), Priority && Priority->Bytes == TArray<uint8>({ 0xFF, 0xFF }));
	const FCERecordEdits::FField* Rank = Find(K(40), MakeTag("DATA"), 14);
	TestTrue(TEXT("max rank: OMOD DATA +14"), Rank && Rank->Bytes == TArray<uint8>({ 3 }));
	const FCERecordEdits::FField* Parent = Find(K(60), MakeTag("PNAM"), 0);
	TestTrue(TEXT("parent cleared: a form field with no form"), Parent && Parent->bForm && Parent->Value.IsNull());
	TestTrue(TEXT("same value"), Bench && Bench->SameValue(*Bench) && Count && !Bench->SameValue(*Count));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERecordEditsCatalogTest, "CommonwealthEngine.World.RecordEdits.Catalogs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCERecordEditsCatalogTest::RunTest(const FString&)
{
	auto K = RecordEditKey;
	const FFormKey Wood = K(1), Steel = K(2), WoodUnit = K(11), SteelUnit = K(12), Chair = K(20), Bed = K(21), Table = K(22);
	const FFormKey BedRecipe = K(100), RepairRecipe = K(101), ScrapRecipe = K(102), ScrapList = K(103), Unknown = K(104), ScrapKeyword = K(200);

	// Crafting benches: a recipe as its record has it, then the script's edit.
	{
		CEModCrafting::FRecipe Recipe;
		Recipe.Components = { { Wood, 2 } };
		Recipe.Count = 1;
		FCERecordEdits::FRecipe Edit;
		Edit.Components = FCERecordEdits::FCounts{ { Steel, 4 }, { Wood, 0 }, { FFormKey(), 3 } };
		Edit.Count = 0;
		Edit.Priority = 9;
		CEModCrafting::ApplyRecipeEdit(Edit, Recipe);
		TestTrue(TEXT("components replaced (none of nothing)"), Recipe.Components.Num() == 1 && Recipe.Components[0].Key == Steel && Recipe.Components[0].Value == 4);
		TestEqual(TEXT("makes at least one"), Recipe.Count, 1);
		TestEqual(TEXT("priority"), Recipe.Priority, 9);
	}

	// Workshops.
	CEWorkshop::FCatalog C;
	C.ScrapKeyword = ScrapKeyword;
	C.ScrapItems = { { Wood, WoodUnit } };
	CEWorkshop::FRecipe Built;
	Built.Recipe = BedRecipe;
	Built.Created = Bed;
	Built.Components = { { Wood, 5 } };
	C.Recipes.Add(Built);
	C.RecipeOfBase.Add(Bed, 0);

	FCERecordEdits E;
	E.ScrapItems.Add(Steel, SteelUnit);
	E.ScrapItems.Add(Wood, FFormKey());
	E.MiscComponents.Add(Chair, { { Wood, 3 }, { Steel, 1 } });
	FCERecordEdits::FRecipe& BedEdit = E.Recipes.Add(BedRecipe);
	BedEdit.Components = FCERecordEdits::FCounts{ { Steel, 2 } };
	BedEdit.Created = Table;
	BedEdit.Priority = 4;
	E.Recipes.Add(RepairRecipe).Components = FCERecordEdits::FCounts{ { Wood, 1 } };
	E.Recipes.Add(ScrapRecipe).Components = FCERecordEdits::FCounts{ { Steel, 6 } };
	E.Recipes.Add(Unknown).Components = FCERecordEdits::FCounts{ { Steel, 1 } };

	int32 Reads = 0;
	CEWorkshop::ApplyRecordEdits(C, E,
		[&](const FFormKey& Recipe, FFormKey& Created, TArray<FFormKey>& Categories)
		{
			++Reads;
			if (Recipe == RepairRecipe) { Created = Chair; return true; }
			if (Recipe == ScrapRecipe) { Created = ScrapList; Categories.Add(ScrapKeyword); return true; }
			return false;
		},
		[&](const FFormKey& Created) { return Created == ScrapList ? TArray<FFormKey>{ Chair, Bed } : TArray<FFormKey>{ Created }; });

	TestEqual(TEXT("records read only for recipes the menu doesn't list"), Reads, 3);
	TestTrue(TEXT("steel's scrap item"), C.ScrapItems.FindRef(Steel) == SteelUnit);
	TestFalse(TEXT("wood's taken away (None)"), C.ScrapItems.Contains(Wood));
	TestEqual(TEXT("chair is junk now"), C.ItemComponents.Contains(Chair) ? C.ItemComponents[Chair].Num() : 0, 2);
	const CEWorkshop::FRecipe& Bed2 = C.Recipes[0];
	TestTrue(TEXT("menu recipe's cost"), Bed2.Components.Num() == 1 && Bed2.Components[0].Key == Steel && Bed2.Components[0].Value == 2);
	TestEqual(TEXT("menu recipe's priority"), Bed2.Priority, 4);
	TestTrue(TEXT("makes a table now"), Bed2.Created == Table && C.RecipeOfBase.FindRef(Table) == 0 && !C.RecipeOfBase.Contains(Bed));
	TestTrue(TEXT("repair cost"), C.Repair.Contains(Chair) && C.Repair[Chair][0].Key == Wood);
	TestTrue(TEXT("scrap recipe: each listed base"), C.Scrap.Contains(Chair) && C.Scrap.Contains(Bed) && C.Scrap[Bed][0].Value == 6);
	TestTrue(TEXT("scrapping a table gives its new cost"), C.ScrapYield(Table).Num() == 1 && C.ScrapYield(Table)[0].Key == Steel);

	// Paying with junk broken down by its edited components.
	TMap<FFormKey, int32> Stock{ { Chair, 1 } };
	TestTrue(TEXT("a chair pays for a steel"), CEWorkshop::Pay(C, Stock, { { Steel, 1 } }));
	TestEqual(TEXT("its wood comes back as wood (no scrap item now)"), Stock.FindRef(Wood), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERecordEditsPushTest, "CommonwealthEngine.World.RecordEdits.Push",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCERecordEditsPushTest::RunTest(const FString&)
{
	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	if (!Source.IsSet()) return true;
	FString Error;
	const TSharedPtr<FCEGameData> Loaded = FCEGameData::Load(Source, Error);
	if (!TestTrue(Error, Loaded.IsValid())) return false;
	const TSharedPtr<const FCEGameData> Data = Loaded;
	const FFormDatabase& Db = Data->GetDatabase();
	using CEData::MakeTag;
	auto Read = [&](const FFormKey& Form) { FRecordData R; FString E; Db.Read(Form, R, E); return R; };

	// A location and a recipe with a count of their own.
	const TArray<FFormKey> Locations = Db.GetFormsOfType(MakeTag("LCTN"));
	FFormKey Recipe;
	for (const FFormKey& F : Db.GetFormsOfType(MakeTag("COBJ"))) if (Read(F).Get(MakeTag("INTV")).Num() >= 4) { Recipe = F; break; }
	if (!TestTrue(TEXT("locations and a recipe"), Locations.Num() > 2 && !Recipe.IsNull())) return false;
	const FFormKey Location = Locations[0], NewParent = Locations[1];
	const FFormKey OldParent = Read(Location).GetFormKey(MakeTag("PNAM"));
	uint16 OldCount = 0;
	Read(Recipe).Read(MakeTag("INTV"), 0, OldCount);

	const int32 Revision = CEWorld::GetRecordEditRevision();
	FCERecordEdits E;
	E.LocationParents.Add(Location, NewParent);
	E.Recipes.Add(Recipe).Count = OldCount + 3;
	E.Recipes[Recipe].Components = FCERecordEdits::FCounts{ { NewParent, 1 } };
	const TArray<FFormKey> Touched = CEWorld::PushRecordEdits(Data, E);
	TestTrue(TEXT("both records read differently"), Touched.Contains(Location) && Touched.Contains(Recipe));
	TestEqual(TEXT("the parent laid over the record"), Read(Location).GetFormKey(MakeTag("PNAM")), NewParent);
	uint16 Count = 0;
	Read(Recipe).Read(MakeTag("INTV"), 0, Count);
	TestEqual(TEXT("the count laid over the record"), int32(Count), int32(OldCount) + 3);
	TestTrue(TEXT("the revision moved"), CEWorld::GetRecordEditRevision() != Revision);
	TestNotNull(TEXT("components for the catalogs"), CEWorld::GetRecordEdits(*Data)->RecipeComponents(Recipe));
	const int32 After = CEWorld::GetRecordEditRevision();
	TestTrue(TEXT("pushed again unchanged: nothing read differently"), CEWorld::PushRecordEdits(Data, E).IsEmpty());
	TestEqual(TEXT("nor does the revision move"), CEWorld::GetRecordEditRevision(), After);

	// Gone (a load, a new game): put back as the records had them.
	CEWorld::PushRecordEdits(Data, FCERecordEdits());
	TestEqual(TEXT("parent back"), Read(Location).GetFormKey(MakeTag("PNAM")), OldParent);
	Read(Recipe).Read(MakeTag("INTV"), 0, Count);
	TestEqual(TEXT("count back"), int32(Count), int32(OldCount));
	TestTrue(TEXT("no edits left for the catalogs"), CEWorld::GetRecordEdits(*Data)->IsEmpty());
	return true;
}

#endif
