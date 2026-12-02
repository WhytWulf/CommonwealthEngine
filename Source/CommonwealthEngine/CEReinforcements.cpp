// SPDX-License-Identifier: MIT
// Reinforcements (party scaling, the host's setting): a squad of people that takes on two or more players sends for
// more of its own kind, once per fight. They're new references of the squad's own leveled bases (never a unique NPC),
// placed out of the players' sight behind the squad, and come in already fighting. Once no player is near them they
// go (disabled), dead or alive, so an area isn't left fuller than the game made it.
#include "CEGameMode.h"
#include "CECharacter.h"
#include "CESettings.h"
#include "CommonwealthEngine.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEScriptSubsystem.h"

namespace
{
	TAutoConsoleVariable<int32> CVarMaxReinforcements(TEXT("ce.Combat.MaxReinforcements"), 6, TEXT("At most this many reinforcements per squad (0: none)."));
	TAutoConsoleVariable<float> CVarReinforcePerPlayer(TEXT("ce.Combat.ReinforcePerPlayer"), 0.35f,
		TEXT("Reinforcements per squad member for each player beyond the first (at least one per extra player)."));
	constexpr double LeaveDistance = 12000.0;
}

void ACEGameMode::TickReinforcements()
{
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now < NextReinforceCheck) return;
	NextReinforceCheck = Now + 1.0;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	TArray<FVector> Players;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		if (const APawn* P = It->IsValid() ? (*It)->GetPawn() : nullptr) Players.Add(P->GetActorLocation());
	}

	// No player near any more: they go.
	for (int32 i = Reinforcements.Num() - 1; i >= 0; --i)
	{
		const FFormKey Ref = Reinforcements[i];
		FVector At;
		if (const ACECharacter* Body = PlacedCharacters.FindRef(Ref).Get()) At = Body->GetActorLocation();
		else
		{
			FPlacement Place;
			if (!Scripts->GetMovedPlacement(Ref, Place)) { Reinforcements.RemoveAt(i); continue; }
			At = CEWorld::ToUnrealPosition(Place.Position);
		}
		bool bNear = false;
		for (const FVector& P : Players) bNear |= FVector::DistSquared(P, At) < FMath::Square(LeaveDistance);
		if (bNear) continue;
		Scripts->SetEnabled(Ref, false);
		ReinforcementTargets.Remove(Ref);
		Reinforcements.RemoveAt(i);
		UE_LOG(LogCommonwealth, Log, TEXT("Reinforcements: %s gone (no player near)"), *Ref.ToString());
	}
	for (auto It = Reinforced.CreateIterator(); It; ++It) if (!It->IsValid()) It.RemoveCurrent();
	if (!FCEGameModifiers::Of(GetWorld()).bPartyScaling || CVarMaxReinforcements.GetValueOnGameThread() <= 0) return;

	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Caller = *It;
		if (!Caller->IsNpc() || Caller->IsDead() || Reinforced.Contains(Caller)) continue;
		ACECharacter* Foe = Caller->GetCombatTarget();
		if (!Foe || Foe->IsNpc() || !Caller->IsTactician()) continue;
		const int32 Party = Caller->PartySize();
		if (Party < 2) continue;
		// Its squad: people near it fighting players, on its side. Each squad calls once.
		TArray<ACECharacter*> Squad;
		for (TActorIterator<ACECharacter> Jt(GetWorld()); Jt; ++Jt)
		{
			ACECharacter* M = *Jt;
			if (M != Caller && (!M->IsNpc() || M->IsDead() || !M->GetCombatTarget() || M->GetCombatTarget()->IsNpc() || !M->IsTactician() || Caller->IsHostileTo(*M))) continue;
			if (FVector::DistSquared(M->GetActorLocation(), Caller->GetActorLocation()) > FMath::Square(4000.0)) continue;
			Squad.Add(M);
		}
		for (ACECharacter* M : Squad) Reinforced.Add(M);
		// Reinforcements don't send for more.
		if (Squad.ContainsByPredicate([this](const ACECharacter* M) { return Reinforcements.Contains(M->GetScriptReference()); })) continue;
		TArray<ACECharacter*> Kinds = Squad;
		Kinds.RemoveAll([](const ACECharacter* M) { return !M->IsGeneric(); });
		if (Kinds.IsEmpty()) continue;
		const int32 Extra = Party - 1;
		const int32 Count = FMath::Clamp(FMath::RoundToInt(float(Squad.Num()) * CVarReinforcePerPlayer.GetValueOnGameThread() * float(Extra)),
			Extra, FMath::Min(2 * Extra, CVarMaxReinforcements.GetValueOnGameThread()));
		int32 Sent = 0;
		for (int32 i = 0; i < Count; ++i)
		{
			const ACECharacter* Kind = Kinds[i % Kinds.Num()];
			FVector Feet;
			if (!Kind->FindReinforcementSpot(Feet)) break;
			const FFormKey Ref = Scripts->PlaceNewReference(Kind->GetActorBase(), Kind->GetScriptReference());
			if (Ref.IsNull()) continue;
			FPlacement Place;
			if (Scripts->GetMovedPlacement(Ref, Place))
			{
				Place.Position = CEWorld::ToGamePosition(Feet);
				Scripts->SetReferencePlacement(Ref, Place);
			}
			Reinforcements.Add(Ref);
			ReinforcementTargets.Add(Ref, Foe);
			++Sent;
		}
		UE_LOG(LogCommonwealth, Log, TEXT("Reinforcements: %d sent for a squad of %d (%s) against a party of %d"), Sent, Squad.Num(), *Caller->GetScriptReference().ToString(), Party);
	}
}
