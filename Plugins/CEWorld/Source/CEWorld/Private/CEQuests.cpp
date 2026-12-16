// SPDX-License-Identifier: MIT
#include "CEWorld/CEQuests.h"

#include "CEWorld/CEWorldLog.h"

bool FCEQuests::Start(const FFormKey& Quest)
{
	const FQuestRecord* Record = Host.GetRecord ? Host.GetRecord(Quest) : nullptr;
	if (!Record) return false;
	if (const FState* Existing = Find(Quest); Existing && Existing->bRunning) return true;
	// Aliases first (an alias may name another's location or reference, so in record order as the game does). A
	// required alias left empty: the quest doesn't start.
	for (const FQuestRecord::FAlias& Alias : Record->Aliases)
	{
		if (Alias.Kind == FQuestRecord::FAlias::EKind::Collection)
		{
			// (A collection that finds nothing doesn't stop the quest: the world search here may be narrower.)
			const TOptional<TArray<FFormKey>> Members = Host.FillCollection ? Host.FillCollection(Quest, Alias) : TOptional<TArray<FFormKey>>();
			if (Members.IsSet())
			{
				ClearCollection(Quest, Alias.Id);
				for (const FFormKey& Member : *Members) AddToCollection(Quest, Alias.Id, Member);
			}
			continue;
		}
		if (!Host.FillAlias) continue;
		const TOptional<FFormKey> Filled = Host.FillAlias(Quest, Alias);
		if (!Filled.IsSet()) UnknownFills.FindOrAdd(Quest).AddUnique(Alias.Name);
		if (Filled.IsSet() && !Filled->IsNull())
		{
			ForceAlias(Quest, Alias.Id, *Filled);
		}
		else if (Filled.IsSet() && !Alias.IsOptional())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Quest %s doesn't start: alias %d (%s) found nothing"), *Quest.ToString(), Alias.Id, *Alias.Name);
			Refusals.Add(Quest, FString::Printf(TEXT("alias %s found nothing"), *Alias.Name));
			TArray<int32> Ids;
			State(Quest).Aliases.GetKeys(Ids);
			for (int32 Id : Ids) ClearAlias(Quest, Id);
			return false;
		}
	}
	FState& S = State(Quest);
	if (++S.Starts >= 64 && FMath::IsPowerOfTwo(S.Starts))
	{
		const FString Aliases = DescribeAliases(Quest);
		UE_LOG(LogCEWorld, Warning, TEXT("Quest %s (%s) has started %d times; aliases:%s"), *Quest.ToString(), *Record->EditorId, S.Starts, *Aliases);
	}
	S.bRunning = true;
	S.bStarting = true;
	S.bCompleted = S.bFailed = false;
	if (Host.SendEvent) Host.SendEvent(Quest, TEXT("OnQuestInit"), 0, 0);
	State(Quest).bStarting = false; // (the event's handlers may have added quests: S may have moved)
	for (const FQuestRecord::FStage& Stage : Record->Stages)
	{
		if (Stage.Flags & FQuestRecord::StartUpStage)
		{
			SetStage(Quest, Stage.Index);
			break;
		}
	}
	return true;
}

void FCEQuests::Stop(const FFormKey& Quest)
{
	FState* S = Quests.Find(Quest);
	if (!S || !S->bRunning) return;
	if (const FQuestRecord* Record = Host.GetRecord ? Host.GetRecord(Quest) : nullptr)
	{
		for (const FQuestRecord::FStage& Stage : Record->Stages)
		{
			if (Stage.Flags & FQuestRecord::ShutDownStage)
			{
				SetStage(Quest, Stage.Index);
				break;
			}
		}
	}
	S = Quests.Find(Quest);
	if (!S) return;
	S->bRunning = false;
	TArray<int32> Ids;
	S->Aliases.GetKeys(Ids);
	for (int32 Id : Ids) ClearAlias(Quest, Id);
	S->Collections.GetKeys(Ids);
	for (int32 Id : Ids) ClearCollection(Quest, Id);
	if (Host.SendEvent) Host.SendEvent(Quest, TEXT("OnQuestShutdown"), 0, 0);
}

