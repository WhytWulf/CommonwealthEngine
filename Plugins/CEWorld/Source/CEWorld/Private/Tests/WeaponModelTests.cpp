// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWeaponAssemblyTest, "CommonwealthEngine.World.WeaponAssembly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEWeaponAssemblyTest::RunTest(const FString&)
{
	// A receiver offering P-Barrel; a barrel (C-Barrel) offering P-Muzzle; a muzzle; a part that fits nowhere.
	TMap<FString, FNifMesh> Meshes;
	FNifMesh& Receiver = Meshes.Add(TEXT("receiver"));
	Receiver.ConnectParents.Add({ TEXT("P-Barrel"), FNifTransform() });
	Receiver.ConnectParents.Last().Transform.Translation = FVector3f(10, 0, 0);
	FNifMesh& Barrel = Meshes.Add(TEXT("barrel"));
	Barrel.ConnectChildren.Add(TEXT("C-Barrel"));
	Barrel.ConnectParents.Add({ TEXT("P-Muzzle"), FNifTransform() });
	Barrel.ConnectParents.Last().Transform.Translation = FVector3f(5, 0, 0);
	Meshes.Add(TEXT("muzzle")).ConnectChildren.Add(TEXT("C-Muzzle"));
	Meshes.Add(TEXT("scope")).ConnectChildren.Add(TEXT("C-Scope"));
	TArray<FCEWeaponPart> Parts;
	// Muzzle listed first: it goes on once the barrel is there.
	CEWorld::AssembleParts(TEXT("receiver"), { TEXT("muzzle"), TEXT("barrel"), TEXT("scope") },
		[&](const FString& M) -> const FNifMesh* { return Meshes.Find(M); }, Parts);
	TestEqual(TEXT("receiver, barrel, muzzle"), Parts.Num(), 3);
	const FCEWeaponPart* Muzzle = Parts.FindByPredicate([](const FCEWeaponPart& P) { return P.Model == TEXT("muzzle"); });
	TestTrue(TEXT("muzzle at the barrel's end"), Muzzle && Muzzle->Transform.Translation.Equals(FVector3f(15, 0, 0)));

	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	if (!Source.IsSet()) return true;
	FString Error;
	const TSharedPtr<FCEGameData> Data = FCEGameData::Load(Source, Error);
	if (!TestTrue(Error, Data.IsValid())) return false;
	// Each weapon of a few: its parts and where they go. Modlists may override these (and may leave stale mod lists).
	int32 Assembled = 0;
	for (const FFormKey& Weapon : { FFormKey(FName(TEXT("Fallout4.esm")), 0x004822), FFormKey(FName(TEXT("Fallout4.esm")), 0x024F55),
		FFormKey(FName(TEXT("Fallout4.esm")), 0x09983B), FFormKey(FName(TEXT("HKUSP9mm.esp")), 0x000800) })
	{
		TArray<FCEWeaponPart> Built;
		if (!CEWorld::AssembleWeapon(*Data, Weapon, Built, Error)) { AddInfo(Weapon.ToString() + TEXT(": ") + Error); continue; }
		FString Names;
		for (const FCEWeaponPart& P : Built) Names += FString::Printf(TEXT("%s @(%.1f %.1f %.1f); "), *P.Model, P.Transform.Translation.X, P.Transform.Translation.Y, P.Transform.Translation.Z);
		AddInfo(Weapon.ToString() + TEXT(": ") + Names);
		if (Built.Num() >= 3) ++Assembled;
	}
	TestTrue(TEXT("weapons assemble from parts"), Assembled >= 3);
	return true;
}

#endif
