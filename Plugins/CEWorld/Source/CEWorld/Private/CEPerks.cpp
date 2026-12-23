// SPDX-License-Identifier: MIT
// Perks: their records, who has which, and entry points (what a perk changes about a value the game computes).
#include "CEWorld/CEDamage.h"
#include "Misc/ScopeExit.h"
#include "HAL/IConsoleManager.h"
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEData/Conditions.h"
#include "CEData/PerkRecords.h"
#include "CEData/RecordData.h"
#include "CEData/ScriptData.h"
#include "CEScript/ScriptVM.h"

using CEScriptDetail::Tag;

const FPerkRecord* UCEScriptSubsystem::GetPerkRecord(const FFormKey& Perk) const
{
	if (!State || Perk.IsNull()) return nullptr;
	if (const TSharedPtr<FPerkRecord>* Known = State->PerkRecords.Find(Perk)) return Known->Get();
	TSharedPtr<FPerkRecord> Decoded;
	FRecordData R;
	if (ReadRecord(Perk, R) && R.Type == Tag("PERK"))
	{
		Decoded = MakeShared<FPerkRecord>();
		if (!CEData::DecodePerk(R, *Decoded)) Decoded.Reset();
	}
	State->PerkRecords.Add(Perk, Decoded);
	return Decoded.Get();
}

TSet<FFormKey> UCEScriptSubsystem::GetPerks(const FFormKey& Actor) const
{
	TSet<FFormKey> Out;
	if (IsPlayerReference(Actor) && GetPlayerPerks && GetPlayerPerks(Actor, Out)) { Out.Append(PluginPlayerPerks); AddEffectPerks(Actor, Out); return Out; }
	if (!State || Actor.IsNull()) return Out;
	if (!State->PerksSeeded.Contains(Actor))
	{
		State->PerksSeeded.Add(Actor);
		// The base's perks (PRKR: perk, rank).
		FFormKey Base = State->Created.Contains(Actor) ? State->Created[Actor] : ReferenceBase(Actor);
		if (Base.IsNull()) Base = Actor;
		FRecordData R;
		if (ReadRecord(Base, R) && R.Type == Tag("NPC_"))
		{
			TSet<FFormKey>& Set = State->Perks.FindOrAdd(Actor);
			for (int32 i = 0; i < R.Count(Tag("PRKR")); ++i)
			{
				uint32 Id = 0;
				if (R.Read(Tag("PRKR"), 0, Id, i) && Id) Set.Add(R.ResolveFormId(Id));
			}
		}
	}
	if (const TSet<FFormKey>* Set = State->Perks.Find(Actor)) Out = *Set;
	AddEffectPerks(Actor, Out);
	return Out;
}

bool UCEScriptSubsystem::OwnerConditionsHold(TConstArrayView<FCondition> Conditions, const FFormKey& Owner, bool bUnknownHolds,
	const TFunction<TOptional<float>(const FCondition&)>& OwnerValue)
{
	if (Conditions.IsEmpty()) return true;
	if (!OwnerValue) return ScriptConditions(Conditions, Owner, FFormKey(), bUnknownHolds);
	return CEData::EvaluateConditions(Conditions, [&](const FCondition& C) -> float
	{
		// (GetWithinPackageLocation reads the owner's package whoever it's run on.)
		TOptional<float> V = C.RunOn == 0 || C.Function == 325 ? OwnerValue(C) : TOptional<float>();
		if (!V.IsSet()) V = ScriptCondition(C, Owner, FFormKey());
		if (V.IsSet()) return *V;
		const float Against = C.UsesGlobal() ? 0.f : C.Value;
		for (const float Try : { Against, Against + 1.f, Against - 1.f })
		{
			if (C.Test(Try, Against) == bUnknownHolds) return Try;
		}
		return Against;
	}, [&](const FFormKey& Global)
	{
		return GlobalValue(Global);
	});
}

