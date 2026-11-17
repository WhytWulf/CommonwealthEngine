// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/CombatRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace CombatRecordTests
{
	struct FCombatBuilder
	{
		FRecordData R;
		explicit FCombatBuilder(const char (&Type)[5]) { R.Type = CEData::MakeTag(Type); R.Plugin = FName(TEXT("Test.esm")); }
		FCombatBuilder& Field(const char (&Tag)[5], TConstArrayView<uint8> Bytes)
		{
			const uint32 T = CEData::MakeTag(Tag);
			R.Data.Append(reinterpret_cast<const uint8*>(&T), 4);
			const uint16 Size = uint16(Bytes.Num());
			R.Data.Append(reinterpret_cast<const uint8*>(&Size), 2);
			R.Data.Append(Bytes.GetData(), Bytes.Num());
			return *this;
		}
		/** Bytes written as the dumprecord command prints them ("00044B03 0001013E ..."). */
		FCombatBuilder& Hex(const char (&Tag)[5], const TCHAR* Text)
		{
			TArray<uint8> Bytes;
			FString Digits(Text);
			Digits.ReplaceInline(TEXT(" "), TEXT(""));
			for (int32 i = 0; i + 1 < Digits.Len(); i += 2) Bytes.Add(uint8(FParse::HexNumber(*Digits.Mid(i, 2))));
			return Field(Tag, Bytes);
		}
		FCombatBuilder& Str(const char (&Tag)[5], const char* Text) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Text), FCStringAnsi::Strlen(Text) + 1)); }
		const FRecordData& Done() { FString Error; R.ParseFields(Error); return R; }
	};
}
using CombatRecordTests::FCombatBuilder;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCECombatRecordTest, "CommonwealthEngine.Data.Records.Combat",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCECombatRecordTest::RunTest(const FString&)
{
	const auto Form = [](uint32 Id) { return FCombatBuilder("NPC_").Done().ResolveFormId(Id); };
	{
		// Fallout4.esm's EncRadRoach, field for field: unaggressive, but attacks within its aggro radius.
		FNpcCombatInfo Npc;
		TestTrue(TEXT("npc decodes"), CEData::DecodeNpcCombat(FCombatBuilder("NPC_").Str("EDID", "EncRadRoach")
			.Hex("ACBS", TEXT("18000000 03000100 00000000 23000000 00000000"))
			.Hex("SNAM", TEXT("70860200 00")).Hex("SNAM", TEXT("312B0200 00")).Hex("SNAM", TEXT("E1DC0E00 00"))
			.Hex("RNAM", TEXT("6C710400")).Hex("ATKR", TEXT("6C710400"))
			.Hex("PRPS", TEXT("DA020000 0000C842 D5020000 00004842 C4020000 00000041"))
			.Hex("AIDT", TEXT("00044B03 0001013E 1A040000 71030000 31010000 00000000"))
			.Hex("DNAM", TEXT("03006400 00000100")).Done(), Npc));
		TestEqual(TEXT("unaggressive"), int32(Npc.Aggression), 0);
		TestEqual(TEXT("confidence"), int32(Npc.Confidence), 4);
		TestEqual(TEXT("helps allies"), int32(Npc.Assistance), 1);
		TestTrue(TEXT("aggro radius behaviour"), Npc.bAggroRadius);
		TestEqual(TEXT("warn radius"), Npc.WarnRadius, 1050u);
		TestEqual(TEXT("warn / attack radius"), Npc.WarnAttackRadius, 881u);
		TestEqual(TEXT("attack radius"), Npc.AttackRadius, 305u);
		TestEqual(TEXT("level"), int32(Npc.Level), 1);
		TestEqual(TEXT("calculated health"), int32(Npc.CalculatedHealth), 3);
		TestEqual(TEXT("three factions"), Npc.Factions.Num(), 3);
		TestTrue(TEXT("radroach faction"), Npc.Factions.Num() == 3 && Npc.Factions[2].Key == Form(0x0EDCE1));
		TestEqual(TEXT("endurance"), CEData::FindValue(Npc.Values, Form(0x2C4), -1.f), 8.f);
		TestTrue(TEXT("attack race"), Npc.AttackRace == Form(0x04716C) && Npc.Race == Form(0x04716C));
	}
	{
		// LvlRadRoachAggro512's AI data: attacks anyone within 512 units.
		FNpcCombatInfo Npc;
		CEData::DecodeNpcCombat(FCombatBuilder("NPC_").Hex("AIDT", TEXT("00044B03 00010147 00000000 00000000 00020000 00DEFAC5")).Done(), Npc);
		TestTrue(TEXT("aggro 512"), Npc.bAggroRadius && Npc.AttackRadius == 512u && Npc.WarnRadius == 0u);
	}
	{
		// RadRoachRace: two of its attacks, its bite and its health.
		FRaceCombatInfo Race;
		TestTrue(TEXT("race decodes"), CEData::DecodeRaceCombat(FCombatBuilder("RACE").Str("EDID", "RadRoachRace")
			.Hex("PRPS", TEXT("D5020000 00004842 D4020000 00004040"))
			.Hex("ATKD", TEXT("0000803E 0000803E 00000000 00000000 00000000 00000C42 00000000 00000000 00000000 0000803F 00000000")).Str("ATKE", "meleeStart_2")
			.Hex("ATKD", TEXT("CDCCCC3D CDCC4C3E 00000000 00000000 00000000 00000C42 00000000 00000000 00000000 0000803F 00000000")).Str("ATKE", "meleeStart_1")
			.Hex("UNWP", TEXT("342C0C00")).Done(), Race));
		TestEqual(TEXT("two attacks"), Race.Attacks.Num(), 2);
		if (Race.Attacks.Num() == 2)
		{
			TestEqual(TEXT("event"), Race.Attacks[0].Event, FString(TEXT("meleeStart_2")));
			TestEqual(TEXT("damage mult"), Race.Attacks[0].DamageMult, 0.25f);
			TestEqual(TEXT("chance"), Race.Attacks[1].Chance, 0.2f, 0.0001f);
			TestEqual(TEXT("strike angle"), Race.Attacks[1].StrikeAngle, 35.f);
			TestEqual(TEXT("recovery"), Race.Attacks[1].RecoveryTime, 1.f);
		}
		TestTrue(TEXT("bite"), Race.UnarmedWeapon == Form(0x0C2C34));
		TestEqual(TEXT("health"), CEData::FindValue(Race.Values, Form(0x2D4), -1.f), 3.f);
	}
	{
		// RadroachFaction: friends with one faction, allies with itself.
		FFactionInfo Faction;
		TestTrue(TEXT("faction decodes"), CEData::DecodeFaction(FCombatBuilder("FACT").Str("EDID", "RadroachFaction")
			.Hex("XNAM", TEXT("605F1E00 00000000 03000000")).Hex("XNAM", TEXT("E1DC0E00 00000000 02000000")).Done(), Faction));
		TestTrue(TEXT("friend"), Faction.ReactionTo(Form(0x1E5F60)) == EFactionReaction::Friend);
		TestTrue(TEXT("ally"), Faction.ReactionTo(Form(0x0EDCE1)) == EFactionReaction::Ally);
		TestTrue(TEXT("neutral otherwise"), Faction.ReactionTo(Form(0x01C21C)) == EFactionReaction::Neutral);
	}
	return true;
}

#endif
