// SPDX-License-Identifier: MIT
#include "As3Internal.h"
#include "HAL/PlatformTime.h"
#include <cmath>

namespace CEUI::As3
{
	// ------------------------------------------------------------------------------------------------ values

	FValue FValue::Number(double In)
	{
		FValue V;
		if (In >= -2147483648.0 && In <= 2147483647.0 && double(int32(In)) == In && !(In == 0.0 && std::signbit(In)))
		{
			V.Type = EType::Int;
			V.I = int32(In);
		}
		else
		{
			V.Type = EType::Number;
			V.D = In;
		}
		return V;
	}

	// ------------------------------------------------------------------------------------------------ traits

	const FBinding* FTraits::Find(const FVm& Vm, int32 Name, TConstArrayView<int32> NsSet, bool bLenient) const
	{
		const TArray<FBinding, TInlineAllocator<1>>* List = Bindings.Find(Name);
		if (!List) return nullptr;
		for (const int32 Ns : NsSet)
		{
			for (const FBinding& B : *List) if (B.Ns == Ns) return &B;
		}
		if (!bLenient) return nullptr;
		const FBinding* Best = nullptr;
		for (const FBinding& B : *List)
		{
			const ENs Kind = Vm.NamespaceKind(B.Ns);
			if (Kind == ENs::Private) continue;
			if (Kind == ENs::Public) return &B;
			if (!Best) Best = &B;
		}
		return Best;
	}

	FBinding* FTraits::FindExact(int32 Name, int32 Ns)
	{
		TArray<FBinding, TInlineAllocator<1>>* List = Bindings.Find(Name);
		if (!List) return nullptr;
		for (FBinding& B : *List) if (B.Ns == Ns) return &B;
		return nullptr;
	}

	FBinding& FTraits::Add(int32 Name, int32 Ns)
	{
		if (FBinding* Existing = FindExact(Name, Ns)) return *Existing;
		FBinding& B = Bindings.FindOrAdd(Name).AddDefaulted_GetRef();
		B.Ns = Ns;
		return B;
	}

	// ------------------------------------------------------------------------------------------------ objects

	FValue* FObject::FindDynamic(int32 Name)
	{
		const int32* Index = DynamicIndex.Find(Name);
		return Index ? &Dynamic[*Index].Value : nullptr;
	}

	void FObject::SetDynamic(int32 Name, const FValue& Value)
	{
		if (const int32* Index = DynamicIndex.Find(Name))
		{
			Dynamic[*Index].Value = Value;
			return;
		}
		DynamicIndex.Add(Name, Dynamic.Num());
		Dynamic.Emplace(Name, Value);
	}

	bool FObject::DeleteDynamic(int32 Name)
	{
		int32 Index;
		if (!DynamicIndex.RemoveAndCopyValue(Name, Index)) return false;
		Dynamic.RemoveAt(Index);
		for (TPair<int32, int32>& E : DynamicIndex) if (E.Value > Index) --E.Value;
		return true;
	}

	void FObject::MarkChildren(FVm& Vm)
	{
		Vm.Mark(Class);
		for (const FValue& V : Slots) Vm.Mark(V);
		for (const TPair<int32, FValue>& E : Dynamic) Vm.Mark(E.Value);
	}

	void FArray::MarkChildren(FVm& Vm)
	{
		FObject::MarkChildren(Vm);
		for (const FValue& V : Items) Vm.Mark(V);
	}

	void FFunction::MarkChildren(FVm& Vm)
	{
		FObject::MarkChildren(Vm);
		for (const FValue& V : Scope) Vm.Mark(V);
		Vm.Mark(Declaring);
		Vm.Mark(BoundThis);
		Vm.Mark(Unbound);
	}

	namespace
	{
		void MarkTraits(FVm& Vm, const FTraits* Traits)
		{
			if (!Traits) return;
			for (const auto& E : Traits->Bindings)
			{
				for (const FBinding& B : E.Value)
				{
					Vm.Mark(B.Method);
					Vm.Mark(B.Getter);
					Vm.Mark(B.Setter);
				}
			}
			for (const FValue& V : Traits->SlotDefaults) Vm.Mark(V);
		}
	}

	void FClass::MarkChildren(FVm& Vm)
	{
		FObject::MarkChildren(Vm);
		Vm.Mark(Super);
		Vm.Mark(Prototype);
		Vm.Mark(Init);
		Vm.Mark(Call);
		Vm.Mark(VectorOf);
		for (FClass* I : Interfaces) Vm.Mark(I);
		for (const FValue& V : Scope) Vm.Mark(V);
		MarkTraits(Vm, Instance);
		MarkTraits(Vm, Traits);
	}

	void FDispatcher::MarkChildren(FVm& Vm)
	{
		FObject::MarkChildren(Vm);
		for (const auto& E : Listeners) for (const FListener& L : E.Value) Vm.Mark(L.Function);
	}

	void FNativeObject::MarkChildren(FVm& Vm)
	{
		FDispatcher::MarkChildren(Vm);
		for (const FValue& V : Refs) Vm.Mark(V);
	}

	bool FClass::IsSubclassOf(const FClass* Other) const
	{
		for (const FClass* C = this; C; C = C->Super) if (C == Other) return true;
		return false;
	}

	bool FClass::Implements(const FClass* Interface) const
	{
		for (const FClass* C = this; C; C = C->Super)
		{
			for (const FClass* I : C->Interfaces)
			{
				if (I == Interface || (I && I->Implements(Interface))) return true;
			}
		}
		return false;
	}

	FString FDictionary::PrimitiveKey(FVm& Vm, const FValue& Key)
	{
		// Numbers and their strings are one key (as AS3 does for non-object keys).
		switch (Key.Type)
		{
		case EType::Boolean: return Key.B ? TEXT("b:true") : TEXT("b:false");
		case EType::Undefined: return TEXT("u:");
		case EType::Null: return TEXT("n:");
		default: return TEXT("s:") + Vm.ToString(Key);
		}
	}

	FValue* FDictionary::Find(FVm& Vm, const FValue& Key)
	{
		const int32* Index = Key.IsObject() ? ByObject.Find(Key.O) : ByString.Find(PrimitiveKey(Vm, Key));
		return Index ? &Entries[*Index].Value : nullptr;
	}

	void FDictionary::Set(FVm& Vm, const FValue& Key, const FValue& Value)
	{
		if (FValue* Existing = Find(Vm, Key)) { *Existing = Value; return; }
		const int32 Index = Entries.Num();
		Entries.Emplace(Key, Value);
		Removed.Add(false);
		if (Key.IsObject()) ByObject.Add(Key.O, Index);
		else ByString.Add(PrimitiveKey(Vm, Key), Index);
	}

	bool FDictionary::Remove(FVm& Vm, const FValue& Key)
	{
		int32 Index;
		const bool bFound = Key.IsObject() ? ByObject.RemoveAndCopyValue(Key.O, Index) : ByString.RemoveAndCopyValue(PrimitiveKey(Vm, Key), Index);
		if (!bFound) return false;
		Removed[Index] = true;
		Entries[Index] = TPair<FValue, FValue>(FValue(), FValue());
		return true;
	}

	void FDictionary::MarkChildren(FVm& Vm)
	{
		FObject::MarkChildren(Vm);
		for (const TPair<FValue, FValue>& E : Entries)
		{
			Vm.Mark(E.Key);
			Vm.Mark(E.Value);
		}
	}

	bool FRuntimeName::IsIndex(uint32& Out) const
	{
		if (!bHasKey) return false;
		if (Key.Type == EType::Int && Key.I >= 0) { Out = uint32(Key.I); return true; }
		if (Key.Type == EType::Number && Key.D >= 0.0 && Key.D < 4294967295.0 && double(uint32(Key.D)) == Key.D) { Out = uint32(Key.D); return true; }
		if (Key.Type == EType::String && !Key.S.IsEmpty() && Key.S.Len() <= 10)
		{
			uint64 V = 0;
			for (TCHAR C : Key.S)
			{
				if (C < '0' || C > '9') return false;
				V = V * 10 + (C - '0');
			}
			if (Key.S.Len() > 1 && Key.S[0] == '0') return false;
			if (V >= 4294967295ull) return false;
			Out = uint32(V);
			return true;
		}
		return false;
	}

	// ------------------------------------------------------------------------------------------------ the VM

	FVm::FVm()
	{
		StartTime = FPlatformTime::Seconds();
		ImplPtr = MakeUnique<FImpl>(*this);
		Atom(TEXT(""));
		NamespaceInfo.Add({ ENs::Public, FString() }); // 0: any / public
		NamespaceIndex.Add(TEXT("0:"), 0);
		PublicNs = 0;
		As3Ns = Namespace(ENs::Public, TEXT("http://adobe.com/AS3/2006/builtin"));
		ImplPtr->DefineBuiltins();
	}

	FVm::~FVm()
	{
		for (FObject* Obj : Objects) delete Obj;
		Objects.Reset();
	}

	FVm::FImpl::~FImpl() = default;

