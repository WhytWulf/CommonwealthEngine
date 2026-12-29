// SPDX-License-Identifier: MIT
#include "CEGameState.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "CEData/EffectShader.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEWeaponModel.h"
#include "CECharacter.h"
#include "CESaveGame.h"
#include "CESettings.h"
#include "CEFire.h"
#include "Engine/Engine.h"
#include "CEDestruction.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEItemEdit.h"
#include "CEPlayerController.h"
#include "CEWorld/CEAudio.h"

#include "CommonwealthEngine.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEExteriorActor.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Net/UnrealNetwork.h"
#include "EngineUtils.h"
#include "Misc/CommandLine.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<float> CVarWeatherChangeHours(TEXT("ce.Weather.ChangeHours"), 4.f,
	TEXT("Game hours between weather changes (a new pick from the climate's list, by chance); 0 = never. The game's own timing isn't documented."));
static TAutoConsoleVariable<float> CVarWeatherTransition(TEXT("ce.Weather.TransitionSeconds"), 30.f,
	TEXT("Real seconds one weather takes to fade into the next."));

ACEGameState::ACEGameState()
{
	PrimaryActorTick.bCanEverTick = true;
	WeatherRandom.GenerateNewSeed();
	// Set here, not at BeginPlay: a joining player's first replicated items can arrive before it.
	WorkshopBuilt.Owner = this;
	WorkshopScrapped.Owner = this;
	WorkshopScrapped.bScrapped = true;
	WorldEnables.Owner = this;
	WorldAnimations.Owner = this;
}

void ACEGameState::BeginPlay()
{
	Super::BeginPlay();
	WorkshopBuilt.Owner = this;
	WorkshopScrapped.Owner = this;
	WorkshopScrapped.bScrapped = true;
	WorldEnables.Owner = this;
	WorldAnimations.Owner = this;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		Scripts->SavedDoorState = [Weak = TWeakObjectPtr<ACEGameState>(this)](const FFormKey& Door) -> TOptional<bool>
		{
			const ACEGameState* State = Weak.Get();
			if (!State) return {};
			const FCENetForm Key(Door);
			const FCENetDoor* Found = State->Doors.FindByPredicate([&](const FCENetDoor& D) { return D.Door == Key; });
			return Found ? TOptional<bool>(Found->bOpen) : TOptional<bool>();
		};
	}
	// (The host too: its cells show what scripts played on their objects as far along as it is, when loaded again.)
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		Scripts->HostClock = [Weak = TWeakObjectPtr<ACEGameState>(this)] { return Weak.IsValid() ? Weak->GetServerWorldTimeSeconds() : 0.0; };
	}
	if (HasAuthority())
	{
		StartWorkshopReplication();
		StartWorldReplication();
		// A new game's rules until a game starts (ACEGameMode::NewGame) or loads (what it was saved with).
		Modifiers = FCEGameModifiers::ForNewGame();
		Sky.WorldWeather = Modifiers.WorldWeather;
		float Value;
		if (FParse::Value(FCommandLine::Get(), TEXT("CEHour="), Value))
		{
			Sky.Hour = Value;
		}
		if (FParse::Value(FCommandLine::Get(), TEXT("CETimeScale="), Value))
		{
			Sky.TimeScale = FMath::Max(Value, 0.f);
		}
		FParse::Value(FCommandLine::Get(), TEXT("CEWeather="), PendingWeather);
		Sky.SyncTime = GetServerWorldTimeSeconds();
	}
}

float ACEGameState::GetGameHour() const
{
	return Sky.Hour + (float(GetServerWorldTimeSeconds()) - Sky.SyncTime) * Sky.TimeScale / 3600.f;
}

void ACEGameState::SetGameHour(float Hour)
{
	const float Now = GetGameHour();
	const float Day = FMath::FloorToFloat(Now / 24.f) * 24.f;
	Sky.Hour = Day + FMath::Fmod(FMath::Max(Hour, 0.f), 24.f);
	Sky.SyncTime = GetServerWorldTimeSeconds();
	Sky.WeatherHour = FMath::Min(Sky.WeatherHour, Sky.Hour);
}

void ACEGameState::SetAbsoluteGameHour(double Hours)
{
	Sky.Hour = float(FMath::Max(0.0, Hours));
	Sky.SyncTime = GetServerWorldTimeSeconds();
	Sky.WeatherHour = FMath::Min(Sky.WeatherHour, Sky.Hour);
}

FString ACEGameState::GivenNameOf(const FFormKey& Reference, const FFormKey& Base) const
{
	const FCEGivenName* Found = nullptr;
	for (const FCEGivenName& N : GivenNames)
	{
		const FFormKey Key = N.Form.ToKey();
		if (!Reference.IsNull() && Key == Reference) return N.Name;
		if (!Base.IsNull() && Key == Base) Found = &N;
	}
	return Found ? Found->Name : FString();
}

void ACEGameState::PassHours(float Hours)
{
	Sky.Hour = GetGameHour() + FMath::Max(Hours, 0.f);
	Sky.SyncTime = GetServerWorldTimeSeconds();
}

void ACEGameState::SaveSky(float& OutHour, float& OutTimeScale, FFormKey& OutWeather) const
{
	OutHour = GetGameHour();
	OutTimeScale = Sky.TimeScale;
	OutWeather = Sky.Weather.ToFormKey();
}

void ACEGameState::SetWorldWeather(uint8 Mode)
{
	if (!HasAuthority()) return;
	Mode = Mode < uint8(ECEWorldWeather::Num) ? Mode : 0;
	Modifiers.WorldWeather = Mode;
	if (Sky.WorldWeather == Mode) return;
	Sky.WorldWeather = Mode;
	UE_LOG(LogCommonwealth, Log, TEXT("World weather: %s"), WorldWeatherName(ECEWorldWeather(Mode)));
}

void ACEGameState::SetModifiers(const FCEGameModifiers& To)
{
	if (!HasAuthority()) return;
	Modifiers = To;
	Modifiers.WorldWeather = Sky.WorldWeather;
	SetWorldWeather(To.WorldWeather);
	UE_LOG(LogCommonwealth, Log, TEXT("Game modifiers: %s"), *Modifiers.Describe());
}

const FCEGameModifiers& FCEGameModifiers::Of(const UWorld* World)
{
	const ACEGameState* State = World ? World->GetGameState<ACEGameState>() : nullptr;
	return State ? State->GetModifiers() : FCESettings::Get().NewGame;
}

FCEGameModifiers FCEGameModifiers::ForNewGame()
{
	FCEGameModifiers Out = FCESettings::Get().NewGame;
	FString WorldWeather;
	if (FParse::Value(FCommandLine::Get(), TEXT("CEWorldWeather="), WorldWeather)) Out.WorldWeather = uint8(ParseWorldWeather(WorldWeather.ToLower()));
	return Out;
}

FString FCEGameModifiers::Describe() const
{
	static const TCHAR* Levels[] = { TEXT("the host's"), TEXT("the highest player's"), TEXT("the average") };
	return FString::Printf(TEXT("weather %s, levels from %s, zones %s, breakable props %s, party scaling %s, creature ambushes %s"),
		WorldWeatherName(ECEWorldWeather(WorldWeather)), Levels[FMath::Min<int32>(LevelsFrom, 2)], bZoneLevelsFollow ? TEXT("follow") : TEXT("locked"),
		bBreakableProps ? TEXT("on") : TEXT("off"), bPartyScaling ? TEXT("on") : TEXT("off"), bCreatureAmbush ? TEXT("on") : TEXT("off"));
}

void ACEGameState::RestoreSky(float Hour, float TimeScale, const FFormKey& Weather)
{
	Sky.Hour = FMath::Max(0.f, Hour);
	Sky.SyncTime = GetServerWorldTimeSeconds();
	Sky.TimeScale = FMath::Max(TimeScale, 0.f);
	if (!Weather.IsNull())
	{
		// As it was: no fade in.
		Sky.Weather = FCENetForm(Weather);
		Sky.PreviousWeather = Sky.Weather;
		Sky.WeatherStart = -1000.f;
		Sky.WeatherHour = Sky.Hour;
	}
}

void ACEGameState::SetTimeScale(float Scale)
{
	Sky.Hour = GetGameHour();
	Sky.SyncTime = GetServerWorldTimeSeconds();
	Sky.TimeScale = FMath::Max(Scale, 0.f);
}

ACEExteriorActor* ACEGameState::FindExterior() const
{
	if (!HasAuthority())
	{
		return ClientExterior;
	}
	// (The host's own outside first: friends elsewhere may have others loaded here, unseen.)
	ACEExteriorActor* Any = nullptr;
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It)
	{
		if (It->GetWorldSpace().IsNull()) continue;
		if (It->IsViewed()) return *It;
		if (!Any) Any = *It;
	}
	if (Any) return Any;
	return nullptr;
}

void ACEGameState::ChangeWeather(const FFormKey& Weather, bool bInstant)
{
	const FFormKey Current = Sky.Weather.ToFormKey();
	Sky.PreviousWeather = bInstant || Current.IsNull() ? FCENetForm(Weather) : Sky.Weather;
	Sky.Weather = FCENetForm(Weather);
	Sky.WeatherStart = GetServerWorldTimeSeconds();
	Sky.WeatherHour = GetGameHour();
	if (ACEExteriorActor* Outside = FindExterior())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Weather: %s (%s)%s"), *Outside->GetWeatherName(Weather), *Weather.ToString(), bInstant ? TEXT("") : TEXT(", fading in"));
	}
}

