// SPDX-License-Identifier: MIT
#include "CEData/Weather.h"

#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "CEData/DataPath.h"

using namespace CEData;

namespace
{
	FColor ReadRgb(TConstArrayView<uint8> Bytes, int32 Offset)
	{
		return Offset + 3 <= Bytes.Num() ? FColor(Bytes[Offset], Bytes[Offset + 1], Bytes[Offset + 2]) : FColor::Black;
	}

	float ReadFloat(TConstArrayView<uint8> Bytes, int32 Offset, float Default)
	{
		float V = Default;
		if (Offset + 4 <= Bytes.Num())
		{
			FMemory::Memcpy(&V, Bytes.GetData() + Offset, 4);
		}
		return V;
	}

	float Wrap24(float Hour)
	{
		return FMath::Fmod(FMath::Fmod(Hour, 24.f) + 24.f, 24.f);
	}
}

bool CEData::DecodeClimate(const FRecordData& R, FClimate& Out)
{
	Out = FClimate();
	if (R.Type != MakeTag("CLMT"))
	{
		return false;
	}
	Out.EditorId = R.GetString(MakeTag("EDID"));
	// WLST: (weather, chance, global) triples.
	const TConstArrayView<uint8> List = R.Get(MakeTag("WLST"));
	for (int32 Offset = 0; Offset + 12 <= List.Num(); Offset += 12)
	{
		FClimate::FEntry& Entry = Out.Weathers.AddDefaulted_GetRef();
		Entry.Weather = R.GetFormKey(MakeTag("WLST"), Offset);
		R.Read(MakeTag("WLST"), Offset + 4, Entry.Chance);
		Entry.Global = R.GetFormKey(MakeTag("WLST"), Offset + 8);
	}
	// TNAM: sunrise begin/end, sunset begin/end (10-minute steps), volatility, moons.
	const TConstArrayView<uint8> Times = R.Get(MakeTag("TNAM"));
	if (Times.Num() >= 5)
	{
		Out.SunriseBegin = Times[0] / 6.f;
		Out.SunriseEnd = Times[1] / 6.f;
		Out.SunsetBegin = Times[2] / 6.f;
		Out.SunsetEnd = Times[3] / 6.f;
		Out.Volatility = Times[4];
	}
	if (const FString Sun = R.GetString(MakeTag("FNAM")); !Sun.IsEmpty())
	{
		Out.SunTexture = NormalizeDataPath(TEXT("textures/") + Sun);
	}
	if (const FString Glare = R.GetString(MakeTag("GNAM")); !Glare.IsEmpty())
	{
		Out.SunGlareTexture = NormalizeDataPath(TEXT("textures/") + Glare);
	}
	return true;
}

bool CEData::DecodeGlobal(const FRecordData& R, float& Out)
{
	return R.Type == MakeTag("GLOB") && R.Read(MakeTag("FLTV"), 0, Out);
}

bool CEData::DecodeGodRays(const FRecordData& R, FGodRays& Out)
{
	if (R.Type != MakeTag("GDRY")) return false;
	Out = FGodRays();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	const TConstArrayView<uint8> D = R.Get(MakeTag("DATA"));
	if (D.Num() < 15 * 4) return false;
	auto F = [&](int32 i, float Default) { return ReadFloat(D, i * 4, Default); };
	auto Color = [&](int32 i) { return FLinearColor(F(i, 1.f), F(i + 1, 1.f), F(i + 2, 1.f)); };
	Out.BackColor = Color(0);
	Out.ForwardColor = Color(3);
	Out.Intensity = F(6, 1.f);
	Out.AirScale = F(7, 3.f);
	Out.BackScale = F(8, 2.f);
	Out.ForwardScale = F(9, 4.f);
	Out.BackPhase = F(10, 0.f);
	Out.AirColor = Color(11);
	Out.ForwardPhase = F(14, 0.75f);
	return true;
}

