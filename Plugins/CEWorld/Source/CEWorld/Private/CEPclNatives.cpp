// SPDX-License-Identifier: MIT
// Papyrus Common Library (System:*) beyond the basics in CELibraryNatives.cpp, from its published declarations and
// Nexus description (the DLL is never used): console commands, the process-level actor list, the crosshair, files
// and ini files under the game folder (writes kept in this setup's Saved folder), MemVar (values kept for the session), and its two runners:
// - PCL/Functions/**/*.ini: [section] sEventName/sScriptName/sFunctionName -> a global function with no arguments, run on
//   OnGameStart (the first game this session, new or loaded), OnGameLoad (every save loaded), OnPostGameStart (every
//   game after the first). Files and sections alphabetical.
// - PCL/Commands/**/*.txt: console commands, one per line, run once per session (the library runs them at the main
//   menu; here once the first game is up, as the engine's console needs a world).
// Both only when its DLL is in the load order (FCEGameData::HasF4sePlugin), as the game would only do them then.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "CEData/RenderRecords.h"
#include "CEScript/ScriptVM.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	/** A MemVar value kept without the VM (values outlive a load, as the library's do): forms by key, arrays of those. */
	struct FMemValue
	{
		EType Type = EType::None;
		int32 Int = 0;
		float Float = 0.f;
		bool Bool = false;
		FString String;
		FFormKey Form;
		FName ElementType;
		TArray<FMemValue> Items;
	};
	/** Namespace -> key -> value, both without case, in the order they were set. */
	TMap<FString, TMap<FString, FMemValue>>& MemVars()
	{
		static TMap<FString, TMap<FString, FMemValue>> Vars;
		return Vars;
	}
	FMemValue KeepValue(const SV& In, TFunctionRef<FFormKey(const TSharedPtr<FScriptInstance>&)> FormOfObject)
	{
		FMemValue M;
		M.Type = In.Type;
		M.Int = In.Int; M.Float = In.Float; M.Bool = In.Bool; M.String = In.String;
		if (In.Type == EType::Object) { M.Form = FormOfObject(In.Object); if (M.Form.IsNull()) M.Type = EType::None; }
		else if (In.Type == EType::Array && In.Array)
		{
			M.ElementType = In.Array->ElementType;
			for (const SV& E : In.Array->Items) M.Items.Add(KeepValue(E, FormOfObject));
		}
		else if (In.Type != EType::Int && In.Type != EType::Float && In.Type != EType::Bool && In.Type != EType::String) M.Type = EType::None;
		return M;
	}
	SV GiveValue(const FMemValue& M, TFunctionRef<SV(const FFormKey&)> FormObject)
	{
		switch (M.Type)
		{
		case EType::Int: return SV::MakeInt(M.Int);
		case EType::Float: return SV::MakeFloat(M.Float);
		case EType::Bool: return SV::MakeBool(M.Bool);
		case EType::String: return SV::MakeString(M.String);
		case EType::Object: return FormObject(M.Form);
		case EType::Array:
		{
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = M.ElementType;
			for (const FMemValue& E : M.Items) A->Items.Add(GiveValue(E, FormObject));
			return SV::MakeArray(A);
		}
		default: return SV();
		}
	}
	/** Whether a game has begun in this session (PCL's OnGameStart runs once). */
	bool GPclGameBegun = false;
	/** Whether the game running is a later one this session. */
	bool GPclLaterGame = false;
	/** Where scripts' writes to Data go (CEPclGameNatives.cpp writes them). */
	FString WrittenDataPath(const FString& Rel) { return FPaths::Combine(FCEGameData::SavedDir(), TEXT("GameFiles"), TEXT("Data"), Rel); }

	/** "Data\Config\X.ini" (game-folder relative, how the library takes paths) -> the load order's "config/x.ini". */
	bool PclDataPath(FString Path, FString& Out)
	{
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		while (Path.StartsWith(TEXT("./"))) Path.RightChopInline(2);
		if (!Path.StartsWith(TEXT("data/"), ESearchCase::IgnoreCase) || Path.Contains(TEXT(".."))) return false;
		Out = Path.RightChop(5).ToLower();
		return !Out.IsEmpty();
	}

	/** An ini's sections in order: name -> (key, value) lines; ';' and '#' start comments. */
	struct FIniSection { FString Name; TArray<TPair<FString, FString>> Pairs; };
	TArray<FIniSection> ParseIni(const FString& Text)
	{
		TArray<FIniSection> Out;
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, false);
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.IsEmpty() || Line[0] == ';' || Line[0] == '#') continue;
			if (Line[0] == '[')
			{
				const int32 End = Line.Find(TEXT("]"));
				Out.Add({ Line.Mid(1, End == INDEX_NONE ? Line.Len() - 1 : End - 1).TrimStartAndEnd(), {} });
				continue;
			}
			FString Key, Value;
			if (Out.IsEmpty() || !Line.Split(TEXT("="), &Key, &Value)) continue;
			int32 Comment;
			if (Value.FindChar(';', Comment)) Value.LeftInline(Comment);
			Out.Last().Pairs.Emplace(Key.TrimStartAndEnd(), Value.TrimStartAndEnd());
		}
		return Out;
	}
	const FIniSection* FindSection(const TArray<FIniSection>& Ini, const FString& Name)
	{
		return Ini.FindByPredicate([&Name](const FIniSection& S) { return S.Name.Equals(Name, ESearchCase::IgnoreCase); });
	}
	const FString* FindKey(const FIniSection* Section, const FString& Key)
	{
		if (!Section) return nullptr;
		const TPair<FString, FString>* P = Section->Pairs.FindByPredicate([&Key](const TPair<FString, FString>& E) { return E.Key.Equals(Key, ESearchCase::IgnoreCase); });
		return P ? &P->Value : nullptr;
	}

	/** Console lines: ';' separates commands (outside quotes), as the game's console takes them. */
	TArray<FString> SplitCommands(const FString& Line)
	{
		TArray<FString> Out;
		FString Cur;
		bool bQuoted = false;
		for (const TCHAR Ch : Line)
		{
			if (Ch == '"') bQuoted = !bQuoted;
			if (Ch == ';' && !bQuoted) { if (!Cur.TrimStartAndEnd().IsEmpty()) Out.Add(Cur.TrimStartAndEnd()); Cur.Reset(); continue; }
			Cur.AppendChar(Ch);
		}
		if (!Cur.TrimStartAndEnd().IsEmpty()) Out.Add(Cur.TrimStartAndEnd());
		return Out;
	}
}