	FTraits* FVm::FImpl::NewTraits(FTraits* Base)
	{
		TUniquePtr<FTraits>& T = AllTraits.Add_GetRef(MakeUnique<FTraits>());
		if (Base)
		{
			T->Bindings = Base->Bindings;
			T->SlotDefaults = Base->SlotDefaults;
			T->SlotTypes = Base->SlotTypes;
		}
		T->Base = Base;
		return T.Get();
	}

	int32 FVm::Atom(FStringView Text)
	{
		const FString Key(Text);
		if (const int32* Found = AtomIndex.Find(Key)) return *Found;
		const int32 Index = Atoms.Add(Key);
		AtomIndex.Add(Key, Index);
		return Index;
	}

	int32 FVm::Namespace(ENs Kind, const FString& Uri)
	{
		const FString Key = FString::Printf(TEXT("%d:%s"), int32(Kind), *Uri);
		if (const int32* Found = NamespaceIndex.Find(Key)) return *Found;
		const int32 Index = NamespaceInfo.Add({ Kind, Uri });
		NamespaceIndex.Add(Key, Index);
		return Index;
	}

	int32 FVm::UniqueNamespace(ENs Kind, const FString& Uri)
	{
		return NamespaceInfo.Add({ Kind, Uri });
	}

	int32 FVm::GetTimer() const
	{
		return int32((FPlatformTime::Seconds() - StartTime) * 1000.0);
	}

	void FVm::Adopt(FObject* Obj, FClass* InClass)
	{
		Obj->Class = InClass;
		if (InClass && InClass->Instance)
		{
			Obj->Traits = InClass->Instance;
			Obj->Slots = InClass->Instance->SlotDefaults;
		}
		Objects.Add(Obj);
		++Allocated;
	}

	FObject* FVm::NewObject()
	{
		return New<FObject>(ObjectClass);
	}

	FArray* FVm::NewArray(TArrayView<const FValue> Items)
	{
		FArray* A = New<FArray>(ArrayClass);
		A->Items = TArray<FValue>(Items.GetData(), Items.Num());
		return A;
	}

	FFunction* FVm::NewNative(const FString& Name, FNative Native)
	{
		FFunction* F = New<FFunction>(FunctionClass);
		F->Native = MoveTemp(Native);
		F->Name = Name;
		return F;
	}

	FFunction* FVm::Bind(FFunction* Method, const FValue& This)
	{
		FFunction* F = New<FFunction>(FunctionClass);
		F->Abc = Method->Abc;
		F->Method = Method->Method;
		F->Native = Method->Native;
		F->Scope = Method->Scope;
		F->Declaring = Method->Declaring;
		F->Name = Method->Name;
		F->bBound = true;
		F->BoundThis = This;
		F->Unbound = Method->Unbound ? Method->Unbound : Method;
		return F;
	}

	void FVm::Unroot(FObject* Obj)
	{
		if (int32* Count = Rooted.Find(Obj))
		{
			if (--*Count <= 0) Rooted.Remove(Obj);
		}
	}

	namespace { TArray<FObject*> GGray; }

	void FVm::Mark(FObject* Obj)
	{
		if (!Obj || Obj->bMarked) return;
		Obj->bMarked = true;
		GGray.Add(Obj);
	}

	void FVm::Collect(TFunction<void(FVm&)> MarkHost)
	{
		if (Depth > 0) return;
		GGray.Reset();
		for (const TPair<FObject*, int32>& R : Rooted) Mark(R.Key);
		FImpl& I = *ImplPtr;
		Mark(I.BuiltinGlobal);
		for (const TUniquePtr<FAbcFile>& F : I.Files)
		{
			for (const FAbcScript& S : F->Scripts) Mark(S.Global);
			for (FClass* C : F->ClassObjects) Mark(C);
		}
		for (const TPair<FClass*, FClass*>& V : I.Vectors) { Mark(V.Key); Mark(V.Value); }
		for (TUniquePtr<FTraits>& T : I.AllTraits) MarkTraits(*this, T.Get());
		Mark(Error.Value);
		if (MarkHost) MarkHost(*this);
		while (GGray.Num())
		{
			FObject* Obj = GGray.Pop(EAllowShrinking::No);
			Obj->MarkChildren(*this);
		}
		int32 Write = 0;
		for (int32 Read = 0; Read < Objects.Num(); ++Read)
		{
			FObject* Obj = Objects[Read];
			if (Obj->bMarked)
			{
				Obj->bMarked = false;
				Objects[Write++] = Obj;
			}
			else
			{
				delete Obj;
			}
		}
		Objects.SetNum(Write);
		Allocated = 0;
	}

	// ------------------------------------------------------------------------------------------------ errors

	void FVm::Throw(const FValue& Value)
	{
		// The message first (reading it may run scripts), then the error is pending.
		FString Message;
		FObject* Obj = Value.AsObject();
		bError = false;
		if (Obj && Obj->Kind == EKind::Error) Message = ToString(Get(Value, TEXT("name"))) + TEXT(": ") + ToString(Get(Value, TEXT("message")));
		else Message = ToString(Value);
		bError = true;
		Error.Value = Value;
		Error.Message = Message;
		Error.Stack.Reset();
		for (int32 i = ImplPtr->CallStack.Num() - 1; i >= 0; --i)
		{
			const FFunction* F = ImplPtr->CallStack[i];
			Error.Stack += TEXT("\n\tat ") + (F && !F->Name.IsEmpty() ? F->Name : FString(TEXT("<anonymous>")));
		}
	}

	FString FVm::DescribeCallStack() const
	{
		FString Out;
		for (int32 i = ImplPtr->CallStack.Num() - 1; i >= 0; --i)
		{
			const FFunction* F = ImplPtr->CallStack[i];
			Out += TEXT(" < ") + (F && !F->Name.IsEmpty() ? F->Name : FString(TEXT("<anonymous>")));
		}
		return Out;
	}

	void FVm::ThrowError(const TCHAR* ClassName, const FString& Message, int32 Id)
	{
		if (bError) return;
		FObject* E = ImplPtr->NewError(ClassName, Message, Id);
		Throw(FValue::Object(E));
		if (Error.Message.IsEmpty()) Error.Message = FString(ClassName) + TEXT(": ") + Message;
	}

	FScriptError FVm::TakeError()
	{
		FScriptError Out = MoveTemp(Error);
		Error = FScriptError();
		bError = false;
		return Out;
	}

	bool FVm::ReportError(const TCHAR* Context)
	{
		if (!bError) return false;
		const FScriptError E = TakeError();
		if (Host.Warn) Host.Warn(FString::Printf(TEXT("%s: %s%s"), Context, *E.Message, *E.Stack));
		return true;
	}

	// ------------------------------------------------------------------------------------------------ conversions

	FString FVm::NumberToString(double D, int32 Radix)
	{
		if (FMath::IsNaN(D)) return TEXT("NaN");
		if (!FMath::IsFinite(D)) return D > 0 ? TEXT("Infinity") : TEXT("-Infinity");
		if (D == 0.0) return TEXT("0");
		if (Radix != 10 && Radix >= 2 && Radix <= 36)
		{
			const bool bNeg = D < 0;
			double V = FMath::Abs(D);
			double IntPart = FMath::FloorToDouble(V);
			FString Digits;
			if (IntPart == 0) Digits = TEXT("0");
			while (IntPart >= 1.0)
			{
				const int32 Dig = int32(FMath::Fmod(IntPart, double(Radix)));
				Digits.InsertAt(0, TCHAR(Dig < 10 ? '0' + Dig : 'a' + Dig - 10));
				IntPart = FMath::FloorToDouble(IntPart / Radix);
			}
			double Frac = V - FMath::FloorToDouble(V);
			if (Frac > 0)
			{
				Digits += TEXT(".");
				for (int32 i = 0; i < 20 && Frac > 0; ++i)
				{
					Frac *= Radix;
					const int32 Dig = int32(Frac);
					Digits += TCHAR(Dig < 10 ? '0' + Dig : 'a' + Dig - 10);
					Frac -= Dig;
				}
			}
			return bNeg ? TEXT("-") + Digits : Digits;
		}
		if (FMath::Abs(D) < 1e21 && D == FMath::FloorToDouble(D))
		{
			return FString::Printf(TEXT("%.0f"), D);
		}
		// Shortest digits that read back the same (ECMA-262's Number to String).
		ANSICHAR Buffer[64];
		int32 Precision = 1;
		for (; Precision <= 17; ++Precision)
		{
			FCStringAnsi::Snprintf(Buffer, sizeof(Buffer), "%.*e", Precision - 1, D);
			if (FCStringAnsi::Atod(Buffer) == D) break;
		}
		// Buffer: [-]d.ddde[+-]xx
		FString S(Buffer);
		const bool bNeg = S.StartsWith(TEXT("-"));
		if (bNeg) S.RightChopInline(1);
		int32 EPos;
		S.FindChar('e', EPos);
		FString Mantissa = S.Left(EPos);
		const int32 Exp = FCString::Atoi(*S.Mid(EPos + 1));
		Mantissa.ReplaceInline(TEXT("."), TEXT(""));
		const int32 K = Mantissa.Len();
		const int32 N = Exp + 1;
		FString Out;
		if (K <= N && N <= 21) Out = Mantissa + FString::ChrN(N - K, '0');
		else if (0 < N && N <= 21) Out = Mantissa.Left(N) + TEXT(".") + Mantissa.Mid(N);
		else if (-6 < N && N <= 0) Out = TEXT("0.") + FString::ChrN(-N, '0') + Mantissa;
		else
		{
			const int32 E = N - 1;
			Out = Mantissa.Left(1) + (K > 1 ? TEXT(".") + Mantissa.Mid(1) : FString()) + TEXT("e") + (E >= 0 ? TEXT("+") : TEXT("-")) + FString::FromInt(FMath::Abs(E));
		}
		return bNeg ? TEXT("-") + Out : Out;
	}

