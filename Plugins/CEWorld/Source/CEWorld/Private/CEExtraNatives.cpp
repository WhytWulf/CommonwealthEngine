// SPDX-License-Identifier: MIT
// Functions the AAF mods' scripts call that nothing did yet (each from its published declaration and the game's
// documented behaviour): vanilla Actor/ObjectReference/Game/Debug ones, LL_FourPlay's, Lighthouse's actor queries, and
// F4SE's UI menu functions.
#include "CEScriptState.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	SV ArrayOf(FName ElementType, TArray<SV>&& Items)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = ElementType;
		Out->Items = MoveTemp(Items);
		return SV::MakeArray(Out);
	}

	/** Degrees into -180..180. */
	float Wrap180(float Degrees)
	{
		Degrees = FMath::Fmod(Degrees + 180.f, 360.f);
		if (Degrees < 0.f) Degrees += 360.f;
		return Degrees - 180.f;
	}
}

const FCEFaceExpression* UCEScriptSubsystem::FindFaceExpression(const FFormKey& Reference) const
{
	return State ? State->FaceExpressions.Find(Reference) : nullptr;
}

void UCEScriptSubsystem::SetFaceExpression(const FFormKey& Reference, TArray<uint8>&& Values)
{
	if (!State || Reference.IsNull()) return;
	Values.SetNum(FMath::Min(Values.Num(), CEWorld::NumMfgMorphs));
	while (Values.Num() && Values.Last() == 0) Values.Pop();
	FCEFaceExpression& Face = State->FaceExpressions.FindOrAdd(Reference);
	if (Face.Values == Values && Face.Revision != 0) return;
	Face.Values = MoveTemp(Values);
	Face.Revision = ++State->FaceRevision;
}

bool UCEScriptSubsystem::IsPlayerTeammate(const FFormKey& Reference) const
{
	return State && State->Teammates.Contains(Reference);
}

bool UCEScriptSubsystem::IsIgnoringFriendlyHits(const FFormKey& Reference) const
{
	return State && State->IgnoringFriendlyHits.Contains(Reference);
}

void UCEScriptSubsystem::GetDestruction(const FFormKey& Reference, float& OutDamage, int32& OutStage) const
{
	OutDamage = 0.f;
	OutStage = 0;
	if (!State) return;
	if (const float* D = State->DestructionDamage.Find(Reference)) OutDamage = *D;
	if (const int32* S = State->DestructionStages.Find(Reference)) OutStage = *S;
}

void UCEScriptSubsystem::SetDestruction(const FFormKey& Reference, float Damage, int32 Stage, bool bDestroyed)
{
	if (!State) return;
	if (Damage <= 0.f && Stage <= 0)
	{
		State->DestructionDamage.Remove(Reference);
		State->DestructionStages.Remove(Reference);
	}
	else
	{
		State->DestructionDamage.Add(Reference, Damage);
		State->DestructionStages.Add(Reference, Stage);
	}
	if (bDestroyed) State->Destroyed.Add(Reference); else State->Destroyed.Remove(Reference);
}

TArray<TPair<FFormKey, int32>> UCEScriptSubsystem::GetDestructionStages() const
{
	TArray<TPair<FFormKey, int32>> Out;
	if (State) for (const TPair<FFormKey, int32>& S : State->DestructionStages) Out.Add(S);
	return Out;
}

void UCEScriptSubsystem::NotifyDestructionStageChanged(const FFormKey& Reference, int32 OldStage, int32 NewStage)
{
	NotifyPclEvent(EPclEvent::Destruction, Reference, FFormKey(), FFormKey(), OldStage, NewStage);
	if (!VM || Reference.IsNull()) return;
	SendRefEvent(Reference, TEXT("OnDestructionStageChanged"), { SV::MakeInt(OldStage), SV::MakeInt(NewStage) });
}

bool UCEScriptSubsystem::IsScriptEssential(const FFormKey& Reference, const FFormKey& Base) const
{
	if (!State) return false;
	if (State->Essential.Contains(Reference) || (!Base.IsNull() && State->Essential.Contains(Base))) return true;
	// Quest aliases flagged Essential (0x40) keep what fills them alive while the quest runs (Violate's player alias).
	return (const_cast<UCEScriptSubsystem*>(this)->AliasFlagsOf(Reference) & 0x40) != 0;
}

void UCEScriptSubsystem::SetScriptEssential(const FFormKey& Reference, bool bEssential)
{
	if (!State) return;
	if (bEssential) State->Essential.Add(Reference);
	else State->Essential.Remove(Reference);
}

bool UCEScriptSubsystem::IsScriptProtected(const FFormKey& Reference, const FFormKey& Base) const
{
	if (!State) return false;
	if (State->Protected.Contains(Reference) || (!Base.IsNull() && State->Protected.Contains(Base))) return true;
	return (const_cast<UCEScriptSubsystem*>(this)->AliasFlagsOf(Reference) & 0x400) != 0;
}

