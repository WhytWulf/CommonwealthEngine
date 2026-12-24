// SPDX-License-Identifier: MIT
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/DataPath.h"
#include "Components/AudioComponent.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Async/Async.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CEAudioEffects.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEQuests.h"
#include "Sound/ReverbEffect.h"
#include "Kismet/GameplayStatics.h"

using CEData::MakeTag;

static TAutoConsoleVariable<float> CVarAudioCacheMB(TEXT("ce.Audio.CacheMB"), 384.f, TEXT("Decoded sound kept in memory (MB) before the least recently used is dropped."));
static TAutoConsoleVariable<float> CVarAudioFalloffDb(TEXT("ce.Audio.FalloffDb"), -35.f, TEXT("Loss (dB) at a sound's fade-out end distance; it's silent past it."));
static TAutoConsoleVariable<int32> CVarAudioLog(TEXT("ce.Audio.Log"), 0, TEXT("Logs each sound played (1) and music decisions."));
static TAutoConsoleVariable<int32> CVarAudioReverb(TEXT("ce.Audio.Reverb"), 1, TEXT("Rooms' reverb (the acoustic space's REVB) on placed sounds (Settings > Sound > Reverb)."));
static TAutoConsoleVariable<int32> CVarAudioEffects(TEXT("ce.Audio.Effects"), 1, TEXT("Output models' effect chains (AECH: radio, intercom, helmet filters, muffling) on the sounds they play (Settings > Sound > Sound effects)."));
static TAutoConsoleVariable<float> CVarMusicVolume(TEXT("ce.Audio.MusicScale"), 0.8f, TEXT("Music level against effects (the game's mix plays music under the world)."));

// ---------------------------------------------------------------------------------------------------------------
// UCEPcmWave

void UCEPcmWave::Setup(TSharedRef<const FCEPcm> InPcm, bool bInLoop, double LoopBeginSeconds, double LoopEndSeconds, int32 InLoopCount, double StartSeconds)
{
	const int64 StartFrame = FMath::Clamp<int64>(int64(StartSeconds * InPcm->SampleRate), 0, InPcm->Frames());
	Cursor = StartFrame;
	Played = StartFrame;
	Pcm = InPcm;
	NumChannels = InPcm->Channels;
	SetSampleRate(InPcm->SampleRate);
	Duration = INDEFINITELY_LOOPING_DURATION;
	SoundGroup = SOUNDGROUP_Default;
	bLooping = false;
	bLoop = bInLoop;
	const int64 Frames = InPcm->Frames();
	LoopBegin = FMath::Clamp<int64>(int64(LoopBeginSeconds * InPcm->SampleRate), 0, Frames);
	LoopEnd = LoopEndSeconds > LoopBeginSeconds ? FMath::Clamp<int64>(int64(LoopEndSeconds * InPcm->SampleRate), LoopBegin + 1, Frames) : Frames;
	LoopsLeft = InLoopCount;
}

int32 UCEPcmWave::OnGeneratePCMAudio(TArray<uint8>& OutAudio, int32 NumSamples)
{
	const FCEPcm* P = Pcm.Get();
	if (!P || !P->Channels || bFinished.load())
	{
		return 0;
	}
	const int32 Ch = P->Channels;
	const int32 Frames = NumSamples / Ch;
	OutAudio.SetNumUninitialized(Frames * Ch * 2, EAllowShrinking::No);
	int16* Out = reinterpret_cast<int16*>(OutAudio.GetData());
	int64 C = Cursor.load();
	const int64 Total = P->Frames();
	int32 Written = 0;
	while (Written < Frames)
	{
		const int64 End = bLoop.load() ? LoopEnd : Total;
		if (C >= End)
		{
			if (bLoop.load() && LoopEnd > LoopBegin)
			{
				C = LoopBegin;
				if (LoopsLeft > 0 && --LoopsLeft == 0) bLoop = false;
				continue;
			}
			break;
		}
		const int32 Run = int32(FMath::Min<int64>(Frames - Written, End - C));
		FMemory::Memcpy(Out + Written * Ch, P->Samples.GetData() + C * Ch, Run * Ch * 2);
		Written += Run;
		C += Run;
	}
	Cursor = C;
	Played += Written;
	if (Written < Frames)
	{
		// The end: silence the rest of this buffer and say so (the subsystem stops the component).
		FMemory::Memzero(Out + Written * Ch, (Frames - Written) * Ch * 2);
		bFinished = true;
	}
	return Frames * Ch;
}

double UCEPcmWave::GetPosition() const
{
	const FCEPcm* P = Pcm.Get();
	return P && P->SampleRate ? double(Played.load()) / P->SampleRate : 0.0;
}

bool UCEPcmWave::WaveNow(TArray<float>& Out, int32 Points, float Seconds) const
{
	const FCEPcm* P = Pcm.Get();
	Out.Reset();
	if (!P || !P->SampleRate || !P->Channels || bFinished.load() || Points < 2) return false;
	const int64 Frames = P->Frames();
	const int64 Span = FMath::Max<int64>(Points, int64(P->SampleRate * Seconds));
	const int64 From = FMath::Clamp<int64>(Cursor.load(), 0, Frames);
	for (int32 i = 0; i < Points; ++i)
	{
		const int64 F = From + Span * i / Points;
		Out.Add(F < Frames ? P->Samples[F * P->Channels] / 32768.f : 0.f);
	}
	return true;
}

float UCEPcmWave::LoudnessNow() const
{
	const FCEPcm* P = Pcm.Get();
	if (!P || !P->SampleRate || !P->Channels || bFinished.load()) return 0.f;
	// 60 ms a little ahead of what's been handed to the mixer (what's heard is behind it by its buffer).
	const int64 Frames = P->Frames();
	const int64 Window = P->SampleRate * 6 / 100;
	const int64 From = FMath::Clamp<int64>(Cursor.load() - Window / 2, 0, Frames);
	const int64 To = FMath::Min<int64>(From + Window, Frames);
	if (To <= From) return 0.f;
	double Sum = 0.0;
	for (int64 F = From; F < To; ++F)
	{
		const double S = P->Samples[F * P->Channels] / 32768.0;
		Sum += S * S;
	}
	const double Rms = FMath::Sqrt(Sum / double(To - From));
	// -45 dB (breath, room) closed .. -15 dB (loud speech) open.
	const double Db = 20.0 * FMath::LogX(10.0, FMath::Max(Rms, 1e-6));
	return float(FMath::Clamp((Db + 45.0) / 30.0, 0.0, 1.0));
}

namespace
{
	TAutoConsoleVariable<int32> CVarLipLog(TEXT("ce.Anim.LipLog"), 0, TEXT("Log speakers' mouth shapes: 1 who speaks with moving lips, 2 every reading of the voice."));

	/** A two-pole filter (RBJ's cookbook), run over a window of samples. */
	struct FBiquad
	{
		double B0 = 1, B1 = 0, B2 = 0, A1 = 0, A2 = 0, X1 = 0, X2 = 0, Y1 = 0, Y2 = 0;
		static FBiquad Band(double Low, double High, double Rate)
		{
			const double Centre = FMath::Sqrt(Low * High), Q = Centre / (High - Low);
			const double W = 2.0 * PI * Centre / Rate, Alpha = FMath::Sin(W) / (2.0 * Q), A0 = 1.0 + Alpha;
			FBiquad F;
			F.B0 = Alpha / A0; F.B1 = 0.0; F.B2 = -Alpha / A0; F.A1 = -2.0 * FMath::Cos(W) / A0; F.A2 = (1.0 - Alpha) / A0;
			return F;
		}
		static FBiquad Pass(double Cutoff, double Rate, bool bHigh)
		{
			const double W = 2.0 * PI * Cutoff / Rate, Alpha = FMath::Sin(W) / (2.0 * 0.7071), C = FMath::Cos(W), A0 = 1.0 + Alpha;
			FBiquad F;
			F.B0 = (bHigh ? (1.0 + C) : (1.0 - C)) / 2.0 / A0; F.B1 = (bHigh ? -(1.0 + C) : (1.0 - C)) / A0; F.B2 = F.B0;
			F.A1 = -2.0 * C / A0; F.A2 = (1.0 - Alpha) / A0;
			return F;
		}
		double Step(double X)
		{
			const double Y = B0 * X + B1 * X1 + B2 * X2 - A1 * Y1 - A2 * Y2;
			X2 = X1; X1 = X; Y2 = Y1; Y1 = Y;
			return Y;
		}
	};

	float Ramp(double Value, double From, double To) { return float(FMath::Clamp((Value - From) / (To - From), 0.0, 1.0)); }
}

bool UCEPcmWave::MouthNow(FCEMouthShape& Out) const
{
	Out = FCEMouthShape();
	const FCEPcm* P = Pcm.Get();
	if (!P || !P->SampleRate || bFinished.load()) return false;
	if (P->Mouth.IsEmpty())
	{
		// (Not read for shapes: a sound said by someone that isn't a voice file. Opening with its loudness.)
		Out.Loud = Out.Open = LoudnessNow();
		return true;
	}
	// Where the mixer has got to (what's heard is a buffer behind it: as lips lead the sound they make).
	const double At = double(Cursor.load()) / double(P->SampleRate) * 100.0;
	const int32 I = FMath::Clamp(int32(At), 0, P->Mouth.Num() - 1), J = FMath::Min(I + 1, P->Mouth.Num() - 1);
	const float T = float(FMath::Clamp(At - I, 0.0, 1.0));
	const FCEMouthShape& A = P->Mouth[I];
	const FCEMouthShape& B = P->Mouth[J];
	Out.Loud = FMath::Lerp(A.Loud, B.Loud, T);
	Out.Open = FMath::Lerp(A.Open, B.Open, T);
	Out.Wide = FMath::Lerp(A.Wide, B.Wide, T);
	Out.Round = FMath::Lerp(A.Round, B.Round, T);
	Out.Closed = FMath::Lerp(A.Closed, B.Closed, T);
	Out.Hiss = FMath::Lerp(A.Hiss, B.Hiss, T);
	if (CVarLipLog.GetValueOnAnyThread() > 1)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Lips: %.2f s loud %.2f open %.2f wide %.2f round %.2f closed %.2f hiss %.2f"), At / 100.0, Out.Loud, Out.Open, Out.Wide, Out.Round, Out.Closed, Out.Hiss);
	}
	return true;
}