	namespace
	{
		double ParseNumber(const FString& In)
		{
			FString S = In.TrimStartAndEnd();
			if (S.IsEmpty()) return 0.0;
			if (S.StartsWith(TEXT("0x")) || S.StartsWith(TEXT("0X")))
			{
				double V = 0;
				for (int32 i = 2; i < S.Len(); ++i)
				{
					const TCHAR C = S[i];
					int32 Dig;
					if (C >= '0' && C <= '9') Dig = C - '0';
					else if (C >= 'a' && C <= 'f') Dig = C - 'a' + 10;
					else if (C >= 'A' && C <= 'F') Dig = C - 'A' + 10;
					else return std::numeric_limits<double>::quiet_NaN();
					V = V * 16 + Dig;
				}
				return S.Len() > 2 ? V : std::numeric_limits<double>::quiet_NaN();
			}
			int32 i = 0;
			bool bNeg = false;
			if (S[i] == '+' || S[i] == '-') { bNeg = S[i] == '-'; ++i; }
			if (S.Mid(i) == TEXT("Infinity")) return bNeg ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
			const int32 Start = i;
			bool bDigits = false;
			while (i < S.Len() && FChar::IsDigit(S[i])) { ++i; bDigits = true; }
			if (i < S.Len() && S[i] == '.') { ++i; while (i < S.Len() && FChar::IsDigit(S[i])) { ++i; bDigits = true; } }
			if (!bDigits) return std::numeric_limits<double>::quiet_NaN();
			if (i < S.Len() && (S[i] == 'e' || S[i] == 'E'))
			{
				int32 j = i + 1;
				if (j < S.Len() && (S[j] == '+' || S[j] == '-')) ++j;
				if (j < S.Len() && FChar::IsDigit(S[j]))
				{
					while (j < S.Len() && FChar::IsDigit(S[j])) ++j;
					i = j;
				}
			}
			if (i != S.Len()) return std::numeric_limits<double>::quiet_NaN();
			const double V = FCString::Atod(*S.Mid(Start, i - Start));
			return bNeg ? -V : V;
		}
	}

	FValue FVm::ToPrimitive(const FValue& V, bool bPreferString)
	{
		FObject* Obj = V.AsObject();
		if (!Obj) return V;
		if (Xml::Is(Obj)) return FValue::String(Xml::ToString(*this, Obj));
		if (Obj->Kind == EKind::Date) bPreferString = true;
		const TCHAR* First = bPreferString ? TEXT("toString") : TEXT("valueOf");
		const TCHAR* Second = bPreferString ? TEXT("valueOf") : TEXT("toString");
		for (const TCHAR* Name : { First, Second })
		{
			const FValue Fn = Get(V, Name);
			if (bError) return FValue();
			if (Fn.IsObject() && Fn.O->Kind == EKind::Function)
			{
				const FValue R = Call(Fn, V, {});
				if (bError) return FValue();
				if (!R.IsObject()) return R;
			}
		}
		ThrowError(TEXT("TypeError"), TEXT("Error #1050: Cannot convert to primitive."), 1050);
		return FValue();
	}

	FString FVm::ToString(const FValue& V)
	{
		switch (V.Type)
		{
		case EType::Undefined: return TEXT("undefined");
		case EType::Null: return TEXT("null");
		case EType::Boolean: return V.B ? TEXT("true") : TEXT("false");
		case EType::Int: return FString::FromInt(V.I);
		case EType::Number: return NumberToString(V.D);
		case EType::String: return V.S;
		default:
		{
			const FValue P = ToPrimitive(V, true);
			return P.IsObject() ? FString(TEXT("[object Object]")) : ToString(P);
		}
		}
	}

	double FVm::ToNumber(const FValue& V)
	{
		switch (V.Type)
		{
		case EType::Undefined: return std::numeric_limits<double>::quiet_NaN();
		case EType::Null: return 0.0;
		case EType::Boolean: return V.B ? 1.0 : 0.0;
		case EType::Int: return V.I;
		case EType::Number: return V.D;
		case EType::String: return ParseNumber(V.S);
		default:
		{
			const FValue P = ToPrimitive(V, false);
			return P.IsObject() ? std::numeric_limits<double>::quiet_NaN() : ToNumber(P);
		}
		}
	}

	int32 FVm::ToInt(const FValue& V)
	{
		if (V.Type == EType::Int) return V.I;
		return int32(ToUInt(V));
	}

	uint32 FVm::ToUInt(const FValue& V)
	{
		if (V.Type == EType::Int) return uint32(V.I);
		const double D = ToNumber(V);
		if (!FMath::IsFinite(D) || D == 0.0) return 0;
		const double T = D < 0 ? -FMath::FloorToDouble(-D) : FMath::FloorToDouble(D);
		double M = std::fmod(T, 4294967296.0);
		if (M < 0) M += 4294967296.0;
		return uint32(M);
	}

	bool FVm::ToBoolean(const FValue& V)
	{
		switch (V.Type)
		{
		case EType::Undefined: case EType::Null: return false;
		case EType::Boolean: return V.B;
		case EType::Int: return V.I != 0;
		case EType::Number: return V.D != 0.0 && !FMath::IsNaN(V.D);
		case EType::String: return !V.S.IsEmpty();
		default: return true;
		}
	}

	FString FVm::TypeOf(const FValue& V) const
	{
		switch (V.Type)
		{
		case EType::Undefined: return TEXT("undefined");
		case EType::Null: return TEXT("object");
		case EType::Boolean: return TEXT("boolean");
		case EType::Int: case EType::Number: return TEXT("number");
		case EType::String: return TEXT("string");
		default: return V.O->Kind == EKind::Function ? TEXT("function") : Xml::Is(V.O) ? TEXT("xml") : TEXT("object");
		}
	}

	bool FVm::StrictEquals(const FValue& A, const FValue& B) const
	{
		if (A.IsNumber() && B.IsNumber()) return A.Num() == B.Num();
		if (A.Type != B.Type) return false;
		switch (A.Type)
		{
		case EType::Undefined: case EType::Null: return true;
		case EType::Boolean: return A.B == B.B;
		case EType::String: return A.S.Equals(B.S, ESearchCase::CaseSensitive);
		case EType::Object:
		{
			if (A.O == B.O) return true;
			if (A.O->Kind == EKind::Xml && B.O->Kind == EKind::Xml) return Xml::SameNode(A.O, B.O);
			// Method closures of one method on one receiver are one function.
			if (A.O->Kind == EKind::Function && B.O->Kind == EKind::Function)
			{
				const FFunction* FA = static_cast<const FFunction*>(A.O);
				const FFunction* FB = static_cast<const FFunction*>(B.O);
				return FA->bBound && FB->bBound && FA->Unbound == FB->Unbound && StrictEquals(FA->BoundThis, FB->BoundThis);
			}
			return false;
		}
		default: return false;
		}
	}

	bool FVm::LooseEquals(const FValue& A, const FValue& B)
	{
		if (A.IsNullish() && B.IsNullish()) return true;
		if (A.IsNullish() || B.IsNullish()) return false;
		if (A.Type == B.Type || (A.IsNumber() && B.IsNumber())) return StrictEquals(A, B);
		if (A.IsObject() && B.IsObject() && Xml::Is(A.O) && Xml::Is(B.O)) return Xml::Equals(*this, A.O, B.O);
		if (A.IsObject() && B.IsObject()) return StrictEquals(A, B);
		if (A.IsObject()) { const FValue P = ToPrimitive(A); return !bError && LooseEquals(P, B); }
		if (B.IsObject()) { const FValue P = ToPrimitive(B); return !bError && LooseEquals(A, P); }
		return ToNumber(A) == ToNumber(B);
	}

	FClass* FVm::ClassOf(const FValue& V)
	{
		switch (V.Type)
		{
		case EType::Boolean: return BooleanClass;
		case EType::Int: return IntClass;
		case EType::Number: return NumberClass;
		case EType::String: return StringClass;
		case EType::Object: return V.O->Kind == EKind::Class ? ClassClass : V.O->Class;
		default: return nullptr;
		}
	}

