// SPDX-License-Identifier: MIT
// Fights that grow with the party, and creatures that stalk.
//
// Party scaling (the host's setting): the more players fighting near an NPC, the less each player's hit does to it, the
// more often it throws, and the smarter people fight: squads share sightings, spread out over the players (the
// exposed and the isolated first) and, against three or more, flank from both sides at once. The game mode calls
// reinforcements for squads that take on two or more players (CEGameMode: TickReinforcements).
//
// Ambushes: creatures, animals and feral ghouls that see prey from afar don't charge; they stalk, slow and low, round
// to its back. Players see a stalker as a shimmer (the Stealth Boy's refraction) unless they've spotted it, which takes
// Perception: at 3 or less only one at arm's length, at 10 one across a street, and only looking its way. It strikes,
// and is seen by all, once close, when its prey has spotted it, when hurt or after a while; the pack stalking the same
// prey strikes with it.
#include "CECharacter.h"
#include "CESettings.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CENavigation.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<int32> CVarPartySize(TEXT("ce.Combat.PartySize"), 0,
		TEXT("Test: fight as though this many players were near (0: count them)."));
	TAutoConsoleVariable<float> CVarPartyToughness(TEXT("ce.Combat.PartyToughness"), 0.4f,
		TEXT("Each player beyond the first makes enemies this much tougher (players' hits do 1/(1+this*(players-1)))."));
	TAutoConsoleVariable<bool> CVarAmbush(TEXT("ce.Combat.Ambush"), true, TEXT("Creatures and feral ghouls stalk unseen before they strike (with the Creature ambushes setting)."));
	TAutoConsoleVariable<float> CVarSpotPerPoint(TEXT("ce.Combat.AmbushSpotPerPoint"), 450.f,
		TEXT("How far (cm) a stalker can be spotted per Perception point above 3."));
	TAutoConsoleVariable<bool> CVarAmbushLog(TEXT("ce.Combat.LogAmbush"), false, TEXT("Logs stalking, spotting and springing, party sizes and target choices."));

	constexpr int32 PerceptionIndex = 1;
	constexpr double PartyRadius = 8000.0;

	bool AmbushLog()
	{
		static const IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.Log"));
		return CVarAmbushLog.GetValueOnGameThread() || (V && V->GetBool());
	}

	TSharedPtr<const FCEGameData> AmbushGameData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** The living players' bodies. */
	void Players(const UWorld* World, TArray<ACECharacter*>& Out)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			ACECharacter* P = It->IsValid() ? Cast<ACECharacter>((*It)->GetPawn()) : nullptr;
			if (P && !P->IsDead() && !P->IsNpc()) Out.Add(P);
		}
	}
}

int32 ACECharacter::PartySize() const
{
	if (!FCESettings::Get().bPartyScaling) return 1;
	if (const int32 Forced = CVarPartySize.GetValueOnGameThread(); Forced > 0) return Forced;
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now - PartyAt < 2.0) return PartyCached;
	PartyAt = Now;
	TArray<ACECharacter*> All;
	Players(GetWorld(), All);
	int32 Near = 0;
	for (const ACECharacter* P : All) Near += FVector::DistSquared(P->GetActorLocation(), GetActorLocation()) < FMath::Square(PartyRadius) ? 1 : 0;
	PartyCached = FMath::Max(1, Near);
	return PartyCached;
}

float ACECharacter::PartyDamageScale() const
{
	const int32 Party = PartySize();
	return Party <= 1 ? 1.f : 1.f / (1.f + FMath::Max(0.f, CVarPartyToughness.GetValueOnGameThread()) * float(Party - 1));
}

