// SPDX-License-Identifier: MIT
#include "CEData/SoundRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/DataPath.h"

using CEData::MakeTag;

namespace SoundRecordsDetail
{
	template <typename T>
	T SndAt(TConstArrayView<uint8> Bytes, int32 Offset, T Default = T())
	{
		if (Offset < 0 || Offset + int32(sizeof(T)) > Bytes.Num()) return Default;
		T V;
		FMemory::Memcpy(&V, Bytes.GetData() + Offset, sizeof(T));
		return V;
	}

	FString SndFieldString(const FRecordData& R, const FRecordData::FField& F)
	{
		const uint8* P = R.Data.GetData() + F.Offset;
		int32 Len = 0;
		while (Len < F.Size && P[Len]) ++Len;
		FString Out;
		Out.Reserve(Len);
		for (int32 i = 0; i < Len; ++i) Out.AppendChar(TCHAR(P[i]));
		return Out;
	}

	bool IsCondition(uint32 Tag)
	{
		return Tag == MakeTag("CTDA");
	}
}
using namespace SoundRecordsDetail;

bool CEData::DecodeSoundDescriptor(const FRecordData& R, FSoundDescriptor& Out)
{
	if (R.Type != MakeTag("SNDR")) return false;
	Out = FSoundDescriptor();
	uint32 Type = 0;
	if (R.Read(MakeTag("CNAM"), 0, Type))
	{
		Out.Type = Type == 0x54651A43u ? FSoundDescriptor::EType::Compound : Type == 0xED157AE3u ? FSoundDescriptor::EType::AutoWeapon : FSoundDescriptor::EType::Standard;
	}
	Out.Category = R.GetFormKey(MakeTag("GNAM"));
	Out.OutputModel = R.GetFormKey(MakeTag("ONAM"));
	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		const FRecordData::FField& F = R.Fields[i];
		const TConstArrayView<uint8> Bytes(R.Data.GetData() + F.Offset, F.Size);
		if (F.Tag == MakeTag("ANAM"))
		{
			const FString File = SndFieldString(R, F);
			if (!File.IsEmpty()) Out.Files.Add(File);
		}
		else if (F.Tag == MakeTag("FNAM") && Out.Type == FSoundDescriptor::EType::AutoWeapon)
		{
			// Rates of fire: one file per rate (kept as plain files; the first is used).
			const FString File = SndFieldString(R, F);
			if (!File.IsEmpty()) Out.Files.Add(File);
		}
		else if (F.Tag == MakeTag("DNAM"))
		{
			const FFormKey Child = R.ResolveFormId(SndAt<uint32>(Bytes, 0));
			if (!Child.IsNull()) Out.Children.Add(Child);
		}
		else if (F.Tag == MakeTag("LNAM"))
		{
			const uint8 Loop = SndAt<uint8>(Bytes, 1);
			Out.Looping = Loop & 0x08 ? FSoundDescriptor::ELooping::Loop : Loop & 0x10 ? FSoundDescriptor::ELooping::EnvelopeFast
				: Loop & 0x20 ? FSoundDescriptor::ELooping::EnvelopeSlow : FSoundDescriptor::ELooping::None;
		}
		else if (F.Tag == MakeTag("BNAM"))
		{
			if (Out.Type == FSoundDescriptor::EType::AutoWeapon)
			{
				Out.Base = R.ResolveFormId(SndAt<uint32>(Bytes, 0));
			}
			else if (Bytes.Num() >= 6)
			{
				Out.FrequencyShiftPercent = SndAt<int8>(Bytes, 0);
				Out.FrequencyVariancePercent = SndAt<int8>(Bytes, 1);
				Out.Priority = SndAt<uint8>(Bytes, 2);
				Out.DbVariance = SndAt<uint8>(Bytes, 3);
				Out.StaticAttenuationDb = SndAt<uint16>(Bytes, 4) / 100.f;
			}
		}
		else if (IsCondition(F.Tag))
		{
			Out.bHasConditions = true;
			if (Bytes.Num() >= 10)
			{
				FSoundDescriptor::FCondition& C = Out.Conditions.AddDefaulted_GetRef();
				const uint8 Kind = SndAt<uint8>(Bytes, 0);
				C.Compare = Kind >> 5;
				C.bOr = (Kind & 0x01) != 0;
				C.bGlobal = (Kind & 0x04) != 0;
				C.Value = SndAt<float>(Bytes, 4);
				C.Function = SndAt<uint16>(Bytes, 8);
			}
		}
	}
	if (Out.bHasConditions) DecodeConditions(R, Out.RecordConditions);
	return true;
}

