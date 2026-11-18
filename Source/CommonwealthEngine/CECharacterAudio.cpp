// SPDX-License-Identifier: MIT
// What characters sound like: footsteps and the sounds their animations call for. Every machine animates every
// character, so each plays these itself (nothing on the network).
//
// Footsteps: the footstep set (FSTS) on the worn armour addon (ARMA SNDD), else on the race's skin; within it the
// footsteps (FSTP) for the gait, matched to the event's tag ("FootLeft"); a footstep's impact set (IPDS) gives a
// sound per surface material (MATT). Layouts per public xEdit definitions.
#include "CECharacter.h"
#include "CEGameState.h"
#include "CEData/ItemRecords.h"
#include "CEWorld/CEInventory.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "CEWorld/CEExteriorActor.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Components/CapsuleComponent.h"
#include "HAL/IConsoleManager.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

static TAutoConsoleVariable<int32> CVarFootsteps(TEXT("ce.Audio.Footsteps"), 1, TEXT("Footstep sounds."));
static TAutoConsoleVariable<FString> CVarFootstepMaterial(TEXT("ce.Audio.FootstepMaterial"), TEXT(""),
	TEXT("Surface footsteps sound like (a MATT editor ID part, e.g. Concrete, Dirt, Metal); empty: guessed (inside: concrete, outside: dirt)."));

namespace CharacterAudio
{
	TSharedPtr<const FCEGameData> DataOf(const AActor& Actor)
	{
		UGameInstance* Instance = Actor.GetGameInstance();
		UCEWorldSubsystem* Worlds = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		if (!Worlds || !Worlds->IsGameDataReady()) return nullptr;
		FString Error;
		return Worlds->GetGameData(Error);
	}

	/** A footstep set read once: per gait, footsteps by tag, each a list of (material editor ID, sound). */
	struct FFootsteps
	{
		struct FStep
		{
			FName Tag;
			TArray<TPair<FString, FFormKey>> Sounds;
		};
		// DATA order: swimming, sneaking, sprinting, running, walking.
		TArray<FStep> Gaits[5];
	};
	TMap<FFormKey, TSharedPtr<FFootsteps>> Sets;

	TSharedPtr<FFootsteps> ReadSet(const FCEGameData& Data, const FFormKey& Set)
	{
		if (TSharedPtr<FFootsteps>* Found = Sets.Find(Set)) return *Found;
		TSharedPtr<FFootsteps>& Slot = Sets.Add(Set);
		const FFormDatabase& Db = Data.GetDatabase();
		FRecordData R;
		FString Error;
		if (!Db.Read(Set, R, Error) || R.Type != CEData::MakeTag("FSTS")) return nullptr;
		uint32 Counts[5] = {};
		const TConstArrayView<uint8> X = R.Get(CEData::MakeTag("XCNT"));
		for (int32 i = 0; i < 5 && (i + 1) * 4 <= X.Num(); ++i) FMemory::Memcpy(&Counts[i], X.GetData() + i * 4, 4);
		// XCNT counts walking, running, sprinting, sneaking, swimming; DATA lists swimming first.
		const uint32 InData[5] = { Counts[4], Counts[3], Counts[2], Counts[1], Counts[0] };
		const TConstArrayView<uint8> D = R.Get(CEData::MakeTag("DATA"));
		TSharedPtr<FFootsteps> Out = MakeShared<FFootsteps>();
		int32 O = 0;
		TMap<FFormKey, FString> MaterialNames;
		for (int32 g = 0; g < 5; ++g)
		{
			for (uint32 k = 0; k < InData[g] && O + 4 <= D.Num(); ++k, O += 4)
			{
				uint32 Id = 0;
				FMemory::Memcpy(&Id, D.GetData() + O, 4);
				FRecordData Step;
				if (!Db.Read(R.ResolveFormId(Id), Step, Error)) continue;
				FFootsteps::FStep& S = Out->Gaits[g].AddDefaulted_GetRef();
				S.Tag = FName(*Step.GetString(CEData::MakeTag("ANAM")));
				FRecordData Impacts;
				if (!Db.Read(Step.GetFormKey(CEData::MakeTag("DATA")), Impacts, Error)) continue;
				for (int32 p = 0, n = Impacts.Count(CEData::MakeTag("PNAM")); p < n; ++p)
				{
					const TConstArrayView<uint8> Pair = Impacts.Get(CEData::MakeTag("PNAM"), p);
					if (Pair.Num() < 8) continue;
					uint32 MatId = 0, ImpactId = 0;
					FMemory::Memcpy(&MatId, Pair.GetData(), 4);
					FMemory::Memcpy(&ImpactId, Pair.GetData() + 4, 4);
					const FFormKey Material = Impacts.ResolveFormId(MatId);
					FString* Name = MaterialNames.Find(Material);
					if (!Name)
					{
						FRecordData M;
						Name = &MaterialNames.Add(Material, Db.Read(Material, M, Error) ? M.GetString(CEData::MakeTag("EDID")) : FString());
					}
					FRecordData Impact;
					if (!Db.Read(Impacts.ResolveFormId(ImpactId), Impact, Error)) continue;
					const FFormKey Sound = Impact.GetFormKey(CEData::MakeTag("SNAM"));
					if (!Sound.IsNull()) S.Sounds.Emplace(*Name, Sound);
				}
			}
		}
		Slot = Out;
		return Out;
	}

