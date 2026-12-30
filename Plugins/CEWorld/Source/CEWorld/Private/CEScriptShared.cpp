// SPDX-License-Identifier: MIT
// Helpers the native files share, quest and alias binding, and events that reach aliases.
#include "CEScriptState.h"
#include "CEScriptIndexes.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Async/ParallelFor.h"
#include "Misc/FileHelper.h"

using namespace CEScript;
using CEScriptDetail::Tag;

static TAutoConsoleVariable<bool> CVarStartQuests(TEXT("ce.Scripts.StartQuests"), true,
	TEXT("Start the quests marked start game enabled when scripts begin (as a new game does)."));

namespace
{
}

TSharedPtr<const FCEGameData> UCEScriptSubsystem::GameData() const
{
	if (State && State->Data)
	{
		// The indexes fills search, built on a worker from the first time scripts see the game data (by the first fill
		// they're ready, or nearly; see CEScriptIndexes.h).
		if (!State->IndexBuild && IsInGameThread()) State->IndexBuild = FCEScriptIndexBuild::Start(State->Data.ToSharedRef());
		return State->Data;
	}
	UCEWorldSubsystem* World = GetWorld() && GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (State) State->Data = Data;
	return Data;
}

static TAutoConsoleVariable<int32> CVarRecordCache(TEXT("ce.Scripts.RecordCache"), 65536,
	TEXT("Records scripts and conditions keep once read (game thread); emptied past this many. 0 = read every time."));

bool UCEScriptSubsystem::ReadRecord(const FFormKey& Form, FRecordData& Out) const
{
	const int32 Limit = CVarRecordCache.GetValueOnAnyThread();
	if (Limit <= 0 || !IsInGameThread())
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || Form.IsNull()) return false;
		FString Error;
		return Data->GetDatabase().Read(Form, Out, Error);
	}
	const TSharedPtr<const FRecordData> Kept = SharedRecord(Form);
	if (!Kept) return false;
	Out = *Kept;
	return true;
}

TSharedPtr<const FRecordData> UCEScriptSubsystem::SharedRecord(const FFormKey& Form) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Form.IsNull()) return nullptr;
	const int32 Limit = CVarRecordCache.GetValueOnAnyThread();
	FString Error;
	if (Limit <= 0 || !IsInGameThread())
	{
		const TSharedPtr<FRecordData> Read = MakeShared<FRecordData>();
		if (!Data->GetDatabase().Read(Form, *Read, Error)) return nullptr;
		return Read;
	}
	if (RecordCacheData.Pin() != Data)
	{
		// New game data: nothing read from the old one holds (the kept placements were decoded from those records).
		RecordCache.Reset();
		Placements.Reset();
		RecordCacheData = Data;
	}
	if (const TSharedPtr<const FRecordData>* Kept = RecordCache.Find(Form)) return *Kept;
	const TSharedPtr<FRecordData> Read = MakeShared<FRecordData>();
	if (!Data->GetDatabase().Read(Form, *Read, Error)) return nullptr;
	if (RecordCache.Num() >= Limit) RecordCache.Reset();
	RecordCache.Add(Form, Read);
	return Read;
}

int32 UCEScriptSubsystem::SexOf(const FFormKey& BaseOrPlayer) const
{
	// The player's record says male whatever was chosen at the mirror (scripts pick the spouse by it).
	if (IsPlayerReference(BaseOrPlayer) || BaseOrPlayer == FFormKey(FName(TEXT("Fallout4.esm")), 0x7))
	{
		FCEAppearance Look;
		if (ReadAppearance && ReadAppearance(ActingPlayer(), Look)) return Look.bFemale ? 1 : 0;
	}
	FRecordData R;
	uint32 Flags = 0;
	return ReadRecord(BaseOrPlayer, R) && R.Read(Tag("ACBS"), 0, Flags) ? int32(Flags & 0x1) : 0;
}

uint32 UCEScriptSubsystem::FormType(const FFormKey& Form) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	const FFormDatabase::FLocation* Where = Data && !Form.IsNull() ? Data->GetDatabase().Find(Form) : nullptr;
	return Where ? Where->Type : 0;
}

FScriptValue UCEScriptSubsystem::FormValue(const FFormKey& Form, FName Type)
{
	if (Form.IsNull() || !VM) return FScriptValue();
	const uint32 Kind = FormType(Form);
	if (Kind == Tag("QUST")) BindForm(Form);
	const TSharedRef<FScriptGameObject> Obj = GetObject(Form);
	// Forms the engine itself defines have no record (actor values such as Aggression and Suspicious, 0x2BC and 0x2EC):
	// they're what the property says they are.
	if (Kind == 0 && !Type.IsNone() && Obj->NativeClass == TEXT("Form")) Obj->NativeClass = Type;
	const FName As = Type.IsNone() ? FName(TEXT("Form")) : Type;
	FScriptValue Out = FScriptValue::MakeObject(VM->InstanceAs(Obj, As));
	// Cast to its own script (a perk's, a magic effect's, a reference's in a cell not loaded yet): attached first if
	// it wasn't (RealHandcuffs' pose perk property was None).
	if (Out.IsNone() && Kind != 0 && State && !State->BoundForms.Contains(Form) && !Bound.Contains(Form))
	{
		if (Kind == Tag("REFR") || Kind == Tag("ACHR")) BindReference(Form);
		else BindForm(Form);
		Out = FScriptValue::MakeObject(VM->InstanceAs(Obj, As));
	}
	return Out;
}

FFormKey UCEScriptSubsystem::ArgForm(const FNativeCall& Call, int32 Index) const
{
	return Call.Args.IsValidIndex(Index) ? FormOf(Call.Args[Index].Object) : FFormKey();
}

FCEQuests* UCEScriptSubsystem::GetQuests() const { return State ? State->Quests.Get() : nullptr; }

uint32 UCEScriptSubsystem::GetFactionGeneration() const
{
	return FactionGeneration + (State && State->Quests ? State->Quests->GetHoldGeneration() : 0);
}

int32 UCEScriptSubsystem::AliasFactionRank(const FFormKey& Reference, const FFormKey& Faction)
{
	FCEQuests* Quests = GetQuests();
	if (!Quests || Faction.IsNull()) return -2;
	for (const TPair<FFormKey, int32>& Held : Quests->AliasesHolding(Reference))
	{
		const FQuestRecord* Record = Quests->IsRunning(Held.Key) ? QuestRecord(Held.Key) : nullptr;
		const FQuestRecord::FAlias* Alias = Record ? Record->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
		if (Alias && Alias->Factions.Contains(Faction)) return 0;
	}
	return -2;
}

uint32 UCEScriptSubsystem::AliasFlagsOf(const FFormKey& Reference)
{
	FCEQuests* Quests = GetQuests();
	if (!Quests || Reference.IsNull()) return 0;
	uint32 Flags = 0;
	for (const TPair<FFormKey, int32>& Held : Quests->AliasesHolding(Reference))
	{
		const FQuestRecord* Record = Quests->IsRunning(Held.Key) ? QuestRecord(Held.Key) : nullptr;
		const FQuestRecord::FAlias* Alias = Record ? Record->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
		if (Alias) Flags |= Alias->Flags;
	}
	return Flags;
}

