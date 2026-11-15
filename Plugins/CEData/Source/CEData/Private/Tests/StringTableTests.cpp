// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/StringTable.h"
#include "Misc/AutomationTest.h"

/** Localized string tables: plain and length-prefixed data, UTF-8 and 1252 text, bad offsets skipped. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEStringTableTest, "CommonwealthEngine.Data.StringTable",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEStringTableTest::RunTest(const FString&)
{
	auto Put = [](TArray<uint8>& B, uint32 V) { B.Append(reinterpret_cast<const uint8*>(&V), 4); };
	auto Build = [&](bool bPrefixed, const TArray<TPair<uint32, TArray<uint8>>>& Entries, uint32 BadOffsetId)
	{
		TArray<uint8> Data;
		TArray<uint32> Offsets;
		for (const auto& E : Entries)
		{
			Offsets.Add(Data.Num());
			if (bPrefixed) Put(Data, E.Value.Num() + 1);
			Data.Append(E.Value);
			Data.Add(0);
		}
		TArray<uint8> File;
		Put(File, Entries.Num() + 1);
		Put(File, Data.Num());
		for (int32 i = 0; i < Entries.Num(); ++i) { Put(File, Entries[i].Key); Put(File, Offsets[i]); }
		Put(File, BadOffsetId); Put(File, 0xFFFFFF);
		File.Append(Data);
		return File;
	};
	auto Bytes = [](const char* S) { TArray<uint8> B; while (*S) B.Add(uint8(*S++)); return B; };
	const TArray<TPair<uint32, TArray<uint8>>> Entries = {
		{ 0x98D8, Bytes("Human") },
		{ 0x983D, Bytes("Light Red") },
		{ 0x1234, Bytes("Caf\xC3\xA9") },      // UTF-8
		{ 0x5678, Bytes("Caf\xE9") },          // Windows-1252
	};
	for (const bool bPrefixed : { false, true })
	{
		TMap<uint32, FString> Table;
		FString Error;
		if (!TestTrue(TEXT("parses"), CEData::ParseStringTable(Build(bPrefixed, Entries, 0x9999), bPrefixed, Table, Error))) continue;
		TestEqual(TEXT("a name"), Table.FindRef(0x98D8), FString(TEXT("Human")));
		TestEqual(TEXT("another"), Table.FindRef(0x983D), FString(TEXT("Light Red")));
		TestEqual(TEXT("UTF-8"), Table.FindRef(0x1234), FString(TEXT("Café")));
		TestEqual(TEXT("1252"), Table.FindRef(0x5678), FString(TEXT("Café")));
		TestFalse(TEXT("an offset past the data is skipped"), Table.Contains(0x9999));
	}
	TMap<uint32, FString> Table;
	FString Error;
	TestFalse(TEXT("truncated"), CEData::ParseStringTable(TArray<uint8>{ 5, 0, 0, 0 }, false, Table, Error));
	TestEqual(TEXT("paths"), CEData::StringTablePaths(TEXT("Fallout4.esm"), TEXT("en"))[0], FString(TEXT("strings/fallout4_en.strings")));
	return true;
}

#endif
