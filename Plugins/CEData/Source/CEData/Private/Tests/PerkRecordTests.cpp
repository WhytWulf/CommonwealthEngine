// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/PerkRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace PerkRecordTests
{
	struct FBuilder
	{
		FRecordData R;
		FBuilder() { R.Type = CEData::MakeTag("PERK"); R.Plugin = FName(TEXT("Test.esm")); }
		FBuilder& Field(const char (&Tag)[5], TConstArrayView<uint8> Bytes)
		{
			const uint32 T = CEData::MakeTag(Tag);
			R.Data.Append(reinterpret_cast<const uint8*>(&T), 4);
			const uint16 Size = uint16(Bytes.Num());
			R.Data.Append(reinterpret_cast<const uint8*>(&Size), 2);
			R.Data.Append(Bytes.GetData(), Bytes.Num());
			return *this;
		}
		template <typename T> FBuilder& Value(const char (&Tag)[5], const T& V) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(&V), sizeof(T))); }
		/** GetBaseValue(Param) >= Value (function 277), or HasPerk(Param) == 0 (448). */
		FBuilder& Condition(uint16 Function, uint32 Param, float Against, uint8 CompareFlags)
		{
			TArray<uint8> C;
			C.SetNumZeroed(32);
			C[0] = CompareFlags;
			FMemory::Memcpy(C.GetData() + 4, &Against, 4);
			FMemory::Memcpy(C.GetData() + 8, &Function, 2);
			FMemory::Memcpy(C.GetData() + 12, &Param, 4);
			return Field("CTDA", C);
		}
		FBuilder& Bytes(const char (&Tag)[5], std::initializer_list<uint8> B) { TArray<uint8> A(B); return Field(Tag, A); }
		const FRecordData& Done() { FString Error; R.ParseFields(Error); return R; }
	};
}
using namespace PerkRecordTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPerkRecordTest, "CommonwealthEngine.Data.Records.Perk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEPerkRecordTest::RunTest(const FString&)
{
	// Laid out as the game's Locksmith01: Perception >= 4, level 0 of 4 ranks, next rank; a gate entry point that holds
	// while the owner lacks the next rank, and a second one with two condition tabs.
	FBuilder B;
	B.Bytes("EDID", { 'L', 'o', 'c', 'k', 0 }).Value("FULL", uint32(0x10)).Value("DESC", uint32(0x11))
		.Condition(277, 0x2C3, 4.f, 0x60)
		.Bytes("DATA", { 0, 7, 4, 1, 0 }).Value("SNAM", uint32(0x99)).Value("NNAM", uint32(0x1234))
		.Bytes("PRKE", { 2, 0, 0 }).Bytes("DATA", { 62, 1, 1 }).Bytes("PRKC", { 0 }).Condition(448, 0x1234, 0.f, 0x00)
		.Bytes("EPFT", { 1 }).Value("EPFB", uint16(0)).Value("EPFD", 2.f).Field("PRKF", {})
		.Bytes("PRKE", { 2, 0, 1 }).Bytes("DATA", { 59, 2, 2 }).Bytes("PRKC", { 1 }).Condition(14, 0x2C2, 1.f, 0x60).Condition(14, 0x2C4, 1.f, 0x60)
		.Bytes("EPFT", { 1 }).Value("EPFD", 0.25f).Field("PRKF", {})
		.Bytes("PRKE", { 1, 0, 0 }).Value("DATA", uint32(0x77)).Field("PRKF", {});
	FPerkRecord P;
	TestTrue(TEXT("decodes"), CEData::DecodePerk(B.Done(), P));
	TestEqual(TEXT("editor id"), P.EditorId, FString(TEXT("Lock")));
	TestEqual(TEXT("level"), int32(P.Level), 7);
	TestEqual(TEXT("ranks"), int32(P.NumRanks), 4);
	TestTrue(TEXT("playable"), P.bPlayable);
	TestFalse(TEXT("not hidden"), P.bHidden);
	TestEqual(TEXT("next rank"), P.Next, B.R.ResolveFormId(0x1234));
	TestEqual(TEXT("requirements"), P.Conditions.Num(), 1);
	if (P.Conditions.Num() == 1)
	{
		TestEqual(TEXT("requirement function"), int32(P.Conditions[0].Function), 277);
		TestEqual(TEXT("requirement value"), P.Conditions[0].Value, 4.f);
	}
	TestEqual(TEXT("effects"), P.Effects.Num(), 3);
	if (P.Effects.Num() == 3)
	{
		const FPerkRecord::FEffect& Gate = P.Effects[0];
		TestEqual(TEXT("gate entry point"), int32(Gate.EntryPoint), 62);
		TestEqual(TEXT("gate function"), int32(Gate.Function), 1);
		TestEqual(TEXT("gate value"), Gate.Value, 2.f);
		TestEqual(TEXT("gate tabs"), Gate.Tabs.Num(), 1);
		if (Gate.Tabs.Num() == 1) TestEqual(TEXT("gate owner conditions"), Gate.Tabs[0].Num(), 1);
		const FPerkRecord::FEffect& Sweet = P.Effects[1];
		TestEqual(TEXT("second priority"), int32(Sweet.Priority), 1);
		TestEqual(TEXT("second value"), Sweet.Value, 0.25f);
		TestEqual(TEXT("second tabs"), Sweet.Tabs.Num(), 2);
		if (Sweet.Tabs.Num() == 2)
		{
			TestEqual(TEXT("tab 0 empty"), Sweet.Tabs[0].Num(), 0);
			TestEqual(TEXT("tab 1 conditions"), Sweet.Tabs[1].Num(), 2);
		}
		TestEqual(TEXT("ability"), int32(P.Effects[2].Type), 1);
		TestEqual(TEXT("ability spell"), P.Effects[2].Form, B.R.ResolveFormId(0x77));
	}
	return true;
}

#endif
