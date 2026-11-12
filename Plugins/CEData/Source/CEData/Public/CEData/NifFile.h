// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Reader for Fallout 4 NIF meshes (Gamebryo 20.2.0.7, Bethesda stream 130),
 * written from the public NifTools format description. Reads the node tree
 * and static triangle shapes; geometry is baked into the file's root space in
 * game units and game axes (Z up, right-handed). Animation, collision,
 * skinning and particles are ignored.
 */
struct CEDATA_API FNifShader
{
	/** Normalised material file path ("materials/..."), empty if none. */
	FString MaterialPath;
	/** Normalised texture paths from an embedded texture set: 0 diffuse, 1 normal, 2 glow, 7 smoothness/specular (others may be empty). */
	TArray<FString> Textures;
	/** BSEffectShaderProperty (glow cards, FX) rather than a lit surface. */
	bool bEffect = false;
	/** Flags 1 bits (nif.xml Fallout4ShaderPropertyFlags1; checked against real decal and refraction meshes). */
	static constexpr uint32 Flags1Refraction = 0x00008000;
	static constexpr uint32 Flags1Decal = 0x04000000;
	static constexpr uint32 Flags1DynamicDecal = 0x08000000;

	static constexpr uint32 Flags1PaletteColor = 0x00000010;
	static constexpr uint32 Flags1PaletteAlpha = 0x00000020;
	static constexpr uint32 Flags1Falloff = 0x00000040;
	static constexpr uint32 Flags1SoftEffect = 0x40000000;
	static constexpr uint32 Flags2EffectLighting = 0x40000000;
	/** Lighting shader: the surface gives off its emissive colour; with Flags2GlowMap, times the glow map (texture slot 2). */
	static constexpr uint32 Flags1OwnEmit = 0x00400000;
	static constexpr uint32 Flags2GlowMap = 0x00000040;

	bool IsDecal() const { return (Flags1 & (Flags1Decal | Flags1DynamicDecal)) != 0; }
	bool IsRefraction() const { return (Flags1 & Flags1Refraction) != 0; }

	/** BSLightingShaderProperty shader flags 1 and 2 as stored. */
	uint32 Flags1 = 0;
	uint32 Flags2 = 0;
	bool bTwoSided = false;
	bool bVertexColors = false;
	bool bAlphaBlend = false;
	bool bAlphaTest = false;
	uint8 AlphaThreshold = 128;
	/** NiAlphaProperty blend factors (6 = source alpha, 7 = inverse source alpha, 0 = one). */
	uint8 SourceBlend = 6;
	uint8 DestinationBlend = 7;

	/** Inline BSEffectShaderProperty parameters (used when there is no .bgem). */
	FString EffectTexture;
	FString EffectPalette;
	FLinearColor EffectColor = FLinearColor::White;
	float EffectColorScale = 1.f;
	float FalloffStartAngle = 1.f;
	float FalloffStopAngle = 1.f;
	float FalloffStartOpacity = 1.f;
	float FalloffStopOpacity = 1.f;
	/** 0-1: how much scene lighting affects the effect (used when Flags2EffectLighting is set). */
	float EffectLightingInfluence = 0.f;
	/** Texture addressing: 0 clamp U and V, 1 clamp U wrap V, 2 wrap U clamp V, 3 wrap both. */
	uint8 EffectClampMode = 3;
	/** Soft effects fade out over this depth (game units) where they meet geometry behind them. */
	float EffectSoftDepth = 0.f;
	/** The effect block was read to its last byte (layout check). */
	bool bEffectBlockExact = false;
	/** Lighting shader emissive colour and multiplier (used with Flags1OwnEmit). */
	FLinearColor EmissiveColor = FLinearColor::Black;
	float EmissiveMultiple = 1.f;
	/** Lighting shader alpha and refraction strength (fraction of the screen at full normal-map tilt). */
	float Alpha = 1.f;
	float RefractionStrength = 0.f;
	/**
	 * Values a controller holds constant in the mesh's first animation (its resting state), e.g. a sink's
	 * water stream switched off. Unset when nothing holds the value or it varies over time.
	 */
	TOptional<float> HeldAlpha;
	TOptional<float> HeldRefraction;
	/** Looping UV offset animation, in UV units per second (0 = still). */
	FVector2f UVScroll = FVector2f::ZeroVector;
	/** Controllers on the shader property, and how many became UVScroll. */
	int32 NumControllers = 0;
	int32 NumScrollControllers = 0;
	/** Debugging: "Type:variable:cycle" for each controller. */
	FString ControllerSummary;
	FVector2f UVOffset = FVector2f::ZeroVector;
	FVector2f UVScale = FVector2f::UnitVector;
};

struct CEDATA_API FNifShape
{
	FString Name;
	TArray<FVector3f> Positions;
	TArray<FVector3f> Normals;
	TArray<FVector2f> UVs;
	/** Empty when the shape has no vertex colours. */
	TArray<FColor> Colors;
	TArray<uint32> Indices;
	FNifShader Shader;
};

struct CEDATA_API FNifMesh
{
	TArray<FNifShape> Shapes;
	/** Block types seen but not drawn (for diagnostics), with counts. */
	TMap<FString, int32> SkippedBlocks;
	int32 NumEffectShapes = 0;
};

namespace CEData
{
	CEDATA_API bool ReadNif(TConstArrayView64<uint8> Bytes, FNifMesh& Out, FString& OutError);

	/**
	 * Normalises a material path as stored in a NIF or record. Authoring tools
	 * sometimes store absolute paths ("C:\...\Data\Materials\X.BGSM"); everything
	 * up to "materials/" is dropped.
	 */
	CEDATA_API FString MaterialDataPath(const FString& Path);

	/** "Foo\\Bar_d.dds" or "Textures\\Foo\\Bar_d.dds" -> "textures/foo/bar_d.dds". Empty stays empty. */
	CEDATA_API FString TextureDataPath(const FString& Path);
}
