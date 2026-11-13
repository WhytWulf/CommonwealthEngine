// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameStateBase.h"
#include "CEData/FormKey.h"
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
 * World state every player sees: the loaded cell and the doors toggled in it.
 *
 * The host loads cells (ACEGameMode); remote players load the same cell from their own game data
 * when Cell replicates, and play door animations as Doors changes.
 */
UCLASS()
class COMMONWEALTHENGINE_API ACEGameState : public AGameStateBase
{
	GENERATED_BODY()

public:
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Server: a new cell (forgets the old cell's doors). */
	void SetCell(const FFormKey& Cell);
	/** Server: everyone is outside in a worldspace; each player streams the cells around themselves. */
	void SetExterior(const FFormKey& World);
	/** Server: a door or lid changed. */
	void SetDoor(const FFormKey& Door, bool bOpen);

	/** Remote players: the cell loaded here from replication (null on the host, which has its own). */
	ACECellActor* GetClientCell() const { return ClientCell; }

private:
	UPROPERTY(ReplicatedUsing = OnRep_Cell)
	FCENetForm Cell;

	UPROPERTY(ReplicatedUsing = OnRep_Doors)
	TArray<FCENetDoor> Doors;

	UPROPERTY(ReplicatedUsing = OnRep_Exterior)
	FCENetForm Exterior;

	UFUNCTION()
	void OnRep_Exterior();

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
};
