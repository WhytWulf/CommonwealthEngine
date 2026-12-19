// SPDX-License-Identifier: MIT
// Scenes (SCEN) as the game plays them: phases in order, each running its actions (lines, timers, packages, the
// player's dialogue choices, other scenes) until the ones ending in it are done and its completion conditions hold.
// Lines are dialogue responses (INFO): conditions pick one, its responses are spoken (voice file + subtitle) by the
// game module, its fragments and stages run.
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEAppearance.h"
#include "CEScriptState.h"
#include "CEScript/ScriptVM.h"
#include "CEData/SceneRecords.h"
#include "CEData/SoundRecords.h"
#include "CEData/ScriptData.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEData/ActorRecords.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"

using namespace CEScript;

static TAutoConsoleVariable<int32> CVarSceneLog(TEXT("ce.Scripts.SceneLog"), 1, TEXT("Logs scenes' phases, actions and lines."));
static TAutoConsoleVariable<float> CVarLineGap(TEXT("ce.Scripts.LineGap"), 0.25f, TEXT("Seconds of quiet after each spoken line."));

struct FCESceneRun
{
	FFormKey Scene;
	FSceneRecord Record;
	FScriptData Scripts;
	int32 Phase = -1;
	struct FActionState
	{
		bool bStarted = false;
		bool bDone = false;
		double DoneAt = -1.0;
		double NextLoopAt = -1.0;
		bool bBusy = false;
		/** Package: from when to ask whether its actor has got where it was sent. */
		double ArrivalCheckFrom = -1.0;
	};
	TArray<FActionState> Actions;
	/** The player's last choice (0 positive, 1 negative, 2 neutral, 3 question), for NPC response actions. */
	int32 LastChoice = 0;
	/** XDI: the chosen line's row in its topic, and where the next line's row starts (the NPC rows it answers with). */
	int32 LastChoiceRow = -1, LastChoiceRowEnd = -1;
	/** A line's scene link into this scene: the phase it goes on to when the one running is done (-1: the next). */
	int32 JumpToPhase = -1;
	double PhaseStartedAt = 0.0;
	bool bEnded = false;
	/** Started but waiting for its actors (it begins once they're all here). */
	bool bWaiting = true;
	FString WaitingFor;
	int32 StartPhase = 0;
	double NextReadyCheck = 0.0;
	/** Resumed from a save: its begin and the phase's start (stages, fragments) already ran. */
	bool bResuming = false;
};

namespace SceneRunnerDetail
{
	bool IsDialogueAction(FSceneRecord::EAction Type)
	{
		return Type == FSceneRecord::EAction::Dialogue || Type == FSceneRecord::EAction::Radio;
	}
}

static bool SceneLog() { return CVarSceneLog.GetValueOnGameThread() != 0; }

FFormKey UCEScriptSubsystem::GetAliasReference(const FFormKey& Quest, int32 Alias) const
{
	return State && State->Quests && !Quest.IsNull() ? State->Quests->GetAlias(Quest, Alias) : FFormKey();
}

TArray<FFormKey> UCEScriptSubsystem::GetObjectiveTargets(const FFormKey& Quest, int32 Objective)
{
	TArray<FFormKey> Out;
	const FQuestRecord* Record = State && State->Quests ? QuestRecord(Quest) : nullptr;
	const FQuestRecord::FObjective* O = Record ? Record->Objectives.FindByPredicate([&](const FQuestRecord::FObjective& X) { return X.Index == Objective; }) : nullptr;
	if (!O) return Out;
	for (const int32 Alias : O->TargetAliases)
	{
		const FFormKey Held = State->Quests->GetAlias(Quest, Alias);
		if (!Held.IsNull()) Out.AddUnique(Held);
		for (const FFormKey& Member : State->Quests->GetCollection(Quest, Alias)) Out.AddUnique(Member);
	}
	return Out;
}

TArray<FFormKey> UCEScriptSubsystem::GetAliasPackages(const FFormKey& Actor)
{
	TArray<FFormKey> Out;
	if (!State || !State->Quests || Actor.IsNull()) return Out;
	TArray<TPair<int32, TArray<FFormKey>>> ByPriority;
	TArray<TPair<FFormKey, int32>> Holding = State->Quests->AliasesHolding(Actor);
	if (const TArray<TPair<FFormKey, int32>>* Applied = State->AppliedAliases.Find(Actor)) Holding.Append(*Applied);
	for (const TPair<FFormKey, int32>& Held : Holding)
	{
		if (!State->Quests->IsRunning(Held.Key)) continue;
		const FQuestRecord* Quest = QuestRecord(Held.Key);
		const FQuestRecord::FAlias* Alias = Quest ? Quest->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
		if (Alias && Alias->Packages.Num()) ByPriority.Emplace(int32(Quest->Priority), Alias->Packages);
	}
	ByPriority.StableSort([](const TPair<int32, TArray<FFormKey>>& A, const TPair<int32, TArray<FFormKey>>& B) { return A.Key > B.Key; });
	for (const TPair<int32, TArray<FFormKey>>& P : ByPriority) Out.Append(P.Value);
	return Out;
}

bool UCEScriptSubsystem::AliasGivesKeyword(const FFormKey& Reference, const FFormKey& Keyword) const
{
	if (!State || !State->Quests || Reference.IsNull() || Keyword.IsNull()) return false;
	TArray<TPair<FFormKey, int32>> Holding = State->Quests->AliasesHolding(Reference);
	if (const TArray<TPair<FFormKey, int32>>* Applied = State->AppliedAliases.Find(Reference)) Holding.Append(*Applied);
	for (const TPair<FFormKey, int32>& Held : Holding)
	{
		if (!State->Quests->IsRunning(Held.Key)) continue;
		const FQuestRecord* Quest = const_cast<UCEScriptSubsystem*>(this)->QuestRecord(Held.Key);
		const FQuestRecord::FAlias* Alias = Quest ? Quest->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
		if (Alias && Alias->Keywords.Contains(Keyword)) return true;
	}
	return false;
}

TArray<FFormKey> UCEScriptSubsystem::GetScriptKeywords(const FFormKey& Reference, TArray<FFormKey>* OutRemoved) const
{
	TArray<FFormKey> Out;
	if (OutRemoved) OutRemoved->Reset();
	if (!State || Reference.IsNull()) return Out;
	if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(Reference)) for (const FFormKey& K : *Added) Out.AddUnique(K);
	if (State->Quests)
	{
		TArray<TPair<FFormKey, int32>> Holding = State->Quests->AliasesHolding(Reference);
		if (const TArray<TPair<FFormKey, int32>>* Applied = State->AppliedAliases.Find(Reference)) Holding.Append(*Applied);
		for (const TPair<FFormKey, int32>& Held : Holding)
		{
			if (!State->Quests->IsRunning(Held.Key)) continue;
			const FQuestRecord* Quest = const_cast<UCEScriptSubsystem*>(this)->QuestRecord(Held.Key);
			const FQuestRecord::FAlias* Alias = Quest ? Quest->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
			if (Alias) for (const FFormKey& K : Alias->Keywords) Out.AddUnique(K);
		}
	}
	if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Reference))
	{
		Out.RemoveAll([&](const FFormKey& K) { return Removed->Contains(K); });
		if (OutRemoved) OutRemoved->Append(Removed->Array());
	}
	return Out;
}

FFormKey UCEScriptSubsystem::SceneActor(const FCESceneRun& Run, int32 Alias) const
{
	if (Alias == -2) return PlayerReference();
	if (Alias < 0 || !State || !State->Quests) return FFormKey();
	return State->Quests->GetAlias(Run.Record.Quest, Alias);
}

FFormKey UCEScriptSubsystem::SceneOfActor(const FFormKey& Actor) const
{
	if (Actor.IsNull()) return FFormKey();
	for (const TPair<FFormKey, TSharedPtr<FCESceneRun>>& Run : SceneRuns)
	{
		if (!Run.Value || Run.Value->bEnded || Run.Value->bWaiting) continue;
		for (const FSceneRecord::FActor& A : Run.Value->Record.Actors)
		{
			if (SceneActor(*Run.Value, A.Alias) == Actor) return Run.Key;
		}
	}
	return FFormKey();
}

bool UCEScriptSubsystem::StartScene(const FFormKey& Scene, int32 Phase, bool bForce)
{
	if (!EnsureVM() || Scene.IsNull()) return false;
	if (const TSharedPtr<FCESceneRun>* Running = SceneRuns.Find(Scene); Running && !(*Running)->bEnded)
	{
		// Waiting for its actors: forcing it (a holotape played) begins it now.
		if (!bForce || !(*Running)->bWaiting) return false;
		const TSharedPtr<FCESceneRun> Waiting = *Running;
		BeginScene(Waiting);
		return true;
	}
	FRecordData R;
	TSharedPtr<FCESceneRun> Run = MakeShared<FCESceneRun>();
	Run->Scene = Scene;
	if (!ReadRecord(Scene, R) || !CEData::DecodeScene(R, Run->Record)) return false;
	CEData::DecodeScripts(R, Run->Scripts);
	Run->Actions.SetNum(Run->Record.Actions.Num());
	Run->StartPhase = FMath::Max(0, Phase);
	Run->bResuming = bStartingResumed;
	SceneRuns.Add(Scene, Run);
	State->ScenesPlaying.Add(Scene);
	if (bForce || SceneActorsReady(*Run)) BeginScene(Run);
	else if (SceneLog())
	{
		FString Missing;
		SceneActorsReady(*Run, &Missing);
		UE_LOG(LogCEWorld, Log, TEXT("Scene %s waits for its actors (%s)"), *Run->Record.EditorId, *Missing);
	}
	return true;
}

