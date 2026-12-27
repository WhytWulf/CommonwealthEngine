// SPDX-License-Identifier: MIT
// Magic: spells, enchantments, potions and their effects (MGEF), as the game's records describe them. Each effect
// starts on its target (if its conditions hold), changes actor values by its archetype (value modifiers at once or
// over their duration, recovering ones put back when they end), runs its scripts as an ActiveMagicEffect, and ends.
#include "CEScriptState.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEData/PerkRecords.h"
#include "CEData/QuestRecords.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/Conditions.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEData/ScriptData.h"
#include "CEScript/ScriptVM.h"
#include "HAL/IConsoleManager.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	TAutoConsoleVariable<bool> CVarMagicLog(TEXT("ce.Magic.Log"), false, TEXT("Log spells cast and magic effects starting and ending."));
	const FFormKey& HealthValue() { static const FFormKey K(FName(TEXT("Fallout4.esm")), 0x0002D4); return K; }

	bool LooksFiery(const FString& Name)
	{
		const FString L = Name.ToLower();
		return L.Contains(TEXT("fire")) || L.Contains(TEXT("flame")) || L.Contains(TEXT("burn")) || L.Contains(TEXT("incendiar")) || L.Contains(TEXT("napalm"));
	}
}

bool UCEScriptSubsystem::FireAimedSpell(const FFormKey& Spell, const FFormKey& Source, const FFormKey& Target, FFormKey& OutHit)
{
	if (!FireSpellProjectile || Source.IsNull()) return false;
	FRecordData R;
	FSpellInfo Info;
	if (!ReadRecord(Spell, R) || !CEData::DecodeSpell(R, Info)) return false;
	for (const FEffectItem& Item : Info.Effects)
	{
		FRecordData ER;
		FMagicEffectInfo Effect;
		if (!ReadRecord(Item.Effect, ER) || !CEData::DecodeMagicEffect(ER, Effect)) continue;
		// (Delivery 2: aimed.)
		if ((Effect.Delivery == 2 || Info.Delivery == 2) && !Effect.Projectile.IsNull()) return FireSpellProjectile(Effect.Projectile, Source, Target, OutHit);
	}
	return false;
}