	bool FVm::IsType(const FValue& V, const FClass* Type)
	{
		if (!Type) return true;
		if (V.IsNullish()) return false;
		if (Type == ObjectClass) return true;
		if (Type == NumberClass) return V.IsNumber();
		if (Type == IntClass) return V.IsNumber() && (V.Type == EType::Int || (FMath::IsFinite(V.D) && V.D == FMath::FloorToDouble(V.D) && V.D >= -2147483648.0 && V.D <= 2147483647.0));
		if (Type == UIntClass) return V.IsNumber() && V.Num() >= 0 && V.Num() <= 4294967295.0 && V.Num() == FMath::FloorToDouble(V.Num());
		if (Type == StringClass) return V.IsString();
		if (Type == BooleanClass) return V.IsBool();
		if (!V.IsObject()) return false;
		if (Type == FunctionClass) return V.O->Kind == EKind::Function;
		if (Type == ClassClass) return V.O->Kind == EKind::Class;
		const FClass* C = V.O->Kind == EKind::Class ? ClassClass : V.O->Class;
		if (!C) return false;
		if (Type->bInterface) return C->Implements(Type);
		if (C->IsSubclassOf(Type)) return true;
		// Vector.<*> holds any vector.
		if (Type == VectorObjectClass && C->VectorOf) return true;
		return false;
	}

	FValue FVm::Coerce(const FValue& V, ESlotType Type)
	{
		switch (Type)
		{
		case ESlotType::Int: return FValue::Int(ToInt(V));
		case ESlotType::UInt: return FValue::Number(double(ToUInt(V)));
		case ESlotType::Number: return FValue::Number(ToNumber(V));
		case ESlotType::Boolean: return FValue::Bool(ToBoolean(V));
		case ESlotType::String: return V.IsNullish() ? FValue::Null() : FValue::String(ToString(V));
		case ESlotType::Object: return V.IsUndefined() ? FValue::Null() : V;
		default: return V;
		}
	}

	// ------------------------------------------------------------------------------------------------ globals

	FObject* FVm::FImpl::FindGlobalObject(int32 Name, TConstArrayView<int32> NsSet, bool bInit)
	{
		const TArray<FGlobalRef, TInlineAllocator<1>>* List = GlobalNames.Find(Name);
		if (!List) return nullptr;
		const FGlobalRef* Found = nullptr;
		for (const int32 Ns : NsSet)
		{
			for (const FGlobalRef& R : *List) if (R.Ns == Ns) { Found = &R; break; }
			if (Found) break;
		}
		if (!Found)
		{
			for (const FGlobalRef& R : *List)
			{
				if (Vm.NamespaceKind(R.Ns) == ENs::Private) continue;
				Found = &R;
				if (Vm.NamespaceKind(R.Ns) == ENs::Public) break;
			}
		}
		if (!Found) return nullptr;
		if (!Found->File) return BuiltinGlobal;
		if (bInit && !EnsureScript(*Found->File, Found->Script)) return nullptr;
		return Found->File->Scripts[Found->Script].Global;
	}

	bool FVm::FImpl::EnsureScript(FAbcFile& File, int32 Index)
	{
		FAbcScript& S = File.Scripts[Index];
		if (S.State != FAbcScript::NotRun) return true; // (running: its global is usable as it fills)
		S.State = FAbcScript::Running;
		FFunction* Init = Vm.New<FFunction>(Vm.FunctionClass);
		Init->Abc = &File;
		Init->Method = S.Init;
		Init->Name = FString::Printf(TEXT("script%d$init"), Index);
		Vm.Root(Init);
		Invoke(Init, FValue::Object(S.Global), {});
		Vm.Unroot(Init);
		S.State = FAbcScript::Done;
		return !Vm.bError;
	}

	bool FVm::LoadAbc(TConstArrayView<uint8> Bytes, const FString& Source, FString& OutError)
	{
		FImpl& I = *ImplPtr;
		TUniquePtr<FAbcFile> Owned = MakeUnique<FAbcFile>();
		FAbcFile& File = *Owned;
		File.Source = Source;
		if (!ParseAbc(*this, Bytes, File, OutError)) return false;
		I.Files.Add(MoveTemp(Owned));
		for (int32 s = 0; s < File.Scripts.Num(); ++s)
		{
			FAbcScript& S = File.Scripts[s];
			FObject* Global = New<FObject>(ObjectClass);
			Global->Traits = I.NewTraits(nullptr);
			Global->Slots.Reset();
			S.Global = Global;
			TArray<FValue> Scope;
			Scope.Add(FValue::Object(Global));
			I.ApplyTraits(File, S.Traits, *Global->Traits, Scope, nullptr, true, Global);
			Global->Slots = Global->Traits->SlotDefaults;
			for (const FAbcTrait& T : S.Traits)
			{
				const FAbcMultiname& M = File.Multinames[T.Name];
				I.GlobalNames.FindOrAdd(M.Name).Add({ M.NsSet.Num() ? M.NsSet[0] : 0, &File, s });
			}
		}
		return true;
	}

