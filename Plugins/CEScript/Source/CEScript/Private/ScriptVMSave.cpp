// SPDX-License-Identifier: MIT
#include "CEScript/ScriptSave.h"
#include "ScriptVMInternal.h"

namespace CEScript
{
	namespace
	{
		constexpr uint32 Magic = 0x56534543; // "CESV"
		constexpr uint32 Version = 1;
		using EType = FScriptValue::EType;
		using FOperand = FScriptFunction::FOperand;
		enum class EFunctionKind : uint8 { None, Function, Getter, Setter };

		FString NameText(FName Name) { return Name.IsNone() ? FString() : Name.ToString(); }
		FName TextName(const FString& Text) { return Text.IsEmpty() ? NAME_None : FName(*Text); }
	}

	// ------------------------------------------------------------------------------------------------- writing

	FScriptSaveWriter::FScriptSaveWriter(FScriptVM& InVM) : VM(InVM), Writer(Bytes) {}

	int32 FScriptSaveWriter::ObjectIndex(const TSharedPtr<FScriptGameObject>& Object)
	{
		if (!Object) return INDEX_NONE;
		if (const int32* Found = ObjectIndices.Find(Object.Get())) return *Found;
		const int32 Index = Objects.Add(Object);
		ObjectIndices.Add(Object.Get(), Index);
		return Index;
	}

	void FScriptSaveWriter::WriteObject(const TSharedPtr<FScriptGameObject>& Object)
	{
		int32 Index = ObjectIndex(Object);
		Writer << Index;
	}

	void FScriptSaveWriter::WriteInstance(const TSharedPtr<FScriptInstance>& Instance)
	{
		const TSharedPtr<FScriptGameObject> Owner = Instance ? Instance->Owner.Pin() : nullptr;
		int32 Script = Owner ? Owner->Scripts.IndexOfByKey(Instance) : INDEX_NONE;
		// An instance its object doesn't list (an input layer: only the scripts holding it keep it): by its class, made
		// again on loading (once per object, so everything holding it holds the same one).
		const bool bDetached = Owner && Script == INDEX_NONE && Instance->Class;
		if (bDetached) Script = DetachedScript;
		int32 Object = Script != INDEX_NONE ? ObjectIndex(Owner) : INDEX_NONE;
		Writer << Object;
		if (Object != INDEX_NONE) Writer << Script;
		if (bDetached)
		{
			FString Class = Instance->Class->Name.ToString();
			Writer << Class;
		}
	}

	void FScriptSaveWriter::WriteValue(const FScriptValue& Value)
	{
		// An object whose game object is gone is None.
		EType Type = Value.Type;
		if (Type == EType::Object && !(Value.Object && Value.Object->Owner.IsValid())) Type = EType::None;
		if ((Type == EType::Array && !Value.Array) || (Type == EType::Struct && !Value.Struct)) Type = EType::None;
		uint8 TypeByte = uint8(Type);
		Writer << TypeByte;
		switch (Type)
		{
		case EType::Int: { int32 V = Value.Int; Writer << V; break; }
		case EType::Float: { float V = Value.Float; Writer << V; break; }
		case EType::Bool: { bool V = Value.Bool; Writer << V; break; }
		case EType::String: { FString V = Value.String; Writer << V; break; }
		case EType::Object: WriteInstance(Value.Object); break;
		case EType::Array:
		case EType::Struct:
		{
			// Arrays and structs are shared (Papyrus references): written once, then by id.
			const void* Key = Type == EType::Array ? static_cast<const void*>(Value.Array.Get()) : static_cast<const void*>(Value.Struct.Get());
			bool bFirst = !Shared.Contains(Key);
			int32 Id = bFirst ? Shared.Add(Key, Shared.Num()) : Shared.FindChecked(Key);
			Writer << Id << bFirst;
			if (!bFirst) break;
			if (Type == EType::Array)
			{
				FString Element = NameText(Value.Array->ElementType);
				int32 Num = Value.Array->Items.Num();
				Writer << Element << Num;
				for (const FScriptValue& Item : Value.Array->Items) WriteValue(Item);
			}
			else
			{
				FString Def = Value.Struct->Def ? NameText(Value.Struct->Def->Name) : FString();
				int32 Num = Value.Struct->Members.Num();
				Writer << Def << Num;
				for (const FScriptValue& Member : Value.Struct->Members) WriteValue(Member);
			}
			break;
		}
		default: break;
		}
	}