	/** The footstep set from the worn armour addons, else the race's skin. */
	FFormKey FindSet(const FCEGameData& Data, const FCEAppearance& Look)
	{
		const FFormDatabase& Db = Data.GetDatabase();
		const FFormKey Race = Look.Race.ToKey();
		auto FromArmor = [&](const FFormKey& Armor) -> FFormKey
		{
			FRecordData R;
			FString Error;
			FArmorInfo A;
			if (!Db.Read(Armor, R, Error) || !CEData::DecodeArmor(R, A)) return FFormKey();
			for (const FFormKey& Addon : A.Addons)
			{
				FRecordData AR;
				FArmorAddonInfo Info;
				if (!Db.Read(Addon, AR, Error) || !CEData::DecodeArmorAddon(AR, Info)) continue;
				if (!Race.IsNull() && !Info.FitsRace(Race)) continue;
				const FFormKey Set = AR.GetFormKey(CEData::MakeTag("SNDD"));
				if (!Set.IsNull()) return Set;
			}
			return FFormKey();
		};
		for (const FCEFormRef& Worn : Look.Worn)
		{
			const FFormKey Set = FromArmor(Worn.ToKey());
			if (!Set.IsNull()) return Set;
		}
		FRecordData R;
		FString Error;
		FRaceInfo Info;
		if (!Race.IsNull() && Db.Read(Race, R, Error) && CEData::DecodeRace(R, Info) && !Info.Skin.IsNull()) return FromArmor(Info.Skin);
		return FFormKey();
	}

	TMap<FName, FFormKey> SoundsByName;
}

void ACECharacter::PlayAnimationSounds(const TArray<FName>& Raised)
{
	if (Raised.IsEmpty() || bDead) return;
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	const TSharedPtr<const FCEGameData> Data = Audio ? CharacterAudio::DataOf(*this) : nullptr;
	if (!Data) return;
	static const FString SoundPlay(TEXT("SoundPlay."));
	for (const FName& Event : Raised)
	{
		const FString Name = Event.ToString();
		if (Name.StartsWith(SoundPlay))
		{
			const FName Sound(*Name.Mid(SoundPlay.Len()));
			FFormKey* Known = CharacterAudio::SoundsByName.Find(Sound);
			if (!Known) Known = &CharacterAudio::SoundsByName.Add(Sound, Data->GetDatabase().FindByEditorId(CEData::MakeTag("SNDR"), Sound.ToString()));
			if (!Known->IsNull()) Audio->Play(*Known, GetActorLocation(), GetRootComponent());
			continue;
		}
		if (Name.StartsWith(TEXT("Foot")) && CVarFootsteps.GetValueOnGameThread()) PlayFootstep(Event);
	}
}

