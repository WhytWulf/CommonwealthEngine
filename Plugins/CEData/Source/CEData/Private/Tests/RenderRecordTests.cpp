// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LandRecords.h"
#include "CEData/LoadOrder.h"
#include "CEData/Mo2Instance.h"
#include "CEData/PluginHeader.h"
#include "CEData/PluginScanner.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEData/Weather.h"
#include "PluginBuilder.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

namespace RenderRecordTests
{
	constexpr EAutomationTestFlags RenderTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	FString MakeDir()
	{
		const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), TEXT("Render"));
		IFileManager::Get().DeleteDirectory(*Dir, false, true);
		IFileManager::Get().MakeDirectory(*Dir, true);
		return Dir;
	}

	FTestField Placement(const char* InTag, float X, float Y, float Z, float RX, float RY, float RZ)
	{
		return FFieldWriter(InTag).Add(X).Add(Y).Add(Z).Add(RX).Add(RY).Add(RZ);
	}

	FTestField Xcll(uint32 InheritFlags = 0)
	{
		FFieldWriter W("XCLL");
		W.Color(10, 20, 30).Color(40, 50, 60).Color(70, 80, 90)
			.Add(100.f).Add(5000.f).Add(int32(45)).Add(int32(90)).Add(0.5f).Add(0.f).Add(2.f) // to offset 40
			.Color(1, 1, 1).Color(2, 2, 2).Color(3, 3, 3).Color(4, 4, 4).Color(5, 5, 5).Color(6, 6, 6) // directional ambient
			.Color(7, 7, 7).Add(1.f)                                                         // specular, fresnel power
			.Color(1, 2, 3).Add(0.75f).Add(1000.f).Add(2000.f)                                // offsets 72-87
			.Add(InheritFlags);                                                              // inherit flags (88)
		return W;
	}

	/** Lighting template: same block as XCLL without the inline directional ambient, which is in DALC. */
	TArray<FTestField> LightingTemplate()
	{
		return { Str("EDID", TEXT("TestTemplate")),
			FFieldWriter("DATA").Color(11, 12, 13).Color(0, 0, 0).Color(21, 22, 23)
				.Add(300.f).Add(6000.f).Add(int32(0)).Add(int32(90)).Add(1.f).Add(9000.f).Add(1.5f)
				.Zeros(32).Color(31, 32, 33).Add(0.6f).Add(2500.f).Add(3000.f).Zeros(48),
			FFieldWriter("DALC").Color(51, 0, 0).Color(52, 0, 0).Color(0, 53, 0).Color(0, 54, 0).Color(0, 0, 55).Color(0, 0, 56).Color(0, 0, 0).Add(1.f) };
	}

	/** Writes the two-plugin scenario used by the tests below. */
	void WriteScenario(const FString& Dir)
	{
		// Base.esm: base objects, an interior cell (compressed) and its references.
		FPluginBuilder Base({}, 0x1);
		Base.BeginGroup(Tag("STAT"), 0);
		Base.Record("STAT", 0x000800, { Str("EDID", TEXT("Chair")), Str("MODL", TEXT("Furniture\\Chair.nif")) });
		Base.Record("STAT", 0x000801, { Str("EDID", TEXT("Lamp")), Str("MODL", TEXT("Meshes\\Props\\Lamp.NIF")) });
		Base.Record("STAT", 0x000804, { Str("EDID", TEXT("Marker")) });
		Base.EndGroup();
		Base.BeginGroup(Tag("LIGH"), 0);
		Base.Record("LIGH", 0x000802, { Str("EDID", TEXT("WarmLight")),
			FFieldWriter("DATA").Add(int32(-1)).Add(uint32(512)).Color(255, 200, 100).Add(uint32(0)).Add(1.5f).Add(90.f).Add(5.f).Zeros(36),
			FFieldWriter("FNAM").Add(0.8f) });
		Base.EndGroup();
		Base.BeginGroup(Tag("DOOR"), 0);
		Base.Record("DOOR", 0x000805, { Str("EDID", TEXT("VaultDoor")), Str("MODL", TEXT("Doors\\VaultDoor.nif")) });
		Base.EndGroup();
		Base.BeginGroup(Tag("LGTM"), 0);
		Base.Record("LGTM", 0x000950, LightingTemplate());
		Base.EndGroup();
		Base.BeginGroup(Tag("IMGS"), 0);
		Base.Record("IMGS", 0x000960, { Str("EDID", TEXT("TestImageSpace")),
			FFieldWriter("HNAM").Add(2.f).Add(0.02f).Add(0.33f).Add(0.1f).Add(10.f).Add(1.f).Add(1.f).Add(1.f).Add(0.18f),
			FFieldWriter("CNAM").Add(1.2f).Add(0.9f).Add(1.1f),
			FFieldWriter("TNAM").Add(0.25f).Add(0.2f).Add(0.4f).Add(0.8f) });
		Base.EndGroup();
		Base.BeginGroup(Tag("SCOL"), 0);
		Base.Record("SCOL", 0x000803, { Str("EDID", TEXT("Pile")), Str("MODL", TEXT("SCOL\\Base.esm\\CM00000803.NIF")),
			Form("ONAM", 0x000800), FFieldWriter("DATA").Add(1.f).Add(2.f).Add(3.f).Add(0.f).Add(0.f).Add(0.f).Add(1.f)
				.Add(4.f).Add(5.f).Add(6.f).Add(0.f).Add(0.f).Add(3.14f).Add(0.5f),
			Form("ONAM", 0x000801), FFieldWriter("DATA").Add(7.f).Add(8.f).Add(9.f).Add(0.f).Add(0.f).Add(0.f).Add(2.f) });
		Base.EndGroup();

		Base.BeginGroup(Tag("CELL"), 0);
		Base.BeginGroup(0, 2);  // block
		Base.BeginGroup(0, 3);  // sub-block
		Base.Record("CELL", 0x000900, { Str("EDID", TEXT("TestInterior")), FFieldWriter("DATA").Add(uint16(0x1)), Xcll(), Form("LTMP", 0x000950) }, 0, true);
		Base.BeginGroup(0x000900, 6);
		Base.BeginGroup(0x000900, 9);
		Base.Record("REFR", 0x000A00, { Form("NAME", 0x000800), Placement("DATA", 10, 20, 30, 0, 0, 1.5f), FFieldWriter("XSCL").Add(2.f) });
		Base.Record("REFR", 0x000A01, { Form("NAME", 0x000802), Placement("DATA", 0, 0, 100, 0, 0, 0) });
		Base.Record("REFR", 0x000A02, { Form("NAME", 0x000803), Placement("DATA", 50, 50, 0, 0, 0, 0) });
		Base.Record("REFR", 0x000A03, { Form("NAME", 0x000804), Placement("DATA", 0, 0, 0, 0, 0, 0) });
		Base.Record("REFR", 0x000A04, { Form("NAME", 0x000FFF), Placement("DATA", 0, 0, 0, 0, 0, 0) });
		Base.Record("REFR", 0x000A05, { Form("NAME", 0x000800), Placement("DATA", 0, 0, 0, 0, 0, 0) }, 0x800);
		Base.Record("ACHR", 0x000A06, { Form("NAME", 0x000800), Placement("DATA", 0, 0, 0, 0, 0, 0) });
		Base.Record("REFR", 0x000A07, { Form("NAME", 0x000802), Placement("DATA", 5, 5, 200, 0, 0, 0), FFieldWriter("XRDS").Add(-212.f),
			FFieldWriter("XLIG").Add(10.f).Add(-0.3f).Add(0.f).Add(1.f).Add(0.f).Add(0.f) });
		// A load door that starts open: XTEL leads to reference 0xA00, arriving at (1, 2, 3) facing heading 1.5.
		Base.Record("REFR", 0x000A08, { Form("NAME", 0x000805), Placement("DATA", 300, 0, 0, 0, 0, 0), FFieldWriter("ONAM"),
			FFieldWriter("XTEL").Add(uint32(0x000A00)).Add(1.f).Add(2.f).Add(3.f).Add(0.f).Add(0.f).Add(1.5f).Add(uint32(0)).Add(uint32(0)) });
		// Enable parents (XESP: parent, flags with bit 0 = opposite). 0xA05 is initially disabled.
		Base.Record("REFR", 0x000A09, { Form("NAME", 0x000800), Placement("DATA", 0, 0, 0, 0, 0, 0),
			FFieldWriter("XESP").Add(uint32(0x000A05)).Add(uint32(0)) });   // follows a disabled parent: hidden
		Base.Record("REFR", 0x000A0A, { Form("NAME", 0x000800), Placement("DATA", 0, 0, 0, 0, 0, 0),
			FFieldWriter("XESP").Add(uint32(0x000A05)).Add(uint32(1)) });   // opposite of a disabled parent: shown
		Base.Record("REFR", 0x000A0B, { Form("NAME", 0x000800), Placement("DATA", 0, 0, 0, 0, 0, 0),
			FFieldWriter("XESP").Add(uint32(0x000A0A)).Add(uint32(1)) });   // opposite of an enabled one (through a chain): hidden
		// Also posed like a skeleton: XRGD, 28 bytes per body (bone id + 3 bytes, position, rotation).
		Base.Record("REFR", 0x000A0C, { Form("NAME", 0x000800), Placement("DATA", 0, 0, 0, 0, 0, 0),
			FFieldWriter("XESP").Add(uint32(0x000A00)).Add(uint32(0)),   // follows an enabled parent: shown
			FFieldWriter("XRGD").Add(uint32(0)).Add(0.f).Add(0.f).Add(0.f).Add(-1.37f).Add(-1.22f).Add(1.84f)
				.Add(uint32(0x4D120700)).Add(-6.96f).Add(1.87f).Add(-13.39f).Add(2.52f).Add(0.22f).Add(1.9f) });
		Base.EndGroup();
		Base.EndGroup();
		Base.EndGroup();
		Base.EndGroup();
		Base.EndGroup();
		verify(Base.Save(FPaths::Combine(Dir, TEXT("Base.esm"))));

		// Patch.esp: moves one reference, deletes another, adds a new one, changes a mesh.
		FPluginBuilder Patch({ TEXT("Base.esm") });
		Patch.BeginGroup(Tag("STAT"), 0);
		Patch.Record("STAT", 0x00000800, { Str("EDID", TEXT("Chair")), Str("MODL", TEXT("Furniture\\ChairNew.nif")) });
		Patch.EndGroup();
		Patch.BeginGroup(Tag("CELL"), 0);
		Patch.BeginGroup(0, 2);
		Patch.BeginGroup(0, 3);
		Patch.Record("CELL", 0x00000900, { Str("EDID", TEXT("TestInterior")), FFieldWriter("DATA").Add(uint16(0x1)),
			Xcll(FCellLighting::InheritAmbient | FCellLighting::InheritLightFadeDistances), Form("LTMP", 0x000950), Form("XCIM", 0x000960) });
		Patch.BeginGroup(0x00000900, 6);
		Patch.BeginGroup(0x00000900, 9);
		Patch.Record("REFR", 0x00000A00, { Form("NAME", 0x00000800), Placement("DATA", 100, 20, 30, 0, 0, 1.5f), FFieldWriter("XSCL").Add(2.f) });
		Patch.Record("REFR", 0x00000A01, {}, 0x20);
		Patch.Record("REFR", 0x01000800, { Form("NAME", 0x00000801), Placement("DATA", 1, 2, 3, 0, 0, 0) });
		Patch.EndGroup();
		Patch.EndGroup();
		Patch.EndGroup();
		Patch.EndGroup();
		Patch.EndGroup();
		verify(Patch.Save(FPaths::Combine(Dir, TEXT("Patch.esp"))));
	}

	FLoadOrder BuildOrder(const FString& Dir)
	{
		return FLoadOrder::Build({ TEXT("Base.esm") }, { TEXT("Patch.esp") }, [&](const FString& Name, FPluginHeader& Out, FString& Err)
		{
			return FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Name), Out, Err);
		});
	}

	const FCellRenderList::FItem* FindItem(const FCellRenderList& List, uint32 RefLocal, const TCHAR* Plugin = TEXT("Base.esm"))
	{
		return List.Items.FindByPredicate([&](const FCellRenderList::FItem& I) { return I.Reference == FFormKey(Plugin, RefLocal); });
	}
}

