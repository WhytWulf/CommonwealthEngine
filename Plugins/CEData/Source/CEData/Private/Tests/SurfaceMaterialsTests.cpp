// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/HavokPhysics.h"
#include "CEData/LandRecords.h"
#include "CEData/SurfaceMaterials.h"
#include "HavokTestWriter.h"
#include "Misc/AutomationTest.h"

namespace SurfaceMaterialsTests
{
	constexpr EAutomationTestFlags SurfaceTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	FFormKey SurfaceForm(uint32 Id) { return FFormKey(FName(TEXT("Test.esm")), Id); }

	/** A small material tree like the base game's: Generic over Wood, Stone, Metal; WoodHeavy, Concrete, MetalHeavy under those. */
	FSurfaceMaterials SurfaceTable()
	{
		FSurfaceMaterials T;
		auto Add = [&T](uint32 Id, uint32 Parent, const TCHAR* EditorId, const TCHAR* Name)
		{
			FSurfaceMaterials::FMaterial M;
			M.Form = SurfaceForm(Id);
			M.Parent = Parent ? SurfaceForm(Parent) : FFormKey();
			M.EditorId = EditorId;
			M.Name = Name;
			M.HavokId = CEData::HavokMaterialId(Name);
			T.Add(M);
		};
		Add(1, 0, TEXT("Material__GenericMaster"), TEXT("Generic"));
		Add(2, 1, TEXT("Material_Wood"), TEXT("Wood"));
		Add(3, 2, TEXT("MaterialWoodHeavy"), TEXT("WoodHeavy"));
		Add(4, 1, TEXT("Material_Stone"), TEXT("Stone"));
		Add(5, 4, TEXT("MaterialStoneConcrete"), TEXT("Concrete"));
		Add(6, 1, TEXT("Material_Metal"), TEXT("Metal"));
		Add(7, 6, TEXT("MaterialMetalHeavy"), TEXT("MetalHeavy"));
		Add(8, 1, TEXT("Material_Water"), TEXT("Water"));
		return T;
	}
}

