// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/HavokAnimation.h"

namespace CEData::Havok
{
	struct FPackfile;

	/** Decodes an hkaSplineCompressedAnimation at Anim into Out's frames (NumFrames, FrameDuration, Frames). */
	bool DecodeSpline(const FPackfile& P, int32 Anim, FHavokAnimation& Out, FString& OutError);
	/** Decodes an hkaLosslessCompressedAnimation at Anim into Out's frames. */
	bool DecodeLossless(const FPackfile& P, int32 Anim, FHavokAnimation& Out, FString& OutError);
}
