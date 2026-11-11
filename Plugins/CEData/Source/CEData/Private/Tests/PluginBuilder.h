// SPDX-License-Identifier: MIT
// Test helper: builds plugins with nested groups, arbitrary fields and
// optionally compressed records.
#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/Compression.h"
#include "Misc/FileHelper.h"

namespace CEDataTest
{
	struct FTestField
	{
		uint32 Tag = 0;
		TArray<uint8> Data;
	};

	inline uint32 Tag(const char* S) { return uint32(uint8(S[0])) | (uint32(uint8(S[1])) << 8) | (uint32(uint8(S[2])) << 16) | (uint32(uint8(S[3])) << 24); }

	/** Packs values little-endian into a field. */
	class FFieldWriter
	{
	public:
		explicit FFieldWriter(const char* InTag) { Field.Tag = Tag(InTag); }
		template <typename T> FFieldWriter& Add(T V) { const int32 At = Field.Data.AddUninitialized(sizeof(T)); FMemory::Memcpy(Field.Data.GetData() + At, &V, sizeof(T)); return *this; }
		FFieldWriter& Str(const FString& S) { const FTCHARToUTF8 U(*S); Field.Data.Append(reinterpret_cast<const uint8*>(U.Get()), U.Length()); Field.Data.Add(0); return *this; }
		FFieldWriter& Color(uint8 R, uint8 G, uint8 B) { return Add(R).Add(G).Add(B).Add(uint8(0)); }
		FFieldWriter& Zeros(int32 N) { Field.Data.AddZeroed(N); return *this; }
		operator FTestField() const { return Field; }
	private:
		FTestField Field;
	};

	inline FTestField Str(const char* InTag, const FString& S) { return FFieldWriter(InTag).Str(S); }
	inline FTestField Form(const char* InTag, uint32 Id) { return FFieldWriter(InTag).Add(Id); }

	class FPluginBuilder
	{
	public:
		FPluginBuilder(const TArray<FString>& Masters, uint32 Flags = 0)
		{
			TArray<FTestField> Header;
			Header.Add(FFieldWriter("HEDR").Add(1.0f).Add(int32(0)).Add(uint32(0x800)));
			Header.Add(Str("CNAM", TEXT("Tester")));
			for (const FString& M : Masters)
			{
				Header.Add(Str("MAST", M));
				Header.Add(FFieldWriter("DATA").Add(uint64(0)));
			}
			Record("TES4", 0, Header, Flags);
		}

		void BeginGroup(uint32 Label, int32 GroupType)
		{
			OpenGroups.Add(Bytes.Num());
			PutTag("GRUP");
			Put<uint32>(0); // size, patched in EndGroup
			Put<uint32>(Label);
			Put<int32>(GroupType);
			Put<uint32>(0);
			Put<uint32>(0);
		}

		void EndGroup()
		{
			const int32 Start = OpenGroups.Pop();
			const uint32 Size = uint32(Bytes.Num() - Start);
			FMemory::Memcpy(Bytes.GetData() + Start + 4, &Size, 4);
		}

		void Record(const char* Type, uint32 FormId, const TArray<FTestField>& Fields, uint32 Flags = 0, bool bCompress = false)
		{
			TArray<uint8> Data;
			for (const FTestField& F : Fields)
			{
				const int32 At = Data.AddUninitialized(6);
				FMemory::Memcpy(Data.GetData() + At, &F.Tag, 4);
				const uint16 Size = uint16(F.Data.Num());
				FMemory::Memcpy(Data.GetData() + At + 4, &Size, 2);
				Data.Append(F.Data);
			}
			if (bCompress)
			{
				Flags |= 0x40000;
				int32 Bound = FCompression::CompressMemoryBound(NAME_Zlib, Data.Num());
				TArray<uint8> Packed;
				Packed.SetNumUninitialized(4 + Bound);
				const uint32 Unpacked = uint32(Data.Num());
				FMemory::Memcpy(Packed.GetData(), &Unpacked, 4);
				verify(FCompression::CompressMemory(NAME_Zlib, Packed.GetData() + 4, Bound, Data.GetData(), Data.Num()));
				Packed.SetNum(4 + Bound);
				Data = MoveTemp(Packed);
			}
			PutTag(Type);
			Put<uint32>(Data.Num());
			Put<uint32>(Flags);
			Put<uint32>(FormId);
			Put<uint32>(0);
			Put<uint16>(131);
			Put<uint16>(0);
			Bytes.Append(Data);
		}

		bool Save(const FString& Path) const
		{
			check(OpenGroups.Num() == 0);
			return FFileHelper::SaveArrayToFile(Bytes, *Path);
		}

	private:
		template <typename T> void Put(T V) { const int32 At = Bytes.AddUninitialized(sizeof(T)); FMemory::Memcpy(Bytes.GetData() + At, &V, sizeof(T)); }
		void PutTag(const char* T) { Bytes.Append(reinterpret_cast<const uint8*>(T), 4); }

		TArray<uint8> Bytes;
		TArray<int32> OpenGroups;
	};
}

#endif