static TAutoConsoleVariable<bool> CVarPerksLog(TEXT("ce.Perks.Log"), false, TEXT("Logs every perk entry point applied: the perk, its function, the value before and after."));

float UCEScriptSubsystem::ApplyPerkEntryPoint(const FFormKey& Owner, const TSet<FFormKey>& Perks, uint8 EntryPoint, float Value,
	TConstArrayView<FFormKey> TabSubjects, TFunction<TOptional<float>(const FCondition&)> OwnerValue,
	TFunction<TOptional<float>(int32 Tab, const FCondition&)> TabValue)
{
	struct FMatch { const FPerkRecord::FEffect* Effect; FFormKey Perk; };
	TArray<FMatch> Matches;
	for (const FFormKey& Perk : Perks)
	{
		const FPerkRecord* Record = GetPerkRecord(Perk);
		if (!Record) continue;
		for (const FPerkRecord::FEffect& E : Record->Effects)
		{
			if (E.Type == 2 && E.EntryPoint == EntryPoint) Matches.Add({ &E, Perk });
		}
	}
	if (Matches.IsEmpty()) return Value;
	Matches.StableSort([](const FMatch& A, const FMatch& B) { return A.Effect->Priority < B.Effect->Priority; });
	for (const FMatch& M : Matches)
	{
		const FPerkRecord::FEffect& E = *M.Effect;
		bool bHolds = true;
		for (int32 Tab = 0; Tab < E.Tabs.Num() && bHolds; ++Tab)
		{
			if (E.Tabs[Tab].IsEmpty()) continue;
			if (Tab == 0) bHolds = OwnerConditionsHold(E.Tabs[0], Owner, false, OwnerValue);
			else
			{
				const FFormKey Subject = TabSubjects.IsValidIndex(Tab - 1) ? TabSubjects[Tab - 1] : FFormKey();
				// The caller's answers first (an item's instance: its mods' keywords), and EPIsDamageType (736: the
				// subject is the damage type).
				bHolds = !Subject.IsNull() && OwnerConditionsHold(E.Tabs[Tab], Subject, false, [&](const FCondition& C) -> TOptional<float>
				{
					if (C.Function == 736) return Subject == C.Param1Form ? 1.f : 0.f;
					return TabValue ? TabValue(Tab, C) : TOptional<float>();
				});
			}
		}
		if (!bHolds) continue;
		const float WasValue = Value;
		ON_SCOPE_EXIT
		{
			if (CVarPerksLog.GetValueOnGameThread())
			{
				const FPerkRecord* Record = GetPerkRecord(M.Perk);
				UE_LOG(LogCEWorld, Log, TEXT("Perk entry %d: %s (%s) function %d %.3f: %.3f -> %.3f"), EntryPoint, *M.Perk.ToString(), Record ? *Record->EditorId : TEXT(""),
					E.Function, E.Value, WasValue, Value);
			}
		};
		// The owner's actor value (its own answer first: what its equipment gives it counts).
		float ActorValue = 0.f;
		if (!E.ParamForm.IsNull())
		{
			FCondition Ask;
			Ask.Function = 14;
			Ask.Param1Form = E.ParamForm;
			const TOptional<float> Own = OwnerValue ? OwnerValue(Ask) : TOptional<float>();
			ActorValue = Own.IsSet() ? Own.GetValue() : GetActorValue(Owner, E.ParamForm);
		}
		switch (E.Function)
		{
		case 1: Value = E.Value; break;                                         // Set Value
		case 2: Value += E.Value; break;                                        // Add Value
		case 3: Value *= E.Value; break;                                        // Multiply Value
		case 4: Value += FMath::FRandRange(FMath::Min(E.Value, E.Value2), FMath::Max(E.Value, E.Value2)); break; // Add Range To Value
		case 5: Value += ActorValue * E.Value; break;                           // Add Actor Value Mult
		case 6: Value = FMath::Abs(Value); break;                               // Absolute Value
		case 7: Value = -FMath::Abs(Value); break;                              // Negative Absolute Value
		case 12: Value = ActorValue * E.Value; break;                           // Set to Actor Value Mult
		case 13: Value *= ActorValue * E.Value; break;                          // Multiply Actor Value Mult
		case 14: Value *= 1.f + ActorValue * E.Value; break;                    // Multiply 1 + Actor Value Mult
		default: break;                                                         // (leveled lists, spells, texts: not values)
		}
	}
	return Value;
}

