// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/SurfaceMaterials.h"
#include "CEWorld/CEGameData.h"
#include "Misc/AutomationTest.h"

namespace FootstepSurfaceTests
{
	/** A footstep's impact set (FSTP DATA -> IPDS PNAM: material, impact; the impact's SNAM sound), in order. */
	void ReadStepImpacts(const FFormDatabase& Db, const FFormKey& Step, TArray<FFormKey>& OutMaterials, TArray<FFormKey>& OutSounds)
	{
		FRecordData S, Impacts;
		FString Error;
		if (!Db.Read(Step, S, Error) || !Db.Read(S.GetFormKey(CEData::MakeTag("DATA")), Impacts, Error)) return;
		for (int32 p = 0, n = Impacts.Count(CEData::MakeTag("PNAM")); p < n; ++p)
		{
			const TConstArrayView<uint8> Pair = Impacts.Get(CEData::MakeTag("PNAM"), p);
			if (Pair.Num() < 8) continue;
			uint32 MatId = 0, ImpactId = 0;
			FMemory::Memcpy(&MatId, Pair.GetData(), 4);
			FMemory::Memcpy(&ImpactId, Pair.GetData() + 4, 4);
			FRecordData Impact;
			if (!Db.Read(Impacts.ResolveFormId(ImpactId), Impact, Error)) continue;
			const FFormKey Sound = Impact.GetFormKey(CEData::MakeTag("SNAM"));
			if (Sound.IsNull()) continue;
			OutMaterials.Add(Impacts.ResolveFormId(MatId));
			OutSounds.Add(Sound);
		}
	}

	FString FootstepEditorId(const FFormDatabase& Db, const FFormKey& Form)
	{
		FRecordData R;
		FString Error;
		return Db.Read(Form, R, Error) ? R.GetString(CEData::MakeTag("EDID")) : FString(TEXT("?"));
	}
}