void FCEQuests::Reset(const FFormKey& Quest)
{
	Stop(Quest);
	if (FState* S = Quests.Find(Quest))
	{
		const int32 Starts = S->Starts;
		*S = FState();
		S->Starts = Starts;
	}
}

bool FCEQuests::SetStage(const FFormKey& Quest, int32 StageIndex)
{
	const FQuestRecord* Record = Host.GetRecord ? Host.GetRecord(Quest) : nullptr;
	if (!Record || Depth > 32)
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Quest %s: SetStage(%d) ignored (%s)"), *Quest.ToString(), StageIndex, Record ? TEXT("stages nested too deep") : TEXT("no quest record"));
		return false;
	}
	const FQuestRecord::FStage* Stage = Record->FindStage(StageIndex);
	if (!Stage)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Quest %s (%s): SetStage(%d) ignored, the quest has no such stage (%d stages)"), *Quest.ToString(), *Record->EditorId, StageIndex, Record->Stages.Num());
		return false;
	}
	if (!IsRunning(Quest) && !Start(Quest)) return false;
	FState& S = State(Quest);
	if (S.Done.Contains(StageIndex) && !(Record->Flags & FQuestRecord::AllowRepeatedStages)) return false;
	S.Done.Add(StageIndex);
	S.Stage = FMath::Max(S.Stage, StageIndex);
	if (Host.StageSet) Host.StageSet(Quest, StageIndex);
	// The first log entry whose conditions hold (none: the stage still counts as set).
	int32 Entry = INDEX_NONE;
	for (int32 i = 0; i < Stage->LogEntries.Num(); ++i)
	{
		if (Stage->LogEntries[i].Conditions.IsEmpty() || !Host.CheckConditions || Host.CheckConditions(Quest, Stage->LogEntries[i]))
		{
			Entry = i;
			break;
		}
	}
	++Depth;
	if (Entry != INDEX_NONE && Host.RunFragment) Host.RunFragment(Quest, StageIndex, Entry);
	if (Host.SendEvent) Host.SendEvent(Quest, TEXT("OnStageSet"), StageIndex, FMath::Max(Entry, 0));
	--Depth;
	if (Entry != INDEX_NONE)
	{
		if (Host.LogEntry && !Stage->LogEntries[Entry].Text.IsEmpty()) Host.LogEntry(Quest, StageIndex, Entry);
		const uint8 Flags = Stage->LogEntries[Entry].Flags;
		if (Flags & 0x1) CompleteQuest(Quest);
		if (Flags & 0x2) FailQuest(Quest);
		const FFormKey& Next = Stage->LogEntries[Entry].NextQuest;
		if (!Next.IsNull() && (Flags & 0x3)) Start(Next);
	}
	return true;
}

int32 FCEQuests::GetStage(const FFormKey& Quest) const
{
	const FState* S = Find(Quest);
	return S ? S->Stage : 0;
}

bool FCEQuests::IsStageDone(const FFormKey& Quest, int32 Stage) const
{
	const FState* S = Find(Quest);
	return S && S->Done.Contains(Stage);
}

bool FCEQuests::IsRunning(const FFormKey& Quest) const { const FState* S = Find(Quest); return S && S->bRunning; }
bool FCEQuests::IsStarting(const FFormKey& Quest) const { const FState* S = Find(Quest); return S && S->bStarting; }
bool FCEQuests::IsCompleted(const FFormKey& Quest) const { const FState* S = Find(Quest); return S && S->bCompleted; }
bool FCEQuests::IsFailed(const FFormKey& Quest) const { const FState* S = Find(Quest); return S && S->bFailed; }

void FCEQuests::CompleteQuest(const FFormKey& Quest)
{
	FState& S = State(Quest);
	if (S.bCompleted) return;
	S.bCompleted = true;
	if (Host.Notify) Host.Notify(Quest, TEXT("completed"), INDEX_NONE);
}