void UCEScriptSubsystem::ExplainPerkActivate(const FFormKey& Actor, const FFormKey& Target, const FFormKey& Perk)
{
	const FPerkRecord* Record = GetPerkRecord(Perk);
	if (!Record || !State) { UE_LOG(LogCEWorld, Log, TEXT("Perk %s: no record"), *Perk.ToString()); return; }
	for (const FPerkRecord::FEffect& E : Record->Effects)
	{
		if (E.Type != 2 || E.EntryPoint != uint8(EPerkEntryPoint::Activate) || E.Function != 9) continue;
		for (int32 Tab = 0; Tab < E.Tabs.Num(); ++Tab)
		{
			const FFormKey Subject = Tab == 0 ? Actor : Target;
			for (const FCondition& C : E.Tabs[Tab])
			{
				const TOptional<float> V = ScriptCondition(C, Subject, FFormKey());
				UE_LOG(LogCEWorld, Log, TEXT("Perk %s entry %d tab %d on %s: function %d (%s) compare %d %g%s -> %s"), *Perk.ToString(), E.EntryId, Tab, *Subject.ToString(), C.Function,
					*C.Param1Form.ToString(), int32(C.Compare), C.Value, C.IsOr() ? TEXT(" OR") : TEXT(""), V.IsSet() ? *FString::Printf(TEXT("%g (%s)"), *V, C.Test(*V, C.Value) ? TEXT("holds") : TEXT("fails")) : TEXT("unanswered"));
			}
			UE_LOG(LogCEWorld, Log, TEXT("Perk %s entry %d tab %d: %s"), *Perk.ToString(), E.EntryId, Tab, ScriptConditions(E.Tabs[Tab], Subject, FFormKey(), false) ? TEXT("holds") : TEXT("fails"));
		}
	}
}

TArray<UCEScriptSubsystem::FPerkActivateChoice> UCEScriptSubsystem::GetPerkActivateChoices(const FFormKey& Actor, const FFormKey& Target)
{
	TArray<FPerkActivateChoice> Out;
	if (Actor.IsNull() || Target.IsNull() || !State) return Out;
	const TSharedPtr<const FCEGameData> Data = GameData();
	for (const FFormKey& Perk : GetPerks(Actor))
	{
		const FPerkRecord* Record = GetPerkRecord(Perk);
		if (!Record) continue;
		for (const FPerkRecord::FEffect& E : Record->Effects)
		{
			if (E.Type != 2 || E.EntryPoint != uint8(EPerkEntryPoint::Activate) || E.Function != 9) continue;
			bool bHolds = true;
			for (int32 Tab = 0; Tab < E.Tabs.Num() && bHolds; ++Tab)
			{
				if (E.Tabs[Tab].Num()) bHolds = ScriptConditions(E.Tabs[Tab], Tab == 0 ? Actor : Target, FFormKey(), false);
			}
			if (!bHolds) continue;
			FPerkActivateChoice& C = Out.AddDefaulted_GetRef();
			C.Perk = Perk;
			C.EntryId = E.EntryId;
			C.Flags = E.ActivateFlags;
			FRecordData R;
			if (Data && E.LabelField != INDEX_NONE && ReadRecord(Perk, R)) C.Label = Data->GetFieldText(R, E.LabelField);
		}
	}
	return Out;
}

