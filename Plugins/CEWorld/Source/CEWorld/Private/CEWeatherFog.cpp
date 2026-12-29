// SPDX-License-Identifier: MIT
// Volumetric fog and light outdoors, driven by the weather. The game's distance fog stays (M_CE_Fog); this adds what
// it can't: a lit, shadowed haze near the player that light shafts fall through, and banks of fog (gloom), snow haze
// or blown sand that roll in and out with the weather (its transitions, how hard it falls) and drift on its wind.
// Unreal's volumetric fog (the height fog's) plus a ring of local fog volumes recycled upwind; Lumen isn't needed.

#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CELocalLightFog.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/LocalFogVolumeComponent.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<bool> CVarVolumetricFog(TEXT("ce.Sky.VolumetricFog"), true,
		TEXT("Volumetric fog and light shafts outdoors, driven by the weather (fog banks, snow haze, sand storms)."));
	TAutoConsoleVariable<float> CVarFogHaze(TEXT("ce.Sky.VolumetricHaze"), 0.003f,
		TEXT("Volumetric fog density in clear weather (the faint haze sunbeams show in; 0: none)."));
	TAutoConsoleVariable<float> CVarFogHazeLowSun(TEXT("ce.Sky.VolumetricHazeLowSun"), 0.01f,
		TEXT("Volumetric haze added while the sun is low (dawn, dusk), most at the horizon, none above ~30 degrees: the golden-hour air sunbeams cross trees in."));
	TAutoConsoleVariable<float> CVarFogCloud(TEXT("ce.Sky.VolumetricCloud"), 0.02f,
		TEXT("Volumetric fog density added at a full fog bank / whiteout / sand storm."));
	TAutoConsoleVariable<float> CVarFogRoll(TEXT("ce.Sky.FogRollSeconds"), 40.f,
		TEXT("Seconds the fog takes to roll most of the way in or out as the weather changes."));
	TAutoConsoleVariable<float> CVarFogBanks(TEXT("ce.Sky.FogBanks"), 1.f, TEXT("Drifting fog banks' density (0: none, the haze only)."));
	TAutoConsoleVariable<float> CVarFogDistance(TEXT("ce.Sky.VolumetricDistance"), 12000.f,
		TEXT("How far (cm) the volumetric fog reaches; the game's distance fog does the rest."));
	TAutoConsoleVariable<float> CVarShafts(TEXT("ce.Sky.LightShafts"), 1.f, TEXT("Sun and moon light scattered in the fog (light shafts) times this."));
	TAutoConsoleVariable<float> CVarFogAlbedo(TEXT("ce.Sky.VolumetricAlbedo"), 3.f,
		TEXT("How much light the volumetric fog gives back: the weather's fog colour's brightness times this (capped at 1)."));
	TAutoConsoleVariable<bool> CVarGodRaysColor(TEXT("ce.Sky.GodRaysColor"), true,
		TEXT("The weather's god rays (GDRY) colour the fog's light shafts and set how they gather round the sun."));
	TAutoConsoleVariable<float> CVarLocalLightsInFog(TEXT("ce.Sky.LocalLightsInFog"), 0.f,
		TEXT("How much lamps, workshop lights, flashlights and fires scatter in the volumetric fog (0: none, as the game; 1: Unreal's full). Applies to lights made after it's set."));
	TAutoConsoleVariable<bool> CVarFogLog(TEXT("ce.Sky.FogLog"), false, TEXT("Logs the volumetric fog's state every few seconds."));

	constexpr int32 BankCount = 8;
	constexpr double BankRing = 7000.0; // cm from the camera the banks live within
}

float CEWorld::LocalLightFogScatter()
{
	return FMath::Max(0.f, CVarLocalLightsInFog.GetValueOnGameThread());
}

void ACEExteriorActor::HideVolumetricFog()
{
	if (Fog && Fog->IsVisible()) Fog->SetVisibility(false);
	for (ULocalFogVolumeComponent* Bank : FogBanks) if (Bank && Bank->IsVisible()) Bank->SetVisibility(false);
	FogCloud = 0.f;
}