bool ACECharacter::IsIndoors() const
{
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) return false;
	return true;
}

void ACECharacter::PlayFootstep(FName Tag)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	const TSharedPtr<const FCEGameData> Data = Audio ? CharacterAudio::DataOf(*this) : nullptr;
	if (!Data || !GetCharacterMovement() || !GetCharacterMovement()->IsMovingOnGround()) return;
	// The set follows what's worn (re-found when the look changes).
	const uint32 LookHash = HashCombine(GetTypeHash(Appearance.Race.ToKey()), GetTypeHash(Appearance.Worn.Num()));
	if (!bFootstepSetKnown || FootstepSetFor != LookHash)
	{
		FootstepSet = CharacterAudio::FindSet(*Data, Appearance);
		FootstepSetFor = LookHash;
		bFootstepSetKnown = true;
	}
	if (FootstepSet.IsNull()) return;
	const TSharedPtr<CharacterAudio::FFootsteps> Set = CharacterAudio::ReadSet(*Data, FootstepSet);
	if (!Set) return;
	// Gait by speed (game units/s: walking ~90-130, running ~300-400, sprinting more).
	const double Speed = GetVelocity().Size2D() / 1.4285714;
	const int32 StepGait = bIsCrouched ? 1 : Speed > 450.0 ? 2 : Speed > 200.0 ? 3 : 4;
	const TArray<CharacterAudio::FFootsteps::FStep>* Steps = &Set->Gaits[StepGait];
	for (int32 g : { 4, 3, 2, 1 })
	{
		if (!Steps->IsEmpty()) break;
		Steps = &Set->Gaits[g];
	}
	if (Steps->IsEmpty()) return;
	const CharacterAudio::FFootsteps::FStep* Step = Steps->FindByPredicate([Tag](const CharacterAudio::FFootsteps::FStep& S) { return S.Tag == Tag; });
	if (!Step) Step = &(*Steps)[0];
	if (Step->Sounds.IsEmpty()) return;
	// The surface: no collision materials yet, so a guess by place (or the console's choice).
	FString Want = CVarFootstepMaterial.GetValueOnGameThread();
	TArray<FString> Prefer;
	if (!Want.IsEmpty()) Prefer.Add(Want);
	const bool bInside = IsIndoors();
	if (bInside) Prefer.Append({ TEXT("Concrete"), TEXT("Metal"), TEXT("Tile"), TEXT("Wood") });
	else Prefer.Append({ TEXT("Dirt"), TEXT("Grass"), TEXT("Gravel"), TEXT("Concrete") });
	FFormKey Sound = Step->Sounds[0].Value;
	for (const FString& P : Prefer)
	{
		const TPair<FString, FFormKey>* Match = Step->Sounds.FindByPredicate([&P](const TPair<FString, FFormKey>& S) { return S.Key.Contains(P); });
		if (Match) { Sound = Match->Value; break; }
	}
	const FVector Feet = GetActorLocation() - FVector(0, 0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	Audio->Play(Sound, Feet);
}

void ACECharacter::PlayItemSound(const FFormKey& Item, bool bPickUp)
{
	const TSharedPtr<const FCEGameData> Data = CharacterAudio::DataOf(*this);
	ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
	FItemRecordInfo Info;
	if (!Data || !State || !HasAuthority() || !CEWorld::ReadItem(*Data, Item, Info)) return;
	const FFormKey Sound = bPickUp ? Info.PickUpSound : Info.PutDownSound;
	if (!Sound.IsNull()) State->PlaySoundForAll(Sound, nullptr, this);
}