bool UCEScriptSubsystem::IsQuestItemCarried(const FFormKey& Holder, const FFormKey& Base)
{
	FCEQuests* Quests = GetQuests();
	if (!Quests || !State || Base.IsNull()) return false;
	bool bQuestItem = false;
	Quests->ForEachHeld([&](const FFormKey& Target, const TArray<TPair<FFormKey, int32>>& By)
	{
		if (bQuestItem || ReferenceBase(Target) != Base) return;
		// Carried: put in that inventory, or taken from the world (picked up references are disabled, held by no one).
		const FFormKey* In = State->InContainer.Find(Target);
		if (In ? *In != Holder : !IsDisabled(Target)) return;
		for (const TPair<FFormKey, int32>& Held : By)
		{
			const FQuestRecord* Record = Quests->IsRunning(Held.Key) ? QuestRecord(Held.Key) : nullptr;
			const FQuestRecord::FAlias* Alias = Record ? Record->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
			if (Alias && (Alias->Flags & 0x4)) { bQuestItem = true; return; }
		}
	});
	return bQuestItem;
}

void UCEScriptSubsystem::ForEachLooseReference(TFunctionRef<void(const FFormKey& Reference, const FFormKey& Base, const FPlacement& At)> Visit) const
{
	if (!State) return;
	TSet<FFormKey> Seen;
	auto Offer = [&](const FFormKey& Reference)
	{
		if (Seen.Contains(Reference) || IsDisabled(Reference) || State->Deleted.Contains(Reference) || State->InContainer.Contains(Reference)) return;
		Seen.Add(Reference);
		FPlacement At;
		if (!FindReference(Reference, At)) return;
		Visit(Reference, ReferenceBase(Reference), At);
	};
	for (const TPair<FFormKey, FFormKey>& C : State->Created) Offer(C.Key);
	for (const TPair<FFormKey, FPlacement>& M : State->Moved) Offer(M.Key);
}

void UCEScriptSubsystem::GetFactionChanges(const FFormKey& Reference, TArray<FFormKey>& OutAdded, TArray<FFormKey>& OutRemoved)
{
	OutAdded.Reset();
	OutRemoved.Reset();
	if (!State) return;
	if (const TMap<FFormKey, int32>* Set = State->FactionRanks.Find(Reference))
	{
		for (const TPair<FFormKey, int32>& F : *Set) (F.Value >= 0 ? OutAdded : OutRemoved).AddUnique(F.Key);
	}
	FCEQuests* Quests = GetQuests();
	if (!Quests) return;
	for (const TPair<FFormKey, int32>& Held : Quests->AliasesHolding(Reference))
	{
		const FQuestRecord* Record = Quests->IsRunning(Held.Key) ? QuestRecord(Held.Key) : nullptr;
		const FQuestRecord::FAlias* Alias = Record ? Record->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
		if (!Alias) continue;
		for (const FFormKey& F : Alias->Factions) if (!OutRemoved.Contains(F)) OutAdded.AddUnique(F);
	}
}

const FQuestRecord* UCEScriptSubsystem::QuestRecord(const FFormKey& Quest)
{
	if (!State || Quest.IsNull()) return nullptr;
	if (const TSharedPtr<FQuestRecord>* Found = State->QuestRecords.Find(Quest)) return Found->Get();
	TSharedPtr<FQuestRecord> Record;
	FRecordData R;
	if (FormType(Quest) == Tag("QUST") && ReadRecord(Quest, R))
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FLoadOrder::FEntry* Plugin = Data ? Data->GetLoadOrder().Find(R.Plugin) : nullptr;
		Record = MakeShared<FQuestRecord>();
		if (!CEData::DecodeQuest(R, Plugin && Plugin->Header.IsLocalized(), *Record)) Record.Reset();
		TSharedPtr<FScriptData> Scripts = MakeShared<FScriptData>();
		CEData::DecodeScripts(R, *Scripts);
		State->QuestScripts.Add(Quest, Scripts);
	}
	State->QuestRecords.Add(Quest, Record);
	return Record.Get();
}

FString UCEScriptSubsystem::GetQuestText(const FFormKey& Quest, int32 Objective) const
{
	const TSharedPtr<FQuestRecord>* Record = State ? State->QuestRecords.Find(Quest) : nullptr;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Record || !*Record || !Data) return FString();
	const FRecordText* Text = &(*Record)->Name;
	if (Objective != INDEX_NONE)
	{
		const FQuestRecord::FObjective* O = (*Record)->FindObjective(Objective);
		if (!O) return FString();
		Text = &O->Text;
	}
	return ExpandQuestText(Quest, Text->Id ? Data->GetLocalizedString(Quest.Plugin, Text->Id) : Text->Inline);
}

FString UCEScriptSubsystem::ExpandQuestText(const FFormKey& Quest, const FString& Text) const
{
	int32 Open = Text.Find(TEXT("<"));
	if (Open == INDEX_NONE) return Text;
	const TSharedPtr<const FCEGameData> Data = GameData();
	const TSharedPtr<FQuestRecord>* Record = State ? State->QuestRecords.Find(Quest) : nullptr;
	FString Out;
	int32 From = 0;
	while (Open != INDEX_NONE)
	{
		const int32 Close = Text.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Open);
		if (Close == INDEX_NONE) break;
		Out += Text.Mid(From, Open - From);
		const FString Token = Text.Mid(Open + 1, Close - Open - 1);
		FString Key, Name;
		FString Value;
		bool bDone = false;
		if (Data && Token.Split(TEXT("="), &Key, &Name))
		{
			if (Key.StartsWith(TEXT("Alias"), ESearchCase::IgnoreCase) && Record && *Record && State->Quests)
			{
				for (const FQuestRecord::FAlias& A : (*Record)->Aliases)
				{
					if (!A.Name.Equals(Name, ESearchCase::IgnoreCase)) continue;
					const FFormKey Filled = State->Quests->GetAlias(Quest, A.Id);
					if (!Filled.IsNull())
					{
						Value = Data->GetDisplayName(A.Kind == FQuestRecord::FAlias::EKind::Location ? Filled : ReferenceBase(Filled));
						bDone = true;
					}
					break;
				}
			}
			else if (Key.StartsWith(TEXT("Token"), ESearchCase::IgnoreCase) && State)
			{
				// AddTextReplacementData(label, form): the form's name; Token.ValueInt / Token.Value: a global's value.
				if (const FFormKey* Form = State->TextTokens.Find(Name.ToLower()))
				{
					if (Key.Equals(TEXT("Token.ValueInt"), ESearchCase::IgnoreCase)) Value = FString::FromInt(FMath::RoundToInt(GlobalValue(*Form)));
					else if (Key.Equals(TEXT("Token.Value"), ESearchCase::IgnoreCase)) Value = FString::SanitizeFloat(GlobalValue(*Form));
					else Value = Data->GetDisplayName(*Form);
					bDone = true;
				}
			}
			else if (Key.Equals(TEXT("Global"), ESearchCase::IgnoreCase))
			{
				const FFormKey Global = Data->GetDatabase().FindByEditorId(Tag("GLOB"), Name);
				if (!Global.IsNull())
				{
					Value = FString::FromInt(FMath::RoundToInt(GlobalValue(Global)));
					bDone = true;
				}
			}
		}
		Out += bDone ? Value : Text.Mid(Open, Close - Open + 1);
		From = Close + 1;
		Open = Text.Find(TEXT("<"), ESearchCase::CaseSensitive, ESearchDir::FromStart, From);
	}
	return Out + Text.Mid(From);
}

