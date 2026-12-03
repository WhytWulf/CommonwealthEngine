// SPDX-License-Identifier: MIT
// Unreal's sky outdoors (ce.Sky.Mode 1 and 2, the Sky setting), driven by the weather records: Unreal's sky atmosphere
// draws the sky's colour, the sun's disc and the light through the air, tinted and hazed by the weather's sky colours
// and cloud cover; the weather's own painted cloud layers and stars lie over it on the dome (see-through elsewhere);
// with mode 2, Unreal's volumetric clouds below them, as much of the sky covered as the weather's layers cover, coloured
// by them and drifting on the weather's wind. A weather mod (NAC, ...) changes those records, so the sky follows it.
// Mode 0 is the game's sky dome alone (ApplySky). The game's distance fog, sky light and sunlight stay as they were.

#include "CEWorld/CEExteriorActor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "CEWorld/CEWorldLog.h"
#include "Engine/Texture.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"

namespace
{
	TAutoConsoleVariable<int32> CVarSkyMode(TEXT("ce.Sky.Mode"), 0,
		TEXT("Outdoor sky: 0 the game's sky dome; 1 Unreal's sky atmosphere with the weather's painted clouds; 2 that and Unreal's volumetric clouds (costly)."));
	TAutoConsoleVariable<float> CVarAtmosphereGain(TEXT("ce.Sky.AtmosphereGain"), 15.f,
		TEXT("Unreal sky: how bright the atmosphere is drawn for the weather's sky brightness."));
	TAutoConsoleVariable<float> CVarAtmosphereTint(TEXT("ce.Sky.AtmosphereTint"), 0.8f,
		TEXT("Unreal sky: how far the atmosphere's colour is pulled to the weather's sky colour (0: Unreal's own blue)."));
	TAutoConsoleVariable<float> CVarPaintedUnderVolumetric(TEXT("ce.Sky.PaintedCloudsOverVolumetric"), 0.35f,
		TEXT("With volumetric clouds: how much of the weather's painted cloud layers still show above them."));
	TAutoConsoleVariable<float> CVarCloudDensity(TEXT("ce.Sky.VolumetricCloudDensity"), 0.008f, TEXT("Volumetric clouds' density (Unreal's cloud material's; more in rain)."));
	TAutoConsoleVariable<float> CVarCloudCoverClear(TEXT("ce.Sky.VolumetricCloudCoverClear"), -0.6f,
		TEXT("Volumetric clouds: Unreal's cloud material coverage for a clear sky (the weather's cover runs from this to ...Overcast)."));
	TAutoConsoleVariable<float> CVarCloudCoverOvercast(TEXT("ce.Sky.VolumetricCloudCoverOvercast"), 0.5f,
		TEXT("Volumetric clouds: Unreal's cloud material coverage for a fully overcast sky."));
	TAutoConsoleVariable<float> CVarCloudBottom(TEXT("ce.Sky.VolumetricCloudBottom"), 1.2f, TEXT("Volumetric cloud layer's bottom (km above the ground)."));
	TAutoConsoleVariable<float> CVarCloudHeight(TEXT("ce.Sky.VolumetricCloudHeight"), 2.5f, TEXT("Volumetric cloud layer's thickness (km)."));
	TAutoConsoleVariable<float> CVarCloudQuality(TEXT("ce.Sky.VolumetricCloudQuality"), 0.5f,
		TEXT("Volumetric clouds' samples along a view (1 Unreal's default; lower is cheaper and noisier)."));
	TAutoConsoleVariable<float> CVarPlanetZ(TEXT("ce.Sky.PlanetTop"), 0.f, TEXT("Unreal sky: the atmosphere's ground height (cm, world Z)."));
	/** Unreal's own volumetric cloud material (engine content): its coverage, density, colour and wind are set from the weather. */
	const TCHAR* CloudMaterialPath = TEXT("/Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud.m_SimpleVolumetricCloud");
	TAutoConsoleVariable<bool> CVarSkyLog(TEXT("ce.Sky.UnrealSkyLog"), false, TEXT("Logs the Unreal sky's weather values every few seconds."));

