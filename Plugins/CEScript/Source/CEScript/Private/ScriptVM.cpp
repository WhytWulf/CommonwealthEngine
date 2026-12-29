// SPDX-License-Identifier: MIT
#include "CEScript/ScriptVM.h"
#include "CEScript/ScriptLog.h"
#include "ScriptVMInternal.h"
#include "Misc/ScopeExit.h"

namespace CEScript
{
	using EType = FScriptValue::EType;
	using FOperand = FScriptFunction::FOperand;

	static const FName NameInt(TEXT("Int"));
	static const FName NameFloat(TEXT("Float"));
	static const FName NameBool(TEXT("Bool"));
	static const FName NameString(TEXT("String"));
	static const FName NameVar(TEXT("Var"));
	static const FName NameNone(TEXT("None"));
	static const FName NameSelf(TEXT("self"));
	static const FName NameNoneVar(TEXT("::nonevar"));
	static const FName NameOnInit(TEXT("OnInit"));
	static const FName NameState(TEXT("::State"));
	static FString StateString(FName State) { return State.IsNone() ? FString() : State.ToString(); }

	static bool IsArrayType(FName Type, FName* OutElement = nullptr)
	{
		const FString S = Type.ToString();
		if (!S.EndsWith(TEXT("[]"))) return false;
		if (OutElement) *OutElement = FName(*S.LeftChop(2));
		return true;
	}

	// ---------------------------------------------------------------------------------------------- values

	bool FScriptValue::AsBool() const
	{
		switch (Type)
		{
		case EType::Int: return Int != 0;
		case EType::Float: return Float != 0.f;
		case EType::Bool: return Bool;
		case EType::String: return !String.IsEmpty();
		case EType::Object: return Object.IsValid();
		case EType::Array: return Array && Array->Items.Num() > 0;
		case EType::Struct: return Struct.IsValid();
		default: return false;
		}
	}

	int32 FScriptValue::AsInt() const
	{
		switch (Type)
		{
		case EType::Int: return Int;
		case EType::Float: return int32(Float); // truncates, as Papyrus does
		case EType::Bool: return Bool ? 1 : 0;
		case EType::String:
		{
			// Leading integer, hex with 0x; anything else is 0.
			const FString S = String.TrimStartAndEnd();
			if (S.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) return int32(FCString::Strtoui64(*S + 2, nullptr, 16));
			return FCString::Atoi(*S);
		}
		default: return 0;
		}
	}

	float FScriptValue::AsFloat() const
	{
		switch (Type)
		{
		case EType::Int: return float(Int);
		case EType::Float: return Float;
		case EType::Bool: return Bool ? 1.f : 0.f;
		case EType::String: return FCString::Atof(*String);
		default: return 0.f;
		}
	}

	FString FScriptValue::AsString() const
	{
		switch (Type)
		{
		case EType::Int: return FString::FromInt(Int);
		case EType::Float: return FString::Printf(TEXT("%f"), Float);
		case EType::Bool: return Bool ? TEXT("True") : TEXT("False");
		case EType::String: return String;
		case EType::Object:
		{
			const TSharedPtr<FScriptGameObject> Owner = Object->Owner.Pin();
			return FString::Printf(TEXT("[%s <%016llx>]"), *Object->Class->Name.ToString(), Owner ? Owner->HostId : 0ull);
		}
		case EType::Array:
		{
			FString S = TEXT("[");
			for (int32 i = 0; i < Array->Items.Num(); ++i) S += (i ? TEXT(", ") : TEXT("")) + Array->Items[i].AsString();
			return S + TEXT("]");
		}
		case EType::Struct:
		{
			FString S = TEXT("[") + Struct->Def->Name.ToString();
			for (const TPair<FName, int32>& M : Struct->Def->MemberIndex) S += TEXT(" ") + M.Key.ToString() + TEXT("=") + Struct->Members[M.Value].AsString();
			return S + TEXT("]");
		}
		default: return TEXT("None");
		}
	}

	// ---------------------------------------------------------------------------------------------- classes

	bool FScriptClass::IsA(FName ClassName) const
	{
		for (const FScriptClass* C = this; C; C = C->Parent)
		{
			if (C->Name == ClassName) return true;
		}
		return false;
	}

	const FScriptFunction* FScriptClass::FindFunction(FName Function, FName State) const
	{
		for (const FScriptClass* C = this; C; C = C->Parent)
		{
			if (!State.IsNone())
			{
				if (const TMap<FName, TUniquePtr<FScriptFunction>>* InState = C->Functions.Find(State))
				{
					if (const TUniquePtr<FScriptFunction>* F = InState->Find(Function)) return F->Get();
				}
			}
			if (const TMap<FName, TUniquePtr<FScriptFunction>>* Empty = C->Functions.Find(NAME_None))
			{
				if (const TUniquePtr<FScriptFunction>* F = Empty->Find(Function)) return F->Get();
			}
		}
		return nullptr;
	}

	/** A variable an operand names: the class's own, else a parent's (a child script's code reads its parents' auto
	 *  property variables directly, e.g. DefaultRefOnTriggerEnter reading DefaultRef's ::MyQuest_var). Indices are
	 *  absolute, so a parent's index is right for the child's instances too. */
	static const int32* FindVariable(const FScriptClass* Class, FName Name)
	{
		for (const FScriptClass* C = Class; C; C = C->Parent)
		{
			if (const int32* Var = C->VariableIndex.Find(Name)) return Var;
		}
		return nullptr;
	}

	const FScriptClass::FProperty* FScriptClass::FindProperty(FName Property) const
	{
		for (const FScriptClass* C = this; C; C = C->Parent)
		{
			if (const FProperty* P = C->Properties.Find(Property)) return P;
		}
		return nullptr;
	}

	// ---------------------------------------------------------------------------------------------- stacks

	FScriptVM::FScriptVM() = default;
	FScriptVM::~FScriptVM() = default;

	void FScriptVM::Log(const FString& Message)
	{
		if (OnLog) OnLog(Message);
		else UE_LOG(LogCEScript, Log, TEXT("%s"), *Message);
	}

	FString FScriptVM::Describe(const FScriptValue& Value) const { return Value.AsString(); }

	void FScriptVM::Error(const FStack& S, const FString& Message)
	{
		FString Where;
		for (int32 i = S.Frames.Num() - 1; i >= 0; --i)
		{
			const FFrame& Fr = S.Frames[i];
			const FPexFunction& P = *Fr.F->Pex;
			// (The empty state isn't printed, as "None" read like a None object.)
			const FString State = Fr.F->State.IsNone() ? FString() : Fr.F->State.ToString() + TEXT(".");
			Where += FString::Printf(TEXT("\n\t[%s].%s%s() - line %d"), *Fr.F->Class->Name.ToString(), *State, *P.Name.ToString(), Fr.Line());
		}
		if (S.Frames.Num())
		{
			const FFrame& In = S.Frames.Last();
			const FString Kind = FString::Printf(TEXT("%s.%s: %s"), *In.F->Class->Name.ToString(), *In.F->Pex->Name.ToString(), *Message);
			const FName Started = S.Frames[0].F->Class->Name;
			auto Note = [&Message, &Kind, Started](FClassIssues& Issues)
			{
				++Issues.Errors;
				if (Issues.Samples.Num() < 3 && !Issues.Samples.Contains(Message)) Issues.Samples.Add(Message);
				if (int32* N = Issues.Kinds.Find(Kind)) ++*N;
				else ++Issues.Kinds.FindOrAdd(Issues.Kinds.Num() < 64 ? Kind : FString(TEXT("(more)")));
				Issues.Classes.Add(Started);
			};
			if (const TSharedPtr<FScriptGameObject> Owner = S.Frames[0].Self ? S.Frames[0].Self->Owner.Pin() : nullptr) Note(IssuesByOwner.FindOrAdd(Owner->HostId));
			else Note(IssuesByClass.FindOrAdd(S.Frames[0].F->Class->Name));
		}
		// The same error at the same place (a script retrying in a loop) is logged a few times, then counted.
		FString Text = FString::Printf(TEXT("error: %s%s"), *Message, *Where);
		int32& Seen = ErrorCounts.FindOrAdd(GetTypeHash(Text));
		++Seen;
		if (Seen <= 3) Log(Text);
		else if (FMath::IsPowerOfTwo(Seen)) Log(FString::Printf(TEXT("(repeated %d times) %s"), Seen, *Text));
	}

