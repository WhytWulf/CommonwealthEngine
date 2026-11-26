// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace PartialFormTests
{
	struct FBuilder
	{
		FRecordData R;
		FBuilder(const char (&Type)[5], const TCHAR* Plugin, TArray<FName> Masters, uint32 Flags = 0)
		{
			R.Type = CEData::MakeTag(Type);
			R.Plugin = Plugin;
			R.Masters = MoveTemp(Masters);
			R.Flags = Flags;
		}
		FBuilder& F(const char (&Tag)[5], uint8 Value = 0)
		{
			TArray<uint8> Bytes;
			if (Value) Bytes.Add(Value);
			FRecordData::AppendField(R.Data, CEData::MakeTag(Tag), Bytes);
			return *this;
		}
		FRecordData Done() { FString E; R.ParseFields(E); return R; }
	};

	FString Describe(const FRecordData& R)
	{
		FString Out;
		for (const FRecordData::FField& F : R.Fields)
		{
			const uint32 T = F.Tag;
			Out += FString::Printf(TEXT("%c%c%c%c%s "), TCHAR(T & 0xFF), TCHAR((T >> 8) & 0xFF), TCHAR((T >> 16) & 0xFF), TCHAR(T >> 24),
				F.Size ? *FString::Printf(TEXT("=%d"), R.Data[F.Offset]) : TEXT(""));
		}
		return Out.TrimEnd();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPartialFormTest, "CommonwealthEngine.Data.PartialForms",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPartialFormTest::RunTest(const FString& Parameters)
{
	using namespace PartialFormTests;
	const FRecordData Base = FBuilder("QUST", TEXT("Fallout4.esm"), {}).F("EDID", 1).F("VMAD", 1).F("FULL", 1).F("CTDA", 1).F("NEXT").F("CTDA", 2)
		.F("INDX", 1).F("CNAM", 1).F("QOBJ", 1).F("ANAM", 1).F("ALST", 1).F("ALED").Done();

	// Scripts only: everything else stays, and the partial's plugin reads the form IDs.
	FRecordData Out;
	const FRecordData Scripts = FBuilder("QUST", TEXT("Mod.esp"), { TEXT("Fallout4.esm") }, FRecordData::FlagPartialForm).F("EDID", 1).F("VMAD", 9).F("NEXT").Done();
	TestTrue(TEXT("merges"), CEData::MergePartialRecord(Base, Scripts, Out));
	TestEqual(TEXT("scripts replaced"), Describe(Out), TEXT("EDID=1 VMAD=9 FULL=1 CTDA=1 NEXT CTDA=2 INDX=1 CNAM=1 QOBJ=1 ANAM=1 ALST=1 ALED"));
	TestEqual(TEXT("partial's plugin"), Out.Plugin, FName(TEXT("Mod.esp")));
	TestEqual(TEXT("not partial any more"), Out.Flags & FRecordData::FlagPartialForm, 0u);

	// Aliases and dialogue conditions: the alias list replaced whole, the conditions before NEXT replaced, after kept.
	const FRecordData Aliases = FBuilder("QUST", TEXT("Mod.esp"), { TEXT("Fallout4.esm") }, FRecordData::FlagPartialForm).F("EDID", 1).F("CTDA", 7).F("NEXT")
		.F("ANAM", 3).F("ALST", 1).F("ALED").F("ALST", 2).F("ALED").Done();
	TestTrue(TEXT("merges aliases"), CEData::MergePartialRecord(Base, Aliases, Out));
	TestEqual(TEXT("aliases replaced"), Describe(Out), TEXT("EDID=1 VMAD=1 FULL=1 CTDA=7 NEXT CTDA=2 INDX=1 CNAM=1 QOBJ=1 ANAM=3 ALST=1 ALED ALST=2 ALED"));

	// Nothing but the editor ID: the earlier version as it was.
	const FRecordData Empty = FBuilder("QUST", TEXT("Other.esp"), { TEXT("Something.esm") }, FRecordData::FlagPartialForm).F("EDID", 1).Done();
	TestTrue(TEXT("editor ID only"), CEData::MergePartialRecord(Base, Empty, Out));
	TestEqual(TEXT("base kept"), Out.Plugin, FName(TEXT("Fallout4.esm")));
	TestEqual(TEXT("base fields"), Out.Fields.Num(), Base.Fields.Num());

	// Masters that don't line up with the earlier version's can't be merged.
	const FRecordData Mismatch = FBuilder("QUST", TEXT("Other.esp"), { TEXT("Something.esm"), TEXT("Fallout4.esm") }, FRecordData::FlagPartialForm).F("VMAD", 9).Done();
	TestFalse(TEXT("masters differ"), CEData::MergePartialRecord(Base, Mismatch, Out));

	// Other types: field by field (a cell's lighting template).
	const FRecordData Cell = FBuilder("CELL", TEXT("Fallout4.esm"), {}).F("EDID", 1).F("DATA", 1).F("XCLL", 1).F("LTMP", 1).F("XCLW", 1).Done();
	const FRecordData Light = FBuilder("CELL", TEXT("Mod.esp"), { TEXT("Fallout4.esm") }, FRecordData::FlagPartialForm).F("DATA", 2).F("LTMP", 2).Done();
	TestTrue(TEXT("merges cell"), CEData::MergePartialRecord(Cell, Light, Out));
	TestEqual(TEXT("cell fields"), Describe(Out), TEXT("EDID=1 DATA=2 XCLL=1 LTMP=2 XCLW=1"));
	return true;
}

#endif