/**
 * Real data: meshes' collision materials and land textures' materials pick the right entries of a footstep set
 * (vanilla Fallout4.esm: the walking set people's clothes use). Logs the surface -> sound table, with what the old
 * guess (inside: concrete or metal, outside: dirt, whatever the floor) played.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEFootstepSurfacesRealTest, "CommonwealthEngine.World.FootstepSurfacesReal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEFootstepSurfacesRealTest::RunTest(const FString&)
{
	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	if (!Source.IsSet())
	{
		AddInfo(TEXT("No game data configured - skipped"));
		return true;
	}
	FString Error;
	const TSharedPtr<FCEGameData> Data = FCEGameData::Load(Source, Error);
	if (!TestTrue(Error, Data.IsValid())) return false;
	const FFormDatabase& Db = Data->GetDatabase();
	FSurfaceMaterials Materials;
	Materials.Build(Db);
	AddInfo(FString::Printf(TEXT("%d materials"), Materials.Num()));
	TestTrue(TEXT("materials"), Materials.Num() > 100);
	auto EditorIdOf = [&](const FFormKey& M) { const FSurfaceMaterials::FMaterial* F = Materials.Find(M); return F ? F->EditorId : FString(TEXT("none")); };

	// Meshes: their collision's materials.
	struct FMeshCase { const TCHAR* Path; const TCHAR* Want; };
	const FMeshCase Meshes[] = {
		{ TEXT("meshes/architecture/buildings/shell/bldgshellfloorwood01.nif"), TEXT("Material_Wood") },
		{ TEXT("meshes/architecture/buildings/shell/bldgshellfloorconcrete01.nif"), TEXT("MaterialStoneConcrete") },
		// A metal building's floor: concrete and carpet triangles (its shape's own id names no material).
		{ TEXT("meshes/architecture/buildings/metal/metalintfloor1x1mid01.nif"), TEXT("MaterialStoneConcrete") },
		{ TEXT("meshes/architecture/buildings/metal/metalbasea1x1garage01.nif"), TEXT("Material_Metal") },
		{ TEXT("meshes/interiors/vault/catwalk/vltcatwalkbridgefront01.nif"), TEXT("MaterialMetalHeavy") },
		{ TEXT("meshes/furniture/industrial/industrialmetalchair01.nif"), TEXT("MaterialMetalLight") },
	};
	TMap<FString, FFormKey> Surfaces;
	for (const FMeshCase& C : Meshes)
	{
		TArray64<uint8> Bytes;
		if (!TestTrue(FString::Printf(TEXT("read %s"), C.Path), Data->GetVfs().ReadFile(C.Path, Bytes, Error))) continue;
		TArray<uint32> Ids;
		CEData::ReadNifSurfaceMaterials(Bytes, Ids);
		const FFormKey Chosen = Materials.ChooseForMesh(Ids, C.Path);
		FString List;
		for (const uint32 Id : Ids) List += FString::Printf(TEXT(" %s"), *EditorIdOf(Materials.FindByHavokId(Id)));
		AddInfo(FString::Printf(TEXT("%s: [%s ] -> %s"), C.Path, *List, *EditorIdOf(Chosen)));
		TestEqual(C.Path, EditorIdOf(Chosen), FString(C.Want));
		Surfaces.Add(C.Want, Chosen);
	}
	// Land textures name theirs.
	const FFormKey Gravelly = Db.FindByEditorId(CEData::MakeTag("LTEX"), TEXT("LDebrisGround01Wood01"));
	if (!Gravelly.IsNull()) TestEqual(TEXT("land texture material"), EditorIdOf(CEData::ReadLandTextureMaterial(Db, Gravelly)), FString(TEXT("MaterialDirtGravel")));
	for (const TCHAR* Name : { TEXT("Dirt"), TEXT("Grass"), TEXT("Snow"), TEXT("Water"), TEXT("Carpet"), TEXT("Gravel") })
	{
		const FFormKey M = Materials.FindByName(Name);
		TestFalse(FString::Printf(TEXT("material named %s"), Name), M.IsNull());
		Surfaces.Add(EditorIdOf(M), M);
	}

	// The walking set clothes use (ARMA SNDD): its first walking footstep (FootLeft).
	const FFormKey Set = Db.FindByEditorId(CEData::MakeTag("FSTS"), TEXT("DefaultFootstepSetXXX"));
	FRecordData R;
	if (!TestTrue(TEXT("default footstep set"), !Set.IsNull() && Db.Read(Set, R, Error))) return false;
	// XCNT counts walking first; DATA lists swimming, sneaking, sprinting, running, then walking.
	uint32 Counts[5] = {};
	const TConstArrayView<uint8> X = R.Get(CEData::MakeTag("XCNT"));
	for (int32 i = 0; i < 5 && (i + 1) * 4 <= X.Num(); ++i) FMemory::Memcpy(&Counts[i], X.GetData() + i * 4, 4);
	const uint32 WalkAt = Counts[4] + Counts[3] + Counts[2] + Counts[1];
	const TConstArrayView<uint8> D = R.Get(CEData::MakeTag("DATA"));
	TArray<FFormKey> StepMaterials, StepSounds;
	FFormKey Step;
	for (uint32 k = 0; k < Counts[0] && Step.IsNull(); ++k)
	{
		uint32 Id = 0;
		if (int32((WalkAt + k + 1) * 4) > D.Num()) break;
		FMemory::Memcpy(&Id, D.GetData() + (WalkAt + k) * 4, 4);
		FRecordData S;
		if (Db.Read(R.ResolveFormId(Id), S, Error) && S.GetString(CEData::MakeTag("ANAM")) == TEXT("FootLeft")) Step = R.ResolveFormId(Id);
	}
	if (!TestFalse(TEXT("walking FootLeft step"), Step.IsNull())) return false;
	FootstepSurfaceTests::ReadStepImpacts(Db, Step, StepMaterials, StepSounds);
	TestTrue(TEXT("impacts"), StepSounds.Num() > 5);
	// The old guess: the first entry whose editor ID has one of these in it, whatever was stood on.
	auto OldGuess = [&](bool bInside)
	{
		const TArray<FString> Prefer = bInside ? TArray<FString>{ TEXT("Concrete"), TEXT("Metal"), TEXT("Tile"), TEXT("Wood") } : TArray<FString>{ TEXT("Dirt"), TEXT("Grass"), TEXT("Gravel"), TEXT("Concrete") };
		for (const FString& P : Prefer)
			for (int32 i = 0; i < StepMaterials.Num(); ++i)
				if (EditorIdOf(StepMaterials[i]).Contains(P)) return i;
		return 0;
	};
	AddInfo(FString::Printf(TEXT("step %s: old guess inside %s, outside %s"), *FootstepSurfaceTests::FootstepEditorId(Db, Step),
		*FootstepSurfaceTests::FootstepEditorId(Db, StepSounds[OldGuess(true)]), *FootstepSurfaceTests::FootstepEditorId(Db, StepSounds[OldGuess(false)])));
	TSet<FFormKey> Distinct;
	for (const TPair<FString, FFormKey>& S : Surfaces)
	{
		const int32 Listed = Materials.PickListed(StepMaterials, S.Value);
		AddInfo(FString::Printf(TEXT("  %s -> entry %s -> %s"), *S.Key, Listed != INDEX_NONE ? *EditorIdOf(StepMaterials[Listed]) : TEXT("(none: first)"),
			*FootstepSurfaceTests::FootstepEditorId(Db, StepSounds[Listed != INDEX_NONE ? Listed : 0])));
		TestTrue(FString::Printf(TEXT("%s has an entry"), *S.Key), Listed != INDEX_NONE);
		if (Listed != INDEX_NONE) Distinct.Add(StepSounds[Listed]);
	}
	TestTrue(TEXT("wood, concrete, metal, dirt, snow, water... sound different"), Distinct.Num() >= 6);
	return true;
}

#endif
