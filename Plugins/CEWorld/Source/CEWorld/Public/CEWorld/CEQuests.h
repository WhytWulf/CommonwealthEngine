// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/QuestRecords.h"

/**
 * Quest state as the game keeps it: running or not, stages done, objectives shown / completed / failed, and what each
 * alias holds. Rules follow the Creation Kit's documented behaviour: SetStage starts a stopped quest; a stage runs once
 * unless the quest allows repeated stages; the first log entry whose conditions hold is the one used (its fragment runs,
 * its flags may complete or fail the quest); starting fills aliases then sets the start-up stage; stopping sets the
 * shut-down stage and clears aliases. The host supplies records, fills aliases, checks conditions and runs fragments.
 */
class CEWORLD_API FCEQuests
{
public:
	struct FHost
	{
		/** A quest's decoded record (null if the form isn't a quest). Called often: cache it. */
		TFunction<const FQuestRecord*(const FFormKey& Quest)> GetRecord;
		/**
		 * What an alias holds when the quest starts. Null: its fill found nothing, and a required (non-optional) alias
		 * then stops the quest from starting, as in the game. Unset: the host can't tell (a fill it doesn't support):
		 * the alias stays empty without blocking. Collections: AddToCollection instead.
		 */
		TFunction<TOptional<FFormKey>(const FFormKey& Quest, const FQuestRecord::FAlias& Alias)> FillAlias;
		/** What a collection alias holds when the quest starts (every match of its conditions). Unset: filled by
		 *  scripts, or a fill the host can't decide (left as it is). */
		TFunction<TOptional<TArray<FFormKey>>(const FFormKey& Quest, const FQuestRecord::FAlias& Alias)> FillCollection;
		/** Whether a log entry's conditions hold (with the quest as subject). Unset: always. */
		TFunction<bool(const FFormKey& Quest, const FQuestRecord::FLogEntry& Entry)> CheckConditions;
		/** Runs the fragment for a stage's log entry, if the quest has one. */
		TFunction<void(const FFormKey& Quest, int32 Stage, int32 LogEntry)> RunFragment;
		/** Script events: OnQuestInit (started), OnStageSet(stage, item), OnQuestShutdown (stopped). */
		TFunction<void(const FFormKey& Quest, FName Event, int32 Stage, int32 Item)> SendEvent;
		/** An objective shown / completed / failed (for the HUD), or a quest completed / failed. */
		TFunction<void(const FFormKey& Quest, const FString& What, int32 Objective)> Notify;
		/** A stage was set whose chosen log entry the journal shows (its text is the quest's description). */
		TFunction<void(const FFormKey& Quest, int32 Stage, int32 LogEntry)> LogEntry;
		/** A stage was set (for logs). */
		TFunction<void(const FFormKey& Quest, int32 Stage)> StageSet;
	};

	explicit FCEQuests(FHost InHost) : Host(MoveTemp(InHost)) {}

	bool Start(const FFormKey& Quest);
	void Stop(const FFormKey& Quest);
	/** Stopped, its stages, objectives and aliases cleared (scripts are the host's to reset). */
	void Reset(const FFormKey& Quest);
	/** Sets a stage (starting the quest if it isn't running). False if there's no such stage or it can't run again. */
	bool SetStage(const FFormKey& Quest, int32 Stage);
	int32 GetStage(const FFormKey& Quest) const;
	bool IsStageDone(const FFormKey& Quest, int32 Stage) const;
	bool IsRunning(const FFormKey& Quest) const;
	bool IsStarting(const FFormKey& Quest) const;
	bool IsCompleted(const FFormKey& Quest) const;
	/** Times the quest has started (0: never ran). */
	int32 GetStarts(const FFormKey& Quest) const { const FState* S = Find(Quest); return S ? S->Starts : 0; }
	/** The required alias that last kept the quest from starting (empty: none did). */
	FString GetRefusal(const FFormKey& Quest) const { const FString* R = Refusals.Find(Quest); return R ? *R : FString(); }
	const TArray<FString>* GetUnknownFills(const FFormKey& Quest) const { return UnknownFills.Find(Quest); }
	bool IsFailed(const FFormKey& Quest) const;
	void CompleteQuest(const FFormKey& Quest);
	void FailQuest(const FFormKey& Quest);