void UCEScriptSubsystem::NotifyEnterBleedout(const FFormKey& Actor)
{
	NotifyPclEvent(EPclEvent::LifeState, Actor, FFormKey(), FFormKey(), 0, 8);
	if (!VM || Actor.IsNull()) return;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s enters bleedout"), *Actor.ToString());
	SendRefEvent(Actor, TEXT("OnEnterBleedout"));
}

void UCEScriptSubsystem::RegisterExtraNatives()
{
	FScriptVM& V = *VM;
	const FName Actor(TEXT("Actor")), Ref(TEXT("ObjectReference")), Game(TEXT("Game")), Debug(TEXT("Debug")), UI(TEXT("UI")),
		Llfp(TEXT("LL_FourPlay")), Lighthouse(TEXT("Lighthouse"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Ask = [this](const FFormKey& Who, FName Query) { return ActorQuery && ActorQuery(Who, Query, FFormKey()); };
	auto Where = [this](const FFormKey& Reference) { FPlacement P; LocateReference(Reference, P); return P; };
	// The actor base the reference was made from (created references keep theirs; the player's is 0x7).
	auto BaseOf = [this](const FFormKey& Reference) -> FFormKey
	{
		if (const FFormKey* Created = State->Created.Find(Reference)) return *Created;
		if (IsPlayerReference(Reference)) return FFormKey(FName(TEXT("Fallout4.esm")), 0x7);
		return ReferenceBase(Reference);
	};

	// ---------------------------------------------------------------- bleedout
	V.RegisterNative(Actor, TEXT("IsBleedingOut"), [Self, Ask](FNativeCall& C) { C.Result = SV::MakeBool(Ask(Self(C), TEXT("BleedingOut"))); });
	V.RegisterNative(Actor, TEXT("GetNoBleedoutRecovery"), [Self, Ask](FNativeCall& C) { C.Result = SV::MakeBool(Ask(Self(C), TEXT("NoBleedoutRecovery"))); });
	V.RegisterNative(Actor, TEXT("SetNoBleedoutRecovery"), [this, Self, Bool](FNativeCall& C)
	{
		if (ActorCommand) ActorCommand(Self(C), Bool(C, 0, true) ? FName(TEXT("NoBleedoutRecovery")) : FName(TEXT("BleedoutRecovery")), FFormKey());
	});

	// ---------------------------------------------------------------- actor questions
	// Everyone it's in combat with: its target and those fighting it (a player's enemies; defeat mods' aggressors).
	V.RegisterNative(Actor, TEXT("GetAllCombatTargets"), [this, Self](FNativeCall& C)
	{
		TArray<SV> Items;
		if (CombatTargetsOf) for (const FFormKey& Target : CombatTargetsOf(Self(C))) Items.Add(FormValue(Target, TEXT("Actor")));
		C.Result = ArrayOf(TEXT("Actor"), MoveTemp(Items));
	});
	// A child: its race's DATA flag 0x4.
	V.RegisterNative(Actor, TEXT("IsChild"), [this, Self, BaseOf](FNativeCall& C)
	{
		FRecordData Npc, Race;
		uint32 Flags = 0;
		C.Result = SV::MakeBool(ReadRecord(BaseOf(Self(C)), Npc) && ReadRecord(Npc.GetFormKey(Tag("RNAM")), Race) && Race.Read(Tag("DATA"), 32, Flags) && (Flags & 0x4));
	});
	V.RegisterNative(Ref, TEXT("GetVoiceType"), [this, Self, BaseOf](FNativeCall& C)
	{
		FRecordData R;
		C.Result = ReadRecord(BaseOf(Self(C)), R) ? FormValue(R.GetFormKey(Tag("VTCK")), TEXT("VoiceType")) : SV();
	});
	V.RegisterNative(Ref, TEXT("IsInDialogueWithPlayer"), [Self, Ask](FNativeCall& C) { C.Result = SV::MakeBool(Ask(Self(C), TEXT("Talking"))); });
	// Nothing here flies or sleeps in a bed's sleep state.
	V.RegisterNative(Actor, TEXT("IsFlying"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Actor, TEXT("GetSleepState"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	// Destruction (the game's destruction system does it: DamageReference). SetActorCause names whom it blames.
	V.RegisterNative(Ref, TEXT("SetActorCause"), [this, Self](FNativeCall& C) { ActorCauses.Add(Self(C), ArgForm(C, 0)); });
	V.RegisterNative(Ref, TEXT("GetActorCause"), [this, Self](FNativeCall& C) { const FFormKey* A = ActorCauses.Find(Self(C)); C.Result = FormValue(A ? *A : FFormKey(), TEXT("Actor")); });
	V.RegisterNative(Ref, TEXT("DamageObject"), [this, Self, Float](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const FFormKey* Cause = ActorCauses.Find(Me);
		if (DamageReference) DamageReference(Me, Float(C, 0, 0.f), Cause ? *Cause : FFormKey());
	});
	V.RegisterNative(Ref, TEXT("GetCurrentDestructionStage"), [this, Self](FNativeCall& C) { float D; int32 S; GetDestruction(Self(C), D, S); C.Result = SV::MakeInt(S); });
	V.RegisterNative(Ref, TEXT("ClearDestruction"), [this, Self](FNativeCall& C) { if (ClearReferenceDestruction) ClearReferenceDestruction(Self(C)); else SetDestruction(Self(C), 0.f, 0, false); });

	// ---------------------------------------------------------------- references
	// GetHeadingAngle(akOther): how far akOther is turned from where this faces, degrees clockwise (-180..180).
	V.RegisterNative(Ref, TEXT("GetHeadingAngle"), [this, Self, Where](FNativeCall& C)
	{
		const FPlacement Me = Where(Self(C)), Other = Where(ArgForm(C, 0));
		const FVector2f To(Other.Position.X - Me.Position.X, Other.Position.Y - Me.Position.Y);
		const float Bearing = FMath::RadiansToDegrees(FMath::Atan2(To.X, To.Y)); // clockwise from north (+Y), as the game's angles
		C.Result = SV::MakeFloat(Wrap180(Bearing - FMath::RadiansToDegrees(Me.Rotation.Z)));
	});
	// HasKeywordInFormlist(list): any keyword of the list.
	V.RegisterNative(Ref, TEXT("HasKeywordInFormlist"), [this, Self](FNativeCall& C)
	{
		bool bHas = false;
		if (ReferenceKeywordCheck)
		{
			for (const FFormKey& K : GetListContents(ArgForm(C, 0))) if (ReferenceKeywordCheck(Self(C), K)) { bHas = true; break; }
		}
		C.Result = SV::MakeBool(bHas);
	});
	// ResetKeyword(kw): back to what its records say (scripts' AddKeyword / RemoveKeyword undone).
	V.RegisterNative(Ref, TEXT("ResetKeyword"), [this, Self](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (TSet<FFormKey>* Added = State->KeywordsAdded.Find(Self(C))) Added->Remove(K);
		if (TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Self(C))) Removed->Remove(K);
	});
	// TranslateTo(x, y, z, ax, ay, az, speed, rotation speed): glides there, then OnTranslationComplete.
	V.RegisterNative(Ref, TEXT("TranslateTo"), [this, Self, Where, Float](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		FPlacement P = Where(Me);
		P.Position = FVector3f(Float(C, 0, 0.f), Float(C, 1, 0.f), Float(C, 2, 0.f));
		P.Rotation = FVector3f(FMath::DegreesToRadians(Float(C, 3, 0.f)), FMath::DegreesToRadians(Float(C, 4, 0.f)), FMath::DegreesToRadians(Float(C, 5, 0.f)));
		StartTranslation(Me, P, Float(C, 6, 0.f), Float(C, 7, 0.f));
	});
	// SplineTranslateTo(x, y, z, ax, ay, az, tangent, speed, rotation speed): as TranslateTo (a straight glide).
	V.RegisterNative(Ref, TEXT("SplineTranslateTo"), [this, Self, Where, Float](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		FPlacement P = Where(Me);
		P.Position = FVector3f(Float(C, 0, 0.f), Float(C, 1, 0.f), Float(C, 2, 0.f));
		P.Rotation = FVector3f(FMath::DegreesToRadians(Float(C, 3, 0.f)), FMath::DegreesToRadians(Float(C, 4, 0.f)), FMath::DegreesToRadians(Float(C, 5, 0.f)));
		StartTranslation(Me, P, Float(C, 7, 0.f), Float(C, 8, 0.f));
	});
	V.RegisterNative(Ref, TEXT("StopTranslation"), [this, Self](FNativeCall& C) { StopTranslation(Self(C)); });
	// GetSafePosition(): where it stands (a placed actor always stands somewhere walkable here).
	V.RegisterNative(Ref, TEXT("GetSafePosition"), [Self, Where](FNativeCall& C)
	{
		const FPlacement P = Where(Self(C));
		C.Result = ArrayOf(TEXT("Float"), { SV::MakeFloat(P.Position.X), SV::MakeFloat(P.Position.Y), SV::MakeFloat(P.Position.Z) });
	});

	// ---------------------------------------------------------------- Game / Debug
	// 0 first person, 8 third person (the game's camera states).
	V.RegisterNative(Game, TEXT("UsingGamepad"), [this](FNativeCall& C) { C.Result = SV::MakeBool(UsingGamepad && UsingGamepad()); });
	V.RegisterNative(Game, TEXT("GetCameraState"), [this](FNativeCall& C) { C.Result = SV::MakeInt(IsFirstPerson && IsFirstPerson() ? 0 : 8); });
	V.RegisterNative(Game, TEXT("GetXPForLevel"), [this, Int](FNativeCall& C) { C.Result = SV::MakeInt(XPForLevel ? XPForLevel(Int(C, 0, 1)) : 0); });
	V.RegisterNative(Game, TEXT("RequestAutoSave"), [this](FNativeCall&) { if (RequestAutoSave) RequestAutoSave(); });
	V.RegisterNative(Debug, TEXT("TraceConditional"), [this, Str, Bool](FNativeCall& C)
	{
		if (Bool(C, 1, false)) UE_LOG(LogCEWorld, Log, TEXT("Papyrus: %s"), *Str(C, 0));
	});

	// ---------------------------------------------------------------- F4SE UI
	V.RegisterNative(UI, TEXT("IsMenuOpen"), [this, Str](FNativeCall& C) { C.Result = SV::MakeBool(OpenMenus.Contains(Str(C, 0).ToLower())); });
	V.RegisterNative(UI, TEXT("OpenMenu"), [this, Str](FNativeCall& C) { C.Result = SV::MakeBool(OpenMenu && OpenMenu(Str(C, 0))); });
	// F4SE custom menus: a mod's own Flash movie as a menu (RegisterCustomMenu(name, path, root, MenuData)), shown by the
	// game module's ActionScript player when opened.
	V.RegisterNative(UI, TEXT("RegisterCustomMenu"), [this, Str](FNativeCall& C)
	{
		FCustomMenu M;
		M.Name = Str(C, 0);
		M.Path = Str(C, 1);
		M.Root = Str(C, 2);
		if (C.Args.IsValidIndex(3) && C.Args[3].Type == SV::EType::Struct && C.Args[3].Struct && C.Args[3].Struct->Def)
		{
			const CEScript::FScriptStruct& D = *C.Args[3].Struct;
			auto Member = [&D](const TCHAR* Name, int32 Default)
			{
				for (const TPair<FName, int32>& P : D.Def->MemberIndex)
				{
					if (P.Key.ToString().Equals(Name, ESearchCase::IgnoreCase) && D.Members.IsValidIndex(P.Value)) return D.Members[P.Value].AsInt();
				}
				return Default;
			};
			M.MenuFlags = Member(TEXT("menuFlags"), 0);
			M.MovieFlags = Member(TEXT("movieFlags"), 0);
			M.ExtendedFlags = Member(TEXT("extendedFlags"), 0);
			M.Depth = Member(TEXT("depth"), 6);
		}
		if (M.Name.IsEmpty() || M.Path.IsEmpty()) { C.Result = SV::MakeBool(false); return; }
		const bool bNew = !CustomMenus.Contains(M.Name.ToLower());
		if (bNew) UE_LOG(LogCEWorld, Log, TEXT("Scripts: custom menu %s registered (%s, flags 0x%x, depth %d)"), *M.Name, *M.Path, M.MenuFlags, M.Depth);
		CustomMenus.Add(M.Name.ToLower(), M);
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(UI, TEXT("Invoke"), [this, Str](FNativeCall& C)
	{
		TArray<SV> Args;
		if (C.Args.IsValidIndex(2) && C.Args[2].Type == SV::EType::Array && C.Args[2].Array) Args = C.Args[2].Array->Items;
		const TOptional<SV> R = InvokeMenu ? InvokeMenu(Str(C, 0), Str(C, 1), Args) : TOptional<SV>();
		if (R) C.Result = *R;
	});
	// UI.Load(menu, sourceVar, assetPath, receiver, callback): the movie loaded into sourceVar, then
	// receiver.callback(success, menu, sourceVar, destVar, assetPath).
	V.RegisterNative(UI, TEXT("Load"), [this, Str](FNativeCall& C)
	{
		const FString Menu = Str(C, 0), Source = Str(C, 1), Asset = Str(C, 2), Callback = Str(C, 4);
		const TWeakPtr<FScriptInstance> Receiver = C.Args.IsValidIndex(3) && C.Args[3].Type == SV::EType::Object ? C.Args[3].Object : nullptr;
		TWeakObjectPtr<UCEScriptSubsystem> WeakThis(this);
		const bool bStarted = LoadIntoMenu && LoadIntoMenu(Menu, Source, Asset, [WeakThis, Receiver, Callback, Menu, Source, Asset](bool bOk, const FString& Dest)
		{
			UCEScriptSubsystem* Self = WeakThis.Get();
			const TSharedPtr<FScriptInstance> To = Receiver.Pin();
			if (!Self || !Self->VM || !To || Callback.IsEmpty()) return;
			Self->VM->Call(To, FName(*Callback), { SV::MakeBool(bOk), SV::MakeString(Menu), SV::MakeString(Source), SV::MakeString(Dest), SV::MakeString(Asset) });
		});
		if (!bStarted) UE_LOG(LogCEWorld, Log, TEXT("Scripts: UI.Load %s into %s.%s: no such menu or target"), *Asset, *Menu, *Source);
		C.Result = SV::MakeBool(bStarted);
	});
	V.RegisterNative(UI, TEXT("IsMenuRegistered"), [this, Str](FNativeCall& C)
	{
		// The game's own menus and custom ones registered.
		static const TSet<FString> Known = { TEXT("hudmenu"), TEXT("pipboymenu"), TEXT("pausemenu"), TEXT("console"), TEXT("loadingmenu"),
			TEXT("messageboxmenu"), TEXT("dialoguemenu"), TEXT("containermenu"), TEXT("bartermenu"), TEXT("examinemenu"), TEXT("workshopmenu"),
			TEXT("looksmenu"), TEXT("specialmenu"), TEXT("levelupmenu"), TEXT("terminalmenu"), TEXT("lockpickingmenu"), TEXT("favoritesmenu"),
			TEXT("cursormenu"), TEXT("fadermenu"), TEXT("vatsmenu"), TEXT("scopemenu"), TEXT("sleepwaitmenu"), TEXT("mainmenu"), TEXT("bookmenu") };
		C.Result = SV::MakeBool(Known.Contains(Str(C, 0).ToLower()) || CustomMenus.Contains(Str(C, 0).ToLower()));
	});
	V.RegisterNative(UI, TEXT("CloseMenu"), [this, Str](FNativeCall& C) { C.Result = SV::MakeBool(CloseMenu && CloseMenu(Str(C, 0))); });

	// ---------------------------------------------------------------- LL_FourPlay
	// Face expressions (Mfg): per morph id (CEWorld::MfgMorphName) an intensity 0-100, on the actor's face parts.
	auto FaceOf = [this](const FFormKey& Who)
	{
		TArray<uint8> Values;
		if (const FCEFaceExpression* Face = FindFaceExpression(Who)) Values = Face->Values;
		Values.SetNumZeroed(CEWorld::NumMfgMorphs);
		return Values;
	};
	auto Items = [](const FNativeCall& C, int32 i) -> TArray<SV>
	{
		return C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Array && C.Args[i].Array ? C.Args[i].Array->Items : TArray<SV>();
	};
	auto Intensity = [](float V) { return uint8(FMath::Clamp(FMath::RoundToInt(V), 0, 100)); };
	// MfgMorph(actor, morphID, intensity)
	V.RegisterNative(Llfp, TEXT("MfgMorph"), [this, FaceOf, Int, Intensity](FNativeCall& C)
	{
		const FFormKey Who = ArgForm(C, 0);
		const int32 Id = Int(C, 1, -1);
		if (Who.IsNull() || Id < 0 || Id >= CEWorld::NumMfgMorphs) { C.Result = SV::MakeBool(false); return; }
		TArray<uint8> Values = FaceOf(Who);
		Values[Id] = Intensity(float(Int(C, 2, 0)));
		SetFaceExpression(Who, MoveTemp(Values));
		C.Result = SV::MakeBool(true);
	});
	// MfgApplyMorphSet(actor, morphIDs[], values[]): those morphs set, the rest as they are.
	V.RegisterNative(Llfp, TEXT("MfgApplyMorphSet"), [this, FaceOf, Items, Intensity](FNativeCall& C)
	{
		const FFormKey Who = ArgForm(C, 0);
		const TArray<SV> Ids = Items(C, 1), Amounts = Items(C, 2);
		if (Who.IsNull()) { C.Result = SV::MakeBool(false); return; }
		TArray<uint8> Values = FaceOf(Who);
		for (int32 i = 0; i < Ids.Num() && i < Amounts.Num(); ++i)
		{
			const int32 Id = Ids[i].AsInt();
			if (Id >= 0 && Id < CEWorld::NumMfgMorphs) Values[Id] = Intensity(Amounts[i].AsFloat());
		}
		SetFaceExpression(Who, MoveTemp(Values));
		C.Result = SV::MakeBool(true);
	});
	// MfgResetMorphs(actor): a neutral face.
	V.RegisterNative(Llfp, TEXT("MfgResetMorphs"), [this](FNativeCall& C)
	{
		const FFormKey Who = ArgForm(C, 0);
		SetFaceExpression(Who, TArray<uint8>());
		C.Result = SV::MakeBool(!Who.IsNull());
	});
	// MfgSaveMorphs(actor) -> Float[]: every morph's intensity, for MfgRestoreMorphs.
	V.RegisterNative(Llfp, TEXT("MfgSaveMorphs"), [this, FaceOf](FNativeCall& C)
	{
		TArray<SV> Out;
		for (const uint8 Value : FaceOf(ArgForm(C, 0))) Out.Add(SV::MakeFloat(float(Value)));
		C.Result = ArrayOf(TEXT("Float"), MoveTemp(Out));
	});
	V.RegisterNative(Llfp, TEXT("MfgRestoreMorphs"), [this, Items, Intensity](FNativeCall& C)
	{
		const FFormKey Who = ArgForm(C, 0);
		TArray<uint8> Values;
		for (const SV& Value : Items(C, 1)) Values.Add(Intensity(Value.AsFloat()));
		SetFaceExpression(Who, MoveTemp(Values));
		C.Result = SV::MakeBool(!Who.IsNull());
	});
	// MfgCopyMorphs(from, to)
	V.RegisterNative(Llfp, TEXT("MfgCopyMorphs"), [this, FaceOf](FNativeCall& C)
	{
		const FFormKey To = ArgForm(C, 1);
		SetFaceExpression(To, FaceOf(ArgForm(C, 0)));
		C.Result = SV::MakeBool(!To.IsNull());
	});
	// SetAllowBlinking(allowed): faces here don't blink on their own, so there's nothing to stop.
	V.RegisterNative(Llfp, TEXT("SetAllowBlinking"), [](FNativeCall& C) {});
	// GetINIBool/Int/Float/String("bKey:Section"): the game's own ini settings (Fallout4.ini and the rest, as loaded).
	auto IniValue = [this](const FString& Setting) -> FString
	{
		FString Key, Section;
		if (!Setting.Split(TEXT(":"), &Key, &Section)) return FString();
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString* Value = Data ? Data->FindGameIni((Section + TEXT(".") + Key).ToLower()) : nullptr;
		return Value ? Value->TrimStartAndEnd() : FString();
	};
	// (LL_FourPlay's and the game's own Utility ones alike.)
	for (const FName IniClass : { FName(Llfp), FName(TEXT("Utility")) })
	{
		V.RegisterNative(IniClass, TEXT("GetINIBool"), [IniValue, Str](FNativeCall& C)
		{
			const FString Value = IniValue(Str(C, 0));
			C.Result = SV::MakeBool(Value.Equals(TEXT("true"), ESearchCase::IgnoreCase) || FCString::Atoi(*Value) != 0);
		});
		V.RegisterNative(IniClass, TEXT("GetINIInt"), [IniValue, Str](FNativeCall& C) { C.Result = SV::MakeInt(FCString::Atoi(*IniValue(Str(C, 0)))); });
		V.RegisterNative(IniClass, TEXT("GetINIFloat"), [IniValue, Str](FNativeCall& C) { C.Result = SV::MakeFloat(FCString::Atof(*IniValue(Str(C, 0)))); });
		V.RegisterNative(IniClass, TEXT("GetINIString"), [IniValue, Str](FNativeCall& C) { C.Result = SV::MakeString(IniValue(Str(C, 0))); });
	}
	// Utility.SetINIFloat/Int/Bool/String("fKey:Section", value): the setting for the rest of the session, read by what
	// this engine takes from the game's ini files (Camera Tweaks' third-person camera: fOverShoulderPosX:Camera, ...).
	for (const TCHAR* Name : { TEXT("SetINIFloat"), TEXT("SetINIInt"), TEXT("SetINIBool"), TEXT("SetINIString") })
	{
		const TCHAR Kind = Name[6];
		V.RegisterNative(TEXT("Utility"), Name, [this, Str, Kind](FNativeCall& C)
		{
			FString Key, Section;
			const TSharedPtr<const FCEGameData> Data = GameData();
			if (!Data || !C.Args.IsValidIndex(1) || !Str(C, 0).Split(TEXT(":"), &Key, &Section)) return;
			const SV& Value = C.Args[1];
			const FString Text = Kind == 'F' ? FString::SanitizeFloat(Value.AsFloat()) : Kind == 'S' ? Value.AsString()
				: Kind == 'B' ? FString(Value.AsBool() ? TEXT("1") : TEXT("0")) : FString::FromInt(Value.AsInt());
			Data->SetGameIni((Section + TEXT(".") + Key).ToLower(), Text);
			UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: ini %s:%s = %s"), *Key, *Section, *Text);
		});
	}
	// ResizeVarArrayInternal(array, size, fill): the same array resized in place (new entries the fill), returned.
	V.RegisterNative(Llfp, TEXT("ResizeVarArrayInternal"), [Int](FNativeCall& C)
	{
		if (!C.Args.IsValidIndex(0) || C.Args[0].Type != EType::Array || !C.Args[0].Array) { C.Result = SV(); return; }
		const TSharedPtr<CEScript::FScriptArray> Array = C.Args[0].Array;
		const int32 Size = FMath::Clamp(Int(C, 1, Array->Items.Num()), 0, 65536);
		const SV Fill = C.Args.IsValidIndex(2) ? C.Args[2] : SV();
		while (Array->Items.Num() < Size) Array->Items.Add(Fill);
		Array->Items.SetNum(Size);
		C.Result = C.Args[0];
	});
	// SetFlyCam(on) / GetFlyCam / SetFlyCamSpeedMult: the console's free flying camera (tfc). The only caller in sight
	// (AAF's manager) turns it off before a scene; there's no flying camera here, so it's a remembered flag.
	V.RegisterNative(Llfp, TEXT("SetFlyCam"), [this, Bool](FNativeCall& C)
	{
		const bool bOn = Bool(C, 0, false);
		if (bOn) UE_LOG(LogCEWorld, Log, TEXT("Scripts: SetFlyCam(true) asked for, but there's no flying camera (ignored)"));
		State->bFlyCam = bOn;
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Llfp, TEXT("GetFlyCam"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State->bFlyCam); });
	V.RegisterNative(Llfp, TEXT("SetFlyCamSpeedMult"), [this, Float](FNativeCall& C)
	{
		const float Old = State->FlyCamSpeed;
		State->FlyCamSpeed = Float(C, 0, Old);
		C.Result = SV::MakeFloat(Old);
	});
	// The skin it wears under its clothes: the actor base's WNAM, else its race's.
	V.RegisterNative(Llfp, TEXT("GetActorBaseSkinForm"), [this, BaseOf](FNativeCall& C)
	{
		FRecordData Npc, Race;
		FFormKey Skin;
		if (ReadRecord(BaseOf(ArgForm(C, 0)), Npc))
		{
			Skin = Npc.GetFormKey(Tag("WNAM"));
			if (Skin.IsNull() && ReadRecord(Npc.GetFormKey(Tag("RNAM")), Race)) Skin = Race.GetFormKey(Tag("WNAM"));
		}
		C.Result = FormValue(Skin, TEXT("Form"));
	});
	// ResetActorEssential(actor): its essential flag back to its record's (scripts' SetEssential undone).
	V.RegisterNative(Llfp, TEXT("ResetActorEssential"), [this, BaseOf](FNativeCall& C)
	{
		const FFormKey Who = ArgForm(C, 0);
		State->Essential.Remove(Who);
		State->Essential.Remove(BaseOf(Who));
		C.Result = SV::MakeBool(!Who.IsNull());
	});
	// The plugin that first defined the form (its id's owner, not the last override).
	V.RegisterNative(Llfp, TEXT("OriginalPluginName"), [this](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		C.Result = SV::MakeString(Form.IsNull() ? FString() : Form.Plugin.ToString());
	});
	V.RegisterNative(Llfp, TEXT("PrintConsole"), [Str](FNativeCall& C)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Console: %s"), *Str(C, 0));
		C.Result = SV::MakeBool(true);
	});
	// StringSplit(text, delimiter): its parts, empty ones kept.
	V.RegisterNative(Llfp, TEXT("StringSplit"), [Str](FNativeCall& C)
	{
		TArray<FString> Parts;
		const FString Delim = Str(C, 1);
		if (Delim.IsEmpty()) Parts.Add(Str(C, 0)); else Str(C, 0).ParseIntoArray(Parts, *Delim, false);
		TArray<SV> Items;
		for (FString& P : Parts) Items.Add(SV::MakeString(MoveTemp(P)));
		C.Result = ArrayOf(TEXT("String"), MoveTemp(Items));
	});

	// Keywords on a form itself (an armour, a race): every reference of it has them too (HasKeyword).
	V.RegisterNative(Llfp, TEXT("AddKeywordToForm"), [this](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0), K = ArgForm(C, 1);
		if (Form.IsNull() || K.IsNull()) { C.Result = SV::MakeBool(false); return; }
		if (TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Form)) Removed->Remove(K);
		State->KeywordsAdded.FindOrAdd(Form).Add(K);
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Llfp, TEXT("DelKeywordFromForm"), [this](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0), K = ArgForm(C, 1);
		if (Form.IsNull() || K.IsNull()) { C.Result = SV::MakeBool(false); return; }
		if (TSet<FFormKey>* Added = State->KeywordsAdded.Find(Form)) Added->Remove(K);
		State->KeywordsRemoved.FindOrAdd(Form).Add(K);
		C.Result = SV::MakeBool(true);
	});
	// StringFind(text, toFind, start): its index, -1 if absent. StringSubstring(text, start, length; 0 = to the end).
	V.RegisterNative(Llfp, TEXT("StringFind"), [Str, Int](FNativeCall& C)
	{
		C.Result = SV::MakeInt(Str(C, 0).Find(Str(C, 1), ESearchCase::CaseSensitive, ESearchDir::FromStart, FMath::Max(0, Int(C, 2, 0))));
	});
	V.RegisterNative(Llfp, TEXT("StringSubstring"), [Str, Int](FNativeCall& C)
	{
		const FString Text = Str(C, 0);
		const int32 Start = FMath::Clamp(Int(C, 1, 0), 0, Text.Len()), Len = Int(C, 2, 0);
		C.Result = SV::MakeString(Len <= 0 ? Text.Mid(Start) : Text.Mid(Start, Len));
	});
	// What the player's crosshair is on (the game module traces their view): a character, for now.
	V.RegisterNative(Llfp, TEXT("LastCrossHairActor"), [this](FNativeCall& C)
	{
		const FFormKey Ref = CrosshairReference ? CrosshairReference() : FFormKey();
		C.Result = Ref.IsNull() || !(IsPlayerReference(Ref) || FormType(Ref) == Tag("ACHR") || State->Created.Contains(Ref)) ? SV() : FormValue(Ref, TEXT("Actor"));
	});
	V.RegisterNative(Llfp, TEXT("LastCrossHairRef"), [this](FNativeCall& C)
	{
		const FFormKey Ref = CrosshairReference ? CrosshairReference() : FFormKey();
		C.Result = Ref.IsNull() ? SV() : FormValue(Ref, TEXT("ObjectReference"));
	});

	// ---------------------------------------------------------------- Lighthouse actor queries
	// Actors within aiMaxDistance (game units) of akRef, akRef itself left out.
	auto ActorsNear = [this, Where](const FFormKey& Center, float Radius, bool bIncludeDead)
	{
		TArray<SV> Items;
		if (!FindActorsNear || Center.IsNull()) return Items;
		for (const FFormKey& A : FindActorsNear(Where(Center).Position, Radius, bIncludeDead)) if (A != Center) Items.Add(FormValue(A, TEXT("Actor")));
		return Items;
	};
	V.RegisterNative(Lighthouse, TEXT("GetActorsInRange"), [this, ActorsNear, Int, Bool](FNativeCall& C)
	{
		C.Result = ArrayOf(TEXT("Actor"), ActorsNear(ArgForm(C, 0), float(Int(C, 1, 0)), Bool(C, 2, false)));
	});
	V.RegisterNative(Lighthouse, TEXT("GetActorsHostileToActor"), [this, ActorsNear, Int, Bool](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<SV> Hostile;
		for (SV& A : ActorsNear(Me, float(Int(C, 1, 0)), false))
		{
			const FFormKey Other = FormOf(A.Object);
			if (!Bool(C, 2, false) && IsPlayerReference(Other)) continue;
			if (ActorQuery && ActorQuery(Other, TEXT("Hostile"), Me)) Hostile.Add(MoveTemp(A));
		}
		C.Result = ArrayOf(TEXT("Actor"), MoveTemp(Hostile));
	});
	V.RegisterNative(Lighthouse, TEXT("AreHostileActorsInRange"), [this, ActorsNear, Int](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		bool bAny = false;
		for (const SV& A : ActorsNear(Me, float(Int(C, 1, 0)), false))
		{
			if (ActorQuery && ActorQuery(FormOf(A.Object), TEXT("Hostile"), Me)) { bAny = true; break; }
		}
		C.Result = SV::MakeBool(bAny);
	});
	V.RegisterNative(Lighthouse, TEXT("GetActorsTargetingActor"), [this, ActorsNear](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		TArray<SV> Out;
		for (SV& A : ActorsNear(Me, 20000.f, false))
		{
			FFormKey Target;
			if (CombatStateOf && CombatStateOf(FormOf(A.Object), &Target) && Target == Me) Out.Add(MoveTemp(A));
		}
		C.Result = ArrayOf(TEXT("Actor"), MoveTemp(Out));
	});
	V.RegisterNative(Lighthouse, TEXT("IsStaggered"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Lighthouse, TEXT("IsJumping"), [this, Ask](FNativeCall& C) { C.Result = SV::MakeBool(Ask(ArgForm(C, 0), TEXT("Jumping"))); });
	V.RegisterNative(Lighthouse, TEXT("GetFormEditorID"), [this](FNativeCall& C)
	{
		FRecordData R;
		C.Result = SV::MakeString(ReadRecord(ArgForm(C, 0), R) ? R.GetString(Tag("EDID")) : FString());
	});
	V.RegisterNative(Lighthouse, TEXT("IncludesSubstring"), [Str, Bool](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Str(C, 0).Contains(Str(C, 1), Bool(C, 2, false) ? ESearchCase::CaseSensitive : ESearchCase::IgnoreCase));
	});
	V.RegisterNative(Lighthouse, TEXT("IncludesPrefix"), [Str, Bool](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Str(C, 0).StartsWith(Str(C, 1), Bool(C, 2, false) ? ESearchCase::CaseSensitive : ESearchCase::IgnoreCase));
	});
	V.RegisterNative(Lighthouse, TEXT("ToLower"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).ToLower()); });
	V.RegisterNative(Lighthouse, TEXT("StringToInt"), [Str](FNativeCall& C) { C.Result = SV::MakeInt(FCString::Atoi(*Str(C, 0))); });
	V.RegisterNative(Lighthouse, TEXT("RemoveActorFromArray"), [this](FNativeCall& C)
	{
		const FFormKey Drop = ArgForm(C, 1);
		TArray<SV> Items;
		if (C.Args.Num() && C.Args[0].Type == EType::Array && C.Args[0].Array)
		{
			for (const SV& A : C.Args[0].Array->Items) if (FormOf(A.Object) != Drop) Items.Add(A);
		}
		C.Result = ArrayOf(TEXT("Actor"), MoveTemp(Items));
	});
}
