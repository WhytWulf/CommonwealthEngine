// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Async/Future.h"
#include "CEWorldSubsystem.generated.h"

/** Weather left on surfaces outdoors: wet, snow and sand lying (0..1), and the wind the snow lies in (direction, strength). */
struct FCESurfaceState
{
	float Wet = 0.f;
	float Snow = 0.f;
	float Sand = 0.f;
	FVector2D Drift = FVector2D(1, 0);
	float DriftStrength = 0.f;
};

class FCEGameData;
class UCEAssetCache;

/** Owns the loaded game data and the asset cache for the running game. */
UCLASS()
class CEWORLD_API UCEWorldSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	/** Loads on first use (a few seconds). Null and an error if no data is configured or it fails to load. */
	TSharedPtr<const FCEGameData> GetGameData(FString& OutError);

	/** Starts loading the game data in the background (no-op if loading or loaded). GetGameData waits for it. */
	void BeginLoadGameData();
	/** Whether BeginLoadGameData has been called. */
	bool HasBegunLoad() const { return bTriedLoad; }
	/** While held (the setup screen hasn't chosen what to play), nothing starts the load and GetGameData returns null. */
	void HoldLoad(bool bHold) { bHoldLoad = bHold; }
	bool IsLoadHeld() const { return bHoldLoad && !bTriedLoad; }
	/** Whether the data is loaded (or failed): GetGameData won't block. */
	bool IsGameDataReady() const { return bTriedLoad && (!LoadTask.IsValid() || LoadTask.IsReady()); }
	virtual void Deinitialize() override;
	/** What the background load is doing, for the loading screen. */
	FString GetLoadStatus() const;
	/** Something else the game is busy with that the loading screen should show (empty = nothing), e.g. travel. */
	void SetBusy(const FString& What) { Busy = What; }
	const FString& GetBusy() const { return Busy; }

	/** What lies outdoors while no exterior is loaded (kept from the last one: indoors it neither builds nor melts). */
	FCESurfaceState SurfaceState;
	bool bHasSurfaceState = false;

	/**
	 * Areas (multiplayer: places held at once, CEWorld::AreaOrigin): which slot each loaded cell is laid out in.
	 * Cells not listed are in slot 0. Cell actors register as they load and drop out as they go.
	 */
	void SetCellSlot(const FFormKey& Cell, int32 Slot) { if (Slot) CellSlots.Add(Cell, Slot); else CellSlots.Remove(Cell); }
	void ClearCellSlot(const FFormKey& Cell, int32 Slot) { if (const int32* S = CellSlots.Find(Cell); S && *S == Slot) CellSlots.Remove(Cell); }
	int32 GetCellSlot(const FFormKey& Cell) const { const int32* S = CellSlots.Find(Cell); return S ? *S : 0; }
	/** Unreal position of a cell's game-space origin (where its placements are measured from). */
	FVector GetCellOrigin(const FFormKey& Cell) const;

	/** Null until GetGameData has succeeded. */
	UCEAssetCache* GetAssetCache() const { return AssetCache; }

private:
	TMap<FFormKey, int32> CellSlots;
	TSharedPtr<const FCEGameData> GameData;
	FString LoadError;
	bool bTriedLoad = false;
	bool bHoldLoad = false;
	TFuture<TSharedPtr<FCEGameData>> LoadTask;
	mutable FCriticalSection StatusLock;
	FString Status;
	FString Busy;
	void FinishLoad(TSharedPtr<FCEGameData> Loaded);

	UPROPERTY(Transient)
	TObjectPtr<UCEAssetCache> AssetCache;
};