	void FScriptVM::RegisterNative(FName Class, FName Function, FNativeFunction Native)
	{
		Natives.FindOrAdd(Class).Add(Function, MakeShared<FNativeFunction>(MoveTemp(Native)));
		++NativeGeneration;
	}

	TArray<FName> FScriptVM::UnimplementedNatives(FName ClassName)
	{
		TArray<FName> Unimplemented;
		const FScriptClass* Class = GetClass(ClassName);
		if (!Class) return Unimplemented;
		for (const TPair<FName, TMap<FName, TUniquePtr<FScriptFunction>>>& State : Class->Functions)
		{
			for (const TPair<FName, TUniquePtr<FScriptFunction>>& F : State.Value)
			{
				if (F.Value->IsNative() && !HasNative(Class->Name, F.Value->Pex->Name)) Unimplemented.AddUnique(F.Value->Pex->Name);
			}
		}
		Unimplemented.Sort(FNameLexicalLess());
		return Unimplemented;
	}

	bool FScriptVM::HasNative(FName Class, FName Function) const
	{
		const TMap<FName, TSharedPtr<FNativeFunction>>* ByClass = Natives.Find(Class);
		return ByClass && ByClass->Contains(Function);
	}

	TSharedPtr<FNativeFunction> FScriptVM::FindNative(FName Class, FName Function) const
	{
		const TMap<FName, TSharedPtr<FNativeFunction>>* ByClass = Natives.Find(Class);
		const TSharedPtr<FNativeFunction>* Found = ByClass ? ByClass->Find(Function) : nullptr;
		return Found ? *Found : nullptr;
	}

	TArray<FString> FScriptVM::ImplementedNativeNames() const
	{
		TArray<FString> Out;
		for (const TPair<FName, TMap<FName, TSharedPtr<FNativeFunction>>>& Class : Natives)
		{
			for (const TPair<FName, TSharedPtr<FNativeFunction>>& Function : Class.Value)
			{
				Out.Add((Class.Key.ToString() + TEXT(".") + Function.Key.ToString()).ToLower());
			}
		}
		Out.Sort();
		return Out;
	}

	int32 FScriptVM::NumNatives() const
	{
		int32 N = 0;
		for (const TPair<FName, TMap<FName, TSharedPtr<FNativeFunction>>>& C : Natives) N += C.Value.Num();
		return N;
	}

	const FScriptClass* FScriptVM::GetClass(FName Name)
	{
		return Name.IsNone() ? nullptr : LoadClass(Name, 0);
	}

	FScriptClass* FScriptVM::LoadClass(FName Name, int32 Depth)
	{
		if (TUniquePtr<FScriptClass>* Found = Classes.Find(Name)) return Found->Get();
		if (Missing.Contains(Name) || Depth > 32) return nullptr;
		TArray64<uint8> Data;
		TSharedPtr<FPexFile> File = MakeShared<FPexFile>();
		FString Why;
		if (!Loader || !Loader(Name, Data))
		{
			Missing.Add(Name);
			Log(FString::Printf(TEXT("error: script %s not found"), *Name.ToString()));
			return nullptr;
		}
		if (!ParsePex(TConstArrayView<uint8>(Data.GetData(), int32(Data.Num())), *File, Why) || File->Objects.IsEmpty())
		{
			Missing.Add(Name);
			Log(FString::Printf(TEXT("error: script %s unreadable: %s"), *Name.ToString(), *Why));
			return nullptr;
		}
		const FPexObject& Obj = File->Objects[0];
		FScriptClass* Parent = nullptr;
		if (!Obj.Parent.IsNone())
		{
			Parent = LoadClass(Obj.Parent, Depth + 1);
			if (!Parent)
			{
				Missing.Add(Name);
				Log(FString::Printf(TEXT("error: script %s: parent %s missing"), *Name.ToString(), *Obj.Parent.ToString()));
				return nullptr;
			}
		}
		TUniquePtr<FScriptClass> C = MakeUnique<FScriptClass>();
		C->Name = Name;
		C->Parent = Parent;
		C->File = File;
		C->Pex = &Obj;
		C->VariableBase = Parent ? Parent->VariableBase + Parent->NumVariables : 0;
		C->NumVariables = Obj.Variables.Num();
		for (int32 i = 0; i < Obj.Variables.Num(); ++i)
		{
			C->VariableIndex.Add(Obj.Variables[i].Name, C->VariableBase + i);
			C->VariableType.Add(Obj.Variables[i].Name, Obj.Variables[i].Type);
		}
		for (const FPexStruct& S : Obj.Structs)
		{
			TUniquePtr<FScriptStructDef> Def = MakeUnique<FScriptStructDef>();
			Def->Name = FName(*(Name.ToString() + TEXT("#") + S.Name.ToString()));
			Def->Owner = C.Get();
			Def->Pex = &S;
			for (int32 m = 0; m < S.Members.Num(); ++m) Def->MemberIndex.Add(S.Members[m].Name, m);
			C->Structs.Add(S.Name, MoveTemp(Def));
		}
		FScriptClass* Raw = C.Get();
		Classes.Add(Name, MoveTemp(C));
		for (const FPexProperty& P : Obj.Properties)
		{
			FScriptClass::FProperty& Prop = Raw->Properties.Add(P.Name);
			Prop.Pex = &P;
			if (P.Flags & FPexProperty::Auto)
			{
				if (const int32* Var = Raw->VariableIndex.Find(P.AutoVar)) Prop.AutoVariable = *Var;
			}
			if (P.Getter) { Prop.Getter = MakeUnique<FScriptFunction>(); Prop.Getter->Pex = P.Getter.GetPtrOrNull(); Prop.Getter->Class = Raw; Prepare(*Prop.Getter); }
			if (P.Setter) { Prop.Setter = MakeUnique<FScriptFunction>(); Prop.Setter->Pex = P.Setter.GetPtrOrNull(); Prop.Setter->Class = Raw; Prepare(*Prop.Setter); }
		}
		for (const FPexState& S : Obj.States)
		{
			TMap<FName, TUniquePtr<FScriptFunction>>& Map = Raw->Functions.FindOrAdd(S.Name);
			for (const FPexFunction& Fn : S.Functions)
			{
				TUniquePtr<FScriptFunction> F = MakeUnique<FScriptFunction>();
				F->Pex = &Fn;
				F->Class = Raw;
				F->State = S.Name;
				Prepare(*F);
				Map.Add(Fn.Name, MoveTemp(F));
			}
		}
		return Raw;
	}

	void FScriptVM::Prepare(FScriptFunction& F)
	{
		const FPexFunction& P = *F.Pex;
		const FPexFile& File = *F.Class->File;
		TMap<FName, int32> LocalIndex;
		for (const FPexTypedName& T : P.Params) { LocalIndex.Add(T.Name, F.LocalTypes.Num()); F.LocalTypes.Add(T.Type); }
		for (const FPexTypedName& T : P.Locals) { LocalIndex.Add(T.Name, F.LocalTypes.Num()); F.LocalTypes.Add(T.Type); }
		F.Operands.SetNum(P.Code.Num());
		for (int32 i = 0; i < P.Code.Num(); ++i)
		{
			const FPexInstruction& I = P.Code[i];
			TArray<FOperand>& Args = F.Operands[i];
			Args.SetNum(I.Args.Num());
			for (int32 a = 0; a < I.Args.Num(); ++a)
			{
				const FPexValue& V = I.Args[a];
				FOperand& O = Args[a];
				switch (V.Type)
				{
				case EPexValueType::Identifier:
				{
					const FName N = File.Name(V);
					O.Name = N;
					if (const int32* L = LocalIndex.Find(N)) { O.Kind = FOperand::EKind::Local; O.Index = *L; }
					else if (N == NameSelf) O.Kind = FOperand::EKind::Self;
					else if (N == NameNoneVar) O.Kind = FOperand::EKind::NoneVar;
					else if (N == NameState) O.Kind = FOperand::EKind::State; // the instance's current state (ScriptObject.GotoState)
					else if (const int32* Var = FindVariable(F.Class, N)) { O.Kind = FOperand::EKind::Variable; O.Index = *Var; }
					else O.Kind = FOperand::EKind::Name; // function, property, type or member name
					break;
				}
				case EPexValueType::String: O.Value = FScriptValue::MakeString(File.String(V)); break;
				case EPexValueType::Int: O.Value = FScriptValue::MakeInt(V.Int); break;
				case EPexValueType::Float: O.Value = FScriptValue::MakeFloat(V.Float); break;
				case EPexValueType::Bool: O.Value = FScriptValue::MakeBool(V.Bool); break;
				default: break;
				}
			}
		}
	}