void FCEQuests::FailQuest(const FFormKey& Quest)
{
	FState& S = State(Quest);
	if (S.bFailed) return;
	S.bFailed = true;
	if (Host.Notify) Host.Notify(Quest, TEXT("failed"), INDEX_NONE);
}

void FCEQuests::SetObjective(const FFormKey& Quest, int32 Objective, EObjective Flag, bool bOn)
{
	uint8& Bits = State(Quest).Objectives.FindOrAdd(Objective);
	const uint8 Before = Bits;
	if (bOn)
	{
		Bits |= uint8(Flag);
		// Completing or failing shows it too, as the game does.
		if (Flag != EObjective::Displayed) Bits |= uint8(EObjective::Displayed);
	}
	else
	{
		Bits &= ~uint8(Flag);
	}
	if (Bits != Before && bOn && Host.Notify)
	{
		Host.Notify(Quest, Flag == EObjective::Displayed ? TEXT("objective") : Flag == EObjective::Completed ? TEXT("objective completed") : TEXT("objective failed"), Objective);
	}
}

bool FCEQuests::GetObjective(const FFormKey& Quest, int32 Objective, EObjective Flag) const
{
	const FState* S = Find(Quest);
	const uint8* Bits = S ? S->Objectives.Find(Objective) : nullptr;
	return Bits && (*Bits & uint8(Flag));
}

void FCEQuests::SetAllObjectives(const FFormKey& Quest, EObjective Flag)
{
	TArray<int32> Shown;
	for (const TPair<int32, uint8>& O : State(Quest).Objectives)
	{
		if ((O.Value & uint8(EObjective::Displayed)) && !(O.Value & (uint8(EObjective::Completed) | uint8(EObjective::Failed)))) Shown.Add(O.Key);
	}
	for (int32 Objective : Shown) SetObjective(Quest, Objective, Flag, true);
}

TArray<TTuple<FFormKey, int32, uint8>> FCEQuests::GetShownObjectives() const
{
	TArray<TTuple<FFormKey, int32, uint8>> Out;
	for (const TPair<FFormKey, FState>& Q : Quests)
	{
		if (!Q.Value.bRunning) continue;
		for (const TPair<int32, uint8>& O : Q.Value.Objectives)
		{
			if (O.Value & uint8(EObjective::Displayed)) Out.Emplace(Q.Key, O.Key, O.Value);
		}
	}
	return Out;
}

void FCEQuests::Hold(const FFormKey& Target, const FFormKey& Quest, int32 Alias, bool bOn)
{
	if (Target.IsNull()) return;
	++HoldGeneration;
	TArray<TPair<FFormKey, int32>>& List = Holders.FindOrAdd(Target);
	if (bOn) List.AddUnique({ Quest, Alias });
	else List.Remove({ Quest, Alias });
	if (List.IsEmpty()) Holders.Remove(Target);
}

FFormKey FCEQuests::GetAlias(const FFormKey& Quest, int32 Alias) const
{
	const FState* S = Find(Quest);
	const FFormKey* Target = S ? S->Aliases.Find(Alias) : nullptr;
	return Target ? *Target : FFormKey();
}

void FCEQuests::ForceAlias(const FFormKey& Quest, int32 Alias, const FFormKey& Target)
{
	FState& S = State(Quest);
	if (const FFormKey* Old = S.Aliases.Find(Alias)) Hold(*Old, Quest, Alias, false);
	if (Target.IsNull())
	{
		S.Aliases.Remove(Alias);
		return;
	}
	S.Aliases.Add(Alias, Target);
	Hold(Target, Quest, Alias, true);
	FollowExternal(Quest, Alias, Target);
}

