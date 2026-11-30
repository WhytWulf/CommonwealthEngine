// SPDX-License-Identifier: MIT
// Placed objects' own behaviour graphs, run for the events scripts wait on (see UCEScriptSubsystem::SendObjectGraphEvent).
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEActorBehavior.h"
#include "CEWorld/CEAnimInstance.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/HavokBehavior.h"
#include "CEData/NifFile.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<bool> CVarObjectGraphLog(TEXT("ce.Scripts.LogObjectGraphs"), false,
	TEXT("Log the events placed objects' behaviour graphs raise."));

FCEBehaviorRuntime* UCEScriptSubsystem::ObjectGraph(const FFormKey& Reference)
{
	if (Reference.IsNull()) return nullptr;
	if (const TSharedPtr<FCEBehaviorRuntime>* Found = ObjectGraphs.Find(Reference)) return Found->Get();
	ObjectGraphs.Add(Reference); // null until made: looked at once
	UCEWorldSubsystem* World = GetWorld() && GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Data || !Cache) return nullptr;
	// The base's model, and the graph its NIF names.
	FRecordData Base;
	const FFormKey BaseKey = ReferenceBase(Reference);
	if (BaseKey.IsNull() || !Data->GetDatabase().Read(BaseKey, Base, Error)) return nullptr;
	const FString Model = Base.GetString(CEData::MakeTag("MODL"));
	if (Model.IsEmpty()) return nullptr;
	TArray64<uint8> Bytes;
	FNifMesh Nif;
	if (!Data->GetVfs().ReadFile(CEData::MeshDataPath(Model), Bytes, Error) || !CEData::ReadNif(Bytes, Nif, Error) || Nif.BehaviorGraph.IsEmpty()) return nullptr;
	const FString Project = CEData::MeshDataPath(Nif.BehaviorGraph);
	const TSharedPtr<const FHavokCharacter> Character = Cache->GetBehaviorCharacter(Project);
	if (!Character)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Object graph %s for %s: no character"), *Project, *Reference.ToString());
		return nullptr;
	}
	const FString Folder = FPaths::GetPath(Project) + TEXT("/");
	// Clips are named relative to the project; their bones don't matter here (the graph runs for its events).
	const FString Skeleton = Folder + (Character->RigName.IsEmpty() ? FString(TEXT("skeleton.nif")) : Character->RigName);
	TWeakObjectPtr<UCEAssetCache> WeakCache(Cache);
	FCEBehaviorRuntime::FHooks Hooks;
	Hooks.LoadGraph = [WeakCache](const FString& Path) -> TSharedPtr<const FHavokBehaviorGraph>
	{
		return WeakCache.IsValid() ? WeakCache->GetBehaviorGraph(Path) : nullptr;
	};
	// The model's NIF sequences, for the graph's Gamebryo sequence generators ("nif:Exit"): their length and text keys.
	TSharedRef<TArray<FNifSequence>> Sequences = MakeShared<TArray<FNifSequence>>(MoveTemp(Nif.Sequences));
	for (FNifSequence& S : *Sequences) S.Tracks.Empty(); // not drawn from here
	const FString ModelPath = Model;
	Hooks.LoadClip = [WeakCache, Data, Folder, Skeleton, Sequences, ModelPath](const FString& Name) -> TSharedPtr<const FCEAnimClip>
	{
		if (Name.StartsWith(TEXT("nif:")))
		{
			const FString Wanted = Name.Mid(4).TrimStartAndEnd();
			const FNifSequence* S = Sequences->FindByPredicate([&](const FNifSequence& Q) { return Q.Name.Equals(Wanted, ESearchCase::IgnoreCase); });
			if (!S)
			{
				TArray<FString> Have;
				for (const FNifSequence& Q : *Sequences) Have.Add(Q.Name);
				UE_LOG(LogCEWorld, Log, TEXT("Object graph: %s has no sequence '%s' (has: %s)"), *ModelPath, *Wanted, *FString::Join(Have, TEXT(", ")));
				return nullptr;
			}
			TSharedRef<FCEAnimClip> Clip = MakeShared<FCEAnimClip>();
			Clip->Path = Name;
			Clip->Duration = FMath::Max(S->StopTime - S->StartTime, 0.001f);
			for (const TPair<float, FString>& Key : S->TextKeys)
			{
				// "start" only marks the range; "end" does too, but generic object graphs move on by it (StagesWithLoops'
				// stage2State -> stage2LoopState on "end"), so it's raised like the rest.
				if (Key.Value.Equals(TEXT("start"), ESearchCase::IgnoreCase)) continue;
				Clip->Annotations.Emplace(FMath::Clamp(Key.Key - S->StartTime, 0.f, Clip->Duration), FName(*Key.Value.TrimStartAndEnd()));
			}
			return Clip;
		}
		if (!WeakCache.IsValid()) return nullptr;
		const FDataVfs& Vfs = Data->GetVfs();
		const FString Path = CEWorld::ResolveClip(Name, Folder, {}, [&Vfs](const FString& P) { return Vfs.Exists(P); });
		return Path.IsEmpty() ? nullptr : WeakCache->GetAnimation(Path, Skeleton);
	};
	TSharedPtr<FCEBehaviorRuntime> Runtime = MakeShared<FCEBehaviorRuntime>();
	Runtime->SetCharacterBoneWeights(Character->PropertyBoneWeights);
	if (!Runtime->Init(Character->BehaviorFilename, Folder, MoveTemp(Hooks), Error))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Object graph %s for %s: %s"), *Project, *Reference.ToString(), *Error);
		return nullptr;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Object graph for %s: %s -> %s"), *Reference.ToString(), *Project, *Character->BehaviorFilename);
	// Already posed by a sequence (the opening left the Vault 111 lift up, at Stage5; a script played one before the
	// graph was wanted): the graph starts in the state that plays it, done, not in its start state, or the next event
	// finds no way out of the start (and the model snaps back to the start's pose). Stage graphs name their events
	// after their sequences.
	ACECellActor* PosedIn = FindCellActor(Reference);
	const FString Posed = PosedIn ? PosedIn->GetScriptedSequence(Reference) : FString();
	Runtime->Update(0.f);
	if (!Posed.IsEmpty() && !Runtime->GetActiveAnimation().Mid(4).TrimStartAndEnd().Equals(Posed, ESearchCase::IgnoreCase))
	{
		bool bReached = false;
		for (const FName& Event : Runtime->KnownEvents())
		{
			if (!Event.ToString().Equals(Posed, ESearchCase::IgnoreCase)) continue;
			Runtime->SendEvent(Event);
			Runtime->Update(0.f);
			bReached = Runtime->GetActiveAnimation().Mid(4).TrimStartAndEnd().Equals(Posed, ESearchCase::IgnoreCase);
			break;
		}
		if (bReached)
		{
			const FNifSequence* S = Sequences->FindByPredicate([&](const FNifSequence& Q) { return Q.Name.Equals(Posed, ESearchCase::IgnoreCase); });
			Runtime->Update(S ? FMath::Max(S->StopTime - S->StartTime, 0.f) + 0.05f : 0.05f);
			Runtime->TakeEmitted(); // (long since raised)
			ObjectGraphLooks.Add(Reference, Runtime->GetActiveAnimation()); // already shown
		}
		UE_LOG(LogCEWorld, Log, TEXT("Object graph %s: posed at %s before its graph ran: %s"), *Reference.ToString(), *Posed,
			bReached ? *FString::Printf(TEXT("graph moved on to %s"), *Runtime->DescribeActive()) : TEXT("no event of that name reaches it; graph starts at its start"));
	}
	ObjectGraphs[Reference] = Runtime;
	return Runtime.Get();
}

