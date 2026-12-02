// SPDX-License-Identifier: MIT
// The quest sweep (UCEScriptSubsystem::StartQuestSweep): every quest of a plugin started in turn, what went wrong
// caught from the log, a report written. A debugging aid for a throwaway session.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/QuestRecords.h"
#include "CEData/Conditions.h"
#include "Async/ParallelFor.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeLock.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDeviceRedirector.h"

using CEScriptDetail::Tag;

/** Catches the log's script errors while a quest runs. */
class FCEQuestSweepCapture : public FOutputDevice
{
public:
	TArray<FString> Lines;
	virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override
	{
		const FString Text(V);
		if (Text.Contains(TEXT("Papyrus: error")) || Text.Contains(TEXT("isn't implemented")) || Text.Contains(TEXT("doesn't start")))
		{
			// The message and the first line of its stack.
			TArray<FString> Parts;
			Text.ParseIntoArrayLines(Parts);
			FString Short = Parts.Num() ? Parts[0] : Text;
			if (Parts.Num() > 1) Short += TEXT(" @ ") + Parts[1].TrimStartAndEnd();
			if (Lines.Num() < 12) Lines.AddUnique(Short.Replace(TEXT("Papyrus: error: "), TEXT("")));
		}
	}
};

struct FCEQuestSweep
{
	TArray<FFormKey> Queue;
	int32 Next = 0;
	FFormKey Current;
	double NextAt = 0.0;
	FString Path;
	TArray<FString> Report;
	int32 Started = 0, Refused = 0, Errors = 0, Unknown = 0, AlreadyRunning = 0;
	TMap<FString, int32> UnknownKinds;
	TSharedPtr<FCEQuestSweepCapture> Capture;
	~FCEQuestSweep() { if (Capture && GLog) GLog->RemoveOutputDevice(Capture.Get()); }
};

void UCEScriptSubsystem::StartQuestSweep(const FString& Plugin, int32 First, int32 Count, const FString& ReportPath)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !State || !State->Quests) { UE_LOG(LogCEWorld, Warning, TEXT("questsweep: no game or scripts yet")); return; }
	TSharedPtr<FCEQuestSweep> Sweep = MakeShared<FCEQuestSweep>();
	TArray<FFormKey> All;
	// "=Name1,Name2": those quests (editor ids); else a plugin's (empty: all).
	if (Plugin.StartsWith(TEXT("=")))
	{
		TArray<FString> Names;
		Plugin.Mid(1).ParseIntoArray(Names, TEXT(","));
		for (const FString& N : Names) { const FFormKey Q = Data->GetDatabase().FindByEditorId(Tag("QUST"), N.TrimStartAndEnd()); if (!Q.IsNull()) All.Add(Q); }
	}
	else for (const FFormKey& Q : Data->GetDatabase().GetFormsOfType(Tag("QUST"))) if (Plugin.IsEmpty() || Q.Plugin.ToString().Equals(Plugin, ESearchCase::IgnoreCase)) All.Add(Q);
	All.Sort([](const FFormKey& A, const FFormKey& B) { return A.Plugin != B.Plugin ? A.Plugin.LexicalLess(B.Plugin) : A.LocalId < B.LocalId; });
	for (int32 i = FMath::Max(0, First); i < All.Num() && (Count <= 0 || Sweep->Queue.Num() < Count); ++i) Sweep->Queue.Add(All[i]);
	Sweep->Path = ReportPath;
	Sweep->Capture = MakeShared<FCEQuestSweepCapture>();
	GLog->AddOutputDevice(Sweep->Capture.Get());
	Sweep->Report.Add(FString::Printf(TEXT("Quest sweep of %s: %d quests (from %d)"), Plugin.IsEmpty() ? TEXT("every plugin") : *Plugin, Sweep->Queue.Num(), First));
	QuestSweep = Sweep;
	UE_LOG(LogCEWorld, Log, TEXT("questsweep: %d quests of %s, one each half second"), Sweep->Queue.Num(), Plugin.IsEmpty() ? TEXT("every plugin") : *Plugin);
}

