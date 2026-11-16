// SPDX-License-Identifier: MIT
#include "CESettings.h"
#include "AudioDevice.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/ConfigCacheIni.h"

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
	GConfig->Flush(false, GGameUserSettingsIni);
}

void FCESettings::Apply(UWorld* World) const
{
	if (World)
	{
		if (FAudioDeviceHandle Audio = World->GetAudioDevice()) Audio->SetTransientPrimaryVolume(MasterVolume);
	}
}

FString& FCESettings::LastNetworkError()
{
	static FString Error;
	return Error;
}