void CEAudio::AnalyseMouth(FCEPcm& Pcm)
{
	Pcm.Mouth.Reset();
	const int64 Frames = Pcm.Frames();
	if (!Pcm.SampleRate || !Pcm.Channels || Frames <= 0) return;
	const double Rate = Pcm.SampleRate;
	// The voice's bands (on the first channel, its tilt taken out): under 300 Hz (pitch, nasal hums), 300-700 and
	// 700-1200 (the first formant, low for a closed jaw, high for an open one), 1200-2000 and 2000-3500 (the second,
	// front of the mouth or back), over 4000 (hiss). Energy summed in 10 ms blocks.
	FBiquad Bands[6] = { FBiquad::Pass(300.0, Rate, false), FBiquad::Band(300.0, 700.0, Rate), FBiquad::Band(700.0, 1200.0, Rate),
		FBiquad::Band(1200.0, 2000.0, Rate), FBiquad::Band(2000.0, 3500.0, Rate), FBiquad::Pass(FMath::Min(4000.0, Rate * 0.45), Rate, true) };
	const int64 Block = FMath::Max<int64>(1, int64(Rate / 100.0));
	const int32 NumBlocks = int32(Frames / Block);
	if (NumBlocks <= 0) return;
	struct FBlock { double Sum = 0.0; double E[6] = { 0, 0, 0, 0, 0, 0 }; };
	TArray<FBlock> Blocks;
	Blocks.SetNum(NumBlocks);
	double Prev = 0.0;
	for (int32 k = 0; k < NumBlocks; ++k)
	{
		FBlock& Bk = Blocks[k];
		for (int64 F = k * Block; F < (k + 1) * Block; ++F)
		{
			const double S = Pcm.Samples[F * Pcm.Channels] / 32768.0;
			const double Emph = S - 0.95 * Prev;
			Prev = S;
			Bk.Sum += S * S;
			for (int32 b = 0; b < 6; ++b)
			{
				const double Y = Bands[b].Step(Emph);
				Bk.E[b] += Y * Y;
			}
		}
	}
	// Each 10 ms judged over 30 ms round it.
	struct FFeat { double Db, Hum, F1, Front, Hiss; };
	TArray<FFeat> Feats;
	Feats.SetNum(NumBlocks);
	double FrontSum = 0.0, F1Sum = 0.0;
	int32 Voiced = 0;
	for (int32 k = 0; k < NumBlocks; ++k)
	{
		double Sum = 0.0, E[6] = { 0, 0, 0, 0, 0, 0 };
		int32 N = 0;
		for (int32 j = FMath::Max(0, k - 1); j <= FMath::Min(NumBlocks - 1, k + 1); ++j, ++N)
		{
			Sum += Blocks[j].Sum;
			for (int32 b = 0; b < 6; ++b) E[b] += Blocks[j].E[b];
		}
		const double Total = E[0] + E[1] + E[2] + E[3] + E[4] + E[5] + 1e-12;
		FFeat& Ft = Feats[k];
		Ft.Db = 20.0 * FMath::LogX(10.0, FMath::Max(FMath::Sqrt(Sum / double(N * Block)), 1e-6));
		Ft.Hum = E[0] / Total;
		Ft.F1 = E[2] / (E[1] + E[2] + 1e-12);
		Ft.Front = FMath::Loge((E[3] + E[4] + 1e-12) / (E[1] + E[2] + 1e-12));
		Ft.Hiss = E[5] / Total;
		if (Ft.Db > -30.0 && Ft.Hiss < 0.4) { FrontSum += Ft.Front; F1Sum += Ft.F1; ++Voiced; }
	}
	// The line's own middle: a deep voice's vowels and a high one's sit differently in the bands.
	const double MeanFront = Voiced ? FrontSum / Voiced : 0.0, MeanF1 = Voiced ? F1Sum / Voiced : 0.4;
	Pcm.Mouth.SetNum(NumBlocks);
	for (int32 k = 0; k < NumBlocks; ++k)
	{
		const FFeat& Ft = Feats[k];
		FCEMouthShape& M = Pcm.Mouth[k];
		M.Loud = Ramp(Ft.Db, -45.0, -15.0);
		M.Hiss = Ramp(Ft.Hiss, 0.5, 0.8) * Ramp(Ft.Db, -50.0, -35.0);
		const float Voice = M.Loud * (1.f - M.Hiss);
		const float Opening = Ramp(Ft.F1 - MeanF1, -0.1, 0.15);
		const double Front = Ft.Front - MeanFront;
		M.Open = Voice * Opening;
		M.Wide = Voice * Ramp(Front, 0.1, 0.8) * (1.f - 0.5f * Opening);
		M.Round = Voice * Ramp(Front, -0.1, -0.8) * (1.f - Opening);
		// A hum (m, n): nearly all of it under the mouth's bands, not loud.
		M.Closed = Ramp(Ft.Hum, 0.55, 0.8) * (1.f - M.Hiss) * Ramp(Ft.Db, -50.0, -40.0) * (1.f - Ramp(Ft.Db, -20.0, -14.0));
	}
}

// ---------------------------------------------------------------------------------------------------------------
// UCEAudioSubsystem

bool UCEAudioSubsystem::GetMouthShape(int32 Handle, FCEMouthShape& Out) const
{
	Out = FCEMouthShape();
	const FPlaying* P = Playing.Find(Handle);
	if (!P) return false;
	const UCEPcmWave* W = P->Wave.Get();
	if (!W) return !P->PendingPath.IsEmpty();
	return W->MouthNow(Out);
}

float UCEAudioSubsystem::GetLoudness(int32 Handle) const
{
	const FPlaying* P = Playing.Find(Handle);
	if (!P) return -1.f;
	const UCEPcmWave* W = P->Wave.Get();
	if (!W) return P->PendingPath.IsEmpty() ? -1.f : 0.f;
	return W->IsFinished() ? -1.f : W->LoudnessNow();
}

UCEAudioSubsystem* UCEAudioSubsystem::Get(const UObject* WorldContext)
{
	const UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UCEAudioSubsystem>() : nullptr;
}

TSharedPtr<const FCEGameData> UCEAudioSubsystem::Data() const
{
	const UWorld* World = GetWorld();
	UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
	UCEWorldSubsystem* Worlds = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!Worlds || !Worlds->IsGameDataReady()) return nullptr;
	FString Error;
	return Worlds->GetGameData(Error);
}

FName UCEAudioSubsystem::GroupOf(const FFormKey& Category, float& OutVolume, TArray<FFormKey>* OutChain)
{
	OutVolume = 1.f;
	if (OutChain) OutChain->Reset();
	const TSharedPtr<const FCEGameData> D = Data();
	FName Group = TEXT("Effects");
	FFormKey At = Category;
	for (int32 Depth = 0; D && !At.IsNull() && Depth < 12; ++Depth)
	{
		FSoundCategory* Known = Categories.Find(At);
		FString EditorId;
		FRecordData R;
		FString Error;
		if (D->GetDatabase().Read(At, R, Error))
		{
			EditorId = R.GetString(MakeTag("EDID"));
			if (!Known) CEData::DecodeSoundCategory(R, Categories.Add(At)), Known = Categories.Find(At);
		}
		if (!Known) break;
		if (OutChain) OutChain->Add(At);
		OutVolume *= Known->StaticVolume;
		if (Group == TEXT("Effects"))
		{
			if (EditorId.Contains(TEXT("MUS"))) Group = TEXT("Music");
			else if (EditorId.Contains(TEXT("VOC")) || EditorId.Contains(TEXT("Dialogue"))) Group = TEXT("Voice");
			else if (EditorId.Contains(TEXT("UI"))) Group = TEXT("Interface");
			else if (EditorId.Contains(TEXT("AMB"))) Group = TEXT("Ambient");
		}
		At = Known->Parent;
	}
	return Group;
}

const UCEAudioSubsystem::FResolved* UCEAudioSubsystem::Resolve(const FFormKey& Descriptor)
{
	if (Descriptor.IsNull()) return nullptr;
	if (const TSharedPtr<FResolved>* Found = Resolved.Find(Descriptor)) return Found->Get();
	const TSharedPtr<const FCEGameData> D = Data();
	if (!D) return nullptr;
	TSharedPtr<FResolved>& Slot = Resolved.Add(Descriptor);
	FRecordData R;
	FString Error;
	FSoundDescriptor Sound;
	if (!D->GetDatabase().Read(Descriptor, R, Error) || !CEData::DecodeSoundDescriptor(R, Sound)) return nullptr;
	TSharedPtr<FResolved> Out = MakeShared<FResolved>();
	Out->Descriptor = Sound;
	if (Sound.Type == FSoundDescriptor::EType::AutoWeapon && Sound.Files.IsEmpty() && !Sound.Base.IsNull() && Sound.Base != Descriptor)
	{
		if (const FResolved* Base = Resolve(Sound.Base)) Out->Descriptor.Files = Base->Descriptor.Files;
	}
	FFormKey Model = Sound.OutputModel;
	FRecordData M;
	if (!Model.IsNull() && D->GetDatabase().Read(Model, M, Error) && CEData::DecodeSoundOutputModel(M, Out->Output))
	{
		Out->bHasOutput = true;
		Out->Effects = EffectsOf(Out->Output);
	}
	Out->Group = GroupOf(Sound.Category, Out->CategoryVolume, &Out->Categories);
	Slot = Out;
	return Slot.Get();
}

FString UCEAudioSubsystem::FindFile(const FString& File) const
{
	const TSharedPtr<const FCEGameData> D = Data();
	if (!D) return FString();
	const FString Path = CEData::SoundFilePath(File);
	if (D->GetVfs().Exists(Path)) return Path;
	// Descriptors name .wav; the game ships most as .xwm (and the other way round).
	for (const TCHAR* Ext : { TEXT(".xwm"), TEXT(".wav"), TEXT(".fuz") })
	{
		const FString Other = FPaths::ChangeExtension(Path, Ext);
		if (D->GetVfs().Exists(Other)) return Other;
	}
	return FString();
}

FString UCEAudioSubsystem::PcmKey(const FString& Path, bool bMono, const FOutputEffects& Effects)
{
	FString Key = bMono ? Path + TEXT("|mono") : Path;
	if (Effects.Chain) Key += TEXT("|") + Effects.ChainKey.ToString();
	return Key;
}

