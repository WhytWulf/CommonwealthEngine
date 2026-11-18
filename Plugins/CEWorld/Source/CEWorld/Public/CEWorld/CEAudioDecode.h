// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/** Decoded audio: interleaved 16-bit samples. */
struct CEWORLD_API FCEPcm
{
	TArray<int16> Samples;
	int32 Channels = 1;
	int32 SampleRate = 44100;
	int64 Frames() const { return Channels ? Samples.Num() / Channels : 0; }
	double Seconds() const { return SampleRate ? double(Frames()) / SampleRate : 0.0; }
	/** Folds to one channel (positional sounds want mono). */
	void ToMono();
};

namespace CEAudio
{
	/**
	 * Decodes a game audio file (RIFF PCM/ADPCM WAV, xWMA, or FUZ voice) to PCM. xWMA goes through the
	 * operating system's WMA decoder (Media Foundation; Windows only). Safe on any thread.
	 */
	CEWORLD_API bool Decode(TConstArrayView64<uint8> Bytes, FCEPcm& Out, FString& OutError);
}