bool CEData::DecodeSoundOutputModel(const FRecordData& R, FSoundOutputModel& Out)
{
	if (R.Type != MakeTag("SOPM")) return false;
	Out = FSoundOutputModel();
	const TConstArrayView<uint8> Data = R.Get(MakeTag("NAM1"));
	Out.Flags = SndAt<uint8>(Data, 0);
	Out.ReverbSendPercent = SndAt<uint8>(Data, 3);
	R.Read(MakeTag("MNAM"), 0, Out.OutputType);
	Out.StaticAttenuationDb = SndAt<int16>(R.Get(MakeTag("VNAM")), 0) / 100.f;
	Out.EffectChain = R.GetFormKey(MakeTag("ENAM"));
	const TConstArrayView<uint8> Attn = R.Get(MakeTag("ATTN"));
	if (Attn.Num() >= 16)
	{
		Out.bHasDistances = true;
		Out.FadeOutStart = SndAt<float>(Attn, 8);
		Out.FadeOutEnd = SndAt<float>(Attn, 12);
	}
	return true;
}

bool CEData::DecodeSoundCategory(const FRecordData& R, FSoundCategory& Out)
{
	if (R.Type != MakeTag("SNCT")) return false;
	Out = FSoundCategory();
	R.Read(MakeTag("FNAM"), 0, Out.Flags);
	Out.Parent = R.GetFormKey(MakeTag("PNAM"));
	Out.MenuSlider = R.GetFormKey(MakeTag("ONAM"));
	if (R.Has(MakeTag("VNAM"))) Out.StaticVolume = SndAt<uint16>(R.Get(MakeTag("VNAM")), 0, 65535) / 65535.f;
	if (R.Has(MakeTag("UNAM"))) Out.DefaultMenuValue = SndAt<uint16>(R.Get(MakeTag("UNAM")), 0, 65535) / 65535.f;
	return true;
}

bool CEData::DecodeSoundMarker(const FRecordData& R, FSoundMarker& Out)
{
	if (R.Type != MakeTag("SOUN")) return false;
	Out = FSoundMarker();
	Out.Descriptor = R.GetFormKey(MakeTag("SDSC"));
	const TConstArrayView<uint8> Repeat = R.Get(MakeTag("REPT"));
	if (Repeat.Num() >= 8)
	{
		Out.bRepeats = true;
		Out.RepeatMin = SndAt<float>(Repeat, 0);
		Out.RepeatMax = SndAt<float>(Repeat, 4);
	}
	return true;
}

bool CEData::DecodeAcousticSpace(const FRecordData& R, FAcousticSpace& Out)
{
	if (R.Type != MakeTag("ASPC")) return false;
	Out = FAcousticSpace();
	Out.LoopingSound = R.GetFormKey(MakeTag("SNAM"));
	Out.Region = R.GetFormKey(MakeTag("RDAT"));
	Out.Reverb = R.GetFormKey(MakeTag("BNAM"));
	Out.bInterior = SndAt<uint8>(R.Get(MakeTag("XTRI")), 0) != 0;
	Out.WeatherAttenuationDb = SndAt<uint16>(R.Get(MakeTag("WNAM")), 0) / 100.f;
	return true;
}

bool CEData::DecodeReverb(const FRecordData& R, FReverbParameters& Out)
{
	if (R.Type != MakeTag("REVB")) return false;
	Out = FReverbParameters();
	const TConstArrayView<uint8> D = R.Get(MakeTag("DATA"));
	if (D.Num() < 13) return false;
	Out.DecayMs = SndAt<uint16>(D, 0);
	Out.HfReferenceHz = SndAt<uint16>(D, 2);
	Out.RoomDb = SndAt<int8>(D, 4);
	Out.RoomHfDb = SndAt<int8>(D, 5);
	Out.ReflectionsDb = SndAt<int8>(D, 6);
	Out.ReverbDb = SndAt<int8>(D, 7);
	Out.DecayHfRatio = SndAt<uint8>(D, 8) / 100.f;
	// Stored scaled: the record keeps the delay over 0.83 ms steps.
	Out.ReflectDelayMs = SndAt<uint8>(D, 9) * 0.83f;
	Out.ReverbDelayMs = SndAt<uint8>(D, 10);
	Out.Diffusion = SndAt<uint8>(D, 11) / 100.f;
	Out.Density = SndAt<uint8>(D, 12) / 100.f;
	R.Read(MakeTag("ANAM"), 0, Out.Class);
	return true;
}