bool ACEGameState::ForceWeather(const FString& Name, bool bInstant, FString& OutMessage)
{
	ACEExteriorActor* Outside = FindExterior();
	const FFormKey Weather = Outside ? Outside->FindWeather(Name) : FFormKey();
	if (Weather.IsNull())
	{
		OutMessage = Outside ? FString::Printf(TEXT("No weather '%s' (use an editor ID from this climate or Plugin.esm:ID)"), *Name) : TEXT("Not outside");
		return false;
	}
	ChangeWeather(Weather, bInstant);
	OutMessage = DescribeSky();
	return true;
}

void ACEGameState::ScriptWeather(const FFormKey& Weather, bool bInstant, bool bOverride)
{
	if (!HasAuthority() || Weather.IsNull()) return;
	// The world weather setting outranks a mod's weather system (NAC picks its own all game), not a story's weather.
	const ECEWorldWeather Mode = ECEWorldWeather(Sky.WorldWeather);
	if (ACEExteriorActor* Outside = FindExterior(); Outside && Mode != ECEWorldWeather::Climate && !Outside->IsStoryWeather(Weather)
		&& !Outside->IsWorldWeatherChoice(Mode, Weather))
	{
		UE_LOG(LogCommonwealth, Verbose, TEXT("Weather: a script's %s set aside (world weather %s)"), *Outside->GetWeatherName(Weather), WorldWeatherName(Mode));
		return;
	}
	bWeatherOverride = bOverride;
	ChangeWeather(Weather, bInstant);
}

float ACEGameState::GetWeatherBlend() const
{
	return CVarWeatherTransition.GetValueOnGameThread() > 0.f
		? FMath::Clamp((float(GetServerWorldTimeSeconds()) - Sky.WeatherStart) / CVarWeatherTransition.GetValueOnGameThread(), 0.f, 1.f) : 1.f;
}

FString ACEGameState::DescribeSky() const
{
	const float Hour = FMath::Fmod(GetGameHour(), 24.f);
	ACEExteriorActor* Outside = FindExterior();
	const FString Weather = Outside ? Outside->GetWeatherName(Sky.Weather.ToFormKey()) : FString();
	const float Blend = CVarWeatherTransition.GetValueOnGameThread() > 0.f
		? FMath::Clamp((float(GetServerWorldTimeSeconds()) - Sky.WeatherStart) / CVarWeatherTransition.GetValueOnGameThread(), 0.f, 1.f) : 1.f;
	return FString::Printf(TEXT("%02d:%02d, weather %s%s, timescale %g"), int32(Hour), int32(FMath::Fmod(Hour, 1.f) * 60.f),
		Weather.IsEmpty() ? TEXT("none") : *Weather, Blend < 1.f ? *FString::Printf(TEXT(" (fading in, %.0f%%)"), Blend * 100.f) : TEXT(""), Sky.TimeScale);
}

int32 ACEGameState::PlaySoundForAll(const FFormKey& Descriptor, const FVector* Location, AActor* Follow, TFunction<void()> OnDone)
{
	if (!HasAuthority() || Descriptor.IsNull()) return 0;
	const int32 Instance = NextSoundInstance++;
	MulticastSound(FCENetForm(Descriptor), Location ? *Location : FVector::ZeroVector, Location != nullptr, Follow, Instance);
	FCENetSound& Playing = PlayingSounds.AddDefaulted_GetRef();
	Playing.Instance = Instance;
	Playing.Descriptor = FCENetForm(Descriptor);
	Playing.Location = Location ? *Location : FVector::ZeroVector;
	Playing.bPlaced = Location != nullptr;
	Playing.Follow = Follow;
	Playing.Start = GetServerWorldTimeSeconds();
	if (OnDone) SoundWaits.Add({ Instance, MoveTemp(OnDone), FPlatformTime::Seconds() });
	return Instance;
}

void ACEGameState::MulticastSound_Implementation(FCENetForm Descriptor, FVector Location, bool bPlaced, AActor* Follow, int32 Instance)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio || LocalSounds.Contains(Instance)) return; // (already started from the state, joining)
	USceneComponent* Attach = Follow ? Follow->GetRootComponent() : nullptr;
	const int32 Handle = Attach ? Audio->Play(Descriptor.ToFormKey(), Attach->GetComponentLocation(), Attach)
		: bPlaced ? Audio->Play(Descriptor.ToFormKey(), Location) : Audio->Play2D(Descriptor.ToFormKey());
	if (Handle) LocalSounds.Add(Instance, Handle);
}

void ACEGameState::SpeakForAll(const FString& VoicePath, const FString& Speaker, const FString& Subtitle, float Seconds, AActor* Follow, const FVector* Location,
	const FFormKey& OutputModel, const FFormKey& SpeakerForm, bool bToPlayer)
{
	if (HasAuthority()) MulticastSpeak(VoicePath, Speaker, Subtitle, Seconds, Follow, Location ? *Location : FVector::ZeroVector, Location != nullptr, FCENetForm(OutputModel),
		FCENetForm(SpeakerForm), bToPlayer);
}

void ACEGameState::BroadcastForAll(const UCEAudioSubsystem::FBroadcast& L)
{
	if (!HasAuthority()) return;
	MulticastBroadcast(FCENetForm(L.Transmitter), L.Station, L.Frequency, L.bEverywhere, L.At, L.RangeCm, FCENetForm(L.Space), L.Path, L.Seconds, L.bMusic, L.Subtitle);
	// On air now (one line per transmitter), for players joining while it plays.
	const double Now = GetServerWorldTimeSeconds();
	OnAir.RemoveAll([&](const FCENetBroadcast& B) { return B.Transmitter == FCENetForm(L.Transmitter) || Now > B.Start + B.Seconds; });
	FCENetBroadcast& B = OnAir.AddDefaulted_GetRef();
	B.Transmitter = FCENetForm(L.Transmitter);
	B.Station = L.Station;
	B.Frequency = L.Frequency;
	B.bEverywhere = L.bEverywhere;
	B.At = L.At;
	B.RangeCm = L.RangeCm;
	B.Space = FCENetForm(L.Space);
	B.Path = L.Path;
	B.Seconds = L.Seconds;
	B.bMusic = L.bMusic;
	B.Subtitle = L.Subtitle;
	B.Start = Now;
}

void ACEGameState::OnRep_OnAir()
{
	// Joining: lines already on air play from where they are now (new ones come by multicast; one per transmitter,
	// so hearing both is the same line).
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	const double Now = GetServerWorldTimeSeconds();
	for (const FCENetBroadcast& B : OnAir)
	{
		const double Ago = Now - B.Start;
		const FString Key = FString::Printf(TEXT("%s|%.3f"), *B.Transmitter.ToFormKey().ToString(), B.Start);
		if (Ago < 1.5 || Ago > B.Seconds || HeardAir.Contains(Key)) continue;
		HeardAir.Add(Key);
		UCEAudioSubsystem::FBroadcast L;
		L.Transmitter = B.Transmitter.ToFormKey();
		L.Station = B.Station;
		L.Frequency = B.Frequency;
		L.bEverywhere = B.bEverywhere;
		L.At = B.At;
		L.RangeCm = B.RangeCm;
		L.Space = B.Space.ToFormKey();
		L.Path = B.Path;
		L.Seconds = B.Seconds;
		L.bMusic = B.bMusic;
		L.Subtitle = B.Subtitle;
		Audio->Broadcast(L, Ago);
	}
}

void ACEGameState::MulticastBroadcast_Implementation(FCENetForm Transmitter, const FString& Station, float Frequency, bool bEverywhere, FVector At, float RangeCm,
	FCENetForm Space, const FString& Path, float Seconds, bool bMusic, const FString& Subtitle)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	UCEAudioSubsystem::FBroadcast L;
	L.Transmitter = Transmitter.ToFormKey();
	L.Station = Station;
	L.Frequency = Frequency;
	L.bEverywhere = bEverywhere;
	L.At = At;
	L.RangeCm = RangeCm;
	L.Space = Space.ToFormKey();
	L.Path = Path;
	L.Seconds = Seconds;
	L.bMusic = bMusic;
	L.Subtitle = Subtitle;
	Audio->Broadcast(L);
}

void ACEGameState::StopSpeakingForAll(const FFormKey& SpeakerForm)
{
	if (HasAuthority()) MulticastStopSpeaking(FCENetForm(SpeakerForm));
}

bool ACEGameState::IsLineBeingSaidNear(const FVector& Where, float Radius, TArray<FFormKey>* OutSpeakers) const
{
	const double Now = FPlatformTime::Seconds();
	bool bAny = false;
	for (const TPair<FFormKey, FHeardLine>& L : HeardLines)
	{
		if (L.Value.Until < Now) continue;
		// Lines from nowhere in particular (a narrator) are near everyone.
		const AActor* Follow = L.Value.Follow.Get();
		const bool bNear = Follow ? FVector::Dist(Follow->GetActorLocation(), Where) <= Radius
			: !L.Value.bPlaced || FVector::Dist(L.Value.Location, Where) <= Radius;
		if (!bNear) continue;
		bAny = true;
		if (OutSpeakers) OutSpeakers->Add(L.Key);
	}
	return bAny;
}

float ACEGameState::VoiceLoudnessOf(const FFormKey& Speaker) const
{
	const int32* Handle = LocalVoices.Find(Speaker);
	const UCEAudioSubsystem* Audio = Handle && *Handle ? UCEAudioSubsystem::Get(this) : nullptr;
	return Audio ? Audio->GetLoudness(*Handle) : -1.f;
}

