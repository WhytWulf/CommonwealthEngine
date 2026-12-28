// SPDX-License-Identifier: MIT
#include "As3Internal.h"
#include "CEUI/SwfMovie.h"
#include "HAL/IConsoleManager.h"
#include <cmath>

namespace
{
	// Mods' menus often wrap their set-up in try/catch and drop what they catch, so a failure there shows only as a
	// menu that never appears; this lists each caught error with the method that caught it.
	TAutoConsoleVariable<int32> CVarLogCaught(TEXT("ce.UI.LogCaughtErrors"), 0, TEXT("Logs errors that menu scripts catch themselves (try/catch)."));
}

namespace CEUI::As3
{
	namespace
	{
		/** a < b: 1 true, 0 false, -1 undefined (NaN). */
		int32 Compare(FVm& Vm, const FValue& A, const FValue& B)
		{
			if (A.Type == EType::Int && B.Type == EType::Int) return A.I < B.I ? 1 : 0;
			const FValue PA = Vm.ToPrimitive(A, false);
			const FValue PB = Vm.ToPrimitive(B, false);
			if (PA.IsString() && PB.IsString()) return FCString::Strcmp(*PA.S, *PB.S) < 0 ? 1 : 0;
			const double NA = Vm.ToNumber(PA), NB = Vm.ToNumber(PB);
			if (FMath::IsNaN(NA) || FMath::IsNaN(NB)) return -1;
			return NA < NB ? 1 : 0;
		}

		FValue Add(FVm& Vm, const FValue& A, const FValue& B)
		{
			if (A.Type == EType::Int && B.Type == EType::Int) return FValue::Number(double(int64(A.I) + int64(B.I)));
			if (A.IsNumber() && B.IsNumber()) return FValue::Number(A.Num() + B.Num());
			if (A.IsString() && B.IsString()) return FValue::String(A.S + B.S);
			const FValue PA = Vm.ToPrimitive(A), PB = Vm.ToPrimitive(B);
			if (PA.IsString() || PB.IsString()) return FValue::String(Vm.ToString(PA) + Vm.ToString(PB));
			return FValue::Number(Vm.ToNumber(PA) + Vm.ToNumber(PB));
		}
	}