bool CEData::DecodeAudioEffectChain(const FRecordData& R, FAudioEffectChain& Out)
{
	if (R.Type != MakeTag("AECH")) return false;
	Out = FAudioEffectChain();
	// KNAM (the effect kind, a hash of its class name) then its DNAM, in order.
	constexpr uint32 FilterKind = 0xEF575F7F, OverdriveKind = 0x864804BE, DelayKind = 0x18837B4F;
	FAudioEffect* Current = nullptr;
	for (const FRecordData::FField& F : R.Fields)
	{
		const uint32 Tag = F.Tag;
		const TConstArrayView<uint8> D(R.Data.GetData() + F.Offset, F.Size);
		if (Tag == MakeTag("KNAM"))
		{
			Current = &Out.Effects.AddDefaulted_GetRef();
			const uint32 Kind = SndAt<uint32>(D, 0);
			Current->Type = Kind == FilterKind ? FAudioEffect::EType::Filter : Kind == OverdriveKind ? FAudioEffect::EType::Overdrive
				: Kind == DelayKind ? FAudioEffect::EType::Delay : FAudioEffect::EType::Unknown;
			continue;
		}
		if (Tag != MakeTag("DNAM") || !Current) continue;
		Current->bEnabled = SndAt<uint32>(D, 0, 1) != 0;
		switch (Current->Type)
		{
		case FAudioEffect::EType::Filter:
			Current->Frequency = SndAt<float>(D, 4, 1000.f);
			Current->Q = FMath::Max(0.1f, SndAt<float>(D, 8, 0.7071f));
			Current->FilterMode = FAudioEffect::EFilter(FMath::Min<uint32>(SndAt<uint32>(D, 12, 1), 3));
			break;
		case FAudioEffect::EType::Overdrive:
			Current->InputGain = SndAt<float>(D, 4, 1.f);
			Current->OutputGain = SndAt<float>(D, 8, 1.f);
			Current->UpperThreshold = SndAt<float>(D, 12, 1.f);
			Current->LowerThreshold = SndAt<float>(D, 16, 1.f);
			break;
		case FAudioEffect::EType::Delay:
			Current->Feedback = SndAt<float>(D, 4);
			Current->WetMix = SndAt<float>(D, 8);
			Current->DelayMs = SndAt<uint32>(D, 12);
			break;
		default: break;
		}
		Current = nullptr;
	}
	return true;
}

bool CEData::DecodeMusicType(const FRecordData& R, FMusicType& Out)
{
	if (R.Type != MakeTag("MUSC")) return false;
	Out = FMusicType();
	R.Read(MakeTag("FNAM"), 0, Out.Flags);
	const TConstArrayView<uint8> Data = R.Get(MakeTag("PNAM"));
	Out.Priority = SndAt<uint16>(Data, 0, 50);
	Out.DuckingDb = SndAt<uint16>(Data, 2) / 100.f;
	R.Read(MakeTag("WNAM"), 0, Out.FadeSeconds);
	const TConstArrayView<uint8> Tracks = R.Get(MakeTag("TNAM"));
	for (int32 o = 0; o + 4 <= Tracks.Num(); o += 4)
	{
		const FFormKey Track = R.ResolveFormId(SndAt<uint32>(Tracks, o));
		if (!Track.IsNull()) Out.Tracks.Add(Track);
	}
	return true;
}

