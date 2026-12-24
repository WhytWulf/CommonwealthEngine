// SPDX-License-Identifier: MIT
// What characters sound like: footsteps and the sounds their animations call for. Every machine animates every
// character, so each plays these itself (nothing on the network).
//
// Footsteps: the footstep set (FSTS) on the worn armour addon (ARMA SNDD), else on the race's skin; within it the
// footsteps (FSTP) for the gait, matched to the event's tag ("FootLeft"); a footstep's impact set (IPDS) gives a
// sound per surface material (MATT). Layouts per public xEdit definitions.
#include "CECharacter.h"
#include "CEWorld/CEPrintsSubsystem.h"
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

	/**
	 * An NPC's actor sound for being conscious: the actor sounds list (CS2H count, then entries of an optional keyword
	 * CS2K and a sound CS2D, each closed by CS2E) entry with no keyword; from its own list, else its audio template's
	 * (CSCR), else its template's (TPLT). Mr. Handy's is NPCRobotMrHandyConsciousLP, its hover hum.
	 */
	FFormKey ConsciousSoundOf(const FCEGameData& Data, const FFormKey& Npc, int32 Depth = 0)
	{
		if (Npc.IsNull() || Depth > 8) return FFormKey();
		FRecordData R;
		FString Error;
		if (!Data.GetDatabase().Read(Npc, R, Error) || R.Type != CEData::MakeTag("NPC_")) return FFormKey();
		const uint32 KeywordTag = CEData::MakeTag("CS2K"), SoundTag = CEData::MakeTag("CS2D"), EndTag = CEData::MakeTag("CS2E");
		bool bKeyword = false;
		for (const FRecordData::FField& F : R.Fields)
		{
			if (F.Tag == KeywordTag) bKeyword = true;
			else if (F.Tag == EndTag) bKeyword = false;
			else if (F.Tag == SoundTag && !bKeyword && F.Size >= 4)
			{
				uint32 Id = 0;
				FMemory::Memcpy(&Id, R.Data.GetData() + F.Offset, 4);
				const FFormKey Sound = R.ResolveFormId(Id);
				if (!Sound.IsNull()) return Sound;
			}
		}
		const FFormKey Audio = R.GetFormKey(CEData::MakeTag("CSCR"));
		if (!Audio.IsNull()) return ConsciousSoundOf(Data, Audio, Depth + 1);
		return ConsciousSoundOf(Data, R.GetFormKey(CEData::MakeTag("TPLT")), Depth + 1);
	}
}

void ACECharacter::UpdateConsciousLoop()
{
	UCEAudioSubsystem* Audio = IsNpc() ? UCEAudioSubsystem::Get(this) : nullptr;
	if (!Audio) return;
	if (!bConsciousLoopKnown)
	{
		const TSharedPtr<const FCEGameData> Data = CharacterAudio::DataOf(*this);
		if (!Data || ActorBase.ToKey().IsNull()) return;
		bConsciousLoopKnown = true;
		ConsciousLoopSound = CharacterAudio::ConsciousSoundOf(*Data, ActorBase.ToKey());
	}
	// Worn effects (a robot's thruster flame) go out with it.
	if (bArtObjectsShown == bDead)
	{
		bArtObjectsShown = !bDead;
		for (UPrimitiveComponent* C : ArtObjectComponents) if (C) C->SetVisibility(bArtObjectsShown);
		for (UPrimitiveComponent* C : PlayingArtComponents) if (C) C->SetVisibility(bArtObjectsShown);
	}
	const bool bWant = !ConsciousLoopSound.IsNull() && !bDead && !IsHidden() && GetMesh()->GetSkeletalMeshAsset() != nullptr;
	const double Now = GetWorld()->GetTimeSeconds();
	if (bWant && Now >= ConsciousLoopRetryAt && (ConsciousLoop == 0 || !Audio->IsPlaying(ConsciousLoop)))
	{
		ConsciousLoopRetryAt = Now + 1.0; // (out of earshot it won't start: try again in a while)
		ConsciousLoop = Audio->Play(ConsciousLoopSound, GetActorLocation(), GetRootComponent());
	}
	else if (!bWant && ConsciousLoop != 0)
	{
		Audio->Stop(ConsciousLoop, 0.5f);
		ConsciousLoop = 0;
	}
}