bool ACECharacter::IsAmbusher() const
{
	if (!IsNpc() || !CVarAmbush.GetValueOnGameThread() || !FCESettings::Get().bCreatureAmbush || IsTactician()) return false;
	// Those with a gun or a spit keep to its range instead.
	if (Tactics.bHasRanged) return false;
	if (Ambusher >= 0) return Ambusher != 0;
	const TSharedPtr<const FCEGameData> Data = AmbushGameData(*this);
	if (!Data) return false;
	// Not robots or turrets (machines don't creep), nor people (they fight as squads).
	auto IsMachineOrPeople = [](const FString& K)
	{
		return K == TEXT("ActorTypeRobot") || K == TEXT("ActorTypeTurret") || K == TEXT("ActorTypeNPC") || K == TEXT("ActorTypeSuperMutant") || K == TEXT("ActorTypeSynth");
	};
	bool bOut = ActorKeywords.ContainsByPredicate(IsMachineOrPeople);
	FRecordData Race;
	FString Error;
	if (!bOut && Data->GetDatabase().Read(Appearance.Race.ToKey(), Race, Error))
	{
		const TConstArrayView<uint8> K = Race.Get(CEData::MakeTag("KWDA"));
		for (int32 o = 0; o + 4 <= K.Num() && !bOut; o += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, K.GetData() + o, 4);
			FRecordData Keyword;
			if (Data->GetDatabase().Read(Race.ResolveFormId(Id), Keyword, Error)) bOut = IsMachineOrPeople(Keyword.GetString(CEData::MakeTag("EDID")));
		}
	}
	Ambusher = bOut ? 0 : 1;
	return !bOut;
}

bool ACECharacter::TickLurk(float DeltaSeconds, double Now, ACECharacter* Target)
{
	const FVector Me = GetActorLocation(), Them = Target->GetActorLocation();
	const double Distance = FVector::Dist2D(Me, Them);
	if (LurkTarget.Get() != Target)
	{
		// New prey: stalked if it's well off and this fight didn't start with a blow (one that hurt it fights at once).
		LurkTarget = Target;
		const bool bHurtBy = Attackers.ContainsByPredicate([Target](const TWeakObjectPtr<ACECharacter>& A) { return A.Get() == Target; });
		if (!bLurking && Distance > 900.0 && !bHurtBy && !Target->IsNpc() && IsAmbusher())
		{
			bLurking = true;
			LurkSince = Now;
			NextLurkSpot = 0.0;
			LurkNotice.Reset();
			SpottedBy.Reset();
			Target->UpdatePlayerCombatState();
			if (AmbushLog()) UE_LOG(LogCEWorld, Log, TEXT("Ambush %s: stalks %s (%.0f cm off)"), *GetScriptReference().ToString(), *Target->GetScriptReference().ToString(), Distance);
		}
	}
	if (!bLurking) return false;

	// Who spots it: players looking its way, near enough for their Perception.
	if (Now >= NextLurkSpot)
	{
		const float Dt = float(FMath::Clamp(Now - (NextLurkSpot - 0.2), 0.0, 1.0));
		NextLurkSpot = Now + 0.2;
		TArray<ACECharacter*> All;
		Players(GetWorld(), All);
		TArray<TObjectPtr<ACECharacter>> Spotters;
		for (ACECharacter* P : All)
		{
			float& Notice = LurkNotice.FindOrAdd(P);
			const float Perception = P->GetSpecial().IsValidIndex(PerceptionIndex) ? float(P->GetSpecial()[PerceptionIndex]) : 5.f;
			const double Range = 250.0 + FMath::Max(0.f, Perception - 3.f) * CVarSpotPerPoint.GetValueOnGameThread();
			const FVector To = Me - P->GetActorLocation();
			const double D = To.Size();
			const float Facing = float(FVector::DotProduct(P->GetBaseAimRotation().Vector().GetSafeNormal2D(), To.GetSafeNormal2D()));
			if (D < Range && (Facing > 0.55f || D < 250.0) && P->CanSee(*this))
			{
				const float Moving = GetVelocity().Size2D() > 50.0 ? 1.3f : 1.f;
				Notice += Dt * 2.5f * float(1.0 - D / Range) * Moving + (D < 250.0 ? 1.f : 0.f);
			}
			else if (Notice < 1.f) Notice = FMath::Max(0.f, Notice - Dt * 0.3f);
			if (Notice >= 1.f)
			{
				if (!SpottedBy.Contains(P) && AmbushLog()) UE_LOG(LogCEWorld, Log, TEXT("Ambush %s: spotted by %s (Perception %.0f, %.0f cm)"), *GetScriptReference().ToString(), *P->GetName(), Perception, D);
				Spotters.Add(P);
			}
		}
		Spotters.Sort([](const ACECharacter& A, const ACECharacter& B) { return A.GetUniqueID() < B.GetUniqueID(); });
		if (Spotters != SpottedBy) SpottedBy = MoveTemp(Spotters);
	}

	// Strikes: close, its prey has seen it coming, or it's waited long enough.
	const bool bSeenByPrey = SpottedBy.Contains(Target) && Distance < 1500.0;
	if (Distance < 450.0 || bSeenByPrey || Now - LurkSince > 30.0)
	{
		Spring(Distance < 450.0 ? TEXT("close") : bSeenByPrey ? TEXT("seen by its prey") : TEXT("tired of waiting"));
		return false;
	}

	// Creeps round to its back, slow, over the navmesh.
	const FVector Behind = Them - Target->GetActorForwardVector().GetSafeNormal2D() * (Distance > 1200.0 ? 350.0 : 120.0);
	const FVector Goal = Behind - FVector(0.0, 0.0, Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	if (Now >= ChaseRepathAt)
	{
		ChaseRepathAt = Now + 1.0;
		ChasePath.Reset();
		ChaseIndex = 0;
		PlanRoute(Goal, ChasePath);
	}
	const FVector MyFeet = Me - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	while (ChasePath.IsValidIndex(ChaseIndex) && FVector::Dist2D(MyFeet, ChasePath[ChaseIndex]) < 45.0) ++ChaseIndex;
	FVector Dir = ChasePath.IsValidIndex(ChaseIndex) ? ChasePath[ChaseIndex] - MyFeet : Goal - MyFeet;
	Dir.Z = 0.0;
	Dir = Dir.GetSafeNormal();
	if (!Dir.IsNearlyZero())
	{
		SetActorRotation(FRotator(0.0, FMath::FixedTurn(float(GetActorRotation().Yaw), float(Dir.Rotation().Yaw), 300.f * DeltaSeconds), 0.0));
		AddMovementInput(Dir, 0.4f);
	}
	return true;
}

void ACECharacter::Spring(const TCHAR* Why)
{
	if (!bLurking) return;
	bLurking = false;
	SpottedBy.Reset();
	LurkNotice.Reset();
	ACECharacter* Target = CombatTarget.Get();
	if (AmbushLog()) UE_LOG(LogCEWorld, Log, TEXT("Ambush %s: strikes at %s (%s)"), *GetScriptReference().ToString(), Target ? *Target->GetScriptReference().ToString() : TEXT("-"), Why);
	if (Target) Target->UpdatePlayerCombatState();
	// The pack after the same prey goes with it.
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Other = *It;
		if (Other != this && Other->bLurking && Other->CombatTarget.Get() == Target && FVector::DistSquared(Other->GetActorLocation(), GetActorLocation()) < FMath::Square(2500.0))
		{
			Other->Spring(TEXT("its pack strikes"));
		}
	}
}