using SurfaceMaterialsTests::SurfaceForm;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESurfaceMaterialsTest, "CommonwealthEngine.Data.Records.SurfaceMaterials", SurfaceMaterialsTests::SurfaceTestFlags)
bool FCESurfaceMaterialsTest::RunTest(const FString&)
{
	// Havok material ids: nif.xml's SkyrimHavokMaterial values (the same scheme in Fallout 4's meshes), case-blind.
	TestEqual(TEXT("Wood"), CEData::HavokMaterialId(TEXT("Wood")), 500811281u);
	TestEqual(TEXT("Stone"), CEData::HavokMaterialId(TEXT("Stone")), 3741512247u);
	TestEqual(TEXT("Dirt"), CEData::HavokMaterialId(TEXT("dirt")), 3106094762u);
	TestEqual(TEXT("Snow"), CEData::HavokMaterialId(TEXT("SNOW")), 398949039u);

	const FSurfaceMaterials T = SurfaceMaterialsTests::SurfaceTable();
	TestEqual(TEXT("by Havok id"), T.FindByHavokId(500811281u), SurfaceForm(2));
	TestEqual(TEXT("by name"), T.FindByName(TEXT("water")), SurfaceForm(8));
	TestEqual(TEXT("console: shortest editor ID"), T.FindByEditorIdPart(TEXT("Metal")), SurfaceForm(6));
	TestEqual(TEXT("console: name"), T.FindByEditorIdPart(TEXT("Concrete")), SurfaceForm(5));

	// An impact set's entry: the material's own, else the nearest parent's.
	const TArray<FFormKey> Listed = { SurfaceForm(1), SurfaceForm(2), SurfaceForm(4), SurfaceForm(7) };
	TestEqual(TEXT("own entry"), T.PickListed(Listed, SurfaceForm(7)), 3);
	TestEqual(TEXT("parent's entry"), T.PickListed(Listed, SurfaceForm(3)), 1);
	TestEqual(TEXT("concrete is stone"), T.PickListed(Listed, SurfaceForm(5)), 2);
	TestEqual(TEXT("metal: the generic entry"), T.PickListed(Listed, SurfaceForm(6)), 0);
	TestEqual(TEXT("unknown: none"), T.PickListed(Listed, SurfaceForm(99)), int32(INDEX_NONE));
	TestEqual(TEXT("nothing listed fits"), T.PickListed({ SurfaceForm(2) }, SurfaceForm(5)), int32(INDEX_NONE));

	// A mesh's surface from its collision ids and path.
	const uint32 Wood = CEData::HavokMaterialId(TEXT("Wood")), Concrete = CEData::HavokMaterialId(TEXT("Concrete")),
		MetalHeavy = CEData::HavokMaterialId(TEXT("MetalHeavy")), Unknown = 0xF0167D89u;
	TestEqual(TEXT("one material"), T.ChooseForMesh({ Wood }, TEXT("meshes/architecture/thing01.nif")), SurfaceForm(2));
	TestEqual(TEXT("one material beats the path"), T.ChooseForMesh({ Wood }, TEXT("meshes/metal/metalfloor01.nif")), SurfaceForm(2));
	TestEqual(TEXT("several: the one the path names"), T.ChooseForMesh({ Concrete, Wood }, TEXT("meshes/shell/floorwood01.nif")), SurfaceForm(2));
	TestEqual(TEXT("several: a parent named (stone)"), T.ChooseForMesh({ Wood, Concrete }, TEXT("meshes/stonestep01.nif")), SurfaceForm(5));
	TestEqual(TEXT("several, none named: the shape's own"), T.ChooseForMesh({ MetalHeavy, Wood }, TEXT("meshes/catwalk01.nif")), SurfaceForm(7));
	TestEqual(TEXT("unknown ids: never a material the collision lacks"), T.ChooseForMesh({ Unknown, Concrete }, TEXT("meshes/metal/metalintfloor01.nif")), SurfaceForm(5));
	TestEqual(TEXT("unknown ids, nothing in the path"), T.ChooseForMesh({ Unknown, Concrete }, TEXT("meshes/floor01.nif")), SurfaceForm(5));
	TestEqual(TEXT("no collision materials: the path"), T.ChooseForMesh({}, TEXT("meshes/woodheavybeam01.nif")), SurfaceForm(3));
	TestTrue(TEXT("nothing known"), T.ChooseForMesh({}, TEXT("meshes/clutter/toaster.nif")).IsNull());

	// Havok data: the shape's material reaches its body; a NIF's packfile is found inside it.
	CEDataTest::FHavokWriter::FHinge Hinge;
	Hinge.ShapeMaterial = Wood;
	const TArray<uint8> Packfile = CEDataTest::FHavokWriter::Build(Hinge);
	FHavokPhysics Physics;
	FString Error;
	if (TestTrue(Error, CEData::ReadHavokPhysics(Packfile, Physics, Error)) && TestEqual(TEXT("bodies"), Physics.Bodies.Num(), 2))
	{
		TestEqual(TEXT("static body: no shape"), Physics.Bodies[0].Materials.Num(), 0);
		TestTrue(TEXT("shape material"), Physics.Bodies[1].Materials.Num() == 1 && Physics.Bodies[1].Materials[0] == Wood);
	}
	TArray<uint8> Nif;
	Nif.Append({ 'G', 'a', 'm', 'e', 'b', 'r', 'y', 'o', 0, 0, 0, 0 });
	const uint32 Size = uint32(Packfile.Num());
	Nif.Append(reinterpret_cast<const uint8*>(&Size), 4);
	Nif.Append(Packfile);
	Nif.Append({ 1, 2, 3, 4, 5, 6, 7, 8 });
	TArray<uint32> Ids;
	CEData::ReadNifSurfaceMaterials(TConstArrayView64<uint8>(Nif.GetData(), Nif.Num()), Ids);
	TestTrue(TEXT("NIF surface materials"), Ids.Num() == 1 && Ids[0] == Wood);
	Hinge.Filter = 0x800F; // layer 15, non-collidable: nothing stands on it
	const TArray<uint8> Passable = CEDataTest::FHavokWriter::Build(Hinge);
	TArray<uint8> PassableNif;
	PassableNif.AddZeroed(4);
	const uint32 PassableSize = uint32(Passable.Num());
	PassableNif.Append(reinterpret_cast<const uint8*>(&PassableSize), 4);
	PassableNif.Append(Passable);
	Ids.Reset();
	CEData::ReadNifSurfaceMaterials(TConstArrayView64<uint8>(PassableNif.GetData(), PassableNif.Num()), Ids);
	TestEqual(TEXT("passable layers left out"), Ids.Num(), 0);

	// Terrain: the land texture showing most, layers painted over the base.
	FLandData Land;
	constexpr int32 Q = FLandData::QuadrantSize;
	Land.Quadrants[0].Base = SurfaceForm(100);
	FLandData::FLayer& Layer = Land.Quadrants[0].Layers.AddDefaulted_GetRef();
	Layer.Texture = SurfaceForm(101);
	Layer.Weights.Init(0.f, Q * Q);
	for (int32 r = 0; r < Q; ++r) for (int32 c = 0; c < 4; ++c) Layer.Weights[r * Q + c] = 1.f; // the west edge painted
	Land.Quadrants[3].Base = SurfaceForm(102);
	TestEqual(TEXT("painted layer"), CEData::DominantLandTexture(Land, 100.f, 500.f), SurfaceForm(101));
	TestEqual(TEXT("base where unpainted"), CEData::DominantLandTexture(Land, 1500.f, 500.f), SurfaceForm(100));
	TestEqual(TEXT("north-east quadrant"), CEData::DominantLandTexture(Land, 3000.f, 3000.f), SurfaceForm(102));
	TestTrue(TEXT("south-east: the default ground"), CEData::DominantLandTexture(Land, 3000.f, 100.f).IsNull());
	return true;
}

#endif
