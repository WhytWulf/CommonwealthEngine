// SPDX-License-Identifier: MIT
// Dismemberment: a body part cut off or blown apart, as the game's body part data (BPTD) describes it.

#include "CECharacter.h"
#include "CECombatSetup.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "TimerManager.h"
#include "CEData/CombatRecords.h"
#include "CEData/ActorRecords.h"
#include "CEData/ItemRecords.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Net/UnrealNetwork.h"

namespace
{
	TAutoConsoleVariable<bool> CVarGore(TEXT("ce.Gore"), true, TEXT("Dismemberment: killing blows cut off or blow apart limbs and heads."));
	TAutoConsoleVariable<float> CVarSeverChance(TEXT("ce.Gore.SeverChance"), 0.3f,
		TEXT("Chance (0-1) a killing blow to a limb or head that can be cut off cuts it off (when it doesn't burst)."));
	TAutoConsoleVariable<float> CVarDebrisSeconds(TEXT("ce.Gore.DebrisSeconds"), 30.f, TEXT("Seconds thrown gore pieces lie before they go."));

	/** BPND part types by the names scripts use (Actor.Dismember's "Head1", "LeftArm1"...). */
	const TCHAR* const PartTypeNames[] = { TEXT("Torso"), TEXT("Head1"), TEXT("Eye"), TEXT("LookAt"), TEXT("FlyGrab"), TEXT("Head2"), TEXT("LeftArm1"),
		TEXT("LeftArm2"), TEXT("RightArm1"), TEXT("RightArm2"), TEXT("LeftLeg1"), TEXT("LeftLeg2"), TEXT("LeftLeg3"), TEXT("RightLeg1"), TEXT("RightLeg2"),
		TEXT("RightLeg3"), TEXT("Brain"), TEXT("Weapon"), TEXT("Root"), TEXT("COM"), TEXT("Pelvis"), TEXT("Camera"), TEXT("OffsetRoot"), TEXT("LeftFoot"),
		TEXT("RightFoot"), TEXT("FaceTargetSource") };
}

bool ACECharacter::MaybeDismemberOnDeath(const FBodyPartInfo* Part, bool bExplosion, float Damage, uint8 WeaponOnHit)
{
	// (The weapon's On Hit: 3 never, 1 only cut off, 2 only burst.)
	if (!HasAuthority() || !Part || !CombatSetup || !CVarGore.GetValueOnGameThread() || !Part->IsLimb() || WeaponOnHit == 3) return false;
	const int32 Index = int32(Part - CombatSetup->BodyParts.GetData());
	if (!CombatSetup->BodyParts.IsValidIndex(Index)) return false;
	// Bursting: an explodable part's own chance, for blasts and heavy blows (always, with its absolute-chance flag).
	if (Part->CanExplode() && Part->ExplodeChance > 0 && WeaponOnHit != 1)
	{
		const bool bHeavy = bExplosion || Damage >= HealthMax * 0.5f || (Part->Flags & FBodyPartInfo::FlagAbsoluteChance);
		if (bHeavy && FMath::FRand() * 100.f < Part->ExplodeChance)
		{
			Dismember(Index, true);
			return true;
		}
	}
	if (Part->CanSever() && WeaponOnHit != 2 && FMath::FRand() < CVarSeverChance.GetValueOnGameThread())
	{
		Dismember(Index, false);
		return true;
	}
	return false;
}

void ACECharacter::Dismember(int32 PartIndex, bool bExplode)
{
	// Never a player (as in the game).
	if (!HasAuthority() || !IsNpc() || PartIndex < 0 || PartIndex > 127) return;
	for (const uint8 Done : Dismembered) if ((Done & 0x7F) == PartIndex) return;
	Dismembered.Add(uint8(PartIndex) | (bExplode ? 0x80 : 0));
	OnRep_Dismembered();
}

bool ACECharacter::DismemberByName(const FString& Name, bool bExplode)
{
	if (!CombatSetup) LoadCombat();
	if (!CombatSetup) return false;
	int32 Type = INDEX_NONE;
	for (int32 i = 0; i < UE_ARRAY_COUNT(PartTypeNames); ++i) if (Name.Equals(PartTypeNames[i], ESearchCase::IgnoreCase)) Type = i;
	for (int32 i = 0; i < CombatSetup->BodyParts.Num(); ++i)
	{
		const FBodyPartInfo& P = CombatSetup->BodyParts[i];
		if ((Type != INDEX_NONE && P.PartType == Type) || P.Node.Equals(Name, ESearchCase::IgnoreCase))
		{
			Dismember(i, bExplode);
			return true;
		}
	}
	return false;
}

