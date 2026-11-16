// SPDX-License-Identifier: MIT
#include "CEData/Ba2Archive.h"
#include "CEData/DataPath.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/Compression.h"
#include "Misc/ScopeLock.h"
#include "Serialization/Archive.h"

namespace
{
	constexpr uint32 Ba2Magic = 0x58445442;          // "BTDX"
	constexpr uint32 TypeGeneral = 0x4C524E47;       // "GNRL"
	constexpr uint32 TypeTexture = 0x30315844;       // "DX10"
	constexpr int64 Ba2HeaderSize = 24;
	constexpr uint16 TextureChunkHeaderSize = 24;

	bool IsSupportedVersion(uint32 Version)
	{
		// 1 = original FO4, 7/8 = FO4 next-gen update; 2/3 = the newer layout Bethesda's later games use (two more
		// header words; 3 adds the compression method). Taken so an update moving to it doesn't strand the archives.
		return Version == 1 || Version == 2 || Version == 3 || Version == 7 || Version == 8;
	}

	bool InFile(uint64 Offset, uint64 Size, int64 FileSize)
	{
		return Offset <= uint64(FileSize) && Size <= uint64(FileSize) - Offset;
	}

	struct FDxgiInfo
	{
		bool bBlockCompressed = false;
		uint32 BytesPerBlockOrPixel = 0;
	};

	bool GetDxgiInfo(uint32 Format, FDxgiInfo& Out)
	{
		switch (Format)
		{
		// BC1, BC4: 8 bytes per 4x4 block
		case 70: case 71: case 72:
		case 79: case 80: case 81:
			Out = { true, 8 };
			return true;
		// BC2, BC3, BC5, BC6H, BC7: 16 bytes per 4x4 block
		case 73: case 74: case 75:
		case 76: case 77: case 78:
		case 82: case 83: case 84:
		case 94: case 95: case 96:
		case 97: case 98: case 99:
			Out = { true, 16 };
			return true;
		// 32-bit RGBA/BGRA variants
		case 27: case 28: case 29:
		case 87: case 88: case 90: case 91: case 92: case 93:
			Out = { false, 4 };
			return true;
		// R8G8, B5G6R5, B5G5R5A1
		case 49: case 85: case 86:
			Out = { false, 2 };
			return true;
		// R8, A8
		case 61: case 65:
			Out = { false, 1 };
			return true;
		default:
			return false;
		}
	}

	template <typename T>
	void Append(TArray64<uint8>& Out, T Value)
	{
		const int64 At = Out.AddUninitialized(sizeof(T));
		FMemory::Memcpy(Out.GetData() + At, &Value, sizeof(T));
	}
}

FBa2Archive::~FBa2Archive() = default;

