// SPDX-License-Identifier: MIT
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CECoordinates.h"
#include "Async/Async.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEGameData.h"
#include "CEData/FormDatabase.h"
#include "CEData/RenderRecords.h"
#include "Misc/ConfigCacheIni.h"

void UCEWorldSubsystem::BeginLoadGameData()
{
	if (bTriedLoad || bHoldLoad)
	{
		return;
	}
	bTriedLoad = true;
	{
		// The world as the opening leaves it (the intro's quest scripts aren't played).
		TArray<FString> Entries;
		GConfig->GetArray(TEXT("CommonwealthEngine.WorldStart"), TEXT("StartDisabled"), Entries, GGameIni);
		TArray<FFormKey> Disabled;
		for (const FString& Entry : Entries)
		{
			const FFormKey Key = CEData::ParseFormKey(Entry);
			if (!Key.IsNull()) Disabled.Add(Key);
		}
		CEData::SetStartDisabled(Disabled);
	}
	// The setup screen's choice, if it made one.
	const FCEGameData::FSource Source = FCEGameData::FSource::Current();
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
	if (!bTriedLoad)
	{
		OutError = TEXT("Choose what to play first");
		return nullptr;
	}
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

FVector UCEWorldSubsystem::GetCellOrigin(const FFormKey& Cell) const
{
	if (const int32* Slot = CellSlots.Find(Cell)) return CEWorld::AreaOrigin(*Slot);
	// An exterior cell not built (yet): where its worldspace is laid out.
	if (GameData && !Cell.IsNull() && !CellSlots.IsEmpty())
	{
		if (const FFormKey World = GameData->GetDatabase().GetCellWorld(Cell); !World.IsNull()) return CEWorld::AreaOrigin(GetCellSlot(World));
	}
	return FVector::ZeroVector;
}