void ACECharacter::OnRep_Dismembered()
{
	while (DismemberedShown < Dismembered.Num()) ShowDismember(Dismembered[DismemberedShown++]);
}

void ACECharacter::ShowDismember(uint8 Entry)
{
	if (!CombatSetup) LoadCombat();
	const int32 Index = Entry & 0x7F;
	const bool bExplode = (Entry & 0x80) != 0;
	if (!CombatSetup || !CombatSetup->BodyParts.IsValidIndex(Index)) return;
	const FBodyPartInfo& Part = CombatSetup->BodyParts[Index];
	USkeletalMeshComponent* Leader = GetMesh();
	const FName Bone(*Part.Node);
	if (!Leader || Leader->GetBoneIndex(Bone) == INDEX_NONE) return;
	const FTransform At = Leader->GetBoneTransform(Leader->GetBoneIndex(Bone));
	// The part (and all below it) gone from the body and everything worn on it.
	Leader->HideBoneByName(Bone, PBO_None);
	for (USkeletalMeshComponent* Piece : BodyParts) if (Piece && Piece != Leader && Piece->GetBoneIndex(Bone) != INDEX_NONE) Piece->HideBoneByName(Bone, PBO_None);
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Cache || !Data) return;
	// The meat cap where it was (the part's gore model, skinned to the same skeleton).
	if (!Part.GoreModel.IsEmpty() && !BodySkeleton.IsEmpty())
	{
		if (USkeletalMesh* Gore = Cache->GetSkeletalMesh(CEData::MeshDataPath(Part.GoreModel), BodySkeleton))
		{
			USkeletalMeshComponent* Cap = NewObject<USkeletalMeshComponent>(this);
			Cap->SetupAttachment(Leader);
			Cap->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Cap->RegisterComponent();
			Cap->SetSkeletalMeshAsset(Gore);
			Cap->SetLeaderPoseComponent(Leader);
			GoreParts.Add(Cap);
		}
	}
	// Pieces thrown from it (the part's debris: bits of a burst head, a cut-off limb's).
	const FFormKey DebrisForm = bExplode ? Part.ExplodeDebris : Part.SeverDebris;
	const float Scale = FMath::Max(0.1f, bExplode ? Part.ExplodeDebrisScale : Part.SeverDebrisScale);
	FRecordData R;
	TArray<TPair<uint8, FString>> Models;
	// Every machine throws the same bits the same way (seeded by who and which part, not each machine's own dice). A
	// body coming into view already cut (a late joiner) shows the wound without throwing its bits again.
	FRandomStream Dice(int32(HashCombine(GetTypeHash(GetScriptReference()), uint32(Entry))));
	const bool bReplayed = !HasAuthority() && GetGameTimeSinceCreation() < 1.f;
	if (!bReplayed && !DebrisForm.IsNull() && Data->GetDatabase().Read(DebrisForm, R, Error) && CEData::DecodeDebris(R, Models))
	{
		TArray<FString> Paths;
		for (const TPair<uint8, FString>& M : Models) Paths.AddUnique(CEData::MeshDataPath(M.Value));
		FCEAssetLoadStats Stats;
		Cache->LoadMeshes(Paths, Stats);
		for (const TPair<uint8, FString>& M : Models)
		{
			if (Dice.RandRange(1, 100) > FMath::Max<int32>(M.Key, 1)) continue;
			UStaticMesh* BitMesh = Cache->FindMesh(CEData::MeshDataPath(M.Value));
			if (!BitMesh) continue;
			UStaticMeshComponent* Bit = NewObject<UStaticMeshComponent>(this);
			Bit->SetStaticMesh(BitMesh);
			const float Pitch = Dice.FRandRange(-180.f, 180.f);
			const float Yaw = Dice.FRandRange(-180.f, 180.f);
			Bit->SetWorldTransform(FTransform(FRotator(Pitch, Yaw, 0.f), At.GetLocation(), FVector(Scale)));
			Bit->SetCollisionProfileName(TEXT("PhysicsActor"));
			Bit->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
			Bit->RegisterComponent();
			Bit->SetSimulatePhysics(true);
			const FVector Way = Dice.VRand();
			const float Speed = Dice.FRandRange(150.f, 400.f);
			Bit->AddImpulse(Way * Speed + FVector(0.0, 0.0, 250.0), NAME_None, true);
			GoreParts.Add(Bit);
			FTimerHandle Timer;
			GetWorldTimerManager().SetTimer(Timer, FTimerDelegate::CreateWeakLambda(Bit, [Bit]() { Bit->DestroyComponent(); }), CVarDebrisSeconds.GetValueOnGameThread(), false);
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Gore %s: %s %s (gore model %s, %d debris models)"), *GetScriptReference().ToString(), bExplode ? TEXT("burst") : TEXT("cut off"),
		*Part.Node, Part.GoreModel.IsEmpty() ? TEXT("-") : *Part.GoreModel, Models.Num());
}

