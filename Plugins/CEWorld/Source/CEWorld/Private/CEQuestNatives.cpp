// SPDX-License-Identifier: MIT
// Quests (stages, objectives, aliases and their fills), aliases, dialogue topics' and scenes' owning quests, scenes.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/Conditions.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "Async/ParallelFor.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "TimerManager.h"

using namespace CEScript;

static TAutoConsoleVariable<float> CVarSceneSeconds(TEXT("ce.Scripts.SceneSeconds"), 3.f,
	TEXT("Until dialogue runs scenes: a scene started by a script ends (its end fragment runs) after this many seconds."));

namespace
{
	constexpr uint32 Tag(const char (&S)[5]) { return CEData::MakeTag(S); }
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
		if (!Alias.ForcedReference.IsNull()) return Alias.ForcedReference;
		if (!Alias.SpecificLocation.IsNull()) return Alias.SpecificLocation;
		if (!Alias.UniqueActor.IsNull())
		{
			if (Alias.UniqueActor == PlayerActorBase) return PlayerReference();
			if (!State->bUniqueActorIndex)
			{
				// Every placed actor's base, read once in parallel (only unique actors matter, but which are is in
				// the base records: one reference per base is kept, the first in load order).
				State->bUniqueActorIndex = true;
				const TSharedPtr<const FCEGameData> Data = GameData();
				const TArray<FFormKey> Actors = Data ? Data->GetDatabase().GetFormsOfType(Tag("ACHR")) : TArray<FFormKey>();
				TArray<FFormKey> Bases;
				Bases.SetNum(Actors.Num());
				ParallelFor(Actors.Num(), [&](int32 i)
				{
					FRecordData R;
					FString E;
					if (Data->GetDatabase().Read(Actors[i], R, E) && !R.IsDeleted()) Bases[i] = R.GetFormKey(Tag("NAME"));
				});
				for (int32 i = 0; i < Actors.Num(); ++i)
				{
					if (!Bases[i].IsNull()) State->UniqueActorRefs.FindOrAdd(Bases[i], Actors[i]);
				}
				UE_LOG(LogCEWorld, Log, TEXT("Scripts: indexed %d placed actors for quest aliases"), Actors.Num());
			}
			const FFormKey* Ref = State->UniqueActorRefs.Find(Alias.UniqueActor);
			// Every placed actor is indexed: one that isn't placed can't fill the alias.
			return Ref ? *Ref : FFormKey();
		}
		if (Alias.LocationAlias != INDEX_NONE && !Alias.LocationRefType.IsNull())
		{
			const FFormKey Location = State->Quests->GetAlias(Quest, Alias.LocationAlias);
			FRecordData R;
			if (!ReadRecord(Location, R)) return FFormKey();
			TArray<FLocationReference> Refs;
			CEData::DecodeLocationReferences(R, Refs);
			for (const FLocationReference& L : Refs)
			{
				if (L.RefType == Alias.LocationRefType) return L.Reference;
			}
			return FFormKey();
		}
		if (!Alias.ExternalQuest.IsNull() && Alias.ExternalAlias != INDEX_NONE)
		{
			// The other quest's alias, if it's running (else unknown: it may fill later).
			if (!State->Quests->IsRunning(Alias.ExternalQuest)) return TOptional<FFormKey>();
			return State->Quests->GetAlias(Alias.ExternalQuest, Alias.ExternalAlias);
		}
		// Create object: a new reference of it at another alias's reference (or nowhere in particular).
		if (!Alias.CreateObject.IsNull())
		{
			const FFormKey At = Alias.CreateAtAlias != INDEX_NONE ? State->Quests->GetAlias(Quest, Alias.CreateAtAlias) : FFormKey();
			return CreateReference(Alias.CreateObject, At);
		}
		// Conditions, find matching reference, nearest...: not yet decided here.
		return TOptional<FFormKey>();
	};
	Host.CheckConditions = [this](const FFormKey& Quest, const FQuestRecord::FLogEntry& Entry)
	{
		return CEData::EvaluateConditions(Entry.Conditions, [this, &Quest](const FCondition& C) -> float
		{
			FCEQuests& Q = *State->Quests;
			switch (C.Function)
			{
			case 56: return Q.IsRunning(C.Param1Form) ? 1.f : 0.f;                 // GetQuestRunning
			case 58: return float(Q.GetStage(C.Param1Form));                        // GetStage
			case 59: return Q.IsStageDone(C.Param1Form, int32(C.Param2)) ? 1.f : 0.f; // GetStageDone
			case 74:                                                                 // GetGlobalValue
			{
				const float* Set = State->Globals.Find(C.Param1Form);
				if (Set) return *Set;
				FRecordData R;
				float Value = 0.f;
				if (ReadRecord(C.Param1Form, R)) R.Read(Tag("FLTV"), 0, Value);
				return Value;
			}
			case 72: return C.Param1Form == PlayerReference() ? 1.f : 0.f;          // GetIsID (subject: the player)
			default: return 0.f;
			}
		}, [this](const FFormKey& Global)
		{
			if (const float* Set = State->Globals.Find(Global)) return *Set;
			FRecordData R;
			float Value = 0.f;
			if (ReadRecord(Global, R)) R.Read(Tag("FLTV"), 0, Value);
			return Value;
		});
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
	Host.Notify = [this](const FFormKey& Quest, const FString& What, int32 Objective)
	{
		const FString Text = What.StartsWith(TEXT("objective")) ? GetQuestText(Quest, Objective) : GetQuestText(Quest);
		if (Text.IsEmpty()) return;
		const FString Line = What == TEXT("objective") ? Text : FString::Printf(TEXT("%s: %s"), *Text, *What);
		UE_LOG(LogCEWorld, Log, TEXT("Quest %s: %s"), *Quest.ToString(), *Line);
		if (ShowNotification) ShowNotification(Line);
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
	V.RegisterNative(Quest, TEXT("SetStage"), [this, Q, Quests, Int](FNativeCall& C) { BindForm(Q(C)); C.Result = SV::MakeBool(Quests().SetStage(Q(C), Int(C, 0))); });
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
	// Until dialogue plays scenes: begin fragment and OnBegin now, end fragment and OnEnd after a moment (scene end
	// fragments often move their quest on).
	auto RunSceneFragment = [this](const FFormKey& SceneForm, int32 Which)
	{
		FRecordData R;
		FScriptData Scripts;
		if (!ReadRecord(SceneForm, R) || !CEData::DecodeScripts(R, Scripts)) return;
		BindForm(SceneForm);
		const TSharedRef<FScriptGameObject> Obj = GetObject(SceneForm);
		for (const FScriptFragment& F : Scripts.Fragments)
		{
			if (F.Stage != Which) continue; // 0 begin, 1 end
			const TSharedPtr<FScriptInstance> I = VM->InstanceAs(Obj, FName(*(F.ScriptName.IsEmpty() ? Scripts.FragmentScript.ScriptName : F.ScriptName)));
			if (I) VM->Call(I, FName(*F.Function));
			break;
		}
		VM->SendEvent(Obj, Which == 0 ? FName(TEXT("OnBegin")) : FName(TEXT("OnEnd")));
	};
	auto EndScene = [this, RunSceneFragment](const FFormKey& SceneForm)
	{
		if (State->ScenesPlaying.Remove(SceneForm) == 0) return;
		RunSceneFragment(SceneForm, 1);
	};
	V.RegisterNative(Scene, TEXT("Start"), [this, RunSceneFragment, EndScene](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		if (Me.IsNull() || State->ScenesPlaying.Contains(Me)) return;
		State->ScenesPlaying.Add(Me);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: scene %s starts"), *Me.ToString());
		RunSceneFragment(Me, 0);
		FTimerHandle Handle;
		GetWorld()->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [EndScene, Me]() { EndScene(Me); }),
			FMath::Max(0.01f, CVarSceneSeconds.GetValueOnGameThread()), false);
	});
	V.RegisterNative(Scene, TEXT("ForceStart"), [this](FNativeCall& C)
	{
		VM->Call(C.Self, TEXT("Start"));
	});
	V.RegisterNative(Scene, TEXT("Stop"), [this, EndScene](FNativeCall& C) { EndScene(FormOf(C.Self)); });
}
