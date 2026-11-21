// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorkshop.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWorkshopPayTest, "CommonwealthEngine.World.Workshop.Pay",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEWorkshopPayTest::RunTest(const FString&)
{
	auto K = [](uint32 Id) { return FFormKey(FName(TEXT("Test.esm")), Id); };
	const FFormKey Wood = K(1), Steel = K(2), WoodUnit = K(11), SteelUnit = K(12), Chair = K(20);
	CEWorkshop::FCatalog C;
	C.ScrapItems = { { Wood, WoodUnit }, { Steel, SteelUnit } };
	C.ItemComponents.Add(Chair, { { Wood, 3 }, { Steel, 1 } });

	TMap<FFormKey, int32> Stock{ { WoodUnit, 2 }, { Chair, 1 } };
	TestEqual(TEXT("wood counts junk"), CEWorkshop::CountComponent(C, Stock, Wood), 5);
	TestTrue(TEXT("4 wood: 2 units, then a chair"), CEWorkshop::Pay(C, Stock, { { Wood, 4 } }));
	TestEqual(TEXT("units used up"), Stock.FindRef(WoodUnit), 1);
	TestEqual(TEXT("chair broken down"), Stock.FindRef(Chair), 0);
	TestEqual(TEXT("its steel kept as a unit"), Stock.FindRef(SteelUnit), 1);
	const TMap<FFormKey, int32> Before = Stock;
	TestFalse(TEXT("not enough"), CEWorkshop::Pay(C, Stock, { { Wood, 1 }, { Steel, 5 } }));
	TestTrue(TEXT("untouched when short"), Stock.OrderIndependentCompareEqual(Before));

	CEWorkshop::FWorkshop W;
	CEWorkshop::FBuildBox Box;
	Box.Transform = FTransform(FRotator(0, 45, 0), FVector(1000, 0, 0));
	Box.Extent = FVector(500, 100, 300);
	W.Area.Add(Box);
	TestTrue(TEXT("along the turned box"), W.Contains(FVector(1000, 0, 0) + FRotator(0, 45, 0).RotateVector(FVector(450, 0, 0))));
	TestFalse(TEXT("off its side"), W.Contains(FVector(1000, 0, 0) + FRotator(0, 45, 0).RotateVector(FVector(0, 150, 0))));
	for (double Yaw : { 0.0, 30.0, -100.0 })
	{
		TestEqual(*FString::Printf(TEXT("yaw %.0f round trip"), Yaw), CEWorkshop::YawFromHeading(CEWorkshop::HeadingFromYaw(Yaw)), Yaw, 0.01);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWorkshopCatalogTest, "CommonwealthEngine.World.Workshop.Catalog",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEWorkshopCatalogTest::RunTest(const FString&)
{
	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	if (!Source.IsSet()) return true;
	FString Error;
	const TSharedPtr<FCEGameData> Data = FCEGameData::Load(Source, Error);
	if (!TestTrue(Error, Data.IsValid())) return false;
	const FFormDatabase& Db = Data->GetDatabase();
	auto Contents = [&](const FFormKey& List)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		FString E;
		if (!Db.Read(List, R, E)) return Out;
		for (int32 i = 0; i < R.Count(CEData::MakeTag("LNAM")); ++i)
		{
			uint32 Id = 0;
			if (R.Read(CEData::MakeTag("LNAM"), 0, Id, i) && Id) Out.Add(R.ResolveFormId(Id));
		}
		return Out;
	};
	const TSharedRef<CEWorkshop::FCatalog> C = CEWorkshop::FCatalog::Build(*Data, Contents);
	TestTrue(TEXT("hundreds of recipes"), C->Recipes.Num() > 500);
	TestTrue(TEXT("scrap recipes"), C->Scrap.Num() > 100);
	// Build > Wood > Floor (or whatever the load order names them): a sub-menu with sub-menus with items.
	const FFormKey Build = Db.FindByEditorId(CEData::MakeTag("FLST"), TEXT("WorkshopMenu01Build"));
	const FFormKey WoodFloor = Db.FindByEditorId(CEData::MakeTag("KYWD"), TEXT("WorkshopRecipeFilterBuilding02Wood03Floor"));
	const CEWorkshop::FMenuNode* BuildNode = C->Root.Children.FindByPredicate([&](const CEWorkshop::FMenuNode& N) { return N.Form == Build; });
	if (TestNotNull(TEXT("Build menu"), BuildNode))
	{
		AddInfo(FString::Printf(TEXT("Build menu '%s': %d entries"), *BuildNode->Name, BuildNode->Children.Num()));
		const CEWorkshop::FMenuNode* Floor = nullptr;
		for (const CEWorkshop::FMenuNode& Sub : BuildNode->Children)
		{
			for (const CEWorkshop::FMenuNode& Leaf : Sub.Children) if (Leaf.Keyword == WoodFloor) Floor = &Leaf;
		}
		if (TestNotNull(TEXT("wood floors"), Floor))
		{
			TestTrue(TEXT("has floors"), Floor->Recipes.Num() > 3);
			const CEWorkshop::FRecipe& First = C->Recipes[Floor->Recipes[0]];
			AddInfo(FString::Printf(TEXT("'%s' > '%s': %d items, first '%s' (%d components)"), *BuildNode->Name, *Floor->Name, Floor->Recipes.Num(), *First.Name, First.Components.Num()));
			TestTrue(TEXT("costs something"), First.Components.Num() > 0 && CEWorkshop::CountComponent(*C, {}, First.Components[0].Key) == 0);
		}
	}
	// Sanctuary's workbench: a build area of linked boxes round it.
	CEWorkshop::FWorkshop W;
	if (TestTrue(TEXT("Sanctuary workshop"), CEWorkshop::ReadWorkshop(*Data, FFormKey(FName(TEXT("Fallout4.esm")), 0x0250FE), W)))
	{
		AddInfo(FString::Printf(TEXT("Sanctuary '%s': %d boxes, workbench at %s"), *W.Name, W.Area.Num(), *W.Location.ToCompactString()));
		TestTrue(TEXT("has boxes"), W.Area.Num() >= 3);
		TestTrue(TEXT("workbench inside"), W.Contains(W.Location));
		TestFalse(TEXT("far away outside"), W.Contains(W.Location + FVector(60000, 0, 0)));
	}
	return true;
}

#endif
