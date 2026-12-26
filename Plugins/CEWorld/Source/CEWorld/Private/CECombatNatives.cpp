// SPDX-License-Identifier: MIT
// Combat as scripts see it: actor values (health), death, combat state, hit events. The fighting itself is the game
// module's (CECharacterCombat.cpp); it reports through these, and scripts' StartCombat / Kill reach it by the hooks.
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "CEScript/ScriptVM.h"
#include "HAL/IConsoleManager.h"

using namespace CEScript;
using SV = FScriptValue;

static TAutoConsoleVariable<bool> CVarLogHits(TEXT("ce.Scripts.LogHits"), false, TEXT("Log each hit's OnHit listeners (RegisterForHitEvent)."));

float UCEScriptSubsystem::GetActorBaseValue(const FFormKey& Reference, const FFormKey& Value) const
{
	if (const TMap<FFormKey, float>* Set = State ? State->BaseValues.Find(Reference) : nullptr)
	{
		if (const float* F = Set->Find(Value)) return *F;
	}
	// The base object's PRPS (actor value, float pairs).
	FRecordData R;
	float Out = 0.f;
	bool bFound = false;
	if (ReadRecord(ReferenceBase(Reference), R))
	{
		const TConstArrayView<uint8> B = R.Get(CEData::MakeTag("PRPS"));
		for (int32 o = 0; o + 8 <= B.Num(); o += 8)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, B.GetData() + o, 4);
			if (Id && R.ResolveFormId(Id) == Value) { FMemory::Memcpy(&Out, B.GetData() + o + 4, 4); bFound = true; }
		}
	}
	if (bFound || !State) return Out;
	// Else the actor value's own default (AVIF NAM0: a damage multiplier's is 1).
	if (const float* Known = State->ValueDefaults.Find(Value)) return *Known;
	float Default = 0.f;
	if (ReadRecord(Value, R) && R.Type == CEData::MakeTag("AVIF")) R.Read(CEData::MakeTag("NAM0"), 0, Default);
	State->ValueDefaults.Add(Value, Default);
	return Default;
}

float UCEScriptSubsystem::GetActorValue(const FFormKey& Reference, const FFormKey& Value) const
{
	if (const TMap<FFormKey, float>* Set = State ? State->Values.Find(Reference) : nullptr)
	{
		if (const float* F = Set->Find(Value)) return *F;
	}
	return GetActorBaseValue(Reference, Value);
}

void UCEScriptSubsystem::SetActorBaseValue(const FFormKey& Reference, const FFormKey& Value, float Base, bool bIfUnset)
{
	// (Characters can come before the scripts are up: outside, before any cell has loaded.)
	if (!State && !EnsureVM()) return;
	if (bIfUnset)
	{
		const TMap<FFormKey, float>* Set = State->BaseValues.Find(Reference);
		if (Set && Set->Contains(Value)) return;
	}
	State->BaseValues.FindOrAdd(Reference).Add(Value, Base);
	State->Values.FindOrAdd(Reference).Add(Value, Base);
}

void UCEScriptSubsystem::SetActorCurrentValue(const FFormKey& Reference, const FFormKey& Value, float Current)
{
	if (!State && !EnsureVM()) return;
	State->Values.FindOrAdd(Reference).Add(Value, Current);
}

bool UCEScriptSubsystem::IsActorDead(const FFormKey& Reference) const
{
	return State && State->Dead.Contains(Reference);
}

bool UCEScriptSubsystem::IsActorUnconscious(const FFormKey& Reference) const
{
	return State && State->Unconscious.Contains(Reference);
}

void UCEScriptSubsystem::SetActorDead(const FFormKey& Reference, bool bDead, const FFormKey& Killer, bool bEvents)
{
	if (!State && !EnsureVM()) return;
	if (!bDead)
	{
		State->Dead.Remove(Reference);
		if (TMap<FFormKey, FFormKey>* Killers = State->RefForms.Find(TEXT("Killer"))) Killers->Remove(Reference);
		return;
	}
	if (State->Dead.Contains(Reference)) return;
	State->Dead.Add(Reference);
	if (!Killer.IsNull()) State->RefForms.FindOrAdd(TEXT("Killer")).Add(Reference, Killer); // Actor.GetKiller
	if (!bEvents || !EnsureVM()) return; // placed dead: dead from the start, nobody saw it die
	const SV KillerValue = Killer.IsNull() ? SV() : FormValue(Killer, TEXT("Actor"));
	SendRefEvent(Reference, TEXT("OnDying"), { KillerValue });
	SendRefEvent(Reference, TEXT("OnDeath"), { KillerValue });
	NotifyPclEvent(EPclEvent::Death, Reference, Killer);
	NotifyPclEvent(EPclEvent::LifeState, Reference, FFormKey(), FFormKey(), 0, 2);
}

