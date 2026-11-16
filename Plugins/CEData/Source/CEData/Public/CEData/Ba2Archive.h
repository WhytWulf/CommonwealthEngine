// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"

class IFileHandle;

/**
 * BA2 archive reader ("BTDX"), written from public community documentation
 * of the format. Supports version 1 (original FO4) and versions 7/8 (FO4
 * next-gen update), both general ("GNRL") and texture ("DX10") archives,
 * zlib-compressed or stored.
 *
 * Thread safety: after Open() succeeds, all const methods may be called from
 * any thread; reads are serialised internally on the archive's file handle.
 */
class CEDATA_API FBa2Archive
{
public:
	enum class EType : uint8
	{
		General,
		Texture,
	};

	/** One stored piece of a texture: a range of mip levels. */
	struct FTextureChunk
	{
		uint64 Offset = 0;
		uint32 PackedSize = 0;   // 0 = stored uncompressed
		uint32 UnpackedSize = 0;
		uint16 StartMip = 0;
		uint16 EndMip = 0;
	};

	struct FEntry
	{
		/** Normalised path (see CEData::NormalizeDataPath). */
		FString Path;

		// General archives
		uint64 Offset = 0;
		uint32 PackedSize = 0;   // 0 = stored uncompressed
		uint32 UnpackedSize = 0;

		// Texture archives
		uint16 Width = 0;
		uint16 Height = 0;
		uint8 NumMips = 0;
		uint8 DxgiFormat = 0;
		bool bCubemap = false;
		TArray<FTextureChunk> Chunks;
	};

	/** A texture's metadata plus its pixel data in DDS order (all mips, all faces). */
	struct FTexture
	{
		uint32 Width = 0;
		uint32 Height = 0;
		uint32 NumMips = 0;
		uint32 DxgiFormat = 0;
		bool bCubemap = false;
		TArray64<uint8> Payload;
	};

	~FBa2Archive();

	/** Opens and indexes an archive. Returns null and sets OutError on failure. */
	static TUniquePtr<FBa2Archive> Open(const FString& FilePath, FString& OutError);

	const FString& GetFilePath() const { return FilePath; }
	EType GetType() const { return Type; }
	uint32 GetVersion() const { return Version; }
	int32 Num() const { return Entries.Num(); }
	const FEntry& GetEntry(int32 Index) const { return Entries[Index]; }

	/** Index of the entry for a path (any spelling), or INDEX_NONE. */
	int32 Find(FStringView Path) const;

	/**
	 * Reads an entry as file bytes. For general archives: the file content.
	 * For texture archives: a complete .dds file (header + payload).
	 */
	bool ReadFile(int32 Index, TArray64<uint8>& OutData, FString& OutError) const;

	/** Reads a texture entry's metadata and payload. Texture archives only. */
	bool ReadTexture(int32 Index, FTexture& OutTexture, FString& OutError) const;

	/** Builds a .dds file (DX10 extended header) for a texture. */
	static void MakeDds(const FTexture& Texture, TArray64<uint8>& OutDds);

	/**
	 * Expected payload size in bytes for a texture, or -1 if the DXGI format
	 * isn't one this function knows.
	 */
	static int64 CalcPayloadSize(uint32 DxgiFormat, uint32 Width, uint32 Height, uint32 NumMips, bool bCubemap);

private:
	FBa2Archive() = default;

	bool ReadBlock(uint64 Offset, uint32 PackedSize, uint32 UnpackedSize, uint8* Dest, FString& OutError) const;

	FString FilePath;
	EType Type = EType::General;
	uint32 Version = 0;
	/** Version 3 archives may compress with LZ4 (block) instead of zlib. */
	bool bLz4 = false;
	int64 FileSize = 0;
	TArray<FEntry> Entries;
	TMap<FString, int32> PathToIndex;

	mutable FCriticalSection HandleLock;
	TUniquePtr<IFileHandle> Handle;
};
