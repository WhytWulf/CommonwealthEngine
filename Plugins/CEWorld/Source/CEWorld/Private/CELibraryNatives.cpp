// SPDX-License-Identifier: MIT
// Functions of script-extender libraries mods in load orders depend on, done by the engine from their published
// declarations and documentation (the libraries' DLLs are never used):
// - Papyrus Common Library (System:*): maths, bit flags, strings, arrays, translations.
// - F4SE's own extras (GetInventoryItems, VarToVarArray) and Baka Framework's StringUtil.
// - Garden of Eden Papyrus Script Extender, Lighthouse Papyrus Extender, LL_FourPlay: the functions mods call without checking the
//   library is there (ini files, simple questions). Their version functions say "not installed" (0 / None) until the
//   engine does enough of each library for mods that need it, so mods take the fallbacks they have for that case.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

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

	/** Where scripts' own ini files go (WriteIni): Saved/F4SE, never the game's folders. */
	FString SavedIniPath(const FString& Name)
	{
		return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("F4SE"), FPaths::GetBaseFilename(Name) + TEXT(".ini"));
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
	// Format("{0} of {1}", [a, b]): numbered placeholders.
	V.RegisterNative(Strings, TEXT("Format"), [Str, ArrayArg](FNativeCall& C)
	{
		FString Text = Str(C, 0);
		if (const TSharedPtr<CEScript::FScriptArray> Args = ArrayArg(C, 1))
		{
			for (int32 i = Args->Items.Num() - 1; i >= 0; --i) Text.ReplaceInline(*FString::Printf(TEXT("{%d}"), i), *Args->Items[i].AsString());
		}
		C.Result = SV::MakeString(Text);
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
	// Logging.
	V.RegisterNative(Console, TEXT("WriteLine"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Log, TEXT("Papyrus console: %s"), *Str(C, 0)); });
	V.RegisterNative(Internal, TEXT("LogError"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Warning, TEXT("Papyrus (PCL): %s"), *Str(C, 0)); });
	// This engine stands in for the current game release.
	V.RegisterNative(PclGame, TEXT("IsOldGen"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(PclGame, TEXT("IsNextGen"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	// Translations: every PCL/Translations/*.json is a flat {"$Key": "text"} map; the player's language first, then _Default.
	V.RegisterNative(Translations, TEXT("GetValue"), [this, Str](FNativeCall& C)
	{
		if (!bTranslationsLoaded)
		{
			bTranslationsLoaded = true;
			const TSharedPtr<const FCEGameData> Data = GameData();
			if (Data)
			{
				TArray<FString> Paths = Data->GetVfs().FindPaths(TEXT("pcl/translations/"), TEXT(".json"));
				// _default first, so the language files (later) win.
				Paths.StableSort([](const FString& A, const FString& B) { return A.EndsWith(TEXT("_default.json")) && !B.EndsWith(TEXT("_default.json")); });
				const FString Language = FString(TEXT("_en.json"));
				for (const FString& Path : Paths)
				{
					if (!Path.EndsWith(TEXT("_default.json")) && !Path.EndsWith(Language) && !Path.EndsWith(TEXT("_english.json"))) continue;
					TArray64<uint8> Bytes;
					FString Error, Text;
					if (!Data->GetVfs().ReadFile(Path, Bytes, Error)) continue;
					FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
					TSharedPtr<FJsonObject> Json;
					if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Json) || !Json) continue;
					for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Json->Values)
					{
						FString Value;
						if (Pair.Value && Pair.Value->TryGetString(Value)) PclTranslations.Add(Pair.Key.ToLower(), Value);
					}
				}
			}
		}
		const FString* Found = PclTranslations.Find(Str(C, 0).ToLower());
		C.Result = SV::MakeString(Found ? *Found : Str(C, 1));
	});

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
	// LL_FourPlay: not installed (as Garden of Eden and Lighthouse below).
	V.RegisterNative(TEXT("LL_FourPlay"), TEXT("GetLLFPPluginVersion"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });

	// ================================================================ Garden of Eden / Lighthouse
	const FName GoE(TEXT("GardenOfEden")), GoE2(TEXT("GardenOfEden2")), Lighthouse(TEXT("Lighthouse"));
	// Not installed (see the top of the file).
	V.RegisterNative(GoE, TEXT("GetVersionRelease"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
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
	V.RegisterNative(GoE2, TEXT("WriteIni"), [Str](FNativeCall& C)
	{
		// Keeps the file's other lines; replaces or adds the key in its section.
		const FString Path = SavedIniPath(Str(C, 0)), Section = Str(C, 1), Key = Str(C, 2), Value = Str(C, 3);
		FString Text;
		FFileHelper::LoadFileToString(Text, *Path);
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, false);
		int32 SectionAt = INDEX_NONE, InsertAt = INDEX_NONE;
		bool bDone = false;
		for (int32 i = 0; i < Lines.Num() && !bDone; ++i)
		{
			const FString Line = Lines[i].TrimStartAndEnd();
			if (Line.StartsWith(TEXT("[")))
			{
				if (SectionAt != INDEX_NONE) { InsertAt = i; break; }
				if (Line.Mid(1, Line.Len() - 2).TrimStartAndEnd().Equals(Section, ESearchCase::IgnoreCase)) SectionAt = i;
				continue;
			}
			FString K, Rest;
			if (SectionAt != INDEX_NONE && Line.Split(TEXT("="), &K, &Rest) && K.TrimStartAndEnd().Equals(Key, ESearchCase::IgnoreCase))
			{
				Lines[i] = Key + TEXT("=") + Value;
				bDone = true;
			}
		}
		if (!bDone)
		{
			if (SectionAt == INDEX_NONE) { Lines.Add(TEXT("[") + Section + TEXT("]")); Lines.Add(Key + TEXT("=") + Value); }
			else Lines.Insert(Key + TEXT("=") + Value, InsertAt == INDEX_NONE ? Lines.Num() : InsertAt);
		}
		C.Result = SV::MakeBool(FFileHelper::SaveStringToFile(FString::Join(Lines, TEXT("\n")) + TEXT("\n"), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));
	});
	V.RegisterNative(GoE, TEXT("GetPlayerSprinting"), [this](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(PlayerReference(), TEXT("Sprinting"), FFormKey())); });
	V.RegisterNative(GoE, TEXT("IsJumping"), [this](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(ArgForm(C, 0), TEXT("Jumping"), FFormKey())); });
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
