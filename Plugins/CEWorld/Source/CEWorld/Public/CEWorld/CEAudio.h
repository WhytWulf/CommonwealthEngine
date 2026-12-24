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
	void Setup(TSharedRef<const FCEPcm> InPcm, bool bInLoop, double LoopBeginSeconds = 0.0, double LoopEndSeconds = 0.0, int32 InLoopCount = 0, double StartSeconds = 0.0);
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
	/** What's playing now as Points samples (-1..1) over the next Seconds, for drawing a wave; false once over. */
	bool WaveNow(TArray<float>& Out, int32 Points, float Seconds) const;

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
		USceneComponent* AttachTo = nullptr, FName Group = NAME_None, bool bPan = true, const FFormKey& OutputModel = FFormKey());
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
	/** Where the player is (an acoustic space, ASPC): its reverb is the room's sound (null: none, the open air). Placed
	 *  acoustic volumes the listener is inside override it (and the ambience) while inside. */
	void SetAcousticSpace(const FFormKey& AcousticSpace);
	/** A placed acoustic space (ASPC reference): a box (half extents, cm) or a sphere (radius = X), owned by a cell. */
	void AddAcousticVolume(const UObject* Owner, const FFormKey& Space, const FTransform& Where, const FVector& HalfExtents, bool bSphere);
	void RemoveAcousticVolumes(const UObject* Owner);
	/** Radio. A line goes on air on a frequency (a station's scene): radios tuned to it play it where they are, through
	 *  their sound model; the player's Pip-Boy plays it if tuned. Late tuners join mid-line. */
	struct FBroadcast
	{
		FFormKey Transmitter;
		/** The station's name (its quest's), for the Pip-Boy's list. */
		FString Station;
		float Frequency = 0.f;
		bool bEverywhere = true;
		/** Radius transmitters: where (cm), how far (cm), and in which space (an interior cell or a worldspace). */
		FVector At = FVector::ZeroVector;
		float RangeCm = 0.f;
		FFormKey Space;
		FString Path;
		float Seconds = 0.f;
		/** A song (the line's sound) rather than speech. */
		bool bMusic = false;
		FString Subtitle;
	};
	/** SecondsAgo: it went on air that long ago (a player joining hears the rest of it). */
	void Broadcast(const FBroadcast& Line, double SecondsAgo = 0.0);
	/** How long the transmitter's line has been on air (negative: nothing on air). */
	double OnAirFor(const FFormKey& Transmitter) const { const FOnAir* A = OnAir.Find(Transmitter); return A ? FPlatformTime::Seconds() - A->AirStart : -1.0; }
	/** A transmitter as it is now (its XRDO, script frequency, place, space) and its station's name (the quest's):
	 *  false if it doesn't transmit or is disabled. The line's own fields are left. */
	bool DescribeTransmitter(const FFormKey& Transmitter, const FFormKey& Quest, FBroadcast& Out);
	/** A placed radio (owned by a cell); its reference decides on/off and frequency overrides through the scripts. */
	void AddRadio(const UObject* Owner, const FFormKey& Reference, const FVector& Location, const FRadioReceiver& Receiver);
	void RemoveRadios(const UObject* Owner);
	/** Where the listener is, for radius transmitters: an interior cell or a worldspace. */
	void SetSpace(const FFormKey& Space) { CurrentSpace = Space; }
	/** The player's Pip-Boy radio. */
	void SetPlayerRadio(bool bOn, float Frequency);
	bool IsPlayerRadioOn() const { return bPlayerRadioOn; }
	float GetPlayerRadioFrequency() const { return PlayerFrequency; }
	/** The Pip-Boy radio's sound now (the Pip-Boy's wave graph); false when nothing plays. */
	bool GetPlayerRadioWave(TArray<float>& Out, int32 Points) const;
	struct FStation { FFormKey Transmitter; FString Name; float Frequency = 0.f; bool bInRange = false; };
	/** Stations heard on air this session (newest first by frequency order), whether the player is in range. */
	TArray<FStation> GetStations() const;
	/** Debug: a station's reach and where it is from here. */
	FString DescribeStation(const FFormKey& Transmitter) const;
	/** The regions the player is in (an exterior cell's XCLR): their ambient sounds (REGN sound data) play by weather
	 *  class and chance; the heard acoustic space's region adds its own (caves, subways). */
	void SetRegions(const TArray<FFormKey>& Regions);
	/** The regions the player is in (IsPlayerInRegion). */
	const TArray<FFormKey>& GetRegions() const { return Regions; }
	/** The music of the regions set (the highest priority one's RDMO); null if none. */
	FFormKey GetRegionMusic() const { return RegionMusic; }
	/** The acoustic space heard now (a volume's, else the place's). */
	FFormKey GetAcousticSpace() const { return AcousticSpace; }
	/** Whether a descriptor's conditions allow it now (functions we can't evaluate count as met). */
	bool ConditionsMet(const FFormKey& Descriptor);

	/** What scripts set on a sound category (SoundCategory.SetVolume, Mute, Pause, SetFrequency): every sound in it or
	 *  under it (its parent chain) is heard so, playing ones at once. */
	struct FCategoryControl
	{
		float Volume = 1.f;
		float Frequency = 1.f;
		bool bMuted = false;
		bool bPaused = false;
		bool operator==(const FCategoryControl& O) const { return Volume == O.Volume && Frequency == O.Frequency && bMuted == O.bMuted && bPaused == O.bPaused; }
	};
	/** Replaces every category's controls (those not given: as the records have them). */
	void SetCategoryControls(const TMap<FFormKey, FCategoryControl>& Controls);
	/** What scripts' controls make of a category's sounds' volume now (1: untouched, 0: muted). */
	float GetControlledVolume(const FFormKey& Category);
	/** Debug: a category's chain (itself up to the master) and its controls. */
	FString DescribeCategory(const FFormKey& Category);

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
	/** What an output model does to its sounds past placing them: its effect chain and how much reaches the room's reverb. */
	struct FOutputEffects
	{
		FFormKey ChainKey;
		TSharedPtr<const FAudioEffectChain> Chain;
		float ReverbSend = 0.f;
	};
	struct FResolved
	{
		FSoundDescriptor Descriptor;
		FSoundOutputModel Output;
		FOutputEffects Effects;
		bool bHasOutput = false;
		float CategoryVolume = 1.f;
		FName Group;
		/** Its category and that one's parents, up to the master. */
		TArray<FFormKey> Categories;
	};
	struct FPlaying
	{
		TWeakObjectPtr<UAudioComponent> Component;
		TWeakObjectPtr<UCEPcmWave> Wave;
		/** Waiting for its file: what to do once it's decoded. */
		FString PendingPath;
		FOutputEffects Effects;
		bool bLoop = false;
		/** A radio line: when it went on air (platform seconds), so it starts that far in. */
		double AirStart = 0.0;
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
		/** Its sound category chain (scripts' controls on any of them apply). */
		TArray<FFormKey> Categories;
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
	FName GroupOf(const FFormKey& Category, float& OutVolume, TArray<FFormKey>* OutChain = nullptr);
	/** Sounds played without a descriptor (speech, music, radio lines, files): the game's category for them. */
	TArray<FFormKey> DefaultCategoriesOf(FName Group, bool bPlaced);
	/** What scripts' controls make of a chain: a volume factor (0 muted), a pitch factor, paused. */
	float ControlledVolume(const TArray<FFormKey>& Chain, float* OutPitch = nullptr, bool* OutPaused = nullptr) const;
	TMap<FFormKey, FCategoryControl> CategoryControls;
	TMap<FName, TArray<FFormKey>> DefaultCategoryChains;
	/** Starts a decode if not cached; true if ready. */
	TSharedPtr<const FCEPcm> GetPcm(const FString& Path, bool bMono, const FOutputEffects& Effects = FOutputEffects(), bool bLoops = false);
	/** The cache's key: the file, folded to mono or not, through an effect chain or not. */
	static FString PcmKey(const FString& Path, bool bMono, const FOutputEffects& Effects);
	FOutputEffects EffectsOf(const FSoundOutputModel& Model);
	void UpdateReverb();
	FString FindFile(const FString& File) const;
	int32 Start(FPlaying&& Playing);
	bool Launch(FPlaying& Playing, TSharedRef<const FCEPcm> Pcm);
	void ApplyVolume(FPlaying& Playing);
	void TickMusic(double Now);
	bool StartMusicTrack(const FFormKey& Track, double FadeIn);

	TMap<FFormKey, TSharedPtr<FResolved>> Resolved;
	TMap<FFormKey, TSharedPtr<const FSoundOutputModel>> OutputModels;
	TMap<FFormKey, FSoundCategory> Categories;
	TMap<FFormKey, TSharedPtr<const FAudioEffectChain>> Chains;
	/** Heard now; the place's (cell / exterior) and its ambient loop; the placed volumes. */
	FFormKey AcousticSpace;
	FFormKey BaseSpace;
	FFormKey BaseAmbience;
	struct FAcousticVolume
	{
		TWeakObjectPtr<const UObject> Owner;
		FFormKey Space;
		FTransform Where;
		FVector HalfExtents = FVector::ZeroVector;
		bool bSphere = false;
	};
	TArray<FAcousticVolume> AcousticVolumes;
	struct FRadioPlace
	{
		TWeakObjectPtr<const UObject> Owner;
		FFormKey Reference;
		FVector Location = FVector::ZeroVector;
		FRadioReceiver Receiver;
		int32 Handle = 0;
		/** The line it's playing (its air start), so the next on air replaces it. */
		double PlayingAir = 0.0;
	};
	TArray<FRadioPlace> Radios;
	/** On air now per transmitter. */
	struct FOnAir { FBroadcast Line; double AirStart = 0.0; };
	TMap<FFormKey, FOnAir> OnAir;
	TMap<FFormKey, FStation> StationsHeard;
	/** Each station's last line (kept between lines: in range is where it was last heard from). */
	TMap<FFormKey, FBroadcast> LastLines;
	/** Transmitters running quests' aliases hold (host): stations listed before they've said anything. */
	TMap<FFormKey, FBroadcast> QuestStations;
	TMap<FFormKey, bool> IsTransmitterCache;
	uint32 QuestStationsGeneration = 0;
	double NextQuestStations = 0.0;
	void RefreshQuestStations();
	FFormKey CurrentSpace;
	bool bPlayerRadioOn = false;
	float PlayerFrequency = 0.f;
	int32 PlayerRadioHandle = 0;
	double PlayerRadioAir = 0.0;
	double NextRadioCheck = 0.0;
	/** Set while a radio line is being started: its air start (for a mid-line start) and loudness. */
	double RadioAirStart = 0.0;
	float RadioVolume = 1.f;
	bool bStartingRadio = false;
	TMap<FString, FFormKey> DefaultObjects;
	FFormKey DefaultDialogueModel;
	bool bDefaultDialogueModelKnown = false;
	FFormKey DefaultObject(const TCHAR* EditorId);
	bool InRange(const FBroadcast& Line, const FVector& Where) const;
	bool RadioOn(const FRadioPlace& R) const;
	float RadioFrequency(const FRadioPlace& R) const;
	int32 PlayRadioLine(const FOnAir& Air, const FVector* Where, const FFormKey& Model, float Volume);
	void TickRadios(double Now);
	/** Region sounds: the regions set, the heard space's region, the merged sound list, loops playing (by sound). */
	TArray<FFormKey> Regions;
	FFormKey SpaceRegion;
	FFormKey RegionMusic;
	TArray<FRegionSounds::FEntry> RegionSounds;
	TMap<FFormKey, int32> RegionLoops;
	TMap<FFormKey, TSharedPtr<const FRegionSounds>> RegionCache;
	double NextRegionCheck = 0.0;
	const FRegionSounds* RegionOf(const FFormKey& Region);
	void RebuildRegionSounds();
	void TickRegionSounds(double Now);
	double NextVolumeCheck = 0.0;
	void UpdateAcousticVolumes(double Now, bool bForce);
	void PlayAmbience(const FFormKey& Descriptor);
	/** The reverb in use (its record) and as given to the mixer (null when off). */
	FFormKey ActiveReverb;
	bool bReverbOn = false;
	int32 ReverbSettingSeen = -1;
	FFormKey ReverbSpaceSeen;
	UPROPERTY(Transient)
	TObjectPtr<class UReverbEffect> ReverbEffect;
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
