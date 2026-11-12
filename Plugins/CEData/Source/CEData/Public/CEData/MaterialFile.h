// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Lighting material file (.bgsm), the format Fallout 4 meshes reference for
 * their textures and surface flags. Only the parts needed to draw a surface
 * are kept. Layout per public community documentation; versions 1-2 are
 * Fallout 4, newer versions come from later games and are read best-effort.
 */
struct CEDATA_API FMaterialFile
{
	uint32 Version = 0;
	bool bTileU = true;
	bool bTileV = true;
	FVector2f UVOffset = FVector2f::ZeroVector;
	FVector2f UVScale = FVector2f::UnitVector;
	float Alpha = 1.f;
	/** 0 = none; otherwise alpha blending is on. */
	uint8 AlphaBlendMode = 0;
	bool bAlphaTest = false;
	uint8 AlphaTestRef = 128;
	bool bTwoSided = false;
	bool bDecal = false;
	/** Screen refraction (water, glass distortion): bends what's behind rather than drawing a colour. */
	bool bRefraction = false;

	/** Normalised texture paths ("textures/..."); empty if unset. */
	FString Diffuse;
	FString Normal;
	FString SmoothSpec;
	FString Glow;
};

namespace CEData
{
	CEDATA_API bool ReadMaterialFile(TConstArrayView64<uint8> Bytes, FMaterialFile& Out, FString& OutError);
}