	namespace
	{
		void SplitQualified(const FString& Qualified, FString& Package, FString& Name)
		{
			int32 Sep = Qualified.Find(TEXT("::"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
			if (Sep != INDEX_NONE) { Package = Qualified.Left(Sep); Name = Qualified.Mid(Sep + 2); return; }
			Sep = INDEX_NONE;
			Qualified.FindLastChar('.', Sep);
			if (Sep != INDEX_NONE) { Package = Qualified.Left(Sep); Name = Qualified.Mid(Sep + 1); return; }
			Package.Reset();
			Name = Qualified;
		}
	}

	bool FVm::FindGlobal(const FString& Qualified, FValue& Out)
	{
		FString Package, Name;
		SplitQualified(Qualified, Package, Name);
		FRuntimeName N;
		N.Name = Atom(Name);
		N.NsSet.Add(Namespace(ENs::Public, Package));
		FObject* G = ImplPtr->FindGlobalObject(N.Name, N.NsSet);
		if (!G) return false;
		Out = ImplPtr->GetProperty(FValue::Object(G), N);
		return !Out.IsUndefined();
	}

	FClass* FVm::FindClass(const FString& Qualified)
	{
		FValue V;
		if (!FindGlobal(Qualified, V)) return nullptr;
		FObject* O = V.AsObject();
		return O && O->Kind == EKind::Class ? static_cast<FClass*>(O) : nullptr;
	}

	// ------------------------------------------------------------------------------------------------ calls

	FValue FVm::Call(const FValue& Function, const FValue& This, TArrayView<const FValue> Args)
	{
		FObject* Obj = Function.AsObject();
		if (!Obj)
		{
			ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1006: value is not a function (%s)."), *ToString(Function)), 1006);
			return FValue();
		}
		if (Obj->Kind == EKind::Function) return ImplPtr->Invoke(static_cast<FFunction*>(Obj), This, Args);
		if (Obj->Kind == EKind::Class)
		{
			// A class called as a function: a conversion (String(x)) or a cast.
			FClass* C = static_cast<FClass*>(Obj);
			if (C->Call) return ImplPtr->Invoke(C->Call, FValue::Object(C), Args);
			const FValue V = Args.Num() ? Args[0] : FValue();
			if (V.IsNullish() || IsType(V, C)) return V.IsUndefined() ? FValue::Null() : V;
			ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1034: Type Coercion failed: cannot convert %s to %s."), *ToString(V), *C->QualifiedName()), 1034);
			return FValue();
		}
		ThrowError(TEXT("TypeError"), TEXT("Error #1006: value is not a function."), 1006);
		return FValue();
	}

	FObject* FVm::Construct(FClass* C, TArrayView<const FValue> Args)
	{
		if (C->bInterface)
		{
			ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1001: %s is an interface."), *C->Name), 1001);
			return nullptr;
		}
		FObject* Obj = nullptr;
		for (FClass* K = C; K && !Obj; K = K->Super)
		{
			if (K->Allocate) Obj = K->Allocate(*this, C);
		}
		if (bError) return nullptr;
		if (!Obj) Obj = New<FObject>(C);
		// (its slots come from its own class: the allocator made it for C)
		if (C->Init) ImplPtr->Invoke(C->Init, FValue::Object(Obj), Args, C);
		return bError ? nullptr : Obj;
	}

	FValue FVm::Construct(const FValue& ClassValue, TArrayView<const FValue> Args)
	{
		FObject* Obj = ClassValue.AsObject();
		if (Obj && Obj->Kind == EKind::Class)
		{
			// new String() / Number / Boolean / int / uint: the value itself, as the converter makes it ("", 0, false).
			FClass* C = static_cast<FClass*>(Obj);
			if (C->Call && C->Primitive != ESlotType::Object && C->Primitive != ESlotType::Any) return ImplPtr->Invoke(C->Call, FValue::Object(C), Args);
			return FValue::Object(Construct(C, Args));
		}
		if (Obj && Obj->Kind == EKind::Function)
		{
			// new on a plain function: an object it initializes.
			FObject* New = NewObject();
			const FValue R = ImplPtr->Invoke(static_cast<FFunction*>(Obj), FValue::Object(New), Args);
			return R.IsObject() ? R : FValue::Object(New);
		}
		ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1007: Instantiation attempted on a non-constructor (%s)."), *ToString(ClassValue)), 1007);
		return FValue();
	}

	FValue FVm::FImpl::Invoke(FFunction* Fn, const FValue& This, TArrayView<const FValue> Args, FClass* NewTarget)
	{
		if (Vm.Depth >= 200)
		{
			Vm.ThrowError(TEXT("Error"), TEXT("Error #1023: Stack overflow occurred."), 1023);
			return FValue();
		}
		const FValue& Receiver = Fn->bBound ? Fn->BoundThis : This;
		if (Vm.Depth == 0) { Instructions = 0; InstructionBudget = 20000000; }
		++Vm.Depth;
		CallStack.Push(Fn);
		FValue Result;
		if (Fn->Native)
		{
			Result = Fn->Native(Vm, Receiver, Args);
		}
		else if (Fn->Abc)
		{
			Result = Interpret(Fn, Receiver, Args);
		}
		CallStack.Pop(EAllowShrinking::No);
		--Vm.Depth;
		return Result;
	}

	// ------------------------------------------------------------------------------------------------ properties

	int32 FVm::FImpl::NameAtom(const FRuntimeName& Name)
	{
		if (Name.Name != INDEX_NONE) return Name.Name;
		if (Name.bHasKey) return Vm.Atom(Vm.ToString(Name.Key));
		return 0;
	}

	FTraits* FVm::FImpl::TraitsOf(const FValue& Object, FObject*& OutObject)
	{
		OutObject = Object.AsObject();
		switch (Object.Type)
		{
		case EType::Boolean: return Vm.BooleanClass->Instance;
		case EType::Int: case EType::Number: return Vm.NumberClass->Instance;
		case EType::String: return Vm.StringClass->Instance;
		case EType::Object: return OutObject->Traits;
		default: return nullptr;
		}
	}

	const FBinding* FVm::FImpl::FindBinding(FTraits* Traits, const FRuntimeName& Name)
	{
		if (!Traits) return nullptr;
		const int32 A = NameAtom(Name);
		if (Name.NsSet.Num() == 0)
		{
			const int32 Public[1] = { Vm.PublicNs };
			return Traits->Find(Vm, A, Public);
		}
		return Traits->Find(Vm, A, Name.NsSet);
	}

	FValue FVm::FImpl::ReadBinding(const FValue& Object, FObject* Holder, const FBinding& B)
	{
		switch (B.Kind)
		{
		case EBind::Slot:
		case EBind::Const:
			return Holder && Holder->Slots.IsValidIndex(B.Slot) ? Holder->Slots[B.Slot] : FValue();
		case EBind::Method:
			return B.Method ? FValue::Object(Vm.Bind(B.Method, Object)) : FValue();
		case EBind::Accessor:
			if (B.Getter) return Invoke(B.Getter, Object, {});
			Vm.ThrowError(TEXT("ReferenceError"), TEXT("Error #1077: Illegal read of write-only property."), 1077);
			return FValue();
		}
		return FValue();
	}

	bool FVm::FImpl::WriteBinding(const FValue& Object, FObject* Holder, const FBinding& B, const FValue& Value, bool bInit)
	{
		switch (B.Kind)
		{
		case EBind::Const:
			if (!bInit)
			{
				Vm.ThrowError(TEXT("ReferenceError"), TEXT("Error #1074: Illegal write to read-only property."), 1074);
				return true;
			}
			// fall through
		case EBind::Slot:
			if (Holder && Holder->Slots.IsValidIndex(B.Slot))
			{
				const ESlotType T = Holder->Traits && Holder->Traits->SlotTypes.IsValidIndex(B.Slot) ? Holder->Traits->SlotTypes[B.Slot] : ESlotType::Any;
				Holder->Slots[B.Slot] = Vm.Coerce(Value, T);
			}
			return true;
		case EBind::Method:
			Vm.ThrowError(TEXT("ReferenceError"), TEXT("Error #1037: Cannot assign to a method."), 1037);
			return true;
		case EBind::Accessor:
		{
			if (B.Setter)
			{
				const FValue Arg[1] = { Value };
				Invoke(B.Setter, Object, Arg);
				return true;
			}
			Vm.ThrowError(TEXT("ReferenceError"), TEXT("Error #1074: Illegal write to read-only property."), 1074);
			return true;
		}
		}
		return false;
	}

	FValue FVm::FImpl::GetProperty(const FValue& Object, const FRuntimeName& Name)
	{
		if (Object.IsNullish())
		{
			Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #%d: Cannot access a property or method of a %s object reference (%s)."),
				Object.IsNull() ? 1009 : 1010, Object.IsNull() ? TEXT("null") : TEXT("undefined"), *Vm.AtomText(NameAtom(Name))), Object.IsNull() ? 1009 : 1010);
			return FValue();
		}
		FObject* Obj = Object.AsObject();
		uint32 Index;
		if (Obj && Obj->Kind == EKind::Array && Name.IsIndex(Index))
		{
			const FArray* A = static_cast<FArray*>(Obj);
			return A->Items.IsValidIndex(int32(Index)) ? A->Items[int32(Index)] : FValue();
		}
		if (Xml::Is(Obj))
		{
			// Children by name, except a method's name with no such child (x.toString as a value).
			if (!Name.bAttribute && !Name.IsIndex(Index))
			{
				const FBinding* B = FindBinding(Obj->Traits, Name);
				if (B && !Xml::HasChild(Vm, Obj, Name)) return ReadBinding(Object, Obj, *B);
			}
			return Xml::Get(Vm, Obj, Name);
		}
		if (Obj && Obj->Kind == EKind::Dictionary && Name.bHasKey)
		{
			const FValue* V = static_cast<FDictionary*>(Obj)->Find(Vm, Name.Key);
			if (V) return *V;
			if (Name.Key.IsObject()) return FValue();
		}
		if (Object.IsString() && Name.IsIndex(Index))
		{
			return int32(Index) < Object.S.Len() ? FValue::String(FString::Chr(Object.S[Index])) : FValue();
		}
		FObject* Holder = nullptr;
		FTraits* Traits = TraitsOf(Object, Holder);
		if (const FBinding* B = FindBinding(Traits, Name)) return ReadBinding(Object, Holder, *B);
		const int32 A = NameAtom(Name);
		if (Obj)
		{
			if (Obj->Kind == EKind::Dictionary)
			{
				if (const FValue* V = static_cast<FDictionary*>(Obj)->Find(Vm, FValue::String(Vm.AtomText(A)))) return *V;
			}
			if (const FValue* V = Obj->FindDynamic(A)) return *V;
			if (Obj->Kind == EKind::Class && Vm.AtomText(A) == TEXT("prototype"))
			{
				return FValue::Object(static_cast<FClass*>(Obj)->Prototype);
			}
		}
		// The prototype chain (dynamic properties added to prototypes).
		for (FClass* C = Vm.ClassOf(Object); C; C = C->Super)
		{
			if (C->Prototype)
			{
				if (const FValue* V = C->Prototype->FindDynamic(A)) return *V;
			}
		}
		if (MissingProperty && Obj)
		{
			FValue Out;
			if (MissingProperty(Vm, Obj, A, Out)) return Out;
		}
		return FValue();
	}

	void FVm::FImpl::SetProperty(const FValue& Object, const FRuntimeName& Name, const FValue& Value, bool bInit)
	{
		if (Object.IsNullish())
		{
			Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1009: Cannot set property %s of a null object reference."), *Vm.AtomText(NameAtom(Name))), 1009);
			return;
		}
		FObject* Obj = Object.AsObject();
		if (!Obj) return; // primitives take no properties
		if (Xml::Is(Obj)) { Xml::Set(Vm, Obj, Name, Value); return; }
		uint32 Index;
		if (Obj->Kind == EKind::Array && Name.IsIndex(Index))
		{
			FArray* A = static_cast<FArray*>(Obj);
			if (int32(Index) >= A->Items.Num())
			{
				if (Index > 50000000) { Vm.ThrowError(TEXT("RangeError"), TEXT("Error #1125: The index is out of range."), 1125); return; }
				A->Items.SetNum(int32(Index) + 1);
			}
			A->Items[int32(Index)] = A->bVector ? Vm.Coerce(Value, A->ElementType) : Value;
			return;
		}
		if (Obj->Kind == EKind::Dictionary && Name.bHasKey)
		{
			static_cast<FDictionary*>(Obj)->Set(Vm, Name.Key, Value);
			return;
		}
		FObject* Holder = nullptr;
		FTraits* Traits = TraitsOf(Object, Holder);
		if (const FBinding* B = FindBinding(Traits, Name))
		{
			WriteBinding(Object, Holder, *B, Value, bInit);
			return;
		}
		Obj->SetDynamic(NameAtom(Name), Value);
	}

	bool FVm::FImpl::HasProperty(const FValue& Object, const FRuntimeName& Name)
	{
		FObject* Obj = Object.AsObject();
		uint32 Index;
		if (Xml::Is(Obj)) return Xml::Has(Vm, Obj, Name);
		if (Obj && Obj->Kind == EKind::Array && Name.IsIndex(Index)) return int32(Index) < static_cast<FArray*>(Obj)->Items.Num();
		if (Obj && Obj->Kind == EKind::Dictionary && Name.bHasKey) return static_cast<FDictionary*>(Obj)->Find(Vm, Name.Key) != nullptr;
		FObject* Holder = nullptr;
		if (FindBinding(TraitsOf(Object, Holder), Name)) return true;
		if (Obj && Obj->FindDynamic(NameAtom(Name))) return true;
		return false;
	}

