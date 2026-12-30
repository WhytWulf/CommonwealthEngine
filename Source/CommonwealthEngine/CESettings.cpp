// SPDX-License-Identifier: MIT
#include "CESettings.h"
#include "CEGraphicsSettings.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEExteriorActor.h"
#include "AudioDevice.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CEGameData.h"

namespace
{
	const TCHAR* Section = TEXT("CommonwealthEngine.Settings");
}

FCESettings& FCESettings::Get()
{
	static FCESettings Settings;
	static bool bLoaded = false;
	if (!bLoaded && GConfig)
	{
		bLoaded = true;
		GConfig->GetString(Section, TEXT("PlayerName"), Settings.PlayerName, GGameUserSettingsIni);
		GConfig->GetString(Section, TEXT("JoinAddress"), Settings.JoinAddress, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("HostPort"), Settings.HostPort, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("FieldOfView"), Settings.FieldOfView, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("MouseSensitivity"), Settings.MouseSensitivity, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("InvertY"), Settings.bInvertY, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("MasterVolume"), Settings.MasterVolume, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("MusicVolume"), Settings.MusicVolume, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("VoiceVolume"), Settings.VoiceVolume, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("EffectsVolume"), Settings.EffectsVolume, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("Reverb"), Settings.bReverb, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("SoundEffects"), Settings.bSoundEffects, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("RegionSounds"), Settings.bRegionSounds, GGameUserSettingsIni);
		int32 WorldWeather = 0;
		GConfig->GetInt(Section, TEXT("WorldWeather"), WorldWeather, GGameUserSettingsIni);
		Settings.NewGame.WorldWeather = uint8(FMath::Clamp(WorldWeather, 0, int32(ECEWorldWeather::Num) - 1));
		int32 StartWith = 0;
		GConfig->GetInt(Section, TEXT("StartWith"), StartWith, GGameUserSettingsIni);
		Settings.StartWith = uint8(FMath::Clamp(StartWith, 0, 2));
		int32 LevelsFrom = 0;
		GConfig->GetInt(Section, TEXT("LevelsFrom"), LevelsFrom, GGameUserSettingsIni);
		Settings.NewGame.LevelsFrom = uint8(FMath::Clamp(LevelsFrom, 0, 2));
		GConfig->GetBool(Section, TEXT("ZoneLevelsFollow"), Settings.NewGame.bZoneLevelsFollow, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("BreakableProps"), Settings.NewGame.bBreakableProps, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("PartyScaling"), Settings.NewGame.bPartyScaling, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("CreatureAmbush"), Settings.NewGame.bCreatureAmbush, GGameUserSettingsIni);
		int32 GrownPlants = 2;
		GConfig->GetInt(Section, TEXT("GrownPlants"), GrownPlants, GGameUserSettingsIni);
		Settings.GrownPlants = uint8(FMath::Clamp(GrownPlants, 0, 2));
		int32 Sky = 1;
		GConfig->GetInt(Section, TEXT("Sky"), Sky, GGameUserSettingsIni);
		Settings.Sky = uint8(FMath::Clamp(Sky, 0, 2));
		auto ReadChoice = [](const TCHAR* Key, uint8& Value, int32 Max)
		{
			int32 V = Value;
			GConfig->GetInt(Section, Key, V, GGameUserSettingsIni);
			Value = uint8(FMath::Clamp(V, 0, Max));
		};
		ReadChoice(TEXT("Lighting"), Settings.Lighting, 2);
		ReadChoice(TEXT("AntiAliasing"), Settings.AntiAliasing, CEGraphics::AA_Num - 1);
		ReadChoice(TEXT("DlssPreset"), Settings.DlssPreset, CEGraphics::NumDlssPresets() - 1);
		ReadChoice(TEXT("FrameGeneration"), Settings.FrameGeneration, 3);
		ReadChoice(TEXT("Reflex"), Settings.Reflex, 2);
		ReadChoice(TEXT("TextureQuality"), Settings.TextureQuality, 3);
		ReadChoice(TEXT("ShowFps"), Settings.ShowFps, 2);
		ReadChoice(TEXT("InterfaceColour"), Settings.InterfaceColour, 4);
		ReadChoice(TEXT("HudShadow"), Settings.HudShadow, 2);
		ReadChoice(TEXT("PipboyLightStyle"), Settings.PipboyLightStyle, 1);
		GConfig->GetBool(Section, TEXT("RayTracedReflections"), Settings.bRayTracedReflections, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("MegaLights"), Settings.bMegaLights, GGameUserSettingsIni);
		Settings.HostPort = FMath::Clamp(Settings.HostPort, 1, 65535);
		Settings.FieldOfView = Settings.FieldOfView <= 0.f ? 0.f : FMath::Clamp(Settings.FieldOfView, 50.f, 130.f);
		Settings.MouseSensitivity = FMath::Clamp(Settings.MouseSensitivity, 0.05f, 10.f);
		Settings.MasterVolume = FMath::Clamp(Settings.MasterVolume, 0.f, 1.f);
	}
	return Settings;
}

