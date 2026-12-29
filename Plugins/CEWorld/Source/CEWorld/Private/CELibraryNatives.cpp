// SPDX-License-Identifier: MIT
// Functions of script-extender libraries mods in load orders depend on, done by the engine from their published
// declarations and documentation (the libraries' DLLs are never used):
// - Papyrus Common Library (System:*): maths, bit flags, strings, arrays, translations (the rest in CEPclNatives.cpp).
// - F4SE's own extras (GetInventoryItems, VarToVarArray) and Baka Framework's StringUtil.
// - Garden of Eden Papyrus Script Extender: what the load order's mods call; its version says installed when its DLL is.
// - Lighthouse Papyrus Extender, LL_FourPlay: the functions mods call without checking the library is there (ini files,
//   simple questions). Lighthouse's version says "not installed" (None) until the engine does enough of it for mods
//   that need it, so mods take the fallbacks they have for that case.
#include "CEScriptState.h"
#include "Algo/Reverse.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/Conditions.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include <cstdio>
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	TSharedPtr<CEScript::FScriptArray> MakeArray(FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		return A;
	}

	/** Papyrus Var ordering: numbers by value, strings without case, others by type then equal. */
	int32 CompareVars(const SV& A, const SV& B)
	{
		const bool bNumA = A.Type == EType::Int || A.Type == EType::Float || A.Type == EType::Bool;
		const bool bNumB = B.Type == EType::Int || B.Type == EType::Float || B.Type == EType::Bool;
		if (bNumA && bNumB)
		{
			const double L = A.AsFloat(), R = B.AsFloat();
			return L < R ? -1 : L > R ? 1 : 0;
		}
		if (A.Type == EType::String && B.Type == EType::String)
		{
			const int32 C = A.String.Compare(B.String, ESearchCase::IgnoreCase);
			return C < 0 ? -1 : C > 0 ? 1 : 0;
		}
		if (A.Type != B.Type) return int32(A.Type) < int32(B.Type) ? -1 : 1;
		return 0;
	}

	/** A value as fmt prints it: shortest float form ("2", "1.5"), true/false, text as is. */
	FString PclValueText(const SV& V)
	{
		switch (V.Type)
		{
		case EType::Bool: return V.Bool ? TEXT("true") : TEXT("false");
		case EType::Int: return FString::FromInt(V.Int);
		case EType::Float:
		{
			FString T = FString::SanitizeFloat(V.Float);
			if (T.EndsWith(TEXT(".0"))) T.LeftChopInline(2);
			return T;
		}
		default: return V.AsString();
		}
	}

	FString PclFormat(const FString& Pattern, const TSharedPtr<CEScript::FScriptArray>& Args)
	{
		FString Out;
		int32 Next = 0;
		for (int32 i = 0; i < Pattern.Len(); ++i)
		{
			const TCHAR Ch = Pattern[i];
			if ((Ch == '{' || Ch == '}') && i + 1 < Pattern.Len() && Pattern[i + 1] == Ch) { Out.AppendChar(Ch); ++i; continue; }
			if (Ch != '{') { Out.AppendChar(Ch); continue; }
			const int32 Close = Pattern.Find(TEXT("}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i + 1);
			if (Close == INDEX_NONE) { Out += Pattern.Mid(i); break; }
			const FString Inside = Pattern.Mid(i + 1, Close - i - 1);
			FString Field = Inside, Spec;
			if (const int32 Colon = Inside.Find(TEXT(":")); Colon != INDEX_NONE) { Field = Inside.Left(Colon); Spec = Inside.Mid(Colon + 1); }
			const int32 Index = Field.IsEmpty() ? Next++ : FCString::Atoi(*Field);
			i = Close;
			if (!Args || !Args->Items.IsValidIndex(Index)) continue;
			const SV& V = Args->Items[Index];
			FString Text;
			const TCHAR Kind = Spec.IsEmpty() ? 0 : Spec[Spec.Len() - 1];
			const int32 Dot = Spec.Find(TEXT("."));
			if (Dot != INDEX_NONE && (V.Type == EType::Float || V.Type == EType::Int))
			{
				char Buffer[64];
				snprintf(Buffer, sizeof(Buffer), "%.*f", FMath::Clamp(FCString::Atoi(*Spec.Mid(Dot + 1)), 0, 9), double(V.AsFloat()));
				Text = FString(Buffer);
			}
			else if ((Kind == 'x' || Kind == 'X') && (V.Type == EType::Int || V.Type == EType::Float))
			{
				Text = Kind == 'x' ? FString::Printf(TEXT("%x"), uint32(V.AsInt())) : FString::Printf(TEXT("%X"), uint32(V.AsInt()));
			}
			else Text = PclValueText(V);
			Out += Text;
		}
		return Out;
	}

	/** Where scripts' own ini files go (WriteIni): Saved/F4SE, never the game's folders. */
	FString SavedIniPath(const FString& Name)
	{
		return FPaths::Combine(FCEGameData::SavedDir(), TEXT("F4SE"), FPaths::GetBaseFilename(Name) + TEXT(".ini"));
	}

	/**
	 * LL_FourPlay's custom config files (a path under Data/F4SE/Plugins, extension included): the name made safe (no
	 * drive, no going up), lower case with forward slashes; empty if it can't be.
	 */
	FString PluginConfigName(FString Name)
	{
		Name.ReplaceInline(TEXT("\\"), TEXT("/"));
		TArray<FString> Parts;
		Name.ParseIntoArray(Parts, TEXT("/"));
		for (const FString& Part : Parts) if (Part == TEXT("..") || Part.Contains(TEXT(":"))) return FString();
		return FString::Join(Parts, TEXT("/")).ToLower();
	}
	FString SavedPluginConfigPath(const FString& Name) { return FPaths::Combine(FCEGameData::SavedDir(), TEXT("F4SE"), TEXT("Plugins"), Name); }

	/** An ini section's keys and values in file order (a key given again keeps its place, takes the later value). */
	void ReadIniSection(const FString& Text, const FString& Section, TArray<FString>& Keys, TArray<FString>& Values)
	{
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines);
		bool bIn = false;
		for (const FString& Raw : Lines)
		{
			const FString Line = Raw.TrimStartAndEnd();
			if (Line.IsEmpty() || Line[0] == ';' || Line[0] == '#') continue;
			if (Line[0] == '[') { bIn = Line.Mid(1, Line.Len() - 2).TrimStartAndEnd().Equals(Section, ESearchCase::IgnoreCase); continue; }
			FString Key, Value;
			if (!bIn || !Line.Split(TEXT("="), &Key, &Value)) continue;
			Key.TrimStartAndEndInline();
			const int32 At = Keys.IndexOfByPredicate([&Key](const FString& K) { return K.Equals(Key, ESearchCase::IgnoreCase); });
			if (At == INDEX_NONE) { Keys.Add(Key); Values.Add(Value.TrimStartAndEnd()); }
			else Values[At] = Value.TrimStartAndEnd();
		}
	}

	/**
	 * Sets keys in an ini file's section (adding the section and keys as needed, keeping the file's other lines); with
	 * bResetSection the section's other keys go. False if the file can't be written.
	 */
	bool WriteIniValues(const FString& Path, const FString& Section, const TArray<FString>& Keys, const TArray<FString>& Values, bool bResetSection = false)
	{
		FString Text;
		FFileHelper::LoadFileToString(Text, *Path);
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, false);
		int32 SectionAt = INDEX_NONE, End = Lines.Num();
		for (int32 i = 0; i < Lines.Num(); ++i)
		{
			const FString Line = Lines[i].TrimStartAndEnd();
			if (!Line.StartsWith(TEXT("["))) continue;
			if (SectionAt != INDEX_NONE) { End = i; break; }
			if (Line.Mid(1, Line.Len() - 2).TrimStartAndEnd().Equals(Section, ESearchCase::IgnoreCase)) SectionAt = i;
		}
		if (SectionAt == INDEX_NONE)
		{
			Lines.Add(TEXT("[") + Section + TEXT("]"));
			SectionAt = Lines.Num() - 1;
			End = Lines.Num();
		}
		if (bResetSection)
		{
			for (int32 i = End - 1; i > SectionAt; --i)
			{
				const FString Line = Lines[i].TrimStartAndEnd();
				if (Line.Contains(TEXT("=")) && Line[0] != ';' && Line[0] != '#') { Lines.RemoveAt(i); --End; }
			}
		}
		for (int32 k = 0; k < Keys.Num(); ++k)
		{
			const FString Entry = Keys[k] + TEXT("=") + (Values.IsValidIndex(k) ? Values[k] : FString());
			bool bDone = false;
			for (int32 i = SectionAt + 1; i < End && !bDone; ++i)
			{
				FString K, Rest;
				if (Lines[i].TrimStartAndEnd().Split(TEXT("="), &K, &Rest) && K.TrimStartAndEnd().Equals(Keys[k], ESearchCase::IgnoreCase)) { Lines[i] = Entry; bDone = true; }
			}
			if (!bDone) Lines.Insert(Entry, End++);
		}
		return FFileHelper::SaveStringToFile(FString::Join(Lines, TEXT("\n")) + TEXT("\n"), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
}

void UCEScriptSubsystem::RegisterLibraryNatives()
{
	FScriptVM& V = *VM;
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto ArrayArg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Array ? C.Args[i].Array : nullptr; };

	// ================================================================ Papyrus Common Library
	const FName Operator(TEXT("System:Operator")), Math(TEXT("System:Math")), Int32(TEXT("System:Int32")), Strings(TEXT("System:Strings")),
		Array(TEXT("System:Array")), Console(TEXT("System:Console")), Internal(TEXT("System:Internal")), Translations(TEXT("System:Translations")),
		PclGame(TEXT("System:Game"));
	// Bits (the values are unsigned in the library; Papyrus ints carry the same bits).
	V.RegisterNative(Operator, TEXT("HasFlag"), [Int](FNativeCall& C) { const uint32 F = uint32(Int(C, 1, 0)); C.Result = SV::MakeBool(F != 0 && (uint32(Int(C, 0, 0)) & F) == F); });
	V.RegisterNative(Operator, TEXT("SetFlag"), [Int, Bool](FNativeCall& C)
	{
		const uint32 Value = uint32(Int(C, 0, 0)), F = uint32(Int(C, 1, 0));
		C.Result = SV::MakeInt(int32(Bool(C, 2, true) ? Value | F : Value & ~F));
	});
	V.RegisterNative(Operator, TEXT("AND"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(Int(C, 0, 0)) & uint32(Int(C, 1, 0)))); });
	V.RegisterNative(Operator, TEXT("OR"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(Int(C, 0, 0)) | uint32(Int(C, 1, 0)))); });
	V.RegisterNative(Operator, TEXT("XOR"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(Int(C, 0, 0)) ^ uint32(Int(C, 1, 0)))); });
	V.RegisterNative(Operator, TEXT("LShift"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(Int(C, 0, 0)) << (Int(C, 1, 0) & 31))); });
	V.RegisterNative(Operator, TEXT("RShift"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(Int(C, 0, 0)) >> (Int(C, 1, 0) & 31))); });
	V.RegisterNative(Operator, TEXT("Compare"), [](FNativeCall& C) { C.Result = SV::MakeInt(C.Args.Num() >= 2 ? CompareVars(C.Args[0], C.Args[1]) : 0); });
	// Maths.
	V.RegisterNative(Math, TEXT("ClampF"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Clamp(Float(C, 0, 0.f), Float(C, 1, 0.f), FMath::Max(Float(C, 1, 0.f), Float(C, 2, 0.f)))); });
	V.RegisterNative(Math, TEXT("MaxF"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Max(Float(C, 0, 0.f), Float(C, 1, 0.f))); });
	V.RegisterNative(Math, TEXT("MinF"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Min(Float(C, 0, 0.f), Float(C, 1, 0.f))); });
	V.RegisterNative(Math, TEXT("Sqrt"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Sqrt(FMath::Max(Float(C, 0, 0.f), 0.f))); });
	V.RegisterNative(Math, TEXT("Acos"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Float(C, 0, 0.f), -1.f, 1.f)))); });
	V.RegisterNative(Math, TEXT("Pow"), [Float](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Pow(Float(C, 0, 0.f), Float(C, 1, 1.f))); });
	V.RegisterNative(Math, TEXT("LogN"), [Float](FNativeCall& C)
	{
		const float Value = Float(C, 0, 0.f), Base = Float(C, 1, 0.f);
		C.Result = SV::MakeFloat(Value > 0.f && Base > 0.f && Base != 1.f ? FMath::Loge(Value) / FMath::Loge(Base) : 0.f);
	});
	V.RegisterNative(Math, TEXT("RandomSeed"), [](FNativeCall& C) { C.Result = SV::MakeInt(FMath::Rand()); });
	// Strings and numbers.
	V.RegisterNative(Int32, TEXT("TryParse"), [Str, Int](FNativeCall& C)
	{
		FString Text = Str(C, 0).TrimStartAndEnd();
		const int32 Base = Int(C, 1, 10), Default = Int(C, 2, 0);
		if (Base == 16 && Text.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Text.RightChopInline(2);
		TCHAR* End = nullptr;
		const int64 Value = Text.IsEmpty() ? 0 : FCString::Strtoi64(*Text, &End, Base == 0 ? 10 : Base);
		C.Result = SV::MakeInt(Text.IsEmpty() || !End || *End != 0 ? Default : int32(uint32(Value)));
	});
	// Format(text, args): fmt's rules (the library is built on it): "{}" takes the next argument, "{1}" a numbered one,
	// "{:.2f}"-style specs (precision, x/X hex, d), "{{" and "}}" are braces.
	V.RegisterNative(Strings, TEXT("Format"), [Str, ArrayArg](FNativeCall& C)
	{
		C.Result = SV::MakeString(PclFormat(Str(C, 0), ArrayArg(C, 1)));
	});
	// Arrays: a copy, and sorted (a new array; Var values compared as above).
	V.RegisterNative(Array, TEXT("Copy"), [ArrayArg](FNativeCall& C)
	{
		const TSharedPtr<CEScript::FScriptArray> From = ArrayArg(C, 0);
		if (!From) return;
		C.Result = SV::MakeArray(MakeShared<CEScript::FScriptArray>(*From));
	});
	V.RegisterNative(Array, TEXT("Sort"), [ArrayArg, Bool](FNativeCall& C)
	{
		const TSharedPtr<CEScript::FScriptArray> From = ArrayArg(C, 0);
		if (!From) return;
		TSharedPtr<CEScript::FScriptArray> Sorted = MakeShared<CEScript::FScriptArray>(*From);
		const bool bDescending = Bool(C, 1, false);
		Sorted->Items.StableSort([bDescending](const SV& A, const SV& B) { const int32 R = CompareVars(A, B); return bDescending ? R > 0 : R < 0; });
		C.Result = SV::MakeArray(Sorted);
	});
	// Arrays as the library's Var[] functions take them: new arrays (the input's element type), values compared as above.
	auto Same = [](const SV& A, const SV& B) { return CompareVars(A, B) == 0; };
	auto NewLike = [](const TSharedPtr<CEScript::FScriptArray>& From)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = From ? From->ElementType : FName(TEXT("Var"));
		return A;
	};
	auto Items = [ArrayArg](const FNativeCall& C, int32 i) { const TSharedPtr<CEScript::FScriptArray> A = ArrayArg(C, i); return A ? A->Items : TArray<SV>(); };
	auto Arg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i] : SV(); };
	auto Has = [Same](const TArray<SV>& In, const SV& V) { return In.ContainsByPredicate([&](const SV& X) { return Same(X, V); }); };
	V.RegisterNative(Array, TEXT("Add"), [ArrayArg, NewLike, Items, Arg](FNativeCall& C) { auto A = NewLike(ArrayArg(C, 0)); A->Items = Items(C, 0); A->Items.Add(Arg(C, 1)); C.Result = SV::MakeArray(A); });
	V.RegisterNative(Array, TEXT("AddRange"), [ArrayArg, NewLike, Items](FNativeCall& C) { auto A = NewLike(ArrayArg(C, 0)); A->Items = Items(C, 0); A->Items.Append(Items(C, 1)); C.Result = SV::MakeArray(A); });
	V.RegisterNative(Array, TEXT("Insert"), [ArrayArg, NewLike, Items, Arg, Int](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		A->Items = Items(C, 0);
		A->Items.Insert(Arg(C, 2), FMath::Clamp(Int(C, 1, 0), 0, A->Items.Num()));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("InsertRange"), [ArrayArg, NewLike, Items, Int](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		A->Items = Items(C, 0);
		A->Items.Insert(Items(C, 2), FMath::Clamp(Int(C, 1, 0), 0, A->Items.Num()));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Remove"), [ArrayArg, NewLike, Items, Arg, Same](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		A->Items = Items(C, 0);
		const int32 At = A->Items.IndexOfByPredicate([&](const SV& X) { return Same(X, Arg(C, 1)); });
		if (At != INDEX_NONE) A->Items.RemoveAt(At);
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("RemoveAll"), [ArrayArg, NewLike, Items, Arg, Same](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		for (const SV& X : Items(C, 0)) if (!Same(X, Arg(C, 1))) A->Items.Add(X);
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Contains"), [Items, Arg, Has](FNativeCall& C) { C.Result = SV::MakeBool(Has(Items(C, 0), Arg(C, 1))); });
	// All / Any(array, values): the array holds every one / one of them.
	V.RegisterNative(Array, TEXT("All"), [Items, Has](FNativeCall& C) { const TArray<SV> In = Items(C, 0); bool b = true; for (const SV& V : Items(C, 1)) b &= Has(In, V); C.Result = SV::MakeBool(b); });
	V.RegisterNative(Array, TEXT("Any"), [Items, Has](FNativeCall& C) { const TArray<SV> In = Items(C, 0); bool b = false; for (const SV& V : Items(C, 1)) b |= Has(In, V); C.Result = SV::MakeBool(b); });
	V.RegisterNative(Array, TEXT("StartsWith"), [Items, Arg, Same](FNativeCall& C) { const TArray<SV> In = Items(C, 0); C.Result = SV::MakeBool(In.Num() && Same(In[0], Arg(C, 1))); });
	V.RegisterNative(Array, TEXT("EndsWith"), [Items, Arg, Same](FNativeCall& C) { const TArray<SV> In = Items(C, 0); C.Result = SV::MakeBool(In.Num() && Same(In.Last(), Arg(C, 1))); });
	// IndexOf / LastIndexOf(array, value, start, count): within count items from start (count < 1: to the end), -1 if not there.
	auto Search = [Items, Arg, Same, Int](bool bLast)
	{
		return [Items, Arg, Same, Int, bLast](FNativeCall& C)
		{
			const TArray<SV> In = Items(C, 0);
			const int32 N = In.Num();
			int32 Found = -1;
			if (bLast)
			{
				const int32 Start = C.Args.IsValidIndex(2) && Int(C, 2, -1) >= 0 ? FMath::Min(Int(C, 2, -1), N - 1) : N - 1;
				const int32 Count = Int(C, 3, 0) > 0 ? Int(C, 3, 0) : Start + 1;
				for (int32 i = Start; i >= 0 && i > Start - Count && Found < 0; --i) if (Same(In[i], Arg(C, 1))) Found = i;
			}
			else
			{
				const int32 Start = FMath::Max(0, Int(C, 2, 0));
				const int32 End = Int(C, 3, 0) > 0 ? FMath::Min(N, Start + Int(C, 3, 0)) : N;
				for (int32 i = Start; i < End && Found < 0; ++i) if (Same(In[i], Arg(C, 1))) Found = i;
			}
			C.Result = SV::MakeInt(Found);
		};
	};
	V.RegisterNative(Array, TEXT("IndexOf"), Search(false));
	V.RegisterNative(Array, TEXT("LastIndexOf"), Search(true));
	V.RegisterNative(Array, TEXT("Reverse"), [ArrayArg, NewLike, Items](FNativeCall& C) { auto A = NewLike(ArrayArg(C, 0)); A->Items = Items(C, 0); Algo::Reverse(A->Items); C.Result = SV::MakeArray(A); });
	V.RegisterNative(Array, TEXT("Skip"), [ArrayArg, NewLike, Items, Int](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		const TArray<SV> In = Items(C, 0);
		for (int32 i = FMath::Max(0, Int(C, 1, 0)); i < In.Num(); ++i) A->Items.Add(In[i]);
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Take"), [ArrayArg, NewLike, Items, Int](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		const TArray<SV> In = Items(C, 0);
		for (int32 i = 0; i < FMath::Min(In.Num(), Int(C, 1, 0)); ++i) A->Items.Add(In[i]);
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Distinct"), [ArrayArg, NewLike, Items, Has](FNativeCall& C) { auto A = NewLike(ArrayArg(C, 0)); for (const SV& X : Items(C, 0)) if (!Has(A->Items, X)) A->Items.Add(X); C.Result = SV::MakeArray(A); });
	V.RegisterNative(Array, TEXT("Union"), [ArrayArg, NewLike, Items, Has](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		for (const int32 k : { 0, 1 }) for (const SV& X : Items(C, k)) if (!Has(A->Items, X)) A->Items.Add(X);
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Intersect"), [ArrayArg, NewLike, Items, Has](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		const TArray<SV> Other = Items(C, 1);
		for (const SV& X : Items(C, 0)) if (Has(Other, X) && !Has(A->Items, X)) A->Items.Add(X);
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Except"), [ArrayArg, NewLike, Items, Has](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		const TArray<SV> Other = Items(C, 1);
		for (const SV& X : Items(C, 0)) if (!Has(Other, X) && !Has(A->Items, X)) A->Items.Add(X);
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("DeepCopy"), [ArrayArg](FNativeCall& C)
	{
		const TSharedPtr<CEScript::FScriptArray> From = ArrayArg(C, 0);
		if (!From) return;
		TFunction<SV(const SV&)> Copy = [&Copy](const SV& V) -> SV
		{
			if (V.Type != EType::Array || !V.Array) return V;
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = V.Array->ElementType;
			for (const SV& X : V.Array->Items) A->Items.Add(Copy(X));
			return SV::MakeArray(A);
		};
		C.Result = Copy(C.Args[0]);
	});
	V.RegisterNative(Array, TEXT("RepeatVar"), [Int, Arg](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Var");
		A->Items.Init(Arg(C, 1), FMath::Clamp(Int(C, 0, 0), 0, 128));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Range"), [Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Int");
		for (int32 i = 0; i < FMath::Clamp(Int(C, 1, 0), 0, 128); ++i) A->Items.Add(SV::MakeInt(Int(C, 0, 0) + i * Int(C, 2, 1)));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("RangeFloat"), [Int, Float](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Float");
		for (int32 i = 0; i < FMath::Clamp(Int(C, 1, 0), 0, 128); ++i) A->Items.Add(SV::MakeFloat(Float(C, 0, 0.f) + i * Float(C, 2, 1.f)));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Array, TEXT("Sum"), [Items](FNativeCall& C) { int32 S = 0; for (const SV& X : Items(C, 0)) S += X.AsInt(); C.Result = SV::MakeInt(S); });
	V.RegisterNative(Array, TEXT("SumFloat"), [Items](FNativeCall& C) { float S = 0.f; for (const SV& X : Items(C, 0)) S += X.AsFloat(); C.Result = SV::MakeFloat(S); });
	V.RegisterNative(Array, TEXT("Average"), [Items](FNativeCall& C) { const TArray<SV> In = Items(C, 0); int64 S = 0; for (const SV& X : In) S += X.AsInt(); C.Result = SV::MakeInt(In.Num() ? int32(S / In.Num()) : 0); });
	V.RegisterNative(Array, TEXT("AverageFloat"), [Items](FNativeCall& C) { const TArray<SV> In = Items(C, 0); float S = 0.f; for (const SV& X : In) S += X.AsFloat(); C.Result = SV::MakeFloat(In.Num() ? S / In.Num() : 0.f); });
	V.RegisterNative(Array, TEXT("Max"), [Items](FNativeCall& C) { SV Best; for (const SV& X : Items(C, 0)) if (Best.IsNone() || CompareVars(X, Best) > 0) Best = X; C.Result = Best; });
	V.RegisterNative(Array, TEXT("Min"), [Items](FNativeCall& C) { SV Best; for (const SV& X : Items(C, 0)) if (Best.IsNone() || CompareVars(X, Best) < 0) Best = X; C.Result = Best; });
	// Seeded randomness (the same seed, the same answers; not the library's own sequence).
	V.RegisterNative(Math, TEXT("SeededInt"), [Int](FNativeCall& C) { FRandomStream R(Int(C, 2, 0)); const int32 Lo = Int(C, 0, 0), Hi = Int(C, 1, 0); C.Result = SV::MakeInt(R.RandRange(FMath::Min(Lo, Hi), FMath::Max(Lo, Hi))); });
	V.RegisterNative(Math, TEXT("SeededFloat"), [Int, Float](FNativeCall& C) { FRandomStream R(Int(C, 2, 0)); const float Lo = Float(C, 0, 0.f), Hi = Float(C, 1, 1.f); C.Result = SV::MakeFloat(Lo + R.GetFraction() * (Hi - Lo)); });
	V.RegisterNative(Math, TEXT("SeededBool"), [Int](FNativeCall& C) { FRandomStream R(Int(C, 0, 0)); C.Result = SV::MakeBool(R.GetFraction() < 0.5f); });
	V.RegisterNative(Math, TEXT("SeededShuffle"), [ArrayArg, NewLike, Items, Int](FNativeCall& C)
	{
		auto A = NewLike(ArrayArg(C, 0));
		A->Items = Items(C, 0);
		FRandomStream R(Int(C, 1, 0));
		for (int32 i = A->Items.Num() - 1; i > 0; --i) A->Items.Swap(i, R.RandRange(0, i));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Operator, TEXT("IsNone"), [](FNativeCall& C)
	{
		const SV& V = C.Args.Num() ? C.Args[0] : SV();
		C.Result = SV::MakeBool(V.IsNone() || (V.Type == EType::Object && !V.Object) || (V.Type == EType::Array && !V.Array));
	});
	// Numbers to text: a format of "" or D<width> (decimal), X / x<width> (hex), B<width> (binary).
	auto NumberText = [](uint32 Bits, bool bSigned, const FString& Format)
	{
		const TCHAR Kind = Format.IsEmpty() ? TEXT('D') : Format[0];
		const int32 Width = Format.Len() > 1 ? FCString::Atoi(*Format.Mid(1)) : 0;
		FString S;
		if (Kind == TEXT('X')) S = FString::Printf(TEXT("%X"), Bits);
		else if (Kind == TEXT('x')) S = FString::Printf(TEXT("%x"), Bits);
		else if (Kind == TEXT('B') || Kind == TEXT('b')) { uint32 N = Bits; do { S = ((N & 1) ? TEXT("1") : TEXT("0")) + S; N >>= 1; } while (N); }
		else S = bSigned ? FString::Printf(TEXT("%d"), int32(Bits)) : FString::Printf(TEXT("%u"), Bits);
		const bool bNeg = S.StartsWith(TEXT("-"));
		if (bNeg) S.RightChopInline(1);
		while (S.Len() < Width) S = TEXT("0") + S;
		return bNeg ? TEXT("-") + S : S;
	};
	V.RegisterNative(Int32, TEXT("ToString"), [Int, Str, NumberText](FNativeCall& C) { C.Result = SV::MakeString(NumberText(uint32(Int(C, 0, 0)), true, Str(C, 1))); });
	const FName UInt32(TEXT("System:UInt32"));
	V.RegisterNative(UInt32, TEXT("ToString"), [Int, Str, NumberText](FNativeCall& C) { C.Result = SV::MakeString(NumberText(uint32(Int(C, 0, 0)), false, Str(C, 1))); });
	V.RegisterNative(UInt32, TEXT("TryParse"), [Str, Int](FNativeCall& C)
	{
		FString Text = Str(C, 0).TrimStartAndEnd();
		const int32 Base = Int(C, 1, 10);
		if (Base == 16 && Text.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Text.RightChopInline(2);
		TCHAR* End = nullptr;
		const uint64 Value = Text.IsEmpty() || Text.StartsWith(TEXT("-")) ? 0 : FCString::Strtoui64(*Text, &End, Base == 0 ? 10 : Base);
		C.Result = SV::MakeInt(Text.IsEmpty() || !End || *End != 0 || Value > MAX_uint32 ? Int(C, 2, 0) : int32(uint32(Value)));
	});
	V.RegisterNative(UInt32, TEXT("Min"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(UInt32, TEXT("Max"), [](FNativeCall& C) { C.Result = SV::MakeInt(int32(MAX_uint32)); });
	// Strings: their length, split (count < 1: all of it; separator empty: by character), joined.
	V.RegisterNative(Strings, TEXT("Size"), [Str](FNativeCall& C) { C.Result = SV::MakeInt(Str(C, 0).Len()); });
	V.RegisterNative(Strings, TEXT("Split"), [Str, Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("String");
		const FString S = Str(C, 0), Sep = Str(C, 1);
		const int32 Max = Int(C, 2, 0);
		TArray<FString> Parts;
		if (Sep.IsEmpty()) for (const TCHAR Ch : S) Parts.Add(FString(1, &Ch));
		else
		{
			int32 From = 0;
			for (int32 At; (At = S.Find(Sep, ESearchCase::CaseSensitive, ESearchDir::FromStart, From)) != INDEX_NONE && (Max < 1 || Parts.Num() < Max - 1); From = At + Sep.Len())
			{
				Parts.Add(S.Mid(From, At - From));
			}
			Parts.Add(S.Mid(From));
		}
		for (const FString& P : Parts) if (A->Items.Num() < 128) A->Items.Add(SV::MakeString(P));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Strings, TEXT("Join"), [Items, Str](FNativeCall& C)
	{
		TArray<FString> Parts;
		for (const SV& X : Items(C, 0)) Parts.Add(X.AsString());
		C.Result = SV::MakeString(FString::Join(Parts, *Str(C, 1)));
	});
	// Console: the selected reference (a script's choice, else the crosshair's) and its history (kept, nothing shows it).
	V.RegisterNative(Console, TEXT("SetSelectedRef"), [this](FNativeCall& C)
	{
		if (State) { if (ArgForm(C, 0).IsNull()) State->RefForms.FindOrAdd(TEXT("ConsoleSelected")).Remove(FFormKey()); else State->RefForms.FindOrAdd(TEXT("ConsoleSelected")).Add(FFormKey(), ArgForm(C, 0)); }
	});
	V.RegisterNative(Console, TEXT("SetHistory"), [this, Str](FNativeCall& C) { if (State) State->PluginValues.Add(TEXT("ConsoleHistory"), Str(C, 0)); });
	// Form.HasFlag(form, flag): its record header's flags (all of the flag's bits).
	const FName PclForm(TEXT("System:Form"));
	V.RegisterNative(PclForm, TEXT("HasFlag"), [this, Int](FNativeCall& C)
	{
		FRecordData R;
		const uint32 F = uint32(Int(C, 1, 0));
		C.Result = SV::MakeBool(F != 0 && ReadRecord(ArgForm(C, 0), R) && (R.Flags & F) == F);
	});
	// ScriptObject.GetName(object): its script's name; Create(name, properties): a script object of its own (no form),
	// its properties set from the pairs (Key, Value), kept while the game runs.
	const FName PclScript(TEXT("System:ScriptObject"));
	V.RegisterNative(PclScript, TEXT("GetName"), [](FNativeCall& C)
	{
		const SV& V = C.Args.Num() ? C.Args[0] : SV();
		C.Result = SV::MakeString(V.Type == EType::Object && V.Object && V.Object->Class ? V.Object->Class->Name.ToString() : FString());
	});
	V.RegisterNative(PclScript, TEXT("Create"), [this, Str, ArrayArg](FNativeCall& C)
	{
		const FName Name(*Str(C, 0));
		if (Name.IsNone() || !VM->GetClass(Name)) { C.Result = SV(); return; }
		TSharedRef<CEScript::FScriptGameObject> Owner = MakeShared<CEScript::FScriptGameObject>();
		Owner->NativeClass = TEXT("ScriptObject");
		const TSharedPtr<FScriptInstance> Made = VM->Attach(Owner, Name);
		if (!Made) { C.Result = SV(); return; }
		FreeScriptObjects.Add(Owner);
		if (const TSharedPtr<CEScript::FScriptArray> Pairs = ArrayArg(C, 1))
		{
			for (const SV& P : Pairs->Items)
			{
				const SV* Key = FScriptVM::StructMember(P, TEXT("Name")); // System:Pairs#Pair
				if (!Key) Key = FScriptVM::StructMember(P, TEXT("Key"));
				const SV* Value = FScriptVM::StructMember(P, TEXT("Value"));
				if (Key && Value) VM->SetPropertyInitial(Made, FName(*Key->AsString()), *Value);
			}
		}
		C.Result = SV::MakeObject(Made);
	});
	// IO.Directory: files and folders under Data (loose and in archives), by a * / ? pattern.
	const FName PclDir(TEXT("System:IO:Directory"));
	auto Listing = [this, Str, Bool](bool bFolders)
	{
		return [this, Str, Bool, bFolders](FNativeCall& C)
		{
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = TEXT("String");
			const TSharedPtr<const FCEGameData> Data = GameData();
			FString Root = Str(C, 0).Replace(TEXT("\\"), TEXT("/")).ToLower();
			if (Root.StartsWith(TEXT("data/"))) Root.RightChopInline(5);
			if (!Root.IsEmpty() && !Root.EndsWith(TEXT("/"))) Root += TEXT("/");
			const FString Pattern = Str(C, 1).IsEmpty() ? FString(TEXT("*")) : Str(C, 1).ToLower();
			const bool bDeep = Bool(C, 2, false);
			TSet<FString> Seen;
			if (Data)
			{
				for (const FString& Path : Data->GetVfs().FindPaths(Root, TEXT("")))
				{
					const FString Rest = Path.RightChop(Root.Len());
					TArray<FString> Parts;
					Rest.ParseIntoArray(Parts, TEXT("/"));
					if (Parts.IsEmpty()) continue;
					// Folders: each level below the root (only the first without recursion); files: the last part.
					const int32 Levels = bFolders ? Parts.Num() - 1 : 1;
					for (int32 l = 0; l < Levels; ++l)
					{
						if (!bDeep && (bFolders ? l > 0 : Parts.Num() > 1)) break;
						const FString Name = bFolders ? Parts[l] : Parts.Last();
						if (!Name.MatchesWildcard(Pattern)) continue;
						const FString Full = (Root + FString::Join(TArrayView<const FString>(Parts.GetData(), bFolders ? l + 1 : Parts.Num()), TEXT("/"))).Replace(TEXT("/"), TEXT("\\"));
						if (!Seen.Contains(Full) && A->Items.Num() < 128) { Seen.Add(Full); A->Items.Add(SV::MakeString(Full)); }
					}
				}
			}
			C.Result = SV::MakeArray(A);
		};
	};
	V.RegisterNative(PclDir, TEXT("GetFiles"), Listing(false));
	V.RegisterNative(PclDir, TEXT("GetDirectories"), Listing(true));
	// Logging.
	V.RegisterNative(Console, TEXT("WriteLine"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Log, TEXT("Papyrus console: %s"), *Str(C, 0)); });
	V.RegisterNative(Internal, TEXT("LogError"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Warning, TEXT("Papyrus (PCL): %s"), *Str(C, 0)); });
	// This engine stands in for the current game release.
	V.RegisterNative(PclGame, TEXT("IsOldGen"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(PclGame, TEXT("IsNextGen"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	// Translations: the game's strings, PCL's JSON files among them (FCEGameData::GetTranslations), with scripts' edits.
	auto Translation = [this](const FString& Key) -> TOptional<FString>
	{
		if (const TOptional<FString>* Edit = PclTranslationEdits.Find(Key)) return *Edit;
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString* Found = Data ? Data->GetTranslations().Find(Key) : nullptr;
		return Found ? TOptional<FString>(*Found) : TOptional<FString>();
	};
	V.RegisterNative(Translations, TEXT("GetValue"), [Translation, Str](FNativeCall& C)
	{
		const TOptional<FString> Found = Translation(Str(C, 0));
		C.Result = SV::MakeString(Found ? *Found : Str(C, 1));
	});
	V.RegisterNative(Translations, TEXT("Contains"), [Translation, Str](FNativeCall& C) { C.Result = SV::MakeBool(Translation(Str(C, 0)).IsSet()); });
	V.RegisterNative(Translations, TEXT("GetLanguageCode"), [](FNativeCall& C)
	{
		FString Language = TEXT("en");
		FParse::Value(FCommandLine::Get(), TEXT("CELanguage="), Language);
		C.Result = SV::MakeString(Language.ToLower());
	});
	// Add only makes a new key, SetValue only changes one there is; both answer whether they did.
	V.RegisterNative(Translations, TEXT("Add"), [this, Translation, Str](FNativeCall& C)
	{
		const bool bNew = !Str(C, 0).IsEmpty() && !Translation(Str(C, 0)).IsSet();
		if (bNew) PclTranslationEdits.Add(Str(C, 0), Str(C, 1));
		C.Result = SV::MakeBool(bNew);
	});
	V.RegisterNative(Translations, TEXT("SetValue"), [this, Translation, Str](FNativeCall& C)
	{
		const bool bThere = Translation(Str(C, 0)).IsSet();
		if (bThere) PclTranslationEdits.Add(Str(C, 0), Str(C, 1));
		C.Result = SV::MakeBool(bThere);
	});
	V.RegisterNative(Translations, TEXT("Remove"), [this, Translation, Str](FNativeCall& C)
	{
		const bool bThere = Translation(Str(C, 0)).IsSet();
		if (bThere) PclTranslationEdits.Add(Str(C, 0), TOptional<FString>());
		C.Result = SV::MakeBool(bThere);
	});
	RegisterPclNatives();
	RegisterPclValueNatives();
	RegisterPclGameNatives();
	RegisterPclEventNatives();
	RegisterPclNetImmerseNatives();
	RegisterPclDataNatives();
	RegisterGoeFieldNatives();
	RegisterGoeInventoryNatives();
	RegisterGoeUtilityNatives();
	RegisterGoeActorNatives();
	RegisterGoeReferenceNatives();
	RegisterGoeQuestNatives();
	RegisterGoeFormNatives();
	RegisterPowerGridNatives();
	RegisterScriptRunnerNatives();

	// ================================================================ F4SE / Baka Framework / LL_FourPlay
	// F4SE ObjectReference.GetInventoryItems: each kind of item it holds.
	V.RegisterNative(TEXT("ObjectReference"), TEXT("GetInventoryItems"), [this](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		TArray<FFormKey> Items;
		if (!ListCharacterItems || !ListCharacterItems(Me, Items))
		{
			for (const TPair<FFormKey, int32>& I : ReferenceContents(Me)) if (I.Value > 0) Items.Add(I.Key);
		}
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("Form");
		for (const FFormKey& Item : Items) Out->Items.Add(FormValue(Item, TEXT("Form")));
		C.Result = SV::MakeArray(Out);
	});
	// F4SE Utility.VarToVarArray: the array a Var holds (None if it holds something else).
	V.RegisterNative(TEXT("Utility"), TEXT("VarToVarArray"), [](FNativeCall& C)
	{
		if (C.Args.Num() && C.Args[0].Type == EType::Array) C.Result = C.Args[0];
	});
	V.RegisterNative(TEXT("Utility"), TEXT("VarArrayToVar"), [](FNativeCall& C) { if (C.Args.Num()) C.Result = C.Args[0]; });
	// Baka Framework StringUtil.StringToArray(text, delimiter).
	V.RegisterNative(TEXT("StringUtil"), TEXT("StringToArray"), [Str](FNativeCall& C)
	{
		TArray<FString> Parts;
		const FString Delim = Str(C, 1);
		if (Delim.IsEmpty()) Parts.Add(Str(C, 0)); else Str(C, 0).ParseIntoArray(Parts, *Delim, false);
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("String");
		for (FString& P : Parts) Out->Items.Add(SV::MakeString(MoveTemp(P)));
		C.Result = SV::MakeArray(Out);
	});
	// F4SE UI.Set(menu, path, value) / UI.Get(menu, path): the parts of the HUD movie mods show, hide or fade.
	// On HUDMenu: visibility, alpha and text the HUD's own way (parts it has nothing to show in stay hidden); any other
	// property (x, y, scale, a script value) through the HUD's scripts' side (UI.Invoke / Load go there too).
	auto IsHudMenu = [](const FString& Menu) { return Menu.Equals(TEXT("HUDMenu"), ESearchCase::IgnoreCase); };
	// HUDMenu is the host's own HUD: a script acting for a friend doesn't reach it (nor yet the friend's: their HUD is on
	// their client, and UI.* isn't sent there; a gap for netcode). FCECustomMenus checks the same for its side.
	auto IsFriendsHud = [this, IsHudMenu](const FString& Menu)
	{
		if (!IsHudMenu(Menu) || PlayerIdOf(ActingPlayer()) == 0) return false;
		static bool bLogged = false;
		if (!bLogged)
		{
			bLogged = true;
			UE_LOG(LogCEWorld, Log, TEXT("Scripts: UI.Get / Set on HUDMenu for a friend: skipped (only the host's own HUD is reached)"));
		}
		return true;
	};
	auto IsHudOwnProperty = [](const FString& Path)
	{
		FString Property = Path;
		int32 Dot;
		if (Path.FindLastChar('.', Dot)) Property = Path.Mid(Dot + 1);
		for (const TCHAR* Own : { TEXT("visible"), TEXT("_visible"), TEXT("alpha"), TEXT("_alpha"), TEXT("text"), TEXT("htmlText") })
		{
			if (Property.Equals(Own, ESearchCase::IgnoreCase)) return true;
		}
		return false;
	};
	V.RegisterNative(TEXT("UI"), TEXT("Set"), [this, Str, IsHudMenu, IsHudOwnProperty, IsFriendsHud](FNativeCall& C)
	{
		if (IsFriendsHud(Str(C, 0)))
		{
			C.Result = SV::MakeBool(false);
			return;
		}
		if (SetMenuVar && FindCustomMenu(Str(C, 0)))
		{
			C.Result = SV::MakeBool(SetMenuVar(Str(C, 0), Str(C, 1), C.Args.IsValidIndex(2) ? C.Args[2] : SV()));
			return;
		}
		if (SetMenuVar && IsHudMenu(Str(C, 0)) && !IsHudOwnProperty(Str(C, 1)) && SetMenuVar(Str(C, 0), Str(C, 1), C.Args.IsValidIndex(2) ? C.Args[2] : SV()))
		{
			C.Result = SV::MakeBool(true);
			return;
		}
		FString Value;
		if (C.Args.IsValidIndex(2))
		{
			const SV& A = C.Args[2];
			Value = A.Type == EType::Bool ? FString(A.Bool ? TEXT("true") : TEXT("false")) : A.Type == EType::Int ? FString::FromInt(A.Int)
				: A.Type == EType::Float ? FString::SanitizeFloat(A.Float) : A.AsString();
		}
		C.Result = SV::MakeBool(SetMenuValue && SetMenuValue(Str(C, 0), Str(C, 1), Value));
	});
	V.RegisterNative(TEXT("UI"), TEXT("Get"), [this, Str, IsHudMenu, IsHudOwnProperty, IsFriendsHud](FNativeCall& C)
	{
		if (IsFriendsHud(Str(C, 0))) return;
		if (GetMenuVar && (FindCustomMenu(Str(C, 0)) || (IsHudMenu(Str(C, 0)) && !IsHudOwnProperty(Str(C, 1)))))
		{
			if (const TOptional<SV> R = GetMenuVar(Str(C, 0), Str(C, 1)))
			{
				C.Result = *R;
				return;
			}
			if (FindCustomMenu(Str(C, 0))) return;
		}
		const TOptional<FString> Value = GetMenuValue ? GetMenuValue(Str(C, 0), Str(C, 1)) : TOptional<FString>();
		if (!Value) return;
		if (*Value == TEXT("true") || *Value == TEXT("false")) C.Result = SV::MakeBool(*Value == TEXT("true"));
		else if (Value->IsNumeric()) C.Result = SV::MakeFloat(FCString::Atof(**Value));
		else C.Result = SV::MakeString(*Value);
	});
	// SUP F4SE files: "Data/..." paths read through the load order's files (a file a DLL would have written isn't there,
	// and mods take their defaults, as without that DLL).
	auto DataFile = [this](FString Path, FString& Out)
	{
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		if (Path.StartsWith(TEXT("data/"), ESearchCase::IgnoreCase)) Path.RightChopInline(5);
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error;
		if (Path.IsEmpty() || Path.Contains(TEXT("..")) || !Data || !Data->GetVfs().ReadFile(Path.ToLower(), Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	const FName SupF4se(TEXT("SUP_F4SE"));
	V.RegisterNative(SupF4se, TEXT("FileExists"), [DataFile, Str](FNativeCall& C) { FString Text; C.Result = SV::MakeInt(DataFile(Str(C, 0), Text) ? 1 : 0); });
	V.RegisterNative(SupF4se, TEXT("ReadINIStringFromFile"), [DataFile, Str](FNativeCall& C)
	{
		FString Text;
		TArray<FString> Keys, Values;
		if (DataFile(Str(C, 0), Text)) ReadIniSection(Text, Str(C, 1), Keys, Values);
		const int32 At = Keys.IndexOfByPredicate([Key = Str(C, 2)](const FString& K) { return K.Equals(Key, ESearchCase::IgnoreCase); });
		C.Result = SV::MakeString(At == INDEX_NONE ? FString() : Values[At]);
	});
	// LL_FourPlay: the functions mods call.
	const FName Llfp(TEXT("LL_FourPlay"));
	// Installed in load orders that ship its scripts (the version their LL_FourPlay script says, 52 in current ones); the
	// functions mods call are done here (CEExtraNatives.cpp too), so mods that need it (AAF Violate) run.
	V.RegisterNative(Llfp, TEXT("GetLLFPPluginVersion"), [&V](FNativeCall& C) { C.Result = SV::MakeFloat(V.GetClass(TEXT("LL_FourPlay")) ? 52.f : 0.f); });
	// Custom config files (Data/F4SE/Plugins/<name>): once a script writes one, its copy in Saved/F4SE/Plugins (begun from
	// the mod's file) is the file; until then, the mod's.
	auto ModConfigText = [this](const FString& Name, FString& Out)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data || !Data->GetVfs().ReadFile(TEXT("f4se/plugins/") + Name, Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	auto ConfigText = [ModConfigText](const FString& RawName, FString& Out)
	{
		const FString Name = PluginConfigName(RawName);
		return !Name.IsEmpty() && (FFileHelper::LoadFileToString(Out, *SavedPluginConfigPath(Name)) || ModConfigText(Name, Out));
	};
	auto ConfigValue = [ConfigText, Str](const FNativeCall& C) -> TOptional<FString>
	{
		FString Text;
		TArray<FString> Keys, Values;
		if (!ConfigText(Str(C, 0), Text)) return {};
		ReadIniSection(Text, Str(C, 1), Keys, Values);
		const int32 At = Keys.IndexOfByPredicate([Key = Str(C, 2)](const FString& K) { return K.Equals(Key, ESearchCase::IgnoreCase); });
		return At == INDEX_NONE ? TOptional<FString>() : TOptional<FString>(Values[At]);
	};
	auto SetConfig = [ModConfigText](const FString& RawName, const FString& Section, const TArray<FString>& Keys, const TArray<FString>& Values, bool bReset)
	{
		const FString Name = PluginConfigName(RawName);
		if (Name.IsEmpty()) return false;
		const FString Path = SavedPluginConfigPath(Name);
		FString Seed;
		if (!FPaths::FileExists(Path) && ModConfigText(Name, Seed)) FFileHelper::SaveStringToFile(Seed, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		return WriteIniValues(Path, Section, Keys, Values, bReset);
	};
	V.RegisterNative(Llfp, TEXT("GetCustomConfigPath"), [Str](FNativeCall& C) { C.Result = SV::MakeString(SavedPluginConfigPath(PluginConfigName(Str(C, 0)))); });
	V.RegisterNative(Llfp, TEXT("GetCustomConfigOption"), [ConfigValue](FNativeCall& C) { C.Result = SV::MakeString(ConfigValue(C).Get(FString())); });
	V.RegisterNative(Llfp, TEXT("GetCustomConfigOption_UInt32"), [ConfigValue](FNativeCall& C) { C.Result = SV::MakeInt(FCString::Atoi(*ConfigValue(C).Get(TEXT("0")))); });
	V.RegisterNative(Llfp, TEXT("GetCustomConfigOption_float"), [ConfigValue](FNativeCall& C) { C.Result = SV::MakeFloat(FCString::Atof(*ConfigValue(C).Get(TEXT("0")))); });
	V.RegisterNative(Llfp, TEXT("SetCustomConfigOption"), [SetConfig, Str](FNativeCall& C) { C.Result = SV::MakeBool(SetConfig(Str(C, 0), Str(C, 1), { Str(C, 2) }, { Str(C, 3) }, false)); });
	V.RegisterNative(Llfp, TEXT("SetCustomConfigOption_UInt32"), [SetConfig, Str](FNativeCall& C)
	{
		C.Result = SV::MakeBool(SetConfig(Str(C, 0), Str(C, 1), { Str(C, 2) }, { FString::FromInt(C.Args.IsValidIndex(3) ? C.Args[3].AsInt() : 0) }, false));
	});
	V.RegisterNative(Llfp, TEXT("SetCustomConfigOption_float"), [SetConfig, Str](FNativeCall& C)
	{
		C.Result = SV::MakeBool(SetConfig(Str(C, 0), Str(C, 1), { Str(C, 2) }, { FString::SanitizeFloat(C.Args.IsValidIndex(3) ? C.Args[3].AsFloat() : 0.f) }, false));
	});
	// GetCustomConfigOptions(file, section): [keys as String[], values as String[]], each in a Var.
	V.RegisterNative(Llfp, TEXT("GetCustomConfigOptions"), [ConfigText, Str](FNativeCall& C)
	{
		FString Text;
		TArray<FString> Keys, Values;
		if (ConfigText(Str(C, 0), Text)) ReadIniSection(Text, Str(C, 1), Keys, Values);
		auto Strings = [](const TArray<FString>& In)
		{
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = TEXT("String");
			for (const FString& S : In) A->Items.Add(SV::MakeString(S));
			return SV::MakeArray(A);
		};
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("Var");
		Out->Items.Add(Strings(Keys));
		Out->Items.Add(Strings(Values));
		C.Result = SV::MakeArray(Out);
	});
	auto StringsArg = [ArrayArg](const FNativeCall& C, int32 i)
	{
		TArray<FString> Out;
		if (const TSharedPtr<CEScript::FScriptArray> A = ArrayArg(C, i)) for (const SV& Item : A->Items) Out.Add(Item.AsString());
		return Out;
	};
	V.RegisterNative(Llfp, TEXT("SetCustomConfigOptions"), [SetConfig, Str, StringsArg](FNativeCall& C)
	{
		C.Result = SV::MakeBool(SetConfig(Str(C, 0), Str(C, 1), StringsArg(C, 2), StringsArg(C, 3), false));
	});
	V.RegisterNative(Llfp, TEXT("ResetCustomConfigOptions"), [SetConfig, Str, StringsArg](FNativeCall& C)
	{
		C.Result = SV::MakeBool(SetConfig(Str(C, 0), Str(C, 1), StringsArg(C, 2), StringsArg(C, 3), true));
	});
	V.RegisterNative(Llfp, TEXT("IntToHexString"), [](FNativeCall& C) { C.Result = SV::MakeString(FString::Printf(TEXT("%X"), uint32(C.Args.Num() ? C.Args[0].AsInt() : 0))); });
	// HexStringToInt("0x1F" or "1F"): 0 if it isn't hex.
	V.RegisterNative(Llfp, TEXT("HexStringToInt"), [Str](FNativeCall& C)
	{
		FString Hex = Str(C, 0).TrimStartAndEnd();
		if (Hex.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Hex.RightChopInline(2);
		uint32 Value = 0;
		bool bOk = !Hex.IsEmpty() && Hex.Len() <= 8;
		for (const TCHAR Ch : Hex) { if (!FChar::IsHexDigit(Ch)) { bOk = false; break; } Value = (Value << 4) | uint32(FParse::HexDigit(Ch)); }
		C.Result = SV::MakeInt(bOk ? int32(Value) : 0);
	});
	// ObjectReferenceSetSimpleDisplayName(ref, name): the name it shows (GetDisplayName).
	V.RegisterNative(Llfp, TEXT("ObjectReferenceSetSimpleDisplayName"), [this, Str](FNativeCall& C)
	{
		const FFormKey Ref = ArgForm(C, 0);
		if (!Ref.IsNull()) SetGivenName(Ref, Str(C, 1));
		C.Result = SV::MakeBool(!Ref.IsNull());
	});

	// ================================================================ Garden of Eden / Lighthouse
	const FName GoE(TEXT("GardenOfEden")), GoE2(TEXT("GardenOfEden2")), Lighthouse(TEXT("Lighthouse"));
	// The release mods check for (19.7: Universal Disassembler wants 193 or later) when its DLL is installed, else none.
	V.RegisterNative(GoE, TEXT("GetVersionRelease"), [this](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		C.Result = SV::MakeInt(Data && Data->HasF4sePlugin(TEXT("GardenOfEdenPapyrusExtender.dll")) ? 197 : 0);
	});
	// Not installed (see the top of the file).
	V.RegisterNative(Lighthouse, TEXT("GetLighthouseVersion"), [](FNativeCall& C) { C.Result = SV(); });
	// Ini files by name (no extension) in Data/F4SE: the copy scripts wrote (Saved/F4SE) first, then the mods' files.
	auto ReadModIni = [this](const FString& Name, TMap<FString, FString>& Out)
	{
		bool bFound = false;
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error, Text;
		if (Data && Data->GetVfs().ReadFile((TEXT("f4se/") + FPaths::GetBaseFilename(Name) + TEXT(".ini")).ToLower(), Bytes, Error))
		{
			FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
			CEScriptDetail::ParseModIni(Text, Out);
			bFound = true;
		}
		if (FFileHelper::LoadFileToString(Text, *SavedIniPath(Name)))
		{
			CEScriptDetail::ParseModIni(Text, Out);
			bFound = true;
		}
		return bFound;
	};
	V.RegisterNative(GoE2, TEXT("DoesIniExist"), [ReadModIni, Str](FNativeCall& C) { TMap<FString, FString> Ini; C.Result = SV::MakeBool(ReadModIni(Str(C, 0), Ini)); });
	V.RegisterNative(GoE2, TEXT("ReadIni"), [ReadModIni, Str](FNativeCall& C)
	{
		TMap<FString, FString> Ini;
		ReadModIni(Str(C, 0), Ini);
		const FString* Value = Ini.Find(Str(C, 2).ToLower() + TEXT(":") + Str(C, 1).ToLower());
		C.Result = SV::MakeString(Value ? *Value : FString());
	});
	// Keeps the file's other lines; replaces or adds the key in its section.
	V.RegisterNative(GoE2, TEXT("WriteIni"), [Str](FNativeCall& C)
	{
		C.Result = SV::MakeBool(WriteIniValues(SavedIniPath(Str(C, 0)), Str(C, 1), { Str(C, 2) }, { Str(C, 3) }));
	});
	V.RegisterNative(GoE, TEXT("GetPlayerSprinting"), [this](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(ActingPlayer(), TEXT("Sprinting"), FFormKey())); });
	V.RegisterNative(GoE, TEXT("IsJumping"), [this](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(ArgForm(C, 0), TEXT("Jumping"), FFormKey())); });
	V.RegisterNative(GoE, TEXT("GetPlayerThirdPersonModelShown"), [this](FNativeCall& C) { C.Result = SV::MakeBool(!(IsFirstPerson && IsFirstPerson())); });
	// Conditions a form holds (an idle's, a perk's, a magic effect's...) run on references: Action is the subject,
	// Target the target. Index picks one condition (-1 all).
	auto HolderConditions = [this](const FFormKey& Holder, int32 Index, TArray<FCondition>& Out)
	{
		FRecordData R;
		if (Holder.IsNull() || !ReadRecord(Holder, R)) return false;
		CEData::DecodeConditions(R, Out);
		if (Index >= 0) { if (!Out.IsValidIndex(Index)) return false; Out = { Out[Index] }; }
		return true;
	};
	auto WithTarget = [this](const FFormKey& Target, TFunctionRef<void()> Work)
	{
		const FFormKey Was = ConditionTarget;
		ConditionTarget = Target;
		Work();
		ConditionTarget = Was;
	};
	auto LogUnknown = [](const FFormKey& Holder, TConstArrayView<FCondition> Conditions, const FString& Why)
	{
		static TSet<FFormKey> Logged;
		if (Logged.Contains(Holder)) return;
		Logged.Add(Holder);
		FString Functions;
		for (const FCondition& Cn : Conditions) Functions += FString::Printf(TEXT(" %u"), Cn.Function);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: GardenOfEden2 conditions of %s:%s: %s"), *Holder.ToString(), *Functions, *Why);
	};
	// IsConditionTrueOn(holder, action, target, index, id1, id2): 1 if they hold, 0 if not (functions not known: not).
	V.RegisterNative(GoE2, TEXT("IsConditionTrueOn"), [this, HolderConditions, WithTarget, LogUnknown, Int](FNativeCall& C)
	{
		const FFormKey Holder = ArgForm(C, 0), Action = ArgForm(C, 1), Target = ArgForm(C, 2);
		TArray<FCondition> Conditions;
		if (!HolderConditions(Holder, Int(C, 3, -1), Conditions)) { C.Result = SV::MakeInt(0); return; }
		bool bHolds = false, bUnknown = false;
		WithTarget(Target, [&]() { bHolds = ScriptConditions(Conditions, Action, FFormKey(), false, &bUnknown); });
		if (bUnknown) LogUnknown(Holder, Conditions, TEXT("some functions aren't known here (taken as not holding)"));
		C.Result = SV::MakeInt(bHolds ? 1 : 0);
	});
	// GetConditionResults(holder, action, target, index, id1, id2, overrideValues, overrideCases): each condition's
	// function value (0 for functions not known).
	V.RegisterNative(GoE2, TEXT("GetConditionResults"), [this, HolderConditions, WithTarget, LogUnknown, Int](FNativeCall& C)
	{
		const FFormKey Holder = ArgForm(C, 0), Action = ArgForm(C, 1), Target = ArgForm(C, 2);
		TArray<FCondition> Conditions;
		TArray<SV> Out;
		if (HolderConditions(Holder, Int(C, 3, -1), Conditions))
		{
			WithTarget(Target, [&]()
			{
				for (const FCondition& Cn : Conditions)
				{
					const TOptional<float> Value = ScriptCondition(Cn, Action, FFormKey());
					if (!Value.IsSet()) LogUnknown(Holder, Conditions, FString::Printf(TEXT("function %u isn't known here"), Cn.Function));
					Out.Add(SV::MakeFloat(Value.Get(0.f)));
				}
			});
		}
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Float");
		A->Items = MoveTemp(Out);
		C.Result = SV::MakeArray(A);
	});

	// SortRefsByCondition(holder, actionRefs, targetRefs, index, id1, id2): the action references the conditions hold
	// for (with each target in turn, or none given).
	V.RegisterNative(GoE2, TEXT("SortRefsByCondition"), [this, HolderConditions, WithTarget, Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeArray(TEXT("ObjectReference"));
		TArray<FCondition> Conditions;
		if (HolderConditions(ArgForm(C, 0), Int(C, 3, -1), Conditions) && C.Args.IsValidIndex(1) && C.Args[1].Type == EType::Array && C.Args[1].Array)
		{
			TArray<FFormKey> Targets;
			if (C.Args.IsValidIndex(2) && C.Args[2].Type == EType::Array && C.Args[2].Array)
			{
				for (const SV& T : C.Args[2].Array->Items) if (const FFormKey K = FormOf(T.Object); !K.IsNull()) Targets.Add(K);
			}
			if (Targets.IsEmpty()) Targets.Add(FFormKey());
			for (const SV& Item : C.Args[1].Array->Items)
			{
				const FFormKey Ref = FormOf(Item.Object);
				if (Ref.IsNull()) continue;
				bool bHolds = false;
				for (const FFormKey& Target : Targets)
				{
					WithTarget(Target, [&]() { bHolds = ScriptConditions(Conditions, Ref, FFormKey(), false, nullptr); });
					if (bHolds) break;
				}
				if (bHolds) Out->Items.Add(Item);
			}
		}
		C.Result = SV::MakeArray(Out);
	});
	V.RegisterNative(GoE2, TEXT("GetActorCause"), [this](FNativeCall& C)
	{
		const FFormKey* Cause = ActorCauses.Find(ArgForm(C, 0));
		C.Result = Cause ? FormValue(*Cause, TEXT("Actor")) : SV();
	});
	// ExecuteConsoleCommand(command, selected): the console's (a selected reference goes first, "id.command").
	V.RegisterNative(GoE2, TEXT("ExecuteConsoleCommand"), [this, Str](FNativeCall& C)
	{
		FString Command = Str(C, 0);
		const FFormKey On = ArgForm(C, 1);
		if (!On.IsNull()) Command = FString::Printf(TEXT("%08X.%s"), uint32(FullFormIdOf(FormValue(On, TEXT("ObjectReference")))), *Command);
		if (RunConsoleCommand && !Command.IsEmpty()) RunConsoleCommand(Command);
		C.Result = SV::MakeBool(bool(RunConsoleCommand));
	});
	V.RegisterNative(GoE2, TEXT("AddToConsoleHistory"), [Str](FNativeCall& C)
	{
		UE_LOG(LogCEWorld, Display, TEXT("Console: %s"), *Str(C, 0));
		C.Result = SV::MakeBool(true);
	});
	// GetRefsAliased(quest, alias id): who fills it (a collection's references, or the one).
	V.RegisterNative(GoE, TEXT("GetRefsAliased"), [this, Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeArray(TEXT("ObjectReference"));
		const FFormKey Quest = ArgForm(C, 0);
		const int32 Id = Int(C, 1, -1);
		if (!Quest.IsNull() && State && State->Quests)
		{
			TArray<FFormKey> Refs = State->Quests->GetCollection(Quest, Id);
			if (Refs.IsEmpty()) if (const FFormKey One = State->Quests->GetAlias(Quest, Id); !One.IsNull()) Refs.Add(One);
			for (const FFormKey& R : Refs) Out->Items.Add(FormValue(R, TEXT("ObjectReference")));
		}
		C.Result = SV::MakeArray(Out);
	});
	// The "Nth item" functions number what someone carries in the order the inventory lists it.
	auto ItemsOf = [this](const FFormKey& Who)
	{
		TArray<FFormKey> Items;
		if (!ListCharacterItems || !ListCharacterItems(Who, Items))
		{
			for (const TPair<FFormKey, int32>& I : ReferenceContents(Who)) if (I.Value > 0) Items.Add(I.Key);
		}
		return Items;
	};
	V.RegisterNative(GoE, TEXT("GetEquippedItemIndexes"), [this, ItemsOf](FNativeCall& C)
	{
		const FFormKey Who = ArgForm(C, 0);
		TSharedPtr<CEScript::FScriptArray> Out = MakeArray(TEXT("Int"));
		const TArray<FFormKey> Items = ItemsOf(Who);
		for (int32 i = 0; i < Items.Num(); ++i) if (ActorQuery && ActorQuery(Who, TEXT("Equipped"), Items[i])) Out->Items.Add(SV::MakeInt(i));
		C.Result = SV::MakeArray(Out);
	});
	V.RegisterNative(GoE, TEXT("GetNthItemFormID"), [this, ItemsOf, Int](FNativeCall& C)
	{
		const TArray<FFormKey> Items = ItemsOf(ArgForm(C, 0));
		const int32 i = Int(C, 1, -1);
		C.Result = SV::MakeInt(Items.IsValidIndex(i) ? FullFormIdOf(FormValue(Items[i], TEXT("Form"))) : 0);
	});
	// AddPerkToAll / RemovePerkFromAll(actors, perk): how many changed.
	for (const bool bAdd : { true, false })
	{
		V.RegisterNative(GoE2, bAdd ? TEXT("AddPerkToAll") : TEXT("RemovePerkFromAll"), [this, bAdd](FNativeCall& C)
		{
			const FFormKey Perk = ArgForm(C, 1);
			int32 Changed = 0;
			if (!Perk.IsNull() && C.Args.IsValidIndex(0) && C.Args[0].Type == EType::Array && C.Args[0].Array)
			{
				for (const SV& Item : C.Args[0].Array->Items)
				{
					const FFormKey Who = FormOf(Item.Object);
					if (Who.IsNull() || GetPerks(Who).Contains(Perk) == bAdd) continue;
					if (IsPlayerReference(Who) && ChangePlayerPerk) ChangePlayerPerk(Who, Perk, bAdd);
					else if (bAdd) State->Perks.FindOrAdd(Who).Add(Perk);
					else State->Perks.FindOrAdd(Who).Remove(Perk);
					++Changed;
				}
			}
			C.Result = SV::MakeInt(Changed);
		});
	}
	// GetAllFormsByType(type, last override plugin, references too): every form of a record type ("PROJ").
	V.RegisterNative(GoE2, TEXT("GetAllFormsByType"), [this, Str, Bool](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeArray(TEXT("Form"));
		const FString Type = Str(C, 0).ToUpper();
		const TSharedPtr<const FCEGameData> Data = GameData();
		const bool bReferenceType = Type == TEXT("REFR") || Type == TEXT("ACHR");
		if (Data && Type.Len() == 4 && (!bReferenceType || Bool(C, 2, false)))
		{
			const FName Plugin(*Str(C, 1));
			if (!Plugin.IsNone()) UE_LOG(LogCEWorld, Log, TEXT("Scripts: GardenOfEden2.GetAllFormsByType: the plugin filter (%s) isn't done; every %s"), *Plugin.ToString(), *Type);
			for (const FFormKey& Form : Data->GetDatabase().GetFormsOfType(uint32(Type[0]) | uint32(Type[1]) << 8 | uint32(Type[2]) << 16 | uint32(Type[3]) << 24)) Out->Items.Add(FormValue(Form, TEXT("Form")));
		}
		C.Result = SV::MakeArray(Out);
	});
	// Recipes (COBJ) that make a form (CNAM), and whether one is a scrap recipe (filed under the scrap filters).
	TSharedRef<TMap<FFormKey, TArray<FFormKey>>> RecipesByItem = MakeShared<TMap<FFormKey, TArray<FFormKey>>>();
	V.RegisterNative(GoE2, TEXT("GetRecipes"), [this, RecipesByItem](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (RecipesByItem->IsEmpty() && Data)
		{
			for (const FFormKey& Cobj : Data->GetDatabase().GetFormsOfType(Tag("COBJ")))
			{
				FRecordData R;
				if (ReadRecord(Cobj, R)) if (const FFormKey Made = R.GetFormKey(Tag("CNAM")); !Made.IsNull()) RecipesByItem->FindOrAdd(Made).Add(Cobj);
			}
		}
		TSharedPtr<CEScript::FScriptArray> Out = MakeArray(TEXT("ConstructibleObject"));
		if (const TArray<FFormKey>* Found = RecipesByItem->Find(ArgForm(C, 0))) for (const FFormKey& Cobj : *Found) Out->Items.Add(FormValue(Cobj, TEXT("ConstructibleObject")));
		C.Result = SV::MakeArray(Out);
	});
	V.RegisterNative(GoE2, TEXT("IsScrapRecipe"), [this](FNativeCall& C)
	{
		FRecordData R;
		bool bScrap = false;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Data && ReadRecord(ArgForm(C, 0), R))
		{
			const auto& Db = Data->GetDatabase();
			const FFormKey Filters[] = { Db.FindByEditorId(Tag("KYWD"), TEXT("WorkshopRecipeFilterScrap")), Db.FindByEditorId(Tag("KYWD"), TEXT("ModRecipeFilterScrap")) };
			const TConstArrayView<uint8> F = R.Get(Tag("FNAM"));
			for (int32 o = 0; o + 4 <= F.Num() && !bScrap; o += 4)
			{
				uint32 Id;
				FMemory::Memcpy(&Id, F.GetData() + o, 4);
				const FFormKey K = R.ResolveFormId(Id);
				bScrap = !K.IsNull() && (K == Filters[0] || K == Filters[1]);
			}
		}
		C.Result = SV::MakeBool(bScrap);
	});

	// ================================================================ Garden of Eden events
	// Scripts named by their handlers (global functions on that script): OnPipBoyLightChange(on),
	// OnCellAttachDetachEvent(cell, ...), OnHitEvent(ids, hit data, attack data), OnCombatStateChanged(source, target,
	// state), OnEquipUnequip(actor), OnActivateGlobal(activated, by), OnPerkPointIncrease(points); OnColorUpdateApply
	// (nothing here recolours). Those registered with an actor or reference hear only about it (RefFlags
	// "GoE <event> <script>"). The generic native events (RegisterForNativeEvent by the game's event names) and their
	// filters are kept and reported; nothing here sends them by those names.
	const FName GoEEvents(TEXT("GardenOfEdenEvents"));
	struct FGoEKind { const TCHAR* Name; const TCHAR* Event; bool bReturnsBool; };
	static const FGoEKind Kinds[] = {
		{ TEXT("OnPipboyLightChange"), TEXT("PipboyLight"), false }, { TEXT("OnCellAttachDetachEvent"), TEXT("CellAttachDetach"), false },
		{ TEXT("OnHitEvent"), TEXT("Hit"), false }, { TEXT("OnCombatStateChanged"), TEXT("CombatStateChanged"), false },
		{ TEXT("OnEquipUnequip"), TEXT("EquipUnequip"), false }, { TEXT("OnActivateGlobal"), TEXT("ActivateGlobal"), false },
		{ TEXT("OnPerkPointIncrease"), TEXT("PerkPointIncrease"), false }, { TEXT("OnColorUpdateApply"), TEXT("ColorUpdateApply"), false } };
	auto OnlyFor = [this](FName Event, const FString& Script) -> TSet<FFormKey>&
	{
		return State->RefFlags.FindOrAdd(FName(*FString::Printf(TEXT("GoE %s %s"), *Event.ToString(), *Script)));
	};
	auto Names = [](const TSet<FName>* Set)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("String");
		if (Set) for (const FName& N : *Set) A->Items.Add(SV::MakeString(N.ToString()));
		return SV::MakeArray(A);
	};
	for (const FGoEKind& Kind : Kinds)
	{
		const FName Event = Kind.Event;
		V.RegisterNative(GoEEvents, FName(FString(TEXT("RegisterFor")) + Kind.Name), [this, Str, Event, OnlyFor](FNativeCall& C)
		{
			if (!State || Str(C, 0).IsEmpty()) return;
			State->GoEEventScripts.FindOrAdd(Event).Add(FName(*Str(C, 0)));
			// (An actor or reference given: for that one, added to any before; none: for all.)
			TSet<FFormKey>& Only = OnlyFor(Event, Str(C, 0));
			if (C.Args.IsValidIndex(1) && !ArgForm(C, 1).IsNull()) Only.Add(ArgForm(C, 1)); else Only.Reset();
		});
		V.RegisterNative(GoEEvents, FName(FString(TEXT("UnregisterFor")) + Kind.Name), [this, Str, Event, OnlyFor](FNativeCall& C)
		{
			TSet<FName>* Set = State ? State->GoEEventScripts.Find(Event) : nullptr;
			if (!Set) return;
			TSet<FFormKey>& Only = OnlyFor(Event, Str(C, 0));
			// (One actor of several: just that one off.)
			if (C.Args.IsValidIndex(1) && !ArgForm(C, 1).IsNull() && Only.Num() > 1) { Only.Remove(ArgForm(C, 1)); return; }
			Only.Reset();
			Set->Remove(FName(*Str(C, 0)));
		});
		V.RegisterNative(GoEEvents, FName(FString(TEXT("IsRegisteredFor")) + Kind.Name), [this, Str, Event](FNativeCall& C)
		{
			const TSet<FName>* Set = State ? State->GoEEventScripts.Find(Event) : nullptr;
			C.Result = SV::MakeBool(Set && Set->Contains(FName(*Str(C, 0))));
		});
		V.RegisterNative(GoEEvents, FName(FString::Printf(TEXT("Get%sRegistrations"), Kind.Name)), [this, Names, Event](FNativeCall& C)
		{
			C.Result = Names(State ? State->GoEEventScripts.Find(Event) : nullptr);
		});
	}
	// Actor value changes (per reference and value): kept, reported.
	auto AvKey = [this](const FNativeCall& C) { return FName(*FString::Printf(TEXT("AV %s"), *ArgForm(C, 2).ToString())); };
	V.RegisterNative(GoEEvents, TEXT("RegisterForActorValueChangedEvent"), [this, Str, AvKey, OnlyFor](FNativeCall& C)
	{
		if (!State || Str(C, 0).IsEmpty()) { C.Result = SV::MakeBool(false); return; }
		State->GoEEventScripts.FindOrAdd(AvKey(C)).Add(FName(*Str(C, 0)));
		if (!ArgForm(C, 1).IsNull()) OnlyFor(AvKey(C), Str(C, 0)).Add(ArgForm(C, 1));
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(GoEEvents, TEXT("UnregisterForActorValueChangedEvent"), [this, Str, AvKey, OnlyFor](FNativeCall& C)
	{
		TSet<FName>* Set = State ? State->GoEEventScripts.Find(AvKey(C)) : nullptr;
		C.Result = SV::MakeBool(Set && Set->Remove(FName(*Str(C, 0))) > 0);
		if (State) OnlyFor(AvKey(C), Str(C, 0)).Reset();
	});
	V.RegisterNative(GoEEvents, TEXT("UnregisterForAllActorValueChangedEvents"), [this, Str](FNativeCall& C)
	{
		bool bAny = false;
		if (State) for (TPair<FName, TSet<FName>>& E : State->GoEEventScripts) if (E.Key.ToString().StartsWith(TEXT("AV "))) bAny |= E.Value.Remove(FName(*Str(C, 0))) > 0;
		C.Result = SV::MakeBool(bAny);
	});
	V.RegisterNative(GoEEvents, TEXT("DumpActorValueChangedEventRegistrations"), [this](FNativeCall&)
	{
		if (State) for (const TPair<FName, TSet<FName>>& E : State->GoEEventScripts) if (E.Key.ToString().StartsWith(TEXT("AV ")))
		{
			UE_LOG(LogCEWorld, Log, TEXT("GardenOfEdenEvents: %s: %d scripts"), *E.Key.ToString(), E.Value.Num());
		}
	});
	// The game's own events by name (TESObjectLoadedEvent, ...): registrations and filters kept ("Native <event>").
	auto NativeKey = [Str](const FNativeCall& C, int32 i) { return FName(*(TEXT("Native ") + Str(C, i))); };
	V.RegisterNative(GoEEvents, TEXT("RegisterForNativeEvent"), [this, Str, NativeKey](FNativeCall& C)
	{
		const bool bOk = State && !Str(C, 0).IsEmpty() && !Str(C, 1).IsEmpty();
		if (bOk) State->GoEEventScripts.FindOrAdd(NativeKey(C, 1)).Add(FName(*Str(C, 0)));
		C.Result = SV::MakeBool(bOk);
	});
	V.RegisterNative(GoEEvents, TEXT("UnregisterForNativeEvent"), [this, Str, NativeKey](FNativeCall& C)
	{
		TSet<FName>* Set = State ? State->GoEEventScripts.Find(NativeKey(C, 1)) : nullptr;
		C.Result = SV::MakeBool(Set && Set->Remove(FName(*Str(C, 0))) > 0);
	});
	auto AllNative = [this, Str](bool bAdd)
	{
		return [this, Str, bAdd](FNativeCall& C)
		{
			bool bAny = false;
			if (State && !Str(C, 0).IsEmpty())
			{
				for (TPair<FName, TSet<FName>>& E : State->GoEEventScripts)
				{
					if (!E.Key.ToString().StartsWith(TEXT("Native "))) continue;
					if (bAdd) { E.Value.Add(FName(*Str(C, 0))); bAny = true; }
					else bAny |= E.Value.Remove(FName(*Str(C, 0))) > 0;
				}
			}
			C.Result = SV::MakeBool(bAdd || bAny);
		};
	};
	V.RegisterNative(GoEEvents, TEXT("RegisterForAllNativeEvents"), AllNative(true));
	V.RegisterNative(GoEEvents, TEXT("UnregisterForAllNativeEvents"), AllNative(false));
	// Filters: (script, event, parameter index, filter) in PluginValues "GoEFilter <script> <event> <index>" (a | list).
	auto FilterKey = [Str](const FNativeCall& C) { return FString::Printf(TEXT("GoEFilter %s %s %d"), *Str(C, 0), *Str(C, 1), C.Args.IsValidIndex(2) ? C.Args[2].AsInt() : 0); };
	V.RegisterNative(GoEEvents, TEXT("AddNativeEventFilter"), [this, Str, FilterKey](FNativeCall& C)
	{
		if (!State) { C.Result = SV::MakeBool(false); return; }
		FString& List = State->PluginValues.FindOrAdd(FilterKey(C));
		TArray<FString> Parts;
		List.ParseIntoArray(Parts, TEXT("|"));
		Parts.AddUnique(Str(C, 3));
		List = FString::Join(Parts, TEXT("|"));
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(GoEEvents, TEXT("RemoveNativeEventFilter"), [this, Str, FilterKey](FNativeCall& C)
	{
		FString* List = State ? State->PluginValues.Find(FilterKey(C)) : nullptr;
		TArray<FString> Parts;
		if (List) List->ParseIntoArray(Parts, TEXT("|"));
		const bool bHad = Parts.Remove(Str(C, 3)) > 0;
		if (List) *List = FString::Join(Parts, TEXT("|"));
		C.Result = SV::MakeBool(bHad);
	});
	V.RegisterNative(GoEEvents, TEXT("RemoveAllNativeEventFilters"), [this, FilterKey](FNativeCall& C) { C.Result = SV::MakeBool(State && State->PluginValues.Remove(FilterKey(C)) > 0); });
	V.RegisterNative(GoEEvents, TEXT("EnableNativeEventLogging"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });

	// ================================================================ Actor Velocity Framework
	// Vectors in the game's axes and units; its DLL's presence is what F4SE.GetPluginVersion reports.
	const FName Avf(TEXT("ActorVelocityFramework"));
	auto Vector = [this](const FFormKey& Actor, FName What)
	{
		FVector3f V = FVector3f::ZeroVector;
		if (ActorVector) ActorVector(Actor, What, V);
		return V;
	};
	auto Floats = [](TConstArrayView<float> Values)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Float");
		for (const float F : Values) A->Items.Add(SV::MakeFloat(F));
		return SV::MakeArray(A);
	};
	for (const TPair<const TCHAR*, const TCHAR*>& Get : { TPair<const TCHAR*, const TCHAR*>(TEXT("GetActorForward"), TEXT("Forward")),
		TPair<const TCHAR*, const TCHAR*>(TEXT("GetActorUp"), TEXT("Up")), TPair<const TCHAR*, const TCHAR*>(TEXT("GetActorVelocity"), TEXT("Velocity")),
		TPair<const TCHAR*, const TCHAR*>(TEXT("GetActorAngle"), TEXT("Angle")), TPair<const TCHAR*, const TCHAR*>(TEXT("GetActorEye"), TEXT("Eye")) })
	{
		const FName What = Get.Value;
		V.RegisterNative(Avf, Get.Key, [this, Vector, Floats, What](FNativeCall& C)
		{
			const FVector3f Out = Vector(ArgForm(C, 0), What);
			C.Result = Floats({ Out.X, Out.Y, Out.Z });
		});
	}
	V.RegisterNative(Avf, TEXT("IsOnGround"), [this, Vector](FNativeCall& C) { C.Result = SV::MakeBool(Vector(ArgForm(C, 0), TEXT("OnGround")).X > 0.5f); });
	// SetVelocity(actor, x, y, z, seconds, x2, y2, z2, gravity): from the first velocity to the second over the time.
	V.RegisterNative(Avf, TEXT("SetVelocity"), [this, Float, Bool](FNativeCall& C)
	{
		const FVector3f Start(Float(C, 1, 0.f), Float(C, 2, 0.f), Float(C, 3, 0.f)), End(Float(C, 5, 0.f), Float(C, 6, 0.f), Float(C, 7, 0.f));
		if (PushActor) PushActor(ArgForm(C, 0), Start, End, Float(C, 4, 0.f), Bool(C, 8, true));
	});
	// AddVelocity(actor, x, y, z): a push on top of how it moves (a moment's, with gravity).
	V.RegisterNative(Avf, TEXT("AddVelocity"), [this, Vector, Float](FNativeCall& C)
	{
		const FFormKey Actor = ArgForm(C, 0);
		const FVector3f Now = Vector(Actor, TEXT("Velocity")) + FVector3f(Float(C, 1, 0.f), Float(C, 2, 0.f), Float(C, 3, 0.f));
		if (PushActor) PushActor(Actor, Now, Now, 0.05f, Now.Z <= 0.f);
	});
	// The form's full id as 8 hex digits (load index first; FE xxx for light plugins).
	V.RegisterNative(GoE, TEXT("GetHexFormID"), [this](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Form.IsNull() || !Data) { C.Result = SV::MakeString(FString()); return; }
		const FLoadOrder::FEntry* Entry = Data->GetLoadOrder().Find(Form.Plugin);
		uint32 Id = Form.LocalId;
		if (Entry && Entry->LightIndex != INDEX_NONE) Id = 0xFE000000u | (uint32(Entry->LightIndex) << 12) | (Form.LocalId & 0xFFF);
		else if (Entry) Id = (uint32(FMath::Max(Entry->FullIndex, 0)) << 24) | (Form.LocalId & 0xFFFFFF);
		C.Result = SV::MakeString(FString::Printf(TEXT("%08x"), Id));
	});
	// References with any (or all) of the keywords.
	V.RegisterNative(GoE2, TEXT("SortRefsByKeywords"), [this, ArrayArg, Bool](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("ObjectReference");
		const TSharedPtr<CEScript::FScriptArray> Refs = ArrayArg(C, 0), Keywords = ArrayArg(C, 1);
		const bool bAll = Bool(C, 2, false);
		if (Refs && Keywords)
		{
			for (const SV& Ref : Refs->Items)
			{
				const FFormKey R = FormOf(Ref.Object);
				int32 Has = 0;
				for (const SV& K : Keywords->Items) if (ReferenceHasKeyword(R, FormOf(K.Object))) ++Has;
				if (bAll ? Has == Keywords->Items.Num() && Has > 0 : Has > 0) Out->Items.Add(Ref);
			}
		}
		C.Result = SV::MakeArray(Out);
	});
}