	FScriptValue FScriptVM::Default(FName Type, const FPexValue& V, const FPexFile& File)
	{
		switch (V.Type)
		{
		case EPexValueType::Int: return Type == NameFloat ? FScriptValue::MakeFloat(float(V.Int)) : FScriptValue::MakeInt(V.Int);
		case EPexValueType::Float: return FScriptValue::MakeFloat(V.Float);
		case EPexValueType::Bool: return FScriptValue::MakeBool(V.Bool);
		case EPexValueType::String: return FScriptValue::MakeString(File.String(V));
		default: break;
		}
		if (Type == NameInt) return FScriptValue::MakeInt(0);
		if (Type == NameFloat) return FScriptValue::MakeFloat(0.f);
		if (Type == NameBool) return FScriptValue::MakeBool(false);
		if (Type == NameString) return FScriptValue::MakeString(FString());
		return FScriptValue();
	}

	// ---------------------------------------------------------------------------------------------- objects

	FName FScriptClass::InitialState() const
	{
		for (const FScriptClass* C = this; C; C = C->Parent)
		{
			if (C->Pex && !C->Pex->AutoState.IsNone()) return C->Pex->AutoState;
		}
		return NAME_None;
	}

	TSharedPtr<FScriptInstance> FScriptVM::NewInstance(const FScriptClass* Class, const TSharedRef<FScriptGameObject>& Owner)
	{
		TSharedPtr<FScriptInstance> I = MakeShared<FScriptInstance>();
		I->Class = Class;
		I->Owner = Owner;
		I->Variables.SetNum(Class->VariableBase + Class->NumVariables);
		I->State = Class->InitialState();
		Owner->Scripts.Add(I);
		return I;
	}

	TSharedPtr<FScriptInstance> FScriptVM::Attach(const TSharedRef<FScriptGameObject>& Object, FName ScriptName)
	{
		const FScriptClass* Class = GetClass(ScriptName);
		if (!Class) return nullptr;
		TSharedPtr<FScriptInstance> I = NewInstance(Class, Object);
		for (const FScriptClass* C = Class; C; C = C->Parent)
		{
			for (int32 v = 0; v < C->Pex->Variables.Num(); ++v)
			{
				const FPexVariable& Var = C->Pex->Variables[v];
				I->Variables[C->VariableBase + v] = Default(Var.Type, Var.Default, *C->File);
			}
		}
		if (const FScriptFunction* Init = Class->FindFunction(NameOnInit, I->State))
		{
			const uint64 Id = StartStack(I, *Init, {}, nullptr);
			I->InitStack = Id;
			if (InitCollector) InitCollector->Add(Id);
		}
		return I;
	}

	TSharedPtr<FScriptInstance> FScriptVM::InstanceAs(const TSharedRef<FScriptGameObject>& Object, FName Type)
	{
		for (const TSharedPtr<FScriptInstance>& I : Object->Scripts)
		{
			if (I->Class->IsA(Type)) return I;
		}
		// A bare instance of the object's native class, if that is the type asked for.
		const FScriptClass* Native = GetClass(Object->NativeClass);
		if (Native && Native->IsA(Type))
		{
			return NewInstance(Native, Object);
		}
		return nullptr;
	}

	TSharedPtr<FScriptInstance> FScriptVM::CastTo(const TSharedPtr<FScriptInstance>& From, FName Type)
	{
		if (!From) return nullptr;
		if (From->Class->IsA(Type)) return From;
		const TSharedPtr<FScriptGameObject> Owner = From->Owner.Pin();
		return Owner ? InstanceAs(Owner.ToSharedRef(), Type) : nullptr;
	}

	bool FScriptVM::SetPropertyInitial(const TSharedPtr<FScriptInstance>& Instance, FName Property, FScriptValue Value)
	{
		const FScriptClass::FProperty* P = Instance ? Instance->Class->FindProperty(Property) : nullptr;
		if (!P) return false;
		if (P->AutoVariable != INDEX_NONE)
		{
			Instance->Variables[P->AutoVariable] = MoveTemp(Value);
			return true;
		}
		if (P->Setter)
		{
			TArray<FScriptValue> Args{ MoveTemp(Value) };
			StartStack(Instance, *P->Setter, MoveTemp(Args), nullptr);
			return true;
		}
		return false;
	}

	int32 FScriptVM::SendEvent(const TSharedRef<FScriptGameObject>& Object, FName Event, TArray<FScriptValue> Args)
	{
		int32 Count = 0;
		const TArray<TSharedPtr<FScriptInstance>> Scripts = Object->Scripts;
		for (const TSharedPtr<FScriptInstance>& I : Scripts)
		{
			if (const FScriptFunction* F = I->Class->FindFunction(Event, I->State); F && !F->IsNative())
			{
				StartStack(I, *F, Args, nullptr);
				++Count;
			}
		}
		return Count + SendRemoteEvent(Object, Event, Args);
	}

	bool FScriptVM::DeliverRemote(const TSharedPtr<FScriptInstance>& Listener, const TSharedRef<FScriptGameObject>& Source, FName Event,
		const TArray<FScriptValue>& Args, const TSharedPtr<FScriptInstance>& SenderAs)
	{
		// A custom event is already named after the script that declares it (the compiler writes
		// SendCustomEvent("<script>_<event>")): its handler is ::remote_<script>_<event>.
		if (SenderAs)
		{
			const FName Direct(*FString::Printf(TEXT("::remote_%s"), *Event.ToString()));
			if (const FScriptFunction* F = Listener->Class->FindFunction(Direct, Listener->State))
			{
				TArray<FScriptValue> Full;
				Full.Add(FScriptValue::MakeObject(SenderAs));
				Full.Append(Args);
				StartStack(Listener, *F, MoveTemp(Full), nullptr);
				return true;
			}
		}
		// The handler is named after a class of the sender: try the sender's script classes, then its native chain.
		TArray<const FScriptClass*> Candidates;
		if (SenderAs) Candidates.Add(SenderAs->Class);
		for (const TSharedPtr<FScriptInstance>& I : Source->Scripts) Candidates.AddUnique(I->Class);
		if (const FScriptClass* Native = GetClass(Source->NativeClass)) Candidates.AddUnique(Native);
		for (const FScriptClass* Start : Candidates)
		{
			for (const FScriptClass* C = Start; C; C = C->Parent)
			{
				const FName Handler(*FString::Printf(TEXT("::remote_%s_%s"), *C->Name.ToString(), *Event.ToString()));
				if (const FScriptFunction* F = Listener->Class->FindFunction(Handler, Listener->State))
				{
					TArray<FScriptValue> Full;
					Full.Add(FScriptValue::MakeObject(CastTo(SenderAs ? SenderAs : InstanceAs(Source, C->Name), C->Name)));
					Full.Append(Args);
					StartStack(Listener, *F, MoveTemp(Full), nullptr);
					return true;
				}
			}
		}
		return false;
	}

	int32 FScriptVM::SendRemoteEvent(const TSharedRef<FScriptGameObject>& Object, FName Event, const TArray<FScriptValue>& Args)
	{
		int32 Count = 0;
		RemoteEvents.RemoveAll([](const FRegistration& R) { return !R.Source.IsValid() || !R.Listener.IsValid(); });
		const TArray<FRegistration> Regs = RemoteEvents;
		for (const FRegistration& R : Regs)
		{
			if (R.Event == Event && R.Source.Pin() == Object)
			{
				Count += DeliverRemote(R.Listener.Pin(), Object, Event, Args, nullptr) ? 1 : 0;
			}
		}
		return Count;
	}

	void FScriptVM::FireTimers()
	{
		for (int32 i = 0; i < Timers.Num(); )
		{
			const FTimer T = Timers[i];
			const bool bDue = T.bGameTime ? GameHours >= T.At : Now >= T.At;
			if (!bDue) { ++i; continue; }
			Timers.RemoveAt(i);
			if (const TSharedPtr<FScriptInstance> I = T.Instance.Pin())
			{
				// (A timer goes off for whoever started it.)
				FScopedContext InContextOfTimer(*this, T.Context);
				static const FName OnTimer(TEXT("OnTimer")), OnTimerGameTime(TEXT("OnTimerGameTime"));
				if (const FScriptFunction* F = I->Class->FindFunction(T.bGameTime ? OnTimerGameTime : OnTimer, I->State))
				{
					StartStack(I, *F, { FScriptValue::MakeInt(T.Id) }, nullptr);
				}
			}
		}
	}

