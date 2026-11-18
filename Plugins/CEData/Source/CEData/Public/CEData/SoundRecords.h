// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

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

struct CEDATA_API FAcousticSpace
{
	FFormKey LoopingSound;
	FFormKey Region;
	bool bInterior = false;
	float WeatherAttenuationDb = 0.f;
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
	CEDATA_API bool DecodeMusicType(const FRecordData& Record, FMusicType& Out);
	CEDATA_API bool DecodeMusicTrack(const FRecordData& Record, FMusicTrack& Out);

	/** RIFF WAVE / XWMA, or FUZE (lip + RIFF). */
	CEDATA_API bool ParseAudioFile(TConstArrayView64<uint8> Bytes, FAudioFile& Out, FString& OutError);
	/** A descriptor's file name as a data path ("sound/..." prefixed and normalised; .wav falls back to .xwm by the caller). */
	CEDATA_API FString SoundFilePath(const FString& File);
}
