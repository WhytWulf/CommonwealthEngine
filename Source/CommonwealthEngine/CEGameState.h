// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameStateBase.h"
#include "CEData/FormKey.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEAudio.h"
#include "CEGameModifiers.h"
#include "Net/Serialization/FastArraySerializer.h"
#include "CEGameState.generated.h"

class ACECellActor;

/** A form key as it travels over the network. */
USTRUCT()
struct FCENetForm
{
	GENERATED_BODY()

	UPROPERTY()
	FName Plugin;
	UPROPERTY()
	uint32 Id = 0;

	FCENetForm() = default;
	explicit FCENetForm(const FFormKey& Key) : Plugin(Key.Plugin), Id(Key.LocalId) {}
	FFormKey ToFormKey() const { return Id || !Plugin.IsNone() ? FFormKey(Plugin, Id) : FFormKey(); }
	bool operator==(const FCENetForm& Other) const { return Plugin == Other.Plugin && Id == Other.Id; }
};

/** Forms the host's scripts added to a form list the build menu reads (AddForm: mods' workshop menus and recipes). */
USTRUCT()
struct FCENetListAddition
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm List;
	UPROPERTY()
	TArray<FCENetForm> Added;
	bool operator==(const FCENetListAddition& Other) const { return List == Other.List && Added == Other.Added; }
};

/** A door or lid someone opened or closed (doors nobody touched stay as the data places them). */
USTRUCT()
struct FCENetDoor
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Door;
	UPROPERTY()
	bool bOpen = false;
};

/**
 * The game clock and weather, as the host runs them. Clients work out the current hour from the server's
 * world time, so only changes (a new weather, a set hour) travel.
 */
/** An image space modifier the host's scripts put on (a quest fade, a flash), as it replicates: times in server time. */
USTRUCT()
struct FCENetImageSpace
{
	GENERATED_BODY()

	UPROPERTY()
	FName Source;
	UPROPERTY()
	FCENetForm Form;
	UPROPERTY()
	double Start = 0.0;
	UPROPERTY()
	float Strength = 1.f;
	UPROPERTY()
	float FadeIn = 0.f;
	UPROPERTY()
	double FadeOutStart = -1.0;
	UPROPERTY()
	float FadeOut = 0.f;
	/** On one player's view alone (null: everyone's). */
	UPROPERTY()
	FCENetForm Player;

	bool operator==(const FCENetImageSpace& O) const
	{
		return Source == O.Source && Form == O.Form && Player == O.Player && Start == O.Start && Strength == O.Strength && FadeIn == O.FadeIn && FadeOutStart == O.FadeOutStart && FadeOut == O.FadeOut;
	}
};

/** What the host's scripts set on a sound category, for whose ears (null: the host's). */
USTRUCT()
struct FCENetSoundCategory
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Player;
	UPROPERTY()
	FCENetForm Category;
	UPROPERTY()
	float Volume = 1.f;
	UPROPERTY()
	float Frequency = 1.f;
	UPROPERTY()
	bool bMuted = false;
	UPROPERTY()
	bool bPaused = false;

	bool operator==(const FCENetSoundCategory& O) const
	{
		return Player == O.Player && Category == O.Category && Volume == O.Volume && Frequency == O.Frequency && bMuted == O.bMuted && bPaused == O.bPaused;
	}
};

/** What the host's scripts set on references that clients present: activation blocks, placed radios. */
USTRUCT()
struct FCENetReferenceState
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FCENetForm> Blocked;
	UPROPERTY()
	TArray<FCENetForm> BlockedHidden;
	UPROPERTY()
	TArray<FCENetForm> RadioOn;
	UPROPERTY()
	TArray<FCENetForm> RadioOff;
	UPROPERTY()
	TArray<FCENetForm> RadioTuned;
	UPROPERTY()
	TArray<float> RadioFrequency;
	/** Scripts' activate texts: references and their words, in step. */
	UPROPERTY()
	TArray<FCENetForm> Texted;
	UPROPERTY()
	TArray<FString> ActivateText;

	bool operator==(const FCENetReferenceState& O) const
	{
		return Blocked == O.Blocked && BlockedHidden == O.BlockedHidden && RadioOn == O.RadioOn && RadioOff == O.RadioOff && RadioTuned == O.RadioTuned && RadioFrequency == O.RadioFrequency
			&& Texted == O.Texted && ActivateText == O.ActivateText;
	}
};

