// SPDX-License-Identifier: MIT
// The mod audit (modaudit command): per plugin, in load order, what it adds and whether it runs here — its masters,
// its start-up quests, the scripts its records attach (and any missing), and what those scripts ran into (errors,
// natives the engine doesn't have yet). For working down a load order one mod at a time.
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/QuestRecords.h"
#include "CEData/RecordData.h"
#include "CEData/ScriptData.h"
#include "CEScript/ScriptVM.h"
#include "Async/ParallelFor.h"
#include "Misc/FileHelper.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	struct FPluginAudit
	{
		int32 NewForms = 0;
		int32 Overrides = 0;
		TSet<FName> Scripts;
		TArray<FString> MissingMasters;
		int32 StartQuests = 0;
		TArray<FString> NotRunning;
	};
}

FString UCEScriptSubsystem::AuditMods(const FString& Path, const FString& Only)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !EnsureVM()) return TEXT("no game data or scripts");
	const FFormDatabase& Db = Data->GetDatabase();
	const TArray<FLoadOrder::FEntry>& Entries = Data->GetLoadOrder().GetEntries();
	TMap<FName, FPluginAudit> Audits;
	TSet<FString> Loaded;
	for (const FLoadOrder::FEntry& E : Entries) Loaded.Add(E.Name.ToString().ToLower());
	for (const FLoadOrder::FEntry& E : Entries)
	{
		FPluginAudit& A = Audits.Add(E.Name);
		for (const FString& Master : E.Header.Masters) if (!Loaded.Contains(Master.ToLower())) A.MissingMasters.Add(Master);
	}
	Db.ForEachForm([&](const FFormKey& Form, const FFormDatabase::FLocation& Where)
	{
		if (FPluginAudit* A = Audits.Find(Form.Plugin)) ++A->NewForms;
		const FName Winner = Db.GetPluginName(Where.Plugin);
		if (Winner != Form.Plugin) if (FPluginAudit* A = Audits.Find(Winner)) ++A->Overrides;
	});

	// Scripts attached by the winning records of the types that carry them (placed references: the persistent ones).
	TArray<FFormKey> Forms;
	for (const char* Type : { "QUST", "ACTI", "NPC_", "ARMO", "WEAP", "MGEF", "PERK", "TERM", "SCEN", "PACK", "MISC", "BOOK", "FURN", "CONT",
		"DOOR", "ALCH", "KEYM", "FLOR", "ENCH", "SPEL", "AMMO", "OMOD", "COBJ", "LIGH", "STAT", "INFO", "TACT", "HAZD", "PROJ", "EXPL" })
	{
		Forms.Append(Db.GetFormsOfType(uint32(Type[0]) | (uint32(Type[1]) << 8) | (uint32(Type[2]) << 16) | (uint32(Type[3]) << 24)));
	}
	Forms.Append(Db.GetAllPersistentReferences());
	TArray<TArray<FName>> Found;
	TArray<FName> Owner;
	Found.SetNum(Forms.Num());
	Owner.SetNum(Forms.Num());
	ParallelFor(Forms.Num(), [&](int32 i)
	{
		const FFormDatabase::FLocation* Where = Db.Find(Forms[i]);
		if (!Where) return;
		FRecordData R;
		FString Error;
		if (!Db.Read(Forms[i], R, Error) || R.Get(CEData::MakeTag("VMAD")).Num() == 0) return;
		FScriptData S;
		if (!CEData::DecodeScripts(R, S)) return;
		Owner[i] = Db.GetPluginName(Where->Plugin);
		auto Add = [&](const FString& Name) { if (!Name.IsEmpty()) Found[i].AddUnique(FName(*Name)); };
		for (const FScriptAttachment& A : S.Scripts) Add(A.ScriptName);
		for (const FScriptFragment& F : S.Fragments) Add(F.ScriptName);
		for (const FScriptFragment& F : S.PhaseFragments) Add(F.ScriptName);
		for (const TPair<int32, TArray<FScriptAttachment>>& Alias : S.AliasScripts) for (const FScriptAttachment& A : Alias.Value) Add(A.ScriptName);
	});
	for (int32 i = 0; i < Forms.Num(); ++i)
	{
		if (FPluginAudit* A = Audits.Find(Owner[i])) A->Scripts.Append(Found[i]);
	}

	// Start-up quests and whether they're running now.
	for (const TPair<FFormKey, TSharedPtr<FQuestRecord>>& Q : State->QuestRecords)
	{
		if (!Q.Value || !Q.Value->IsStartGameEnabled()) continue;
		const FFormDatabase::FLocation* Where = Db.Find(Q.Key);
		FPluginAudit* A = Where ? Audits.Find(Db.GetPluginName(Where->Plugin)) : nullptr;
		if (!A) continue;
		++A->StartQuests;
		// Quests that ran and stopped themselves (one-shot set-up quests) are fine; ones that never started aren't.
		if (!State->Quests->IsRunning(Q.Key) && State->Quests->GetStarts(Q.Key) == 0) 
		{
			const FString Why = State->Quests->GetRefusal(Q.Key);
			A->NotRunning.Add((Q.Value->EditorId.IsEmpty() ? Q.Key.ToString() : Q.Value->EditorId) + (Why.IsEmpty() ? FString() : TEXT(" (") + Why + TEXT(")")));
		}
	}

	// Script issues: by the form whose script started the stack (its winning record's plugin attached the script), else
	// (stacks with no object, global functions, or an owner with no form such as an active magic effect) by the scripts
	// they started in, for every plugin attaching one.
	struct FPluginIssues
	{
		int32 Errors = 0;
		TMap<FString, int32> Kinds; // "Form: Script.Function: message" or "Script.Function: message"
		TSet<FName> MissingNatives;
	};
	TMap<FName, FPluginIssues> ByPlugin;
	TMap<FName, FScriptVM::FClassIssues> ByClass = VM->GetIssuesByClass();
	for (const TPair<uint64, FScriptVM::FClassIssues>& Owned : VM->GetIssuesByOwner())
	{
		FFormKey Form;
		if (const FFormKey* F = ObjectForms.Find(Owned.Key)) Form = *F;
		else if (const TPair<FFormKey, int32>* Alias = State->AliasOfHost.Find(Owned.Key)) Form = Alias->Key;
		if (const FFormKey* Base = State->Created.Find(Form)) Form = *Base;
		const FFormDatabase::FLocation* Where = Form.IsNull() ? nullptr : Db.Find(Form);
		if (!Where)
		{
			for (const FName Class : Owned.Value.Classes)
			{
				FScriptVM::FClassIssues& C = ByClass.FindOrAdd(Class);
				C.Errors += Owned.Value.Errors;
				for (const TPair<FString, int32>& K : Owned.Value.Kinds) C.Kinds.FindOrAdd(K.Key) += K.Value;
				C.MissingNatives.Append(Owned.Value.MissingNatives);
				break; // (one: counted once)
			}
			continue;
		}
		FPluginIssues& P = ByPlugin.FindOrAdd(Db.GetPluginName(Where->Plugin));
		P.Errors += Owned.Value.Errors;
		for (const TPair<FString, int32>& K : Owned.Value.Kinds) P.Kinds.FindOrAdd(Form.ToString() + TEXT(": ") + K.Key) += K.Value;
		P.MissingNatives.Append(Owned.Value.MissingNatives);
	}
	const TSet<FName>& MissingScripts = VM->GetMissingScripts();
	auto ScriptFile = [](FName Script) { return TEXT("scripts/") + Script.ToString().Replace(TEXT(":"), TEXT("/")).ToLower() + TEXT(".pex"); };

	// Known mod-side problems (ModAuditKnown.txt beside the audit, the user's own, kept by hand): "<plugin>: <text>" per
	// line, text found in an error ("Script.Function: message") or a start quest ("never started: <EditorID>"). Ones the
	// original game has too (a property the mod never fills, a form its plugin doesn't have): listed as the mod's own,
	// not as something wrong here.
	TMap<FString, TArray<FString>> Known;
	{
		TArray<FString> Lines;
		FFileHelper::LoadFileToStringArray(Lines, *FPaths::Combine(FPaths::GetPath(Path), TEXT("ModAuditKnown.txt")));
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			FString Plugin, Text;
			if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || !Line.Split(TEXT(": "), &Plugin, &Text)) continue;
			Known.FindOrAdd(Plugin.ToLower()).Add(Text.TrimStartAndEnd());
		}
	}

	FString Out;
	int32 Index = 0, Clean = 0, OwnOnly = 0;
	for (const FLoadOrder::FEntry& E : Entries)
	{
		++Index;
		if (!Only.IsEmpty() && !E.Name.ToString().Contains(Only)) continue;
		const FPluginAudit& A = Audits[E.Name];
		const TArray<FString>* KnownHere = Known.Find(E.Name.ToString().ToLower());
		auto IsKnown = [KnownHere](const FString& What)
		{
			if (KnownHere) for (const FString& K : *KnownHere) if (What.Contains(K)) return true;
			return false;
		};
		TArray<FString> Missing, Errors, Own, Natives, NotRunning;
		int32 ErrorCount = 0, OwnCount = 0;
		auto AddKind = [&](const FString& Kind, int32 Count)
		{
			const FString Shown = Kind.Left(220) + (Count > 1 ? FString::Printf(TEXT(" (%d times)"), Count) : FString());
			if (Kind != TEXT("(more)") && IsKnown(Kind)) { OwnCount += Count; if (Own.Num() < 6) Own.Add(Shown); }
			else { ErrorCount += Count; if (Errors.Num() < 6) Errors.Add(Shown); }
		};
		TArray<FName> Scripts = A.Scripts.Array();
		Scripts.Sort(FNameLexicalLess());
		for (const FName Script : Scripts)
		{
			if (MissingScripts.Contains(Script) || !Data->GetVfs().Exists(ScriptFile(Script))) Missing.Add(Script.ToString());
			if (const FScriptVM::FClassIssues* I = ByClass.Find(Script))
			{
				for (const TPair<FString, int32>& K : I->Kinds) AddKind(K.Key, K.Value);
				for (const FName N : I->MissingNatives) Natives.AddUnique(N.ToString());
			}
		}
		if (const FPluginIssues* P = ByPlugin.Find(E.Name))
		{
			for (const TPair<FString, int32>& K : P->Kinds) AddKind(K.Key, K.Value);
			for (const FName N : P->MissingNatives) Natives.AddUnique(N.ToString());
		}
		for (const FString& Q : A.NotRunning)
		{
			FString Id = Q;
			int32 Space;
			if (Id.FindChar(TEXT(' '), Space)) Id.LeftInline(Space);
			if (IsKnown(TEXT("never started: ") + Id)) { ++OwnCount; Own.Add(TEXT("start quest never started: ") + Q); }
			else NotRunning.Add(Q);
		}
		const bool bClean = A.MissingMasters.IsEmpty() && NotRunning.IsEmpty() && ErrorCount == 0;
		Clean += bClean;
		OwnOnly += bClean && OwnCount > 0;
		// "ok*": nothing wrong here, the mod's own known problems only.
		Out += FString::Printf(TEXT("%4d %s %s: %d new, %d overrides, %d scripts, %d start quests\n"), Index, !bClean ? TEXT("!! ") : OwnCount ? TEXT("ok*") : TEXT("ok "), *E.Name.ToString(),
			A.NewForms, A.Overrides, Scripts.Num(), A.StartQuests);
		if (A.MissingMasters.Num()) Out += TEXT("       missing masters: ") + FString::Join(A.MissingMasters, TEXT(", ")) + TEXT("\n");
		if (NotRunning.Num()) Out += TEXT("       start quests that never started: ") + FString::Join(NotRunning, TEXT(", ")) + TEXT("\n");
		if (Missing.Num()) Out += TEXT("       attached scripts no file provides (skipped, as the game does): ") + FString::Join(Missing, TEXT(", ")) + TEXT("\n");
		if (ErrorCount) Out += FString::Printf(TEXT("       %d script errors:\n"), ErrorCount) + TEXT("         ") + FString::Join(Errors, TEXT("\n         ")) + TEXT("\n");
		if (OwnCount) Out += FString::Printf(TEXT("       %d of the mod's own (the original game has them too):\n"), OwnCount) + TEXT("         ") + FString::Join(Own, TEXT("\n         ")) + TEXT("\n");
		if (Natives.Num()) Out += TEXT("       natives not implemented: ") + FString::Join(Natives, TEXT(", ")) + TEXT("\n");
	}
	const FString Summary = FString::Printf(TEXT("%d plugins, %d with nothing found wrong (%d of them with only the mod's own known problems)\n"), Entries.Num(), Clean, OwnOnly);
	FFileHelper::SaveStringToFile(Summary + Out, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	return Summary;
}
