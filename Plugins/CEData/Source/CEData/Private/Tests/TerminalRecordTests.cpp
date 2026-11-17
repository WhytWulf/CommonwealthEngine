// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/TerminalRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace TerminalRecordTests
{
	struct FBuilder
	{
		FRecordData R;
		FBuilder() { R.Type = CEData::MakeTag("TERM"); R.Plugin = FName(TEXT("Test.esm")); }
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
		FBuilder& Condition() { TArray<uint8> C; C.SetNumZeroed(32); return Field("CTDA", C); }
		const FRecordData& Done() { FString Error; R.ParseFields(Error); return R; }
	};
}
using namespace TerminalRecordTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCETerminalRecordTest, "CommonwealthEngine.Data.Records.Terminal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCETerminalRecordTest::RunTest(const FString&)
{
	// Laid out as the game's are: header, two bodies (the second conditional), then lines: a page of text, a
	// conditional submenu, and an action.
	FBuilder B;
	B.Value("EDID", uint32(0)).Value("WNAM", uint32(0x100)).Value("BSIZ", uint32(2))
		.Value("BTXT", uint32(0x101)).Value("BTXT", uint32(0x102)).Condition()
		.Value("ISIZ", uint32(3))
		.Value("ITXT", uint32(0x201)).Value("ANAM", uint8(8)).Value("ITID", uint16(1)).Value("UNAM", uint32(0x301))
		.Value("ITXT", uint32(0x202)).Value("ANAM", uint8(4)).Value("ITID", uint16(2)).Value("TNAM", uint32(0x1234)).Condition().Condition()
		.Value("ITXT", uint32(0x203)).Value("ANAM", uint8(6)).Value("ITID", uint16(7));
	const FRecordData& R = B.Done();
	FTerminalInfo T;
	TestTrue(TEXT("decodes"), CEData::DecodeTerminal(R, T));
	auto TagAt = [&](int32 Field) { return R.Fields.IsValidIndex(Field) ? R.Fields[Field].Tag : 0u; };
	TestEqual(TEXT("header field"), TagAt(T.HeaderField), CEData::MakeTag("WNAM"));
	TestEqual(TEXT("bodies"), T.Bodies.Num(), 2);
	if (T.Bodies.Num() == 2)
	{
		TestEqual(TEXT("first body unconditional"), T.Bodies[0].Conditions.Num(), 0);
		TestEqual(TEXT("second body conditional"), T.Bodies[1].Conditions.Num(), 1);
	}
	TestEqual(TEXT("lines"), T.Items.Num(), 3);
	if (T.Items.Num() == 3)
	{
		TestEqual(TEXT("text line type"), T.Items[0].Type, uint8(FTerminalInfo::EItemType::DisplayText));
		TestEqual(TEXT("text line page"), TagAt(T.Items[0].ShowField), CEData::MakeTag("UNAM"));
		TestEqual(TEXT("text line id"), int32(T.Items[0].Id), 1);
		TestEqual(TEXT("submenu type"), T.Items[1].Type, uint8(FTerminalInfo::EItemType::Submenu));
		TestEqual(TEXT("submenu target"), T.Items[1].Submenu, R.ResolveFormId(0x1234));
		TestEqual(TEXT("submenu conditions"), T.Items[1].Conditions.Num(), 2);
		TestEqual(TEXT("action id"), int32(T.Items[2].Id), 7);
		TestEqual(TEXT("action has no conditions"), T.Items[2].Conditions.Num(), 0);
	}
	return true;
}

#endif
