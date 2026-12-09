// SPDX-License-Identifier: MIT
// The story manager: events (a script's Keyword.SendStoryEvent, and later the game's own) run through the tree of
// SMEN / SMBN / SMQN nodes; the first quest node whose conditions hold starts one of its quests, its event aliases
// filled from the event's data. Behaviour as the Creation Kit documents it.
#include "CEScriptState.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEQuests.h"
#include "CEData/Conditions.h"
#include "CEData/PluginHeader.h"
#include "CEWorld/CEGameData.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/StoryManagerRecords.h"
#include "CEScript/ScriptVM.h"
#include "Algo/RandomShuffle.h"

using namespace CEScript;
using CEData::StoryMember;

namespace
{
	constexpr uint32 SmTag(const char (&S)[5]) { return CEData::MakeTag(S); }
	FString TypeName(uint32 Type)
	{
		ANSICHAR S[5] = { ANSICHAR(Type), ANSICHAR(Type >> 8), ANSICHAR(Type >> 16), ANSICHAR(Type >> 24), 0 };
		return FString(S);
	}
}

void UCEScriptSubsystem::BuildStoryTree()
{
	if (!State || State->bStoryTree) return;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return;
	State->bStoryTree = true;
	const FFormDatabase& Db = Data->GetDatabase();
	TMap<FFormKey, TArray<FFormKey>> Unordered;
	for (const uint32 Type : { SmTag("SMEN"), SmTag("SMBN"), SmTag("SMQN") })
	{
		for (const FFormKey& Form : Db.GetFormsOfType(Type))
		{
			FRecordData R;
			FStoryNode Node;
			if (!ReadRecord(Form, R) || !CEData::DecodeStoryNode(R, Node)) continue;
			if (Node.Kind == FStoryNode::EKind::Event) State->StoryEventNodes.Add(Form);
			else Unordered.FindOrAdd(Node.Parent).Add(Form);
			State->StoryNodes.Add(Form, MoveTemp(Node));
		}
	}
	// Siblings in order: the first has no previous sibling, each next names the one before it. (A sibling whose
	// previous isn't among them, a mod's node after one it removed, goes last.)
	for (TPair<FFormKey, TArray<FFormKey>>& P : Unordered)
	{
		TMap<FFormKey, FFormKey> After;
		TSet<FFormKey> Members(P.Value);
		TArray<FFormKey> Loose;
		for (const FFormKey& K : P.Value)
		{
			const FFormKey Prev = State->StoryNodes[K].PreviousSibling;
			if (!Prev.IsNull() && Members.Contains(Prev) && !After.Contains(Prev)) After.Add(Prev, K);
			else if (Prev.IsNull()) Loose.Insert(K, 0);
			else Loose.Add(K);
		}
		TArray<FFormKey>& Ordered = State->StoryChildren.Add(P.Key);
		TSet<FFormKey> Placed;
		for (const FFormKey& Start : Loose)
		{
			for (FFormKey K = Start; !K.IsNull() && !Placed.Contains(K);)
			{
				Ordered.Add(K);
				Placed.Add(K);
				const FFormKey* Next = After.Find(K);
				K = Next ? *Next : FFormKey();
			}
		}
		for (const FFormKey& K : P.Value) if (!Placed.Contains(K)) Ordered.Add(K); // (a loop)
	}
	UE_LOG(LogCEWorld, Log, TEXT("Story manager: %d nodes, %d event nodes"), State->StoryNodes.Num(), State->StoryEventNodes.Num());
}

bool UCEScriptSubsystem::SendStoryEvent(const FCEStoryEvent& Event)
{
	BuildStoryTree();
	if (!State || !State->Quests) return false;
	TGuardValue<const FCEStoryEvent*> Guard(StoryEvent, &Event);
	StoryEventLocations.Reset();
	UE_LOG(LogCEWorld, Verbose, TEXT("Story manager: %s event"), *TypeName(Event.Type));
	bool bStarted = false;
	for (const FFormKey& Root : State->StoryEventNodes)
	{
		if (State->StoryNodes[Root].EventType != Event.Type) continue;
		if (RunStoryNode(Root))
		{
			bStarted = true;
			break;
		}
	}
	return bStarted;
}

