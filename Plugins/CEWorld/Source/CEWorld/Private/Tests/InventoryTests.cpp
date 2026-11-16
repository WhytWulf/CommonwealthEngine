// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEInventoryTest, "CommonwealthEngine.World.Inventory",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEInventoryTest::RunTest(const FString&)
{
	const FFormKey Stim(FName(TEXT("Test.esm")), 1), Hat(FName(TEXT("Test.esm")), 2), Suit(FName(TEXT("Test.esm")), 3), Glasses(FName(TEXT("Test.esm")), 4);
	TArray<FCEInventoryItem> Items;
	TestEqual(TEXT("added"), CEWorld::AddToInventory(Items, Stim, 3), 3);
	TestEqual(TEXT("stacked"), CEWorld::AddToInventory(Items, Stim, 2), 5);
	TestEqual(TEXT("one entry"), Items.Num(), 1);
	TestEqual(TEXT("took what there was"), CEWorld::RemoveFromInventory(Items, Stim, 9), 5);
	TestEqual(TEXT("gone"), Items.Num(), 0);
	TestEqual(TEXT("nothing to take"), CEWorld::RemoveFromInventory(Items, Stim, 1), 0);

	// Slots: hat 0x1 (hair top), suit 0x2|0x8 (body + arms), glasses 0x1000 (eyes); a helmet over hat and eyes.
	const FFormKey Helmet(FName(TEXT("Test.esm")), 5);
	auto SlotsOf = [&](const FFormKey& K) -> uint32
	{
		if (K == Hat) return 0x1;
		if (K == Suit) return 0x2 | 0x8;
		if (K == Glasses) return 0x1000;
		if (K == Helmet) return 0x1 | 0x1000;
		return 0;
	};
	TArray<FCEFormRef> Worn;
	CEWorld::WearApparel(Worn, Hat, SlotsOf);
	CEWorld::WearApparel(Worn, Suit, SlotsOf);
	CEWorld::WearApparel(Worn, Glasses, SlotsOf);
	TestEqual(TEXT("three worn"), Worn.Num(), 3);
	const TArray<FCEFormRef> Off = CEWorld::WearApparel(Worn, Helmet, SlotsOf);
	TestEqual(TEXT("the helmet takes hat and glasses off"), Off.Num(), 2);
	TestTrue(TEXT("suit stays, helmet on"), Worn.Num() == 2 && Worn.Contains(FCEFormRef(Suit)) && Worn.Contains(FCEFormRef(Helmet)));

	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	if (!Source.IsSet()) return true;
	FString Error;
	const TSharedPtr<FCEGameData> Data = FCEGameData::Load(Source, Error);
	if (!TestTrue(Error, Data.IsValid())) return false;
	// Real items: a stimpak (aid), the 10mm (weapon), the vault underwear (apparel).
	FItemRecordInfo Info;
	TestTrue(TEXT("stimpak"), CEWorld::ReadItem(*Data, FFormKey(FName(TEXT("Fallout4.esm")), 0x023736), Info) && Info.Kind == EItemKind::Aid);
	TestTrue(TEXT("10mm"), CEWorld::ReadItem(*Data, FFormKey(FName(TEXT("Fallout4.esm")), 0x004822), Info) && Info.Kind == EItemKind::Weapon && Info.Damage > 0);
	AddInfo(FString::Printf(TEXT("10mm: damage %d, capacity %d, weight %.1f, value %d, %d keywords"), Info.Damage, Info.Capacity, Info.Weight, Info.Value, Info.Keywords.Num()));
	TestTrue(TEXT("vault underwear"), CEWorld::ReadItem(*Data, FFormKey(FName(TEXT("Fallout4.esm")), 0x1EED7), Info) && Info.Kind == EItemKind::Apparel && Info.Slots != 0);
	// A raider's starting inventory (EncRaider01Template): weapons, ammo or apparel from its lists.
	const TArray<FCEInventoryItem> Raider = CEWorld::StartingInventory(*Data, FFormKey(FName(TEXT("Fallout4.esm")), 0x03183A), 7);
	FString Names;
	for (const FCEInventoryItem& I : Raider) Names += FString::Printf(TEXT("%s x%d; "), *Data->GetDisplayName(I.Item.ToKey()), I.Count);
	AddInfo(TEXT("raider carries: ") + Names);
	return true;
}

#endif