void UCEScriptSubsystem::NotifyCombatState(const FFormKey& Reference, const FFormKey& Target, int32 CombatState)
{
	if (!EnsureVM()) return;
	NotifyPclEvent(EPclEvent::Combat, Reference, Target, FFormKey(), CombatState);
	SendRefEvent(Reference, TEXT("OnCombatStateChanged"), { Target.IsNull() ? SV() : FormValue(Target, TEXT("Actor")), SV::MakeInt(CombatState) });
	// Garden of Eden's OnCombatStateChanged(source id, target id, state).
	SendGoEEvent(TEXT("CombatStateChanged"), TEXT("OnCombatStateChanged"), { SV::MakeInt(FullFormIdOf(FormValue(Reference, TEXT("Actor")))),
		SV::MakeInt(Target.IsNull() ? 0 : FullFormIdOf(FormValue(Target, TEXT("Actor")))), SV::MakeInt(CombatState) }, Reference);
}

void UCEScriptSubsystem::NotifyHit(const FFormKey& Target, const FFormKey& Aggressor, const FFormKey& Weapon)
{
	if (!EnsureVM()) return;
	NotifyPclEvent(EPclEvent::Hit, Target, Aggressor, Weapon);
	// Garden of Eden's OnHitEvent: ids of aggressor, source, projectile and target, then its hit and attack data (what
	// isn't known here is 0 / empty, with no hit or attack data flagged).
	if (const TSet<FName>* GoE = State->GoEEventScripts.Find(TEXT("Hit")); GoE && !GoE->IsEmpty())
	{
		auto Id = [this](const FFormKey& K, const TCHAR* Type) { return SV::MakeInt(K.IsNull() ? 0 : FullFormIdOf(FormValue(K, Type))); };
		TArray<SV> Args = { Id(Aggressor, TEXT("ObjectReference")), Id(Weapon, TEXT("Form")), SV::MakeInt(0), Id(Target, TEXT("ObjectReference")), SV::MakeBool(false) };
		// (hit data: ammo, attacker, 3 floats, body part, 2 floats, effect, flags, 2 floats, source, source base,
		// instance, spell, material, total damage, target; then attack data: flag, 3 floats, spell, keyword, 2 slots,
		// event, 2 floats... and the material name.)
		static const TCHAR Kinds[] = TEXT("iiffffiffiiffiiiiifibfffiiiisfiffifs");
		for (const TCHAR* K = Kinds; *K; ++K)
		{
			Args.Add(*K == 'i' ? SV::MakeInt(0) : *K == 'f' ? SV::MakeFloat(0.f) : *K == 'b' ? SV::MakeBool(false) : SV::MakeString(FString()));
		}
		Args[6] = Id(Aggressor, TEXT("ObjectReference")); // aiHitDataAttackerByHandleID
		Args[24] = Id(Target, TEXT("ObjectReference"));   // aiHitDataTargetByHandleID
		SendGoEEvent(TEXT("Hit"), TEXT("OnHitEvent"), Args, Target);
	}
	TArray<FCEScriptState::FHitListener> Due;
	State->HitListeners.RemoveAll([&](const FCEScriptState::FHitListener& L)
	{
		if (!L.Listener.IsValid()) return true;
		if (L.Target != Target || (!L.Aggressor.IsNull() && L.Aggressor != Aggressor)) return false;
		Due.Add(L);
		return true; // one-shot
	});
	if (CVarLogHits.GetValueOnGameThread())
	{
		FString Names;
		for (const FCEScriptState::FHitListener& L : Due) if (const TSharedPtr<FScriptInstance> I = L.Listener.Pin()) Names += (Names.IsEmpty() ? TEXT("") : TEXT(", ")) + I->Class->Name.ToString();
		UE_LOG(LogCEWorld, Log, TEXT("Hit on %s by %s: OnHit to [%s]"), *Target.ToString(), *Aggressor.ToString(), *Names);
	}
	for (const FCEScriptState::FHitListener& L : Due)
	{
		// OnHit(akTarget, akAggressor, akSource, akProjectile, abPowerAttack, abSneakAttack, abBashAttack, abHitBlocked, apMaterial)
		VM->Call(L.Listener.Pin(), TEXT("OnHit"), { FormValue(Target, TEXT("ObjectReference")), Aggressor.IsNull() ? SV() : FormValue(Aggressor, TEXT("ObjectReference")),
			Weapon.IsNull() ? SV() : FormValue(Weapon, TEXT("Form")), SV(), SV::MakeBool(false), SV::MakeBool(false), SV::MakeBool(false), SV::MakeBool(false), SV::MakeString(FString()) });
	}
}