bool UCEScriptSubsystem::SendActorStoryEvent(uint32 Type, const FFormKey& Actor1, const FFormKey& Actor2)
{
	if (Actor1.IsNull()) return false;
	FCEStoryEvent Event;
	Event.Type = Type;
	Event.Forms.Add(StoryMember("L1"), ReferenceLocation(Actor1));
	Event.Forms.Add(StoryMember("R1"), Actor1);
	Event.Forms.Add(StoryMember("R2"), Actor2);
	return SendStoryEvent(Event);
}

bool UCEScriptSubsystem::RunStoryNode(const FFormKey& Id)
{
	const FStoryNode* Node = State->StoryNodes.Find(Id);
	if (!Node) return false;
	// Story manager conditions run on the player; ones this engine can't evaluate don't hold.
	if (!ScriptConditions(Node->Conditions, PlayerReference(), FFormKey(), false))
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Story manager: %s's conditions don't hold"), *Node->EditorId);
		return false;
	}
	const double Now = VM ? VM->GetGameHours() : 0.0;
	if (Node->HoursUntilReset > 0.f)
	{
		if (const double* Last = State->StoryNodeRun.Find(Id); Last && Now < *Last + Node->HoursUntilReset) return false;
	}
	if (Node->Kind != FStoryNode::EKind::Quest)
	{
		TArray<FFormKey> Children = State->StoryChildren.FindRef(Id);
		if (Node->IsRandom()) Algo::RandomShuffle(Children);
		for (const FFormKey& Child : Children)
		{
			if (RunStoryNode(Child)) return true;
		}
		return false;
	}

	FCEQuests& Quests = *State->Quests;
	TArray<FStoryNode::FQuest> Candidates = Node->Quests;
	if (Node->IsRandom()) Algo::RandomShuffle(Candidates);
	const int32 Want = (Node->QuestFlags & 0x4) && Node->NumToRun > 0 ? int32(Node->NumToRun) : 1;
	int32 Started = 0;
	for (const FStoryNode::FQuest& Q : Candidates)
	{
		if (Q.Quest.IsNull() || Quests.IsRunning(Q.Quest)) continue;
		if (Q.HoursUntilReset > 0.f)
		{
			if (const double* Last = State->StoryQuestRun.Find({ Id, Q.Quest }); Last && Now < *Last + Q.HoursUntilReset) continue;
		}
		const FQuestRecord* Record = QuestRecord(Q.Quest);
		if (!Record || (Record->EventType && Record->EventType != StoryEvent->Type)) continue;
		if (!ScriptConditions(Record->EventConditions, PlayerReference(), Q.Quest, false))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Story manager: %s's event conditions don't hold"), *Record->EditorId);
			continue;
		}
		// (Cheaply first: whether its aliases from the event can be filled at all; starting a quest is dear.)
		if (!EventAliasesCanFill(*Record, Q.Quest))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Story manager: %s's event aliases can't be filled"), *Record->EditorId);
			continue;
		}
		// A quest the story manager starts again starts afresh (stages, objectives, aliases).
		Quests.Reset(Q.Quest);
		BindForm(Q.Quest);
		if (!Quests.Start(Q.Quest))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Story manager: %s doesn't start (its aliases don't fill)"), *Record->EditorId);
			continue;
		}
		UE_LOG(LogCEWorld, Log, TEXT("Story manager: %s event starts %s (%s) from %s"), *TypeName(StoryEvent->Type), *Q.Quest.ToString(),
			*Record->EditorId, *Node->EditorId);
		State->StoryQuestRun.Add({ Id, Q.Quest }, Now);
		if (++Started >= Want) break;
	}
	if (Started == 0) return false;
	State->StoryNodeRun.Add(Id, Now);
	return !Node->SharesEvent();
}

