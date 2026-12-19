// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/SoundRecords.h"

struct FCEPcm;

/**
 * The game's audio effect chains (AECH: filters, overdrive, delay), run over a decoded sound's samples before it plays:
 * what an output model's ENAM gives its sounds (radios, intercoms, holotapes, power armour helmets, muffling).
 * The effects are the engine's own, written from the records' settings.
 */
namespace CEAudio
{
	/**
	 * Runs Chain over Pcm in place (disabled and unknown effects are skipped). A delay's echoes ring on past the end of a
	 * sound that doesn't loop (up to a few seconds); a looping one keeps its length. Returns whether anything ran.
	 */
	CEWORLD_API bool ApplyEffectChain(FCEPcm& Pcm, const FAudioEffectChain& Chain, bool bLoops);
}
