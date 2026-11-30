// SPDX-License-Identifier: MIT
#include "CESettings.h"
#include "CEWorld/CEAudio.h"
#include "AudioDevice.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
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
		int32 WorldWeather = 0;
		GConfig->GetInt(Section, TEXT("WorldWeather"), WorldWeather, GGameUserSettingsIni);
		Settings.WorldWeather = uint8(FMath::Clamp(WorldWeather, 0, 3));
		int32 StartWith = 0;
		GConfig->GetInt(Section, TEXT("StartWith"), StartWith, GGameUserSettingsIni);
		Settings.StartWith = uint8(FMath::Clamp(StartWith, 0, 2));
		int32 LevelsFrom = 0;
		GConfig->GetInt(Section, TEXT("LevelsFrom"), LevelsFrom, GGameUserSettingsIni);
		Settings.LevelsFrom = uint8(FMath::Clamp(LevelsFrom, 0, 2));
		GConfig->GetBool(Section, TEXT("ZoneLevelsFollow"), Settings.bZoneLevelsFollow, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("BreakableProps"), Settings.bBreakableProps, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("PartyScaling"), Settings.bPartyScaling, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("CreatureAmbush"), Settings.bCreatureAmbush, GGameUserSettingsIni);
		Settings.HostPort = FMath::Clamp(Settings.HostPort, 1, 65535);
		Settings.FieldOfView = FMath::Clamp(Settings.FieldOfView, 50.f, 130.f);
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
	GConfig->SetInt(Section, TEXT("WorldWeather"), WorldWeather, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("StartWith"), StartWith, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("LevelsFrom"), LevelsFrom, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("ZoneLevelsFollow"), bZoneLevelsFollow, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("BreakableProps"), bBreakableProps, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("PartyScaling"), bPartyScaling, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("CreatureAmbush"), bCreatureAmbush, GGameUserSettingsIni);
	GConfig->Flush(false, GGameUserSettingsIni);
}

void FCESettings::Apply(UWorld* World) const
{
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