TArray<TPair<FFormKey, int32>> UCEScriptSubsystem::RunningScenes() const
{
	TArray<TPair<FFormKey, int32>> Out;
	for (const TPair<FFormKey, TSharedPtr<FCESceneRun>>& R : SceneRuns)
	{
		if (!R.Value->bEnded) Out.Emplace(R.Key, R.Value->bWaiting ? R.Value->StartPhase : FMath::Max(0, R.Value->Phase));
	}
	return Out;
}

bool UCEScriptSubsystem::ResumeScene(const FFormKey& Scene, int32 Phase)
{
	TGuardValue<bool> Resuming(bStartingResumed, true);
	const bool bStarted = StartScene(Scene, Phase);
	if (bStarted && SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s resumed at phase %d"), *Scene.ToString(), Phase);
	return bStarted;
}

bool UCEScriptSubsystem::SceneActorsReady(const FCESceneRun& Run, FString* OutMissing) const
{
	// Every actor the scene needs (not optional) is in its alias and here: the player, or a character that's loaded.
	// References that aren't actors (radios, intercoms) are taken as here.
	for (const FSceneRecord::FActor& A : Run.Record.Actors)
	{
		if (A.Flags & 0x2) continue; // optional
		const FFormKey Held = SceneActor(Run, A.Alias);
		if (Held.IsNull())
		{
			if (OutMissing) *OutMissing = FString::Printf(TEXT("alias %d empty"), A.Alias);
			return false;
		}
		if (Held == PlayerReference()) continue;
		FPlacement At;
		if (LocateCharacter && LocateCharacter(Held, At)) continue;
		FRecordData R;
		if (ReadRecord(Held, R) && R.Type == CEData::MakeTag("ACHR"))
		{
			if (OutMissing) *OutMissing = FString::Printf(TEXT("alias %d: %s not here"), A.Alias, *Held.ToString());
			return false;
		}
	}
	return true;
}

void UCEScriptSubsystem::BeginScene(const TSharedPtr<FCESceneRun>& Run)
{
	Run->bWaiting = false;
	if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s starts (%d phases, %d actions)"), *Run->Record.EditorId, Run->Record.Phases.Num(), Run->Record.Actions.Num());
	// An actor is in one scene at a time: a scene that had one of its actors (the player aside) is over. Codsworth's
	// intro starts his fetch-food scene and is meant to end there; its last phase only plays if the player walks off.
	TSet<FFormKey> Mine;
	for (const FSceneRecord::FActor& A : Run->Record.Actors)
	{
		const FFormKey Held = SceneActor(*Run, A.Alias);
		if (!Held.IsNull() && Held != PlayerReference()) Mine.Add(Held);
	}
	TArray<TSharedPtr<FCESceneRun>> Displaced;
	for (const TPair<FFormKey, TSharedPtr<FCESceneRun>>& Other : SceneRuns)
	{
		if (Other.Value == Run || Other.Value->bEnded || Other.Value->bWaiting) continue;
		for (const FSceneRecord::FActor& A : Other.Value->Record.Actors)
		{
			if (Mine.Contains(SceneActor(*Other.Value, A.Alias))) { Displaced.Add(Other.Value); break; }
		}
	}
	for (const TSharedPtr<FCESceneRun>& Other : Displaced)
	{
		if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s gives way to %s (an actor they share)"), *Other->Record.EditorId, *Run->Record.EditorId);
		EndScene(Other);
	}
	if (!Run->bResuming && Run->Record.StageOnBegin >= 0) SetQuestStage(Run->Record.Quest, Run->Record.StageOnBegin);
	if (!Run->bResuming) RunSceneFragment(*Run, 0);
	// Begin fragments may stop it again.
	if (Run->bEnded) return;
	EnterPhase(Run, Run->StartPhase);
}

void UCEScriptSubsystem::StopScene(const FFormKey& Scene)
{
	const TSharedPtr<FCESceneRun> Run = SceneRuns.FindRef(Scene);
	if (!Run || Run->bEnded) return;
	EndScene(Run);
}

void UCEScriptSubsystem::EndScene(const TSharedPtr<FCESceneRun>& Run)
{
	if (Run->bEnded) return;
	Run->bEnded = true;
	// Packages the scene gave its actors are theirs no longer.
	for (int32 i = 0; i < Run->Record.Actions.Num(); ++i)
	{
		const FSceneRecord::FAction& A = Run->Record.Actions[i];
		if (A.Type == FSceneRecord::EAction::Package && Run->Actions[i].bStarted && SetScenePackages)
		{
			SetScenePackages(SceneActor(*Run, A.Alias), {});
		}
	}
	SceneRuns.Remove(Run->Scene);
	State->ScenesPlaying.Remove(Run->Scene);
	// One that never began has nothing to end.
	if (Run->bWaiting) return;
	if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s ends"), *Run->Record.EditorId);
	RunSceneFragment(*Run, 1);
	if (Run->Record.StageOnEnd >= 0) SetQuestStage(Run->Record.Quest, Run->Record.StageOnEnd);
}

bool UCEScriptSubsystem::IsSceneActionComplete(const FFormKey& Scene, int32 ActionIndex) const
{
	const TSharedPtr<FCESceneRun> Run = SceneRuns.FindRef(Scene);
	if (!Run) return true;
	for (int32 i = 0; i < Run->Record.Actions.Num(); ++i)
	{
		if (int32(Run->Record.Actions[i].Index) == ActionIndex) return Run->Actions[i].bDone;
	}
	return true;
}

void UCEScriptSubsystem::RunSceneFragment(FCESceneRun& Run, int32 Which)
{
	BindForm(Run.Scene);
	for (const FScriptFragment& F : Run.Scripts.Fragments)
	{
		if (F.Stage != Which) continue; // 0 begin, 1 end
		const TSharedPtr<FScriptInstance> I = VM->InstanceAs(GetObject(Run.Scene), FName(*(F.ScriptName.IsEmpty() ? Run.Scripts.FragmentScript.ScriptName : F.ScriptName)));
		if (I) VM->Call(I, FName(*F.Function));
		break;
	}
	VM->SendEvent(GetObject(Run.Scene), Which == 0 ? FName(TEXT("OnBegin")) : FName(TEXT("OnEnd")));
}

void UCEScriptSubsystem::RunPhaseFragment(FCESceneRun& Run, int32 Phase, int32 Which)
{
	BindForm(Run.Scene);
	for (const FScriptFragment& F : Run.Scripts.PhaseFragments)
	{
		if (F.Index != Phase || F.Stage != Which) continue;
		const TSharedPtr<FScriptInstance> I = VM->InstanceAs(GetObject(Run.Scene), FName(*(F.ScriptName.IsEmpty() ? Run.Scripts.FragmentScript.ScriptName : F.ScriptName)));
		if (I) VM->Call(I, FName(*F.Function));
	}
	VM->SendEvent(GetObject(Run.Scene), Which == 0 ? FName(TEXT("OnPhaseBegin")) : FName(TEXT("OnPhaseEnd")), { FScriptValue::MakeInt(Phase) });
}

void UCEScriptSubsystem::EnterPhase(const TSharedPtr<FCESceneRun>& Run, int32 Phase)
{
	const FSceneRecord& S = Run->Record;
	// Phases whose start conditions don't hold are passed over.
	while (Phase < S.Phases.Num() && !ScriptConditions(S.Phases[Phase].StartConditions, PlayerReference(), S.Quest, true))
	{
		if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s: phase %d skipped (start conditions)"), *S.EditorId, Phase);
		++Phase;
	}
	if (Phase >= S.Phases.Num())
	{
		EndScene(Run);
		return;
	}
	Run->Phase = Phase;
	Run->PhaseStartedAt = Clock;
	const FSceneRecord::FPhase& P = S.Phases[Phase];
	const bool bResumed = Run->bResuming;
	Run->bResuming = false;
	if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s: phase %d %s%s"), *S.EditorId, Phase, *P.Name, bResumed ? TEXT(" (resumed)") : TEXT(""));
	if (!bResumed && P.StageOnStart >= 0) SetQuestStage(S.Quest, P.StageOnStart);
	if (!bResumed) RunPhaseFragment(*Run, Phase, 0);
	if (Run->bEnded || Run->Phase != Phase) return;
	for (int32 i = 0; i < S.Actions.Num(); ++i)
	{
		const FSceneRecord::FAction& A = S.Actions[i];
		// (Resumed: actions begun in an earlier phase that last into this one start again too.)
		const bool bStartsHere = int32(A.StartPhase) == Phase || (bResumed && int32(A.StartPhase) < Phase && int32(A.EndPhase) >= Phase);
		if (bStartsHere && !(A.Flags & FSceneRecord::FAction::RunOnEndOfPhase)) StartAction(Run, i);
		if (Run->bEnded || Run->Phase != Phase) return;
	}
}

void UCEScriptSubsystem::StartAction(const TSharedPtr<FCESceneRun>& Run, int32 Index)
{
	using EAction = FSceneRecord::EAction;
	const FSceneRecord::FAction& A = Run->Record.Actions[Index];
	FCESceneRun::FActionState& St = Run->Actions[Index];
	St = FCESceneRun::FActionState();
	St.bStarted = true;
	const FFormKey Actor = SceneActor(*Run, A.Alias);
	const TWeakPtr<FCESceneRun> Weak = Run;
	auto Done = [this, Weak, Index]()
	{
		const TSharedPtr<FCESceneRun> R = Weak.Pin();
		if (!R || R->bEnded) return;
		R->Actions[Index].bBusy = false;
		R->Actions[Index].bDone = true;
	};
	if (SceneLog())
	{
		static const TCHAR* Types[] = { TEXT("dialogue"), TEXT("package"), TEXT("timer"), TEXT("player dialogue"), TEXT("start scene"), TEXT("npc response"), TEXT("radio") };
		UE_LOG(LogCEWorld, Log, TEXT("Scene %s: action %u %s (%s)"), *Run->Record.EditorId, A.Index, uint16(A.Type) < 7 ? Types[uint16(A.Type)] : TEXT("?"),
			Actor.IsNull() ? TEXT("no actor") : *Actor.ToString());
	}
	switch (A.Type)
	{
	case EAction::Dialogue:
	case EAction::Radio:
	{
		const bool bLoop = (A.Flags & FSceneRecord::FAction::Looping) != 0;
		if (bLoop) St.bDone = true; // looping lines don't hold the phase up
		if ((A.Topic.IsNull() && (A.Type != EAction::Radio || A.Sound.IsNull())) || Actor.IsNull())
		{
			St.bDone = true;
			break;
		}
		St.bBusy = true;
		// A radio action with a sound of its own and no topic: a song, on air for its length.
		if (A.Type == EAction::Radio && A.Topic.IsNull() && !A.Sound.IsNull())
		{
			BroadcastSound(Actor, A.Sound, Run->Record.Quest, Done);
			break;
		}
		// Radio lines are for whoever has the station on: timed, not heard here.
		SayTopic(Actor, A.Topic, Run->Record.Quest, A.Type == EAction::Radio, [this, Weak, Index, bLoop, Done]()
		{
			Done();
			const TSharedPtr<FCESceneRun> R = Weak.Pin();
			if (R && bLoop) R->Actions[Index].NextLoopAt = Clock + FMath::FRandRange(FMath::Max(0.5f, R->Record.Actions[Index].LoopMin), FMath::Max(1.f, R->Record.Actions[Index].LoopMax));
		});
		break;
	}
	case EAction::Package:
		if (SetScenePackages && !Actor.IsNull()) SetScenePackages(Actor, A.Packages);
		// Done once its actor has got where the package sends them (the Vault-Tec rep walking over to ring the
		// doorbell); a package that keeps them where they are (wait, sandbox, sit) is done at once. Four minutes at most.
		if (IsActorTravelling && !Actor.IsNull())
		{
			St.ArrivalCheckFrom = Clock + 0.5;
			St.DoneAt = Clock + 240.0;
		}
		else St.bDone = true;
		break;
	case EAction::Timer:
		// A minimum of 0 means no random range: the timer runs its full length (the mirror scene's 3 s timer must outlast the opening's 0.1 s wait).
		St.DoneAt = Clock + (A.TimerMin > 0.f ? FMath::FRandRange(FMath::Min(A.TimerMin, A.TimerMax), FMath::Max(A.TimerMin, A.TimerMax)) : A.TimerMax);
		break;
	case EAction::PlayerDialogue:
	{
		if (IsXdiScene(Run->Record))
		{
			StartXdiChoices(Run, Index, Actor, Done);
			break;
		}
		// The player's choices: each topic's first response that holds, its prompt shown.
		TArray<FString> Prompts;
		TArray<FFormKey> Infos;
		Prompts.SetNum(4);
		Infos.SetNum(4);
		bool bAny = false;
		for (int32 c = 0; c < 4; ++c)
		{
			Infos[c] = PickInfo(A.PlayerTopics[c], PlayerReference(), Run->Record.Quest);
			if (Infos[c].IsNull()) continue;
			Prompts[c] = InfoPrompt(Infos[c]);
			if (Prompts[c].IsEmpty()) Prompts[c] = TEXT("...");
			bAny = true;
		}
		if (!bAny)
		{
			St.bDone = true;
			break;
		}
		St.bBusy = true;
		auto Chosen = [this, Weak, Index, Infos, Actor, Done](int32 Choice)
		{
			const TSharedPtr<FCESceneRun> R = Weak.Pin();
			if (!R || R->bEnded) return;
			if (!Infos.IsValidIndex(Choice) || Infos[Choice].IsNull()) Choice = Infos.IndexOfByPredicate([](const FFormKey& K) { return !K.IsNull(); });
			R->LastChoice = Choice;
			R->LastChoiceRow = R->LastChoiceRowEnd = -1;
			const FSceneRecord::FAction& Act = R->Record.Actions[Index];
			if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s: player chose %d"), *R->Record.EditorId, Choice);
			const FFormKey Answer = Act.NpcTopics[Choice];
			const FFormKey Quest = R->Record.Quest;
			SayInfo(PlayerReference(), Infos[Choice], Quest, false, [this, Answer, Actor, Quest, Done]()
			{
				if (Answer.IsNull() || Actor.IsNull()) Done();
				else SayTopic(Actor, Answer, Quest, false, Done);
			});
		};
		if (!ShowDialogueChoices || !ShowDialogueChoices(Prompts, {}, Chosen)) Chosen(0);
		break;
	}
	case EAction::NpcResponseDialogue:
	{
		const FFormKey Topic = A.PlayerTopics[FMath::Clamp(Run->LastChoice, 0, 3)];
		if (Topic.IsNull() || Actor.IsNull())
		{
			St.bDone = true;
			break;
		}
		St.bBusy = true;
		// XDI: the answer on the chosen line's row.
		if (Run->LastChoiceRow >= 0)
		{
			const FFormKey Answer = PickRowInfo(Topic, Run->LastChoiceRow, Run->LastChoiceRowEnd, Actor, Run->Record.Quest);
			if (Answer.IsNull()) Done();
			else SayInfo(Actor, Answer, Run->Record.Quest, false, Done);
			break;
		}
		SayTopic(Actor, Topic, Run->Record.Quest, false, Done);
		break;
	}
	case EAction::StartScene:
		for (const FSceneRecord::FStartScene& Other : A.StartScenes) StartScene(Other.Scene, Other.Phase);
		St.bDone = true;
		break;
	default:
		St.bDone = true;
		break;
	}
}

void UCEScriptSubsystem::TickScenes()
{
	// A video holds the game (the intro plays before the mirror scene's first line). Ten minutes at most, in case the player never says it ended.
	if (IsMoviePlaying() && FPlatformTime::Seconds() - MovieStartedAt > 600.0) OnMovieFinished();
	if (SceneRuns.IsEmpty() || IsMoviePlaying()) return;
	TArray<TSharedPtr<FCESceneRun>> Runs;
	SceneRuns.GenerateValueArray(Runs);
	for (const TSharedPtr<FCESceneRun>& Run : Runs)
	{
		if (Run->bEnded) continue;
		if (Run->bWaiting)
		{
			if (Clock < Run->NextReadyCheck) continue;
			Run->NextReadyCheck = Clock + 1.0;
			FString Missing;
			if (SceneActorsReady(*Run, &Missing)) BeginScene(Run);
			else if (SceneLog() && Missing != Run->WaitingFor) UE_LOG(LogCEWorld, Log, TEXT("Scene %s waits for its actors (%s)"), *Run->Record.EditorId, *Missing);
			Run->WaitingFor = Missing;
			continue;
		}
		if (Run->Phase < 0) continue;
		const FSceneRecord& S = Run->Record;
		const int32 Phase = Run->Phase;
		bool bComplete = true;
		for (int32 i = 0; i < S.Actions.Num(); ++i)
		{
			const FSceneRecord::FAction& A = S.Actions[i];
			FCESceneRun::FActionState& St = Run->Actions[i];
			if (!St.bStarted) continue;
			if (St.ArrivalCheckFrom >= 0.0 && !St.bDone && Clock >= St.ArrivalCheckFrom)
			{
				const FFormKey Actor = SceneActor(*Run, A.Alias);
				if (Actor.IsNull() || !IsActorTravelling || !IsActorTravelling(Actor)) St.bDone = true;
			}
			if (St.DoneAt >= 0.0 && Clock >= St.DoneAt && !St.bDone)
			{
				St.bDone = true;
				if (A.TimerStage >= 0) SetQuestStage(S.Quest, A.TimerStage);
			}
			// Looping lines again while their phases last.
			if (St.NextLoopAt >= 0.0 && Clock >= St.NextLoopAt && !St.bBusy && int32(A.EndPhase) >= Phase)
			{
				St.NextLoopAt = -1.0;
				St.bBusy = true;
				const TWeakPtr<FCESceneRun> Weak = Run;
				const FFormKey Actor = SceneActor(*Run, A.Alias);
				if (Actor.IsNull()) St.bBusy = false;
				else SayTopic(Actor, A.Topic, S.Quest, A.Type == FSceneRecord::EAction::Radio, [this, Weak, i]()
				{
					const TSharedPtr<FCESceneRun> R = Weak.Pin();
					if (!R || R->bEnded) return;
					R->Actions[i].bBusy = false;
					const FSceneRecord::FAction& Act = R->Record.Actions[i];
					R->Actions[i].NextLoopAt = Clock + FMath::FRandRange(FMath::Max(0.5f, Act.LoopMin), FMath::Max(1.f, Act.LoopMax));
				});
			}
			if (int32(A.EndPhase) == Phase && !St.bDone && !(A.Flags & FSceneRecord::FAction::IgnoreForCompletion)) bComplete = false;
		}
		if (!bComplete) continue;
		const FSceneRecord::FPhase& P = S.Phases[Phase];
		if (P.CompletionConditions.Num() && !ScriptConditions(P.CompletionConditions, PlayerReference(), S.Quest, true)) continue;
		// The phase is done: actions that run at its end, then the actions it ends, its fragment and stage.
		for (int32 i = 0; i < S.Actions.Num(); ++i)
		{
			const FSceneRecord::FAction& A = S.Actions[i];
			if (int32(A.StartPhase) == Phase && (A.Flags & FSceneRecord::FAction::RunOnEndOfPhase)) StartAction(Run, i);
		}
		for (int32 i = 0; i < S.Actions.Num(); ++i)
		{
			const FSceneRecord::FAction& A = S.Actions[i];
			if (int32(A.EndPhase) == Phase && A.Type == FSceneRecord::EAction::Package && SetScenePackages) SetScenePackages(SceneActor(*Run, A.Alias), {});
			if (int32(A.EndPhase) == Phase) Run->Actions[i].NextLoopAt = -1.0;
		}
		RunPhaseFragment(*Run, Phase, 1);
		if (P.StageOnCompletion >= 0) SetQuestStage(S.Quest, P.StageOnCompletion);
		if (Run->bEnded || Run->Phase != Phase) continue;
		const int32 Next = Run->JumpToPhase >= 0 ? Run->JumpToPhase : Phase + 1;
		Run->JumpToPhase = -1;
		EnterPhase(Run, Next);
	}
}

bool UCEScriptSubsystem::InfoHolds(const FFormKey& Info, const FFormKey& Speaker, const FFormKey& Quest, bool bUnknownHolds, const FFormKey& Target)
{
	TGuardValue<FFormKey> TargetGuard(ConditionTarget, Target.IsNull() ? ConditionTarget : Target);
	const FDialogueInfo* I = DialogueInfo(Info);
	if (!I || I->Responses.IsEmpty() && I->Shared.IsNull() && I->Prompt.IsEmpty()) return false;
	// Said once already, or too lately to say again.
	if (const double* Said = State ? State->InfosSaid.Find(Info) : nullptr)
	{
		if ((I->Flags & FDialogueInfo::SayOnce) || (I->ResetHours > 0.f && VM && VM->GetGameHours() < *Said + I->ResetHours)) return false;
	}
	if (!ScriptConditions(I->Conditions, Speaker, Quest, bUnknownHolds)) return false;
	// In an info group (GNAM): the group's conditions hold for all of it.
	if (const FDialogueInfo* Group = I->Group.IsNull() ? nullptr : DialogueInfo(I->Group); Group && !ScriptConditions(Group->Conditions, Speaker, Quest, bUnknownHolds)) return false;
	return true;
}

bool UCEScriptSubsystem::IsXdiScene(const FSceneRecord& Scene) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	return Data && Data->HasF4sePlugin(TEXT("XDI.dll")) && Scene.Keywords.Contains(FFormKey(FName(TEXT("XDI.esm")), 0x800));
}

