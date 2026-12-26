// SPDX-License-Identifier: MIT
// Papyrus Common Library (System:*): its value functions that need no game (strings, characters, numbers, maths,
// operators on Var values, arrays, assertions, paths, regular expressions, structs). Written from the library's
// published declarations (its .pex files: names, parameters, structs); the DLL is never used. Where a name leaves
// the rule open the engine follows its other functions:
// - Positions and counts: a start index (below 0: 0) and a count (below 1: to the end); -1 when not found.
// - Text comparisons keep case (as C++'s do), Equals-style questions on paths ignore it (Windows paths).
// - Angles are degrees, as Papyrus's own Math (Acos already answers in degrees).
// - New arrays: Papyrus's 128-item limit.
#include "CEScriptState.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEScript/ScriptVM.h"
#include "Internationalization/Regex.h"
#include "Misc/Paths.h"
#include <cmath>

using namespace CEScript;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;
	constexpr int32 MaxItems = 128;

	TSharedPtr<CEScript::FScriptArray> PclValueArray(FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		return A;
	}
	SV PclValueStrings(const TArray<FString>& In)
	{
		TSharedPtr<CEScript::FScriptArray> A = PclValueArray(TEXT("String"));
		for (const FString& S : In) if (A->Items.Num() < MaxItems) A->Items.Add(SV::MakeString(S));
		return SV::MakeArray(A);
	}

	/** Papyrus equality on values: numbers by value, text without case, objects by game object, arrays and structs by
	 *  their items when bDeep (else the same one). */
	bool ValueEquals(const SV& A, const SV& B, bool bDeep)
	{
		const bool bNumA = A.Type == EType::Int || A.Type == EType::Float || A.Type == EType::Bool;
		const bool bNumB = B.Type == EType::Int || B.Type == EType::Float || B.Type == EType::Bool;
		if (bNumA && bNumB) return A.AsFloat() == B.AsFloat();
		if (A.Type != B.Type) return false;
		switch (A.Type)
		{
		case EType::None: return true;
		case EType::String: return A.String.Equals(B.String, ESearchCase::IgnoreCase);
		case EType::Object:
		{
			if (!A.Object || !B.Object) return A.Object == B.Object;
			const TSharedPtr<FScriptGameObject> OA = A.Object->Owner.Pin(), OB = B.Object->Owner.Pin();
			return OA && OB ? OA == OB : A.Object == B.Object;
		}
		case EType::Array:
		{
			if (A.Array == B.Array) return true;
			if (!bDeep || !A.Array || !B.Array || A.Array->Items.Num() != B.Array->Items.Num()) return false;
			for (int32 i = 0; i < A.Array->Items.Num(); ++i) if (!ValueEquals(A.Array->Items[i], B.Array->Items[i], true)) return false;
			return true;
		}
		case EType::Struct:
		{
			if (A.Struct == B.Struct) return true;
			if (!bDeep || !A.Struct || !B.Struct || A.Struct->Def != B.Struct->Def || A.Struct->Members.Num() != B.Struct->Members.Num()) return false;
			for (int32 i = 0; i < A.Struct->Members.Num(); ++i) if (!ValueEquals(A.Struct->Members[i], B.Struct->Members[i], true)) return false;
			return true;
		}
		default: return false;
		}
	}
	/** The same thing: arrays, structs and objects the very one, other values equal. */
	bool SameRef(const SV& A, const SV& B)
	{
		if (A.Type != B.Type) return false;
		switch (A.Type)
		{
		case EType::Object: return A.Object == B.Object;
		case EType::Array: return A.Array == B.Array;
		case EType::Struct: return A.Struct == B.Struct;
		default: return ValueEquals(A, B, false);
		}
	}
	/** Ordering for the range checks: numbers by value, text without case; others don't order (0). */
	int32 PclOrder(const SV& A, const SV& B)
	{
		if (A.Type == EType::String && B.Type == EType::String) return A.String.Compare(B.String, ESearchCase::IgnoreCase);
		const double L = A.AsFloat(), R = B.AsFloat();
		return L < R ? -1 : L > R ? 1 : 0;
	}
	SV PclCopyValue(const SV& V, bool bDeep)
	{
		if (V.Type == EType::Array && V.Array)
		{
			TSharedPtr<CEScript::FScriptArray> A = PclValueArray(V.Array->ElementType);
			for (const SV& X : V.Array->Items) A->Items.Add(bDeep ? PclCopyValue(X, true) : X);
			return SV::MakeArray(A);
		}
		if (V.Type == EType::Struct && V.Struct)
		{
			TSharedPtr<FScriptStruct> St = MakeShared<FScriptStruct>();
			St->Def = V.Struct->Def;
			for (const SV& X : V.Struct->Members) St->Members.Add(bDeep ? PclCopyValue(X, true) : X);
			SV R;
			R.Type = EType::Struct;
			R.Struct = St;
			return R;
		}
		return V;
	}
	/** The game's raw value types (as script extenders number them): arrays are their element's plus 10. */
	int32 RawType(const SV& V)
	{
		auto Of = [](EType T, FName Element) -> int32
		{
			switch (T)
			{
			case EType::Object: return 1;
			case EType::String: return 2;
			case EType::Int: return 3;
			case EType::Float: return 4;
			case EType::Bool: return 5;
			case EType::Struct: return 7;
			default: break;
			}
			const FString E = Element.ToString();
			if (E.Equals(TEXT("String"), ESearchCase::IgnoreCase)) return 2;
			if (E.Equals(TEXT("Int"), ESearchCase::IgnoreCase)) return 3;
			if (E.Equals(TEXT("Float"), ESearchCase::IgnoreCase)) return 4;
			if (E.Equals(TEXT("Bool"), ESearchCase::IgnoreCase)) return 5;
			if (E.Equals(TEXT("Var"), ESearchCase::IgnoreCase)) return 6;
			if (E.Contains(TEXT("#"))) return 7;
			return 1;
		};
		if (V.Type == EType::Array) return V.Array ? 10 + Of(EType::None, V.Array->ElementType) : 0;
		return V.Type == EType::None ? 0 : Of(V.Type, NAME_None);
	}

	/** Start/count into [Begin, End) over Len items. */
	void PclWindow(int32 Len, int32 Start, int32 Count, int32& Begin, int32& End)
	{
		Begin = FMath::Clamp(Start, 0, Len);
		End = Count > 0 ? FMath::Min(Len, Begin + Count) : Len;
	}
	/** Characters to trim (empty: white space). */
	bool TrimsChar(TCHAR Ch, const FString& Set) { return Set.IsEmpty() ? FChar::IsWhitespace(Ch) : Set.Contains(FString(1, &Ch), ESearchCase::CaseSensitive); }
	/** Every character passes (empty text: no). */
	bool AllChars(const FString& S, TFunctionRef<bool(TCHAR)> Test)
	{
		if (S.IsEmpty()) return false;
		for (const TCHAR Ch : S) if (!Test(Ch)) return false;
		return true;
	}
	/** Padding text repeated to fill Width characters. */
	FString Padding(int32 Width, const FString& Pad)
	{
		FString Out;
		const FString P = Pad.IsEmpty() ? FString(TEXT(" ")) : Pad;
		while (Out.Len() < Width) Out += P;
		return Out.Left(Width);
	}

	/** A float as text: "" Papyrus's way (up to 6 decimals, no trailing zeros), F<n>/N<n> fixed decimals (N with
	 *  thousands separators), E<n> scientific, G<n> the shorter, P<n> percent, R round-trip. */
	FString FloatText(float F, const FString& Format)
	{
		if (FMath::IsNaN(F)) return TEXT("NaN");
		if (!FMath::IsFinite(F)) return F > 0 ? TEXT("Infinity") : TEXT("-Infinity");
		const TCHAR Kind = Format.IsEmpty() ? TEXT('\0') : FChar::ToUpper(Format[0]);
		const bool bDigits = Format.Len() > 1;
		const int32 Digits = bDigits ? FMath::Clamp(FCString::Atoi(*Format.Mid(1)), 0, 9) : 2;
		switch (Kind)
		{
		case TEXT('F'): return FString::Printf(TEXT("%.*f"), Digits, F);
		case TEXT('N'):
		{
			FString S = FString::Printf(TEXT("%.*f"), Digits, FMath::Abs(F));
			FString Whole = S, Frac;
			S.Split(TEXT("."), &Whole, &Frac);
			for (int32 i = Whole.Len() - 3; i > 0; i -= 3) Whole.InsertAt(i, TEXT(','));
			return (F < 0 ? TEXT("-") : TEXT("")) + Whole + (Frac.IsEmpty() ? FString() : TEXT(".") + Frac);
		}
		case TEXT('E'):
		{
			// d.dddE+xxx (the exponent's case the format's).
			int32 Exp = F != 0.f ? FMath::FloorToInt(std::log10(FMath::Abs(double(F)))) : 0;
			double Mantissa = F / FMath::Pow(10.0, double(Exp));
			FString Digs = FString::Printf(TEXT("%.*f"), bDigits ? Digits : 6, Mantissa);
			if (Digs.StartsWith(TEXT("10")) || Digs.StartsWith(TEXT("-10"))) { ++Exp; Digs = FString::Printf(TEXT("%.*f"), bDigits ? Digits : 6, Mantissa / 10.0); }
			return Digs + (Format[0] == TEXT('e') ? TEXT("e") : TEXT("E")) + (Exp < 0 ? TEXT("-") : TEXT("+")) + FString::Printf(TEXT("%03d"), FMath::Abs(Exp));
		}
		case TEXT('G'): return FString::Printf(TEXT("%.*g"), bDigits ? FMath::Max(Digits, 1) : 6, F);
		case TEXT('P'): return FString::Printf(TEXT("%.*f %%"), Digits, F * 100.f);
		case TEXT('R'): return FString::Printf(TEXT("%.9g"), F);
		default:
		{
			FString S = FString::Printf(TEXT("%.6f"), F);
			while (S.EndsWith(TEXT("0"))) S.LeftChopInline(1);
			if (S.EndsWith(TEXT("."))) S.LeftChopInline(1);
			return S == TEXT("-0") ? FString(TEXT("0")) : S;
		}
		}
	}

	/** Paths: both separators read, "\" written (the game's). */
	FString Slashed(FString P) { P.ReplaceInline(TEXT("/"), TEXT("\\")); return P; }
	TArray<FString> PathParts(const FString& P)
	{
		TArray<FString> Parts;
		Slashed(P).ParseIntoArray(Parts, TEXT("\\"));
		return Parts;
	}
	/** "." and ".." resolved where they can be (leading ".." kept), one separator between parts. */
	FString NormalPath(const FString& In)
	{
		const FString S = Slashed(In);
		const bool bRooted = S.StartsWith(TEXT("\\"));
		TArray<FString> Out;
		for (const FString& Part : PathParts(S))
		{
			if (Part == TEXT(".")) continue;
			if (Part == TEXT("..") && Out.Num() && Out.Last() != TEXT("..")) { Out.Pop(); continue; }
			Out.Add(Part);
		}
		return (bRooted ? TEXT("\\") : TEXT("")) + FString::Join(Out, TEXT("\\"));
	}
	/** Inside the game folder: relative and never above it. */
	bool InSandbox(const FString& In)
	{
		const FString S = Slashed(In);
		if (S.StartsWith(TEXT("\\")) || S.Contains(TEXT(":"))) return false;
		int32 Depth = 0;
		for (const FString& Part : PathParts(S))
		{
			if (Part == TEXT("..")) { if (--Depth < 0) return false; }
			else if (Part != TEXT(".")) ++Depth;
		}
		return true;
	}
	int32 FileNameStart(const FString& S)
	{
		int32 Slash = INDEX_NONE;
		for (int32 i = S.Len() - 1; i >= 0 && Slash == INDEX_NONE; --i) if (S[i] == '\\' || S[i] == '/') Slash = i;
		return Slash + 1;
	}
	/** The extension's "." (none in the file name: INDEX_NONE; a leading dot is a name, not an extension). */
	int32 ExtensionDot(const FString& S)
	{
		const int32 Name = FileNameStart(S);
		const int32 Dot = S.Find(TEXT("."), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		return Dot > Name ? Dot : INDEX_NONE;
	}

	/** Regular expressions (ICU's syntax, which is ECMAScript's in what scripts use). Flags: i case-insensitive. */
	struct FRegexMatchSpan { int32 Begin; int32 End; };
	TArray<FRegexMatchSpan> FindMatches(const FString& S, const FString& Pattern, const FString& Flags, int32 Max)
	{
		TArray<FRegexMatchSpan> Out;
		if (Pattern.IsEmpty()) return Out;
		const FRegexPattern P(Pattern, Flags.Contains(TEXT("i")) ? ERegexPatternFlags::CaseInsensitive : ERegexPatternFlags::None);
		FRegexMatcher M(P, S);
		while ((Max < 1 || Out.Num() < Max) && M.FindNext())
		{
			Out.Add({ M.GetMatchBeginning(), M.GetMatchEnding() });
			if (M.GetMatchEnding() == M.GetMatchBeginning())
			{
				if (M.GetMatchEnding() >= S.Len()) break;
				M.SetLimits(M.GetMatchEnding() + 1, S.Len());
			}
		}
		return Out;
	}
	/** A replacement's $0..$9 and $& are the match's groups ($$ a dollar). */
	FString Substitute(const FString& S, const FString& Pattern, const FString& Replacement, const FString& Flags, int32 Max)
	{
		if (Pattern.IsEmpty()) return S;
		const FRegexPattern P(Pattern, Flags.Contains(TEXT("i")) ? ERegexPatternFlags::CaseInsensitive : ERegexPatternFlags::None);
		FRegexMatcher M(P, S);
		FString Out;
		int32 From = 0, Done = 0;
		while ((Max < 1 || Done < Max) && M.FindNext())
		{
			const int32 B = M.GetMatchBeginning(), E = M.GetMatchEnding();
			Out += S.Mid(From, B - From);
			for (int32 i = 0; i < Replacement.Len(); ++i)
			{
				const TCHAR Ch = Replacement[i];
				if (Ch == '$' && i + 1 < Replacement.Len())
				{
					const TCHAR N = Replacement[i + 1];
					if (N == '$') { Out.AppendChar('$'); ++i; continue; }
					if (N == '&') { Out += S.Mid(B, E - B); ++i; continue; }
					if (FChar::IsDigit(N)) { const int32 G = N - '0'; const int32 GB = M.GetCaptureGroupBeginning(G); if (GB != INDEX_NONE) Out += S.Mid(GB, M.GetCaptureGroupEnding(G) - GB); ++i; continue; }
				}
				Out.AppendChar(Ch);
			}
			From = E;
			++Done;
			if (E == B)
			{
				if (E >= S.Len()) break;
				Out.AppendChar(S[E]);
				From = E + 1;
				M.SetLimits(E + 1, S.Len());
			}
		}
		return Out + S.Mid(From);
	}
	/** Whether a pattern is well formed: brackets, groups and quantifiers in their places (ICU reports none). */
	bool PatternValid(const FString& P)
	{
		int32 Groups = 0;
		bool bClass = false, bCanRepeat = false;
		for (int32 i = 0; i < P.Len(); ++i)
		{
			const TCHAR Ch = P[i];
			if (Ch == '\\') { if (++i >= P.Len()) return false; bCanRepeat = true; continue; }
			if (bClass) { if (Ch == ']') { bClass = false; bCanRepeat = true; } continue; }
			switch (Ch)
			{
			case '[': bClass = true; if (i + 1 < P.Len() && P[i + 1] == '^') ++i; if (i + 1 < P.Len() && P[i + 1] == ']') ++i; break;
			case '(': ++Groups; bCanRepeat = false; if (i + 1 < P.Len() && P[i + 1] == '?') { ++i; } break;
			case ')': if (--Groups < 0) return false; bCanRepeat = true; break;
			case '*': case '+': case '?':
				if (!bCanRepeat) { if (Ch == '?' && i > 0 && (P[i - 1] == '*' || P[i - 1] == '+' || P[i - 1] == '?' || P[i - 1] == '}')) break; return false; }
				bCanRepeat = false;
				break;
			case '{':
			{
				const int32 Close = P.Find(TEXT("}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i);
				if (Close == INDEX_NONE || !bCanRepeat) return false;
				const FString Body = P.Mid(i + 1, Close - i - 1);
				FString Lo, Hi;
				if (!Body.Split(TEXT(","), &Lo, &Hi)) Lo = Body;
				if (Lo.IsEmpty() || !Lo.IsNumeric() || (!Hi.IsEmpty() && !Hi.IsNumeric())) return false;
				i = Close;
				bCanRepeat = false;
				break;
			}
			case '|': case '^': case '$': bCanRepeat = false; break;
			default: bCanRepeat = true; break;
			}
		}
		return Groups == 0 && !bClass;
	}
}

void UCEScriptSubsystem::RegisterPclValueNatives()
{
	FScriptVM& V = *VM;
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Arg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i] : SV(); };
	auto ArrayArg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Array ? C.Args[i].Array : nullptr; };
	auto StringsArg = [ArrayArg](const FNativeCall& C, int32 i)
	{
		TArray<FString> Out;
		if (const TSharedPtr<CEScript::FScriptArray> A = ArrayArg(C, i)) for (const SV& X : A->Items) Out.Add(X.AsString());
		return Out;
	};
	auto Reg = [&V](const TCHAR* Class, const TCHAR* Name, TFunction<void(FNativeCall&)> Fn) { V.RegisterNative(FName(Class), FName(Name), MoveTemp(Fn)); };

	// ================================================================ Strings
	const TCHAR* S = TEXT("System:Strings");
	Reg(S, TEXT("Empty"), [](FNativeCall& C) { C.Result = SV::MakeString(FString()); });
	Reg(S, TEXT("IsEmpty"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(Str(C, 0).IsEmpty()); });
	Reg(S, TEXT("IsBlank"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(Str(C, 0).TrimStartAndEnd().IsEmpty()); });
	Reg(S, TEXT("First"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).Left(1)); });
	Reg(S, TEXT("Last"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).Right(1)); });
	Reg(S, TEXT("CharAt"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); const int32 i = Int(C, 1, 0); C.Result = SV::MakeString(T.IsValidIndex(i) ? T.Mid(i, 1) : FString()); });
	Reg(S, TEXT("CharCodeAt"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); const int32 i = Int(C, 1, 0); C.Result = SV::MakeInt(T.IsValidIndex(i) ? int32(T[i]) : 0); });
	Reg(S, TEXT("ToCharArray"), [Str](FNativeCall& C) { TArray<FString> Out; for (const TCHAR Ch : Str(C, 0)) Out.Add(FString(1, &Ch)); C.Result = PclValueStrings(Out); });
	Reg(S, TEXT("ToUpper"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).ToUpper()); });
	Reg(S, TEXT("ToLower"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).ToLower()); });
	Reg(S, TEXT("Reverse"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).Reverse()); });
	// Papyrus keeps one spelling per text in its string table; here each string is its own, so it comes back as is.
	Reg(S, TEXT("Rehash"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0)); });
	Reg(S, TEXT("Repeat"), [Str, Int](FNativeCall& C) { FString Out; const FString T = Str(C, 0); for (int32 i = 0; i < FMath::Clamp(Int(C, 1, 0), 0, 4096) && Out.Len() < 65536; ++i) Out += T; C.Result = SV::MakeString(Out); });
	Reg(S, TEXT("Concat"), [StringsArg](FNativeCall& C) { C.Result = SV::MakeString(FString::Join(StringsArg(C, 0), TEXT(""))); });
	Reg(S, TEXT("Contains"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(Str(C, 0).Contains(Str(C, 1), ESearchCase::CaseSensitive)); });
	Reg(S, TEXT("StartsWith"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(Str(C, 0).StartsWith(Str(C, 1), ESearchCase::CaseSensitive)); });
	Reg(S, TEXT("EndsWith"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(Str(C, 0).EndsWith(Str(C, 1), ESearchCase::CaseSensitive)); });
	Reg(S, TEXT("Any"), [Str, StringsArg](FNativeCall& C) { const FString T = Str(C, 0); bool b = false; for (const FString& P : StringsArg(C, 1)) b |= T.Contains(P, ESearchCase::CaseSensitive); C.Result = SV::MakeBool(b); });
	Reg(S, TEXT("All"), [Str, StringsArg](FNativeCall& C) { const FString T = Str(C, 0); bool b = true; for (const FString& P : StringsArg(C, 1)) b &= T.Contains(P, ESearchCase::CaseSensitive); C.Result = SV::MakeBool(b); });
	// IndexOf(text, sub, start, count) / LastIndexOf (from start backwards; start below 0: the end).
	auto Find = [](const FString& T, const FString& Sub, int32 Start, int32 Count, bool bLast)
	{
		if (Sub.IsEmpty()) return -1;
		if (bLast)
		{
			const int32 From = Start >= 0 ? FMath::Min(Start, T.Len() - 1) : T.Len() - 1;
			const int32 Lowest = Count > 0 ? From - Count + 1 : 0;
			for (int32 i = FMath::Min(From, T.Len() - Sub.Len()); i >= FMath::Max(0, Lowest); --i) if (FCString::Strncmp(*T + i, *Sub, Sub.Len()) == 0) return i;
			return -1;
		}
		int32 B, E;
		PclWindow(T.Len(), Start, Count, B, E);
		const int32 At = T.Find(Sub, ESearchCase::CaseSensitive, ESearchDir::FromStart, B);
		return At != INDEX_NONE && At + Sub.Len() <= E ? At : -1;
	};
	Reg(S, TEXT("IndexOf"), [Str, Int, Find](FNativeCall& C) { C.Result = SV::MakeInt(Find(Str(C, 0), Str(C, 1), Int(C, 2, 0), Int(C, 3, 0), false)); });
	Reg(S, TEXT("LastIndexOf"), [Str, Int, Find](FNativeCall& C) { C.Result = SV::MakeInt(Find(Str(C, 0), Str(C, 1), Int(C, 2, -1), Int(C, 3, 0), true)); });
	Reg(S, TEXT("IndexOfAny"), [Str, Int, StringsArg, Find](FNativeCall& C)
	{
		int32 Best = -1;
		for (const FString& P : StringsArg(C, 1)) { const int32 At = Find(Str(C, 0), P, Int(C, 2, 0), Int(C, 3, 0), false); if (At >= 0 && (Best < 0 || At < Best)) Best = At; }
		C.Result = SV::MakeInt(Best);
	});
	Reg(S, TEXT("LastIndexOfAny"), [Str, Int, StringsArg, Find](FNativeCall& C)
	{
		int32 Best = -1;
		for (const FString& P : StringsArg(C, 1)) Best = FMath::Max(Best, Find(Str(C, 0), P, Int(C, 2, -1), Int(C, 3, 0), true));
		C.Result = SV::MakeInt(Best);
	});
	Reg(S, TEXT("Count"), [Str, Int](FNativeCall& C)
	{
		const FString T = Str(C, 0), Sub = Str(C, 1);
		int32 B, E, N = 0;
		PclWindow(T.Len(), Int(C, 2, 0), Int(C, 3, 0), B, E);
		if (!Sub.IsEmpty()) for (int32 At = T.Find(Sub, ESearchCase::CaseSensitive, ESearchDir::FromStart, B); At != INDEX_NONE && At + Sub.Len() <= E; At = T.Find(Sub, ESearchCase::CaseSensitive, ESearchDir::FromStart, At + Sub.Len())) ++N;
		C.Result = SV::MakeInt(N);
	});
	Reg(S, TEXT("Substring"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); int32 B, E; PclWindow(T.Len(), Int(C, 1, 0), Int(C, 2, 0), B, E); C.Result = SV::MakeString(T.Mid(B, E - B)); });
	Reg(S, TEXT("Remove"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); int32 B, E; PclWindow(T.Len(), Int(C, 1, 0), Int(C, 2, 0), B, E); C.Result = SV::MakeString(T.Left(B) + T.Mid(E)); });
	Reg(S, TEXT("Insert"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); const int32 At = FMath::Clamp(Int(C, 1, 0), 0, T.Len()); C.Result = SV::MakeString(T.Left(At) + Str(C, 2) + T.Mid(At)); });
	// ReplaceAt(text, index, with): the text from index on overwritten by with.
	Reg(S, TEXT("ReplaceAt"), [Str, Int](FNativeCall& C)
	{
		const FString T = Str(C, 0), With = Str(C, 2);
		const int32 At = Int(C, 1, 0);
		C.Result = SV::MakeString(T.IsValidIndex(At) ? T.Left(At) + With + T.Mid(At + With.Len()) : T);
	});
	// Replace(text, sub, with, count): the first count (below 1: all).
	Reg(S, TEXT("Replace"), [Str, Int](FNativeCall& C)
	{
		const FString T = Str(C, 0), Sub = Str(C, 1), With = Str(C, 2);
		const int32 Max = Int(C, 3, 0);
		if (Sub.IsEmpty()) { C.Result = SV::MakeString(T); return; }
		FString Out;
		int32 From = 0, Done = 0;
		for (int32 At; (Max < 1 || Done < Max) && (At = T.Find(Sub, ESearchCase::CaseSensitive, ESearchDir::FromStart, From)) != INDEX_NONE; ++Done)
		{
			Out += T.Mid(From, At - From) + With;
			From = At + Sub.Len();
		}
		C.Result = SV::MakeString(Out + T.Mid(From));
	});
	Reg(S, TEXT("Trim"), [Str](FNativeCall& C)
	{
		const FString T = Str(C, 0), Set = Str(C, 1);
		int32 B = 0, E = T.Len();
		while (B < E && TrimsChar(T[B], Set)) ++B;
		while (E > B && TrimsChar(T[E - 1], Set)) --E;
		C.Result = SV::MakeString(T.Mid(B, E - B));
	});
	Reg(S, TEXT("TrimStart"), [Str](FNativeCall& C) { const FString T = Str(C, 0), Set = Str(C, 1); int32 B = 0; while (B < T.Len() && TrimsChar(T[B], Set)) ++B; C.Result = SV::MakeString(T.Mid(B)); });
	Reg(S, TEXT("TrimEnd"), [Str](FNativeCall& C) { const FString T = Str(C, 0), Set = Str(C, 1); int32 E = T.Len(); while (E > 0 && TrimsChar(T[E - 1], Set)) --E; C.Result = SV::MakeString(T.Left(E)); });
	Reg(S, TEXT("PadLeft"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); C.Result = SV::MakeString(Padding(FMath::Clamp(Int(C, 1, 0), 0, 4096) - T.Len(), Str(C, 2)) + T); });
	Reg(S, TEXT("PadRight"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); C.Result = SV::MakeString(T + Padding(FMath::Clamp(Int(C, 1, 0), 0, 4096) - T.Len(), Str(C, 2))); });
	// Truncate(text, size, suffix): at most size characters, the suffix ending a cut one.
	Reg(S, TEXT("Truncate"), [Str, Int](FNativeCall& C)
	{
		const FString T = Str(C, 0), Suffix = Str(C, 2);
		const int32 Size = FMath::Max(0, Int(C, 1, 0));
		C.Result = SV::MakeString(T.Len() <= Size ? T : (T.Left(FMath::Max(0, Size - Suffix.Len())) + Suffix).Left(Size));
	});
	struct FCharTest { const TCHAR* Name; bool (*Test)(TCHAR); };
	static const FCharTest Tests[] = {
		{ TEXT("IsDigit"), [](TCHAR Ch) { return FChar::IsDigit(Ch); } },
		{ TEXT("IsLetter"), [](TCHAR Ch) { return FChar::IsAlpha(Ch); } },
		{ TEXT("IsLetterOrDigit"), [](TCHAR Ch) { return FChar::IsAlnum(Ch); } },
		{ TEXT("IsLower"), [](TCHAR Ch) { return FChar::IsLower(Ch); } },
		{ TEXT("IsUpper"), [](TCHAR Ch) { return FChar::IsUpper(Ch); } },
		{ TEXT("IsWhitespace"), [](TCHAR Ch) { return FChar::IsWhitespace(Ch); } },
		{ TEXT("IsPunctuation"), [](TCHAR Ch) { return FChar::IsPunct(Ch); } },
		{ TEXT("IsControl"), [](TCHAR Ch) { return Ch < 32 || Ch == 127; } },
		{ TEXT("IsPrintable"), [](TCHAR Ch) { return Ch >= 32 && Ch != 127; } },
		{ TEXT("IsGraphic"), [](TCHAR Ch) { return Ch > 32 && Ch != 127; } },
	};
	for (const FCharTest& T : Tests)
	{
		bool (*Test)(TCHAR) = T.Test;
		Reg(S, T.Name, [Str, Test](FNativeCall& C) { C.Result = SV::MakeBool(AllChars(Str(C, 0), Test)); });
	}

	// ================================================================ Characters, booleans, numbers
	const TCHAR* Ch = TEXT("System:Char");
	Reg(Ch, TEXT("Min"), [](FNativeCall& C) { C.Result = SV::MakeInt(-128); });
	Reg(Ch, TEXT("Max"), [](FNativeCall& C) { C.Result = SV::MakeInt(127); });
	// ToString(code, format): the character ("" or "c"), its number ("d"), hex ("x"/"X").
	Reg(Ch, TEXT("ToString"), [Int, Str](FNativeCall& C)
	{
		const int32 Code = Int(C, 0, 0);
		const FString F = Str(C, 1);
		if (F.StartsWith(TEXT("d"), ESearchCase::IgnoreCase)) C.Result = SV::MakeString(FString::FromInt(Code));
		else if (F.StartsWith(TEXT("x"))) C.Result = SV::MakeString(FString::Printf(TEXT("%x"), uint32(uint8(Code))));
		else if (F.StartsWith(TEXT("X"))) C.Result = SV::MakeString(FString::Printf(TEXT("%X"), uint32(uint8(Code))));
		else { const TCHAR One = TCHAR(uint8(Code)); C.Result = SV::MakeString(Code ? FString(1, &One) : FString()); }
	});
	// TryParse(text, default): a one-character text's code.
	Reg(Ch, TEXT("TryParse"), [Str, Int](FNativeCall& C) { const FString T = Str(C, 0); C.Result = SV::MakeInt(T.Len() == 1 ? int32(T[0]) : Int(C, 1, 0)); });
	const TCHAR* B = TEXT("System:Boolean");
	Reg(B, TEXT("TrueString"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("True")); });
	Reg(B, TEXT("FalseString"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("False")); });
	// ToString(value, format): "" True/False, "l" true/false, "u" TRUE/FALSE, "d" 1/0.
	Reg(B, TEXT("ToString"), [Bool, Str](FNativeCall& C)
	{
		const bool b = Bool(C, 0, false);
		const FString F = Str(C, 1);
		const FString T = b ? TEXT("True") : TEXT("False");
		if (F.StartsWith(TEXT("d"), ESearchCase::IgnoreCase)) C.Result = SV::MakeString(b ? TEXT("1") : TEXT("0"));
		else if (F.StartsWith(TEXT("l"), ESearchCase::IgnoreCase)) C.Result = SV::MakeString(T.ToLower());
		else if (F.StartsWith(TEXT("u"), ESearchCase::IgnoreCase)) C.Result = SV::MakeString(T.ToUpper());
		else C.Result = SV::MakeString(T);
	});
	Reg(B, TEXT("TryParse"), [Str](FNativeCall& C) { const FString T = Str(C, 0).TrimStartAndEnd(); C.Result = SV::MakeBool(T.Equals(TEXT("true"), ESearchCase::IgnoreCase) || T == TEXT("1")); });
	Reg(TEXT("System:Int32"), TEXT("Min"), [](FNativeCall& C) { C.Result = SV::MakeInt(MIN_int32); });
	Reg(TEXT("System:Int32"), TEXT("Max"), [](FNativeCall& C) { C.Result = SV::MakeInt(MAX_int32); });
	const TCHAR* F = TEXT("System:Single");
	Reg(F, TEXT("Max"), [](FNativeCall& C) { C.Result = SV::MakeFloat(MAX_flt); });
	Reg(F, TEXT("Min"), [](FNativeCall& C) { C.Result = SV::MakeFloat(-MAX_flt); });
	Reg(F, TEXT("Epsilon"), [](FNativeCall& C) { C.Result = SV::MakeFloat(FLT_EPSILON); });
	Reg(F, TEXT("NaN"), [](FNativeCall& C) { C.Result = SV::MakeFloat(std::numeric_limits<float>::quiet_NaN()); });
	Reg(F, TEXT("PositiveInfinity"), [](FNativeCall& C) { C.Result = SV::MakeFloat(std::numeric_limits<float>::infinity()); });
	Reg(F, TEXT("NegativeInfinity"), [](FNativeCall& C) { C.Result = SV::MakeFloat(-std::numeric_limits<float>::infinity()); });
	// Decimals a float shows by default, and the most that mean anything.
	Reg(F, TEXT("Decimals"), [](FNativeCall& C) { C.Result = SV::MakeInt(6); });
	Reg(F, TEXT("MaxDecimals"), [](FNativeCall& C) { C.Result = SV::MakeInt(9); });
	Reg(F, TEXT("IsNaN"), [Float](FNativeCall& C) { C.Result = SV::MakeBool(FMath::IsNaN(Float(C, 0, 0.f))); });
	Reg(F, TEXT("IsInfinity"), [Float](FNativeCall& C) { const float X = Float(C, 0, 0.f); C.Result = SV::MakeBool(!FMath::IsNaN(X) && !FMath::IsFinite(X)); });
	Reg(F, TEXT("IsPositiveInfinity"), [Float](FNativeCall& C) { const float X = Float(C, 0, 0.f); C.Result = SV::MakeBool(!FMath::IsNaN(X) && !FMath::IsFinite(X) && X > 0); });
	Reg(F, TEXT("IsNegativeInfinity"), [Float](FNativeCall& C) { const float X = Float(C, 0, 0.f); C.Result = SV::MakeBool(!FMath::IsNaN(X) && !FMath::IsFinite(X) && X < 0); });
	Reg(F, TEXT("ToString"), [Float, Str](FNativeCall& C) { C.Result = SV::MakeString(FloatText(Float(C, 0, 0.f), Str(C, 1))); });
	Reg(F, TEXT("TryParse"), [Str, Float](FNativeCall& C)
	{
		const FString T = Str(C, 0).TrimStartAndEnd();
		C.Result = SV::MakeFloat(T.IsEmpty() || !T.IsNumeric() ? Float(C, 1, 0.f) : FCString::Atof(*T));
	});

	// ================================================================ Maths
	const TCHAR* M = TEXT("System:Math");
	Reg(M, TEXT("Pi"), [](FNativeCall& C) { C.Result = SV::MakeFloat(UE_PI); });
	Reg(M, TEXT("Tau"), [](FNativeCall& C) { C.Result = SV::MakeFloat(UE_TWO_PI); });
	Reg(M, TEXT("E"), [](FNativeCall& C) { C.Result = SV::MakeFloat(UE_EULERS_NUMBER); });
	struct FUnary { const TCHAR* Name; float (*Fn)(float); };
	static const FUnary Unary[] = {
		{ TEXT("Sin"), [](float X) { return FMath::Sin(FMath::DegreesToRadians(X)); } },
		{ TEXT("Cos"), [](float X) { return FMath::Cos(FMath::DegreesToRadians(X)); } },
		{ TEXT("Tan"), [](float X) { return FMath::Tan(FMath::DegreesToRadians(X)); } },
		{ TEXT("Asin"), [](float X) { return FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(X, -1.f, 1.f))); } },
		{ TEXT("Atan"), [](float X) { return FMath::RadiansToDegrees(FMath::Atan(X)); } },
		{ TEXT("Sinh"), [](float X) { return float(std::sinh(X)); } },
		{ TEXT("Cosh"), [](float X) { return float(std::cosh(X)); } },
		{ TEXT("Tanh"), [](float X) { return float(std::tanh(X)); } },
		{ TEXT("Asinh"), [](float X) { return float(std::asinh(X)); } },
		{ TEXT("Acosh"), [](float X) { return X >= 1.f ? float(std::acosh(X)) : 0.f; } },
		{ TEXT("Atanh"), [](float X) { return X > -1.f && X < 1.f ? float(std::atanh(X)) : 0.f; } },
		{ TEXT("Exp"), [](float X) { return FMath::Exp(X); } },
		{ TEXT("Log"), [](float X) { return X > 0.f ? FMath::Loge(X) : 0.f; } },
		{ TEXT("Cbrt"), [](float X) { return float(std::cbrt(X)); } },
		{ TEXT("Floor"), [](float X) { return FMath::FloorToFloat(X); } },
		{ TEXT("Ceil"), [](float X) { return FMath::CeilToFloat(X); } },
		{ TEXT("Trunc"), [](float X) { return FMath::TruncToFloat(X); } },
		{ TEXT("AbsF"), [](float X) { return FMath::Abs(X); } },
		{ TEXT("DegToRad"), [](float X) { return FMath::DegreesToRadians(X); } },
		{ TEXT("RadToDeg"), [](float X) { return FMath::RadiansToDegrees(X); } },
	};
	for (const FUnary& U : Unary)
	{
		float (*Fn)(float) = U.Fn;
		Reg(M, U.Name, [Float, Fn](FNativeCall& C) { C.Result = SV::MakeFloat(Fn(Float(C, 0, 0.f))); });
	}
	Reg(M, TEXT("Atan2"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::RadiansToDegrees(FMath::Atan2(Float(C, 0, 0.f), Float(C, 1, 0.f)))); });
	Reg(M, TEXT("Hypot"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Sqrt(FMath::Square(Float(C, 0, 0.f)) + FMath::Square(Float(C, 1, 0.f)))); });
	Reg(M, TEXT("Lerp"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Lerp(Float(C, 0, 0.f), Float(C, 1, 0.f), Float(C, 2, 0.f))); });
	Reg(M, TEXT("CopySignF"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(std::copysign(Float(C, 0, 0.f), Float(C, 1, 0.f))); });
	Reg(M, TEXT("CopySign"), [Int](FNativeCall& C) { const int32 Mag = FMath::Abs(Int(C, 0, 0)); C.Result = SV::MakeInt(Int(C, 1, 0) < 0 ? -Mag : Mag); });
	Reg(M, TEXT("SignF"), [Float](FNativeCall& C) { const float X = Float(C, 0, 0.f); C.Result = SV::MakeInt(X > 0 ? 1 : X < 0 ? -1 : 0); });
	Reg(M, TEXT("Sign"), [Int](FNativeCall& C) { const int32 X = Int(C, 0, 0); C.Result = SV::MakeInt(X > 0 ? 1 : X < 0 ? -1 : 0); });
	Reg(M, TEXT("Abs"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(FMath::Abs(Int(C, 0, 0))); });
	Reg(M, TEXT("Max"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(FMath::Max(Int(C, 0, 0), Int(C, 1, 0))); });
	Reg(M, TEXT("Min"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(FMath::Min(Int(C, 0, 0), Int(C, 1, 0))); });
	Reg(M, TEXT("Clamp"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(FMath::Clamp(Int(C, 0, 0), Int(C, 1, 0), FMath::Max(Int(C, 1, 0), Int(C, 2, 0)))); });
	Reg(M, TEXT("Round"), [Float, Int](FNativeCall& C)
	{
		const double Scale = FMath::Pow(10.0, FMath::Clamp(Int(C, 1, 0), 0, 9));
		C.Result = SV::MakeFloat(float(FMath::RoundHalfFromZero(double(Float(C, 0, 0.f)) * Scale) / Scale));
	});
	auto Gcd = [](int64 A, int64 B) { A = FMath::Abs(A); B = FMath::Abs(B); while (B) { const int64 T = A % B; A = B; B = T; } return A; };
	Reg(M, TEXT("GCD"), [Int, Gcd](FNativeCall& C) { C.Result = SV::MakeInt(int32(Gcd(Int(C, 0, 0), Int(C, 1, 0)))); });
	Reg(M, TEXT("LCM"), [Int, Gcd](FNativeCall& C)
	{
		const int64 A = Int(C, 0, 0), Bv = Int(C, 1, 0), G = Gcd(A, Bv);
		C.Result = SV::MakeInt(G ? int32(FMath::Abs(A / G * Bv)) : 0);
	});

	// ================================================================ Operators on values
	const TCHAR* O = TEXT("System:Operator");
	Reg(O, TEXT("Not"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(~uint32(Int(C, 0, 0)))); });
	Reg(O, TEXT("Mod"), [Int](FNativeCall& C) { const int32 R = Int(C, 1, 0); C.Result = SV::MakeInt(R ? Int(C, 0, 0) % R : 0); });
	Reg(O, TEXT("ModF"), [Float](FNativeCall& C) { const float R = Float(C, 1, 0.f); C.Result = SV::MakeFloat(R != 0.f ? FMath::Fmod(Float(C, 0, 0.f), R) : 0.f); });
	Reg(O, TEXT("IsArray"), [Arg](FNativeCall& C) { C.Result = SV::MakeBool(Arg(C, 0).Type == EType::Array && Arg(C, 0).Array); });
	Reg(O, TEXT("IsStruct"), [Arg](FNativeCall& C) { C.Result = SV::MakeBool(Arg(C, 0).Type == EType::Struct && Arg(C, 0).Struct); });
	Reg(O, TEXT("GetRawType"), [Arg](FNativeCall& C) { C.Result = SV::MakeInt(RawType(Arg(C, 0))); });
	// TypeEquals: the same kind of value (objects of the same script, arrays of the same element, the same struct).
	auto TypeEquals = [](const SV& A, const SV& Bv)
	{
		if (RawType(A) != RawType(Bv)) return false;
		if (A.Type == EType::Object && A.Object && Bv.Object) return A.Object->Class == Bv.Object->Class;
		if (A.Type == EType::Array && A.Array && Bv.Array) return A.Array->ElementType == Bv.Array->ElementType;
		if (A.Type == EType::Struct && A.Struct && Bv.Struct) return A.Struct->Def == Bv.Struct->Def;
		return true;
	};
	Reg(O, TEXT("TypeEquals"), [Arg, TypeEquals](FNativeCall& C) { C.Result = SV::MakeBool(TypeEquals(Arg(C, 0), Arg(C, 1))); });
	Reg(O, TEXT("Equals"), [Arg](FNativeCall& C) { C.Result = SV::MakeBool(ValueEquals(Arg(C, 0), Arg(C, 1), true)); });
	Reg(O, TEXT("RefEquals"), [Arg](FNativeCall& C) { C.Result = SV::MakeBool(SameRef(Arg(C, 0), Arg(C, 1))); });
	Reg(O, TEXT("Copy"), [Arg](FNativeCall& C) { C.Result = PclCopyValue(Arg(C, 0), false); });
	Reg(O, TEXT("DeepCopy"), [Arg](FNativeCall& C) { C.Result = PclCopyValue(Arg(C, 0), true); });

	// ================================================================ Arrays
	const TCHAR* A = TEXT("System:Array");
	// Var <-> typed arrays: the same items, converted to the element type.
	auto Typed = [this, Arg](FName Type)
	{
		return [this, Arg, Type](FNativeCall& C)
		{
			const SV In = Arg(C, 0);
			TSharedPtr<CEScript::FScriptArray> Out = PclValueArray(Type);
			if (In.Type == EType::Array && In.Array) for (const SV& X : In.Array->Items) Out->Items.Add(Type == TEXT("Var") ? X : VM->ConvertTo(X, Type));
			C.Result = SV::MakeArray(Out);
		};
	};
	Reg(A, TEXT("VarToVarArray"), Typed(TEXT("Var")));
	Reg(A, TEXT("VarToIntArray"), Typed(TEXT("Int")));
	Reg(A, TEXT("VarToFloatArray"), Typed(TEXT("Float")));
	Reg(A, TEXT("VarToBoolArray"), Typed(TEXT("Bool")));
	Reg(A, TEXT("VarToStringArray"), Typed(TEXT("String")));
	Reg(A, TEXT("VarToObjectArray"), Typed(TEXT("ScriptObject")));
	for (const TCHAR* Name : { TEXT("VarArrayToVar"), TEXT("IntArrayToVar"), TEXT("FloatArrayToVar"), TEXT("BoolArrayToVar"), TEXT("StringArrayToVar"), TEXT("ObjectArrayToVar") })
	{
		Reg(A, Name, [Arg](FNativeCall& C) { C.Result = Arg(C, 0); });
	}
	auto Like = [ArrayArg](const FNativeCall& C, int32 i)
	{
		const TSharedPtr<CEScript::FScriptArray> From = ArrayArg(C, i);
		TSharedPtr<CEScript::FScriptArray> Out = PclValueArray(From ? From->ElementType : FName(TEXT("Var")));
		if (From) Out->Items = From->Items;
		return Out;
	};
	// Resize(array, count): cut or filled with the element type's empty value.
	Reg(A, TEXT("Resize"), [this, Like, Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = Like(C, 0);
		const int32 N = FMath::Clamp(Int(C, 1, 0), 0, MaxItems);
		if (Out->Items.Num() > N) Out->Items.SetNum(N);
		while (Out->Items.Num() < N) Out->Items.Add(VM->ConvertTo(SV(), Out->ElementType));
		C.Result = SV::MakeArray(Out);
	});
	Reg(A, TEXT("Fill"), [this, Like, Int, Arg](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = Like(C, 0);
		int32 Bg, E;
		PclWindow(Out->Items.Num(), Int(C, 2, 0), Int(C, 3, 0), Bg, E);
		for (int32 i = Bg; i < E; ++i) Out->Items[i] = VM->ConvertTo(Arg(C, 1), Out->ElementType);
		C.Result = SV::MakeArray(Out);
	});
	Reg(A, TEXT("RemoveAt"), [Like, Int](FNativeCall& C) { TSharedPtr<CEScript::FScriptArray> Out = Like(C, 0); const int32 i = Int(C, 1, -1); if (Out->Items.IsValidIndex(i)) Out->Items.RemoveAt(i); C.Result = SV::MakeArray(Out); });
	Reg(A, TEXT("RemoveRange"), [Like, Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = Like(C, 0);
		int32 Bg, E;
		PclWindow(Out->Items.Num(), Int(C, 1, 0), Int(C, 2, 0), Bg, E);
		if (E > Bg) Out->Items.RemoveAt(Bg, E - Bg);
		C.Result = SV::MakeArray(Out);
	});
	auto Repeat = [Int, Arg](FName Type, bool bValue)
	{
		return [Int, Arg, Type, bValue](FNativeCall& C)
		{
			TSharedPtr<CEScript::FScriptArray> Out = PclValueArray(Type);
			const SV Value = bValue ? Arg(C, 1) : SV();
			Out->Items.Init(Type == TEXT("Int") ? SV::MakeInt(Value.AsInt()) : Type == TEXT("Float") ? SV::MakeFloat(Value.AsFloat()) : Type == TEXT("Bool") ? SV::MakeBool(Value.AsBool()) : Type == TEXT("String") ? SV::MakeString(Value.AsString()) : Value, FMath::Clamp(Int(C, 0, 0), 0, MaxItems));
			C.Result = SV::MakeArray(Out);
		};
	};
	Reg(A, TEXT("Repeat"), Repeat(TEXT("Var"), false));
	Reg(A, TEXT("RepeatBool"), Repeat(TEXT("Bool"), true));
	Reg(A, TEXT("RepeatInt"), Repeat(TEXT("Int"), true));
	Reg(A, TEXT("RepeatFloat"), Repeat(TEXT("Float"), true));
	Reg(A, TEXT("RepeatString"), Repeat(TEXT("String"), true));
	Reg(A, TEXT("RepeatObject"), Repeat(TEXT("ScriptObject"), true));
	// RepeatArray(count, array): the array's items count times over.
	Reg(A, TEXT("RepeatArray"), [Like, Int](FNativeCall& C)
	{
		const TSharedPtr<CEScript::FScriptArray> One = Like(C, 1);
		TSharedPtr<CEScript::FScriptArray> Out = PclValueArray(One->ElementType);
		for (int32 i = 0; i < Int(C, 0, 0) && !One->Items.IsEmpty() && Out->Items.Num() + One->Items.Num() <= MaxItems; ++i) Out->Items.Append(One->Items);
		C.Result = SV::MakeArray(Out);
	});

	// ================================================================ Assertions: a failed one is a script error in the log
	auto Fail = [this](const FNativeCall& C, int32 MessageArg, const TCHAR* What)
	{
		const FString Message = C.Args.IsValidIndex(MessageArg) ? C.Args[MessageArg].AsString() : FString();
		UE_LOG(LogCEWorld, Warning, TEXT("Scripts: assertion failed (%s) in %s%s%s"), What, *VM->RunningFunction(), Message.IsEmpty() ? TEXT("") : TEXT(": "), *Message);
	};
	const TCHAR* As = TEXT("System:Assert");
	Reg(As, TEXT("IsTrue"), [Bool, Fail](FNativeCall& C) { if (!Bool(C, 0, false)) Fail(C, 1, TEXT("IsTrue")); });
	Reg(As, TEXT("IsFalse"), [Bool, Fail](FNativeCall& C) { if (Bool(C, 0, true)) Fail(C, 1, TEXT("IsFalse")); });
	auto IsNone = [](const SV& X) { return X.IsNone() || (X.Type == EType::Object && !X.Object) || (X.Type == EType::Array && !X.Array) || (X.Type == EType::Struct && !X.Struct); };
	Reg(As, TEXT("IsNone"), [Arg, Fail, IsNone](FNativeCall& C) { if (!IsNone(Arg(C, 0))) Fail(C, 1, TEXT("IsNone")); });
	Reg(As, TEXT("NotNone"), [Arg, Fail, IsNone](FNativeCall& C) { if (IsNone(Arg(C, 0))) Fail(C, 1, TEXT("NotNone")); });
	Reg(As, TEXT("Equals"), [Arg, Fail](FNativeCall& C) { if (!ValueEquals(Arg(C, 0), Arg(C, 1), true)) Fail(C, 2, TEXT("Equals")); });
	Reg(As, TEXT("NotEquals"), [Arg, Fail](FNativeCall& C) { if (ValueEquals(Arg(C, 0), Arg(C, 1), true)) Fail(C, 2, TEXT("NotEquals")); });
	Reg(As, TEXT("RefEquals"), [Arg, Fail](FNativeCall& C) { if (!SameRef(Arg(C, 0), Arg(C, 1))) Fail(C, 2, TEXT("RefEquals")); });
	Reg(As, TEXT("RefNotEquals"), [Arg, Fail](FNativeCall& C) { if (SameRef(Arg(C, 0), Arg(C, 1))) Fail(C, 2, TEXT("RefNotEquals")); });
	Reg(As, TEXT("TypeEquals"), [Arg, Fail, TypeEquals](FNativeCall& C) { if (!TypeEquals(Arg(C, 0), Arg(C, 1))) Fail(C, 2, TEXT("TypeEquals")); });
	Reg(As, TEXT("TypeNotEquals"), [Arg, Fail, TypeEquals](FNativeCall& C) { if (TypeEquals(Arg(C, 0), Arg(C, 1))) Fail(C, 2, TEXT("TypeNotEquals")); });
	Reg(As, TEXT("IsLessThan"), [Arg, Fail](FNativeCall& C) { if (!(PclOrder(Arg(C, 0), Arg(C, 1)) < 0)) Fail(C, 2, TEXT("IsLessThan")); });
	Reg(As, TEXT("IsLessThanOrEqual"), [Arg, Fail](FNativeCall& C) { if (!(PclOrder(Arg(C, 0), Arg(C, 1)) <= 0)) Fail(C, 2, TEXT("IsLessThanOrEqual")); });
	Reg(As, TEXT("IsGreaterThan"), [Arg, Fail](FNativeCall& C) { if (!(PclOrder(Arg(C, 0), Arg(C, 1)) > 0)) Fail(C, 2, TEXT("IsGreaterThan")); });
	Reg(As, TEXT("IsGreaterThanOrEqual"), [Arg, Fail](FNativeCall& C) { if (!(PclOrder(Arg(C, 0), Arg(C, 1)) >= 0)) Fail(C, 2, TEXT("IsGreaterThanOrEqual")); });
	Reg(As, TEXT("IsInRange"), [Arg, Fail](FNativeCall& C) { if (PclOrder(Arg(C, 0), Arg(C, 1)) < 0 || PclOrder(Arg(C, 0), Arg(C, 2)) > 0) Fail(C, 3, TEXT("IsInRange")); });
	Reg(As, TEXT("NotInRange"), [Arg, Fail](FNativeCall& C) { if (PclOrder(Arg(C, 0), Arg(C, 1)) >= 0 && PclOrder(Arg(C, 0), Arg(C, 2)) <= 0) Fail(C, 3, TEXT("NotInRange")); });

	// ================================================================ Paths (text only; the game folder is the current one)
	const TCHAR* P = TEXT("System:IO:Path");
	Reg(P, TEXT("DirectorySeparator"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("\\")); });
	Reg(P, TEXT("AltDirectorySeparator"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("/")); });
	Reg(P, TEXT("ExtensionSeparator"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT(".")); });
	Reg(P, TEXT("CurrentDirectory"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT(".")); });
	Reg(P, TEXT("ParentDirectory"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("..")); });
	Reg(P, TEXT("GetInvalidPathChars"), [](FNativeCall& C) { C.Result = PclValueStrings({ TEXT("\""), TEXT("<"), TEXT(">"), TEXT("|"), TEXT("?"), TEXT("*") }); });
	Reg(P, TEXT("GetInvalidFileNameChars"), [](FNativeCall& C) { C.Result = PclValueStrings({ TEXT("\""), TEXT("<"), TEXT(">"), TEXT("|"), TEXT("?"), TEXT("*"), TEXT(":"), TEXT("\\"), TEXT("/") }); });
	Reg(P, TEXT("Normalize"), [Str](FNativeCall& C) { C.Result = SV::MakeString(NormalPath(Str(C, 0))); });
	Reg(P, TEXT("IsInSandbox"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(InSandbox(Str(C, 0))); });
	Reg(P, TEXT("Join"), [StringsArg](FNativeCall& C)
	{
		FString Out;
		for (const FString& Part : StringsArg(C, 0))
		{
			if (Part.IsEmpty()) continue;
			if (Out.IsEmpty() || Part.StartsWith(TEXT("\\")) || Part.StartsWith(TEXT("/")) || Part.Contains(TEXT(":"))) { Out = Slashed(Part); continue; }
			Out = (Out.EndsWith(TEXT("\\")) ? Out : Out + TEXT("\\")) + Slashed(Part);
		}
		C.Result = SV::MakeString(Out);
	});
	Reg(P, TEXT("Split"), [Str](FNativeCall& C) { C.Result = PclValueStrings(PathParts(Str(C, 0))); });
	Reg(P, TEXT("TrimEndingSeparator"), [Str](FNativeCall& C) { FString T = Str(C, 0); while (T.Len() > 1 && (T.EndsWith(TEXT("\\")) || T.EndsWith(TEXT("/")))) T.LeftChopInline(1); C.Result = SV::MakeString(T); });
	Reg(P, TEXT("GetFileName"), [Str](FNativeCall& C) { const FString T = Str(C, 0); C.Result = SV::MakeString(T.Mid(FileNameStart(T))); });
	Reg(P, TEXT("GetFileNameWithoutExtension"), [Str](FNativeCall& C)
	{
		const FString T = Str(C, 0);
		const int32 Name = FileNameStart(T), Dot = ExtensionDot(T);
		C.Result = SV::MakeString(T.Mid(Name, (Dot == INDEX_NONE ? T.Len() : Dot) - Name));
	});
	Reg(P, TEXT("GetExtension"), [Str](FNativeCall& C) { const FString T = Str(C, 0); const int32 Dot = ExtensionDot(T); C.Result = SV::MakeString(Dot == INDEX_NONE ? FString() : T.Mid(Dot)); });
	Reg(P, TEXT("GetDirectoryName"), [Str](FNativeCall& C) { const FString T = Str(C, 0); const int32 Name = FileNameStart(T); C.Result = SV::MakeString(Name > 0 ? T.Left(Name - 1) : FString()); });
	Reg(P, TEXT("GetParent"), [Str](FNativeCall& C)
	{
		FString T = Str(C, 0);
		while (T.Len() > 1 && (T.EndsWith(TEXT("\\")) || T.EndsWith(TEXT("/")))) T.LeftChopInline(1);
		const int32 Name = FileNameStart(T);
		C.Result = SV::MakeString(Name > 0 ? T.Left(Name - 1) : FString());
	});
	Reg(P, TEXT("ChangeExtension"), [Str](FNativeCall& C)
	{
		const FString T = Str(C, 0);
		FString Ext = Str(C, 1);
		if (!Ext.IsEmpty() && !Ext.StartsWith(TEXT("."))) Ext = TEXT(".") + Ext;
		const int32 Dot = ExtensionDot(T);
		C.Result = SV::MakeString((Dot == INDEX_NONE ? T : T.Left(Dot)) + Ext);
	});
	Reg(P, TEXT("ChangeFileName"), [Str](FNativeCall& C) { const FString T = Str(C, 0); C.Result = SV::MakeString(T.Left(FileNameStart(T)) + Str(C, 1)); });
	// GetRelative(path, base): path as seen from base ("..\" up from it where they part).
	Reg(P, TEXT("GetRelative"), [Str](FNativeCall& C)
	{
		const TArray<FString> To = PathParts(NormalPath(Str(C, 0))), From = PathParts(NormalPath(Str(C, 1)));
		int32 Common = 0;
		while (Common < To.Num() && Common < From.Num() && To[Common].Equals(From[Common], ESearchCase::IgnoreCase)) ++Common;
		TArray<FString> Out;
		for (int32 i = Common; i < From.Num(); ++i) Out.Add(TEXT(".."));
		for (int32 i = Common; i < To.Num(); ++i) Out.Add(To[i]);
		C.Result = SV::MakeString(Out.IsEmpty() ? FString(TEXT(".")) : FString::Join(Out, TEXT("\\")));
	});
	auto PathKey = [](const FString& In) { FString K = NormalPath(In).ToLower(); while (K.Len() > 1 && K.EndsWith(TEXT("\\"))) K.LeftChopInline(1); return K; };
	Reg(P, TEXT("Equals"), [Str, PathKey](FNativeCall& C) { C.Result = SV::MakeBool(PathKey(Str(C, 0)) == PathKey(Str(C, 1))); });
	Reg(P, TEXT("Compare"), [Str, PathKey](FNativeCall& C) { const int32 R = PathKey(Str(C, 0)).Compare(PathKey(Str(C, 1))); C.Result = SV::MakeInt(R < 0 ? -1 : R > 0 ? 1 : 0); });

	// ================================================================ Regular expressions
	const TCHAR* R = TEXT("System:Regex");
	Reg(R, TEXT("IsValid"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(!Str(C, 0).IsEmpty() && PatternValid(Str(C, 0))); });
	Reg(R, TEXT("IsMatch"), [Str](FNativeCall& C)
	{
		const FString T = Str(C, 0);
		C.Result = SV::MakeBool(PatternValid(Str(C, 1)) && FindMatches(T, TEXT("^(?:") + Str(C, 1) + TEXT(")$"), Str(C, 2), 1).Num() == 1);
	});
	Reg(R, TEXT("Search"), [Str](FNativeCall& C) { const TArray<FRegexMatchSpan> Found = PatternValid(Str(C, 1)) ? FindMatches(Str(C, 0), Str(C, 1), Str(C, 2), 1) : TArray<FRegexMatchSpan>(); C.Result = SV::MakeInt(Found.Num() ? Found[0].Begin : -1); });
	Reg(R, TEXT("Match"), [Str](FNativeCall& C)
	{
		const FString T = Str(C, 0);
		const TArray<FRegexMatchSpan> Found = PatternValid(Str(C, 1)) ? FindMatches(T, Str(C, 1), Str(C, 2), 1) : TArray<FRegexMatchSpan>();
		C.Result = SV::MakeString(Found.Num() ? T.Mid(Found[0].Begin, Found[0].End - Found[0].Begin) : FString());
	});
	Reg(R, TEXT("Matches"), [Str](FNativeCall& C)
	{
		const FString T = Str(C, 0);
		TArray<FString> Out;
		if (PatternValid(Str(C, 1))) for (const FRegexMatchSpan& Sp : FindMatches(T, Str(C, 1), Str(C, 2), MaxItems)) Out.Add(T.Mid(Sp.Begin, Sp.End - Sp.Begin));
		C.Result = PclValueStrings(Out);
	});
	Reg(R, TEXT("Replace"), [Str](FNativeCall& C) { C.Result = SV::MakeString(PatternValid(Str(C, 1)) ? Substitute(Str(C, 0), Str(C, 1), Str(C, 2), Str(C, 3), 1) : Str(C, 0)); });
	Reg(R, TEXT("ReplaceAll"), [Str](FNativeCall& C) { C.Result = SV::MakeString(PatternValid(Str(C, 1)) ? Substitute(Str(C, 0), Str(C, 1), Str(C, 2), Str(C, 3), 0) : Str(C, 0)); });
	// Split(text, pattern, count, flags): the pieces between matches (count < 1: all).
	Reg(R, TEXT("Split"), [Str, Int](FNativeCall& C)
	{
		const FString T = Str(C, 0);
		const int32 Max = Int(C, 2, 0);
		TArray<FString> Out;
		int32 From = 0;
		if (PatternValid(Str(C, 1)))
		{
			for (const FRegexMatchSpan& Sp : FindMatches(T, Str(C, 1), Str(C, 3), Max > 0 ? Max - 1 : MaxItems))
			{
				if (Sp.End == Sp.Begin && Sp.Begin == From) continue;
				Out.Add(T.Mid(From, Sp.Begin - From));
				From = Sp.End;
			}
		}
		Out.Add(T.Mid(From));
		C.Result = PclValueStrings(Out);
	});
	Reg(R, TEXT("Escape"), [Str](FNativeCall& C)
	{
		FString Out;
		for (const TCHAR X : Str(C, 0)) { if (FCString::Strchr(TEXT("\\^$.|?*+()[]{}/-"), X)) Out.AppendChar('\\'); Out.AppendChar(X); }
		C.Result = SV::MakeString(Out);
	});
	Reg(R, TEXT("Unescape"), [Str](FNativeCall& C)
	{
		const FString T = Str(C, 0);
		FString Out;
		for (int32 i = 0; i < T.Len(); ++i)
		{
			if (T[i] != '\\' || i + 1 >= T.Len()) { Out.AppendChar(T[i]); continue; }
			const TCHAR N = T[++i];
			Out.AppendChar(N == 'n' ? TCHAR('\n') : N == 't' ? TCHAR('\t') : N == 'r' ? TCHAR('\r') : N);
		}
		C.Result = SV::MakeString(Out);
	});

	// ================================================================ Structs (System:Pairs#Pair is Name and value)
	const TCHAR* St = TEXT("System:Structure");
	auto Pairs = [this](const SV& Struct)
	{
		TSharedPtr<CEScript::FScriptArray> Out = PclValueArray(TEXT("System:Pairs#Pair"));
		if (Struct.Type == EType::Struct && Struct.Struct && Struct.Struct->Def && Struct.Struct->Def->Pex)
		{
			const TArray<FPexVariable>& Members = Struct.Struct->Def->Pex->Members;
			for (int32 i = 0; i < Members.Num() && i < Struct.Struct->Members.Num(); ++i)
			{
				SV Pair = VM->NewStruct(TEXT("System:Pairs#Pair"));
				if (SV* Name = FScriptVM::StructMember(Pair, TEXT("Name"))) *Name = SV::MakeString(Members[i].Name.ToString());
				if (SV* Value = FScriptVM::StructMember(Pair, TEXT("value"))) *Value = Struct.Struct->Members[i];
				if (!Pair.IsNone()) Out->Items.Add(Pair);
			}
		}
		return SV::MakeArray(Out);
	};
	Reg(St, TEXT("GetName"), [Arg](FNativeCall& C) { const SV X = Arg(C, 0); C.Result = SV::MakeString(X.Type == EType::Struct && X.Struct && X.Struct->Def ? X.Struct->Def->Name.ToString() : FString()); });
	Reg(St, TEXT("GetVariables"), [Arg, Pairs](FNativeCall& C) { C.Result = Pairs(Arg(C, 0)); });
	Reg(St, TEXT("GetInitialVariables"), [this, Str, Pairs](FNativeCall& C) { C.Result = Pairs(VM->NewStruct(FName(*Str(C, 0)))); });
	Reg(St, TEXT("GetValuesByName"), [ArrayArg, Str](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = PclValueArray(TEXT("Var"));
		const FName Name(*Str(C, 1));
		if (const TSharedPtr<CEScript::FScriptArray> In = ArrayArg(C, 0)) for (const SV& X : In->Items) { const SV* M = FScriptVM::StructMember(X, Name); Out->Items.Add(M ? *M : SV()); }
		C.Result = SV::MakeArray(Out);
	});
	auto ValueSearch = [ArrayArg, Str, Arg, Int](bool bLast)
	{
		return [ArrayArg, Str, Arg, Int, bLast](FNativeCall& C)
		{
			const TSharedPtr<CEScript::FScriptArray> In = ArrayArg(C, 0);
			const FName Name(*Str(C, 1));
			const int32 N = In ? In->Items.Num() : 0;
			int32 Found = -1;
			auto Hit = [&](int32 i) { const SV* M = FScriptVM::StructMember(In->Items[i], Name); return M && ValueEquals(*M, Arg(C, 2), false); };
			if (bLast)
			{
				const int32 Start = Int(C, 3, -1) >= 0 ? FMath::Min(Int(C, 3, -1), N - 1) : N - 1;
				const int32 Count = Int(C, 4, 0) > 0 ? Int(C, 4, 0) : Start + 1;
				for (int32 i = Start; i >= 0 && i > Start - Count && Found < 0; --i) if (Hit(i)) Found = i;
			}
			else
			{
				int32 Bg, E;
				PclWindow(N, Int(C, 3, 0), Int(C, 4, 0), Bg, E);
				for (int32 i = Bg; i < E && Found < 0; ++i) if (Hit(i)) Found = i;
			}
			C.Result = SV::MakeInt(Found);
		};
	};
	Reg(St, TEXT("IndexOfValue"), ValueSearch(false));
	Reg(St, TEXT("LastIndexOfValue"), ValueSearch(true));
}