bool CEScriptDetail::PclLaterGame() { return GPclLaterGame; }

void UCEScriptSubsystem::RegisterPclNatives()
{
	FScriptVM& V = *VM;
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto StringArray = [](const TArray<FString>& Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("String");
		for (const FString& I : Items) A->Items.Add(SV::MakeString(I));
		return SV::MakeArray(A);
	};
	const FName Console(TEXT("System:Console")), PclGame(TEXT("System:Game")), File(TEXT("System:IO:File")), Ini(TEXT("System:IO:INI")),
		MemVar(TEXT("System:MemVar"));

	// ---------------------------------------------------------------- Console
	// ExecuteCommand(command, target, silent): the console's, ';' separating commands; a target goes first ("id.command").
	V.RegisterNative(Console, TEXT("ExecuteCommand"), [this, Str](FNativeCall& C)
	{
		const FFormKey On = ArgForm(C, 1);
		const FString Prefix = On.IsNull() ? FString() : FString::Printf(TEXT("%08X."), uint32(FullFormIdOf(FormValue(On, TEXT("ObjectReference")))));
		for (const FString& Command : SplitCommands(Str(C, 0)))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("PCL console: %s%s"), *Prefix, *Command);
			if (RunConsoleCommand) RunConsoleCommand(Prefix + Command);
		}
		C.Result = SV::MakeBool(bool(RunConsoleCommand));
	});
	V.RegisterNative(Console, TEXT("Write"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Log, TEXT("Papyrus console: %s"), *Str(C, 0)); });
	V.RegisterNative(Console, TEXT("GetSelectedRef"), [this](FNativeCall& C)
	{
		// One a script selected (SetSelectedRef), else what the crosshair is on.
		const TMap<FFormKey, FFormKey>* Chosen = State ? State->RefForms.Find(TEXT("ConsoleSelected")) : nullptr;
		const FFormKey Ref = Chosen && Chosen->Contains(FFormKey()) ? (*Chosen)[FFormKey()] : CrosshairReference ? CrosshairReference() : FFormKey();
		C.Result = Ref.IsNull() ? SV() : FormValue(Ref, TEXT("ObjectReference"));
	});

	// ---------------------------------------------------------------- Game
	V.RegisterNative(PclGame, TEXT("GetCurrentCrosshairRef"), [this](FNativeCall& C)
	{
		const FFormKey Ref = CrosshairReference ? CrosshairReference() : FFormKey();
		C.Result = Ref.IsNull() ? SV() : FormValue(Ref, TEXT("ObjectReference"));
	});
	// GetActorsByProcessLevel(level, included, excluded): level 0 (high) = the living characters loaded around the player
	// (the game keeps the player out of its process lists); the lower levels hold no one here. A filter entry is a
	// reference, an actor base, a keyword or a faction; included needs any one to match, excluded drops on any.
	V.RegisterNative(PclGame, TEXT("GetActorsByProcessLevel"), [this, Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("Actor");
		C.Result = SV::MakeArray(Out);
		if (Int(C, 0, 0) != 0 || !FindActorsNear) return;
		FPlacement Me;
		if (!LocateReference(ActingPlayer(), Me)) return;
		auto Forms = [this](const FNativeCall& Call, int32 i)
		{
			TArray<FFormKey> Keys;
			if (Call.Args.IsValidIndex(i) && Call.Args[i].Type == EType::Array)
			{
				for (const SV& E : Call.Args[i].Array->Items) if (E.Type == EType::Object) if (const FFormKey K = FormOf(E.Object); !K.IsNull()) Keys.Add(K);
			}
			return Keys;
		};
		const TArray<FFormKey> Included = Forms(C, 1), Excluded = Forms(C, 2);
		auto Matches = [this](const FFormKey& Actor, const FFormKey& F)
		{
			if (F == Actor || F == ReferenceBase(Actor)) return true;
			const uint32 Type = FormType(F);
			if (Type == Tag("KYWD")) return HasKeyword(Actor, F);
			if (Type == Tag("FACT")) return GetFactionRank(Actor, F) >= 0;
			return false;
		};
		for (const FFormKey& Actor : FindActorsNear(Me.Position, 1.0e9f, false))
		{
			if (IsPlayerReference(Actor)) continue;
			if (Included.Num() && !Included.ContainsByPredicate([&](const FFormKey& F) { return Matches(Actor, F); })) continue;
			if (Excluded.ContainsByPredicate([&](const FFormKey& F) { return Matches(Actor, F); })) continue;
			Out->Items.Add(FormValue(Actor, TEXT("Actor")));
		}
	});

	// ---------------------------------------------------------------- IO: files under the game folder
	// Only Data\... paths exist here: what scripts wrote (Saved/.../GameFiles/Data), then the load order's files. File's
	// writes are in CEPclGameNatives.cpp; the game's own folders are never written.
	auto ReadData = [this](const FString& Path, FString& Out)
	{
		FString Rel;
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error;
		if (!PclDataPath(Path, Rel)) return false;
		if (FFileHelper::LoadFileToString(Out, *WrittenDataPath(Rel))) return true;
		if (!Data || !Data->GetVfs().ReadFile(Rel, Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	V.RegisterNative(File, TEXT("Exists"), [ReadData, Str](FNativeCall& C) { FString T; C.Result = SV::MakeBool(ReadData(Str(C, 0), T)); });
	V.RegisterNative(File, TEXT("ReadAllText"), [ReadData, Str](FNativeCall& C) { FString T; ReadData(Str(C, 0), T); C.Result = SV::MakeString(T); });
	V.RegisterNative(File, TEXT("ReadAllLines"), [ReadData, Str, StringArray](FNativeCall& C)
	{
		FString T;
		if (!ReadData(Str(C, 0), T)) return;
		TArray<FString> Lines;
		T.ParseIntoArrayLines(Lines, false);
		C.Result = StringArray(Lines);
	});
	auto ReadIni = [ReadData](const FString& Path, TArray<FIniSection>& Out) { FString T; if (!ReadData(Path, T)) return false; Out = ParseIni(T); return true; };
	auto IniValue = [ReadIni, Str](const FNativeCall& C) -> TOptional<FString>
	{
		TArray<FIniSection> I;
		if (!ReadIni(Str(C, 0), I)) return {};
		const FString* Found = FindKey(FindSection(I, Str(C, 1)), Str(C, 2));
		return Found ? TOptional<FString>(*Found) : TOptional<FString>();
	};
	V.RegisterNative(Ini, TEXT("GetString"), [IniValue, Str](FNativeCall& C) { const TOptional<FString> Vl = IniValue(C); C.Result = SV::MakeString(Vl ? *Vl : Str(C, 3)); });
	V.RegisterNative(Ini, TEXT("GetInt"), [IniValue, Int](FNativeCall& C) { const TOptional<FString> Vl = IniValue(C); C.Result = SV::MakeInt(Vl ? FCString::Atoi(**Vl) : Int(C, 3, 0)); });
	V.RegisterNative(Ini, TEXT("GetUInt"), [IniValue, Int](FNativeCall& C) { const TOptional<FString> Vl = IniValue(C); C.Result = SV::MakeInt(Vl ? int32(FCString::Strtoui64(**Vl, nullptr, 10)) : Int(C, 3, 0)); });
	V.RegisterNative(Ini, TEXT("GetFloat"), [IniValue, Float](FNativeCall& C) { const TOptional<FString> Vl = IniValue(C); C.Result = SV::MakeFloat(Vl ? FCString::Atof(**Vl) : Float(C, 3, 0.f)); });
	V.RegisterNative(Ini, TEXT("GetBool"), [IniValue, Bool](FNativeCall& C)
	{
		const TOptional<FString> Vl = IniValue(C);
		C.Result = SV::MakeBool(Vl ? (Vl->Equals(TEXT("true"), ESearchCase::IgnoreCase) || Vl->Equals(TEXT("yes"), ESearchCase::IgnoreCase) || FCString::Atoi(**Vl) != 0) : Bool(C, 3, false));
	});
	V.RegisterNative(Ini, TEXT("ContainsSection"), [ReadIni, Str](FNativeCall& C) { TArray<FIniSection> I; C.Result = SV::MakeBool(ReadIni(Str(C, 0), I) && FindSection(I, Str(C, 1))); });
	V.RegisterNative(Ini, TEXT("ContainsKey"), [IniValue](FNativeCall& C) { C.Result = SV::MakeBool(IniValue(C).IsSet()); });
	V.RegisterNative(Ini, TEXT("GetSections"), [ReadIni, Str, StringArray](FNativeCall& C)
	{
		TArray<FIniSection> I;
		if (!ReadIni(Str(C, 0), I)) return;
		TArray<FString> Names;
		for (const FIniSection& S : I) Names.Add(S.Name);
		C.Result = StringArray(Names);
	});
	auto SectionParts = [ReadIni, Str, StringArray](FNativeCall& C, bool bKeys)
	{
		TArray<FIniSection> I;
		const FIniSection* S = ReadIni(Str(C, 0), I) ? FindSection(I, Str(C, 1)) : nullptr;
		if (!S) return;
		TArray<FString> Parts;
		for (const TPair<FString, FString>& P : S->Pairs) Parts.Add(bKeys ? P.Key : P.Value);
		C.Result = StringArray(Parts);
	};
	V.RegisterNative(Ini, TEXT("GetKeys"), [SectionParts](FNativeCall& C) { SectionParts(C, true); });
	V.RegisterNative(Ini, TEXT("GetValues"), [SectionParts](FNativeCall& C) { SectionParts(C, false); });
	// GetPairs(path, section): System:Pairs#StringPair {Name, Value} per line; None without the file or section.
	V.RegisterNative(Ini, TEXT("GetPairs"), [this, ReadIni, Str](FNativeCall& C)
	{
		TArray<FIniSection> I;
		const FIniSection* S = ReadIni(Str(C, 0), I) ? FindSection(I, Str(C, 1)) : nullptr;
		if (!S) return;
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("System:Pairs#StringPair");
		for (const TPair<FString, FString>& P : S->Pairs)
		{
			SV Pair = VM->NewStruct(TEXT("System:Pairs#StringPair"));
			if (SV* M = FScriptVM::StructMember(Pair, TEXT("Name"))) *M = SV::MakeString(P.Key);
			if (SV* M = FScriptVM::StructMember(Pair, TEXT("Value"))) *M = SV::MakeString(P.Value);
			Out->Items.Add(MoveTemp(Pair));
		}
		C.Result = SV::MakeArray(Out);
	});
	// Writes: the file as read (scripts' copy or the load order's), changed, kept in scripts' copy (Saved/.../GameFiles).
	auto ChangeIni = [ReadData, Str](const FNativeCall& C, TFunctionRef<void(TArray<FIniSection>&)> Change)
	{
		FString Rel, Text;
		if (!PclDataPath(Str(C, 0), Rel)) return false;
		TArray<FIniSection> I;
		if (ReadData(Str(C, 0), Text)) I = ParseIni(Text);
		Change(I);
		FString Out;
		for (const FIniSection& S : I)
		{
			Out += FString::Printf(TEXT("[%s]\n"), *S.Name);
			for (const TPair<FString, FString>& P : S.Pairs) Out += FString::Printf(TEXT("%s=%s\n"), *P.Key, *P.Value);
			Out += TEXT("\n");
		}
		const FString Path = WrittenDataPath(Rel);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
		return FFileHelper::SaveStringToFile(Out, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	};
	auto SetIniValue = [](TArray<FIniSection>& I, const FString& Section, const FString& Key, const FString& Value)
	{
		FIniSection* S = I.FindByPredicate([&](const FIniSection& X) { return X.Name.Equals(Section, ESearchCase::IgnoreCase); });
		if (!S) S = &I.Add_GetRef({ Section, {} });
		TPair<FString, FString>* P = S->Pairs.FindByPredicate([&](const TPair<FString, FString>& E) { return E.Key.Equals(Key, ESearchCase::IgnoreCase); });
		if (P) P->Value = Value; else S->Pairs.Emplace(Key, Value);
	};
	struct FIniWrite { const TCHAR* Name; TCHAR Kind; };
	for (const FIniWrite W : { FIniWrite{ TEXT("SetString"), 'S' }, FIniWrite{ TEXT("SetInt"), 'I' }, FIniWrite{ TEXT("SetUInt"), 'U' }, FIniWrite{ TEXT("SetFloat"), 'F' }, FIniWrite{ TEXT("SetBool"), 'B' } })
	{
		const TCHAR Kind = W.Kind;
		V.RegisterNative(Ini, W.Name, [ChangeIni, SetIniValue, Str, Kind](FNativeCall& C)
		{
			const SV Value = C.Args.IsValidIndex(3) ? C.Args[3] : SV();
			const FString Text = Kind == 'S' ? Value.AsString() : Kind == 'F' ? FString::SanitizeFloat(Value.AsFloat()) : Kind == 'B' ? FString(Value.AsBool() ? TEXT("1") : TEXT("0"))
				: Kind == 'U' ? FString::Printf(TEXT("%u"), uint32(Value.AsInt())) : FString::FromInt(Value.AsInt());
			C.Result = SV::MakeBool(ChangeIni(C, [&](TArray<FIniSection>& I) { SetIniValue(I, Str(C, 1), Str(C, 2), Text); }));
		});
	}
	// SetPairs(path, section, StringPair[]) / SetEntries(path, Entry[]): those values set.
	V.RegisterNative(Ini, TEXT("SetPairs"), [ChangeIni, SetIniValue, Str](FNativeCall& C)
	{
		C.Result = SV::MakeBool(ChangeIni(C, [&](TArray<FIniSection>& I)
		{
			if (C.Args.IsValidIndex(2) && C.Args[2].Type == EType::Array && C.Args[2].Array)
			{
				for (const SV& P : C.Args[2].Array->Items)
				{
					const SV* N = FScriptVM::StructMember(P, TEXT("Name"));
					const SV* Vl = FScriptVM::StructMember(P, TEXT("value"));
					if (N) SetIniValue(I, Str(C, 1), N->AsString(), Vl ? Vl->AsString() : FString());
				}
			}
		}));
	});
	V.RegisterNative(Ini, TEXT("SetEntries"), [ChangeIni, SetIniValue](FNativeCall& C)
	{
		C.Result = SV::MakeBool(ChangeIni(C, [&](TArray<FIniSection>& I)
		{
			if (!C.Args.IsValidIndex(1) || C.Args[1].Type != EType::Array || !C.Args[1].Array) return;
			for (const SV& E : C.Args[1].Array->Items)
			{
				const SV* Section = FScriptVM::StructMember(E, TEXT("Section"));
				const SV* Pairs = FScriptVM::StructMember(E, TEXT("Pairs"));
				if (!Section || !Pairs || Pairs->Type != EType::Array || !Pairs->Array) continue;
				for (const SV& P : Pairs->Array->Items)
				{
					const SV* N = FScriptVM::StructMember(P, TEXT("Name"));
					const SV* Vl = FScriptVM::StructMember(P, TEXT("value"));
					if (N) SetIniValue(I, Section->AsString(), N->AsString(), Vl ? Vl->AsString() : FString());
				}
			}
		}));
	});
	V.RegisterNative(Ini, TEXT("RemoveKey"), [ChangeIni, Str](FNativeCall& C)
	{
		bool bRemoved = false;
		const bool bWritten = ChangeIni(C, [&](TArray<FIniSection>& I)
		{
			for (FIniSection& S : I) if (S.Name.Equals(Str(C, 1), ESearchCase::IgnoreCase)) bRemoved |= S.Pairs.RemoveAll([&](const TPair<FString, FString>& P) { return P.Key.Equals(Str(C, 2), ESearchCase::IgnoreCase); }) > 0;
		});
		C.Result = SV::MakeBool(bWritten && bRemoved);
	});
	V.RegisterNative(Ini, TEXT("RemoveSection"), [ChangeIni, Str](FNativeCall& C)
	{
		bool bRemoved = false;
		const bool bWritten = ChangeIni(C, [&](TArray<FIniSection>& I) { bRemoved = I.RemoveAll([&](const FIniSection& S) { return S.Name.Equals(Str(C, 1), ESearchCase::IgnoreCase); }) > 0; });
		C.Result = SV::MakeBool(bWritten && bRemoved);
	});

	// ---------------------------------------------------------------- MemVar: values by namespace and key for the session
	auto Keep = [this](const SV& In) { return KeepValue(In, [this](const TSharedPtr<FScriptInstance>& O) { return FormOf(O); }); };
	auto Give = [this](const FMemValue& M) { return GiveValue(M, [this](const FFormKey& F) { return FormValue(F, TEXT("Form")); }); };
	auto Ns = [Str](const FNativeCall& C) { return Str(C, 0).ToLower(); };
	auto Find = [Ns, Str](const FNativeCall& C) -> FMemValue* { TMap<FString, FMemValue>* N = MemVars().Find(Ns(C)); return N ? N->Find(Str(C, 1).ToLower()) : nullptr; };
	V.RegisterNative(MemVar, TEXT("SetValue"), [Keep, Ns, Str](FNativeCall& C)
	{
		if (Str(C, 1).IsEmpty()) { C.Result = SV::MakeBool(false); return; }
		MemVars().FindOrAdd(Ns(C)).Add(Str(C, 1).ToLower(), Keep(C.Args.IsValidIndex(2) ? C.Args[2] : SV()));
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(MemVar, TEXT("SetArray"), [Keep, Ns, Str](FNativeCall& C)
	{
		if (Str(C, 1).IsEmpty()) { C.Result = SV::MakeBool(false); return; }
		MemVars().FindOrAdd(Ns(C)).Add(Str(C, 1).ToLower(), Keep(C.Args.IsValidIndex(2) ? C.Args[2] : SV()));
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(MemVar, TEXT("GetValue"), [Give, Find](FNativeCall& C) { if (const FMemValue* M = Find(C)) C.Result = Give(*M); });
	V.RegisterNative(MemVar, TEXT("GetArray"), [Give, Find](FNativeCall& C) { if (const FMemValue* M = Find(C); M && M->Type == EType::Array) C.Result = Give(*M); });
	V.RegisterNative(MemVar, TEXT("GetValueOrDefault"), [Give, Find](FNativeCall& C)
	{
		const FMemValue* M = Find(C);
		C.Result = M ? Give(*M) : C.Args.IsValidIndex(2) ? C.Args[2] : SV();
	});
	V.RegisterNative(MemVar, TEXT("ContainsKey"), [Find](FNativeCall& C) { C.Result = SV::MakeBool(Find(C) != nullptr); });
	V.RegisterNative(MemVar, TEXT("ContainsNamespace"), [Ns](FNativeCall& C) { C.Result = SV::MakeBool(MemVars().Contains(Ns(C))); });
	V.RegisterNative(MemVar, TEXT("Remove"), [Ns, Str](FNativeCall& C)
	{
		TMap<FString, FMemValue>* N = MemVars().Find(Ns(C));
		C.Result = SV::MakeBool(N && N->Remove(Str(C, 1).ToLower()) > 0);
	});
	V.RegisterNative(MemVar, TEXT("Clear"), [Ns](FNativeCall& C) { C.Result = SV::MakeBool(MemVars().Remove(Ns(C)) > 0); });
	V.RegisterNative(MemVar, TEXT("GetNamespaces"), [StringArray](FNativeCall& C) { TArray<FString> K; MemVars().GetKeys(K); C.Result = StringArray(K); });
	V.RegisterNative(MemVar, TEXT("GetKeys"), [Ns, StringArray](FNativeCall& C)
	{
		TArray<FString> K;
		if (const TMap<FString, FMemValue>* N = MemVars().Find(Ns(C))) N->GetKeys(K);
		C.Result = StringArray(K);
	});
	V.RegisterNative(MemVar, TEXT("GetValues"), [Give, Ns](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Var");
		if (const TMap<FString, FMemValue>* N = MemVars().Find(Ns(C))) for (const TPair<FString, FMemValue>& P : *N) A->Items.Add(Give(P.Value));
		C.Result = SV::MakeArray(A);
	});
	// Pairs: System:Pairs#Pair {Name, Value (Var)}.
	V.RegisterNative(MemVar, TEXT("SetPairs"), [Keep, Ns](FNativeCall& C)
	{
		if (!C.Args.IsValidIndex(1) || C.Args[1].Type != EType::Array) { C.Result = SV::MakeBool(false); return; }
		TMap<FString, FMemValue>& N = MemVars().FindOrAdd(Ns(C));
		for (SV& Pair : C.Args[1].Array->Items)
		{
			const SV* Name = FScriptVM::StructMember(Pair, TEXT("Name"));
			const SV* Value = FScriptVM::StructMember(Pair, TEXT("Value"));
			if (Name && !Name->AsString().IsEmpty()) N.Add(Name->AsString().ToLower(), Keep(Value ? *Value : SV()));
		}
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(MemVar, TEXT("GetPairs"), [this, Give, Ns](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("System:Pairs#Pair");
		if (const TMap<FString, FMemValue>* N = MemVars().Find(Ns(C)))
		{
			for (const TPair<FString, FMemValue>& P : *N)
			{
				SV Pair = VM->NewStruct(TEXT("System:Pairs#Pair"));
				if (SV* M = FScriptVM::StructMember(Pair, TEXT("Name"))) *M = SV::MakeString(P.Key);
				if (SV* M = FScriptVM::StructMember(Pair, TEXT("Value"))) *M = Give(P.Value);
				A->Items.Add(MoveTemp(Pair));
			}
		}
		C.Result = SV::MakeArray(A);
	});
}

void UCEScriptSubsystem::RunPclStartup()
{
	bPclStartupPending = false;
	RunScriptRunnerStartup(bPclFromSave);
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !Data->HasF4sePlugin(TEXT("PapyrusCommonLibrary.dll"))) return;
	const bool bFirst = !GPclGameBegun;
	GPclGameBegun = true;
	GPclLaterGame = !bFirst;
	const FDataVfs& Vfs = Data->GetVfs();
	auto ReadText = [&Vfs](const FString& Path, FString& Out)
	{
		TArray64<uint8> Bytes;
		FString Error;
		if (!Vfs.ReadFile(Path, Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	if (bFirst && RunConsoleCommand)
	{
		TArray<FString> Files = Vfs.FindPaths(TEXT("pcl/commands/"), TEXT(".txt"));
		Files.Sort();
		for (const FString& Path : Files)
		{
			FString Text;
			if (!ReadText(Path, Text)) continue;
			TArray<FString> Lines;
			Text.ParseIntoArrayLines(Lines);
			for (FString Line : Lines)
			{
				Line.TrimStartAndEndInline();
				if (Line.IsEmpty() || Line.StartsWith(TEXT(";")) || Line.StartsWith(TEXT("#"))) continue;
				UE_LOG(LogCEWorld, Log, TEXT("PCL command (%s): %s"), *Path, *Line);
				RunConsoleCommand(Line);
			}
		}
	}
	// Which events this game gets, in this order.
	TArray<FString> Events;
	if (bFirst) Events.Add(TEXT("OnGameStart"));
	if (bPclFromSave) Events.Add(TEXT("OnGameLoad"));
	if (!bFirst) Events.Add(TEXT("OnPostGameStart"));
	TArray<FString> Files = Vfs.FindPaths(TEXT("pcl/functions/"), TEXT(".ini"));
	Files.Sort();
	TArray<FIniSection> Sections;
	for (const FString& Path : Files)
	{
		FString Text;
		if (!ReadText(Path, Text)) continue;
		TArray<FIniSection> In = ParseIni(Text);
		In.StableSort([](const FIniSection& A, const FIniSection& B) { return A.Name < B.Name; });
		Sections.Append(MoveTemp(In));
	}
	for (const FString& Event : Events)
	{
		for (const FIniSection& S : Sections)
		{
			const FString* Name = FindKey(&S, TEXT("sEventName"));
			const FString* Script = FindKey(&S, TEXT("sScriptName"));
			const FString* Function = FindKey(&S, TEXT("sFunctionName"));
			if (!Name || !Script || !Function || !Name->Equals(Event, ESearchCase::IgnoreCase)) continue;
			UE_LOG(LogCEWorld, Log, TEXT("PCL %s: %s.%s"), *Event, **Script, **Function);
			CallGlobalFunction(*Script, *Function, {});
		}
	}
}