void UCEScriptSubsystem::TickQuestSweep()
{
	FCEQuestSweep& S = *QuestSweep;
	if (FPlatformTime::Seconds() < S.NextAt) return;
	S.NextAt = FPlatformTime::Seconds() + 0.5;
	FCEQuests* Quests = State ? State->Quests.Get() : nullptr;
	if (!Quests) { QuestSweep.Reset(); return; }
	// The last one: what it did, then stopped.
	if (!S.Current.IsNull())
	{
		FRecordData R;
		ReadRecord(S.Current, R);
		const FString Name = R.GetString(Tag("EDID"));
		uint32 EventCode = 0;
		R.Read(Tag("ENAM"), 0, EventCode);
		const FString Event = EventCode ? FString::Printf(TEXT(" [event %c%c%c%c]"), TCHAR(EventCode & 0xFF), TCHAR((EventCode >> 8) & 0xFF), TCHAR((EventCode >> 16) & 0xFF), TCHAR(EventCode >> 24)) : FString();
		const bool bRunning = Quests->IsRunning(S.Current);
		const FString Refusal = Quests->GetRefusal(S.Current);
		const TArray<FString>* Unknown = Quests->GetUnknownFills(S.Current);
		FString Line = FString::Printf(TEXT("%s %s%s: %s"), *S.Current.ToString(), *Name, *Event,
			bRunning ? TEXT("started") : Refusal.IsEmpty() ? TEXT("didn't start") : *FString::Printf(TEXT("didn't start (%s)"), *Refusal));
		if (bRunning) ++S.Started; else ++S.Refused;
		if (Unknown && Unknown->Num())
		{
			// Each with how it fills: event (story manager data), script (ForceRefTo), external (another quest's),
			// near (another alias's links), locref (a location's ref type), conditions (a search).
			const FQuestRecord* Record = QuestRecord(S.Current);
			TArray<FString> Named;
			for (const FString& A : *Unknown)
			{
				const FQuestRecord::FAlias* Alias = Record ? Record->Aliases.FindByPredicate([&A](const FQuestRecord::FAlias& X) { return X.Name == A; }) : nullptr;
				const TCHAR* How = !Alias ? TEXT("?") : Alias->bFromEvent ? TEXT("event") : !Alias->ExternalQuest.IsNull() ? TEXT("external")
					: Alias->NearAlias != INDEX_NONE ? TEXT("near") : Alias->LocationAlias != INDEX_NONE && !Alias->LocationRefType.IsNull() ? TEXT("locref")
					: Alias->Conditions.IsEmpty() ? TEXT("script") : Alias->Kind == FQuestRecord::FAlias::EKind::Location ? TEXT("location") : TEXT("conditions");
				FString Detail;
				if (Alias && FCString::Strcmp(How, TEXT("locref")) == 0)
				{
					FRecordData T;
					ReadRecord(Alias->LocationRefType, T);
					Detail = FString::Printf(TEXT(" in %s=%s type %s"), *Alias->Name, *Quests->GetAlias(S.Current, Alias->LocationAlias).ToString(), *T.GetString(Tag("EDID")));
				}
				else if (Alias && FCString::Strcmp(How, TEXT("conditions")) == 0)
				{
					TArray<FString> Fns;
					// Each evaluated on a sample candidate (a persistent reference with a keyword the alias needs).
					FFormKey Sample;
					for (const FCondition& C : Alias->Conditions)
					{
						if (const TArray<FFormKey>* With = C.Function == 560 ? State->PersistentByKeyword.Find(C.Param1Form) : nullptr; With && With->Num()) { Sample = (*With)[0]; break; }
					}
					for (const FCondition& C : Alias->Conditions)
					{
						const TOptional<float> V = Sample.IsNull() ? TOptional<float>() : ScriptCondition(C, Sample, S.Current);
						FRecordData P;
						const FString PType = ReadRecord(C.Param1Form, P) ? FString::Printf(TEXT("%c%c%c%c %s"), TCHAR(P.Type & 0xFF), TCHAR((P.Type >> 8) & 0xFF),
							TCHAR((P.Type >> 16) & 0xFF), TCHAR(P.Type >> 24), *P.GetString(Tag("EDID"))) : FString();
						Fns.Add(FString::Printf(TEXT("%d/%d%s %s[%s]'%s''%s'=%s"), C.Function, C.RunOn, C.IsOr() ? TEXT("|") : TEXT(""), *C.Param1Form.ToString(), *PType,
							*C.StringParam1, *C.StringParam2, V.IsSet() ? *FString::SanitizeFloat(V.GetValue()) : TEXT("?")));
					}
					Fns.Insert(TEXT("sample ") + Sample.ToString(), 0);
					Detail = FString::Printf(TEXT(" flags %X: %s"), Alias->Flags, *FString::Join(Fns, TEXT(", ")));
				}
				else if (Alias && FCString::Strcmp(How, TEXT("near")) == 0) Detail = FString::Printf(TEXT(" near alias %d=%s"), Alias->NearAlias, *Quests->GetAlias(S.Current, Alias->NearAlias).ToString());
				Named.Add(FString::Printf(TEXT("%s(%s%s)"), *A, How, *Detail));
				S.UnknownKinds.FindOrAdd(How)++;
			}
			Line += FString::Printf(TEXT("; aliases not worked out: %s"), *FString::Join(Named, TEXT(", ")));
			++S.Unknown;
		}
		TArray<FString> Errors;
		for (const FString& E : S.Capture->Lines) if (!E.Contains(TEXT("doesn't start"))) Errors.Add(E);
		if (Errors.Num()) ++S.Errors;
		S.Report.Add(Line);
		for (const FString& E : Errors) S.Report.Add(TEXT("    ") + E);
		if (bRunning) Quests->Stop(S.Current);
		S.Current = FFormKey();
	}
	S.Capture->Lines.Reset();
	// The next one not already running (those are the game's own, left alone).
	while (S.Next < S.Queue.Num())
	{
		const FFormKey Q = S.Queue[S.Next++];
		if (Quests->IsRunning(Q)) { ++S.AlreadyRunning; continue; }
		S.Current = Q;
		StartQuest(Q);
		return;
	}
	S.Report.Insert(FString::Printf(TEXT("%d started, %d didn't start, %d with script errors, %d with aliases not worked out, %d already running"),
		S.Started, S.Refused, S.Errors, S.Unknown, S.AlreadyRunning), 1);
	FString Kinds;
	for (const TPair<FString, int32>& K : S.UnknownKinds) Kinds += FString::Printf(TEXT(" %s %d"), *K.Key, K.Value);
	S.Report.Insert(TEXT("aliases not worked out, by how they fill:") + Kinds, 2);
	FFileHelper::SaveStringToFile(FString::Join(S.Report, TEXT("\n")), *S.Path);
	UE_LOG(LogCEWorld, Log, TEXT("questsweep: done: %s (report %s)"), *S.Report[1], *S.Path);
	QuestSweep.Reset();
}