bool ACEGameState::VoiceMouthOf(const FFormKey& Speaker, FCEMouthShape& Out) const
{
	const int32* Handle = LocalVoices.Find(Speaker);
	const UCEAudioSubsystem* Audio = Handle && *Handle ? UCEAudioSubsystem::Get(this) : nullptr;
	return Audio && Audio->GetMouthShape(*Handle, Out);
}

void ACEGameState::MulticastStopSpeaking_Implementation(FCENetForm SpeakerForm)
{
	FHeardLine Heard;
	HeardLines.RemoveAndCopyValue(SpeakerForm.ToFormKey(), Heard);
	int32 Handle = 0;
	if (LocalVoices.RemoveAndCopyValue(SpeakerForm.ToFormKey(), Handle) && Handle)
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->Stop(Handle, 0.1f);
	}
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
		if (!PC || !PC->IsLocalController()) continue;
		PC->HideSubtitle();
		if (AActor* Speaker = Heard.Follow.Get()) PC->HideFloatingSubtitle(Speaker);
	}
}

void ACEGameState::MulticastSpeak_Implementation(const FString& VoicePath, const FString& Speaker, const FString& Subtitle, float Seconds, AActor* Follow, FVector Location, bool bPlaced,
	FCENetForm OutputModel, FCENetForm SpeakerForm, bool bToPlayer)
{
	USceneComponent* Attach = Follow ? Follow->GetRootComponent() : nullptr;
	const FVector Where = Attach ? Attach->GetComponentLocation() + FVector(0, 0, 60) : Location;
	if (!SpeakerForm.ToFormKey().IsNull())
	{
		HeardLines.Add(SpeakerForm.ToFormKey(), { FPlatformTime::Seconds() + Seconds, Follow, Location, bPlaced });
	}
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this); Audio && !VoicePath.IsEmpty())
	{
		const int32 Voice = Audio->PlayVoice(VoicePath, (Attach || bPlaced) ? &Where : nullptr, Attach, OutputModel.ToFormKey());
		if (!SpeakerForm.ToFormKey().IsNull()) LocalVoices.Add(SpeakerForm.ToFormKey(), Voice);
	}
	// The subtitle for players near enough to hear it.
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
		if (!PC || !PC->IsLocalController()) continue;
		const APawn* Pawn = PC->GetPawn();
		if ((Attach || bPlaced) && Pawn && FVector::Dist(Pawn->GetActorLocation(), Where) > 2500.f) continue;
		// Overheard (not said to the player) by someone there: over their head, with Floating Subtitles.
		if (!bToPlayer && Follow && Follow != Pawn && PC->ShowFloatingSubtitle(Follow, Speaker, Subtitle, Seconds)) continue;
		PC->ShowSubtitle(Speaker, Subtitle, Seconds);
	}
}

void ACEGameState::StopSoundForAll(int32 Instance, float FadeSeconds)
{
	if (HasAuthority() && Instance) MulticastStopSound(Instance, FadeSeconds);
}

void ACEGameState::MulticastStopSound_Implementation(int32 Instance, float FadeSeconds)
{
	if (HasAuthority()) PlayingSounds.RemoveAll([Instance](const FCENetSound& S) { return S.Instance == Instance; });
	int32 Handle = 0;
	if (LocalSounds.RemoveAndCopyValue(Instance, Handle))
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->Stop(Handle, FadeSeconds);
	}
}

void ACEGameState::SetSoundVolumeForAll(int32 Instance, float Volume)
{
	if (HasAuthority() && Instance) MulticastSoundVolume(Instance, Volume);
}

void ACEGameState::MulticastSoundVolume_Implementation(int32 Instance, float Volume)
{
	const int32* Handle = LocalSounds.Find(Instance);
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (Handle && Audio) Audio->SetVolume(*Handle, Volume);
}

void ACEGameState::ChangeMusicForAll(const FFormKey& Music, bool bAdd)
{
	if (!HasAuthority() || Music.IsNull()) return;
	if (bAdd) ScriptMusic.AddUnique(FCENetForm(Music)); else ScriptMusic.Remove(FCENetForm(Music));
	ApplyScriptMusic();
}

void ACEGameState::ApplyScriptMusic()
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	auto SourceOf = [](const FCENetForm& M) { return FName(*FString::Printf(TEXT("Script %s"), *M.ToFormKey().ToString())); };
	for (const FCENetForm& M : AppliedMusic) if (!ScriptMusic.Contains(M)) Audio->PopMusic(SourceOf(M));
	for (const FCENetForm& M : ScriptMusic) if (!AppliedMusic.Contains(M)) Audio->PushMusic(M.ToFormKey(), SourceOf(M));
	AppliedMusic = ScriptMusic;
}

void ACEGameState::OnRep_ScriptMusic()
{
	ApplyScriptMusic();
}

void ACEGameState::OnRep_PlayingSounds()
{
	// Joining: what was already playing (loops, a long sound) starts here; new ones come with their multicast.
	const double Now = GetServerWorldTimeSeconds();
	for (const FCENetSound& S : PlayingSounds)
	{
		if (LocalSounds.Contains(S.Instance) || Now - S.Start < 1.5) continue;
		MulticastSound_Implementation(S.Descriptor, S.Location, S.bPlaced, S.Follow, S.Instance);
	}
}

void ACEGameState::TickSoundWaits()
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	const double Now = FPlatformTime::Seconds();
	for (int32 i = SoundWaits.Num() - 1; i >= 0; --i)
	{
		const FSoundWait& W = SoundWaits[i];
		const int32* Handle = LocalSounds.Find(W.Instance);
		// Done when it has stopped here, or never started (nothing to play, no audio device), or after a minute.
		const bool bDone = !Audio || (!Handle && Now - W.Since > 0.2) || (Handle && !Audio->IsPlaying(*Handle)) || Now - W.Since > 60.0;
		if (!bDone) continue;
		TFunction<void()> OnDone = MoveTemp(SoundWaits[i].OnDone);
		SoundWaits.RemoveAt(i);
		if (OnDone) OnDone();
	}
	// Forget finished sounds' handles (and, on the host, that they play: the list late joiners start from).
	if (Audio)
	{
		for (auto It = LocalSounds.CreateIterator(); It; ++It)
		{
			if (Audio->IsPlaying(It.Value()) || SoundWaits.ContainsByPredicate([&](const FSoundWait& W) { return W.Instance == It.Key(); })) continue;
			// (A host with no audio device can't tell when a sound ends: those stay until stopped.)
			if (HasAuthority() && GEngine && GEngine->GetMainAudioDeviceRaw()) PlayingSounds.RemoveAll([Instance = It.Key()](const FCENetSound& S) { return S.Instance == Instance; });
			It.RemoveCurrent();
		}
	}
	// (Ones that never played here, a host without sound, are kept until stopped: the latest 64.)
	if (HasAuthority() && PlayingSounds.Num() > 64) PlayingSounds.RemoveAt(0, PlayingSounds.Num() - 64);
}

void ACEGameState::SyncSoundCategories()
{
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (HasAuthority() && Scripts && Scripts->GetSoundCategoryRevision() != SoundCategoryRevisionSent)
	{
		SoundCategoryRevisionSent = Scripts->GetSoundCategoryRevision();
		TArray<FCENetSoundCategory> Now;
		for (const UCEScriptSubsystem::FSoundCategoryControl& S : Scripts->GetSoundCategoryControls())
		{
			FCENetSoundCategory& N = Now.AddDefaulted_GetRef();
			N.Player = FCENetForm(S.Player);
			N.Category = FCENetForm(S.Category);
			N.Volume = S.Volume;
			N.Frequency = S.Frequency;
			N.bMuted = S.bMuted;
			N.bPaused = S.bPaused;
		}
		if (Now != SoundCategories) SoundCategories = MoveTemp(Now);
	}
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio || (SoundCategories.IsEmpty() && SoundCategoryRevisionSent == MAX_uint32 && HasAuthority())) return;
	// This machine's ears: the host's are the null player's; a friend's, their own reference's.
	FFormKey Mine;
	if (!HasAuthority())
	{
		const APlayerController* PC = GetWorld()->GetFirstPlayerController();
		const ACECharacter* Me = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
		if (!Me) return;
		Mine = Me->GetScriptReference();
	}
	TMap<FFormKey, UCEAudioSubsystem::FCategoryControl> Controls;
	for (const FCENetSoundCategory& N : SoundCategories)
	{
		if (N.Player.ToFormKey() != Mine) continue;
		UCEAudioSubsystem::FCategoryControl& C = Controls.Add(N.Category.ToFormKey());
		C.Volume = N.Volume;
		C.Frequency = N.Frequency;
		C.bMuted = N.bMuted;
		C.bPaused = N.bPaused;
	}
	Audio->SetCategoryControls(Controls);
}

void ACEGameState::SyncImageSpaces()
{
	// (Host world time is server time.)
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || (!Scripts->HasImageSpaceModifiers() && ImageSpaces.IsEmpty())) return;
	TArray<FCENetImageSpace> Now;
	for (const UCEScriptSubsystem::FActiveImageSpaceModifier& M : Scripts->GetScriptImageSpaceModifiers())
	{
		FCENetImageSpace& N = Now.AddDefaulted_GetRef();
		N.Source = M.Source;
		N.Form = FCENetForm(M.Form);
		N.Start = M.Start;
		N.Strength = M.Strength;
		N.FadeIn = M.FadeIn;
		N.FadeOutStart = M.FadeOutStart;
		N.FadeOut = M.FadeOut;
		N.Player = FCENetForm(M.Player);
	}
	if (Now != ImageSpaces) ImageSpaces = MoveTemp(Now);
}