UCEAudioSubsystem::FOutputEffects UCEAudioSubsystem::EffectsOf(const FSoundOutputModel& Model)
{
	FOutputEffects Out;
	Out.ReverbSend = Model.ReverbSendPercent / 100.f;
	if (Model.EffectChain.IsNull()) return Out;
	TSharedPtr<const FAudioEffectChain>* Known = Chains.Find(Model.EffectChain);
	if (!Known)
	{
		TSharedPtr<const FAudioEffectChain> Chain;
		const TSharedPtr<const FCEGameData> D = Data();
		FRecordData R;
		FString Error;
		FAudioEffectChain Decoded;
		if (D && D->GetDatabase().Read(Model.EffectChain, R, Error) && CEData::DecodeAudioEffectChain(R, Decoded) && Decoded.Effects.Num()) Chain = MakeShared<const FAudioEffectChain>(MoveTemp(Decoded));
		Known = &Chains.Add(Model.EffectChain, Chain);
	}
	Out.ChainKey = Model.EffectChain;
	Out.Chain = *Known;
	return Out;
}

TSharedPtr<const FCEPcm> UCEAudioSubsystem::GetPcm(const FString& Path, bool bMono, const FOutputEffects& InEffects, bool bLoops)
{
	FOutputEffects Effects = InEffects;
	if (!CVarAudioEffects.GetValueOnGameThread()) Effects.Chain.Reset();
	const FString Key = PcmKey(Path, bMono, Effects);
	const TSharedPtr<const FAudioEffectChain> Chain = Effects.Chain;
	const double Now = FPlatformTime::Seconds();
	FCacheEntry* Entry = Cache.Find(Key);
	if (!Entry)
	{
		const TSharedPtr<const FCEGameData> D = Data();
		if (!D) return nullptr;
		Entry = &Cache.Add(Key);
		Entry->Task = Async(EAsyncExecution::ThreadPool, [D, Path, bMono, Chain, bLoops]() -> TSharedPtr<const FCEPcm>
		{
			TArray64<uint8> Bytes;
			FString Error;
			if (!D->GetVfs().ReadFile(Path, Bytes, Error))
			{
				UE_LOG(LogCEWorld, Warning, TEXT("Audio: %s: %s"), *Path, *Error);
				return nullptr;
			}
			TSharedPtr<FCEPcm> Pcm = MakeShared<FCEPcm>();
			if (!CEAudio::Decode(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), *Pcm, Error))
			{
				UE_LOG(LogCEWorld, Warning, TEXT("Audio: %s: %s"), *Path, *Error);
				return nullptr;
			}
			// A voice: its mouth shapes, for the speaker's lips.
			if (Path.StartsWith(TEXT("sound/voice/"), ESearchCase::IgnoreCase)) CEAudio::AnalyseMouth(*Pcm);
			if (bMono) Pcm->ToMono();
			// The output model's effects (the game runs them live; here once, on the decoded samples).
			if (Chain) CEAudio::ApplyEffectChain(*Pcm, *Chain, bLoops);
			if (CVarAudioLog.GetValueOnAnyThread())
			{
				UE_LOG(LogCEWorld, Log, TEXT("Audio: decoded %s: %.2f s, %d ch, %d Hz (%lld bytes)"), *Path, Pcm->Seconds(), Pcm->Channels, Pcm->SampleRate, Bytes.Num());
			}
			return Pcm;
		});
	}
	Entry->LastUsed = Now;
	if (!Entry->Pcm && !Entry->bFailed && Entry->Task.IsValid() && Entry->Task.IsReady())
	{
		Entry->Pcm = Entry->Task.Get();
		Entry->Task = {};
		Entry->bFailed = !Entry->Pcm.IsValid();
		if (Entry->Pcm) CacheBytes += Entry->Pcm->Samples.Num() * 2;
	}
	return Entry->Pcm;
}

int32 UCEAudioSubsystem::Play(const FFormKey& Descriptor, const FVector& Location, USceneComponent* AttachTo, float Volume)
{
	return Play(Descriptor, Location, AttachTo, Volume, false);
}

int32 UCEAudioSubsystem::Play(const FFormKey& Descriptor, const FVector& Location, USceneComponent* AttachTo, float Volume, bool bForce2D)
{
	const FResolved* R = Resolve(Descriptor);
	if (!R) return 0;
	const FSoundDescriptor& S = R->Descriptor;
	if (!ConditionsMet(S)) return 0;
	if (S.Type == FSoundDescriptor::EType::Compound)
	{
		int32 First = 0;
		for (const FFormKey& Child : S.Children)
		{
			if (Child == Descriptor) continue;
			const int32 H = Play(Child, Location, AttachTo, Volume, bForce2D);
			if (!First) First = H;
		}
		return First;
	}
	if (S.Files.IsEmpty()) return 0;
	const FString Path = FindFile(S.Files[FMath::RandRange(0, S.Files.Num() - 1)]);
	if (Path.IsEmpty())
	{
		if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: %s: no file %s"), *Descriptor.ToString(), *S.Files[0]);
		return 0;
	}
	FPlaying P;
	P.PendingPath = Path;
	P.bLoop = S.Looping != FSoundDescriptor::ELooping::None;
	// Fixed speaker levels with distances (the vault PA's): placed for its fade, not panned.
	const bool bPositional = !bForce2D && R->bHasOutput && R->Output.IsPositional() && (R->Output.OutputType == 0 || R->Output.bHasDistances);
	P.b2D = !bPositional;
	P.bPan = !R->bHasOutput || R->Output.OutputType == 0;
	P.Location = Location;
	P.AttachTo = AttachTo;
	P.bAttached = AttachTo != nullptr;
	const float LossDb = S.StaticAttenuationDb + (R->bHasOutput ? R->Output.StaticAttenuationDb : 0.f) + FMath::FRand() * S.DbVariance;
	P.Volume = Volume * R->CategoryVolume * FMath::Pow(10.f, -LossDb / 20.f);
	P.Pitch = FMath::Max(0.2f, 1.f + (S.FrequencyShiftPercent + FMath::FRandRange(-1.f, 1.f) * S.FrequencyVariancePercent) / 100.f);
	if (bPositional && R->Output.bHasDistances)
	{
		P.FalloffStart = R->Output.FadeOutStart;
		P.FalloffEnd = R->Output.FadeOutEnd;
	}
	P.Group = R->Group;
	P.Categories = R->Categories;
	P.Effects = R->Effects;
	if (CVarAudioLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Audio: play %s %s%s%s vol %.2f pitch %.2f%s reverb send %.2f%s"), *Descriptor.ToString(), *Path, P.b2D ? TEXT(" 2D") : TEXT(""),
			P.bLoop ? TEXT(" loop") : TEXT(""), P.Volume, P.Pitch, P.FalloffEnd > 0 ? *FString::Printf(TEXT(" falloff %.0f-%.0f"), P.FalloffStart, P.FalloffEnd) : TEXT(""),
			P.Effects.ReverbSend, P.Effects.Chain ? *FString::Printf(TEXT(", effects %s"), *P.Effects.ChainKey.ToString()) : TEXT(""));
	}
	return Start(MoveTemp(P));
}

int32 UCEAudioSubsystem::PlayFile(const FString& Path, bool bLoop, const FVector* Location, float Volume, float FalloffStart, float FalloffEnd,
	USceneComponent* AttachTo, FName Group, bool bPan, const FFormKey& OutputModel)
{
	const FString Found = FindFile(Path);
	if (Found.IsEmpty()) return 0;
	FPlaying P;
	P.PendingPath = Found;
	if (const TSharedPtr<const FSoundOutputModel>* Model = OutputModel.IsNull() ? nullptr : OutputModels.Find(OutputModel); Model && *Model) P.Effects = EffectsOf(**Model);
	P.bLoop = bLoop;
	P.b2D = Location == nullptr;
	if (Location) P.Location = *Location;
	P.Volume = Volume;
	P.FalloffStart = FalloffStart;
	P.FalloffEnd = FalloffEnd > 0 ? FalloffEnd : 2000.f;
	P.Group = Group.IsNone() ? FName(TEXT("Effects")) : Group;
	P.AttachTo = AttachTo;
	P.bAttached = AttachTo != nullptr;
	P.bPan = bPan;
	if (AttachTo) P.b2D = false;
	if (bStartingRadio)
	{
		P.AirStart = RadioAirStart;
		P.Volume *= RadioVolume;
		P.Group = TEXT("Radio");
	}
	return Start(MoveTemp(P));
}

static TAutoConsoleVariable<bool> CVarDefaultDialogueModel(TEXT("ce.Audio.DefaultDialogueModel"), true, TEXT("Speech without an output model of its own goes through the game's default one for 3D dialogue (its falloff, reverb send and effects)."));

int32 UCEAudioSubsystem::PlayVoice(const FString& Path, const FVector* Location, USceneComponent* AttachTo, const FFormKey& GivenModel)
{
	const FName Group(TEXT("Voice"));
	// Lines without an output model of their own, said by someone somewhere: the game's default for 3D speech
	// (by editor id, so plugins that change it, as LOST Audio Tweaks does, are heard).
	FFormKey OutputModel = GivenModel;
	if (OutputModel.IsNull() && (Location || AttachTo) && CVarDefaultDialogueModel.GetValueOnGameThread())
	{
		if (!bDefaultDialogueModelKnown)
		{
			const TSharedPtr<const FCEGameData> D = Data();
			if (D) { DefaultDialogueModel = D->GetDatabase().FindByEditorId(MakeTag("SOPM"), TEXT("SOMDialogue3DDefault_verb")); bDefaultDialogueModelKnown = true; }
		}
		OutputModel = DefaultDialogueModel;
	}
	TSharedPtr<const FSoundOutputModel> Model;
	if (!OutputModel.IsNull())
	{
		if (const TSharedPtr<const FSoundOutputModel>* Known = OutputModels.Find(OutputModel))
		{
			Model = *Known;
		}
		else
		{
			const TSharedPtr<const FCEGameData> D = Data();
			FRecordData R;
			FString Error;
			FSoundOutputModel Decoded;
			if (D && D->GetDatabase().Read(OutputModel, R, Error) && CEData::DecodeSoundOutputModel(R, Decoded)) Model = MakeShared<const FSoundOutputModel>(Decoded);
			if (D) OutputModels.Add(OutputModel, Model);
		}
	}
	const bool bPlaced = Location || AttachTo;
	if (!Model) return PlayFile(Path, false, Location, 1.f, 150.f, 2500.f, AttachTo, Group);
	const FFormKey Out = OutputModel;
	const float Volume = FMath::Pow(10.f, -Model->StaticAttenuationDb / 20.f);
	if (!bPlaced || !Model->IsPositional()) return PlayFile(Path, false, nullptr, Volume, 0.f, 0.f, nullptr, Group, true, Out);
	const float Start = Model->bHasDistances ? Model->FadeOutStart : 150.f;
	const float End = Model->bHasDistances && Model->FadeOutEnd > Start ? Model->FadeOutEnd : 2500.f;
	if (CVarAudioLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Audio: voice %s via output model %s: %s, full to %.0f, silent at %.0f"), *Path, *OutputModel.ToString(),
			Model->OutputType == 0 ? TEXT("positional") : TEXT("unpanned"), Start, End);
	}
	return PlayFile(Path, false, Location, Volume, Start, End, AttachTo, Group, Model->OutputType == 0, Out);
}