float UCEScriptSubsystem::GlobalValue(const FFormKey& Global) const
{
	// The clock's globals are the world clock's (GameHour 0x38, GameDaysPassed 0x39).
	static const FName Fallout4(TEXT("Fallout4.esm"));
	if (WorldGameHour && Global.Plugin == Fallout4 && (Global.LocalId == 0x38 || Global.LocalId == 0x39))
	{
		const double Hours = WorldGameHour();
		return Global.LocalId == 0x38 ? float(FMath::Fmod(Hours, 24.0)) : float(Hours / 24.0);
	}
	if (!State) return 0.f;
	if (const float* Set = State->Globals.Find(Global)) return *Set;
	FRecordData R;
	float Value = 0.f;
	if (ReadRecord(Global, R)) R.Read(Tag("FLTV"), 0, Value);
	State->Globals.Add(Global, Value);
	return Value;
}

void UCEScriptSubsystem::SetGlobalValue(const FFormKey& Global, float Value)
{
	static const FName Fallout4(TEXT("Fallout4.esm"));
	if (WorldGameHour && SetWorldGameHour && Global.Plugin == Fallout4 && (Global.LocalId == 0x38 || Global.LocalId == 0x39))
	{
		// GameHour: the hour of today (past 24: into the days after, as a sleep or wait script adds hours);
		// GameDaysPassed: the whole clock.
		const double Now = WorldGameHour();
		const double Hours = Global.LocalId == 0x38 ? FMath::FloorToDouble(Now / 24.0) * 24.0 + FMath::Max(0.0, double(Value)) : FMath::Max(0.0, double(Value)) * 24.0;
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s set to %.3f: the world clock goes from %.2f to %.2f hours"), Global.LocalId == 0x38 ? TEXT("GameHour") : TEXT("GameDaysPassed"), Value, Now, Hours);
		SetWorldGameHour(Hours);
		// Forward: the time passes for scripts too (game-time timers and waits come due, as after waiting).
		if (VM && Hours > Now) VM->SetGameHours(VM->GetGameHours() + (Hours - Now));
		return;
	}
	if (State) State->Globals.Add(Global, Value);
}

FFormKey UCEScriptSubsystem::ReferenceBase(const FFormKey& Reference) const
{
	if (State)
	{
		if (const FFormKey* Created = State->Created.Find(Reference)) return *Created;
	}
	if (IsPlayerReference(Reference))
	{
		static const FFormKey PlayerBase(FName(TEXT("Fallout4.esm")), 0x7);
		return PlayerBase;
	}
	// (The kept record itself, not a copy: scripts' searches ask this of every loaded reference.)
	const TSharedPtr<const FRecordData> R = SharedRecord(Reference);
	return R ? R->GetFormKey(Tag("NAME")) : FFormKey();
}

FString UCEScriptSubsystem::GetGameSettingString(const FString& Name) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return FString();
	FRecordData R;
	return ReadRecord(Data->GetDatabase().FindByEditorId(Tag("GMST"), Name), R) ? Data->GetText(R, Tag("DATA")) : FString();
}

TArray<FCEJournalQuest> UCEScriptSubsystem::GetJournal() const
{
	TArray<FCEJournalQuest> Out;
	if (!State || !State->Quests) return Out;
	const FCEQuests& Quests = *State->Quests;
	for (int32 i = State->Journal.Num() - 1; i >= 0; --i)
	{
		const FFormKey& Quest = State->Journal[i];
		const TSharedPtr<FQuestRecord>* Record = State->QuestRecords.Find(Quest);
		if (!Record || !*Record) continue;
		FCEJournalQuest& Q = Out.AddDefaulted_GetRef();
		Q.Quest = Quest;
		Q.Name = GetQuestText(Quest);
		if (const FString* Log = State->QuestLog.Find(Quest)) Q.Description = *Log;
		Q.Type = (*Record)->Type;
		Q.bCompleted = Quests.IsCompleted(Quest);
		Q.bFailed = Quests.IsFailed(Quest);
		for (const FQuestRecord::FObjective& O : (*Record)->Objectives)
		{
			using EObjective = FCEQuests::EObjective;
			if (!Quests.GetObjective(Quest, O.Index, EObjective::Displayed)) continue;
			Q.Objectives.Add({ O.Index, GetQuestText(Quest, O.Index), Quests.GetObjective(Quest, O.Index, EObjective::Completed),
				Quests.GetObjective(Quest, O.Index, EObjective::Failed) });
		}
		Q.Objectives.Sort([](const FCEJournalQuest::FObjective& A, const FCEJournalQuest::FObjective& B) { return A.Index < B.Index; });
	}
	return Out;
}

TSharedRef<FScriptGameObject> UCEScriptSubsystem::AliasObject(const FFormKey& Quest, int32 Alias)
{
	const TPair<FFormKey, int32> Key(Quest, Alias);
	if (const TSharedPtr<FScriptGameObject>* Found = State->AliasObjects.Find(Key)) return Found->ToSharedRef();
	TSharedRef<FScriptGameObject> Obj = MakeShared<FScriptGameObject>();
	Obj->HostId = NextHostId++;
	Obj->NativeClass = TEXT("ReferenceAlias");
	if (const FQuestRecord* Record = QuestRecord(Quest))
	{
		if (const FQuestRecord::FAlias* A = Record->FindAlias(Alias))
		{
			Obj->NativeClass = A->Kind == FQuestRecord::FAlias::EKind::Location ? FName(TEXT("LocationAlias"))
				: A->Kind == FQuestRecord::FAlias::EKind::Collection ? FName(TEXT("RefCollectionAlias")) : FName(TEXT("ReferenceAlias"));
		}
	}
	State->AliasObjects.Add(Key, Obj);
	State->AliasOfHost.Add(Obj->HostId, Key);
	return Obj;
}

TPair<FFormKey, int32> UCEScriptSubsystem::AliasOf(const TSharedPtr<FScriptInstance>& Instance) const
{
	const TSharedPtr<FScriptGameObject> Owner = Instance ? Instance->Owner.Pin() : nullptr;
	const TPair<FFormKey, int32>* Found = Owner && State ? State->AliasOfHost.Find(Owner->HostId) : nullptr;
	return Found ? *Found : TPair<FFormKey, int32>(FFormKey(), INDEX_NONE);
}