void ACEGameState::SyncReferenceState()
{
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const UCEScriptSubsystem::FHostReferenceState From = Scripts->GetHostReferenceState();
	// (Sorted, so an unchanged set compares equal.)
	auto Forms = [](const TSet<FFormKey>& Set)
	{
		TArray<FFormKey> Keys = Set.Array();
		Keys.Sort([](const FFormKey& A, const FFormKey& B) { return A.Plugin == B.Plugin ? A.LocalId < B.LocalId : A.Plugin.LexicalLess(B.Plugin); });
		TArray<FCENetForm> Out;
		for (const FFormKey& K : Keys) Out.Add(FCENetForm(K));
		return Out;
	};
	FCENetReferenceState Now;
	Now.Blocked = Forms(From.Blocked);
	Now.BlockedHidden = Forms(From.BlockedHidden);
	Now.RadioOn = Forms(From.RadioOn);
	Now.RadioOff = Forms(From.RadioOff);
	TSet<FFormKey> Tuned;
	for (const TPair<FFormKey, float>& F : From.RadioFrequency) Tuned.Add(F.Key);
	Now.RadioTuned = Forms(Tuned);
	for (const FCENetForm& F : Now.RadioTuned) Now.RadioFrequency.Add(From.RadioFrequency.FindRef(F.ToFormKey()));
	TSet<FFormKey> Texted;
	for (const TPair<FFormKey, FString>& T : From.ActivateText) Texted.Add(T.Key);
	Now.Texted = Forms(Texted);
	for (const FCENetForm& F : Now.Texted) Now.ActivateText.Add(From.ActivateText.FindRef(F.ToFormKey()));
	if (!(Now == ReferenceState)) ReferenceState = MoveTemp(Now);
}

void ACEGameState::OnRep_ReferenceState()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	UCEScriptSubsystem::FHostReferenceState To;
	for (const FCENetForm& F : ReferenceState.Blocked) To.Blocked.Add(F.ToFormKey());
	for (const FCENetForm& F : ReferenceState.BlockedHidden) To.BlockedHidden.Add(F.ToFormKey());
	for (const FCENetForm& F : ReferenceState.RadioOn) To.RadioOn.Add(F.ToFormKey());
	for (const FCENetForm& F : ReferenceState.RadioOff) To.RadioOff.Add(F.ToFormKey());
	for (int32 i = 0; i < ReferenceState.RadioTuned.Num() && i < ReferenceState.RadioFrequency.Num(); ++i) To.RadioFrequency.Add(ReferenceState.RadioTuned[i].ToFormKey(), ReferenceState.RadioFrequency[i]);
	for (int32 i = 0; i < ReferenceState.Texted.Num() && i < ReferenceState.ActivateText.Num(); ++i) To.ActivateText.Add(ReferenceState.Texted[i].ToFormKey(), ReferenceState.ActivateText[i]);
	UE_LOG(LogCommonwealth, Log, TEXT("Host's reference state: %d blocked (%d hidden), radios %d on, %d off, %d tuned"), To.Blocked.Num(), To.BlockedHidden.Num(), To.RadioOn.Num(), To.RadioOff.Num(), To.RadioFrequency.Num());
	Scripts->SetHostReferenceState(MoveTemp(To));
}

void ACEGameState::SyncObjectLooks()
{
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	TMap<FFormKey, UCEScriptSubsystem::FScriptObjectLook> Looks;
	Scripts->GetScriptObjectLooks(Looks);
	TArray<FCENetObjectLook> Now;
	Now.Reserve(Looks.Num());
	for (const TPair<FFormKey, UCEScriptSubsystem::FScriptObjectLook>& L : Looks)
	{
		FCENetObjectLook& N = Now.AddDefaulted_GetRef();
		N.Reference = FCENetForm(L.Key);
		N.bPlaced = L.Value.bPlaced;
		N.Position = L.Value.Placement.Position;
		N.Rotation = L.Value.Placement.Rotation;
		N.Scale = L.Value.Placement.Scale;
		N.MaterialSwap = FCENetForm(L.Value.MaterialSwap);
		N.Shader = FCENetForm(L.Value.Shader);
		if (L.Value.bGliding)
		{
			N.FromPosition = L.Value.From.Position;
			N.FromRotation = L.Value.From.Rotation;
			N.FromScale = L.Value.From.Scale;
			N.GlideStart = L.Value.GlideStart;
			N.GlideSeconds = L.Value.GlideSeconds;
		}
	}
	Now.Sort([](const FCENetObjectLook& A, const FCENetObjectLook& B) { return A.Reference.Id != B.Reference.Id ? A.Reference.Id < B.Reference.Id : A.Reference.Plugin.LexicalLess(B.Reference.Plugin); });
	if (Now != ObjectLooks)
	{
		ObjectLooks = MoveTemp(Now);
		OnRep_ObjectLooks(); // (the host draws them too)
	}
}

ACEExteriorActor* ACEGameState::FindExterior()
{
	if ((!SurfaceExterior.IsValid() || !SurfaceExterior->IsViewed()) && GetWorld()->GetTimeSeconds() >= NextExteriorSearch)
	{
		NextExteriorSearch = GetWorld()->GetTimeSeconds() + 1.0; // (indoors there's none: look again in a second)
		SurfaceExterior = nullptr;
		for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) if (It->IsViewed()) { SurfaceExterior = *It; break; }
	}
	return SurfaceExterior.Get();
}

void ACEGameState::SyncSurface()
{
	if (GetNetMode() == NM_Standalone) return;
	const ACEExteriorActor* Outdoors = FindExterior();
	if (!Outdoors) return; // (indoors: what lay outside stays as it was)
	const FCESurfaceState S = Outdoors->GetSurfaceState();
	FCENetSurface N;
	N.bValid = true;
	// In steps of 1%: a slow build or melt is sent a few times a minute, not every check.
	auto Step = [](float V) { return FMath::RoundToFloat(V * 100.f) / 100.f; };
	N.Wet = Step(S.Wet);
	N.Snow = Step(S.Snow);
	N.Sand = Step(S.Sand);
	N.Drift = FVector2f(Step(float(S.Drift.X)), Step(float(S.Drift.Y)));
	N.DriftStrength = Step(S.DriftStrength);
	if (N.bValid != Surface.bValid || N.Wet != Surface.Wet || N.Snow != Surface.Snow || N.Sand != Surface.Sand || N.Drift != Surface.Drift || N.DriftStrength != Surface.DriftStrength)
	{
		Surface = N;
	}
}

void ACEGameState::ApplySurface()
{
	if (!Surface.bValid) return;
	ACEExteriorActor* Outdoors = FindExterior();
	if (!Outdoors) return;
	FCESurfaceState S;
	S.Wet = Surface.Wet;
	S.Snow = Surface.Snow;
	S.Sand = Surface.Sand;
	S.Drift = FVector2D(Surface.Drift);
	S.DriftStrength = Surface.DriftStrength;
	Outdoors->SetHostSurfaceState(S);
}

void ACEGameState::OnRep_ObjectLooks()
{
	UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr;
	TMap<FFormKey, ACECellActor::FObjectLook> Looks;
	TSet<FFormKey> Shaded;
	for (const FCENetObjectLook& N : ObjectLooks)
	{
		ACECellActor::FObjectLook& L = Looks.Add(N.Reference.ToFormKey());
		L.bPlaced = N.bPlaced;
		L.Placement.Position = N.Position;
		L.Placement.Rotation = N.Rotation;
		L.Placement.Scale = N.Scale;
		if (N.GlideSeconds > 0.f)
		{
			L.bGliding = true;
			L.From.Position = N.FromPosition;
			L.From.Rotation = N.FromRotation;
			L.From.Scale = N.FromScale;
			L.GlideStart = N.GlideStart;
			L.GlideSeconds = N.GlideSeconds;
		}
		const FFormKey Swap = N.MaterialSwap.ToFormKey();
		if (!Swap.IsNull() && Data) L.MaterialSwaps = CEWorld::ReadMaterialSwaps(*Data, { Swap });
		L.bOwnComponents = !N.Shader.ToFormKey().IsNull();
		// Shaders: an overlay each (made once per shader).
		const FFormKey Shader = N.Shader.ToFormKey();
		if (Shader.IsNull()) continue;
		Shaded.Add(N.Reference.ToFormKey());
		FObjectShader& S = ObjectShaders.FindOrAdd(N.Reference.ToFormKey());
		if (S.Shader != Shader)
		{
			S.Shader = Shader;
			S.Overlay = CEEffects::MakeShaderOverlay(this, Shader, S.Data, *N.Reference.ToFormKey().ToString());
			S.Start = GetWorld()->GetTimeSeconds();
		}
	}
	for (auto It = ObjectShaders.CreateIterator(); It; ++It) if (!Shaded.Contains(It.Key())) It.RemoveCurrent();
	ObjectShaderOverlays.Reset();
	for (const TPair<FFormKey, FObjectShader>& S : ObjectShaders) if (S.Value.Overlay) ObjectShaderOverlays.Add(S.Value.Overlay);
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) It->SetObjectLooks(Looks);
	// Script-placed and built things (runtime references) are the workshop's to draw: their swap and overlay there.
	if (UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
	{
		static const FName Runtime(TEXT("<runtime>"));
		const bool bShadersOn = CEEffects::AreShadersOn();
		TSet<FFormKey> Looked;
		for (const FCENetObjectLook& N : ObjectLooks)
		{
			const FFormKey Ref = N.Reference.ToFormKey();
			if (Ref.Plugin != Runtime) continue;
			const FObjectShader* S = ObjectShaders.Find(Ref);
			UMaterialInterface* Overlay = S && bShadersOn ? S->Overlay.Get() : nullptr;
			if (N.MaterialSwap.ToFormKey().IsNull() && !Overlay) continue;
			Looked.Add(Ref);
			Ws->SetItemLook(Ref, N.MaterialSwap.ToFormKey(), Overlay);
		}
		TArray<FFormKey> Had;
		Ws->GetLookedItems(Had);
		for (const FFormKey& R : Had) if (!Looked.Contains(R)) Ws->SetItemLook(R, FFormKey(), nullptr);
	}
}