ACECharacter* ACECharacter::RethinkTarget(ACECharacter* Current, double Now)
{
	if (Now < NextRethink) return Current;
	NextRethink = Now + FMath::FRandRange(3.0, 5.0);
	if (!Current || Current->IsNpc() || PartySize() < 2 || !IsTactician()) return Current;
	TArray<ACECharacter*> All;
	Players(GetWorld(), All);
	// Those it could fight: hostile, noticed, in reach.
	TArray<ACECharacter*> Choices;
	for (ACECharacter* P : All)
	{
		if (P->IsBleedingOut() || !IsHostileTo(*P) || !P->IsDetectedBy(this)) continue;
		if (FVector::Dist(P->GetActorLocation(), GetActorLocation()) > PartyRadius) continue;
		Choices.Add(P);
	}
	if (Choices.Num() < 2) return Current;
	// How many people near already fight each.
	TMap<ACECharacter*, int32> Fighting;
	int32 Squad = 1;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		const ACECharacter* Other = *It;
		if (Other == this || Other->IsDead() || !Other->IsNpc() || !Other->IsTactician() || IsHostileTo(*Other)) continue;
		if (FVector::DistSquared(Other->GetActorLocation(), GetActorLocation()) > FMath::Square(4000.0)) continue;
		if (ACECharacter* T = Other->CombatTarget.Get(); T && Choices.Contains(T)) { ++Fighting.FindOrAdd(T); ++Squad; }
	}
	const float Fair = float(Squad) / float(Choices.Num());
	ACECharacter* Best = Current;
	float BestScore = -TNumericLimits<float>::Max();
	for (ACECharacter* P : Choices)
	{
		const double D = FVector::Dist(P->GetActorLocation(), GetActorLocation());
		double Alone = TNumericLimits<double>::Max();
		for (const ACECharacter* Q : All) if (Q != P) Alone = FMath::Min(Alone, FVector::Dist(P->GetActorLocation(), Q->GetActorLocation()));
		float Score = -float(D / 1000.0);
		Score += CanSee(*P) ? 2.f : -1.5f;
		Score += Alone > 4000.0 ? 2.5f : Alone > 2000.0 ? 1.5f : 0.f; // cut off from the others
		Score -= 1.2f * FMath::Max(0.f, float(Fighting.FindRef(P)) - Fair);
		Score += P == Current ? 1.f : 0.f; // (no flitting)
		Score += P->GetHealthMax() > 0.f && P->GetHealth() < P->GetHealthMax() * 0.35f ? 1.f : 0.f; // the wounded
		if (Score > BestScore) { BestScore = Score; Best = P; }
	}
	if (Best != Current && AmbushLog())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: turns from %s to %s (party of %d, %d of its squad on it)"), *GetScriptReference().ToString(), *Current->GetName(), *Best->GetName(),
			PartySize(), Fighting.FindRef(Best));
	}
	return Best;
}

