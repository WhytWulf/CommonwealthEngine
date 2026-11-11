// SPDX-License-Identifier: MIT
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEGameData.h"

TSharedPtr<const FCEGameData> UCEWorldSubsystem::GetGameData(FString& OutError)
{
	if (!bTriedLoad)
	{
		bTriedLoad = true;
		GameData = FCEGameData::Load(FCEGameData::FSource::FromCommandLineOrTestData(), LoadError);
		if (GameData)
		{
			AssetCache = NewObject<UCEAssetCache>(this);
			AssetCache->Initialize(GameData.ToSharedRef());
		}
	}
	OutError = LoadError;
	return GameData;
}