FString UCEScriptSubsystem::InitialObjectGraphSequence(const FString& BehaviorGraph)
{
	if (BehaviorGraph.IsEmpty()) return FString();
	if (const FString* Found = InitialGraphSequences.Find(BehaviorGraph)) return *Found;
	FString& Sequence = InitialGraphSequences.Add(BehaviorGraph);
	UCEWorldSubsystem* World = GetWorld() && GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Cache) return Sequence;
	const FString Project = CEData::MeshDataPath(BehaviorGraph);
	const TSharedPtr<const FHavokCharacter> Character = Cache->GetBehaviorCharacter(Project);
	if (!Character) return Sequence;
	TWeakObjectPtr<UCEAssetCache> WeakCache(Cache);
	FCEBehaviorRuntime::FHooks Hooks;
	Hooks.LoadGraph = [WeakCache](const FString& Path) -> TSharedPtr<const FHavokBehaviorGraph>
	{
		return WeakCache.IsValid() ? WeakCache->GetBehaviorGraph(Path) : nullptr;
	};
	Hooks.LoadClip = [](const FString&) -> TSharedPtr<const FCEAnimClip> { return nullptr; }; // names are enough
	FCEBehaviorRuntime Runtime;
	FString Error;
	if (!Runtime.Init(Character->BehaviorFilename, FPaths::GetPath(Project) + TEXT("/"), MoveTemp(Hooks), Error)) return Sequence;
	Runtime.Update(0.f);
	const FString Animation = Runtime.GetActiveAnimation();
	if (Animation.StartsWith(TEXT("nif:"))) Sequence = Animation.Mid(4).TrimStartAndEnd();
	return Sequence;
}