void ACEGameState::TickObjectShaders()
{
	if (ObjectShaders.IsEmpty()) return;
	const bool bOn = CEEffects::AreShadersOn();
	for (const TPair<FFormKey, FObjectShader>& S : ObjectShaders)
	{
		if (!S.Value.Overlay || !S.Value.Data) continue;
		CEEffects::TickShaderOverlay(*S.Value.Overlay, *S.Value.Data, float(GetWorld()->GetTimeSeconds() - S.Value.Start));
		TArray<UStaticMeshComponent*> Parts;
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) It->GetLookComponents(S.Key, Parts);
		for (UStaticMeshComponent* P : Parts)
		{
			UMaterialInterface* Want = bOn ? S.Value.Overlay.Get() : nullptr;
			if (P->GetOverlayMaterial() != Want) P->SetOverlayMaterial(Want);
		}
	}
}

void ACEGameState::SyncLooseBodies()
{
	if (GetNetMode() == NM_Standalone) return;
	TArray<TPair<FFormKey, FTransform>> Moved;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) It->GetMovedLooseBodies(Moved);
	constexpr int32 MaxBodies = 512;
	if (Moved.Num() > MaxBodies) Moved.SetNum(MaxBodies);
	TArray<FCENetLooseBody> Now;
	Now.Reserve(Moved.Num());
	for (const TPair<FFormKey, FTransform>& M : Moved)
	{
		FCENetLooseBody& B = Now.AddDefaulted_GetRef();
		B.Reference = FCENetForm(M.Key);
		B.Location = M.Value.GetLocation();
		B.Rotation = M.Value.Rotator();
	}
	auto Same = [](const FCENetLooseBody& A, const FCENetLooseBody& B)
	{
		return A.Reference == B.Reference && FVector::DistSquared(A.Location, B.Location) < 0.25 && A.Rotation.Equals(B.Rotation, 0.5f);
	};
	bool bChanged = Now.Num() != LooseBodies.Num();
	for (int32 i = 0; !bChanged && i < Now.Num(); ++i) bChanged = !Same(Now[i], LooseBodies[i]);
	if (bChanged) LooseBodies = MoveTemp(Now);
}

void ACEGameState::OnRep_LooseBodies()
{
	TMap<FFormKey, FTransform> Host;
	for (const FCENetLooseBody& B : LooseBodies) Host.Add(B.Reference.ToFormKey(), FTransform(B.Rotation, B.Location));
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) It->SetHostLooseBodies(Host);
}

void ACEGameState::SyncFiresAndDestruction()
{
	if (const UCEFireSystem* Fire = UCEFireSystem::Get(this))
	{
		TArray<FCENetFire> Now;
		for (const UCEFireSystem::FBurning& B : Fire->GetBurning()) Now.Add({ B.Id, B.At, B.Radius, B.Until });
		if (Now != Fires) Fires = MoveTemp(Now);
	}
	if (const UCEDestructionSystem* D = UCEDestructionSystem::Get(this))
	{
		TArray<TTuple<FFormKey, FString, bool>> Stages;
		D->GetShownStages(Stages);
		Stages.Sort([](const TTuple<FFormKey, FString, bool>& A, const TTuple<FFormKey, FString, bool>& B)
		{
			return A.Get<0>().Plugin == B.Get<0>().Plugin ? A.Get<0>().LocalId < B.Get<0>().LocalId : A.Get<0>().Plugin.LexicalLess(B.Get<0>().Plugin);
		});
		TArray<FCENetDestruction> Now;
		for (const TTuple<FFormKey, FString, bool>& S : Stages) Now.Add({ FCENetForm(S.Get<0>()), S.Get<1>(), S.Get<2>() });
		if (Now != Destructions) Destructions = MoveTemp(Now);
	}
}

void ACEGameState::OnRep_Fires()
{
	UCEFireSystem* Fire = UCEFireSystem::Get(this);
	if (!Fire) return;
	TArray<UCEFireSystem::FBurning> Burning;
	for (const FCENetFire& F : Fires) Burning.Add({ F.Id, FVector(F.At), F.Radius, F.Until });
	Fire->ApplyBurning(Burning, GetWorld()->GetTimeSeconds() - GetServerWorldTimeSeconds());
}

void ACEGameState::OnRep_Destructions()
{
	UCEDestructionSystem* D = UCEDestructionSystem::Get(this);
	if (!D) return;
	TArray<TTuple<FFormKey, FString, bool>> Stages;
	for (const FCENetDestruction& S : Destructions) Stages.Add({ S.Reference.ToFormKey(), S.Model, S.bGone });
	D->ApplyShownStages(Stages);
}

void ACEGameState::OnRep_ImageSpaces()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	// Server times to this machine's world time.
	const double Offset = GetWorld()->GetTimeSeconds() - GetServerWorldTimeSeconds();
	TArray<UCEScriptSubsystem::FActiveImageSpaceModifier> Host;
	for (const FCENetImageSpace& N : ImageSpaces)
	{
		UCEScriptSubsystem::FActiveImageSpaceModifier& M = Host.AddDefaulted_GetRef();
		M.Source = N.Source;
		M.Form = N.Form.ToFormKey();
		M.Start = N.Start + Offset;
		M.Strength = N.Strength;
		M.FadeIn = N.FadeIn;
		M.FadeOutStart = N.FadeOutStart >= 0.0 ? N.FadeOutStart + Offset : -1.0;
		M.FadeOut = N.FadeOut;
		M.Player = N.Player.ToFormKey();
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Host's screen effects: %d"), Host.Num());
	Scripts->SetHostImageSpaceModifiers(MoveTemp(Host));
}