TUniquePtr<FBa2Archive> FBa2Archive::Open(const FString& FilePath, FString& OutError)
{
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*FilePath));
	if (!Reader)
	{
		OutError = FString::Printf(TEXT("Cannot open '%s'"), *FilePath);
		return nullptr;
	}

	TUniquePtr<FBa2Archive> Archive(new FBa2Archive());
	Archive->FilePath = FilePath;
	Archive->FileSize = Reader->TotalSize();

	if (Archive->FileSize < Ba2HeaderSize)
	{
		OutError = FString::Printf(TEXT("'%s' is too small to be a BA2 archive"), *FilePath);
		return nullptr;
	}

	uint32 Magic = 0, Version = 0, TypeTag = 0, FileCount = 0;
	uint64 NameTableOffset = 0;
	*Reader << Magic << Version << TypeTag << FileCount << NameTableOffset;

	if (Magic != Ba2Magic)
	{
		OutError = FString::Printf(TEXT("'%s' is not a BA2 archive (bad magic)"), *FilePath);
		return nullptr;
	}
	if (!IsSupportedVersion(Version))
	{
		OutError = FString::Printf(TEXT("'%s' has unsupported BA2 version %u"), *FilePath, Version);
		return nullptr;
	}
	if (TypeTag != TypeGeneral && TypeTag != TypeTexture)
	{
		OutError = FString::Printf(TEXT("'%s' has unknown BA2 type"), *FilePath);
		return nullptr;
	}
	if (NameTableOffset != 0 && !InFile(NameTableOffset, 0, Archive->FileSize))
	{
		OutError = FString::Printf(TEXT("'%s' has a name table outside the file"), *FilePath);
		return nullptr;
	}

	Archive->Version = Version;
	Archive->Type = TypeTag == TypeGeneral ? EType::General : EType::Texture;
	int64 HeaderSize = Ba2HeaderSize;
	if (Version == 2 || Version == 3)
	{
		uint32 Unknown1 = 0, Unknown2 = 0;
		*Reader << Unknown1 << Unknown2;
		HeaderSize += 8;
		if (Version == 3)
		{
			uint32 Method = 0;
			*Reader << Method;
			HeaderSize += 4;
			// 0 zlib, 3 LZ4 (block).
			if (Method != 0 && Method != 3)
			{
				OutError = FString::Printf(TEXT("'%s' uses unknown compression %u"), *FilePath, Method);
				return nullptr;
			}
			Archive->bLz4 = Method == 3;
		}
	}

	// Each general entry is 36 bytes and each texture entry at least 24, so a
	// file count larger than the file allows means a corrupt header.
	const int64 MinEntrySize = Archive->Type == EType::General ? 36 : 24;
	if (int64(FileCount) > (Archive->FileSize - HeaderSize) / MinEntrySize)
	{
		OutError = FString::Printf(TEXT("'%s' claims %u files, more than the file can hold"), *FilePath, FileCount);
		return nullptr;
	}

	Archive->Entries.SetNum(FileCount);

	for (uint32 i = 0; i < FileCount; ++i)
	{
		FEntry& Entry = Archive->Entries[i];
		uint32 NameHash = 0, Ext = 0, DirHash = 0;
		*Reader << NameHash << Ext << DirHash;

		if (Archive->Type == EType::General)
		{
			uint32 Flags = 0, Align = 0;
			*Reader << Flags << Entry.Offset << Entry.PackedSize << Entry.UnpackedSize << Align;

			const uint32 StoredSize = Entry.PackedSize != 0 ? Entry.PackedSize : Entry.UnpackedSize;
			if (!InFile(Entry.Offset, StoredSize, Archive->FileSize))
			{
				OutError = FString::Printf(TEXT("'%s' entry %u points outside the file"), *FilePath, i);
				return nullptr;
			}
		}
		else
		{
			uint8 Unknown = 0, NumChunks = 0, IsCubemap = 0, TileMode = 0;
			uint16 ChunkHeaderSize = 0;
			*Reader << Unknown << NumChunks << ChunkHeaderSize << Entry.Height << Entry.Width
				<< Entry.NumMips << Entry.DxgiFormat << IsCubemap << TileMode;
			Entry.bCubemap = IsCubemap != 0;

			if (ChunkHeaderSize != TextureChunkHeaderSize)
			{
				OutError = FString::Printf(TEXT("'%s' entry %u has unexpected chunk header size %u"), *FilePath, i, ChunkHeaderSize);
				return nullptr;
			}

			Entry.Chunks.SetNum(NumChunks);
			for (FTextureChunk& Chunk : Entry.Chunks)
			{
				uint32 Align = 0;
				*Reader << Chunk.Offset << Chunk.PackedSize << Chunk.UnpackedSize << Chunk.StartMip << Chunk.EndMip << Align;

				const uint32 StoredSize = Chunk.PackedSize != 0 ? Chunk.PackedSize : Chunk.UnpackedSize;
				if (!InFile(Chunk.Offset, StoredSize, Archive->FileSize))
				{
					OutError = FString::Printf(TEXT("'%s' entry %u has a chunk outside the file"), *FilePath, i);
					return nullptr;
				}
			}
		}

		if (Reader->IsError())
		{
			OutError = FString::Printf(TEXT("'%s' is truncated (file table)"), *FilePath);
			return nullptr;
		}
	}

	// Name table: one length-prefixed name per entry, in entry order.
	if (FileCount > 0)
	{
		if (NameTableOffset == 0)
		{
			OutError = FString::Printf(TEXT("'%s' has no name table"), *FilePath);
			return nullptr;
		}

		Reader->Seek(int64(NameTableOffset));
		TArray<ANSICHAR> NameBuffer;
		Archive->PathToIndex.Reserve(FileCount);

		for (uint32 i = 0; i < FileCount; ++i)
		{
			uint16 Length = 0;
			*Reader << Length;
			NameBuffer.SetNumUninitialized(Length);
			Reader->Serialize(NameBuffer.GetData(), Length);
			if (Reader->IsError())
			{
				OutError = FString::Printf(TEXT("'%s' is truncated (name table)"), *FilePath);
				return nullptr;
			}

			FEntry& Entry = Archive->Entries[i];
			Entry.Path = CEData::NormalizeDataPath(FString::ConstructFromPtrSize(NameBuffer.GetData(), Length));
			Archive->PathToIndex.Add(Entry.Path, int32(i));
		}
	}

	Archive->Handle.Reset(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*FilePath));
	if (!Archive->Handle)
	{
		OutError = FString::Printf(TEXT("Cannot reopen '%s' for reading"), *FilePath);
		return nullptr;
	}

	return Archive;
}