void ACECharacter::EndPlay(const EEndPlayReason::Type Reason)
{
	if (ConsciousLoop != 0)
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->Stop(ConsciousLoop);
		ConsciousLoop = 0;
	}
	Super::EndPlay(Reason);
}

void ACECharacter::PlayAnimationSounds(const TArray<FName>& Raised)
{
	if (Raised.IsEmpty() || bDead) return;
	// A foot coming down presses a print (shown where the ground takes one: snow, wet ground), sound or not.
	for (const FName& Event : Raised)
	{
		if (Event.ToString().StartsWith(TEXT("Foot"))) LeaveFootprint();
	}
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

void ACECharacter::LeaveFootprint()
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	USkeletalMeshComponent* Body = GetMesh();
	if (!Move || !Move->IsMovingOnGround() || !Body || !Body->GetSkeletalMeshAsset() || IsInNafScene()) return;
	// The foot that came down: the lowest foot bone now (a planted foot is), else the lowest bone of all.
	if (FootBonesFor != Body->GetSkeletalMeshAsset())
	{
		FootBonesFor = Body->GetSkeletalMeshAsset();
		FootBones.Reset();
		bBootedFeet = false;
		for (int32 b = 0; b < Body->GetNumBones(); ++b)
		{
			const FString Name = Body->GetBoneName(b).ToString();
			if (Name.Contains(TEXT("Foot")) || Name.Contains(TEXT("Toe")) || Name.Contains(TEXT("Paw")) || Name.Contains(TEXT("Hoof"))) FootBones.Add(b);
			if (Name == TEXT("LLeg_Foot") || Name == TEXT("RLeg_Foot")) bBootedFeet = true;
		}
	}
	int32 Lowest = INDEX_NONE;
	double LowestZ = 1e12;
	const int32 Count = FootBones.Num() ? FootBones.Num() : Body->GetNumBones();
	for (int32 i = 0; i < Count; ++i)
	{
		const int32 Bone = FootBones.Num() ? FootBones[i] : i;
		const double Z = Body->GetBoneTransform(Bone).GetLocation().Z;
		if (Z < LowestZ) { LowestZ = Z; Lowest = Bone; }
	}
	if (Lowest == INDEX_NONE) return;
	const FVector Foot = Body->GetBoneTransform(Lowest).GetLocation();
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEFootprint), false, this);
	if (!GetWorld()->LineTraceSingleByChannel(Hit, Foot + FVector(0, 0, 20.0), Foot - FVector(0, 0, 40.0), ECC_WorldStatic, Params) || Hit.ImpactNormal.Z < 0.5) return;
	// The same step heard twice (blended clips both raise it): one print.
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now - LastFootprintAt < 0.25 && FVector::Dist(Hit.ImpactPoint, LastFootprint) < 12.0) return;
	LastFootprintAt = Now;
	LastFootprint = Hit.ImpactPoint;
	FCEPrint Print;
	Print.Location = Hit.ImpactPoint;
	Print.Yaw = float(GetActorRotation().Yaw);
	const double Radius = GetCapsuleComponent()->GetScaledCapsuleRadius();
	if (bBootedFeet)
	{
		// People: a boot or shoe about 28 cm long (the capsule is ~34 cm across for them).
		const double Scale = FMath::Clamp(Radius / 34.0, 0.6, 2.0);
		Print.Shape = ECEPrintShape::Foot;
		Print.Length = float(28.0 * Scale);
		Print.Width = float(11.0 * Scale);
	}
	else
	{
		// Creatures: a round paw or hoof, by the creature's size.
		Print.Shape = ECEPrintShape::Round;
		Print.Length = Print.Width = float(FMath::Clamp(Radius * 0.45, 5.0, 60.0));
	}
	// Heavier at a run (deeper heel strike).
	Print.Depth = GetVelocity().Size2D() > 400.0 ? 1.f : 0.85f;
	UCEPrintsSubsystem::Add(this, Print);
}