bool CEData::DecodeMusicTrack(const FRecordData& R, FMusicTrack& Out)
{
	if (R.Type != MakeTag("MUST")) return false;
	Out = FMusicTrack();
	uint32 Type = 0x23F678C3u;
	R.Read(MakeTag("CNAM"), 0, Type);
	Out.Type = Type == 0x6ED7E048u ? FMusicTrack::EType::Single : Type == 0xA1A9C4D5u ? FMusicTrack::EType::Silent : FMusicTrack::EType::Palette;
	R.Read(MakeTag("FLTV"), 0, Out.Duration);
	R.Read(MakeTag("DNAM"), 0, Out.FadeOut);
	Out.File = R.GetString(MakeTag("ANAM"));
	Out.Finale = R.GetString(MakeTag("BNAM"));
	const TConstArrayView<uint8> Loop = R.Get(MakeTag("LNAM"));
	if (Loop.Num() >= 12)
	{
		Out.bHasLoop = true;
		Out.LoopBegin = SndAt<float>(Loop, 0);
		Out.LoopEnd = SndAt<float>(Loop, 4);
		Out.LoopCount = SndAt<uint32>(Loop, 8);
	}
	for (const FRecordData::FField& F : R.Fields)
	{
		if (IsCondition(F.Tag)) Out.bHasConditions = true;
	}
	const TConstArrayView<uint8> Tracks = R.Get(MakeTag("SNAM"));
	for (int32 o = 0; o + 4 <= Tracks.Num(); o += 4)
	{
		const FFormKey Track = R.ResolveFormId(SndAt<uint32>(Tracks, o));
		if (!Track.IsNull()) Out.Tracks.Add(Track);
	}
	return true;
}

int64 FAudioFile::ExpectedPcmBytes() const
{
	if (DecodedPacketCumulative.Num()) return DecodedPacketCumulative.Last();
	if (Codec == ECodec::Pcm && BitsPerSample == 16) return DataSize;
	return 0;
}

bool CEData::ParseAudioFile(TConstArrayView64<uint8> Bytes, FAudioFile& Out, FString& OutError)
{
	Out = FAudioFile();
	auto U32 = [&](int64 O) { uint32 V = 0; if (O >= 0 && O + 4 <= Bytes.Num()) FMemory::Memcpy(&V, Bytes.GetData() + O, 4); return V; };
	auto U16 = [&](int64 O) { uint16 V = 0; if (O >= 0 && O + 2 <= Bytes.Num()) FMemory::Memcpy(&V, Bytes.GetData() + O, 2); return V; };
	int64 Base = 0;
	if (Bytes.Num() >= 12 && U32(0) == MakeTag("FUZE"))
	{
		// FUZE, version, lip size, lip bytes, then the audio.
		Out.LipSize = U32(8);
		Out.LipOffset = 12;
		Base = 12 + Out.LipSize;
		if (Base > Bytes.Num())
		{
			OutError = TEXT("FUZ lip data runs past the end");
			return false;
		}
	}
	if (Bytes.Num() < Base + 12 || U32(Base) != MakeTag("RIFF"))
	{
		OutError = TEXT("not a RIFF file");
		return false;
	}
	const uint32 Form = U32(Base + 8);
	if (Form != MakeTag("WAVE") && Form != MakeTag("XWMA"))
	{
		OutError = TEXT("RIFF isn't WAVE or XWMA");
		return false;
	}
	bool bFormat = false;
	int64 O = Base + 12;
	while (O + 8 <= Bytes.Num())
	{
		const uint32 Tag = U32(O);
		const int64 Size = U32(O + 4);
		const int64 Body = O + 8;
		const int64 Available = FMath::Min<int64>(Size, Bytes.Num() - Body);
		if (Tag == MakeTag("fmt ") && Available >= 16)
		{
			bFormat = true;
			Out.FormatTag = U16(Body);
			Out.Channels = U16(Body + 2);
			Out.SampleRate = U32(Body + 4);
			Out.AvgBytesPerSecond = U32(Body + 8);
			Out.BlockAlign = U16(Body + 12);
			Out.BitsPerSample = U16(Body + 14);
			if (Available >= 18)
			{
				const int64 Extra = FMath::Min<int64>(U16(Body + 16), Available - 18);
				Out.FormatExtra.Append(Bytes.GetData() + Body + 18, int32(Extra));
			}
			uint16 Tag16 = Out.FormatTag;
			if (Tag16 == 0xFFFE && Out.FormatExtra.Num() >= 8) Tag16 = U16(Body + 18 + 6); // WAVE_FORMAT_EXTENSIBLE: the subformat's first word
			Out.Codec = Tag16 == 1 ? FAudioFile::ECodec::Pcm : Tag16 == 3 ? FAudioFile::ECodec::Float : Tag16 == 2 ? FAudioFile::ECodec::AdpcmMs
				: Tag16 == 0x11 ? FAudioFile::ECodec::AdpcmIma : Tag16 == 0x161 ? FAudioFile::ECodec::Wma2 : Tag16 == 0x162 ? FAudioFile::ECodec::WmaPro : FAudioFile::ECodec::Other;
		}
		else if (Tag == MakeTag("dpds"))
		{
			for (int64 p = 0; p + 4 <= Available; p += 4) Out.DecodedPacketCumulative.Add(U32(Body + p));
		}
		else if (Tag == MakeTag("data"))
		{
			Out.DataOffset = Body;
			Out.DataSize = Available;
		}
		O = Body + Size + (Size & 1);
	}
	if (!bFormat || !Out.DataSize)
	{
		OutError = bFormat ? TEXT("no data chunk") : TEXT("no fmt chunk");
		return false;
	}
	if (!Out.Channels || !Out.SampleRate)
	{
		OutError = TEXT("fmt has no channels or rate");
		return false;
	}
	return true;
}

