// SPDX-License-Identifier: MIT
// The top-level classes and functions of ActionScript 3 (Object, Function, Array, String, Number, Math, Error...), as
// the language reference describes them.
#include "As3Internal.h"
#include "Internationalization/Regex.h"
#include "Misc/DateTime.h"
#include "Algo/Reverse.h"
#include "Algo/StableSort.h"
#include <cmath>

namespace CEUI::As3
{
	namespace
	{
		/** Where Sub first is in T at or after From (-1 if not); FString::Find clamps its start inside the string. */
		int32 FindFrom(const FString& T, const FString& Sub, int32 From)
		{
			From = FMath::Max(From, 0);
			if (Sub.IsEmpty()) return FMath::Min(From, T.Len());
			for (int32 i = From; i + Sub.Len() <= T.Len(); ++i)
			{
				if (FCString::Strncmp(*T + i, *Sub, Sub.Len()) == 0) return i;
			}
			return INDEX_NONE;
		}
		using FArgs = TArrayView<const FValue>;
		const FValue& BArg(FArgs Args, int32 i) { static const FValue None; return Args.IsValidIndex(i) ? Args[i] : None; }
		FArray* AsArray(const FValue& V) { FObject* O = V.AsObject(); return O && O->Kind == EKind::Array ? static_cast<FArray*>(O) : nullptr; }
		double NaN() { return std::numeric_limits<double>::quiet_NaN(); }

		/** Relative index (negative from the end), clamped to 0..Len. */
		int32 RelIndex(FVm& Vm, const FValue& V, int32 Len, int32 Default)
		{
			if (V.IsUndefined()) return Default;
			double D = Vm.ToNumber(V);
			if (FMath::IsNaN(D)) D = 0;
			D = D < 0 ? FMath::Max(0.0, Len + D) : FMath::Min(double(Len), D);
			return int32(D);
		}

		// -------------------------------------------------------------------- RegExp state
		struct FRegExp
		{
			FString Source;
			bool bGlobal = false, bIgnoreCase = false, bMultiline = false;
			TSharedPtr<FRegexPattern> Pattern;
		};
		const void* RegExpTag() { static int32 Tag; return &Tag; }
		FRegExp* AsRegExp(const FValue& V)
		{
			FObject* O = V.AsObject();
			if (!O || O->Kind != EKind::RegExp) return nullptr;
			FNativeObject* N = static_cast<FNativeObject*>(O);
			return static_cast<FRegExp*>(N->State.Get());
		}

		struct FMatch
		{
			int32 Start = 0, End = 0;
			TArray<FString> Groups; // 0 = whole
			TArray<bool> Matched;
		};
		bool FindMatch(const FRegExp& Re, const FString& Text, int32 From, FMatch& Out)
		{
			if (!Re.Pattern || From > Text.Len()) return false;
			FRegexMatcher M(*Re.Pattern, Text);
			M.SetLimits(From, Text.Len());
			if (!M.FindNext()) return false;
			Out.Start = M.GetMatchBeginning();
			Out.End = M.GetMatchEnding();
			Out.Groups.Reset();
			Out.Matched.Reset();
			for (int32 g = 0; g < 32; ++g)
			{
				const int32 B = M.GetCaptureGroupBeginning(g);
				if (g > 0 && B == INDEX_NONE && M.GetCaptureGroupEnding(g) == INDEX_NONE)
				{
					// (no way to ask the group count: stop at the first group that doesn't exist past those that matched)
					bool bAnyLater = false;
					for (int32 k = g + 1; k < 32 && !bAnyLater; ++k) bAnyLater = M.GetCaptureGroupBeginning(k) != INDEX_NONE;
					if (!bAnyLater) break;
				}
				Out.Groups.Add(B == INDEX_NONE ? FString() : M.GetCaptureGroup(g));
				Out.Matched.Add(B != INDEX_NONE);
			}
			return true;
		}

		/** "$1", "$&"... in a replacement. */
		FString ExpandReplacement(const FString& Replacement, const FString& Text, const FMatch& M)
		{
			FString Out;
			for (int32 i = 0; i < Replacement.Len(); ++i)
			{
				const TCHAR C = Replacement[i];
				if (C == '$' && i + 1 < Replacement.Len())
				{
					const TCHAR N = Replacement[i + 1];
					if (N == '$') { Out += TEXT("$"); ++i; continue; }
					if (N == '&') { Out += M.Groups.Num() ? M.Groups[0] : FString(); ++i; continue; }
					if (N == '`') { Out += Text.Left(M.Start); ++i; continue; }
					if (N == '\'') { Out += Text.Mid(M.End); ++i; continue; }
					if (FChar::IsDigit(N))
					{
						int32 G = N - '0';
						int32 Used = 1;
						if (i + 2 < Replacement.Len() && FChar::IsDigit(Replacement[i + 2]) && (G * 10 + (Replacement[i + 2] - '0')) < M.Groups.Num())
						{
							G = G * 10 + (Replacement[i + 2] - '0');
							Used = 2;
						}
						if (G > 0 && G < M.Groups.Num()) { Out += M.Groups[G]; i += Used; continue; }
					}
				}
				Out += C;
			}
			return Out;
		}

		// -------------------------------------------------------------------- JSON
		struct FJsonParser
		{
			FVm& Vm;
			const FString& S;
			int32 Pos = 0;
			bool bError = false;
			void Skip() { while (Pos < S.Len() && FChar::IsWhitespace(S[Pos])) ++Pos; }
			FValue Value()
			{
				Skip();
				if (Pos >= S.Len()) { bError = true; return FValue(); }
				const TCHAR C = S[Pos];
				if (C == '{')
				{
					++Pos;
					FObject* O = Vm.NewObject();
					Skip();
					if (Pos < S.Len() && S[Pos] == '}') { ++Pos; return FValue::Object(O); }
					while (!bError)
					{
						Skip();
						const FValue K = String();
						Skip();
						if (Pos >= S.Len() || S[Pos] != ':') { bError = true; break; }
						++Pos;
						const FValue V = Value();
						O->SetDynamic(Vm.Atom(K.S), V);
						Skip();
						if (Pos < S.Len() && S[Pos] == ',') { ++Pos; continue; }
						if (Pos < S.Len() && S[Pos] == '}') { ++Pos; break; }
						bError = true;
					}
					return FValue::Object(O);
				}
				if (C == '[')
				{
					++Pos;
					FArray* A = Vm.NewArray();
					Skip();
					if (Pos < S.Len() && S[Pos] == ']') { ++Pos; return FValue::Object(A); }
					while (!bError)
					{
						A->Items.Add(Value());
						Skip();
						if (Pos < S.Len() && S[Pos] == ',') { ++Pos; continue; }
						if (Pos < S.Len() && S[Pos] == ']') { ++Pos; break; }
						bError = true;
					}
					return FValue::Object(A);
				}
				if (C == '"') return String();
				if (S.Mid(Pos, 4) == TEXT("true")) { Pos += 4; return FValue::Bool(true); }
				if (S.Mid(Pos, 5) == TEXT("false")) { Pos += 5; return FValue::Bool(false); }
				if (S.Mid(Pos, 4) == TEXT("null")) { Pos += 4; return FValue::Null(); }
				const int32 Start = Pos;
				while (Pos < S.Len() && (FChar::IsDigit(S[Pos]) || S[Pos] == '-' || S[Pos] == '+' || S[Pos] == '.' || S[Pos] == 'e' || S[Pos] == 'E')) ++Pos;
				if (Pos == Start) { bError = true; return FValue(); }
				return FValue::Number(FCString::Atod(*S.Mid(Start, Pos - Start)));
			}
			FValue String()
			{
				if (Pos >= S.Len() || S[Pos] != '"') { bError = true; return FValue::String(FString()); }
				++Pos;
				FString Out;
				while (Pos < S.Len() && S[Pos] != '"')
				{
					TCHAR C = S[Pos++];
					if (C == '\\' && Pos < S.Len())
					{
						const TCHAR E = S[Pos++];
						switch (E)
						{
						case 'n': C = '\n'; break;
						case 't': C = '\t'; break;
						case 'r': C = '\r'; break;
						case 'b': C = '\b'; break;
						case 'f': C = '\f'; break;
						case 'u': C = TCHAR(FParse::HexNumber(*S.Mid(Pos, 4))); Pos += 4; break;
						default: C = E; break;
						}
					}
					Out += C;
				}
				++Pos;
				return FValue::String(Out);
			}
		};

		FString JsonQuote(const FString& S)
		{
			FString Out = TEXT("\"");
			for (const TCHAR C : S)
			{
				switch (C)
				{
				case '"': Out += TEXT("\\\""); break;
				case '\\': Out += TEXT("\\\\"); break;
				case '\n': Out += TEXT("\\n"); break;
				case '\r': Out += TEXT("\\r"); break;
				case '\t': Out += TEXT("\\t"); break;
				default:
					if (C < 0x20) Out += FString::Printf(TEXT("\\u%04x"), int32(C));
					else Out += C;
				}
			}
			return Out + TEXT("\"");
		}

