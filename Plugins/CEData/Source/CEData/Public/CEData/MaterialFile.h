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
	/** How far refraction bends what's behind (fraction of the screen at full normal-map tilt). */
	float RefractionPower = 0.f;

	/** Normalised texture paths ("textures/..."); empty if unset. */
	FString Diffuse;
	FString Normal;
	FString SmoothSpec;
	FString Glow;

	/** Light the surface gives off itself: colour times multiplier, times the glow map when bGlowMap (Fallout 4 versions). */
	bool bEmitEnabled = false;
	FLinearColor EmittanceColor = FLinearColor::White;
	float EmittanceMult = 1.f;
	bool bGlowMap = false;
	/** Brightness driven by the scene (e.g. windows lit by the sky); kept for reference. */
	bool bExternalEmittance = false;
	/** Actor skin: a face that takes the actor's face tint (character creation's tint layers) in place of its diffuse... */
	bool bFaceGen = false;
	/** ...and skin that takes the actor's skin tone. */
	bool bSkinTint = false;
	/** Skin shading (Fallout 4 versions): light scattered under the surface, how soft its edge is, light through thin
	 *  parts from behind; the face's wrinkle normal map; the specular colour, its multiplier and the smoothness scale. */
	bool bSubsurface = false;
	float SubsurfaceRolloff = 0.f;
	float BackLightPower = 0.f;
	FString Wrinkles;
	FLinearColor SpecularColor = FLinearColor::White;
	/** Environment mapping (a cubemap's shine, masked by the specular map): mirrors, glass, chrome. */
	bool bEnvironmentMapping = false;
	float EnvMapMaskScale = 1.f;
	FString EnvMap;
	/** Lit with a specular highlight at all (false: none, whatever the maps say). */
	bool bSpecularEnabled = true;
	float SpecularMult = 1.f;
	float Smoothness = 1.f;
	/** Eyes (the eye shader flag). */
	bool bEye = false;
	/** Hair (the hair shader flag), or coloured through a greyscale palette (GrayscaleTexture, e.g. the hair colour
	 *  gradient): beards and hairlines of any head part type take the hair colour this way. */
	bool bHair = false;
	bool bGrayscaleToPaletteColor = false;
	FString GrayscaleTexture;
	/** Which row of the palette (GrayscaleTexture) the colour comes from, less (1 - vertex red). */
	float GrayscaleToPaletteScale = 1.f;
	/** Bytes left after the fields this reader knows (Fallout 4 versions; 0 for a fully understood file). */
	int64 UnreadBytes = 0;
};

/**
 * Effect material file (.bgem): unlit, usually blended surfaces such as glow
 * cards, screens, light cones and FX. Layout per public community
 * documentation; checked against the user's real files (see the RealData test).
 */
struct CEDATA_API FEffectMaterialFile
{
	uint32 Version = 0;
	bool bTileU = true;
	bool bTileV = true;
	FVector2f UVOffset = FVector2f::ZeroVector;
	FVector2f UVScale = FVector2f::UnitVector;
	float Alpha = 1.f;
	uint8 AlphaBlendMode = 0;
	/** D3D-style blend factors (as stored). */
	uint32 SourceBlend = 0;
	uint32 DestinationBlend = 0;
	bool bAlphaTest = false;
	uint8 AlphaTestRef = 128;
	bool bZWrite = false;
	bool bTwoSided = false;
	bool bDecal = false;
	bool bRefraction = false;
	float RefractionPower = 0.f;

	FString BaseTexture;
	FString GrayscaleTexture;
	FString NormalTexture;
	/** Environment map (a cube map the surface shines with), its mask (red: where), and strength. */
	FString EnvMapTexture;
	FString EnvMapMaskTexture;
	bool bEnvironmentMapping = false;
	float EnvMapScale = 1.f;

	bool bEffectLighting = false;
	bool bFalloff = false;
	bool bFalloffColor = false;
	bool bGrayscaleToPaletteAlpha = false;
	bool bSoft = false;
	FLinearColor BaseColor = FLinearColor::White;
	float BaseColorScale = 1.f;
	float FalloffStartAngle = 1.f;
	float FalloffStopAngle = 1.f;
	float FalloffStartOpacity = 1.f;
	float FalloffStopOpacity = 1.f;
	float LightingInfluence = 0.f;
	float SoftDepth = 100.f;

	/** Bytes left after the fields this reader knows (0 for a fully understood file). */
	int64 UnreadBytes = 0;
};

namespace CEData
{
	CEDATA_API bool ReadMaterialFile(TConstArrayView64<uint8> Bytes, FMaterialFile& Out, FString& OutError);
	CEDATA_API bool ReadEffectMaterialFile(TConstArrayView64<uint8> Bytes, FEffectMaterialFile& Out, FString& OutError);
}