bool ACECharacter::IsGeneric() const
{
	const TSharedPtr<const FCEGameData> Data = AmbushGameData(*this);
	FRecordData Base;
	FString Error;
	if (!Data || !Data->GetDatabase().Read(GetActorBase(), Base, Error)) return false;
	if (Base.Type == CEData::MakeTag("LVLN")) return true;
	if (Base.Type != CEData::MakeTag("NPC_")) return false;
	// ACBS flags: 0x20 unique.
	const TConstArrayView<uint8> Acbs = Base.Get(CEData::MakeTag("ACBS"));
	uint32 Flags = 0;
	if (Acbs.Num() >= 4) FMemory::Memcpy(&Flags, Acbs.GetData(), 4);
	return (Flags & 0x20) == 0;
}

bool ACECharacter::FindReinforcementSpot(FVector& OutFeet) const
{
	TArray<ACECharacter*> All;
	Players(GetWorld(), All);
	if (All.IsEmpty()) return false;
	FVector Centre = FVector::ZeroVector;
	for (const ACECharacter* P : All) Centre += P->GetActorLocation();
	Centre /= All.Num();
	const FVector Me = GetActorLocation();
	const FVector MyFeet = Me - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	FVector Away = (Me - Centre).GetSafeNormal2D();
	if (Away.IsNearlyZero()) Away = -GetActorForwardVector().GetSafeNormal2D();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEReinforceSpot), false, this);
	FCollisionObjectQueryParams Objects(ECC_WorldStatic);
	FVector Fallback;
	bool bFallback = false;
	for (int32 Try = 0; Try < 24; ++Try)
	{
		const FVector Dir = Away.RotateAngleAxis(FMath::FRandRange(-60.f, 60.f), FVector::UpVector);
		const FVector Guess = MyFeet + Dir * FMath::FRandRange(1400.0, 2800.0);
		FVector Spot;
		bool bOnNav = false;
		for (TActorIterator<ACECellActor> It(GetWorld()); It && !bOnNav; ++It)
		{
			const FCENavGraph* Nav = It->GetNavigation();
			bOnNav = Nav && Nav->NumTriangles() && Nav->NearestPoint(Guess, 500.0, Spot);
		}
		if (!bOnNav) continue;
		// Not on top of a player, and out of their sight.
		bool bOutOfSight = true, bFar = true;
		for (const ACECharacter* P : All)
		{
			const double D = FVector::Dist(P->GetActorLocation(), Spot);
			bFar &= D > 1500.0;
			FHitResult Hit;
			const FVector Eyes = P->GetActorLocation() + FVector(0.0, 0.0, P->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.7);
			bOutOfSight &= GetWorld()->LineTraceSingleByObjectType(Hit, Eyes, Spot + FVector(0.0, 0.0, 120.0), Objects, Params);
		}
		if (!bFar) continue;
		TArray<FVector> Path;
		if (!FindNavPath(Spot, MyFeet, Path)) continue;
		if (bOutOfSight) { OutFeet = Spot; return true; }
		if (!bFallback) { Fallback = Spot; bFallback = true; }
	}
	if (bFallback) OutFeet = Fallback;
	return bFallback;
}
