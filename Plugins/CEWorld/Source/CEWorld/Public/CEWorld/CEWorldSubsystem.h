// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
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

	/** Null until GetGameData has succeeded. */
	UCEAssetCache* GetAssetCache() const { return AssetCache; }

private:
	TSharedPtr<const FCEGameData> GameData;
	FString LoadError;
	bool bTriedLoad = false;

	UPROPERTY(Transient)
	TObjectPtr<UCEAssetCache> AssetCache;
};