int32 UCEScriptSubsystem::CastSpell(const FFormKey& Spell, const FFormKey& Caster, const FFormKey& Target, float Scale, bool bForceConstant)
{
	if (!EnsureVM() || Spell.IsNull() || Target.IsNull()) return 0;
	FRecordData R;
	FSpellInfo Info;
	if (!ReadRecord(Spell, R) || !CEData::DecodeSpell(R, Info)) return 0;
	const bool bConstant = bForceConstant || R.Type == Tag("SPEL") && (Info.Type == FSpellInfo::TypeAbility || Info.Type == FSpellInfo::TypeDisease || Info.Type == FSpellInfo::TypeAddiction);
	if (bConstant)
	{
		TArray<FHeldSpell>& Held = HeldSpells.FindOrAdd(Target);
		if (!Held.ContainsByPredicate([&](const FHeldSpell& H) { return H.Spell == Spell; })) Held.Add({ Spell, Caster, Scale, bForceConstant });
	}
	int32 Started = 0;
	// A harmful effect the target resists (its resist value: rad resistance against a hazard's rads) lands weaker.
	auto Resisted = [&](const FMagicEffectInfo& Effect, float Magnitude)
	{
		if (Magnitude <= 0.f || Effect.ResistValue.IsNull() || !(Effect.Flags & FMagicEffectInfo::Detrimental) || !ResistedMagnitude) return Magnitude;
		return ResistedMagnitude(Target, Effect.ResistValue, Magnitude);
	};
	for (int32 ItemIndex = 0; ItemIndex < Info.Effects.Num(); ++ItemIndex)
	{
		const FEffectItem& Item = Info.Effects[ItemIndex];
		FRecordData ER;
		FMagicEffectInfo Effect;
		if (!ReadRecord(Item.Effect, ER) || !CEData::DecodeMagicEffect(ER, Effect)) continue;
		// The item's conditions (unknown functions: it doesn't apply), then the effect's own (unknown: it does).
		if (Item.bConditional)
		{
			TArray<FCondition> Conditions;
			CEData::DecodeConditions(R, Item.FirstField, Item.EndField, Conditions);
			if (!ScriptConditions(Conditions, Target, FFormKey(), false)) continue;
		}
		{
			TArray<FCondition> Conditions;
			CEData::DecodeConditions(ER, Conditions);
			if (Conditions.Num() && !ScriptConditions(Conditions, Target, FFormKey(), true)) continue;
		}
		// Already running from this spell: an ability isn't had twice; anything else starts over (a hazard's fire
		// re-applied while one stands in it), not stacking.
		if (FActiveEffect* Running = ActiveEffects.FindByPredicate([&](const FActiveEffect& A) { return A.Target == Target && A.Spell == Spell && A.Effect == Item.Effect && A.Item == ItemIndex; }))
		{
			// (Its strength as now cast: a tapering hazard's grows as one walks in.)
			if (!bConstant) { Running->Elapsed = 0.f; Running->Caster = Caster; Running->Magnitude = Resisted(Effect, (Effect.Flags & FMagicEffectInfo::NoMagnitude) ? 0.f : Item.Magnitude * Scale); }
			continue;
		}
		FActiveEffect& E = ActiveEffects.AddDefaulted_GetRef();
		E.Id = NextEffectId++;
		E.Target = Target;
		E.Caster = Caster;
		E.Spell = Spell;
		E.Effect = Item.Effect;
		E.Item = ItemIndex;
		E.ImageSpaceModifier = Effect.ImageSpaceModifier;
		E.HitShader = Effect.HitShader;
		E.HitArt = Effect.HitArt;
		if (Effect.Archetype == FMagicEffectInfo::Cloak) E.CloakSpell = Effect.AssociatedItem;
		E.Perk = Effect.Perk;
		E.Archetype = Effect.Archetype;
		E.Flags = Effect.Flags;
		E.Value = Effect.ActorValue;
		E.SecondValue = Effect.SecondActorValue;
		E.SecondWeight = Effect.SecondValueWeight;
		E.Magnitude = Resisted(Effect, (Effect.Flags & FMagicEffectInfo::NoMagnitude) ? 0.f : Item.Magnitude * Scale);
		E.Duration = (Effect.Flags & FMagicEffectInfo::NoDuration) ? 0.f : float(Item.Duration);
		E.bConstant = bConstant;
		// Fire: by its name, or the shader it plays on those it hits.
		E.bFire = LooksFiery(Effect.EditorId) || LooksFiery(Info.EditorId);
		if (!E.bFire && !Effect.HitShader.IsNull())
		{
			FRecordData SR;
			if (ReadRecord(Effect.HitShader, SR)) E.bFire = LooksFiery(SR.GetString(Tag("EDID")));
		}
		// Its scripts, on an ActiveMagicEffect of its own.
		FScriptData Scripts;
		if (CEData::DecodeScripts(ER, Scripts) && Scripts.Scripts.Num())
		{
			E.Object = MakeShared<FScriptGameObject>();
			E.Object->HostId = NextHostId++;
			E.Object->NativeClass = TEXT("ActiveMagicEffect");
			for (const FScriptAttachment& S : Scripts.Scripts)
			{
				if (S.IsRemoved() || S.ScriptName.IsEmpty()) continue;
				if (VM->Attach(E.Object.ToSharedRef(), FName(*S.ScriptName))) State->PendingProperties.Add({ E.Object, S });
			}
			// Their property values (as BindForm sets them).
			if (!State->bSettingProperties)
			{
				State->bSettingProperties = true;
				while (State->PendingProperties.Num())
				{
					const FCEScriptState::FPendingProperties P = State->PendingProperties.Pop(EAllowShrinking::No);
					const TSharedPtr<FScriptInstance> Instance = VM->InstanceAs(P.Object.ToSharedRef(), FName(*P.Script.ScriptName));
					if (!Instance) continue;
					for (const FScriptProperty& Prop : P.Script.Properties)
					{
						if (Prop.Flags == 3) continue;
						const FName PropName(*Prop.Name);
						FName Type = NAME_None;
						for (const FScriptClass* Cl = Instance->Class; Cl && Type.IsNone(); Cl = Cl->Parent)
						{
							if (const FScriptClass::FProperty* Found = Cl->Properties.Find(PropName)) Type = Found->Pex->Type;
						}
						VM->SetPropertyInitial(Instance, PropName, ToValue(Prop.Value, Type));
					}
				}
				State->bSettingProperties = false;
			}
		}
		if (CVarMagicLog.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Magic: %s casts %s on %s: %s (archetype %u, %.1f for %.0f s%s%s%s)"), *Caster.ToString(), *Info.EditorId, *Target.ToString(),
				*Effect.EditorId, Effect.Archetype, E.Magnitude, E.Duration, E.bConstant ? TEXT(", constant") : TEXT(""), E.bFire ? TEXT(", fire") : TEXT(""),
				E.Object ? TEXT(", scripted") : TEXT(""));
		}
		const int32 Id = E.Id;
		StartEffect(E);
		++Started;
		// (StartEffect's events may have changed the list; an instant effect is over at once.)
		if (FActiveEffect* Still = ActiveEffects.FindByPredicate([Id](const FActiveEffect& A) { return A.Id == Id; }); Still && !Still->bConstant && Still->Duration <= 0.f)
		{
			EndEffect(*Still);
			ActiveEffects.RemoveAll([Id](const FActiveEffect& A) { return A.Id == Id; });
		}
	}
	return Started;
}