	void FScriptSaveWriter::WriteFunction(const FScriptFunction* F)
	{
		EFunctionKind Kind = EFunctionKind::None;
		FString Class, State, Name;
		if (F && F->Class)
		{
			Class = NameText(F->Class->Name);
			State = NameText(F->State);
			Name = NameText(F->Pex->Name);
			if (const TMap<FName, TUniquePtr<FScriptFunction>>* InState = F->Class->Functions.Find(F->State))
			{
				const TUniquePtr<FScriptFunction>* Found = InState->Find(F->Pex->Name);
				if (Found && Found->Get() == F) Kind = EFunctionKind::Function;
			}
			for (const TPair<FName, FScriptClass::FProperty>& P : F->Class->Properties)
			{
				if (Kind != EFunctionKind::None) break;
				if (P.Value.Getter.Get() == F) { Kind = EFunctionKind::Getter; Name = NameText(P.Key); }
				else if (P.Value.Setter.Get() == F) { Kind = EFunctionKind::Setter; Name = NameText(P.Key); }
			}
		}
		uint8 KindByte = uint8(Kind);
		Writer << KindByte;
		if (Kind != EFunctionKind::None) Writer << Class << State << Name;
	}

	void FScriptSaveWriter::WriteOperand(const FScriptFunction* F, const FOperand* Op)
	{
		int32 Row = INDEX_NONE, Column = INDEX_NONE;
		for (int32 r = 0; F && Op && r < F->Operands.Num() && Row == INDEX_NONE; ++r)
		{
			const TArray<FOperand>& RowOperands = F->Operands[r];
			if (RowOperands.Num() && Op >= RowOperands.GetData() && Op < RowOperands.GetData() + RowOperands.Num())
			{
				Row = r;
				Column = int32(Op - RowOperands.GetData());
			}
		}
		Writer << Row << Column;
	}

	void FScriptSaveWriter::WriteVM()
	{
		double Now = VM.Now, GameHours = VM.GameHours;
		uint64 NextStackId = VM.NextStackId;
		Writer << Now << GameHours << NextStackId;

		int32 NumStacks = 0;
		for (const TUniquePtr<FScriptVM::FStack>& S : VM.Stacks) NumStacks += S->Status != FScriptVM::FStack::EStatus::Done && S->Frames.Num() ? 1 : 0;
		Writer << NumStacks;
		for (const TUniquePtr<FScriptVM::FStack>& S : VM.Stacks)
		{
			if (S->Status == FScriptVM::FStack::EStatus::Done || S->Frames.IsEmpty()) continue;
			++StacksWritten;
			if (S->OnDone) ++StacksDropped; // (its callback: the stack itself carries on)
			uint64 Id = S->Id;
			uint8 Status = uint8(S->Status);
			double WakeAt = S->WakeAt;
			bool bGameTime = S->bWakeOnGameTime;
			int32 NumFrames = S->Frames.Num();
			Writer << Id << Status << WakeAt << bGameTime << NumFrames;
			for (const FScriptVM::FFrame& Fr : S->Frames)
			{
				WriteFunction(Fr.F);
				WriteInstance(Fr.Self);
				int32 PC = Fr.PC;
				Writer << PC;
				WriteOperand(Fr.F, Fr.Dest);
				int32 NumLocals = Fr.Locals.Num();
				Writer << NumLocals;
				for (const FScriptValue& V : Fr.Locals) WriteValue(V);
			}
			WriteOperand(S->Frames.Last().F, S->PendingDest);
		}

		int32 NumTimers = 0;
		for (const FScriptVM::FTimer& T : VM.Timers) NumTimers += T.Instance.IsValid() ? 1 : 0;
		Writer << NumTimers;
		for (const FScriptVM::FTimer& T : VM.Timers)
		{
			if (!T.Instance.IsValid()) continue;
			WriteInstance(T.Instance.Pin());
			int32 TimerId = T.Id;
			double At = T.At;
			bool bGameTime = T.bGameTime;
			Writer << TimerId << At << bGameTime;
		}

		for (const TArray<FScriptVM::FRegistration>* List : { &VM.RemoteEvents, &VM.CustomEvents })
		{
			int32 Num = 0;
			for (const FScriptVM::FRegistration& R : *List) Num += R.Source.IsValid() && R.Listener.IsValid() ? 1 : 0;
			Writer << Num;
			for (const FScriptVM::FRegistration& R : *List)
			{
				if (!R.Source.IsValid() || !R.Listener.IsValid()) continue;
				WriteObject(R.Source.Pin());
				FString Event = NameText(R.Event);
				Writer << Event;
				WriteInstance(R.Listener.Pin());
			}
		}
	}