FFormKey UCEScriptSubsystem::PickRowInfo(const FFormKey& Topic, int32 Row, int32 RowEnd, const FFormKey& Speaker, const FFormKey& Quest)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Topic.IsNull() || Row < 0) return FFormKey();
	const TConstArrayView<FFormKey> Rows = Data->GetDatabase().GetTopicInfos(Topic);
	// The first that holds from the line's row up to the next line's (a speech check's success, then its failure).
	const int32 End = RowEnd > Row ? FMath::Min(RowEnd, Rows.Num()) : Rows.Num();
	for (int32 r = Row; r < End; ++r) if (InfoHolds(Rows[r], Speaker, Quest, true, PlayerReference())) return Rows[r];
	return FFormKey();
}

void UCEScriptSubsystem::StartXdiChoices(const TSharedPtr<FCESceneRun>& Run, int32 Index, const FFormKey& Actor, TFunction<void()> Done)
{
	// Extended Dialogue Interface: every line of every category's player topic that holds is a choice, in their
	// order; a blank line only keeps rows lined up with the NPC's answers (row for row in the matching topic).
	const TSharedPtr<const FCEGameData> Data = GameData();
	const FSceneRecord::FAction& A = Run->Record.Actions[Index];
	struct FOption { int32 Category = 0, Row = 0, RowEnd = -1; FFormKey Info; };
	TArray<FOption> Options;
	TArray<FString> Prompts;
	TArray<uint8> Flags;
	for (int32 c = 0; c < 4 && Data; ++c)
	{
		const TConstArrayView<FFormKey> Rows = Data->GetDatabase().GetTopicInfos(A.PlayerTopics[c]);
		auto IsBlank = [this](const FFormKey& Info)
		{
			const FDialogueInfo* I = DialogueInfo(Info);
			return !I || (I->Prompt.IsEmpty() && I->Responses.IsEmpty() && I->Shared.IsNull());
		};
		for (int32 r = 0; r < Rows.Num(); ++r)
		{
			if (IsBlank(Rows[r]) || !InfoHolds(Rows[r], PlayerReference(), Run->Record.Quest, true)) continue;
			FOption O;
			O.Category = c;
			O.Row = r;
			for (int32 n = r + 1; n < Rows.Num() && O.RowEnd < 0; ++n) if (!IsBlank(Rows[n])) O.RowEnd = n;
			O.Info = Rows[r];
			FString Prompt = InfoPrompt(O.Info);
			if (Prompt.IsEmpty()) Prompt = TEXT("...");
			// Flags: said before; its answer leads back into this scene (a question to come back from); the category.
			uint8 F = 0x4 | uint8(c << 4);
			if (State && State->InfosSaid.Contains(O.Info)) F |= 0x1;
			const FFormKey Answer = PickRowInfo(A.NpcTopics[c], r, O.RowEnd, Actor, Run->Record.Quest);
			for (const FFormKey& Linked : { O.Info, Answer })
			{
				const FDialogueInfo* L = Linked.IsNull() ? nullptr : DialogueInfo(Linked);
				if (L && L->StartScene == Run->Scene && ScenePhaseIndex(Run->Record, L->StartScenePhase) <= Run->Phase) F |= 0x2;
			}
			Options.Add(O);
			Prompts.Add(MoveTemp(Prompt));
			Flags.Add(F);
		}
	}
	FCESceneRun::FActionState& St = Run->Actions[Index];
	if (Options.IsEmpty())
	{
		St.bDone = true;
		return;
	}
	if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s: XDI, %d choices"), *Run->Record.EditorId, Options.Num());
	St.bBusy = true;
	const TWeakPtr<FCESceneRun> Weak = Run;
	auto Chosen = [this, Weak, Index, Options, Actor, Done](int32 Choice)
	{
		const TSharedPtr<FCESceneRun> R = Weak.Pin();
		if (!R || R->bEnded) return;
		const FOption O = Options[FMath::Clamp(Choice, 0, Options.Num() - 1)];
		R->LastChoice = O.Category;
		R->LastChoiceRow = O.Row;
		R->LastChoiceRowEnd = O.RowEnd;
		const FFormKey Quest = R->Record.Quest;
		const FFormKey Answer = PickRowInfo(R->Record.Actions[Index].NpcTopics[O.Category], O.Row, O.RowEnd, Actor, Quest);
		if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s: player chose %s (category %d, row %d), answered by %s"), *R->Record.EditorId, *O.Info.ToString(), O.Category, O.Row, *Answer.ToString());
		SayInfo(PlayerReference(), O.Info, Quest, false, [this, Answer, Actor, Quest, Done]()
		{
			if (Answer.IsNull() || Actor.IsNull()) Done();
			else SayInfo(Actor, Answer, Quest, false, Done);
		});
	};
	if (!ShowDialogueChoices || !ShowDialogueChoices(Prompts, Flags, Chosen)) Chosen(0);
}