	FValue FVm::FImpl::Interpret(FFunction* Fn, const FValue& ThisIn, TArrayView<const FValue> Args)
	{
		FAbcFile& File = *Fn->Abc;
		const FAbcMethod& Method = File.Methods[Fn->Method];
		if (!File.Bodies.IsValidIndex(Method.Body))
		{
			Vm.ThrowError(TEXT("VerifyError"), FString::Printf(TEXT("Error #1001: %s has no body."), *Fn->Name), 1001);
			return FValue();
		}
		FAbcBody& Body = File.Bodies[Method.Body];
		const uint8* Code = Body.Code.GetData();
		const int32 CodeLen = Body.Code.Num();

		const int32 NumParams = Method.ParamTypes.Num();
		TArray<FValue, TInlineAllocator<16>> Locals;
		Locals.SetNum(FMath::Max(Body.LocalCount, NumParams + 2));
		Locals[0] = ThisIn.IsNullish() && Fn->Scope.Num() ? Fn->Scope[0] : ThisIn;
		for (int32 p = 0; p < NumParams; ++p)
		{
			FValue V;
			if (p < Args.Num()) V = Args[p];
			else
			{
				const int32 FirstOptional = NumParams - Method.Optional.Num();
				if (p >= FirstOptional) V = DefaultValue(File, Method.Optional[p - FirstOptional].Kind, Method.Optional[p - FirstOptional].Index);
			}
			const ESlotType T = TypeOfName(File, Method.ParamTypes[p]);
			Locals[p + 1] = T == ESlotType::Any || T == ESlotType::Object ? (T == ESlotType::Object && V.IsUndefined() ? FValue::Null() : V) : Vm.Coerce(V, T);
		}
		if (Method.Flags & FAbcMethod::NeedRest)
		{
			Locals[NumParams + 1] = FValue::Object(Vm.NewArray(Args.Num() > NumParams ? Args.Slice(NumParams, Args.Num() - NumParams) : TArrayView<const FValue>()));
		}
		else if (Method.Flags & FAbcMethod::NeedArguments)
		{
			FArray* Arguments = Vm.NewArray(Args);
			Arguments->SetDynamic(Vm.Atom(TEXT("callee")), FValue::Object(Fn));
			Locals[NumParams + 1] = FValue::Object(Arguments);
		}

		TArray<FValue, TInlineAllocator<32>> Stack;
		Stack.Reserve(Body.MaxStack + 2);
		struct FScopeEntry { FValue Value; bool bWith = false; };
		TArray<FScopeEntry, TInlineAllocator<8>> Scope;
		int32 Pc = 0;

		auto U8 = [&]() -> uint8 { return Pc < CodeLen ? Code[Pc++] : 0; };
		auto U30 = [&]() -> int32
		{
			uint32 Result = 0;
			for (int32 Shift = 0; Shift < 35; Shift += 7)
			{
				const uint8 B = U8();
				Result |= uint32(B & 0x7F) << Shift;
				if (!(B & 0x80)) break;
			}
			return int32(Result & 0x3FFFFFFF);
		};
		auto S24 = [&]() -> int32
		{
			const uint32 A = U8(), B = U8(), C = U8();
			int32 V = int32(A | (B << 8) | (C << 16));
			if (V & 0x800000) V |= int32(0xFF000000);
			return V;
		};
		auto Pop = [&]() -> FValue { return Stack.Num() ? Stack.Pop(EAllowShrinking::No) : FValue(); };
		auto Push = [&](FValue V) { Stack.Push(MoveTemp(V)); };
		auto PopArgs = [&](int32 Count, TArray<FValue, TInlineAllocator<8>>& Out)
		{
			Count = FMath::Min(Count, Stack.Num());
			Out.SetNum(Count);
			for (int32 i = Count - 1; i >= 0; --i) Out[i] = Pop();
		};
		// A multiname's name with its run-time parts (name on top of the namespace).
		auto ReadName = [&](int32 Index) -> FRuntimeName
		{
			FRuntimeName N;
			if (!File.Multinames.IsValidIndex(Index)) return N;
			const FAbcMultiname& M = File.Multinames[Index];
			N.Name = M.Name;
			N.NsSet = M.NsSet;
			N.bAttribute = M.bAttribute;
			if (M.NeedsRuntimeName())
			{
				N.Key = Pop();
				N.bHasKey = true;
				N.Name = INDEX_NONE;
				if (N.Key.IsString()) N.Name = Vm.Atom(N.Key.S);
				else if (N.Key.Type == EType::Int) N.Name = INDEX_NONE; // (made when needed)
			}
			else if (N.Name != INDEX_NONE)
			{
				N.Key = FValue::String(Vm.AtomText(N.Name));
				N.bHasKey = false;
			}
			if (M.NeedsRuntimeNs())
			{
				const FValue Ns = Pop();
				N.NsSet.Reset();
				N.NsSet.Add(Vm.Namespace(ENs::Public, Ns.IsString() ? Ns.S : FString()));
			}
			return N;
		};
		auto OuterGlobal = [&]() -> FValue
		{
			if (Fn->Scope.Num()) return Fn->Scope[0];
			if (Scope.Num()) return Scope[0].Value;
			return FValue::Object(BuiltinGlobal);
		};
		// The scope object that has a name (findproperty): this function's scopes, then the ones it closed over, then
		// the globals.
		auto FindScope = [&](const FRuntimeName& Name, bool bStrict) -> FValue
		{
			const int32 A = NameAtom(Name);
			auto Has = [&](const FValue& S, bool bWith, bool bLenient) -> bool
			{
				FObject* O = S.AsObject();
				if (!O) return false;
				if (bWith) return HasProperty(S, Name);
				if (O->Traits && O->Traits->Find(Vm, A, Name.NsSet, bLenient)) return true;
				return O->Kind == EKind::Activation && O->FindDynamic(A);
			};
			for (int32 Lenient = 0; Lenient < 2; ++Lenient)
			{
				for (int32 i = Scope.Num() - 1; i >= 0; --i) if (Has(Scope[i].Value, Scope[i].bWith, Lenient != 0)) return Scope[i].Value;
				for (int32 i = Fn->Scope.Num() - 1; i >= 0; --i) if (Has(Fn->Scope[i], false, Lenient != 0)) return Fn->Scope[i];
				if (Lenient == 0)
				{
					if (FObject* G = FindGlobalObject(A, Name.NsSet)) return FValue::Object(G);
					if (Vm.bError) return FValue();
				}
			}
			if (bStrict)
			{
				Vm.ThrowError(TEXT("ReferenceError"), FString::Printf(TEXT("Error #1065: Variable %s is not defined."), *Vm.AtomText(A)), 1065);
				return FValue();
			}
			return OuterGlobal();
		};
		auto Jump = [&](bool bTake)
		{
			const int32 Offset = S24();
			if (bTake) Pc += Offset;
		};
		auto SuperClass = [&]() -> FClass* { return Fn->Declaring ? Fn->Declaring->Super : nullptr; };

		TArray<FValue, TInlineAllocator<8>> CallArgs;
		while (Pc < CodeLen)
		{
			if (++Instructions > InstructionBudget)
			{
				Vm.ThrowError(TEXT("Error"), TEXT("Error #1502: A script has executed for too long."), 1502);
				return FValue();
			}
			const int32 OpStart = Pc;
			const uint8 Op = U8();
			switch (Op)
			{
			case 0x01: case 0x02: case 0x09: case 0xF3: break; // bkpt, nop, label, timestamp
			case 0xEF: U8(); U30(); U8(); U30(); break;         // debug
			case 0xF0: case 0xF1: case 0xF2: U30(); break;      // debugline, debugfile, bkptline
			case 0x03: Vm.Throw(Pop()); break;
			case 0x04: // getsuper
			{
				FRuntimeName N = ReadName(U30());
				const FValue Obj = Pop();
				FClass* Super = SuperClass();
				const FBinding* B = Super ? FindBinding(Super->Instance, N) : nullptr;
				FObject* Holder = Obj.AsObject();
				Push(B ? ReadBinding(Obj, Holder, *B) : GetProperty(Obj, N));
				break;
			}
			case 0x05: // setsuper
			{
				const FValue V = Pop();
				FRuntimeName N = ReadName(U30());
				const FValue Obj = Pop();
				FClass* Super = SuperClass();
				const FBinding* B = Super ? FindBinding(Super->Instance, N) : nullptr;
				if (B) WriteBinding(Obj, Obj.AsObject(), *B, V, false);
				else SetProperty(Obj, N, V);
				break;
			}
			case 0x06: U30(); break; // dxns
			case 0x07: Pop(); break; // dxnslate
			case 0x08: { const int32 R = U30(); if (Locals.IsValidIndex(R)) Locals[R] = FValue(); break; }
			case 0x0C: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, A, B) != 1); break; }   // ifnlt
			case 0x0D: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, B, A) != 0); break; }   // ifnle
			case 0x0E: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, B, A) != 1); break; }   // ifngt
			case 0x0F: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, A, B) != 0); break; }   // ifnge
			case 0x10: Jump(true); break;
			case 0x11: Jump(Vm.ToBoolean(Pop())); break;
			case 0x12: Jump(!Vm.ToBoolean(Pop())); break;
			case 0x13: { const FValue B = Pop(), A = Pop(); Jump(Vm.LooseEquals(A, B)); break; }
			case 0x14: { const FValue B = Pop(), A = Pop(); Jump(!Vm.LooseEquals(A, B)); break; }
			case 0x15: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, A, B) == 1); break; }   // iflt
			case 0x16: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, B, A) == 0); break; }   // ifle
			case 0x17: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, B, A) == 1); break; }   // ifgt
			case 0x18: { const FValue B = Pop(), A = Pop(); Jump(Compare(Vm, A, B) == 0); break; }   // ifge
			case 0x19: { const FValue B = Pop(), A = Pop(); Jump(Vm.StrictEquals(A, B)); break; }
			case 0x1A: { const FValue B = Pop(), A = Pop(); Jump(!Vm.StrictEquals(A, B)); break; }
			case 0x1B: // lookupswitch
			{
				const int32 Base = OpStart;
				const int32 Default = S24();
				const int32 Count = U30();
				TArray<int32, TInlineAllocator<16>> Offsets;
				for (int32 i = 0; i <= Count; ++i) Offsets.Add(S24());
				const int32 Index = Vm.ToInt(Pop());
				Pc = Base + (Index >= 0 && Index <= Count ? Offsets[Index] : Default);
				break;
			}
			case 0x1C: Scope.Add({ Pop(), true }); break;  // pushwith
			case 0x1D: if (Scope.Num()) Scope.Pop(EAllowShrinking::No); break; // popscope
			case 0x1E: { const int32 I = Vm.ToInt(Pop()); const FValue O = Pop(); Push(NameAt(O, I)); break; }  // nextname
			case 0x1F: { const int32 I = Vm.ToInt(Pop()); const FValue O = Pop(); Push(FValue::Int(NextIndex(O, I))); break; } // hasnext
			case 0x20: Push(FValue::Null()); break;
			case 0x21: Push(FValue()); break;
			case 0x23: { const int32 I = Vm.ToInt(Pop()); const FValue O = Pop(); Push(ValueAt(O, I)); break; } // nextvalue
			case 0x24: Push(FValue::Int(int8(U8()))); break;  // pushbyte
			case 0x25: Push(FValue::Int(int16(U30()))); break; // pushshort
			case 0x26: Push(FValue::Bool(true)); break;
			case 0x27: Push(FValue::Bool(false)); break;
			case 0x28: Push(FValue::Number(std::numeric_limits<double>::quiet_NaN())); break;
			case 0x29: Pop(); break;
			case 0x2A: { const FValue V = Stack.Num() ? Stack.Last() : FValue(); Push(V); break; }
			case 0x2B: if (Stack.Num() >= 2) Stack.Swap(Stack.Num() - 1, Stack.Num() - 2); break;
			case 0x2C: { const int32 I = U30(); Push(FValue::String(File.Strings.IsValidIndex(I) ? File.Strings[I] : FString())); break; }
			case 0x2D: { const int32 I = U30(); Push(FValue::Int(File.Ints.IsValidIndex(I) ? File.Ints[I] : 0)); break; }
			case 0x2E: { const int32 I = U30(); Push(FValue::Number(File.UInts.IsValidIndex(I) ? double(File.UInts[I]) : 0.0)); break; }
			case 0x2F: { const int32 I = U30(); Push(FValue::Number(File.Doubles.IsValidIndex(I) ? File.Doubles[I] : 0.0)); break; }
			case 0x30: Scope.Add({ Pop(), false }); break; // pushscope
			case 0x31: { const int32 I = U30(); Push(FValue::String(File.Namespaces.IsValidIndex(I) ? Vm.NamespaceUri(File.Namespaces[I]) : FString())); break; }
			case 0x32: // hasnext2
			{
				const int32 ObjReg = U30(), IndexReg = U30();
				const int32 Next = NextIndex(Locals[ObjReg], Vm.ToInt(Locals[IndexReg]));
				Locals[IndexReg] = FValue::Int(Next);
				if (Next == 0) Locals[ObjReg] = FValue::Null();
				Push(FValue::Bool(Next != 0));
				break;
			}
			case 0x40: // newfunction
			{
				const int32 Index = U30();
				FFunction* F = Vm.New<FFunction>(Vm.FunctionClass);
				F->Abc = &File;
				F->Method = Index;
				F->Scope = Fn->Scope;
				for (const FScopeEntry& S : Scope) F->Scope.Add(S.Value);
				F->Declaring = Fn->Declaring;
				F->Name = File.Methods.IsValidIndex(Index) && !File.Methods[Index].Name.IsEmpty() ? File.Methods[Index].Name : FString(TEXT("<closure>"));
				Push(FValue::Object(F));
				break;
			}
			case 0x41: // call
			{
				PopArgs(U30(), CallArgs);
				const FValue Receiver = Pop();
				const FValue Function = Pop();
				Push(Vm.Call(Function, Receiver, CallArgs));
				break;
			}
			case 0x42: // construct
			{
				PopArgs(U30(), CallArgs);
				const FValue C = Pop();
				Push(Vm.Construct(C, CallArgs));
				break;
			}
			case 0x43: // callmethod (dispatch ids aren't kept)
			{
				U30(); U30();
				Vm.ThrowError(TEXT("VerifyError"), TEXT("callmethod isn't supported."));
				break;
			}
			case 0x44: // callstatic
			{
				const int32 Index = U30();
				PopArgs(U30(), CallArgs);
				const FValue Receiver = Pop();
				FFunction* F = Vm.New<FFunction>(Vm.FunctionClass);
				F->Abc = &File;
				F->Method = Index;
				F->Scope = Fn->Scope;
				F->Declaring = Fn->Declaring;
				Push(Invoke(F, Receiver, CallArgs));
				break;
			}
			case 0x45: case 0x4E: // callsuper, callsupervoid
			{
				const int32 Index = U30();
				const int32 Count = U30();
				PopArgs(Count, CallArgs);
				FRuntimeName N = ReadName(Index);
				const FValue Receiver = Pop();
				FClass* Super = SuperClass();
				const FBinding* B = Super ? FindBinding(Super->Instance, N) : nullptr;
				FValue R;
				if (B && B->Kind == EBind::Method && B->Method) R = Invoke(B->Method, Receiver, CallArgs);
				else if (B) { const FValue F = ReadBinding(Receiver, Receiver.AsObject(), *B); if (!Vm.bError) R = CallValue(F, Receiver, CallArgs, N); }
				else Vm.ThrowError(TEXT("ReferenceError"), FString::Printf(TEXT("Error #1070: Method %s not found on super."), *Vm.AtomText(NameAtom(N))), 1070);
				if (Op == 0x45) Push(R);
				break;
			}
			case 0x46: case 0x4C: case 0x4F: // callproperty, callproplex, callpropvoid
			{
				const int32 Index = U30();
				const int32 Count = U30();
				PopArgs(Count, CallArgs);
				FRuntimeName N = ReadName(Index);
				const FValue Obj = Pop();
				const FValue R = CallProperty(Obj, N, CallArgs, Op == 0x4C);
				if (Op != 0x4F) Push(R);
				break;
			}
			case 0x47: return FValue();
			case 0x48: return Pop();
			case 0x49: // constructsuper
			{
				PopArgs(U30(), CallArgs);
				const FValue Obj = Pop();
				FClass* Super = SuperClass();
				if (Super && Super->Init) Invoke(Super->Init, Obj, CallArgs, Super);
				break;
			}
			case 0x4A: // constructprop
			{
				const int32 Index = U30();
				PopArgs(U30(), CallArgs);
				FRuntimeName N = ReadName(Index);
				const FValue Obj = Pop();
				Push(ConstructProperty(Obj, N, CallArgs));
				break;
			}
			case 0x53: // applytype
			{
				PopArgs(U30(), CallArgs);
				const FValue Base = Pop();
				FObject* B = Base.AsObject();
				if (B == Vm.VectorClass)
				{
					FObject* P = CallArgs.Num() ? CallArgs[0].AsObject() : nullptr;
					Push(FValue::Object(Vm.VectorFor(P && P->Kind == EKind::Class ? static_cast<FClass*>(P) : nullptr)));
				}
				else Push(Base);
				break;
			}
			case 0x55: // newobject
			{
				const int32 Count = U30();
				TArray<FValue, TInlineAllocator<16>> Pairs;
				Pairs.SetNum(FMath::Min(Count * 2, Stack.Num()));
				for (int32 i = Pairs.Num() - 1; i >= 0; --i) Pairs[i] = Pop();
				FObject* O = Vm.NewObject();
				for (int32 i = 0; i + 1 < Pairs.Num(); i += 2) O->SetDynamic(Vm.Atom(Vm.ToString(Pairs[i])), Pairs[i + 1]);
				Push(FValue::Object(O));
				break;
			}
			case 0x56: // newarray
			{
				PopArgs(U30(), CallArgs);
				Push(FValue::Object(Vm.NewArray(CallArgs)));
				break;
			}
			case 0x57: // newactivation
			{
				if (!Body.ActivationTraits)
				{
					Body.ActivationTraits = NewTraits(nullptr);
					ApplyTraits(File, Body.Traits, *Body.ActivationTraits, Fn->Scope, nullptr, false, nullptr);
				}
				FActivation* A = Vm.New<FActivation>(Vm.ObjectClass);
				A->Traits = Body.ActivationTraits;
				A->Slots = Body.ActivationTraits->SlotDefaults;
				Push(FValue::Object(A));
				break;
			}
			case 0x58: // newclass
			{
				const int32 Index = U30();
				const FValue Base = Pop();
				FObject* B = Base.AsObject();
				TArray<FValue> Outer = Fn->Scope;
				for (const FScopeEntry& S : Scope) Outer.Add(S.Value);
				FClass* C = NewClass(File, Index, B && B->Kind == EKind::Class ? static_cast<FClass*>(B) : nullptr, Outer);
				Push(FValue::Object(C));
				break;
			}
			case 0x59: // getdescendants (E4X)
			{
				const FRuntimeName N = ReadName(U30());
				const FValue O = Pop();
				if (Xml::Is(O.AsObject())) Push(Xml::Descendants(Vm, O.AsObject(), N));
				else Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1016: Descendants operator (..) not supported on type %s."), *Vm.TypeOf(O)), 1016);
				break;
			}
			case 0x5A: // newcatch
			{
				const int32 Index = U30();
				FActivation* A = Vm.New<FActivation>(Vm.ObjectClass);
				A->Traits = NewTraits(nullptr);
				if (Body.Exceptions.IsValidIndex(Index) && Body.Exceptions[Index].VarName)
				{
					const FAbcMultiname& M = File.Multinames[Body.Exceptions[Index].VarName];
					FBinding& B = A->Traits->Add(M.Name, M.NsSet.Num() ? M.NsSet[0] : Vm.PublicNs);
					B.Kind = EBind::Slot;
					B.Slot = A->Traits->SlotDefaults.Add(FValue());
					A->Traits->SlotTypes.Add(ESlotType::Any);
				}
				A->Slots = A->Traits->SlotDefaults;
				Push(FValue::Object(A));
				break;
			}
			case 0x5D: case 0x5E: { FRuntimeName N = ReadName(U30()); Push(FindScope(N, Op == 0x5D)); break; } // findpropstrict, findproperty
			case 0x5F: // finddef
			{
				FRuntimeName N = ReadName(U30());
				FObject* G = FindGlobalObject(NameAtom(N), N.NsSet);
				Push(G ? FValue::Object(G) : OuterGlobal());
				break;
			}
			case 0x60: // getlex
			{
				FRuntimeName N = ReadName(U30());
				const FValue Obj = FindScope(N, true);
				if (!Vm.bError) Push(GetProperty(Obj, N));
				break;
			}
			case 0x61: case 0x68: // setproperty, initproperty
			{
				const int32 Index = U30();
				const FValue V = Pop();
				FRuntimeName N = ReadName(Index);
				const FValue Obj = Pop();
				SetProperty(Obj, N, V, Op == 0x68);
				break;
			}
			case 0x62: { const int32 R = U30(); Push(Locals.IsValidIndex(R) ? Locals[R] : FValue()); break; }
			case 0x63: { const int32 R = U30(); if (Locals.IsValidIndex(R)) Locals[R] = Pop(); else Pop(); break; }
			case 0x64: Push(OuterGlobal()); break; // getglobalscope
			case 0x65: { const int32 I = U30(); Push(Scope.IsValidIndex(I) ? Scope[I].Value : FValue()); break; } // getscopeobject
			case 0x66: // getproperty
			{
				FRuntimeName N = ReadName(U30());
				const FValue Obj = Pop();
				Push(GetProperty(Obj, N));
				break;
			}
			case 0x6A: // deleteproperty
			{
				FRuntimeName N = ReadName(U30());
				const FValue Obj = Pop();
				Push(FValue::Bool(DeleteProperty(Obj, N)));
				break;
			}
			case 0x6C: // getslot
			{
				const int32 S = U30() - 1;
				const FValue Obj = Pop();
				FObject* O = Obj.AsObject();
				if (!O) { Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1009: getslot on a null object."), 1009); break; }
				Push(O->Slots.IsValidIndex(S) ? O->Slots[S] : FValue());
				break;
			}
			case 0x6D: // setslot
			{
				const int32 S = U30() - 1;
				const FValue V = Pop();
				const FValue Obj = Pop();
				FObject* O = Obj.AsObject();
				if (!O) { Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1009: setslot on a null object."), 1009); break; }
				if (O->Slots.IsValidIndex(S))
				{
					const ESlotType T = O->Traits && O->Traits->SlotTypes.IsValidIndex(S) ? O->Traits->SlotTypes[S] : ESlotType::Any;
					O->Slots[S] = Vm.Coerce(V, T);
				}
				break;
			}
			case 0x6E: { const int32 S = U30() - 1; FObject* G = OuterGlobal().AsObject(); Push(G && G->Slots.IsValidIndex(S) ? G->Slots[S] : FValue()); break; }
			case 0x6F: { const int32 S = U30() - 1; const FValue V = Pop(); FObject* G = OuterGlobal().AsObject(); if (G && G->Slots.IsValidIndex(S)) G->Slots[S] = V; break; }
			case 0x70: Push(FValue::String(Vm.ToString(Pop()))); break;           // convert_s
			case 0x71: case 0x72: // esc_xelem, esc_xattr
			{
				const FValue X = Pop();
				if (Op == 0x71 && Xml::Is(X.AsObject())) Push(FValue::String(Xml::ToXmlString(Vm, X.AsObject())));
				else Push(FValue::String(Xml::Escape(Vm.ToString(X), Op == 0x72)));
				break;
			}
			case 0x73: case 0x83: Push(FValue::Int(Vm.ToInt(Pop()))); break;
			case 0x74: case 0x88: Push(FValue::Number(double(Vm.ToUInt(Pop())))); break;
			case 0x75: case 0x84: Push(FValue::Number(Vm.ToNumber(Pop()))); break;
			case 0x76: case 0x81: Push(FValue::Bool(Vm.ToBoolean(Pop()))); break;
			case 0x77: // convert_o
			{
				const FValue V = Pop();
				if (V.IsNullish()) Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1009: Cannot convert null to an object."), 1009);
				Push(V);
				break;
			}
			case 0x78: // checkfilter
				if (Stack.Num() && !Xml::Is(Stack.Last().AsObject()))
				{
					Vm.ThrowError(TEXT("TypeError"), TEXT("Error #1123: Filter operator not supported on this type."), 1123);
				}
				break;
			case 0x80: // coerce
			{
				const int32 Index = U30();
				const FValue V = Pop();
				const ESlotType T = TypeOfName(File, Index);
				if (T != ESlotType::Object) { Push(Vm.Coerce(V, T)); break; }
				if (V.IsNullish()) { Push(FValue::Null()); break; }
				// (Not checked against the type: the builtins don't model every class a script may name.)
				Push(V);
				break;
			}
			case 0x82: break; // coerce_a
			case 0x85: { const FValue V = Pop(); Push(V.IsNullish() ? FValue::Null() : FValue::String(Vm.ToString(V))); break; }
			case 0x86: // astype
			{
				FClass* T = ResolveType(File, U30());
				const FValue V = Pop();
				Push(Vm.IsType(V, T) ? V : FValue::Null());
				break;
			}
			case 0x87: // astypelate
			{
				const FValue TV = Pop();
				const FValue V = Pop();
				FObject* T = TV.AsObject();
				Push(T && T->Kind == EKind::Class ? (Vm.IsType(V, static_cast<FClass*>(T)) ? V : FValue::Null()) : V);
				break;
			}
			case 0x89: { const FValue V = Pop(); Push(V.IsUndefined() ? FValue::Null() : V); break; } // coerce_o
			case 0x90: Push(FValue::Number(-Vm.ToNumber(Pop()))); break;
			case 0x91: Push(FValue::Number(Vm.ToNumber(Pop()) + 1)); break;
			case 0x92: { const int32 R = U30(); Locals[R] = FValue::Number(Vm.ToNumber(Locals[R]) + 1); break; }
			case 0x93: Push(FValue::Number(Vm.ToNumber(Pop()) - 1)); break;
			case 0x94: { const int32 R = U30(); Locals[R] = FValue::Number(Vm.ToNumber(Locals[R]) - 1); break; }
			case 0x95: Push(FValue::String(Vm.TypeOf(Pop()))); break;
			case 0x96: Push(FValue::Bool(!Vm.ToBoolean(Pop()))); break;
			case 0x97: Push(FValue::Int(~Vm.ToInt(Pop()))); break;
			case 0xA0: { const FValue B = Pop(), A = Pop(); Push(Add(Vm, A, B)); break; }
			case 0xA1: { const FValue B = Pop(), A = Pop(); Push(FValue::Number(Vm.ToNumber(A) - Vm.ToNumber(B))); break; }
			case 0xA2: { const FValue B = Pop(), A = Pop(); Push(FValue::Number(Vm.ToNumber(A) * Vm.ToNumber(B))); break; }
			case 0xA3: { const FValue B = Pop(), A = Pop(); Push(FValue::Number(Vm.ToNumber(A) / Vm.ToNumber(B))); break; }
			case 0xA4: { const FValue B = Pop(), A = Pop(); Push(FValue::Number(std::fmod(Vm.ToNumber(A), Vm.ToNumber(B)))); break; }
			case 0xA5: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(int32(uint32(Vm.ToInt(A)) << (Vm.ToUInt(B) & 31)))); break; }
			case 0xA6: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(Vm.ToInt(A) >> (Vm.ToUInt(B) & 31))); break; }
			case 0xA7: { const FValue B = Pop(), A = Pop(); Push(FValue::Number(double(Vm.ToUInt(A) >> (Vm.ToUInt(B) & 31)))); break; }
			case 0xA8: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(Vm.ToInt(A) & Vm.ToInt(B))); break; }
			case 0xA9: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(Vm.ToInt(A) | Vm.ToInt(B))); break; }
			case 0xAA: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(Vm.ToInt(A) ^ Vm.ToInt(B))); break; }
			case 0xAB: { const FValue B = Pop(), A = Pop(); Push(FValue::Bool(Vm.LooseEquals(A, B))); break; }
			case 0xAC: { const FValue B = Pop(), A = Pop(); Push(FValue::Bool(Vm.StrictEquals(A, B))); break; }
			case 0xAD: { const FValue B = Pop(), A = Pop(); Push(FValue::Bool(Compare(Vm, A, B) == 1)); break; }
			case 0xAE: { const FValue B = Pop(), A = Pop(); Push(FValue::Bool(Compare(Vm, B, A) == 0)); break; }
			case 0xAF: { const FValue B = Pop(), A = Pop(); Push(FValue::Bool(Compare(Vm, B, A) == 1)); break; }
			case 0xB0: { const FValue B = Pop(), A = Pop(); Push(FValue::Bool(Compare(Vm, A, B) == 0)); break; }
			case 0xB1: // instanceof
			{
				const FValue T = Pop(), V = Pop();
				FObject* C = T.AsObject();
				Push(FValue::Bool(C && C->Kind == EKind::Class && Vm.IsType(V, static_cast<FClass*>(C)) && !V.IsNullish()));
				break;
			}
			case 0xB2: { FClass* T = ResolveType(File, U30()); const FValue V = Pop(); Push(FValue::Bool(Vm.IsType(V, T))); break; }
			case 0xB3: // istypelate
			{
				const FValue T = Pop(), V = Pop();
				FObject* C = T.AsObject();
				Push(FValue::Bool(C && C->Kind == EKind::Class && Vm.IsType(V, static_cast<FClass*>(C))));
				break;
			}
			case 0xB4: // in
			{
				const FValue Obj = Pop();
				const FValue Key = Pop();
				FRuntimeName N;
				N.Key = Key;
				N.bHasKey = true;
				N.Name = Key.IsObject() ? INDEX_NONE : Vm.Atom(Vm.ToString(Key));
				N.NsSet.Add(Vm.PublicNs);
				Push(FValue::Bool(HasProperty(Obj, N)));
				break;
			}
			case 0xC0: Push(FValue::Int(Vm.ToInt(Pop()) + 1)); break;
			case 0xC1: Push(FValue::Int(Vm.ToInt(Pop()) - 1)); break;
			case 0xC2: { const int32 R = U30(); Locals[R] = FValue::Int(Vm.ToInt(Locals[R]) + 1); break; }
			case 0xC3: { const int32 R = U30(); Locals[R] = FValue::Int(Vm.ToInt(Locals[R]) - 1); break; }
			case 0xC4: Push(FValue::Int(-Vm.ToInt(Pop()))); break;
			case 0xC5: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(Vm.ToInt(A) + Vm.ToInt(B))); break; }
			case 0xC6: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(Vm.ToInt(A) - Vm.ToInt(B))); break; }
			case 0xC7: { const FValue B = Pop(), A = Pop(); Push(FValue::Int(Vm.ToInt(A) * Vm.ToInt(B))); break; }
			case 0xD0: case 0xD1: case 0xD2: case 0xD3: Push(Locals[Op - 0xD0]); break;
			case 0xD4: case 0xD5: case 0xD6: case 0xD7: Locals[Op - 0xD4] = Pop(); break;
			case 0x50: Push(FValue::Int((Vm.ToInt(Pop()) & 1) ? -1 : 0)); break;       // sxi1
			case 0x51: Push(FValue::Int(int8(Vm.ToInt(Pop())))); break;                 // sxi8
			case 0x52: Push(FValue::Int(int16(Vm.ToInt(Pop())))); break;                // sxi16
			default:
				Vm.ThrowError(TEXT("VerifyError"), FString::Printf(TEXT("Error #1011: unsupported instruction 0x%02x in %s."), Op, *Fn->Name), 1011);
				break;
			}

			if (Vm.bError)
			{
				// A handler in this method that covers where it was thrown takes it.
				const FValue Thrown = Vm.Error.Value;
				const FAbcException* Handler = nullptr;
				for (const FAbcException& E : Body.Exceptions)
				{
					if (OpStart < E.From || OpStart >= E.To) continue;
					if (E.Type == 0) { Handler = &E; break; }
					Vm.bError = false; // (resolving the type may run a script's init)
					FClass* T = ResolveType(File, E.Type);
					Vm.bError = true;
					if (Vm.IsType(Thrown, T)) { Handler = &E; break; }
				}
				if (!Handler) return FValue();
				if (CVarLogCaught.GetValueOnGameThread()) UE_LOG(LogCEUI, Log, TEXT("AS3: %s caught: %s"), *Fn->Name, *Vm.Error.Message);
				Vm.TakeError();
				Stack.Reset();
				Scope.Reset();
				Push(Thrown);
				Pc = Handler->Target;
			}
		}
		return FValue();
	}
}
