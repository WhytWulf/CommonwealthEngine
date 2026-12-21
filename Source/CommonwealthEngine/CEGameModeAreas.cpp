// SPDX-License-Identifier: MIT
// Separate areas: friends in places of their own, all simulated on the host (SPEC "Separate areas").
#include "CEGameMode.h"
#include "CECharacter.h"
#include "CEGameState.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "Engine/World.h"
#include "GameFramework/CharacterMovementComponent.h"

FFormKey ACEGameMode::HostPlace() const
{
	if (CellActor) return CellActor->GetCell();
	if (Exterior) return Exterior->GetWorldSpace();
	return FFormKey();
}

bool ACEGameMode::AnyPlayerInSlot(int32 Slot, const APlayerController* Except) const
{
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		if (PC && PC != Except && PC->GetPawn() && CEWorld::AreaSlotAt(PC->GetPawn()->GetActorLocation()) == Slot) return true;
	}
	return false;
}

int32 ACEGameMode::FreeAreaSlot() const
{
	for (int32 Slot = 0;; ++Slot)
	{
		if ((CellActor || Exterior) && Slot == HostSlot) continue;
		if (!OtherAreas.ContainsByPredicate([Slot](const FHostArea& A) { return A.Slot == Slot; })) return Slot;
	}
}

APlayerController* ACEGameMode::ControllerOfScriptPlayer(const FFormKey& Player) const
{
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
		if (PC && PC->MyScriptReference() == Player) return PC;
	}
	return nullptr;
}

bool ACEGameMode::ReplaceHostArea(const FFormKey& Place)
{
	const APlayerController* Host = GetWorld()->GetFirstPlayerController();
	const bool bKeep = bHostOnlyTravel && GetNetMode() != NM_Standalone && (CellActor || Exterior) && AnyPlayerInSlot(HostSlot, Host);
	if (!bHostOnlyTravel)
	{
		// Everyone goes (coc, a new game, a save, a script's journey): nothing else is kept.
		for (const FHostArea& A : OtherAreas)
		{
			if (A.Cell.IsValid()) A.Cell->Destroy();
			if (A.Exterior.IsValid()) A.Exterior->Destroy();
		}
		OtherAreas.Reset();
		FriendArrivals.Reset();
	}
	if (bKeep)
	{
		// Friends are still here: the place stays for them, unseen from now on.
		FHostArea& Left = OtherAreas.AddDefaulted_GetRef();
		Left.Place = HostPlace();
		Left.bExterior = Exterior != nullptr;
		Left.Slot = HostSlot;
		Left.Cell = CellActor;
		Left.Exterior = Exterior;
		if (CellActor) CellActor->SetViewed(false);
		if (Exterior) Exterior->SetViewed(false);
		UE_LOG(LogCommonwealth, Log, TEXT("Areas: %s (slot %d) kept for the friends still there"), *Left.Place.ToString(), Left.Slot);
	}
	else
	{
		if (CellActor) CellActor->Destroy();
		if (Exterior) Exterior->Destroy();
	}
	CellActor = nullptr;
	Exterior = nullptr;
	// Already held for friends: the host joins them there.
	const int32 Held = OtherAreas.IndexOfByPredicate([&](const FHostArea& A) { return A.Place == Place; });
	if (Held != INDEX_NONE)
	{
		const FHostArea A = OtherAreas[Held];
		OtherAreas.RemoveAt(Held);
		CellActor = A.Cell.Get();
		Exterior = A.Exterior.Get();
		HostSlot = A.Slot;
		if (CellActor) CellActor->SetViewed(true);
		if (Exterior) Exterior->SetViewed(true);
		UE_LOG(LogCommonwealth, Log, TEXT("Areas: the host joins %s (slot %d)"), *Place.ToString(), HostSlot);
		return CellActor || Exterior;
	}
	HostSlot = FreeAreaSlot();
	return false;
}

