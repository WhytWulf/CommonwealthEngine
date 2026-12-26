// SPDX-License-Identifier: MIT
// Papyrus Common Library's events (System:Events): RegisterForX(receiver, filters...), UnregisterForX(receiver),
// IsRegisteredForX(receiver), and SendUserEvent. From the library's published declarations (its .pex files: the
// functions, the System:Events#XArgs structs, System:ScriptReceivers#ScriptReceiver); the DLL is never used.
// - A receiver is a script object and a function on it, or a global function of a script (ObjectName, no Object). Its
//   function gets the event's XArgs struct; user events give the name and the Var[] sent.
// - Filters come in pairs, included then excluded, one pair per field of the event in the order the Register function
//   lists them. An included list holds when empty or when one entry matches; an excluded one when none does. Form
//   entries match a reference, its base, a keyword it has, a faction it is in, a race, a form list holding it, or a
//   form type number; numbers and texts match their equals (texts without case).
// - Registrations are kept in the save (PluginValues "PCL.Events"); receivers on objects without a form last for the
//   session only.
// - Sent from the engine's own moments (CEScriptSubsystem's Notify*/On* functions). Lock picking, terminal hacking,
//   grabbing, limb crippling, tutorials, the HUD colour, power armour lights and deleted saves are registered and kept
//   but never happen here.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEScript/ScriptVM.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	/** Event -> its Register function's filter pairs (field kinds: o form, i number, s text) and its XArgs struct. */
	struct FPclEventKind { const TCHAR* Name; const TCHAR* Fields; };
	const FPclEventKind EventKinds[] = {
		{ TEXT("ActorDeath"), TEXT("oo") }, { TEXT("ActorValueChange"), TEXT("oo") }, { TEXT("AnimationGraphEvent"), TEXT("oss") },
		{ TEXT("ButtonUpDown"), TEXT("iis") }, { TEXT("CellAttachDetach"), TEXT("o") }, { TEXT("CellEnterExit"), TEXT("o") }, { TEXT("CellLoad"), TEXT("o") },
		{ TEXT("CombatStateChange"), TEXT("ooi") }, { TEXT("ContainerChange"), TEXT("ooo") }, { TEXT("CrosshairRefChange"), TEXT("o") },
		{ TEXT("DeleteGame"), TEXT("") }, { TEXT("DestructionStageChange"), TEXT("oii") }, { TEXT("FurnitureEnterExit"), TEXT("oo") },
		{ TEXT("HUDColorUpdate"), TEXT("") }, { TEXT("ItemEquipUnequip"), TEXT("oo") }, { TEXT("LifeStateChange"), TEXT("oii") },
		{ TEXT("LimbCripple"), TEXT("oo") }, { TEXT("LocationEnterExit"), TEXT("ooo") }, { TEXT("LocationLoad"), TEXT("o") }, { TEXT("LockPick"), TEXT("o") },
		{ TEXT("MagicEffectApply"), TEXT("ooo") }, { TEXT("MenuModeEnterExit"), TEXT("s") }, { TEXT("MenuOpenClose"), TEXT("s") },
		{ TEXT("ObjectActivate"), TEXT("oo") }, { TEXT("ObjectGrabRelease"), TEXT("o") }, { TEXT("ObjectHit"), TEXT("oooos") },
		{ TEXT("ObjectLoadUnload"), TEXT("o") }, { TEXT("ObjectOpenClose"), TEXT("oo") }, { TEXT("PerkPointIncrease"), TEXT("") },
		{ TEXT("PipBoyLightChange"), TEXT("") }, { TEXT("PostLoadGame"), TEXT("") }, { TEXT("PostSaveGame"), TEXT("") },
		{ TEXT("PowerArmorLightChange"), TEXT("") }, { TEXT("PreSaveGame"), TEXT("") }, { TEXT("TerminalHack"), TEXT("o") },
		{ TEXT("TriggerEnterLeave"), TEXT("oo") }, { TEXT("TutorialTrigger"), TEXT("s") }, { TEXT("UserEvent"), TEXT("") },
	};
	const FPclEventKind* FindKind(const FString& Name)
	{
		for (const FPclEventKind& K : EventKinds) if (Name.Equals(K.Name, ESearchCase::IgnoreCase)) return &K;
		return nullptr;
	}

	/** Filter entries kept as text: "o:<form key>", "i:<n>", "f:<x>", "b:0/1", "s:<text>". */
	FString EntryText(const SV& X, TFunctionRef<FFormKey(const TSharedPtr<FScriptInstance>&)> FormOf)
	{
		switch (X.Type)
		{
		case EType::Object: { const FFormKey K = FormOf(X.Object); return K.IsNull() ? FString() : TEXT("o:") + K.ToString(); }
		case EType::Int: return FString::Printf(TEXT("i:%d"), X.Int);
		case EType::Float: return TEXT("f:") + FString::SanitizeFloat(X.Float);
		case EType::Bool: return X.Bool ? TEXT("b:1") : TEXT("b:0");
		case EType::String: return TEXT("s:") + X.String;
		default: return FString();
		}
	}
}