using namespace RenderRecordTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCECellWaterTest, "CommonwealthEngine.Data.Records.CellWater", RenderRecordTests::RenderTestFlags)
bool FCECellWaterTest::RunTest(const FString&)
{
	// An exterior CELL with only DATA (flags) and XCLW (water height).
	auto MakeCell = [](uint16 Flags, TOptional<float> Height)
	{
		FRecordData R;
		R.Type = CEData::MakeTag("CELL");
		auto Add = [&R](uint32 Tag, const void* Bytes, int32 Size)
		{
			FRecordData::FField F;
			F.Tag = Tag;
			F.Offset = R.Data.Num();
			F.Size = Size;
			R.Data.Append(static_cast<const uint8*>(Bytes), Size);
			R.Fields.Add(F);
		};
		Add(CEData::MakeTag("DATA"), &Flags, 2);
		if (Height.IsSet())
		{
			const float H = Height.GetValue();
			Add(CEData::MakeTag("XCLW"), &H, 4);
		}
		return R;
	};
	FCellInfo Info;
	TestTrue(TEXT("decode"), CEData::DecodeCell(MakeCell(0x2, FLT_MAX), Info));
	TestTrue(TEXT("FLT_MAX height: still water"), Info.bHasWater);
	TestFalse(TEXT("FLT_MAX height: the worldspace's default"), Info.bHasWaterHeight);
	CEData::DecodeCell(MakeCell(0x2, -512.f), Info);
	TestTrue(TEXT("own height: water"), Info.bHasWater && Info.bHasWaterHeight);
	TestEqual(TEXT("own height"), Info.WaterHeight, -512.f);
	CEData::DecodeCell(MakeCell(0x2, TOptional<float>()), Info);
	TestTrue(TEXT("no XCLW: water at the default height"), Info.bHasWater && !Info.bHasWaterHeight);
	CEData::DecodeCell(MakeCell(0x0, 100.f), Info);
	TestFalse(TEXT("no flag: no water"), Info.bHasWater);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEImageSpaceModifierTest, "CommonwealthEngine.Data.Records.ImageSpaceModifier", RenderRecordTests::RenderTestFlags)