void UCEScriptSubsystem::RegisterCombatNatives()
{
	FScriptVM& V = *VM;
	const FName Actor(TEXT("Actor"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto StateOf = [this](const FFormKey& Me, FFormKey* Target) { return CombatStateOf ? CombatStateOf(Me, Target) : 0; };
	V.RegisterNative(Actor, TEXT("IsInCombat"), [Self, StateOf](FNativeCall& C) { C.Result = SV::MakeBool(StateOf(Self(C), nullptr) != 0); });
	V.RegisterNative(Actor, TEXT("GetCombatState"), [Self, StateOf](FNativeCall& C) { C.Result = SV::MakeInt(StateOf(Self(C), nullptr)); });
	V.RegisterNative(Actor, TEXT("GetCombatTarget"), [this, Self, StateOf](FNativeCall& C)
	{
		FFormKey Target;
		C.Result = StateOf(Self(C), &Target) && !Target.IsNull() ? FormValue(Target, TEXT("Actor")) : SV();
	});
	V.RegisterNative(Actor, TEXT("StartCombat"), [this, Self](FNativeCall& C)
	{
		const FFormKey Target = ArgForm(C, 0);
		if (OnStartCombat && !Target.IsNull()) OnStartCombat(Self(C), Target);
	});
	V.RegisterNative(Actor, TEXT("StopCombat"), [this, Self](FNativeCall& C) { if (OnStartCombat) OnStartCombat(Self(C), FFormKey()); });
	V.RegisterNative(Actor, TEXT("StopCombatAlarm"), [this, Self](FNativeCall& C) { if (OnStartCombat) OnStartCombat(Self(C), FFormKey()); });
	V.RegisterNative(Actor, TEXT("IsSneaking"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(IsSneakingOf && IsSneakingOf(Self(C))); });
	// akOther.IsDetectedBy(akObserver)
	V.RegisterNative(Actor, TEXT("IsDetectedBy"), [this, Self](FNativeCall& C)
	{
		const FFormKey Observer = ArgForm(C, 0);
		C.Result = SV::MakeBool(!Observer.IsNull() && (!IsDetectedByOf || IsDetectedByOf(Self(C), Observer)));
	});

	// ScriptObject.RegisterForHitEvent(akTarget, akAggressorFilter, ...): the next hit on the target reaches this script's OnHit.
	const FName ScriptObject(TEXT("ScriptObject"));
	V.RegisterNative(ScriptObject, TEXT("RegisterForHitEvent"), [this](FNativeCall& C)
	{
		const FFormKey Target = ArgForm(C, 0);
		if (Target.IsNull() || !C.Self) return;
		State->HitListeners.Add({ Target, ArgForm(C, 1), C.Self });
	});
	V.RegisterNative(ScriptObject, TEXT("UnregisterForHitEvent"), [this](FNativeCall& C)
	{
		const FFormKey Target = ArgForm(C, 0);
		State->HitListeners.RemoveAll([&](const FCEScriptState::FHitListener& L) { return L.Listener == C.Self && (Target.IsNull() || L.Target == Target); });
	});
	V.RegisterNative(ScriptObject, TEXT("UnregisterForAllHitEvents"), [this](FNativeCall& C)
	{
		State->HitListeners.RemoveAll([&](const FCEScriptState::FHitListener& L) { return L.Listener == C.Self; });
	});
}
