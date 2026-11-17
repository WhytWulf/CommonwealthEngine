// SPDX-License-Identifier: MIT
// Quests (stages, objectives, aliases and their fills), aliases, dialogue topics' and scenes' owning quests, scenes.
#include "CEData/RenderRecords.h"
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "Misc/ConfigCacheIni.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/Conditions.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "Async/ParallelFor.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "TimerManager.h"

static TAutoConsoleVariable<bool> CVarLogStages(TEXT("ce.Scripts.LogStages"), true, TEXT("Log every quest stage set (quest, stage)."));

using namespace CEScript;
using CEScriptDetail::Tag;

static TAutoConsoleVariable<float> CVarSceneSeconds(TEXT("ce.Scripts.SceneSeconds"), 3.f,
	TEXT("Until dialogue runs scenes: a scene started by a script ends (its end fragment runs) after this many seconds."));

namespace
{
	using SV = FScriptValue;
	const FFormKey PlayerActorBase(FName(TEXT("Fallout4.esm")), 0x7);
}

void UCEScriptSubsystem::RegisterQuestNatives()
{
	FScriptVM& V = *VM;
	if (!State) State = MakeShared<FCEScriptState>();

	// ---------------------------------------------------------------- the quest system's host
	FCEQuests::FHost Host;
	Host.GetRecord = [this](const FFormKey& Quest) { return QuestRecord(Quest); };
	Host.FillAlias = [this](const FFormKey& Quest, const FQuestRecord::FAlias& Alias) -> TOptional<FFormKey>
	{
		if (Alias.bFromEvent) return TOptional<FFormKey>(); // the story manager's event: not here yet
		if (!Alias.ForcedReference.IsNull()) return Alias.ForcedReference;
		if (!Alias.SpecificLocation.IsNull()) return Alias.SpecificLocation;
		if (!Alias.UniqueActor.IsNull())
		{
			if (Alias.UniqueActor == PlayerActorBase) return PlayerReference();
			// Every placed actor is indexed: one that isn't placed can't fill the alias.
			const TConstArrayView<FFormKey> Placed = PlacedActorsOf(Alias.UniqueActor);
			return Placed.Num() ? Placed[0] : FFormKey();
		}
		if (!Alias.ExternalQuest.IsNull() && Alias.ExternalAlias != INDEX_NONE)
		{
			// The other quest's alias, if it's running (else unknown: it may fill later).
			// (Empty there: possibly a fill this engine couldn't decide; can't tell either.)
			const FFormKey Other = State->Quests->IsRunning(Alias.ExternalQuest) ? State->Quests->GetAlias(Alias.ExternalQuest, Alias.ExternalAlias) : FFormKey();
			return Other.IsNull() ? TOptional<FFormKey>() : TOptional<FFormKey>(Other);
		}
		// Create object: a new reference of it at another alias's reference (or nowhere in particular).
		if (!Alias.CreateObject.IsNull())
		{
			const FFormKey At = Alias.CreateAtAlias != INDEX_NONE ? State->Quests->GetAlias(Quest, Alias.CreateAtAlias) : FFormKey();
			return CreateReference(Alias.CreateObject, At);
		}
		// Searches: near another alias, a location's ref type, conditions.
		return FindAliasFill(Quest, Alias);
	};
	Host.CheckConditions = [this](const FFormKey& Quest, const FQuestRecord::FLogEntry& Entry)
	{
		// Stage conditions run on the player; functions not known here count as false (the next entry is used).
		return ScriptConditions(Entry.Conditions, PlayerReference(), Quest, false);
	};
	Host.RunFragment = [this](const FFormKey& Quest, int32 Stage, int32 Entry)
	{
		BindForm(Quest);
		const TSharedPtr<FScriptData>* Scripts = State->QuestScripts.Find(Quest);
		if (!Scripts || !*Scripts) return;
		for (const FScriptFragment& F : (*Scripts)->Fragments)
		{
			if (F.Stage != Stage || F.Index != Entry) continue;
			const FName ScriptName(*(F.ScriptName.IsEmpty() ? (*Scripts)->FragmentScript.ScriptName : F.ScriptName));
			const TSharedPtr<FScriptInstance> Instance = VM->InstanceAs(GetObject(Quest), ScriptName);
			if (Instance) VM->Call(Instance, FName(*F.Function));
			else UE_LOG(LogCEWorld, Warning, TEXT("Scripts: quest %s stage %d fragment script %s isn't attached"), *Quest.ToString(), Stage, *ScriptName.ToString());
			return;
		}
	};
	Host.SendEvent = [this](const FFormKey& Quest, FName Event, int32 Stage, int32 Item)
	{
		BindForm(Quest);
		TArray<SV> Args;
		if (Event == TEXT("OnStageSet")) Args = { SV::MakeInt(Stage), SV::MakeInt(Item) };
		VM->SendEvent(GetObject(Quest), Event, Args);
		if (Event == TEXT("OnQuestInit") || Event == TEXT("OnQuestShutdown"))
		{
			const FName AliasEvent = Event == TEXT("OnQuestInit") ? FName(TEXT("OnAliasInit")) : FName(TEXT("OnAliasShutdown"));
			for (const TPair<TPair<FFormKey, int32>, TSharedPtr<FScriptGameObject>>& A : State->AliasObjects)
			{
				if (A.Key.Key == Quest && A.Value->Scripts.Num()) VM->SendEvent(A.Value.ToSharedRef(), AliasEvent);
			}
		}
	};
	// What the player is told: only quests with a name, and a quest's completion or failure only once it has been
	// shown (its first objective "adds" it to the journal, as in the game).
	Host.Notify = [this](const FFormKey& Quest, const FString& What, int32 Objective)
	{
		using EKind = FCEQuestUpdate::EKind;
		FCEQuestUpdate U;
		U.Quest = Quest;
		U.QuestName = GetQuestText(Quest);
		if (U.QuestName.IsEmpty()) return;
		const bool bObjective = What.StartsWith(TEXT("objective"));
		if (const FQuestRecord* Record = QuestRecord(Quest)) U.QuestType = Record->Type;
		if (const FString* Log = State->QuestLog.Find(Quest)) U.Description = *Log;
		if (bObjective)
		{
			U.ObjectiveIndex = Objective;
			U.Objective = GetQuestText(Quest, Objective);
			if (U.Objective.IsEmpty()) return;
		}
		U.Kind = What == TEXT("completed") ? EKind::Completed : What == TEXT("failed") ? EKind::Failed
			: What == TEXT("objective completed") ? EKind::ObjectiveCompleted : What == TEXT("objective failed") ? EKind::ObjectiveFailed : EKind::Objective;
		if (!State->Journal.Contains(Quest))
		{
			if (!bObjective) return;
			State->Journal.Add(Quest);
			if (U.Kind == EKind::Objective) U.Kind = EKind::Added;
		}
		UE_LOG(LogCEWorld, Log, TEXT("Quest %s (%s): %s%s%s"), *Quest.ToString(), *U.QuestName, *What, bObjective ? TEXT(": ") : TEXT(""), *U.Objective);
		if (ShowQuestUpdate)
		{
			ShowQuestUpdate(U);
		}
		else if (ShowNotification)
		{
			ShowNotification(bObjective ? U.Objective : FString::Printf(TEXT("%s: %s"), *U.QuestName, *What));
		}
	};
	Host.LogEntry = [this](const FFormKey& Quest, int32 Stage, int32 Entry)
	{
		const FQuestRecord* Record = QuestRecord(Quest);
		const FQuestRecord::FStage* S = Record ? Record->FindStage(Stage) : nullptr;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!S || !S->LogEntries.IsValidIndex(Entry) || !Data) return;
		const FRecordText& T = S->LogEntries[Entry].Text;
		const FString Text = ExpandQuestText(Quest, T.Id ? Data->GetLocalizedString(Quest.Plugin, T.Id) : T.Inline);
		if (Text.IsEmpty()) return;
		State->QuestLog.Add(Quest, Text);
		// Quests already in the journal get the new text; others carry it when they're added.
		if (!State->Journal.Contains(Quest) || !ShowQuestUpdate) return;
		FCEQuestUpdate U;
		U.Kind = FCEQuestUpdate::EKind::Description;
		U.Quest = Quest;
		U.QuestName = GetQuestText(Quest);
		U.QuestType = Record->Type;
		U.Description = Text;
		ShowQuestUpdate(U);
	};
	Host.StageSet = [this](const FFormKey& Quest, int32 Stage)
	{
		// The opening being played ([CommonwealthEngine.WorldStart] OpeningQuest): the world starts as the plugins
		// have it, so the world start (the state the opening leaves) is dropped.
		if (CEData::IsWorldStartActive())
		{
			static const FFormKey Opening = []
			{
				FString Entry;
				GConfig->GetString(TEXT("CommonwealthEngine.WorldStart"), TEXT("OpeningQuest"), Entry, GGameIni);
				return CEData::ParseFormKey(Entry);
			}();
			if (!Opening.IsNull() && Quest == Opening)
			{
				UE_LOG(LogCEWorld, Log, TEXT("Quest %s: the opening is being played; the world start no longer applies"), *Quest.ToString());
				CEData::EndWorldStart();
				EnableInfos.Reset();
			}
		}
		if (!CVarLogStages.GetValueOnGameThread()) return;
		const FQuestRecord* Record = QuestRecord(Quest);
		UE_LOG(LogCEWorld, Log, TEXT("Quest %s (%s): stage %d set"), *Quest.ToString(), Record ? *Record->EditorId : TEXT("?"), Stage);
	};
	State->Quests = MakeUnique<FCEQuests>(MoveTemp(Host));

	const FName Quest(TEXT("Quest"));
	auto Q = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Quests = [this]() -> FCEQuests& { return *State->Quests; };
	auto Int = [](const FNativeCall& C, int32 i, int32 Default = 0) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };

	V.RegisterNative(Quest, TEXT("Start"), [this, Q, Quests](FNativeCall& C) { BindForm(Q(C)); C.Result = SV::MakeBool(Quests().Start(Q(C))); });
	V.RegisterNative(Quest, TEXT("Stop"), [Q, Quests](FNativeCall& C) { Quests().Stop(Q(C)); });
	V.RegisterNative(Quest, TEXT("Reset"), [Q, Quests](FNativeCall& C) { Quests().Reset(Q(C)); });
	// Quest.SetStage is script (it calls SetCurrentStageID); both are registered so either form reaches the quests.
	for (const TCHAR* Name : { TEXT("SetCurrentStageID"), TEXT("SetStage") })
	{
		V.RegisterNative(Quest, Name, [this, Q, Quests, Int](FNativeCall& C) { BindForm(Q(C)); C.Result = SV::MakeBool(Quests().SetStage(Q(C), Int(C, 0))); });
	}
	V.RegisterNative(Quest, TEXT("HasObjective"), [this, Q, Int](FNativeCall& C)
	{
		const FQuestRecord* Record = QuestRecord(Q(C));
		C.Result = SV::MakeBool(Record && Record->FindObjective(Int(C, 0)));
	});
	V.RegisterNative(Quest, TEXT("ResetSpeechChallenges"), [](FNativeCall&) {});
	V.RegisterNative(Quest, TEXT("GetStage"), [Q, Quests](FNativeCall& C) { C.Result = SV::MakeInt(Quests().GetStage(Q(C))); });
	V.RegisterNative(Quest, TEXT("GetCurrentStageID"), [Q, Quests](FNativeCall& C) { C.Result = SV::MakeInt(Quests().GetStage(Q(C))); });
	for (const TCHAR* Name : { TEXT("IsStageDone"), TEXT("GetStageDone") })
	{
		V.RegisterNative(Quest, Name, [Q, Quests, Int](FNativeCall& C) { C.Result = SV::MakeBool(Quests().IsStageDone(Q(C), Int(C, 0))); });
	}
	V.RegisterNative(Quest, TEXT("IsRunning"), [Q, Quests](FNativeCall& C) { C.Result = SV::MakeBool(Quests().IsRunning(Q(C))); });
	V.RegisterNative(Quest, TEXT("IsStarting"), [Q, Quests](FNativeCall& C) { C.Result = SV::MakeBool(Quests().IsStarting(Q(C))); });
	V.RegisterNative(Quest, TEXT("IsStopping"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Quest, TEXT("IsStopped"), [Q, Quests](FNativeCall& C) { C.Result = SV::MakeBool(!Quests().IsRunning(Q(C))); });
	V.RegisterNative(Quest, TEXT("IsCompleted"), [Q, Quests](FNativeCall& C) { C.Result = SV::MakeBool(Quests().IsCompleted(Q(C))); });
	V.RegisterNative(Quest, TEXT("CompleteQuest"), [Q, Quests](FNativeCall& C) { Quests().CompleteQuest(Q(C)); });
	V.RegisterNative(Quest, TEXT("FailQuest"), [Q, Quests](FNativeCall& C) { Quests().FailQuest(Q(C)); });
	V.RegisterNative(Quest, TEXT("IsActive"), [Q, Quests](FNativeCall& C) { C.Result = SV::MakeBool(Quests().IsRunning(Q(C))); });
	V.RegisterNative(Quest, TEXT("SetActive"), [](FNativeCall&) {});
	V.RegisterNative(Quest, TEXT("UpdateCurrentInstanceGlobal"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	using EObj = FCEQuests::EObjective;
	const TPair<const TCHAR*, EObj> Objectives[] = { { TEXT("Displayed"), EObj::Displayed }, { TEXT("Completed"), EObj::Completed }, { TEXT("Failed"), EObj::Failed } };
	for (const TPair<const TCHAR*, EObj>& O : Objectives)
	{
		const EObj Flag = O.Value;
		V.RegisterNative(Quest, *FString::Printf(TEXT("SetObjective%s"), O.Key), [Q, Quests, Int, Bool, Flag](FNativeCall& C)
		{
			Quests().SetObjective(Q(C), Int(C, 0), Flag, Bool(C, 1, true));
		});
		V.RegisterNative(Quest, *FString::Printf(TEXT("IsObjective%s"), O.Key), [Q, Quests, Int, Flag](FNativeCall& C)
		{
			C.Result = SV::MakeBool(Quests().GetObjective(Q(C), Int(C, 0), Flag));
		});
	}
	V.RegisterNative(Quest, TEXT("CompleteAllObjectives"), [Q, Quests](FNativeCall& C) { Quests().SetAllObjectives(Q(C), EObj::Completed); });
	V.RegisterNative(Quest, TEXT("FailAllObjectives"), [Q, Quests](FNativeCall& C) { Quests().SetAllObjectives(Q(C), EObj::Failed); });
	V.RegisterNative(Quest, TEXT("GetAlias"), [this, Q, Int](FNativeCall& C)
	{
		const FFormKey Me = Q(C);
		const FQuestRecord* Record = QuestRecord(Me);
		const FQuestRecord::FAlias* A = Record ? Record->FindAlias(Int(C, 0)) : nullptr;
		BindForm(Me);
		C.Result = A ? SV::MakeObject(VM->InstanceAs(AliasObject(Me, A->Id), TEXT("Alias"))) : SV();
	});

	// ---------------------------------------------------------------- aliases
	const FName Alias(TEXT("Alias")), RefAlias(TEXT("ReferenceAlias")), LocAlias(TEXT("LocationAlias")), Collection(TEXT("RefCollectionAlias"));
	V.RegisterNative(Alias, TEXT("GetOwningQuest"), [this](FNativeCall& C) { C.Result = FormValue(AliasOf(C.Self).Key, TEXT("Quest")); });
	V.RegisterNative(Alias, TEXT("GetID"), [this](FNativeCall& C) { C.Result = SV::MakeInt(AliasOf(C.Self).Value); });
	V.RegisterNative(Alias, TEXT("GetName"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		const FQuestRecord* Record = QuestRecord(A.Key);
		const FQuestRecord::FAlias* Def = Record ? Record->FindAlias(A.Value) : nullptr;
		C.Result = SV::MakeString(Def ? Def->Name : FString());
	});
	for (const TCHAR* Name : { TEXT("GetReference"), TEXT("GetRef") })
	{
		V.RegisterNative(RefAlias, Name, [this](FNativeCall& C)
		{
			const TPair<FFormKey, int32> A = AliasOf(C.Self);
			C.Result = FormValue(State->Quests->GetAlias(A.Key, A.Value), TEXT("ObjectReference"));
		});
	}
	for (const TCHAR* Name : { TEXT("GetActorReference"), TEXT("GetActorRef") })
	{
		V.RegisterNative(RefAlias, Name, [this](FNativeCall& C)
		{
			const TPair<FFormKey, int32> A = AliasOf(C.Self);
			const FFormKey Target = State->Quests->GetAlias(A.Key, A.Value);
			C.Result = FormType(Target) == Tag("ACHR") || Target == PlayerReference() ? FormValue(Target, TEXT("Actor")) : SV();
		});
	}
	V.RegisterNative(RefAlias, TEXT("ForceRefTo"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		State->Quests->ForceAlias(A.Key, A.Value, ArgForm(C, 0));
	});
	V.RegisterNative(RefAlias, TEXT("ForceRefIfEmpty"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		const bool bEmpty = State->Quests->GetAlias(A.Key, A.Value).IsNull();
		if (bEmpty) State->Quests->ForceAlias(A.Key, A.Value, ArgForm(C, 0));
		C.Result = SV::MakeBool(bEmpty);
	});
	for (const FName& Kind : { RefAlias, LocAlias })
	{
		V.RegisterNative(Kind, TEXT("Clear"), [this](FNativeCall& C) { const TPair<FFormKey, int32> A = AliasOf(C.Self); State->Quests->ClearAlias(A.Key, A.Value); });
	}
	V.RegisterNative(RefAlias, TEXT("RefillAlias"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		// Filled again by its rules when the quest next starts; cleared meanwhile.
		State->Quests->ClearAlias(A.Key, A.Value);
	});
	V.RegisterNative(LocAlias, TEXT("GetLocation"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		C.Result = FormValue(State->Quests->GetAlias(A.Key, A.Value), TEXT("Location"));
	});
	V.RegisterNative(LocAlias, TEXT("ForceLocationTo"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		State->Quests->ForceAlias(A.Key, A.Value, ArgForm(C, 0));
	});
	V.RegisterNative(Collection, TEXT("GetCount"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		C.Result = SV::MakeInt(State->Quests->GetCollection(A.Key, A.Value).Num());
	});
	V.RegisterNative(Collection, TEXT("GetAt"), [this, Int](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		const TArray<FFormKey>& List = State->Quests->GetCollection(A.Key, A.Value);
		const int32 i = Int(C, 0);
		C.Result = List.IsValidIndex(i) ? FormValue(List[i], TEXT("ObjectReference")) : SV();
	});
	V.RegisterNative(Collection, TEXT("Find"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		C.Result = SV::MakeInt(State->Quests->GetCollection(A.Key, A.Value).IndexOfByKey(ArgForm(C, 0)));
	});
	V.RegisterNative(Collection, TEXT("AddRef"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		State->Quests->AddToCollection(A.Key, A.Value, ArgForm(C, 0));
	});
	V.RegisterNative(Collection, TEXT("AddArray"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		if (C.Args.Num() && C.Args[0].Array) for (const SV& Item : C.Args[0].Array->Items) State->Quests->AddToCollection(A.Key, A.Value, FormOf(Item.Object));
	});
	V.RegisterNative(Collection, TEXT("RemoveRef"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		State->Quests->RemoveFromCollection(A.Key, A.Value, ArgForm(C, 0));
	});
	V.RegisterNative(Collection, TEXT("RemoveAll"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> A = AliasOf(C.Self);
		State->Quests->ClearCollection(A.Key, A.Value);
	});

	// ---------------------------------------------------------------- dialogue and scenes
	V.RegisterNative(TEXT("TopicInfo"), TEXT("GetOwningQuest"), [this](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Topic = Data ? Data->GetDatabase().GetInfoTopic(FormOf(C.Self)) : FFormKey();
		FRecordData R;
		C.Result = ReadRecord(Topic, R) ? FormValue(R.GetFormKey(Tag("QNAM")), TEXT("Quest")) : SV();
	});
	V.RegisterNative(TEXT("Topic"), TEXT("GetOwningQuest"), [this](FNativeCall& C)
	{
		FRecordData R;
		C.Result = ReadRecord(FormOf(C.Self), R) ? FormValue(R.GetFormKey(Tag("QNAM")), TEXT("Quest")) : SV();
	});
	const FName Scene(TEXT("Scene"));
	V.RegisterNative(Scene, TEXT("GetOwningQuest"), [this](FNativeCall& C)
	{
		FRecordData R;
		C.Result = ReadRecord(FormOf(C.Self), R) ? FormValue(R.GetFormKey(Tag("PNAM")), TEXT("Quest")) : SV();
	});
	V.RegisterNative(Scene, TEXT("IsPlaying"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State->ScenesPlaying.Contains(FormOf(C.Self))); });
	// Until dialogue plays scenes: the begin fragment and OnBegin now, then each phase's start and completion fragments
	// spread over the scene's time (phase fragments often move their quest on, e.g. MQ102's cryo scene waking the
	// player), then the end fragment and OnEnd.
	auto RunFragment = [this](const FFormKey& SceneForm, const FScriptData& Scripts, const FScriptFragment& F)
	{
		BindForm(SceneForm);
		const TSharedPtr<FScriptInstance> I = VM->InstanceAs(GetObject(SceneForm), FName(*(F.ScriptName.IsEmpty() ? Scripts.FragmentScript.ScriptName : F.ScriptName)));
		if (I) VM->Call(I, FName(*F.Function));
	};
	auto RunSceneFragment = [this, RunFragment](const FFormKey& SceneForm, int32 Which)
	{
		FRecordData R;
		FScriptData Scripts;
		if (ReadRecord(SceneForm, R) && CEData::DecodeScripts(R, Scripts))
		{
			for (const FScriptFragment& F : Scripts.Fragments)
			{
				if (F.Stage != Which) continue; // 0 begin, 1 end
				RunFragment(SceneForm, Scripts, F);
				break;
			}
		}
		BindForm(SceneForm);
		VM->SendEvent(GetObject(SceneForm), Which == 0 ? FName(TEXT("OnBegin")) : FName(TEXT("OnEnd")));
	};
	auto RunPhase = [this, RunFragment](const FFormKey& SceneForm, int32 Phase)
	{
		if (!State->ScenesPlaying.Contains(SceneForm)) return; // stopped meanwhile
		FRecordData R;
		FScriptData Scripts;
		if (!ReadRecord(SceneForm, R) || !CEData::DecodeScripts(R, Scripts)) return;
		for (int32 Which : { 0, 1 }) // start, completion
		{
			for (const FScriptFragment& F : Scripts.PhaseFragments)
			{
				if (F.Index == Phase && F.Stage == Which) RunFragment(SceneForm, Scripts, F);
			}
		}
	};
	auto EndScene = [this, RunSceneFragment](const FFormKey& SceneForm)
	{
		if (State->ScenesPlaying.Remove(SceneForm) == 0) return;
		RunSceneFragment(SceneForm, 1);
	};
	V.RegisterNative(Scene, TEXT("Start"), [this, RunSceneFragment, RunPhase, EndScene](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		if (Me.IsNull() || State->ScenesPlaying.Contains(Me)) return;
		State->ScenesPlaying.Add(Me);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: scene %s starts"), *Me.ToString());
		RunSceneFragment(Me, 0);
		int32 Phases = 0;
		{
			FRecordData R;
			FScriptData Scripts;
			if (ReadRecord(Me, R) && CEData::DecodeScripts(R, Scripts))
			{
				for (const FScriptFragment& F : Scripts.PhaseFragments) Phases = FMath::Max(Phases, F.Index + 1);
			}
		}
		const float Seconds = FMath::Max(0.01f, CVarSceneSeconds.GetValueOnGameThread());
		for (int32 Phase = 0; Phase < Phases; ++Phase)
		{
			FTimerHandle Handle;
			GetWorld()->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [RunPhase, Me, Phase]() { RunPhase(Me, Phase); }),
				Seconds * float(Phase + 1) / float(Phases + 1), false);
		}
		FTimerHandle Handle;
		GetWorld()->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [EndScene, Me]() { EndScene(Me); }), Seconds, false);
	});
	V.RegisterNative(Scene, TEXT("ForceStart"), [this](FNativeCall& C)
	{
		VM->Call(C.Self, TEXT("Start"));
	});
	V.RegisterNative(Scene, TEXT("Stop"), [this, EndScene](FNativeCall& C) { EndScene(FormOf(C.Self)); });
	V.RegisterNative(Scene, TEXT("IsActionComplete"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); }); // actions aren't played yet
	V.RegisterNative(Scene, TEXT("Pause"), [](FNativeCall&) {});
}