bool FCEImageSpaceModifierTest::RunTest(const FString&)
{
	// A held night-vision look: saturation x0.6, brightness x1.2 +3.5, a green tint at alpha 0.82.
	FRecordData R;
	R.Type = CEData::MakeTag("IMAD");
	auto Add = [&R](uint32 Tag, TArray<float> Floats)
	{
		FRecordData::FField F;
		F.Tag = Tag;
		F.Offset = R.Data.Num();
		F.Size = Floats.Num() * 4;
		R.Data.Append(reinterpret_cast<const uint8*>(Floats.GetData()), F.Size);
		R.Fields.Add(F);
	};
	Add(CEData::MakeTag("DNAM"), { 0.f, 1.f }); // (flag 0: held; the float bits of 0 are 0)
	constexpr uint32 Iad = uint32('I') << 8 | uint32('A') << 16 | uint32('D') << 24;
	Add(Iad | 0x11, { 0.f, 0.6f });
	Add(Iad | 0x12, { 0.f, 1.2f });
	Add(Iad | (0x12 + 0x40), { 0.f, 3.5f });
	Add(CEData::MakeTag("TNAM"), { 0.f, 0.31f, 0.824f, 0.216f, 0.824f });
	FImageSpaceModifier M;
	TestTrue(TEXT("decode"), CEData::DecodeImageSpaceModifier(R, M));
	TestFalse(TEXT("held"), M.bAnimated);
	TestEqual(TEXT("saturation curve"), M.Mult[0x11].Eval(0.f, 1.f), 0.6f);
	TestEqual(TEXT("brightness addend"), M.Add[0x12].Eval(0.f, 0.f), 3.5f);
	TestEqual(TEXT("tint alpha"), M.EvalColor(M.Tint, 0.f, FLinearColor::Transparent).A, 0.824f, 1e-4f);

	FImageSpace Space;
	M.ApplyTo(Space, 5.f, 1.f);
	TestTrue(TEXT("brighter"), Space.Brightness > 1.f);
	TestTrue(TEXT("mostly grey, then tinted"), Space.Saturation < 0.2f);
	TestTrue(TEXT("green gain"), Space.Gain.G > Space.Gain.R && Space.Gain.G > Space.Gain.B);
	FImageSpace Off;
	M.ApplyTo(Off, 0.f, 0.f);
	TestEqual(TEXT("strength 0 changes nothing"), Off.Saturation, 1.f);
	TestEqual(TEXT("strength 0: no gain"), Off.Gain, FLinearColor::White);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWaterActivatorTest, "CommonwealthEngine.Data.Records.WaterActivator", RenderRecordTests::RenderTestFlags)
bool FCEWaterActivatorTest::RunTest(const FString&)
{
	// Placed water (Water1024ExtCreekSanctuary and the like) is an ACTI whose WNAM names the water type.
	auto MakeActivator = [](TOptional<uint32> Water)
	{
		FRecordData R;
		R.Type = CEData::MakeTag("ACTI");
		R.Plugin = TEXT("Base.esm");
		auto Add = [&R](uint32 Tag, const void* Bytes, int32 Size)
		{
			FRecordData::FField F;
			F.Tag = Tag;
			F.Offset = R.Data.Num();
			F.Size = Size;
			R.Data.Append(static_cast<const uint8*>(Bytes), Size);
			R.Fields.Add(F);
		};
		const char Model[] = "Water\\Water1024.nif";
		Add(CEData::MakeTag("MODL"), Model, sizeof(Model));
		if (Water.IsSet())
		{
			const uint32 Id = Water.GetValue();
			Add(CEData::MakeTag("WNAM"), &Id, 4);
		}
		return R;
	};
	FBaseObject Object;
	TestTrue(TEXT("decode"), CEData::DecodeBaseObject(MakeActivator(0x34519), Object));
	TestTrue(TEXT("water type"), Object.WaterType == FFormKey(TEXT("Base.esm"), 0x34519));
	TestEqual(TEXT("model"), Object.Model, FString(TEXT("Water\\Water1024.nif")));
	CEData::DecodeBaseObject(MakeActivator(TOptional<uint32>()), Object);
	TestTrue(TEXT("no WNAM: not water"), Object.WaterType.IsNull());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWaterTypeTest, "CommonwealthEngine.Data.Records.WaterType", RenderRecordTests::RenderTestFlags)
