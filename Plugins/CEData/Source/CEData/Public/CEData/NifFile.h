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
	/** Normalised texture paths from an embedded texture set (diffuse, normal, smooth/spec, ...). */
	TArray<FString> Textures;
	/** BSEffectShaderProperty (glow cards, FX) rather than a lit surface. */
	bool bEffect = false;
	/** Flags 1 bits (nif.xml Fallout4ShaderPropertyFlags1; checked against real decal and refraction meshes). */
	static constexpr uint32 Flags1Refraction = 0x00008000;
	static constexpr uint32 Flags1Decal = 0x04000000;
	static constexpr uint32 Flags1DynamicDecal = 0x08000000;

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