FFormKey UCEScriptSubsystem::FindQuest(const FString& NameOrId) const
{
	const FFormKey Key = CEData::ParseFormKey(NameOrId);
	if (!Key.IsNull()) return Key;
	const TSharedPtr<const FCEGameData> Data = GameData();
	return Data ? Data->GetDatabase().FindByEditorId(Tag("QUST"), NameOrId) : FFormKey();
}

bool UCEScriptSubsystem::SetQuestStage(const FFormKey& Quest, int32 Stage)
{
	if (!State || !State->Quests || Quest.IsNull()) return false;
	BindForm(Quest);
	return State->Quests->SetStage(Quest, Stage);
}

bool UCEScriptSubsystem::StartQuest(const FFormKey& Quest)
{
	if (!State || !State->Quests || Quest.IsNull()) return false;
	BindForm(Quest);
	return State->Quests->Start(Quest);
}

static FString DescribePropertyValue(const FScriptPropertyValue& V)
{
	using EType = FScriptPropertyValue::EType;
	switch (V.Type)
	{
	case EType::Object: return V.Alias >= 0 ? FString::Printf(TEXT("%s.alias%d"), *V.Form.ToString(), V.Alias) : V.Form.ToString();
	case EType::String: return TEXT("'") + V.String + TEXT("'");
	case EType::Int: return FString::FromInt(V.Int);
	case EType::Float: return FString::SanitizeFloat(V.Float);
	case EType::Bool: return V.Bool ? TEXT("true") : TEXT("false");
	default:
	{
		if (!FScriptPropertyValue::IsArray(V.Type)) return TEXT("?");
		TArray<FString> Parts;
		for (const FScriptPropertyValue& E : V.Elements) Parts.Add(DescribePropertyValue(E));
		return TEXT("[") + FString::Join(Parts, TEXT(", ")) + TEXT("]");
	}
	}
}