int32 UCEAudioSubsystem::PlayEditorId(const FString& EditorId, const FVector* Location)
{
	const TSharedPtr<const FCEGameData> D = Data();
	if (!D) return 0;
	FFormKey* Known = ByEditorId.Find(EditorId);
	if (!Known) Known = &ByEditorId.Add(EditorId, D->GetDatabase().FindByEditorId(MakeTag("SNDR"), EditorId));
	return Known->IsNull() ? 0 : Location ? Play(*Known, *Location) : Play2D(*Known);
}

TArray<FFormKey> UCEAudioSubsystem::DefaultCategoriesOf(FName Group, bool bPlaced)
{
	// The game's categories by editor id: speech, music, the Pip-Boy's radio and radios in the world, effects.
	const TCHAR* EditorId = Group == TEXT("Voice") ? TEXT("AudioCategoryVOCGeneral") : Group == TEXT("Music") ? TEXT("AudioCategoryMUS")
		: Group == TEXT("Radio") ? (bPlaced ? TEXT("AudioCategoryRadioInWorld") : TEXT("AudioCategoryRadio")) : TEXT("AudioCategorySFX");
	const FName Key(EditorId);
	if (const TArray<FFormKey>* Known = DefaultCategoryChains.Find(Key)) return *Known;
	const TSharedPtr<const FCEGameData> D = Data();
	if (!D) return {};
	TArray<FFormKey> Chain;
	float Unused = 1.f;
	const FFormKey Category = D->GetDatabase().FindByEditorId(MakeTag("SNCT"), EditorId);
	if (!Category.IsNull()) GroupOf(Category, Unused, &Chain);
	DefaultCategoryChains.Add(Key, Chain);
	return Chain;
}

float UCEAudioSubsystem::ControlledVolume(const TArray<FFormKey>& Chain, float* OutPitch, bool* OutPaused) const
{
	float Volume = 1.f, Pitch = 1.f;
	bool bPaused = false;
	for (const FFormKey& C : Chain)
	{
		const FCategoryControl* Control = CategoryControls.Find(C);
		if (!Control) continue;
		Volume *= Control->bMuted ? 0.f : FMath::Clamp(Control->Volume, 0.f, 1.f);
		Pitch *= FMath::Clamp(Control->Frequency, 0.1f, 4.f);
		bPaused |= Control->bPaused;
	}
	if (OutPitch) *OutPitch = Pitch;
	if (OutPaused) *OutPaused = bPaused;
	return Volume;
}

void UCEAudioSubsystem::SetCategoryControls(const TMap<FFormKey, FCategoryControl>& Controls)
{
	if (Controls.OrderIndependentCompareEqual(CategoryControls)) return;
	CategoryControls = Controls;
	for (TPair<int32, FPlaying>& Pair : Playing)
	{
		FPlaying& P = Pair.Value;
		ApplyVolume(P);
		if (UAudioComponent* C = P.Component.Get())
		{
			float Pitch = 1.f;
			bool bPaused = false;
			ControlledVolume(P.Categories, &Pitch, &bPaused);
			C->SetPitchMultiplier(P.Pitch * Pitch);
			C->SetPaused(bPaused);
		}
	}
	if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: %d sound categories controlled by scripts"), CategoryControls.Num());
}

float UCEAudioSubsystem::GetControlledVolume(const FFormKey& Category)
{
	float Static = 1.f;
	TArray<FFormKey> Chain;
	GroupOf(Category, Static, &Chain);
	return ControlledVolume(Chain);
}

FString UCEAudioSubsystem::DescribeCategory(const FFormKey& Category)
{
	float Static = 1.f;
	TArray<FFormKey> Chain;
	GroupOf(Category, Static, &Chain);
	FString Out = FString::Printf(TEXT("static volume %.2f, chain:"), Static);
	const TSharedPtr<const FCEGameData> D = Data();
	for (const FFormKey& C : Chain)
	{
		FRecordData R;
		FString Error;
		const FString Name = D && D->GetDatabase().Read(C, R, Error) ? R.GetString(MakeTag("EDID")) : C.ToString();
		const FCategoryControl* Control = CategoryControls.Find(C);
		Out += FString::Printf(TEXT(" %s"), *Name);
		if (Control) Out += FString::Printf(TEXT(" [vol %.2f%s%s freq %.2f]"), Control->Volume, Control->bMuted ? TEXT(" muted") : TEXT(""), Control->bPaused ? TEXT(" paused") : TEXT(""), Control->Frequency);
	}
	float Pitch = 1.f;
	bool bPaused = false;
	const float V = ControlledVolume(Chain, &Pitch, &bPaused);
	return Out + FString::Printf(TEXT(" -> x%.2f volume, x%.2f pitch%s"), V, Pitch, bPaused ? TEXT(", paused") : TEXT(""));
}

int32 UCEAudioSubsystem::Start(FPlaying&& P)
{
	if (P.Categories.IsEmpty()) P.Categories = DefaultCategoriesOf(P.Group, !P.b2D || P.bAttached);
	const int32 Handle = NextHandle++;
	P.StartedAt = FPlatformTime::Seconds();
	FPlaying& Slot = Playing.Add(Handle, MoveTemp(P));
	// Already decoded: start now (no frame of delay).
	if (TSharedPtr<const FCEPcm> Pcm = GetPcm(Slot.PendingPath, !Slot.b2D, Slot.Effects, Slot.bLoop))
	{
		if (!Launch(Slot, Pcm.ToSharedRef()))
		{
			Playing.Remove(Handle);
			return 0;
		}
	}
	return Handle;
}

bool UCEAudioSubsystem::Launch(FPlaying& P, TSharedRef<const FCEPcm> Pcm)
{
	UWorld* World = GetWorld();
	if (!World || Pcm->Samples.IsEmpty()) return false;
	if (P.bAttached && !P.AttachTo.IsValid()) return false;
	// A radio line already on air: in as far as it's got (a song tuned into halfway); over already, nothing.
	const double Offset = P.AirStart > 0.0 ? FPlatformTime::Seconds() - P.AirStart : 0.0;
	if (Offset > 0.0 && Offset >= Pcm->Seconds() - 0.05) return false;
	UCEPcmWave* Wave = NewObject<UCEPcmWave>(this);
	Wave->Setup(Pcm, P.bLoop, P.LoopBegin, P.LoopEnd, P.LoopCount, FMath::Max(0.0, Offset));
	UAudioComponent* Component = NewObject<UAudioComponent>(P.bAttached ? P.AttachTo->GetOwner() : World->GetWorldSettings());
	Component->bAutoDestroy = true;
	Component->bIsUISound = false;
	Component->bAllowSpatialization = !P.b2D;
	Component->SetSound(Wave);
	float ScriptPitch = 1.f;
	bool bScriptPaused = false;
	ControlledVolume(P.Categories, &ScriptPitch, &bScriptPaused);
	Component->SetPitchMultiplier(P.Pitch * ScriptPitch);
	if (!P.b2D)
	{
		FSoundAttenuationSettings& A = Component->AttenuationOverrides;
		Component->bOverrideAttenuation = true;
		A.bAttenuate = true;
		A.bSpatialize = P.bPan;
		A.AttenuationShape = EAttenuationShape::Sphere;
		const float Start = FMath::Max(0.f, P.FalloffStart) * float(CEWorld::UnitsToCm);
		const float End = FMath::Max(P.FalloffEnd > 0 ? P.FalloffEnd : 2000.f, P.FalloffStart + 1.f) * float(CEWorld::UnitsToCm);
		A.AttenuationShapeExtents = FVector(Start, 0, 0);
		A.FalloffDistance = FMath::Max(1.f, End - Start);
		A.DistanceAlgorithm = EAttenuationDistanceModel::NaturalSound;
		A.dBAttenuationAtMax = CVarAudioFalloffDb.GetValueOnGameThread();
		// Into the room's reverb as much as its output model says (its "_verb" models send more).
		A.bEnableReverbSend = P.Effects.ReverbSend > 0.f;
		A.ReverbSendMethod = EReverbSendMethod::Manual;
		A.ManualReverbSendLevel = P.Effects.ReverbSend;
	}
	if (P.bAttached)
	{
		Component->SetupAttachment(P.AttachTo.Get());
	}
	else if (!P.b2D)
	{
		Component->SetWorldLocation(P.Location);
	}
	Component->RegisterComponentWithWorld(World);
	P.Component = Component;
	P.Wave = Wave;
	P.Duration = P.bLoop ? 0.0 : (Pcm->Seconds() - FMath::Max(0.0, Offset)) / FMath::Max(0.2f, P.Pitch);
	P.PendingPath.Reset();
	P.StartedAt = FPlatformTime::Seconds();
	ApplyVolume(P);
	Component->Play();
	if (bScriptPaused) Component->SetPaused(true);
	return true;
}