void ACEGameState::Tick(float DeltaSeconds)
{
	if (bClientAreaPending && !HasAuthority()) TryLoadClientArea();
	Super::Tick(DeltaSeconds);
	TickSoundWaits();
	if (HasAuthority()) SyncImageSpaces();
	SyncSoundCategories();
	if (HasAuthority() && GetWorld()->GetTimeSeconds() >= NextReferenceStateCheck)
	{
		NextReferenceStateCheck = GetWorld()->GetTimeSeconds() + 0.25;
		SyncReferenceState();
		SyncFiresAndDestruction();
		SyncObjectLooks();
		SyncSurface();
	}
	if (!HasAuthority()) ApplySurface();
	// Every machine: objects as scripts left them (cells loaded since get them within a second), shaders' colours.
	if (GetWorld()->GetTimeSeconds() >= NextObjectLookApply)
	{
		NextObjectLookApply = GetWorld()->GetTimeSeconds() + 1.0;
		if (ObjectLooks.Num()) OnRep_ObjectLooks();
	}
	TickObjectShaders();
	// Server: loose clutter its physics moved, ten times a second (clients follow it smoothly).
	if (HasAuthority() && GetWorld()->GetTimeSeconds() >= NextLooseBodySync)
	{
		NextLooseBodySync = GetWorld()->GetTimeSeconds() + 0.1;
		SyncLooseBodies();
	}
	// Clients: cells loaded since the last update get the host's places too.
	if (!HasAuthority() && GetWorld()->GetTimeSeconds() >= NextLooseBodySync)
	{
		NextLooseBodySync = GetWorld()->GetTimeSeconds() + 1.0;
		OnRep_LooseBodies();
	}
	// Server: the names scripts and players gave things, for everyone's HUD (twice a second; they rarely change).
	if (HasAuthority() && GetWorld()->GetTimeSeconds() >= NextGivenNamesCheck)
	{
		NextGivenNamesCheck = GetWorld()->GetTimeSeconds() + 0.5;
		if (const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
		{
			const TMap<FFormKey, FString>& Names = Scripts->GetGivenNames();
			bool bSame = Names.Num() == GivenNames.Num();
			for (int32 i = 0; bSame && i < GivenNames.Num(); ++i)
			{
				const FString* Now = Names.Find(GivenNames[i].Form.ToKey());
				bSame = Now && *Now == GivenNames[i].Name;
			}
			if (!bSame)
			{
				GivenNames.Reset();
				for (const TPair<FFormKey, FString>& N : Names) GivenNames.Add({ FCEFormRef(N.Key), N.Value });
			}
		}
	}
	// Server: scripts' record edits, when they change (their revision; a cheap compare otherwise). Client: ones that came
	// before its game data was ready.
	if (HasAuthority() && CEWorld::GetRecordEditRevision() != RecordEditsSent)
	{
		UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		if (const TSharedPtr<const FCEGameData> Data = WorldData && WorldData->IsGameDataReady() ? WorldData->GetGameData(Error) : nullptr)
		{
			RecordEditsSent = CEWorld::GetRecordEditRevision();
			TArray<uint8> Now = CEWorld::GetRecordEdits(*Data)->ToBytes();
			if (Now != RecordEdits) RecordEdits = MoveTemp(Now);
		}
	}
	if (!HasAuthority() && bRecordEditsPending) OnRep_RecordEdits();
	// Server, with players joined: script additions to the build menu's lists (every 5 s; set at quest starts, rarely later).
	if (HasAuthority() && PlayerArray.Num() > 1 && GetWorld()->GetTimeSeconds() >= NextWorkshopListsCheck)
	{
		NextWorkshopListsCheck = GetWorld()->GetTimeSeconds() + 5.0;
		if (UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>(); Ws && Ws->GetCatalog())
		{
			Ws->HostRefreshListAdditions();
			TArray<FCENetListAddition> Now;
			for (const TPair<FFormKey, TArray<FFormKey>>& L : Ws->GetListAdditions())
			{
				FCENetListAddition& A = Now.AddDefaulted_GetRef();
				A.List = FCENetForm(L.Key);
				for (const FFormKey& F : L.Value) A.Added.Add(FCENetForm(F));
			}
			if (Now != WorkshopLists) WorkshopLists = MoveTemp(Now);
		}
	}
	ACEExteriorActor* Outside = FindExterior();
	SightLimit = Outside ? Outside->GetSightLimit() : TNumericLimits<float>::Max();
	if (!Outside)
	{
		return;
	}
	const float Hour = GetGameHour();
	const ECEWorldWeather WorldMode = ECEWorldWeather(Sky.WorldWeather);
	Outside->SetWorldWeather(WorldMode);
	if (HasAuthority())
	{
		if (!PendingWeather.IsEmpty())
		{
			FString Message;
			if (!ForceWeather(PendingWeather, true, Message))
			{
				UE_LOG(LogCommonwealth, Warning, TEXT("-CEWeather: %s"), *Message);
			}
			PendingWeather.Reset();
		}
		// Into another worldspace (prewar Sanctuary to the Commonwealth): its own climate's weather at once, not the old
		// world's (the prologue's fixed bright weather made the wasteland look snowed over).
		const FFormKey Space = Outside->GetWorldSpace();
		const bool bNewSpace = Space != WeatherSpace;
		WeatherSpace = Space;
		if (bNewSpace && !Sky.Weather.ToFormKey().IsNull() && !Outside->ClimateHas(Sky.Weather.ToFormKey()))
		{
			const FFormKey Next = Outside->PickWorldWeather(WorldMode, WeatherRandom.FRand());
			if (!Next.IsNull()) ChangeWeather(Next, true);
		}
		// The world weather setting: a weather of its kind whenever the one now isn't (a script's own stays).
		if (WorldMode != ECEWorldWeather::Climate && !Sky.Weather.ToFormKey().IsNull() && !Outside->IsWorldWeatherChoice(WorldMode, Sky.Weather.ToFormKey())
			&& !(bWeatherOverride && Outside->IsStoryWeather(Sky.Weather.ToFormKey())))
		{
			const FFormKey Next = Outside->PickWorldWeather(WorldMode, WeatherRandom.FRand());
			if (!Next.IsNull() && Next != Sky.Weather.ToFormKey()) ChangeWeather(Next, false);
		}
		const float ChangeHours = CVarWeatherChangeHours.GetValueOnGameThread();
		const bool bHeld = bWeatherOverride && (WorldMode == ECEWorldWeather::Climate || Outside->IsStoryWeather(Sky.Weather.ToFormKey()));
		if (Sky.Weather.ToFormKey().IsNull() || (!bHeld && ChangeHours > 0.f && Hour - Sky.WeatherHour >= ChangeHours))
		{
			FFormKey Next = Outside->PickWorldWeather(WorldMode, WeatherRandom.FRand());
			if (Next.IsNull()) Next = Outside->PickWeather(WeatherRandom.FRand());
			if (!Next.IsNull() && Next != Sky.Weather.ToFormKey())
			{
				ChangeWeather(Next, Sky.Weather.ToFormKey().IsNull());
			}
			else
			{
				Sky.WeatherHour = Hour; // same weather again: stays another spell
			}
		}
	}
	const float Transition = CVarWeatherTransition.GetValueOnGameThread();
	const float Blend = Transition > 0.f ? (float(GetServerWorldTimeSeconds()) - Sky.WeatherStart) / Transition : 1.f;
	Outside->SetSky(Hour, Sky.Weather.ToFormKey(), Sky.PreviousWeather.ToFormKey(), Blend);
}

void ACEGameState::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ACEGameState, Cell);
	DOREPLIFETIME(ACEGameState, Doors);
	DOREPLIFETIME(ACEGameState, Locks);
	DOREPLIFETIME(ACEGameState, GivenNames);
	DOREPLIFETIME(ACEGameState, WorkshopLists);
	DOREPLIFETIME(ACEGameState, RecordEdits);
	DOREPLIFETIME(ACEGameState, Exterior);
	DOREPLIFETIME(ACEGameState, Sky);
	DOREPLIFETIME(ACEGameState, Modifiers);
	DOREPLIFETIME(ACEGameState, WorkshopBuilt);
	DOREPLIFETIME(ACEGameState, WorkshopScrapped);
	DOREPLIFETIME(ACEGameState, WorldEnables);
	DOREPLIFETIME(ACEGameState, WorldAnimations);
	DOREPLIFETIME(ACEGameState, BrokenLights);
	DOREPLIFETIME(ACEGameState, ImageSpaces);
	DOREPLIFETIME(ACEGameState, SoundCategories);
	DOREPLIFETIME(ACEGameState, ReferenceState);
	DOREPLIFETIME(ACEGameState, Fires);
	DOREPLIFETIME(ACEGameState, PlayingSounds);
	DOREPLIFETIME(ACEGameState, LooseBodies);
	DOREPLIFETIME(ACEGameState, ObjectLooks);
	DOREPLIFETIME(ACEGameState, Surface);
	DOREPLIFETIME(ACEGameState, ScriptMusic);
	DOREPLIFETIME(ACEGameState, OnAir);
	DOREPLIFETIME(ACEGameState, Destructions);
	DOREPLIFETIME(ACEGameState, BrokenProps);
}

// ---------------------------------------------------------------- the world as the host's scripts have it

void ACEGameState::StartWorldReplication()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	ResetEnableItems();
	Scripts->OnEnableOverride.AddWeakLambda(this, [this](const FFormKey& Reference, bool bEnabled) { SetEnableItem(Reference, bEnabled); });
	Scripts->OnEnableOverridesReset.AddWeakLambda(this, [this] { ResetEnableItems(); });
	Scripts->OnObjectAnimation.AddWeakLambda(this, [this](const FFormKey& Reference, const FString& Sequence) { SetAnimationItem(Reference, Sequence); });
	ResetBrokenLights();
	Scripts->OnLightBroken.AddWeakLambda(this, [this](const FFormKey& Reference)
	{
		if (Reference.IsNull() || Reference.Plugin == FName(TEXT("<runtime>"))) return;
		BrokenLights.AddUnique(FCENetForm(Reference));
	});
	Scripts->OnBrokenLightsReset.AddWeakLambda(this, [this] { ResetBrokenLights(); });
	Scripts->OnDoorChanged.AddWeakLambda(this, [this](const FFormKey& Reference, bool bOpen)
	{
		// Opened or shut since: that's how it is now, not as its last sequence left it.
		const FCENetForm Key(Reference);
		const int32 Was = WorldAnimations.Items.IndexOfByPredicate([&](const FCENetAnimation& A) { return A.Reference == Key; });
		if (Was != INDEX_NONE)
		{
			WorldAnimations.Items.RemoveAtSwap(Was);
			WorldAnimations.MarkArrayDirty();
		}
		SetDoor(Reference, bOpen);
	});
}

void ACEGameState::ResetBrokenLights()
{
	BrokenLights.Reset();
	if (const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		for (const FFormKey& Reference : Scripts->GetBrokenLights())
		{
			if (Reference.Plugin != FName(TEXT("<runtime>"))) BrokenLights.Add(FCENetForm(Reference));
		}
	}
}

void ACEGameState::OnRep_BrokenLights()
{
	// Remote players: the host's broken lights (the list only grows during a session; a host's save load resets it
	// there, and the dark lights here stay dark until the cell reloads).
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts || HasAuthority()) return;
	for (const FCENetForm& Light : BrokenLights) Scripts->BreakLight(Light.ToFormKey());
}

void ACEGameState::SetEnableItem(const FFormKey& Reference, bool bEnabled)
{
	// Runtime references (made by scripts) exist only on the host.
	if (Reference.IsNull() || Reference.Plugin == FName(TEXT("<runtime>"))) return;
	if (const int32* At = WorldEnables.Index.Find(Reference))
	{
		FCENetEnable& Item = WorldEnables.Items[*At];
		if (Item.bEnabled == bEnabled) return;
		Item.bEnabled = bEnabled;
		WorldEnables.MarkItemDirty(Item);
		return;
	}
	FCENetEnable& Item = WorldEnables.Items.AddDefaulted_GetRef();
	Item.Reference = FCENetForm(Reference);
	Item.bEnabled = bEnabled;
	WorldEnables.Index.Add(Reference, WorldEnables.Items.Num() - 1);
	WorldEnables.MarkItemDirty(Item);
}

