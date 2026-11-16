// SPDX-License-Identifier: MIT
// Test helper: writes small BA2 archives so tests don't depend on game data.
#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/Compression.h"
#include "Misc/FileHelper.h"

namespace CEDataTest
{
	struct FGeneralFile
	{
		FString Path;
		TArray<uint8> Data;
		bool bCompress = false;
	};

	struct FTextureMipRange
	{
		uint16 StartMip = 0;
		uint16 EndMip = 0;
		TArray<uint8> Data;
		bool bCompress = false;
	};

	struct FTextureFile
	{
		FString Path;
		uint16 Width = 0;
		uint16 Height = 0;
		uint8 NumMips = 0;
		uint8 DxgiFormat = 0;
		bool bCubemap = false;
		TArray<FTextureMipRange> Chunks;
	};

	class FBa2Writer
	{
	public:
		static TArray<uint8> MakePattern(int32 Size, uint8 Seed)
		{
			TArray<uint8> Out;
			Out.SetNumUninitialized(Size);
			for (int32 i = 0; i < Size; ++i)
			{
				// Repeating-ish data so zlib actually compresses it.
				Out[i] = uint8((i / 7 + Seed) & 0xFF);
			}
			return Out;
		}

		static bool WriteGeneral(const FString& FilePath, const TArray<FGeneralFile>& Files, uint32 Version = 1)
		{
			TArray<uint8> Out;
			WriteHeader(Out, Version, 0x4C524E47, Files.Num());

			const int32 TableStart = Out.Num();
			Out.AddZeroed(36 * Files.Num());

			for (int32 i = 0; i < Files.Num(); ++i)
			{
				TArray<uint8> Stored;
				const uint32 Packed = Store(Files[i].Data, Files[i].bCompress, Stored, Version);
				const uint64 Offset = Out.Num();
				Out.Append(Stored);

				uint8* E = Out.GetData() + TableStart + 36 * i;
				Put<uint32>(E + 0, 0x12345678 + i);   // name hash (unused by reader)
				FMemory::Memcpy(E + 4, "dat\0", 4);
				Put<uint32>(E + 8, 0x9ABCDEF0);       // dir hash
				Put<uint32>(E + 12, 0x00100100);      // flags
				Put<uint64>(E + 16, Offset);
				Put<uint32>(E + 24, Packed);
				Put<uint32>(E + 28, Files[i].Data.Num());
				Put<uint32>(E + 32, 0xBAADF00D);
			}

			FinishWithNames(Out, Files, [](const FGeneralFile& F) { return F.Path; });
			return FFileHelper::SaveArrayToFile(Out, *FilePath);
		}

		static bool WriteTextures(const FString& FilePath, const TArray<FTextureFile>& Files, uint32 Version = 1)
		{
			TArray<uint8> Out;
			WriteHeader(Out, Version, 0x30315844, Files.Num());

			// Entry table first (sizes depend on chunk counts), data after.
			TArray<int32> EntryStart;
			for (const FTextureFile& T : Files)
			{
				EntryStart.Add(Out.Num());
				Out.AddZeroed(24 + 24 * T.Chunks.Num());
			}

			for (int32 i = 0; i < Files.Num(); ++i)
			{
				const FTextureFile& T = Files[i];
				uint8* E = Out.GetData() + EntryStart[i];
				Put<uint32>(E + 0, 0x1000 + i);
				FMemory::Memcpy(E + 4, "dds\0", 4);
				Put<uint32>(E + 8, 0x2000);
				E[12] = 0;
				E[13] = uint8(T.Chunks.Num());
				Put<uint16>(E + 14, 24);
				Put<uint16>(E + 16, T.Height);
				Put<uint16>(E + 18, T.Width);
				E[20] = T.NumMips;
				E[21] = T.DxgiFormat;
				E[22] = T.bCubemap ? 1 : 0;
				E[23] = 8;

				for (int32 c = 0; c < T.Chunks.Num(); ++c)
				{
					TArray<uint8> Stored;
					const uint32 Packed = Store(T.Chunks[c].Data, T.Chunks[c].bCompress, Stored, Version);
					const uint64 Offset = Out.Num();
					Out.Append(Stored);

					uint8* C = Out.GetData() + EntryStart[i] + 24 + 24 * c;
					Put<uint64>(C + 0, Offset);
					Put<uint32>(C + 8, Packed);
					Put<uint32>(C + 12, T.Chunks[c].Data.Num());
					Put<uint16>(C + 16, T.Chunks[c].StartMip);
					Put<uint16>(C + 18, T.Chunks[c].EndMip);
					Put<uint32>(C + 20, 0xBAADF00D);
				}
			}

			FinishWithNames(Out, Files, [](const FTextureFile& F) { return F.Path; });
			return FFileHelper::SaveArrayToFile(Out, *FilePath);
		}

		template <typename T>
		static void Put(uint8* At, T Value)
		{
			FMemory::Memcpy(At, &Value, sizeof(T));
		}

	private:
		static void WriteHeader(TArray<uint8>& Out, uint32 Version, uint32 Type, int32 Count)
		{
			Out.AddZeroed(24);
			Put<uint32>(Out.GetData() + 0, 0x58445442); // BTDX
			Put<uint32>(Out.GetData() + 4, Version);
			Put<uint32>(Out.GetData() + 8, Type);
			Put<uint32>(Out.GetData() + 12, uint32(Count));
			// name table offset patched in FinishWithNames
			// Versions 2 and 3: two more words; 3 then the compression method (3 = LZ4, used for v3 here).
			if (Version == 2 || Version == 3) Out.AddZeroed(8);
			if (Version == 3)
			{
				const int32 At = Out.AddZeroed(4);
				Put<uint32>(Out.GetData() + At, 3);
			}
		}

		template <typename FileT, typename GetPathT>
		static void FinishWithNames(TArray<uint8>& Out, const TArray<FileT>& Files, GetPathT GetPath)
		{
			Put<uint64>(Out.GetData() + 16, uint64(Out.Num()));
			for (const FileT& F : Files)
			{
				const FTCHARToUTF8 Utf8(*GetPath(F));
				const uint16 Len = uint16(Utf8.Length());
				const int32 At = Out.AddUninitialized(2 + Len);
				Put<uint16>(Out.GetData() + At, Len);
				FMemory::Memcpy(Out.GetData() + At + 2, Utf8.Get(), Len);
			}
		}

		/** Returns the "packed size" field: 0 when stored uncompressed. */
		static uint32 Store(const TArray<uint8>& Data, bool bCompress, TArray<uint8>& OutStored, uint32 Version = 1)
		{
			if (!bCompress)
			{
				OutStored = Data;
				return 0;
			}
			const FName Format = Version == 3 ? NAME_LZ4 : NAME_Zlib;
			int32 Bound = FCompression::CompressMemoryBound(Format, Data.Num());
			OutStored.SetNumUninitialized(Bound);
			verify(FCompression::CompressMemory(Format, OutStored.GetData(), Bound, Data.GetData(), Data.Num()));
			OutStored.SetNum(Bound);
			return uint32(Bound);
		}
	};
}

#endif
