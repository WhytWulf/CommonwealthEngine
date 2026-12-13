// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/** The shape a voice asks of a mouth at a moment, each 0..1: read off the speech itself (its loudness and where its
 *  energy lies across the formant bands), so lips go with the words as they're heard. */
struct FCEMouthShape
{
	/** Speech loudness (breath .. loud). */
	float Loud = 0.f;
	/** An open vowel (ah, aw): energy round the first formant of an open jaw. */
	float Open = 0.f;
	/** Spread lips (ee, eh): energy high in the second formant. */
	float Wide = 0.f;
	/** Rounded lips (oo, oh, w): energy low, little above it. */
	float Round = 0.f;
	/** Lips together (m, n hums; b, p before the burst). */
	float Closed = 0.f;
	/** A hiss through the teeth (s, sh, f, ch). */
	float Hiss = 0.f;
};

/** Decoded audio: interleaved 16-bit samples. */
struct CEWORLD_API FCEPcm
{
	TArray<int16> Samples;
	int32 Channels = 1;
	int32 SampleRate = 44100;
	/** A voice's mouth shapes, a hundred a second (CEAudio::AnalyseMouth); empty for other sounds. */
	TArray<FCEMouthShape> Mouth;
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

	/**
	 * Reads a spoken line's mouth shapes off its sound, into Pcm.Mouth: its loudness, and where its energy lies across
	 * the voice's bands (pitch and hums, the first formant's height for an open jaw, the second's against the first for
	 * spread or rounded lips, hiss), judged against the line's own average so deep and high voices read alike.
	 */
	CEWORLD_API void AnalyseMouth(FCEPcm& Pcm);
}
