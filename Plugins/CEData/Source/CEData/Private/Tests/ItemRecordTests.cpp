// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/ItemRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace ItemRecordTests
{
	struct FItemRecordBuilder
	{
		FRecordData R;
		explicit FItemRecordBuilder(const char (&Type)[5]) { R.Type = CEData::MakeTag(Type); R.Plugin = FName(TEXT("Test.esm")); }
		FItemRecordBuilder& Field(const char (&Tag)[5], TConstArrayView<uint8> Bytes)
		{
			const uint32 T = CEData::MakeTag(Tag);
			R.Data.Append(reinterpret_cast<const uint8*>(&T), 4);
			const uint16 Size = uint16(Bytes.Num());
			R.Data.Append(reinterpret_cast<const uint8*>(&Size), 2);
			R.Data.Append(Bytes.GetData(), Bytes.Num());
			return *this;
		}
		FItemRecordBuilder& Str(const char (&Tag)[5], const char* Text) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Text), FCStringAnsi::Strlen(Text) + 1)); }
		template <typename T> FItemRecordBuilder& Value(const char (&Tag)[5], const T& V) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(&V), sizeof(T))); }
		const FRecordData& Done() { FString Error; R.ParseFields(Error); return R; }
	};

	template <typename T> void Put(TArray<uint8>& B, int32 At, T V) { if (B.Num() < At + int32(sizeof(T))) B.SetNumZeroed(At + sizeof(T)); FMemory::Memcpy(B.GetData() + At, &V, sizeof(T)); }
}
using namespace ItemRecordTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEItemRecordTest, "CommonwealthEngine.Data.Records.Items",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEItemRecordTest::RunTest(const FString&)
{
	const auto Key = [](uint32 Id) { return FItemRecordBuilder("WEAP").Done().ResolveFormId(Id); };
	{
		// A pistol: DNAM with ammo, speed, flags (automatic), capacity, animation (gun), weight, value, damage.
		TArray<uint8> D;
		Put(D, 0, uint32(0x1F276));
		Put(D, 4, 1.25f);
		Put(D, 48, uint32(0x8000));
		Put(D, 52, uint16(12));
		Put(D, 54, uint8(9));
		Put(D, 59, 3.5f);
		Put(D, 63, uint32(50));
		Put(D, 67, uint16(18));
		Put(D, 120, uint8(0));
		// Default combination second: include count 1, no keywords, one include.
		TArray<uint8> First, Second;
		// Laid out as the game's are: default flag at 14, keyword count (u8) at 15, keywords, two bytes, 7-byte includes.
		Put(First, 0, uint32(0)); Put(First, 12, int16(-1)); Put(First, 14, uint8(0)); Put(First, 15, uint8(0)); Put(First, 17, uint8(0));
		Put(Second, 0, uint32(1)); Put(Second, 12, int16(-1)); Put(Second, 14, uint8(1)); Put(Second, 15, uint8(1)); Put(Second, 16, uint32(0xAAAA));
		Put(Second, 20, uint16(0)); Put(Second, 22, uint32(0x4321)); Put(Second, 26, uint8(0)); Put(Second, 28, uint8(1));
		FItemRecordInfo Item;
		TestTrue(TEXT("weapon decodes"), CEData::DecodeItem(FItemRecordBuilder("WEAP").Str("EDID", "Pistol").Str("MODL", "Weapons\\Pistol\\Pistol.nif")
			.Value("KWDA", uint32(0x92A86)).Field("DNAM", D).Field("OBTS", First).Field("OBTS", Second).Done(), Item));
		TestEqual(TEXT("kind"), int32(Item.Kind), int32(EItemKind::Weapon));
		TestEqual(TEXT("model"), Item.Model, FString(TEXT("meshes/weapons/pistol/pistol.nif")));
		TestTrue(TEXT("ammo"), Item.Ammo == Key(0x1F276));
		TestEqual(TEXT("speed"), Item.Speed, 1.25f);
		TestTrue(TEXT("automatic"), Item.IsAutomatic());
		TestEqual(TEXT("capacity"), Item.Capacity, 12);
		TestEqual(TEXT("animation"), int32(Item.Animation), int32(EWeaponAnimation::Gun));
		TestEqual(TEXT("weight"), Item.Weight, 3.5f);
		TestEqual(TEXT("value"), Item.Value, 50);
		TestEqual(TEXT("damage"), Item.Damage, 18);
		TestTrue(TEXT("keyword"), Item.Keywords.Num() == 1 && Item.Keywords[0] == Key(0x92A86));
		TestTrue(TEXT("default mods from the default combination"), Item.DefaultMods.Num() == 1 && Item.DefaultMods[0] == Key(0x4321));
	}
	{
		TArray<uint8> Data, F;
		Put(Data, 0, int32(20)); Put(Data, 4, 2.f); Put(Data, 8, uint32(100));
		Put(F, 0, uint16(8));
		FItemRecordInfo Item;
		TestTrue(TEXT("apparel decodes"), CEData::DecodeItem(FItemRecordBuilder("ARMO").Str("MOD2", "Armor\\Hat.nif").Value("BOD2", uint32(0x1)).Field("DATA", Data).Field("FNAM", F).Done(), Item));
		TestEqual(TEXT("apparel"), int32(Item.Kind), int32(EItemKind::Apparel));
		TestEqual(TEXT("slots"), Item.Slots, uint32(1));
		TestEqual(TEXT("rating"), Item.ArmorRating, 8);
		TestEqual(TEXT("world model"), Item.Model, FString(TEXT("meshes/armor/hat.nif")));
	}
	{
		TArray<uint8> Data, Components;
		Put(Data, 0, int32(5)); Put(Data, 4, 0.5f);
		Put(Components, 0, uint32(0x106D99)); Put(Components, 4, uint32(2));
		FItemRecordInfo Junk, Misc;
		CEData::DecodeItem(FItemRecordBuilder("MISC").Field("DATA", Data).Field("CVPA", Components).Done(), Junk);
		CEData::DecodeItem(FItemRecordBuilder("MISC").Field("DATA", Data).Done(), Misc);
		TestEqual(TEXT("components: junk"), int32(Junk.Kind), int32(EItemKind::Junk));
		TestEqual(TEXT("no components: misc"), int32(Misc.Kind), int32(EItemKind::Misc));
		TestEqual(TEXT("misc weight"), Misc.Weight, 0.5f);
	}
	{
		TArray<uint8> A, B;
		Put(A, 0, uint32(0x1234)); Put(A, 4, int32(3));
		Put(B, 0, uint32(0x5678)); Put(B, 4, int32(1));
		TArray<FInventoryEntry> Items;
		CEData::DecodeInventory(FItemRecordBuilder("NPC_").Value("COCT", uint32(2)).Field("CNTO", A).Field("CNTO", B).Done(), Items);
		TestTrue(TEXT("inventory"), Items.Num() == 2 && Items[0].Item == Key(0x1234) && Items[0].Count == 3 && Items[1].Count == 1);
	}
	TestFalse(TEXT("not an item"), CEData::IsItemType(CEData::MakeTag("NPC_")));
	return true;
}

#endif