	/** Unreal's clear zenith, as a hue (unit luminance): what the weather's sky colour is measured against. */
	const FLinearColor ClearZenith(0.30f, 0.55f, 1.f);

	FLinearColor Hue(const FLinearColor& C)
	{
		const float L = C.GetLuminance();
		return L > 1e-4f ? C / L : FLinearColor::White;
	}
}

int32 ACEExteriorActor::UnrealSkyMode()
{
	return FMath::Clamp(CVarSkyMode.GetValueOnGameThread(), 0, 2);
}

void ACEExteriorActor::UpdateUnrealSky(const FWeatherSample& Sample, float Bright, float Coverage, float Rain)
{
	const int32 Mode = UnrealSkyMode();
	// The dome: the game's whole sky (mode 0), or only its clouds and stars over the atmosphere.
	if (Mode == 0)
	{
		if (SkyMaterial && SkyDome->GetMaterial(0) != SkyMaterial) SkyDome->SetMaterial(0, SkyMaterial);
		if (Atmosphere && Atmosphere->IsVisible()) Atmosphere->SetVisibility(false);
		if (CloudVolume && CloudVolume->IsVisible()) CloudVolume->SetVisibility(false);
		if (Sun->IsUsedAsAtmosphereSunLight()) Sun->SetAtmosphereSunLight(false);
		return;
	}
	if (!SkyMaterial) return;
	if (!SkyOverMaterial)
	{
		UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_SkyOver.M_CE_SkyOver"));
		if (!Base)
		{
			UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_SkyOver missing - run Scripts\\CreateMaterials.ps1"));
			CVarSkyMode->Set(0, ECVF_SetByCode);
			return;
		}
		SkyOverMaterial = UMaterialInstanceDynamic::Create(Base, this);
	}
	if (SkyDome->GetMaterial(0) != SkyOverMaterial) SkyDome->SetMaterial(0, SkyOverMaterial);
	// The painted layers ApplySky chose this frame, the stars and the night.
	for (int32 i = 0; i < 4; ++i)
	{
		const FName Color(*FString::Printf(TEXT("CloudColor%d"), i)), Texture(*FString::Printf(TEXT("Cloud%d"), i));
		FLinearColor C;
		if (SkyMaterial->GetVectorParameterValue(FHashedMaterialParameterInfo(Color), C)) SkyOverMaterial->SetVectorParameterValue(Color, C);
		UTexture* T = nullptr;
		if (SkyMaterial->GetTextureParameterValue(FHashedMaterialParameterInfo(Texture), T) && T) SkyOverMaterial->SetTextureParameterValue(Texture, T);
	}
	for (const TCHAR* Name : { TEXT("CloudSpeed01"), TEXT("CloudSpeed23"), TEXT("StarColor") })
	{
		FLinearColor C;
		if (SkyMaterial->GetVectorParameterValue(FHashedMaterialParameterInfo(Name), C)) SkyOverMaterial->SetVectorParameterValue(Name, C);
	}
	for (const TCHAR* Name : { TEXT("CloudScale"), TEXT("Night") })
	{
		float V;
		if (SkyMaterial->GetScalarParameterValue(FHashedMaterialParameterInfo(Name), V)) SkyOverMaterial->SetScalarParameterValue(Name, V);
	}
	SkyOverMaterial->SetScalarParameterValue(TEXT("CloudOpacity"), Mode == 2 ? CVarPaintedUnderVolumetric.GetValueOnGameThread() : 1.f);

	// The atmosphere: its planet's surface at sea level under the camera.
	if (!Atmosphere)
	{
		Atmosphere = NewObject<USkyAtmosphereComponent>(this, TEXT("UnrealSkyAtmosphere"), RF_Transient);
		Atmosphere->SetupAttachment(RootComponent);
		Atmosphere->TransformMode = ESkyAtmosphereTransformMode::PlanetTopAtComponentTransform;
		Atmosphere->SetAbsolute(true, true, true);
		Atmosphere->RegisterComponent();
	}
	if (!Atmosphere->IsVisible()) Atmosphere->SetVisibility(true);
	const FVector Camera = SkyDome->GetComponentLocation();
	Atmosphere->SetWorldLocation(FVector(Camera.X, Camera.Y, CVarPlanetZ.GetValueOnGameThread()));
	if (!Sun->IsUsedAsAtmosphereSunLight()) Sun->SetAtmosphereSunLight(true);
	// The clouds don't shade the land (Unreal's cloud shadows and sky occlusion left everything unlit here); the
	// weather's own sunlight and ambient already say how overcast it is.
	if (Sun->bCastCloudShadows || SkyLight->bCloudAmbientOcclusion)
	{
		Sun->bCastCloudShadows = false;
		Sun->MarkRenderStateDirty();
		SkyLight->bCloudAmbientOcclusion = false;
		SkyLight->MarkRenderStateDirty();
	}
	// Colour and brightness: Unreal's sky, pulled to the weather's sky colour (its hue over a clear zenith's) and made
	// as bright as that colour is for the light the sun gives now.
	const FLinearColor Upper = Sample.Colors[int32(EWeatherColor::SkyUpper)];
	const float SunLight = FMath::Max(Sun->Intensity / UE_PI, 0.02f);
	const FLinearColor Pull = FMath::Lerp(FLinearColor::White, Hue(Upper) / Hue(ClearZenith), FMath::Clamp(CVarAtmosphereTint.GetValueOnGameThread(), 0.f, 1.f));
	const float Level = Upper.GetLuminance() * Bright * CVarAtmosphereGain.GetValueOnGameThread() / SunLight;
	Atmosphere->SetSkyLuminanceFactor((Pull * FMath::Clamp(Level, 0.f, 4.f)).CopyWithNewOpacity(1.f));
	// Overcast and rain: the air hazes over (more Mie scattering, wider), the blue washes out.
	const float Haze = FMath::Clamp(FMath::Max(Coverage, FogWeatherThickness), 0.f, 1.f);
	Atmosphere->SetMieScatteringScale(0.003996f * (1.f + Haze * 6.f + Rain * 4.f));
	Atmosphere->SetMieAnisotropy(FMath::Lerp(0.8f, 0.6f, Haze));
	Atmosphere->SetRayleighScatteringScale(0.0331f * FMath::Lerp(1.f, 0.55f, Haze));
	// The game's distance fog hazes the land; the atmosphere's only a little.
	Atmosphere->SetAerialPespectiveViewDistanceScale(0.2f);

	// Volumetric clouds.
	if (Mode < 2)
	{
		if (CloudVolume && CloudVolume->IsVisible()) CloudVolume->SetVisibility(false);
	}
	else
	{
		if (!CloudVolume)
		{
			UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, CloudMaterialPath);
			if (!Base)
			{
				UE_LOG(LogCEWorld, Error, TEXT("Unreal's volumetric cloud material %s missing"), CloudMaterialPath);
				CVarSkyMode->Set(1, ECVF_SetByCode);
				return;
			}
			CloudMaterial = UMaterialInstanceDynamic::Create(Base, this);
			CloudVolume = NewObject<UVolumetricCloudComponent>(this, TEXT("UnrealVolumetricClouds"), RF_Transient);
			CloudVolume->SetupAttachment(RootComponent);
			CloudVolume->SetAbsolute(true, true, true);
			CloudVolume->SetMaterial(CloudMaterial);
			CloudVolume->RegisterComponent();
		}
		if (!CloudVolume->IsVisible()) CloudVolume->SetVisibility(true);
		CloudVolume->SetLayerBottomAltitude(FMath::Max(CVarCloudBottom.GetValueOnGameThread(), 0.1f));
		CloudVolume->SetLayerHeight(FMath::Max(CVarCloudHeight.GetValueOnGameThread(), 0.2f));
		const float Quality = FMath::Clamp(CVarCloudQuality.GetValueOnGameThread(), 0.1f, 2.f);
		CloudVolume->SetViewSampleCountScale(Quality);
		CloudVolume->SetReflectionViewSampleCountScale(Quality * 0.5f);
		CloudVolume->SetShadowViewSampleCountScale(Quality);
		// Coverage eases to the weather's (as the painted layers fade between weathers); rain makes it denser.
		const float Delta = GetWorld()->GetDeltaSeconds();
		CloudCoverageNow += (Coverage - CloudCoverageNow) * (1.f - FMath::Exp(-Delta / 6.f));
		// Drifting the way the weather's wind blows (Unreal's material: direction xy, speed, its default evolution).
		const FVector2D Wind = WindNow.GetSafeNormal();
		CloudMaterial->SetVectorParameterValue(TEXT("Layout_WindControls"), FLinearColor(Wind.X, Wind.Y, 0.2f + 0.8f * WindNowStrength, 0.333333f));
		CloudMaterial->SetScalarParameterValue(TEXT("Cloud_GlobalCoverage"),
			FMath::Lerp(CVarCloudCoverClear.GetValueOnGameThread(), CVarCloudCoverOvercast.GetValueOnGameThread(), CloudCoverageNow));
		CloudMaterial->SetScalarParameterValue(TEXT("Cloud_GlobalDensity"), CVarCloudDensity.GetValueOnGameThread() * (1.f + Rain));
		// Rain clouds: the material's storm look (darker, heavier) as hard as it falls.
		CloudMaterial->SetScalarParameterValue(TEXT("StormClouds"), Rain);
		// Their colour: the strongest painted layer's (as lit; its hue, kept bright: the light does the rest).
		FLinearColor Albedo(0.9f, 0.9f, 0.9f);
		float Best = 0.f;
		for (int32 l = 0; l < FWeather::NumCloudLayers; ++l)
		{
			if (Sample.CloudAlphas[l] > Best && Sample.CloudColors[l].GetLuminance() > 0.01f)
			{
				Best = Sample.CloudAlphas[l];
				const FLinearColor C = Sample.CloudColors[l];
				Albedo = (C / FMath::Max3(C.R, C.G, C.B)) * FMath::Lerp(0.95f, 0.6f, Rain);
			}
		}
		CloudMaterial->SetVectorParameterValue(TEXT("Cloud_AlbedoColor"), Albedo.CopyWithNewOpacity(0.5f));
	}

	if (CVarSkyLog.GetValueOnGameThread() && GetWorld()->GetTimeSeconds() - UnrealSkyLogAt > 3.0)
	{
		UnrealSkyLogAt = GetWorld()->GetTimeSeconds();
		UE_LOG(LogCEWorld, Log, TEXT("Unreal sky: mode %d, sky upper %s, luminance factor %s, haze %.2f, rain %.2f, cover %.2f (now %.2f), sun %.2f"), Mode,
			*Upper.ToString(), *Atmosphere->SkyLuminanceFactor.ToString(), Haze, Rain, Coverage, CloudCoverageNow, Sun->Intensity);
	}
}

float ACEExteriorActor::WeatherCloudCover(const FWeather& Weather, const FWeatherSample& Sample)
{
	// The painted layers, each covering about half the sky at full alpha; the weather's kind sets a floor or a ceiling.
	float Clear = 1.f;
	for (int32 l = 0; l < FWeather::NumCloudLayers; ++l)
	{
		if (Weather.Clouds[l].bEnabled) Clear *= 1.f - FMath::Clamp(Sample.CloudAlphas[l], 0.f, 1.f) * 0.45f;
	}
	float Cover = 1.f - Clear;
	if (Weather.Flags & (FWeather::Rainy | FWeather::Snow)) Cover = FMath::Max(Cover, 0.85f);
	else if (Weather.Flags & FWeather::Cloudy) Cover = FMath::Max(Cover, 0.55f);
	else if (Weather.Flags & FWeather::Pleasant) Cover = FMath::Min(Cover, 0.4f);
	return FMath::Clamp(Cover, 0.f, 1.f);
}