FString UCEScriptSubsystem::SurveyConditions(const FString& Path, const FFormKey& Subject, TFunction<TOptional<float>(const FCondition&)> Body)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !State) return TEXT("no game or scripts");
	const double Start = FPlatformTime::Seconds();
	struct FUse { FFormKey Record; FCondition Condition; };
	struct FFunction { int32 Uses = 0; TMap<FString, int32> ByType; TArray<FUse> Samples; TMap<FString, int32> Tests; };
	TMap<int32, FFunction> Functions;
	FCriticalSection Lock;
	const TCHAR* Types[] = { TEXT("INFO"), TEXT("PACK"), TEXT("SCEN"), TEXT("QUST"), TEXT("PERK"), TEXT("IDLE"), TEXT("COBJ"), TEXT("MGEF"), TEXT("SPEL"),
		TEXT("ENCH"), TEXT("TERM"), TEXT("MESG"), TEXT("LVLI"), TEXT("LVLN"), TEXT("DIAL"), TEXT("SMQN"), TEXT("SMBN"), TEXT("SMEN"), TEXT("LCTN"), TEXT("FURN") };
	for (const TCHAR* Type : Types)
	{
		const uint32 T = uint32(Type[0]) | uint32(Type[1]) << 8 | uint32(Type[2]) << 16 | uint32(Type[3]) << 24;
		const TArray<FFormKey> Forms = Data->GetDatabase().GetFormsOfType(T);
		ParallelFor(Forms.Num(), [&](int32 i)
		{
			FRecordData R;
			FString E;
			if (!Data->GetDatabase().Read(Forms[i], R, E)) return;
			TArray<FCondition> Conditions;
			CEData::DecodeConditions(R, Conditions);
			if (Conditions.IsEmpty()) return;
			FScopeLock L(&Lock);
			for (const FCondition& C : Conditions)
			{
				FFunction& F = Functions.FindOrAdd(C.Function);
				++F.Uses;
				F.ByType.FindOrAdd(Type)++;
				static const TCHAR* Ops[] = { TEXT("=="), TEXT("!="), TEXT(">"), TEXT(">="), TEXT("<"), TEXT("<=") };
				F.Tests.FindOrAdd(FString::Printf(TEXT("%s%g/r%d"), Ops[int32(C.Compare)], C.UsesGlobal() ? -999.f : C.Value, C.RunOn))++;
				if (F.Samples.Num() < 24) F.Samples.Add({ Forms[i], C });
			}
		});
	}
	// Each function: answered for its samples (on the subject, run on as the data says)?
	struct FRow { int32 Function; int32 Uses; int32 Known; int32 Tried; FString Types; };
	TArray<FRow> Rows;
	// The dialogue's target is the player (run on 1); the rest run on the subject.
	const FFormKey SavedTarget = ConditionTarget;
	ConditionTarget = PlayerReference();
	for (TPair<int32, FFunction>& P : Functions)
	{
		FRow Row{ P.Key, P.Value.Uses, 0, 0, FString() };
		for (const FUse& U : P.Value.Samples)
		{
			// (Combat target, event data, package data: only known in the moment.)
			if (U.Condition.RunOn != 0 && U.Condition.RunOn != 1 && U.Condition.RunOn != 2 && U.Condition.RunOn != 5) continue;
			// (A quest's own conditions are about that quest.)
			const FFormKey Quest = FormType(U.Record) == Tag("QUST") ? U.Record : FFormKey();
			TOptional<float> V = Body && U.Condition.RunOn == 0 ? Body(U.Condition) : TOptional<float>();
			if (!V.IsSet()) V = ScriptCondition(U.Condition, Subject, Quest);
			++Row.Tried;
			if (V.IsSet()) ++Row.Known;
		}
		P.Value.ByType.ValueSort([](int32 A, int32 B) { return A > B; });
		for (const TPair<FString, int32>& T : P.Value.ByType) Row.Types += FString::Printf(TEXT(" %s %d"), *T.Key, T.Value);
		P.Value.Tests.ValueSort([](int32 A, int32 B) { return A > B; });
		int32 n = 0;
		Row.Types += TEXT(" |");
		for (const TPair<FString, int32>& T : P.Value.Tests) { if (n++ >= 6) break; Row.Types += FString::Printf(TEXT(" %s x%d"), *T.Key, T.Value); }
		Rows.Add(Row);
	}
	ConditionTarget = SavedTarget;
	Rows.Sort([](const FRow& A, const FRow& B) { return A.Uses > B.Uses; });
	int32 Total = 0, Unknown = 0, UnknownFunctions = 0;
	FString Body2;
	for (const FRow& R : Rows)
	{
		Total += R.Uses;
		const bool bNever = R.Known == 0 && R.Tried > 0;
		if (bNever) { Unknown += R.Uses; ++UnknownFunctions; }
		Body2 += FString::Printf(TEXT("%8d  %4d  %s  %d/%d known:%s\n"), R.Uses, R.Function, R.Tried == 0 ? TEXT("live") : bNever ? TEXT("NO ") : R.Known < R.Tried ? TEXT("some") : TEXT("yes"), R.Known, R.Tried, *R.Types);
	}
	const FString Summary = FString::Printf(TEXT("%d condition functions, %d uses; %d functions (%d uses, %.1f%%) never answered on the sample (%.0f ms)"),
		Rows.Num(), Total, UnknownFunctions, Unknown, Total ? 100.0 * Unknown / Total : 0.0, (FPlatformTime::Seconds() - Start) * 1000.0);
	FFileHelper::SaveStringToFile(Summary + TEXT("\n    uses  func  answered\n") + Body2, *Path);
	return Summary;
}
