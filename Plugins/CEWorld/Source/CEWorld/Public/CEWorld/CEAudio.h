// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Sound/SoundWaveProcedural.h"
#include "CEData/FormKey.h"
#include "CEData/SoundRecords.h"
#include "CEWorld/CEAudioDecode.h"
#include "Async/Future.h"
#include <atomic>
#include "CEAudio.generated.h"

class UAudioComponent;
class USceneComponent;
class FCEGameData;

/** Plays from a shared decoded buffer (one decode serves every play), looping a region if asked. */
UCLASS()
class CEWORLD_API UCEPcmWave : public USoundWaveProcedural
{
	GENERATED_BODY()

public:
	void Setup(TSharedRef<const FCEPcm> InPcm, bool bInLoop, double LoopBeginSeconds = 0.0, double LoopEndSeconds = 0.0, int32 InLoopCount = 0);
	virtual int32 OnGeneratePCMAudio(TArray<uint8>& OutAudio, int32 NumSamples) override;
	virtual Audio::EAudioMixerStreamDataFormat::Type GetGeneratedPCMDataFormat() const override { return Audio::EAudioMixerStreamDataFormat::Int16; }
	bool IsFinished() const { return bFinished.load(); }
	/** Seconds played so far. */
	double GetPosition() const;
	/** Stops looping: plays on to the end. */
	void EndLoop() { bLoop = false; }
	/** How loud it is around what's playing now (0 silent .. 1 loud speech), for moving a speaker's lips. */
	float LoudnessNow() const;
	/** The mouth shape of what's playing now; false once it's over. */
	bool MouthNow(FCEMouthShape& Out) const;

private:
	TSharedPtr<const FCEPcm> Pcm;
	std::atomic<int64> Cursor{ 0 };
	std::atomic<int64> Played{ 0 };
	std::atomic<bool> bLoop{ false };
	std::atomic<bool> bFinished{ false };
	int64 LoopBegin = 0;
	int64 LoopEnd = 0;
	int32 LoopsLeft = 0;
};

/**
 * Game sound: sound descriptors (SNDR) resolved through their category (volume) and output model (positional or
 * not, how far they carry), files decoded in the background and cached, music (MUSC/MUST) and the acoustic
 * space's ambient loop. Plays locally: callers on the server tell clients through the game's own replication.
 */
UCLASS()
class CEWORLD_API UCEAudioSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	static UCEAudioSubsystem* Get(const UObject* WorldContext);

	/** A voice's loudness where it's playing now (0..1); -1 if it isn't playing (finished, or still decoding: 0). */
	float GetLoudness(int32 Handle) const;
	/** A voice's mouth shape where it's playing now; false if it isn't playing (still decoding: true, all closed). */
	bool GetMouthShape(int32 Handle, FCEMouthShape& Out) const;
	/** A descriptor, at a place (positional ones), or following a component. 0 if nothing will play. */
	int32 Play(const FFormKey& Descriptor, const FVector& Location, USceneComponent* AttachTo = nullptr, float Volume = 1.f);
	/** Not positional (UI, the player's own). */
	int32 Play2D(const FFormKey& Descriptor, float Volume = 1.f) { return Play(Descriptor, FVector::ZeroVector, nullptr, Volume, true); }
	int32 Play(const FFormKey& Descriptor, const FVector& Location, USceneComponent* AttachTo, float Volume, bool bForce2D);
	/** A file by data path ("sound/fx/..."), 2D unless a location is given. */
	int32 PlayFile(const FString& Path, bool bLoop, const FVector* Location = nullptr, float Volume = 1.f, float FalloffStart = 0.f, float FalloffEnd = 0.f,
		USceneComponent* AttachTo = nullptr, FName Group = NAME_None, bool bPan = true);
	/**
	 * A spoken line's recording, as its dialogue's audio output override (SOPM) says: the PA's plays unpanned at full
	 * volume near its speaker and fades with distance. Without one: positional from the speaker.
	 */
	int32 PlayVoice(const FString& Path, const FVector* Location, USceneComponent* AttachTo, const FFormKey& OutputModel);
	/** Plays an editor ID of a SNDR (debug and scripts' fallbacks). */
	int32 PlayEditorId(const FString& EditorId, const FVector* Location = nullptr);
	void Stop(int32 Handle, float FadeSeconds = 0.f);
	bool IsPlaying(int32 Handle) const;
	void SetVolume(int32 Handle, float Volume);
	/** How far (cm) a descriptor carries: 0 if it isn't positional (heard everywhere). */
	float GetRange(const FFormKey& Descriptor);
	/** Whether a descriptor (or any part of a compound one) loops. */
	bool Loops(const FFormKey& Descriptor);
	/** Where the player hears from. */
	FVector GetListener() const;
	/** Seconds a handle's sound lasts once ready (0 until decoded or for loops). */
	double GetDuration(int32 Handle) const;

	/** The music type for where the player is (cell XCMO / worldspace); null keeps the current. */
	void SetPlaceMusic(const FFormKey& MusicType);
	/** Overrides the place's music while set (e.g. combat, a quest's scripted music); last pushed with the highest priority wins. */
	void PushMusic(const FFormKey& MusicType, FName Source);
	void PopMusic(FName Source);
	void StopMusic(float FadeSeconds = 2.f);
	FString DescribeMusic() const;
	/** The ambient loop (acoustic space's SNAM). */
	void SetAmbience(const FFormKey& Descriptor);

	/** What descriptors' conditions see: the weather's kind (FWeather flags) and whether the player is indoors. */
	void SetWeatherFlags(uint8 Flags) { WeatherFlags = Flags; }
	void SetInterior(bool bIndoors) { bInterior = bIndoors; }
	/** Whether a descriptor's conditions allow it now (functions we can't evaluate count as met). */
	bool ConditionsMet(const FFormKey& Descriptor);

	/** Volumes the player sets (0-1), by group. */
	void SetGroupVolume(FName Group, float Volume);
	float GetGroupVolume(FName Group) const;

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UCEAudioSubsystem, STATGROUP_Tickables); }
	virtual bool IsTickableWhenPaused() const override { return true; }
	virtual void Deinitialize() override;

	/** For the debug command: what's loaded and playing. */
	FString Describe() const;