void UCEScriptSubsystem::FollowSceneLink(const FFormKey& Scene, const FString& PhaseName)
{
	// Into a scene running (a branch of the conversation): it goes on to that phase once the one it's in is done.
	if (const TSharedPtr<FCESceneRun>* Running = SceneRuns.Find(Scene); Running && !(*Running)->bEnded && !(*Running)->bWaiting)
	{
		(*Running)->JumpToPhase = ScenePhaseIndex((*Running)->Record, PhaseName);
		if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Scene %s: on to phase %d (%s)"), *(*Running)->Record.EditorId, (*Running)->JumpToPhase, *PhaseName);
		return;
	}
	int32 Phase = 0;
	FRecordData R;
	FSceneRecord Record;
	if (!PhaseName.IsEmpty() && ReadRecord(Scene, R) && CEData::DecodeScene(R, Record)) Phase = ScenePhaseIndex(Record, PhaseName);
	StartScene(Scene, Phase);
}

int32 UCEScriptSubsystem::ScenePhaseIndex(const FSceneRecord& Scene, const FString& Name)
{
	if (Name.IsEmpty()) return 0;
	const int32 Found = Scene.Phases.IndexOfByPredicate([&Name](const FSceneRecord::FPhase& P) { return P.Name.Equals(Name, ESearchCase::IgnoreCase); });
	return Found == INDEX_NONE ? 0 : Found;
}

FFormKey UCEScriptSubsystem::PickInfo(const FFormKey& Topic, const FFormKey& Speaker, const FFormKey& Quest, bool bUnknownHolds,
	const FFormKey& Target)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Topic.IsNull()) return FFormKey();
	TGuardValue<FFormKey> TargetGuard(ConditionTarget, Target);
	// The topic's quest's dialogue conditions hold for every line of it (a companion's quest: only they say its lines).
	FRecordData TopicRecord;
	const FFormKey TopicQuest = ReadRecord(Topic, TopicRecord) ? TopicRecord.GetFormKey(CEData::MakeTag("QNAM")) : FFormKey();
	if (const FQuestRecord* Q = TopicQuest.IsNull() ? nullptr : QuestRecord(TopicQuest); Q && Q->Conditions.Num()
		&& !ScriptConditions(Q->Conditions, Speaker, TopicQuest, bUnknownHolds))
	{
		return FFormKey();
	}
	TArray<FFormKey> Holding;
	bool bRandom = false;
	for (const FFormKey& Info : Data->GetDatabase().GetTopicInfos(Topic))
	{
		if (!InfoHolds(Info, Speaker, Quest, bUnknownHolds)) continue;
		const FDialogueInfo* I = DialogueInfo(Info);
		if (I->Flags & FDialogueInfo::Random)
		{
			bRandom = true;
			Holding.Add(Info);
			if (I->Flags & FDialogueInfo::RandomEnd) break;
			continue;
		}
		if (bRandom) break;
		return Info;
	}
	return Holding.Num() ? Holding[FMath::RandRange(0, Holding.Num() - 1)] : FFormKey();
}