/** One registration. */
struct FPclRegistration
{
	FString Event;
	FFormKey ObjectForm;              // the receiver's form (none: a global function, or an object without a form)
	TWeakPtr<FScriptInstance> Object; // a receiver object without a form (this session)
	FString ObjectName;               // its script's name
	FString Function;
	FString UserEvent;
	TArray<TArray<FString>> Filters;  // pairs: included, excluded
	int32 IncludedFlags = 0, ExcludedFlags = 0;
};

struct FPclEventTable
{
	TArray<FPclRegistration> Registrations;
	/** The PluginValues text these came from (a load replaces it). */
	FString Source;
	bool bParsed = false;
	TArray<FPclRegistration> SessionOnly;
};

FPclEventTable& UCEScriptSubsystem::PclEvents()
{
	if (!PclEventTable) PclEventTable = MakeShared<FPclEventTable>();
	FPclEventTable& T = *PclEventTable;
	const FString* Text = State ? State->PluginValues.Find(TEXT("PCL.Events")) : nullptr;
	const FString Now = Text ? *Text : FString();
	if (T.bParsed && Now == T.Source) return T;
	T.bParsed = true;
	T.Source = Now;
	T.Registrations.Reset();
	TArray<TSharedPtr<FJsonValue>> Items;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Now);
	if (!Now.IsEmpty() && FJsonSerializer::Deserialize(Reader, Items))
	{
		for (const TSharedPtr<FJsonValue>& I : Items)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!I->TryGetObject(O)) continue;
			FPclRegistration R;
			R.Event = (*O)->GetStringField(TEXT("e"));
			R.ObjectForm = CEData::ParseFormKey((*O)->GetStringField(TEXT("o")));
			R.ObjectName = (*O)->GetStringField(TEXT("n"));
			R.Function = (*O)->GetStringField(TEXT("f"));
			R.UserEvent = (*O)->GetStringField(TEXT("u"));
			R.IncludedFlags = int32((*O)->GetNumberField(TEXT("fi")));
			R.ExcludedFlags = int32((*O)->GetNumberField(TEXT("fe")));
			const TArray<TSharedPtr<FJsonValue>>* Lists = nullptr;
			if ((*O)->TryGetArrayField(TEXT("l"), Lists))
			{
				for (const TSharedPtr<FJsonValue>& L : *Lists)
				{
					TArray<FString>& Out = R.Filters.AddDefaulted_GetRef();
					const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
					if (L->TryGetArray(Entries)) for (const TSharedPtr<FJsonValue>& E : *Entries) Out.Add(E->AsString());
				}
			}
			T.Registrations.Add(MoveTemp(R));
		}
	}
	return T;
}

void UCEScriptSubsystem::SavePclEvents()
{
	if (!State) return;
	FPclEventTable& T = PclEvents();
	TArray<TSharedPtr<FJsonValue>> Items;
	for (const FPclRegistration& R : T.Registrations)
	{
		TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("e"), R.Event);
		O->SetStringField(TEXT("o"), R.ObjectForm.IsNull() ? FString() : R.ObjectForm.ToString());
		O->SetStringField(TEXT("n"), R.ObjectName);
		O->SetStringField(TEXT("f"), R.Function);
		O->SetStringField(TEXT("u"), R.UserEvent);
		O->SetNumberField(TEXT("fi"), R.IncludedFlags);
		O->SetNumberField(TEXT("fe"), R.ExcludedFlags);
		TArray<TSharedPtr<FJsonValue>> Lists;
		for (const TArray<FString>& L : R.Filters)
		{
			TArray<TSharedPtr<FJsonValue>> Entries;
			for (const FString& E : L) Entries.Add(MakeShared<FJsonValueString>(E));
			Lists.Add(MakeShared<FJsonValueArray>(Entries));
		}
		O->SetArrayField(TEXT("l"), Lists);
		Items.Add(MakeShared<FJsonValueObject>(O));
	}
	FString Text;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
	FJsonSerializer::Serialize(Items, Writer);
	if (Items.IsEmpty()) State->PluginValues.Remove(TEXT("PCL.Events"));
	else State->PluginValues.Add(TEXT("PCL.Events"), Text);
	T.Source = Items.IsEmpty() ? FString() : Text;
}