FGodRays FGodRays::Lerp(const FGodRays& To, float T) const
{
	FGodRays Out = *this;
	Out.BackColor = FMath::Lerp(BackColor, To.BackColor, T);
	Out.ForwardColor = FMath::Lerp(ForwardColor, To.ForwardColor, T);
	Out.AirColor = FMath::Lerp(AirColor, To.AirColor, T);
	Out.Intensity = FMath::Lerp(Intensity, To.Intensity, T);
	Out.AirScale = FMath::Lerp(AirScale, To.AirScale, T);
	Out.BackScale = FMath::Lerp(BackScale, To.BackScale, T);
	Out.ForwardScale = FMath::Lerp(ForwardScale, To.ForwardScale, T);
	Out.BackPhase = FMath::Lerp(BackPhase, To.BackPhase, T);
	Out.ForwardPhase = FMath::Lerp(ForwardPhase, To.ForwardPhase, T);
	return Out;
}

bool CEData::DecodePrecipitation(const FRecordData& R, FPrecipitation& Out)
{
	Out = FPrecipitation();
	if (R.Type != MakeTag("SPGD"))
	{
		return false;
	}
	Out.EditorId = R.GetString(MakeTag("EDID"));
	// DATA: twelve 8-byte entries, each a value then 4 unused bytes: gravity velocity, rotation velocity, size X,
	// size Y, centre offset min, centre offset max, initial rotation range, subtextures X (int), subtextures Y (int),
	// type (int: 0 rain, 1 snow), box size (int), density.
	constexpr uint32 DATA = MakeTag("DATA");
	if (R.Get(DATA).Num() < 96)
	{
		return false;
	}
	uint32 SubX = 1, SubY = 1, Type = 0, Box = 1000;
	R.Read(DATA, 0, Out.Gravity);
	R.Read(DATA, 8, Out.RotationVelocity);
	R.Read(DATA, 16, Out.SizeX);
	R.Read(DATA, 24, Out.SizeY);
	R.Read(DATA, 32, Out.SwirlMin);
	R.Read(DATA, 40, Out.SwirlMax);
	R.Read(DATA, 56, SubX);
	R.Read(DATA, 64, SubY);
	R.Read(DATA, 72, Type);
	R.Read(DATA, 80, Box);
	R.Read(DATA, 88, Out.Density);
	Out.SubTexturesX = FMath::Clamp(int32(SubX), 1, 16);
	Out.SubTexturesY = FMath::Clamp(int32(SubY), 1, 16);
	Out.Type = Type == 1 ? FPrecipitation::EType::Snow : FPrecipitation::EType::Rain;
	Out.BoxSize = FMath::Clamp(float(Box), 50.f, 10000.f);
	const FString Material = R.GetString(MakeTag("MNAM"));
	Out.Material = Material.IsEmpty() ? FString() : NormalizeDataPath(TEXT("materials/") + Material);
	return true;
}

namespace
{
	/** A weather effect during a transition: the new one fades in from Start to the end, the old one out until End. */
	void TransitionAmounts(bool bPrevious, float End, bool bCurrent, float Start, bool bFading, float Blend, float& OutPrevious, float& OutCurrent)
	{
		Blend = FMath::Clamp(Blend, 0.f, 1.f);
		OutCurrent = bCurrent ? 1.f : 0.f;
		OutPrevious = 0.f;
		if (!bFading || Blend >= 1.f)
		{
			return;
		}
		if (bCurrent)
		{
			Start = FMath::Min(Start, 0.99f);
			OutCurrent = FMath::Clamp((Blend - Start) / (1.f - Start), 0.f, 1.f);
		}
		if (bPrevious)
		{
			OutPrevious = FMath::Clamp(1.f - Blend / FMath::Max(End, 0.01f), 0.f, 1.f);
		}
	}

	bool HasLightning(const FWeather& W)
	{
		return (W.Flags & FWeather::Thunder) && W.LightningFrequency < 255 && (W.LightningColor.R | W.LightningColor.G | W.LightningColor.B) != 0;
	}

	uint32 Hash(uint64 X)
	{
		X ^= X >> 33; X *= 0xff51afd7ed558ccdull; X ^= X >> 33; X *= 0xc4ceb9fe1a85ec53ull; X ^= X >> 33;
		return uint32(X);
	}
}