const FDialogueInfo* UCEScriptSubsystem::DialogueInfo(const FFormKey& Info)
{
	if (const TSharedPtr<FDialogueInfo>* Found = DialogueInfos.Find(Info)) return Found->Get();
	TSharedPtr<FDialogueInfo>& Slot = DialogueInfos.Add(Info);
	FRecordData R;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !ReadRecord(Info, R)) return nullptr;
	const FLoadOrder::FEntry* Plugin = Data->GetLoadOrder().Find(R.Plugin);
	Slot = MakeShared<FDialogueInfo>();
	if (!CEData::DecodeDialogueInfo(R, Plugin && Plugin->Header.IsLocalized(), *Slot))
	{
		Slot.Reset();
		return nullptr;
	}
	DialogueInfoPlugins.Add(Info, R.Plugin);
	return Slot.Get();
}

FString UCEScriptSubsystem::InfoText(const FFormKey& Info, const FRecordText& Text) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return Text.Inline;
	const FName* Plugin = DialogueInfoPlugins.Find(Info);
	return Text.Id ? Data->GetLocalizedString(Plugin ? *Plugin : Info.Plugin, Text.Id) : Text.Inline;
}

FString UCEScriptSubsystem::InfoPrompt(const FFormKey& Info)
{
	const FDialogueInfo* I = DialogueInfo(Info);
	if (!I) return FString();
	// Extended Dialogue Interface (XDI.dll) shows the whole line the player will say, not the prompt.
	const TSharedPtr<const FCEGameData> Data = GameData();
	const bool bFullText = Data && Data->HasF4sePlugin(TEXT("XDI.dll"));
	if (!I->Prompt.IsEmpty() && !bFullText) return InfoText(Info, I->Prompt);
	// No prompt (or XDI): the line itself.
	const FFormKey Source = I->Shared.IsNull() ? Info : I->Shared;
	const FDialogueInfo* Lines = DialogueInfo(Source);
	if (!Lines || Lines->Responses.IsEmpty()) return I->Prompt.IsEmpty() ? FString() : InfoText(Info, I->Prompt);
	if (!bFullText) return InfoText(Source, Lines->Responses[0].Text);
	FString Full;
	for (const auto& R : Lines->Responses)
	{
		const FString Line = InfoText(Source, R.Text).TrimStartAndEnd();
		if (Line.IsEmpty()) continue;
		if (!Full.IsEmpty()) Full += TEXT(" ");
		Full += Line;
	}
	return Full.IsEmpty() && !I->Prompt.IsEmpty() ? InfoText(Info, I->Prompt) : Full;
}

FFormKey UCEScriptSubsystem::VoiceTypeFormOf(const FFormKey& Speaker)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Speaker.IsNull()) return FFormKey();
	// A script's override (SetOverrideVoiceType), else what it came out as (worked out once while it's in the world).
	if (State)
	{
		if (const TMap<FFormKey, FFormKey>* Overrides = State->RefForms.Find(TEXT("VoiceType")))
		{
			if (const FFormKey* Voice = Overrides->Find(Speaker)) return *Voice;
		}
		if (const FFormKey* Known = State->VoiceTypes.Find(Speaker)) return *Known;
	}
	FFormKey Base = ActorBaseOf ? ActorBaseOf(Speaker) : FFormKey();
	const bool bInWorld = !Base.IsNull();
	FRecordData R;
	if (Base.IsNull() && ReadRecord(Speaker, R)) Base = R.GetFormKey(CEData::MakeTag("NAME"));
	// (A base itself asked about: its own.)
	if (Base.IsNull()) Base = Speaker;
	// A levelled list or a template's traits: the actor it came out as (as its body was made).
	const FFormKey Npc = CEWorld::ResolveNpc(*Data, Base, FNpcInfo::UseTraits, GetTypeHash(Speaker));
	FRecordData NpcRecord;
	if (!ReadRecord(Npc.IsNull() ? Base : Npc, NpcRecord)) return FFormKey();
	FFormKey VoiceType = NpcRecord.GetFormKey(CEData::MakeTag("VTCK"));
	// Furniture, activators and talking activators (the radio, the TV) carry theirs too.
	if (VoiceType.IsNull()) VoiceType = NpcRecord.GetFormKey(CEData::MakeTag("VNAM"));
	if (State && bInWorld) State->VoiceTypes.Add(Speaker, VoiceType);
	return VoiceType;
}

FString UCEScriptSubsystem::VoiceTypeOf(const FFormKey& Speaker)
{
	if (Speaker == PlayerReference())
	{
		FCEAppearance Look;
		const bool bFemale = ReadAppearance && ReadAppearance(Speaker, Look) && Look.bFemale;
		return bFemale ? TEXT("PlayerVoiceFemale01") : TEXT("PlayerVoiceMale01");
	}
	const FFormKey VoiceType = VoiceTypeFormOf(Speaker);
	FRecordData Voice;
	return !VoiceType.IsNull() && ReadRecord(VoiceType, Voice) ? Voice.GetString(CEData::MakeTag("EDID")) : FString();
}

namespace SceneRunnerDetail
{
	/** A sound descriptor's file as shipped: descriptors name .wav, the game ships most as .xwm. */
	FString FindSoundFile(const TSharedPtr<const FCEGameData>& Data, const FString& File)
	{
		if (!Data) return FString();
		const FString Path = CEData::SoundFilePath(File);
		if (Data->GetVfs().Exists(Path)) return Path;
		for (const TCHAR* Ext : { TEXT(".xwm"), TEXT(".wav"), TEXT(".fuz") })
		{
			const FString Other = FPaths::ChangeExtension(Path, Ext);
			if (Data->GetVfs().Exists(Other)) return Other;
		}
		return FString();
	}
}

float UCEScriptSubsystem::VoiceSeconds(const FString& Path, const FString& Text) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	TArray64<uint8> Bytes;
	FString Error;
	FAudioFile File;
	if (Data && Data->GetVfs().ReadFile(Path, Bytes, Error) && CEData::ParseAudioFile(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), File, Error)
		&& File.Channels && File.SampleRate)
	{
		const int64 Pcm = File.ExpectedPcmBytes();
		if (Pcm > 0) return float(double(Pcm) / (double(File.Channels) * 2.0 * File.SampleRate));
	}
	// No voice: long enough to read.
	return FMath::Clamp(1.2f + Text.Len() * 0.06f, 1.5f, 12.f);
}

void UCEScriptSubsystem::SayTopic(const FFormKey& Speaker, const FFormKey& Topic, const FFormKey& Quest, bool bSilent, TFunction<void()> OnDone)
{
	const FFormKey Info = PickInfo(Topic, Speaker, Quest);
	if (Info.IsNull())
	{
		if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s has nothing to say for %s"), *Speaker.ToString(), *Topic.ToString());
		if (OnDone) OnDone();
		return;
	}
	SayInfo(Speaker, Info, Quest, bSilent, MoveTemp(OnDone));
}

FString UCEScriptSubsystem::FindVoiceFileAnyType(const FFormKey& Info, int32 Response)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Info.IsNull()) return FString();
	TMap<FString, FString>* Files = VoiceFilesByName.Find(Info.Plugin);
	if (!Files)
	{
		const double Start = FPlatformTime::Seconds();
		Files = &VoiceFilesByName.Add(Info.Plugin);
		const FString Prefix = FString::Printf(TEXT("sound/voice/%s/"), *Info.Plugin.ToString().ToLower());
		for (const FString& Path : Data->GetVfs().FindPaths(Prefix, TEXT(".fuz")))
		{
			// The first voice type (sorted) wins; any will do for a line nobody in particular says.
			Files->FindOrAdd(FPaths::GetCleanFilename(Path), Path);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %d voice files indexed for %s (%.0f ms)"), Files->Num(), *Info.Plugin.ToString(), (FPlatformTime::Seconds() - Start) * 1000.0);
	}
	const FString* Found = Files->Find(FString::Printf(TEXT("%08x_%d.fuz"), Info.LocalId & 0x00FFFFFFu, Response));
	return Found ? *Found : FString();
}

