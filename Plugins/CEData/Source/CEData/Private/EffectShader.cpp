// SPDX-License-Identifier: MIT
#include "CEData/EffectShader.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/DataPath.h"

using CEData::MakeTag;

namespace EffectShaderDetail
{
	template <typename T>
	T EfshAt(TConstArrayView<uint8> Bytes, int32 Offset, T Default = T())
	{
		if (Offset < 0 || Offset + int32(sizeof(T)) > Bytes.Num()) return Default;
		T V;
		FMemory::Memcpy(&V, Bytes.GetData() + Offset, sizeof(T));
		return V;
	}

	FColor ColorAt(TConstArrayView<uint8> Bytes, int32 Offset)
	{
		return Offset + 4 <= Bytes.Num() ? FColor(Bytes[Offset], Bytes[Offset + 1], Bytes[Offset + 2], Bytes[Offset + 3]) : FColor::White;
	}

	FString TexturePath(const FString& Path)
	{
		if (Path.IsEmpty()) return FString();
		const FString Normalized = CEData::NormalizeDataPath(Path);
		return Normalized.StartsWith(TEXT("textures/")) ? Normalized : TEXT("textures/") + Normalized;
	}

	FEffectShader::FEnvelope Envelope(TConstArrayView<uint8> D, int32 FadeIn, int32 FullRatio)
	{
		// In, full time, out, persistent, pulse amplitude, pulse frequency follow one another; the full ratio is apart.
		FEffectShader::FEnvelope E;
		E.FadeIn = EfshAt<float>(D, FadeIn);
		E.FullTime = EfshAt<float>(D, FadeIn + 4);
		E.FadeOut = EfshAt<float>(D, FadeIn + 8);
		E.Persistent = EfshAt<float>(D, FadeIn + 12);
		E.PulseAmplitude = EfshAt<float>(D, FadeIn + 16);
		E.PulseFrequency = EfshAt<float>(D, FadeIn + 20);
		E.Full = EfshAt<float>(D, FullRatio, 1.f);
		return E;
	}
}

float FEffectShader::FEnvelope::At(float Seconds) const
{
	float A;
	if (Seconds < FadeIn) A = Full * Seconds / FadeIn;
	else if (Seconds < FadeIn + FullTime) A = Full;
	else if (Seconds < FadeIn + FullTime + FadeOut) A = FMath::Lerp(Full, Persistent, (Seconds - FadeIn - FullTime) / FadeOut);
	else A = Persistent;
	if (PulseAmplitude != 0.f && PulseFrequency > 0.f) A += PulseAmplitude * FMath::Sin(Seconds * PulseFrequency * UE_TWO_PI);
	return FMath::Clamp(A, 0.f, 1.f);
}

FLinearColor FEffectShader::FillColorAt(float Seconds) const
{
	auto Key = [this](int32 i) { return FLinearColor(FillColors[i]) * FillColorScales[i]; };
	// Keys at or past their time; between two keys, blended. Keys whose time doesn't advance don't take part.
	int32 Last = 0;
	for (int32 i = 1; i < 3; ++i)
	{
		if (FillColorTimes[i] <= FillColorTimes[Last]) break;
		if (Seconds < FillColorTimes[i])
		{
			const float T = (Seconds - FillColorTimes[Last]) / (FillColorTimes[i] - FillColorTimes[Last]);
			return FMath::Lerp(Key(Last), Key(i), FMath::Clamp(T, 0.f, 1.f));
		}
		Last = i;
	}
	return Key(Last);
}

bool CEData::DecodeEffectShader(const FRecordData& R, FEffectShader& Out)
{
	using namespace EffectShaderDetail;
	if (R.Type != MakeTag("EFSH")) return false;
	Out = FEffectShader();
	Out.FillTexture = TexturePath(R.GetString(MakeTag("ICON")));
	Out.HolesTexture = TexturePath(R.GetString(MakeTag("NAM7")));
	Out.PaletteTexture = TexturePath(R.GetString(MakeTag("NAM8")));
	const TConstArrayView<uint8> D = R.Get(MakeTag("DNAM"));
	// The current layout is 157 bytes; older forms (a particle shader inside) aren't read.
	if (D.Num() < 157) return false;
	Out.SourceBlend = EfshAt<uint32>(D, 0);
	Out.BlendOp = EfshAt<uint32>(D, 4);
	Out.FillColors[0] = ColorAt(D, 12);
	Out.Fill = Envelope(D, 16, 80);
	Out.FillUVSpeed = FVector2f(EfshAt<float>(D, 40), EfshAt<float>(D, 44));
	Out.EdgeFalloff = EfshAt<float>(D, 48, 1.f);
	Out.EdgeColor = ColorAt(D, 52);
	Out.Edge = Envelope(D, 56, 84);
	Out.DestBlend = EfshAt<uint32>(D, 88);
	Out.AmbientSound = R.GetFormKey(MakeTag("DNAM"), 108);
	Out.FillColors[1] = ColorAt(D, 112);
	Out.FillColors[2] = ColorAt(D, 116);
	for (int32 i = 0; i < 3; ++i)
	{
		Out.FillColorScales[i] = EfshAt<float>(D, 121 + i * 4, 1.f);
		Out.FillColorTimes[i] = EfshAt<float>(D, 133 + i * 4);
	}
	Out.Flags = EfshAt<uint32>(D, 145);
	Out.FillUVScale = FVector2f(EfshAt<float>(D, 149, 1.f), EfshAt<float>(D, 153, 1.f));
	return true;
}