	TArray<uint8> FScriptSaveWriter::Finish()
	{
		// Every saved object's scripts' variables; values can bring in objects not seen yet, which are written too.
		for (int32 o = 0; o < Objects.Num(); ++o)
		{
			const TSharedPtr<FScriptGameObject> Object = Objects[o];
			for (const TSharedPtr<FScriptInstance>& I : Object->Scripts)
			{
				int32 Num = I ? I->Variables.Num() : 0;
				Writer << Num;
				for (int32 v = 0; v < Num; ++v) WriteValue(I->Variables[v]);
			}
		}

		// The table, ahead of everything.
		TArray<uint8> Out;
		FMemoryWriter Table(Out);
		uint32 M = Magic, V = Version;
		int32 NumObjects = Objects.Num();
		Table << M << V << NumObjects;
		for (const TSharedPtr<FScriptGameObject>& Object : Objects)
		{
			uint64 HostId = Object->HostId;
			FString Native = NameText(Object->NativeClass);
			int32 NumScripts = Object->Scripts.Num();
			Table << HostId << Native << NumScripts;
			for (const TSharedPtr<FScriptInstance>& I : Object->Scripts)
			{
				FString Class = I && I->Class ? NameText(I->Class->Name) : FString();
				FString State = I ? NameText(I->State) : FString();
				Table << Class << State;
			}
		}
		Out.Append(Bytes);
		return Out;
	}

	// ------------------------------------------------------------------------------------------------- reading

	FScriptSaveReader::FScriptSaveReader(FScriptVM& InVM, const TArray<uint8>& InBytes) : VM(InVM), Bytes(InBytes), Reader(InBytes)
	{
		uint32 M = 0, V = 0;
		int32 NumObjects = 0;
		Reader << M << V << NumObjects;
		if (M != Magic || V != Version || NumObjects < 0 || Reader.IsError())
		{
			Fail(FString::Printf(TEXT("not a script save (or version %u, this is %u)"), V, Version));
			return;
		}
		Objects.Reserve(NumObjects);
		for (int32 o = 0; o < NumObjects && !Reader.IsError(); ++o)
		{
			TSharedRef<FScriptGameObject> Object = MakeShared<FScriptGameObject>();
			FString Native;
			int32 NumScripts = 0;
			Reader << Object->HostId << Native << NumScripts;
			Object->NativeClass = TextName(Native);
			for (int32 s = 0; s < NumScripts && !Reader.IsError(); ++s)
			{
				FString Class, State;
				Reader << Class << State;
				// A script the load order no longer has: a placeholder (null) keeps the indices; its variables are skipped.
				const FScriptClass* C = Class.IsEmpty() ? nullptr : VM.GetClass(FName(*Class));
				if (C)
				{
					// Variables at their declared defaults (any the save doesn't have keep them), then the saved state.
					const TSharedPtr<FScriptInstance> I = VM.NewInstance(C, Object);
					for (const FScriptClass* K = C; K; K = K->Parent)
					{
						for (int32 v = 0; v < K->Pex->Variables.Num(); ++v)
						{
							const FPexVariable& Var = K->Pex->Variables[v];
							I->Variables[K->VariableBase + v] = VM.Default(Var.Type, Var.Default, *K->File);
						}
					}
					I->State = TextName(State);
					// Saved before inherited auto states were entered: in no state where its parent says it starts in one
					// (a counter that never counted). Put it where it would have been.
					if (I->State.IsNone() && C->Pex && C->Pex->AutoState.IsNone()) I->State = C->InitialState();
				}
				else
				{
					Object->Scripts.Add(nullptr);
				}
			}
			Objects.Add(Object);
		}
		if (Reader.IsError()) Fail(TEXT("the objects table is cut short"));
	}

	TSharedPtr<FScriptGameObject> FScriptSaveReader::ReadObject()
	{
		int32 Index = INDEX_NONE;
		Reader << Index;
		return Objects.IsValidIndex(Index) ? Objects[Index] : nullptr;
	}

	TSharedPtr<FScriptInstance> FScriptSaveReader::ReadInstance()
	{
		int32 Object = INDEX_NONE, Script = INDEX_NONE;
		Reader << Object;
		if (Object == INDEX_NONE) return nullptr;
		Reader << Script;
		if (Script == DetachedScript)
		{
			FString Class;
			Reader << Class;
			if (!Objects.IsValidIndex(Object)) return nullptr;
			if (const TSharedPtr<FScriptInstance>* Made = Detached.Find(Object)) return *Made;
			const FScriptClass* C = VM.GetClass(FName(*Class));
			if (!C) return nullptr;
			const TSharedRef<FScriptGameObject> Owner = Objects[Object].ToSharedRef();
			const TSharedPtr<FScriptInstance> I = VM.NewInstance(C, Owner);
			Owner->Scripts.Remove(I); // detached again
			Detached.Add(Object, I);
			return I;
		}
		if (!Objects.IsValidIndex(Object) || !Objects[Object]->Scripts.IsValidIndex(Script)) return nullptr;
		return Objects[Object]->Scripts[Script];
	}