/** A fire burning (Until in server time), as late joiners get it. */
USTRUCT()
struct FCENetFire
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Id = 0;
	UPROPERTY()
	FVector_NetQuantize At = FVector::ZeroVector;
	UPROPERTY()
	float Radius = 0.f;
	UPROPERTY()
	double Until = 0.0;
	bool operator==(const FCENetFire& O) const { return Id == O.Id && At == O.At && Radius == O.Radius && Until == O.Until; }
};

/** A placed object as scripts left it: moved or scaled, a material swap, an effect shader (late joiners too). */
/** Weather lying outdoors on the host (FCESurfaceState): wet, snow, sand, and the wind the snow lies in. */
USTRUCT()
struct FCENetSurface
{
	GENERATED_BODY()

	UPROPERTY()
	bool bValid = false;
	UPROPERTY()
	float Wet = 0.f;
	UPROPERTY()
	float Snow = 0.f;
	UPROPERTY()
	float Sand = 0.f;
	UPROPERTY()
	FVector2f Drift = FVector2f(1, 0);
	UPROPERTY()
	float DriftStrength = 0.f;
};

USTRUCT()
struct FCENetObjectLook
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Reference;
	UPROPERTY()
	bool bPlaced = false;
	/** Game units and radians, as the placement (FPlacement). */
	UPROPERTY()
	FVector3f Position = FVector3f::ZeroVector;
	UPROPERTY()
	FVector3f Rotation = FVector3f::ZeroVector;
	UPROPERTY()
	float Scale = 1.f;
	UPROPERTY()
	FCENetForm MaterialSwap;
	UPROPERTY()
	FCENetForm Shader;
	/** Gliding there (TranslateTo): from where (and its scale), since when (the server's world seconds), how long (0: not). */
	UPROPERTY()
	FVector3f FromPosition = FVector3f::ZeroVector;
	UPROPERTY()
	FVector3f FromRotation = FVector3f::ZeroVector;
	UPROPERTY()
	float FromScale = 1.f;
	UPROPERTY()
	double GlideStart = 0.0;
	UPROPERTY()
	float GlideSeconds = 0.f;

	bool operator==(const FCENetObjectLook& O) const
	{
		return Reference == O.Reference && bPlaced == O.bPlaced && Position == O.Position && Rotation == O.Rotation && Scale == O.Scale
			&& MaterialSwap == O.MaterialSwap && Shader == O.Shader && GlideSeconds == O.GlideSeconds && GlideStart == O.GlideStart
			&& FromPosition == O.FromPosition && FromRotation == O.FromRotation && FromScale == O.FromScale;
	}
};

/** Loose clutter the server's physics moved: where it is now (clients' copies are drawn there). */
USTRUCT()
struct FCENetLooseBody
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Reference;
	UPROPERTY()
	FVector_NetQuantize10 Location = FVector::ZeroVector;
	UPROPERTY()
	FRotator Rotation = FRotator::ZeroRotator;
};

/** A damaged object's look (destruction stage), as late joiners get it. */
USTRUCT()
struct FCENetDestruction
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Reference;
	UPROPERTY()
	FString Model;
	UPROPERTY()
	bool bGone = false;
	bool operator==(const FCENetDestruction& O) const { return Reference == O.Reference && Model == O.Model && bGone == O.bGone; }
};

/** A radio line on air (as late joiners get it: they hear the rest). */
USTRUCT()
struct FCENetBroadcast
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Transmitter;
	UPROPERTY()
	FString Station;
	UPROPERTY()
	float Frequency = 0.f;
	UPROPERTY()
	bool bEverywhere = true;
	UPROPERTY()
	FVector_NetQuantize At = FVector::ZeroVector;
	UPROPERTY()
	float RangeCm = 0.f;
	UPROPERTY()
	FCENetForm Space;
	UPROPERTY()
	FString Path;
	UPROPERTY()
	float Seconds = 0.f;
	UPROPERTY()
	bool bMusic = false;
	UPROPERTY()
	FString Subtitle;
	/** Server time it went on air. */
	UPROPERTY()
	double Start = 0.0;
};