void ACEGameState::ResetEnableItems()
{
	WorldEnables.Items.Reset();
	WorldEnables.Index.Reset();
	WorldEnables.MarkArrayDirty();
	if (const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		for (const TPair<FFormKey, bool>& Override : Scripts->GetEnableOverrides()) SetEnableItem(Override.Key, Override.Value);
	}
}

void ACEGameState::SetAnimationItem(const FFormKey& Reference, const FString& Sequence)
{
	// (Runtime references too: scripts' objects reach clients through the workshop's list, by the same key, and its
	// items play what HostAnimations says.)
	if (Reference.IsNull()) return;
	const FCENetForm Key(Reference);
	FCENetAnimation* Item = WorldAnimations.Items.FindByPredicate([&](const FCENetAnimation& A) { return A.Reference == Key; });
	if (!Item)
	{
		Item = &WorldAnimations.Items.AddDefaulted_GetRef();
		Item->Reference = Key;
	}
	Item->Sequence = Sequence;
	Item->Start = GetServerWorldTimeSeconds();
	WorldAnimations.MarkItemDirty(*Item);
	// The host's cells, loaded again (a visit later, a loaded game), show it too.
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->HostAnimations.Add(Reference, { Sequence, Item->Start });
}

void ACEGameState::SaveAnimations(TArray<FCESavedAnimation>& Out) const
{
	const double Now = GetServerWorldTimeSeconds();
	for (const FCENetAnimation& A : WorldAnimations.Items) Out.Add({ A.Reference.ToFormKey(), A.Sequence, FMath::Max(Now - A.Start, 0.0) });
}

void ACEGameState::RestoreAnimations(const TArray<FCESavedAnimation>& Saved)
{
	WorldAnimations.Items.Reset();
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Scripts) Scripts->HostAnimations.Reset();
	const double Now = GetServerWorldTimeSeconds();
	for (const FCESavedAnimation& A : Saved)
	{
		if (A.Reference.IsNull() || A.Sequence.IsEmpty()) continue;
		FCENetAnimation& Item = WorldAnimations.Items.AddDefaulted_GetRef();
		Item.Reference = FCENetForm(A.Reference);
		Item.Sequence = A.Sequence;
		Item.Start = Now - A.Elapsed;
		if (Scripts) Scripts->HostAnimations.Add(A.Reference, { A.Sequence, Item.Start });
	}
	WorldAnimations.MarkArrayDirty();
}

void ACEGameState::ApplyEnable(const FCENetEnable& Item)
{
	if (HasAuthority() || !GetWorld()) return;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->ApplyHostEnable(Item.Reference.ToFormKey(), Item.bEnabled);
}

void ACEGameState::ApplyAnimation(const FCENetAnimation& Item, bool bGone)
{
	if (HasAuthority() || !GetWorld()) return;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const FFormKey Reference = Item.Reference.ToFormKey();
	if (bGone)
	{
		Scripts->HostAnimations.Remove(Reference);
		return;
	}
	Scripts->HostAnimations.Add(Reference, { Item.Sequence, Item.Start });
	// Loaded here now: from as far in as it is on the host (just started, for a change seen live).
	const float Skip = float(FMath::Max(GetServerWorldTimeSeconds() - Item.Start, 0.0));
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->HasAnimated(Reference)) It->PlayAnimation(Reference, Item.Sequence, Skip);
	}
	if (UCEWorkshopSubsystem* Workshop = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>(); Workshop && Workshop->HasAnimated(Reference))
	{
		Workshop->PlayAnimation(Reference, Item.Sequence, Skip);
	}
}

void FCENetEnable::PostReplicatedAdd(const FCENetEnables& Array) { if (Array.Owner) Array.Owner->ApplyEnable(*this); }
void FCENetEnable::PostReplicatedChange(const FCENetEnables& Array) { if (Array.Owner) Array.Owner->ApplyEnable(*this); }
void FCENetAnimation::PostReplicatedAdd(const FCENetAnimations& Array) { if (Array.Owner) Array.Owner->ApplyAnimation(*this, false); }
void FCENetAnimation::PostReplicatedChange(const FCENetAnimations& Array) { if (Array.Owner) Array.Owner->ApplyAnimation(*this, false); }
void FCENetAnimation::PreReplicatedRemove(const FCENetAnimations& Array) { if (Array.Owner) Array.Owner->ApplyAnimation(*this, true); }

// ---------------------------------------------------------------- settlements

namespace
{
	FCENetWorkshopItem ToNet(const FCEWorkshopItem& Item)
	{
		FCENetWorkshopItem N;
		N.Reference = FCENetForm(Item.Reference);
		N.Base = FCENetForm(Item.Base);
		N.Workbench = FCENetForm(Item.Workbench);
		N.Space = FCENetForm(Item.Space);
		N.Position = Item.Placement.Position;
		N.Rotation = Item.Placement.Rotation;
		N.Scale = Item.Placement.Scale;
		if (Item.IsWire()) { N.WireFrom = FCENetForm(Item.WireFrom); N.WireTo = FCENetForm(Item.WireTo); }
		return N;
	}
}

void FCENetWorkshopItem::PostReplicatedAdd(const FCENetWorkshop& Array) { if (Array.Owner) Array.Owner->ApplyWorkshopItem(*this, Array.bScrapped, false); }
void FCENetWorkshopItem::PostReplicatedChange(const FCENetWorkshop& Array) { if (Array.Owner) Array.Owner->ApplyWorkshopItem(*this, Array.bScrapped, false); }
void FCENetWorkshopItem::PreReplicatedRemove(const FCENetWorkshop& Array) { if (Array.Owner) Array.Owner->ApplyWorkshopItem(*this, Array.bScrapped, true); }

void ACEGameState::ApplyWorkshopItem(const FCENetWorkshopItem& Item, bool bScrappedList, bool bGone)
{
	UCEWorkshopSubsystem* Workshop = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
	if (!Workshop || HasAuthority()) return;
	if (bScrappedList)
	{
		Workshop->SetScrapped(Item.Reference.ToFormKey(), !bGone);
		return;
	}
	if (bGone)
	{
		Workshop->RemoveItem(Item.Reference.ToFormKey());
		return;
	}
	FCEWorkshopItem W;
	W.Reference = Item.Reference.ToFormKey();
	W.Base = Item.Base.ToFormKey();
	W.Workbench = Item.Workbench.ToFormKey();
	W.Space = Item.Space.ToFormKey();
	W.Placement.Position = Item.Position;
	W.Placement.Rotation = Item.Rotation;
	W.Placement.Scale = Item.Scale;
	W.WireFrom = Item.WireFrom.ToFormKey();
	W.WireTo = Item.WireTo.ToFormKey();
	Workshop->SetItem(W);
}

void ACEGameState::ResetWorkshopReplication()
{
	UCEWorkshopSubsystem* Workshop = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
	WorkshopBuilt.Items.Reset();
	WorkshopScrapped.Items.Reset();
	if (Workshop)
	{
		for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Workshop->GetItems()) WorkshopBuilt.Items.Add(ToNet(Pair.Value));
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
		{
			for (const FFormKey& Ref : Scripts->GetWorkshopRemoved())
			{
				FCENetWorkshopItem N;
				N.Reference = FCENetForm(Ref);
				WorkshopScrapped.Items.Add(N);
			}
		}
	}
	WorkshopBuilt.MarkArrayDirty();
	WorkshopScrapped.MarkArrayDirty();
}

void ACEGameState::StartWorkshopReplication()
{
	UCEWorkshopSubsystem* Workshop = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
	if (!Workshop) return;
	Workshop->OnReset.AddUObject(this, &ACEGameState::ResetWorkshopReplication);
	Workshop->OnItemChanged.AddWeakLambda(this, [this](const FCEWorkshopItem& Item, bool bGone)
	{
		const FCENetForm Ref(Item.Reference);
		const int32 At = WorkshopBuilt.Items.IndexOfByPredicate([&](const FCENetWorkshopItem& N) { return N.Reference == Ref; });
		if (bGone)
		{
			if (At != INDEX_NONE) { WorkshopBuilt.Items.RemoveAtSwap(At); WorkshopBuilt.MarkArrayDirty(); }
			return;
		}
		if (At == INDEX_NONE) WorkshopBuilt.MarkItemDirty(WorkshopBuilt.Items.Add_GetRef(ToNet(Item)));
		else
		{
			const int32 Id = WorkshopBuilt.Items[At].ReplicationID;
			const int32 Key = WorkshopBuilt.Items[At].ReplicationKey;
			WorkshopBuilt.Items[At] = ToNet(Item);
			WorkshopBuilt.Items[At].ReplicationID = Id;
			WorkshopBuilt.Items[At].ReplicationKey = Key;
			WorkshopBuilt.MarkItemDirty(WorkshopBuilt.Items[At]);
		}
	});
	Workshop->OnScrappedChanged.AddWeakLambda(this, [this](const FFormKey& Reference, bool bScrapped)
	{
		const FCENetForm Ref(Reference);
		const int32 At = WorkshopScrapped.Items.IndexOfByPredicate([&](const FCENetWorkshopItem& N) { return N.Reference == Ref; });
		if (bScrapped && At == INDEX_NONE)
		{
			FCENetWorkshopItem N;
			N.Reference = Ref;
			WorkshopScrapped.MarkItemDirty(WorkshopScrapped.Items.Add_GetRef(N));
		}
		else if (!bScrapped && At != INDEX_NONE)
		{
			WorkshopScrapped.Items.RemoveAtSwap(At);
			WorkshopScrapped.MarkArrayDirty();
		}
	});
	ResetWorkshopReplication();
}

