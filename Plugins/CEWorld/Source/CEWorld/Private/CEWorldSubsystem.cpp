// SPDX-License-Identifier: MIT
#include "CEWorld/CEWorldSubsystem.h"
#include "Async/Async.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEGameData.h"

void UCEWorldSubsystem::BeginLoadGameData()
{
	if (bTriedLoad)
	{
		return;
	}
	bTriedLoad = true;
	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	LoadTask = Async(EAsyncExecution::Thread, [this, Source]()
	{
		FString Error;
		TSharedPtr<FCEGameData> Loaded = FCEGameData::Load(Source, Error, [this](const FString& S) { FScopeLock Lock(&StatusLock); Status = S; });
		FScopeLock Lock(&StatusLock);
		LoadError = Error;
		return Loaded;
	});
}

void UCEWorldSubsystem::FinishLoad(TSharedPtr<FCEGameData> Loaded)
{
	GameData = Loaded;
	if (GameData)
	{
		// UObjects only on the game thread, once the data is in.
		AssetCache = NewObject<UCEAssetCache>(this);
		AssetCache->Initialize(Loaded.ToSharedRef());
	}
}

void UCEWorldSubsystem::Deinitialize()
{
	// The loading thread uses this object: let it finish first.
	if (LoadTask.IsValid())
	{
		LoadTask.Wait();
	}
	Super::Deinitialize();
}

FString UCEWorldSubsystem::GetLoadStatus() const
{
	FScopeLock Lock(&StatusLock);
	return Status;
}

TSharedPtr<const FCEGameData> UCEWorldSubsystem::GetGameData(FString& OutError)
{
	BeginLoadGameData();
	if (LoadTask.IsValid())
	{
		// Done in the background, or needed now: wait for it.
		TFuture<TSharedPtr<FCEGameData>> Task = MoveTemp(LoadTask);
		LoadTask = {};
		FinishLoad(Task.Get());
	}
	FScopeLock Lock(&StatusLock);
	OutError = LoadError;
	return GameData;
}
