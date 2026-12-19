// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEGameModifiers.h"

/**
 * The player's own settings that aren't Unreal's video settings (those are UGameUserSettings): name, multiplayer
 * addresses, view and controls, volume. Kept in GameUserSettings.ini, [CommonwealthEngine.Settings].
 */
struct FCESettings
{
	FString PlayerName;
	/** Where Join connects ("host" or "host:port"). */
	FString JoinAddress = TEXT("127.0.0.1:7777");
	int32 HostPort = 7777;
	/** Horizontal field of view in first person (degrees). */
	/** Horizontal degrees; 0: the game's own (fDefaultWorldFOV from its ini files, a 4:3 screen's, widened to this one). */
	float FieldOfView = 0.f;
	float MouseSensitivity = 1.f;
	bool bInvertY = false;
	/** 0-1. */
	float MasterVolume = 1.f;
	/** 0-1 each: music, voices, everything else (effects, ambience, interface). */
	float MusicVolume = 1.f;
	float VoiceVolume = 1.f;
	float EffectsVolume = 1.f;
	/** Rooms' reverb (the game's acoustic spaces), and the effect chains some sounds play through (radios, intercoms,
	 *  helmets, muffling): each can be turned off. */
	bool bReverb = true;
	bool bSoundEffects = true;
	bool bRegionSounds = true;
	/** What to play at start: 0 ask (the setup screen), 1 the mod list, 2 the game alone (no mods). */
	uint8 StartWith = 0;
	/** What the next new game starts with (the New Game screen's last choices). */
	FCEGameModifiers NewGame;
	/** Trees and bushes grown in Unreal in place of the game's (how this player sees them): 0 off, 1 around Sanctuary, 2 everywhere. */
	uint8 GrownPlants = 2;
	/** The outdoor sky: 0 the game's sky dome, 1 Unreal's sky atmosphere under the weather's painted clouds, 2 that and Unreal's volumetric clouds. */
	uint8 Sky = 1;

	/** The settings (read on first use). */
	static FCESettings& Get();
	void Save() const;
	/** Applies what takes effect outside the code that reads the values (volume). */
	void Apply(class UWorld* World) const;

	/** The last network or travel failure, for the menus (empty if none since it was shown). */
	static FString& LastNetworkError();

	/** Whether the setup screen should ask what to play before the game data loads: nothing chose it yet (the
	 * command line, an earlier choice this run, StartWith), and the run isn't scripted (-CERun, -CELoad, -CECell). */
	static bool ShouldAskSetup();
	/** Not asking: makes StartWith's choice (the game alone, if that's it) before the data loads. */
	static void ChooseSetupFromSettings();
};