bool UCEScriptSubsystem::Greet(const FFormKey& Speaker, TFunction<void()> OnDone)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Speaker.IsNull()) return false;
	if (!bGreetingsIndexed)
	{
		bGreetingsIndexed = true;
		const double Start = FPlatformTime::Seconds();
		struct FGreeting { FFormKey Topic, Quest; float Priority = 50.f; int32 QuestPriority = 0; };
		TArray<FGreeting> Found;
		const uint32 GREE = CEData::MakeTag("GREE");
		const uint32 DIAL = CEData::MakeTag("DIAL");
		for (const FFormKey& Topic : Data->GetDatabase().GetFormsOfType(DIAL))
		{
			if (Data->GetDatabase().GetTopicInfos(Topic).IsEmpty()) continue;
			FRecordData R;
			uint32 Subtype = 0;
			if (!ReadRecord(Topic, R) || !R.Read(CEData::MakeTag("SNAM"), 0, Subtype) || Subtype != GREE) continue;
			FGreeting& G = Found.AddDefaulted_GetRef();
			G.Topic = Topic;
			G.Quest = R.GetFormKey(CEData::MakeTag("QNAM"));
			R.Read(CEData::MakeTag("PNAM"), 0, G.Priority);
			if (const FQuestRecord* Q = G.Quest.IsNull() ? nullptr : QuestRecord(G.Quest)) G.QuestPriority = Q->Priority;
		}
		// The game goes by its quests' priority first (a story quest's greeting over a generic one), then the topic's.
		Found.StableSort([](const FGreeting& A, const FGreeting& B) { return A.QuestPriority != B.QuestPriority ? A.QuestPriority > B.QuestPriority : A.Priority > B.Priority; });
		for (const FGreeting& G : Found) GreetingTopics.Emplace(G.Topic, G.Quest);
		UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %d greeting topics (%.0f ms)"), GreetingTopics.Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
	}
	const FCEQuests* Quests = GetQuests();
	const FFormKey Player = PlayerReference();
	// A greeting the player says (the game's player greetings: "Codsworth?" before the coffee): its line names the
	// player as who says it, and the one spoken to as its target.
	auto SaidByPlayer = [this](const FFormKey& Info)
	{
		const FDialogueInfo* I = DialogueInfo(Info);
		if (!I) return false;
		for (const FCondition& C : I->Conditions)
		{
			if (C.Function == 72 && C.RunOn == 0 && !C.IsOr() && C.Compare == FCondition::ECompare::Equal && C.Value == 1.f && C.Param1Form.LocalId == 0x7 && C.Param1Form.Plugin == FName(TEXT("Fallout4.esm"))) return true;
		}
		return false;
	};
	for (const TPair<FFormKey, FFormKey>& G : GreetingTopics)
	{
		if (!G.Value.IsNull() && Quests && !Quests->IsRunning(G.Value)) continue;
		FFormKey Says = Speaker;
		FFormKey Info = PickInfo(G.Key, Speaker, G.Value, false, Player);
		if (Info.IsNull() && Speaker != Player)
		{
			const FFormKey Mine = PickInfo(G.Key, Player, G.Value, false, Speaker);
			if (!Mine.IsNull() && SaidByPlayer(Mine)) { Info = Mine; Says = Player; }
		}
		if (Info.IsNull()) continue;
		UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s greets with %s (topic %s%s)"), *Speaker.ToString(), *Info.ToString(), *G.Key.ToString(),
			Says == Player ? TEXT(", said by the player") : TEXT(""));
		// Talking with the player while it's said (a scene it starts takes over from there).
		++Greeting.FindOrAdd(Speaker);
		if (State && Speaker != Player) State->RefFlags.FindOrAdd(TEXT("TalkedToPC")).Add(Speaker); // GetTalkedToPC
		SayInfo(Says, Info, G.Value, false, [this, Speaker, Player, Quest = G.Value, bByPlayer = Says == Player, OnDone = MoveTemp(OnDone)]() mutable
		{
			// The player spoke first ("We need to get in! We're on the list."): the one spoken to answers with their own
			// greeting, as things stand now (the player's line has set its stage: "One male, one female, one infant").
			// (Unless a scene the player's line started already has them talking: "Codsworth?".)
			if (bByPlayer && !IsSpeaking(Speaker))
			{
				for (const TPair<FFormKey, FFormKey>& Next : GreetingTopics)
				{
					if (Next.Value != Quest) continue; // the same story's
					const FFormKey Reply = PickInfo(Next.Key, Speaker, Next.Value, false, Player);
					if (Reply.IsNull()) continue;
					UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s answers the player with %s (topic %s)"), *Speaker.ToString(), *Reply.ToString(), *Next.Key.ToString());
					SayInfo(Speaker, Reply, Next.Value, false, [this, Speaker, OnDone = MoveTemp(OnDone)]()
					{
						if (int32* Count = Greeting.Find(Speaker); Count && --*Count <= 0) Greeting.Remove(Speaker);
						if (OnDone) OnDone();
					});
					return;
				}
				// Or their hello (MQ101's list checker: "One male, one female, one infant", which opens the gate, stage 470).
				if (SayBark(Speaker, CEData::MakeTag("HELO"), Player))
				{
					UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s answers the player's greeting with a hello"), *Speaker.ToString());
				}
				else
				{
					UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s has no answer to the player's greeting"), *Speaker.ToString());
				}
			}
			if (int32* Count = Greeting.Find(Speaker); Count && --*Count <= 0) Greeting.Remove(Speaker);
			if (OnDone) OnDone();
		});
		return true;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s has no greeting"), *Speaker.ToString());
	return false;
}

bool UCEScriptSubsystem::IsSpeaking(const FFormKey& Speaker) const
{
	for (const TPair<int32, FActiveLine>& L : ActiveLines)
	{
		if (L.Value.Speaker == Speaker && L.Value.Remaining > 0.f) return true;
	}
	return false;
}

bool UCEScriptSubsystem::SayBark(const FFormKey& Speaker, uint32 Subtype, const FFormKey& Target)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Speaker.IsNull() || IsSpeaking(Speaker)) return false;
	if (!bBarksIndexed)
	{
		bBarksIndexed = true;
		const double Start = FPlatformTime::Seconds();
		struct FBark { FFormKey Topic, Quest; float Priority = 50.f; int32 QuestPriority = 0; };
		TMap<uint32, TArray<FBark>> Found;
		// (Scenes', custom and greeting topics are said otherwise.)
		const uint32 Skip[] = { CEData::MakeTag("SCEN"), CEData::MakeTag("CUST"), CEData::MakeTag("GREE") };
		for (const FFormKey& Topic : Data->GetDatabase().GetFormsOfType(CEData::MakeTag("DIAL")))
		{
			if (Data->GetDatabase().GetTopicInfos(Topic).IsEmpty()) continue;
			FRecordData R;
			uint32 Type = 0;
			if (!ReadRecord(Topic, R) || !R.Read(CEData::MakeTag("SNAM"), 0, Type) || Type == Skip[0] || Type == Skip[1] || Type == Skip[2]) continue;
			FBark& B = Found.FindOrAdd(Type).AddDefaulted_GetRef();
			B.Topic = Topic;
			B.Quest = R.GetFormKey(CEData::MakeTag("QNAM"));
			R.Read(CEData::MakeTag("PNAM"), 0, B.Priority);
			if (const FQuestRecord* Q = B.Quest.IsNull() ? nullptr : QuestRecord(B.Quest)) B.QuestPriority = Q->Priority;
		}
		int32 Count = 0;
		for (TPair<uint32, TArray<FBark>>& Pair : Found)
		{
			Pair.Value.StableSort([](const FBark& A, const FBark& B) { return A.QuestPriority != B.QuestPriority ? A.QuestPriority > B.QuestPriority : A.Priority > B.Priority; });
			TArray<TPair<FFormKey, FFormKey>>& Out = BarkTopics.Add(Pair.Key);
			for (const FBark& B : Pair.Value) Out.Emplace(B.Topic, B.Quest);
			Count += Out.Num();
		}
		UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %d bark topics of %d subtypes (%.0f ms)"), Count, BarkTopics.Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
	}
	const TArray<TPair<FFormKey, FFormKey>>* Topics = BarkTopics.Find(Subtype);
	if (!Topics) return false;
	const FCEQuests* Quests = GetQuests();
	for (const TPair<FFormKey, FFormKey>& T : *Topics)
	{
		if (!T.Value.IsNull() && Quests && !Quests->IsRunning(T.Value)) continue;
		const FFormKey Info = PickInfo(T.Key, Speaker, T.Value, false, Target);
		if (Info.IsNull()) continue;
		const ANSICHAR Name[5] = { ANSICHAR(Subtype & 0xFF), ANSICHAR((Subtype >> 8) & 0xFF), ANSICHAR((Subtype >> 16) & 0xFF), ANSICHAR(Subtype >> 24), 0 };
		UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s says %s %s (topic %s)"), *Speaker.ToString(), ANSI_TO_TCHAR(Name), *Info.ToString(), *T.Key.ToString());
		SayInfo(Speaker, Info, T.Value, false, nullptr);
		return true;
	}
	if (UE_LOG_ACTIVE(LogCEWorld, VeryVerbose))
	{
		int32 Running = 0;
		for (const TPair<FFormKey, FFormKey>& T : *Topics) Running += (T.Value.IsNull() || !Quests || Quests->IsRunning(T.Value)) ? 1 : 0;
		UE_LOG(LogCEWorld, VeryVerbose, TEXT("Dialogue: %s: none of %d topics of that subtype (%d of running quests) holds"), *Speaker.ToString(), Topics->Num(), Running);
		// Which conditions stand in the way (by function: failed, unknown), over the running quests' lines.
		TMap<int32, int32> Failed, Unknown;
		TGuardValue<FFormKey> TargetGuard(ConditionTarget, Target);
		for (const TPair<FFormKey, FFormKey>& T : *Topics)
		{
			if (!T.Value.IsNull() && Quests && !Quests->IsRunning(T.Value)) continue;
			for (const FFormKey& Info : Data->GetDatabase().GetTopicInfos(T.Key))
			{
				const FDialogueInfo* I = DialogueInfo(Info);
				if (!I) continue;
				for (const FCondition& C : I->Conditions)
				{
					const TOptional<float> V = ScriptCondition(C, Speaker, T.Value);
					if (!V.IsSet()) ++Unknown.FindOrAdd(C.Function);
					else if (!C.UsesGlobal() && !C.Test(*V, C.Value)) ++Failed.FindOrAdd(C.Function);
				}
			}
		}
		Failed.ValueSort(TGreater<int32>());
		Unknown.ValueSort(TGreater<int32>());
		FString F, U;
		int32 n = 0;
		for (const TPair<int32, int32>& P : Failed) { if (n++ < 12) F += FString::Printf(TEXT(" %d:%d"), P.Key, P.Value); }
		n = 0;
		for (const TPair<int32, int32>& P : Unknown) { if (n++ < 12) U += FString::Printf(TEXT(" %d:%d"), P.Key, P.Value); }
		UE_LOG(LogCEWorld, VeryVerbose, TEXT("Dialogue: %s: failing functions%s; unknown%s"), *Speaker.ToString(), *F, *U);
	}
	return false;
}