namespace
{
	/** Attaches scripts (without their property values: see BindForm). */
	void AttachAll(FScriptVM& VM, const TSharedRef<FScriptGameObject>& Obj, const TArray<FScriptAttachment>& Scripts, FCEScriptState& State)
	{
		for (const FScriptAttachment& S : Scripts)
		{
			if (S.IsRemoved() || S.ScriptName.IsEmpty()) continue;
			const FName Name(*S.ScriptName);
			if (Obj->Scripts.ContainsByPredicate([Name](const TSharedPtr<FScriptInstance>& I) { return I->Class && I->Class->Name == Name; })) continue;
			if (VM.Attach(Obj, Name)) State.PendingProperties.Add({ Obj, S });
		}
	}
}

void UCEScriptSubsystem::BindForm(const FFormKey& Form)
{
	if (!VM || !State || Form.IsNull()) return;
	// Attach first, everywhere, then set properties: property values name other quests (often in cycles), which must
	// have their scripts attached to be cast to them. So nested calls (from ToValue) only attach; the outermost call
	// sets the properties queued meanwhile.
	if (!State->BoundForms.Contains(Form))
	{
		State->BoundForms.Add(Form);
		if (FormType(Form) == Tag("QUST"))
		{
			QuestRecord(Form);
			const TSharedPtr<FScriptData> Scripts = State->QuestScripts.FindRef(Form); // (shared: the map may grow below)
			if (Scripts)
			{
				TArray<FScriptAttachment> All = Scripts->Scripts;
				if (!Scripts->FragmentScript.ScriptName.IsEmpty()) All.Add(Scripts->FragmentScript);
				AttachAll(*VM, GetObject(Form), All, *State);
				for (const TPair<int32, TArray<FScriptAttachment>>& Alias : Scripts->AliasScripts)
				{
					AttachAll(*VM, AliasObject(Form, Alias.Key), Alias.Value, *State);
				}
			}
		}
		else
		{
			// A created reference has its base's scripts.
			const FFormKey* Base = State->Created.Find(Form);
			FRecordData R;
			FScriptData Scripts;
			if (ReadRecord(Base ? *Base : Form, R) && CEData::DecodeScripts(R, Scripts))
			{
				if (!Scripts.FragmentScript.ScriptName.IsEmpty()) Scripts.Scripts.Add(Scripts.FragmentScript);
				AttachAll(*VM, GetObject(Form), Scripts.Scripts, *State);
			}
		}
	}
	if (State->bSettingProperties) return;
	State->bSettingProperties = true;
	while (State->PendingProperties.Num())
	{
		const FCEScriptState::FPendingProperties Item = State->PendingProperties.Pop(EAllowShrinking::No);
		const TSharedPtr<FScriptInstance> Instance = VM->InstanceAs(Item.Object.ToSharedRef(), FName(*Item.Script.ScriptName));
		if (!Instance) continue;
		for (const FScriptProperty& P : Item.Script.Properties)
		{
			if (P.Flags == 3) continue;
			const FName PropName(*P.Name);
			FName Type = NAME_None;
			for (const FScriptClass* C = Instance->Class; C && Type.IsNone(); C = C->Parent)
			{
				if (const FScriptClass::FProperty* Prop = C->Properties.Find(PropName)) Type = Prop->Pex->Type;
			}
			VM->SetPropertyInitial(Instance, PropName, ToValue(P.Value, Type));
		}
	}
	State->bSettingProperties = false;
}

TArray<FScriptValue> UCEScriptSubsystem::AliasEventArgs(const FScriptGameObject& Alias, const FFormKey& Reference, const TArray<FScriptValue>& Args)
{
	// A reference collection's events say which of its references sent them, first (OnDeath(akSenderRef, akKiller)).
	if (Alias.NativeClass != FName(TEXT("RefCollectionAlias"))) return Args;
	TArray<FScriptValue> Full;
	Full.Reserve(Args.Num() + 1);
	Full.Add(FormValue(Reference, TEXT("ObjectReference")));
	Full.Append(Args);
	return Full;
}

void UCEScriptSubsystem::SendRefEvent(const FFormKey& Reference, FName Event, TArray<FScriptValue> Args)
{
	if (!VM) return;
	if (const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Reference); Obj && (*Obj)->Scripts.Num())
	{
		VM->SendEvent(Obj->ToSharedRef(), Event, Args);
	}
	else if (Obj)
	{
		VM->SendRemoteEvent(Obj->ToSharedRef(), Event, Args);
	}
	if (!State || !State->Quests) return;
	for (const TPair<FFormKey, int32>& Holder : State->Quests->AliasesHolding(Reference))
	{
		if (const TSharedPtr<FScriptGameObject>* Alias = State->AliasObjects.Find(Holder); Alias && (*Alias)->Scripts.Num())
		{
			VM->SendEvent(Alias->ToSharedRef(), Event, AliasEventArgs(**Alias, Reference, Args));
		}
	}
}

bool UCEScriptSubsystem::LocateReference(const FFormKey& Reference, FPlacement& Out) const
{
	auto Character = [this, &Reference](FPlacement& P) { return LocateCharacter && LocateCharacter(Reference, P); };
	auto Moved = [this, &Reference](FPlacement& P)
	{
		const FPlacement* At = State ? State->Moved.Find(Reference) : nullptr;
		if (!At) return false;
		P = *At;
		if (const FGlide* G = Glides.Find(Reference); G && GetWorld())
		{
			P = CEWorld::GlidePlacement(G->From, G->To, float((GetWorld()->GetTimeSeconds() - G->Start) / FMath::Max(G->Seconds, 0.01f)));
		}
		return true;
	};
	auto Record = [this, &Reference](FPlacement& P) { return RecordPlacement(Reference, P); };
	return FCEScriptPlacements::LocateInOrder(Character, Moved, Record, Out);
}

bool UCEScriptSubsystem::RecordPlacement(const FFormKey& Reference, FPlacement& Out) const
{
	const TSharedPtr<const FRecordData> R = SharedRecord(Reference);
	if (!R) return false;
	const int32 Limit = CVarRecordCache.GetValueOnAnyThread();
	if (Limit > 0 && IsInGameThread()) return Placements.Locate(Reference, R, Limit, Out);
	FPlacedReference Placed;
	if (!CEData::DecodeReference(*R, Placed)) return false;
	Out = Placed.Placement;
	return true;
}

FVector UCEScriptSubsystem::GetReferenceOrigin(const FFormKey& Reference) const
{
	const UGameInstance* Instance = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
	const UCEWorldSubsystem* Places = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!Places) return FVector::ZeroVector;
	if (const FFormKey* Moved = MovedCells.Find(Reference); Moved && !Moved->IsNull() && Places->GetCellSlot(*Moved)) return Places->GetCellOrigin(*Moved);
	if (FVector Body; LocateCharacterBody && LocateCharacterBody(Reference, Body)) return CEWorld::AreaOrigin(CEWorld::AreaSlotAt(Body));
	if (const TSharedPtr<const FCEGameData> Data = GameData())
	{
		const FFormKey Cell = Data->GetDatabase().GetReferenceCell(Reference);
		if (!Cell.IsNull()) return Places->GetCellOrigin(Cell);
	}
	return FVector::ZeroVector;
}