bool UCEScriptSubsystem::EventAliasesCanFill(const FQuestRecord& Record, const FFormKey& Quest)
{
	if (!StoryEvent) return true;
	// The event's references, for aliases that name no member (each takes one that matches its conditions).
	TArray<FFormKey> Refs;
	for (const TPair<uint16, FFormKey>& M : StoryEvent->Forms)
	{
		const uint32 Type = FormType(M.Value);
		if (!M.Value.IsNull() && Type != SmTag("LCTN") && Type != SmTag("KYWD")) Refs.Add(M.Value);
	}
	// Each required unnamed alias's possible references (a condition not known here counts as holding).
	TArray<TArray<int32>> Choices;
	TArray<bool> Reuse;
	for (const FQuestRecord::FAlias& Alias : Record.Aliases)
	{
		if (!Alias.bFromEvent || Alias.IsOptional()) continue;
		if (const FFormKey* Member = StoryEvent->Forms.Find(Alias.EventMember))
		{
			if (Member->IsNull()) return false;
			continue;
		}
		TArray<int32>& Can = Choices.AddDefaulted_GetRef();
		Reuse.Add((Alias.Flags & 0x8) != 0);
		for (int32 i = 0; i < Refs.Num(); ++i)
		{
			if (State->Deleted.Contains(Refs[i]) || (!(Alias.Flags & 0x10) && State->Dead.Contains(Refs[i]))) continue;
			if (ScriptConditions(Alias.Conditions, Refs[i], Quest, true)) Can.Add(i);
		}
		if (Can.IsEmpty()) return false;
	}
	// Each a different reference (unless it allows reuse): a few aliases, a few references, so all ways are tried.
	TArray<bool> Used;
	Used.SetNumZeroed(Refs.Num());
	TFunction<bool(int32)> Assign = [&](int32 k) -> bool
	{
		if (k == Choices.Num()) return true;
		for (const int32 i : Choices[k])
		{
			if (Used[i] && !Reuse[k]) continue;
			const bool bWas = Used[i];
			Used[i] = true;
			if (Assign(k + 1)) return true;
			Used[i] = bWas;
		}
		return false;
	};
	return Assign(0);
}

TOptional<float> UCEScriptSubsystem::StoryEventCondition(const FCondition& C, const FFormKey& Quest)
{
	if (!StoryEvent) return TOptional<float>();
	const uint16 Test = uint16(C.Param1 & 0xFFFF), Member = uint16(C.Param1 >> 16);
	const FFormKey* Form = StoryEvent->Forms.Find(Member);
	const FFormKey Value = Form ? *Form : FFormKey();
	// The second parameter as the form it names (Param2Form resolves it in the record's file).
	const FFormKey Param = C.Param2Form;
	switch (Test)
	{
	case 0: return Value == Param ? 1.f : 0.f;                                             // GetIsID
	case 1:                                                                                  // IsInList
	{
		FRecordData R;
		if (!ReadRecord(Param, R)) return 0.f;
		for (int32 i = 0; i < R.Fields.Num(); ++i)
		{
			if (R.Fields[i].Tag != SmTag("LNAM") || R.Fields[i].Size < 4) continue;
			uint32 Id;
			FMemory::Memcpy(&Id, R.Data.GetData() + R.Fields[i].Offset, 4);
			if (Id && R.ResolveFormId(Id) == Value) return 1.f;
		}
		return 0.f;
	}
	case 2: { const float* V = StoryEvent->Values.Find(Member); return V ? *V : 0.f; }      // GetValue
	case 3:                                                                                  // HasKeyword
	{
		if (Value.IsNull()) return 0.f;
		FCondition K = C;
		K.Function = FormType(Value) == SmTag("LCTN") ? 562 : 560;
		K.Param1 = C.Param2;
		K.Param1Form = Param;
		K.RunOn = 0;
		K.Flags &= ~0x2;
		return ScriptCondition(K, Value, Quest);
	}
	default: return TOptional<float>();
	}
}

