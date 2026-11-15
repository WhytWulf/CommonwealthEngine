// SPDX-License-Identifier: MIT
#include "CEData/StringTable.h"

namespace
{
	/** Text as stored: UTF-8 where it is valid UTF-8, else Windows-1252 (older and hand-made tables). */
	FString DecodeText(const uint8* Bytes, int32 Length)
	{
		bool bAscii = true;
		for (int32 i = 0; i < Length && bAscii; ++i) bAscii = Bytes[i] < 0x80;
		if (bAscii) return FString(Length, reinterpret_cast<const ANSICHAR*>(Bytes));
		// Valid UTF-8?
		int32 i = 0;
		bool bUtf8 = true;
		while (i < Length && bUtf8)
		{
			const uint8 C = Bytes[i];
			const int32 Extra = C < 0x80 ? 0 : (C & 0xE0) == 0xC0 ? 1 : (C & 0xF0) == 0xE0 ? 2 : (C & 0xF8) == 0xF0 ? 3 : -1;
			if (Extra < 0 || i + Extra >= Length + (Extra == 0 ? 1 : 0)) { bUtf8 = false; break; }
			for (int32 k = 1; k <= Extra; ++k) bUtf8 &= (Bytes[i + k] & 0xC0) == 0x80;
			i += 1 + Extra;
		}
		if (bUtf8)
		{
			const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Bytes), Length);
			return FString(Converted.Length(), Converted.Get());
		}
		FString Out;
		Out.Reserve(Length);
		for (int32 k = 0; k < Length; ++k) Out.AppendChar(TCHAR(Bytes[k])); // Latin-1 covers 1252's letters well enough
		return Out;
	}
}

bool CEData::ParseStringTable(TConstArrayView<uint8> File, bool bLengthPrefixed, TMap<uint32, FString>& Out, FString& OutError)
{
	if (File.Num() < 8) { OutError = TEXT("too short"); return false; }
	uint32 Count = 0, DataSize = 0;
	FMemory::Memcpy(&Count, File.GetData(), 4);
	FMemory::Memcpy(&DataSize, File.GetData() + 4, 4);
	const int64 DataStart = 8 + int64(Count) * 8;
	if (DataStart + DataSize > File.Num()) { OutError = TEXT("directory or data past the end"); return false; }
	const uint8* Data = File.GetData() + DataStart;
	Out.Reserve(Out.Num() + int32(Count));
	for (uint32 i = 0; i < Count; ++i)
	{
		uint32 Id = 0, Offset = 0;
		FMemory::Memcpy(&Id, File.GetData() + 8 + i * 8, 4);
		FMemory::Memcpy(&Offset, File.GetData() + 12 + i * 8, 4);
		if (Offset >= DataSize) continue;
		int64 At = Offset;
		int64 Length = 0;
		if (bLengthPrefixed)
		{
			if (At + 4 > DataSize) continue;
			uint32 L = 0;
			FMemory::Memcpy(&L, Data + At, 4);
			At += 4;
			Length = FMath::Min<int64>(L, DataSize - At);
			if (Length > 0 && Data[At + Length - 1] == 0) --Length; // the length counts the terminator
		}
		else
		{
			while (At + Length < DataSize && Data[At + Length]) ++Length;
		}
		Out.Add(Id, DecodeText(Data + At, int32(Length)));
	}
	return true;
}

TArray<FString> CEData::StringTablePaths(const FString& Plugin, const FString& Language)
{
	const FString Base = FString::Printf(TEXT("strings/%s_%s"), *FPaths::GetBaseFilename(Plugin).ToLower(), *Language.ToLower());
	return { Base + TEXT(".strings"), Base + TEXT(".dlstrings"), Base + TEXT(".ilstrings") };
}