	bool FVm::FImpl::DeleteProperty(const FValue& Object, const FRuntimeName& Name)
	{
		FObject* Obj = Object.AsObject();
		if (!Obj) return false;
		if (Xml::Is(Obj)) return Xml::Delete(Vm, Obj, Name);
		uint32 Index;
		if (Obj->Kind == EKind::Array && Name.IsIndex(Index))
		{
			FArray* A = static_cast<FArray*>(Obj);
			if (int32(Index) < A->Items.Num()) A->Items[int32(Index)] = FValue();
			return true;
		}
		if (Obj->Kind == EKind::Dictionary && Name.bHasKey) return static_cast<FDictionary*>(Obj)->Remove(Vm, Name.Key);
		return Obj->DeleteDynamic(NameAtom(Name));
	}

	FValue FVm::FImpl::CallProperty(const FValue& Object, const FRuntimeName& Name, TArrayView<const FValue> Args, bool bLex)
	{
		if (Object.IsNullish())
		{
			Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1009: Cannot call %s on a null object reference."), *Vm.AtomText(NameAtom(Name))), 1009);
			return FValue();
		}
		FObject* Holder = nullptr;
		FTraits* Traits = TraitsOf(Object, Holder);
		if (const FBinding* B = FindBinding(Traits, Name))
		{
			if (B->Kind == EBind::Method && B->Method) return Invoke(B->Method, Object, Args);
			const FValue Fn = ReadBinding(Object, Holder, *B);
			if (Vm.bError) return FValue();
			return CallValue(Fn, bLex ? FValue::Null() : Object, Args, Name);
		}
		const FValue Fn = GetProperty(Object, Name);
		if (Vm.bError) return FValue();
		return CallValue(Fn, bLex ? FValue::Null() : Object, Args, Name);
	}

	FValue FVm::FImpl::CallValue(const FValue& Fn, const FValue& This, TArrayView<const FValue> Args, const FRuntimeName& Name)
	{
		FObject* F = Fn.AsObject();
		if (!F || (F->Kind != EKind::Function && F->Kind != EKind::Class))
		{
			Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1006: %s is not a function."), *Vm.AtomText(NameAtom(Name))), 1006);
			return FValue();
		}
		return Vm.Call(Fn, This, Args);
	}

	FValue FVm::FImpl::ConstructProperty(const FValue& Object, const FRuntimeName& Name, TArrayView<const FValue> Args)
	{
		const FValue C = GetProperty(Object, Name);
		if (Vm.bError) return FValue();
		if (C.IsNullish())
		{
			Vm.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #1007: Instantiation attempted on a non-constructor (%s)."), *Vm.AtomText(NameAtom(Name))), 1007);
			return FValue();
		}
		return Vm.Construct(C, Args);
	}

	// ------------------------------------------------------------------------------------------------ enumeration

	int32 FVm::FImpl::NextIndex(const FValue& Object, int32 Index)
	{
		FObject* Obj = Object.AsObject();
		if (!Obj) return 0;
		if (Xml::Is(Obj)) return Index < Xml::Count(Obj) ? Index + 1 : 0;
		int32 Count = 0;
		if (Obj->Kind == EKind::Array) Count = static_cast<FArray*>(Obj)->Items.Num();
		if (Obj->Kind == EKind::Dictionary)
		{
			const FDictionary* D = static_cast<FDictionary*>(Obj);
			for (int32 i = Index; i < D->Entries.Num(); ++i) if (!D->Removed[i]) return i + 1;
			const int32 Base = D->Entries.Num();
			return Index - Base < Obj->Dynamic.Num() ? FMath::Max(Index, Base) + 1 : 0;
		}
		if (Index < Count) return Index + 1;
		return Index - Count < Obj->Dynamic.Num() ? Index + 1 : 0;
	}

	FValue FVm::FImpl::NameAt(const FValue& Object, int32 Index)
	{
		FObject* Obj = Object.AsObject();
		if (!Obj || Index <= 0) return FValue();
		const int32 i = Index - 1;
		if (Xml::Is(Obj)) return FValue::String(FString::FromInt(i));
		if (Obj->Kind == EKind::Array)
		{
			const int32 Count = static_cast<FArray*>(Obj)->Items.Num();
			if (i < Count) return FValue::String(FString::FromInt(i));
			return Obj->Dynamic.IsValidIndex(i - Count) ? FValue::String(Vm.AtomText(Obj->Dynamic[i - Count].Key)) : FValue();
		}
		if (Obj->Kind == EKind::Dictionary)
		{
			const FDictionary* D = static_cast<FDictionary*>(Obj);
			if (i < D->Entries.Num()) return D->Entries[i].Key;
			const int32 k = i - D->Entries.Num();
			return Obj->Dynamic.IsValidIndex(k) ? FValue::String(Vm.AtomText(Obj->Dynamic[k].Key)) : FValue();
		}
		return Obj->Dynamic.IsValidIndex(i) ? FValue::String(Vm.AtomText(Obj->Dynamic[i].Key)) : FValue();
	}

	FValue FVm::FImpl::ValueAt(const FValue& Object, int32 Index)
	{
		FObject* Obj = Object.AsObject();
		if (!Obj || Index <= 0) return FValue();
		const int32 i = Index - 1;
		if (Xml::Is(Obj)) return Xml::ItemAt(Vm, Obj, i);
		if (Obj->Kind == EKind::Array)
		{
			const FArray* A = static_cast<FArray*>(Obj);
			if (i < A->Items.Num()) return A->Items[i];
			return Obj->Dynamic.IsValidIndex(i - A->Items.Num()) ? Obj->Dynamic[i - A->Items.Num()].Value : FValue();
		}
		if (Obj->Kind == EKind::Dictionary)
		{
			const FDictionary* D = static_cast<FDictionary*>(Obj);
			if (i < D->Entries.Num()) return D->Entries[i].Value;
			const int32 k = i - D->Entries.Num();
			return Obj->Dynamic.IsValidIndex(k) ? Obj->Dynamic[k].Value : FValue();
		}
		return Obj->Dynamic.IsValidIndex(i) ? Obj->Dynamic[i].Value : FValue();
	}

	// ------------------------------------------------------------------------------------------------ public property helpers

	namespace
	{
		FRuntimeName PublicName(FVm& Vm, const FString& Name)
		{
			FRuntimeName N;
			N.Name = Vm.Atom(Name);
			N.NsSet.Add(Vm.PublicNs);
			N.Key = FValue::String(Name);
			N.bHasKey = true;
			return N;
		}
	}

	FValue FVm::Get(const FValue& Object, const FString& Name)
	{
		if (Object.IsNullish()) return FValue();
		return ImplPtr->GetProperty(Object, PublicName(*this, Name));
	}

	void FVm::Set(const FValue& Object, const FString& Name, const FValue& Value)
	{
		if (Object.IsNullish()) return;
		ImplPtr->SetProperty(Object, PublicName(*this, Name), Value);
	}

	bool FVm::Has(const FValue& Object, const FString& Name)
	{
		return ImplPtr->HasProperty(Object, PublicName(*this, Name));
	}

	FValue FVm::CallMethod(const FValue& Object, const FString& Name, TArrayView<const FValue> Args, bool bOptional)
	{
		if (Object.IsNullish()) return FValue();
		const FRuntimeName N = PublicName(*this, Name);
		if (bOptional)
		{
			const FValue Fn = ImplPtr->GetProperty(Object, N);
			if (bError || !Fn.IsObject() || Fn.O->Kind != EKind::Function) return FValue();
			return Call(Fn, Object, Args);
		}
		return ImplPtr->CallProperty(Object, N, Args);
	}

	// ------------------------------------------------------------------------------------------------ native definitions

	FClass* FVm::DefineClass(const FString& Package, const FString& Name, FClass* Super, FAllocator Allocator, bool bDynamic)
	{
		FImpl& I = *ImplPtr;
		FClass* C = new FClass();
		Adopt(C, ClassClass);
		C->Name = Name;
		C->Package = Package;
		C->NameAtom = Atom(Name);
		C->NameNs = Namespace(ENs::Public, Package);
		C->Super = Super;
		C->bNative = true;
		C->bDynamic = bDynamic;
		C->Instance = I.NewTraits(Super ? Super->Instance : nullptr);
		C->Traits = I.NewTraits(ClassClass ? ClassClass->Instance : nullptr);
		C->Slots = C->Traits->SlotDefaults;
		C->Allocate = MoveTemp(Allocator);
		if (ObjectClass) C->Prototype = NewObject();
		if (I.BuiltinGlobal)
		{
			FBinding& B = I.BuiltinGlobal->Traits->Add(C->NameAtom, C->NameNs);
			B.Kind = EBind::Const;
			B.Slot = I.BuiltinGlobal->Traits->SlotDefaults.Add(FValue::Null());
			I.BuiltinGlobal->Traits->SlotTypes.Add(ESlotType::Any);
			I.BuiltinGlobal->Slots.SetNum(I.BuiltinGlobal->Traits->SlotDefaults.Num());
			I.BuiltinGlobal->Slots[B.Slot] = FValue::Object(C);
			I.GlobalNames.FindOrAdd(C->NameAtom).Add({ C->NameNs, nullptr, INDEX_NONE });
		}
		return C;
	}