		FString JsonStringify(FVm& Vm, const FValue& V, int32 Depth)
		{
			if (Depth > 64) return TEXT("null");
			switch (V.Type)
			{
			case EType::Undefined: return FString();
			case EType::Null: return TEXT("null");
			case EType::Boolean: return V.B ? TEXT("true") : TEXT("false");
			case EType::Int: case EType::Number: return FMath::IsFinite(V.Num()) ? Vm.ToString(V) : FString(TEXT("null"));
			case EType::String: return JsonQuote(V.S);
			default: break;
			}
			if (FArray* A = AsArray(V))
			{
				TArray<FString> Parts;
				for (const FValue& E : A->Items) { const FString S = JsonStringify(Vm, E, Depth + 1); Parts.Add(S.IsEmpty() ? FString(TEXT("null")) : S); }
				return TEXT("[") + FString::Join(Parts, TEXT(",")) + TEXT("]");
			}
			if (V.O->Kind == EKind::Function) return FString();
			TArray<FString> Parts;
			for (const TPair<int32, FValue>& E : V.O->Dynamic)
			{
				const FString S = JsonStringify(Vm, E.Value, Depth + 1);
				if (!S.IsEmpty()) Parts.Add(JsonQuote(Vm.AtomText(E.Key)) + TEXT(":") + S);
			}
			// Sealed objects: their public variables and getters.
			if (V.O->Traits && V.O->Class != Vm.ObjectClass)
			{
				for (const auto& E : V.O->Traits->Bindings)
				{
					for (const FBinding& B : E.Value)
					{
						if (B.Ns != Vm.PublicNs || B.Kind == EBind::Method) continue;
						const FValue P = Vm.Get(V, Vm.AtomText(E.Key));
						const FString S = JsonStringify(Vm, P, Depth + 1);
						if (!S.IsEmpty()) Parts.Add(JsonQuote(Vm.AtomText(E.Key)) + TEXT(":") + S);
					}
				}
			}
			return TEXT("{") + FString::Join(Parts, TEXT(",")) + TEXT("}");
		}

		// -------------------------------------------------------------------- sorting
		enum ESortFlags : int32 { CaseInsensitive = 1, Descending = 2, UniqueSort = 4, ReturnIndexedArray = 8, Numeric = 16 };

		int32 CompareDefault(FVm& Vm, const FValue& A, const FValue& B, int32 Flags)
		{
			if (A.IsUndefined() && B.IsUndefined()) return 0;
			if (A.IsUndefined()) return 1;
			if (B.IsUndefined()) return -1;
			if (Flags & Numeric)
			{
				const double X = Vm.ToNumber(A), Y = Vm.ToNumber(B);
				return X < Y ? -1 : (X > Y ? 1 : 0);
			}
			const FString X = Vm.ToString(A), Y = Vm.ToString(B);
			return (Flags & CaseInsensitive) ? X.Compare(Y, ESearchCase::IgnoreCase) : FCString::Strcmp(*X, *Y);
		}
	}

	FObject* FVm::FImpl::NewError(const TCHAR* ClassName, const FString& Message, int32 Id)
	{
		FClass* C = nullptr;
		FValue V;
		const int32 A = Vm.Atom(ClassName);
		for (const TCHAR* Package : { TEXT(""), TEXT("flash.errors") })
		{
			FRuntimeName N;
			N.Name = A;
			N.NsSet.Add(Vm.Namespace(ENs::Public, Package));
			if (FObject* G = FindGlobalObject(A, N.NsSet, false))
			{
				const FValue R = GetProperty(FValue::Object(G), N);
				if (R.IsObject() && R.O->Kind == EKind::Class) { C = static_cast<FClass*>(R.O); break; }
			}
		}
		if (!C) C = Vm.ErrorClass;
		FObject* E = Vm.New<FObject>(C, EKind::Error);
		Vm.Set(FValue::Object(E), TEXT("message"), FValue::String(Message));
		Vm.Set(FValue::Object(E), TEXT("errorID"), FValue::Int(Id));
		return E;
	}

	FValue FVm::FImpl::ArrayJoin(FArray* A, const FString& Separator)
	{
		FString Out;
		for (int32 i = 0; i < A->Items.Num(); ++i)
		{
			if (i) Out += Separator;
			if (!A->Items[i].IsNullish()) Out += Vm.ToString(A->Items[i]);
			if (Vm.bError) return FValue();
		}
		return FValue::String(Out);
	}

