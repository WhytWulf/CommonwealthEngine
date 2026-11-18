// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * An effect shader (EFSH), as the public xEdit definitions lay it out (DNAM of form version 106 on): a membrane drawn
 * over a reference's own meshes (a fill texture, coloured through a palette or by colour keys, and a glow round the
 * silhouette's edges), each fading in, holding, and fading to a persistent level. The particle shader of older forms
 * isn't part of the current layout.
 */
struct CEDATA_API FEffectShader
{
	/** Alpha over time: up over FadeIn to Full, held for FullTime, down over FadeOut to Persistent (kept until stopped). */
	struct CEDATA_API FEnvelope
	{
		float FadeIn = 0.f;
		float FullTime = 0.f;
		float FadeOut = 0.f;
		float Full = 1.f;
		float Persistent = 0.f;
		float PulseAmplitude = 0.f;
		float PulseFrequency = 0.f;
		/** The alpha Seconds after the effect started. */
		float At(float Seconds) const;
	};

	enum EFlags : uint32
	{
		NoMembrane = 1u << 0,
		MembraneGrayscaleColor = 1u << 1,
		MembraneGrayscaleAlpha = 1u << 2,
		EdgeInverse = 1u << 4,
		AffectSkinOnly = 1u << 5,
		IgnoreAlpha = 1u << 6,
		ProjectUVs = 1u << 7,
		Lighting = 1u << 9,
		NoWeapons = 1u << 10,
	};

	/** Data paths (textures/...); empty when not set. */
	FString FillTexture;
	FString HolesTexture;
	FString PaletteTexture;

	/** D3D blend factors (1 zero, 2 one, 5 source alpha, 6 inverse source alpha, ...) and operation. */
	uint32 SourceBlend = 5;
	uint32 DestBlend = 6;
	uint32 BlendOp = 1;

	/** Fill colour keys (sRGB 0-255) with their scales and times. */
	FColor FillColors[3] = { FColor::White, FColor::White, FColor::White };
	float FillColorScales[3] = { 1.f, 1.f, 1.f };
	float FillColorTimes[3] = { 0.f, 0.f, 0.f };
	FEnvelope Fill;
	FVector2f FillUVSpeed = FVector2f::ZeroVector;
	FVector2f FillUVScale = FVector2f(1.f, 1.f);

	FColor EdgeColor = FColor::White;
	float EdgeFalloff = 1.f;
	FEnvelope Edge;

	FFormKey AmbientSound;
	uint32 Flags = 0;

	/** Added rather than blended over (destination factor one). */
	bool IsAdditive() const { return DestBlend == 2; }
	/** The fill colour Seconds into the effect (between the keys by their times). */
	FLinearColor FillColorAt(float Seconds) const;
};

namespace CEData
{
	CEDATA_API bool DecodeEffectShader(const FRecordData& Record, FEffectShader& Out);
}