void UCEAudioSubsystem::ApplyVolume(FPlaying& P)
{
	if (UAudioComponent* C = P.Component.Get())
	{
		float V = P.Volume * GetGroupVolume(P.Group) * ControlledVolume(P.Categories);
		if (P.Group == TEXT("Music")) V *= CVarMusicVolume.GetValueOnGameThread();
		if (P.FadeOutUntil > 0.0)
		{
			const double Left = P.FadeOutUntil - FPlatformTime::Seconds();
			V *= FMath::Clamp(float(Left) / FMath::Max(0.01f, P.FadeFrom), 0.f, 1.f);
		}
		C->SetVolumeMultiplier(FMath::Max(V, 0.0001f));
	}
}

float UCEAudioSubsystem::GetRange(const FFormKey& Descriptor)
{
	const FResolved* R = Resolve(Descriptor);
	if (!R) return 0.f;
	if (R->Descriptor.Type == FSoundDescriptor::EType::Compound)
	{
		float Range = 0.f;
		for (const FFormKey& Child : R->Descriptor.Children)
		{
			if (Child != Descriptor) Range = FMath::Max(Range, GetRange(Child));
		}
		return Range;
	}
	if (!R->bHasOutput || !R->Output.IsPositional() || (R->Output.OutputType != 0 && !R->Output.bHasDistances)) return 0.f;
	return (R->Output.bHasDistances && R->Output.FadeOutEnd > 0 ? R->Output.FadeOutEnd : 2000.f) * float(CEWorld::UnitsToCm);
}

bool UCEAudioSubsystem::Loops(const FFormKey& Descriptor)
{
	const FResolved* R = Resolve(Descriptor);
	if (!R) return false;
	if (R->Descriptor.Type == FSoundDescriptor::EType::Compound)
	{
		for (const FFormKey& Child : R->Descriptor.Children)
		{
			if (Child != Descriptor && Loops(Child)) return true;
		}
		return false;
	}
	return R->Descriptor.Looping != FSoundDescriptor::ELooping::None;
}

FVector UCEAudioSubsystem::GetListener() const
{
	const UWorld* World = GetWorld();
	const APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (PC && PC->PlayerCameraManager) return PC->PlayerCameraManager->GetCameraLocation();
	return PC && PC->GetPawn() ? PC->GetPawn()->GetActorLocation() : FVector::ZeroVector;
}

void UCEAudioSubsystem::Stop(int32 Handle, float FadeSeconds)
{
	FPlaying* P = Playing.Find(Handle);
	if (!P) return;
	if (FadeSeconds > 0.f && P->Component.IsValid())
	{
		P->FadeOutUntil = FPlatformTime::Seconds() + FadeSeconds;
		P->FadeFrom = FadeSeconds;
		return;
	}
	if (UAudioComponent* C = P->Component.Get()) C->Stop();
	Playing.Remove(Handle);
}

bool UCEAudioSubsystem::IsPlaying(int32 Handle) const
{
	return Playing.Contains(Handle);
}

void UCEAudioSubsystem::SetVolume(int32 Handle, float Volume)
{
	if (FPlaying* P = Playing.Find(Handle))
	{
		P->Volume = Volume;
		ApplyVolume(*P);
	}
}

double UCEAudioSubsystem::GetDuration(int32 Handle) const
{
	const FPlaying* P = Playing.Find(Handle);
	return P ? P->Duration : 0.0;
}

bool UCEAudioSubsystem::ConditionsMet(const FFormKey& Descriptor)
{
	const FResolved* R = Resolve(Descriptor);
	return R && ConditionsMet(R->Descriptor);
}

bool UCEAudioSubsystem::ConditionsMet(const FSoundDescriptor& S) const
{
	// The script evaluator knows time of day, quest stages, weather...; functions it doesn't know count as met.
	if (S.RecordConditions.Num() == S.Conditions.Num() && S.Conditions.Num() > 0)
	{
		if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
		{
			return Scripts->PlayerConditionsHold(S.RecordConditions);
		}
	}
	// Runs of ORed conditions, ANDed together.
	bool bAll = true, bRun = false;
	for (int32 i = 0; i < S.Conditions.Num(); ++i)
	{
		const FSoundDescriptor::FCondition& C = S.Conditions[i];
		float Value = 0.f;
		bool bKnown = !C.bGlobal;
		switch (C.Function)
		{
		case 62: Value = (WeatherFlags & 0x04) ? 1.f : 0.f; break; // IsRaining
		case 75: Value = (WeatherFlags & 0x08) ? 1.f : 0.f; break; // IsSnowing
		case 266: Value = (WeatherFlags & 0x01) ? 1.f : 0.f; break; // IsPleasant
		case 267: Value = (WeatherFlags & 0x02) ? 1.f : 0.f; break; // IsCloudy
		case 300: Value = bInterior ? 1.f : 0.f; break; // IsInInterior
		default: bKnown = false; break;
		}
		bool bMet = true;
		if (bKnown)
		{
			switch (C.Compare)
			{
			case 0: bMet = Value == C.Value; break;
			case 1: bMet = Value != C.Value; break;
			case 2: bMet = Value > C.Value; break;
			case 3: bMet = Value >= C.Value; break;
			case 4: bMet = Value < C.Value; break;
			case 5: bMet = Value <= C.Value; break;
			default: break;
			}
		}
		bRun = bRun || bMet;
		if (!C.bOr || i == S.Conditions.Num() - 1)
		{
			bAll = bAll && bRun;
			bRun = false;
		}
	}
	return bAll;
}

void UCEAudioSubsystem::SetGroupVolume(FName Group, float Volume)
{
	GroupVolumes.Add(Group, FMath::Clamp(Volume, 0.f, 1.f));
	for (TPair<int32, FPlaying>& P : Playing) ApplyVolume(P.Value);
}

float UCEAudioSubsystem::GetGroupVolume(FName Group) const
{
	const float* V = GroupVolumes.Find(Group);
	return V ? *V : 1.f;
}

void UCEAudioSubsystem::SetAmbience(const FFormKey& Descriptor)
{
	BaseAmbience = Descriptor;
	UpdateAcousticVolumes(FPlatformTime::Seconds(), true);
}

void UCEAudioSubsystem::PlayAmbience(const FFormKey& Descriptor)
{
	if (Descriptor == AmbienceDescriptor) return;
	if (AmbienceHandle) Stop(AmbienceHandle, 1.5f);
	AmbienceDescriptor = Descriptor;
	AmbienceHandle = Descriptor.IsNull() ? 0 : Play(Descriptor, FVector::ZeroVector, nullptr, 1.f, true);
	if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: ambience %s"), *Descriptor.ToString());
}

// ---------------------------------------------------------------------------------------------------------------
// Reverb

static TAutoConsoleVariable<int32> CVarRegionSounds(TEXT("ce.Audio.RegionSounds"), 1,
	TEXT("Regions' ambient sounds (birds, gusts, crickets, cave creaks: REGN sound data). 0 off."), ECVF_Default);
static TAutoConsoleVariable<float> CVarRegionCheck(TEXT("ce.Audio.RegionCheckSeconds"), 1.f,
	TEXT("How often each region one-shot rolls its chance (seconds)."), ECVF_Default);

const FRegionSounds* UCEAudioSubsystem::RegionOf(const FFormKey& Region)
{
	if (Region.IsNull()) return nullptr;
	if (const TSharedPtr<const FRegionSounds>* Found = RegionCache.Find(Region)) return Found->Get();
	TSharedPtr<FRegionSounds> Sounds;
	FRecordData R;
	FString Error;
	const TSharedPtr<const FCEGameData> D = Data();
	FRegionSounds Decoded;
	if (D && D->GetDatabase().Read(Region, R, Error) && CEData::DecodeRegionSounds(R, Decoded)) Sounds = MakeShared<FRegionSounds>(MoveTemp(Decoded));
	RegionCache.Add(Region, Sounds);
	return Sounds.Get();
}

void UCEAudioSubsystem::SetRegions(const TArray<FFormKey>& InRegions)
{
	if (InRegions == Regions) return;
	Regions = InRegions;
	RebuildRegionSounds();
}

void UCEAudioSubsystem::RebuildRegionSounds()
{
	// The heard space's region (a cave's, a subway's) alone indoors; outdoors with the cell's. Regions that override
	// (flag 0x1) leave only the highest-priority overriding one's sounds.
	TArray<const FRegionSounds*> All;
	for (const FFormKey& R : Regions) if (const FRegionSounds* S = RegionOf(R)) All.Add(S);
	if (const FRegionSounds* S = RegionOf(SpaceRegion)) All.Add(S);
	const FRegionSounds* Override = nullptr;
	const FRegionSounds* Top = nullptr;
	for (const FRegionSounds* S : All)
	{
		if (S->bOverride && (!Override || S->Priority > Override->Priority)) Override = S;
		if (!S->Music.IsNull() && (!Top || S->Priority > Top->Priority)) Top = S;
	}
	RegionMusic = Top ? Top->Music : FFormKey();
	TArray<FRegionSounds::FEntry> Merged;
	for (const FRegionSounds* S : All)
	{
		if (Override && S != Override) continue;
		for (const FRegionSounds::FEntry& E : S->Sounds) if (!E.Sound.IsNull()) Merged.Add(E);
	}
	RegionSounds = MoveTemp(Merged);
	NextRegionCheck = 0.0;
	if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: %d regions (+ space region %s): %d region sounds, music %s"), Regions.Num(), *SpaceRegion.ToString(), RegionSounds.Num(), *RegionMusic.ToString());
}