	FScriptValue FScriptSaveReader::ReadValue()
	{
		uint8 TypeByte = 0;
		Reader << TypeByte;
		switch (EType(TypeByte))
		{
		case EType::Int: { int32 V = 0; Reader << V; return FScriptValue::MakeInt(V); }
		case EType::Float: { float V = 0.f; Reader << V; return FScriptValue::MakeFloat(V); }
		case EType::Bool: { bool V = false; Reader << V; return FScriptValue::MakeBool(V); }
		case EType::String: { FString V; Reader << V; return FScriptValue::MakeString(MoveTemp(V)); }
		case EType::Object: return FScriptValue::MakeObject(ReadInstance());
		case EType::Array:
		case EType::Struct:
		{
			int32 Id = 0;
			bool bFirst = false;
			Reader << Id << bFirst;
			if (!bFirst)
			{
				const FScriptValue* Found = Shared.Find(Id);
				if (!Found) Fail(TEXT("a shared array or struct before its first use"));
				return Found ? *Found : FScriptValue();
			}
			FString Name;
			int32 Num = 0;
			Reader << Name << Num;
			if (Num < 0 || Num > 1000000 || Reader.IsError()) { Fail(TEXT("a bad array or struct")); return FScriptValue(); }
			if (EType(TypeByte) == EType::Array)
			{
				TSharedPtr<FScriptArray> Array = MakeShared<FScriptArray>();
				Array->ElementType = TextName(Name);
				const FScriptValue Value = FScriptValue::MakeArray(Array);
				Shared.Add(Id, Value);
				Array->Items.Reserve(Num);
				for (int32 i = 0; i < Num && bValid; ++i) Array->Items.Add(ReadValue());
				return Value;
			}
			// A struct: made as its type (members at their defaults), then the saved members over them.
			FScriptValue Value = Name.IsEmpty() ? FScriptValue() : VM.NewStruct(FName(*Name));
			if (Value.Type != EType::Struct)
			{
				// Its type is gone: a struct with no definition holds the members (scripts reading it get None).
				TSharedPtr<FScriptStruct> Orphan = MakeShared<FScriptStruct>();
				Value = FScriptValue();
				Value.Type = EType::Struct;
				Value.Struct = Orphan;
			}
			Shared.Add(Id, Value);
			for (int32 i = 0; i < Num && bValid; ++i)
			{
				FScriptValue Member = ReadValue();
				if (Value.Struct->Members.IsValidIndex(i)) Value.Struct->Members[i] = MoveTemp(Member);
				else if (!Value.Struct->Def) Value.Struct->Members.Add(MoveTemp(Member));
			}
			return Value;
		}
		case EType::None: return FScriptValue();
		default: Fail(FString::Printf(TEXT("unknown value type %d"), TypeByte)); return FScriptValue();
		}
	}

	const FScriptFunction* FScriptSaveReader::ReadFunction()
	{
		uint8 KindByte = 0;
		Reader << KindByte;
		const EFunctionKind Kind = EFunctionKind(KindByte);
		if (Kind == EFunctionKind::None) return nullptr;
		FString Class, State, Name;
		Reader << Class << State << Name;
		const FScriptClass* C = Class.IsEmpty() ? nullptr : VM.GetClass(FName(*Class));
		if (!C) return nullptr;
		if (Kind == EFunctionKind::Function)
		{
			const TMap<FName, TUniquePtr<FScriptFunction>>* InState = C->Functions.Find(TextName(State));
			const TUniquePtr<FScriptFunction>* Found = InState ? InState->Find(TextName(Name)) : nullptr;
			return Found ? Found->Get() : nullptr;
		}
		const FScriptClass::FProperty* P = C->Properties.Find(TextName(Name));
		return !P ? nullptr : Kind == EFunctionKind::Getter ? P->Getter.Get() : P->Setter.Get();
	}

	const FOperand* FScriptSaveReader::ReadOperand(const FScriptFunction* F)
	{
		int32 Row = INDEX_NONE, Column = INDEX_NONE;
		Reader << Row << Column;
		if (!F || !F->Operands.IsValidIndex(Row) || !F->Operands[Row].IsValidIndex(Column)) return nullptr;
		return &F->Operands[Row][Column];
	}