TArray<FString> UCEScriptSubsystem::DescribeAliasScripts(const FFormKey& Quest) const
{
	TArray<FString> Lines;
	const TSharedPtr<FScriptData> Scripts = State ? State->QuestScripts.FindRef(Quest) : nullptr;
	if (!Scripts) return Lines;
	for (const TPair<int32, TArray<FScriptAttachment>>& Alias : Scripts->AliasScripts)
	{
		for (const FScriptAttachment& S : Alias.Value)
		{
			TArray<FString> Props;
			for (const FScriptProperty& P : S.Properties) Props.Add(P.Name + TEXT("=") + DescribePropertyValue(P.Value));
			Lines.Add(FString::Printf(TEXT("alias %d: %s(%s)"), Alias.Key, *S.ScriptName, *FString::Join(Props, TEXT(", "))));
		}
	}
	return Lines;
}

TArray<FString> UCEScriptSubsystem::DescribeScripts(const FFormKey& Form) const
{
	TArray<FString> Lines;
	if (const TSharedPtr<FCEBehaviorRuntime>* Graph = ObjectGraphs.Find(Form); Graph && Graph->IsValid())
	{
		Lines.Add(TEXT("behaviour graph: ") + (*Graph)->DescribeActive());
	}
	const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Form);
	if (!Obj || !VM)
	{
		Lines.Add(TEXT("no script object"));
		return Lines;
	}
	for (const TSharedPtr<FScriptInstance>& I : (*Obj)->Scripts)
	{
		Lines.Add(FString::Printf(TEXT("%s (state '%s')"), *I->Class->Name.ToString(), *I->State.ToString()));
		for (const FScriptClass* C = I->Class; C; C = C->Parent)
		{
			for (const TPair<FName, int32>& V : C->VariableIndex)
			{
				if (I->Variables.IsValidIndex(V.Value)) Lines.Add(FString::Printf(TEXT("  %s.%s = %s"), *C->Name.ToString(), *V.Key.ToString(), *VM->Describe(I->Variables[V.Value])));
			}
		}
	}
	return Lines;
}
