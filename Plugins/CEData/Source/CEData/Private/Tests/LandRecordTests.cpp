// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/LandRecords.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "PluginBuilder.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

namespace LandRecordTests
{
	constexpr EAutomationTestFlags LandTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELandTest, "CommonwealthEngine.Data.Records.Exterior", LandRecordTests::LandTestFlags)
bool FCELandTest::RunTest(const FString&)
{
	const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), TEXT("Land"));
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	IFileManager::Get().MakeDirectory(*Dir, true);

	// World.esm: worldspace 0x900 with a persistent cell (0x901, one persistent reference at grid (1, -1)),
	// and exterior cells at (0, 0) (0x902, with LAND 0x903) and (1, -1) (0x904).
	constexpr int32 N = FLandData::Size;
	FFieldWriter Heights("VHGT");
	Heights.Add(10.f); // first point 10 * 8 = 80
	TArray<int8> Steps;
	Steps.SetNumZeroed(N * N);
	Steps[1] = 1;      // row 0, column 1: 88
	Steps[N] = 2;      // row 1 starts 2 above row 0: 96
	Steps[N + 1] = -3; // row 1, column 1: 72
	for (int8 S : Steps) Heights.Add(S);
	Heights.Zeros(3);
	FFieldWriter Colors("VCLR");
	for (int32 i = 0; i < N * N; ++i) Colors.Add(uint8(i == 0 ? 200 : 255)).Add(uint8(128)).Add(uint8(64));

	FPluginBuilder P({}, 0x1);
	P.BeginGroup(Tag("TXST"), 0);
	P.Record("TXST", 0x000A00, { Str("EDID", TEXT("LandGrass")), Str("TX00", TEXT("Landscape\\Grass01_d.dds")), Str("TX01", TEXT("Landscape\\Grass01_n.dds")) });
	P.EndGroup();
	P.BeginGroup(Tag("LTEX"), 0);
	P.Record("LTEX", 0x000A01, { Str("EDID", TEXT("LGrass")), Form("TNAM", 0x000A00) });
	P.Record("LTEX", 0x000A02, { Str("EDID", TEXT("LDirt")), Form("TNAM", 0x000A00) });
	P.EndGroup();
	P.BeginGroup(Tag("WRLD"), 0);
	P.Record("WRLD", 0x000900, { Str("EDID", TEXT("TestWorld")) });
	P.BeginGroup(0x000900, 1);
	P.Record("CELL", 0x000901, { FFieldWriter("DATA").Add(uint16(0x2)) });
	P.BeginGroup(0x000901, 6);
	P.BeginGroup(0x000901, 8);
	P.Record("REFR", 0x000B00, { Form("NAME", 0x000A00), FFieldWriter("DATA").Add(5000.f).Add(-100.f).Add(0.f).Add(0.f).Add(0.f).Add(0.f) });
	P.EndGroup();
	P.EndGroup();
	P.BeginGroup(0, 4);
	P.BeginGroup(0, 5);
	P.Record("CELL", 0x000902, { FFieldWriter("DATA").Add(uint16(0x2)), FFieldWriter("XCLC").Add(int32(0)).Add(int32(0)).Add(uint32(0)) });
	P.BeginGroup(0x000902, 6);
	P.BeginGroup(0x000902, 9);
	P.Record("LAND", 0x000903, { FFieldWriter("DATA").Add(uint32(0x1)), Heights, Colors,
		FFieldWriter("BTXT").Add(uint32(0x000A01)).Add(uint8(2)).Add(uint8(0)).Add(uint16(0)),
		// Layer 1 listed before layer 0: read back in layer order.
		FFieldWriter("ATXT").Add(uint32(0x000A01)).Add(uint8(1)).Add(uint8(0)).Add(uint16(1)),
		FFieldWriter("VTXT").Add(uint16(0)).Add(uint16(0)).Add(0.25f),
		FFieldWriter("ATXT").Add(uint32(0x000A02)).Add(uint8(1)).Add(uint8(0)).Add(uint16(0)),
		FFieldWriter("VTXT").Add(uint16(18)).Add(uint16(0)).Add(0.5f).Add(uint16(288)).Add(uint16(0)).Add(1.f) });
	P.Record("REFR", 0x000B01, { Form("NAME", 0x000A00), FFieldWriter("DATA").Add(100.f).Add(100.f).Add(0.f).Add(0.f).Add(0.f).Add(0.f) });
	P.EndGroup();
	P.EndGroup();
	P.Record("CELL", 0x000904, { FFieldWriter("DATA").Add(uint16(0x2)), FFieldWriter("XCLC").Add(int32(1)).Add(int32(-1)).Add(uint32(0)) });
	P.EndGroup();
	P.EndGroup();
	P.EndGroup();
	P.EndGroup();
	verify(P.Save(FPaths::Combine(Dir, TEXT("World.esm"))));

	const FLoadOrder Order = FLoadOrder::Build({ TEXT("World.esm") }, {}, [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		return FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Name), Out, Err);
	});
	FFormDatabase Db;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("build: %s"), *Error), Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error)))
	{
		return false;
	}
	const FFormKey World(TEXT("World.esm"), 0x900);
	TestEqual(TEXT("worldspace by editor ID"), Db.FindWorldByEditorId(TEXT("testworld")), World);
	TestEqual(TEXT("cell's worldspace"), Db.GetCellWorld(FFormKey(TEXT("World.esm"), 0x902)), World);
	TestTrue(TEXT("interior-free: persistent cell isn't on the grid"), Db.FindExteriorCell(World, FIntPoint(0, 0)) == FFormKey(TEXT("World.esm"), 0x902));
	TestEqual(TEXT("cell at (1, -1)"), Db.FindExteriorCell(World, FIntPoint(1, -1)), FFormKey(TEXT("World.esm"), 0x904));
	TestTrue(TEXT("no cell at (5, 5)"), Db.FindExteriorCell(World, FIntPoint(5, 5)).IsNull());
	FIntPoint Grid;
	TestTrue(TEXT("grid of cell 0x904"), Db.GetCellGrid(FFormKey(TEXT("World.esm"), 0x904), Grid) && Grid == FIntPoint(1, -1));
	const TArray<FFormKey> Persistent = Db.GetPersistentReferences(World, FIntPoint(1, -1));
	TestTrue(TEXT("persistent reference sorted into (1, -1) by position"), Persistent.Num() == 1 && Persistent[0] == FFormKey(TEXT("World.esm"), 0xB00));
	TestEqual(TEXT("nothing persistent at (0, 0)"), Db.GetPersistentReferences(World, FIntPoint(0, 0)).Num(), 0);
	TestEqual(TEXT("temporary reference in its cell"), Db.GetCellReferences(FFormKey(TEXT("World.esm"), 0x902)).Num(), 1);

	const FFormKey Land = Db.GetCellLand(FFormKey(TEXT("World.esm"), 0x902));
	TestEqual(TEXT("cell's LAND"), Land, FFormKey(TEXT("World.esm"), 0x903));
	FRecordData Record;
	FLandData Data;
	if (!TestTrue(TEXT("read LAND"), Db.Read(Land, Record, Error)) || !TestTrue(TEXT("decode LAND"), CEData::DecodeLand(Record, Data))
		|| !TestEqual(TEXT("33 x 33 heights"), Data.Heights.Num(), N * N))
	{
		return false;
	}
	TestEqual(TEXT("first height"), Data.Heights[0], 80.f);
	TestEqual(TEXT("row 0 column 1"), Data.Heights[1], 88.f);
	TestEqual(TEXT("row 0 column 2 keeps the running value"), Data.Heights[2], 88.f);
	TestEqual(TEXT("row 1 starts from row 0's first point"), Data.Heights[N], 96.f);
	TestEqual(TEXT("row 1 column 1"), Data.Heights[N + 1], 72.f);
	TestEqual(TEXT("vertex colour"), Data.Colors[0], FColor(200, 128, 64, 255));
	TestEqual(TEXT("quadrant 2 base"), Data.Quadrants[2].Base, FFormKey(TEXT("World.esm"), 0xA01));
	if (TestEqual(TEXT("quadrant 1 layers"), Data.Quadrants[1].Layers.Num(), 2))
	{
		const FLandData::FLayer& First = Data.Quadrants[1].Layers[0];
		TestEqual(TEXT("layer order"), First.Texture, FFormKey(TEXT("World.esm"), 0xA02));
		TestEqual(TEXT("layer weight at point 18"), First.Weights[18], 0.5f);
		TestEqual(TEXT("layer weight at the last point"), First.Weights[288], 1.f);
		TestEqual(TEXT("unpainted point"), First.Weights[0], 0.f);
		TestEqual(TEXT("second layer weight"), Data.Quadrants[1].Layers[1].Weights[0], 0.25f);
	}

	FLandTexture Texture;
	if (TestTrue(FString::Printf(TEXT("land texture: %s"), *Error), CEData::ReadLandTexture(Db, FFormKey(TEXT("World.esm"), 0xA01), Texture, Error)))
	{
		TestEqual(TEXT("diffuse"), Texture.Diffuse, FString(TEXT("textures/landscape/grass01_d.dds")));
		TestEqual(TEXT("normal"), Texture.Normal, FString(TEXT("textures/landscape/grass01_n.dds")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWaterDepthTest, "CommonwealthEngine.Data.Records.WaterDepth", LandRecordTests::LandTestFlags)
bool FCEWaterDepthTest::RunTest(const FString&)
{
	constexpr int32 N = FLandData::Size;
	FLandData Land;
	Land.Heights.Init(-100.f, N * N);
	Land.Heights[5] = 40.f;      // a bump above the water
	Land.Heights[N * N - 1] = 0.f; // right at the surface

	const TArray<float> Depths = CEData::WaterDepths(Land, 20.f, 0.f);
	if (!TestEqual(TEXT("one depth per land point"), Depths.Num(), N * N))
	{
		return false;
	}
	TestEqual(TEXT("depth = water height - ground"), Depths[0], 120.f);
	TestEqual(TEXT("ground above the water is negative"), Depths[5], -20.f);
	TestEqual(TEXT("ground at the surface"), Depths[N * N - 1], 20.f);

	FLandData Flat; // no heights: the worldspace's default land height everywhere
	const TArray<float> FlatDepths = CEData::WaterDepths(Flat, 20.f, -500.f);
	TestEqual(TEXT("flat cell has every point"), FlatDepths.Num(), N * N);
	TestEqual(TEXT("flat cell depth"), FlatDepths[N * 7 + 3], 520.f);

	// Quads to draw: skip only those whose four corners are all well above the water.
	TestTrue(TEXT("quad touching water is drawn"), CEData::IsWaterQuadWet(Depths, 0, 0, 16.f));
	TArray<float> Dry;
	Dry.Init(-200.f, N * N);
	Dry[N + 1] = -10.f;
	TestFalse(TEXT("dry quad is skipped"), CEData::IsWaterQuadWet(Dry, 5, 5, 16.f));
	TestTrue(TEXT("a corner within the margin keeps the quad"), CEData::IsWaterQuadWet(Dry, 0, 0, 16.f));
	return true;
}

#endif