void UCEScriptSubsystem::RegisterStoryNatives()
{
	FScriptVM& V = *VM;
	// Keyword.SendStoryEvent(Location akLoc, ObjectReference akRef1, ObjectReference akRef2, int aiValue1, int aiValue2):
	// the script event ('SCPT'), with the keyword as K1. AndWait returns whether a quest started.
	auto Send = [this](FNativeCall& C)
	{
		FCEStoryEvent Event;
		Event.Type = SmTag("SCPT");
		Event.Forms.Add(StoryMember("K1"), FormOf(C.Self));
		Event.Forms.Add(StoryMember("L1"), ArgForm(C, 0));
		Event.Forms.Add(StoryMember("R1"), ArgForm(C, 1));
		Event.Forms.Add(StoryMember("R2"), ArgForm(C, 2));
		Event.Values.Add(StoryMember("V1"), C.Args.Num() > 3 ? float(C.Args[3].AsInt()) : 0.f);
		Event.Values.Add(StoryMember("V2"), C.Args.Num() > 4 ? float(C.Args[4].AsInt()) : 0.f);
		return SendStoryEvent(Event);
	};
	V.RegisterNative(TEXT("Keyword"), TEXT("SendStoryEvent"), [Send](FNativeCall& C) { Send(C); });
	// AndWait: the caller goes on once the started quests' start-up has run (their OnInit and start-up stage
	// fragments, and whatever those start), as in the game, where a script loops sending one event after another.
	V.RegisterNative(TEXT("Keyword"), TEXT("SendStoryEventAndWait"), [this, Send](FNativeCall& C)
	{
		TArray<uint64> Started;
		TArray<uint64>* Was = VM->CollectStarted(&Started);
		const bool bStarted = Send(C);
		VM->CollectStarted(Was);
		if (Was) Was->Append(Started);
		C.Result = FScriptValue::MakeBool(bStarted);
		if (Started.IsEmpty() || !C.StackId) return;
		struct FWait { int32 Left = 0; bool bPending = false; FScriptValue Result; };
		const TSharedRef<FWait> Wait = MakeShared<FWait>();
		Wait->Left = Started.Num();
		Wait->Result = C.Result;
		const uint64 Waiting = C.StackId;
		FScriptVM* Machine = VM.Get();
		for (const uint64 Id : Started)
		{
			Machine->WhenStackDone(Id, [Machine, Wait, Waiting] { if (--Wait->Left == 0 && Wait->bPending) Machine->Resume(Waiting, Wait->Result); });
		}
		Wait->bPending = Wait->Left > 0;
		C.bPending = Wait->bPending;
	});
}