	uint64 FScriptVM::Call(const TSharedPtr<FScriptInstance>& Self, FName Function, TArray<FScriptValue> Args, FName GlobalClass, TFunction<void(const FScriptValue&)> OnDone)
	{
		const FScriptFunction* F = nullptr;
		if (Self) F = Self->Class->FindFunction(Function, Self->State);
		else if (const FScriptClass* C = GetClass(GlobalClass)) F = C->FindFunction(Function, NAME_None);
		if (!F)
		{
			Log(FString::Printf(TEXT("error: function %s not found on %s"), *Function.ToString(), Self ? *Self->Class->Name.ToString() : *GlobalClass.ToString()));
			return 0;
		}
		if (F->IsNative())
		{
			// A native called from the host: run it at once.
			FNativeCall Call(*this);
			Call.Self = Self;
			Call.Args = Args;
			const TMap<FName, TSharedPtr<FNativeFunction>>* ByClass = Natives.Find(F->Class->Name);
			const TSharedPtr<FNativeFunction>* Native = ByClass ? ByClass->Find(Function) : nullptr;
			if (Native) RunNative(F, **Native, Call);
			if (OnDone) OnDone(Call.Result);
			return 0;
		}
		return StartStack(Self, *F, MoveTemp(Args), MoveTemp(OnDone));
	}

	void FScriptVM::WhenStackDone(uint64 StackId, TFunction<void()> Done)
	{
		for (const TUniquePtr<FStack>& S : Stacks)
		{
			if (S->Id == StackId && S->Status != FStack::EStatus::Done)
			{
				S->DoneWaiters.Add(MoveTemp(Done));
				return;
			}
		}
		Done();
	}

	uint64 FScriptVM::StartStack(const TSharedPtr<FScriptInstance>& Self, const FScriptFunction& F, TArray<FScriptValue> Args, TFunction<void(const FScriptValue&)> OnDone)
	{
		if (!TraceFilter.IsEmpty())
		{
			const FString Full = FString::Printf(TEXT("%s.%s"), *F.Class->Name.ToString(), *F.Pex->Name.ToString());
			TArray<FString> Parts;
			TraceFilter.ParseIntoArray(Parts, TEXT("+"));
			for (const FString& Part : Parts)
			{
				if (!Full.Contains(Part.TrimStartAndEnd())) continue;
				Log(FString::Printf(TEXT("trace: start %s on %s (%d args)"), *Full, Self ? *Describe(FScriptValue::MakeObject(Self)) : TEXT("None"), Args.Num()));
				break;
			}
		}
		TUniquePtr<FStack> S = MakeUnique<FStack>();
		S->Id = NextStackId++;
		S->OnDone = MoveTemp(OnDone);
		// Its context: the starting stack's, else the host's, else a player's among what the event is about.
		S->Context = Running ? Running->Context : AmbientContext;
		if (!S->Context && ContextOf)
		{
			auto Of = [this](const TSharedPtr<FScriptInstance>& I) -> uint64
			{
				const TSharedPtr<FScriptGameObject> O = I ? I->Owner.Pin() : nullptr;
				return O ? ContextOf(*O) : 0;
			};
			S->Context = Of(Self);
			for (int32 i = 0; !S->Context && i < Args.Num(); ++i) if (Args[i].Type == FScriptValue::EType::Object) S->Context = Of(Args[i].Object);
		}
		PushFrame(*S, Self, F, Args);
		const uint64 Id = S->Id;
		Stacks.Add(MoveTemp(S));
		if (StartCollector) StartCollector->Add(Id);
		return Id;
	}

	void FScriptVM::PushFrame(FStack& S, const TSharedPtr<FScriptInstance>& Self, const FScriptFunction& F, TArray<FScriptValue>& Args)
	{
		if (bProfiling) ++ScriptProfile.FindOrAdd(&F).Calls;
		FFrame& Fr = S.Frames.AddDefaulted_GetRef();
		Fr.F = &F;
		Fr.Self = F.IsGlobal() ? nullptr : Self;
		Fr.Locals.SetNum(F.LocalTypes.Num());
		const FPexFunction& P = *F.Pex;
		for (int32 i = 0; i < Fr.Locals.Num(); ++i)
		{
			if (i < P.Params.Num() && Args.IsValidIndex(i))
			{
				Fr.Locals[i] = CastValue(Args[i], F.LocalTypes[i]);
			}
			else
			{
				Fr.Locals[i] = Default(F.LocalTypes[i], FPexValue(), *F.Class->File);
			}
		}
	}

	// ---------------------------------------------------------------------------------------------- execution

	uint64 FScriptVM::CurrentContext() const
	{
		return Running ? Running->Context : AmbientContext;
	}

	FScriptValue FScriptVM::InContext(const FScriptValue& V) const
	{
		if (V.Type != FScriptValue::EType::Object || !Running || !Running->Context || !ContextObject || !ContextAlias) return V;
		const TSharedPtr<FScriptGameObject> Alias = ContextAlias();
		if (!Alias || V.Object->Owner.Pin() != Alias) return V;
		const TSharedPtr<FScriptGameObject> Instead = ContextObject(Running->Context);
		if (!Instead || Instead == Alias) return V;
		// As the same type (a bare native instance if no script on it is one; the alias itself if it can't be).
		const TSharedPtr<FScriptInstance> As = const_cast<FScriptVM*>(this)->InstanceAs(Instead.ToSharedRef(), V.Object->Class->Name);
		return As ? FScriptValue::MakeObject(As) : V;
	}

	FScriptValue FScriptVM::Read(FFrame& Fr, const FOperand& Op) const
	{
		switch (Op.Kind)
		{
		case FOperand::EKind::Local: return InContext(Fr.Locals[Op.Index]);
		case FOperand::EKind::Variable: return Fr.Self && Fr.Self->Variables.IsValidIndex(Op.Index) ? InContext(Fr.Self->Variables[Op.Index]) : FScriptValue();
		case FOperand::EKind::Self: return FScriptValue::MakeObject(Fr.Self);
		case FOperand::EKind::State: return FScriptValue::MakeString(Fr.Self ? StateString(Fr.Self->State) : FString());
		case FOperand::EKind::Literal: return Op.Value;
		default: return FScriptValue();
		}
	}

	void FScriptVM::Write(FFrame& Fr, const FOperand& Op, FScriptValue Value)
	{
		switch (Op.Kind)
		{
		case FOperand::EKind::Local: Fr.Locals[Op.Index] = MoveTemp(Value); break;
		case FOperand::EKind::Variable: if (Fr.Self && Fr.Self->Variables.IsValidIndex(Op.Index)) Fr.Self->Variables[Op.Index] = MoveTemp(Value); break;
		case FOperand::EKind::State: if (Fr.Self) Fr.Self->State = Value.AsString().IsEmpty() ? NAME_None : FName(*Value.AsString()); break;
		default: break; // ::nonevar and literals swallow it
		}
	}

	FName FScriptVM::TypeOf(const FFrame& Fr, const FOperand& Op) const
	{
		switch (Op.Kind)
		{
		case FOperand::EKind::Local: return Fr.F->LocalTypes[Op.Index];
		case FOperand::EKind::Variable:
			for (const FScriptClass* C = Fr.F->Class; C; C = C->Parent)
			{
				if (const FName* T = C->VariableType.Find(Op.Name)) return *T;
			}
			return NameVar;
		case FOperand::EKind::Self: return Fr.F->Class->Name;
		case FOperand::EKind::State: return NameString;
		default: return NameVar;
		}
	}

	FScriptValue FScriptVM::CastValue(const FScriptValue& V, FName Type)
	{
		if (Type == NameVar || Type.IsNone()) return V;
		if (Type == NameInt) return FScriptValue::MakeInt(V.AsInt());
		if (Type == NameFloat) return FScriptValue::MakeFloat(V.AsFloat());
		if (Type == NameBool) return FScriptValue::MakeBool(V.AsBool());
		if (Type == NameString) return V.IsNone() ? FScriptValue::MakeString(FString()) : FScriptValue::MakeString(V.AsString());
		if (V.Type == EType::Object) return FScriptValue::MakeObject(CastTo(V.Object, Type));
		return V; // arrays, structs, None
	}