void UCEAudioSubsystem::TickRegionSounds(double Now)
{
	const bool bOn = CVarRegionSounds.GetValueOnGameThread() != 0;
	if (Now < NextRegionCheck && bOn) return;
	NextRegionCheck = Now + FMath::Max(0.1f, CVarRegionCheck.GetValueOnGameThread());
	// Weather class: an entry plays in the classes its flags list (any, when the class isn't known: indoors).
	const uint32 Class = WeatherFlags & 0xF;
	TSet<FFormKey> Wanted;
	for (const FRegionSounds::FEntry& E : bOn ? RegionSounds : TArray<FRegionSounds::FEntry>())
	{
		if (Class && !bInterior && !(E.Flags & Class)) continue;
		const FResolved* R = Resolve(E.Sound);
		if (!R) continue;
		const bool bLoop = R->Descriptor.Looping != FSoundDescriptor::ELooping::None;
		if (bLoop)
		{
			if (!ConditionsMet(R->Descriptor)) continue;
			if (int32* H = RegionLoops.Find(E.Sound); H && IsPlaying(*H)) { Wanted.Add(E.Sound); continue; }
			if (FMath::FRand() >= E.Chance) continue;
			const int32 H = Play2D(E.Sound);
			if (H) { RegionLoops.Add(E.Sound, H); Wanted.Add(E.Sound); }
			continue;
		}
		if (FMath::FRand() >= E.Chance || !ConditionsMet(R->Descriptor)) continue;
		// A one-shot somewhere around: a bird in a tree, a creak across the room (2D if the sound has no falloff).
		const float Yaw = FMath::FRand() * 2.f * UE_PI;
		const float Distance = (bInterior ? FMath::FRandRange(4.f, 15.f) : FMath::FRandRange(15.f, 40.f)) * 100.f;
		const FVector At = GetListener() + FVector(FMath::Cos(Yaw) * Distance, FMath::Sin(Yaw) * Distance, FMath::FRandRange(0.f, bInterior ? 2.f : 8.f) * 100.f);
		Play(E.Sound, At);
	}
	for (auto It = RegionLoops.CreateIterator(); It; ++It)
	{
		if (!Wanted.Contains(It.Key())) { Stop(It.Value(), 2.f); It.RemoveCurrent(); }
	}
}

void UCEAudioSubsystem::SetAcousticSpace(const FFormKey& Space)
{
	BaseSpace = Space;
	UpdateAcousticVolumes(FPlatformTime::Seconds(), true);
}

void UCEAudioSubsystem::AddAcousticVolume(const UObject* Owner, const FFormKey& Space, const FTransform& Where, const FVector& HalfExtents, bool bSphere)
{
	if (Space.IsNull() || HalfExtents.GetMin() <= 0.0) return;
	AcousticVolumes.Add({ Owner, Space, Where, HalfExtents, bSphere });
	NextVolumeCheck = 0.0;
}

void UCEAudioSubsystem::RemoveAcousticVolumes(const UObject* Owner)
{
	if (AcousticVolumes.RemoveAll([Owner](const FAcousticVolume& V) { return V.Owner.Get() == Owner || !V.Owner.IsValid(); }) > 0) NextVolumeCheck = 0.0;
}

