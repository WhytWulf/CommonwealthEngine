// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/DdsFile.h"

/**
 * Mip chains for textures shipped without one (some mods' 4K/8K maps have only the full size). A full-size-only
 * texture can't stream and shimmers in the distance; with a chain it streams like the rest. The top level is
 * decoded, filtered down 2x2 at a time (in linear light for colour maps) and each level encoded back to the
 * file's format with Intel's ISPC block compressor, which ships with the engine (Windows).
 */
namespace CEMipGen
{
	/** The block compressor loaded (decoding needs nothing; encoding BC formats needs it). */
	bool IsAvailable();

	/** Adds mips down to 4x4 (or a side of 4) to a single-mip power-of-two 2D image. False (image unchanged) when it can't. */
	bool GenerateMips(FDdsImage& Image, bool bSRGB, FString* OutSkipReason = nullptr);

	/** Decodes Width x Height (multiples of 4) of BC1/3/4/5/7 or RGBA8/BGRA8 blocks to RGBA8 rows (BGRA8 stays in its order). */
	bool DecodeBlocks(EDdsFormat Format, const uint8* Src, int32 Width, int32 Height, uint8* OutRgba, bool* bOutPunchThrough = nullptr);

	/** Encodes RGBA8 rows to Format's blocks (FDdsImage::MipSize bytes). */
	bool EncodeBlocks(EDdsFormat Format, const uint8* Rgba, int32 Width, int32 Height, uint8* Out);
}
