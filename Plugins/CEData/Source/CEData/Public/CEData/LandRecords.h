// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;
class FFormDatabase;

/**
 * An exterior cell's terrain (LAND): a 33 x 33 grid of points 128 units apart covering the cell's
 * 4096-unit square, with heights, vertex colours and textures painted per quadrant.
 *
 * Grid index = Row * 33 + Column; rows run south to north (+Y), columns west to east (+X).
 * Quadrants: 0 south-west, 1 south-east, 2 north-west, 3 north-east; each covers 17 x 17 points
 * (they share the middle row and column).
 */
struct CEDATA_API FLandData
{
	static constexpr int32 Size = 33;
	static constexpr int32 QuadrantSize = 17;
	static constexpr float Spacing = 128.f;

	/** Heights in game units (empty if the record has none: flat at the worldspace's default height). */
	TArray<float> Heights;
	/** VCLR vertex colours (empty if none). */
	TArray<FColor> Colors;

	struct FLayer
	{
		FFormKey Texture; // LTEX
		uint16 Index = 0;
		/** Opacity per quadrant point (QuadrantSize^2, row-major). */
		TArray<float> Weights;
	};
	struct FQuadrant
	{
		FFormKey Base; // LTEX; null = the worldspace's default land texture
		TArray<FLayer> Layers; // in painting order (ATXT layer index)
	};
	FQuadrant Quadrants[4];
};

/** A land texture (LTEX) resolved through its texture set: data paths ("textures/..."). */
struct CEDATA_API FLandTexture
{
	FFormKey Form;
	FString EditorId;
	FString Diffuse;
	FString Normal;
	FString Specular;
	/** Texture sets can name a material instead of textures; the caller reads its textures. */
	FString Material;
};

/** A grass (GRAS): what a land texture scatters over the ground where it's painted (its LTEX GNAM list). */
struct CEDATA_API FGrassInfo
{
	FFormKey Form;
	FString EditorId;
	/** Its model ("meshes/..."). */
	FString Model;
	/** OBND, game units. */
	FVector3f BoundsMin = FVector3f::ZeroVector, BoundsMax = FVector3f::ZeroVector;
	/** DATA: density (0..100), slope limits (degrees), water distance (units) and its rule (0..7: above/below/either,
	 *  at least/at most), position jitter (units), height and colour variation (fractions), wave period, flags
	 *  (0x1 vertex lighting, 0x2 uniform scaling, 0x4 fit to slope). */
	uint8 Density = 30, MinSlope = 0, MaxSlope = 90;
	uint16 UnitsFromWater = 0;
	uint32 WaterRule = 0;
	float PositionRange = 32.f, HeightRange = 0.2f, ColorRange = 0.5f, WavePeriod = 10.f;
	uint8 Flags = 0;
};

namespace CEData
{
	/** Decodes a GRAS record. */
	CEDATA_API bool DecodeGrass(const FRecordData& Record, FGrassInfo& Out);
	/** A land texture's grasses (LTEX GNAM), in order. */
	CEDATA_API TArray<FFormKey> ReadLandTextureGrasses(const FFormDatabase& Database, const FFormKey& LandTexture);
	CEDATA_API bool DecodeLand(const FRecordData& Record, FLandData& Out);
	/**
	 * Water depth over each land point (FLandData::Size squared, game units): WaterHeight minus the ground, negative
	 * where the ground is above the water. Land without heights is flat at DefaultHeight.
	 */
	CEDATA_API TArray<float> WaterDepths(const FLandData& Land, float WaterHeight, float DefaultHeight);
	/** Whether the grid quad with south-west corner (Row, Column) has water: any corner deeper than -Margin. */
	CEDATA_API bool IsWaterQuadWet(const TArray<float>& Depths, int32 Row, int32 Column, float Margin);
	/** Reads an LTEX and its TXST. */
	CEDATA_API bool ReadLandTexture(const FFormDatabase& Database, const FFormKey& LandTexture, FLandTexture& Out, FString& OutError);
}