bool UCEScriptSubsystem::PclEntryMatches(const FString& Entry, const FPclEventField& Field) const
{
	if (Entry.Len() < 2) return false;
	const TCHAR Kind = Entry[0];
	const FString Value = Entry.RightChop(2);
	switch (Field.Kind)
	{
	case 'i': return (Kind == 'i' || Kind == 'f' || Kind == 'b') && FCString::Atoi(*Value) == Field.Int;
	case 's': return Kind == 's' && Value.Equals(Field.Text, ESearchCase::IgnoreCase);
	default: break;
	}
	if (Field.Form.IsNull() && Field.Base.IsNull()) return false;
	if (Kind == 'i')
	{
		const FFormKey Typed = Field.Base.IsNull() ? Field.Form : Field.Base;
		const FString Sig = [&] { const uint32 T = FormType(Typed); FString S; for (int32 i = 0; i < 4; ++i) S.AppendChar(TCHAR((T >> (8 * i)) & 0xFF)); return S; }();
		return CEScriptDetail::PclFormTypeName(FCString::Atoi(*Value)).Equals(Sig, ESearchCase::IgnoreCase);
	}
	if (Kind != 'o') return false;
	const FFormKey F = CEData::ParseFormKey(Value);
	if (F.IsNull()) return false;
	if (F == Field.Form || F == Field.Base) return true;
	const uint32 Type = FormType(F);
	if (Field.Form.IsNull()) return Type == Tag("FLST") && GetListContents(F).Contains(Field.Base);
	if (Type == Tag("KYWD")) return ReferenceHasKeyword(Field.Form, F);
	if (Type == Tag("FACT")) return const_cast<UCEScriptSubsystem*>(this)->GetFactionRank(Field.Form, F) >= 0;
	if (Type == Tag("FLST")) { const TArray<FFormKey> In = GetListContents(F); return In.Contains(Field.Form) || In.Contains(Field.Base); }
	if (Type == Tag("RACE")) { FRecordData R; return ReadRecord(Field.Base, R) && R.GetFormKey(Tag("RNAM")) == F; }
	return false;
}

bool UCEScriptSubsystem::HasPclListeners(const TCHAR* Event)
{
	if (!State || !State->PluginValues.Contains(TEXT("PCL.Events"))) { if (!PclEventTable || PclEventTable->SessionOnly.IsEmpty()) return false; }
	const FPclEventTable& T = PclEvents();
	auto Is = [Event](const FPclRegistration& R) { return R.Event.Equals(Event, ESearchCase::IgnoreCase); };
	return T.Registrations.ContainsByPredicate(Is) || T.SessionOnly.ContainsByPredicate(Is);
}

void UCEScriptSubsystem::SendPclEvent(const TCHAR* Event, TConstArrayView<FPclEventField> Fields, TFunctionRef<void(FScriptValue& Args)> Fill, int32 Flags)
{
	if (!HasPclListeners(Event) || !EnsureVM()) return;
	FPclEventTable& T = PclEvents();
	TArray<FPclRegistration> Due;
	for (const TArray<FPclRegistration>* List : { &T.Registrations, &T.SessionOnly })
	{
		for (const FPclRegistration& R : *List)
		{
			if (!R.Event.Equals(Event, ESearchCase::IgnoreCase)) continue;
			bool bHolds = true;
			for (int32 i = 0; i < Fields.Num() && bHolds; ++i)
			{
				const TArray<FString>* In = R.Filters.IsValidIndex(2 * i) ? &R.Filters[2 * i] : nullptr;
				const TArray<FString>* Out = R.Filters.IsValidIndex(2 * i + 1) ? &R.Filters[2 * i + 1] : nullptr;
				if (In && In->Num() && !In->ContainsByPredicate([&](const FString& E) { return PclEntryMatches(E, Fields[i]); })) bHolds = false;
				if (Out && Out->ContainsByPredicate([&](const FString& E) { return PclEntryMatches(E, Fields[i]); })) bHolds = false;
			}
			if (bHolds && R.IncludedFlags && (Flags & R.IncludedFlags) == 0) bHolds = false;
			if (bHolds && (Flags & R.ExcludedFlags) != 0) bHolds = false;
			if (bHolds) Due.Add(R);
		}
	}
	if (Due.IsEmpty()) return;
	SV Args = VM->NewStruct(FName(FString::Printf(TEXT("System:Events#%sArgs"), Event)));
	if (!Args.IsNone()) Fill(Args);
	for (const FPclRegistration& R : Due) CallPclReceiver(R, { Args });
}

void UCEScriptSubsystem::CallPclReceiver(const FPclRegistration& R, TArray<FScriptValue> Args)
{
	const FName Function(*R.Function);
	if (const TSharedPtr<FScriptInstance> Object = R.Object.Pin())
	{
		VM->Call(Object, Function, MoveTemp(Args));
		return;
	}
	if (!R.ObjectForm.IsNull())
	{
		for (const TSharedPtr<FScriptInstance>& I : GetObject(R.ObjectForm)->Scripts)
		{
			if (I && I->Class && (R.ObjectName.IsEmpty() || I->Class->IsA(FName(*R.ObjectName))) && I->Class->FindFunction(Function, I->State))
			{
				VM->Call(I, Function, MoveTemp(Args));
				return;
			}
		}
		return;
	}
	if (!R.ObjectName.IsEmpty()) CallGlobalFunction(R.ObjectName, R.Function, MoveTemp(Args));
}