/** A sound playing for everyone (as late joiners get it: still going when they arrive, a loop most often). */
USTRUCT()
struct FCENetSound
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Instance = 0;
	UPROPERTY()
	FCENetForm Descriptor;
	UPROPERTY()
	FVector_NetQuantize Location = FVector::ZeroVector;
	UPROPERTY()
	bool bPlaced = false;
	UPROPERTY()
	TObjectPtr<AActor> Follow;
	/** Server time it began. */
	UPROPERTY()
	double Start = 0.0;
};

USTRUCT()
struct FCENetSky
{
	GENERATED_BODY()

	/** Game hour at SyncTime; keeps counting past 24 (whole days). */
	UPROPERTY()
	float Hour = 10.f;
	/** Server world time (seconds) Hour was taken at. */
	UPROPERTY()
	float SyncTime = 0.f;
	/** Game seconds per real second (the game's default is 20). */
	UPROPERTY()
	float TimeScale = 20.f;
	UPROPERTY()
	FCENetForm Weather;
	/** The weather fading out while Weather fades in. */
	UPROPERTY()
	FCENetForm PreviousWeather;
	/** Server world time Weather started fading in. */
	UPROPERTY()
	float WeatherStart = 0.f;
	/** Game hour Weather came, to time the next change. */
	UPROPERTY()
	float WeatherHour = 0.f;
	/** The game world's weather setting (ECEWorldWeather): the host's, shown to everyone. */
	UPROPERTY()
	uint8 WorldWeather = 0;
};

/** Something built in a settlement (UCEWorkshopSubsystem's model), as it replicates: placed in game units. */
USTRUCT()
struct FCENetWorkshopItem : public FFastArraySerializerItem
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Reference;
	UPROPERTY()
	FCENetForm Base;
	UPROPERTY()
	FCENetForm Workbench;
	/** Script-placed (no workbench): its worldspace or interior cell. */
	UPROPERTY()
	FCENetForm Space;
	UPROPERTY()
	FVector3f Position = FVector3f::ZeroVector;
	UPROPERTY()
	FVector3f Rotation = FVector3f::ZeroVector;
	UPROPERTY()
	float Scale = 1.f;
	/** A wire's ends (empty for anything else). */
	UPROPERTY()
	FCENetForm WireFrom;
	UPROPERTY()
	FCENetForm WireTo;
	/** Scrapped references of the world use only Reference (FCENetWorkshop::Scrapped). */

	void PostReplicatedAdd(const struct FCENetWorkshop& Array);
	void PostReplicatedChange(const struct FCENetWorkshop& Array);
	void PreReplicatedRemove(const struct FCENetWorkshop& Array);
};

/** Settlements' changes: built things, or (bScrapped) references of the world scrapped. Deltas only travel. */
USTRUCT()
struct FCENetWorkshop : public FFastArraySerializer
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FCENetWorkshopItem> Items;
	UPROPERTY(NotReplicated)
	TObjectPtr<class ACEGameState> Owner;
	/** Set on every machine at BeginPlay: this one lists scrapped references. */
	bool bScrapped = false;

	bool NetDeltaSerialize(FNetDeltaSerializeInfo& DeltaParams)
	{
		return FFastArraySerializer::FastArrayDeltaSerialize<FCENetWorkshopItem, FCENetWorkshop>(Items, DeltaParams, *this);
	}
};

template<>
struct TStructOpsTypeTraits<FCENetWorkshop> : public TStructOpsTypeTraitsBase2<FCENetWorkshop>
{
	enum { WithNetDeltaSerializer = true };
};

/** A reference a script enabled or disabled on the host (its enable children follow it on every machine). */
USTRUCT()
struct FCENetEnable : public FFastArraySerializerItem
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Reference;
	UPROPERTY()
	bool bEnabled = false;

	void PostReplicatedAdd(const struct FCENetEnables& Array);
	void PostReplicatedChange(const struct FCENetEnables& Array);
};

USTRUCT()
struct FCENetEnables : public FFastArraySerializer
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FCENetEnable> Items;
	UPROPERTY(NotReplicated)
	TObjectPtr<class ACEGameState> Owner;
	/** Host: where each reference is in Items. */
	TMap<FFormKey, int32> Index;

	bool NetDeltaSerialize(FNetDeltaSerializeInfo& DeltaParams)
	{
		return FFastArraySerializer::FastArrayDeltaSerialize<FCENetEnable, FCENetEnables>(Items, DeltaParams, *this);
	}
};