	bool FScriptVM::Equal(const FScriptValue& A, const FScriptValue& B) const
	{
		if (A.Type == EType::Float || B.Type == EType::Float)
		{
			if ((A.Type == EType::Float || A.Type == EType::Int) && (B.Type == EType::Float || B.Type == EType::Int)) return A.AsFloat() == B.AsFloat();
		}
		if (A.Type != B.Type)
		{
			if (A.IsNone() || B.IsNone()) return false;
			if (A.Type == EType::String || B.Type == EType::String) return A.AsString().Equals(B.AsString(), ESearchCase::IgnoreCase);
			return A.AsInt() == B.AsInt();
		}
		switch (A.Type)
		{
		case EType::None: return true;
		case EType::Int: return A.Int == B.Int;
		case EType::Bool: return A.Bool == B.Bool;
		case EType::String: return A.String.Equals(B.String, ESearchCase::IgnoreCase);
		case EType::Object:
		{
			// The same game object, whichever of its scripts each value is.
			const TSharedPtr<FScriptGameObject> OA = A.Object->Owner.Pin(), OB = B.Object->Owner.Pin();
			return OA && OB ? OA == OB : A.Object == B.Object;
		}
		case EType::Array: return A.Array == B.Array;
		case EType::Struct: return A.Struct == B.Struct;
		default: return false;
		}
	}

	static int32 Compare(const FScriptValue& A, const FScriptValue& B)
	{
		if (A.Type == EType::String && B.Type == EType::String) return A.String.Compare(B.String, ESearchCase::IgnoreCase);
		if (A.Type == EType::Float || B.Type == EType::Float)
		{
			const float X = A.AsFloat(), Y = B.AsFloat();
			return X < Y ? -1 : X > Y ? 1 : 0;
		}
		const int32 X = A.AsInt(), Y = B.AsInt();
		return X < Y ? -1 : X > Y ? 1 : 0;
	}

	bool FScriptVM::Invoke(FStack& S, const TSharedPtr<FScriptInstance>& Self, const FScriptFunction* F, const FScriptClass* NativeClass, FName Name, TArray<FScriptValue>& Args)
	{
		FFrame& Caller = S.Frames.Last();
		const FOperand* Dest = Caller.Dest;
		if (!F)
		{
			Error(S, FString::Printf(TEXT("function %s not found on %s"), *Name.ToString(), NativeClass ? *NativeClass->Name.ToString() : TEXT("None")));
			Write(Caller, *Dest, FScriptValue());
			return true;
		}
		bool bTrace = false;
		if (!TraceFilter.IsEmpty())
		{
			const FString Full = FString::Printf(TEXT("%s.%s"), *F->Class->Name.ToString(), *F->Pex->Name.ToString());
			TArray<FString> Parts;
			TraceFilter.ParseIntoArray(Parts, TEXT("+"));
			for (const FString& Part : Parts) bTrace |= Full.Contains(Part.TrimStartAndEnd());
		}
		auto ArgList = [&]()
		{
			FString List;
			for (const FScriptValue& A : Args) List += (List.IsEmpty() ? TEXT("") : TEXT(", ")) + Describe(A);
			return List;
		};
		if (!F->IsNative())
		{
			if (bTrace) Log(FString::Printf(TEXT("trace: %s.%s(%s) on %s"), *F->Class->Name.ToString(), *F->Pex->Name.ToString(), *ArgList(), Self ? *Describe(FScriptValue::MakeObject(Self)) : TEXT("None")));
			PushFrame(S, Self, *F, Args);
			return true;
		}
		// Natives: arguments in their declared types.
		for (int32 i = 0; i < Args.Num() && i < F->Pex->Params.Num(); ++i) Args[i] = CastValue(Args[i], F->Pex->Params[i].Type);
		if (F->NativeGeneration != NativeGeneration)
		{
			F->NativeGeneration = NativeGeneration;
			F->Native.Reset();
			if (TMap<FName, TSharedPtr<FNativeFunction>>* ByClass = Natives.Find(F->Class->Name))
			{
				if (TSharedPtr<FNativeFunction>* Found = ByClass->Find(F->Pex->Name)) F->Native = *Found;
			}
		}
		const FNativeFunction* Native = F->Native.Get();
		if (!Native)
		{
			// The type's default, as the game gives for a native it can't run; logged once per native.
			const FName NativeName(*FString::Printf(TEXT("%s.%s"), *F->Class->Name.ToString(), *F->Pex->Name.ToString()));
			if (S.Frames.Num())
			{
				if (const TSharedPtr<FScriptGameObject> Owner = S.Frames[0].Self ? S.Frames[0].Self->Owner.Pin() : nullptr) IssuesByOwner.FindOrAdd(Owner->HostId).MissingNatives.Add(NativeName);
				else IssuesByClass.FindOrAdd(S.Frames[0].F->Class->Name).MissingNatives.Add(NativeName);
			}
			int32& Count = MissingNatives.FindOrAdd(NativeName);
			if (Count++ == 0) Error(S, FString::Printf(TEXT("native %s.%s isn't implemented (returns its default; logged once)"), *F->Class->Name.ToString(), *F->Pex->Name.ToString()));
			Write(Caller, *Dest, Default(F->Pex->ReturnType, FPexValue(), *F->Class->File));
			return true;
		}
		FNativeCall Call(*this);
		Call.Self = Self;
		Call.Args = Args;
		Call.StackId = S.Id;
		RunNative(F, *Native, Call);
		if (bTrace) Log(FString::Printf(TEXT("trace: native %s.%s(%s) on %s -> %s%s (from %s.%s)"), *F->Class->Name.ToString(), *F->Pex->Name.ToString(), *ArgList(),
			Self ? *Describe(FScriptValue::MakeObject(Self)) : TEXT("None"), *Describe(Call.Result), Call.bPending ? TEXT(" (pending)") : TEXT(""),
			*Caller.F->Class->Name.ToString(), *Caller.F->Pex->Name.ToString()));
		if (Call.bPending)
		{
			S.Status = FStack::EStatus::Pending;
			S.PendingDest = Dest;
			return false;
		}
		Write(Caller, *Dest, CastValue(Call.Result, F->Pex->ReturnType));
		if (Call.WaitSeconds.IsSet() || Call.WaitGameHours.IsSet())
		{
			S.Status = FStack::EStatus::Waiting;
			S.bWakeOnGameTime = Call.WaitGameHours.IsSet();
			S.WakeAt = S.bWakeOnGameTime ? GameHours + Call.WaitGameHours.GetValue() : Now + Call.WaitSeconds.GetValue();
			return false;
		}
		return true;
	}

	void FScriptVM::Return(FStack& S, FScriptValue Value)
	{
		const FFrame Done = S.Frames.Pop();
		if (S.Frames.IsEmpty())
		{
			S.Status = FStack::EStatus::Done;
			if (S.OnDone) S.OnDone(Value);
			TArray<TFunction<void()>> Waiters = MoveTemp(S.DoneWaiters);
			for (TFunction<void()>& W : Waiters) W();
			return;
		}
		FFrame& Caller = S.Frames.Last();
		if (Caller.Dest) Write(Caller, *Caller.Dest, CastValue(Value, Done.F->Pex->ReturnType));
		Caller.Dest = nullptr;
	}

	bool FScriptVM::WaitForInit(FStack& S, FScriptInstance* Target)
	{
		if (!Target || Target->InitStack == 0 || Target->InitStack == S.Id) return false;
		const bool bRunning = Stacks.ContainsByPredicate([Id = Target->InitStack](const TUniquePtr<FStack>& Other) { return Other->Id == Id && Other->Status != FStack::EStatus::Done; });
		if (!bRunning)
		{
			Target->InitStack = 0;
			S.InitWaitSince = -1.0;
			return false;
		}
		if (S.InitWaitSince < 0.0) S.InitWaitSince = Now;
		if (Now - S.InitWaitSince > 5.0)
		{
			S.InitWaitSince = -1.0;
			return false; // waited long enough (its OnInit is stuck, or waits on this stack's object)
		}
		S.Status = FStack::EStatus::Waiting;
		S.bWakeOnGameTime = false;
		S.WakeAt = Now + 0.05;
		return true;
	}