	void FScriptSaveReader::ReadVM()
	{
		Reader << VM.Now << VM.GameHours << VM.NextStackId;
		VM.Stacks.Reset();
		VM.Timers.Reset();
		VM.RemoteEvents.Reset();
		VM.CustomEvents.Reset();

		int32 NumStacks = 0;
		Reader << NumStacks;
		for (int32 s = 0; s < NumStacks && bValid && !Reader.IsError(); ++s)
		{
			TUniquePtr<FScriptVM::FStack> S = MakeUnique<FScriptVM::FStack>();
			uint8 Status = 0;
			int32 NumFrames = 0;
			Reader << S->Id << Status << S->WakeAt << S->bWakeOnGameTime << NumFrames;
			S->Status = FScriptVM::FStack::EStatus(Status);
			// A stack loses its place if a script it's in changed (its function is gone): it's dropped.
			bool bBroken = false;
			for (int32 f = 0; f < NumFrames && bValid && !Reader.IsError(); ++f)
			{
				FScriptVM::FFrame Fr;
				Fr.F = ReadFunction();
				Fr.Self = ReadInstance();
				Reader << Fr.PC;
				Fr.Dest = ReadOperand(Fr.F);
				int32 NumLocals = 0;
				Reader << NumLocals;
				for (int32 l = 0; l < NumLocals && bValid; ++l) Fr.Locals.Add(ReadValue());
				bBroken |= !Fr.F || Fr.F->IsNative() || Fr.Locals.Num() != Fr.F->LocalTypes.Num() || Fr.PC < 0 || Fr.PC > Fr.F->Pex->Code.Num();
				S->Frames.Add(MoveTemp(Fr));
			}
			S->PendingDest = ReadOperand(S->Frames.Num() ? S->Frames.Last().F : nullptr);
			if (bBroken || S->Frames.IsEmpty()) continue;
			// A native the host had left pending (a message box): it answers None.
			if (S->Status == FScriptVM::FStack::EStatus::Pending)
			{
				S->Status = FScriptVM::FStack::EStatus::Ready;
				const FOperand* Dest = S->PendingDest;
				S->PendingDest = nullptr;
				if (Dest) VM.Write(S->Frames.Last(), *Dest, FScriptValue());
			}
			VM.Stacks.Add(MoveTemp(S));
		}

		int32 NumTimers = 0;
		Reader << NumTimers;
		for (int32 t = 0; t < NumTimers && bValid && !Reader.IsError(); ++t)
		{
			FScriptVM::FTimer T;
			const TSharedPtr<FScriptInstance> I = ReadInstance();
			Reader << T.Id << T.At << T.bGameTime;
			T.Instance = I;
			if (I) VM.Timers.Add(T);
		}

		for (TArray<FScriptVM::FRegistration>* List : { &VM.RemoteEvents, &VM.CustomEvents })
		{
			int32 Num = 0;
			Reader << Num;
			for (int32 r = 0; r < Num && bValid && !Reader.IsError(); ++r)
			{
				FScriptVM::FRegistration R;
				const TSharedPtr<FScriptGameObject> Source = ReadObject();
				FString Event;
				Reader << Event;
				const TSharedPtr<FScriptInstance> Listener = ReadInstance();
				R.Source = Source;
				R.Event = TextName(Event);
				R.Listener = Listener;
				if (Source && Listener) List->Add(R);
			}
		}
		if (Reader.IsError()) Fail(TEXT("the scripts' stacks are cut short"));
	}

	bool FScriptSaveReader::Finish()
	{
		for (const TSharedPtr<FScriptGameObject>& Object : Objects)
		{
			for (const TSharedPtr<FScriptInstance>& I : Object->Scripts)
			{
				int32 Num = 0;
				Reader << Num;
				if (Num < 0 || Num > 100000 || Reader.IsError()) { Fail(TEXT("the scripts' variables are cut short")); return false; }
				for (int32 v = 0; v < Num && bValid; ++v)
				{
					FScriptValue Value = ReadValue();
					// (A script whose variables changed since the save keeps the ones that still fit.)
					if (I && I->Variables.IsValidIndex(v)) I->Variables[v] = MoveTemp(Value);
				}
			}
		}
		// Scripts the load order no longer has were placeholders; they go now that the indices are read.
		for (const TSharedPtr<FScriptGameObject>& Object : Objects) Object->Scripts.RemoveAll([](const TSharedPtr<FScriptInstance>& I) { return !I; });
		if (Reader.IsError()) Fail(TEXT("the save is cut short"));
		return bValid;
	}
}