void CEData::PrecipitationAmounts(const FWeather* Previous, const FWeather& Current, float Blend, float& OutPrevious, float& OutCurrent)
{
	const bool bFading = Previous && Previous != &Current;
	TransitionAmounts(bFading && !Previous->Precipitation.IsNull(), bFading ? Previous->PrecipitationFadeOut : 1.f,
		!Current.Precipitation.IsNull(), Current.PrecipitationFadeIn, bFading, Blend, OutPrevious, OutCurrent);
}

void CEData::LightningAmounts(const FWeather* Previous, const FWeather& Current, float Blend, float& OutPrevious, float& OutCurrent)
{
	const bool bFading = Previous && Previous != &Current;
	TransitionAmounts(bFading && HasLightning(*Previous), bFading ? Previous->LightningFadeOut : 1.f,
		HasLightning(Current), Current.LightningFadeIn, bFading, Blend, OutPrevious, OutCurrent);
}

float CEData::LightningInterval(const FWeather& Weather, float Scale)
{
	if (!HasLightning(Weather))
	{
		return 0.f;
	}
	const float Frequency = FMath::Max(15.f, float(Weather.LightningFrequency));
	return 1.5f * FMath::Pow(2.f, (Frequency - 15.f) / 50.f) * FMath::Max(Scale, 0.01f);
}

float CEData::LightningFlash(double Time, float Interval, FVector3f& OutDirection)
{
	OutDirection = FVector3f(0, 0, -1);
	if (Interval <= 0.f)
	{
		return 0.f;
	}
	// One chance of a flash per slot of Interval seconds, at a hashed moment in it (look one slot back too, so a
	// flash late in a slot isn't cut off). Each flash: a few quick strokes, each decaying fast.
	const int64 Slot = int64(FMath::FloorToDouble(Time / Interval));
	float Brightness = 0.f;
	for (int64 s = Slot - 1; s <= Slot; ++s)
	{
		const uint32 H = Hash(uint64(s) * 0x9E3779B97F4A7C15ull + 0x1234567ull);
		if ((H & 0xFF) < 40) continue; // some slots stay dark, so flashes aren't evenly spaced
		const double Start = (double(s) + ((H >> 8) & 0xFFFF) / 65536.0 * 0.85) * Interval;
		const double T = Time - Start;
		if (T < 0.0 || T > 1.0) continue;
		static const float Strokes[3][2] = { { 0.f, 1.f }, { 0.09f, 0.55f }, { 0.22f, 0.8f } };
		const int32 NumStrokes = 1 + int32((H >> 24) % 3);
		float B = 0.f;
		for (int32 k = 0; k < NumStrokes; ++k)
		{
			const double Dt = T - Strokes[k][0];
			if (Dt >= 0.0) B = FMath::Max(B, Strokes[k][1] * float(FMath::Exp(-Dt * 14.0)));
		}
		if (B > Brightness)
		{
			Brightness = B;
			const float Yaw = float((H >> 4) % 3600) * (UE_PI / 1800.f);
			const float Elevation = FMath::DegreesToRadians(35.f + float((H >> 12) % 40));
			OutDirection = -FVector3f(FMath::Cos(Elevation) * FMath::Sin(Yaw), FMath::Cos(Elevation) * FMath::Cos(Yaw), FMath::Sin(Elevation));
		}
	}
	return FMath::Clamp(Brightness, 0.f, 1.f);
}

