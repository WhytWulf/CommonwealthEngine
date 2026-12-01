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
	// F4SE UI.Set(menu, path, value) / UI.Get(menu, path): the parts of the HUD movie mods show, hide or fade.
	V.RegisterNative(TEXT("UI"), TEXT("Set"), [this, Str](FNativeCall& C)
	{
		if (SetMenuVar && FindCustomMenu(Str(C, 0)))
		{
			C.Result = SV::MakeBool(SetMenuVar(Str(C, 0), Str(C, 1), C.Args.IsValidIndex(2) ? C.Args[2] : SV()));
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
	V.RegisterNative(TEXT("UI"), TEXT("Get"), [this, Str](FNativeCall& C)
	{
		if (GetMenuVar && FindCustomMenu(Str(C, 0)))
		{
			if (const TOptional<SV> R = GetMenuVar(Str(C, 0), Str(C, 1))) C.Result = *R;
			return;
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
		if (!Ref.IsNull()) State->FormNames.Add(Ref, Str(C, 1));
		C.Result = SV::MakeBool(!Ref.IsNull());
	});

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
	// Keeps the file's other lines; replaces or adds the key in its section.
	V.RegisterNative(GoE2, TEXT("WriteIni"), [Str](FNativeCall& C)
	{
		C.Result = SV::MakeBool(WriteIniValues(SavedIniPath(Str(C, 0)), Str(C, 1), { Str(C, 2) }, { Str(C, 3) }));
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
