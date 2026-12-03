// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * Climate (CLMT): which weathers a worldspace gets and how often, and when the sun rises and sets.
 * Layout from xEdit's FO4 definitions.
 */
struct CEDATA_API FClimate
{
	struct FEntry
	{
		FFormKey Weather;
		int32 Chance = 0;
		/** Optional global (GLOB) whose value is the chance instead (weather mods such as NAC set their odds this way). */
		FFormKey Global;
	};
	FString EditorId;
	TArray<FEntry> Weathers;
	/** TNAM: hours (the record stores 10-minute steps). */
	float SunriseBegin = 6.f;
	float SunriseEnd = 8.f;
	float SunsetBegin = 18.f;
	float SunsetEnd = 20.f;
	uint8 Volatility = 0;
	FString SunTexture;
	FString SunGlareTexture;
};

/** The eight times of day a weather has colours for, in the record's order. */
enum class EWeatherTime : uint8 { Sunrise, Day, Sunset, Night, EarlySunrise, LateSunrise, EarlySunset, LateSunset, Num };

/** NAM0 colour components, in the record's order. */
enum class EWeatherColor : uint8
{
	SkyUpper, FogNear, Unknown, Ambient, Sunlight, Sun, Stars, SkyLower, Horizon, EffectLighting,
	CloudLodDiffuse, CloudLodAmbient, FogFar, SkyStatics, WaterMultiplier, SunGlare, MoonGlare, FogNearHigh, FogFarHigh, Num
};

/** Weather (WTHR): sky, light, fog, ambient and cloud colours per time of day. Colours are sRGB bytes. */
struct CEDATA_API FWeather
{
	static constexpr int32 NumTimes = int32(EWeatherTime::Num);
	static constexpr int32 NumColors = int32(EWeatherColor::Num);
	static constexpr int32 NumCloudLayers = 32;

	/** Thunder: set on every storm weather in the vanilla and NAC data and on no calm one (our reading; not documented). */
	enum EFlags : uint8 { Pleasant = 0x1, Cloudy = 0x2, Rainy = 0x4, Snow = 0x8, Thunder = 0x10 };

	struct FFog
	{
		float Near = 0.f;
		float Far = 100000.f;
		float Power = 1.f;
		float Max = 1.f;
	};

	struct FCloudLayer
	{
		/** Normalised data path; empty = no layer. */
		FString Texture;
		bool bEnabled = false;
		FColor Colors[NumTimes];
		float Alphas[NumTimes] = {};
		/** Scroll speed (QNAM x, RNAM y), in the game's units: (byte - 127) / 1270. */
		FVector2f Speed = FVector2f::ZeroVector;
	};

	FString EditorId;
	FColor Colors[NumColors][NumTimes];
	FFog DayFog;
	FFog NightFog;
	/** DALC per time of day: the six face colours (game axes +X -X +Y -Y +Z -Z), then specular. */
	FColor DirectionalAmbient[NumTimes][6];
	uint8 Flags = 0;
	/** DATA: wind speed 0..1, transition speed byte. */
	float WindSpeed = 0.f;
	uint8 TransitionDelta = 0;
	/** Where in a transition this weather's precipitation starts (fading in) and the previous one's stops, 0..1. */
	float PrecipitationFadeIn = 1.f;
	float PrecipitationFadeOut = 1.f;
	/** Wind direction in degrees (0 = north, clockwise) and its random range. */
	float WindDirection = 0.f;
	float WindDirectionRange = 0.f;
	/** DATA: lightning fade points in a transition (as for precipitation), frequency byte (255 = rarest, 15 = most often;
	 * UESP), colour. */
	float LightningFadeIn = 1.f;
	float LightningFadeOut = 1.f;
	uint8 LightningFrequency = 255;
	FColor LightningColor = FColor::Black;
	/** MNAM: shader particle geometry (SPGD) for rain, snow, ash; null = none. */
	FFormKey Precipitation;
	FCloudLayer Clouds[NumCloudLayers];
	FFormKey ImageSpaces[NumTimes];
	/** God rays (WGDR -> GDRY) for each time of day, as ImageSpaces; null where the weather names none. */
	FFormKey GodRays[NumTimes];
	/** SNAM: what it sounds like (a SNDR or SOUN), by kind: 0 default, 1 precipitation, 2 wind, 3 thunder. */
	struct FSound
	{
		FFormKey Sound;
		uint32 Type = 0;
	};
	TArray<FSound> Sounds;
};

/** Shader particle geometry (SPGD): precipitation drawn in a box that follows the camera. Game units. */
/** A god rays record (GDRY): how the sun's light scatters in the air for a weather and time of day. Colours linear. */
struct CEDATA_API FGodRays
{
	FString EditorId;
	FLinearColor BackColor = FLinearColor::White;
	FLinearColor ForwardColor = FLinearColor::White;
	FLinearColor AirColor = FLinearColor::White;
	float Intensity = 1.f;
	float AirScale = 3.f;
	float BackScale = 2.f;
	float ForwardScale = 4.f;
	float BackPhase = 0.f;
	float ForwardPhase = 0.75f;
	/** Blends towards To by T (0..1), every field. */
	FGodRays Lerp(const FGodRays& To, float T) const;
};