bool UCEScriptSubsystem::IsInvertedValue(const FFormKey& Value) const
{
	if (Value.IsNull()) return false;
	static TMap<FFormKey, bool> Known; // (form keys only: plain data)
	if (const bool* Found = Known.Find(Value)) return *Found;
	FRecordData R;
	uint32 Flags = 0;
	const bool bInverted = ReadRecord(Value, R) && R.Type == Tag("AVIF") && R.Read(Tag("AVFL"), 0, Flags) && (Flags & 0x04000000) != 0;
	Known.Add(Value, bInverted);
	return bInverted;
}

void UCEScriptSubsystem::ChangeEffectValue(const FActiveEffect& E, const FFormKey& Value, float Delta)
{
	if (Value.IsNull() || Delta == 0.f) return;
	// Rads: a "damaging" effect (food, a glowing one's touch) raises it, a restoring one (RadAway) lowers it, never past 0.
	if (IsInvertedValue(Value))
	{
		const float Now = GetActorValue(E.Target, Value);
		State->Values.FindOrAdd(E.Target).Add(Value, FMath::Max(0.f, Now - Delta));
		return;
	}
	if (Value == HealthValue())
	{
		PendingHealth.FindOrAdd({ E.Target, E.Caster }) += Delta;
		return;
	}
	State->Values.FindOrAdd(E.Target).Add(Value, GetActorValue(E.Target, Value) + Delta);
}

void UCEScriptSubsystem::StartEffect(FActiveEffect& E)
{
	NotifyPclEvent(EPclEvent::MagicEffect, E.Target, E.Caster, E.Effect);
	const float Sign = (E.Flags & FMagicEffectInfo::Detrimental) ? -1.f : 1.f;
	const bool bActor = !IsLiveActor || IsLiveActor(E.Target);
	using A = FMagicEffectInfo::EArchetype;
	if (bActor)
	{
		const FFormKey Value = E.Archetype == A::ValueAndParts && E.Value.IsNull() ? HealthValue() : E.Value;
		const bool bValues = E.Archetype == A::ValueModifier || E.Archetype == A::ValueAndParts || E.Archetype == A::DualValueModifier
			|| E.Archetype == A::Absorb || E.Archetype == A::PeakValueModifier || E.Archetype == A::AccumulateMagnitude;
		E.Value = Value;
		// For a while, then put back (a buff, a chem): all of it now. At once (no duration): now. Else, over its duration (TickMagic).
		const bool bRecovers = E.Archetype == A::PeakValueModifier || (E.Flags & FMagicEffectInfo::Recover) || E.bConstant;
		if (bValues && (bRecovers || E.Duration <= 0.f))
		{
			ChangeEffectValue(E, Value, Sign * E.Magnitude);
			if (E.Archetype == A::DualValueModifier) ChangeEffectValue(E, E.SecondValue, Sign * E.Magnitude * E.SecondWeight);
			if (E.Archetype == A::Absorb && !E.Caster.IsNull())
			{
				FActiveEffect Back = E;
				Back.Target = E.Caster;
				ChangeEffectValue(Back, Value, E.Magnitude);
			}
			E.Applied = bRecovers ? Sign * E.Magnitude : 0.f;
		}
		if (E.bFire && ShowEffectBurning) ShowEffectBurning(E.Target, E.Caster, E.bConstant ? 0.f : FMath::Max(E.Duration, 2.f));
	}
	// The target hears of it (unless the effect makes no hit event), and those waiting for it on the target.
	const SV CasterValue = E.Caster.IsNull() ? SV() : FormValue(E.Caster, TEXT("ObjectReference"));
	const SV EffectValue = FormValue(E.Effect, TEXT("MagicEffect"));
	if (!(E.Flags & FMagicEffectInfo::NoHitEvent)) SendRefEvent(E.Target, TEXT("OnMagicEffectApply"), { CasterValue, EffectValue });
	TArray<FMagicListener> Due;
	MagicListeners.RemoveAll([&](const FMagicListener& L)
	{
		if (!L.Listener.IsValid()) return true;
		if (L.Target != E.Target) return false;
		if (!L.Effect.IsNull() && L.Effect != E.Effect && !GetListContents(L.Effect).Contains(E.Effect)) return false;
		Due.Add(L);
		return true; // (one-shot, as hit events)
	});
	for (const FMagicListener& L : Due)
	{
		// OnMagicEffectApply(akTarget, akCaster, akEffect)
		VM->Call(L.Listener.Pin(), TEXT("OnMagicEffectApply"), { FormValue(E.Target, TEXT("ObjectReference")), CasterValue, EffectValue });
	}
	if (!E.ImageSpaceModifier.IsNull() && IsPlayerReference(E.Target)) SetImageSpaceModifier(FName(TEXT("effect"), E.Id), E.ImageSpaceModifier, 1.f, 0.f, E.Target);
	// Its hit shader on whoever it's on while it lasts (fire has its own burning look).
	if (!E.bFire && !E.HitShader.IsNull() && bActor && PlayEffectShader) PlayEffectShader(E.Target, E.HitShader, -1.f);
	// Its hit effect art, as long (not abilities': theirs - a molerat's spit, a jetpack's flame - their graphs show
	// on their own events, which aren't played; on all the time they'd be wrong).
	if (!E.HitArt.IsNull() && bActor && !E.bConstant) SetArtObject(E.Target, E.HitArt, -1.f);
	if (E.Object)
	{
		VM->SendEvent(E.Object.ToSharedRef(), TEXT("OnEffectStart"), { FormValue(E.Target, TEXT("Actor")), E.Caster.IsNull() ? SV() : FormValue(E.Caster, TEXT("Actor")) });
	}
}