const UCEScriptSubsystem::FEnableInfo& UCEScriptSubsystem::EnableInfo(const FFormKey& Reference) const
{
	if (const FEnableInfo* Found = EnableInfos.Find(Reference)) return *Found;
	FEnableInfo Info;
	FRecordData R;
	FPlacedReference Placed;
	if (ReadRecord(Reference, R) && CEData::DecodeReference(R, Placed))
	{
		// (With an enable parent, its own "initially disabled" is ignored: the parent decides.)
		Info.bStartsDisabled = (Placed.bInitiallyDisabled && Placed.EnableParent.IsNull()) || Placed.bDeleted;
		Info.Parent = Placed.EnableParent;
		Info.bOpposite = Placed.bEnableParentOpposite;
	}
	Info.bStartsDisabled |= CEData::IsStartDisabled(Reference);
	return EnableInfos.Add(Reference, Info);
}

bool UCEScriptSubsystem::IsDisabled(const FFormKey& Reference) const
{
	FFormKey At = Reference;
	bool bFlip = false; // an odd number of "opposite" links so far
	for (int32 Depth = 0; Depth < 32 && !At.IsNull(); ++Depth)
	{
		if (IsPlayerReference(At)) return bFlip; // the player is always enabled
		const bool* Override = EnableOverrides.Find(At);
		const FEnableInfo& Info = EnableInfo(At);
		if (Override ? !*Override : Info.bStartsDisabled) return !bFlip;
		if (Info.Parent.IsNull()) return bFlip;
		bFlip ^= Info.bOpposite;
		At = Info.Parent;
	}
	return bFlip; // loops (bad data): as if enabled
}

void UCEScriptSubsystem::SetEnabled(const FFormKey& Reference, bool bEnabled)
{
	if (bInCharGen) CharGenTouched.Add(Reference);
	SetEnabledImpl(Reference, bEnabled, true);
}

void UCEScriptSubsystem::ApplyHostEnable(const FFormKey& Reference, bool bEnabled)
{
	SetEnabledImpl(Reference, bEnabled, false);
}

void UCEScriptSubsystem::SetEnabledImpl(const FFormKey& Reference, bool bEnabled, bool bHere)
{
	if (Reference.IsNull()) return;
	// What follows it (its enable children, theirs...) and how each is now, to tell the cells what changed.
	TArray<FFormKey> Affected{ Reference };
	for (int32 i = 0; i < Affected.Num() && Affected.Num() < 4096; ++i)
	{
		if (const TArray<FFormKey>* Children = EnableChildren.Find(Affected[i]))
		{
			for (const FFormKey& Child : *Children) Affected.AddUnique(Child);
		}
	}
	TArray<bool> Before;
	for (const FFormKey& R : Affected) Before.Add(IsDisabled(R));
	EnableOverrides.Add(Reference, bEnabled);
	if (bHere) OnEnableOverride.Broadcast(Reference, bEnabled);
	for (int32 i = 0; i < Affected.Num(); ++i)
	{
		const bool bNowDisabled = IsDisabled(Affected[i]);
		if (bNowDisabled == Before[i]) continue;
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s %s%s"), *Affected[i].ToString(), bNowDisabled ? TEXT("disabled") : TEXT("enabled"),
			i ? *FString::Printf(TEXT(" (enable parent %s)"), *Reference.ToString()) : TEXT(""));
		OnEnableChanged.Broadcast(Affected[i], !bNowDisabled);
		// Enabled in a loaded cell: its 3D loads now, so its scripts (and its aliases') hear OnLoad.
		static const IConsoleVariable* OnLoadWhenEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Scripts.OnLoadWhenEnabled"));
		if (bHere && !bNowDisabled && State && (!OnLoadWhenEnabled || OnLoadWhenEnabled->GetBool()))
		{
			for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells)
			{
				if (!Cell.Value.Contains(Affected[i])) continue;
				SendRefEvent(Affected[i], TEXT("OnLoad"));
				break;
			}
		}
	}
}

TArray<UCEScriptSubsystem::FCreatedObject> UCEScriptSubsystem::GetCreatedObjects() const
{
	TArray<FCreatedObject> Out;
	if (!State) return Out;
	for (const TPair<FFormKey, FFormKey>& Created : State->Created)
	{
		if (State->Deleted.Contains(Created.Key) || State->InContainer.Contains(Created.Key) || State->WorkshopPlaced.Contains(Created.Key) || IsDisabled(Created.Key)) continue;
		FRecordData R;
		if (!ReadRecord(Created.Value, R) || R.Type == CEData::MakeTag("NPC_") || R.Type == CEData::MakeTag("LVLN")) continue;
		// Its space: as noted when made or moved (older saves: its creator's record's cell).
		FFormKey Space;
		if (const FFormKey* In = State->PlacedIn.Find(Created.Key)) Space = *In;
		else if (const FFormKey* At = State->CreatedAt.Find(Created.Key); At && ReferenceBase(*At) != FFormKey() && !IsPlayerReference(*At))
		{
			if (const TSharedPtr<const FCEGameData> Data = GameData())
			{
				Space = Data->GetDatabase().GetReferenceCell(*At);
				const FFormKey World = Space.IsNull() ? FFormKey() : Data->GetDatabase().GetCellWorld(Space);
				if (!World.IsNull()) Space = World;
			}
		}
		if (Space.IsNull()) continue;
		FCreatedObject& O = Out.AddDefaulted_GetRef();
		O.Reference = Created.Key;
		O.Base = Created.Value;
		O.Space = Space;
		if (!GetMovedPlacement(Created.Key, O.Placement)) Out.Pop();
	}
	return Out;
}

TArray<TPair<FFormKey, FFormKey>> UCEScriptSubsystem::GetCreatedActors() const
{
	TArray<TPair<FFormKey, FFormKey>> Out;
	if (!State) return Out;
	for (const TPair<FFormKey, FFormKey>& Created : State->Created)
	{
		if (State->Deleted.Contains(Created.Key) || IsDisabled(Created.Key)) continue;
		FRecordData R;
		if (!ReadRecord(Created.Value, R) || (R.Type != CEData::MakeTag("NPC_") && R.Type != CEData::MakeTag("LVLN"))) continue;
		Out.Emplace(Created.Key, Created.Value);
	}
	return Out;
}

void UCEScriptSubsystem::NotifyCreatedActorLoaded(const FFormKey& Reference, bool bLoaded)
{
	if (!State || !State->Created.Contains(Reference) || !EnsureVM()) return;
	SendRefEvent(Reference, bLoaded ? TEXT("OnLoad") : TEXT("OnUnload"));
}

void UCEScriptSubsystem::NotifyPower(const FFormKey& Reference, bool bPowered)
{
	if (!State || !EnsureVM()) return;
	// (The generator isn't told: none of the game's power scripts read it.)
	if (bPowered) SendRefEvent(Reference, TEXT("OnPowerOn"), { FScriptValue() });
	else SendRefEvent(Reference, TEXT("OnPowerOff"));
}

