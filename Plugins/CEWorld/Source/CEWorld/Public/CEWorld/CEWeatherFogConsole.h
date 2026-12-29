// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/** The game's god rays console command, "gr <sub-command> [value]", as the engine takes it (CEWeatherFogConsole.cpp). */
struct FCEGodRaysCommand
{
	enum class EKind : uint8
	{
		/** "gr", "gr info", "gr status", "gr help": print the current state. */
		Info,
		/** "gr on" */
		On,
		/** "gr off" */
		Off,
		/** "gr scale <n>": the god rays' strength. */
		Scale,
		/** A sub-command the engine has no counterpart for (grid, maxcascade, quality, fog, fogcolor...): accepted, logged. */
		Ignored,
		/** A sub-command that needs a number but didn't get one. */
		Invalid,
	};

	EKind Kind = EKind::Info;
	/** The sub-command, lower case ("" for a bare "gr"). */
	FString Sub;
	/** Scale's number (clamped to what the engine takes: 0..4). */
	float Value = 0.f;
};

namespace CEWorld
{
	/** Reads a "gr" command's arguments (the words after "gr"). */
	CEWORLD_API FCEGodRaysCommand ParseGodRaysCommand(const TArray<FString>& Args);
}
