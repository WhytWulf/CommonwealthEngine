// SPDX-License-Identifier: MIT
// The load order's placed references as alias and collection fills search them (by base, by what they link to, by
// their base's keywords), built once per game data on a worker.
//
// Why on a worker: building them reads every persistent reference and their bases (140,000 and 8,000 records in a big
// load order: seconds). On the game thread, under the loading screen, that held the frame for seconds while the cells
// being loaded kept decoding textures that only the game thread can hand on, and the process ran out of memory.
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "Tasks/Task.h"

class FCEGameData;
class FFormDatabase;

struct FCEScriptIndexes
{
	/** Persistent placed references (not deleted) and those of them that are actors (ACHR). */
	TArray<FFormKey> PersistentReferences;
	TArray<FFormKey> PersistentActors;
	/** Persistent references by base (a base object swap's base when one applies). */
	TMap<FFormKey, TArray<FFormKey>> PersistentByBase;
	/** Persistent references by what they link to (XLKR): a reference's linked children. */
	TMap<FFormKey, TArray<FFormKey>> PersistentLinkedTo;
	/** Placed actors (ACHR, persistent or not) by their base (NAME). */
	TMap<FFormKey, TArray<FFormKey>> ActorsByBase;
	int32 PlacedActors = 0;
	/** The keywords of each persistent reference's base, as HasKeyword sees them: its own, an actor base's race's too. */
	TMap<FFormKey, TArray<FFormKey>> BaseKeywords;
	double BuildSeconds = 0.0;

	/** Builds them from the database (any thread; reads in parallel). */
	static void Build(const FFormDatabase& Db, FCEScriptIndexes& Out);
	/** Persistent references whose base has the keyword. */
	TArray<FFormKey> PersistentWithKeyword(const FFormKey& Keyword) const;
};

/** One build of the indexes for one game data. Thread-safe. */
class FCEScriptIndexBuild
{
public:
	/** Starts building on a worker. */
	static TSharedRef<FCEScriptIndexBuild> Start(const TSharedRef<const FCEGameData>& Data);
	bool IsFor(const TSharedPtr<const FCEGameData>& Data) const { return Data.IsValid() && For.Pin() == Data; }
	bool IsReady() const { return Task.IsCompleted(); }
	/** The indexes, waiting for the build if it's still going (run here if no worker has picked it up yet). How long
	 *  this waited goes to OutWaitSeconds. */
	const FCEScriptIndexes& Get(double* OutWaitSeconds = nullptr) const;

private:
	TWeakPtr<const FCEGameData> For;
	TSharedRef<FCEScriptIndexes> Indexes = MakeShared<FCEScriptIndexes>();
	UE::Tasks::FTask Task;
};