// ---------------------------------------------------------------- Dynamic Dismember System

namespace
{
	/** DynamicDismemberSystem.ini and DynamicDismemberSystem.esp's lists; the rules follow the mod's description and ini. */
	struct FCEDds
	{
		bool bOn = false;
		TMap<FString, int32> Ini;
		TSet<FFormKey> Dismember, Explode, DismemberMelee, ExplodeMelee, DisallowRaces, DisallowKeywords;
		FFormKey Bleeding, BleedingKeyword;
		int32 Int(const TCHAR* Key, int32 Default) const { const int32* V = Ini.Find(Key); return V ? *V : Default; }
	};

	const FCEDds& DdsOf(const TSharedPtr<const FCEGameData>& Data)
	{
		static TWeakPtr<const FCEGameData> For;
		static TSharedPtr<FCEDds> Cached;
		if (Cached && For.Pin() == Data) return *Cached;
		Cached = MakeShared<FCEDds>();
		For = Data;
		if (!Data || !Data->HasF4sePlugin(TEXT("DynamicDismemberSystem.dll"))) return *Cached;
		const FFormDatabase& Db = Data->GetDatabase();
		auto List = [&](const TCHAR* EditorId, TSet<FFormKey>& Out)
		{
			FRecordData R;
			FString Error;
			TArray<FFormKey> Forms;
			const FFormKey Key = Db.FindByEditorId(CEData::MakeTag("FLST"), EditorId);
			if (!Key.IsNull() && Db.Read(Key, R, Error) && CEData::DecodeFormList(R, Forms)) Out.Append(Forms);
			return !Key.IsNull();
		};
		const bool bPlugin = List(TEXT("DDS_Dismember"), Cached->Dismember);
		List(TEXT("DDS_Explode"), Cached->Explode);
		List(TEXT("DDS_Dismember_Melee"), Cached->DismemberMelee);
		List(TEXT("DDS_Explode_Melee"), Cached->ExplodeMelee);
		List(TEXT("DDS_LiveDismember_DisallowRaces"), Cached->DisallowRaces);
		List(TEXT("DDS_LiveDismember_DisallowKeywords"), Cached->DisallowKeywords);
		Cached->Bleeding = Db.FindByEditorId(CEData::MakeTag("SPEL"), TEXT("DDS_BleedingDmg"));
		Cached->BleedingKeyword = Db.FindByEditorId(CEData::MakeTag("KYWD"), TEXT("DDS_ActorAllowBleeding"));
		for (const TPair<FString, FString>& Pair : Data->ReadF4sePluginIni(TEXT("DynamicDismemberSystem.ini")))
		{
			FString Key = Pair.Key;
			if (Key.RemoveFromStart(TEXT("settings."))) Cached->Ini.Add(Key, FCString::Atoi(*Pair.Value));
		}
		Cached->bOn = bPlugin && Cached->Int(TEXT("ienable"), 1) != 0;
		UE_LOG(LogCEWorld, Log, TEXT("Dynamic Dismember System: %s (rule mode %d, melee %d)"), Cached->bOn ? TEXT("on") : TEXT("off"), Cached->Int(TEXT("irulemode"), 0), Cached->Int(TEXT("ienablemelee"), 1));
		return *Cached;
	}