bool FCEWaterTypeTest::RunTest(const FString&)
{
	// DNAM laid out as xEdit's FO4 Visual Data (values from ExtCreekSanctuaryWater).
	TArray<uint8> Dnam;
	Dnam.SetNumZeroed(100);
	auto F = [&Dnam](int32 Offset, float V) { FMemory::Memcpy(Dnam.GetData() + Offset, &V, 4); };
	auto C = [&Dnam](int32 Offset, uint8 R, uint8 G, uint8 B) { Dnam[Offset] = R; Dnam[Offset + 1] = G; Dnam[Offset + 2] = B; };
	F(0, 471.f);
	C(4, 57, 54, 34);
	C(8, 47, 48, 41);
	F(20, 0.f);
	F(24, 1.f);
	C(36, 84, 78, 56);
	F(40, 1.f);
	F(44, -6000.f);
	F(48, 1600.f);
	C(96, 10, 20, 30);
	FRecordData R;
	R.Type = CEData::MakeTag("WATR");
	FRecordData::FField Field;
	Field.Tag = CEData::MakeTag("DNAM");
	Field.Size = Dnam.Num();
	R.Fields.Add(Field);
	R.Data = Dnam;
	FWaterType Type;
	TestTrue(TEXT("decode"), CEData::DecodeWaterType(R, Type));
	TestEqual(TEXT("fog depth"), Type.FogDepth, 471.f);
	TestTrue(TEXT("deep colour"), Type.DeepColor == FColor(47, 48, 41));
	TestEqual(TEXT("deep alpha"), Type.DeepAlpha, 1.f);
	TestTrue(TEXT("underwater colour"), Type.UnderwaterColor == FColor(84, 78, 56));
	TestEqual(TEXT("underwater near"), Type.UnderwaterFogNear, -6000.f);
	TestEqual(TEXT("underwater far"), Type.UnderwaterFogFar, 1600.f);
	TestTrue(TEXT("reflection colour"), Type.ReflectionColor == FColor(10, 20, 30));

	// Visibility: the ocean's fog depth comes out at 20 m; murkier types see less, nothing past 40 m.
	FWaterType Ocean = Type;
	Ocean.FogDepth = 3007.f;
	TestEqual(TEXT("ocean 20 m"), CEData::WaterVisibilityMeters(Ocean), 20.f, 0.01f);
	TestTrue(TEXT("creek murkier than the ocean"), CEData::WaterVisibilityMeters(Type) < 5.f);
	FWaterType Clear = Type;
	Clear.FogDepth = 8192.f;
	TestEqual(TEXT("capped at 40 m"), CEData::WaterVisibilityMeters(Clear), 40.f);
	TestEqual(TEXT("5% left at the visibility distance"), FMath::Exp(-CEData::WaterExtinctionPerMeter(Ocean) * 20.f), 0.0498f, 0.001f);

	// Channels: green lasts longest; a brown-yellow type (low blue) loses blue fastest.
	const FVector3f W = CEData::WaterChannelWeights(Type);
	TestTrue(TEXT("green lasts longest"), W.Y < W.X && W.Y < W.Z);
	TestTrue(TEXT("brown water loses blue first"), W.Z > W.X);
	TestEqual(TEXT("weights average 1"), (W.X + W.Y + W.Z) / 3.f, 1.f, 0.001f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERenderDecodeTest, "CommonwealthEngine.Data.Records.DecodeCell", RenderRecordTests::RenderTestFlags)
bool FCERenderDecodeTest::RunTest(const FString&)
{
	const FString Dir = MakeDir();
	WriteScenario(Dir);
	const FLoadOrder Order = BuildOrder(Dir);
	TestEqual(TEXT("both plugins load"), Order.Num(), 2);

	FFormDatabase Db;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("build database: %s"), *Error), Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error)))
	{
		return false;
	}

	const FFormKey Cell(TEXT("Base.esm"), 0x900);
	TestEqual(TEXT("cell found by editor id"), Db.FindCellByEditorId(TEXT("testinterior")), Cell);
	TestEqual(TEXT("references in cell (incl. patch's new one)"), Db.GetCellReferences(Cell).Num(), 14);
	TestEqual(TEXT("patch wins for moved ref"), Db.Find(FFormKey(TEXT("Base.esm"), 0xA00))->Plugin, 1);

	// The base plugin's cell record is compressed; read it directly from Base.esm's copy via the patch-free path.
	FRecordData Record;
	TestTrue(TEXT("read cell"), Db.Read(Cell, Record, Error));
	FCellInfo Info;
	TestTrue(TEXT("decode cell"), CEData::DecodeCell(Record, Info));
	TestTrue(TEXT("interior"), Info.bInterior);
	TestEqual(TEXT("editor id"), Info.EditorId, FString(TEXT("TestInterior")));
	TestTrue(TEXT("has lighting"), Info.bHasLighting);
	TestEqual(TEXT("ambient"), Info.Lighting.Ambient, FColor(10, 20, 30));
	TestEqual(TEXT("directional"), Info.Lighting.Directional, FColor(40, 50, 60));
	TestEqual(TEXT("fog near"), Info.Lighting.FogNear, 100.f);
	TestEqual(TEXT("fog far"), Info.Lighting.FogFar, 5000.f);
	TestEqual(TEXT("fog power"), Info.Lighting.FogPower, 2.f);
	TestEqual(TEXT("fog far color"), Info.Lighting.FogFarColor, FColor(1, 2, 3));
	TestEqual(TEXT("light fade end"), Info.Lighting.LightFadeEnd, 2000.f);
	TestTrue(TEXT("directional ambient"), Info.Lighting.bHasDirectionalAmbient);
	TestEqual(TEXT("directional ambient Z-"), Info.Lighting.DirectionalAmbient[FCellLighting::ZNeg], FColor(6, 6, 6));
	TestEqual(TEXT("inherit flags"), Info.Lighting.InheritFlags, uint32(FCellLighting::InheritAmbient | FCellLighting::InheritLightFadeDistances));
	TestEqual(TEXT("image space"), Info.ImageSpace, FFormKey(TEXT("Base.esm"), 0x960));

	FCellLighting Template;
	TestTrue(TEXT("decode lighting template"), Db.Read(FFormKey(TEXT("Base.esm"), 0x950), Record, Error) && CEData::DecodeLightingTemplate(Record, Template));
	TestEqual(TEXT("template ambient"), Template.Ambient, FColor(11, 12, 13));
	TestEqual(TEXT("template fog far"), Template.FogFar, 6000.f);
	TestEqual(TEXT("template DALC Y-"), Template.DirectionalAmbient[FCellLighting::YNeg], FColor(0, 54, 0));
	TestEqual(TEXT("template light fade begin"), Template.LightFadeBegin, 2500.f);

	FImageSpace ImageSpace;
	TestTrue(TEXT("decode image space"), Db.Read(FFormKey(TEXT("Base.esm"), 0x960), Record, Error) && CEData::DecodeImageSpace(Record, ImageSpace));
	TestEqual(TEXT("exposure max"), ImageSpace.ExposureMax, 10.f);
	TestEqual(TEXT("exposure min"), ImageSpace.ExposureMin, 1.f);
	TestEqual(TEXT("middle grey"), ImageSpace.MiddleGray, 0.18f);
	TestEqual(TEXT("saturation"), ImageSpace.Saturation, 1.2f);
	TestEqual(TEXT("tint"), ImageSpace.Tint.B, 0.8f);

	// Compressed record round trip: Base.esm's own CELL record.
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*FPaths::Combine(Dir, TEXT("Base.esm"))));
	FPluginHeader Header;
	FPluginHeader::Read(*Reader, TEXT("Base.esm"), Header, Error);
	int64 CellOffset = -1;
	FPluginScanResult Scan;
	CEData::ScanPlugin(FPaths::Combine(Dir, TEXT("Base.esm")), Header, Scan, Error, [&](const FPluginRecordInfo& R)
	{
		if (R.Type == CEData::MakeTag("CELL")) CellOffset = R.Offset;
	});
	FRecordData Compressed;
	TestTrue(TEXT("read compressed record"), FRecordData::ReadAt(*Reader, CellOffset, TEXT("Base.esm"), {}, Compressed, Error));
	TestEqual(TEXT("compressed record keeps its LTMP"), Compressed.GetFormKey(CEData::MakeTag("LTMP")), FFormKey(TEXT("Base.esm"), 0x950));

	// A record compressed down to zero bytes (seen in real mods) reads as empty, not as an error.
	{
		FPluginBuilder Empty({});
		Empty.Record("CELL", 0x000901, {}, 0, true);
		const FString EmptyPath = FPaths::Combine(Dir, TEXT("Empty.esp"));
		Empty.Save(EmptyPath);
		TUniquePtr<FArchive> EmptyReader(IFileManager::Get().CreateFileReader(*EmptyPath));
		FPluginHeader EmptyHeader;
		FPluginHeader::Read(*EmptyReader, TEXT("Empty.esp"), EmptyHeader, Error);
		FRecordData EmptyRecord;
		TestTrue(FString::Printf(TEXT("zero-size compressed record: %s"), *Error),
			FRecordData::ReadAt(*EmptyReader, EmptyReader->Tell(), TEXT("Empty.esp"), {}, EmptyRecord, Error));
		TestEqual(TEXT("no fields"), EmptyRecord.Fields.Num(), 0);
	}

	// Light and static collection decoding.
	FBaseObject Light;
	TestTrue(TEXT("read light"), Db.Read(FFormKey(TEXT("Base.esm"), 0x802), Record, Error) && CEData::DecodeBaseObject(Record, Light));
	TestTrue(TEXT("is light"), Light.bIsLight);
	TestEqual(TEXT("radius"), Light.Light.Radius, 512u);
	TestEqual(TEXT("color"), Light.Light.Color, FColor(255, 200, 100));
	TestEqual(TEXT("falloff"), Light.Light.FalloffExponent, 1.5f);
	TestEqual(TEXT("fade"), Light.Light.Fade, 0.8f);

	FBaseObject Collection;
	TestTrue(TEXT("read scol"), Db.Read(FFormKey(TEXT("Base.esm"), 0x803), Record, Error) && CEData::DecodeBaseObject(Record, Collection));
	if (TestEqual(TEXT("two parts"), Collection.Parts.Num(), 2))
	{
		TestEqual(TEXT("part 1 placements"), Collection.Parts[0].Placements.Num(), 2);
		TestEqual(TEXT("part 2 placements"), Collection.Parts[1].Placements.Num(), 1);
		TestEqual(TEXT("part 1 second scale"), Collection.Parts[0].Placements[1].Scale, 0.5f);
		TestEqual(TEXT("part 2 base"), Collection.Parts[1].Base, FFormKey(TEXT("Base.esm"), 0x801));
	}
	TestEqual(TEXT("mesh path"), CEData::MeshDataPath(TEXT("Meshes\\Props\\Lamp.NIF")), FString(TEXT("meshes/props/lamp.nif")));
	TestEqual(TEXT("mesh path without prefix"), CEData::MeshDataPath(TEXT("Furniture\\Chair.nif")), FString(TEXT("meshes/furniture/chair.nif")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERenderListTest, "CommonwealthEngine.Data.Records.CellRenderList", RenderRecordTests::RenderTestFlags)
bool FCERenderListTest::RunTest(const FString&)
{
	const FString Dir = MakeDir();
	WriteScenario(Dir);
	const FLoadOrder Order = BuildOrder(Dir);
	FFormDatabase Db;
	FString Error;
	Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error);
	const FFormKey Cell(TEXT("Base.esm"), 0x900);

	// Combined collection mesh available.
	FCellRenderList List;
	TestTrue(FString::Printf(TEXT("build: %s"), *Error), CEData::BuildCellRenderList(Db, Cell, List, Error));
	TestEqual(TEXT("references"), List.NumReferences, 14);
	TestEqual(TEXT("hidden by enable parent"), List.NumDisabledByParent, 2);
	TestNotNull(TEXT("opposite of a disabled parent is shown"), FindItem(List, 0xA0A));
	TestNotNull(TEXT("child of an enabled parent is shown"), FindItem(List, 0xA0C));
	// Disabled from the start: kept (for scripts to enable), marked as starting disabled; shown ones aren't marked.
	const FCellRenderList::FItem* HiddenChild = FindItem(List, 0xA09);
	const FCellRenderList::FItem* HiddenOpposite = FindItem(List, 0xA0B);
	TestTrue(TEXT("child of a disabled parent starts disabled"), HiddenChild && HiddenChild->bStartsDisabled);
	TestTrue(TEXT("opposite of an enabled parent starts disabled"), HiddenOpposite && HiddenOpposite->bStartsDisabled);
	TestTrue(TEXT("shown ones don't start disabled"), FindItem(List, 0xA0A) && !FindItem(List, 0xA0A)->bStartsDisabled);
	TestTrue(TEXT("IsReferenceInitiallyEnabled"), CEData::IsReferenceInitiallyEnabled(Db, FFormKey(TEXT("Base.esm"), 0xA0A))
		&& !CEData::IsReferenceInitiallyEnabled(Db, FFormKey(TEXT("Base.esm"), 0xA0B)) && !CEData::IsReferenceInitiallyEnabled(Db, FFormKey(TEXT("Base.esm"), 0xA05)));
	TestEqual(TEXT("deleted"), List.NumDeleted, 1);
	TestEqual(TEXT("disabled"), List.NumInitiallyDisabled, 1);
	TestEqual(TEXT("actors skipped"), List.NumActors, 1);
	TestEqual(TEXT("missing base"), List.NumMissingBase, 1);
	TestEqual(TEXT("no mesh"), List.NumNoMesh, 1);
	TestEqual(TEXT("items (three of them starting disabled)"), List.Items.Num(), 10);
	TestEqual(TEXT("starting disabled"), List.Items.FilterByPredicate([](const FCellRenderList::FItem& I) { return I.bStartsDisabled; }).Num(), 3);
	TestEqual(TEXT("collection combined"), List.NumCollectionsCombined, 1);

	if (const FCellRenderList::FItem* Chair = FindItem(List, 0xA00))
	{
		TestEqual(TEXT("override position wins"), Chair->Placement.Position, FVector3f(100, 20, 30));
		TestEqual(TEXT("scale"), Chair->Placement.Scale, 2.f);
		TestEqual(TEXT("rotation"), Chair->Placement.Rotation.Z, 1.5f);
		TestEqual(TEXT("overridden base mesh"), Chair->MeshPath, FString(TEXT("meshes/furniture/chairnew.nif")));
	}
	else
	{
		AddError(TEXT("chair item missing"));
	}

	const FCellRenderList::FItem* NewRef = FindItem(List, 0x800, TEXT("Patch.esp"));
	TestTrue(TEXT("patch's new reference is drawn"), NewRef && NewRef->MeshPath == TEXT("meshes/props/lamp.nif"));

	if (TestEqual(TEXT("one door"), List.Doors.Num(), 1))
	{
		const FCellRenderList::FDoor& Door = List.Doors[0];
		TestEqual(TEXT("door reference"), Door.Reference, FFormKey(TEXT("Base.esm"), 0xA08));
		TestEqual(TEXT("door mesh"), Door.MeshPath, FString(TEXT("meshes/doors/vaultdoor.nif")));
		TestTrue(TEXT("ONAM: open by default"), Door.bOpenByDefault);
		TestTrue(TEXT("XTEL: load door"), Door.bHasTeleport);
		TestEqual(TEXT("XTEL destination door"), Door.TeleportDoor, FFormKey(TEXT("Base.esm"), 0xA00));
		TestEqual(TEXT("XTEL arrival"), Door.TeleportPlacement.Position, FVector3f(1, 2, 3));
		TestEqual(TEXT("XTEL heading"), Door.TeleportPlacement.Rotation.Z, 1.5f);
		TestEqual(TEXT("destination door's cell"), Db.GetReferenceCell(Door.TeleportDoor), Cell);
	}

	const FCellRenderList::FItem* Posed = FindItem(List, 0xA0C);
	if (TestTrue(TEXT("posed reference drawn"), Posed != nullptr) && TestEqual(TEXT("XRGD: a pose per body"), Posed->RagdollPose.Num(), 2))
	{
		TestEqual(TEXT("XRGD second body position"), Posed->RagdollPose[1].Position, FVector3f(-6.96f, 1.87f, -13.39f));
		TestEqual(TEXT("XRGD second body rotation"), Posed->RagdollPose[1].Rotation, FVector3f(2.52f, 0.22f, 1.9f));
		TestEqual(TEXT("XRGD first body rotation"), Posed->RagdollPose[0].Rotation.X, -1.37f);
	}
	TestEqual(TEXT("no pose without XRGD"), FindItem(List, 0xA07) ? FindItem(List, 0xA07)->RagdollPose.Num() : -1, 0);

	const FCellRenderList::FItem* LightItem = FindItem(List, 0xA07);
	TestTrue(TEXT("light radius = base 512 + XRDS offset -212"), LightItem && LightItem->bIsLight && LightItem->Light.Radius == 300);
	if (LightItem)
	{
		TestEqual(TEXT("XLIG fade offset"), LightItem->Light.Fade, 0.5f, 1e-5f);
		TestEqual(TEXT("XLIG FOV offset"), LightItem->Light.FieldOfView, 100.f);
	}

	// Lighting: inherited groups come from the template, the rest from the cell.
	TestEqual(TEXT("ambient inherited"), List.Lighting.Ambient, FColor(11, 12, 13));
	TestEqual(TEXT("directional ambient inherited"), List.Lighting.DirectionalAmbient[FCellLighting::XPos], FColor(51, 0, 0));
	TestEqual(TEXT("light fade inherited"), List.Lighting.LightFadeEnd, 3000.f);
	TestEqual(TEXT("fog near kept"), List.Lighting.FogNear, 100.f);
	TestEqual(TEXT("fog colour kept"), List.Lighting.FogFarColor, FColor(1, 2, 3));
	TestEqual(TEXT("directional kept"), List.Lighting.Directional, FColor(40, 50, 60));
	TestTrue(TEXT("image space found"), List.bHasImageSpace && List.ImageSpace.EditorId == TEXT("TestImageSpace"));
	TestNull(TEXT("deleted light is gone"), FindItem(List, 0xA01));

	// Combined collection mesh not available: parts are expanded.
	FCellRenderList Expanded;
	CEData::BuildCellRenderList(Db, Cell, Expanded, Error, [](const FString& Path) { return !Path.Contains(TEXT("scol/")); });
	TestEqual(TEXT("expanded items"), Expanded.Items.Num(), 12);
	TestEqual(TEXT("collection expanded"), Expanded.NumCollectionsExpanded, 1);
	int32 PartItems = 0;
	for (const FCellRenderList::FItem& Item : Expanded.Items)
	{
		if (Item.bHasLocal)
		{
			++PartItems;
			TestEqual(TEXT("part keeps the collection's placement"), Item.Placement.Position, FVector3f(50, 50, 0));
		}
	}
	TestEqual(TEXT("three part placements"), PartItems, 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEArchiveListTest, "CommonwealthEngine.Data.Records.ArchiveLoadList", RenderRecordTests::RenderTestFlags)
bool FCEArchiveListTest::RunTest(const FString&)
{
	const FString Ini1 = TEXT("[Archive]\nsResourceStartUpArchiveList=Fallout4 - Startup.ba2, Fallout4 - Shaders.ba2\nSResourceArchiveList=Fallout4 - Meshes.ba2, Fallout4 - Misc.ba2\n[Display]\nfoo=bar\n");
	const FString Ini2 = TEXT("[ARCHIVE]\nsresourcearchivelist = Fallout4 - Meshes.ba2, Extra.ba2\nsResourceIndexFileList=Fallout4 - Textures1.ba2\n");

	const FLoadOrder Order = FLoadOrder::Build({ TEXT("Fallout4.esm") }, { TEXT("MyMod.esp") }, [](const FString& Name, FPluginHeader& Out, FString&)
	{
		Out = FPluginHeader();
		Out.FileName = Name;
		return true;
	});
	const TSet<FString> Present = { TEXT("fallout4 - startup.ba2"), TEXT("fallout4 - shaders.ba2"), TEXT("fallout4 - textures1.ba2"),
		TEXT("fallout4 - meshes.ba2"), TEXT("extra.ba2"), TEXT("fallout4 - misc.ba2"), TEXT("mymod - main.ba2"), TEXT("mymod - textures.ba2") };

	const TArray<FString> List = CEData::GetArchiveLoadList({ Ini1, Ini2 }, Order, [&](const FString& Name) { return Present.Contains(Name.ToLower()); });
	TestEqual(TEXT("order"), List, TArray<FString>({
		TEXT("Fallout4 - Startup.ba2"), TEXT("Fallout4 - Shaders.ba2"), TEXT("Fallout4 - Textures1.ba2"),
		TEXT("Fallout4 - Meshes.ba2"), TEXT("Extra.ba2"),          // later ini overrides the list (Misc dropped)
		TEXT("MyMod - Main.ba2"), TEXT("MyMod - Textures.ba2") })); // Fallout4.esm's own archives don't exist by that name
	return true;
}

/**
 * Real data (configured in TestData/testdata.ini, see docs/testdata.ini.example):
 * builds the form database for the whole load order, mounts the archives the
 * game would mount, and builds render lists for every interior cell, checking
 * that mesh paths resolve. Optional "Cells=EditorId1,EditorId2" prints detail.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERenderRealTest, "CommonwealthEngine.Data.Records.RealData", RenderRecordTests::RenderTestFlags)
bool FCERenderRealTest::RunTest(const FString&)
{
	const FString IniPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("testdata.ini"));
	FString InstanceDir, Profile, CellsSetting;
	if (IFileManager::Get().FileExists(*IniPath))
	{
		FConfigFile Ini;
		Ini.Read(IniPath);
		Ini.GetString(TEXT("Mo2"), TEXT("Instance"), InstanceDir);
		Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Profile);
		Ini.GetString(TEXT("Mo2"), TEXT("Cells"), CellsSetting);
	}
	if (InstanceDir.IsEmpty())
	{
		AddInfo(TEXT("No [Mo2] Instance in TestData/testdata.ini - skipped"));
		return true;
	}

	FMo2Instance Mo2;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("MO2: %s"), *Error), FMo2Instance::Load(InstanceDir, Profile, Mo2, Error)))
	{
		return false;
	}

	double Start = FPlatformTime::Seconds();
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();
	TArray<FString> Implicit = FLoadOrder::BaseGamePlugins();
	Implicit.Append(Mo2.ReadCccPlugins());
	const FLoadOrder Order = FLoadOrder::Build(Implicit, Mo2.ReadActivePlugins(), [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		const FString* Path = DataRoot.Find(Name.ToLower());
		return Path ? FPluginHeader::ReadFromFile(*Path, Out, Err) : (Err = TEXT("not found"), false);
	});

	FFormDatabase Db;
	if (!TestTrue(FString::Printf(TEXT("database: %s"), *Error), Db.Build(Order, [&](const FString& Name) { return DataRoot.FindRef(Name.ToLower()); }, Error)))
	{
		return false;
	}
	AddInfo(FString::Printf(TEXT("Form database: %d plugins, %d forms, %d cells, built in %.1fs"),
		Db.NumPlugins(), Db.NumForms(), Db.GetCells().Num(), FPlatformTime::Seconds() - Start));

	// Exterior: the Commonwealth's grid and terrain at the Vault 111 exit (-22, 22). Neighbouring cells'
	// terrain must meet exactly along their shared edge.
	{
		const double GridStart = FPlatformTime::Seconds();
		const FFormKey Commonwealth = Db.FindWorldByEditorId(TEXT("Commonwealth"));
		const FFormKey Here = Db.FindExteriorCell(Commonwealth, FIntPoint(-22, 22));
		const FFormKey East = Db.FindExteriorCell(Commonwealth, FIntPoint(-21, 22));
		AddInfo(FString::Printf(TEXT("Commonwealth %s: grid built in %.2fs, %d persistent references at (-22, 22)"), *Commonwealth.ToString(),
			FPlatformTime::Seconds() - GridStart, Db.GetPersistentReferences(Commonwealth, FIntPoint(-22, 22)).Num()));
		FRecordData HereRecord, EastRecord;
		FLandData HereLand, EastLand;
		if (TestFalse(TEXT("Commonwealth found"), Commonwealth.IsNull()) && TestFalse(TEXT("cell (-22, 22)"), Here.IsNull())
			&& TestTrue(TEXT("LAND (-22, 22)"), Db.Read(Db.GetCellLand(Here), HereRecord, Error) && CEData::DecodeLand(HereRecord, HereLand))
			&& TestTrue(TEXT("LAND (-21, 22)"), Db.Read(Db.GetCellLand(East), EastRecord, Error) && CEData::DecodeLand(EastRecord, EastLand))
			&& TestEqual(TEXT("heights"), HereLand.Heights.Num(), FLandData::Size * FLandData::Size))
		{
			int32 Mismatches = 0;
			for (int32 Row = 0; Row < FLandData::Size; ++Row)
			{
				Mismatches += HereLand.Heights[Row * FLandData::Size + FLandData::Size - 1] != EastLand.Heights[Row * FLandData::Size] ? 1 : 0;
			}
			TestEqual(TEXT("terrain meets along the shared edge"), Mismatches, 0);
		}
	}

	// Weather: the Commonwealth's climate and its clear weather (whatever mods override, the structure holds).
	{
		FRecordData WorldRecord, ClimateRecord, WeatherRecord;
		FClimate Climate;
		FWeather Weather;
		const FFormKey Commonwealth = Db.FindWorldByEditorId(TEXT("Commonwealth"));
		if (TestTrue(TEXT("read Commonwealth"), Db.Read(Commonwealth, WorldRecord, Error))
			&& TestTrue(TEXT("climate"), Db.Read(WorldRecord.GetFormKey(CEData::MakeTag("CNAM")), ClimateRecord, Error) && CEData::DecodeClimate(ClimateRecord, Climate))
			&& TestTrue(TEXT("climate has weathers"), Climate.Weathers.Num() > 0)
			&& TestTrue(TEXT("weather"), Db.Read(Climate.Weathers[0].Weather, WeatherRecord, Error) && CEData::DecodeWeather(WeatherRecord, Weather)))
		{
			TestTrue(TEXT("sunrise before sunset"), Climate.SunriseBegin < Climate.SunriseEnd && Climate.SunriseEnd <= Climate.SunsetBegin && Climate.SunsetBegin < Climate.SunsetEnd);
			const FWeatherSample Noon = CEData::SampleWeather(Weather, Climate, 12.f);
			const FWeatherSample Midnight = CEData::SampleWeather(Weather, Climate, 0.f);
			TestTrue(TEXT("sky brighter at noon than at midnight"), Noon.Colors[int32(EWeatherColor::SkyUpper)].GetLuminance() > Midnight.Colors[int32(EWeatherColor::SkyUpper)].GetLuminance());
			TestTrue(TEXT("day fog reaches further than zero"), Weather.DayFog.Far > Weather.DayFog.Near);
			int32 Layers = 0;
			for (const FWeather::FCloudLayer& Layer : Weather.Clouds) Layers += Layer.bEnabled ? 1 : 0;
			AddInfo(FString::Printf(TEXT("Climate %s: %d weathers, sun %.1f-%.1f / %.1f-%.1f; %s: %d cloud layers, fog %.0f-%.0f"), *Climate.EditorId,
				Climate.Weathers.Num(), Climate.SunriseBegin, Climate.SunriseEnd, Climate.SunsetBegin, Climate.SunsetEnd, *Weather.EditorId, Layers,
				Weather.DayFog.Near, Weather.DayFog.Far));
		}
	}

	// Precipitation: vanilla rain (ActualRain, Fallout4.esm 1CCE1F).
	{
		FRecordData Record;
		FPrecipitation Rain;
		if (TestTrue(TEXT("read ActualRain"), Db.Read(FFormKey(TEXT("Fallout4.esm"), 0x1CCE1F), Record, Error) && CEData::DecodePrecipitation(Record, Rain)))
		{
			TestEqual(TEXT("rain falls 750 units/s"), Rain.Gravity, 750.f);
			TestTrue(TEXT("rain type"), Rain.Type == FPrecipitation::EType::Rain);
			TestEqual(TEXT("rain atlas 8 x 2"), Rain.SubTexturesX * 10 + Rain.SubTexturesY, 82);
			TestEqual(TEXT("rain box"), Rain.BoxSize, 1200.f);
			TestEqual(TEXT("rain density"), Rain.Density, 7.f);
			TestEqual(TEXT("rain material"), Rain.Material, FString(TEXT("materials/effects/fxweatherraindrops.bgem")));
		}
	}

	// Mount what the game would mount.
	Start = FPlatformTime::Seconds();
	TArray<FString> IniContents;
	for (const TCHAR* Name : { TEXT("Fallout4.ini"), TEXT("Fallout4Custom.ini") })
	{
		FString Content;
		if (FFileHelper::LoadFileToString(Content, *FPaths::Combine(Mo2.ProfileDir, Name)))
		{
			IniContents.Add(Content);
		}
	}
	const TArray<FString> Archives = CEData::GetArchiveLoadList(IniContents, Order, [&](const FString& Name) { return DataRoot.Contains(Name.ToLower()); });
	FDataVfs Vfs;
	int32 MountFailures = 0;
	for (const FString& Archive : Archives)
	{
		if (!Vfs.MountArchive(DataRoot[Archive.ToLower()], Error))
		{
			if (MountFailures++ < 5) AddError(Error);
		}
	}
	const double MountTime = FPlatformTime::Seconds() - Start;
	Start = FPlatformTime::Seconds();
	Vfs.SetLooseIndex(Mo2.BuildDataIndex());
	AddInfo(FString::Printf(TEXT("Mounted %d archives in %.1fs (%d failed); loose-file index built in %.1fs"),
		Vfs.NumArchives(), MountTime, MountFailures, FPlatformTime::Seconds() - Start));

	// Every interior cell.
	Start = FPlatformTime::Seconds();
	int32 Interiors = 0, Items = 0, MeshItems = 0, Resolved = 0, Lights = 0, DecodeErrors = 0, Combined = 0, Expanded = 0;
	TMap<FString, int32> Unresolved;
	auto Exists = [&](const FString& Path) { return Vfs.Exists(Path); };
	for (const FFormKey& Cell : Db.GetCells())
	{
		FCellRenderList List;
		if (!CEData::BuildCellRenderList(Db, Cell, List, Error, Exists))
		{
			const FFormDatabase::FLocation* Where = Db.Find(Cell);
			AddInfo(FString::Printf(TEXT("  cell %s (winning record in plugin #%d) failed: %s"), *Cell.ToString(), Where ? Where->Plugin : -1, *Error));
			++DecodeErrors;
			continue;
		}
		if (!List.Cell.bInterior)
		{
			continue;
		}
		++Interiors;
		DecodeErrors += List.NumDecodeErrors;
		for (const FString& E : List.Errors)
		{
			AddInfo(FString::Printf(TEXT("  decode error in %s: %s"), *List.Cell.EditorId, *E));
		}
		Combined += List.NumCollectionsCombined;
		Expanded += List.NumCollectionsExpanded;
		for (const FCellRenderList::FItem& Item : List.Items)
		{
			++Items;
			Lights += Item.bIsLight ? 1 : 0;
			if (!Item.MeshPath.IsEmpty())
			{
				++MeshItems;
				if (Vfs.Exists(Item.MeshPath)) ++Resolved;
				else Unresolved.FindOrAdd(Item.MeshPath)++;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("Interior cells: %d, items %d (%d lights), meshes resolved %d/%d (%.2f%%), %d distinct missing meshes, collections %d combined/%d expanded, %d decode errors, %.1fs"),
		Interiors, Items, Lights, Resolved, MeshItems, MeshItems ? 100.0 * Resolved / MeshItems : 0.0, Unresolved.Num(), Combined, Expanded, DecodeErrors,
		FPlatformTime::Seconds() - Start));
	Unresolved.ValueSort(TGreater<int32>());
	int32 Shown = 0;
	for (const TPair<FString, int32>& Pair : Unresolved)
	{
		if (Shown++ >= 10) break;
		AddInfo(FString::Printf(TEXT("  missing mesh (%d uses): %s"), Pair.Value, *Pair.Key));
	}
	TestTrue(TEXT("at least 95% of interior meshes resolve"), MeshItems > 0 && Resolved >= MeshItems * 0.95);

	// Detail for named cells.
	TArray<FString> Named;
	CellsSetting.ParseIntoArray(Named, TEXT(","));
	for (const FString& Name : Named)
	{
		const FFormKey Cell = Db.FindCellByEditorId(Name.TrimStartAndEnd());
		FCellRenderList List;
		if (!TestFalse(FString::Printf(TEXT("cell '%s' found"), *Name), Cell.IsNull()) || !CEData::BuildCellRenderList(Db, Cell, List, Error, Exists))
		{
			continue;
		}
		AddInfo(FString::Printf(TEXT("%s (%s): %d refs -> %d items, %d deleted, %d disabled, %d actors, %d no mesh, %d missing base; ambient %s, fog %.0f-%.0f"),
			*List.Cell.EditorId, *Cell.ToString(), List.NumReferences, List.Items.Num(), List.NumDeleted, List.NumInitiallyDisabled, List.NumActors,
			List.NumNoMesh, List.NumMissingBase, *List.Cell.Lighting.Ambient.ToString(), List.Cell.Lighting.FogNear, List.Cell.Lighting.FogFar));
		AddInfo(FString::Printf(TEXT("  %d rooms, %d portals"), List.Rooms.Num(), List.Portals.Num()));
		for (const FCellRenderList::FPortal& Portal : List.Portals)
		{
			TestTrue(TEXT("portal joins two different rooms"), Portal.RoomA != Portal.RoomB);
			TestTrue(TEXT("portal opening has a size"), Portal.Extents.X > 0.f && Portal.Extents.Z > 0.f);
		}
		if (List.Cell.EditorId == TEXT("Vault111Cryo"))
		{
			// Counted from the record data with an independent script.
			TestEqual(TEXT("Vault111Cryo rooms"), List.Rooms.Num(), 21);
			TestEqual(TEXT("Vault111Cryo portals"), List.Portals.Num(), 18);
			// Doors: 39 door references. One (an unused load door) starts disabled: kept, dormant, as scripts may enable it.
			TestEqual(TEXT("Vault111Cryo doors"), List.Doors.Num(), 39);
			int32 Dormant = 0;
			for (const FCellRenderList::FDoor& D : List.Doors) Dormant += D.bStartsDisabled ? 1 : 0;
			TestEqual(TEXT("Vault111Cryo doors starting disabled"), Dormant, 1);
			// The lift's automatic load door to the surface.
			const FCellRenderList::FDoor* Lift = List.Doors.FindByPredicate([](const FCellRenderList::FDoor& D) { return D.Reference.LocalId == 0x01F180; });
			if (TestNotNull(TEXT("lift load door 01F180"), Lift))
			{
				TestTrue(TEXT("lift load door is automatic"), Lift->bAutomatic);
				TestFalse(TEXT("lift load door starts enabled"), Lift->bStartsDisabled);
			}
			const FCellRenderList::FDoor* Load = List.Doors.FindByPredicate([](const FCellRenderList::FDoor& D) { return D.Reference.LocalId == 0x248AAD; });
			if (TestNotNull(TEXT("vault exit load door 248AAD"), Load))
			{
				TestTrue(TEXT("load door has XTEL"), Load->bHasTeleport);
				TestEqual(TEXT("load door destination"), Load->TeleportDoor.LocalId, 0x248AAEu);
				TestEqual(TEXT("arrival (outside, game units)"), Load->TeleportPlacement.Position.X, -89163.72f, 0.1f);
			}
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWeatherTimeTest, "CommonwealthEngine.Data.Records.WeatherTime", RenderRecordTests::RenderTestFlags)
bool FCEWeatherTimeTest::RunTest(const FString&)
{
	FClimate Climate; // sunrise 5-9, sunset 17-21 (the Commonwealth's)
	Climate.SunriseBegin = 5.f;
	Climate.SunriseEnd = 9.f;
	Climate.SunsetBegin = 17.f;
	Climate.SunsetEnd = 21.f;
	EWeatherTime A, B;
	float T;
	CEData::WeatherTimeBlend(Climate, 2.f, A, B, T);
	TestTrue(TEXT("2:00 is night"), A == EWeatherTime::Night && B == EWeatherTime::Night);
	CEData::WeatherTimeBlend(Climate, 7.f, A, B, T);
	TestTrue(TEXT("7:00 is sunrise"), A == EWeatherTime::Sunrise && T == 0.f);
	CEData::WeatherTimeBlend(Climate, 13.f, A, B, T);
	TestTrue(TEXT("13:00 is day"), A == EWeatherTime::Day && B == EWeatherTime::Day);
	CEData::WeatherTimeBlend(Climate, 18.5f, A, B, T);
	TestTrue(TEXT("18:30 between early sunset and sunset"), A == EWeatherTime::EarlySunset && B == EWeatherTime::Sunset && FMath::IsNearlyEqual(T, 0.5f));
	CEData::WeatherTimeBlend(Climate, 24.f + 13.f, A, B, T);
	TestTrue(TEXT("hours wrap"), A == EWeatherTime::Day);

	// The sun: east at sunrise, high and to the south at noon, west at sunset, below the horizon at midnight.
	const FVector3f Rise = CEData::SunDirection(Climate, 7.f, 30.f);
	const FVector3f Noon = CEData::SunDirection(Climate, 13.f, 30.f);
	const FVector3f Set = CEData::SunDirection(Climate, 19.f, 30.f);
	const FVector3f Midnight = CEData::SunDirection(Climate, 1.f, 30.f);
	TestTrue(TEXT("rises in the east"), Rise.X > 0.99f && FMath::Abs(Rise.Z) < 0.01f);
	TestTrue(TEXT("noon: high, southward"), Noon.Z > 0.85f && Noon.Y < -0.4f);
	TestTrue(TEXT("sets in the west"), Set.X < -0.99f);
	TestTrue(TEXT("below at midnight"), Midnight.Z < -0.85f);

	Climate.Weathers.SetNum(3);
	Climate.Weathers[0].Chance = 10;
	Climate.Weathers[1].Chance = 0;
	Climate.Weathers[2].Chance = 30;
	TestEqual(TEXT("low roll: first"), CEData::PickWeather(Climate, 0.f), 0);
	TestEqual(TEXT("roll past first: skips zero chance"), CEData::PickWeather(Climate, 0.3f), 2);
	TestEqual(TEXT("top roll: last"), CEData::PickWeather(Climate, 0.9999f), 2);

	// Precipitation during a transition from rain (stops at 0.5) to snow (starts at 0.5).
	FWeather Rainy, Snowy;
	Rainy.Precipitation = FFormKey(TEXT("Base.esm"), 1);
	Rainy.PrecipitationFadeOut = 0.5f;
	Snowy.Precipitation = FFormKey(TEXT("Base.esm"), 2);
	Snowy.PrecipitationFadeIn = 0.5f;
	float Old, New;
	CEData::PrecipitationAmounts(&Rainy, Snowy, 0.f, Old, New);
	TestTrue(TEXT("start: all rain"), Old == 1.f && New == 0.f);
	CEData::PrecipitationAmounts(&Rainy, Snowy, 0.25f, Old, New);
	TestTrue(TEXT("quarter: rain half gone, no snow yet"), FMath::IsNearlyEqual(Old, 0.5f) && New == 0.f);
	CEData::PrecipitationAmounts(&Rainy, Snowy, 0.75f, Old, New);
	TestTrue(TEXT("three quarters: snow half in"), Old == 0.f && FMath::IsNearlyEqual(New, 0.5f));
	CEData::PrecipitationAmounts(&Rainy, Snowy, 1.f, Old, New);
	TestTrue(TEXT("end: all snow"), Old == 0.f && New == 1.f);
	CEData::PrecipitationAmounts(nullptr, FWeather(), 0.5f, Old, New);
	TestTrue(TEXT("clear: none"), Old == 0.f && New == 0.f);

	// Lightning: only thunder weathers; flashes are deterministic, short and come about as often as the frequency says.
	FWeather Storm;
	Storm.Flags = FWeather::Thunder | FWeather::Rainy;
	Storm.LightningFrequency = 115; // 1.5 s x 2^2 = 6 s
	Storm.LightningColor = FColor(250, 250, 255);
	TestEqual(TEXT("no lightning without the thunder flag"), CEData::LightningInterval(Rainy), 0.f);
	const float Interval = CEData::LightningInterval(Storm);
	TestTrue(TEXT("interval from frequency"), FMath::IsNearlyEqual(Interval, 6.f, 0.01f));
	int32 Flashes = 0;
	bool bWasLit = false;
	float LitSeconds = 0.f;
	FVector3f Dir;
	for (double t = 0.0; t < 600.0; t += 0.02)
	{
		const bool bLit = CEData::LightningFlash(t, Interval, Dir) > 0.2f;
		Flashes += bLit && !bWasLit ? 1 : 0;
		LitSeconds += bLit ? 0.02f : 0.f;
		bWasLit = bLit;
	}
	FVector3f Dir2;
	TestEqual(TEXT("flashes repeat exactly"), CEData::LightningFlash(123.456, Interval, Dir), CEData::LightningFlash(123.456, Interval, Dir2));
	AddInfo(FString::Printf(TEXT("Lightning every %.1f s: %d flashes in 10 minutes, lit %.1f s"), Interval, Flashes, LitSeconds));
	TestTrue(TEXT("flash count near 600 / interval"), Flashes > 50 && Flashes < 200);
	TestTrue(TEXT("mostly dark"), LitSeconds < 60.f);
	return true;
}

#endif