void UCEScriptSubsystem::RollSpeechChallenge(const FFormKey& Info, const FFormKey& Speaker)
{
	const FDialogueInfo* I = DialogueInfo(Info);
	if (!I || I->Challenge == 0) return;
	// Charisma against the difficulty (the game's colours: yellow, orange, red), perks raising the chance.
	static const FFormKey Charisma(FName(TEXT("Fallout4.esm")), 0x2C5);
	const float Cha = GetActorValue(PlayerReference(), Charisma);
	const int32 Level = I->Challenge == 4 ? 0 : ((I->Challenge - 1) % 4) + 1; // 1 easy, 2 medium, 3 hard
	float Chance = 1.f;
	if (Level == 1) Chance = 0.35f + 0.08f * Cha;
	else if (Level == 2) Chance = 0.15f + 0.07f * Cha;
	else if (Level == 3) Chance = 0.02f + 0.06f * Cha;
	if (State)
	{
		const TSet<FFormKey>* Perks = State->Perks.Find(PlayerReference());
		if (Perks) Chance = ApplyPerkEntryPoint(PlayerReference(), *Perks, 95, Chance * 100.f, {}, nullptr, nullptr) / 100.f; // Mod Charisma Challenge Chance
	}
	const bool bPassed = FMath::FRand() < FMath::Clamp(Chance, 0.f, 1.f);
	SpeechChallengeResults.Add(PlayerReference(), bPassed ? 1 : 0);
	if (!Speaker.IsNull()) SpeechChallengeResults.Add(Speaker, bPassed ? 1 : 0);
	UE_LOG(LogCEWorld, Log, TEXT("Dialogue: speech challenge %s (level %d, charisma %.0f, chance %.0f%%): %s"), *I->EditorId, Level, Cha, Chance * 100.f,
		bPassed ? TEXT("passed") : TEXT("failed"));
}

void UCEScriptSubsystem::SayInfo(const FFormKey& Speaker, const FFormKey& Info, const FFormKey& InQuest, bool bSilent, TFunction<void()> OnDone)
{
	const FDialogueInfo* I = DialogueInfo(Info);
	if (!I)
	{
		if (OnDone) OnDone();
		return;
	}
	// The player's line carrying a speech challenge: rolled now, for the answer's conditions.
	if (Speaker == PlayerReference() && I->Challenge) RollSpeechChallenge(Info, FFormKey());
	if (State && VM) State->InfosSaid.Add(Info, VM->GetGameHours());
	const TSharedPtr<const FCEGameData> Data = GameData();
	// The quest owning the topic (for stages), unless the caller knows it.
	FFormKey Quest = InQuest;
	if (Data)
	{
		FRecordData Topic;
		const FFormKey TopicKey = Data->GetDatabase().GetInfoTopic(Info);
		if (!TopicKey.IsNull() && ReadRecord(TopicKey, Topic) && !Topic.GetFormKey(CEData::MakeTag("QNAM")).IsNull()) Quest = Topic.GetFormKey(CEData::MakeTag("QNAM"));
	}
	// Its begin fragment (Fragment_Begin(akSpeakerRef)) and stage.
	FRecordData R;
	FScriptData Scripts;
	const bool bRead = ReadRecord(Info, R);
	const bool bScripts = bRead && CEData::DecodeScripts(R, Scripts);
	const FFormKey OutputModel = bRead ? R.GetFormKey(CEData::MakeTag("ONAM")) : FFormKey();
	auto RunInfoFragment = [this, Info, Speaker, bScripts, Scripts](int32 Which)
	{
		if (!bScripts) return;
		BindForm(Info);
		for (const FScriptFragment& F : Scripts.Fragments)
		{
			if (F.Stage != Which) continue;
			const TSharedPtr<FScriptInstance> Inst = VM->InstanceAs(GetObject(Info), FName(*(F.ScriptName.IsEmpty() ? Scripts.FragmentScript.ScriptName : F.ScriptName)));
			if (Inst) VM->Call(Inst, FName(*F.Function), { FormValue(Speaker, TEXT("ObjectReference")) });
		}
	};
	RunInfoFragment(0);
	if (I->StageOnBegin > 0) SetQuestStage(Quest, I->StageOnBegin);
	// The lines: the shared response's if it uses one (its voice files are under its own id).
	const FFormKey Source = I->Shared.IsNull() ? Info : I->Shared;
	const FDialogueInfo* Lines = DialogueInfo(Source);
	const FString VoiceType = VoiceTypeOf(Speaker);
	struct FLine { FString Path; FString Text; float Seconds; bool bMusic = false; };
	TArray<FLine> Said;
	if (Lines)
	{
		for (const FDialogueInfo::FResponse& Resp : Lines->Responses)
		{
			FLine L;
			L.Text = InfoText(Source, Resp.Text);
			// A response with a sound of its own plays that (radio songs, Magnolia's singing): one of its files.
			FRecordData SoundRecord;
			FSoundDescriptor Sound;
			if (!Resp.Sound.IsNull() && ReadRecord(Resp.Sound, SoundRecord) && CEData::DecodeSoundDescriptor(SoundRecord, Sound) && Sound.Files.Num())
			{
				L.Path = SceneRunnerDetail::FindSoundFile(Data, Sound.Files[FMath::RandRange(0, Sound.Files.Num() - 1)]);
				L.bMusic = !L.Path.IsEmpty();
			}
			if (L.Path.IsEmpty() && !VoiceType.IsEmpty()) L.Path = CEData::VoiceFilePath(Source, VoiceType, Resp.Number);
			if (!L.Path.IsEmpty() && !L.bMusic && (!Data || !Data->GetVfs().Exists(L.Path))) L.Path.Reset();
			// Speakers without a voice type of their own (the vault's PA from an XMarker, radio stations): the line's
			// recording is in whichever voice type's folder holds it.
			if (L.Path.IsEmpty()) L.Path = FindVoiceFileAnyType(Source, Resp.Number);
			L.Seconds = VoiceSeconds(L.Path, L.Text);
			Said.Add(MoveTemp(L));
		}
	}
	const FDialogueInfo Copy = *I;
	auto Finish = [this, Info, Copy, Quest, RunInfoFragment, OnDone]()
	{
		RunInfoFragment(1);
		if (Copy.StageOnEnd > 0) SetQuestStage(Quest, Copy.StageOnEnd);
		if (!Copy.StartScene.IsNull()) FollowSceneLink(Copy.StartScene, Copy.StartScenePhase);
		if (OnDone) OnDone();
	};
	if (Said.IsEmpty())
	{
		Finish();
		return;
	}
	// One line after another; the next once each has been heard.
	TSharedRef<int32> Next = MakeShared<int32>(0);
	TSharedRef<TFunction<void()>> SayNext = MakeShared<TFunction<void()>>();
	TWeakPtr<TFunction<void()>> WeakSayNext = SayNext;
	*SayNext = [this, Said, Next, Speaker, Finish, VoiceType, bSilent, WeakSayNext, OutputModel, Quest, Keep = TSharedPtr<TFunction<void()>>(SayNext)]() mutable
	{
		if (*Next >= Said.Num())
		{
			Finish();
			Keep.Reset();
			return;
		}
		const FLine& L = Said[(*Next)++];
		if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Line: %s (%s) \"%s\" %.1f s%s"), *Speaker.ToString(), *VoiceType, *L.Text, L.Seconds, L.Path.IsEmpty() ? TEXT(", no voice file") : TEXT(""));
		// A radio line (a scene's radio action): on air from its speaker, the transmitter, for radios tuned to it.
		if (bSilent && BroadcastLine)
		{
			FCESpokenLine Line;
			Line.Speaker = Speaker;
			Line.VoicePath = L.Path;
			Line.Subtitle = L.Text;
			Line.Seconds = L.Seconds;
			Line.OutputModel = OutputModel;
			BroadcastLine(Line, Quest, L.bMusic);
		}
		if (SpeakLine && !bSilent)
		{
			FCESpokenLine Line;
			Line.Speaker = Speaker;
			Line.VoicePath = L.Path;
			Line.Subtitle = L.Text;
			Line.Seconds = L.Seconds;
			Line.OutputModel = OutputModel;
			Line.bToPlayer = PlayerConversationActors().Contains(Speaker);
			SpeakLine(Line);
		}
		// Heard out (or skipped: SkipConversationLine runs the next early and drops this).
		const int32 LineId = NextLineId++;
		FActiveLine& Active = ActiveLines.Add(LineId);
		Active.Speaker = Speaker;
		Active.Next = WeakSayNext;
		Active.Remaining = FMath::Max(0.1f, L.Seconds + CVarLineGap.GetValueOnGameThread());
		Active.Frame = GFrameCounter;
	};
	(*SayNext)();
}

namespace SceneRunnerDetail
{
	/** A scene with the player's dialogue choices in it, at a phase where talk is going on (choices up, lines being
	 *  said): not one the player's merely part of while others walk about (they may want to fight then). */
	bool IsConversationNow(const FCESceneRun& Run)
	{
		if (Run.bEnded || Run.bWaiting) return false;
		if (!Run.Record.Actions.ContainsByPredicate([](const FSceneRecord::FAction& A) { return A.Type == FSceneRecord::EAction::PlayerDialogue; })) return false;
		for (int32 i = 0; i < Run.Record.Actions.Num() && i < Run.Actions.Num(); ++i)
		{
			const FSceneRecord::EAction Type = Run.Record.Actions[i].Type;
			const bool bTalk = Type == FSceneRecord::EAction::PlayerDialogue || Type == FSceneRecord::EAction::NpcResponseDialogue || Type == FSceneRecord::EAction::Dialogue;
			if (bTalk && Run.Actions[i].bStarted && !Run.Actions[i].bDone) return true;
		}
		return false;
	}
}