void UCEScriptSubsystem::EndEffect(FActiveEffect& E)
{
	// A buff wears off.
	if (E.Applied != 0.f)
	{
		ChangeEffectValue(E, E.Value, -E.Applied);
		if (E.Archetype == FMagicEffectInfo::DualValueModifier) ChangeEffectValue(E, E.SecondValue, -E.Applied * E.SecondWeight);
		E.Applied = 0.f;
	}
	if (E.bFire && ShowEffectBurning && E.bConstant) ShowEffectBurning(E.Target, E.Caster, -1.f);
	if (!E.ImageSpaceModifier.IsNull()) SetImageSpaceModifier(FName(TEXT("effect"), E.Id), FFormKey());
	if (!E.bFire && !E.HitShader.IsNull() && PlayEffectShader)
	{
		// (Unless another effect on it shows the same.)
		const bool bStill = ActiveEffects.ContainsByPredicate([&](const FActiveEffect& O) { return O.Id != E.Id && O.Target == E.Target && O.HitShader == E.HitShader; });
		if (!bStill) PlayEffectShader(E.Target, E.HitShader, 0.f);
	}
	if (!E.HitArt.IsNull() && !E.bConstant && !ActiveEffects.ContainsByPredicate([&](const FActiveEffect& O) { return O.Id != E.Id && O.Target == E.Target && O.HitArt == E.HitArt; }))
	{
		SetArtObject(E.Target, E.HitArt, 0.f);
	}
	if (E.Object)
	{
		VM->SendEvent(E.Object.ToSharedRef(), TEXT("OnEffectFinish"), { FormValue(E.Target, TEXT("Actor")), E.Caster.IsNull() ? SV() : FormValue(E.Caster, TEXT("Actor")) });
	}
	if (CVarMagicLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Magic: %s ends on %s"), *E.Effect.ToString(), *E.Target.ToString());
}

void UCEScriptSubsystem::FlushEffectHealth()
{
	TMap<TPair<FFormKey, FFormKey>, float> Due = MoveTemp(PendingHealth);
	PendingHealth.Reset();
	for (const TPair<TPair<FFormKey, FFormKey>, float>& H : Due)
	{
		if (ChangeActorHealth && H.Value != 0.f) ChangeActorHealth(H.Key.Key, H.Key.Value, H.Value);
	}
}

static TAutoConsoleVariable<bool> CVarPerkAbilities(TEXT("ce.Magic.PerkAbilities"), true, TEXT("The player's perks' abilities (PRKE type 1 spells) are on the player while they have the perk."));
static TAutoConsoleVariable<bool> CVarRecheckConditions(TEXT("ce.Magic.RecheckConditions"), true, TEXT("Abilities' and worn enchantments' effect conditions are looked at again every second."));

void UCEScriptSubsystem::SyncPlayerPerkAbilities()
{
	const FFormKey Player = PlayerReference();
	TSet<FFormKey> Want;
	if (CVarPerkAbilities.GetValueOnGameThread())
	{
		for (const FFormKey& Perk : GetPerks(Player))
		{
			TArray<FFormKey>* Abilities = PerkAbilityCache.Find(Perk);
			if (!Abilities)
			{
				Abilities = &PerkAbilityCache.Add(Perk);
				FRecordData R;
				FPerkRecord Info;
				if (ReadRecord(Perk, R) && CEData::DecodePerk(R, Info))
				{
					for (const FPerkRecord::FEffect& E : Info.Effects) if (E.Type == 1 && !E.Form.IsNull()) Abilities->AddUnique(E.Form);
				}
			}
			Want.Append(*Abilities);
		}
	}
	for (const FFormKey& Spell : Want)
	{
		if (PlayerPerkAbilities.Contains(Spell)) continue;
		if (CVarMagicLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Magic: a perk gives the player ability %s"), *Spell.ToString());
		CastSpell(Spell, Player, Player);
	}
	for (const FFormKey& Spell : PlayerPerkAbilities)
	{
		if (Want.Contains(Spell)) continue;
		const TSet<FFormKey>* Given = State->Spells.Find(Player); // (also given by a script: stays)
		if (!(Given && Given->Contains(Spell))) DispelSpell(Player, Spell);
	}
	PlayerPerkAbilities = MoveTemp(Want);
}

void UCEScriptSubsystem::AddEffectPerks(const FFormKey& Actor, TSet<FFormKey>& Out) const
{
	for (const FActiveEffect& E : ActiveEffects) if (!E.Perk.IsNull() && E.Target == Actor) Out.Add(E.Perk);
}

void UCEScriptSubsystem::SyncAliasSpells()
{
	FCEQuests* Quests = GetQuests();
	if (!Quests || !State) return;
	TMap<FFormKey, TSet<FFormKey>> Want;
	Quests->ForEachHeld([&](const FFormKey& Target, const TArray<TPair<FFormKey, int32>>& By)
	{
		for (const TPair<FFormKey, int32>& Held : By)
		{
			const FQuestRecord* Record = Quests->IsRunning(Held.Key) ? QuestRecord(Held.Key) : nullptr;
			const FQuestRecord::FAlias* Alias = Record ? Record->Aliases.FindByPredicate([&](const FQuestRecord::FAlias& A) { return A.Id == Held.Value; }) : nullptr;
			if (Alias && Alias->Spells.Num()) Want.FindOrAdd(Target).Append(Alias->Spells);
		}
	});
	for (const TPair<FFormKey, TSet<FFormKey>>& Pair : Want)
	{
		const TSet<FFormKey>* Had = AliasSpellsGiven.Find(Pair.Key);
		for (const FFormKey& Spell : Pair.Value)
		{
			if (Spell.IsNull() || (Had && Had->Contains(Spell))) continue;
			if (CVarMagicLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Magic: an alias gives %s spell %s"), *Pair.Key.ToString(), *Spell.ToString());
			CastSpell(Spell, Pair.Key, Pair.Key);
		}
	}
	for (const TPair<FFormKey, TSet<FFormKey>>& Pair : AliasSpellsGiven)
	{
		const TSet<FFormKey>* Still = Want.Find(Pair.Key);
		const TSet<FFormKey>* Given = State->Spells.Find(Pair.Key); // (also given by a script: stays)
		for (const FFormKey& Spell : Pair.Value)
		{
			if ((Still && Still->Contains(Spell)) || (Given && Given->Contains(Spell))) continue;
			if (CVarMagicLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Magic: %s's alias spell %s ends"), *Pair.Key.ToString(), *Spell.ToString());
			DispelSpell(Pair.Key, Spell);
		}
	}
	AliasSpellsGiven = MoveTemp(Want);
}

void UCEScriptSubsystem::RecheckHeldSpells()
{
	if (!CVarRecheckConditions.GetValueOnGameThread()) return;
	// (A copy: casting adds to the map.)
	const TMap<FFormKey, TArray<FHeldSpell>> Held = HeldSpells;
	for (const TPair<FFormKey, TArray<FHeldSpell>>& Pair : Held)
	{
		const FFormKey Target = Pair.Key;
		if (State->Dead.Contains(Target) && !IsPlayerReference(Target)) continue;
		for (const FHeldSpell& H : Pair.Value)
		{
			bool* Conditional = SpellConditional.Find(H.Spell);
			FRecordData R;
			FSpellInfo Info;
			const bool bRead = ReadRecord(H.Spell, R) && CEData::DecodeSpell(R, Info);
			if (!Conditional)
			{
				bool bAny = false;
				for (const FEffectItem& Item : Info.Effects)
				{
					FRecordData ER;
					bAny |= Item.bConditional || (ReadRecord(Item.Effect, ER) && ER.Count(Tag("CTDA")) > 0);
				}
				Conditional = &SpellConditional.Add(H.Spell, bRead && bAny);
			}
			if (!*Conditional || !bRead) continue;
			// Effects whose conditions no longer hold end; then the spell again starts those that hold and aren't on.
			for (int32 ItemIndex = 0; ItemIndex < Info.Effects.Num(); ++ItemIndex)
			{
				const FEffectItem& Item = Info.Effects[ItemIndex];
				bool bHolds = true;
				if (Item.bConditional)
				{
					TArray<FCondition> Conditions;
					CEData::DecodeConditions(R, Item.FirstField, Item.EndField, Conditions);
					bHolds = ScriptConditions(Conditions, Target, FFormKey(), false);
				}
				if (bHolds)
				{
					FRecordData ER;
					TArray<FCondition> Conditions;
					if (ReadRecord(Item.Effect, ER)) CEData::DecodeConditions(ER, Conditions);
					bHolds = Conditions.IsEmpty() || ScriptConditions(Conditions, Target, FFormKey(), true);
				}
				if (bHolds) continue;
				const int32 i = ActiveEffects.IndexOfByPredicate([&](const FActiveEffect& A) { return A.Target == Target && A.Spell == H.Spell && A.Item == ItemIndex; });
				if (i == INDEX_NONE) continue;
				FActiveEffect E = ActiveEffects[i];
				ActiveEffects.RemoveAt(i);
				if (CVarMagicLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Magic: %s's %s: %s off (its conditions no longer hold)"), *Target.ToString(), *Info.EditorId, *E.Effect.ToString());
				EndEffect(E);
			}
			CastSpell(H.Spell, H.Caster, Target, H.Scale, H.bForceConstant);
		}
	}
}

void UCEScriptSubsystem::TickMagic(float DeltaTime)
{
	if ((HeldCheckIn -= DeltaTime) <= 0.f && State)
	{
		HeldCheckIn = 1.f;
		SyncPlayerPerkAbilities();
		SyncAliasSpells();
		RecheckHeldSpells();
	}
	HealthFlushIn -= DeltaTime;
	// Instant ones at once; over time, every half second.
	const bool bInstant = PendingHealth.Num() && ActiveEffects.IsEmpty();
	if (PendingHealth.Num() && (HealthFlushIn <= 0.f || bInstant))
	{
		HealthFlushIn = 0.5f;
		FlushEffectHealth();
	}
	if (ActiveEffects.IsEmpty()) return;
	using A = FMagicEffectInfo::EArchetype;
	TArray<int32> Over;
	struct FCloakCast { FFormKey Spell, Wearer; FVector3f Center; float Radius; };
	TArray<FCloakCast> Cloaks;
	for (FActiveEffect& E : ActiveEffects)
	{
		// The dead lose their effects.
		if (State->Dead.Contains(E.Target) && !IsPlayerReference(E.Target)) { Over.Add(E.Id); continue; }
		// A cloak: its spell, every half second, on everyone around (within its magnitude, in feet): thermal sight's glow,
		// a glowing creature's radiation.
		if (!E.CloakSpell.IsNull() && FindActorsNear && (E.CloakIn -= DeltaTime) <= 0.f)
		{
			E.CloakIn = 0.5f; // (before the spells it gave last time, often a second long, run out)
			FPlacement At;
			if (LocateReference(E.Target, At))
			{
				const float Radius = FMath::Min(E.Magnitude * 21.33f, 12000.f);
				Cloaks.Add({ E.CloakSpell, E.Target, At.Position, Radius });
			}
		}
		const float Step = E.bConstant ? DeltaTime : FMath::Min(DeltaTime, FMath::Max(0.f, E.Duration - E.Elapsed));
		E.Elapsed += DeltaTime;
		// Over its duration: a second's magnitude each second (fire burning, a stimpak healing).
		const bool bOverTime = (E.Archetype == A::ValueModifier || E.Archetype == A::ValueAndParts || E.Archetype == A::DualValueModifier || E.Archetype == A::Absorb)
			&& !(E.Flags & FMagicEffectInfo::Recover) && !E.bConstant && E.Duration > 0.f;
		if (bOverTime && Step > 0.f && (!IsLiveActor || IsLiveActor(E.Target)))
		{
			const float Sign = (E.Flags & FMagicEffectInfo::Detrimental) ? -1.f : 1.f;
			ChangeEffectValue(E, E.Value, Sign * E.Magnitude * Step);
			if (E.Archetype == A::DualValueModifier) ChangeEffectValue(E, E.SecondValue, Sign * E.Magnitude * Step * E.SecondWeight);
			if (E.Archetype == A::Absorb && !E.Caster.IsNull())
			{
				FActiveEffect Back = E;
				Back.Target = E.Caster;
				ChangeEffectValue(Back, E.Value, E.Magnitude * Step);
			}
		}
		if (!E.bConstant && E.Elapsed >= E.Duration) Over.Add(E.Id);
	}
	for (const FCloakCast& Cloak : Cloaks)
	{
		for (const FFormKey& Other : FindActorsNear(Cloak.Center, Cloak.Radius, false))
		{
			if (Other != Cloak.Wearer) CastSpell(Cloak.Spell, Cloak.Wearer, Other);
		}
	}
	for (const int32 Id : Over)
	{
		const int32 i = ActiveEffects.IndexOfByPredicate([Id](const FActiveEffect& E) { return E.Id == Id; });
		if (i == INDEX_NONE) continue;
		FActiveEffect E = ActiveEffects[i];
		ActiveEffects.RemoveAt(i);
		EndEffect(E);
	}
}

void UCEScriptSubsystem::DispelSpell(const FFormKey& Target, const FFormKey& Spell)
{
	if (TArray<FHeldSpell>* Held = HeldSpells.Find(Target))
	{
		Held->RemoveAll([&](const FHeldSpell& H) { return Spell.IsNull() || H.Spell == Spell; });
		if (Held->IsEmpty()) HeldSpells.Remove(Target);
	}
	TArray<FActiveEffect> Gone;
	ActiveEffects.RemoveAll([&](const FActiveEffect& E)
	{
		if (E.Target != Target || (!Spell.IsNull() && E.Spell != Spell)) return false;
		Gone.Add(E);
		return true;
	});
	for (FActiveEffect& E : Gone) EndEffect(E);
}

int32 UCEScriptSubsystem::DispelHarmfulEffects(const FFormKey& Target)
{
	TArray<FActiveEffect> Gone;
	ActiveEffects.RemoveAll([&](const FActiveEffect& E)
	{
		if (E.Target != Target || E.bConstant || !(E.Flags & (FMagicEffectInfo::Hostile | FMagicEffectInfo::Detrimental))) return false;
		Gone.Add(E);
		return true;
	});
	for (FActiveEffect& E : Gone) EndEffect(E);
	return Gone.Num();
}

TArray<FFormKey> UCEScriptSubsystem::ActiveMagicEffectsOn(const FFormKey& Target) const
{
	TArray<FFormKey> Out;
	for (const FActiveEffect& E : ActiveEffects) if (E.Target == Target) Out.AddUnique(E.Effect);
	return Out;
}

UCEScriptSubsystem::FActiveEffect* UCEScriptSubsystem::EffectOfInstance(const TSharedPtr<FScriptInstance>& Instance)
{
	const TSharedPtr<FScriptGameObject> Owner = Instance ? Instance->Owner.Pin() : nullptr;
	if (!Owner) return nullptr;
	return ActiveEffects.FindByPredicate([&](const FActiveEffect& E) { return E.Object == Owner; });
}

void UCEScriptSubsystem::RegisterMagicNatives()
{
	FScriptVM& V = *VM;
	const FName Spell(TEXT("Spell")), Actor(TEXT("Actor")), Ref(TEXT("ObjectReference")), Effect(TEXT("ActiveMagicEffect")), ScriptObject(TEXT("ScriptObject")),
		Potion(TEXT("Potion")), Ench(TEXT("Enchantment"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	// akSpell.Cast(akSource, akTarget = None): on the target, else on the source.
	V.RegisterNative(Spell, TEXT("Cast"), [this, Self](FNativeCall& C)
	{
		const FFormKey Source = ArgForm(C, 0), Target = ArgForm(C, 1);
		// Aimed at another reference: what the projectile hits gets it (Conquest finds the ground by a beam's explosion).
		FFormKey Hit;
		if (!Target.IsNull() && Target != Source && FireAimedSpell(Self(C), Source, Target, Hit))
		{
			if (!Hit.IsNull()) CastSpell(Self(C), Source, Hit);
			return;
		}
		CastSpell(Self(C), Source, Target.IsNull() ? Source : Target);
	});
	// RemoteCast(akSource, akBlameActor, akTarget = None)
	V.RegisterNative(Spell, TEXT("RemoteCast"), [this, Self](FNativeCall& C)
	{
		const FFormKey Source = ArgForm(C, 0), Blame = ArgForm(C, 1), Target = ArgForm(C, 2);
		CastSpell(Self(C), Blame.IsNull() ? Source : Blame, Target.IsNull() ? Source : Target);
	});
	V.RegisterNative(Spell, TEXT("IsHostile"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		FSpellInfo Info;
		bool bHostile = false;
		if (ReadRecord(Self(C), R) && CEData::DecodeSpell(R, Info))
		{
			for (const FEffectItem& I : Info.Effects)
			{
				FRecordData ER;
				FMagicEffectInfo M;
				if (ReadRecord(I.Effect, ER) && CEData::DecodeMagicEffect(ER, M) && (M.Flags & FMagicEffectInfo::Hostile)) bHostile = true;
			}
		}
		C.Result = SV::MakeBool(bHostile);
	});
	V.RegisterNative(Actor, TEXT("DoCombatSpellApply"), [this, Self](FNativeCall& C) { const FFormKey T = ArgForm(C, 1); CastSpell(ArgForm(C, 0), Self(C), T.IsNull() ? Self(C) : T); });
	V.RegisterNative(Actor, TEXT("DispelSpell"), [this, Self](FNativeCall& C) { const FFormKey S = ArgForm(C, 0); if (!S.IsNull()) DispelSpell(Self(C), S); C.Result = SV::MakeBool(true); });
	V.RegisterNative(Actor, TEXT("DispelAllSpells"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const TSet<FFormKey>* Abilities = State->Spells.Find(Me);
		TArray<FActiveEffect> Gone;
		ActiveEffects.RemoveAll([&](const FActiveEffect& E) { if (E.Target != Me || E.bConstant || (Abilities && Abilities->Contains(E.Spell))) return false; Gone.Add(E); return true; });
		for (FActiveEffect& E : Gone) EndEffect(E);
	});
	// Spells scripts give: abilities take effect (until removed); others are just known.
	V.RegisterNative(Actor, TEXT("AddSpell"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C), S = ArgForm(C, 0);
		if (S.IsNull()) { C.Result = SV::MakeBool(false); return; }
		bool bNew = false;
		State->Spells.FindOrAdd(Me).Add(S, &bNew);
		FRecordData R;
		FSpellInfo Info;
		if (ReadRecord(S, R) && CEData::DecodeSpell(R, Info) && (Info.Type == FSpellInfo::TypeAbility || Info.Type == FSpellInfo::TypeDisease || Info.Type == FSpellInfo::TypeAddiction))
		{
			CastSpell(S, Me, Me);
		}
		C.Result = SV::MakeBool(bNew);
	});
	V.RegisterNative(Actor, TEXT("RemoveSpell"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C), S = ArgForm(C, 0);
		const bool bHad = State->Spells.FindOrAdd(Me).Remove(S) > 0;
		DispelSpell(Me, S);
		C.Result = SV::MakeBool(bHad);
	});
	auto HasEffect = [this](const FFormKey& Me, const FFormKey& M)
	{
		if (ActiveEffects.ContainsByPredicate([&](const FActiveEffect& E) { return E.Target == Me && E.Effect == M; })) return true;
		return false;
	};
	V.RegisterNative(Actor, TEXT("HasMagicEffect"), [this, Self, HasEffect](FNativeCall& C) { C.Result = SV::MakeBool(HasEffect(Self(C), ArgForm(C, 0))); });
	auto HasEffectKeyword = [this](const FFormKey& Me, const FFormKey& Keyword)
	{
		if (Keyword.IsNull()) return false;
		for (const FActiveEffect& E : ActiveEffects)
		{
			if (E.Target != Me) continue;
			FRecordData ER;
			FMagicEffectInfo M;
			if (ReadRecord(E.Effect, ER) && CEData::DecodeMagicEffect(ER, M) && M.Keywords.Contains(Keyword)) return true;
		}
		return false;
	};
	V.RegisterNative(Actor, TEXT("HasMagicEffectWithKeyword"), [this, Self, HasEffectKeyword](FNativeCall& C) { C.Result = SV::MakeBool(HasEffectKeyword(Self(C), ArgForm(C, 0))); });
	V.RegisterNative(Ref, TEXT("HasEffectKeyword"), [this, Self, HasEffectKeyword](FNativeCall& C) { C.Result = SV::MakeBool(HasEffectKeyword(Self(C), ArgForm(C, 0))); });
	// Waiting for an effect to land on something (the game's traps: gas set off by fire).
	V.RegisterNative(ScriptObject, TEXT("RegisterForMagicEffectApplyEvent"), [this](FNativeCall& C)
	{
		const FFormKey Target = ArgForm(C, 0);
		if (Target.IsNull() || !C.Self) return;
		MagicListeners.Add({ Target, ArgForm(C, 2), C.Self });
	});
	V.RegisterNative(ScriptObject, TEXT("UnregisterForMagicEffectApplyEvent"), [this](FNativeCall& C)
	{
		const FFormKey Target = ArgForm(C, 0);
		MagicListeners.RemoveAll([&](const FMagicListener& L) { return L.Listener == C.Self && (Target.IsNull() || L.Target == Target); });
	});
	V.RegisterNative(ScriptObject, TEXT("UnregisterForAllMagicEffectApplyEvents"), [this](FNativeCall& C)
	{
		MagicListeners.RemoveAll([&](const FMagicListener& L) { return L.Listener == C.Self; });
	});
	// The running effect, as its scripts see it.
	V.RegisterNative(Effect, TEXT("GetTargetActor"), [this](FNativeCall& C) { const FActiveEffect* E = EffectOfInstance(C.Self); C.Result = E ? FormValue(E->Target, TEXT("Actor")) : SV(); });
	V.RegisterNative(Effect, TEXT("GetCasterActor"), [this](FNativeCall& C) { const FActiveEffect* E = EffectOfInstance(C.Self); C.Result = E && !E->Caster.IsNull() ? FormValue(E->Caster, TEXT("Actor")) : SV(); });
	V.RegisterNative(Effect, TEXT("GetBaseObject"), [this](FNativeCall& C) { const FActiveEffect* E = EffectOfInstance(C.Self); C.Result = E ? FormValue(E->Effect, TEXT("MagicEffect")) : SV(); });
	V.RegisterNative(Effect, TEXT("GetMagnitude"), [this](FNativeCall& C) { const FActiveEffect* E = EffectOfInstance(C.Self); C.Result = SV::MakeFloat(E ? E->Magnitude : 0.f); });
	V.RegisterNative(Effect, TEXT("GetDuration"), [this](FNativeCall& C) { const FActiveEffect* E = EffectOfInstance(C.Self); C.Result = SV::MakeFloat(E ? E->Duration : 0.f); });
	V.RegisterNative(Effect, TEXT("GetTimeElapsed"), [this](FNativeCall& C) { const FActiveEffect* E = EffectOfInstance(C.Self); C.Result = SV::MakeFloat(E ? E->Elapsed : 0.f); });
	V.RegisterNative(Effect, TEXT("Dispel"), [this](FNativeCall& C)
	{
		FActiveEffect* E = EffectOfInstance(C.Self);
		if (!E) return;
		const int32 Id = E->Id;
		FActiveEffect Gone = *E;
		ActiveEffects.RemoveAll([Id](const FActiveEffect& A) { return A.Id == Id; });
		EndEffect(Gone);
	});
}