void FCEQuests::FollowExternal(const FFormKey& Quest, int32 Alias, const FFormKey& Target)
{
	// Running quests whose external alias is this one follow it: MQ101SanctuaryHills's ActiveSpouse is MQ101's,
	// which MQ101 forces later (its vault elevator scene waits for the spouse).
	if (!Host.GetRecord || ++ExternalDepth > 4) { --ExternalDepth; return; }
	TArray<TPair<FFormKey, int32>> Followers;
	for (const TPair<FFormKey, FState>& Q : Quests)
	{
		if (!Q.Value.bRunning || Q.Key == Quest) continue;
		const FQuestRecord* Record = Host.GetRecord(Q.Key);
		if (!Record) continue;
		for (const FQuestRecord::FAlias& A : Record->Aliases)
		{
			if (A.ExternalQuest != Quest || A.ExternalAlias != Alias) continue;
			const FFormKey* Now = Q.Value.Aliases.Find(A.Id);
			if (!Now || *Now != Target) Followers.Add({ Q.Key, A.Id });
		}
	}
	for (const TPair<FFormKey, int32>& F : Followers)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Quest %s alias %d follows %s alias %d: %s"), *F.Key.ToString(), F.Value, *Quest.ToString(), Alias, *Target.ToString());
		ForceAlias(F.Key, F.Value, Target);
	}
	--ExternalDepth;
}

void FCEQuests::ClearAlias(const FFormKey& Quest, int32 Alias) { ForceAlias(Quest, Alias, FFormKey()); }

const TArray<FFormKey>& FCEQuests::GetCollection(const FFormKey& Quest, int32 Alias) const
{
	static const TArray<FFormKey> Empty;
	const FState* S = Find(Quest);
	const TArray<FFormKey>* List = S ? S->Collections.Find(Alias) : nullptr;
	return List ? *List : Empty;
}

void FCEQuests::AddToCollection(const FFormKey& Quest, int32 Alias, const FFormKey& Target)
{
	if (Target.IsNull()) return;
	TArray<FFormKey>& List = State(Quest).Collections.FindOrAdd(Alias);
	if (List.Contains(Target)) return;
	List.Add(Target);
	Hold(Target, Quest, Alias, true);
}

void FCEQuests::RemoveFromCollection(const FFormKey& Quest, int32 Alias, const FFormKey& Target)
{
	FState* S = Quests.Find(Quest);
	TArray<FFormKey>* List = S ? S->Collections.Find(Alias) : nullptr;
	if (List && List->Remove(Target) > 0) Hold(Target, Quest, Alias, false);
}

void FCEQuests::ClearCollection(const FFormKey& Quest, int32 Alias)
{
	FState* S = Quests.Find(Quest);
	TArray<FFormKey>* List = S ? S->Collections.Find(Alias) : nullptr;
	if (!List) return;
	for (const FFormKey& Target : *List) Hold(Target, Quest, Alias, false);
	List->Reset();
}

TArray<TPair<FFormKey, int32>> FCEQuests::AliasesHolding(const FFormKey& Target) const
{
	const TArray<TPair<FFormKey, int32>>* List = Holders.Find(Target);
	return List ? *List : TArray<TPair<FFormKey, int32>>();
}

void FCEQuests::ForEachHeld(TFunctionRef<void(const FFormKey& Target, const TArray<TPair<FFormKey, int32>>& By)> Visit) const
{
	for (const TPair<FFormKey, TArray<TPair<FFormKey, int32>>>& H : Holders) Visit(H.Key, H.Value);
}

void FCEQuests::ForEachQuest(TFunctionRef<void(const FFormKey&)> Visit) const
{
	for (const TPair<FFormKey, FState>& Q : Quests) Visit(Q.Key);
}

FString FCEQuests::DescribeAliases(const FFormKey& Quest) const
{
	const FQuestRecord* Record = Host.GetRecord ? Host.GetRecord(Quest) : nullptr;
	if (!Record) return FString();
	FString Aliases;
	for (const FQuestRecord::FAlias& A : Record->Aliases)
	{
		const TCHAR* How = A.bFromEvent ? TEXT("event") : !A.ForcedReference.IsNull() ? TEXT("forced") : !A.UniqueActor.IsNull() ? TEXT("unique")
			: !A.CreateObject.IsNull() ? TEXT("create") : A.NearAlias != INDEX_NONE ? TEXT("near") : A.LocationAlias != INDEX_NONE ? TEXT("loc ref type")
			: !A.ExternalQuest.IsNull() ? TEXT("external") : A.Conditions.Num() ? TEXT("conditions") : TEXT("script");
		FString Conditions;
		for (const FCondition& C : A.Conditions) Conditions += FString::Printf(TEXT(" %d(%s,%u) on %u"), C.Function, *C.Param1Form.ToString(), C.Param2, C.RunOn);
		FString Target = GetAlias(Quest, A.Id).ToString();
		if (A.Kind == FQuestRecord::FAlias::EKind::Collection) Target = FString::Printf(TEXT("%d refs"), GetCollection(Quest, A.Id).Num());
		Aliases += FString::Printf(TEXT(" [%d %s: %s, conditions%s, flags 0x%X -> %s]"), A.Id, *A.Name, How, *Conditions, A.Flags, *Target);
	}
	return Aliases;
}

