// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

struct FCESettings;
class UWorld;

/**
 * The Settings menu's graphics options (lighting, upscaler, NVIDIA DLSS, textures, fps readout) turned into console
 * variables. NVIDIA's DLSS / Streamline plugins are optional: nothing here links to them. Their presence and the GPU's
 * support are asked at run time (their Blueprint libraries' IsXSupported, found by name), and they're driven only
 * through their console variables (the table in CEGraphicsSettings.cpp), so a build without them shows TSR only.
 */
namespace CEGraphics
{
	/** Settings.AntiAliasing values. */
	enum EAntiAliasing : uint8 { AA_TSR = 0, AA_TAA, AA_FXAA, AA_Off, AA_DLSS, AA_Num };

	/** NVIDIA DLSS Super Resolution / DLAA: the plugin is loaded and says this GPU and driver can run it. */
	bool IsDlssAvailable();
	/** DLSS Frame Generation (Streamline DLSS-G). */
	bool IsFrameGenAvailable();
	/** NVIDIA Reflex (Streamline). */
	bool IsReflexAvailable();
	/** Whether the NVIDIA DLSS plugin is loaded at all (its console variable exists), supported or not. */
	bool IsDlssPluginLoaded();

	/** DLSS model presets offered (0 = the plugin's default for the quality mode), and their names. */
	int32 NumDlssPresets();
	FString DlssPresetName(int32 Index);

	/** Sets the console variables for the settings. Live except ce.Texture.MaxSize (textures loaded from then on). */
	void Apply(const FCESettings& Settings, UWorld* World);
}
