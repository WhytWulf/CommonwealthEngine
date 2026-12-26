// SPDX-License-Identifier: MIT
// Garden of Eden's actor queries, from its published declarations. Each answer comes from what the engine already
// knows of a character: its condition functions (the same answers packages and dialogue get), its records, active
// magic effects, combat targets and equipped weapon.
// - Engine internals the game keeps and this engine doesn't (AI timers, process levels, eye tracking targets, cover,
//   knock states) answer as an idle character would: timers set are kept and given back.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/Conditions.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	SV GoeActArray(FName Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		A->Items = MoveTemp(Items);
		if (A->Items.Num() > 128) A->Items.SetNum(128);
		return SV::MakeArray(A);
	}
}

void UCEScriptSubsystem::RegisterGoeActorNatives()
{
	FScriptVM& V = *VM;
	auto Reg = [&V](const TCHAR* Name, FNativeFunction Fn)
	{
		for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, Name, Fn);
	};
	auto Float = [](const FNativeCall& C, int32 i, float Default = 0.f) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Int = [](const FNativeCall& C, int32 i, int32 Default = 0) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default = false) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Forms = [this](const TArray<FFormKey>& In, FName Type) { TArray<SV> Out; for (const FFormKey& K : In) Out.Add(FormValue(K, Type)); return GoeActArray(Type, MoveTemp(Out)); };
	auto ActorArg = [this](const FNativeCall& C, int32 i = 0) { return C.Args.IsValidIndex(i) ? C.Args[i] : SV(); };
	// A condition function's value for the actor (CTDA function index), unset if nothing answers it.
	auto Cond = [this](const FFormKey& Actor, uint16 Function, const FFormKey& Param = FFormKey(), uint32 RawParam = 0) -> TOptional<float>
	{
		if (Actor.IsNull()) return {};
		FCondition C;
		C.Function = Function;
		C.Param1Form = Param;
		C.Param1 = RawParam;
		return ScriptCondition(C, Actor, FFormKey());
	};
	auto CondBool = [Cond](const FFormKey& Actor, uint16 Function, const FFormKey& Param = FFormKey()) { const TOptional<float> V = Cond(Actor, Function, Param); return V.IsSet() && V.GetValue() != 0.f; };
	auto Query = [this](const FFormKey& Actor, const TCHAR* What, const FFormKey& Arg = FFormKey()) { return ActorQuery && !Actor.IsNull() && ActorQuery(Actor, What, Arg); };
	auto Call = [this](const TCHAR* Class, const TCHAR* Function, const SV& Self, TArray<SV> Args = {}) { return CallNativeOn(Class, Function, Self, MoveTemp(Args)); };
	auto Av = [this](const TCHAR* EditorId)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data ? Data->GetDatabase().FindByEditorId(Tag("AVIF"), EditorId) : FFormKey();
	};
	auto Base = [this, Call](const SV& Actor)
	{
		const SV B = Call(TEXT("Actor"), TEXT("GetLeveledActorBase"), Actor);
		return B.Type == EType::Object ? FormOf(B.Object) : FFormKey();
	};

	// ---------------------------------------------------------------- Movement and state (condition functions)
	Reg(TEXT("IsFleeing"), [this, CondBool](FNativeCall& C) { C.Result = SV::MakeBool(CondBool(ArgForm(C, 0), 329)); });
	Reg(TEXT("IsPathing"), [this, CondBool](FNativeCall& C) { C.Result = SV::MakeBool(CondBool(ArgForm(C, 0), 704)); });
	Reg(TEXT("IsCurrentPathValid"), [this, CondBool](FNativeCall& C) { C.Result = SV::MakeBool(CondBool(ArgForm(C, 0), 704)); });
	Reg(TEXT("IsPathingComplete"), [this, CondBool](FNativeCall& C) { C.Result = SV::MakeBool(!CondBool(ArgForm(C, 0), 704)); });
	Reg(TEXT("CalculatePath"), [this, CondBool](FNativeCall& C) { C.Result = SV::MakeBool(CondBool(ArgForm(C, 0), 704)); });
	Reg(TEXT("GetDesiredSpeed"), [this, Cond](FNativeCall& C) { C.Result = SV::MakeFloat(Cond(ArgForm(C, 0), 623).Get(0.f)); });
	Reg(TEXT("IsFiringWeapon"), [this, CondBool](FNativeCall& C) { C.Result = SV::MakeBool(CondBool(ArgForm(C, 0), 672)); });
	Reg(TEXT("IsSighting"), [this, Query](FNativeCall& C) { C.Result = SV::MakeBool(Query(ArgForm(C, 0), TEXT("IronSights"))); });
	Reg(TEXT("IsFiringWeaponWhileSighting"), [this, Query, CondBool](FNativeCall& C) { const FFormKey A = ArgForm(C, 0); C.Result = SV::MakeBool(Query(A, TEXT("IronSights")) && CondBool(A, 672)); });
	Reg(TEXT("IsWeaponAlerted"), [this, Query](FNativeCall& C) { C.Result = SV::MakeBool(Query(ArgForm(C, 0), TEXT("WeaponDrawn"))); });
	Reg(TEXT("GetWeaponMagicDrawn"), [this, Query](FNativeCall& C) { C.Result = SV::MakeBool(Query(ArgForm(C, 0), TEXT("WeaponDrawn"))); });
	Reg(TEXT("IsWeaponRelaxed"), [this, Query](FNativeCall& C) { C.Result = SV::MakeBool(!Query(ArgForm(C, 0), TEXT("WeaponDrawn"))); });
	// Weapon state: 0 sheathed, 3 drawn (the game's WEAPON_STATE values).
	Reg(TEXT("GetWeaponState"), [this, Query](FNativeCall& C) { C.Result = SV::MakeInt(Query(ArgForm(C, 0), TEXT("WeaponDrawn")) ? 3 : 0); });
	Reg(TEXT("IsWeaponBlocked"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("IsReloadingWeapon"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("IsTurning"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("IsEating"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("IsUnderwater"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("IsAvoidingPlayer"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("GetKnockStateEnum"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });
	Reg(TEXT("GetCommandTypePerforming"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	Reg(TEXT("GetActorAnimationSpeed"), [](FNativeCall& C) { C.Result = SV::MakeFloat(1.f); });
	Reg(TEXT("GetCurrentProcessLevel"), [this, Call, ActorArg](FNativeCall& C) { C.Result = SV::MakeInt(Call(TEXT("ObjectReference"), TEXT("Is3DLoaded"), ActorArg(C)).AsBool() ? 0 : 3); });
	Reg(TEXT("GetCurrentEyeLevel"), [this](FNativeCall& C)
	{
		FVector3f Eye;
		FPlacement P;
		const FFormKey A = ArgForm(C, 0);
		C.Result = SV::MakeFloat(ActorVector && ActorVector(A, TEXT("Eye"), Eye) && LocateReference(A, P) ? Eye.Z - P.Position.Z : 0.f);
	});
	Reg(TEXT("GetSex"), [this, Call, ActorArg, Base](FNativeCall& C) { const FFormKey B = Base(ActorArg(C)); C.Result = B.IsNull() ? SV::MakeInt(-1) : Call(TEXT("ActorBase"), TEXT("GetSex"), FormValue(B, TEXT("ActorBase"))); });
	Reg(TEXT("IsInvulnerable"), [this, Call, ActorArg, Base](FNativeCall& C) { const FFormKey B = Base(ActorArg(C)); C.Result = SV::MakeBool(!B.IsNull() && Call(TEXT("ActorBase"), TEXT("IsInvulnerable"), FormValue(B, TEXT("ActorBase"))).AsBool()); });
	Reg(TEXT("GetAppearanceSource"), [this, ActorArg, Base](FNativeCall& C) { C.Result = FormValue(Base(ActorArg(C)), TEXT("ActorBase")); });
	Reg(TEXT("GetMyKiller"), [this, Call, ActorArg](FNativeCall& C) { C.Result = Call(TEXT("Actor"), TEXT("GetKiller"), ActorArg(C)); });
	Reg(TEXT("GetCombatStyle"), [this, Call, ActorArg](FNativeCall& C) { C.Result = Call(TEXT("Actor"), TEXT("GetCombatStyle"), ActorArg(C)); });
	Reg(TEXT("GetFactions"), [this, Call, ActorArg](FNativeCall& C) { C.Result = Call(TEXT("Lighthouse"), TEXT("GetFactions"), SV(), { ActorArg(C) }); });
	Reg(TEXT("DrinkPotion"), [this, Call](FNativeCall& C) { Call(TEXT("Lighthouse"), TEXT("DrinkPotion"), SV(), TArray<SV>(C.Args)); });
	Reg(TEXT("GetEditorLocationForm"), [this, Call, ActorArg](FNativeCall& C) { C.Result = Call(TEXT("ObjectReference"), TEXT("GetEditorLocation"), ActorArg(C)); });
	TSharedRef<TMap<FFormKey, FFormKey>> EditorLocations = MakeShared<TMap<FFormKey, FFormKey>>();
	Reg(TEXT("GetMyEditorLocation"), [this, Call, ActorArg, EditorLocations](FNativeCall& C)
	{
		if (const FFormKey* L = EditorLocations->Find(ArgForm(C, 0))) { C.Result = FormValue(*L, TEXT("Location")); return; }
		C.Result = Call(TEXT("ObjectReference"), TEXT("GetEditorLocation"), ActorArg(C));
	});
	Reg(TEXT("SetMyEditorLocation"), [this, Call, ActorArg, EditorLocations](FNativeCall& C)
	{
		const SV Old = Call(TEXT("ObjectReference"), TEXT("GetEditorLocation"), ActorArg(C));
		const FFormKey A = ArgForm(C, 0), L = ArgForm(C, 1);
		if (!A.IsNull()) { if (L.IsNull()) EditorLocations->Remove(A); else EditorLocations->Add(A, L); }
		C.Result = Old;
	});
	Reg(TEXT("IsQuadruped"), [this, Call, ActorArg](FNativeCall& C)
	{
		// Creatures without a hand-held weapon slot and not humanoid: the race isn't flagged playable-shaped. Read as
		// the race's biped object names lacking hands is unreliable; dogs, deathclaws' kin and radstags have the
		// "ActorTypeAnimal" keyword in the base game.
		const SV R = Call(TEXT("Actor"), TEXT("GetRace"), ActorArg(C));
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Animal = Data ? Data->GetDatabase().FindByEditorId(Tag("KYWD"), TEXT("ActorTypeAnimal")) : FFormKey();
		C.Result = SV::MakeBool(!Animal.IsNull() && R.Type == EType::Object && ReferenceHasKeyword(ArgForm(C, 0), Animal));
	});

	// ---------------------------------------------------------------- Limbs
	Reg(TEXT("IsCrippled"), [this, Call, ActorArg, Av](FNativeCall& C)
	{
		bool bAny = false;
		for (const TCHAR* Limb : { TEXT("PerceptionCondition"), TEXT("EnduranceCondition"), TEXT("LeftAttackCondition"), TEXT("RightAttackCondition"),
			TEXT("LeftMobilityCondition"), TEXT("RightMobilityCondition"), TEXT("BrainCondition") })
		{
			const FFormKey A = Av(Limb);
			if (A.IsNull()) continue;
			// Only limbs it has (a base value): a value never given reads 0.
			const SV Value = FormValue(A, TEXT("ActorValue"));
			if (Call(TEXT("Actor"), TEXT("GetBaseValue"), ActorArg(C), { Value }).AsFloat() > 0.f && Call(TEXT("Actor"), TEXT("GetValue"), ActorArg(C), { Value }).AsFloat() <= 0.f) { bAny = true; break; }
		}
		C.Result = SV::MakeBool(bAny);
	});
	Reg(TEXT("DoesPowerArmorCoverLimb"), [this, Call, ActorArg](FNativeCall& C) { C.Result = SV::MakeBool(Call(TEXT("Actor"), TEXT("IsInPowerArmor"), ActorArg(C)).AsBool()); });
	Reg(TEXT("GetGroundDistanceFromLimb"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });
	Reg(TEXT("GetHeadAngle"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });

	// ---------------------------------------------------------------- Furniture
	Reg(TEXT("GetOccupiedFurnitureRef"), [this, Call, ActorArg](FNativeCall& C) { C.Result = Call(TEXT("Actor"), TEXT("GetFurnitureReference"), ActorArg(C)); });
	Reg(TEXT("GetOccupiedFurnitureRefMarkerID"), [this, Call, ActorArg](FNativeCall& C) { C.Result = SV::MakeInt(Call(TEXT("Actor"), TEXT("GetFurnitureReference"), ActorArg(C)).Type == EType::Object ? 0 : -1); });
	Reg(TEXT("CurrentFurnitureHasKeyword"), [this, CondBool](FNativeCall& C) { C.Result = SV::MakeBool(CondBool(ArgForm(C, 0), 766, ArgForm(C, 1))); });
	Reg(TEXT("GetCurrentFurnitureIdle"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("MoveActorToFurniture"), [this, Call, ActorArg](FNativeCall& C) { if (C.Args.IsValidIndex(1)) Call(TEXT("Actor"), TEXT("SnapIntoInteraction"), ActorArg(C), { C.Args[1] }); });

	// ---------------------------------------------------------------- Worn and held
	Reg(TEXT("WornApparelHasKeywordCount"), [this, Cond](FNativeCall& C) { C.Result = SV::MakeInt(int32(Cond(ArgForm(C, 0), 722, ArgForm(C, 1)).Get(0.f))); });
	auto Weapon = [this](const FFormKey& Actor, FItemRecordInfo& Out)
	{
		FFormKey W;
		return HeldWeaponInfo && !Actor.IsNull() && HeldWeaponInfo(Actor, W, Out);
	};
	Reg(TEXT("GetEquippedWeaponAmmo"), [this, Weapon](FNativeCall& C) { FItemRecordInfo W; C.Result = Weapon(ArgForm(C, 0), W) ? FormValue(W.Ammo, TEXT("Ammo")) : SV(); });
	Reg(TEXT("GetEquippedWeaponDamage"), [this, Weapon](FNativeCall& C) { FItemRecordInfo W; C.Result = SV::MakeFloat(Weapon(ArgForm(C, 0), W) ? float(W.TotalDamage()) : 0.f); });
	Reg(TEXT("GetEquippedWeaponRange"), [this, Weapon](FNativeCall& C) { FItemRecordInfo W; C.Result = SV::MakeFloat(Weapon(ArgForm(C, 0), W) ? W.MaxRange : 0.f); });
	Reg(TEXT("GetEquippedWeaponRateOfFire"), [this, Weapon](FNativeCall& C) { FItemRecordInfo W; C.Result = SV::MakeFloat(Weapon(ArgForm(C, 0), W) && W.Kind == EItemKind::Weapon ? float(1.0 / CEWorld::PlayerShotInterval(W)) : 0.f); });
	Reg(TEXT("GetEquippedWeaponLoadedAmmoCount"), [this, Weapon](FNativeCall& C) { FItemRecordInfo W; C.Result = SV::MakeInt(Weapon(ArgForm(C, 0), W) ? W.Capacity : 0); });
	Reg(TEXT("SetEquippedWeaponLoadedAmmoCount"), [](FNativeCall&) {});
	Reg(TEXT("ReloadWeaponSilent"), [](FNativeCall&) {});
	Reg(TEXT("GetWeaponAnimType"), [this, Weapon](FNativeCall& C) { FItemRecordInfo W; C.Result = SV::MakeFloat(Weapon(ArgForm(C, 0), W) ? float(uint8(W.Animation)) : 0.f); });
	Reg(TEXT("GetEquippedWeaponAccuracy"), [this, Call, ActorArg](FNativeCall& C)
	{
		const SV W = Call(TEXT("Actor"), TEXT("GetEquippedWeapon"), ActorArg(C), { SV::MakeInt(0) });
		FRecordData R;
		uint8 X = 0;
		C.Result = SV::MakeFloat(W.Type == EType::Object && ReadRecord(FormOf(W.Object), R) && R.Read(Tag("DNAM"), 105, X) ? float(X) : 0.f);
	});
	Reg(TEXT("GetModWeaponAttackDamagePerkMultiplier"), [](FNativeCall& C) { C.Result = SV::MakeFloat(1.f); });
	Reg(TEXT("GetEquippedWeight"), [this, Query](FNativeCall& C)
	{
		const FFormKey A = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		float Total = 0.f;
		if (Data) for (const FFormKey& I : GoeItems(A)) if (Query(A, TEXT("Equipped"), I)) { FItemRecordInfo X; if (CEWorld::ReadItem(*Data, I, X)) Total += X.Weight; }
		C.Result = SV::MakeFloat(Total);
	});
	Reg(TEXT("EquipHighestScoredWeapon"), [this, Call, ActorArg](FNativeCall& C)
	{
		// The weapon it carries that hits hardest.
		const FFormKey A = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		FFormKey Best;
		int32 BestDamage = -1;
		if (Data) for (const FFormKey& I : GoeItems(A)) { FItemRecordInfo X; if (CEWorld::ReadItem(*Data, I, X) && X.Kind == EItemKind::Weapon && !X.bNonPlayable && X.TotalDamage() > BestDamage) { Best = I; BestDamage = X.TotalDamage(); } }
		if (!Best.IsNull()) Call(TEXT("Actor"), TEXT("EquipItem"), ActorArg(C), { FormValue(Best, TEXT("Form")), SV::MakeBool(false), SV::MakeBool(true) });
		C.Result = SV::MakeBool(!Best.IsNull());
	});
	Reg(TEXT("HandleItemEquip"), [](FNativeCall&) {});
	Reg(TEXT("PickUpObject"), [this, Call, ActorArg, Int](FNativeCall& C)
	{
		if (C.Args.IsValidIndex(1) && C.Args[1].Type == EType::Object)
			Call(TEXT("ObjectReference"), TEXT("AddItem"), ActorArg(C), { C.Args[1], SV::MakeInt(FMath::Max(1, Int(C, 2, 1))), SV::MakeBool(!(C.Args.IsValidIndex(3) && C.Args[3].AsBool())) });
	});

	// ---------------------------------------------------------------- Spells, perks, effects
	auto BaseList = [this](const FFormKey& Base, uint32 Field)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		if (!ReadRecord(Base, R)) return Out;
		for (int32 i = 0; i < R.Count(Field); ++i) { uint32 Id = 0; if (R.Read(Field, 0, Id, i) && Id) Out.AddUnique(R.ResolveFormId(Id)); }
		return Out;
	};
	Reg(TEXT("GetSpells"), [this, BaseList, ActorArg, Base, Forms](FNativeCall& C) { C.Result = Forms(BaseList(Base(ActorArg(C)), Tag("SPLO")), TEXT("Spell")); });
	Reg(TEXT("GetPerks"), [this, BaseList, ActorArg, Base, Forms](FNativeCall& C)
	{
		const FFormKey A = ArgForm(C, 0);
		TArray<FFormKey> Out = BaseList(Base(ActorArg(C)), Tag("PRKR"));
		TSet<FFormKey> Have;
		if (IsPlayerReference(A) && GetPlayerPerks && GetPlayerPerks(A, Have)) for (const FFormKey& P : Have) Out.AddUnique(P);
		C.Result = Forms(Out, TEXT("Perk"));
	});
	auto EffectsOn = [this](const FFormKey& Actor, const FFormKey& Effect)
	{
		TArray<const FActiveEffect*> Out;
		for (const FActiveEffect& E : ActiveEffects) if (E.Target == Actor && (Effect.IsNull() || E.Effect == Effect)) Out.Add(&E);
		return Out;
	};
	Reg(TEXT("GetMagicEffects"), [this, EffectsOn, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), FFormKey())) Out.AddUnique(E->Effect);
		C.Result = Forms(Out, TEXT("MagicEffect"));
	});
	auto EffectFloats = [this, EffectsOn](TFunction<float(const FActiveEffect&)> Of)
	{
		return [this, EffectsOn, Of](FNativeCall& C)
		{
			TArray<SV> Out;
			for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), ArgForm(C, 1))) Out.Add(SV::MakeFloat(Of(*E)));
			C.Result = GoeActArray(TEXT("Float"), MoveTemp(Out));
		};
	};
	Reg(TEXT("GetActiveMagicEffectMagnitudes"), EffectFloats([](const FActiveEffect& E) { return E.Magnitude; }));
	Reg(TEXT("GetActiveMagicEffectElapsedTimes"), EffectFloats([](const FActiveEffect& E) { return E.Elapsed; }));
	Reg(TEXT("GetActiveMagicEffectRemainingDurations"), EffectFloats([](const FActiveEffect& E) { return E.bConstant ? -1.f : FMath::Max(0.f, E.Duration - E.Elapsed); }));
	Reg(TEXT("GetActiveMagicEffectSourceEffects"), [this, EffectsOn, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), ArgForm(C, 1))) Out.Add(E->Spell);
		C.Result = Forms(Out, TEXT("Form"));
	});
	// Detrimental effects (MGEF flag 0x4) on the value.
	auto TakingFrom = [this, EffectsOn, Av](const TCHAR* Value, bool bDetrimental)
	{
		const FString Name = Value;
		return [this, EffectsOn, Av, Name, bDetrimental](FNativeCall& C)
		{
			const FFormKey Target = Av(*Name);
			bool bHit = false;
			for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), FFormKey())) if (E->Value == Target && E->Magnitude > 0.f && (!bDetrimental || (E->Flags & 0x4))) { bHit = true; break; }
			C.Result = SV::MakeBool(bHit);
		};
	};
	Reg(TEXT("IsTakingHealthDamageFromActiveEffect"), TakingFrom(TEXT("Health"), true));
	Reg(TEXT("IsTakingRadDamageFromActiveEffect"), TakingFrom(TEXT("Rads"), false));

	// ---------------------------------------------------------------- Combat and detection
	Reg(TEXT("GetAITargetRef"), [this, Call, ActorArg](FNativeCall& C) { C.Result = Call(TEXT("Actor"), TEXT("GetCombatTarget"), ActorArg(C)); });
	Reg(TEXT("GetCurrentPackageTarget"), [this, Call, ActorArg](FNativeCall& C) { C.Result = Call(TEXT("Actor"), TEXT("GetDialogueTarget"), ActorArg(C)); });
	Reg(TEXT("GetAIFollowTargetRef"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetGreetRef"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetHeadtrackTargets"), [](FNativeCall& C) { C.Result = GoeActArray(TEXT("ObjectReference"), {}); });
	auto Targets = [this](const FFormKey& A) { return CombatTargetsOf && !A.IsNull() ? CombatTargetsOf(A) : TArray<FFormKey>(); };
	auto TargetOf = [this, Call](const FFormKey& A) { const SV T = Call(TEXT("Actor"), TEXT("GetCombatTarget"), FormValue(A, TEXT("Actor"))); return T.Type == EType::Object ? FormOf(T.Object) : FFormKey(); };
	Reg(TEXT("GetCombatTargeters"), [this, Targets, TargetOf, Forms](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<FFormKey> Out;
		for (const FFormKey& T : Targets(Me)) if (TargetOf(T) == Me) Out.Add(T);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	// Its group: those in combat with any of its targets and not with it.
	auto Group = [this, Targets](const FFormKey& Me)
	{
		TArray<FFormKey> Out;
		const TArray<FFormKey> Mine = Targets(Me);
		TSet<FFormKey> Seen;
		for (const FFormKey& Enemy : Mine)
		{
			for (const FFormKey& Other : Targets(Enemy))
			{
				if (Other == Me || Seen.Contains(Other) || Mine.Contains(Other)) continue;
				Seen.Add(Other);
				if (!Targets(Other).Contains(Me)) Out.Add(Other);
			}
		}
		return Out;
	};
	Reg(TEXT("GetCombatGroupMembers"), [this, Group, Bool, Forms](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<FFormKey> Out = Group(Me);
		if (!Bool(C, 1) && !Me.IsNull()) Out.Insert(Me, 0);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	Reg(TEXT("GetCombatGroupMemberCount"), [this, Group](FNativeCall& C) { const FFormKey Me = ArgForm(C, 0); C.Result = SV::MakeInt(Me.IsNull() ? 0 : Group(Me).Num() + 1); });
	Reg(TEXT("GetCombatGroupTargets"), [this, Targets, Group, Forms](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<FFormKey> Out = Targets(Me);
		for (const FFormKey& Ally : Group(Me)) for (const FFormKey& T : Targets(Ally)) Out.AddUnique(T);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	Reg(TEXT("GetCombatGroupTargetCount"), [this, Targets, Group](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<FFormKey> Out = Targets(Me);
		for (const FFormKey& Ally : Group(Me)) for (const FFormKey& T : Targets(Ally)) Out.AddUnique(T);
		C.Result = SV::MakeInt(Out.Num());
	});
	Reg(TEXT("GetCurrentCombatThreatLevel"), [this, Targets](FNativeCall& C) { C.Result = SV::MakeFloat(float(Targets(ArgForm(C, 0)).Num())); });
	Reg(TEXT("LogActorCombatGroupAddress"), [](FNativeCall&) {});
	auto Nearby = [this](const FFormKey& Me)
	{
		FPlacement P;
		return FindActorsNear && LocateReference(Me, P) ? FindActorsNear(P.Position, 8192.f, false) : TArray<FFormKey>();
	};
	Reg(TEXT("GetActorsDetectedBy"), [this, Nearby, Forms](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<FFormKey> Out;
		if (IsDetectedByOf) for (const FFormKey& A : Nearby(Me)) if (A != Me && IsDetectedByOf(A, Me)) Out.Add(A);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	Reg(TEXT("GetActorsDetecting"), [this, Nearby, Forms](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<FFormKey> Out;
		if (IsDetectedByOf) for (const FFormKey& A : Nearby(Me)) if (A != Me && IsDetectedByOf(Me, A)) Out.Add(A);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	// Detection level of the player: 0 lost, 3 seen (the game's 0..3).
	Reg(TEXT("GetDetectionLevel"), [this](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0), Player = PlayerReference();
		C.Result = SV::MakeInt(IsDetectedByOf && !Me.IsNull() && Me != Player && IsDetectedByOf(Player, Me) ? 3 : 0);
	});
	Reg(TEXT("HitActor"), [this, Call, Av, Float](FNativeCall& C)
	{
		const FFormKey Health = Av(TEXT("Health"));
		if (!C.Args.IsValidIndex(1) || C.Args[1].Type != EType::Object || Health.IsNull()) { C.Result = SV::MakeBool(false); return; }
		Call(TEXT("Actor"), TEXT("DamageValue"), C.Args[1], { FormValue(Health, TEXT("ActorValue")), SV::MakeFloat(Float(C, 2)) });
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("SetVATSMysteriousStranger"), [](FNativeCall& C) { C.Result = SV(); });

	// ---------------------------------------------------------------- Look and face
	Reg(TEXT("SetEyeTarget"), [this, Call, ActorArg](FNativeCall& C) { if (C.Args.IsValidIndex(1)) Call(TEXT("Actor"), TEXT("SetLookAt"), ActorArg(C), { C.Args[1], SV::MakeBool(false) }); C.Result = SV::MakeBool(C.Args.IsValidIndex(1)); });
	Reg(TEXT("ClearEyeTracking"), [this, Call, ActorArg](FNativeCall& C) { Call(TEXT("Actor"), TEXT("ClearLookAt"), ActorArg(C)); C.Result = SV::MakeBool(true); });
	Reg(TEXT("ResetFacialExpression"), [this, Call, ActorArg](FNativeCall& C) { Call(TEXT("Actor"), TEXT("ClearExpressionOverride"), ActorArg(C)); C.Result = SV::MakeBool(true); });
	Reg(TEXT("GetAnimArchetypeKeyword"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetAnimFaceArchetypeKeyword"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetSpeakingAnimArchetype"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("UpdateAlpha"), [](FNativeCall&) {});
	Reg(TEXT("ResetHavokPhysics"), [](FNativeCall&) {});
	Reg(TEXT("ExitCover"), [](FNativeCall&) {});
	Reg(TEXT("ForceTransitionToIdle"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("ActorJump"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("PutCreatedPackage"), [](FNativeCall&) {});
	Reg(TEXT("ResetCurrentPackageData"), [this, Call, ActorArg](FNativeCall&) {});
	Reg(TEXT("GetCurrentPackageHourEvaluated"), [this](FNativeCall& C) { C.Result = SV::MakeInt(WorldGameHour ? int32(WorldGameHour()) : 0); });

	// ---------------------------------------------------------------- AI timers (kept per actor)
	TSharedRef<TMap<FString, float>> Timers = MakeShared<TMap<FString, float>>();
	for (const TCHAR* Timer : { TEXT("Breath"), TEXT("EvaluatePackage"), TEXT("Greeting"), TEXT("Hello"), TEXT("IdleChatter"), TEXT("Wait") })
	{
		const FString T = Timer;
		Reg(*(TEXT("Get") + T + TEXT("Timer")), [this, Timers, T](FNativeCall& C) { const float* V = Timers->Find(ArgForm(C, 0).ToString() + T); C.Result = SV::MakeFloat(V ? *V : 0.f); });
		Reg(*(TEXT("Set") + T + TEXT("Timer")), [this, Timers, T, Float](FNativeCall& C) { const FFormKey A = ArgForm(C, 0); if (!A.IsNull()) Timers->Add(A.ToString() + T, Float(C, 1)); C.Result = SV::MakeBool(!A.IsNull()); });
	}
	Reg(TEXT("GetUnderwaterTimer"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });

	// ---------------------------------------------------------------- Tinting (NPC_ hair and skin colours)
	Reg(TEXT("GetTintingData"), [this, ActorArg, Base](FNativeCall& C)
	{
		SV S = VM->NewStruct(TEXT("GardenOfEden3#TintingData"));
		FRecordData R;
		if (ReadRecord(Base(ActorArg(C)), R))
		{
			// QNAM: skin tone r, g, b, a (floats 0..1).
			float Q[4] = { 0, 0, 0, 0 };
			for (int32 i = 0; i < 4; ++i) R.Read(Tag("QNAM"), i * 4, Q[i]);
			auto Set = [&S](const TCHAR* Member, int32 V) { if (SV* M = FScriptVM::StructMember(S, Member)) *M = SV::MakeInt(V); };
			Set(TEXT("iBodyColorR"), FMath::RoundToInt(Q[0] * 255.f));
			Set(TEXT("iBodyColorG"), FMath::RoundToInt(Q[1] * 255.f));
			Set(TEXT("iBodyColorB"), FMath::RoundToInt(Q[2] * 255.f));
			Set(TEXT("iBodyColorA"), FMath::RoundToInt(Q[3] * 255.f));
		}
		C.Result = S;
	});
}
