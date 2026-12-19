// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/Conditions.h"

struct FRecordData;

/**
 * Sound and music records, as the public xEdit definitions lay them out: sound descriptors (SNDR) with their
 * category (SNCT) and output model (SOPM), sound markers (SOUN), acoustic spaces (ASPC), music types (MUSC) and
 * music tracks (MUST). Plus the audio files' containers: RIFF (PCM / xWMA) and FUZ (lip data + xWMA voice).
 */
struct CEDATA_API FSoundDescriptor
{
	enum class EType : uint8 { Standard, Compound, AutoWeapon };
	enum class ELooping : uint8 { None, Loop, EnvelopeFast, EnvelopeSlow };

	EType Type = EType::Standard;
	FFormKey Category;
	FFormKey OutputModel;
	/** ANAM: the files (data paths below sound/), one picked at random each play. */
	TArray<FString> Files;
	/** DNAM: the descriptors a compound one plays together. */
	TArray<FFormKey> Children;
	/** BNAM for AutoWeapon: the descriptor it's built on. */
	FFormKey Base;
	ELooping Looping = ELooping::None;
	int8 FrequencyShiftPercent = 0;
	int8 FrequencyVariancePercent = 0;
	uint8 Priority = 128;
	/** Random loss each play, up to this. */
	uint8 DbVariance = 0;
	/** Fixed loss. */
	float StaticAttenuationDb = 0.f;
	bool bHasConditions = false;
	/** CTDA: when it may play (IsRaining, IsInInterior...). */
	struct FCondition
	{
		uint16 Function = 0;
		/** 0 ==, 1 !=, 2 >, 3 >=, 4 <, 5 <=. */
		uint8 Compare = 0;
		/** ORed with the next one (else ANDed). */
		bool bOr = false;
		/** The value is a global's (not known here: the condition counts as met). */
		bool bGlobal = false;
		float Value = 0.f;
	};
	TArray<FCondition> Conditions;
	/** The same, fully decoded (parameters, run-on), for the script condition evaluator (time of day, quest stages). */
	TArray<::FCondition> RecordConditions;
};

struct CEDATA_API FSoundOutputModel
{
	enum EFlags : uint8
	{
		AttenuatesWithDistance = 0x01, AppliesDoppler = 0x04, PlayerOutputModel = 0x10, CausesDucking = 0x40,
	};
	uint8 Flags = 0;
	/** Uses HRTF (0) or fixed speaker levels (1: no positioning). */
	uint32 OutputType = 0;
	float StaticAttenuationDb = 0.f;
	bool bHasDistances = false;
	/** ATTN, game units: full volume until FadeOutStart, silent past FadeOutEnd. */
	float FadeOutStart = 0.f;
	float FadeOutEnd = 0.f;
	uint8 ReverbSendPercent = 0;
	/** ENAM: the effects (AECH) its sounds play through. */
	FFormKey EffectChain;
	bool IsPositional() const { return (Flags & AttenuatesWithDistance) != 0; }
};

struct CEDATA_API FSoundCategory
{
	FFormKey Parent;
	FFormKey MenuSlider;
	uint32 Flags = 0;
	float StaticVolume = 1.f;
	float DefaultMenuValue = 1.f;
	FString Name;
};

struct CEDATA_API FSoundMarker
{
	FFormKey Descriptor;
	bool bRepeats = false;
	float RepeatMin = 0.f;
	float RepeatMax = 0.f;
};

/** A radio (ACTI RADR): plays what's broadcast on its frequency, through its sound model. */
struct CEDATA_API FRadioReceiver
{
	/** The output model its sound goes through (SOPM: speaker effects, falloff). */
	FFormKey SoundModel;
	float Frequency = 0.f;
	float Volume = 1.f;
	bool bStartsActive = false;
	/** Out of range it's silent (else static). */
	bool bNoSignalStatic = false;
};

/** A transmitter (a reference's XRDO): broadcasts its lines on a frequency, within a range or everywhere. */
struct CEDATA_API FRadioTransmitter
{
	float Frequency = 0.f;
	/** Game units: clear within MinRange, gone past MaxRange (radius type). */
	float MinRange = 0.f;
	float MaxRange = 0.f;
	/** 0 within the radius, otherwise everywhere. */
	uint32 Type = 0;
	bool IsEverywhere() const { return Type != 0; }
};

/** A region's sounds (REGN, RDAT type 7): music, and ambient sounds by weather class. */
struct CEDATA_API FRegionSounds
{
	/** RDMO: the region's music (MUSC). */
	FFormKey Music;
	struct FEntry
	{
		FFormKey Sound;
		/** Weather classes it plays in: 0x1 pleasant, 0x2 cloudy, 0x4 rainy, 0x8 snow (rad storms). */
		uint32 Flags = 0;
		/** Looping sounds: chance to be on; one-shots: chance per check. */
		float Chance = 0.f;
	};
	TArray<FEntry> Sounds;
	/** RDAT: priority, and whether it overrides lower-priority regions' sounds (flag 0x1). */
	uint8 Priority = 0;
	bool bOverride = false;
};

struct CEDATA_API FAcousticSpace
{
	FFormKey LoopingSound;
	FFormKey Region;
	/** BNAM: the place's reverb (REVB). */
	FFormKey Reverb;
	bool bInterior = false;
	float WeatherAttenuationDb = 0.f;
};