FFormKey UCEScriptSubsystem::ReferenceLocation(const FFormKey& Reference)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!State || !Data || Reference.IsNull()) return FFormKey();
	if (FormType(Reference) == SmTag("LCTN")) return Reference;
	const FFormDatabase& Db = Data->GetDatabase();
	// A placed (created) reference is where it was placed.
	FFormKey Ref = Reference;
	for (int32 Guard = 0; Guard < 8; ++Guard)
	{
		const FFormKey* At = State->CreatedAt.Find(Ref);
		if (!At || At->IsNull()) break;
		Ref = *At;
	}
	// An object that's part of a location says so itself (XLRL: settlement workbenches, map markers). Actors are where they are now.
	if (FormType(Ref) != SmTag("ACHR"))
	{
		FRecordData Own;
		if (ReadRecord(Ref, Own))
		{
			const FFormKey L = Own.GetFormKey(SmTag("XLRL"));
			if (!L.IsNull() && FormType(L) == SmTag("LCTN")) return L;
		}
	}
	const FFormKey Cell = CurrentCellOf(Ref);
	FRecordData R;
	if (ReadRecord(Cell, R))
	{
		const FFormKey L = R.GetFormKey(SmTag("XLCN"));
		if (!L.IsNull()) return L;
	}
	const FFormKey World = Db.GetCellWorld(Cell);
	if (World.IsNull()) return FFormKey();
	if (!State->bExteriorLocations)
	{
		State->bExteriorLocations = true;
		TMap<TPair<FFormKey, FIntPoint>, int32> Depths;
		for (const FFormKey& Location : Db.GetFormsOfType(SmTag("LCTN")))
		{
			FRecordData L;
			if (!ReadRecord(Location, L)) continue;
			int32 Depth = 0;
			{
				FRecordData P;
				for (FFormKey At = L.GetFormKey(SmTag("PNAM")); !At.IsNull() && Depth < 16 && ReadRecord(At, P); At = P.GetFormKey(SmTag("PNAM"))) ++Depth;
			}
			for (int32 i = 0; i < L.Count(SmTag("LCEC")); ++i)
			{
				const TConstArrayView<uint8> B = L.Get(SmTag("LCEC"), i);
				if (B.Num() < 4) continue;
				uint32 WorldId;
				FMemory::Memcpy(&WorldId, B.GetData(), 4);
				const FFormKey In = WorldId ? L.ResolveFormId(WorldId) : FFormKey();
				for (int32 o = 4; o + 4 <= B.Num(); o += 4)
				{
					int16 Y, X;
					FMemory::Memcpy(&Y, B.GetData() + o, 2);
					FMemory::Memcpy(&X, B.GetData() + o + 2, 2);
					const TPair<FFormKey, FIntPoint> Key(In, FIntPoint(X, Y));
					const int32* Had = Depths.Find(Key);
					if (!Had || Depth > *Had)
					{
						Depths.Add(Key, Depth);
						State->ExteriorLocations.Add(Key, Location);
					}
				}
			}
		}
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %d exterior cells have a location"), State->ExteriorLocations.Num());
	}
	// The grid cell: the cell's own, or (a persistent reference, in the world's persistent cell) from its position.
	FIntPoint Grid;
	bool bGrid = Db.GetCellGrid(Cell, Grid);
	if (!bGrid)
	{
		FRecordData Placed;
		float Pos[2];
		if (ReadRecord(Ref, Placed) && Placed.Read(SmTag("DATA"), 0, Pos[0]) && Placed.Read(SmTag("DATA"), 4, Pos[1]))
		{
			Grid = FIntPoint(FMath::FloorToInt(Pos[0] / 4096.f), FMath::FloorToInt(Pos[1] / 4096.f));
			bGrid = true;
		}
	}
	if (bGrid)
	{
		if (const FFormKey* L = State->ExteriorLocations.Find({ World, Grid })) return *L;
	}
	FRecordData W;
	return ReadRecord(World, W) ? W.GetFormKey(SmTag("XLCN")) : FFormKey();
}

FString UCEScriptSubsystem::DescribeWhere(const FFormKey& Reference)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return FString();
	auto Name = [this](const FFormKey& F)
	{
		FRecordData R;
		return F.IsNull() ? FString(TEXT("None")) : FString::Printf(TEXT("%s (%s)"), *F.ToString(), ReadRecord(F, R) ? *R.GetString(SmTag("EDID")) : TEXT("?"));
	};
	const FFormKey Cell = CurrentCellOf(Reference);
	FIntPoint Grid(0, 0);
	const bool bGrid = Data->GetDatabase().GetCellGrid(Cell, Grid);
	FString Out = FString::Printf(TEXT("cell %s%s, world %s; location"), *Name(Cell), bGrid ? *FString::Printf(TEXT(" [%d,%d]"), Grid.X, Grid.Y) : TEXT(""),
		*Name(Data->GetDatabase().GetCellWorld(Cell)));
	FFormKey At = ReferenceLocation(Reference);
	for (int32 Depth = 0; Depth < 16; ++Depth)
	{
		Out += TEXT(" ") + Name(At);
		FRecordData R;
		if (At.IsNull() || !ReadRecord(At, R)) break;
		At = R.GetFormKey(SmTag("PNAM"));
		if (At.IsNull()) break;
		Out += TEXT(" <");
	}
	return Out;
}
