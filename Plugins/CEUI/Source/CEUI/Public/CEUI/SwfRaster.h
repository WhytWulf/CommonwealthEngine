// SPDX-License-Identifier: MIT
#pragma once

#include "CEUI/SwfMovie.h"

namespace CEUI
{
	/** A rasterized shape: straight-alpha sRGB pixels; Origin is the top-left in the transform's pixel space. */
	struct FSwfImage
	{
		int32 Width = 0;
		int32 Height = 0;
		FVector2f Origin = FVector2f::ZeroVector;
		TArray<FColor> Pixels;
	};

	/**
	 * Draws a shape with anti-aliasing: fills (solid, gradients, bitmaps from Movie) then strokes, in shape space
	 * through Transform (to pixels). Glyphs (bGlyph) are drawn white. Output covers the transformed bounds, clamped
	 * to MaxSize on a side. Returns false when there's nothing to draw.
	 */
	CEUI_API bool RasterizeShape(const FSwfShape& Shape, const FSwfMatrix& Transform, const FSwfMovie* Movie, FSwfImage& Out,
		bool bGlyph = false, int32 MaxSize = 2048);
}