/** A reverb (REVB): a room's sound, in the I3DL2 terms the game's parameters follow. */
struct CEDATA_API FReverbParameters
{
	/** Late reverb's decay time to -60 dB (ms), and how much faster highs decay (ratio at the HF reference). */
	float DecayMs = 1000.f;
	float DecayHfRatio = 1.f;
	float HfReferenceHz = 5000.f;
	/** Levels (dB, 0 = full): the whole room effect, its highs, the early reflections, the late reverb. */
	float RoomDb = 0.f, RoomHfDb = 0.f, ReflectionsDb = 0.f, ReverbDb = 0.f;
	/** Delays (ms): first reflection after the sound, late reverb after the first reflection. */
	float ReflectDelayMs = 0.f, ReverbDelayMs = 0.f;
	/** 0-1. */
	float Diffusion = 1.f, Density = 1.f;
	/** ANAM: the reverb class (0 default). */
	uint32 Class = 0;
};

/** One effect of an audio effect chain (AECH): KNAM names its kind, DNAM holds its settings. */
struct CEDATA_API FAudioEffect
{
	enum class EType : uint8 { Filter, Overdrive, Delay, Unknown };
	enum class EFilter : uint8 { HighPass, LowPass, BandPass, Notch };
	EType Type = EType::Unknown;
	bool bEnabled = true;
	/** Filter: centre / corner frequency (Hz) and Q. */
	float Frequency = 1000.f, Q = 0.7071f;
	EFilter FilterMode = EFilter::LowPass;
	/** Overdrive: gains and thresholds (linear amplitude). */
	float InputGain = 1.f, OutputGain = 1.f, UpperThreshold = 1.f, LowerThreshold = 1.f;
	/** Delay: feedback and wet mix (0-1), delay (ms). */
	float Feedback = 0.f, WetMix = 0.f;
	uint32 DelayMs = 0;
};

struct CEDATA_API FAudioEffectChain
{
	TArray<FAudioEffect> Effects;
};

struct CEDATA_API FMusicType
{
	enum EFlags : uint32 { PlaysOneSelection = 0x01, AbruptTransition = 0x02, CycleTracks = 0x04, MaintainTrackOrder = 0x08, DucksCurrentTrack = 0x20, DoesntQueue = 0x40 };
	uint32 Flags = 0;
	uint16 Priority = 50;
	float DuckingDb = 0.f;
	float FadeSeconds = 0.f;
	TArray<FFormKey> Tracks;
};

struct CEDATA_API FMusicTrack
{
	enum class EType : uint8 { Palette, Single, Silent };
	EType Type = EType::Palette;
	float Duration = 0.f;
	float FadeOut = 0.f;
	/** ANAM (path from Data/). */
	FString File;
	FString Finale;
	bool bHasLoop = false;
	float LoopBegin = 0.f;
	float LoopEnd = 0.f;
	uint32 LoopCount = 0;
	bool bHasConditions = false;
	/** SNAM (palette): the tracks it picks from. */
	TArray<FFormKey> Tracks;
};

/** Where the samples sit in an audio file. */
struct CEDATA_API FAudioFile
{
	enum class ECodec : uint8 { Pcm, Float, AdpcmMs, AdpcmIma, Wma2, WmaPro, Other };
	ECodec Codec = ECodec::Other;
	uint16 FormatTag = 0;
	uint16 Channels = 0;
	uint32 SampleRate = 0;
	uint32 AvgBytesPerSecond = 0;
	uint16 BlockAlign = 0;
	uint16 BitsPerSample = 0;
	/** The fmt chunk's extra bytes (codec data). */
	TArray<uint8> FormatExtra;
	/** The data chunk, as an offset into the bytes it was parsed from. */
	int64 DataOffset = 0;
	int64 DataSize = 0;
	/** xWMA 'dpds': decoded bytes so far after each packet (the total is the last). */
	TArray<uint32> DecodedPacketCumulative;
	/** FUZ: the lip-sync data (offset/size into the bytes). */
	int64 LipOffset = 0;
	int64 LipSize = 0;

	/** Decoded PCM16 bytes the file says it holds (xWMA from dpds, PCM from data), or 0 if unknown. */
	int64 ExpectedPcmBytes() const;
};

namespace CEData
{
	CEDATA_API bool DecodeSoundDescriptor(const FRecordData& Record, FSoundDescriptor& Out);
	CEDATA_API bool DecodeSoundOutputModel(const FRecordData& Record, FSoundOutputModel& Out);
	CEDATA_API bool DecodeSoundCategory(const FRecordData& Record, FSoundCategory& Out);
	CEDATA_API bool DecodeSoundMarker(const FRecordData& Record, FSoundMarker& Out);
	CEDATA_API bool DecodeAcousticSpace(const FRecordData& Record, FAcousticSpace& Out);
	CEDATA_API bool DecodeReverb(const FRecordData& Record, FReverbParameters& Out);
	CEDATA_API bool DecodeAudioEffectChain(const FRecordData& Record, FAudioEffectChain& Out);
	/** An activator's radio data (RADR): false if it isn't a radio. */
	CEDATA_API bool DecodeRadioReceiver(const FRecordData& Record, FRadioReceiver& Out);
	/** A reference's transmitter data (XRDO): false if it doesn't transmit. */
	CEDATA_API bool DecodeRadioTransmitter(const FRecordData& Record, FRadioTransmitter& Out);
	/** A region's (REGN) sound data (RDAT type 7): false if it has none. */
	CEDATA_API bool DecodeRegionSounds(const FRecordData& Record, FRegionSounds& Out);
	CEDATA_API bool DecodeMusicType(const FRecordData& Record, FMusicType& Out);
	CEDATA_API bool DecodeMusicTrack(const FRecordData& Record, FMusicTrack& Out);

	/** RIFF WAVE / XWMA, or FUZE (lip + RIFF). */
	CEDATA_API bool ParseAudioFile(TConstArrayView64<uint8> Bytes, FAudioFile& Out, FString& OutError);
	/** A descriptor's file name as a data path ("sound/..." prefixed and normalised; .wav falls back to .xwm by the caller). */
	CEDATA_API FString SoundFilePath(const FString& File);
}