bool ACEGameMode::TravelFriend(APlayerController* Who, const FFormKey& DestinationDoor, const FPlacement& Arrival, FString& OutError, const FFormKey& InCell, bool bAtEntry)
{
	ACECharacter* Body = Who ? Cast<ACECharacter>(Who->GetPawn()) : nullptr;
	if (!Body)
	{
		OutError = TEXT("no body");
		return false;
	}
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(OutError);
	if (!Data) return false;
	const FFormDatabase& Database = Data->GetDatabase();
	const FFormKey Cell = InCell.IsNull() ? Database.GetReferenceCell(DestinationDoor) : InCell;
	FRecordData Record;
	FCellInfo Info;
	if (Cell.IsNull() || !Database.Read(Cell, Record, OutError) || !CEData::DecodeCell(Record, Info))
	{
		OutError = FString::Printf(TEXT("no cell for door %s %s"), *DestinationDoor.ToString(), *OutError);
		return false;
	}
	const FFormKey Place = Info.bInterior ? Cell : Database.GetCellWorld(Cell);
	// The place: the host's, one held for friends already, or loaded now in a slot of its own.
	int32 Slot = INDEX_NONE;
	ACECellActor* InCellActor = nullptr;
	ACEExteriorActor* InExterior = nullptr;
	if (Place == HostPlace())
	{
		Slot = HostSlot;
		InCellActor = CellActor;
		InExterior = Exterior;
	}
	else if (const FHostArea* Held = OtherAreas.FindByPredicate([&](const FHostArea& A) { return A.Place == Place; }))
	{
		Slot = Held->Slot;
		InCellActor = Held->Cell.Get();
		InExterior = Held->Exterior.Get();
	}
	const FVector Relative = CEWorld::ToUnrealPosition(Arrival.Position);
	if (Slot == INDEX_NONE)
	{
		Slot = FreeAreaSlot();
		const double Start = FPlatformTime::Seconds();
		if (Info.bInterior)
		{
			ACECellActor* NewCell = GetWorld()->SpawnActor<ACECellActor>();
			NewCell->SetAreaSlot(Slot);
			NewCell->SetViewed(false);
			if (!NewCell->LoadCell(Cell, OutError))
			{
				NewCell->Destroy();
				return false;
			}
			InCellActor = NewCell;
		}
		else
		{
			ACEExteriorActor* NewExterior = GetWorld()->SpawnActor<ACEExteriorActor>();
			NewExterior->SetAreaSlot(Slot);
			NewExterior->SetViewed(false);
			if (!NewExterior->LoadWorld(Place, Relative + CEWorld::AreaOrigin(Slot), OutError, false))
			{
				NewExterior->Destroy();
				return false;
			}
			InExterior = NewExterior;
		}
		FHostArea& A = OtherAreas.AddDefaulted_GetRef();
		A.Place = Place;
		A.bExterior = !Info.bInterior;
		A.Slot = Slot;
		A.Cell = InCellActor;
		A.Exterior = InExterior;
		UE_LOG(LogCommonwealth, Log, TEXT("Areas: %s (%s) loaded in slot %d for %s in %.2f s"), *Info.EditorId, *Place.ToString(), Slot,
			*PlayerNameOf(Who), FPlatformTime::Seconds() - Start);
	}
	FVector Location = Relative + CEWorld::AreaOrigin(Slot);
	FRotator Facing(0, CEWorld::ToUnrealYaw(Arrival.Rotation.Z), 0);
	if (bAtEntry && InCellActor) InCellActor->GetEntryPoint(Location, Facing);
	const bool bFree = Body->IsNoClip();
	if (InExterior && !InExterior->IsLoadedAround(Location))
	{
		// Outside streams in round them first: held there meanwhile (TickAreas).
		PlacePlayers(Location, Facing, false, true, Who);
		FriendArrivals.Add({ Who, Location, Facing, bFree, FPlatformTime::Seconds() });
	}
	else
	{
		PlacePlayers(Location, Facing, false, bFree, Who);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Areas: %s travelled alone to %s (slot %d)"), *PlayerNameOf(Who), *(Info.EditorId.IsEmpty() ? Cell.ToString() : Info.EditorId), Slot);
	return true;
}

FString ACEGameMode::SendFriendToCell(const FString& CellName)
{
	APlayerController* Friend = nullptr;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It && !Friend; ++It)
	{
		if (It->Get() && !It->Get()->IsLocalController()) Friend = It->Get();
	}
	if (!Friend) return TEXT("No friend connected");
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Data) return Error;
	FString Plugin, Id;
	const FFormKey Cell = CellName.Split(TEXT(":"), &Plugin, &Id) ? FFormKey(FName(*Plugin), FParse::HexNumber(*Id) & 0xFFFFFF)
		: Data->GetDatabase().FindCellByEditorId(CellName);
	if (Cell.IsNull()) return FString::Printf(TEXT("No cell '%s'"), *CellName);
	if (!Data->GetDatabase().GetCellWorld(Cell).IsNull()) return TEXT("Interiors only");
	if (!TravelFriend(Friend, FFormKey(), FPlacement(), Error, Cell, true)) return FString::Printf(TEXT("Failed: %s"), *Error);
	return FString::Printf(TEXT("%s sent to %s"), *PlayerNameOf(Friend), *Cell.ToString());
}