void UCEAudioSubsystem::UpdateAcousticVolumes(double Now, bool bForce)
{
	if (!bForce && Now < NextVolumeCheck) return;
	NextVolumeCheck = Now + 0.25;
	// The smallest volume the listener is inside (a room within a building's), else the place's own.
	const FVector Listener = GetListener();
	const FAcousticVolume* In = nullptr;
	double InSize = 0.0;
	for (const FAcousticVolume& V : AcousticVolumes)
	{
		if (!V.Owner.IsValid()) continue;
		const FVector Local = V.Where.InverseTransformPosition(Listener);
		const bool bInside = V.bSphere ? Local.Size() <= V.HalfExtents.X : FMath::Abs(Local.X) <= V.HalfExtents.X && FMath::Abs(Local.Y) <= V.HalfExtents.Y && FMath::Abs(Local.Z) <= V.HalfExtents.Z;
		const double Size = V.bSphere ? FMath::Cube(V.HalfExtents.X) : V.HalfExtents.X * V.HalfExtents.Y * V.HalfExtents.Z;
		if (bInside && (!In || Size < InSize)) { In = &V; InSize = Size; }
	}
	const FFormKey Heard = In ? In->Space : BaseSpace;
	if (Heard == AcousticSpace && !bForce) return;
	const bool bChanged = Heard != AcousticSpace;
	AcousticSpace = Heard;
	if (bChanged || bForce)
	{
		FFormKey Loop = BaseAmbience;
		FRecordData R;
		FString Error;
		FAcousticSpace Space;
		const TSharedPtr<const FCEGameData> D = Data();
		const bool bSpace = !Heard.IsNull() && D && D->GetDatabase().Read(Heard, R, Error) && CEData::DecodeAcousticSpace(R, Space);
		if (In && bSpace) Loop = Space.LoopingSound;
		PlayAmbience(Loop);
		const FFormKey Region = bSpace ? Space.Region : FFormKey();
		if (Region != SpaceRegion) { SpaceRegion = Region; RebuildRegionSounds(); }
		if (bChanged && CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: acoustic space %s%s"), *Heard.ToString(), In ? TEXT(" (placed volume)") : TEXT(""));
	}
	UpdateReverb();
}

void UCEAudioSubsystem::UpdateReverb()
{
	UWorld* World = GetWorld();
	if (!World) return;
	const int32 Setting = CVarAudioReverb.GetValueOnGameThread();
	if (Setting == ReverbSettingSeen && AcousticSpace == ReverbSpaceSeen) return;
	ReverbSettingSeen = Setting;
	ReverbSpaceSeen = AcousticSpace;
	FFormKey Wanted;
	FReverbParameters V;
	if (Setting && !AcousticSpace.IsNull())
	{
		if (const TSharedPtr<const FCEGameData> D = Data())
		{
			FRecordData R;
			FString Error;
			FAcousticSpace Space;
			if (D->GetDatabase().Read(AcousticSpace, R, Error) && CEData::DecodeAcousticSpace(R, Space) && !Space.Reverb.IsNull()
				&& D->GetDatabase().Read(Space.Reverb, R, Error) && CEData::DecodeReverb(R, V))
			{
				Wanted = Space.Reverb;
			}
		}
	}
	if (Wanted == ActiveReverb && bReverbOn == !Wanted.IsNull()) return;
	static const FName Tag(TEXT("CEAcousticSpace"));
	if (Wanted.IsNull())
	{
		if (bReverbOn) UGameplayStatics::DeactivateReverbEffect(World, Tag);
		bReverbOn = false;
		ActiveReverb = FFormKey();
		if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: no reverb"));
		return;
	}
	// The record's I3DL2-style levels (dB) and times, as the mixer's reverb takes them (gains, seconds).
	auto Gain = [](float Db) { return FMath::Pow(10.f, Db / 20.f); };
	if (!ReverbEffect) ReverbEffect = NewObject<UReverbEffect>(this);
	UReverbEffect* E = ReverbEffect;
	E->Density = FMath::Clamp(V.Density, 0.f, 1.f);
	E->Diffusion = FMath::Clamp(V.Diffusion, 0.f, 1.f);
	E->Gain = FMath::Clamp(Gain(V.RoomDb), 0.f, 1.f);
	E->GainHF = FMath::Clamp(Gain(V.RoomHfDb), 0.f, 1.f);
	E->DecayTime = FMath::Clamp(V.DecayMs / 1000.f, 0.1f, 20.f);
	E->DecayHFRatio = FMath::Clamp(V.DecayHfRatio, 0.1f, 2.f);
	E->ReflectionsGain = FMath::Clamp(Gain(V.ReflectionsDb), 0.f, 3.16f);
	E->ReflectionsDelay = FMath::Clamp(V.ReflectDelayMs / 1000.f, 0.f, 0.3f);
	E->LateGain = FMath::Clamp(Gain(V.ReverbDb), 0.f, 10.f);
	E->LateDelay = FMath::Clamp(V.ReverbDelayMs / 1000.f, 0.f, 0.1f);
	UGameplayStatics::ActivateReverbEffect(World, E, Tag, 1.f, 1.f, 0.5f);
	ActiveReverb = Wanted;
	bReverbOn = true;
	if (CVarAudioLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Audio: reverb %s (acoustic space %s): decay %.2f s, room %.0f dB, reflections %.0f dB, late %.0f dB"), *Wanted.ToString(), *AcousticSpace.ToString(),
			E->DecayTime, V.RoomDb, V.ReflectionsDb, V.ReverbDb);
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Music

void UCEAudioSubsystem::SetPlaceMusic(const FFormKey& MusicType)
{
	PlaceMusic = MusicType;
}

void UCEAudioSubsystem::PushMusic(const FFormKey& MusicType, FName Source)
{
	PopMusic(Source);
	FMusicState& S = MusicStack.AddDefaulted_GetRef();
	S.Type = MusicType;
	S.Source = Source;
	if (const TSharedPtr<const FCEGameData> D = Data())
	{
		FRecordData R;
		FString Error;
		FMusicType M;
		if (D->GetDatabase().Read(MusicType, R, Error) && CEData::DecodeMusicType(R, M)) S.Priority = M.Priority;
	}
}

void UCEAudioSubsystem::PopMusic(FName Source)
{
	MusicStack.RemoveAll([Source](const FMusicState& S) { return S.Source == Source; });
}

void UCEAudioSubsystem::StopMusic(float FadeSeconds)
{
	if (MusicHandle) Stop(MusicHandle, FadeSeconds);
	MusicHandle = 0;
	CurrentMusicType = FFormKey();
	MusicTrack = FFormKey();
}

FString UCEAudioSubsystem::DescribeMusic() const
{
	const FPlaying* P = Playing.Find(MusicHandle);
	return FString::Printf(TEXT("type %s, place %s, %d pushed, track %s%s"), *CurrentMusicType.ToString(), *PlaceMusic.ToString(), MusicStack.Num(),
		*MusicTrack.ToString(), P ? *FString::Printf(TEXT(" (%s%.0f s of %.0f)"), P->PendingPath.IsEmpty() ? TEXT("") : TEXT("loading, "),
			P->Wave.IsValid() ? P->Wave->GetPosition() : 0.0, P->Duration) : TEXT(" (between tracks)"));
}

bool UCEAudioSubsystem::StartMusicTrack(const FFormKey& Track, double FadeIn)
{
	const TSharedPtr<const FCEGameData> D = Data();
	if (!D) return false;
	FMusicTrack T;
	FRecordData R;
	FString Error;
	if (!D->GetDatabase().Read(Track, R, Error) || !CEData::DecodeMusicTrack(R, T)) return false;
	if (T.Type == FMusicTrack::EType::Palette)
	{
		// A palette: one of its tracks (conditions aren't evaluated).
		if (T.Tracks.IsEmpty()) return false;
		const FFormKey Pick = T.Tracks[FMath::RandRange(0, T.Tracks.Num() - 1)];
		return Pick != Track && StartMusicTrack(Pick, FadeIn);
	}
	MusicTrack = Track;
	const double Now = FPlatformTime::Seconds();
	if (T.Type == FMusicTrack::EType::Silent || T.File.IsEmpty())
	{
		NextMusicAt = Now + FMath::Max(1.f, T.Duration);
		if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: music silence %s for %.0f s"), *Track.ToString(), T.Duration);
		return true;
	}
	FString Path = CEData::NormalizeDataPath(T.File);
	if (!Path.StartsWith(TEXT("music/")) && !Path.StartsWith(TEXT("sound/"))) Path = TEXT("music/") + Path;
	if (!D->GetVfs().Exists(Path))
	{
		const FString Xwm = FPaths::ChangeExtension(Path, TEXT(".xwm"));
		if (!D->GetVfs().Exists(Xwm))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Audio: music %s: no file %s"), *Track.ToString(), *Path);
			NextMusicAt = Now + 5.0;
			return false;
		}
		Path = Xwm;
	}
	FPlaying P;
	P.PendingPath = Path;
	P.Group = TEXT("Music");
	P.Volume = 1.f;
	if (T.bHasLoop && T.LoopCount != 0)
	{
		P.bLoop = true;
		P.LoopBegin = T.LoopBegin;
		P.LoopEnd = T.LoopEnd;
		P.LoopCount = T.LoopCount == 0xFFFFFFFFu ? 0 : int32(FMath::Min<uint32>(T.LoopCount, 1000));
	}
	MusicHandle = Start(MoveTemp(P));
	NextMusicAt = 0.0;
	if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: music track %s: %s"), *Track.ToString(), *Path);
	return true;
}

void UCEAudioSubsystem::TickMusic(double Now)
{
	FFormKey Want = PlaceMusic;
	uint16 Best = 0;
	for (const FMusicState& S : MusicStack)
	{
		if (S.Priority >= Best) { Best = S.Priority; Want = S.Type; }
	}
	const TSharedPtr<const FCEGameData> D = Data();
	if (!D) return;
	FMusicType Type;
	FRecordData R;
	FString Error;
	const bool bHasType = !Want.IsNull() && D->GetDatabase().Read(Want, R, Error) && CEData::DecodeMusicType(R, Type);
	if (Want != CurrentMusicType)
	{
		if (MusicHandle) Stop(MusicHandle, bHasType && (Type.Flags & FMusicType::AbruptTransition) ? 0.2f : FMath::Max(1.f, Type.FadeSeconds));
		MusicHandle = 0;
		CurrentMusicType = Want;
		MusicTrack = FFormKey();
		MusicTrackIndex = -1;
		NextMusicAt = Now + (bHasType ? FMath::Min(2.0, double(Type.FadeSeconds)) : 0.0);
		if (CVarAudioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Audio: music type %s (%d tracks)"), *Want.ToString(), bHasType ? Type.Tracks.Num() : 0);
	}
	if (!bHasType || Type.Tracks.IsEmpty()) return;
	if (MusicHandle && Playing.Contains(MusicHandle)) return;
	MusicHandle = 0;
	if (NextMusicAt <= 0.0)
	{
		// A track just ended: a short breath before the next.
		NextMusicAt = Now + 1.0;
		if (Type.Flags & FMusicType::PlaysOneSelection && MusicTrackIndex >= 0) NextMusicAt = Now + 1e9;
		return;
	}
	if (Now < NextMusicAt) return;
	if (Type.Flags & (FMusicType::CycleTracks | FMusicType::MaintainTrackOrder)) MusicTrackIndex = (MusicTrackIndex + 1) % Type.Tracks.Num();
	else MusicTrackIndex = FMath::RandRange(0, Type.Tracks.Num() - 1);
	if (!StartMusicTrack(Type.Tracks[MusicTrackIndex], Type.FadeSeconds)) NextMusicAt = Now + 5.0;
}

// ---------------------------------------------------------------------------------------------------------------

void UCEAudioSubsystem::Tick(float DeltaTime)
{
	const double Now = FPlatformTime::Seconds();
	TArray<int32> Done;
	for (TPair<int32, FPlaying>& Pair : Playing)
	{
		FPlaying& P = Pair.Value;
		if (!P.PendingPath.IsEmpty())
		{
			if (P.bAttached && !P.AttachTo.IsValid()) { Done.Add(Pair.Key); continue; }
			FOutputEffects Effects = P.Effects;
			if (!CVarAudioEffects.GetValueOnGameThread()) Effects.Chain.Reset();
			if (const FCacheEntry* E = Cache.Find(PcmKey(P.PendingPath, !P.b2D, Effects)); E && E->bFailed) { Done.Add(Pair.Key); continue; }
			if (TSharedPtr<const FCEPcm> Pcm = GetPcm(P.PendingPath, !P.b2D, P.Effects, P.bLoop))
			{
				// Too late for a short one-shot? (decoded long after it was asked for)
				if (!P.bLoop && P.Group != TEXT("Music") && P.Group != TEXT("Voice") && Now - P.StartedAt > 0.75) { Done.Add(Pair.Key); continue; }
				if (!Launch(P, Pcm.ToSharedRef())) Done.Add(Pair.Key);
			}
			continue;
		}
		UAudioComponent* C = P.Component.Get();
		const UCEPcmWave* W = P.Wave.Get();
		if (!C || !W || W->IsFinished() || (!C->IsPlaying() && Now - P.StartedAt > 0.5))
		{
			if (C) C->Stop();
			Done.Add(Pair.Key);
			continue;
		}
		if (P.FadeOutUntil > 0.0)
		{
			if (Now >= P.FadeOutUntil) { C->Stop(); Done.Add(Pair.Key); continue; }
			ApplyVolume(P);
		}
	}
	for (const int32 H : Done) Playing.Remove(H);
	TickMusic(Now);
	if (AcousticVolumes.Num()) UpdateAcousticVolumes(Now, false);
	if (RegionSounds.Num() || RegionLoops.Num()) TickRegionSounds(Now);
	if (OnAir.Num() || PlayerRadioHandle) TickRadios(Now);
	UpdateReverb();

	// Keep the decoded cache within budget (dropping what's least recently used and not playing).
	const int64 Budget = int64(CVarAudioCacheMB.GetValueOnGameThread() * 1024 * 1024);
	if (CacheBytes > Budget)
	{
		TArray<TPair<double, FString>> Order;
		for (const TPair<FString, FCacheEntry>& E : Cache)
		{
			if (E.Value.Pcm.IsValid() && E.Value.Pcm.IsUnique()) Order.Emplace(E.Value.LastUsed, E.Key);
		}
		Order.Sort([](const TPair<double, FString>& A, const TPair<double, FString>& B) { return A.Key < B.Key; });
		for (const TPair<double, FString>& O : Order)
		{
			if (CacheBytes <= Budget * 3 / 4) break;
			CacheBytes -= Cache[O.Value].Pcm->Samples.Num() * 2;
			Cache.Remove(O.Value);
		}
	}
}

FString UCEAudioSubsystem::Describe() const
{
	int32 Loaded = 0, Pending = 0;
	for (const TPair<FString, FCacheEntry>& E : Cache) (E.Value.Pcm ? Loaded : Pending) += 1;
	return FString::Printf(TEXT("%d playing, %d files decoded (%.1f MB), %d decoding; music: %s; ambience %s"), Playing.Num(), Loaded,
		CacheBytes / 1048576.0, Pending, *DescribeMusic(), *AmbienceDescriptor.ToString());
}

void UCEAudioSubsystem::Deinitialize()
{
	for (TPair<int32, FPlaying>& P : Playing)
	{
		if (UAudioComponent* C = P.Value.Component.Get()) C->Stop();
	}
	Playing.Reset();
	for (TPair<FString, FCacheEntry>& E : Cache)
	{
		if (E.Value.Task.IsValid()) E.Value.Task.Wait();
	}
	Cache.Reset();
	Super::Deinitialize();
}

// ---- Radio ----

static TAutoConsoleVariable<int32> CVarRadioLog(TEXT("ce.Audio.RadioLog"), 1, TEXT("Logs lines going on air and which radios play them."));

FFormKey UCEAudioSubsystem::DefaultObject(const TCHAR* EditorId)
{
	if (const FFormKey* Known = DefaultObjects.Find(EditorId)) return *Known;
	FFormKey Out;
	const TSharedPtr<const FCEGameData> D = Data();
	FRecordData R;
	FString Error;
	const FFormKey Object = D ? D->GetDatabase().FindByEditorId(MakeTag("DFOB"), EditorId) : FFormKey();
	if (!Object.IsNull() && D->GetDatabase().Read(Object, R, Error)) Out = R.GetFormKey(MakeTag("DATA"));
	if (D) DefaultObjects.Add(EditorId, Out);
	return Out;
}

bool UCEAudioSubsystem::InRange(const FBroadcast& Line, const FVector& Where) const
{
	if (Line.bEverywhere) return true;
	if (Line.Space != CurrentSpace) return false;
	return FVector::Dist(Line.At, Where) <= FMath::Max(Line.RangeCm, 1.f);
}

bool UCEAudioSubsystem::RadioOn(const FRadioPlace& R) const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	return Scripts ? Scripts->IsRadioOn(R.Reference, R.Receiver.bStartsActive) : R.Receiver.bStartsActive;
}

float UCEAudioSubsystem::RadioFrequency(const FRadioPlace& R) const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	return Scripts ? Scripts->RadioFrequencyOf(R.Reference, R.Receiver.Frequency) : R.Receiver.Frequency;
}

int32 UCEAudioSubsystem::PlayRadioLine(const FOnAir& Air, const FVector* Where, const FFormKey& Model, float Volume)
{
	TGuardValue<bool> Starting(bStartingRadio, true);
	TGuardValue<double> At(RadioAirStart, Air.AirStart);
	TGuardValue<float> Loud(RadioVolume, Volume);
	return PlayVoice(Air.Line.Path, Where, nullptr, Model);
}

void UCEAudioSubsystem::AddRadio(const UObject* Owner, const FFormKey& Reference, const FVector& Location, const FRadioReceiver& Receiver)
{
	Radios.Add({ Owner, Reference, Location, Receiver });
	NextRadioCheck = 0.0;
}

void UCEAudioSubsystem::RemoveRadios(const UObject* Owner)
{
	for (int32 i = Radios.Num() - 1; i >= 0; --i)
	{
		if (Radios[i].Owner.Get() != Owner && Radios[i].Owner.IsValid()) continue;
		if (Radios[i].Handle) Stop(Radios[i].Handle, 0.3f);
		Radios.RemoveAt(i);
	}
}