template<>
struct TStructOpsTypeTraits<FCENetEnables> : public TStructOpsTypeTraitsBase2<FCENetEnables>
{
	enum { WithNetDeltaSerializer = true };
};

/** The sequence an object last played on the host (the vault door, a console, a lift), and when it started. */
USTRUCT()
struct FCENetAnimation : public FFastArraySerializerItem
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Reference;
	UPROPERTY()
	FString Sequence;
	/** Server world time it started. */
	UPROPERTY()
	double Start = 0.0;

	void PostReplicatedAdd(const struct FCENetAnimations& Array);
	void PostReplicatedChange(const struct FCENetAnimations& Array);
	void PreReplicatedRemove(const struct FCENetAnimations& Array);
};

USTRUCT()
struct FCENetAnimations : public FFastArraySerializer
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FCENetAnimation> Items;
	UPROPERTY(NotReplicated)
	TObjectPtr<class ACEGameState> Owner;

	bool NetDeltaSerialize(FNetDeltaSerializeInfo& DeltaParams)
	{
		return FFastArraySerializer::FastArrayDeltaSerialize<FCENetAnimation, FCENetAnimations>(Items, DeltaParams, *this);
	}
};

template<>
struct TStructOpsTypeTraits<FCENetAnimations> : public TStructOpsTypeTraitsBase2<FCENetAnimations>
{
	enum { WithNetDeltaSerializer = true };
};

/**
 * World state every player sees: the loaded cell and the doors toggled in it, the time and the weather.
 *
 * The host loads cells (ACEGameMode); remote players load the same cell from their own game data
 * when Cell replicates, and play door animations as Doors changes.
 */
/** A placed prop broken by damage (UCEDestructionSystem's breakable props): how far, and where it was hit. */
USTRUCT()
struct FCEBrokenProp
{
	GENERATED_BODY()

	UPROPERTY()
	FCENetForm Reference;
	/** 1: a piece knocked off; 2: broken apart. */
	UPROPERTY()
	uint8 Stage = 0;
	UPROPERTY()
	FVector_NetQuantize Impact = FVector::ZeroVector;
	UPROPERTY()
	FVector_NetQuantizeNormal Direction = FVector::ForwardVector;
	/** The cuts' seed: every machine breaks it the same way. */
	UPROPERTY()
	int32 Seed = 0;
	/** Where the host's falling pieces of this stage came to rest (empty while they fall): everyone's lie there. */
	UPROPERTY()
	TArray<FVector_NetQuantize> RestAt;
	UPROPERTY()
	TArray<FRotator> RestTurn;
};

