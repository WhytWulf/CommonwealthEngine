// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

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
	float FieldOfView = 90.f;
	float MouseSensitivity = 1.f;
	bool bInvertY = false;
	/** 0-1. */
	float MasterVolume = 1.f;
	/** 0-1 each: music, voices, everything else (effects, ambience, interface). */
	float MusicVolume = 1.f;
	float VoiceVolume = 1.f;
	float EffectsVolume = 1.f;
	/** The game world's weather for games this player hosts (ECEWorldWeather: 0 the climate's, 1 winter, 2 fog gloom, 3 storms). */
	uint8 WorldWeather = 0;
	/** What to play at start: 0 ask (the setup screen), 1 the mod list, 2 the game alone (no mods). */
	uint8 StartWith = 0;
	/** Games this player hosts: the level enemies and loot scale to: 0 the host's, 1 the highest player's, 2 the average. */
	uint8 LevelsFrom = 0;
	/** Encounter zones take the players' level again on every visit (else: locked from the first, as the game does). */
	bool bZoneLevelsFollow = false;
	/** Games this player hosts: props that leave no hole when gone (furniture, set dressing, clutter) break apart. */
	bool bBreakableProps = true;
	/** Games this player hosts: enemies grow tougher, call reinforcements and coordinate more with more players near. */
	bool bPartyScaling = true;
	/** Creatures and feral ghouls stalk unseen (a shimmer) before they strike; players with high Perception spot them. */
	bool bCreatureAmbush = true;
	/** Trees and bushes grown in Unreal in place of the game's (how this player sees them): 0 off, 1 around Sanctuary, 2 everywhere. */
	uint8 GrownPlants = 1;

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
