// SPDX-License-Identifier: MIT
#include "CEGameState.h"

#include "CommonwealthEngine.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEExteriorActor.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "Net/UnrealNetwork.h"

void ACEGameState::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ACEGameState, Cell);
	DOREPLIFETIME(ACEGameState, Doors);
	DOREPLIFETIME(ACEGameState, Exterior);
}

void ACEGameState::SetCell(const FFormKey& InCell)
{
	Cell = FCENetForm(InCell);
	Exterior = FCENetForm();
	Doors.Reset();
}

void ACEGameState::SetExterior(const FFormKey& World)
{
	Cell = FCENetForm();
	Exterior = FCENetForm(World);
	Doors.Reset();
}

void ACEGameState::OnRep_Exterior()
{
	if (HasAuthority())
	{
		return;
	}
	if (ClientExterior)
	{
		ClientExterior->Destroy();
		ClientExterior = nullptr;
	}
	const FFormKey World = Exterior.ToFormKey();
	if (World.IsNull())
	{
		return;
	}
	ACECellActor::ClearStartupLighting(GetWorld());
	// Around this player's own view (streaming follows it from here).
	FVector Center = FVector::ZeroVector;
	if (const APlayerController* Controller = GetWorld()->GetFirstPlayerController(); Controller && Controller->GetPawn())
	{
		Center = Controller->GetPawn()->GetActorLocation();
	}
	ACEExteriorActor* NewExterior = GetWorld()->SpawnActor<ACEExteriorActor>();
	FString Error;
	if (!NewExterior->LoadWorld(World, Center, Error))
	{
		UE_LOG(LogCommonwealth, Error, TEXT("Cannot load the host's worldspace %s: %s"), *World.ToString(), *Error);
		NewExterior->Destroy();
		return;
	}
	ClientExterior = NewExterior;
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

void ACEGameState::OnRep_Cell()
{
	if (HasAuthority())
	{
		return;
	}
	if (ClientCell)
	{
		ClientCell->Destroy();
		ClientCell = nullptr;
	}
	const FFormKey Key = Cell.ToFormKey();
	if (Key.IsNull())
	{
		return;
	}
	ACECellActor::ClearStartupLighting(GetWorld());
	ACECellActor* NewCell = GetWorld()->SpawnActor<ACECellActor>();
	FString Error;
	if (!NewCell->LoadCell(Key, Error))
	{
		UE_LOG(LogCommonwealth, Error, TEXT("Cannot load the host's cell %s: %s"), *Key.ToString(), *Error);
		NewCell->Destroy();
		return;
	}
	ClientCell = NewCell;
	UE_LOG(LogCommonwealth, Log, TEXT("Loaded the host's cell %s"), *Key.ToString());
	ApplyDoors(true); // doors already moved before we joined: no animation
}

void ACEGameState::OnRep_Doors()
{
	ApplyDoors(false);
}

void ACEGameState::ApplyDoors(bool bSnap)
{
	// Doors can arrive before the cell; OnRep_Cell applies them once it loads.
	if (!ClientCell || ClientCell->GetCell() != Cell.ToFormKey())
	{
		return;
	}
	for (const FCENetDoor& Door : Doors)
	{
		ClientCell->SetDoorOpen(Door.Door.ToFormKey(), Door.bOpen, !bSnap);
	}
}