bool UCEScriptSubsystem::SendObjectGraphEvent(const FFormKey& Reference, const FString& Event)
{
	FCEBehaviorRuntime* Graph = ObjectGraph(Reference);
	if (!Graph) return false;
	Graph->SendEvent(FName(*Event));
	if (CVarObjectGraphLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Object graph %s: event %s (now %s, %s)"), *Reference.ToString(), *Event, *Graph->DescribeActive(), *Graph->GetActiveAnimation());
	}
	return true;
}

bool UCEScriptSubsystem::PlayOnObjectGraph(const FFormKey& Reference, const FString& Event)
{
	FCEBehaviorRuntime* Graph = ObjectGraph(Reference);
	if (!Graph) return false;
	// Handled now, so what it changes shows at once (and a sequence the graph has no state for is known).
	if (CVarObjectGraphLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Object graph %s: play %s"), *Reference.ToString(), *Event);
	Graph->SendEvent(FName(*Event));
	Graph->Update(0.f);
	TArray<FName> Raised = Graph->TakeEmitted();
	const bool bChanged = SyncObjectGraphLook(Reference);
	for (const FName& E : Raised) OnAnimationEvent(Reference, E.ToString());
	return bChanged;
}

bool UCEScriptSubsystem::HasObjectGraph(const FFormKey& Reference) const
{
	const TSharedPtr<FCEBehaviorRuntime>* Found = ObjectGraphs.Find(Reference);
	return Found && Found->IsValid();
}

bool UCEScriptSubsystem::SyncObjectGraphLook(const FFormKey& Reference)
{
	const TSharedPtr<FCEBehaviorRuntime>* Graph = ObjectGraphs.Find(Reference);
	if (!Graph || !Graph->IsValid()) return false;
	const FString Animation = (*Graph)->GetActiveAnimation();
	if (!Animation.StartsWith(TEXT("nif:")))
	{
		if (!Animation.IsEmpty()) PoseObjectFromGraph(Reference, **Graph);
		return false;
	}
	FString& Shown = ObjectGraphLooks.FindOrAdd(Reference);
	if (Shown == Animation) return false;
	Shown = Animation;
	if (CVarObjectGraphLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Object graph %s shows %s"), *Reference.ToString(), *Animation);
	PlayAnimationOn(Reference, Animation.Mid(4)); // (a sequence the model lacks: it holds its pose, as the game's)
	return true;
}

void UCEScriptSubsystem::PoseObjectFromGraph(const FFormKey& Reference, const FCEBehaviorRuntime& Graph)
{
	FCEBehaviorPose Pose;
	Graph.BuildPose(Pose);
	if (!Pose.Nodes.IsValidIndex(Pose.Root)) return;
	// Each bone from the input that weighs most at each blend; layers over their base where they weigh in. (Objects'
	// graphs are simple: a baby's moods, a flag's flutter.)
	TMap<FName, FTransform> Bones;
	TFunction<void(int32, int32)> Lay = [&](int32 Index, int32 Depth)
	{
		if (!Pose.Nodes.IsValidIndex(Index) || Depth > 32) return;
		const FCEBehaviorPose::FNode& N = Pose.Nodes[Index];
		switch (N.Kind)
		{
		case FCEBehaviorPose::EKind::Clip:
			if (N.Clip && !N.Clip->IsAdditive() && N.Clip->NumFrames > 0)
			{
				for (int32 t = 0; t < N.Clip->TrackBones.Num(); ++t)
				{
					if (!N.Clip->TrackBones[t].IsNone()) Bones.Add(N.Clip->TrackBones[t], N.Clip->Sample(t, N.Time));
				}
			}
			break;
		case FCEBehaviorPose::EKind::Blend:
		{
			int32 Best = INDEX_NONE;
			float BestWeight = -1.f;
			for (int32 i = 0; i < N.NumInputs; ++i)
			{
				const FCEBehaviorPose::FInput& In = Pose.Inputs[N.FirstInput + i];
				if (In.Weight > BestWeight) { BestWeight = In.Weight; Best = In.Node; }
			}
			Lay(Best, Depth + 1);
			break;
		}
		case FCEBehaviorPose::EKind::Layers:
			for (int32 i = 0; i < N.NumInputs; ++i)
			{
				const FCEBehaviorPose::FInput& In = Pose.Inputs[N.FirstInput + i];
				if (i == 0 || In.Weight >= 0.5f) Lay(In.Node, Depth + 1);
			}
			break;
		default:
			break;
		}
	};
	Lay(Pose.Root, 0);
	if (Bones.IsEmpty()) return;
	ACECellActor* Cell = FindCellActor(Reference);
	const bool bPosed = Cell && Cell->PoseParts(Reference, Bones);
	static TSet<FFormKey> Told;
	if (!bPosed && !Told.Contains(Reference))
	{
		Told.Add(Reference);
		TArray<FName> Names;
		Bones.GetKeys(Names);
		FString Some;
		for (int32 i = 0; i < Names.Num() && i < 6; ++i) Some += TEXT(" ") + Names[i].ToString();
		UE_LOG(LogCEWorld, Log, TEXT("Object graph %s: its clips (%d bones:%s ...) name none of its model's parts (%s)"), *Reference.ToString(), Bones.Num(), *Some,
			!Cell ? TEXT("no cell has it") : Cell->HasAnimated(Reference) ? *FString::Join(Cell->GetPartNames(Reference), TEXT(" ")).Left(300) : TEXT("not an animated object"));
	}
}

void UCEScriptSubsystem::TickObjectGraphs(float DeltaTime)
{
	TArray<TPair<FFormKey, TArray<FName>>> Raised;
	for (const TPair<FFormKey, TSharedPtr<FCEBehaviorRuntime>>& G : ObjectGraphs)
	{
		if (!G.Value) continue;
		G.Value->Update(DeltaTime);
		TArray<FName> Events = G.Value->TakeEmitted();
		if (Events.Num()) Raised.Emplace(G.Key, MoveTemp(Events));
	}
	// What the graphs now show: their states' sequences on the models.
	TArray<FFormKey> Keys;
	ObjectGraphs.GetKeys(Keys);
	for (const FFormKey& Key : Keys) SyncObjectGraphLook(Key);
	// After the loop: handlers may make new graphs.
	for (const TPair<FFormKey, TArray<FName>>& R : Raised)
	{
		if (CVarObjectGraphLog.GetValueOnGameThread())
		{
			FString List;
			for (const FName& E : R.Value) List += TEXT(" ") + E.ToString();
			UE_LOG(LogCEWorld, Log, TEXT("Object graph %s raised:%s"), *R.Key.ToString(), *List);
		}
		for (const FName& E : R.Value) OnAnimationEvent(R.Key, E.ToString());
	}
}