void ACEGameState::SetCell(const FFormKey& InCell)
{
	Cell = FCENetForm(InCell);
	Exterior = FCENetForm();
	// (Doors stay: they're every door anyone has opened or shut this game, wherever it is.)
}

void ACEGameState::SetExterior(const FFormKey& World)
{
	Cell = FCENetForm();
	Exterior = FCENetForm(World);
}

void ACEGameState::OnRep_Exterior()
{
	// (Clients load the place their own player is in: LoadClientArea, from their controller.)
}

void ACEGameState::LoadClientArea(const FFormKey& Place, bool bOutside, int32 Slot)
{
	if (HasAuthority()) return;
	ClientArea = { Place, bOutside, Slot };
	bClientAreaPending = true;
	TryLoadClientArea();
}

void ACEGameState::TryLoadClientArea()
{
	// Once this player's body is there (in the slot): outside streams round it, and loading round where it was (the
	// map's origin on joining) then streaming the real place in cost a joining friend minutes.
	const APlayerController* Controller = GetWorld()->GetFirstPlayerController();
	const APawn* Body = Controller ? Controller->GetPawn() : nullptr;
	if (!bClientAreaPending || !Body || CEWorld::AreaSlotAt(Body->GetActorLocation()) != ClientArea.Slot) return;
	bClientAreaPending = false;
	const bool bSame = ClientArea.bOutside
		? ClientExterior && ClientExterior->GetWorldSpace() == ClientArea.Place && ClientExterior->GetAreaSlot() == ClientArea.Slot
		: ClientCell && ClientCell->GetCell() == ClientArea.Place && ClientCell->GetAreaSlot() == ClientArea.Slot;
	if (bSame) return;
	if (ClientExterior) { ClientExterior->Destroy(); ClientExterior = nullptr; }
	if (ClientCell) { ClientCell->Destroy(); ClientCell = nullptr; }
	if (ClientArea.Place.IsNull()) return;
	ACECellActor::ClearStartupLighting(GetWorld());
	FString Error;
	const double Start = FPlatformTime::Seconds();
	if (ClientArea.bOutside)
	{
		const FVector Center = Body->GetActorLocation();
		ACEExteriorActor* NewExterior = GetWorld()->SpawnActor<ACEExteriorActor>();
		NewExterior->SetAreaSlot(ClientArea.Slot);
		if (!NewExterior->LoadWorld(ClientArea.Place, Center, Error))
		{
			UE_LOG(LogCommonwealth, Error, TEXT("Cannot load worldspace %s: %s"), *ClientArea.Place.ToString(), *Error);
			NewExterior->Destroy();
			return;
		}
		ClientExterior = NewExterior;
		UE_LOG(LogCommonwealth, Log, TEXT("Loaded worldspace %s round %s (slot %d) in %.2f s"), *ClientArea.Place.ToString(), *Center.ToCompactString(), ClientArea.Slot, FPlatformTime::Seconds() - Start);
		return;
	}
	ACECellActor* NewCell = GetWorld()->SpawnActor<ACECellActor>();
	NewCell->SetAreaSlot(ClientArea.Slot);
	if (!NewCell->LoadCell(ClientArea.Place, Error))
	{
		UE_LOG(LogCommonwealth, Error, TEXT("Cannot load cell %s: %s"), *ClientArea.Place.ToString(), *Error);
		NewCell->Destroy();
		return;
	}
	ClientCell = NewCell;
	UE_LOG(LogCommonwealth, Log, TEXT("Loaded cell %s (slot %d) in %.2f s"), *ClientArea.Place.ToString(), ClientArea.Slot, FPlatformTime::Seconds() - Start);
	ApplyDoors(true); // doors already moved before we came: no animation
}

void ACEGameState::SetDoor(const FFormKey& Door, bool bOpen)
{
	const FCENetForm Key(Door);
	FCENetDoor* Existing = Doors.FindByPredicate([&](const FCENetDoor& D) { return D.Door == Key; });
	if (!Existing)
	{
		Existing = &Doors.AddDefaulted_GetRef();
		Existing->Door = Key;
	}
	Existing->bOpen = bOpen;
}

void ACEGameState::SetLocked(const FFormKey& Reference, bool bLocked)
{
	const FCENetForm Key(Reference);
	FCENetDoor* Existing = Locks.FindByPredicate([&](const FCENetDoor& D) { return D.Door == Key; });
	if (!Existing)
	{
		Existing = &Locks.AddDefaulted_GetRef();
		Existing->Door = Key;
	}
	Existing->bOpen = bLocked;
}

TOptional<bool> ACEGameState::GetLockChange(const FFormKey& Reference) const
{
	const FCENetForm Key(Reference);
	const FCENetDoor* Found = Locks.FindByPredicate([&](const FCENetDoor& D) { return D.Door == Key; });
	return Found ? TOptional<bool>(Found->bOpen) : TOptional<bool>();
}

void ACEGameState::OnRep_Cell()
{
	// (Clients load the place their own player is in: LoadClientArea, from their controller.)
}

void ACEGameState::OnRep_Doors()
{
	ApplyDoors(false);
}

void ACEGameState::ApplyDoors(bool bSnap)
{
	// Built doors (settlements) are the workshop's, wherever the cell is.
	if (UCEWorkshopSubsystem* Ws = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr)
	{
		for (const FCENetDoor& Door : Doors) Ws->SetDoorOpen(Door.Door.ToFormKey(), Door.bOpen, !bSnap);
	}
	// Every loaded cell (an interior, or the exterior's cells); cells loading later pose theirs as they finish.
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (bSnap) { It->ApplySavedDoors(); continue; }
		for (const FCENetDoor& Door : Doors) It->SetDoorOpen(Door.Door.ToFormKey(), Door.bOpen, true);
	}
}

void ACEGameState::SaveDoors(TArray<TPair<FFormKey, bool>>& Out) const
{
	for (const FCENetDoor& Door : Doors) Out.Emplace(Door.Door.ToFormKey(), Door.bOpen);
}

void ACEGameState::RestoreDoors(const TArray<TPair<FFormKey, bool>>& Saved)
{
	Doors.Reset();
	for (const TPair<FFormKey, bool>& D : Saved)
	{
		FCENetDoor& Door = Doors.AddDefaulted_GetRef();
		Door.Door = FCENetForm(D.Key);
		Door.bOpen = D.Value;
	}
}

void ACEGameState::MulticastFireStarted_Implementation(int32 Id, FVector_NetQuantize At, float Radius, float Seconds)
{
	if (UCEFireSystem* Fire = UCEFireSystem::Get(this)) Fire->ShowFire(Id, At, Radius, Seconds);
}

void ACEGameState::MulticastFireOut_Implementation(int32 Id)
{
	if (UCEFireSystem* Fire = UCEFireSystem::Get(this)) Fire->HideFire(Id);
}

void ACEGameState::MulticastExplosion_Implementation(FVector_NetQuantize At, float Radius, bool bFire)
{
	if (UCEFireSystem* Fire = UCEFireSystem::Get(this)) Fire->ShowExplosion(At, Radius, bFire);
}

void ACEGameState::SetBrokenProp(const FCEBrokenProp& Prop)
{
	if (FCEBrokenProp* Have = BrokenProps.FindByPredicate([&](const FCEBrokenProp& P) { return P.Reference == Prop.Reference; })) *Have = Prop;
	else BrokenProps.Add(Prop);
	OnRep_BrokenProps(); // (the server draws them too)
}

void ACEGameState::RemoveBrokenProps(const TSet<FFormKey>& References)
{
	if (BrokenProps.RemoveAll([&](const FCEBrokenProp& P) { return References.Contains(P.Reference.ToFormKey()); }) > 0) OnRep_BrokenProps();
}

void ACEGameState::OnRep_BrokenProps()
{
	if (GetNetMode() == NM_DedicatedServer) return;
	if (UCEDestructionSystem* D = UCEDestructionSystem::Get(this)) D->ApplyProps(BrokenProps);
}

void ACEGameState::MulticastDestructionStage_Implementation(FCENetForm Reference, const FString& Model, bool bGone, bool bRestore)
{
	if (UCEDestructionSystem* D = UCEDestructionSystem::Get(this)) D->ShowStage(Reference.ToFormKey(), Model, bGone, bRestore);
}

void ACEGameState::OnRep_RecordEdits()
{
	// (The host's own are already laid: it made them.)
	if (HasAuthority()) return;
	UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = WorldData && WorldData->IsGameDataReady() ? WorldData->GetGameData(Error) : nullptr;
	bRecordEditsPending = !Data;
	if (!Data) return;
	const TArray<FFormKey> Touched = CEWorld::PushHostRecordEdits(Data, RecordEdits, this);
	UE_LOG(LogCommonwealth, Log, TEXT("Record edits from the host: %d bytes, %d records read differently"), RecordEdits.Num(), Touched.Num());
}

void ACEGameState::OnRep_WorkshopLists()
{
	UCEWorkshopSubsystem* Ws = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
	if (!Ws) return;
	TMap<FFormKey, TArray<FFormKey>> Lists;
	for (const FCENetListAddition& A : WorkshopLists)
	{
		TArray<FFormKey>& Into = Lists.Add(A.List.ToFormKey());
		for (const FCENetForm& F : A.Added) Into.Add(F.ToFormKey());
	}
	Ws->SetRemoteListAdditions(MoveTemp(Lists));
}