void UCEAudioSubsystem::SetPlayerRadio(bool bOn, float Frequency)
{
	if (bOn == bPlayerRadioOn && FMath::IsNearlyEqual(Frequency, PlayerFrequency, 0.01f)) return;
	bPlayerRadioOn = bOn;
	PlayerFrequency = Frequency;
	// The host's is kept in the game's saves.
	if (UCEScriptSubsystem* Scripts = GetWorld() && GetWorld()->GetNetMode() != NM_Client ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->SetPlayerRadioSaved(bOn, Frequency);
	if (PlayerRadioHandle) { Stop(PlayerRadioHandle, 0.2f); PlayerRadioHandle = 0; }
	PlayerRadioAir = 0.0;
	NextRadioCheck = 0.0;
	if (CVarRadioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Radio: Pip-Boy %s %.1f"), bOn ? TEXT("on") : TEXT("off"), Frequency);
}

bool UCEAudioSubsystem::DescribeTransmitter(const FFormKey& Transmitter, const FFormKey& Quest, FBroadcast& B)
{
	UCEScriptSubsystem* S = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> D = Data();
	FRecordData R;
	FString Error;
	FRadioTransmitter Tx;
	if (!S || !D || !D->GetDatabase().Read(Transmitter, R, Error) || !CEData::DecodeRadioTransmitter(R, Tx) || S->IsDisabled(Transmitter)) return false;
	B.Transmitter = Transmitter;
	B.Frequency = S->RadioFrequencyOf(Transmitter, Tx.Frequency);
	B.bEverywhere = Tx.IsEverywhere();
	B.RangeCm = Tx.MaxRange * float(CEWorld::UnitsToCm);
	FPlacement At;
	if (S->FindReference(Transmitter, At)) B.At = S->ToUnrealAt(Transmitter, At.Position);
	const FFormKey Cell = S->CurrentCellOf(Transmitter);
	const FFormKey World = Cell.IsNull() ? FFormKey() : D->GetDatabase().GetCellWorld(Cell);
	B.Space = World.IsNull() ? Cell : World;
	FRecordData QuestRecord;
	if (!Quest.IsNull() && D->GetDatabase().Read(Quest, QuestRecord, Error)) B.Station = D->GetText(QuestRecord, MakeTag("FULL"));
	return true;
}

void UCEAudioSubsystem::RefreshQuestStations()
{
	UCEScriptSubsystem* S = GetWorld() && GetWorld()->GetNetMode() != NM_Client ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	FCEQuests* Quests = S ? S->GetQuests() : nullptr;
	const double Now = FPlatformTime::Seconds();
	if (!Quests || (Quests->GetHoldGeneration() == QuestStationsGeneration && Now < NextQuestStations)) return;
	QuestStationsGeneration = Quests->GetHoldGeneration();
	NextQuestStations = Now + 5.0; // (moved, enabled or disabled transmitters)
	const TSharedPtr<const FCEGameData> D = Data();
	if (!D) return;
	QuestStations.Reset();
	Quests->ForEachHeld([&](const FFormKey& Target, const TArray<TPair<FFormKey, int32>>& By)
	{
		bool* Known = IsTransmitterCache.Find(Target);
		if (!Known)
		{
			FRecordData R;
			FString Error;
			Known = &IsTransmitterCache.Add(Target, D->GetDatabase().Read(Target, R, Error) && R.Get(MakeTag("XRDO")).Num() >= 16);
		}
		if (!*Known) return;
		for (const TPair<FFormKey, int32>& Holder : By)
		{
			if (!Quests->IsRunning(Holder.Key)) continue;
			// The Pip-Boy's dial covers the broadcast band; intercoms and PA systems sit on frequencies outside it.
			FBroadcast B;
			if (DescribeTransmitter(Target, Holder.Key, B) && !B.Station.IsEmpty() && B.Frequency >= 80.f && B.Frequency <= 110.f) QuestStations.Add(Target, B);
			break;
		}
	});
}

FString UCEAudioSubsystem::DescribeStation(const FFormKey& Transmitter) const
{
	const FBroadcast* B = QuestStations.Find(Transmitter);
	if (!B) B = LastLines.Find(Transmitter);
	if (!B) return TEXT("?");
	return FString::Printf(TEXT("%s, at %s in %s (here %s), %.0f m of %.0f m"), B->bEverywhere ? TEXT("everywhere") : TEXT("radius"), *B->At.ToCompactString(),
		*B->Space.ToString(), *CurrentSpace.ToString(), FVector::Dist(B->At, GetListener()) / 100.0, B->RangeCm / 100.0);
}

TArray<UCEAudioSubsystem::FStation> UCEAudioSubsystem::GetStations() const
{
	const_cast<UCEAudioSubsystem*>(this)->RefreshQuestStations();
	TArray<FStation> Out;
	const FVector Listener = GetListener();
	TSet<FFormKey> Listed;
	for (const TPair<FFormKey, FStation>& S : StationsHeard)
	{
		FStation Station = S.Value;
		const FBroadcast* Last = QuestStations.Find(S.Key);
		if (!Last) Last = LastLines.Find(S.Key);
		Station.bInRange = Last && InRange(*Last, Listener);
		if (Last) Station.Frequency = Last->Frequency;
		if (!Station.Name.IsEmpty()) { Out.Add(Station); Listed.Add(S.Key); }
	}
	// Stations whose quests run but that haven't said anything yet: listed while in range.
	for (const TPair<FFormKey, FBroadcast>& Q : QuestStations)
	{
		if (Listed.Contains(Q.Key) || !InRange(Q.Value, Listener)) continue;
		Out.Add({ Q.Key, Q.Value.Station, Q.Value.Frequency, true });
	}
	Out.Sort([](const FStation& A, const FStation& B) { return A.Name < B.Name; });
	return Out;
}

void UCEAudioSubsystem::Broadcast(const FBroadcast& Line, double SecondsAgo)
{
	FOnAir& Air = OnAir.FindOrAdd(Line.Transmitter);
	Air.Line = Line;
	Air.AirStart = FPlatformTime::Seconds() - FMath::Max(SecondsAgo, 0.0);
	LastLines.Add(Line.Transmitter, Line);
	if (!Line.Station.IsEmpty())
	{
		FStation& S = StationsHeard.FindOrAdd(Line.Transmitter);
		S.Transmitter = Line.Transmitter;
		S.Name = Line.Station;
		S.Frequency = Line.Frequency;
	}
	if (CVarRadioLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Radio: on air %.1f (%s, %s): %s %.1f s%s"), Line.Frequency, *Line.Station, *Line.Transmitter.ToString(),
			Line.Path.IsEmpty() ? TEXT("(no file)") : *Line.Path, Line.Seconds, Line.bEverywhere ? TEXT(", everywhere") : TEXT(""));
	}
	TickRadios(Air.AirStart);
}

void UCEAudioSubsystem::TickRadios(double Now)
{
	// Over (its time is up): off air.
	for (auto It = OnAir.CreateIterator(); It; ++It)
	{
		if (Now > It.Value().AirStart + It.Value().Line.Seconds + 0.5) It.RemoveCurrent();
	}
	const bool bForce = NextRadioCheck == 0.0;
	if (!bForce && Now < NextRadioCheck) return;
	NextRadioCheck = Now + 0.5;
	auto Tuned = [](float A, float B) { return FMath::Abs(A - B) < 0.05f; };
	auto Find = [&](float Frequency, const FVector& Where) -> const FOnAir*
	{
		for (const TPair<FFormKey, FOnAir>& A : OnAir)
		{
			if (Tuned(A.Value.Line.Frequency, Frequency) && !A.Value.Line.Path.IsEmpty() && InRange(A.Value.Line, Where)) return &A.Value;
		}
		return nullptr;
	};
	// World radios: each on and tuned to something on air in range plays it where it is.
	const FFormKey WorldModel = DefaultObject(TEXT("WorldRadioOutputModel_DO"));
	for (FRadioPlace& R : Radios)
	{
		const FOnAir* Air = R.Owner.IsValid() && RadioOn(R) ? Find(RadioFrequency(R), R.Location) : nullptr;
		if (!Air)
		{
			if (R.Handle) { Stop(R.Handle, 0.3f); R.Handle = 0; R.PlayingAir = 0.0; }
			continue;
		}
		if (R.Handle && R.PlayingAir == Air->AirStart && IsPlaying(R.Handle)) continue;
		if (R.PlayingAir == Air->AirStart) continue; // it played this one out
		if (R.Handle) Stop(R.Handle, 0.1f);
		R.Handle = PlayRadioLine(*Air, &R.Location, R.Receiver.SoundModel.IsNull() ? WorldModel : R.Receiver.SoundModel, FMath::Max(0.05f, R.Receiver.Volume));
		R.PlayingAir = Air->AirStart;
		if (CVarRadioLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Radio: %s plays %s (%.1f s in)"), *R.Reference.ToString(), *Air->Line.Path, Now - Air->AirStart);
	}
	// The Pip-Boy: 2D, through the Pip-Boy's own models (voice or music).
	const FOnAir* Mine = bPlayerRadioOn ? Find(PlayerFrequency, GetListener()) : nullptr;
	if (!Mine)
	{
		if (PlayerRadioHandle) { Stop(PlayerRadioHandle, 0.3f); PlayerRadioHandle = 0; }
		PlayerRadioAir = 0.0;
		return;
	}
	if (PlayerRadioAir == Mine->AirStart) return;
	if (PlayerRadioHandle) Stop(PlayerRadioHandle, 0.1f);
	const FFormKey Model = DefaultObject(Mine->Line.bMusic ? TEXT("PipboyMusicOutputModel_DO") : TEXT("PipboyVoiceOutputModel_DO"));
	PlayerRadioHandle = PlayRadioLine(*Mine, nullptr, Model, 1.f);
	PlayerRadioAir = Mine->AirStart;
}

bool UCEAudioSubsystem::GetPlayerRadioWave(TArray<float>& Out, int32 Points) const
{
	const FPlaying* P = PlayerRadioHandle ? Playing.Find(PlayerRadioHandle) : nullptr;
	const UCEPcmWave* Wave = P ? P->Wave.Get() : nullptr;
	return Wave && Wave->WaveNow(Out, Points, 0.02f);
}