int32 FBa2Archive::Find(FStringView Path) const
{
	const int32* Found = PathToIndex.Find(CEData::NormalizeDataPath(Path));
	return Found ? *Found : INDEX_NONE;
}

bool FBa2Archive::ReadBlock(uint64 Offset, uint32 PackedSize, uint32 UnpackedSize, uint8* Dest, FString& OutError) const
{
	if (PackedSize == 0)
	{
		FScopeLock Lock(&HandleLock);
		if (!Handle->Seek(int64(Offset)) || !Handle->Read(Dest, UnpackedSize))
		{
			OutError = FString::Printf(TEXT("Read failed in '%s' at offset %llu"), *FilePath, Offset);
			return false;
		}
		return true;
	}

	TArray64<uint8> Packed;
	Packed.SetNumUninitialized(PackedSize);
	{
		FScopeLock Lock(&HandleLock);
		if (!Handle->Seek(int64(Offset)) || !Handle->Read(Packed.GetData(), PackedSize))
		{
			OutError = FString::Printf(TEXT("Read failed in '%s' at offset %llu"), *FilePath, Offset);
			return false;
		}
	}

	if (!FCompression::UncompressMemory(bLz4 ? NAME_LZ4 : NAME_Zlib, Dest, UnpackedSize, Packed.GetData(), PackedSize))
	{
		OutError = FString::Printf(TEXT("Decompression failed in '%s' at offset %llu"), *FilePath, Offset);
		return false;
	}
	return true;
}

bool FBa2Archive::ReadTexture(int32 Index, FTexture& OutTexture, FString& OutError) const
{
	if (Type != EType::Texture || !Entries.IsValidIndex(Index))
	{
		OutError = TEXT("ReadTexture: not a texture entry");
		return false;
	}

	const FEntry& Entry = Entries[Index];
	OutTexture.Width = Entry.Width;
	OutTexture.Height = Entry.Height;
	OutTexture.NumMips = Entry.NumMips;
	OutTexture.DxgiFormat = Entry.DxgiFormat;
	OutTexture.bCubemap = Entry.bCubemap;

	int64 Total = 0;
	for (const FTextureChunk& Chunk : Entry.Chunks)
	{
		Total += Chunk.UnpackedSize;
	}

	OutTexture.Payload.SetNumUninitialized(Total);
	int64 At = 0;
	for (const FTextureChunk& Chunk : Entry.Chunks)
	{
		if (!ReadBlock(Chunk.Offset, Chunk.PackedSize, Chunk.UnpackedSize, OutTexture.Payload.GetData() + At, OutError))
		{
			return false;
		}
		At += Chunk.UnpackedSize;
	}
	return true;
}

bool FBa2Archive::ReadFile(int32 Index, TArray64<uint8>& OutData, FString& OutError) const
{
	if (!Entries.IsValidIndex(Index))
	{
		OutError = TEXT("ReadFile: invalid entry index");
		return false;
	}

	if (Type == EType::Texture)
	{
		FTexture Texture;
		if (!ReadTexture(Index, Texture, OutError))
		{
			return false;
		}
		MakeDds(Texture, OutData);
		return true;
	}

	const FEntry& Entry = Entries[Index];
	OutData.SetNumUninitialized(Entry.UnpackedSize);
	return ReadBlock(Entry.Offset, Entry.PackedSize, Entry.UnpackedSize, OutData.GetData(), OutError);
}