void UCEScriptSubsystem::RegisterPclEventNatives()
{
	FScriptVM& V = *VM;
	const FName Events(TEXT("System:Events"));
	// The receiver: {Object, ObjectName, FunctionName}.
	auto Receiver = [this](const FNativeCall& C, FPclRegistration& Out)
	{
		const SV R = C.Args.Num() ? C.Args[0] : SV();
		const SV* Object = FScriptVM::StructMember(R, TEXT("Object"));
		const SV* Name = FScriptVM::StructMember(R, TEXT("ObjectName"));
		const SV* Function = FScriptVM::StructMember(R, TEXT("FunctionName"));
		if (!Function || Function->AsString().IsEmpty()) return false;
		Out.Function = Function->AsString();
		Out.ObjectName = Name ? Name->AsString() : FString();
		if (Object && Object->Type == EType::Object && Object->Object)
		{
			Out.ObjectForm = FormOf(Object->Object);
			if (Out.ObjectForm.IsNull()) Out.Object = Object->Object;
			if (Out.ObjectName.IsEmpty() && Object->Object->Class) Out.ObjectName = Object->Object->Class->Name.ToString();
		}
		return !Out.ObjectForm.IsNull() || Out.Object.IsValid() || !Out.ObjectName.IsEmpty();
	};
	auto Same = [](const FPclRegistration& A, const FPclRegistration& B)
	{
		return A.Event.Equals(B.Event, ESearchCase::IgnoreCase) && A.ObjectForm == B.ObjectForm && A.Object == B.Object
			&& A.ObjectName.Equals(B.ObjectName, ESearchCase::IgnoreCase) && A.Function.Equals(B.Function, ESearchCase::IgnoreCase)
			&& A.UserEvent.Equals(B.UserEvent, ESearchCase::IgnoreCase);
	};
	for (const FPclEventKind& K : EventKinds)
	{
		const FString Event = K.Name;
		const int32 Lists = 2 * FCString::Strlen(K.Fields);
		const bool bFlags = Event == TEXT("ObjectHit");
		if (Event == TEXT("UserEvent")) continue;
		V.RegisterNative(Events, FName(TEXT("RegisterFor") + Event), [this, Receiver, Same, Event, Lists, bFlags](FNativeCall& C)
		{
			FPclRegistration R;
			R.Event = Event;
			if (!Receiver(C, R)) { C.Result = SV::MakeBool(false); return; }
			for (int32 i = 0; i < Lists; ++i)
			{
				TArray<FString>& Out = R.Filters.AddDefaulted_GetRef();
				const int32 Arg = 1 + i;
				if (C.Args.IsValidIndex(Arg) && C.Args[Arg].Type == EType::Array && C.Args[Arg].Array)
				{
					for (const SV& E : C.Args[Arg].Array->Items) if (const FString T = EntryText(E, [this](const TSharedPtr<FScriptInstance>& O) { return FormOf(O); }); !T.IsEmpty()) Out.Add(T);
				}
			}
			if (bFlags)
			{
				R.IncludedFlags = C.Args.IsValidIndex(1 + Lists) ? C.Args[1 + Lists].AsInt() : 0;
				R.ExcludedFlags = C.Args.IsValidIndex(2 + Lists) ? C.Args[2 + Lists].AsInt() : 0;
			}
			FPclEventTable& T = PclEvents();
			TArray<FPclRegistration>& List = R.Object.IsValid() ? T.SessionOnly : T.Registrations;
			List.RemoveAll([&](const FPclRegistration& X) { return Same(X, R); });
			List.Add(MoveTemp(R));
			SavePclEvents();
			C.Result = SV::MakeBool(true);
		});
		V.RegisterNative(Events, FName(TEXT("UnregisterFor") + Event), [this, Receiver, Same, Event](FNativeCall& C)
		{
			FPclRegistration R;
			R.Event = Event;
			if (!Receiver(C, R)) { C.Result = SV::MakeBool(false); return; }
			FPclEventTable& T = PclEvents();
			const int32 Removed = T.Registrations.RemoveAll([&](const FPclRegistration& X) { return Same(X, R); }) + T.SessionOnly.RemoveAll([&](const FPclRegistration& X) { return Same(X, R); });
			SavePclEvents();
			C.Result = SV::MakeBool(Removed > 0);
		});
		V.RegisterNative(Events, FName(TEXT("IsRegisteredFor") + Event), [this, Receiver, Same, Event](FNativeCall& C)
		{
			FPclRegistration R;
			R.Event = Event;
			const FPclEventTable& T = PclEvents();
			C.Result = SV::MakeBool(Receiver(C, R) && (T.Registrations.ContainsByPredicate([&](const FPclRegistration& X) { return Same(X, R); }) || T.SessionOnly.ContainsByPredicate([&](const FPclRegistration& X) { return Same(X, R); })));
		});
	}
	// User events: by name; the receiver's function gets (name, Var[] sent).
	auto UserReg = [this, Receiver](const FNativeCall& C, FPclRegistration& R) { R.Event = TEXT("UserEvent"); R.UserEvent = C.Args.IsValidIndex(1) ? C.Args[1].AsString() : FString(); return Receiver(C, R) && !R.UserEvent.IsEmpty(); };
	V.RegisterNative(Events, TEXT("RegisterForUserEvent"), [this, UserReg, Same](FNativeCall& C)
	{
		FPclRegistration R;
		if (!UserReg(C, R)) { C.Result = SV::MakeBool(false); return; }
		FPclEventTable& T = PclEvents();
		TArray<FPclRegistration>& List = R.Object.IsValid() ? T.SessionOnly : T.Registrations;
		List.RemoveAll([&](const FPclRegistration& X) { return Same(X, R); });
		List.Add(MoveTemp(R));
		SavePclEvents();
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Events, TEXT("UnregisterForUserEvent"), [this, UserReg, Same](FNativeCall& C)
	{
		FPclRegistration R;
		if (!UserReg(C, R)) { C.Result = SV::MakeBool(false); return; }
		FPclEventTable& T = PclEvents();
		const int32 Removed = T.Registrations.RemoveAll([&](const FPclRegistration& X) { return Same(X, R); }) + T.SessionOnly.RemoveAll([&](const FPclRegistration& X) { return Same(X, R); });
		SavePclEvents();
		C.Result = SV::MakeBool(Removed > 0);
	});
	V.RegisterNative(Events, TEXT("IsRegisteredForUserEvent"), [this, UserReg, Same](FNativeCall& C)
	{
		FPclRegistration R;
		const FPclEventTable& T = PclEvents();
		C.Result = SV::MakeBool(UserReg(C, R) && (T.Registrations.ContainsByPredicate([&](const FPclRegistration& X) { return Same(X, R); }) || T.SessionOnly.ContainsByPredicate([&](const FPclRegistration& X) { return Same(X, R); })));
	});
	V.RegisterNative(Events, TEXT("SendUserEvent"), [this](FNativeCall& C)
	{
		const FString Name = C.Args.IsValidIndex(0) ? C.Args[0].AsString() : FString();
		const SV Sent = C.Args.IsValidIndex(1) ? C.Args[1] : SV();
		FPclEventTable& T = PclEvents();
		TArray<FPclRegistration> Due;
		for (const TArray<FPclRegistration>* List : { &T.Registrations, &T.SessionOnly })
		{
			for (const FPclRegistration& R : *List) if (R.Event == TEXT("UserEvent") && R.UserEvent.Equals(Name, ESearchCase::IgnoreCase)) Due.Add(R);
		}
		for (const FPclRegistration& R : Due) CallPclReceiver(R, { SV::MakeString(Name), Sent });
	});
}

// ---------------------------------------------------------------- What the engine tells it

FPclEventField UCEScriptSubsystem::PclRef(const FFormKey& Reference) const
{
	FPclEventField F;
	F.Form = Reference;
	F.Base = Reference.IsNull() ? FFormKey() : IsPlayerReference(Reference) ? FFormKey(TEXT("Fallout4.esm"), 0x7) : ReferenceBase(Reference);
	return F;
}

void UCEScriptSubsystem::PclSetRef(FScriptValue& Args, const TCHAR* BaseMember, const TCHAR* RefMember, const FFormKey& Reference, const TCHAR* RefType)
{
	if (Reference.IsNull()) return;
	const FPclEventField F = PclRef(Reference);
	if (SV* M = BaseMember ? FScriptVM::StructMember(Args, BaseMember) : nullptr) *M = F.Base.IsNull() ? SV() : FormValue(F.Base, TEXT("Form"));
	if (SV* M = RefMember ? FScriptVM::StructMember(Args, RefMember) : nullptr) *M = FormValue(Reference, RefType);
}

void UCEScriptSubsystem::PclSet(FScriptValue& Args, const TCHAR* Member, FScriptValue Value)
{
	if (SV* M = FScriptVM::StructMember(Args, Member)) *M = MoveTemp(Value);
}

void UCEScriptSubsystem::NotifyPclEvent(EPclEvent Event, const FFormKey& A, const FFormKey& B, const FFormKey& C, int32 I1, int32 I2, const FString& Text)
{
	switch (Event)
	{
	case EPclEvent::Activate:
		SendPclEvent(TEXT("ObjectActivate"), { PclRef(B), PclRef(A) }, [&](SV& S) { PclSetRef(S, TEXT("Source"), TEXT("SourceRef"), B); PclSetRef(S, TEXT("Target"), TEXT("TargetRef"), A); });
		break;
	case EPclEvent::OpenClose:
		SendPclEvent(TEXT("ObjectOpenClose"), { PclRef(B), PclRef(A) }, [&](SV& S) { PclSetRef(S, TEXT("Source"), TEXT("SourceRef"), B); PclSetRef(S, TEXT("Target"), TEXT("TargetRef"), A); PclSet(S, TEXT("IsOpened"), SV::MakeBool(I1 != 0)); });
		break;
	case EPclEvent::Death:
		SendPclEvent(TEXT("ActorDeath"), { PclRef(B), PclRef(A) }, [&](SV& S) { PclSetRef(S, TEXT("Source"), TEXT("SourceActor"), B, TEXT("Actor")); PclSetRef(S, TEXT("Target"), TEXT("TargetActor"), A, TEXT("Actor")); PclSet(S, TEXT("IsDead"), SV::MakeBool(true)); });
		break;
	case EPclEvent::LifeState:
	{
		FPclEventField Old, New;
		Old.Kind = New.Kind = 'i';
		Old.Int = I1;
		New.Int = I2;
		SendPclEvent(TEXT("LifeStateChange"), { PclRef(A), Old, New }, [&](SV& S) { PclSetRef(S, TEXT("Source"), TEXT("SourceActor"), A, TEXT("Actor")); PclSet(S, TEXT("OldState"), SV::MakeInt(I1)); PclSet(S, TEXT("NewState"), SV::MakeInt(I2)); });
		break;
	}
	case EPclEvent::Combat:
	{
		FPclEventField State2;
		State2.Kind = 'i';
		State2.Int = I1;
		SendPclEvent(TEXT("CombatStateChange"), { PclRef(A), PclRef(B), State2 }, [&](SV& S) { PclSetRef(S, TEXT("Source"), TEXT("SourceActor"), A, TEXT("Actor")); PclSetRef(S, TEXT("Target"), TEXT("TargetActor"), B, TEXT("Actor")); PclSet(S, TEXT("SetState"), SV::MakeInt(I1)); });
		break;
	}
	case EPclEvent::Hit:
	{
		// Source the aggressor, Target the one hit, SourceObject the weapon; the projectile and material aren't known.
		FPclEventField Weapon, None, Material;
		Weapon.Base = C;
		Material.Kind = 's';
		SendPclEvent(TEXT("ObjectHit"), { PclRef(B), PclRef(A), Weapon, None, Material }, [&](SV& S)
		{
			PclSetRef(S, TEXT("Source"), TEXT("SourceRef"), B);
			PclSetRef(S, TEXT("Target"), TEXT("TargetRef"), A);
			if (!C.IsNull()) PclSet(S, TEXT("SourceObject"), FormValue(C, TEXT("Form")));
			PclSet(S, TEXT("HitData"), VM->NewStruct(TEXT("System:Events#ObjectHitData")));
		});
		break;
	}
	case EPclEvent::Furniture:
		SendPclEvent(TEXT("FurnitureEnterExit"), { PclRef(A), PclRef(B) }, [&](SV& S) { PclSetRef(S, TEXT("Source"), TEXT("SourceActor"), A, TEXT("Actor")); PclSetRef(S, TEXT("Target"), TEXT("TargetRef"), B); PclSet(S, TEXT("IsEntered"), SV::MakeBool(I1 != 0)); });
		break;
	case EPclEvent::Equip:
	{
		FPclEventField Item;
		Item.Base = B;
		Item.Form = C;
		SendPclEvent(TEXT("ItemEquipUnequip"), { PclRef(A), Item }, [&](SV& S)
		{
			PclSetRef(S, TEXT("Source"), TEXT("SourceActor"), A, TEXT("Actor"));
			if (!B.IsNull()) PclSet(S, TEXT("Target"), FormValue(B, TEXT("Form")));
			if (!C.IsNull()) PclSet(S, TEXT("TargetRef"), FormValue(C, TEXT("ObjectReference")));
			PclSet(S, TEXT("IsEquipped"), SV::MakeBool(I1 != 0));
		});
		break;
	}
	case EPclEvent::ContainerChange:
	{
		// A the container the item left, B the one it went to, C the item (base); I1 the count.
		FPclEventField Item;
		Item.Base = C;
		SendPclEvent(TEXT("ContainerChange"), { PclRef(A), PclRef(B), Item }, [&](SV& S)
		{
			PclSetRef(S, TEXT("Source"), TEXT("SourceRef"), A);
			PclSetRef(S, TEXT("Target"), TEXT("TargetRef"), B);
			if (!C.IsNull()) PclSet(S, TEXT("Item"), FormValue(C, TEXT("Form")));
			PclSet(S, TEXT("ItemCount"), SV::MakeInt(I1));
		});
		break;
	}
	case EPclEvent::Destruction:
	{
		FPclEventField Old, New;
		Old.Kind = New.Kind = 'i';
		Old.Int = I1;
		New.Int = I2;
		SendPclEvent(TEXT("DestructionStageChange"), { PclRef(A), Old, New }, [&](SV& S) { PclSetRef(S, TEXT("Object"), TEXT("ObjectRef"), A); PclSet(S, TEXT("OldStage"), SV::MakeInt(I1)); PclSet(S, TEXT("NewStage"), SV::MakeInt(I2)); });
		break;
	}
	case EPclEvent::LoadUnload:
		SendPclEvent(TEXT("ObjectLoadUnload"), { PclRef(A) }, [&](SV& S) { PclSetRef(S, TEXT("Object"), TEXT("ObjectRef"), A); PclSet(S, TEXT("IsLoaded"), SV::MakeBool(I1 != 0)); });
		break;
	case EPclEvent::Trigger:
		SendPclEvent(TEXT("TriggerEnterLeave"), { PclRef(B), PclRef(A) }, [&](SV& S) { PclSetRef(S, TEXT("Source"), TEXT("SourceRef"), B); PclSetRef(S, TEXT("Target"), TEXT("TargetRef"), A); PclSet(S, TEXT("IsEntered"), SV::MakeBool(I1 != 0)); });
		break;
	case EPclEvent::CellAttach:
	{
		FPclEventField Cell;
		Cell.Form = Cell.Base = A;
		SendPclEvent(TEXT("CellAttachDetach"), { Cell }, [&](SV& S) { PclSet(S, TEXT("Object"), FormValue(A, TEXT("Cell"))); PclSet(S, TEXT("IsAttached"), SV::MakeBool(I1 != 0)); PclSet(S, TEXT("IsPreProcess"), SV::MakeBool(false)); });
		if (I1) SendPclEvent(TEXT("CellLoad"), { Cell }, [&](SV& S) { PclSet(S, TEXT("Object"), FormValue(A, TEXT("Cell"))); });
		break;
	}
	case EPclEvent::CellEnterExit:
	{
		FPclEventField Cell;
		Cell.Form = Cell.Base = A;
		SendPclEvent(TEXT("CellEnterExit"), { Cell }, [&](SV& S) { PclSet(S, TEXT("Object"), FormValue(A, TEXT("Cell"))); PclSet(S, TEXT("IsEntered"), SV::MakeBool(I1 != 0)); PclSetRef(S, nullptr, TEXT("SourceActor"), B, TEXT("Actor")); });
		break;
	}
	case EPclEvent::Location:
	{
		FPclEventField Old, New;
		Old.Form = Old.Base = B;
		New.Form = New.Base = C;
		SendPclEvent(TEXT("LocationEnterExit"), { PclRef(A), Old, New }, [&](SV& S)
		{
			PclSetRef(S, TEXT("Source"), TEXT("SourceActor"), A, TEXT("Actor"));
			if (!B.IsNull()) PclSet(S, TEXT("OldLocation"), FormValue(B, TEXT("Location")));
			if (!C.IsNull()) PclSet(S, TEXT("NewLocation"), FormValue(C, TEXT("Location")));
		});
		if (!C.IsNull())
		{
			SendPclEvent(TEXT("LocationLoad"), { New }, [&](SV& S) { PclSet(S, TEXT("Object"), FormValue(C, TEXT("Location"))); });
		}
		break;
	}
	case EPclEvent::MagicEffect:
	{
		FPclEventField Effect;
		Effect.Form = Effect.Base = C;
		SendPclEvent(TEXT("MagicEffectApply"), { PclRef(B), PclRef(A), Effect }, [&](SV& S)
		{
			PclSetRef(S, TEXT("Source"), TEXT("SourceRef"), B);
			PclSetRef(S, TEXT("Target"), TEXT("TargetRef"), A);
			PclSet(S, TEXT("Effect"), FormValue(C, TEXT("MagicEffect")));
		});
		break;
	}
	case EPclEvent::Menu:
	{
		FPclEventField Menu;
		Menu.Kind = 's';
		Menu.Text = Text;
		SendPclEvent(TEXT("MenuOpenClose"), { Menu }, [&](SV& S) { PclSet(S, TEXT("MenuName"), SV::MakeString(Text)); PclSet(S, TEXT("IsOpened"), SV::MakeBool(I1 != 0)); });
		// Menu mode: entered with the first menu open, left with the last one closed.
		const int32 WasOpen = PclOpenMenus.Num();
		if (I1) PclOpenMenus.Add(Text.ToLower()); else PclOpenMenus.Remove(Text.ToLower());
		if ((WasOpen == 0 && PclOpenMenus.Num() > 0) || (WasOpen > 0 && PclOpenMenus.Num() == 0))
		{
			SendPclEvent(TEXT("MenuModeEnterExit"), { Menu }, [&](SV& S) { PclSet(S, TEXT("MenuName"), SV::MakeString(Text)); PclSet(S, TEXT("IsEntered"), SV::MakeBool(I1 != 0)); });
		}
		break;
	}
	case EPclEvent::Animation:
	{
		// "event.payload" (the graph's own notation for payloads) is split.
		FString Name = Text, Payload;
		Text.Split(TEXT("."), &Name, &Payload);
		FPclEventField E, P;
		E.Kind = P.Kind = 's';
		E.Text = Name;
		P.Text = Payload;
		SendPclEvent(TEXT("AnimationGraphEvent"), { PclRef(A), E, P }, [&](SV& S) { PclSetRef(S, TEXT("Object"), TEXT("ObjectRef"), A); PclSet(S, TEXT("EventName"), SV::MakeString(Name)); PclSet(S, TEXT("Payload"), SV::MakeString(Payload)); });
		break;
	}
	case EPclEvent::Button:
	{
		// I1 the key code (DirectX scan code, device 0 keyboard), I2 down (1) or up; held seconds measured here.
		const double Now = FPlatformTime::Seconds();
		double Held = 0.0;
		if (I2) PclKeyDownAt.Add(I1, Now);
		else if (const double* Down = PclKeyDownAt.Find(I1)) { Held = Now - *Down; PclKeyDownAt.Remove(I1); }
		FPclEventField Device, Code, Control;
		Device.Kind = Code.Kind = 'i';
		Control.Kind = 's';
		Code.Int = I1;
		Control.Text = Text;
		SendPclEvent(TEXT("ButtonUpDown"), { Device, Code, Control }, [&](SV& S)
		{
			PclSet(S, TEXT("DeviceType"), SV::MakeInt(0));
			PclSet(S, TEXT("ButtonCode"), SV::MakeInt(I1));
			PclSet(S, TEXT("ControlName"), SV::MakeString(Text));
			PclSet(S, TEXT("AnalogValue"), SV::MakeFloat(I2 ? 1.f : 0.f));
			PclSet(S, TEXT("HeldSeconds"), SV::MakeFloat(float(Held)));
		});
		break;
	}
	case EPclEvent::Crosshair:
		SendPclEvent(TEXT("CrosshairRefChange"), { PclRef(A) }, [&](SV& S) { PclSetRef(S, TEXT("Object"), TEXT("ObjectRef"), A); PclSet(S, TEXT("IsTargeted"), SV::MakeBool(I1 != 0)); });
		break;
	case EPclEvent::PerkPoints:
		SendPclEvent(TEXT("PerkPointIncrease"), {}, [&](SV& S) { PclSet(S, TEXT("Amount"), SV::MakeInt(I1)); });
		break;
	case EPclEvent::PipBoyLight:
		SendPclEvent(TEXT("PipBoyLightChange"), {}, [&](SV& S) { PclSet(S, TEXT("IsOn"), SV::MakeBool(I1 != 0)); });
		break;
	case EPclEvent::PreSave:
		SendPclEvent(TEXT("PreSaveGame"), {}, [&](SV& S) { PclSet(S, TEXT("SaveName"), SV::MakeString(Text)); });
		break;
	case EPclEvent::PostSave:
		SendPclEvent(TEXT("PostSaveGame"), {}, [&](SV& S) { PclSet(S, TEXT("SaveName"), SV::MakeString(Text)); });
		break;
	case EPclEvent::PostLoad:
		SendPclEvent(TEXT("PostLoadGame"), {}, [&](SV& S) { PclSet(S, TEXT("IsSucceeded"), SV::MakeBool(I1 != 0)); });
		break;
	}
}

void UCEScriptSubsystem::TickPclEvents()
{
	// The player's cell (CellEnterExit), checked while someone listens.
	if (HasPclListeners(TEXT("CellEnterExit")))
	{
		const FFormKey Cell = CurrentCellOf(PlayerReference());
		if (Cell != PclLastCell)
		{
			if (!PclLastCell.IsNull()) NotifyPclEvent(EPclEvent::CellEnterExit, PclLastCell, PlayerReference(), FFormKey(), 0);
			if (!Cell.IsNull()) NotifyPclEvent(EPclEvent::CellEnterExit, Cell, PlayerReference(), FFormKey(), 1);
			PclLastCell = Cell;
		}
	}
	if (!HasPclListeners(TEXT("CrosshairRefChange")) || !CrosshairReference) return;
	const FFormKey Now = CrosshairReference();
	if (Now == PclLastCrosshair) return;
	const FFormKey Was = PclLastCrosshair;
	PclLastCrosshair = Now;
	if (!Was.IsNull()) NotifyPclEvent(EPclEvent::Crosshair, Was, FFormKey(), FFormKey(), 0);
	if (!Now.IsNull()) NotifyPclEvent(EPclEvent::Crosshair, Now, FFormKey(), FFormKey(), 1);
}

bool UCEScriptSubsystem::PclReceiverIs(const FScriptValue& Receiver, const FPclRegistration& R)
{
	const SV* Object = FScriptVM::StructMember(Receiver, TEXT("Object"));
	const SV* Name = FScriptVM::StructMember(Receiver, TEXT("ObjectName"));
	const SV* Function = FScriptVM::StructMember(Receiver, TEXT("FunctionName"));
	// (An empty function name: every function of that receiver.)
	if (Function && !Function->AsString().IsEmpty() && !R.Function.Equals(Function->AsString(), ESearchCase::IgnoreCase)) return false;
	if (Object && Object->Type == EType::Object && Object->Object)
	{
		const FFormKey Form = FormOf(Object->Object);
		return Form.IsNull() ? R.Object == Object->Object : R.ObjectForm == Form;
	}
	return R.ObjectForm.IsNull() && !R.Object.IsValid() && Name && R.ObjectName.Equals(Name->AsString(), ESearchCase::IgnoreCase);
}

bool UCEScriptSubsystem::PclAnyRegistration(TFunctionRef<bool(const FPclRegistration&)> Which, bool bRemove)
{
	FPclEventTable& T = PclEvents();
	if (!bRemove) return T.Registrations.ContainsByPredicate(Which) || T.SessionOnly.ContainsByPredicate(Which);
	const int32 Removed = T.Registrations.RemoveAll(Which) + T.SessionOnly.RemoveAll(Which);
	if (Removed) SavePclEvents();
	return Removed > 0;
}

FString UCEScriptSubsystem::PclRegistrationScript(const FPclRegistration& R)
{
	if (const TSharedPtr<FScriptInstance> O = R.Object.Pin(); O && O->Class) return O->Class->Name.ToString();
	return R.ObjectName;
}
