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
	// (stacks with no object: global functions) by script, for every plugin attaching it.
	TMap<FName, FScriptVM::FClassIssues> ByPlugin;
	for (const TPair<uint64, FScriptVM::FClassIssues>& Owned : VM->GetIssuesByOwner())
	{
		FFormKey Form;
		if (const FFormKey* F = ObjectForms.Find(Owned.Key)) Form = *F;
		else if (const TPair<FFormKey, int32>* Alias = State->AliasOfHost.Find(Owned.Key)) Form = Alias->Key;
		if (const FFormKey* Base = State->Created.Find(Form)) Form = *Base;
		const FFormDatabase::FLocation* Where = Db.Find(Form);
		if (!Where) continue;
		FScriptVM::FClassIssues& P = ByPlugin.FindOrAdd(Db.GetPluginName(Where->Plugin));
		P.Errors += Owned.Value.Errors;
		for (const FString& S : Owned.Value.Samples) if (P.Samples.Num() < 4 && !P.Samples.Contains(S)) P.Samples.Add(Form.ToString() + TEXT(": ") + S);
		P.MissingNatives.Append(Owned.Value.MissingNatives);
	}
	const TMap<FName, FScriptVM::FClassIssues>& Issues = VM->GetIssuesByClass();
	const TSet<FName>& MissingScripts = VM->GetMissingScripts();
	auto ScriptFile = [](FName Script) { return TEXT("scripts/") + Script.ToString().Replace(TEXT(":"), TEXT("/")).ToLower() + TEXT(".pex"); };

	FString Out;
	int32 Index = 0, Clean = 0;
	for (const FLoadOrder::FEntry& E : Entries)
	{
		++Index;
		if (!Only.IsEmpty() && !E.Name.ToString().Contains(Only)) continue;
		const FPluginAudit& A = Audits[E.Name];
		TArray<FString> Missing, Errors, Natives;
		int32 ErrorCount = 0;
		TArray<FName> Scripts = A.Scripts.Array();
		Scripts.Sort(FNameLexicalLess());
		for (const FName Script : Scripts)
		{
			if (MissingScripts.Contains(Script) || !Data->GetVfs().Exists(ScriptFile(Script))) Missing.Add(Script.ToString());
			if (const FScriptVM::FClassIssues* I = Issues.Find(Script))
			{
				ErrorCount += I->Errors;
				for (const FString& S : I->Samples) if (Errors.Num() < 4) Errors.Add(Script.ToString() + TEXT(": ") + S.Left(160));
				for (const FName N : I->MissingNatives) Natives.AddUnique(N.ToString());
			}
		}
		if (const FScriptVM::FClassIssues* P = ByPlugin.Find(E.Name))
		{
			ErrorCount += P->Errors;
			for (const FString& S : P->Samples) if (Errors.Num() < 4) Errors.Add(S.Left(200));
			for (const FName N : P->MissingNatives) Natives.AddUnique(N.ToString());
		}
		const bool bClean = A.MissingMasters.IsEmpty() && A.NotRunning.IsEmpty() && ErrorCount == 0;
		Clean += bClean;
		Out += FString::Printf(TEXT("%4d %s %s: %d new, %d overrides, %d scripts, %d start quests\n"), Index, bClean ? TEXT("ok ") : TEXT("!! "), *E.Name.ToString(),
			A.NewForms, A.Overrides, Scripts.Num(), A.StartQuests);
		if (A.MissingMasters.Num()) Out += TEXT("       missing masters: ") + FString::Join(A.MissingMasters, TEXT(", ")) + TEXT("\n");
		if (A.NotRunning.Num()) Out += TEXT("       start quests that never started: ") + FString::Join(A.NotRunning, TEXT(", ")) + TEXT("\n");
		if (Missing.Num()) Out += TEXT("       attached scripts no file provides (skipped, as the game does): ") + FString::Join(Missing, TEXT(", ")) + TEXT("\n");
		if (ErrorCount) Out += FString::Printf(TEXT("       %d script errors:\n"), ErrorCount) + TEXT("         ") + FString::Join(Errors, TEXT("\n         ")) + TEXT("\n");
		if (Natives.Num()) Out += TEXT("       natives not implemented: ") + FString::Join(Natives, TEXT(", ")) + TEXT("\n");
	}
	const FString Summary = FString::Printf(TEXT("%d plugins, %d with nothing found wrong\n"), Entries.Num(), Clean);
	FFileHelper::SaveStringToFile(Summary + Out, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	return Summary;
}