int64 FBa2Archive::CalcPayloadSize(uint32 DxgiFormat, uint32 Width, uint32 Height, uint32 NumMips, bool bCubemap)
{
	FDxgiInfo Info;
	if (!GetDxgiInfo(DxgiFormat, Info))
	{
		return -1;
	}

	int64 Total = 0;
	uint32 W = FMath::Max(Width, 1u);
	uint32 H = FMath::Max(Height, 1u);
	for (uint32 Mip = 0; Mip < FMath::Max(NumMips, 1u); ++Mip)
	{
		if (Info.bBlockCompressed)
		{
			Total += int64((W + 3) / 4) * ((H + 3) / 4) * Info.BytesPerBlockOrPixel;
		}
		else
		{
			Total += int64(W) * H * Info.BytesPerBlockOrPixel;
		}
		W = FMath::Max(W / 2, 1u);
		H = FMath::Max(H / 2, 1u);
	}
	return bCubemap ? Total * 6 : Total;
}

void FBa2Archive::MakeDds(const FTexture& Texture, TArray64<uint8>& OutDds)
{
	constexpr uint32 DDSD_CAPS = 0x1, DDSD_HEIGHT = 0x2, DDSD_WIDTH = 0x4, DDSD_PIXELFORMAT = 0x1000;
	constexpr uint32 DDSD_MIPMAPCOUNT = 0x20000, DDSD_LINEARSIZE = 0x80000;
	constexpr uint32 DDPF_FOURCC = 0x4;
	constexpr uint32 DDSCAPS_COMPLEX = 0x8, DDSCAPS_TEXTURE = 0x1000, DDSCAPS_MIPMAP = 0x400000;
	constexpr uint32 DDSCAPS2_CUBEMAP_ALLFACES = 0xFE00;
	constexpr uint32 D3D10_RESOURCE_DIMENSION_TEXTURE2D = 3;
	constexpr uint32 D3D11_RESOURCE_MISC_TEXTURECUBE = 0x4;

	const int64 Mip0 = CalcPayloadSize(Texture.DxgiFormat, Texture.Width, Texture.Height, 1, false);

	OutDds.Reset(148 + Texture.Payload.Num());
	Append<uint32>(OutDds, 0x20534444); // "DDS "
	Append<uint32>(OutDds, 124);
	Append<uint32>(OutDds, DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_MIPMAPCOUNT | DDSD_LINEARSIZE);
	Append<uint32>(OutDds, Texture.Height);
	Append<uint32>(OutDds, Texture.Width);
	Append<uint32>(OutDds, Mip0 > 0 ? uint32(Mip0) : 0);
	Append<uint32>(OutDds, 0); // depth
	Append<uint32>(OutDds, Texture.NumMips);
	for (int32 i = 0; i < 11; ++i)
	{
		Append<uint32>(OutDds, 0);
	}
	// Pixel format: FourCC "DX10" means the extended header follows.
	Append<uint32>(OutDds, 32);
	Append<uint32>(OutDds, DDPF_FOURCC);
	Append<uint32>(OutDds, 0x30315844); // "DX10"
	for (int32 i = 0; i < 5; ++i)
	{
		Append<uint32>(OutDds, 0);
	}
	Append<uint32>(OutDds, DDSCAPS_TEXTURE | DDSCAPS_COMPLEX | (Texture.NumMips > 1 ? DDSCAPS_MIPMAP : 0));
	Append<uint32>(OutDds, Texture.bCubemap ? DDSCAPS2_CUBEMAP_ALLFACES : 0);
	Append<uint32>(OutDds, 0);
	Append<uint32>(OutDds, 0);
	Append<uint32>(OutDds, 0);
	// DX10 extended header
	Append<uint32>(OutDds, Texture.DxgiFormat);
	Append<uint32>(OutDds, D3D10_RESOURCE_DIMENSION_TEXTURE2D);
	Append<uint32>(OutDds, Texture.bCubemap ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0);
	Append<uint32>(OutDds, 1); // array size
	Append<uint32>(OutDds, 0);

	OutDds.Append(Texture.Payload);
}