bool CEData::DecodeWeather(const FRecordData& R, FWeather& Out)
{
	Out = FWeather();
	if (R.Type != MakeTag("WTHR"))
	{
		return false;
	}
	Out.EditorId = R.GetString(MakeTag("EDID"));
	for (int32 i = 0, n = R.Count(MakeTag("SNAM")); i < n; ++i)
	{
		const TConstArrayView<uint8> S = R.Get(MakeTag("SNAM"), i);
		if (S.Num() < 8) continue;
		uint32 Id = 0, Type = 0;
		FMemory::Memcpy(&Id, S.GetData(), 4);
		FMemory::Memcpy(&Type, S.GetData() + 4, 4);
		const FFormKey Sound = R.ResolveFormId(Id);
		if (!Sound.IsNull()) Out.Sounds.Add({ Sound, Type });
	}

	// NAM0: each colour component for each time of day (RGBA bytes).
	const TConstArrayView<uint8> Colors = R.Get(MakeTag("NAM0"));
	for (int32 c = 0; c < FWeather::NumColors; ++c)
	{
		for (int32 t = 0; t < FWeather::NumTimes; ++t)
		{
			Out.Colors[c][t] = ReadRgb(Colors, (c * FWeather::NumTimes + t) * 4);
		}
	}

	// FNAM: day near/far, night near/far, day/night power, day/night max (then height fog values).
	const TConstArrayView<uint8> Fog = R.Get(MakeTag("FNAM"));
	Out.DayFog.Near = ReadFloat(Fog, 0, Out.DayFog.Near);
	Out.DayFog.Far = ReadFloat(Fog, 4, Out.DayFog.Far);
	Out.NightFog.Near = ReadFloat(Fog, 8, Out.NightFog.Near);
	Out.NightFog.Far = ReadFloat(Fog, 12, Out.NightFog.Far);
	Out.DayFog.Power = ReadFloat(Fog, 16, Out.DayFog.Power);
	Out.NightFog.Power = ReadFloat(Fog, 20, Out.NightFog.Power);
	Out.DayFog.Max = ReadFloat(Fog, 24, Out.DayFog.Max);
	Out.NightFog.Max = ReadFloat(Fog, 28, Out.NightFog.Max);

	// DALC: one per time of day; six face colours, specular, fresnel power.
	for (int32 t = 0; t < FWeather::NumTimes; ++t)
	{
		const TConstArrayView<uint8> Dalc = R.Get(MakeTag("DALC"), t);
		for (int32 f = 0; f < 6; ++f)
		{
			Out.DirectionalAmbient[t][f] = ReadRgb(Dalc, f * 4);
		}
	}

	// DATA: wind speed, 2 unknown, transition delta, ..., flags at 11.
	const TConstArrayView<uint8> Data = R.Get(MakeTag("DATA"));
	if (Data.Num() >= 12)
	{
		Out.WindSpeed = Data[0] / 255.f;
		Out.TransitionDelta = Data[3];
		Out.Flags = Data[11];
		Out.PrecipitationFadeIn = Data[6] / 255.f;
		Out.PrecipitationFadeOut = Data[7] / 255.f;
		Out.LightningFadeIn = Data[8] / 255.f;
		Out.LightningFadeOut = Data[9] / 255.f;
		Out.LightningFrequency = Data[10];
	}
	if (Data.Num() >= 15)
	{
		Out.LightningColor = FColor(Data[12], Data[13], Data[14]);
	}
	if (Data.Num() >= 18)
	{
		Out.WindDirection = Data[16] * 360.f / 256.f;
		Out.WindDirectionRange = Data[17] * 180.f / 256.f;
	}
	Out.Precipitation = R.GetFormKey(MakeTag("MNAM"));

	// Cloud layers: textures 00TX..O0TX ('0' + layer), NAM1 = disabled-layer bits, PNAM colours,
	// JNAM alphas (both layer-major, eight times each), QNAM / RNAM speeds.
	uint32 Disabled = 0;
	R.Read(MakeTag("NAM1"), 0, Disabled);
	const TConstArrayView<uint8> CloudColors = R.Get(MakeTag("PNAM"));
	const TConstArrayView<uint8> CloudAlphas = R.Get(MakeTag("JNAM"));
	const TConstArrayView<uint8> SpeedX = R.Get(MakeTag("QNAM"));
	const TConstArrayView<uint8> SpeedY = R.Get(MakeTag("RNAM"));
	for (int32 l = 0; l < FWeather::NumCloudLayers; ++l)
	{
		FWeather::FCloudLayer& Layer = Out.Clouds[l];
		const char TagText[5] = { char('0' + l), '0', 'T', 'X', 0 };
		const FString Texture = R.GetString(MakeTag(TagText));
		if (!Texture.IsEmpty())
		{
			Layer.Texture = NormalizeDataPath(TEXT("textures/") + Texture);
		}
		Layer.bEnabled = !Layer.Texture.IsEmpty() && (Disabled & (1u << l)) == 0;
		for (int32 t = 0; t < FWeather::NumTimes; ++t)
		{
			Layer.Colors[t] = ReadRgb(CloudColors, (l * FWeather::NumTimes + t) * 4);
			Layer.Alphas[t] = ReadFloat(CloudAlphas, (l * FWeather::NumTimes + t) * 4, 0.f);
		}
		Layer.Speed = FVector2f(l < SpeedX.Num() ? (SpeedX[l] - 127) / 1270.f : 0.f, l < SpeedY.Num() ? (SpeedY[l] - 127) / 1270.f : 0.f);
	}

	for (int32 t = 0; t < FWeather::NumTimes; ++t)
	{
		Out.ImageSpaces[t] = R.GetFormKey(MakeTag("IMSP"), t * 4);
		if (R.Get(MakeTag("WGDR")).Num() >= (t + 1) * 4) Out.GodRays[t] = R.GetFormKey(MakeTag("WGDR"), t * 4);
	}
	return true;
}