struct CEDATA_API FPrecipitation
{
	enum class EType : uint8 { Rain = 0, Snow = 1 };
	FString EditorId;
	/** Fall speed, units per second. */
	float Gravity = 0.f;
	/** Swirl speed (snow, ash), radians per second, and its radius range. */
	float RotationVelocity = 0.f;
	float SwirlMin = 0.f;
	float SwirlMax = 0.f;
	float SizeX = 1.f;
	float SizeY = 1.f;
	/** Texture atlas grid. */
	int32 SubTexturesX = 1;
	int32 SubTexturesY = 1;
	EType Type = EType::Rain;
	/** Edge of the box round the camera. */
	float BoxSize = 1000.f;
	float Density = 1.f;
	/** MNAM: effect material (.bgem), normalised data path. */
	FString Material;
};

/** A weather's values at one moment: linear colours, blended between its time-of-day slots. */
struct CEDATA_API FWeatherSample
{
	FLinearColor Colors[FWeather::NumColors];
	FWeather::FFog Fog;
	FLinearColor DirectionalAmbient[6];
	FLinearColor CloudColors[FWeather::NumCloudLayers];
	float CloudAlphas[FWeather::NumCloudLayers] = {};
	/** 0 by day, 1 at night (fog and stars follow this). */
	float Night = 0.f;

	static FWeatherSample Lerp(const FWeatherSample& A, const FWeatherSample& B, float T);
};

namespace CEData
{
	CEDATA_API bool DecodeClimate(const FRecordData& Record, FClimate& Out);
	CEDATA_API bool DecodeWeather(const FRecordData& Record, FWeather& Out);
	/** A global variable's value (GLOB FLTV). */
	CEDATA_API bool DecodeGlobal(const FRecordData& Record, float& Out);
	CEDATA_API bool DecodePrecipitation(const FRecordData& Record, FPrecipitation& Out);
	/** A GDRY record's DATA (15 floats: back colour, forward colour, intensity, air/back/forward scales, back phase,
	 *  air colour, forward phase). */
	CEDATA_API bool DecodeGodRays(const FRecordData& Record, FGodRays& Out);
	/**
	 * How much of each weather's precipitation shows Blend (0..1) of the way through a transition from Previous to
	 * Current: the new one fades in from its fade-in point to the end, the old one fades out up to its fade-out point.
	 */
	CEDATA_API void PrecipitationAmounts(const FWeather* Previous, const FWeather& Current, float Blend, float& OutPrevious, float& OutCurrent);
	/** The same for lightning (weathers with the Thunder flag, a frequency below 255 and a lightning colour). */
	CEDATA_API void LightningAmounts(const FWeather* Previous, const FWeather& Current, float Blend, float& OutPrevious, float& OutCurrent);

	/** Mean seconds between flashes for a weather's frequency byte (our curve: 15 -> 1.5 s, doubling every 50); 0 = none. */
	CEDATA_API float LightningInterval(const FWeather& Weather, float Scale = 1.f);
	/**
	 * Flash brightness (0..1) at Time seconds for flashes every Interval seconds on average. Deterministic from the
	 * time, so every player sees the same flashes from the shared clock. OutDirection: from the flash towards the
	 * ground point (game axes), coming from high in the sky.
	 */
	CEDATA_API float LightningFlash(double Time, float Interval, FVector3f& OutDirection);

	/**
	 * The two time-of-day slots around Hour (0..24) and how far between them (0 = A, 1 = B).
	 * Keyframes, from the climate's sunrise and sunset windows (the game doesn't document where each slot
	 * sits, so this is our choice): night until sunrise begins, early sunrise / sunrise / late sunrise at a
	 * quarter, half and three quarters of the way through it, day from when it ends; mirrored for sunset.
	 */
	CEDATA_API void WeatherTimeBlend(const FClimate& Climate, float Hour, EWeatherTime& OutA, EWeatherTime& OutB, float& OutT);
	CEDATA_API FWeatherSample SampleWeather(const FWeather& Weather, const FClimate& Climate, float Hour);

	/**
	 * Direction towards the sun in game axes (X east, Y north, Z up): rises due east halfway through sunrise,
	 * highest at midday (TiltDegrees from the zenith towards the south), sets due west halfway through sunset,
	 * and goes round below the horizon at night.
	 */
	CEDATA_API FVector3f SunDirection(const FClimate& Climate, float Hour, float TiltDegrees);

	/** A climate weather picked by chance with Random in [0, 1); INDEX_NONE if the list is empty. */
	CEDATA_API int32 PickWeather(const FClimate& Climate, float Random);
}