private:
	struct FResolved
	{
		FSoundDescriptor Descriptor;
		FSoundOutputModel Output;
		bool bHasOutput = false;
		float CategoryVolume = 1.f;
		FName Group;
	};
	struct FPlaying
	{
		TWeakObjectPtr<UAudioComponent> Component;
		TWeakObjectPtr<UCEPcmWave> Wave;
		/** Waiting for its file: what to do once it's decoded. */
		FString PendingPath;
		bool bLoop = false;
		bool b2D = true;
		/** Placed (fades with distance) but not panned: output models with fixed speaker levels. */
		bool bPan = true;
		FVector Location = FVector::ZeroVector;
		TWeakObjectPtr<USceneComponent> AttachTo;
		bool bAttached = false;
		float Volume = 1.f;
		float Pitch = 1.f;
		float FalloffStart = 0.f;
		float FalloffEnd = 0.f;
		FName Group;
		double LoopBegin = 0.0, LoopEnd = 0.0;
		int32 LoopCount = 0;
		double StartedAt = 0.0;
		double Duration = 0.0;
		double FadeOutUntil = -1.0;
		float FadeFrom = 1.f;
	};
	struct FMusicState
	{
		FFormKey Type;
		FName Source;
		uint16 Priority = 0;
	};

	TSharedPtr<const FCEGameData> Data() const;
	const FResolved* Resolve(const FFormKey& Descriptor);
	FName GroupOf(const FFormKey& Category, float& OutVolume);
	/** Starts a decode if not cached; true if ready. */
	TSharedPtr<const FCEPcm> GetPcm(const FString& Path, bool bMono);
	FString FindFile(const FString& File) const;
	int32 Start(FPlaying&& Playing);
	bool Launch(FPlaying& Playing, TSharedRef<const FCEPcm> Pcm);
	void ApplyVolume(FPlaying& Playing);
	void TickMusic(double Now);
	bool StartMusicTrack(const FFormKey& Track, double FadeIn);

	TMap<FFormKey, TSharedPtr<FResolved>> Resolved;
	TMap<FFormKey, TSharedPtr<const FSoundOutputModel>> OutputModels;
	TMap<FFormKey, FSoundCategory> Categories;
	TMap<FString, FFormKey> ByEditorId;
	struct FCacheEntry
	{
		TSharedPtr<const FCEPcm> Pcm;
		TFuture<TSharedPtr<const FCEPcm>> Task;
		double LastUsed = 0.0;
		bool bFailed = false;
	};
	TMap<FString, FCacheEntry> Cache;
	int64 CacheBytes = 0;
	TMap<int32, FPlaying> Playing;
	int32 NextHandle = 1;
	TMap<FName, float> GroupVolumes;

	FFormKey PlaceMusic;
	TArray<FMusicState> MusicStack;
	FFormKey CurrentMusicType;
	int32 MusicHandle = 0;
	FFormKey MusicTrack;
	int32 MusicTrackIndex = -1;
	double NextMusicAt = 0.0;
	uint8 WeatherFlags = 0;
	bool bInterior = true;
	bool ConditionsMet(const FSoundDescriptor& S) const;
	FFormKey AmbienceDescriptor;
	int32 AmbienceHandle = 0;
};