FString CEData::SoundFilePath(const FString& File)
{
	FString Path = NormalizeDataPath(File);
	if (!Path.StartsWith(TEXT("sound/")) && !Path.StartsWith(TEXT("music/"))) Path = TEXT("sound/") + Path;
	return Path;
}

bool CEData::DecodeRegionSounds(const FRecordData& R, FRegionSounds& Out)
{
	if (R.Type != MakeTag("REGN")) return false;
	Out = FRegionSounds();
	// RDAT opens a data section (type, flags, priority); the fields after it, up to the next RDAT, belong to it.
	bool bSounds = false, bAny = false;
	for (const FRecordData::FField& F : R.Fields)
	{
		const TConstArrayView<uint8> Bytes(R.Data.GetData() + F.Offset, F.Size);
		if (F.Tag == MakeTag("RDAT"))
		{
			bSounds = Bytes.Num() >= 6 && SndAt<uint32>(Bytes, 0) == 7;
			if (bSounds)
			{
				bAny = true;
				Out.bOverride = (SndAt<uint8>(Bytes, 4) & 0x1) != 0;
				Out.Priority = SndAt<uint8>(Bytes, 5);
			}
		}
		else if (!bSounds) continue;
		else if (F.Tag == MakeTag("RDMO") && Bytes.Num() >= 4) Out.Music = R.ResolveFormId(SndAt<uint32>(Bytes, 0));
		else if (F.Tag == MakeTag("RDSA"))
		{
			for (int32 i = 0; i + 12 <= Bytes.Num(); i += 12)
			{
				FRegionSounds::FEntry& E = Out.Sounds.AddDefaulted_GetRef();
				E.Sound = R.ResolveFormId(SndAt<uint32>(Bytes, i));
				E.Flags = SndAt<uint32>(Bytes, i + 4);
				E.Chance = SndAt<float>(Bytes, i + 8);
			}
		}
	}
	return bAny;
}

bool CEData::DecodeRadioReceiver(const FRecordData& R, FRadioReceiver& Out)
{
	// RADR: sound model, frequency, volume, starts active, no signal static.
	const TConstArrayView<uint8> B = R.Get(MakeTag("RADR"));
	if (B.Num() < 12) return false;
	Out = FRadioReceiver();
	Out.SoundModel = R.GetFormKey(MakeTag("RADR"), 0);
	Out.Frequency = SndAt<float>(B, 4);
	Out.Volume = SndAt<float>(B, 8);
	Out.bStartsActive = B.Num() > 12 && SndAt<uint8>(B, 12) != 0;
	Out.bNoSignalStatic = B.Num() > 13 && SndAt<uint8>(B, 13) != 0;
	return true;
}

bool CEData::DecodeRadioTransmitter(const FRecordData& R, FRadioTransmitter& Out)
{
	// XRDO: frequency, min range, max range, type.
	const TConstArrayView<uint8> B = R.Get(MakeTag("XRDO"));
	if (B.Num() < 16) return false;
	Out = FRadioTransmitter();
	Out.Frequency = SndAt<float>(B, 0);
	Out.MinRange = SndAt<float>(B, 4);
	Out.MaxRange = SndAt<float>(B, 8);
	Out.Type = SndAt<uint32>(B, 12);
	return true;
}