void UCEScriptSubsystem::NotifyObjectLoaded(const FFormKey& Reference, bool bLoaded)
{
	NotifyPclEvent(EPclEvent::LoadUnload, Reference, FFormKey(), FFormKey(), bLoaded ? 1 : 0);
	if (!State || !EnsureVM() || (bLoaded && IsDisabled(Reference))) return;
	SendRefEvent(Reference, bLoaded ? TEXT("OnLoad") : TEXT("OnUnload"));
}

void UCEScriptSubsystem::SetReferencePlacement(const FFormKey& Reference, const FPlacement& To)
{
	if (State) State->Moved.Add(Reference, To);
}

void UCEScriptSubsystem::NotePlacedIn(const FFormKey& Reference, const FFormKey& At)
{
	if (!State || !State->Created.Contains(Reference)) return;
	const TSharedPtr<const FCEGameData> Data = GameData();
	const FFormKey Cell = At.IsNull() || !Data ? FFormKey() : CurrentCellOf(At);
	const FFormKey World = Cell.IsNull() ? FFormKey() : Data->GetDatabase().GetCellWorld(Cell);
	if (Cell.IsNull()) State->PlacedIn.Remove(Reference);
	else State->PlacedIn.Add(Reference, World.IsNull() ? Cell : World);
}

FFormKey UCEScriptSubsystem::CreateReference(const FFormKey& Base, const FFormKey& At)
{
	if (!State || Base.IsNull()) return FFormKey();
	const FFormKey Created(FName(TEXT("<runtime>")), State->NextCreated++);
	State->Created.Add(Created, Base);
	FPlacement Where;
	if (!At.IsNull() && LocateReference(At, Where)) State->Moved.Add(Created, Where);
	if (!At.IsNull()) State->CreatedAt.Add(Created, At);
	NotePlacedIn(Created, At);
	BindForm(Created);
	if (const FPlacement* Placed = State->Moved.Find(Created)) MoveTriggerIfAny(Created, *Placed);
	return Created;
}

FFormKey UCEScriptSubsystem::LatestCreatedOf(const FFormKey& Base) const
{
	FFormKey Best;
	if (State) for (const TPair<FFormKey, FFormKey>& C : State->Created) if (C.Value == Base && (Best.IsNull() || C.Key.LocalId > Best.LocalId)) Best = C.Key;
	return Best;
}

FFormKey UCEScriptSubsystem::PlaceReferenceAt(const FFormKey& Base, const FVector& Position, const FFormKey& Near)
{
	if (!State || Base.IsNull() || Near.IsNull()) return FFormKey();
	FPlacement Where;
	if (!LocateReference(Near, Where)) return FFormKey();
	Where.Position = CEWorld::ToGamePosition(Position - GetReferenceOrigin(Near));
	Where.Rotation = FVector3f::ZeroVector;
	const FFormKey Created(FName(TEXT("<runtime>")), State->NextCreated++);
	State->Created.Add(Created, Base);
	State->Moved.Add(Created, Where);
	State->CreatedAt.Add(Created, Near);
	NotePlacedIn(Created, Near);
	BindForm(Created);
	MoveTriggerIfAny(Created, Where);
	return Created;
}

void UCEScriptSubsystem::SendInventoryEvent(const FFormKey& Reference, FName Event, const FFormKey& Item, TArray<FScriptValue> Args)
{
	if (!VM || !State) return;
	// Filters: the item itself, a form list holding it, or a keyword it has.
	auto Matches = [this, &Item](const FFormKey& Filter)
	{
		if (Filter.IsNull() || Filter == Item) return true;
		FRecordData R;
		if (!ReadRecord(Filter, R)) return false;
		if (R.Type == Tag("FLST"))
		{
			for (int32 i = 0; i < R.Count(Tag("LNAM")); ++i)
			{
				uint32 Id = 0;
				if (R.Read(Tag("LNAM"), 0, Id, i) && R.ResolveFormId(Id) == Item) return true;
			}
			return false;
		}
		if (R.Type != Tag("KYWD")) return false;
		FRecordData ItemRecord;
		if (!ReadRecord(Item, ItemRecord)) return false;
		const TConstArrayView<uint8> K = ItemRecord.Get(Tag("KWDA"));
		for (int32 o = 0; o + 4 <= K.Num(); o += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, K.GetData() + o, 4);
			if (ItemRecord.ResolveFormId(Id) == Filter) return true;
		}
		return false;
	};
	auto Deliver = [&](const TSharedPtr<FScriptGameObject>& Obj)
	{
		if (!Obj) return;
		for (const TSharedPtr<FScriptInstance>& Instance : TArray<TSharedPtr<FScriptInstance>>(Obj->Scripts))
		{
			const TArray<FFormKey>* Filters = State->InventoryFilters.Find({ Obj->HostId, Instance->Class->Name });
			if (Filters && Filters->ContainsByPredicate(Matches)) VM->Call(Instance, Event, AliasEventArgs(*Obj, Reference, Args));
		}
	};
	Deliver(Objects.FindRef(Reference));
	if (State->Quests)
	{
		for (const TPair<FFormKey, int32>& Holder : State->Quests->AliasesHolding(Reference)) Deliver(State->AliasObjects.FindRef(Holder));
	}
}