UCLASS()
class COMMONWEALTHENGINE_API ACEGameState : public AGameStateBase
{
	GENERATED_BODY()

public:
	ACEGameState();
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Server: a new cell (forgets the old cell's doors). */
	void SetCell(const FFormKey& Cell);
	/** Server: everyone is outside in a worldspace; each player streams the cells around themselves. */
	void SetExterior(const FFormKey& World);
	/** Server: a door or lid changed. */
	void SetDoor(const FFormKey& Door, bool bOpen);
	/** Server: every door anyone opened or shut this game (saved with it), and back from a save (before its cell loads). */
	void SaveDoors(TArray<TPair<FFormKey, bool>>& Out) const;
	void RestoreDoors(const TArray<TPair<FFormKey, bool>>& Saved);
	/** What scripts last played on objects (FCESaveGame::Animations); restored ones are shown as far along as they were. */
	void SaveAnimations(TArray<struct FCESavedAnimation>& Out) const;
	void RestoreAnimations(const TArray<struct FCESavedAnimation>& Saved);
	/** Server: a lock changed (players' HUDs show it); clients: a lock as it is now, if it changed this session. */
	void SetLocked(const FFormKey& Reference, bool bLocked);
	TOptional<bool> GetLockChange(const FFormKey& Reference) const;

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	/** Current game hour (keeps counting past 24). */
	float GetGameHour() const;
	/** Server: jumps the clock to an hour of the current day (0..24), or the next day's if bNextDay. */
	void SetGameHour(float Hour);
	/** The whole clock (hours since the game began), as scripts set it. */
	void SetAbsoluteGameHour(double Hours);
	/** Names scripts or the player gave forms and references (mirrored from the scripts' state by the server). */
		/** A reference's given name, else its base's, else empty. */
	FString GivenNameOf(const FFormKey& Reference, const FFormKey& Base = FFormKey()) const;
	double NextGivenNamesCheck = 0.0;
	/** Server: the clock moves on (waiting, sleeping). */
	void PassHours(float Hours);
	/** Server: game seconds per real second. */
	void SetTimeScale(float Scale);
	/** Server: changes the weather (editor ID or "Plugin.esm:ID"), fading over the transition time unless bInstant. */
	bool ForceWeather(const FString& Name, bool bInstant, FString& OutMessage);
	/** Server: a script's weather (Weather.ForceActive / SetActive); bOverride keeps it until released (no climate changes). */
	void ScriptWeather(const FFormKey& Weather, bool bInstant, bool bOverride);
	/** Server: Weather.ReleaseOverride, the climate picks the weather again. */
	void ReleaseWeatherOverride() { bWeatherOverride = false; }
	FFormKey GetCurrentWeather() const { return Sky.Weather.ToFormKey(); }
	/** How far the current weather has faded in (1: fully). */
	float GetWeatherBlend() const;
	/** The weather fading out, while one fades in (else null). */
	FFormKey GetOutgoingWeather() const { return GetWeatherBlend() < 1.f ? Sky.PreviousWeather.ToFormKey() : FFormKey(); }
	/** Saved games: the clock and weather as they are, and putting them back (server). */
	void SaveSky(float& OutHour, float& OutTimeScale, FFormKey& OutWeather) const;
	void RestoreSky(float Hour, float TimeScale, const FFormKey& Weather);
	/** The world weather setting (ECEWorldWeather as a byte, for the save and the menus). Server sets it. */
	uint8 GetWorldWeather() const { return Sky.WorldWeather; }
	/** How far anyone sees outside now, game units (the Fog Gloom setting's fog); unlimited otherwise and indoors. */
	float GetSightLimit() const { return SightLimit; }
	void SetWorldWeather(uint8 Mode);
	/** The rules this game was started with (the New Game screen's; the host's in multiplayer). */
	const FCEGameModifiers& GetModifiers() const { return Modifiers; }
	/** Server: a new game's rules, or a loaded game's. */
	void SetModifiers(const FCEGameModifiers& To);
	/** "10:32, weather CommonwealthClear (fading in 40%), timescale 20". */
	FString DescribeSky() const;

	/** Server: settlements as the host's workshop model has them (kept in step with UCEWorkshopSubsystem). */
	void StartWorkshopReplication();
	/** Clients: a replicated settlement change, applied to this machine's workshop model. */
	void ApplyWorkshopItem(const FCENetWorkshopItem& Item, bool bScrappedList, bool bGone);

	/** Clients: the host's enable change or object animation, applied here. */
	void ApplyEnable(const FCENetEnable& Item);
	void ApplyAnimation(const FCENetAnimation& Item, bool bGone);

	/** Remote players: the cell loaded here from replication (null on the host, which has its own). */
	ACECellActor* GetClientCell() const { return ClientCell; }
	class ACEExteriorActor* GetClientExterior() const { return ClientExterior; }
	/** Client: the host says this player is in Place (an interior, or a worldspace when bOutside), laid out in Slot
	 *  (CEWorld::AreaOrigin): built here once the player's body has arrived there. */
	void LoadClientArea(const FFormKey& Place, bool bOutside, int32 Slot);
	/** The host's enable overrides as replicated (tests). */
	const TArray<FCENetEnable>& GetWorldEnables() const { return WorldEnables.Items; }

	/** Server: a sound everyone hears: placed at Location (null: not placed), or following Follow. An instance id
	 *  (0 if nothing will play); OnDone once it has finished here. */
	int32 GetPlayingSoundCount() const { return PlayingSounds.Num(); }
	int32 GetScriptMusicCount() const { return ScriptMusic.Num(); }
	int32 PlaySoundForAll(const FFormKey& Descriptor, const FVector* Location, AActor* Follow, TFunction<void()> OnDone = nullptr);
	void StopSoundForAll(int32 Instance, float FadeSeconds = 0.f);
	void SetSoundVolumeForAll(int32 Instance, float Volume);
	/** Server: a radio line on air for everyone (each player's radios and Pip-Boy decide whether they hear it). */
	void BroadcastForAll(const UCEAudioSubsystem::FBroadcast& Line);
	/** Server: a spoken line for everyone: the voice from the speaker (or a place), the subtitle near it. */
	void SpeakForAll(const FString& VoicePath, const FString& Speaker, const FString& Subtitle, float Seconds, AActor* Follow, const FVector* Location,
		const FFormKey& OutputModel = FFormKey(), const FFormKey& SpeakerForm = FFormKey(), bool bToPlayer = true);
	/** Whether a line is being said within Radius of Where now (as heard here); OutSpeakers: who's saying them. */
	bool IsLineBeingSaidNear(const FVector& Where, float Radius, TArray<FFormKey>* OutSpeakers = nullptr) const;
	/** Server: a speaker's line cut short (skipped) for everyone: its voice stops, its subtitle goes. */
	void StopSpeakingForAll(const FFormKey& SpeakerForm);
	/** Server: a quest's music (MusicType.Add / Remove) for everyone. */
	void ChangeMusicForAll(const FFormKey& Music, bool bAdd);

	/** Server -> everyone: fire on the ground (UCEFireSystem), it going out, an explosion. */
	UFUNCTION(NetMulticast, Reliable)
	void MulticastFireStarted(int32 Id, FVector_NetQuantize At, float Radius, float Seconds);
	UFUNCTION(NetMulticast, Reliable)
	void MulticastFireOut(int32 Id);
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastExplosion(FVector_NetQuantize At, float Radius, bool bFire);
	/** Server -> everyone: a breakable object's look at its stage (UCEDestructionSystem). */
	UFUNCTION(NetMulticast, Reliable)
	void MulticastDestructionStage(FCENetForm Reference, const FString& Model, bool bGone, bool bRestore);

private:
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastSound(FCENetForm Descriptor, FVector Location, bool bPlaced, AActor* Follow, int32 Instance);
	UFUNCTION(NetMulticast, Reliable)
	void MulticastStopSound(int32 Instance, float FadeSeconds);
	UFUNCTION(NetMulticast, Reliable)
	void MulticastSoundVolume(int32 Instance, float Volume);
	UFUNCTION(NetMulticast, Reliable)
	void MulticastBroadcast(FCENetForm Transmitter, const FString& Station, float Frequency, bool bEverywhere, FVector At, float RangeCm, FCENetForm Space,
		const FString& Path, float Seconds, bool bMusic, const FString& Subtitle);
	UFUNCTION(NetMulticast, Reliable)
	void MulticastSpeak(const FString& VoicePath, const FString& Speaker, const FString& Subtitle, float Seconds, AActor* Follow, FVector Location, bool bPlaced,
		FCENetForm OutputModel, FCENetForm SpeakerForm, bool bToPlayer);
	UFUNCTION(NetMulticast, Reliable)
	void MulticastStopSpeaking(FCENetForm SpeakerForm);
	/** Lines being said, as heard here: until when, and from where. */
	struct FHeardLine { double Until = 0.0; TWeakObjectPtr<AActor> Follow; FVector Location = FVector::ZeroVector; bool bPlaced = false; };
	TMap<FFormKey, FHeardLine> HeardLines;
	/** Speaker -> this machine's handle for the voice it's saying. */
	TMap<FFormKey, int32> LocalVoices;
public:
	/** How loud a speaker's line is where it's playing here (0..1), -1 if they aren't speaking (lip movement). */
	float VoiceLoudnessOf(const FFormKey& Speaker) const;
	/** The mouth shape a speaker's line asks for where it's playing here; false if they aren't speaking. */
	bool VoiceMouthOf(const FFormKey& Speaker, struct FCEMouthShape& Out) const;
private:
	/** Instance -> this machine's handle in the audio subsystem. */
	TMap<int32, int32> LocalSounds;
	int32 NextSoundInstance = 1;
	/** Sounds playing for everyone, and music scripts pushed (in order): state, for players joining later. */
	UPROPERTY(ReplicatedUsing = OnRep_PlayingSounds)
	TArray<FCENetSound> PlayingSounds;
	UFUNCTION()
	void OnRep_PlayingSounds();
	UPROPERTY(ReplicatedUsing = OnRep_OnAir)
	TArray<FCENetBroadcast> OnAir;
	UFUNCTION()
	void OnRep_OnAir();
	/** Lines started here from OnAir (each once). */
	TSet<FString> HeardAir;
	UPROPERTY(ReplicatedUsing = OnRep_ScriptMusic)
	TArray<FCENetForm> ScriptMusic;
	UFUNCTION()
	void OnRep_ScriptMusic();
	/** The music pushed here so far (to push and pop the difference). */
	TArray<FCENetForm> AppliedMusic;
	void ApplyScriptMusic();
	struct FSoundWait
	{
		int32 Instance = 0;
		TFunction<void()> OnDone;
		double Since = 0.0;
	};
	TArray<FSoundWait> SoundWaits;
	void TickSoundWaits();

	UPROPERTY(ReplicatedUsing = OnRep_Cell)
	FCENetForm Cell;

	UPROPERTY(ReplicatedUsing = OnRep_Doors)
	TArray<FCENetDoor> Doors;

	UPROPERTY(ReplicatedUsing = OnRep_Exterior)
	FCENetForm Exterior;

	UPROPERTY(Replicated)
	TArray<FCEGivenName> GivenNames;
	/** Script additions to the lists the build menu reads (clients' menus are built from the records plus these). */
	UPROPERTY(ReplicatedUsing = OnRep_WorkshopLists)
	TArray<FCENetListAddition> WorkshopLists;
	UFUNCTION()
	void OnRep_WorkshopLists();
	double NextWorkshopListsCheck = 0.0;
	/** The host's scripts' record edits (FCERecordEdits::ToBytes: recipes' costs, scrap items, junk...), so clients'
	 *  benches and build menu show what the host charges; late joiners get them as they join. */
	UPROPERTY(ReplicatedUsing = OnRep_RecordEdits)
	TArray<uint8> RecordEdits;
	UFUNCTION()
	void OnRep_RecordEdits();
	/** Host: the edit revision RecordEdits holds. Client: the bytes came before the game data (pushed once it's there). */
	int32 RecordEditsSent = -1;
	bool bRecordEditsPending = false;
	/** Locks unlocked or locked since the session started (bOpen: locked). */
	UPROPERTY(Replicated)
	TArray<FCENetDoor> Locks;

	UFUNCTION()
	void OnRep_Exterior();
	/** Client: the place this player is in (LoadClientArea), loaded once their body is there (Tick). */
	struct FClientArea { FFormKey Place; bool bOutside = false; int32 Slot = 0; } ClientArea;
	bool bClientAreaPending = false;
	void TryLoadClientArea();

	UPROPERTY(Transient)
	TObjectPtr<class ACEExteriorActor> ClientExterior;

	UFUNCTION()
	void OnRep_Cell();
	UFUNCTION()
	void OnRep_Doors();
	/** Brings the client's cell in line with Doors (animated unless bSnap). */
	void ApplyDoors(bool bSnap);

	UPROPERTY(Transient)
	TObjectPtr<ACECellActor> ClientCell;

	UPROPERTY(Replicated)
	FCENetSky Sky;
	/** Screen effects the host's scripts put on, for every player (players' own, a scope's, a chem's, stay local). */
	/** Scripts' sound category controls (each player hears their own). */
	UPROPERTY(Replicated)
	TArray<FCENetSoundCategory> SoundCategories;
	uint32 SoundCategoryRevisionSent = MAX_uint32;
	/** Server: copies the scripts' controls; everyone: applies those for the local player's ears. */
	void SyncSoundCategories();

	UPROPERTY(ReplicatedUsing = OnRep_ImageSpaces)
	TArray<FCENetImageSpace> ImageSpaces;
	UFUNCTION()
	void OnRep_ImageSpaces();
	void SyncImageSpaces();
	UPROPERTY(ReplicatedUsing = OnRep_ReferenceState)
	FCENetReferenceState ReferenceState;
	UFUNCTION()
	void OnRep_ReferenceState();
	void SyncReferenceState();
	double NextReferenceStateCheck = 0.0;
	/** Fires burning and objects damaged, as state (the multicasts show them live; these catch up late joiners). */
	UPROPERTY(ReplicatedUsing = OnRep_Fires)
	TArray<FCENetFire> Fires;
	UFUNCTION()
	void OnRep_Fires();
	UPROPERTY(ReplicatedUsing = OnRep_Destructions)
	TArray<FCENetDestruction> Destructions;
	UFUNCTION()
	void OnRep_Destructions();
	void SyncFiresAndDestruction();
	UPROPERTY(ReplicatedUsing = OnRep_ObjectLooks)
	TArray<FCENetObjectLook> ObjectLooks;
	UFUNCTION()
	void OnRep_ObjectLooks();
	void SyncObjectLooks();
	/** Drawn effect shaders on objects: by reference, the overlay and when it began. */
	struct FObjectShader { FFormKey Shader; TObjectPtr<class UMaterialInstanceDynamic> Overlay; TSharedPtr<struct FEffectShader> Data; double Start = 0.0; };
	TMap<FFormKey, FObjectShader> ObjectShaders;
	/** (Keeps their overlays from garbage collection.) */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UMaterialInstanceDynamic>> ObjectShaderOverlays;
	void TickObjectShaders();
	double NextObjectLookApply = 0.0;
	/** The host's surface cover (snow, sand, wet): clients' exteriors follow it rather than building their own. */
	UPROPERTY(Replicated)
	FCENetSurface Surface;
	void SyncSurface();
	void ApplySurface();
	TWeakObjectPtr<class ACEExteriorActor> SurfaceExterior;
	double NextExteriorSearch = 0.0;
	class ACEExteriorActor* FindExterior();
public:
	const FCENetSurface& GetSurface() const { return Surface; }
	const TArray<FCENetObjectLook>& GetObjectLooks() const { return ObjectLooks; }
private:
	UPROPERTY(ReplicatedUsing = OnRep_LooseBodies)
	TArray<FCENetLooseBody> LooseBodies;
	UFUNCTION()
	void OnRep_LooseBodies();
	void SyncLooseBodies();
	double NextLooseBodySync = 0.0;
public:
	const TArray<FCENetLooseBody>& GetMovedLooseBodies() const { return LooseBodies; }
private:
	UPROPERTY(Replicated)
	FCEGameModifiers Modifiers;

	UPROPERTY(Replicated)
	FCENetWorkshop WorkshopBuilt;
	UPROPERTY(Replicated)
	FCENetWorkshop WorkshopScrapped;
	void ResetWorkshopReplication();

	/** What the host's scripts enabled and disabled, and the sequences objects play (session-wide, so cells loaded
	 *  later, and players joining later, see the world as the host has it). */
	UPROPERTY(Replicated)
	FCENetEnables WorldEnables;
	UPROPERTY(Replicated)
	FCENetAnimations WorldAnimations;
	/** Lights shot out (session-wide, as WorldEnables). */
public:
	/** Server: a prop broken further (added or updated), or props whole again (players left: their cells unloaded). */
	void SetBrokenProp(const FCEBrokenProp& Prop);
	void RemoveBrokenProps(const TSet<FFormKey>& References);
	const TArray<FCEBrokenProp>& GetBrokenProps() const { return BrokenProps; }
private:
	UPROPERTY(ReplicatedUsing = OnRep_BrokenProps)
	TArray<FCEBrokenProp> BrokenProps;
	UFUNCTION()
	void OnRep_BrokenProps();

	UPROPERTY(ReplicatedUsing = OnRep_BrokenLights)
	TArray<FCENetForm> BrokenLights;
	UFUNCTION()
	void OnRep_BrokenLights();
	void ResetBrokenLights();
	void StartWorldReplication();
	void SetEnableItem(const FFormKey& Reference, bool bEnabled);
	void ResetEnableItems();
	void SetAnimationItem(const FFormKey& Reference, const FString& Sequence);
	FRandomStream WeatherRandom;
	/** The worldspace the weather was last chosen in (server). */
	FFormKey WeatherSpace;
	/** -CEWeather=, applied once the exterior is up. */
	FString PendingWeather;
	class ACEExteriorActor* FindExterior() const;
	void ChangeWeather(const FFormKey& Weather, bool bInstant);
	bool bWeatherOverride = false;
	float SightLimit = TNumericLimits<float>::Max();
};
