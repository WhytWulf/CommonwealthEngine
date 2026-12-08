// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/** Pixel formats the engine can upload directly. */
enum class EDdsFormat : uint8
{
	Unknown,
	BC1,
	BC2,
	BC3,
	BC4,
	BC5,
	BC6H,
	BC7,
	RGBA8,
	BGRA8,
};

/** A 2D or cube map DDS texture (legacy or DX10 header). Arrays and volumes are rejected. */
struct CEDATA_API FDdsImage
{
	struct FMip
	{
		int32 Width = 0;
		int32 Height = 0;
		int64 Offset = 0;
		int64 Size = 0;
	};

	int32 Width = 0;
	int32 Height = 0;
	EDdsFormat Format = EDdsFormat::Unknown;
	/** Format was declared as sRGB (DX10 *_SRGB). Legacy headers can't say. */
	bool bSRGB = false;
	/** Mips of the first face (offsets into Data). */
	TArray<FMip> Mips;
	/** 1, or 6 for a cube map (faces +X -X +Y -Y +Z -Z, each FaceStride bytes after the last, with its own mips). */
	int32 Faces = 1;
	int64 FaceStride = 0;
	/** All mip data, largest first (per face, for a cube map). */
	TArray64<uint8> Data;

	/** Bytes per 4x4 block for block-compressed formats, or per pixel for RGBA8/BGRA8. */
	static int32 BlockBytes(EDdsFormat Format);
	static bool IsBlockCompressed(EDdsFormat Format) { return Format != EDdsFormat::RGBA8 && Format != EDdsFormat::BGRA8 && Format != EDdsFormat::Unknown; }
	static int64 MipSize(EDdsFormat Format, int32 Width, int32 Height);
};

namespace CEData
{
	/** Parses a DDS file. Takes ownership of the bytes to avoid a copy. */
	CEDATA_API bool ReadDds(TArray64<uint8>&& Bytes, FDdsImage& Out, FString& OutError);
}