bool UCEScriptSubsystem::IsPlayerInConversation() const
{
	// Someone greeting the player while their line is being said.
	for (const TPair<int32, FActiveLine>& L : ActiveLines)
	{
		if (Greeting.Contains(L.Value.Speaker) && L.Value.Remaining > 0.f) return true;
	}
	for (const TPair<FFormKey, TSharedPtr<FCESceneRun>>& Pair : SceneRuns)
	{
		if (SceneRunnerDetail::IsConversationNow(*Pair.Value)) return true;
	}
	return false;
}

TSet<FFormKey> UCEScriptSubsystem::PlayerConversationActors() const
{
	// Who's in the conversation: the player and the actors of the scenes offering them choices.
	TSet<FFormKey> Talking;
	Talking.Add(PlayerReference());
	for (const TPair<FFormKey, int32>& G : Greeting) Talking.Add(G.Key);
	for (const TPair<FFormKey, TSharedPtr<FCESceneRun>>& Pair : SceneRuns)
	{
		const FCESceneRun& Run = *Pair.Value;
		if (!SceneRunnerDetail::IsConversationNow(Run)) continue;
		for (const FSceneRecord::FAction& A : Run.Record.Actions)
		{
			const FFormKey Actor = SceneActor(Run, A.Alias);
			if (!Actor.IsNull()) Talking.Add(Actor);
		}
	}
	return Talking;
}

void UCEScriptSubsystem::BroadcastSound(const FFormKey& Speaker, const FFormKey& Sound, const FFormKey& Quest, TFunction<void()> OnDone)
{
	FRecordData R;
	FSoundDescriptor Descriptor;
	FString Path;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (ReadRecord(Sound, R) && CEData::DecodeSoundDescriptor(R, Descriptor) && Descriptor.Files.Num())
	{
		Path = SceneRunnerDetail::FindSoundFile(Data, Descriptor.Files[FMath::RandRange(0, Descriptor.Files.Num() - 1)]);
	}
	FCESpokenLine Line;
	Line.Speaker = Speaker;
	Line.VoicePath = Path;
	// (A missing file: a short gap rather than a stuck station.)
	Line.Seconds = Path.IsEmpty() ? 2.f : VoiceSeconds(Path, FString());
	UE_LOG(LogCEWorld, Log, TEXT("Radio song %s: %s %.1f s"), *Sound.ToString(), Path.IsEmpty() ? TEXT("(no file)") : *Path, Line.Seconds);
	if (BroadcastLine && !Path.IsEmpty()) BroadcastLine(Line, Quest, true);
	TSharedPtr<TFunction<void()>> Next = MakeShared<TFunction<void()>>();
	TWeakPtr<TFunction<void()>> WeakNext = Next;
	*Next = [Keep = Next, Done = MoveTemp(OnDone)]() mutable
	{
		TSharedPtr<TFunction<void()>> Self = MoveTemp(Keep); // dies with this call
		if (Done) Done();
	};
	const int32 LineId = NextLineId++;
	FActiveLine& Active = ActiveLines.Add(LineId);
	Active.Speaker = Speaker;
	Active.Next = WeakNext;
	Active.Remaining = FMath::Max(0.1f, Line.Seconds + CVarLineGap.GetValueOnGameThread());
	Active.Frame = GFrameCounter;
}

void UCEScriptSubsystem::TickLines()
{
	if (ActiveLines.IsEmpty()) return;
	// Real time (the voice's), slowed or sped with the world; not past a debugger break or a load's long frame.
	const AWorldSettings* Settings = GetWorld()->GetWorldSettings();
	const float Step = FMath::Min(float(FApp::GetDeltaTime()), 2.f) * (Settings ? Settings->GetEffectiveTimeDilation() : 1.f);
	TArray<TWeakPtr<TFunction<void()>>> Over;
	for (auto It = ActiveLines.CreateIterator(); It; ++It)
	{
		if (It.Value().Frame == GFrameCounter || (It.Value().Remaining -= Step) > 0.f) continue;
		Over.Add(It.Value().Next);
		It.RemoveCurrent();
	}
	// (After the sweep: the next line adds itself to the map.)
	for (const TWeakPtr<TFunction<void()>>& N : Over)
	{
		if (const TSharedPtr<TFunction<void()>> Fn = N.Pin()) (*Fn)();
	}
}

bool UCEScriptSubsystem::SkipConversationLine()
{
	const TSet<FFormKey> Talking = PlayerConversationActors();
	return SkipLines([&Talking](const FFormKey& Speaker) { return Talking.Contains(Speaker); });
}

bool UCEScriptSubsystem::SkipLines(TFunctionRef<bool(const FFormKey& Speaker)> Which)
{
	TArray<TWeakPtr<TFunction<void()>>> Next;
	for (auto It = ActiveLines.CreateIterator(); It; ++It)
	{
		if (!Which(It.Value().Speaker)) continue;
		if (StopSpeaking) StopSpeaking(It.Value().Speaker);
		if (SceneLog()) UE_LOG(LogCEWorld, Log, TEXT("Line: %s skipped"), *It.Value().Speaker.ToString());
		Next.Add(It.Value().Next);
		It.RemoveCurrent();
	}
	// The next lines a moment later (not inside the click), as their timers would have.
	for (const TWeakPtr<TFunction<void()>>& N : Next)
	{
		FTimerHandle Handle;
		GetWorld()->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [N]()
		{
			if (const TSharedPtr<TFunction<void()>> Fn = N.Pin()) (*Fn)();
		}), 0.05f, false);
	}
	return Next.Num() > 0;
}

FString UCEScriptSubsystem::DescribeScenes() const
{
	TArray<FString> Lines;
	for (const TPair<FFormKey, TSharedPtr<FCESceneRun>>& Pair : SceneRuns)
	{
		const FCESceneRun& Run = *Pair.Value;
		int32 Busy = 0;
		for (const FCESceneRun::FActionState& A : Run.Actions) Busy += A.bStarted && !A.bDone;
		Lines.Add(Run.bWaiting ? FString::Printf(TEXT("%s waiting for actors"), *Run.Record.EditorId)
			: FString::Printf(TEXT("%s phase %d/%d, %d actions running"), *Run.Record.EditorId, Run.Phase, Run.Record.Phases.Num(), Busy));
	}
	return Lines.Num() ? FString::Join(Lines, TEXT("; ")) : TEXT("no scenes playing");
}

void UCEScriptSubsystem::OnQuestStartedForScenes(const FFormKey& Quest, bool bStarted)
{
	if (!bQuestScenesIndexed)
	{
		bQuestScenesIndexed = true;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Data)
		{
			for (const FFormKey& Scene : Data->GetDatabase().GetFormsOfType(CEData::MakeTag("SCEN")))
			{
				FRecordData R;
				FSceneRecord S;
				if (!ReadRecord(Scene, R) || !CEData::DecodeScene(R, S)) continue;
				if (S.Flags & (FSceneRecord::BeginOnQuestStart | FSceneRecord::StopOnQuestEnd)) QuestScenes.FindOrAdd(S.Quest).Add({ Scene, S.Flags });
			}
		}
	}
	const TArray<TPair<FFormKey, uint32>>* Scenes = QuestScenes.Find(Quest);
	if (!Scenes) return;
	for (const TPair<FFormKey, uint32>& S : *Scenes)
	{
		if (bStarted && (S.Value & FSceneRecord::BeginOnQuestStart)) StartScene(S.Key, 0);
		if (!bStarted && (S.Value & FSceneRecord::StopOnQuestEnd)) StopScene(S.Key);
	}
}

void UCEScriptSubsystem::RegisterSceneNatives()
{
	FScriptVM& V = *VM;
	using SV = FScriptValue;
	const FName Scene(TEXT("Scene"));
	V.RegisterNative(Scene, TEXT("Start"), [this](FNativeCall& C) { StartScene(FormOf(C.Self), 0); });
	V.RegisterNative(Scene, TEXT("ForceStart"), [this](FNativeCall& C)
	{
		StopScene(FormOf(C.Self));
		StartScene(FormOf(C.Self), 0);
	});
	V.RegisterNative(Scene, TEXT("Stop"), [this](FNativeCall& C) { StopScene(FormOf(C.Self)); });
	V.RegisterNative(Scene, TEXT("IsPlaying"), [this](FNativeCall& C) { C.Result = SV::MakeBool(SceneRuns.Contains(FormOf(C.Self))); });
	V.RegisterNative(Scene, TEXT("IsActionComplete"), [this](FNativeCall& C)
	{
		C.Result = SV::MakeBool(IsSceneActionComplete(FormOf(C.Self), C.Args.Num() ? C.Args[0].AsInt() : 0));
	});
	V.RegisterNative(Scene, TEXT("Pause"), [](FNativeCall&) {});
	// ObjectReference.Say(Topic, Speaker = None, SpeakInPlayersHead = false, Target = None): the reference (or the
	// speaker given) says the topic's first response that holds.
	V.RegisterNative(TEXT("ObjectReference"), TEXT("Say"), [this](FNativeCall& C)
	{
		const FFormKey Topic = ArgForm(C, 0);
		const FFormKey Other = ArgForm(C, 1);
		SayTopic(Other.IsNull() ? FormOf(C.Self) : Other, Topic, FFormKey(), false, nullptr);
	});
	// Actor.SayCustom(Keyword, Speaker...): no custom topics here; Topic.Add (topics changed at run time) neither.
	V.RegisterNative(TEXT("Topic"), TEXT("Add"), [](FNativeCall&) {});
}