	TSharedPtr<const FCEGameData> GoreDataOf(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
}

int32 ACECharacter::DynamicDismemberOutcome(const FBodyPartInfo& Part, const FCEHit& Hit, const FItemRecordInfo* Weapon, bool bCrit, bool bLimbBroken, bool& bOutKills) const
{
	bOutKills = false;
	const FCEDds& Dds = DdsOf(GoreDataOf(*this));
	if (!Dds.bOn) return -1;
	if (!CVarGore.GetValueOnGameThread() || !Part.IsLimb() || !bLimbBroken || !Part.CanSever()) return 0;
	const bool bHead = Part.IsHead();
	const bool bMelee = Hit.bMelee || Hit.bUnarmed;
	if (bMelee && !Dds.Int(TEXT("ienablemelee"), 1)) return 0;
	if (bMelee && Dds.Int(TEXT("imeleepowerattacksonly"), 1) && !Hit.bPowerAttack && !bCrit) return 0;
	const int32 Mode = Dds.Int(bMelee ? TEXT("imeleerulemode") : TEXT("irulemode"), 0);
	// The lists: ammo for guns, the weapon itself for melee.
	const FFormKey Listed = bMelee ? Hit.Weapon : (Weapon ? Weapon->Ammo : FFormKey());
	const int32 FromLists = Listed.IsNull() ? -1 : (bMelee ? Dds.ExplodeMelee : Dds.Explode).Contains(Listed) ? 2 : (bMelee ? Dds.DismemberMelee : Dds.Dismember).Contains(Listed) ? 1 : -1;
	const uint8 OnHit = Weapon ? Weapon->OnHit : 0;
	const int32 FromWeapon = OnHit == 3 ? 0 : OnHit == 2 ? 2 : 1;
	int32 Outcome = 0;
	switch (Mode)
	{
	case 0: Outcome = FromLists >= 0 ? FromLists : FromWeapon; break;
	case 1: Outcome = FMath::Max(FromLists, 0); break;
	case 2: Outcome = FromWeapon; break;
	default: Outcome = bHead ? 2 : 1; break;
	}
	if (Outcome == 0 && bCrit && Dds.Int(TEXT("ivatscritalwaysbrutal"), 1)) Outcome = bHead ? 2 : 1;
	if (Outcome == 2 && (!bHead && Dds.Int(TEXT("iexplodeonlyhead"), 1))) Outcome = 1;
	if (Outcome == 2 && !Part.CanExplode()) Outcome = 1;
	// A head destroyed: the kill, if its ini says so (VATS-only: criticals, there being no VATS here).
	if (Outcome > 0 && bHead && Dds.Int(TEXT("iheaddestructionkills"), 1) && (!Dds.Int(TEXT("iheaddestructionvatsonly"), 0) || bCrit)) bOutKills = true;
	return Outcome;
}

void ACECharacter::ApplyDynamicDismember(int32 PartIndex, int32 Outcome, ACECharacter* Source)
{
	if (Outcome <= 0 || !CombatSetup || !CombatSetup->BodyParts.IsValidIndex(PartIndex)) return;
	const FCEDds& Dds = DdsOf(GoreDataOf(*this));
	const FBodyPartInfo& Part = CombatSetup->BodyParts[PartIndex];
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FFormKey Me = GetScriptReference();
	if (!bDead)
	{
		// A head only goes with its owner's life; limbs can go while alive, unless its lists keep this one whole.
		if (Part.IsHead()) return;
		if (Dds.Int(TEXT("idisallowbykeywordsandraces"), 0))
		{
			if (Dds.DisallowRaces.Contains(Appearance.Race.ToKey())) return;
			for (const FFormKey& Keyword : Dds.DisallowKeywords) if (Scripts && Scripts->HasKeyword(Me, Keyword)) return;
		}
	}
	Dismember(PartIndex, Outcome == 2);
	if (!bDead && Dds.Int(TEXT("ienablebleeding"), 1) && Scripts && !Dds.Bleeding.IsNull() && !Dds.BleedingKeyword.IsNull() && Scripts->HasKeyword(Me, Dds.BleedingKeyword))
	{
		Scripts->CastSpell(Dds.Bleeding, Source ? Source->GetScriptReference() : FFormKey(), Me);
	}
}
