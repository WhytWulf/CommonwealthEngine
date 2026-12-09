// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEWorkshop.h"
#include "CEWorld/CEWorkshopSubsystem.h"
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


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWorkshopSnapTest, "CommonwealthEngine.World.Workshop.Snap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEWorkshopSnapTest::RunTest(const FString&)
{
	using W = UCEWorkshopSubsystem;
	TestTrue(TEXT("floor to floor"), W::SnapPointsJoin(TEXT("P-Floor"), TEXT("P-Floor")));
	TestTrue(TEXT("wall foot to floor edge"), W::SnapPointsJoin(TEXT("P-Floor-Dif"), TEXT("P-Floor")));
	TestTrue(TEXT("either way round"), W::SnapPointsJoin(TEXT("P-Floor"), TEXT("P-Floor-Dif")));
	TestFalse(TEXT("two -Dif don't"), W::SnapPointsJoin(TEXT("P-Balcony01-Dif"), TEXT("P-Balcony01-Dif")));
	TestFalse(TEXT("other names don't"), W::SnapPointsJoin(TEXT("P-Floor"), TEXT("P-Wall01")));
	TestFalse(TEXT("placement hints aren't joints"), W::SnapPointsJoin(TEXT("P-WS-Origin"), TEXT("P-WS-Origin")));

	// The shack floor's points (game units, from shackmidfloor01b.nif): +Y edge facing out, -Y edge turned round.
	auto Point = [](float X, float Y, float Z, const FQuat4f& Q) { return CEWorld::ToUnrealTransform(Q, FVector3f(X, Y, Z), 1.f); };
	const FQuat4f Turned(0.f, 0.f, 1.f, 0.f);
	const FTransform NorthEdge = Point(0, 128, 0, FQuat4f::Identity), SouthEdge = Point(0, -128, 0, Turned);
	const FTransform Floor(FRotator(0, 30, 0), FVector(1000, 2000, 50));
	// A second floor held by its south edge onto the first's north edge: one floor along (256 units), same turn.
	const FTransform Next = W::JoinedAt(SouthEdge, NorthEdge * Floor);
	const FVector Along = Floor.TransformVectorNoScale(CEWorld::ToUnrealPosition(FVector3f(0, 256, 0)));
	TestTrue(TEXT("next floor one floor along"), Next.GetLocation().Equals(Floor.GetLocation() + Along, 0.5));
	TestTrue(TEXT("next floor same way round"), FMath::IsNearlyEqual(FRotator::NormalizeAxis(Next.Rotator().Yaw - 30.0), 0.0, 0.5));
	TestTrue(TEXT("their edges meet"), (SouthEdge * Next).GetLocation().Equals((NorthEdge * Floor).GetLocation(), 0.5));
	// A wall by its foot ("P-Floor-Dif" on its own -Y line) onto that edge: standing on it, turned to face the floor.
	const FTransform WallFoot = Point(0, -128, 0, FQuat4f::Identity);
	const FTransform Wall = W::JoinedAt(WallFoot, NorthEdge * Floor);
	TestTrue(TEXT("wall foot on the floor's edge"), (WallFoot * Wall).GetLocation().Equals((NorthEdge * Floor).GetLocation(), 0.5));
	TestTrue(TEXT("wall turned round"), FMath::IsNearlyEqual(FMath::Abs(FRotator::NormalizeAxis(Wall.Rotator().Yaw - 30.0)), 180.0, 0.5));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWorkshopRatingsTest, "CommonwealthEngine.World.Workshop.Ratings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEWorkshopRatingsTest::RunTest(const FString&)
{
	using R = CEWorkshop::FRatings;
	R Out;
	// A large purifier (water 40, draws 5), a double bed, a tato planter, a generator; the purifier's other values ignored.
	Out.AddObject({ { R::Value(CEWorkshop::RatingIds::Water), 40.f }, { R::Value(CEWorkshop::RatingIds::PowerRequired), 5.f }, { R::Value(0x2E9), 1.f } });
	Out.AddObject({ { R::Value(CEWorkshop::RatingIds::Beds), 2.f } });
	Out.AddObject({ { R::Value(CEWorkshop::RatingIds::Food), 1.5f } });
	Out.AddObject({ { R::Value(CEWorkshop::RatingIds::PowerGenerated), 10.f } });
	Out.AddObject({ { FFormKey(FName(TEXT("Mod.esp")), CEWorkshop::RatingIds::Food), 99.f } });
	TestEqual(TEXT("water"), Out.Water, 40.f);
	TestEqual(TEXT("power drawn"), Out.PowerRequired, 5.f);
	TestEqual(TEXT("beds"), Out.Beds, 2.f);
	TestEqual(TEXT("food (a mod's own value of that id isn't food)"), Out.Food, 1.5f);
	TestEqual(TEXT("power made"), Out.PowerGenerated, 10.f);
	TestTrue(TEXT("safety is a rating"), R::IsRating(R::Value(CEWorkshop::RatingIds::Safety)));
	TestFalse(TEXT("health isn't"), R::IsRating(R::Value(0x2D4)));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWorkshopPowerTest, "CommonwealthEngine.World.Workshop.Power",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEWorkshopPowerTest::RunTest(const FString&)
{
	using namespace CEWorkshop;
	auto K = [](uint32 Id) { return FFormKey(FName(TEXT("<runtime>")), Id); };
	auto Node = [&](uint32 Id, FVector At, float Gen, float Req, float Radius, bool bNeeds) { return FPowerNode{ K(Id), At, Gen, Req, Radius, bNeeds }; };
	// A small generator (3) wired to a lamp (1) and a purifier (2); a second lamp unwired; a connector wired to the
	// generator reaches a ceiling light (needs power, no wire) 400 cm away, not one 900 cm away.
	TArray<FPowerNode> Nodes = {
		Node(1, FVector(0, 0, 0), 3.f, 0.f, 0.f, false),
		Node(2, FVector(100, 0, 0), 0.f, 1.f, 0.f, true),
		Node(3, FVector(200, 0, 0), 0.f, 2.f, 0.f, true),
		Node(4, FVector(300, 0, 0), 0.f, 1.f, 0.f, true),
		Node(5, FVector(0, 500, 0), 0.f, 0.f, 700.f, false),
		Node(6, FVector(0, 900, 0), 0.f, 0.f, 0.f, true),
		Node(7, FVector(0, 1400, 0), 0.f, 0.f, 0.f, true),
	};
	TArray<FPowerWire> Wires = { { K(1), K(2) }, { K(2), K(3) }, { K(1), K(5) } };
	TSet<FFormKey> P = ComputePower(Nodes, Wires);
	TestTrue(TEXT("generator"), P.Contains(K(1)));
	TestTrue(TEXT("lamp on the wire"), P.Contains(K(2)));
	TestTrue(TEXT("purifier on the wire (3 made, 1 + 2 drawn)"), P.Contains(K(3)));
	TestFalse(TEXT("unwired lamp"), P.Contains(K(4)));
	TestTrue(TEXT("connector on the grid"), P.Contains(K(5)));
	TestTrue(TEXT("ceiling light in the connector's reach"), P.Contains(K(6)));
	TestFalse(TEXT("ceiling light out of reach"), P.Contains(K(7)));
	// Not enough: the lamp (first by reference) gets its 1, the purifier's 2 isn't left.
	Nodes[0].Generated = 2.f;
	P = ComputePower(Nodes, Wires);
	TestTrue(TEXT("first consumer powered"), P.Contains(K(2)));
	TestFalse(TEXT("second short"), P.Contains(K(3)));
	// No generator: nothing.
	Nodes[0].Generated = 0.f;
	TestEqual(TEXT("no power anywhere"), ComputePower(Nodes, Wires).Num(), 0);
	// The grids (for scripts asking about them): the wired group with what the connector reaches (the unwired lamp
	// too: on the grid, just short of power), then the far ceiling light on its own.
	const TArray<int32> Grids = PowerGrids(Nodes, Wires);
	TestEqual(TEXT("one grid per node"), Grids.Num(), Nodes.Num());
	for (int32 i = 0; i < 6; ++i) TestEqual(FString::Printf(TEXT("node %d on the first grid"), i + 1), Grids[i], 0);
	TestEqual(TEXT("far ceiling light on its own"), Grids[6], 1);
	return true;
}

#endif