FString UCEScriptSubsystem::SurveyQuests(const FString& Path)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return TEXT("no game data");
	const TArray<FFormKey> Quests = Data->GetDatabase().GetFormsOfType(Tag("QUST"));
	struct FTally
	{
		TMap<FString, int32> Fill, Fields, Flags, AliasFunctions, StageFunctions;
	};
	TArray<FTally> PerQuest;
	PerQuest.SetNum(Quests.Num());
	auto TagName = [](uint32 T) { ANSICHAR S[5] = { ANSICHAR(T), ANSICHAR(T >> 8), ANSICHAR(T >> 16), ANSICHAR(T >> 24), 0 }; return FString(S); };
	ParallelFor(Quests.Num(), [&](int32 q)
	{
		FRecordData R;
		FString Error;
		if (!Data->GetDatabase().Read(Quests[q], R, Error)) return;
		FTally& T = PerQuest[q];
		enum { Header, Stage, Objective, Alias } Section = Header;
		TSet<FString> AliasFields;
		bool bAliasConditions = false;
		for (int32 i = 0; i < R.Fields.Num(); ++i)
		{
			const uint32 F = R.Fields[i].Tag;
			const TConstArrayView<uint8> B(R.Data.GetData() + R.Fields[i].Offset, R.Fields[i].Size);
			if (F == Tag("INDX")) Section = Stage;
			else if (F == Tag("QOBJ")) Section = Objective;
			else if (F == Tag("ALST") || F == Tag("ALLS") || F == Tag("ALCS"))
			{
				Section = Alias;
				AliasFields.Reset();
				AliasFields.Add(TagName(F));
				bAliasConditions = false;
				continue;
			}
			if (Section == Alias)
			{
				if (F == Tag("ALED"))
				{
					// Classify the fill.
					FString Kind = AliasFields.Contains(TEXT("ALLS")) ? TEXT("loc ") : AliasFields.Contains(TEXT("ALCS")) ? TEXT("coll ") : TEXT("ref ");
					const TCHAR* Order[] = { TEXT("ALFR"), TEXT("ALUA"), TEXT("ALFL"), TEXT("ALEQ"), TEXT("ALCO"), TEXT("ALFA"), TEXT("ALNA"), TEXT("ALFE"), TEXT("ALFD") };
					FString How = TEXT("conditions only");
					for (const TCHAR* O : Order) if (AliasFields.Contains(O)) { How = O; break; }
					if (How == TEXT("conditions only") && !bAliasConditions) How = TEXT("nothing (forced by script)");
					T.Fill.FindOrAdd(Kind + How)++;
					continue;
				}
				AliasFields.Add(TagName(F));
				T.Fields.FindOrAdd(TagName(F))++;
				if (F == Tag("FNAM") && B.Num() >= 4)
				{
					uint32 Flags;
					FMemory::Memcpy(&Flags, B.GetData(), 4);
					for (int32 Bit = 0; Bit < 32; ++Bit) if (Flags & (1u << Bit)) T.Flags.FindOrAdd(FString::Printf(TEXT("0x%X"), 1u << Bit))++;
				}
			}
			if (F == Tag("CTDA") && B.Num() >= 32)
			{
				uint16 Fn;
				uint32 RunOn;
				FMemory::Memcpy(&Fn, B.GetData() + 8, 2);
				FMemory::Memcpy(&RunOn, B.GetData() + 20, 4);
				const FString Key = FString::Printf(TEXT("%d runon %u"), Fn, RunOn);
				if (Section == Alias) { T.AliasFunctions.FindOrAdd(Key)++; bAliasConditions = true; }
				else if (Section == Stage) T.StageFunctions.FindOrAdd(Key)++;
			}
		}
	});
	FTally All;
	for (const FTally& T : PerQuest)
	{
		for (const auto& P : T.Fill) All.Fill.FindOrAdd(P.Key) += P.Value;
		for (const auto& P : T.Fields) All.Fields.FindOrAdd(P.Key) += P.Value;
		for (const auto& P : T.Flags) All.Flags.FindOrAdd(P.Key) += P.Value;
		for (const auto& P : T.AliasFunctions) All.AliasFunctions.FindOrAdd(P.Key) += P.Value;
		for (const auto& P : T.StageFunctions) All.StageFunctions.FindOrAdd(P.Key) += P.Value;
	}
	FString Out = FString::Printf(TEXT("%d quests\n"), Quests.Num());
	auto Section = [&Out](const TCHAR* Title, TMap<FString, int32> Map, int32 Max)
	{
		Map.ValueSort([](int32 A, int32 B) { return A > B; });
		Out += FString::Printf(TEXT("\n%s\n"), Title);
		int32 n = 0;
		for (const auto& P : Map) { if (n++ >= Max) break; Out += FString::Printf(TEXT("%8d  %s\n"), P.Value, *P.Key); }
	};
	Section(TEXT("alias fills"), All.Fill, 40);
	Section(TEXT("alias fields"), All.Fields, 60);
	Section(TEXT("alias FNAM bits"), All.Flags, 32);
	Section(TEXT("alias condition functions (function, run on)"), All.AliasFunctions, 60);
	Section(TEXT("stage condition functions (function, run on)"), All.StageFunctions, 60);
	FFileHelper::SaveStringToFile(Out, *Path);
	return Out;
}

void UCEScriptSubsystem::StartGameQuests()
{
	if (bGameQuestsStarted || !VM || !State) return;
	bGameQuestsStarted = true;
	StartGameEnabledQuests(false);
}