void CEData::WeatherTimeBlend(const FClimate& C, float Hour, EWeatherTime& OutA, EWeatherTime& OutB, float& OutT)
{
	using T = EWeatherTime;
	const float RiseLength = FMath::Max(C.SunriseEnd - C.SunriseBegin, 0.01f);
	const float SetLength = FMath::Max(C.SunsetEnd - C.SunsetBegin, 0.01f);
	struct FKey { float Hour; T Time; };
	const FKey Keys[] = {
		{ C.SunriseBegin, T::Night },
		{ C.SunriseBegin + RiseLength * 0.25f, T::EarlySunrise },
		{ C.SunriseBegin + RiseLength * 0.5f, T::Sunrise },
		{ C.SunriseBegin + RiseLength * 0.75f, T::LateSunrise },
		{ C.SunriseEnd, T::Day },
		{ C.SunsetBegin, T::Day },
		{ C.SunsetBegin + SetLength * 0.25f, T::EarlySunset },
		{ C.SunsetBegin + SetLength * 0.5f, T::Sunset },
		{ C.SunsetBegin + SetLength * 0.75f, T::LateSunset },
		{ C.SunsetEnd, T::Night },
	};
	constexpr int32 NumKeys = UE_ARRAY_COUNT(Keys);
	const float H = Wrap24(Hour);
	if (H < Keys[0].Hour || H >= Keys[NumKeys - 1].Hour)
	{
		OutA = OutB = T::Night;
		OutT = 0.f;
		return;
	}
	for (int32 k = 0; k + 1 < NumKeys; ++k)
	{
		if (H < Keys[k + 1].Hour)
		{
			OutA = Keys[k].Time;
			OutB = Keys[k + 1].Time;
			const float Span = Keys[k + 1].Hour - Keys[k].Hour;
			OutT = Span > 0.f ? (H - Keys[k].Hour) / Span : 0.f;
			return;
		}
	}
	OutA = OutB = T::Night;
	OutT = 0.f;
}

FWeatherSample FWeatherSample::Lerp(const FWeatherSample& A, const FWeatherSample& B, float T)
{
	FWeatherSample Out;
	for (int32 c = 0; c < FWeather::NumColors; ++c) Out.Colors[c] = FMath::Lerp(A.Colors[c], B.Colors[c], T);
	for (int32 f = 0; f < 6; ++f) Out.DirectionalAmbient[f] = FMath::Lerp(A.DirectionalAmbient[f], B.DirectionalAmbient[f], T);
	for (int32 l = 0; l < FWeather::NumCloudLayers; ++l)
	{
		Out.CloudColors[l] = FMath::Lerp(A.CloudColors[l], B.CloudColors[l], T);
		Out.CloudAlphas[l] = FMath::Lerp(A.CloudAlphas[l], B.CloudAlphas[l], T);
	}
	Out.Fog.Near = FMath::Lerp(A.Fog.Near, B.Fog.Near, T);
	Out.Fog.Far = FMath::Lerp(A.Fog.Far, B.Fog.Far, T);
	Out.Fog.Power = FMath::Lerp(A.Fog.Power, B.Fog.Power, T);
	Out.Fog.Max = FMath::Lerp(A.Fog.Max, B.Fog.Max, T);
	Out.Night = FMath::Lerp(A.Night, B.Night, T);
	return Out;
}

