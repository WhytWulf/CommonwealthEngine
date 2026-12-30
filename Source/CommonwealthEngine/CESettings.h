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
	/** The HUD's and the Pip-Boy's colour (CEInterface): 0 Fallout green (the game's shipped defaults), 1 the game's
	 *  settings (Fallout4Prefs.ini, which mods may change), 2 amber, 3 blue, 4 white. */
	uint8 InterfaceColour = 0;
	/** A dark outline behind the HUD (readable over snow and bright skies): 0 off, 1 soft, 2 strong. */
	uint8 HudShadow = 1;
	/** The Pip-Boy light and other carried lamps: 0 an incandescent bulb (warm, wider, an old torch's beam), 1 as the
	 *  light records (and mods) say. */
	uint8 PipboyLightStyle = 0;
	/** The outdoor sky: 0 the game's sky dome, 1 Unreal's sky atmosphere under the weather's painted clouds, 2 that and Unreal's volumetric clouds. */
	uint8 Sky = 1;

	/** Graphics (CEGraphicsSettings.cpp turns them into console variables). Lighting: 0 game-style (cell ambient and
	 *  AO), 1 screen-space GI, 2 Lumen GI. */
	uint8 Lighting = 1;
	/** With Lumen GI: hardware ray-traced Lumen reflections (else screen-space; Lumen can't trace reflections in software
	 *  here, and the hardware ones hung an RTX 5070 Laptop). */
	bool bRayTracedReflections = false;
	/** MegaLights: ray-traced shadows for every light at a fixed cost (needs a ray tracing GPU). */
	bool bMegaLights = false;
	/** CEGraphics::EAntiAliasing: TSR, TAA, FXAA, off, DLSS (when the NVIDIA plugin reports support; else TSR). */
	uint8 AntiAliasing = 0;
	/** DLSS model preset (index into CEGraphics' preset table; 0 NVIDIA's default). */
	uint8 DlssPreset = 0;
	/** DLSS frame generation: 0 off, 1-3 frames generated per rendered one (2x-4x). */
	uint8 FrameGeneration = 0;
	/** NVIDIA Reflex: 0 off, 1 on, 2 on + boost. */
	uint8 Reflex = 0;
	/** Textures: 0 low, 1 medium, 2 high, 3 ultra (4K textures, loaded from then on). */
	uint8 TextureQuality = 2;
	/** Frame rate readout: 0 off, 1 stat fps, 2 stat fps + stat unit. */
	uint8 ShowFps = 0;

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