	void FVm::DefineMethod(FClass* C, const FString& Name, FNative Native)
	{
		FFunction* F = NewNative(C->Name + TEXT("/") + Name, MoveTemp(Native));
		F->bIsMethod = true;
		F->Declaring = C;
		FBinding& B = C->Instance->Add(Atom(Name), PublicNs);
		B.Kind = EBind::Method;
		B.Method = F;
		B.Getter = B.Setter = nullptr;
	}

	void FVm::DefineGetter(FClass* C, const FString& Name, FNative Native)
	{
		FFunction* F = NewNative(C->Name + TEXT("/get ") + Name, MoveTemp(Native));
		F->Declaring = C;
		FBinding& B = C->Instance->Add(Atom(Name), PublicNs);
		B.Kind = EBind::Accessor;
		B.Getter = F;
	}

	void FVm::DefineSetter(FClass* C, const FString& Name, FNative Native)
	{
		FFunction* F = NewNative(C->Name + TEXT("/set ") + Name, MoveTemp(Native));
		F->Declaring = C;
		FBinding& B = C->Instance->Add(Atom(Name), PublicNs);
		B.Kind = EBind::Accessor;
		B.Setter = F;
	}

	void FVm::DefineProperty(FClass* C, const FString& Name, FNative Getter, FNative Setter)
	{
		if (Getter) DefineGetter(C, Name, MoveTemp(Getter));
		if (Setter) DefineSetter(C, Name, MoveTemp(Setter));
	}

	int32 FVm::DefineField(FClass* C, const FString& Name, const FValue& Default, ESlotType Type)
	{
		FBinding& B = C->Instance->Add(Atom(Name), PublicNs);
		B.Kind = EBind::Slot;
		B.Slot = C->Instance->SlotDefaults.Add(Default);
		C->Instance->SlotTypes.Add(Type);
		return B.Slot;
	}

	int32 FVm::FieldSlot(FClass* C, const FString& Name)
	{
		const FBinding* B = C->Instance->FindExact(Atom(Name), PublicNs);
		return B && (B->Kind == EBind::Slot || B->Kind == EBind::Const) ? B->Slot : INDEX_NONE;
	}

	void FVm::DefineStaticMethod(FClass* C, const FString& Name, FNative Native)
	{
		FFunction* F = NewNative(C->Name + TEXT(".") + Name, MoveTemp(Native));
		F->bIsMethod = true;
		FBinding& B = C->Traits->Add(Atom(Name), PublicNs);
		B.Kind = EBind::Method;
		B.Method = F;
	}

	void FVm::DefineStaticConst(FClass* C, const FString& Name, const FValue& Value)
	{
		FBinding& B = C->Traits->Add(Atom(Name), PublicNs);
		B.Kind = EBind::Const;
		B.Slot = C->Traits->SlotDefaults.Add(Value);
		C->Traits->SlotTypes.Add(ESlotType::Any);
		C->Slots.SetNum(C->Traits->SlotDefaults.Num());
		C->Slots[B.Slot] = Value;
	}

	void FVm::DefineStaticProperty(FClass* C, const FString& Name, FNative Getter, FNative Setter)
	{
		FBinding& B = C->Traits->Add(Atom(Name), PublicNs);
		B.Kind = EBind::Accessor;
		if (Getter) B.Getter = NewNative(C->Name + TEXT(".get ") + Name, MoveTemp(Getter));
		if (Setter) B.Setter = NewNative(C->Name + TEXT(".set ") + Name, MoveTemp(Setter));
	}

	void FVm::SetConstructor(FClass* C, FNative Native)
	{
		C->Init = NewNative(C->Name, MoveTemp(Native));
		C->Init->Declaring = C;
	}

	void FVm::DefineGlobal(const FString& Package, const FString& Name, const FValue& Value)
	{
		FImpl& I = *ImplPtr;
		const int32 A = Atom(Name);
		const int32 Ns = Namespace(ENs::Public, Package);
		FBinding& B = I.BuiltinGlobal->Traits->Add(A, Ns);
		B.Kind = EBind::Const;
		B.Slot = I.BuiltinGlobal->Traits->SlotDefaults.Add(Value);
		I.BuiltinGlobal->Traits->SlotTypes.Add(ESlotType::Any);
		I.BuiltinGlobal->Slots.SetNum(I.BuiltinGlobal->Traits->SlotDefaults.Num());
		I.BuiltinGlobal->Slots[B.Slot] = Value;
		I.GlobalNames.FindOrAdd(A).Add({ Ns, nullptr, INDEX_NONE });
	}

	void FVm::DefineFunction(const FString& Package, const FString& Name, FNative Native)
	{
		DefineGlobal(Package, Name, FValue::Object(NewNative(Name, MoveTemp(Native))));
	}

	FClass* FVm::VectorFor(FClass* Element)
	{
		FImpl& I = *ImplPtr;
		if (!Element) return VectorObjectClass;
		if (FClass** Found = I.Vectors.Find(Element)) return *Found;
		FClass* C = new FClass();
		Adopt(C, ClassClass);
		C->Name = TEXT("Vector.<") + Element->QualifiedName() + TEXT(">");
		C->Package = TEXT("__AS3__.vec");
		C->Super = VectorObjectClass->Super;
		C->Instance = VectorObjectClass->Instance;
		C->Traits = VectorObjectClass->Traits;
		C->Slots = VectorObjectClass->Slots;
		C->Allocate = VectorObjectClass->Allocate;
		C->Init = VectorObjectClass->Init;
		C->Prototype = VectorObjectClass->Prototype;
		// Called as a function it converts (Vector.<String>(["a", "b"])), as Vector.<*> does.
		C->Call = VectorObjectClass->Call;
		C->bNative = true;
		C->VectorOf = Element;
		I.Vectors.Add(Element, C);
		return C;
	}

	// ------------------------------------------------------------------------------------------------ classes from ABC

	FRuntimeName FVm::FImpl::StaticName(FAbcFile& File, int32 Multiname)
	{
		FRuntimeName N;
		if (!File.Multinames.IsValidIndex(Multiname)) return N;
		const FAbcMultiname& M = File.Multinames[Multiname];
		N.Name = M.Name;
		N.NsSet = M.NsSet;
		N.bAttribute = M.bAttribute;
		return N;
	}

	ESlotType FVm::FImpl::TypeOfName(FAbcFile& File, int32 Multiname)
	{
		if (Multiname == 0 || !File.Multinames.IsValidIndex(Multiname)) return ESlotType::Any;
		const FAbcMultiname& M = File.Multinames[Multiname];
		if (M.Name == INDEX_NONE) return ESlotType::Any;
		const bool bTop = M.NsSet.Num() && Vm.NamespaceKind(M.NsSet[0]) == ENs::Public && Vm.NamespaceUri(M.NsSet[0]).IsEmpty();
		if (!bTop) return ESlotType::Object;
		const FString& Name = Vm.AtomText(M.Name);
		if (Name == TEXT("int")) return ESlotType::Int;
		if (Name == TEXT("uint")) return ESlotType::UInt;
		if (Name == TEXT("Number")) return ESlotType::Number;
		if (Name == TEXT("Boolean")) return ESlotType::Boolean;
		if (Name == TEXT("String")) return ESlotType::String;
		if (Name == TEXT("*")) return ESlotType::Any;
		return ESlotType::Object;
	}

	FClass* FVm::FImpl::ResolveType(FAbcFile& File, int32 Multiname)
	{
		if (Multiname == 0 || !File.Multinames.IsValidIndex(Multiname)) return nullptr;
		const FAbcMultiname& M = File.Multinames[Multiname];
		if (M.Kind == FAbcMultiname::TypeName)
		{
			FClass* Param = M.TypeParams.Num() ? ResolveType(File, M.TypeParams[0]) : nullptr;
			return Vm.VectorFor(Param);
		}
		if (M.Name == INDEX_NONE) return nullptr;
		FRuntimeName N = StaticName(File, Multiname);
		FObject* G = FindGlobalObject(N.Name, N.NsSet);
		if (!G) return nullptr;
		const FValue V = GetProperty(FValue::Object(G), N);
		FObject* O = V.AsObject();
		return O && O->Kind == EKind::Class ? static_cast<FClass*>(O) : nullptr;
	}

	FValue FVm::FImpl::DefaultValue(FAbcFile& File, uint8 Kind, int32 Index)
	{
		switch (Kind)
		{
		case 0x03: return File.Ints.IsValidIndex(Index) ? FValue::Int(File.Ints[Index]) : FValue::Int(0);
		case 0x04: return File.UInts.IsValidIndex(Index) ? FValue::Number(double(File.UInts[Index])) : FValue::Int(0);
		case 0x06: return File.Doubles.IsValidIndex(Index) ? FValue::Number(File.Doubles[Index]) : FValue::Number(0);
		case 0x01: return File.Strings.IsValidIndex(Index) ? FValue::String(File.Strings[Index]) : FValue::String(FString());
		case 0x0B: return FValue::Bool(true);
		case 0x0A: return FValue::Bool(false);
		case 0x0C: return FValue::Null();
		case 0x00: return FValue();
		default: // namespaces
			return File.Namespaces.IsValidIndex(Index) ? FValue::String(Vm.NamespaceUri(File.Namespaces[Index])) : FValue();
		}
	}

