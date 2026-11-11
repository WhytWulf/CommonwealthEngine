// SPDX-License-Identifier: MIT
// Test helper: writes minimal plugins (TES4 header + optional records).
#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/FileHelper.h"

namespace CEDataTest
{
	struct FTestRecord
	{
		const char* Type = "MISC";
		uint32 FormId = 0;
		uint32 Flags = 0;
		int32 DataSize = 8;
	};

	struct FTestPlugin
	{
		FString FileName;
		TArray<FString> Masters;
		uint32 Flags = 0;              // 0x1 master, 0x200 light
		FString Author = TEXT("Tester");
		TArray<FTestRecord> Records;  // all written inside one top-level group
	};

	class FPluginWriter
	{
	public:
		static bool Write(const FString& Dir, const FTestPlugin& Plugin)
		{
			TArray<uint8> Out;

			// TES4 header record
			TArray<uint8> Header;
			AddSub(Header, "HEDR", [](TArray<uint8>& D) { Put<float>(D, 1.0f); Put<int32>(D, 0); Put<uint32>(D, 0x800); });
			AddSub(Header, "CNAM", [&](TArray<uint8>& D) { PutZ(D, Plugin.Author); });
			for (const FString& Master : Plugin.Masters)
			{
				AddSub(Header, "MAST", [&](TArray<uint8>& D) { PutZ(D, Master); });
				AddSub(Header, "DATA", [](TArray<uint8>& D) { Put<uint64>(D, 0); });
			}
			WriteRecordHeader(Out, "TES4", Header.Num(), Plugin.Flags, 0);
			Out.Append(Header);

			if (Plugin.Records.Num() > 0)
			{
				int32 GroupSize = 24;
				for (const FTestRecord& R : Plugin.Records)
				{
					GroupSize += 24 + R.DataSize;
				}
				PutTag(Out, "GRUP");
				Put<uint32>(Out, GroupSize);
				PutTag(Out, Plugin.Records[0].Type);
				Put<int32>(Out, 0);
				Put<uint32>(Out, 0);
				Put<uint32>(Out, 0);
				for (const FTestRecord& R : Plugin.Records)
				{
					WriteRecordHeader(Out, R.Type, R.DataSize, R.Flags, R.FormId);
					Out.AddZeroed(R.DataSize);
				}
			}
			return FFileHelper::SaveArrayToFile(Out, *FPaths::Combine(Dir, Plugin.FileName));
		}

	private:
		template <typename T>
		static void Put(TArray<uint8>& D, T V)
		{
			const int32 At = D.AddUninitialized(sizeof(T));
			FMemory::Memcpy(D.GetData() + At, &V, sizeof(T));
		}
		static void PutTag(TArray<uint8>& D, const char* Tag) { D.Append(reinterpret_cast<const uint8*>(Tag), 4); }
		static void PutZ(TArray<uint8>& D, const FString& S)
		{
			const FTCHARToUTF8 U(*S);
			D.Append(reinterpret_cast<const uint8*>(U.Get()), U.Length());
			D.Add(0);
		}
		template <typename F>
		static void AddSub(TArray<uint8>& Out, const char* Tag, F Fill)
		{
			TArray<uint8> Data;
			Fill(Data);
			PutTag(Out, Tag);
			Put<uint16>(Out, uint16(Data.Num()));
			Out.Append(Data);
		}
		static void WriteRecordHeader(TArray<uint8>& Out, const char* Tag, int32 Size, uint32 Flags, uint32 FormId)
		{
			PutTag(Out, Tag);
			Put<uint32>(Out, Size);
			Put<uint32>(Out, Flags);
			Put<uint32>(Out, FormId);
			Put<uint32>(Out, 0);
			Put<uint16>(Out, 131);
			Put<uint16>(Out, 0);
		}
	};
}

#endif