	void FScriptVM::RunNative(const FScriptFunction* F, const FNativeFunction& Native, FNativeCall& Call)
	{
		if (!bProfiling)
		{
			Native(Call);
			return;
		}
		// Its own time: less what scripts it ran took (counted to them).
		const uint64 Start = FPlatformTime::Cycles64();
		const uint64 AccountedBefore = ProfileAccounted;
		Native(Call);
		const uint64 Raw = FPlatformTime::Cycles64() - Start;
		const uint64 Inner = ProfileAccounted - AccountedBefore;
		const uint64 Own = Raw > Inner ? Raw - Inner : 0;
		FProfileCount& Count = NativeProfile.FindOrAdd(F);
		Count.Cycles += Own;
		++Count.Calls;
		ProfileAccounted += Own;
	}

	void FScriptVM::SetProfiling(bool bOn)
	{
		if (bOn && !bProfiling)
		{
			ScriptProfile.Reset();
			NativeProfile.Reset();
			ProfileAccounted = 0;
			ProfileInstructions = 0;
		}
		bProfiling = bOn;
	}

	void FScriptVM::TakeProfile(TArray<FProfileEntry>& OutScripts, TArray<FProfileEntry>& OutNatives, int64& OutInstructions)
	{
		auto Take = [](TMap<const FScriptFunction*, FProfileCount>& From, TArray<FProfileEntry>& Out)
		{
			Out.Reset(From.Num());
			for (const TPair<const FScriptFunction*, FProfileCount>& P : From)
			{
				const FScriptFunction& F = *P.Key;
				FProfileEntry& E = Out.AddDefaulted_GetRef();
				E.Name = FString::Printf(TEXT("%s.%s"), F.Class ? *F.Class->Name.ToString() : TEXT("?"), F.Pex ? *F.Pex->Name.ToString() : TEXT("?"));
				if (!F.State.IsNone()) E.Name += FString::Printf(TEXT(" (%s)"), *F.State.ToString());
				E.Ms = FPlatformTime::ToMilliseconds64(P.Value.Cycles);
				E.Calls = P.Value.Calls;
			}
			Out.Sort([](const FProfileEntry& A, const FProfileEntry& B) { return A.Ms > B.Ms; });
			From.Reset();
		};
		Take(ScriptProfile, OutScripts);
		Take(NativeProfile, OutNatives);
		OutInstructions = ProfileInstructions;
		ProfileInstructions = 0;
		ProfileAccounted = 0;
	}

	FString FScriptVM::RunningFunction() const
	{
		if (!Running || Running->Frames.IsEmpty()) return FString();
		FString Out;
		for (int32 i = Running->Frames.Num() - 1; i >= FMath::Max(0, Running->Frames.Num() - 6); --i)
		{
			const FFrame& Fr = Running->Frames[i];
			const FPexFunction& P = *Fr.F->Pex;
			if (!Out.IsEmpty()) Out += TEXT(" <- ");
			Out += FString::Printf(TEXT("%s.%s() line %d"), *Fr.F->Class->Name.ToString(), *P.Name.ToString(), Fr.Line());
		}
		return Out;
	}