void FCEQuests::Serialize(FArchive& Ar)
{
	++HoldGeneration;
	int32 Num = Quests.Num();
	Ar << Num;
	if (Ar.IsLoading())
	{
		Quests.Reset();
		Holders.Reset();
	}
	auto Write = [&Ar](FFormKey Key, FState& S)
	{
		uint8 Flags = (S.bRunning ? 1 : 0) | (S.bStarting ? 2 : 0) | (S.bCompleted ? 4 : 0) | (S.bFailed ? 8 : 0);
		Ar << Key << Flags << S.Stage << S.Done << S.Objectives << S.Aliases << S.Collections << S.Starts;
		S.bRunning = Flags & 1; S.bStarting = Flags & 2; S.bCompleted = Flags & 4; S.bFailed = Flags & 8;
		return Key;
	};
	if (Ar.IsSaving())
	{
		for (TPair<FFormKey, FState>& Q : Quests) Write(Q.Key, Q.Value);
	}
	else
	{
		for (int32 i = 0; i < Num && !Ar.IsError(); ++i)
		{
			FState S;
			const FFormKey Key = Write(FFormKey(), S);
			// (Starting is a moment inside Start: a saved one is running.)
			if (S.bStarting) { S.bStarting = false; S.bRunning = true; }
			Quests.Add(Key, MoveTemp(S));
		}
		// Who holds what, from the aliases.
		for (const TPair<FFormKey, FState>& Q : Quests)
		{
			for (const TPair<int32, FFormKey>& A : Q.Value.Aliases) if (!A.Value.IsNull()) Hold(A.Value, Q.Key, A.Key, true);
			for (const TPair<int32, TArray<FFormKey>>& C : Q.Value.Collections) for (const FFormKey& T : C.Value) Hold(T, Q.Key, C.Key, true);
		}
		// External aliases left empty while their source holds someone (saves from before they followed it: the vault
		// elevator quest's ActiveSpouse, so the spouse never got the scene's follow-the-soldier package).
		if (Host.GetRecord)
		{
			TArray<TTuple<FFormKey, int32, FFormKey>> Fill;
			for (const TPair<FFormKey, FState>& Q : Quests)
			{
				const FQuestRecord* Record = Q.Value.bRunning ? Host.GetRecord(Q.Key) : nullptr;
				if (!Record) continue;
				for (const FQuestRecord::FAlias& A : Record->Aliases)
				{
					if (A.ExternalQuest.IsNull() || A.ExternalAlias == INDEX_NONE || Q.Value.Aliases.Contains(A.Id)) continue;
					const FState* Source = Find(A.ExternalQuest);
					const FFormKey* Held = Source && Source->bRunning ? Source->Aliases.Find(A.ExternalAlias) : nullptr;
					if (Held && !Held->IsNull()) Fill.Add({ Q.Key, A.Id, *Held });
				}
			}
			for (const TTuple<FFormKey, int32, FFormKey>& F : Fill)
			{
				UE_LOG(LogCEWorld, Log, TEXT("Quest %s alias %d: empty in the save, follows its external alias: %s"), *F.Get<0>().ToString(), F.Get<1>(), *F.Get<2>().ToString());
				ForceAlias(F.Get<0>(), F.Get<1>(), F.Get<2>());
			}
		}
	}
}