	void FVm::FImpl::DefineBuiltins()
	{
		FVm& V = Vm;

		// ---------------------------------------------------------------- Object, Class, Function (bootstrapped)
		BuiltinGlobal = new FObject();
		V.Adopt(BuiltinGlobal, nullptr);
		BuiltinGlobal->Traits = NewTraits(nullptr);

		V.ObjectClass = V.DefineClass(TEXT(""), TEXT("Object"), nullptr, nullptr, true);
		FClass* Obj = V.ObjectClass;
		V.DefineMethod(Obj, TEXT("toString"), [](FVm& Vm, const FValue& This, FArgs) -> FValue
		{
			FObject* O = This.AsObject();
			if (!O) return FValue::String(Vm.ToString(This));
			if (O->Kind == EKind::Class) return FValue::String(TEXT("[class ") + static_cast<FClass*>(O)->Name + TEXT("]"));
			if (O->Kind == EKind::Function) return FValue::String(TEXT("function Function() {}"));
			return FValue::String(TEXT("[object ") + (O->Class ? O->Class->Name : FString(TEXT("Object"))) + TEXT("]"));
		});
		V.DefineMethod(Obj, TEXT("toLocaleString"), [](FVm& Vm, const FValue& This, FArgs) { return FValue::String(Vm.ToString(This)); });
		V.DefineMethod(Obj, TEXT("valueOf"), [](FVm&, const FValue& This, FArgs) { return This; });
		V.DefineMethod(Obj, TEXT("hasOwnProperty"), [this](FVm& Vm, const FValue& This, FArgs Args)
		{
			FRuntimeName N;
			N.Key = BArg(Args, 0);
			N.bHasKey = true;
			N.Name = Vm.Atom(Vm.ToString(N.Key));
			N.NsSet.Add(Vm.PublicNs);
			return FValue::Bool(HasProperty(This, N));
		});
		V.DefineMethod(Obj, TEXT("propertyIsEnumerable"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FObject* O = This.AsObject();
			if (FArray* A = AsArray(This))
			{
				const double I = Vm.ToNumber(BArg(Args, 0));
				if (I >= 0 && I < A->Items.Num() && I == FMath::FloorToDouble(I)) return FValue::Bool(true);
			}
			return FValue::Bool(O && O->FindDynamic(Vm.Atom(Vm.ToString(BArg(Args, 0)))));
		});
		V.DefineMethod(Obj, TEXT("setPropertyIsEnumerable"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		V.DefineMethod(Obj, TEXT("isPrototypeOf"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });

		V.ClassClass = V.DefineClass(TEXT(""), TEXT("Class"), Obj);
		V.FunctionClass = V.DefineClass(TEXT(""), TEXT("Function"), Obj, nullptr, true);
		// What was made before these existed gets its class now.
		for (FObject* O : V.Objects)
		{
			if (O->Kind == EKind::Class && !O->Class) O->Class = V.ClassClass;
			if (O->Kind == EKind::Function && !O->Class) { O->Class = V.FunctionClass; O->Traits = V.FunctionClass->Instance; }
		}
		BuiltinGlobal->Class = Obj;
		Obj->Prototype = V.NewObject();
		V.ClassClass->Prototype = V.NewObject();
		V.FunctionClass->Prototype = V.NewObject();
		V.DefineGetter(V.ClassClass, TEXT("prototype"), [](FVm&, const FValue& This, FArgs)
		{
			FObject* O = This.AsObject();
			return O && O->Kind == EKind::Class ? FValue::Object(static_cast<FClass*>(O)->Prototype) : FValue();
		});
		V.DefineMethod(V.FunctionClass, TEXT("call"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			return Vm.Call(This, BArg(Args, 0), Args.Num() > 1 ? Args.Slice(1, Args.Num() - 1) : FArgs());
		});
		V.DefineMethod(V.FunctionClass, TEXT("apply"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(BArg(Args, 1));
			return Vm.Call(This, BArg(Args, 0), A ? FArgs(A->Items) : FArgs());
		});
		V.DefineGetter(V.FunctionClass, TEXT("length"), [](FVm&, const FValue& This, FArgs)
		{
			FObject* O = This.AsObject();
			const FFunction* F = O && O->Kind == EKind::Function ? static_cast<FFunction*>(O) : nullptr;
			if (F && F->Abc && F->Abc->Methods.IsValidIndex(F->Method)) return FValue::Int(F->Abc->Methods[F->Method].ParamTypes.Num());
			return FValue::Int(0);
		});
		V.DefineGetter(V.FunctionClass, TEXT("prototype"), [](FVm& Vm, const FValue& This, FArgs)
		{
			FObject* O = This.AsObject();
			if (!O) return FValue();
			const int32 A = Vm.Atom(TEXT("prototype"));
			if (FValue* P = O->FindDynamic(A)) return *P;
			FObject* P = Vm.NewObject();
			O->SetDynamic(A, FValue::Object(P));
			return FValue::Object(P);
		});

		V.NamespaceClass = V.DefineClass(TEXT(""), TEXT("Namespace"), Obj);
		Xml::Define(V);

		// ---------------------------------------------------------------- Boolean, Number, int, uint
		auto Converter = [&V](FClass* C, FNative Fn) { C->Call = V.NewNative(C->Name, MoveTemp(Fn)); };
		V.BooleanClass = V.DefineClass(TEXT(""), TEXT("Boolean"), Obj);
		V.BooleanClass->Primitive = ESlotType::Boolean;
		Converter(V.BooleanClass, [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Bool(Vm.ToBoolean(BArg(Args, 0))); });
		V.DefineMethod(V.BooleanClass, TEXT("toString"), [](FVm& Vm, const FValue& This, FArgs) { return FValue::String(Vm.ToString(This)); });
		V.DefineMethod(V.BooleanClass, TEXT("valueOf"), [](FVm&, const FValue& This, FArgs) { return This; });

		V.NumberClass = V.DefineClass(TEXT(""), TEXT("Number"), Obj);
		FClass* Num = V.NumberClass;
		Num->Primitive = ESlotType::Number;
		Converter(Num, [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Number(Args.Num() ? Vm.ToNumber(Args[0]) : 0.0); });
		V.DefineMethod(Num, TEXT("toString"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			const int32 Radix = BArg(Args, 0).IsUndefined() ? 10 : Vm.ToInt(BArg(Args, 0));
			return FValue::String(FVm::NumberToString(Vm.ToNumber(This), Radix));
		});
		V.DefineMethod(Num, TEXT("valueOf"), [](FVm& Vm, const FValue& This, FArgs) { return FValue::Number(Vm.ToNumber(This)); });
		V.DefineMethod(Num, TEXT("toFixed"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			const double D = Vm.ToNumber(This);
			const int32 Digits = FMath::Clamp(Vm.ToInt(BArg(Args, 0)), 0, 20);
			if (!FMath::IsFinite(D) || FMath::Abs(D) >= 1e21) return FValue::String(FVm::NumberToString(D));
			FString S = FString::Printf(TEXT("%.*f"), Digits, D);
			if (S.StartsWith(TEXT("-")) && FCString::Atod(*S) == 0.0) S.RightChopInline(1);
			return FValue::String(S);
		});
		V.DefineMethod(Num, TEXT("toPrecision"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			const double D = Vm.ToNumber(This);
			if (BArg(Args, 0).IsUndefined()) return FValue::String(FVm::NumberToString(D));
			const int32 P = FMath::Clamp(Vm.ToInt(BArg(Args, 0)), 1, 21);
			return FValue::String(FString::Printf(TEXT("%.*g"), P, D));
		});
		V.DefineMethod(Num, TEXT("toExponential"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			return FValue::String(FString::Printf(TEXT("%.*e"), FMath::Clamp(Vm.ToInt(BArg(Args, 0)), 0, 20), Vm.ToNumber(This)));
		});
		V.DefineStaticConst(Num, TEXT("MAX_VALUE"), FValue::Number(DBL_MAX));
		V.DefineStaticConst(Num, TEXT("MIN_VALUE"), FValue::Number(4.9406564584124654e-324));
		V.DefineStaticConst(Num, TEXT("NaN"), FValue::Number(NaN()));
		V.DefineStaticConst(Num, TEXT("NEGATIVE_INFINITY"), FValue::Number(-std::numeric_limits<double>::infinity()));
		V.DefineStaticConst(Num, TEXT("POSITIVE_INFINITY"), FValue::Number(std::numeric_limits<double>::infinity()));

		V.IntClass = V.DefineClass(TEXT(""), TEXT("int"), Obj);
		V.IntClass->Instance = Num->Instance;
		V.IntClass->Primitive = ESlotType::Int;
		Converter(V.IntClass, [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Int(Vm.ToInt(BArg(Args, 0))); });
		V.DefineStaticConst(V.IntClass, TEXT("MAX_VALUE"), FValue::Int(MAX_int32));
		V.DefineStaticConst(V.IntClass, TEXT("MIN_VALUE"), FValue::Int(MIN_int32));
		V.UIntClass = V.DefineClass(TEXT(""), TEXT("uint"), Obj);
		V.UIntClass->Instance = Num->Instance;
		V.UIntClass->Primitive = ESlotType::UInt;
		Converter(V.UIntClass, [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Number(double(Vm.ToUInt(BArg(Args, 0)))); });
		V.DefineStaticConst(V.UIntClass, TEXT("MAX_VALUE"), FValue::Number(4294967295.0));
		V.DefineStaticConst(V.UIntClass, TEXT("MIN_VALUE"), FValue::Int(0));

		// ---------------------------------------------------------------- String
		V.StringClass = V.DefineClass(TEXT(""), TEXT("String"), Obj);
		FClass* Str = V.StringClass;
		Str->Primitive = ESlotType::String;
		Converter(Str, [](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(Args.Num() ? Vm.ToString(Args[0]) : FString()); });
		auto S = [](FVm& Vm, const FValue& This) { return This.IsString() ? This.S : Vm.ToString(This); };
		V.DefineGetter(Str, TEXT("length"), [S](FVm& Vm, const FValue& This, FArgs) { return FValue::Int(S(Vm, This).Len()); });
		V.DefineMethod(Str, TEXT("toString"), [S](FVm& Vm, const FValue& This, FArgs) { return FValue::String(S(Vm, This)); });
		V.DefineMethod(Str, TEXT("valueOf"), [S](FVm& Vm, const FValue& This, FArgs) { return FValue::String(S(Vm, This)); });
		V.DefineMethod(Str, TEXT("charAt"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const int32 I = Vm.ToInt(BArg(Args, 0));
			return FValue::String(I >= 0 && I < T.Len() ? FString::Chr(T[I]) : FString());
		});
		V.DefineMethod(Str, TEXT("charCodeAt"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const int32 I = Vm.ToInt(BArg(Args, 0));
			return I >= 0 && I < T.Len() ? FValue::Int(int32(T[I])) : FValue::Number(NaN());
		});
		V.DefineMethod(Str, TEXT("concat"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			FString T = S(Vm, This);
			for (const FValue& A : Args) T += Vm.ToString(A);
			return FValue::String(T);
		});
		V.DefineMethod(Str, TEXT("indexOf"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const FString Find = Vm.ToString(BArg(Args, 0));
			const int32 From = FMath::Clamp(Vm.ToInt(BArg(Args, 1)), 0, T.Len());
			return FValue::Int(FindFrom(T, Find, From));
		});
		V.DefineMethod(Str, TEXT("lastIndexOf"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const FString Find = Vm.ToString(BArg(Args, 0));
			int32 From = BArg(Args, 1).IsUndefined() ? T.Len() : FMath::Clamp(Vm.ToInt(BArg(Args, 1)), 0, T.Len());
			for (int32 i = FMath::Min(From, T.Len() - Find.Len()); i >= 0; --i)
			{
				if (FCString::Strncmp(*T + i, *Find, Find.Len()) == 0) return FValue::Int(i);
			}
			return FValue::Int(-1);
		});
		V.DefineMethod(Str, TEXT("localeCompare"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			return FValue::Int(FMath::Clamp(S(Vm, This).Compare(Vm.ToString(BArg(Args, 0)), ESearchCase::CaseSensitive), -1, 1));
		});
		V.DefineMethod(Str, TEXT("slice"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const int32 A = RelIndex(Vm, BArg(Args, 0), T.Len(), 0);
			const int32 B = RelIndex(Vm, BArg(Args, 1), T.Len(), T.Len());
			return FValue::String(B > A ? T.Mid(A, B - A) : FString());
		});
		V.DefineMethod(Str, TEXT("substring"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			auto Clamp = [&](const FValue& X, int32 Default)
			{
				if (X.IsUndefined()) return Default;
				const double D = Vm.ToNumber(X);
				return FMath::IsNaN(D) ? 0 : int32(FMath::Clamp(D, 0.0, double(T.Len())));
			};
			int32 A = Clamp(BArg(Args, 0), 0), B = Clamp(BArg(Args, 1), T.Len());
			if (A > B) Swap(A, B);
			return FValue::String(T.Mid(A, B - A));
		});
		V.DefineMethod(Str, TEXT("substr"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const int32 A = RelIndex(Vm, BArg(Args, 0), T.Len(), 0);
			const int32 Len = BArg(Args, 1).IsUndefined() ? T.Len() - A : FMath::Max(0, Vm.ToInt(BArg(Args, 1)));
			return FValue::String(T.Mid(A, Len));
		});
		V.DefineMethod(Str, TEXT("toLowerCase"), [S](FVm& Vm, const FValue& This, FArgs) { return FValue::String(S(Vm, This).ToLower()); });
		V.DefineMethod(Str, TEXT("toUpperCase"), [S](FVm& Vm, const FValue& This, FArgs) { return FValue::String(S(Vm, This).ToUpper()); });
		V.DefineMethod(Str, TEXT("toLocaleLowerCase"), [S](FVm& Vm, const FValue& This, FArgs) { return FValue::String(S(Vm, This).ToLower()); });
		V.DefineMethod(Str, TEXT("toLocaleUpperCase"), [S](FVm& Vm, const FValue& This, FArgs) { return FValue::String(S(Vm, This).ToUpper()); });
		V.DefineMethod(Str, TEXT("split"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const uint32 Limit = BArg(Args, 1).IsUndefined() ? MAX_uint32 : Vm.ToUInt(BArg(Args, 1));
			FArray* Out = Vm.NewArray();
			if (BArg(Args, 0).IsUndefined()) { Out->Items.Add(FValue::String(T)); return FValue::Object(Out); }
			if (FRegExp* Re = AsRegExp(BArg(Args, 0)))
			{
				int32 Pos = 0, Last = 0;
				FMatch M;
				while (uint32(Out->Items.Num()) < Limit && FindMatch(*Re, T, Pos, M))
				{
					if (M.End == M.Start) { if (M.Start >= T.Len()) break; Pos = M.Start + 1; if (M.Start == 0) continue; }
					else Pos = M.End;
					Out->Items.Add(FValue::String(T.Mid(Last, M.Start - Last)));
					for (int32 g = 1; g < M.Groups.Num(); ++g) Out->Items.Add(FValue::String(M.Groups[g]));
					Last = M.End;
				}
				if (uint32(Out->Items.Num()) < Limit) Out->Items.Add(FValue::String(T.Mid(Last)));
				return FValue::Object(Out);
			}
			const FString Sep = Vm.ToString(BArg(Args, 0));
			if (Sep.IsEmpty())
			{
				for (int32 i = 0; i < T.Len() && uint32(Out->Items.Num()) < Limit; ++i) Out->Items.Add(FValue::String(FString::Chr(T[i])));
				return FValue::Object(Out);
			}
			int32 Start = 0;
			while (uint32(Out->Items.Num()) < Limit)
			{
				const int32 At = FindFrom(T, Sep, Start);
				if (At == INDEX_NONE) { Out->Items.Add(FValue::String(T.Mid(Start))); break; }
				Out->Items.Add(FValue::String(T.Mid(Start, At - Start)));
				Start = At + Sep.Len();
			}
			return FValue::Object(Out);
		});
		V.DefineMethod(Str, TEXT("replace"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			const FValue Pattern = BArg(Args, 0);
			const FValue With = BArg(Args, 1);
			const bool bFunction = With.IsObject() && With.O->Kind == EKind::Function;
			auto Replacement = [&](const FMatch& M) -> FString
			{
				if (!bFunction) return ExpandReplacement(Vm.ToString(With), T, M);
				TArray<FValue> CallArgs;
				for (const FString& G : M.Groups) CallArgs.Add(FValue::String(G));
				CallArgs.Add(FValue::Int(M.Start));
				CallArgs.Add(FValue::String(T));
				return Vm.ToString(Vm.Call(With, FValue::Null(), CallArgs));
			};
			if (FRegExp* Re = AsRegExp(Pattern))
			{
				FString Out;
				int32 Pos = 0, Last = 0;
				FMatch M;
				while (FindMatch(*Re, T, Pos, M))
				{
					Out += T.Mid(Last, M.Start - Last) + Replacement(M);
					Last = M.End;
					Pos = M.End > M.Start ? M.End : M.End + 1;
					if (!Re->bGlobal || Pos > T.Len()) break;
				}
				return FValue::String(Out + T.Mid(Last));
			}
			const FString Find = Vm.ToString(Pattern);
			const int32 At = T.Find(Find, ESearchCase::CaseSensitive);
			if (At == INDEX_NONE) return FValue::String(T);
			FMatch M;
			M.Start = At;
			M.End = At + Find.Len();
			M.Groups.Add(Find);
			return FValue::String(T.Left(At) + Replacement(M) + T.Mid(M.End));
		});
		V.DefineMethod(Str, TEXT("search"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			if (FRegExp* Re = AsRegExp(BArg(Args, 0))) { FMatch M; return FValue::Int(FindMatch(*Re, T, 0, M) ? M.Start : -1); }
			return FValue::Int(T.Find(Vm.ToString(BArg(Args, 0)), ESearchCase::CaseSensitive));
		});
		V.DefineMethod(Str, TEXT("match"), [S](FVm& Vm, const FValue& This, FArgs Args)
		{
			const FString T = S(Vm, This);
			FRegExp* Re = AsRegExp(BArg(Args, 0));
			if (!Re) return FValue::Null();
			FMatch M;
			if (!Re->bGlobal)
			{
				if (!FindMatch(*Re, T, 0, M)) return FValue::Null();
				FArray* Out = Vm.NewArray();
				for (const FString& G : M.Groups) Out->Items.Add(FValue::String(G));
				Out->SetDynamic(Vm.Atom(TEXT("index")), FValue::Int(M.Start));
				Out->SetDynamic(Vm.Atom(TEXT("input")), FValue::String(T));
				return FValue::Object(Out);
			}
			FArray* Out = Vm.NewArray();
			int32 Pos = 0;
			while (FindMatch(*Re, T, Pos, M))
			{
				Out->Items.Add(FValue::String(M.Groups.Num() ? M.Groups[0] : FString()));
				Pos = M.End > M.Start ? M.End : M.End + 1;
				if (Pos > T.Len()) break;
			}
			return Out->Items.Num() ? FValue::Object(Out) : FValue::Null();
		});
		V.DefineStaticMethod(Str, TEXT("fromCharCode"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			FString Out;
			for (const FValue& A : Args) Out += TCHAR(Vm.ToUInt(A) & 0xFFFF);
			return FValue::String(Out);
		});

		// ---------------------------------------------------------------- Array (and Vector)
		V.ArrayClass = V.DefineClass(TEXT(""), TEXT("Array"), Obj, [](FVm& Vm, FClass* C) -> FObject* { return Vm.New<FArray>(C); }, true);
		FClass* Arr = V.ArrayClass;
		V.SetConstructor(Arr, [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue();
			if (Args.Num() == 1 && Args[0].IsNumber())
			{
				const double N = Args[0].Num();
				if (N < 0 || N != FMath::FloorToDouble(N) || N > 50000000) { Vm.ThrowError(TEXT("RangeError"), TEXT("Error #1005: Array index is not a positive integer."), 1005); return FValue(); }
				A->Items.SetNum(int32(N));
			}
			else A->Items = TArray<FValue>(Args.GetData(), Args.Num());
			return FValue();
		});
		Converter(Arr, [](FVm& Vm, const FValue&, FArgs Args)
		{
			if (Args.Num() == 1 && AsArray(Args[0])) return Args[0];
			return FValue::Object(Vm.NewArray(Args));
		});
		for (const TPair<const TCHAR*, int32>& K : TArray<TPair<const TCHAR*, int32>>{ {TEXT("CASEINSENSITIVE"), 1}, {TEXT("DESCENDING"), 2}, {TEXT("UNIQUESORT"), 4}, {TEXT("RETURNINDEXEDARRAY"), 8}, {TEXT("NUMERIC"), 16} })
		{
			V.DefineStaticConst(Arr, K.Key, FValue::Int(K.Value));
		}
		V.DefineProperty(Arr, TEXT("length"),
			[](FVm&, const FValue& This, FArgs) { FArray* A = AsArray(This); return FValue::Int(A ? A->Items.Num() : 0); },
			[](FVm& Vm, const FValue& This, FArgs Args)
			{
				if (FArray* A = AsArray(This))
				{
					const uint32 N = Vm.ToUInt(BArg(Args, 0));
					if (N > 50000000) { Vm.ThrowError(TEXT("RangeError"), TEXT("Error #1005: Array index is not a positive integer."), 1005); return FValue(); }
					A->Items.SetNum(int32(N));
				}
				return FValue();
			});
		auto Elem = [](FVm& Vm, FArray* A, const FValue& X) { return A->bVector ? Vm.Coerce(X, A->ElementType) : X; };
		V.DefineMethod(Arr, TEXT("push"), [Elem](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue();
			for (const FValue& X : Args) A->Items.Add(Elem(Vm, A, X));
			return FValue::Int(A->Items.Num());
		});
		V.DefineMethod(Arr, TEXT("pop"), [](FVm&, const FValue& This, FArgs)
		{
			FArray* A = AsArray(This);
			return A && A->Items.Num() ? A->Items.Pop() : FValue();
		});
		V.DefineMethod(Arr, TEXT("shift"), [](FVm&, const FValue& This, FArgs)
		{
			FArray* A = AsArray(This);
			if (!A || !A->Items.Num()) return FValue();
			const FValue First = A->Items[0];
			A->Items.RemoveAt(0);
			return First;
		});
		V.DefineMethod(Arr, TEXT("unshift"), [Elem](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue();
			for (int32 i = Args.Num() - 1; i >= 0; --i) A->Items.Insert(Elem(Vm, A, Args[i]), 0);
			return FValue::Int(A->Items.Num());
		});
		V.DefineMethod(Arr, TEXT("splice"), [Elem](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue();
			const int32 Len = A->Items.Num();
			const int32 Start = RelIndex(Vm, BArg(Args, 0), Len, 0);
			const int32 Count = Args.Num() < 2 ? Len - Start : FMath::Clamp(Vm.ToInt(Args[1]), 0, Len - Start);
			FArray* Removed = Vm.NewArray();
			Removed->Items = TArray<FValue>(A->Items.GetData() + Start, Count);
			A->Items.RemoveAt(Start, Count);
			for (int32 i = 2; i < Args.Num(); ++i) A->Items.Insert(Elem(Vm, A, Args[i]), Start + i - 2);
			return FValue::Object(Removed);
		});
		V.DefineMethod(Arr, TEXT("slice"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue();
			const int32 Len = A->Items.Num();
			const int32 B = RelIndex(Vm, BArg(Args, 0), Len, 0);
			const int32 E = RelIndex(Vm, BArg(Args, 1), Len, Len);
			FArray* Out = Vm.New<FArray>(A->Class);
			Out->bVector = A->bVector;
			Out->ElementType = A->ElementType;
			if (E > B) Out->Items = TArray<FValue>(A->Items.GetData() + B, E - B);
			return FValue::Object(Out);
		});
		V.DefineMethod(Arr, TEXT("concat"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			FArray* Out = Vm.New<FArray>(A ? A->Class : Vm.ArrayClass);
			if (A) { Out->Items = A->Items; Out->bVector = A->bVector; Out->ElementType = A->ElementType; }
			for (const FValue& X : Args)
			{
				if (FArray* B = AsArray(X)) Out->Items.Append(B->Items);
				else Out->Items.Add(X);
			}
			return FValue::Object(Out);
		});
		V.DefineMethod(Arr, TEXT("join"), [this](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			return A ? ArrayJoin(A, BArg(Args, 0).IsUndefined() ? FString(TEXT(",")) : Vm.ToString(Args[0])) : FValue::String(FString());
		});
		V.DefineMethod(Arr, TEXT("toString"), [this](FVm&, const FValue& This, FArgs)
		{
			FArray* A = AsArray(This);
			return A ? ArrayJoin(A, TEXT(",")) : FValue::String(FString());
		});
		V.DefineMethod(Arr, TEXT("indexOf"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue::Int(-1);
			for (int32 i = FMath::Max(0, Vm.ToInt(BArg(Args, 1))); i < A->Items.Num(); ++i) if (Vm.StrictEquals(A->Items[i], BArg(Args, 0))) return FValue::Int(i);
			return FValue::Int(-1);
		});
		V.DefineMethod(Arr, TEXT("lastIndexOf"), [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue::Int(-1);
			const int32 From = BArg(Args, 1).IsUndefined() ? A->Items.Num() - 1 : FMath::Min(Vm.ToInt(Args[1]), A->Items.Num() - 1);
			for (int32 i = From; i >= 0; --i) if (Vm.StrictEquals(A->Items[i], BArg(Args, 0))) return FValue::Int(i);
			return FValue::Int(-1);
		});
		V.DefineMethod(Arr, TEXT("reverse"), [](FVm&, const FValue& This, FArgs)
		{
			if (FArray* A = AsArray(This)) Algo::Reverse(A->Items);
			return This;
		});
		auto Iterate = [](FVm& Vm, const FValue& This, FArgs Args, TFunctionRef<bool(int32 Index, const FValue& Item, const FValue& Result)> Each)
		{
			FArray* A = AsArray(This);
			if (!A) return;
			const FValue Fn = BArg(Args, 0);
			const FValue ThisArg = BArg(Args, 1);
			for (int32 i = 0; i < A->Items.Num(); ++i)
			{
				const FValue Item = A->Items[i];
				const FValue CallArgs[3] = { Item, FValue::Int(i), This };
				const FValue R = Vm.Call(Fn, ThisArg, CallArgs);
				if (Vm.HasError() || !Each(i, Item, R)) return;
			}
		};
		V.DefineMethod(Arr, TEXT("forEach"), [Iterate](FVm& Vm, const FValue& This, FArgs Args) { Iterate(Vm, This, Args, [](int32, const FValue&, const FValue&) { return true; }); return FValue(); });
		V.DefineMethod(Arr, TEXT("map"), [Iterate](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* Out = Vm.NewArray();
			Iterate(Vm, This, Args, [Out](int32, const FValue&, const FValue& R) { Out->Items.Add(R); return true; });
			return FValue::Object(Out);
		});
		V.DefineMethod(Arr, TEXT("filter"), [Iterate](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			FArray* Out = Vm.New<FArray>(A ? A->Class : Vm.ArrayClass);
			if (A) { Out->bVector = A->bVector; Out->ElementType = A->ElementType; }
			Iterate(Vm, This, Args, [Out](int32, const FValue& Item, const FValue& R) { if (FVm::ToBoolean(R)) Out->Items.Add(Item); return true; });
			return FValue::Object(Out);
		});
		V.DefineMethod(Arr, TEXT("some"), [Iterate](FVm& Vm, const FValue& This, FArgs Args)
		{
			bool bAny = false;
			Iterate(Vm, This, Args, [&bAny](int32, const FValue&, const FValue& R) { bAny = FVm::ToBoolean(R); return !bAny; });
			return FValue::Bool(bAny);
		});
		V.DefineMethod(Arr, TEXT("every"), [Iterate](FVm& Vm, const FValue& This, FArgs Args)
		{
			bool bAll = true;
			Iterate(Vm, This, Args, [&bAll](int32, const FValue&, const FValue& R) { bAll = FVm::ToBoolean(R); return bAll; });
			return FValue::Bool(bAll);
		});
		auto SortItems = [](FVm& Vm, FArray* A, TFunctionRef<int32(const FValue&, const FValue&)> Cmp, int32 Flags) -> FValue
		{
			TArray<int32> Order;
			for (int32 i = 0; i < A->Items.Num(); ++i) Order.Add(i);
			bool bDuplicate = false;
			Algo::StableSort(Order, [&](int32 X, int32 Y)
			{
				if (Vm.HasError()) return false;
				int32 R = Cmp(A->Items[X], A->Items[Y]);
				if (R == 0) bDuplicate = true;
				if (Flags & Descending) R = -R;
				return R < 0;
			});
			if (Vm.HasError()) return FValue();
			if ((Flags & UniqueSort) && bDuplicate) return FValue::Int(0);
			if (Flags & ReturnIndexedArray)
			{
				FArray* Out = Vm.NewArray();
				for (const int32 I : Order) Out->Items.Add(FValue::Int(I));
				return FValue::Object(Out);
			}
			TArray<FValue> Sorted;
			for (const int32 I : Order) Sorted.Add(A->Items[I]);
			A->Items = MoveTemp(Sorted);
			return FValue::Object(A);
		};
		V.DefineMethod(Arr, TEXT("sort"), [SortItems](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue();
			FValue Fn;
			int32 Flags = 0;
			for (const FValue& X : Args)
			{
				if (X.IsObject() && X.O->Kind == EKind::Function) Fn = X;
				else if (X.IsNumber()) Flags = Vm.ToInt(X);
			}
			if (Fn.IsObject())
			{
				return SortItems(Vm, A, [&](const FValue& X, const FValue& Y)
				{
					const FValue CallArgs[2] = { X, Y };
					const double R = Vm.ToNumber(Vm.Call(Fn, FValue::Null(), CallArgs));
					return R < 0 ? -1 : (R > 0 ? 1 : 0);
				}, Flags);
			}
			return SortItems(Vm, A, [&](const FValue& X, const FValue& Y) { return CompareDefault(Vm, X, Y, Flags); }, Flags);
		});
		V.DefineMethod(Arr, TEXT("sortOn"), [SortItems](FVm& Vm, const FValue& This, FArgs Args)
		{
			FArray* A = AsArray(This);
			if (!A) return FValue();
			TArray<FString> Fields;
			TArray<int32> FieldFlags;
			if (FArray* F = AsArray(BArg(Args, 0))) for (const FValue& X : F->Items) Fields.Add(Vm.ToString(X));
			else Fields.Add(Vm.ToString(BArg(Args, 0)));
			int32 Flags = 0;
			if (FArray* F = AsArray(BArg(Args, 1))) for (const FValue& X : F->Items) FieldFlags.Add(Vm.ToInt(X));
			else Flags = Vm.ToInt(BArg(Args, 1));
			return SortItems(Vm, A, [&](const FValue& X, const FValue& Y)
			{
				for (int32 f = 0; f < Fields.Num(); ++f)
				{
					const int32 FFlags = FieldFlags.IsValidIndex(f) ? FieldFlags[f] : Flags;
					int32 R = CompareDefault(Vm, Vm.Get(X, Fields[f]), Vm.Get(Y, Fields[f]), FFlags);
					if (FFlags & Descending && FieldFlags.IsValidIndex(f)) R = -R;
					if (R) return R;
				}
				return 0;
			}, FieldFlags.Num() ? (Flags & ~Descending) : Flags);
		});

		// Vector.<T>: an array of one type (Vector.<*> holds any; Vector.<int>... convert what they're given).
		V.VectorClass = V.DefineClass(TEXT("__AS3__.vec"), TEXT("Vector"), Obj);
		V.VectorObjectClass = V.DefineClass(TEXT("__AS3__.vec"), TEXT("Vector$object"), Obj, [](FVm& Vm, FClass* C) -> FObject*
		{
			FArray* A = Vm.New<FArray>(C);
			A->bVector = true;
			if (C->VectorOf) A->ElementType = C->VectorOf->Primitive == ESlotType::Object ? ESlotType::Any : C->VectorOf->Primitive;
			return A;
		});
		V.VectorObjectClass->Instance->Bindings = Arr->Instance->Bindings;
		V.SetConstructor(V.VectorObjectClass, [](FVm& Vm, const FValue& This, FArgs Args)
		{
			if (FArray* A = AsArray(This))
			{
				A->Items.SetNum(FMath::Clamp(Vm.ToInt(BArg(Args, 0)), 0, 50000000));
				const FValue Zero = A->ElementType == ESlotType::Int || A->ElementType == ESlotType::UInt ? FValue::Int(0)
					: A->ElementType == ESlotType::Number ? FValue::Number(0) : A->ElementType == ESlotType::Boolean ? FValue::Bool(false) : FValue::Null();
				for (FValue& X : A->Items) X = Zero;
			}
			return FValue();
		});
		V.DefineProperty(V.VectorObjectClass, TEXT("fixed"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Converter(V.VectorObjectClass, [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FObject* C = This.AsObject();
			FArray* From = AsArray(BArg(Args, 0));
			FArray* Out = static_cast<FArray*>(Vm.Construct(C && C->Kind == EKind::Class ? static_cast<FClass*>(C) : Vm.VectorObjectClass));
			if (Out && From) for (const FValue& X : From->Items) Out->Items.Add(Out->bVector ? Vm.Coerce(X, Out->ElementType) : X);
			return FValue::Object(Out);
		});
		V.DefineGlobal(TEXT("__AS3__.vec"), TEXT("Vector$int"), FValue::Object(V.VectorFor(V.IntClass)));
		V.DefineGlobal(TEXT("__AS3__.vec"), TEXT("Vector$uint"), FValue::Object(V.VectorFor(V.UIntClass)));
		V.DefineGlobal(TEXT("__AS3__.vec"), TEXT("Vector$double"), FValue::Object(V.VectorFor(V.NumberClass)));

		// ---------------------------------------------------------------- Math
		FClass* MathClass = V.DefineClass(TEXT(""), TEXT("Math"), Obj);
		auto Unary = [&V, MathClass](const TCHAR* Name, double (*Fn)(double))
		{
			V.DefineStaticMethod(MathClass, Name, [Fn](FVm& Vm, const FValue&, FArgs Args) { return FValue::Number(Fn(Vm.ToNumber(BArg(Args, 0)))); });
		};
		Unary(TEXT("abs"), [](double X) { return std::fabs(X); });
		Unary(TEXT("acos"), [](double X) { return std::acos(X); });
		Unary(TEXT("asin"), [](double X) { return std::asin(X); });
		Unary(TEXT("atan"), [](double X) { return std::atan(X); });
		Unary(TEXT("ceil"), [](double X) { return std::ceil(X); });
		Unary(TEXT("cos"), [](double X) { return std::cos(X); });
		Unary(TEXT("exp"), [](double X) { return std::exp(X); });
		Unary(TEXT("floor"), [](double X) { return std::floor(X); });
		Unary(TEXT("log"), [](double X) { return std::log(X); });
		Unary(TEXT("round"), [](double X) { return std::floor(X + 0.5); });
		Unary(TEXT("sin"), [](double X) { return std::sin(X); });
		Unary(TEXT("sqrt"), [](double X) { return std::sqrt(X); });
		Unary(TEXT("tan"), [](double X) { return std::tan(X); });
		V.DefineStaticMethod(MathClass, TEXT("atan2"), [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Number(std::atan2(Vm.ToNumber(BArg(Args, 0)), Vm.ToNumber(BArg(Args, 1)))); });
		V.DefineStaticMethod(MathClass, TEXT("pow"), [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Number(std::pow(Vm.ToNumber(BArg(Args, 0)), Vm.ToNumber(BArg(Args, 1)))); });
		V.DefineStaticMethod(MathClass, TEXT("random"), [](FVm&, const FValue&, FArgs) { return FValue::Number(FMath::FRand() * 0.99999999); });
		V.DefineStaticMethod(MathClass, TEXT("max"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			double R = -std::numeric_limits<double>::infinity();
			for (const FValue& X : Args) { const double D = Vm.ToNumber(X); if (FMath::IsNaN(D)) return FValue::Number(NaN()); R = FMath::Max(R, D); }
			return FValue::Number(R);
		});
		V.DefineStaticMethod(MathClass, TEXT("min"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			double R = std::numeric_limits<double>::infinity();
			for (const FValue& X : Args) { const double D = Vm.ToNumber(X); if (FMath::IsNaN(D)) return FValue::Number(NaN()); R = FMath::Min(R, D); }
			return FValue::Number(R);
		});
		V.DefineStaticConst(MathClass, TEXT("E"), FValue::Number(2.718281828459045));
		V.DefineStaticConst(MathClass, TEXT("LN10"), FValue::Number(2.302585092994046));
		V.DefineStaticConst(MathClass, TEXT("LN2"), FValue::Number(0.6931471805599453));
		V.DefineStaticConst(MathClass, TEXT("LOG10E"), FValue::Number(0.4342944819032518));
		V.DefineStaticConst(MathClass, TEXT("LOG2E"), FValue::Number(1.4426950408889634));
		V.DefineStaticConst(MathClass, TEXT("PI"), FValue::Number(3.141592653589793));
		V.DefineStaticConst(MathClass, TEXT("SQRT1_2"), FValue::Number(0.7071067811865476));
		V.DefineStaticConst(MathClass, TEXT("SQRT2"), FValue::Number(1.4142135623730951));

		// ---------------------------------------------------------------- Errors
		auto ErrorAllocator = [](FVm& Vm, FClass* C) -> FObject* { return Vm.New<FObject>(C, EKind::Error); };
		V.ErrorClass = V.DefineClass(TEXT(""), TEXT("Error"), Obj, ErrorAllocator, true);
		V.DefineField(V.ErrorClass, TEXT("message"), FValue::String(FString()), ESlotType::String);
		V.DefineField(V.ErrorClass, TEXT("name"), FValue::String(TEXT("Error")), ESlotType::String);
		V.DefineField(V.ErrorClass, TEXT("errorID"), FValue::Int(0), ESlotType::Int);
		auto ErrorInit = [](FVm& Vm, const FValue& This, FArgs Args)
		{
			if (!BArg(Args, 0).IsUndefined()) Vm.Set(This, TEXT("message"), FValue::String(Vm.ToString(Args[0])));
			if (!BArg(Args, 1).IsUndefined()) Vm.Set(This, TEXT("errorID"), FValue::Int(Vm.ToInt(Args[1])));
			// Its class's name (a script's own error subclass names itself in its constructor).
			if (FObject* O = This.AsObject()) if (O->Class && O->Class->bNative) Vm.Set(This, TEXT("name"), FValue::String(O->Class->Name));
			return FValue();
		};
		V.SetConstructor(V.ErrorClass, ErrorInit);
		V.DefineMethod(V.ErrorClass, TEXT("toString"), [](FVm& Vm, const FValue& This, FArgs)
		{
			const FString Message = Vm.ToString(Vm.Get(This, TEXT("message")));
			const FString Name = Vm.ToString(Vm.Get(This, TEXT("name")));
			return FValue::String(Message.IsEmpty() ? Name : Name + TEXT(": ") + Message);
		});
		V.DefineMethod(V.ErrorClass, TEXT("getStackTrace"), [](FVm& Vm, const FValue& This, FArgs) { return FValue::String(Vm.ToString(Vm.Get(This, TEXT("message")))); });
		for (const TCHAR* Name : { TEXT("TypeError"), TEXT("RangeError"), TEXT("ReferenceError"), TEXT("ArgumentError"), TEXT("SecurityError"),
			TEXT("VerifyError"), TEXT("EvalError"), TEXT("SyntaxError"), TEXT("URIError"), TEXT("DefinitionError"), TEXT("UninitializedError") })
		{
			FClass* E = V.DefineClass(TEXT(""), Name, V.ErrorClass, nullptr, true);
			V.SetConstructor(E, ErrorInit);
		}
		for (const TCHAR* Name : { TEXT("IOError"), TEXT("EOFError"), TEXT("IllegalOperationError"), TEXT("InvalidSWFError"), TEXT("MemoryError"), TEXT("ScriptTimeoutError"), TEXT("StackOverflowError") })
		{
			FClass* E = V.DefineClass(TEXT("flash.errors"), Name, V.ErrorClass, nullptr, true);
			V.SetConstructor(E, ErrorInit);
		}

		// ---------------------------------------------------------------- RegExp
		V.RegExpClass = V.DefineClass(TEXT(""), TEXT("RegExp"), Obj, [](FVm& Vm, FClass* C) -> FObject*
		{
			FNativeObject* N = new FNativeObject();
			N->Kind = EKind::RegExp;
			N->StateTag = RegExpTag();
			N->State = MakeShared<FRegExp>();
			Vm.Adopt(N, C);
			return N;
		}, true);
		const int32 LastIndexSlot = V.DefineField(V.RegExpClass, TEXT("lastIndex"), FValue::Int(0), ESlotType::Int);
		V.SetConstructor(V.RegExpClass, [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FRegExp* Re = AsRegExp(This);
			if (!Re) return FValue();
			if (FRegExp* From = AsRegExp(BArg(Args, 0))) { *Re = *From; return FValue(); }
			Re->Source = BArg(Args, 0).IsUndefined() ? FString() : Vm.ToString(Args[0]);
			const FString Flags = BArg(Args, 1).IsUndefined() ? FString() : Vm.ToString(Args[1]);
			Re->bGlobal = Flags.Contains(TEXT("g"), ESearchCase::CaseSensitive);
			Re->bIgnoreCase = Flags.Contains(TEXT("i"), ESearchCase::CaseSensitive);
			Re->bMultiline = Flags.Contains(TEXT("m"), ESearchCase::CaseSensitive);
			FString Pattern = Re->Source;
			FString Prefix;
			if (Re->bIgnoreCase) Prefix += TEXT("i");
			if (Re->bMultiline) Prefix += TEXT("m");
			if (Flags.Contains(TEXT("s"), ESearchCase::CaseSensitive)) Prefix += TEXT("s");
			if (Flags.Contains(TEXT("x"), ESearchCase::CaseSensitive)) Prefix += TEXT("x");
			if (!Prefix.IsEmpty()) Pattern = TEXT("(?") + Prefix + TEXT(")") + Pattern;
			Re->Pattern = MakeShared<FRegexPattern>(Pattern);
			return FValue();
		});
		V.DefineGetter(V.RegExpClass, TEXT("source"), [](FVm&, const FValue& This, FArgs) { FRegExp* Re = AsRegExp(This); return FValue::String(Re ? Re->Source : FString()); });
		V.DefineGetter(V.RegExpClass, TEXT("global"), [](FVm&, const FValue& This, FArgs) { FRegExp* Re = AsRegExp(This); return FValue::Bool(Re && Re->bGlobal); });
		V.DefineGetter(V.RegExpClass, TEXT("ignoreCase"), [](FVm&, const FValue& This, FArgs) { FRegExp* Re = AsRegExp(This); return FValue::Bool(Re && Re->bIgnoreCase); });
		V.DefineGetter(V.RegExpClass, TEXT("multiline"), [](FVm&, const FValue& This, FArgs) { FRegExp* Re = AsRegExp(This); return FValue::Bool(Re && Re->bMultiline); });
		auto Exec = [LastIndexSlot](FVm& Vm, const FValue& This, FArgs Args) -> FValue
		{
			FRegExp* Re = AsRegExp(This);
			FObject* O = This.AsObject();
			if (!Re || !O) return FValue::Null();
			const FString T = Vm.ToString(BArg(Args, 0));
			const int32 From = Re->bGlobal ? Vm.ToInt(O->Slots[LastIndexSlot]) : 0;
			FMatch M;
			if (From > T.Len() || !FindMatch(*Re, T, From, M))
			{
				if (Re->bGlobal) O->Slots[LastIndexSlot] = FValue::Int(0);
				return FValue::Null();
			}
			if (Re->bGlobal) O->Slots[LastIndexSlot] = FValue::Int(M.End > M.Start ? M.End : M.End + 1);
			FArray* Out = Vm.NewArray();
			for (int32 g = 0; g < M.Groups.Num(); ++g) Out->Items.Add(M.Matched[g] ? FValue::String(M.Groups[g]) : FValue());
			Out->SetDynamic(Vm.Atom(TEXT("index")), FValue::Int(M.Start));
			Out->SetDynamic(Vm.Atom(TEXT("input")), FValue::String(T));
			return FValue::Object(Out);
		};
		V.DefineMethod(V.RegExpClass, TEXT("exec"), Exec);
		V.DefineMethod(V.RegExpClass, TEXT("test"), [Exec](FVm& Vm, const FValue& This, FArgs Args) { return FValue::Bool(!Exec(Vm, This, Args).IsNull()); });
		V.DefineMethod(V.RegExpClass, TEXT("toString"), [](FVm&, const FValue& This, FArgs)
		{
			FRegExp* Re = AsRegExp(This);
			if (!Re) return FValue::String(TEXT("//"));
			return FValue::String(TEXT("/") + Re->Source + TEXT("/") + (Re->bGlobal ? TEXT("g") : TEXT("")) + (Re->bIgnoreCase ? TEXT("i") : TEXT("")) + (Re->bMultiline ? TEXT("m") : TEXT("")));
		});

		// ---------------------------------------------------------------- Date (local time, milliseconds since 1970)
		V.DateClass = V.DefineClass(TEXT(""), TEXT("Date"), Obj, [](FVm& Vm, FClass* C) -> FObject* { return Vm.New<FObject>(C, EKind::Date); }, true);
		const int32 TimeSlot = V.DefineField(V.DateClass, TEXT("__time"), FValue::Number(0), ESlotType::Number);
		auto NowMs = []() { return double((FDateTime::Now() - FDateTime(1970, 1, 1)).GetTotalMilliseconds()); };
		V.SetConstructor(V.DateClass, [TimeSlot, NowMs](FVm& Vm, const FValue& This, FArgs Args)
		{
			FObject* O = This.AsObject();
			if (!O) return FValue();
			double Ms = NowMs();
			if (Args.Num() == 1) Ms = Args[0].IsString() ? 0.0 : Vm.ToNumber(Args[0]);
			else if (Args.Num() >= 2)
			{
				const int32 Y = Vm.ToInt(Args[0]), Mo = Vm.ToInt(Args[1]);
				const int32 D = Args.Num() > 2 ? Vm.ToInt(Args[2]) : 1;
				const FDateTime Base(Y, 1, 1);
				FDateTime T = Base + FTimespan::FromDays(0);
				int32 YY = Y + Mo / 12, MM = Mo % 12;
				if (MM < 0) { MM += 12; --YY; }
				T = FDateTime(FMath::Clamp(YY, 1, 9999), MM + 1, 1) + FTimespan::FromDays(D - 1);
				T += FTimespan(Args.Num() > 3 ? Vm.ToInt(Args[3]) : 0, Args.Num() > 4 ? Vm.ToInt(Args[4]) : 0, Args.Num() > 5 ? Vm.ToInt(Args[5]) : 0);
				Ms = (T - FDateTime(1970, 1, 1)).GetTotalMilliseconds() + (Args.Num() > 6 ? Vm.ToNumber(Args[6]) : 0.0);
			}
			O->Slots[TimeSlot] = FValue::Number(Ms);
			return FValue();
		});
		auto DateOf = [TimeSlot](const FValue& This) -> FDateTime
		{
			FObject* O = This.AsObject();
			const double Ms = O && O->Slots.IsValidIndex(TimeSlot) ? O->Slots[TimeSlot].Num() : 0.0;
			return FDateTime(1970, 1, 1) + FTimespan::FromMilliseconds(Ms);
		};
		V.DefineMethod(V.DateClass, TEXT("getTime"), [TimeSlot](FVm&, const FValue& This, FArgs) { FObject* O = This.AsObject(); return O ? O->Slots[TimeSlot] : FValue(); });
		V.DefineMethod(V.DateClass, TEXT("valueOf"), [TimeSlot](FVm&, const FValue& This, FArgs) { FObject* O = This.AsObject(); return O ? O->Slots[TimeSlot] : FValue(); });
		V.DefineMethod(V.DateClass, TEXT("setTime"), [TimeSlot](FVm& Vm, const FValue& This, FArgs Args) { if (FObject* O = This.AsObject()) O->Slots[TimeSlot] = FValue::Number(Vm.ToNumber(BArg(Args, 0))); return FValue(); });
		struct FDatePart { const TCHAR* Name; int32 (*Get)(const FDateTime&); };
		const FDatePart Parts[] = {
			{ TEXT("FullYear"), [](const FDateTime& D) { return D.GetYear(); } },
			{ TEXT("Month"), [](const FDateTime& D) { return D.GetMonth() - 1; } },
			{ TEXT("Date"), [](const FDateTime& D) { return D.GetDay(); } },
			{ TEXT("Day"), [](const FDateTime& D) { return (int32(D.GetDayOfWeek()) + 1) % 7; } },
			{ TEXT("Hours"), [](const FDateTime& D) { return D.GetHour(); } },
			{ TEXT("Minutes"), [](const FDateTime& D) { return D.GetMinute(); } },
			{ TEXT("Seconds"), [](const FDateTime& D) { return D.GetSecond(); } },
			{ TEXT("Milliseconds"), [](const FDateTime& D) { return D.GetMillisecond(); } },
		};
		for (const FDatePart& P : Parts)
		{
			auto Getter = [DateOf, Get = P.Get](FVm&, const FValue& This, FArgs) { return FValue::Int(Get(DateOf(This))); };
			V.DefineMethod(V.DateClass, FString(TEXT("get")) + P.Name, Getter);
			V.DefineMethod(V.DateClass, FString(TEXT("getUTC")) + P.Name, Getter);
			V.DefineGetter(V.DateClass, FString(P.Name).Left(1).ToLower() + FString(P.Name).Mid(1), Getter);
		}
		V.DefineMethod(V.DateClass, TEXT("toString"), [DateOf](FVm&, const FValue& This, FArgs) { return FValue::String(DateOf(This).ToString(TEXT("%a %b %d %H:%M:%S %Y"))); });

		// ---------------------------------------------------------------- JSON
		FClass* Json = V.DefineClass(TEXT(""), TEXT("JSON"), Obj);
		V.DefineStaticMethod(Json, TEXT("parse"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			const FString Text = Vm.ToString(BArg(Args, 0));
			FJsonParser P{ Vm, Text };
			const FValue R = P.Value();
			if (P.bError) { Vm.ThrowError(TEXT("SyntaxError"), TEXT("Error #1132: Invalid JSON parse input."), 1132); return FValue(); }
			return R;
		});
		V.DefineStaticMethod(Json, TEXT("stringify"), [](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(JsonStringify(Vm, BArg(Args, 0), 0)); });

		// ---------------------------------------------------------------- Dictionary (flash.utils)
		V.DictionaryClass = V.DefineClass(TEXT("flash.utils"), TEXT("Dictionary"), Obj, [](FVm& Vm, FClass* C) -> FObject* { return Vm.New<FDictionary>(C); }, true);
		V.SetConstructor(V.DictionaryClass, [](FVm& Vm, const FValue& This, FArgs Args)
		{
			FObject* O = This.AsObject();
			if (O && O->Kind == EKind::Dictionary) static_cast<FDictionary*>(O)->bWeakKeys = Vm.ToBoolean(BArg(Args, 0));
			return FValue();
		});

		// ---------------------------------------------------------------- global functions
		V.DefineGlobal(TEXT(""), TEXT("NaN"), FValue::Number(NaN()));
		V.DefineGlobal(TEXT(""), TEXT("Infinity"), FValue::Number(std::numeric_limits<double>::infinity()));
		V.DefineGlobal(TEXT(""), TEXT("undefined"), FValue());
		V.DefineFunction(TEXT(""), TEXT("trace"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			TArray<FString> Parts;
			for (const FValue& A : Args) Parts.Add(Vm.ToString(A));
			if (Vm.Host.Trace) Vm.Host.Trace(FString::Join(Parts, TEXT(" ")));
			return FValue();
		});
		V.DefineFunction(TEXT(""), TEXT("isNaN"), [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Bool(FMath::IsNaN(Vm.ToNumber(BArg(Args, 0)))); });
		V.DefineFunction(TEXT(""), TEXT("isFinite"), [](FVm& Vm, const FValue&, FArgs Args) { return FValue::Bool(FMath::IsFinite(Vm.ToNumber(BArg(Args, 0)))); });
		V.DefineFunction(TEXT(""), TEXT("parseInt"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			FString T = Vm.ToString(BArg(Args, 0)).TrimStartAndEnd();
			int32 Radix = BArg(Args, 1).IsUndefined() ? 0 : Vm.ToInt(Args[1]);
			bool bNeg = false;
			if (T.StartsWith(TEXT("-")) || T.StartsWith(TEXT("+"))) { bNeg = T[0] == '-'; T.RightChopInline(1); }
			if ((Radix == 0 || Radix == 16) && (T.StartsWith(TEXT("0x")) || T.StartsWith(TEXT("0X")))) { T.RightChopInline(2); Radix = 16; }
			if (Radix == 0) Radix = 10;
			if (Radix < 2 || Radix > 36) return FValue::Number(NaN());
			double R = 0;
			int32 Digits = 0;
			for (const TCHAR C : T)
			{
				int32 D;
				if (C >= '0' && C <= '9') D = C - '0';
				else if (C >= 'a' && C <= 'z') D = C - 'a' + 10;
				else if (C >= 'A' && C <= 'Z') D = C - 'A' + 10;
				else break;
				if (D >= Radix) break;
				R = R * Radix + D;
				++Digits;
			}
			return Digits ? FValue::Number(bNeg ? -R : R) : FValue::Number(NaN());
		});
		V.DefineFunction(TEXT(""), TEXT("parseFloat"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			const FString T = Vm.ToString(BArg(Args, 0)).TrimStart();
			int32 i = 0;
			if (i < T.Len() && (T[i] == '-' || T[i] == '+')) ++i;
			if (T.Mid(i).StartsWith(TEXT("Infinity"))) return FValue::Number(T[0] == '-' ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity());
			const int32 DigitsStart = i;
			while (i < T.Len() && FChar::IsDigit(T[i])) ++i;
			if (i < T.Len() && T[i] == '.') { ++i; while (i < T.Len() && FChar::IsDigit(T[i])) ++i; }
			if (i == DigitsStart || (i == DigitsStart + 1 && T[DigitsStart] == '.')) return FValue::Number(NaN());
			if (i < T.Len() && (T[i] == 'e' || T[i] == 'E'))
			{
				int32 j = i + 1;
				if (j < T.Len() && (T[j] == '-' || T[j] == '+')) ++j;
				if (j < T.Len() && FChar::IsDigit(T[j])) { while (j < T.Len() && FChar::IsDigit(T[j])) ++j; i = j; }
			}
			return FValue::Number(FCString::Atod(*T.Left(i)));
		});
		auto Escape = [](const FString& T, const TCHAR* Keep)
		{
			FString Out;
			for (const TCHAR C : T)
			{
				if (FChar::IsAlnum(C) && C < 128) Out += C;
				else if (FCString::Strchr(Keep, C)) Out += C;
				else
				{
					FTCHARToUTF8 U(FString::Chr(C));
					for (int32 b = 0; b < U.Length(); ++b) Out += FString::Printf(TEXT("%%%02X"), uint8(U.Get()[b]));
				}
			}
			return Out;
		};
		auto Unescape = [](const FString& T)
		{
			TArray<uint8> Bytes;
			for (int32 i = 0; i < T.Len(); ++i)
			{
				if (T[i] == '%' && i + 2 < T.Len() && FChar::IsHexDigit(T[i + 1]) && FChar::IsHexDigit(T[i + 2]))
				{
					Bytes.Add(uint8(FParse::HexNumber(*T.Mid(i + 1, 2))));
					i += 2;
				}
				else
				{
					FTCHARToUTF8 U(FString::Chr(T[i]));
					Bytes.Append(reinterpret_cast<const uint8*>(U.Get()), U.Length());
				}
			}
			FUTF8ToTCHAR Back(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
			return FString(Back.Length(), Back.Get());
		};
		V.DefineFunction(TEXT(""), TEXT("encodeURIComponent"), [Escape](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(Escape(Vm.ToString(BArg(Args, 0)), TEXT("-_.!~*'()"))); });
		V.DefineFunction(TEXT(""), TEXT("encodeURI"), [Escape](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(Escape(Vm.ToString(BArg(Args, 0)), TEXT("-_.!~*'();/?:@&=+$,#"))); });
		V.DefineFunction(TEXT(""), TEXT("escape"), [Escape](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(Escape(Vm.ToString(BArg(Args, 0)), TEXT("@-_.*+/"))); });
		V.DefineFunction(TEXT(""), TEXT("decodeURIComponent"), [Unescape](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(Unescape(Vm.ToString(BArg(Args, 0)))); });
		V.DefineFunction(TEXT(""), TEXT("decodeURI"), [Unescape](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(Unescape(Vm.ToString(BArg(Args, 0)))); });
		V.DefineFunction(TEXT(""), TEXT("unescape"), [Unescape](FVm& Vm, const FValue&, FArgs Args) { return FValue::String(Unescape(Vm.ToString(BArg(Args, 0)))); });
		V.DefineFunction(TEXT(""), TEXT("isXMLName"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });

		// flash.utils functions that need no display list.
		V.DefineFunction(TEXT("flash.utils"), TEXT("getTimer"), [](FVm& Vm, const FValue&, FArgs) { return FValue::Int(Vm.GetTimer()); });
		V.DefineFunction(TEXT("flash.utils"), TEXT("getQualifiedClassName"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			const FValue X = BArg(Args, 0);
			FObject* O = X.AsObject();
			if (O && O->Kind == EKind::Class) return FValue::String(static_cast<FClass*>(O)->QualifiedName());
			if (X.Type == EType::Int) return FValue::String(TEXT("int"));
			FClass* C = Vm.ClassOf(X);
			return FValue::String(C ? C->QualifiedName() : (X.IsNull() ? FString(TEXT("null")) : FString(TEXT("void"))));
		});
		V.DefineFunction(TEXT("flash.utils"), TEXT("getQualifiedSuperclassName"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			FObject* O = BArg(Args, 0).AsObject();
			FClass* C = O && O->Kind == EKind::Class ? static_cast<FClass*>(O) : Vm.ClassOf(BArg(Args, 0));
			return C && C->Super ? FValue::String(C->Super->QualifiedName()) : FValue::Null();
		});
		V.DefineFunction(TEXT("flash.utils"), TEXT("getDefinitionByName"), [](FVm& Vm, const FValue&, FArgs Args)
		{
			FValue Out;
			const FString Name = Vm.ToString(BArg(Args, 0));
			if (!Vm.FindGlobal(Name, Out)) Vm.ThrowError(TEXT("ReferenceError"), FString::Printf(TEXT("Error #1065: Variable %s is not defined."), *Name), 1065);
			return Out;
		});
		V.DefineFunction(TEXT("flash.utils"), TEXT("describeType"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
	}
}