	void FScriptVM::Run(FStack& S, int32& Budget)
	{
		const FStack* Outer = Running;
		Running = &S;
		ON_SCOPE_EXIT { Running = Outer; };
		// Profiling: the time since the last mark goes to the function that ran, less what natives and other functions
		// counted in it took. Marked when the running function changes and when the run ends.
		const FScriptFunction* ProfiledF = nullptr;
		uint64 ProfileMark = 0, AccountedAtMark = 0;
		auto ProfileSlice = [&](const FScriptFunction* NextF)
		{
			const uint64 Time = FPlatformTime::Cycles64();
			if (ProfiledF)
			{
				const uint64 Raw = Time - ProfileMark;
				const uint64 Inner = ProfileAccounted - AccountedAtMark;
				const uint64 Own = Raw > Inner ? Raw - Inner : 0;
				ScriptProfile.FindOrAdd(ProfiledF).Cycles += Own;
				ProfileAccounted += Own;
			}
			ProfiledF = NextF;
			ProfileMark = Time;
			AccountedAtMark = ProfileAccounted;
		};
		ON_SCOPE_EXIT { if (ProfiledF) ProfileSlice(nullptr); };
		while (S.Status == FStack::EStatus::Ready && !S.Frames.IsEmpty() && Budget > 0)
		{
			--Budget;
			FFrame& Fr = S.Frames.Last();
			if (bProfiling)
			{
				++ProfileInstructions;
				if (Fr.F != ProfiledF) ProfileSlice(Fr.F);
			}
			const TArray<FPexInstruction>& Code = Fr.F->Pex->Code;
			if (!Code.IsValidIndex(Fr.PC))
			{
				Return(S, Default(Fr.F->Pex->ReturnType, FPexValue(), *Fr.F->Class->File));
				continue;
			}
			Fr.InstrPC = Fr.PC;
			const FPexInstruction& I = Code[Fr.PC];
			const TArray<FOperand>& O = Fr.F->Operands[Fr.PC];
			int32 Next = Fr.PC + 1;
			auto R = [&](int32 i) { return Read(Fr, O[i]); };
			if (!OpTraceFilter.IsEmpty() && Fr.F->Pex->Name.ToString().Contains(OpTraceFilter))
			{
				FString Values;
				for (int32 i = 0; i < O.Num(); ++i) Values += TEXT(" ") + Describe(R(i));
				Log(FString::Printf(TEXT("op %s.%s #%d op %d:%s"), *Fr.F->Class->Name.ToString(), *Fr.F->Pex->Name.ToString(), Fr.PC, int32(I.Op), *Values));
			}
			switch (I.Op)
			{
			case EPexOp::Nop: break;
			case EPexOp::IAdd: Write(Fr, O[0], FScriptValue::MakeInt(R(1).AsInt() + R(2).AsInt())); break;
			case EPexOp::FAdd: Write(Fr, O[0], FScriptValue::MakeFloat(R(1).AsFloat() + R(2).AsFloat())); break;
			case EPexOp::ISub: Write(Fr, O[0], FScriptValue::MakeInt(R(1).AsInt() - R(2).AsInt())); break;
			case EPexOp::FSub: Write(Fr, O[0], FScriptValue::MakeFloat(R(1).AsFloat() - R(2).AsFloat())); break;
			case EPexOp::IMul: Write(Fr, O[0], FScriptValue::MakeInt(R(1).AsInt() * R(2).AsInt())); break;
			case EPexOp::FMul: Write(Fr, O[0], FScriptValue::MakeFloat(R(1).AsFloat() * R(2).AsFloat())); break;
			case EPexOp::IDiv:
			case EPexOp::IMod:
			{
				const int32 B = R(2).AsInt();
				if (B == 0)
				{
					Error(S, TEXT("integer divide by zero"));
					Write(Fr, O[0], FScriptValue::MakeInt(0));
				}
				else
				{
					const int32 A = R(1).AsInt();
					Write(Fr, O[0], FScriptValue::MakeInt(I.Op == EPexOp::IDiv ? A / B : A % B));
				}
				break;
			}
			case EPexOp::FDiv:
			{
				const float B = R(2).AsFloat();
				if (B == 0.f) Error(S, TEXT("float divide by zero"));
				Write(Fr, O[0], FScriptValue::MakeFloat(B == 0.f ? 0.f : R(1).AsFloat() / B));
				break;
			}
			case EPexOp::Not: Write(Fr, O[0], FScriptValue::MakeBool(!R(1).AsBool())); break;
			case EPexOp::INeg: Write(Fr, O[0], FScriptValue::MakeInt(-R(1).AsInt())); break;
			case EPexOp::FNeg: Write(Fr, O[0], FScriptValue::MakeFloat(-R(1).AsFloat())); break;
			case EPexOp::Assign: Write(Fr, O[0], R(1)); break;
			case EPexOp::Cast: Write(Fr, O[0], CastValue(R(1), TypeOf(Fr, O[0]))); break;
			case EPexOp::CmpEq: Write(Fr, O[0], FScriptValue::MakeBool(Equal(R(1), R(2)))); break;
			case EPexOp::CmpLt: Write(Fr, O[0], FScriptValue::MakeBool(Compare(R(1), R(2)) < 0)); break;
			case EPexOp::CmpLte: Write(Fr, O[0], FScriptValue::MakeBool(Compare(R(1), R(2)) <= 0)); break;
			case EPexOp::CmpGt: Write(Fr, O[0], FScriptValue::MakeBool(Compare(R(1), R(2)) > 0)); break;
			case EPexOp::CmpGte: Write(Fr, O[0], FScriptValue::MakeBool(Compare(R(1), R(2)) >= 0)); break;
			case EPexOp::Jmp: Next = Fr.PC + R(0).AsInt(); break;
			case EPexOp::JmpT: if (R(0).AsBool()) Next = Fr.PC + R(1).AsInt(); break;
			case EPexOp::JmpF: if (!R(0).AsBool()) Next = Fr.PC + R(1).AsInt(); break;
			case EPexOp::CallMethod:
			case EPexOp::CallParent:
			case EPexOp::CallStatic:
			{
				if (I.Op == EPexOp::CallMethod)
				{
					const FScriptValue T = R(1);
					if (T.Type == EType::Object && T.Object.Get() != Fr.Self.Get() && WaitForInit(S, T.Object.Get())) continue; // runs this call again once it's done
				}
				const int32 DestIndex = I.Op == EPexOp::CallParent ? 1 : 2;
				TArray<FScriptValue> Args;
				for (int32 a = I.FirstVarArg; a < O.Num(); ++a) Args.Add(R(a));
				const FName Name = I.Op == EPexOp::CallStatic ? O[1].Name : O[0].Name;
				TSharedPtr<FScriptInstance> Target;
				const FScriptFunction* F = nullptr;
				const FScriptClass* In = nullptr;
				Fr.PC = Next; // returns continue after the call
				Fr.Dest = &O[DestIndex];
				if (I.Op == EPexOp::CallMethod)
				{
					const FScriptValue T = R(1);
					Target = T.Type == EType::Object ? T.Object : nullptr;
					if (!Target)
					{
						Error(S, FString::Printf(TEXT("cannot call %s() on a None object, aborting function call"), *Name.ToString()));
						Write(Fr, O[DestIndex], FScriptValue());
						continue;
					}
					In = Target->Class;
					F = In->FindFunction(Name, Target->State);
				}
				else if (I.Op == EPexOp::CallParent)
				{
					Target = Fr.Self;
					In = Fr.F->Class->Parent;
					F = In ? In->FindFunction(Name, Target ? Target->State : NAME_None) : nullptr;
				}
				else
				{
					In = GetClass(O[0].Name);
					F = In ? In->FindFunction(Name, NAME_None) : nullptr;
				}
				Invoke(S, Target, F, In, Name, Args);
				continue;
			}
			case EPexOp::Return: { FScriptValue V = R(0); Return(S, MoveTemp(V)); continue; }
			case EPexOp::StrCat: Write(Fr, O[0], FScriptValue::MakeString(R(1).AsString() + R(2).AsString())); break;
			case EPexOp::PropGet:
			case EPexOp::PropSet:
			{
				const FScriptValue T = R(1);
				const TSharedPtr<FScriptInstance> Target = T.Type == EType::Object ? T.Object : nullptr;
				if (Target && Target.Get() != Fr.Self.Get() && WaitForInit(S, Target.Get())) continue;
				const bool bGet = I.Op == EPexOp::PropGet;
				const FScriptClass::FProperty* P = Target ? Target->Class->FindProperty(O[0].Name) : nullptr;
				if (!P)
				{
					Error(S, FString::Printf(TEXT("property %s not found on %s"), *O[0].Name.ToString(), Target ? *Target->Class->Name.ToString() : TEXT("None")));
					if (bGet) Write(Fr, O[2], FScriptValue());
					break;
				}
				if (P->AutoVariable != INDEX_NONE)
				{
					if (bGet) Write(Fr, O[2], Target->Variables[P->AutoVariable]);
					else Target->Variables[P->AutoVariable] = CastValue(R(2), P->Pex->Type);
					break;
				}
				const FScriptFunction* Accessor = bGet ? P->Getter.Get() : P->Setter.Get();
				if (!Accessor)
				{
					Error(S, FString::Printf(TEXT("property %s is read-only"), *O[0].Name.ToString()));
					break;
				}
				TArray<FScriptValue> Args;
				if (!bGet) Args.Add(R(2));
				Fr.PC = Next;
				Fr.Dest = bGet ? &O[2] : nullptr;
				static const FOperand Discard{ FOperand::EKind::NoneVar };
				if (!Fr.Dest) Fr.Dest = &Discard;
				Invoke(S, Target, Accessor, Target->Class, O[0].Name, Args);
				continue;
			}
			case EPexOp::ArrayCreate:
			{
				TSharedPtr<FScriptArray> A = MakeShared<FScriptArray>();
				FName Element;
				IsArrayType(TypeOf(Fr, O[0]), &Element);
				A->ElementType = Element;
				const int32 Size = R(1).AsInt();
				if (Size < 0 || Size > 128)
				{
					// Papyrus arrays made with 'new' hold at most 128 elements.
					Error(S, FString::Printf(TEXT("array size %d out of range (1-128)"), Size));
				}
				A->Items.Reserve(FMath::Clamp(Size, 0, 128));
				for (int32 i = 0; i < FMath::Clamp(Size, 0, 128); ++i) A->Items.Add(Default(Element, FPexValue(), *Fr.F->Class->File));
				Write(Fr, O[0], FScriptValue::MakeArray(A));
				break;
			}
			case EPexOp::ArrayLength:
			{
				const FScriptValue A = R(1);
				Write(Fr, O[0], FScriptValue::MakeInt(A.Array ? A.Array->Items.Num() : 0));
				break;
			}
			case EPexOp::ArrayGetElement:
			{
				const FScriptValue A = R(1);
				const int32 Index = R(2).AsInt();
				if (!A.Array || !A.Array->Items.IsValidIndex(Index))
				{
					Error(S, FString::Printf(TEXT("array index %d is out of range (0-%d)"), Index, A.Array ? A.Array->Items.Num() - 1 : -1));
					Write(Fr, O[0], FScriptValue());
				}
				else Write(Fr, O[0], A.Array->Items[Index]);
				break;
			}
			case EPexOp::ArraySetElement:
			{
				const FScriptValue A = R(0);
				const int32 Index = R(1).AsInt();
				if (!A.Array || !A.Array->Items.IsValidIndex(Index))
					Error(S, FString::Printf(TEXT("array index %d is out of range (0-%d)"), Index, A.Array ? A.Array->Items.Num() - 1 : -1));
				else A.Array->Items[Index] = CastValue(R(2), A.Array->ElementType);
				break;
			}
			case EPexOp::ArrayFindElement:
			case EPexOp::ArrayRFindElement:
			{
				const FScriptValue A = R(0);
				const FScriptValue V = R(2);
				int32 Found = -1;
				if (A.Array)
				{
					const int32 N = A.Array->Items.Num();
					int32 Start = R(3).AsInt();
					if (I.Op == EPexOp::ArrayFindElement)
					{
						for (int32 i = FMath::Max(0, Start); i < N && Found < 0; ++i) if (Equal(A.Array->Items[i], V)) Found = i;
					}
					else
					{
						if (Start < 0 || Start >= N) Start = N - 1;
						for (int32 i = Start; i >= 0 && Found < 0; --i) if (Equal(A.Array->Items[i], V)) Found = i;
					}
				}
				Write(Fr, O[1], FScriptValue::MakeInt(Found));
				break;
			}
			case EPexOp::Is:
			{
				const FScriptValue V = R(1);
				const FName Type = O[2].Name;
				bool bIs = false;
				if (Type == NameInt) bIs = V.Type == EType::Int;
				else if (Type == NameFloat) bIs = V.Type == EType::Float;
				else if (Type == NameBool) bIs = V.Type == EType::Bool;
				else if (Type == NameString) bIs = V.Type == EType::String;
				else if (V.Type == EType::Object) bIs = CastTo(V.Object, Type).IsValid();
				else if (V.Type == EType::Struct) bIs = V.Struct->Def->Name == Type;
				Write(Fr, O[0], FScriptValue::MakeBool(bIs));
				break;
			}
			case EPexOp::StructCreate:
			{
				const FName Type = TypeOf(Fr, O[0]);
				FScriptValue V = NewStruct(Type);
				if (V.IsNone()) Error(S, FString::Printf(TEXT("struct type %s not found"), *Type.ToString()));
				Write(Fr, O[0], V);
				break;
			}
			case EPexOp::StructGet:
			case EPexOp::StructSet:
			{
				const bool bGet = I.Op == EPexOp::StructGet;
				const FScriptValue St = bGet ? R(1) : R(0);
				const FName Member = bGet ? O[2].Name : O[1].Name;
				const int32* Index = St.Struct ? St.Struct->Def->MemberIndex.Find(Member) : nullptr;
				if (!Index)
				{
					Error(S, FString::Printf(TEXT("struct member %s on %s"), *Member.ToString(), St.Struct ? TEXT("missing") : TEXT("None struct")));
					if (bGet) Write(Fr, O[0], FScriptValue());
					break;
				}
				if (bGet) Write(Fr, O[0], St.Struct->Members[*Index]);
				else St.Struct->Members[*Index] = CastValue(R(2), St.Struct->Def->Pex->Members[*Index].Type);
				break;
			}
			case EPexOp::ArrayFindStruct:
			case EPexOp::ArrayRFindStruct:
			{
				const FScriptValue A = R(0);
				const FName Member(*R(2).AsString());
				const FScriptValue V = R(3);
				int32 Found = -1;
				if (A.Array)
				{
					const int32 N = A.Array->Items.Num();
					int32 Start = R(4).AsInt();
					auto Match = [&](int32 i)
					{
						const FScriptValue& E = A.Array->Items[i];
						const int32* M = E.Struct ? E.Struct->Def->MemberIndex.Find(Member) : nullptr;
						return M && Equal(E.Struct->Members[*M], V);
					};
					if (I.Op == EPexOp::ArrayFindStruct)
					{
						for (int32 i = FMath::Max(0, Start); i < N && Found < 0; ++i) if (Match(i)) Found = i;
					}
					else
					{
						if (Start < 0 || Start >= N) Start = N - 1;
						for (int32 i = Start; i >= 0 && Found < 0; --i) if (Match(i)) Found = i;
					}
				}
				Write(Fr, O[1], FScriptValue::MakeInt(Found));
				break;
			}
			case EPexOp::ArrayAdd:
			case EPexOp::ArrayInsert:
			{
				// add(array, value, count); insert(array, value, index). Arrays grow up to 128 this way too.
				const FScriptValue A = R(0);
				if (!A.Array) { Error(S, TEXT("cannot add to a None array")); break; }
				const FScriptValue V = CastValue(R(1), A.Array->ElementType);
				if (I.Op == EPexOp::ArrayAdd)
				{
					const int32 Count = FMath::Max(1, R(2).AsInt());
					for (int32 i = 0; i < Count; ++i) A.Array->Items.Add(V);
				}
				else
				{
					A.Array->Items.Insert(V, FMath::Clamp(R(2).AsInt(), 0, A.Array->Items.Num()));
				}
				break;
			}
			case EPexOp::ArrayRemoveLast:
			{
				const FScriptValue A = R(0);
				if (A.Array && A.Array->Items.Num()) A.Array->Items.Pop();
				break;
			}
			case EPexOp::ArrayRemove:
			{
				const FScriptValue A = R(0);
				const int32 Index = R(1).AsInt();
				const int32 Count = FMath::Max(1, R(2).AsInt());
				if (!A.Array || !A.Array->Items.IsValidIndex(Index)) { Error(S, FString::Printf(TEXT("array remove index %d out of range"), Index)); break; }
				A.Array->Items.RemoveAt(Index, FMath::Min(Count, A.Array->Items.Num() - Index));
				break;
			}
			case EPexOp::ArrayClear:
			{
				const FScriptValue A = R(0);
				if (A.Array) A.Array->Items.Reset();
				break;
			}
			default:
				Error(S, FString::Printf(TEXT("opcode %s not handled"), PexOpName(I.Op)));
				break;
			}
			if (S.Frames.Num() && &S.Frames.Last() == &Fr) Fr.PC = Next;
		}
	}