void UCEScriptSubsystem::StartGameEnabledQuests(bool bAfterLoad)
{
	if (!VM || !State || !State->Quests || !CVarStartQuests.GetValueOnGameThread()) return;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return;
	const double Begin = FPlatformTime::Seconds();
	TArray<FFormKey> Quests = Data->GetDatabase().GetFormsOfType(Tag("QUST"));
	// Decoding is the cost: read the records in parallel, then keep the ones to start.
	TArray<TSharedPtr<FQuestRecord>> Records;
	TArray<TSharedPtr<FScriptData>> Scripts;
	Records.SetNum(Quests.Num());
	Scripts.SetNum(Quests.Num());
	const FCEQuests& QuestState = *State->Quests;
	const TSet<FFormKey>& Tried = State->StartQuestsTried;
	ParallelFor(Quests.Num(), [&](int32 i)
	{
		// After a load only the start game enabled ones that never ran are wanted: skip the rest before decoding (the cost).
		if (bAfterLoad && (Tried.Contains(Quests[i]) || QuestState.IsRunning(Quests[i]) || QuestState.IsCompleted(Quests[i]) || QuestState.GetStarts(Quests[i]) > 0)) return;
		FRecordData R;
		FString Error;
		if (!Data->GetDatabase().Read(Quests[i], R, Error)) return;
		if (bAfterLoad)
		{
			const TConstArrayView<uint8> Header = R.Get(Tag("DNAM")); // (the first: the quest's data)
			if (Header.Num() < 2 || !(Header[0] & FQuestRecord::StartGameEnabled)) return;
		}
		const FLoadOrder::FEntry* Plugin = Data->GetLoadOrder().Find(R.Plugin);
		TSharedPtr<FQuestRecord> Q = MakeShared<FQuestRecord>();
		if (!CEData::DecodeQuest(R, Plugin && Plugin->Header.IsLocalized(), *Q)) return;
		Records[i] = Q;
		Scripts[i] = MakeShared<FScriptData>();
		CEData::DecodeScripts(R, *Scripts[i]);
	});
	TArray<FFormKey> ToStart;
	for (int32 i = 0; i < Quests.Num(); ++i)
	{
		if (!Records[i]) continue;
		if (!bAfterLoad || !State->QuestRecords.Contains(Quests[i]))
		{
			State->QuestRecords.Add(Quests[i], Records[i]);
			State->QuestScripts.Add(Quests[i], Scripts[i]);
		}
		if (!Records[i]->IsStartGameEnabled()) continue;
		// After a load: the ones that never ran (a plugin added since, or a required alias that found nothing then),
		// as the game starts a load order's start game enabled quests the save doesn't have running.
		if (bAfterLoad && (State->Quests->IsRunning(Quests[i]) || State->Quests->IsCompleted(Quests[i]) || State->Quests->GetStarts(Quests[i]) > 0)) continue;
		ToStart.Add(Quests[i]);
	}
	// Higher priority first, as the game orders them.
	ToStart.Sort([&](const FFormKey& A, const FFormKey& B) { return State->QuestRecords[A]->Priority > State->QuestRecords[B]->Priority; });
	int32 Refused = 0;
	const double Read = FPlatformTime::Seconds();
	for (const FFormKey& Quest : ToStart)
	{
		const double One = FPlatformTime::Seconds();
		const int64 Memory = int64(FPlatformMemory::GetStats().UsedPhysical);
		BindForm(Quest);
		State->StartQuestsTried.Add(Quest);
		if (!State->Quests->Start(Quest)) ++Refused;
		if (FPlatformTime::Seconds() - One > 0.25)
		{
			const TSharedPtr<FQuestRecord>* Q = State->QuestRecords.Find(Quest);
			UE_LOG(LogCEWorld, Log, TEXT("Scripts: starting %s took %.0f ms, %+.0f MB"), Q && *Q && !(*Q)->EditorId.IsEmpty() ? *(*Q)->EditorId : *Quest.ToString(),
				(FPlatformTime::Seconds() - One) * 1000.0, double(int64(FPlatformMemory::GetStats().UsedPhysical) - Memory) / (1024.0 * 1024.0));
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: %d quests, %d start game enabled%s (%d didn't start: a required alias found nothing), in %.0f ms (%.0f reading)"), Quests.Num(),
		ToStart.Num(), bAfterLoad ? TEXT(" that never ran, tried after the load") : TEXT(""), Refused, (FPlatformTime::Seconds() - Begin) * 1000.0, (Read - Begin) * 1000.0);
}

void UCEScriptSubsystem::OnPlayerSexChanged(bool bFemale)
{
	if (!bInCharGen) return;
	const FFormKey Player = ActingPlayer();
	const int32 Left = bFemale ? 0 : 1, Now = bFemale ? 1 : 0;
	// How things stand for the sex being left: everyone near the player (the first time, before any script has swapped
	// anyone), and whatever scripts have touched since.
	TArray<FFormKey> Keys;
	FPlacement Here;
	if (FindActorsNear && LocateReference(Player, Here)) Keys = FindActorsNear(Here.Position, 1500.f, false);
	for (const FFormKey& K : CharGenTouched) Keys.AddUnique(K);
	for (const TPair<FFormKey, FCharGenActor>& K : CharGenSides[Now]) Keys.AddUnique(K.Key);
	Keys.Remove(Player);
	TMap<FFormKey, FCharGenActor>& Was = CharGenSides[Left];
	for (const FFormKey& K : Keys)
	{
		FCharGenActor A;
		A.bDisabled = IsDisabled(K);
		A.bPlaced = !A.bDisabled && LocateReference(K, A.At);
		Was.Add(K, A);
	}
	// Back to a sex the player had: the actors scripts changed stand as they did then.
	int32 Restored = 0;
	for (const TPair<FFormKey, FCharGenActor>& K : CharGenSides[Now])
	{
		if (!CharGenTouched.Contains(K.Key)) continue;
		if (IsDisabled(K.Key) != K.Value.bDisabled) SetEnabledImpl(K.Key, !K.Value.bDisabled, true);
		if (K.Value.bPlaced && MoveCharacter) MoveCharacter(K.Key, K.Value.At);
		++Restored;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Character creation: player now %s (%d actors kept, %d put back)"), bFemale ? TEXT("female") : TEXT("male"), Keys.Num(), Restored);
	// (The player's graph events at the mirror; MQ101 has the spouse say "My turn, big guy" on FemaleAtMirror.)
	OnAnimationEvent(Player, bFemale ? TEXT("FemaleAtMirror") : TEXT("MaleAtMirror"));
	OnAnimationEvent(Player, TEXT("CharGenSkeletonReset"));
}

UCEScriptSubsystem::FHostReferenceState UCEScriptSubsystem::GetHostReferenceState() const
{
	FHostReferenceState Out;
	Out.Blocked = Blocked;
	Out.BlockedHidden = BlockedHidden;
	if (State)
	{
		if (const TSet<FFormKey>* On = State->RefFlags.Find(TEXT("RadioOn"))) Out.RadioOn = *On;
		if (const TSet<FFormKey>* Off = State->RefFlags.Find(TEXT("RadioOff"))) Out.RadioOff = *Off;
		if (const TMap<FFormKey, FString>* Texts = State->RefTexts.Find(TEXT("RadioFrequency")))
		{
			for (const TPair<FFormKey, FString>& T : *Texts) Out.RadioFrequency.Add(T.Key, FCString::Atof(*T.Value));
		}
		if (const TMap<FFormKey, FString>* Texts = State->RefTexts.Find(TEXT("ActivateText"))) for (const TPair<FFormKey, FString>& T : *Texts) if (!T.Value.IsEmpty()) Out.ActivateText.Add(T.Key, T.Value);
	}
	return Out;
}

void UCEScriptSubsystem::SetHostReferenceState(FHostReferenceState&& From)
{
	Blocked = From.Blocked;
	BlockedHidden = From.BlockedHidden;
	HostReferences = MoveTemp(From);
}

bool UCEScriptSubsystem::IsRadioOn(const FFormKey& Reference, bool bDefault) const
{
	if (HostReferences.IsSet()) return HostReferences->RadioOn.Contains(Reference) ? true : HostReferences->RadioOff.Contains(Reference) ? false : bDefault;
	if (!State) return bDefault;
	if (const TSet<FFormKey>* On = State->RefFlags.Find(TEXT("RadioOn")); On && On->Contains(Reference)) return true;
	if (const TSet<FFormKey>* Off = State->RefFlags.Find(TEXT("RadioOff")); Off && Off->Contains(Reference)) return false;
	return bDefault;
}

float UCEScriptSubsystem::RadioFrequencyOf(const FFormKey& Reference, float Default) const
{
	if (HostReferences.IsSet()) { const float* F = HostReferences->RadioFrequency.Find(Reference); return F ? *F : Default; }
	const TMap<FFormKey, FString>* Texts = State ? State->RefTexts.Find(TEXT("RadioFrequency")) : nullptr;
	const FString* Given = Texts ? Texts->Find(Reference) : nullptr;
	return Given ? FCString::Atof(**Given) : Default;
}

void UCEScriptSubsystem::SetPlayerRadioSaved(bool bOn, float Frequency)
{
	if (State) State->RefTexts.FindOrAdd(TEXT("PipBoyRadio")).Add(PlayerReference(), FString::Printf(TEXT("%d %s"), bOn ? 1 : 0, *FString::SanitizeFloat(Frequency)));
}

bool UCEScriptSubsystem::GetPlayerRadioSaved(bool& bOn, float& Frequency) const
{
	const TMap<FFormKey, FString>* Texts = State ? State->RefTexts.Find(TEXT("PipBoyRadio")) : nullptr;
	const FString* Saved = Texts ? Texts->Find(PlayerReference()) : nullptr;
	FString On, Freq;
	if (!Saved || !Saved->Split(TEXT(" "), &On, &Freq)) return false;
	bOn = On == TEXT("1");
	Frequency = FCString::Atof(*Freq);
	return true;
}

TOptional<bool> UCEScriptSubsystem::FormKeywordFromScripts(const FFormKey& Form, const FFormKey& Keyword) const
{
	if (!State) return {};
	if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(Form); Added && Added->Contains(Keyword)) return true;
	if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Form); Removed && Removed->Contains(Keyword)) return false;
	return {};
}
