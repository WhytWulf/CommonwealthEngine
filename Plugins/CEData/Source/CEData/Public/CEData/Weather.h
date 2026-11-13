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

	enum EFlags : uint8 { Pleasant = 0x1, Cloudy = 0x2, Rainy = 0x4, Snow = 0x8 };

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
	FCloudLayer Clouds[NumCloudLayers];
	FFormKey ImageSpaces[NumTimes];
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
