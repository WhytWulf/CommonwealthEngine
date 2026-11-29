// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Async/Future.h"
#include "CEWorldSubsystem.generated.h"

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

	/** Null until GetGameData has succeeded. */
	UCEAssetCache* GetAssetCache() const { return AssetCache; }

private:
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