	enum class EObjective : uint8 { Displayed = 0x1, Completed = 0x2, Failed = 0x4 };
	void SetObjective(const FFormKey& Quest, int32 Objective, EObjective Flag, bool bOn);
	bool GetObjective(const FFormKey& Quest, int32 Objective, EObjective Flag) const;
	/** Every displayed objective completed / failed. */
	void SetAllObjectives(const FFormKey& Quest, EObjective Flag);
	/** Displayed objectives of running quests (quest, objective index, completed/failed flags), for the Pip-Boy. */
	TArray<TTuple<FFormKey, int32, uint8>> GetShownObjectives() const;

	// Aliases.
	FFormKey GetAlias(const FFormKey& Quest, int32 Alias) const;
	/** Each alias: how it fills, its conditions, what it holds (for logs and the console). */
	FString DescribeAliases(const FFormKey& Quest) const;
	void ForceAlias(const FFormKey& Quest, int32 Alias, const FFormKey& Target);
	void ClearAlias(const FFormKey& Quest, int32 Alias);
	const TArray<FFormKey>& GetCollection(const FFormKey& Quest, int32 Alias) const;
	void AddToCollection(const FFormKey& Quest, int32 Alias, const FFormKey& Target);
	void RemoveFromCollection(const FFormKey& Quest, int32 Alias, const FFormKey& Target);
	void ClearCollection(const FFormKey& Quest, int32 Alias);
	/** The aliases (quest, alias id) holding a reference, in or out of collections (their scripts get its events). */
	TArray<TPair<FFormKey, int32>> AliasesHolding(const FFormKey& Target) const;
	/** Every reference some alias holds, with the aliases (quest, alias id) holding it. */
	void ForEachHeld(TFunctionRef<void(const FFormKey& Target, const TArray<TPair<FFormKey, int32>>& By)> Visit) const;
	/** Goes up whenever an alias takes or lets go of a reference (what depends on aliases knows to look again). */
	uint32 GetHoldGeneration() const { return HoldGeneration; }

	/** Saves or restores every quest's state (stages, objectives, aliases). */
	void Serialize(FArchive& Ar);
	/** Every quest that has state (started at some point). */
	void ForEachQuest(TFunctionRef<void(const FFormKey&)> Visit) const;

private:
	struct FState
	{
		bool bRunning = false;
		bool bStarting = false;
		bool bCompleted = false;
		bool bFailed = false;
		int32 Stage = 0;
		TSet<int32> Done;
		TMap<int32, uint8> Objectives;
		TMap<int32, FFormKey> Aliases;
		TMap<int32, TArray<FFormKey>> Collections;
		/** Times started (kept across Reset): a quest restarted over and over is reported. */
		int32 Starts = 0;
	};
	FState& State(const FFormKey& Quest) { return Quests.FindOrAdd(Quest); }
	const FState* Find(const FFormKey& Quest) const { return Quests.Find(Quest); }
	void Hold(const FFormKey& Target, const FFormKey& Quest, int32 Alias, bool bOn);

	FHost Host;
	TMap<FFormKey, FState> Quests;
	/** Gives a running quest's external aliases that name this alias its reference. */
	void FollowExternal(const FFormKey& Quest, int32 Alias, const FFormKey& Target);
	int32 ExternalDepth = 0;
	TMap<FFormKey, FString> Refusals;
	/** Aliases whose fill couldn't be worked out here (left empty, the quest started anyway), by quest. */
	TMap<FFormKey, TArray<FString>> UnknownFills;
	/** Reference -> the aliases holding it. */
	TMap<FFormKey, TArray<TPair<FFormKey, int32>>> Holders;
	uint32 HoldGeneration = 0;
	/** SetStage re-entered from a fragment: depth guard. */
	int32 Depth = 0;
};