bool UCEScriptSubsystem::RunPerkActivateChoice(const FFormKey& Actor, const FFormKey& Target, const FFormKey& Perk, uint16 EntryId)
{
	if (!GetPerkActivateChoices(Actor, Target).ContainsByPredicate([&](const FPerkActivateChoice& C) { return C.Perk == Perk && C.EntryId == EntryId; }))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Perk activate: %s entry %d no longer offered on %s"), *Perk.ToString(), EntryId, *Target.ToString());
		return false;
	}
	FRecordData R;
	FScriptData Scripts;
	if (!EnsureVM() || !ReadRecord(Perk, R) || !CEData::DecodeScripts(R, Scripts)) return false;
	const FScriptFragment* Fragment = Scripts.Fragments.FindByPredicate([EntryId](const FScriptFragment& F) { return F.Index == EntryId; });
	if (!Fragment)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Perk activate: %s entry %d has no fragment"), *Perk.ToString(), EntryId);
		return false;
	}
	BindForm(Perk);
	const FString Script = Fragment->ScriptName.IsEmpty() ? Scripts.FragmentScript.ScriptName : Fragment->ScriptName;
	const TSharedPtr<CEScript::FScriptInstance> Instance = VM->InstanceAs(GetObject(Perk), FName(*Script));
	if (!Instance) return false;
	UE_LOG(LogCEWorld, Log, TEXT("Perk activate: %s %s.%s on %s"), *Perk.ToString(), *Script, *Fragment->Function, *Target.ToString());
	VM->Call(Instance, FName(*Fragment->Function), { FormValue(Target, TEXT("ObjectReference")), FormValue(Actor, TEXT("Actor")) });
	return true;
}

FString UCEScriptSubsystem::GetPerkDescription(const FFormKey& Perk) const
{
	const FPerkRecord* Record = GetPerkRecord(Perk);
	const TSharedPtr<const FCEGameData> Data = GameData();
	FRecordData R;
	if (!Record || !Data || Record->DescriptionField == INDEX_NONE || !ReadRecord(Perk, R)) return FString();
	return Data->GetFieldText(R, Record->DescriptionField);
}

float UCEScriptSubsystem::GetGameSettingFloat(const FString& Name, float Default) const
{
	if (const float* Set = State ? State->GameSettings.Find(Name.ToLower()) : nullptr) return *Set;
	const TSharedPtr<const FCEGameData> Data = GameData();
	FRecordData R;
	if (!Data || Name.IsEmpty() || !ReadRecord(Data->GetDatabase().FindByEditorId(Tag("GMST"), Name), R))
	{
		float BuiltIn = Default;
		return CEWorld::BuiltInGameSetting(Name, BuiltIn) ? BuiltIn : Default;
	}
	const TCHAR Kind = FChar::ToLower(Name[0]);
	if (Kind == 'f') { float F = Default; R.Read(Tag("DATA"), 0, F); return F; }
	int32 I = int32(Default);
	R.Read(Tag("DATA"), 0, I);
	return Kind == 'b' ? float(I != 0) : float(I);
}

int32 UCEScriptSubsystem::GetFactionRank(const FFormKey& Reference, const FFormKey& Faction)
{
	if (const TMap<FFormKey, int32>* Set = State->FactionRanks.Find(Reference))
	{
		if (const int32* R = Set->Find(Faction)) return *R;
	}
	int32 Out = -2;
	FRecordData R;
	if (ReadRecord(ReferenceBase(Reference), R))
	{
		for (int32 i = 0; i < R.Count(CEData::MakeTag("SNAM")); ++i)
		{
			const TConstArrayView<uint8> B = R.Get(CEData::MakeTag("SNAM"), i);
			uint32 Id = 0;
			if (B.Num() >= 5 && R.Read(CEData::MakeTag("SNAM"), 0, Id, i) && R.ResolveFormId(Id) == Faction) Out = int8(B[4]);
		}
	}
	return Out;
}