	int32 FScriptVM::Tick(double Time, int32 MaxInstructions)
	{
		Now = FMath::Max(Now, Time);
		FireTimers();
		int32 Budget = MaxInstructions;
		// Each stack runs in turn for a slice, so one busy loop can't starve the rest.
		constexpr int32 Slice = 2000;
		for (int32 i = 0; i < Stacks.Num() && Budget > 0; ++i)
		{
			FStack& S = *Stacks[i];
			if (S.Status == FStack::EStatus::Waiting && (S.bWakeOnGameTime ? GameHours >= S.WakeAt : Now >= S.WakeAt)) S.Status = FStack::EStatus::Ready;
			if (S.Status != FStack::EStatus::Ready) continue;
			int32 Run_ = FMath::Min(Slice, Budget);
			const int32 Before = Run_;
			Run(S, Run_);
			Budget -= Before - Run_;
		}
		Stacks.RemoveAll([](const TUniquePtr<FStack>& S) { return S->Status == FStack::EStatus::Done; });
		return MaxInstructions - Budget;
	}

	void FScriptVM::Resume(uint64 StackId, FScriptValue Result)
	{
		for (TUniquePtr<FStack>& S : Stacks)
		{
			if (S->Id == StackId && S->Status == FStack::EStatus::Pending)
			{
				if (S->PendingDest && S->Frames.Num()) Write(S->Frames.Last(), *S->PendingDest, MoveTemp(Result));
				S->PendingDest = nullptr;
				S->Status = FStack::EStatus::Ready;
				return;
			}
		}
	}

	void FScriptVM::RunReady(int32 MaxInstructions)
	{
		int32 Left = MaxInstructions;
		while (Left > 0)
		{
			const int32 Ran = Tick(Now, Left);
			if (Ran == 0) break;
			Left -= Ran;
		}
	}

	void FScriptVM::RunUntilIdle(int32 MaxInstructions)
	{
		int32 Left = MaxInstructions;
		while (Left > 0)
		{
			const int32 Ran = Tick(Now, Left);
			Left -= Ran;
			if (Ran == 0)
			{
				// Nothing ready: jump the clock to the next wake-up, or stop.
				double Wake = TNumericLimits<double>::Max();
				for (const TUniquePtr<FStack>& S : Stacks) if (S->Status == FStack::EStatus::Waiting && !S->bWakeOnGameTime) Wake = FMath::Min(Wake, S->WakeAt);
				for (const FTimer& T : Timers) if (!T.bGameTime) Wake = FMath::Min(Wake, T.At);
				if (Wake == TNumericLimits<double>::Max()) break;
				Now = Wake;
			}
		}
	}
}

namespace CEScript
{
FScriptValue FScriptVM::NewStruct(FName TypeName)
{
	const FString Type = TypeName.ToString();
	FString Script, Struct;
	const FScriptStructDef* Def = nullptr;
	if (Type.Split(TEXT("#"), &Script, &Struct))
	{
		if (const FScriptClass* C = GetClass(FName(*Script)))
		{
			if (const TUniquePtr<FScriptStructDef>* D = C->Structs.Find(FName(*Struct))) Def = D->Get();
		}
	}
	if (!Def) return FScriptValue();
	TSharedPtr<FScriptStruct> St = MakeShared<FScriptStruct>();
	St->Def = Def;
	for (const FPexVariable& M : Def->Pex->Members) St->Members.Add(Default(M.Type, M.Default, *Def->Owner->File));
	FScriptValue V;
	V.Type = FScriptValue::EType::Struct;
	V.Struct = St;
	return V;
}

FScriptValue* FScriptVM::StructMember(const FScriptValue& Struct, FName Member)
{
	if (Struct.Type != FScriptValue::EType::Struct || !Struct.Struct || !Struct.Struct->Def) return nullptr;
	const int32* Index = Struct.Struct->Def->MemberIndex.Find(Member);
	return Index && Struct.Struct->Members.IsValidIndex(*Index) ? &Struct.Struct->Members[*Index] : nullptr;
}
}

bool CEScript::FScriptVM::IsRegisteredForRemote(const TSharedPtr<FScriptInstance>& Listener, const TSharedPtr<FScriptGameObject>& Source, FName Event) const
{
	return RemoteEvents.ContainsByPredicate([&](const FRegistration& R)
	{
		return R.Listener.Pin() == Listener && R.Source.Pin() == Source && R.Event == Event;
	});
}