void FCESettings::Save() const
{
	if (!GConfig) return;
	GConfig->SetString(Section, TEXT("PlayerName"), *PlayerName, GGameUserSettingsIni);
	GConfig->SetString(Section, TEXT("JoinAddress"), *JoinAddress, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("HostPort"), HostPort, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("FieldOfView"), FieldOfView, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("MouseSensitivity"), MouseSensitivity, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("InvertY"), bInvertY, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("MasterVolume"), MasterVolume, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("MusicVolume"), MusicVolume, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("VoiceVolume"), VoiceVolume, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("EffectsVolume"), EffectsVolume, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("Reverb"), bReverb, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("SoundEffects"), bSoundEffects, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("RegionSounds"), bRegionSounds, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("WorldWeather"), NewGame.WorldWeather, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("StartWith"), StartWith, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("LevelsFrom"), NewGame.LevelsFrom, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("ZoneLevelsFollow"), NewGame.bZoneLevelsFollow, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("BreakableProps"), NewGame.bBreakableProps, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("PartyScaling"), NewGame.bPartyScaling, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("CreatureAmbush"), NewGame.bCreatureAmbush, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("GrownPlants"), GrownPlants, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("Sky"), Sky, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("Lighting"), Lighting, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("RayTracedReflections"), bRayTracedReflections, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("MegaLights"), bMegaLights, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("AntiAliasing"), AntiAliasing, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("DlssPreset"), DlssPreset, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("FrameGeneration"), FrameGeneration, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("Reflex"), Reflex, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("TextureQuality"), TextureQuality, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("ShowFps"), ShowFps, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("InterfaceColour"), InterfaceColour, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("HudShadow"), HudShadow, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("PipboyLightStyle"), PipboyLightStyle, GGameUserSettingsIni);
	GConfig->Flush(false, GGameUserSettingsIni);
}

void FCESettings::Apply(UWorld* World) const
{
	// (Below the console and command line: a test's own ce.Trees.Grown wins.)
	if (IConsoleVariable* Grown = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Trees.Grown"))) Grown->Set(int32(GrownPlants), ECVF_SetByGameSetting);
	if (IConsoleVariable* SkyMode = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Sky.Mode"))) SkyMode->Set(int32(Sky), ECVF_SetByGameSetting);
	if (IConsoleVariable* Reverb = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Audio.Reverb"))) Reverb->Set(bReverb ? 1 : 0, ECVF_SetByGameSetting);
	if (IConsoleVariable* Effects = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Audio.Effects"))) Effects->Set(bSoundEffects ? 1 : 0, ECVF_SetByGameSetting);
	if (IConsoleVariable* Region = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Audio.RegionSounds"))) Region->Set(bRegionSounds ? 1 : 0, ECVF_SetByGameSetting);
	CEGraphics::Apply(*this, World);
	if (World)
	{
		if (FAudioDeviceHandle Audio = World->GetAudioDevice()) Audio->SetTransientPrimaryVolume(MasterVolume);
		if (UCEAudioSubsystem* Sound = World->GetSubsystem<UCEAudioSubsystem>())
		{
			Sound->SetGroupVolume(TEXT("Music"), MusicVolume);
			Sound->SetGroupVolume(TEXT("Voice"), VoiceVolume);
			for (const TCHAR* Group : { TEXT("Effects"), TEXT("Ambient"), TEXT("Interface") }) Sound->SetGroupVolume(Group, EffectsVolume);
		}
	}
}

FString& FCESettings::LastNetworkError()
{
	static FString Error;
	return Error;
}

bool FCESettings::ShouldAskSetup()
{
	using FSource = FCEGameData::FSource;
	if (FSource::IsChosen() || FSource::FromCommandLine() || Get().StartWith != 0) return false;
	const TCHAR* Line = FCommandLine::Get();
	// Tests of the setup screen itself (-CEAskSetup, with -CERun driving it through "setup mods|base").
	if (FParse::Param(Line, TEXT("CEAskSetup"))) return FSource::FromCommandLineOrTestData().IsSet();
	for (const TCHAR* Scripted : { TEXT("-CERun="), TEXT("-CELoad="), TEXT("-CECell="), TEXT("-CEWorldSpace="), TEXT("-CENoSetup") })
	{
		if (FCString::Stristr(Line, Scripted)) return false;
	}
	// Nothing to choose from without a game.
	return FSource::FromCommandLineOrTestData().IsSet();
}

void FCESettings::ChooseSetupFromSettings()
{
	using FSource = FCEGameData::FSource;
	if (FSource::IsChosen() || FSource::FromCommandLine() || Get().StartWith != 2) return;
	const FSource Base = FSource::FromCommandLineOrTestData().BaseGame();
	if (Base.IsSet()) FSource::Choose(Base);
}