FWeatherSample CEData::SampleWeather(const FWeather& W, const FClimate& Climate, float Hour)
{
	EWeatherTime A, B;
	float T;
	WeatherTimeBlend(Climate, Hour, A, B, T);
	auto Night = [](EWeatherTime Time)
	{
		switch (Time)
		{
		case EWeatherTime::Night: return 1.f;
		case EWeatherTime::EarlySunrise: case EWeatherTime::LateSunset: return 0.75f;
		case EWeatherTime::Sunrise: case EWeatherTime::Sunset: return 0.5f;
		case EWeatherTime::LateSunrise: case EWeatherTime::EarlySunset: return 0.25f;
		default: return 0.f;
		}
	};
	auto At = [&](EWeatherTime Time)
	{
		const int32 t = int32(Time);
		FWeatherSample S;
		for (int32 c = 0; c < FWeather::NumColors; ++c) S.Colors[c] = FLinearColor::FromSRGBColor(W.Colors[c][t]);
		for (int32 f = 0; f < 6; ++f) S.DirectionalAmbient[f] = FLinearColor::FromSRGBColor(W.DirectionalAmbient[t][f]);
		for (int32 l = 0; l < FWeather::NumCloudLayers; ++l)
		{
			S.CloudColors[l] = FLinearColor::FromSRGBColor(W.Clouds[l].Colors[t]);
			S.CloudAlphas[l] = W.Clouds[l].bEnabled ? W.Clouds[l].Alphas[t] : 0.f;
		}
		S.Night = Night(Time);
		// Fog has only day and night values: blend them by how far into the night this slot is.
		S.Fog.Near = FMath::Lerp(W.DayFog.Near, W.NightFog.Near, S.Night);
		S.Fog.Far = FMath::Lerp(W.DayFog.Far, W.NightFog.Far, S.Night);
		S.Fog.Power = FMath::Lerp(W.DayFog.Power, W.NightFog.Power, S.Night);
		S.Fog.Max = FMath::Lerp(W.DayFog.Max, W.NightFog.Max, S.Night);
		return S;
	};
	return FWeatherSample::Lerp(At(A), At(B), T);
}

FVector3f CEData::SunDirection(const FClimate& C, float Hour, float TiltDegrees)
{
	const float Rise = (C.SunriseBegin + C.SunriseEnd) * 0.5f;
	const float Set = FMath::Max((C.SunsetBegin + C.SunsetEnd) * 0.5f, Rise + 0.1f);
	const float Day = Set - Rise;
	// Angle round the sun's circle: 0 at sunrise (east), pi at sunset (west), 2 pi at the next sunrise.
	const float SinceRise = Wrap24(Hour - Rise);
	const float Angle = SinceRise < Day ? PI * SinceRise / Day : PI + PI * (SinceRise - Day) / FMath::Max(24.f - Day, 0.1f);
	const float Tilt = FMath::DegreesToRadians(TiltDegrees);
	const float S = FMath::Sin(Angle);
	return FVector3f(FMath::Cos(Angle), -S * FMath::Sin(Tilt), S * FMath::Cos(Tilt));
}

int32 CEData::PickWeather(const FClimate& Climate, float Random)
{
	int32 Total = 0;
	for (const FClimate::FEntry& Entry : Climate.Weathers) Total += FMath::Max(Entry.Chance, 0);
	if (Climate.Weathers.Num() == 0)
	{
		return INDEX_NONE;
	}
	if (Total <= 0)
	{
		return 0;
	}
	int32 Roll = FMath::Clamp(int32(Random * Total), 0, Total - 1);
	for (int32 i = 0; i < Climate.Weathers.Num(); ++i)
	{
		Roll -= FMath::Max(Climate.Weathers[i].Chance, 0);
		if (Roll < 0)
		{
			return i;
		}
	}
	return Climate.Weathers.Num() - 1;
}