void ACEGameMode::TickAreas()
{
	// Friends' own load doors.
	TArray<FPendingTravel> Travels = MoveTemp(FriendTravels);
	FriendTravels.Reset();
	for (const FPendingTravel& T : Travels)
	{
		FString Error;
		if (APlayerController* Who = T.Who.Get(); Who && !TravelFriend(Who, T.Door, T.Arrival, Error, T.Cell))
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("Areas: %s's load door: %s"), *PlayerNameOf(Who), *Error);
		}
	}
	// Friends arriving outside: on the ground once it's in round them.
	for (int32 i = FriendArrivals.Num() - 1; i >= 0; --i)
	{
		const FFriendArrival& A = FriendArrivals[i];
		APlayerController* Who = A.Who.Get();
		const int32 Slot = CEWorld::AreaSlotAt(A.Location);
		ACEExteriorActor* Outside = Exterior && HostSlot == Slot ? Exterior.Get() : nullptr;
		for (const FHostArea& H : OtherAreas) if (H.Slot == Slot && H.Exterior.IsValid()) Outside = H.Exterior.Get();
		if (!Who || !Outside)
		{
			FriendArrivals.RemoveAt(i);
			continue;
		}
		if (!Outside->IsLoadedAround(A.Location) && FPlatformTime::Seconds() - A.Start < 60.0) continue;
		Outside->ReleaseFocus();
		PlacePlayers(GroundBelow(A.Location), A.Facing, false, A.bFree, Who);
		UE_LOG(LogCommonwealth, Log, TEXT("Areas: %s arrived outside (slot %d) after %.1f s"), *PlayerNameOf(Who), Slot, FPlatformTime::Seconds() - A.Start);
		FriendArrivals.RemoveAt(i);
	}
	// Places nobody is in any more go (their NPCs are remembered as for any cell that unloads).
	for (int32 i = OtherAreas.Num() - 1; i >= 0; --i)
	{
		const FHostArea& A = OtherAreas[i];
		const bool bArriving = FriendArrivals.ContainsByPredicate([&](const FFriendArrival& F) { return CEWorld::AreaSlotAt(F.Location) == A.Slot; });
		if ((A.Cell.IsValid() || A.Exterior.IsValid()) && (AnyPlayerInSlot(A.Slot) || bArriving)) continue;
		UE_LOG(LogCommonwealth, Log, TEXT("Areas: %s (slot %d) unloaded: nobody there"), *A.Place.ToString(), A.Slot);
		if (A.Cell.IsValid()) A.Cell->Destroy();
		if (A.Exterior.IsValid()) A.Exterior->Destroy();
		OtherAreas.RemoveAt(i);
	}
	// Only the host's own place is seen and heard here.
	if (CellActor) CellActor->SetViewed(true);
	if (Exterior) Exterior->SetViewed(true);
	for (const FHostArea& A : OtherAreas)
	{
		if (A.Cell.IsValid()) A.Cell->SetViewed(false);
		if (A.Exterior.IsValid()) A.Exterior->SetViewed(false);
	}
	// Each friend loads the place their body is in.
	if (GetNetMode() == NM_Standalone) return;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
		if (!PC || PC->IsLocalController() || !PC->GetPawn()) continue;
		const int32 Slot = CEWorld::AreaSlotAt(PC->GetPawn()->GetActorLocation());
		FFormKey Place;
		bool bOutside = false;
		if ((CellActor || Exterior) && Slot == HostSlot)
		{
			Place = HostPlace();
			bOutside = Exterior != nullptr;
		}
		else if (const FHostArea* A = OtherAreas.FindByPredicate([Slot](const FHostArea& H) { return H.Slot == Slot; }))
		{
			Place = A->Place;
			bOutside = A->bExterior;
		}
		if (Place.IsNull()) continue;
		const FString Key = FString::Printf(TEXT("%s/%d/%d"), *Place.ToString(), bOutside, Slot);
		if (const FString* Sent = SentAreas.Find(PC); Sent && *Sent == Key) continue;
		SentAreas.Add(PC, Key);
		UE_LOG(LogCommonwealth, Log, TEXT("Areas: %s is in %s (slot %d)"), *PlayerNameOf(PC), *Place.ToString(), Slot);
		PC->ClientEnterArea(Place.Plugin, Place.LocalId, bOutside, Slot);
	}
	for (auto It = SentAreas.CreateIterator(); It; ++It) if (!It->Key.IsValid()) It.RemoveCurrent();
}