	void FVm::FImpl::ApplyTraits(FAbcFile& File, const TArray<FAbcTrait>& Traits, FTraits& Into, const TArray<FValue>& Scope, FClass* Declaring, bool bStatic, FObject* SlotsOf)
	{
		for (const FAbcTrait& T : Traits)
		{
			const FAbcMultiname& M = File.Multinames[T.Name];
			const int32 Name = M.Name;
			const int32 Ns = M.NsSet.Num() ? M.NsSet[0] : Vm.PublicNs;
			auto NewMethod = [&](int32 Method) -> FFunction*
			{
				FFunction* F = Vm.New<FFunction>(Vm.FunctionClass);
				F->Abc = &File;
				F->Method = Method;
				F->Scope = Scope;
				F->Declaring = Declaring;
				F->bIsMethod = true;
				F->Name = (Declaring ? Declaring->Name + (bStatic ? TEXT(".") : TEXT("/")) : FString()) + Vm.AtomText(Name);
				return F;
			};
			switch (T.Kind)
			{
			case FAbcTrait::Slot:
			case FAbcTrait::Const:
			case FAbcTrait::Class:
			case FAbcTrait::Function:
			{
				FBinding* Existing = Into.FindExact(Name, Ns);
				int32 Slot;
				if (Existing && (Existing->Kind == EBind::Slot || Existing->Kind == EBind::Const)) Slot = Existing->Slot;
				else if (T.SlotId > 0)
				{
					Slot = T.SlotId - 1;
					if (Into.SlotDefaults.Num() <= Slot)
					{
						Into.SlotDefaults.SetNum(Slot + 1);
						Into.SlotTypes.SetNum(Slot + 1);
					}
				}
				else
				{
					Slot = Into.SlotDefaults.AddDefaulted();
					Into.SlotTypes.AddDefaulted();
				}
				FBinding& B = Into.Add(Name, Ns);
				B.Kind = T.Kind == FAbcTrait::Const ? EBind::Const : EBind::Slot;
				B.Slot = Slot;
				ESlotType Type = ESlotType::Any;
				FValue Default;
				if (T.Kind == FAbcTrait::Slot || T.Kind == FAbcTrait::Const)
				{
					Type = TypeOfName(File, T.TypeName);
					if (T.ValueIndex) Default = Vm.Coerce(DefaultValue(File, T.ValueKind, T.ValueIndex), Type);
					else switch (Type)
					{
					case ESlotType::Int: case ESlotType::UInt: Default = FValue::Int(0); break;
					case ESlotType::Number: Default = FValue::Number(std::numeric_limits<double>::quiet_NaN()); break;
					case ESlotType::Boolean: Default = FValue::Bool(false); break;
					case ESlotType::Any: Default = FValue(); break;
					default: Default = FValue::Null(); break;
					}
				}
				else if (T.Kind == FAbcTrait::Function)
				{
					FFunction* F = NewMethod(T.MethodIndex);
					F->bIsMethod = false;
					Default = FValue::Object(F);
				}
				else
				{
					Default = FValue::Null();
				}
				Into.SlotDefaults[Slot] = Default;
				Into.SlotTypes[Slot] = Type;
				break;
			}
			case FAbcTrait::Method:
			{
				FBinding& B = Into.Add(Name, Ns);
				B.Kind = EBind::Method;
				B.Method = NewMethod(T.MethodIndex);
				B.Getter = B.Setter = nullptr;
				break;
			}
			case FAbcTrait::Getter:
			case FAbcTrait::Setter:
			{
				FBinding& B = Into.Add(Name, Ns);
				if (B.Kind != EBind::Accessor) { B.Getter = B.Setter = nullptr; B.Method = nullptr; }
				B.Kind = EBind::Accessor;
				(T.Kind == FAbcTrait::Getter ? B.Getter : B.Setter) = NewMethod(T.MethodIndex);
				break;
			}
			default:
				break;
			}
		}
		if (SlotsOf) SlotsOf->Slots.SetNum(Into.SlotDefaults.Num());
	}

	FClass* FVm::FImpl::NewClass(FAbcFile& File, int32 Index, FClass* Base, const TArray<FValue>& OuterScope)
	{
		const FAbcInstance& I = File.Instances[Index];
		const FAbcClassInfo& CI = File.Classes[Index];
		FClass* C = new FClass();
		Vm.Adopt(C, Vm.ClassClass);
		const FAbcMultiname& M = File.Multinames[I.Name];
		C->NameAtom = M.Name;
		C->Name = Vm.AtomText(M.Name);
		C->NameNs = M.NsSet.Num() ? M.NsSet[0] : Vm.PublicNs;
		C->Package = Vm.NamespaceUri(C->NameNs);
		C->Super = Base;
		C->bInterface = (I.Flags & 0x04) != 0;
		C->bDynamic = !(I.Flags & 0x01);
		C->ProtectedNs = I.ProtectedNs;
		C->Primitive = ESlotType::Object;
		C->Prototype = Vm.NewObject();
		C->Scope = OuterScope;
		C->Scope.Add(FValue::Object(C));
		File.ClassObjects[Index] = C;

		// Instance traits: the base's, its protected names seen through this class's protected namespace too.
		C->Instance = NewTraits(Base ? Base->Instance : nullptr);
		if (Base && Base->ProtectedNs != INDEX_NONE && C->ProtectedNs != INDEX_NONE)
		{
			for (auto& E : C->Instance->Bindings)
			{
				TArray<FBinding, TInlineAllocator<1>> Aliases;
				for (const FBinding& B : E.Value) if (B.Ns == Base->ProtectedNs) { FBinding A = B; A.Ns = C->ProtectedNs; Aliases.Add(A); }
				for (const FBinding& A : Aliases)
				{
					bool bHave = false;
					for (const FBinding& B : E.Value) bHave |= B.Ns == A.Ns;
					if (!bHave) E.Value.Add(A);
				}
			}
		}
		ApplyTraits(File, I.Traits, *C->Instance, C->Scope, C, false, nullptr);
		// (A method overriding an ancestor's protected one replaced only this class's alias: point every ancestor's
		// protected name at it too, so their own code calls the override: UIComponent's constructor calling configUI
		// reaches LabelButton's past BaseButton.)
		if (Base && C->ProtectedNs != INDEX_NONE)
		{
			TArray<int32, TInlineAllocator<8>> Ancestors;
			for (const FClass* K = Base; K; K = K->Super) if (K->ProtectedNs != INDEX_NONE) Ancestors.Add(K->ProtectedNs);
			for (auto& E : C->Instance->Bindings)
			{
				const FBinding* Own = nullptr;
				for (const FBinding& B : E.Value) if (B.Ns == C->ProtectedNs) Own = &B;
				if (!Own) continue;
				const FBinding Copy = *Own;
				for (FBinding& B : E.Value)
				{
					if (B.Ns != C->ProtectedNs && Ancestors.Contains(B.Ns)) B = FBinding{ B.Ns, Copy.Kind, Copy.Slot, Copy.Method, Copy.Getter, Copy.Setter };
				}
			}
		}

		// Interfaces: their names (in their own namespaces) bound to this class's public ones.
		for (const int32 IfaceName : I.Interfaces)
		{
			if (FClass* Iface = ResolveType(File, IfaceName)) C->Interfaces.Add(Iface);
		}
		TArray<FClass*> AllInterfaces;
		TFunction<void(FClass*)> Collect = [&](FClass* K)
		{
			if (!K || AllInterfaces.Contains(K)) return;
			AllInterfaces.Add(K);
			for (FClass* S : K->Interfaces) Collect(S);
		};
		for (FClass* K = C; K; K = K->Super) for (FClass* Iface : K->Interfaces) Collect(Iface);
		if (!C->bInterface)
		{
			for (FClass* Iface : AllInterfaces)
			{
				if (!Iface->Instance) continue;
				for (const auto& E : Iface->Instance->Bindings)
				{
					const int32 Public[1] = { Vm.PublicNs };
					const FBinding* Impl = C->Instance->Find(Vm, E.Key, Public);
					if (!Impl) continue;
					const FBinding Copy = *Impl;
					for (const FBinding& IB : E.Value)
					{
						if (!C->Instance->FindExact(E.Key, IB.Ns))
						{
							FBinding& A = C->Instance->Add(E.Key, IB.Ns);
							A = Copy;
							A.Ns = IB.Ns;
						}
					}
				}
			}
		}

		FFunction* Init = Vm.New<FFunction>(Vm.FunctionClass);
		Init->Abc = &File;
		Init->Method = I.Init;
		Init->Scope = C->Scope;
		Init->Declaring = C;
		Init->Name = C->Name;
		C->Init = Init;

		C->Traits = NewTraits(Vm.ClassClass->Instance);
		ApplyTraits(File, CI.Traits, *C->Traits, C->Scope, C, true, C);
		C->Slots = C->Traits->SlotDefaults;

		FFunction* CInit = Vm.New<FFunction>(Vm.FunctionClass);
		CInit->Abc = &File;
		CInit->Method = CI.Init;
		CInit->Scope = C->Scope;
		CInit->Declaring = C;
		CInit->Name = C->Name + TEXT("$cinit");
		Vm.Root(C);
		Invoke(CInit, FValue::Object(C), {});
		Vm.Unroot(C);
		return C;
	}
}
