// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEWorld/CEDamage.h"
#include "CEData/ItemRecords.h"
#include "CEData/CombatRecords.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDamageTest, "CommonwealthEngine.World.Damage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCEDamageTest::RunTest(const FString&)
{
	const CEWorld::FCEResistCurve Game; // the base game's settings
	// No armour: all of it.
	TestEqual(TEXT("unarmoured"), CEWorld::ResistedDamage(20.f, 0.f, Game), 20.f);
	// Resistance equal to damage: about half gets through ((0.15)^0.365 = 0.50).
	TestTrue(TEXT("equal: half"), FMath::IsNearlyEqual(CEWorld::ResistedDamage(100.f, 100.f, Game), 50.1f, 0.5f));
	// A pipe gun's 9 against a raider's 12 DR: (9*0.15/12)^0.365 = 0.45.
	TestTrue(TEXT("pipe gun vs leather"), FMath::IsNearlyEqual(CEWorld::ResistedDamage(9.f, 12.f, Game), 9.f * 0.450f, 0.05f));
	// Weak armour still takes the least reduction (5%), heavy armour never more than 99%.
	TestEqual(TEXT("min reduction"), CEWorld::ResistedDamage(100.f, 1.f, Game), 95.f);
	TestTrue(TEXT("max reduction"), FMath::IsNearlyEqual(CEWorld::ResistedDamage(1.f, 1e9f, Game), 0.01f, 1e-4f));
	// A mod's settings change the curve (no factor: armour does nothing).
	CEWorld::FCEResistCurve Off = Game;
	Off.Factor = 0.f;
	TestEqual(TEXT("factor 0"), CEWorld::ResistedDamage(30.f, 500.f, Off), 30.f);

	// Mods' damage types: set, add, remove.
	TArray<TPair<FFormKey, int32>> Types;
	const FFormKey Energy(FName(TEXT("Fallout4.esm")), 0x060A81), Fire(FName(TEXT("Fallout4.esm")), 0x060A82);
	CEData::ChangeDamageType(Types, Energy, 10, 2);
	CEData::ChangeDamageType(Types, Energy, 5, 2);
	CEData::ChangeDamageType(Types, Fire, 7, 0);
	TestTrue(TEXT("added up"), Types.Num() == 2 && Types[0].Value == 15 && Types[1].Value == 7);
	CEData::ChangeDamageType(Types, Fire, 3, 0);
	TestEqual(TEXT("set"), Types[1].Value, 3);
	CEData::ChangeDamageType(Types, Energy, 0, 1);
	TestTrue(TEXT("removed"), Types.Num() == 1 && Types[0].Key == Fire);

	// A weapon's damage by type: physical first, its typed ones after.
	FItemRecordInfo Laser;
	Laser.Damage = 0;
	Laser.DamageTypes.Emplace(Energy, 18);
	const TArray<TPair<FFormKey, float>> ByType = CEWorld::WeaponDamageByType(Laser);
	TestTrue(TEXT("laser is all energy"), ByType.Num() == 1 && ByType[0].Key == Energy && ByType[0].Value == 18.f);
	FItemRecordInfo Pipe;
	Pipe.Damage = 9;
	TestTrue(TEXT("pipe gun physical"), CEWorld::WeaponDamageByType(Pipe).Num() == 1 && CEWorld::WeaponDamageByType(Pipe)[0].Key == CEWorld::PhysicalDamageType());

	// Difficulty defaults (only survival's are in the ESM).
	TestEqual(TEXT("normal"), CEWorld::DefaultDifficultyMult(2, true), 1.f);
	TestEqual(TEXT("very hard to player"), CEWorld::DefaultDifficultyMult(4, false), 2.f);
	TestEqual(TEXT("suffix"), FString(CEWorld::DifficultySuffix(3)), FString(TEXT("H")));

	// What equipment gives: values summed (two mods' ArmorPenetration), resistances by type (null: physical).
	CEWorld::FCEEquipmentEffects Gear;
	const FFormKey Penetration(FName(TEXT("Fallout4.esm")), 0x097341);
	Gear.Values.Emplace(Penetration, 30.f);
	Gear.Values.Emplace(Penetration, 10.f);
	Gear.Resistances.Emplace(CEWorld::PhysicalDamageType(), 12.f);
	Gear.Resistances.Emplace(Energy, 5.f);
	Gear.Resistances.Emplace(CEWorld::PhysicalDamageType(), 3.f);
	TestEqual(TEXT("values add"), Gear.ValueOf(Penetration), 40.f);
	TestEqual(TEXT("physical (null type)"), Gear.ResistanceTo(FFormKey()), 15.f);
	TestEqual(TEXT("energy"), Gear.ResistanceTo(Energy), 5.f);
	TestEqual(TEXT("none of fire"), Gear.ResistanceTo(Fire), 0.f);

	// Body parts a hit lands on: limbs and the head, not the eye (look-at), camera, root or weapon.
	FBodyPartInfo Part;
	Part.PartType = 1; TestTrue(TEXT("head"), Part.IsTarget());
	Part.PartType = 10; TestTrue(TEXT("leg"), Part.IsTarget());
	Part.PartType = 0; TestTrue(TEXT("torso"), Part.IsTarget());
	Part.PartType = 2; TestFalse(TEXT("eye"), Part.IsTarget());
	Part.PartType = 21; TestFalse(TEXT("camera"), Part.IsTarget());
	Part.PartType = 17; TestFalse(TEXT("weapon"), Part.IsTarget());
	return true;
}

#endif