void ACEExteriorActor::UpdateVolumetricFog(const FVector& Camera, bool bGloom, bool bSand, const FLinearColor& FogColor, float DeltaSeconds)
{
	if (!CVarVolumetricFog.GetValueOnGameThread() || !Fog) { HideVolumetricFog(); return; }
	// How thick the weather wants it (0..1): a gloom or a sand storm full; snow by how hard it falls; rain some; the
	// game's own foggy weathers by how close their fog comes.
	float Target = 0.f;
	if (bGloom || bSand) Target = 1.f;
	Target = FMath::Max(Target, FMath::Clamp(SnowfallNow, 0.f, 1.f) * 0.8f);
	Target = FMath::Max(Target, FMath::Clamp(SandfallNow, 0.f, 1.f));
	Target = FMath::Max(Target, FMath::Clamp(RainfallNow, 0.f, 1.f) * 0.35f);
	Target = FMath::Max(Target, FogWeatherThickness * 0.7f);
	// Rolling in and out, not switched: an easing toward it, quicker when the wind is up.
	const float Roll = FMath::Max(1.f, CVarFogRoll.GetValueOnGameThread()) / (1.f + WindNowStrength);
	FogCloud += (Target - FogCloud) * (1.f - FMath::Exp(-DeltaSeconds * 2.f / Roll));
	FogTime += DeltaSeconds;
	// Gusts: the thickness breathes with the wind.
	const float Gust = 1.f + 0.25f * FMath::Clamp(WindNowStrength, 0.f, 1.5f) * FMath::Sin(FogTime * 0.37f) * FMath::Sin(FogTime * 0.13f + 1.7f);
	const float Cloud = FMath::Clamp(FogCloud * Gust, 0.f, 1.2f);

	// The height fog's volumetric part: a haze always (sunbeams), thick in the weather's cloud. Its own (non-volumetric)
	// distance fog stops where the volumetric fog does: the game's fog, in M_CE_Fog, carries on from there.
	const float Distance = FMath::Max(2000.f, CVarFogDistance.GetValueOnGameThread());
	// A low sun: the air thicker with light (dawn's and dusk's haze), as much as the sun gets through the clouds.
	const float SunElevation = Sun ? FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(-Sun->GetForwardVector().Z, -1.0, 1.0))) : 90.f;
	const float LowSun = SunElevation < -3.f ? 0.f : 1.f - FMath::SmoothStep(4.f, 30.f, SunElevation);
	const float Density = CVarFogHaze.GetValueOnGameThread() + LowSun * FMath::Clamp(SunThrough, 0.f, 1.f) * CVarFogHazeLowSun.GetValueOnGameThread()
		+ Cloud * CVarFogCloud.GetValueOnGameThread();
	if (!Fog->IsVisible()) Fog->SetVisibility(true);
	Fog->SetVolumetricFog(true);
	Fog->SetVolumetricFogDistance(Distance);
	Fog->SetFogCutoffDistance(Distance);
	Fog->SetFogDensity(Density);
	// Low and heavy in a gloom (it lies in hollows), tall in snow and blown sand.
	Fog->SetFogHeightFalloff(bGloom ? 0.0012f : (bSand ? 0.0004f : 0.0007f));
	Fog->SetWorldLocation(FVector(Camera.X, Camera.Y, Camera.Z - 400.0));
	// Coloured by the weather's fog (grey murk, white snow haze, ochre sand); lit by the sun, moon and sky as it is.
	// (Its tint from the fog colour, how much light it gives back from how bright that colour is: a gloom's dark murk
	// mustn't glow white in the sun.)
	const float Lum = FMath::Max(FogColor.GetLuminance(), 0.001f);
	const FLinearColor Tint = (FogColor / FMath::Max3(FogColor.R, FogColor.G, FMath::Max(FogColor.B, 0.001f))).GetClamped(0.f, 1.f);
	FLinearColor Albedo = (Tint * FMath::Clamp(Lum * CVarFogAlbedo.GetValueOnGameThread(), 0.05f, 1.f)).CopyWithNewOpacity(1.f);
	float Phase = bSand ? 0.6f : 0.35f;
	// The weather's god rays: the beams' colour (the air's and the forward scatter's, as their scales weigh them) tints
	// what the fog gives back, and their forward phase is how tightly the light gathers round the sun.
	if (bSkyGodRays && CVarGodRaysColor.GetValueOnGameThread())
	{
		const FLinearColor Beam = SkyGodRays.AirColor * SkyGodRays.AirScale + SkyGodRays.ForwardColor * SkyGodRays.ForwardScale;
		const float Peak = FMath::Max3(Beam.R, Beam.G, Beam.B);
		if (Peak > 0.001f) Albedo = (Albedo * (Beam / Peak)).CopyWithNewOpacity(1.f);
		if (!bSand) Phase = FMath::Clamp(SkyGodRays.ForwardPhase, 0.f, 0.9f);
	}
	Fog->SetVolumetricFogAlbedo(Albedo.ToFColor(false));
	Fog->SetVolumetricFogScatteringDistribution(Phase);
	Fog->SetFogInscatteringColor(FogColor);
	Fog->SetFogMaxOpacity(FMath::Clamp(0.6f + Cloud * 0.4f, 0.f, 1.f));
	// Light shafts: the sun scattering in it (more in a thin haze than a whiteout, where the light is everywhere).
	if (Sun) Sun->SetVolumetricScatteringIntensity(CVarShafts.GetValueOnGameThread() * SunThrough * (1.f + 0.5f * (1.f - FMath::Clamp(Cloud, 0.f, 1.f))));

	// Banks: volumes drifting on the wind around the camera; one that has drifted out of the ring comes back upwind,
	// each swelling and thinning over its own life, so the cloud comes and goes as it passes.
	const float BankScale = CVarFogBanks.GetValueOnGameThread();
	if (FogBanks.Num() < BankCount)
	{
		for (int32 i = FogBanks.Num(); i < BankCount; ++i)
		{
			ULocalFogVolumeComponent* Bank = NewObject<ULocalFogVolumeComponent>(this, NAME_None, RF_Transient);
			Bank->SetMobility(EComponentMobility::Movable);
			Bank->SetupAttachment(RootComponent);
			Bank->SetAbsolute(true, true, true);
			Bank->RegisterComponent();
			Bank->SetVisibility(false);
			FogBanks.Add(Bank);
			FFogBank& S = FogBankState.AddDefaulted_GetRef();
			S.Life = -1.f;
		}
	}
	const FVector2D Wind = WindNow.GetSafeNormal();
	const double Speed = 150.0 + 900.0 * FMath::Clamp(WindNowStrength, 0.f, 1.5f) * (bSand ? 1.5 : 1.0);
	for (int32 i = 0; i < FogBanks.Num(); ++i)
	{
		ULocalFogVolumeComponent* Bank = FogBanks[i];
		FFogBank& S = FogBankState[i];
		if (!Bank) continue;
		if (BankScale <= 0.f || Cloud < 0.02f) { if (Bank->IsVisible()) Bank->SetVisibility(false); S.Life = -1.f; continue; }
		const FVector2D Rel = FVector2D(S.At.X - Camera.X, S.At.Y - Camera.Y);
		S.Age += DeltaSeconds;
		if (S.Life < 0.f || S.Age > S.Life || Rel.Size() > BankRing * 1.2)
		{
			// (Re)born: upwind of the camera (first time anywhere in the ring), its size and life its own.
			const bool bFirst = S.Life < 0.f;
			const float Across = FMath::FRandRange(-1.f, 1.f);
			const FVector2D Side(-Wind.Y, Wind.X);
			FVector2D P = bFirst ? FVector2D(FMath::FRandRange(-1.f, 1.f), FMath::FRandRange(-1.f, 1.f)) * BankRing * 0.8
				: -Wind * BankRing * FMath::FRandRange(0.7f, 1.0f) + Side * BankRing * Across * 0.8;
			S.At = FVector(Camera.X + P.X, Camera.Y + P.Y, Camera.Z - FMath::FRandRange(100.f, 500.f));
			S.Size = FMath::FRandRange(25.f, 45.f) * (bGloom ? 1.2f : 1.f); // x 500 cm
			S.Life = FMath::FRandRange(40.f, 90.f);
			S.Age = bFirst ? FMath::FRandRange(0.f, S.Life * 0.5f) : 0.f;
			S.Strength = FMath::FRandRange(0.5f, 1.f);
		}
		S.At += FVector(Wind.X, Wind.Y, 0.0) * Speed * DeltaSeconds;
		const float Swell = FMath::Sin(PI * FMath::Clamp(S.Age / S.Life, 0.f, 1.f));
		const float Thick = Cloud * S.Strength * Swell * BankScale;
		Bank->SetWorldLocation(S.At);
		Bank->SetWorldScale3D(FVector(S.Size, S.Size, S.Size * 0.25));
		Bank->SetRadialFogExtinction(Thick * 1.5f);
		Bank->SetHeightFogExtinction(Thick * 0.8f);
		Bank->SetHeightFogFalloff(bGloom ? 1200.f : 600.f);
		Bank->SetFogAlbedo(Albedo);
		Bank->SetFogPhaseG(bSand ? 0.5f : 0.25f);
		if (!Bank->IsVisible()) Bank->SetVisibility(true);
	}
	if (CVarFogLog.GetValueOnGameThread() && FogTime - FogLogAt > 3.f)
	{
		FogLogAt = FogTime;
		UE_LOG(LogTemp, Log, TEXT("Volumetric fog: target %.2f, now %.2f (gust %.2f), density %.4f, colour %s, wind %.2f%s%s"), Target, FogCloud, Gust, Density,
			*FogColor.ToString(), WindNowStrength, bGloom ? TEXT(", gloom") : TEXT(""), bSand ? TEXT(", sand") : TEXT(""));
		UE_LOG(LogTemp, Log, TEXT("Volumetric fog: shafts %.2f (sun through %.2f), god rays %s intensity %.2f phase %.2f"),
			Sun ? Sun->VolumetricScatteringIntensity : 0.f, SunThrough, bSkyGodRays ? *SkyGodRays.EditorId : TEXT("none"), SkyGodRays.Intensity, SkyGodRays.ForwardPhase);
	}
}
