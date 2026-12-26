// SPDX-License-Identifier: MIT
// Papyrus Common Library (System:*): its functions on forms, references, the game and files (the value functions are
// in CEPclValueNatives.cpp, the first ones in CEPclNatives.cpp). From the library's published declarations (its .pex
// files); the DLL is never used. Where it asks what the engine already answers (F4SE's Form.GetName, Game.GetCameraState,
// ...) it is that native, called on its first argument.
// - Form changes (SetFlags, SetEditorID, Outfit.SetParts...) last for the session, as the DLL's edits to loaded forms do.
// - Files: "Data\..." paths. Reads see what scripts wrote first (kept in this setup's Saved/.../GameFiles), then the load
//   order's files; writes go there, never into the game's folders.
// - SaveVar: values kept in the save (PluginValues "PCL.SaveVar <namespace>"), as MemVar's are for the session.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEScript/ScriptVM.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	TSharedPtr<CEScript::FScriptArray> PclGameArray(FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		return A;
	}
	SV PclGameStrings(const TArray<FString>& In)
	{
		TSharedPtr<CEScript::FScriptArray> A = PclGameArray(TEXT("String"));
		for (const FString& S : In) if (A->Items.Num() < 128) A->Items.Add(SV::MakeString(S));
		return SV::MakeArray(A);
	}
	uint32 PclGameSig(const FString& S) { return S.Len() == 4 ? uint32(S[0] & 0xFF) | uint32(S[1] & 0xFF) << 8 | uint32(S[2] & 0xFF) << 16 | uint32(S[3] & 0xFF) << 24 : 0; }
	FString PclGameSigText(uint32 T) { FString S; for (int32 i = 0; i < 4; ++i) S.AppendChar(TCHAR((T >> (8 * i)) & 0xFF)); return S; }

	/** The game's form type numbers (its ENUM_FORM_ID order, as script extenders give them) by record signature. */
	const TArray<FString>& PclFormTypeNames()
	{
		static const TArray<FString> Names = {
			TEXT("NONE"), TEXT("TES4"), TEXT("GRUP"), TEXT("GMST"), TEXT("KYWD"), TEXT("LCRT"), TEXT("AACT"), TEXT("TRNS"), TEXT("CMPO"), TEXT("TXST"),
			TEXT("MICN"), TEXT("GLOB"), TEXT("DMGT"), TEXT("CLAS"), TEXT("FACT"), TEXT("HDPT"), TEXT("EYES"), TEXT("RACE"), TEXT("SOUN"), TEXT("ASPC"),
			TEXT("SKIL"), TEXT("MGEF"), TEXT("SCPT"), TEXT("LTEX"), TEXT("ENCH"), TEXT("SPEL"), TEXT("SCRL"), TEXT("ACTI"), TEXT("TACT"), TEXT("ARMO"),
			TEXT("BOOK"), TEXT("CONT"), TEXT("DOOR"), TEXT("INGR"), TEXT("LIGH"), TEXT("MISC"), TEXT("STAT"), TEXT("SCOL"), TEXT("MSTT"), TEXT("GRAS"),
			TEXT("TREE"), TEXT("FLOR"), TEXT("FURN"), TEXT("WEAP"), TEXT("AMMO"), TEXT("NPC_"), TEXT("LVLN"), TEXT("KEYM"), TEXT("ALCH"), TEXT("IDLM"),
			TEXT("NOTE"), TEXT("PROJ"), TEXT("HAZD"), TEXT("BNDS"), TEXT("SLGM"), TEXT("TERM"), TEXT("LVLI"), TEXT("WTHR"), TEXT("CLMT"), TEXT("SPGD"),
			TEXT("RFCT"), TEXT("REGN"), TEXT("NAVI"), TEXT("CELL"), TEXT("REFR"), TEXT("ACHR"), TEXT("PMIS"), TEXT("PARW"), TEXT("PGRE"), TEXT("PBEA"),
			TEXT("PFLA"), TEXT("PCON"), TEXT("PBAR"), TEXT("PHZD"), TEXT("WRLD"), TEXT("LAND"), TEXT("NAVM"), TEXT("TLOD"), TEXT("DIAL"), TEXT("INFO"),
			TEXT("QUST"), TEXT("IDLE"), TEXT("PACK"), TEXT("CSTY"), TEXT("LSCR"), TEXT("LVSP"), TEXT("ANIO"), TEXT("WATR"), TEXT("EFSH"), TEXT("TOFT"),
			TEXT("EXPL"), TEXT("DEBR"), TEXT("IMGS"), TEXT("IMAD"), TEXT("FLST"), TEXT("PERK"), TEXT("BPTD"), TEXT("ADDN"), TEXT("AVIF"), TEXT("CAMS"),
			TEXT("CPTH"), TEXT("VTYP"), TEXT("MATT"), TEXT("IPCT"), TEXT("IPDS"), TEXT("ARMA"), TEXT("ECZN"), TEXT("LCTN"), TEXT("MESG"), TEXT("RGDL"),
			TEXT("DOBJ"), TEXT("DFOB"), TEXT("LGTM"), TEXT("MUSC"), TEXT("FSTP"), TEXT("FSTS"), TEXT("SMBN"), TEXT("SMQN"), TEXT("SMEN"), TEXT("DLBR"),
			TEXT("MUST"), TEXT("DLVW"), TEXT("WOOP"), TEXT("SHOU"), TEXT("EQUP"), TEXT("RELA"), TEXT("SCEN"), TEXT("ASTP"), TEXT("OTFT"), TEXT("ARTO"),
			TEXT("MATO"), TEXT("MOVT"), TEXT("SNDR"), TEXT("DUAL"), TEXT("SNCT"), TEXT("SOPM"), TEXT("COLL"), TEXT("CLFM"), TEXT("REVB"), TEXT("PKIN"),
			TEXT("RFGP"), TEXT("AMDL"), TEXT("LAYR"), TEXT("COBJ"), TEXT("OMOD"), TEXT("MSWP"), TEXT("ZOOM"), TEXT("INNR"), TEXT("KSSM"), TEXT("AECH"),
			TEXT("SCCO"), TEXT("AORU"), TEXT("SCSN"), TEXT("STAG"), TEXT("NOCM"), TEXT("LENS"), TEXT("LSPR"), TEXT("GDRY"), TEXT("OVIS") };
		return Names;
	}
	int32 PclFormTypeNumber(uint32 Type) { return PclFormTypeNames().IndexOfByKey(PclGameSigText(Type)) == INDEX_NONE ? 0 : PclFormTypeNames().IndexOfByKey(PclGameSigText(Type)); }

	/** "Data\Foo\Bar.json" -> "foo/bar.json" (false outside Data or going up). */
	bool PclDataRelative(FString Path, FString& Out)
	{
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		while (Path.StartsWith(TEXT("./"))) Path.RightChopInline(2);
		if (!Path.StartsWith(TEXT("data/"), ESearchCase::IgnoreCase) || Path.Contains(TEXT("..")) || Path.Contains(TEXT(":"))) return false;
		Out = Path.RightChop(5).ToLower();
		while (Out.EndsWith(TEXT("/"))) Out.LeftChopInline(1);
		return true;
	}
	/** Where scripts' writes to Data go. */
	FString PclWrittenPath(const FString& Rel) { return FPaths::Combine(FCEGameData::SavedDir(), TEXT("GameFiles"), TEXT("Data"), Rel); }
}

FString CEScriptDetail::PclFormTypeName(int32 Type) { return PclFormTypeNames().IsValidIndex(Type) && Type > 0 ? PclFormTypeNames()[Type] : FString(); }

void UCEScriptSubsystem::RegisterPclGameNatives()
{
	FScriptVM& V = *VM;
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Arg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i] : SV(); };
	auto ArrayArg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Array ? C.Args[i].Array : nullptr; };
	auto Reg = [&V](const TCHAR* Class, const TCHAR* Name, TFunction<void(FNativeCall&)> Fn) { V.RegisterNative(FName(Class), FName(Name), MoveTemp(Fn)); };
	auto Struct = [this](const TCHAR* Type, TFunctionRef<void(SV&)> Fill) { SV S = VM->NewStruct(Type); if (!S.IsNone()) Fill(S); return S; };
	auto Set = [](SV& S, const TCHAR* Member, SV Value) { if (SV* M = FScriptVM::StructMember(S, Member)) *M = MoveTemp(Value); };
	auto Get = [](const SV& S, const TCHAR* Member) { const SV* M = FScriptVM::StructMember(S, Member); return M ? *M : SV(); };

	// What another native does, called on argument 0 with the rest (bDid: answer whether there was something to do it on).
	auto Forward = [this, &V](const TCHAR* Class, const TCHAR* Name, const TCHAR* ToClass, const TCHAR* ToName, bool bDid = false)
	{
		const FName TC(ToClass), TN(ToName);
		V.RegisterNative(FName(Class), FName(Name), [this, TC, TN, bDid](FNativeCall& C)
		{
			const TSharedPtr<FNativeFunction> Native = VM->FindNative(TC, TN);
			if (!Native || !C.Args.Num() || C.Args[0].Type != EType::Object || !C.Args[0].Object) { C.Result = bDid ? SV::MakeBool(false) : SV(); return; }
			TArray<SV> Rest(C.Args.GetData() + 1, C.Args.Num() - 1);
			FNativeCall Inner(*VM);
			Inner.Self = C.Args[0].Object;
			Inner.Args = Rest;
			(*Native)(Inner);
			C.Result = bDid ? SV::MakeBool(true) : Inner.Result;
		});
	};
	// The same for globals (no object).
	auto ForwardGlobal = [this, &V](const TCHAR* Class, const TCHAR* Name, const TCHAR* ToClass, const TCHAR* ToName)
	{
		const FName TC(ToClass), TN(ToName);
		V.RegisterNative(FName(Class), FName(Name), [this, TC, TN](FNativeCall& C)
		{
			const TSharedPtr<FNativeFunction> Native = VM->FindNative(TC, TN);
			if (!Native) { C.Result = SV(); return; }
			FNativeCall Inner(*VM);
			Inner.Args = C.Args;
			(*Native)(Inner);
			C.Result = Inner.Result;
		});
	};

	// ================================================================ Forms
	const TCHAR* F = TEXT("System:Form");
	Forward(F, TEXT("GetName"), TEXT("Form"), TEXT("GetName"));
	Forward(F, TEXT("SetName"), TEXT("Form"), TEXT("SetName"), true);
	Forward(F, TEXT("GetWeight"), TEXT("Form"), TEXT("GetWeight"));
	Forward(F, TEXT("SetWeight"), TEXT("Form"), TEXT("SetWeight"), true);
	Forward(F, TEXT("GetValue"), TEXT("Form"), TEXT("GetGoldValue"));
	Forward(F, TEXT("SetValue"), TEXT("Form"), TEXT("SetGoldValue"), true);
	Forward(F, TEXT("GetKeywords"), TEXT("Form"), TEXT("GetKeywords"));
	Forward(F, TEXT("GetDescription"), TEXT("Form"), TEXT("GetDescription"));
	Forward(F, TEXT("GetEquipType"), TEXT("Form"), TEXT("GetEquipType"));
	Forward(F, TEXT("SetEquipType"), TEXT("Form"), TEXT("SetEquipType"), true);
	Forward(F, TEXT("GetRace"), TEXT("Form"), TEXT("GetRaceForm"));
	Forward(F, TEXT("SetRace"), TEXT("Form"), TEXT("SetRaceForm"), true);
	TSharedRef<TMap<FFormKey, FString>> EditorIds = MakeShared<TMap<FFormKey, FString>>();
	TSharedRef<TMap<FFormKey, uint32>> FlagEdits = MakeShared<TMap<FFormKey, uint32>>();
	auto EditorIdOf = [this, EditorIds](const FFormKey& Form)
	{
		if (const FString* Given = EditorIds->Find(Form)) return *Given;
		FRecordData R;
		return ReadRecord(Form, R) ? R.GetString(Tag("EDID")) : FString();
	};
	auto FlagsOf = [this, FlagEdits](const FFormKey& Form) -> uint32
	{
		if (const uint32* Edited = FlagEdits->Find(Form)) return *Edited;
		FRecordData R;
		return ReadRecord(Form, R) ? R.Flags : 0u;
	};
	Reg(F, TEXT("GetEditorID"), [this, EditorIdOf](FNativeCall& C) { C.Result = SV::MakeString(EditorIdOf(ArgForm(C, 0))); });
	Reg(F, TEXT("SetEditorID"), [this, EditorIds, Str](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); if (!K.IsNull()) EditorIds->Add(K, Str(C, 1)); C.Result = SV::MakeBool(!K.IsNull()); });
	// GetByEditorID(id): a form of any type with that editor ID (one a script gave first).
	Reg(F, TEXT("GetByEditorID"), [this, EditorIds, Str](FNativeCall& C)
	{
		const FString Id = Str(C, 0);
		for (const TPair<FFormKey, FString>& P : *EditorIds) if (P.Value.Equals(Id, ESearchCase::IgnoreCase)) { C.Result = FormValue(P.Key, TEXT("Form")); return; }
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Data && !Id.IsEmpty())
		{
			for (const FString& Type : PclFormTypeNames())
			{
				if (Type == TEXT("NONE") || Type == TEXT("TES4") || Type == TEXT("GRUP") || Type == TEXT("REFR") || Type == TEXT("ACHR") || (Type.StartsWith(TEXT("P")) && Type != TEXT("PERK") && Type != TEXT("PROJ") && Type != TEXT("PACK") && Type != TEXT("PKIN"))) continue;
				if (const FFormKey K = Type == TEXT("CELL") ? Data->GetDatabase().FindCellByEditorId(Id) : Type == TEXT("WRLD") ? Data->GetDatabase().FindWorldByEditorId(Id) : Data->GetDatabase().FindByEditorId(PclGameSig(Type), Id); !K.IsNull())
				{
					C.Result = FormValue(K, TEXT("Form"));
					return;
				}
			}
		}
		C.Result = SV();
	});
	Reg(F, TEXT("GetType"), [this](FNativeCall& C) { C.Result = SV::MakeInt(PclFormTypeNumber(FormType(ArgForm(C, 0)))); });
	Reg(F, TEXT("GetTypeString"), [this](FNativeCall& C) { const uint32 T = FormType(ArgForm(C, 0)); C.Result = SV::MakeString(T ? PclGameSigText(T) : FString()); });
	Reg(F, TEXT("GetTypeByTypeString"), [Str](FNativeCall& C) { const int32 i = PclFormTypeNames().IndexOfByPredicate([&](const FString& N) { return N.Equals(Str(C, 0), ESearchCase::IgnoreCase); }); C.Result = SV::MakeInt(FMath::Max(i, 0)); });
	Reg(F, TEXT("GetTypeStringByType"), [Int](FNativeCall& C) { const int32 i = Int(C, 0, 0); C.Result = SV::MakeString(PclFormTypeNames().IsValidIndex(i) && i > 0 ? PclFormTypeNames()[i] : FString()); });
	Reg(F, TEXT("GetLocalFormID"), [this](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FLoadOrder::FEntry* E = Data && !K.IsNull() ? Data->GetLoadOrder().Find(K.Plugin) : nullptr;
		C.Result = SV::MakeInt(K.IsNull() ? 0 : int32(E && E->IsLight() ? K.LocalId & 0xFFF : K.LocalId));
	});
	// GetModName(form, last modified): the plugin that made it, or the last one to change it.
	auto ModOf = [this](const FFormKey& K, bool bLast)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (K.IsNull() || !Data) return FString();
		if (bLast) if (const FFormDatabase::FLocation* L = Data->GetDatabase().Find(K)) return Data->GetDatabase().GetPluginName(L->Plugin).ToString();
		return K.Plugin.ToString();
	};
	Reg(F, TEXT("GetModName"), [this, ModOf, Bool](FNativeCall& C) { C.Result = SV::MakeString(ModOf(ArgForm(C, 0), Bool(C, 1, false))); });
	Reg(F, TEXT("IsInMod"), [this, Str](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		bool bIn = !K.IsNull() && K.Plugin.ToString().Equals(Str(C, 1), ESearchCase::IgnoreCase);
		if (!bIn && Data && !K.IsNull())
		{
			if (const FFormDatabase::FLocation* L = Data->GetDatabase().Find(K)) bIn = Data->GetDatabase().GetPluginName(L->Plugin).ToString().Equals(Str(C, 1), ESearchCase::IgnoreCase);
		}
		C.Result = SV::MakeBool(bIn);
	});
	Reg(F, TEXT("IsCreated"), [this](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); C.Result = SV::MakeBool(!K.IsNull() && K.Plugin.ToString().StartsWith(TEXT("<"))); });
	Reg(F, TEXT("GetFlags"), [this, FlagsOf](FNativeCall& C) { C.Result = SV::MakeInt(int32(FlagsOf(ArgForm(C, 0)))); });
	Reg(F, TEXT("SetFlags"), [this, FlagEdits, Int](FNativeCall& C) { if (const FFormKey K = ArgForm(C, 0); !K.IsNull()) FlagEdits->Add(K, uint32(Int(C, 1, 0))); });
	Reg(F, TEXT("SetFlag"), [this, FlagEdits, FlagsOf, Int, Bool](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (K.IsNull()) return;
		const uint32 Flag = uint32(Int(C, 1, 0)), Was = FlagsOf(K);
		FlagEdits->Add(K, Bool(C, 2, true) ? Was | Flag : Was & ~Flag);
	});
	// Keyword questions by editor ID: HasKeywordString the very one, ContainsKeywordString one whose ID holds the text.
	auto KeywordIds = [this, EditorIdOf](const FFormKey& Form)
	{
		TArray<FString> Out;
		FRecordData R;
		if (!ReadRecord(Form, R)) return Out;
		const TConstArrayView<uint8> K = R.Get(Tag("KWDA"));
		for (int32 o = 0; o + 4 <= K.Num(); o += 4) { uint32 Id; FMemory::Memcpy(&Id, K.GetData() + o, 4); Out.Add(EditorIdOf(R.ResolveFormId(Id))); }
		for (const FFormKey& Added : GetScriptKeywords(Form)) Out.Add(EditorIdOf(Added));
		return Out;
	};
	Reg(F, TEXT("HasKeywordString"), [this, KeywordIds, Str](FNativeCall& C) { const FString Id = Str(C, 1); C.Result = SV::MakeBool(KeywordIds(ArgForm(C, 0)).ContainsByPredicate([&](const FString& K) { return K.Equals(Id, ESearchCase::IgnoreCase); })); });
	Reg(F, TEXT("ContainsKeywordString"), [this, KeywordIds, Str](FNativeCall& C) { const FString Id = Str(C, 1); C.Result = SV::MakeBool(!Id.IsEmpty() && KeywordIds(ArgForm(C, 0)).ContainsByPredicate([&](const FString& K) { return K.Contains(Id); })); });
	Reg(F, TEXT("GetScriptName"), [this](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		FString Name;
		if (!K.IsNull()) for (const TSharedPtr<FScriptInstance>& I : GetObject(K)->Scripts) if (I && I->Class) { Name = I->Class->Name.ToString(); break; }
		C.Result = SV::MakeString(Name);
	});
	// Lists of forms filtered: by plugin, by record type number, by header flag, by the filter lists (see Matches below).
	auto FormsArg = [this, ArrayArg](const FNativeCall& C, int32 i)
	{
		TArray<TPair<FFormKey, SV>> Out;
		if (const TSharedPtr<CEScript::FScriptArray> A = ArrayArg(C, i)) for (const SV& X : A->Items) if (const FFormKey K = FormOf(X.Object); !K.IsNull()) Out.Emplace(K, X);
		return Out;
	};
	auto FormsOut = [](const TArray<SV>& Items, FName Type) { TSharedPtr<CEScript::FScriptArray> A = PclGameArray(Type); A->Items = Items; return SV::MakeArray(A); };
	Reg(F, TEXT("FindAllByModName"), [ModOf, FormsArg, FormsOut, Str](FNativeCall& C)
	{
		TArray<SV> Out;
		for (const TPair<FFormKey, SV>& P : FormsArg(C, 0)) if (ModOf(P.Key, false).Equals(Str(C, 1), ESearchCase::IgnoreCase) || ModOf(P.Key, true).Equals(Str(C, 1), ESearchCase::IgnoreCase)) Out.Add(P.Value);
		C.Result = FormsOut(Out, TEXT("Form"));
	});
	Reg(F, TEXT("FindAllByType"), [this, FormsArg, FormsOut, Int](FNativeCall& C)
	{
		TArray<SV> Out;
		for (const TPair<FFormKey, SV>& P : FormsArg(C, 0)) if (PclFormTypeNumber(FormType(P.Key)) == Int(C, 1, -1)) Out.Add(P.Value);
		C.Result = FormsOut(Out, TEXT("Form"));
	});
	Reg(F, TEXT("FindAllByFlag"), [FlagsOf, FormsArg, FormsOut, Int, Bool](FNativeCall& C)
	{
		TArray<SV> Out;
		const uint32 Flag = uint32(Int(C, 1, 0));
		for (const TPair<FFormKey, SV>& P : FormsArg(C, 0)) if (((FlagsOf(P.Key) & Flag) == Flag && Flag) == Bool(C, 2, true)) Out.Add(P.Value);
		C.Result = FormsOut(Out, TEXT("Form"));
	});
	// GetAllByType(type number, plugin): its forms (from that plugin, or every one with "").
	Reg(F, TEXT("GetAllByType"), [this, Int, Str](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = PclGameArray(TEXT("Form"));
		const TSharedPtr<const FCEGameData> Data = GameData();
		const int32 Type = Int(C, 0, 0);
		const FString Mod = Str(C, 1);
		if (Data && PclFormTypeNames().IsValidIndex(Type) && Type > 2)
		{
			for (const FFormKey& K : Data->GetDatabase().GetFormsOfType(PclGameSig(PclFormTypeNames()[Type])))
			{
				if (!Mod.IsEmpty() && !K.Plugin.ToString().Equals(Mod, ESearchCase::IgnoreCase)) continue;
				Out->Items.Add(FormValue(K, TEXT("Form")));
			}
		}
		C.Result = SV::MakeArray(Out);
	});
	// The DLL makes and copies forms in memory; this engine's forms are its records, so neither is done.
	for (const TCHAR* Name : { TEXT("Create"), TEXT("Copy") })
	{
		Reg(F, Name, [Name](FNativeCall& C)
		{
			static bool bLogged = false;
			if (!bLogged) { bLogged = true; UE_LOG(LogCEWorld, Log, TEXT("Scripts: System:Form.%s: new forms aren't made here (None)"), Name); }
			C.Result = SV();
		});
	}
	// Sounds, swaps and properties from the record (CUSD, YNAM/ZNAM, MODS+MODC, PRPS); changes kept for the session.
	TSharedRef<TMap<FString, SV>> FormEdits = MakeShared<TMap<FString, SV>>();
	auto EditKey = [](const FFormKey& K, const TCHAR* What) { return K.ToString() + TEXT(" ") + What; };
	Reg(F, TEXT("GetCraftSound"), [this, FormEdits, EditKey](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (const SV* E = FormEdits->Find(EditKey(K, TEXT("CraftSound")))) { C.Result = *E; return; }
		FRecordData R;
		C.Result = ReadRecord(K, R) && !R.GetFormKey(Tag("CUSD")).IsNull() ? FormValue(R.GetFormKey(Tag("CUSD")), TEXT("Sound")) : SV();
	});
	Reg(F, TEXT("SetCraftSound"), [this, FormEdits, EditKey, Arg](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); if (!K.IsNull()) FormEdits->Add(EditKey(K, TEXT("CraftSound")), Arg(C, 1)); C.Result = SV::MakeBool(!K.IsNull()); });
	Reg(F, TEXT("GetPickupPutdownSounds"), [this, FormEdits, EditKey, Struct, Set](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (const SV* E = FormEdits->Find(EditKey(K, TEXT("Sounds")))) { C.Result = *E; return; }
		FRecordData R;
		if (!ReadRecord(K, R)) { C.Result = SV(); return; }
		C.Result = Struct(TEXT("System:Form#PickupPutdownSounds"), [&](SV& S)
		{
			if (const FFormKey Up = R.GetFormKey(Tag("YNAM")); !Up.IsNull()) Set(S, TEXT("PickupSound"), FormValue(Up, TEXT("Sound")));
			if (const FFormKey Down = R.GetFormKey(Tag("ZNAM")); !Down.IsNull()) Set(S, TEXT("PutdownSound"), FormValue(Down, TEXT("Sound")));
		});
	});
	Reg(F, TEXT("SetPickupPutdownSounds"), [this, FormEdits, EditKey, Arg](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); if (!K.IsNull()) FormEdits->Add(EditKey(K, TEXT("Sounds")), Arg(C, 1)); C.Result = SV::MakeBool(!K.IsNull()); });
	Reg(F, TEXT("GetMaterialSwapModel"), [this, FormEdits, EditKey, Struct, Set](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (const SV* E = FormEdits->Find(EditKey(K, TEXT("Swap")))) { C.Result = *E; return; }
		FRecordData R;
		if (!ReadRecord(K, R)) { C.Result = SV(); return; }
		C.Result = Struct(TEXT("System:Form#MaterialSwapModel"), [&](SV& S)
		{
			if (const FFormKey Swap = R.GetFormKey(Tag("MODS")); !Swap.IsNull()) Set(S, TEXT("Object"), FormValue(Swap, TEXT("MatSwap")));
			float Index = 0.f;
			if (R.Read(Tag("MODC"), 0, Index)) Set(S, TEXT("ColorIndex"), SV::MakeFloat(Index));
		});
	});
	Reg(F, TEXT("SetMaterialSwapModel"), [this, FormEdits, EditKey, Arg](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); if (!K.IsNull()) FormEdits->Add(EditKey(K, TEXT("Swap")), Arg(C, 1)); C.Result = SV::MakeBool(!K.IsNull()); });
	Reg(F, TEXT("GetProperties"), [this, FormEdits, EditKey, Struct, Set](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (const SV* E = FormEdits->Find(EditKey(K, TEXT("Properties")))) { C.Result = *E; return; }
		TSharedPtr<CEScript::FScriptArray> Out = PclGameArray(TEXT("System:Form#PropertyEntry"));
		FRecordData R;
		if (ReadRecord(K, R))
		{
			const TConstArrayView<uint8> P = R.Get(Tag("PRPS"));
			for (int32 o = 0; o + 8 <= P.Num(); o += 8)
			{
				uint32 Id;
				float Value;
				FMemory::Memcpy(&Id, P.GetData() + o, 4);
				FMemory::Memcpy(&Value, P.GetData() + o + 4, 4);
				Out->Items.Add(Struct(TEXT("System:Form#PropertyEntry"), [&](SV& S) { Set(S, TEXT("Object"), FormValue(R.ResolveFormId(Id), TEXT("ActorValue"))); Set(S, TEXT("value"), SV::MakeFloat(Value)); }));
			}
		}
		C.Result = SV::MakeArray(Out);
	});
	Reg(F, TEXT("SetProperties"), [this, FormEdits, EditKey, Arg](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); if (!K.IsNull()) FormEdits->Add(EditKey(K, TEXT("Properties")), Arg(C, 1)); C.Result = SV::MakeBool(!K.IsNull()); });
	// GetTerminal: the terminal a holotape (NOTE type 3) or a furniture-terminal points at (TNAM); SetTerminal for the session.
	Reg(F, TEXT("GetTerminal"), [this, FormEdits, EditKey](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (const SV* E = FormEdits->Find(EditKey(K, TEXT("Terminal")))) { C.Result = *E; return; }
		FRecordData R;
		const FFormKey T = ReadRecord(K, R) ? (R.Type == Tag("NOTE") ? R.GetFormKey(Tag("SNAM")) : R.GetFormKey(Tag("TNAM"))) : FFormKey();
		C.Result = FormType(T) == Tag("TERM") ? FormValue(T, TEXT("Terminal")) : SV();
	});
	Reg(F, TEXT("SetTerminal"), [this, FormEdits, EditKey, Arg](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); if (!K.IsNull()) FormEdits->Add(EditKey(K, TEXT("Terminal")), Arg(C, 1)); C.Result = SV::MakeBool(!K.IsNull()); });

	// The filter lists PCL's Find* functions take (Var[]): an entry holds when it is the reference, its base, a keyword
	// it has, a faction it is in, a race it is, a form list holding its base, or a form type number its base has.
	// Included: one entry must hold (none: any); excluded: none may.
	auto Matches = [this](const FFormKey& Ref, const SV& Entry)
	{
		if (Entry.Type == EType::Int) return PclFormTypeNumber(FormType(ReferenceBase(Ref).IsNull() ? Ref : ReferenceBase(Ref))) == Entry.Int;
		const FFormKey F = Entry.Type == EType::Object ? FormOf(Entry.Object) : FFormKey();
		if (F.IsNull()) return false;
		const FFormKey Base = ReferenceBase(Ref);
		if (F == Ref || F == Base) return true;
		const uint32 Type = FormType(F);
		if (Type == Tag("KYWD")) return HasKeyword(Ref, F);
		if (Type == Tag("FACT")) return GetFactionRank(Ref, F) >= 0;
		if (Type == Tag("FLST")) return GetListContents(F).Contains(Base);
		if (Type == Tag("RACE")) { FRecordData R; return ReadRecord(Base, R) && R.GetFormKey(Tag("RNAM")) == F; }
		return false;
	};
	auto Filtered = [Matches, ArrayArg](const FNativeCall& C, int32 Included, int32 Excluded)
	{
		const TSharedPtr<CEScript::FScriptArray> In = ArrayArg(C, Included), Out = ArrayArg(C, Excluded);
		return [In, Out, Matches](const FFormKey& Ref)
		{
			if (In && In->Items.Num() && !In->Items.ContainsByPredicate([&](const SV& E) { return Matches(Ref, E); })) return false;
			return !(Out && Out->Items.ContainsByPredicate([&](const SV& E) { return Matches(Ref, E); }));
		};
	};
	Reg(F, TEXT("FindAllByFilter"), [FormsArg, FormsOut, Filtered](FNativeCall& C)
	{
		TArray<SV> Out;
		const auto Keep = Filtered(C, 1, 2);
		for (const TPair<FFormKey, SV>& P : FormsArg(C, 0)) if (Keep(P.Key)) Out.Add(P.Value);
		C.Result = FormsOut(Out, TEXT("Form"));
	});

	// ================================================================ References found in the loaded cells
	auto Loaded = [this]()
	{
		TSet<FFormKey> Refs;
		if (!State) return Refs;
		for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) Refs.Append(Cell.Value);
		for (const TPair<FFormKey, FFormKey>& Made : State->Created) Refs.Add(Made.Key);
		Refs.Add(ActingPlayer());
		return Refs;
	};
	auto RefsOut = [this](const TArray<FFormKey>& Refs) { TSharedPtr<CEScript::FScriptArray> A = PclGameArray(TEXT("ObjectReference")); for (const FFormKey& R : Refs) if (A->Items.Num() < 128) A->Items.Add(FormValue(R, TEXT("ObjectReference"))); return SV::MakeArray(A); };
	// Within Radius of Center (Radius <= 0: anywhere), nearest first, kept when Keep says.
	auto Search = [this, Loaded](const TSet<FFormKey>& From, const FVector3f* Center, float Radius, TFunctionRef<bool(const FFormKey&)> Keep)
	{
		TArray<TPair<float, FFormKey>> Found;
		for (const FFormKey& R : From)
		{
			FPlacement P;
			if (IsDisabled(R) || !LocateReference(R, P)) continue;
			const float D = Center ? FVector3f::Dist(P.Position, *Center) : 0.f;
			if (Center && Radius > 0.f && D > Radius) continue;
			if (Keep(R)) Found.Emplace(D, R);
		}
		Found.Sort([](const TPair<float, FFormKey>& A, const TPair<float, FFormKey>& B) { return A.Key < B.Key; });
		TArray<FFormKey> Out;
		for (const TPair<float, FFormKey>& P : Found) Out.Add(P.Value);
		return Out;
	};
	auto VectorOf = [Get](const SV& S) { return FVector3f(Get(S, TEXT("X")).AsFloat(), Get(S, TEXT("Y")).AsFloat(), Get(S, TEXT("Z")).AsFloat()); };
	auto CellRefs = [this](const FFormKey& Cell)
	{
		TSet<FFormKey> Out;
		if (const TArray<FFormKey>* In = State ? State->LoadedCells.Find(Cell) : nullptr) Out.Append(*In);
		return Out;
	};
	for (const TCHAR* Class : { TEXT("System:Game"), TEXT("System:Cell") })
	{
		const bool bCell = FCString::Strstr(Class, TEXT("Cell")) != nullptr;
		const int32 First = bCell ? 1 : 0;
		Reg(Class, TEXT("FindAllRefs"), [this, bCell, First, Loaded, CellRefs, Search, Filtered, RefsOut](FNativeCall& C)
		{
			C.Result = RefsOut(Search(bCell ? CellRefs(ArgForm(C, 0)) : Loaded(), nullptr, 0.f, Filtered(C, First, First + 1)));
		});
		Reg(Class, TEXT("FindAllRefsInRange"), [this, bCell, First, Loaded, CellRefs, Search, Filtered, RefsOut, VectorOf, Arg, Float](FNativeCall& C)
		{
			const FVector3f Center = VectorOf(Arg(C, First));
			C.Result = RefsOut(Search(bCell ? CellRefs(ArgForm(C, 0)) : Loaded(), &Center, Float(C, First + 1, 0.f), Filtered(C, First + 2, First + 3)));
		});
		Reg(Class, TEXT("FindAllRefsInRangeFromRef"), [this, Loaded, Search, Filtered, RefsOut, Float](FNativeCall& C)
		{
			FPlacement At;
			if (!LocateReference(ArgForm(C, 0), At)) { C.Result = RefsOut({}); return; }
			const FFormKey Origin = ArgForm(C, 0);
			const auto Keep = Filtered(C, 2, 3);
			C.Result = RefsOut(Search(Loaded(), &At.Position, Float(C, 1, 0.f), [&](const FFormKey& R) { return R != Origin && Keep(R); }));
		});
	}

	// ================================================================ Game
	const TCHAR* G = TEXT("System:Game");
	ForwardGlobal(G, TEXT("GetCameraState"), TEXT("Game"), TEXT("GetCameraState"));
	// SetCameraState(state): first person (0) or third (8, 9); other states aren't entered by scripts here.
	Reg(G, TEXT("SetCameraState"), [this, Int](FNativeCall& C)
	{
		const int32 S = Int(C, 0, -1);
		const bool bDo = ForceFirstPerson && (S == 0 || S == 8 || S == 9);
		if (bDo) ForceFirstPerson(S == 0);
		C.Result = SV::MakeBool(bDo);
	});
	Reg(G, TEXT("GetVersion"), [Struct, Set](FNativeCall& C)
	{
		// The game release this engine stands in for (next-gen, IsNextGen).
		C.Result = Struct(TEXT("System:Versions#Version"), [&](SV& S) { Set(S, TEXT("Major"), SV::MakeInt(1)); Set(S, TEXT("Minor"), SV::MakeInt(10)); Set(S, TEXT("Patch"), SV::MakeInt(984)); Set(S, TEXT("Build"), SV::MakeInt(0)); });
	});
	Reg(G, TEXT("GetPerkPoints"), [this](FNativeCall& C) { C.Result = SV::MakeInt(GetPlayerPerkPoints ? GetPlayerPerkPoints() : 0); });
	Reg(G, TEXT("ModPerkPoints"), [this, Int](FNativeCall& C) { if (AddPlayerPerkPoints) AddPlayerPerkPoints(Int(C, 0, 0)); });
	Reg(G, TEXT("SetPerkPoints"), [this, Int](FNativeCall& C) { if (AddPlayerPerkPoints && GetPlayerPerkPoints) AddPlayerPerkPoints(FMath::Max(0, Int(C, 0, 0)) - GetPlayerPerkPoints()); });
	Reg(G, TEXT("GetCurrentWorldSpace"), [this](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Cell = CurrentCellOf(ActingPlayer());
		const FFormKey World = Data && !Cell.IsNull() ? Data->GetDatabase().GetCellWorld(Cell) : FFormKey();
		C.Result = World.IsNull() ? SV() : FormValue(World, TEXT("WorldSpace"));
	});
	Reg(G, TEXT("GetLoadedCells"), [this](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = PclGameArray(TEXT("Cell"));
		if (State) for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) if (A->Items.Num() < 128) A->Items.Add(FormValue(Cell.Key, TEXT("Cell")));
		C.Result = SV::MakeArray(A);
	});
	Reg(G, TEXT("GetAllMapMarkers"), [this, RefsOut](FNativeCall& C)
	{
		TArray<FFormKey> Markers;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Data) for (const FFormKey& R : Data->GetDatabase().GetAllPersistentReferences()) { FRecordData Rec; if (Markers.Num() < 128 && ReadRecord(R, Rec) && Rec.Has(Tag("XMRK"))) Markers.Add(R); }
		C.Result = RefsOut(Markers);
	});
	Reg(G, TEXT("GetCurrentCommandTarget"), [this](FNativeCall& C) { const FFormKey R = ConsoleSelectedReference(); C.Result = R.IsNull() ? SV() : FormValue(R, TEXT("ObjectReference")); });
	Reg(G, TEXT("GetLastUsedPowerArmor"), [this](FNativeCall& C) { const FFormKey R = PowerArmorOf(ActingPlayer()); C.Result = R.IsNull() ? SV() : FormValue(R, TEXT("ObjectReference")); });
	Reg(G, TEXT("IsPostGameStart"), [](FNativeCall& C) { C.Result = SV::MakeBool(CEScriptDetail::PclLaterGame()); });
	TSharedRef<bool> bTimeFrozen = MakeShared<bool>(false);
	Reg(G, TEXT("GetIsTimeFrozen"), [bTimeFrozen](FNativeCall& C) { C.Result = SV::MakeBool(*bTimeFrozen); });
	Reg(G, TEXT("SetIsTimeFrozen"), [this, bTimeFrozen, Bool](FNativeCall& C)
	{
		// The game's "freeze time" console toggle: the world clock stops (TimeScale 0), as it does there.
		*bTimeFrozen = Bool(C, 0, false);
		if (RunConsoleCommand) RunConsoleCommand(*bTimeFrozen ? TEXT("set timescale to 0") : TEXT("set timescale to 20"));
	});
	// Mods: ModInfo {Index (load order slot, light ones 0xFE), Flags (TES4 record flags), Name}.
	auto ModInfo = [Struct, Set](const FLoadOrder::FEntry& E, int32 i)
	{
		return Struct(TEXT("System:Game#ModInfo"), [&](SV& S)
		{
			Set(S, TEXT("Index"), SV::MakeInt(E.IsLight() ? 0xFE : E.FullIndex >= 0 ? E.FullIndex : i));
			Set(S, TEXT("Flags"), SV::MakeInt(int32(E.Header.RecordFlags)));
			Set(S, TEXT("Name"), SV::MakeString(E.Name.ToString()));
		});
	};
	Reg(G, TEXT("GetLoadedMods"), [this, ModInfo](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = PclGameArray(TEXT("System:Game#ModInfo"));
		if (const TSharedPtr<const FCEGameData> Data = GameData()) for (int32 i = 0; i < Data->GetLoadOrder().Num(); ++i) A->Items.Add(ModInfo(Data->GetLoadOrder()[i], i));
		C.Result = SV::MakeArray(A);
	});
	Reg(G, TEXT("GetModByName"), [this, ModInfo, Str](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FLoadOrder::FEntry* E = Data ? Data->GetLoadOrder().Find(FName(*Str(C, 0))) : nullptr;
		C.Result = E ? ModInfo(*E, int32(E - Data->GetLoadOrder().GetEntries().GetData())) : SV();
	});
	Reg(G, TEXT("IsModLoaded"), [this, Str](FNativeCall& C) { const TSharedPtr<const FCEGameData> Data = GameData(); C.Result = SV::MakeBool(Data && Data->GetLoadOrder().Find(FName(*Str(C, 0)))); });
	// The game's ini settings (section, key) as Utility's take them ("key:section"), as loaded and as scripts set them.
	auto IniKey = [Str](const FNativeCall& C) { return (Str(C, 0) + TEXT(".") + Str(C, 1)).ToLower(); };
	auto IniGet = [this](const FString& Key) -> const FString* { const TSharedPtr<const FCEGameData> Data = GameData(); return Data ? Data->FindGameIni(Key) : nullptr; };
	auto IniSet = [this](const FString& Key, const FString& Value) { const TSharedPtr<const FCEGameData> Data = GameData(); if (Data) Data->SetGameIni(Key, Value); return bool(Data); };
	Reg(G, TEXT("GetINIString"), [IniKey, IniGet, Str](FNativeCall& C) { const FString* Vl = IniGet(IniKey(C)); C.Result = SV::MakeString(Vl ? Vl->TrimStartAndEnd() : Str(C, 2)); });
	Reg(G, TEXT("GetINIInt"), [IniKey, IniGet, Int](FNativeCall& C) { const FString* Vl = IniGet(IniKey(C)); C.Result = SV::MakeInt(Vl ? FCString::Atoi(**Vl) : Int(C, 2, 0)); });
	Reg(G, TEXT("GetINIChar"), [IniKey, IniGet, Int](FNativeCall& C) { const FString* Vl = IniGet(IniKey(C)); C.Result = SV::MakeInt(Vl && !Vl->IsEmpty() ? int32((*Vl)[0]) : Int(C, 2, 0)); });
	Reg(G, TEXT("GetINIFloat"), [IniKey, IniGet, Float](FNativeCall& C) { const FString* Vl = IniGet(IniKey(C)); C.Result = SV::MakeFloat(Vl ? FCString::Atof(**Vl) : Float(C, 2, 0.f)); });
	Reg(G, TEXT("GetINIBool"), [IniKey, IniGet, Bool](FNativeCall& C)
	{
		const FString* Vl = IniGet(IniKey(C));
		C.Result = SV::MakeBool(Vl ? Vl->TrimStartAndEnd().Equals(TEXT("true"), ESearchCase::IgnoreCase) || FCString::Atoi(**Vl) != 0 : Bool(C, 2, false));
	});
	// Colours as the game writes them: "R,G,B[,A]".
	Reg(G, TEXT("GetINIColor"), [IniKey, IniGet, Struct, Set](FNativeCall& C)
	{
		const FString* Vl = IniGet(IniKey(C));
		TArray<FString> P;
		if (Vl) Vl->ParseIntoArray(P, TEXT(","));
		C.Result = Struct(TEXT("System:Colors#Color"), [&](SV& S)
		{
			const TCHAR* Names[] = { TEXT("Red"), TEXT("Green"), TEXT("Blue"), TEXT("Alpha") };
			for (int32 i = 0; i < 4; ++i) Set(S, Names[i], SV::MakeInt(P.IsValidIndex(i) ? FCString::Atoi(*P[i].TrimStartAndEnd()) : i == 3 ? 255 : 0));
		});
	});
	Reg(G, TEXT("SetINIString"), [IniKey, IniSet, Str](FNativeCall& C) { C.Result = SV::MakeBool(IniSet(IniKey(C), Str(C, 2))); });
	Reg(G, TEXT("SetINIInt"), [IniKey, IniSet, Int](FNativeCall& C) { C.Result = SV::MakeBool(IniSet(IniKey(C), FString::FromInt(Int(C, 2, 0)))); });
	Reg(G, TEXT("SetINIChar"), [IniKey, IniSet, Int](FNativeCall& C) { const TCHAR Ch = TCHAR(Int(C, 2, 0)); C.Result = SV::MakeBool(IniSet(IniKey(C), FString(1, &Ch))); });
	Reg(G, TEXT("SetINIFloat"), [IniKey, IniSet, Float](FNativeCall& C) { C.Result = SV::MakeBool(IniSet(IniKey(C), FString::SanitizeFloat(Float(C, 2, 0.f)))); });
	Reg(G, TEXT("SetINIBool"), [IniKey, IniSet, Bool](FNativeCall& C) { C.Result = SV::MakeBool(IniSet(IniKey(C), Bool(C, 2, false) ? TEXT("1") : TEXT("0"))); });
	Reg(G, TEXT("SetINIColor"), [IniKey, IniSet, Get, Arg](FNativeCall& C)
	{
		const SV Color = Arg(C, 2);
		C.Result = SV::MakeBool(IniSet(IniKey(C), FString::Printf(TEXT("%d,%d,%d,%d"), Get(Color, TEXT("Red")).AsInt(), Get(Color, TEXT("Green")).AsInt(), Get(Color, TEXT("Blue")).AsInt(), Get(Color, TEXT("Alpha")).AsInt())));
	});
	// Saving a setting to the game's ini file: kept for the session (the game's files aren't written).
	Reg(G, TEXT("SaveINISetting"), [IniKey, IniGet](FNativeCall& C) { C.Result = SV::MakeBool(IniGet(IniKey(C)) != nullptr); });
	Reg(G, TEXT("ContainsINIKey"), [IniKey, IniGet](FNativeCall& C) { C.Result = SV::MakeBool(IniGet(IniKey(C)) != nullptr); });
	Reg(G, TEXT("ContainsINISection"), [this, Str](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString Prefix = Str(C, 0).ToLower() + TEXT(".");
		bool bFound = false;
		if (Data) Data->ForEachGameIni([&](const FString& Key, const FString&) { bFound |= Key.StartsWith(Prefix); });
		C.Result = SV::MakeBool(bFound);
	});
	Reg(G, TEXT("GetINISections"), [this](FNativeCall& C)
	{
		TArray<FString> Out;
		if (const TSharedPtr<const FCEGameData> Data = GameData()) Data->ForEachGameIni([&](const FString& Key, const FString&) { FString S, K; if (Key.Split(TEXT("."), &S, &K)) Out.AddUnique(S); });
		C.Result = PclGameStrings(Out);
	});
	Reg(G, TEXT("GetINIKeys"), [this, Str](FNativeCall& C)
	{
		TArray<FString> Out;
		const FString Prefix = Str(C, 0).ToLower() + TEXT(".");
		if (const TSharedPtr<const FCEGameData> Data = GameData()) Data->ForEachGameIni([&](const FString& Key, const FString&) { if (Key.StartsWith(Prefix)) Out.Add(Key.RightChop(Prefix.Len())); });
		C.Result = PclGameStrings(Out);
	});
	// Menu and Pip-Boy sounds: the descriptor, at the player (by editor ID for the ByID ones).
	auto PlayUi = [this](const FFormKey& Sound) { if (PlaySound && !Sound.IsNull()) PlaySound(Sound, ActingPlayer(), nullptr); };
	auto SoundById = [this](const FString& Id)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return FFormKey();
		const FFormKey D = Data->GetDatabase().FindByEditorId(Tag("SNDR"), Id);
		return D.IsNull() ? Data->GetDatabase().FindByEditorId(Tag("SOUN"), Id) : D;
	};
	for (const TCHAR* Name : { TEXT("PlayMenuSound"), TEXT("PlayPipBoySound") }) Reg(G, Name, [this, PlayUi](FNativeCall& C) { PlayUi(ArgForm(C, 0)); });
	for (const TCHAR* Name : { TEXT("PlayMenuSoundByID"), TEXT("PlayPipBoySoundByID") }) Reg(G, Name, [PlayUi, SoundById, Str](FNativeCall& C) { PlayUi(SoundById(Str(C, 0))); });
	// Holotapes: a voice tape (NOTE type 1) is its scene (SNAM), as the Pip-Boy plays it; the others have nothing to play.
	auto TapeScene = [this](const FFormKey& Tape)
	{
		FRecordData Rec;
		uint8 Type = 0;
		if (!ReadRecord(Tape, Rec) || !Rec.Read(Tag("DNAM"), 0, Type) || Type != 1) return FFormKey();
		return Rec.GetFormKey(Tag("SNAM"));
	};
	Reg(G, TEXT("PlayHolotape"), [this, TapeScene](FNativeCall& C) { if (const FFormKey S = TapeScene(ArgForm(C, 0)); !S.IsNull()) StartScene(S, 0, true); });
	Reg(G, TEXT("IsHolotapePlaying"), [this, TapeScene](FNativeCall& C) { const FFormKey S = TapeScene(ArgForm(C, 0)); C.Result = SV::MakeBool(!S.IsNull() && SceneRuns.Contains(S)); });
	// Pausing: the scene stops (Papyrus has no way to resume one part-way here).
	Reg(G, TEXT("PauseHolotape"), [this, TapeScene](FNativeCall& C)
	{
		const FFormKey S = TapeScene(ArgForm(C, 0));
		const bool bPlaying = !S.IsNull() && SceneRuns.Contains(S);
		if (bPlaying) StopScene(S);
		C.Result = SV::MakeBool(bPlaying);
	});

	// ================================================================ Console, the library itself
	Reg(TEXT("System:Console"), TEXT("GetHistory"), [this](FNativeCall& C) { const FString* H = State ? State->PluginValues.Find(TEXT("ConsoleHistory")) : nullptr; C.Result = SV::MakeString(H ? *H : FString()); });
	// What a console click could pick: the loaded references near the player (nearest first).
	Reg(TEXT("System:Console"), TEXT("GetSelectableRefs"), [this, Loaded, Search, RefsOut](FNativeCall& C)
	{
		FPlacement Me;
		if (!LocateReference(ActingPlayer(), Me)) { C.Result = RefsOut({}); return; }
		C.Result = RefsOut(Search(Loaded(), &Me.Position, 4096.f, [this](const FFormKey& R) { return !IsPlayerReference(R); }));
	});
	const TCHAR* In = TEXT("System:Internal");
	Reg(In, TEXT("GetName"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("PapyrusCommonLibrary")); });
	// The library release whose declarations this follows.
	Reg(In, TEXT("GetVersion"), [Struct, Set](FNativeCall& C) { C.Result = Struct(TEXT("System:Versions#Version"), [&](SV& S) { Set(S, TEXT("Major"), SV::MakeInt(1)); Set(S, TEXT("Minor"), SV::MakeInt(6)); Set(S, TEXT("Patch"), SV::MakeInt(0)); Set(S, TEXT("Build"), SV::MakeInt(0)); }); });
	Reg(In, TEXT("GetVersionString"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("1.6.0")); });
	Reg(In, TEXT("LogWarning"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Warning, TEXT("Papyrus (PCL): %s"), *Str(C, 0)); });

	// ================================================================ References
	const TCHAR* R = TEXT("System:ObjectReference");
	Forward(R, TEXT("GetBaseObject"), TEXT("ObjectReference"), TEXT("GetBaseObject"));
	auto Vector = [Struct, Set](const FVector3f& P) { return Struct(TEXT("System:Vectors#Vector3"), [&](SV& S) { Set(S, TEXT("X"), SV::MakeFloat(P.X)); Set(S, TEXT("Y"), SV::MakeFloat(P.Y)); Set(S, TEXT("Z"), SV::MakeFloat(P.Z)); }); };
	Reg(R, TEXT("GetPosition"), [this, Vector](FNativeCall& C) { FPlacement P; C.Result = LocateReference(ArgForm(C, 0), P) ? Vector(P.Position) : SV(); });
	Reg(R, TEXT("GetRotation"), [this, Vector](FNativeCall& C) { FPlacement P; C.Result = LocateReference(ArgForm(C, 0), P) ? Vector(FVector3f(FMath::RadiansToDegrees(P.Rotation.X), FMath::RadiansToDegrees(P.Rotation.Y), FMath::RadiansToDegrees(P.Rotation.Z))) : SV(); });
	Reg(R, TEXT("SetPosition"), [this, VectorOf, Arg](FNativeCall& C) { FPlacement P; const FFormKey K = ArgForm(C, 0); if (LocateReference(K, P)) { P.Position = VectorOf(Arg(C, 1)); SetReferencePlacement(K, P); } });
	Reg(R, TEXT("SetRotation"), [this, VectorOf, Arg](FNativeCall& C)
	{
		FPlacement P;
		const FFormKey K = ArgForm(C, 0);
		if (!LocateReference(K, P)) return;
		const FVector3f D = VectorOf(Arg(C, 1));
		P.Rotation = FVector3f(FMath::DegreesToRadians(D.X), FMath::DegreesToRadians(D.Y), FMath::DegreesToRadians(D.Z));
		SetReferencePlacement(K, P);
	});
	// The count a placed item stands for (XCNT; 1 without), and a change for the session.
	TSharedRef<TMap<FFormKey, int32>> RefCounts = MakeShared<TMap<FFormKey, int32>>();
	Reg(R, TEXT("GetRefCount"), [this, RefCounts](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (const int32* N = RefCounts->Find(K)) { C.Result = SV::MakeInt(*N); return; }
		FRecordData Rec;
		int32 N = 1;
		if (ReadRecord(K, Rec)) Rec.Read(Tag("XCNT"), 0, N);
		C.Result = SV::MakeInt(K.IsNull() ? 0 : N);
	});
	Reg(R, TEXT("SetRefCount"), [this, RefCounts, Int](FNativeCall& C) { if (const FFormKey K = ArgForm(C, 0); !K.IsNull()) RefCounts->Add(K, FMath::Max(1, Int(C, 1, 1))); });
	// Map markers: MapMarkerData {Name (FULL in XMRK), Type (TNAM)}.
	Reg(R, TEXT("GetMapMarkerData"), [this, Struct, Set](FNativeCall& C)
	{
		FRecordData Rec;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || !ReadRecord(ArgForm(C, 0), Rec) || !Rec.Has(Tag("XMRK"))) { C.Result = SV(); return; }
		uint8 Type = 0;
		Rec.Read(Tag("TNAM"), 1, Type);
		const FString Given = GetGivenName(ArgForm(C, 0));
		C.Result = Struct(TEXT("System:ObjectReference#MapMarkerData"), [&](SV& S) { Set(S, TEXT("Name"), SV::MakeString(Given.IsEmpty() ? Data->GetText(Rec, Tag("FULL")) : Given)); Set(S, TEXT("Type"), SV::MakeInt(Type)); });
	});
	Reg(R, TEXT("SetMapMarkerData"), [this, Get, Arg](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		FRecordData Rec;
		const bool bMarker = ReadRecord(K, Rec) && Rec.Has(Tag("XMRK"));
		if (bMarker) SetGivenName(K, Get(Arg(C, 1), TEXT("Name")).AsString());
		C.Result = SV::MakeBool(bMarker);
	});
	Reg(R, TEXT("GetLocationByMapMarker"), [this](FNativeCall& C) { const FFormKey L = ReferenceLocation(ArgForm(C, 0)); C.Result = L.IsNull() ? SV() : FormValue(L, TEXT("Location")); });
	// Doors: DoorDestinationData {LinkedDoor, Position, Rotation} from the teleport (XTEL: door, position, rotation).
	Reg(R, TEXT("GetDoorDestination"), [this, Struct, Set, Vector](FNativeCall& C)
	{
		FRecordData Rec;
		if (!ReadRecord(ArgForm(C, 0), Rec) || Rec.Get(Tag("XTEL")).Num() < 28) { C.Result = SV(); return; }
		const FFormKey Door = Rec.GetFormKey(Tag("XTEL"));
		FVector3f Pos, Rot;
		Rec.Read(Tag("XTEL"), 4, Pos);
		Rec.Read(Tag("XTEL"), 16, Rot);
		C.Result = Struct(TEXT("System:ObjectReference#DoorDestinationData"), [&](SV& S)
		{
			Set(S, TEXT("LinkedDoor"), Door.IsNull() ? SV() : FormValue(Door, TEXT("ObjectReference")));
			Set(S, TEXT("Position"), Vector(Pos));
			Set(S, TEXT("Rotation"), Vector(FVector3f(FMath::RadiansToDegrees(Rot.X), FMath::RadiansToDegrees(Rot.Y), FMath::RadiansToDegrees(Rot.Z))));
		});
	});
	Reg(R, TEXT("SetDoorDestination"), [](FNativeCall& C)
	{
		static bool bLogged = false;
		if (!bLogged) { bLogged = true; UE_LOG(LogCEWorld, Log, TEXT("Scripts: System:ObjectReference.SetDoorDestination: doors keep their teleports here")); }
		C.Result = SV::MakeBool(false);
	});
	Reg(R, TEXT("SetBaseObject"), [](FNativeCall& C)
	{
		static bool bLogged = false;
		if (!bLogged) { bLogged = true; UE_LOG(LogCEWorld, Log, TEXT("Scripts: System:ObjectReference.SetBaseObject: references keep their bases here")); }
	});
	// Ash piles and dropped items: the one it came from (the dead actor; the container or actor that dropped it).
	for (const TCHAR* Name : { TEXT("GetAshPileSource"), TEXT("GetDroppedItemSource") })
	{
		const FName Kind = FCString::Strstr(Name, TEXT("Ash")) ? FName(TEXT("AshPileSource")) : FName(TEXT("DroppedBy"));
		Reg(R, Name, [this, Kind](FNativeCall& C)
		{
			const TMap<FFormKey, FFormKey>* Sources = State ? State->RefForms.Find(Kind) : nullptr;
			const FFormKey* S = Sources ? Sources->Find(ArgForm(C, 0)) : nullptr;
			C.Result = S ? FormValue(*S, TEXT("ObjectReference")) : SV();
		});
	}

	// ================================================================ Outfits (INAM parts; changes for the session)
	TSharedRef<TMap<FFormKey, SV>> OutfitParts = MakeShared<TMap<FFormKey, SV>>();
	Reg(TEXT("System:Outfit"), TEXT("GetParts"), [this, OutfitParts](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (const SV* Given = OutfitParts->Find(K)) { C.Result = *Given; return; }
		TSharedPtr<CEScript::FScriptArray> A = PclGameArray(TEXT("Form"));
		FRecordData Rec;
		if (ReadRecord(K, Rec))
		{
			const TConstArrayView<uint8> I = Rec.Get(Tag("INAM"));
			for (int32 o = 0; o + 4 <= I.Num(); o += 4) { uint32 Id; FMemory::Memcpy(&Id, I.GetData() + o, 4); A->Items.Add(FormValue(Rec.ResolveFormId(Id), TEXT("Form"))); }
		}
		C.Result = SV::MakeArray(A);
	});
	Reg(TEXT("System:Outfit"), TEXT("SetParts"), [this, OutfitParts, Arg](FNativeCall& C) { if (const FFormKey K = ArgForm(C, 0); !K.IsNull()) OutfitParts->Add(K, Arg(C, 1)); });

	// ================================================================ Files
	auto ReadFileText = [this](const FString& Path, FString& Out)
	{
		FString Rel;
		if (!PclDataRelative(Path, Rel)) return false;
		if (FFileHelper::LoadFileToString(Out, *PclWrittenPath(Rel))) return true;
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data || !Data->GetVfs().ReadFile(Rel, Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	auto WriteFileText = [](const FString& Path, const FString& Text, bool bAppend)
	{
		FString Rel;
		if (!PclDataRelative(Path, Rel) || Rel.IsEmpty()) return false;
		const FString Out = PclWrittenPath(Rel);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Out), true);
		return FFileHelper::SaveStringToFile(Text, *Out, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), bAppend ? FILEWRITE_Append : FILEWRITE_None);
	};
	auto DirExists = [this](const FString& Path)
	{
		FString Rel;
		if (!PclDataRelative(Path, Rel)) return false;
		if (Rel.IsEmpty() || IFileManager::Get().DirectoryExists(*PclWrittenPath(Rel))) return true;
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data && Data->GetVfs().FindPaths(Rel + TEXT("/"), TEXT("")).Num() > 0;
	};
	// System:IO:File's writes (CEPclNatives.cpp answers its reads, which see these through ReadData too).
	const TCHAR* File = TEXT("System:IO:File");
	auto LinesText = [ArrayArg](const FNativeCall& C, int32 i) { TArray<FString> L; if (const TSharedPtr<CEScript::FScriptArray> A = ArrayArg(C, i)) for (const SV& X : A->Items) L.Add(X.AsString()); return FString::Join(L, TEXT("\n")) + (L.Num() ? TEXT("\n") : TEXT("")); };
	Reg(File, TEXT("Create"), [WriteFileText, ReadFileText, Str](FNativeCall& C) { FString T; C.Result = SV::MakeBool(ReadFileText(Str(C, 0), T) || WriteFileText(Str(C, 0), FString(), false)); });
	Reg(File, TEXT("WriteAllText"), [WriteFileText, Str](FNativeCall& C) { C.Result = SV::MakeBool(WriteFileText(Str(C, 0), Str(C, 1), false)); });
	Reg(File, TEXT("AppendAllText"), [WriteFileText, ReadFileText, Str](FNativeCall& C)
	{
		FString Was;
		const bool bWritten = ReadFileText(Str(C, 0), Was);
		C.Result = SV::MakeBool(WriteFileText(Str(C, 0), (bWritten ? Was : FString()) + Str(C, 1), false));
	});
	Reg(File, TEXT("WriteAllLines"), [WriteFileText, LinesText, Str](FNativeCall& C) { C.Result = SV::MakeBool(WriteFileText(Str(C, 0), LinesText(C, 1), false)); });
	Reg(File, TEXT("AppendAllLines"), [WriteFileText, ReadFileText, LinesText, Str](FNativeCall& C)
	{
		FString Was;
		ReadFileText(Str(C, 0), Was);
		if (!Was.IsEmpty() && !Was.EndsWith(TEXT("\n"))) Was += TEXT("\n");
		C.Result = SV::MakeBool(WriteFileText(Str(C, 0), Was + LinesText(C, 1), false));
	});
	Reg(File, TEXT("Copy"), [WriteFileText, ReadFileText, Str](FNativeCall& C) { FString T; C.Result = SV::MakeBool(ReadFileText(Str(C, 0), T) && WriteFileText(Str(C, 1), T, false)); });
	// Only files scripts wrote can be moved or deleted (the load order's stay as they are).
	auto DeleteWritten = [](const FString& Path) { FString Rel; return PclDataRelative(Path, Rel) && !Rel.IsEmpty() && IFileManager::Get().Delete(*PclWrittenPath(Rel), false, false, true); };
	Reg(File, TEXT("Delete"), [DeleteWritten, Str](FNativeCall& C) { C.Result = SV::MakeBool(DeleteWritten(Str(C, 0))); });
	Reg(File, TEXT("Move"), [WriteFileText, ReadFileText, DeleteWritten, Str](FNativeCall& C)
	{
		FString T, Rel;
		const bool bOwn = PclDataRelative(Str(C, 0), Rel) && FPaths::FileExists(PclWrittenPath(Rel));
		C.Result = SV::MakeBool(bOwn && ReadFileText(Str(C, 0), T) && WriteFileText(Str(C, 1), T, false) && DeleteWritten(Str(C, 0)));
	});
	const TCHAR* Dir = TEXT("System:IO:Directory");
	Reg(Dir, TEXT("Exists"), [DirExists, Str](FNativeCall& C) { C.Result = SV::MakeBool(DirExists(Str(C, 0))); });
	Reg(Dir, TEXT("Create"), [Str](FNativeCall& C) { FString Rel; C.Result = SV::MakeBool(PclDataRelative(Str(C, 0), Rel) && !Rel.IsEmpty() && IFileManager::Get().MakeDirectory(*PclWrittenPath(Rel), true)); });
	Reg(Dir, TEXT("Delete"), [Str](FNativeCall& C) { FString Rel; C.Result = SV::MakeBool(PclDataRelative(Str(C, 0), Rel) && !Rel.IsEmpty() && IFileManager::Get().DeleteDirectory(*PclWrittenPath(Rel), false, true)); });
	Reg(Dir, TEXT("Move"), [Str](FNativeCall& C)
	{
		FString From, To;
		C.Result = SV::MakeBool(PclDataRelative(Str(C, 0), From) && PclDataRelative(Str(C, 1), To) && !From.IsEmpty() && !To.IsEmpty() && IFileManager::Get().Move(*PclWrittenPath(To), *PclWrittenPath(From), true, true));
	});
	// Copy: every file under the folder (the load order's and scripts' own) into the new one.
	Reg(Dir, TEXT("Copy"), [this, ReadFileText, WriteFileText, Str](FNativeCall& C)
	{
		FString From, To;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || !PclDataRelative(Str(C, 0), From) || !PclDataRelative(Str(C, 1), To) || From.IsEmpty() || To.IsEmpty()) { C.Result = SV::MakeBool(false); return; }
		TSet<FString> Files(Data->GetVfs().FindPaths(From + TEXT("/"), TEXT("")));
		TArray<FString> Own;
		IFileManager::Get().FindFilesRecursive(Own, *PclWrittenPath(From), TEXT("*"), true, false);
		for (const FString& O : Own) { FString Rel = O.RightChop(PclWrittenPath(TEXT("")).Len()); Rel.ReplaceInline(TEXT("\\"), TEXT("/")); Files.Add(Rel.ToLower().TrimChar('/')); }
		bool bAll = Files.Num() > 0;
		for (const FString& Rel : Files)
		{
			FString T;
			const FString Tail = Rel.RightChop(From.Len());
			bAll &= ReadFileText(TEXT("Data/") + Rel, T) && WriteFileText(TEXT("Data/") + To + Tail, T, false);
		}
		C.Result = SV::MakeBool(bAll);
	});
	// INI: Entry {Section, Pairs (StringPair)} per section, in order.
	Reg(TEXT("System:IO:INI"), TEXT("GetEntries"), [this, ReadFileText, Str, Struct, Set](FNativeCall& C)
	{
		FString Text;
		if (!ReadFileText(Str(C, 0), Text)) { C.Result = SV(); return; }
		TMap<FString, FString> Ignored;
		TSharedPtr<CEScript::FScriptArray> Out = PclGameArray(TEXT("System:IO:INI#Entry"));
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, false);
		SV Current;
		TSharedPtr<CEScript::FScriptArray> Pairs;
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.IsEmpty() || Line[0] == ';' || Line[0] == '#') continue;
			if (Line[0] == '[')
			{
				Pairs = PclGameArray(TEXT("System:Pairs#StringPair"));
				const FString Name = Line.Mid(1, Line.Find(TEXT("]")) - 1).TrimStartAndEnd();
				Out->Items.Add(Struct(TEXT("System:IO:INI#Entry"), [&](SV& S) { Set(S, TEXT("Section"), SV::MakeString(Name)); Set(S, TEXT("Pairs"), SV::MakeArray(Pairs)); }));
				continue;
			}
			FString Key, Value;
			if (!Pairs || !Line.Split(TEXT("="), &Key, &Value)) continue;
			int32 Comment;
			if (Value.FindChar(';', Comment)) Value.LeftInline(Comment);
			Pairs->Items.Add(Struct(TEXT("System:Pairs#StringPair"), [&](SV& S) { Set(S, TEXT("Name"), SV::MakeString(Key.TrimStartAndEnd())); Set(S, TEXT("value"), SV::MakeString(Value.TrimStartAndEnd())); }));
		}
		C.Result = SV::MakeArray(Out);
	});

	// ================================================================ JSON files: keys are top-level names or "/a/b" pointers
	auto LoadJson = [ReadFileText](const FString& Path) -> TSharedPtr<FJsonObject>
	{
		FString Text;
		TSharedPtr<FJsonObject> Root;
		if (ReadFileText(Path, Text)) { const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text); FJsonSerializer::Deserialize(Reader, Root); }
		return Root;
	};
	auto SaveJson = [WriteFileText](const FString& Path, const TSharedPtr<FJsonObject>& Root)
	{
		FString Text;
		const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
		return Root && FJsonSerializer::Serialize(Root.ToSharedRef(), Writer) && WriteFileText(Path, Text, false);
	};
	// The object holding a key and the key's last name (bMake: missing objects on the way are made).
	auto Locate = [](const TSharedPtr<FJsonObject>& Root, const FString& Key, bool bMake, FString& OutName) -> TSharedPtr<FJsonObject>
	{
		if (!Root) return nullptr;
		TArray<FString> Parts;
		if (Key.StartsWith(TEXT("/"))) Key.ParseIntoArray(Parts, TEXT("/"));
		else Parts.Add(Key);
		if (Parts.IsEmpty()) return nullptr;
		TSharedPtr<FJsonObject> At = Root;
		for (int32 i = 0; i + 1 < Parts.Num(); ++i)
		{
			const TSharedPtr<FJsonObject>* Next = nullptr;
			if (!At->TryGetObjectField(Parts[i], Next))
			{
				if (!bMake) return nullptr;
				TSharedPtr<FJsonObject> Made = MakeShared<FJsonObject>();
				At->SetObjectField(Parts[i], Made);
				At = Made;
			}
			else At = *Next;
		}
		OutName = Parts.Last().Replace(TEXT("~1"), TEXT("/")).Replace(TEXT("~0"), TEXT("~"));
		return At;
	};
	auto JsonField = [LoadJson, Locate](const FString& Path, const FString& Key) -> TSharedPtr<FJsonValue>
	{
		FString Name;
		const TSharedPtr<FJsonObject> At = Locate(LoadJson(Path), Key, false, Name);
		return At ? At->TryGetField(Name) : nullptr;
	};
	// Script values <-> JSON: forms as "Plugin.esp|00ABCD" (the load order slot dropped), structs as objects.
	TSharedRef<TFunction<TSharedPtr<FJsonValue>(const SV&)>> ToJson = MakeShared<TFunction<TSharedPtr<FJsonValue>(const SV&)>>();
	*ToJson = [this, ToJson](const SV& X) -> TSharedPtr<FJsonValue>
	{
		switch (X.Type)
		{
		case EType::Int: return MakeShared<FJsonValueNumber>(X.Int);
		case EType::Float: return MakeShared<FJsonValueNumber>(X.Float);
		case EType::Bool: return MakeShared<FJsonValueBoolean>(X.Bool);
		case EType::String: return MakeShared<FJsonValueString>(X.String);
		case EType::Object: { const FFormKey K = FormOf(X.Object); return K.IsNull() ? MakeShared<FJsonValueNull>() : TSharedPtr<FJsonValue>(MakeShared<FJsonValueString>(FString::Printf(TEXT("%s|%06X"), *K.Plugin.ToString(), K.LocalId))); }
		case EType::Array: { TArray<TSharedPtr<FJsonValue>> A; if (X.Array) for (const SV& I : X.Array->Items) A.Add((*ToJson)(I)); return MakeShared<FJsonValueArray>(A); }
		case EType::Struct:
		{
			TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
			if (X.Struct && X.Struct->Def && X.Struct->Def->Pex) for (int32 i = 0; i < X.Struct->Def->Pex->Members.Num() && i < X.Struct->Members.Num(); ++i) O->SetField(X.Struct->Def->Pex->Members[i].Name.ToString(), (*ToJson)(X.Struct->Members[i]));
			return MakeShared<FJsonValueObject>(O);
		}
		default: return MakeShared<FJsonValueNull>();
		}
	};
	// JSON -> a value of a type (Int, Float, Bool, String, Var; a form type reads "Plugin|id" text).
	TSharedRef<TFunction<SV(const TSharedPtr<FJsonValue>&, FName)>> FromJson = MakeShared<TFunction<SV(const TSharedPtr<FJsonValue>&, FName)>>();
	*FromJson = [this](const TSharedPtr<FJsonValue>& J, FName Type) -> SV
	{
		if (!J || J->IsNull()) return VM->ConvertTo(SV(), Type);
		const FString T = Type.ToString();
		auto Plain = [&]() -> SV
		{
			switch (J->Type)
			{
			case EJson::Boolean: return SV::MakeBool(J->AsBool());
			case EJson::Number: { const double D = J->AsNumber(); return D == FMath::RoundToDouble(D) && FMath::Abs(D) < 2147483648.0 ? SV::MakeInt(int32(D)) : SV::MakeFloat(float(D)); }
			case EJson::String: return SV::MakeString(J->AsString());
			default: return SV();
			}
		};
		if (T.Equals(TEXT("Var"), ESearchCase::IgnoreCase) || Type.IsNone()) return Plain();
		if (T.Equals(TEXT("Int"), ESearchCase::IgnoreCase) || T.Equals(TEXT("Float"), ESearchCase::IgnoreCase) || T.Equals(TEXT("Bool"), ESearchCase::IgnoreCase) || T.Equals(TEXT("String"), ESearchCase::IgnoreCase)) return VM->ConvertTo(Plain(), Type);
		FString Plugin, Id;
		if (J->Type == EJson::String && J->AsString().Split(TEXT("|"), &Plugin, &Id))
		{
			const FFormKey K(FName(*Plugin), uint32(FCString::Strtoui64(*Id, nullptr, 16)));
			return FormValue(K, Type);
		}
		return SV();
	};
	auto StructFromJson = [this, FromJson](const TSharedPtr<FJsonValue>& J, const FString& StructName) -> SV
	{
		SV S = VM->NewStruct(FName(*StructName));
		const TSharedPtr<FJsonObject>* O = nullptr;
		if (S.IsNone() || !J || !J->TryGetObject(O) || !S.Struct->Def->Pex) return S;
		const TArray<FPexVariable>& Members = S.Struct->Def->Pex->Members;
		for (int32 i = 0; i < Members.Num() && i < S.Struct->Members.Num(); ++i)
		{
			for (const auto& F2 : (*O)->Values)
			{
				if (FString(F2.Key).Equals(Members[i].Name.ToString(), ESearchCase::IgnoreCase)) { S.Struct->Members[i] = (*FromJson)(F2.Value, Members[i].Type); break; }
			}
		}
		return S;
	};
	auto SetJson = [LoadJson, SaveJson, Locate](const FString& Path, const FString& Key, const TSharedPtr<FJsonValue>& Value)
	{
		TSharedPtr<FJsonObject> Root = LoadJson(Path);
		if (!Root) Root = MakeShared<FJsonObject>();
		FString Name;
		const TSharedPtr<FJsonObject> At = Locate(Root, Key, true, Name);
		if (!At || Name.IsEmpty()) return false;
		At->SetField(Name, Value);
		return SaveJson(Path, Root);
	};
	const TCHAR* J = TEXT("System:IO:JSON");
	struct FJsonKind { const TCHAR* Get; const TCHAR* Set; const TCHAR* GetArray; const TCHAR* SetArray; const TCHAR* Type; };
	static const FJsonKind Kinds[] = {
		{ TEXT("GetInt"), TEXT("SetInt"), TEXT("GetIntArray"), TEXT("SetIntArray"), TEXT("Int") },
		{ TEXT("GetUInt"), TEXT("SetUInt"), TEXT("GetUIntArray"), TEXT("SetUIntArray"), TEXT("Int") },
		{ TEXT("GetFloat"), TEXT("SetFloat"), TEXT("GetFloatArray"), TEXT("SetFloatArray"), TEXT("Float") },
		{ TEXT("GetBool"), TEXT("SetBool"), TEXT("GetBoolArray"), TEXT("SetBoolArray"), TEXT("Bool") },
		{ TEXT("GetString"), TEXT("SetString"), TEXT("GetStringArray"), TEXT("SetStringArray"), TEXT("String") },
		{ TEXT("GetVar"), TEXT("SetVar"), TEXT("GetVarArray"), TEXT("SetVarArray"), TEXT("Var") },
	};
	for (const FJsonKind& K : Kinds)
	{
		const FName Type(K.Type);
		const bool bUnsigned = FCString::Strstr(K.Get, TEXT("UInt")) != nullptr;
		const bool bDefault = Type != TEXT("Var");
		Reg(J, K.Get, [JsonField, FromJson, Str, Arg, Type, bDefault, bUnsigned](FNativeCall& C)
		{
			const TSharedPtr<FJsonValue> V2 = JsonField(Str(C, 0), Str(C, 1));
			if (!V2 || V2->IsNull()) { C.Result = bDefault ? Arg(C, 2) : SV(); return; }
			C.Result = bUnsigned && V2->Type == EJson::Number ? SV::MakeInt(int32(uint32(V2->AsNumber()))) : (*FromJson)(V2, Type);
		});
		Reg(J, K.Set, [SetJson, ToJson, Str, Arg, bUnsigned](FNativeCall& C)
		{
			const SV X = Arg(C, 2);
			C.Result = SV::MakeBool(SetJson(Str(C, 0), Str(C, 1), bUnsigned ? MakeShared<FJsonValueNumber>(double(uint32(X.AsInt()))) : (*ToJson)(X)));
		});
		Reg(J, K.GetArray, [JsonField, FromJson, Str, Type, bUnsigned](FNativeCall& C)
		{
			const TSharedPtr<FJsonValue> V2 = JsonField(Str(C, 0), Str(C, 1));
			const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
			if (!V2 || !V2->TryGetArray(Items)) { C.Result = SV(); return; }
			TSharedPtr<CEScript::FScriptArray> A = PclGameArray(Type);
			for (const TSharedPtr<FJsonValue>& I : *Items) if (A->Items.Num() < 128) A->Items.Add(bUnsigned && I->Type == EJson::Number ? SV::MakeInt(int32(uint32(I->AsNumber()))) : (*FromJson)(I, Type));
			C.Result = SV::MakeArray(A);
		});
		Reg(J, K.SetArray, [SetJson, ToJson, Str, Arg](FNativeCall& C) { C.Result = SV::MakeBool(SetJson(Str(C, 0), Str(C, 1), (*ToJson)(Arg(C, 2)))); });
	}
	Reg(J, TEXT("GetStruct"), [JsonField, StructFromJson, Str](FNativeCall& C) { C.Result = StructFromJson(JsonField(Str(C, 0), Str(C, 1)), Str(C, 2)); });
	Reg(J, TEXT("SetStruct"), [SetJson, ToJson, Str, Arg](FNativeCall& C) { C.Result = SV::MakeBool(SetJson(Str(C, 0), Str(C, 1), (*ToJson)(Arg(C, 2)))); });
	Reg(J, TEXT("GetStructArray"), [JsonField, StructFromJson, Str](FNativeCall& C)
	{
		const TSharedPtr<FJsonValue> V2 = JsonField(Str(C, 0), Str(C, 1));
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		if (!V2 || !V2->TryGetArray(Items)) { C.Result = SV(); return; }
		TSharedPtr<CEScript::FScriptArray> A = PclGameArray(FName(*Str(C, 2)));
		for (const TSharedPtr<FJsonValue>& I : *Items) if (A->Items.Num() < 128) A->Items.Add(StructFromJson(I, Str(C, 2)));
		C.Result = SV::MakeArray(A);
	});
	Reg(J, TEXT("SetStructArray"), [SetJson, ToJson, Str, Arg](FNativeCall& C) { C.Result = SV::MakeBool(SetJson(Str(C, 0), Str(C, 1), (*ToJson)(Arg(C, 2)))); });
	Reg(J, TEXT("Contains"), [JsonField, Str](FNativeCall& C) { C.Result = SV::MakeBool(JsonField(Str(C, 0), Str(C, 1)).IsValid()); });
	// Remove drops the key; Clear empties its value (an empty object for the whole file with "").
	Reg(J, TEXT("Remove"), [LoadJson, SaveJson, Locate, Str](FNativeCall& C)
	{
		TSharedPtr<FJsonObject> Root = LoadJson(Str(C, 0));
		FString Name;
		const TSharedPtr<FJsonObject> At = Locate(Root, Str(C, 1), false, Name);
		const bool bThere = At && At->HasField(Name);
		if (bThere) At->RemoveField(Name);
		C.Result = SV::MakeBool(bThere && SaveJson(Str(C, 0), Root));
	});
	Reg(J, TEXT("Clear"), [LoadJson, SaveJson, Locate, Str](FNativeCall& C)
	{
		if (Str(C, 1).IsEmpty()) { C.Result = SV::MakeBool(SaveJson(Str(C, 0), MakeShared<FJsonObject>())); return; }
		TSharedPtr<FJsonObject> Root = LoadJson(Str(C, 0));
		FString Name;
		const TSharedPtr<FJsonObject> At = Locate(Root, Str(C, 1), false, Name);
		const TSharedPtr<FJsonValue> Was = At ? At->TryGetField(Name) : nullptr;
		if (!Was) { C.Result = SV::MakeBool(false); return; }
		At->SetField(Name, Was->Type == EJson::Array ? TSharedPtr<FJsonValue>(MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>())) : Was->Type == EJson::Object ? TSharedPtr<FJsonValue>(MakeShared<FJsonValueObject>(MakeShared<FJsonObject>())) : MakeShared<FJsonValueNull>());
		C.Result = SV::MakeBool(SaveJson(Str(C, 0), Root));
	});

	// ================================================================ SaveVar: MemVar's values, kept in the save
	// Each namespace is a JSON object in PluginValues ("PCL.SaveVar <namespace>"): key -> {"t": type, "v": value},
	// arrays with their element type ("e").
	auto NsKey = [](const FString& Ns) { return TEXT("PCL.SaveVar ") + Ns.ToLower(); };
	auto LoadNs = [this, NsKey](const FString& Ns) -> TSharedPtr<FJsonObject>
	{
		const FString* Text = State ? State->PluginValues.Find(NsKey(Ns)) : nullptr;
		TSharedPtr<FJsonObject> O;
		if (Text) { const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(*Text); FJsonSerializer::Deserialize(Reader, O); }
		return O;
	};
	auto SaveNs = [this, NsKey](const FString& Ns, const TSharedPtr<FJsonObject>& O)
	{
		if (!State) return false;
		if (!O || O->Values.IsEmpty()) { State->PluginValues.Remove(NsKey(Ns)); return true; }
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(O.ToSharedRef(), Writer);
		State->PluginValues.Add(NsKey(Ns), Text);
		return true;
	};
	TSharedRef<TFunction<TSharedPtr<FJsonValue>(const SV&)>> Keep = MakeShared<TFunction<TSharedPtr<FJsonValue>(const SV&)>>();
	*Keep = [this, Keep](const SV& X) -> TSharedPtr<FJsonValue>
	{
		TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		switch (X.Type)
		{
		case EType::Int: O->SetStringField(TEXT("t"), TEXT("i")); O->SetNumberField(TEXT("v"), X.Int); break;
		case EType::Float: O->SetStringField(TEXT("t"), TEXT("f")); O->SetNumberField(TEXT("v"), X.Float); break;
		case EType::Bool: O->SetStringField(TEXT("t"), TEXT("b")); O->SetBoolField(TEXT("v"), X.Bool); break;
		case EType::String: O->SetStringField(TEXT("t"), TEXT("s")); O->SetStringField(TEXT("v"), X.String); break;
		case EType::Object:
		{
			const FFormKey K = FormOf(X.Object);
			if (K.IsNull()) return MakeShared<FJsonValueNull>();
			O->SetStringField(TEXT("t"), TEXT("o"));
			O->SetStringField(TEXT("v"), K.ToString());
			O->SetStringField(TEXT("c"), X.Object->Class ? X.Object->Class->Name.ToString() : FString(TEXT("Form")));
			break;
		}
		case EType::Array:
		{
			if (!X.Array) return MakeShared<FJsonValueNull>();
			TArray<TSharedPtr<FJsonValue>> A;
			for (const SV& I : X.Array->Items) A.Add((*Keep)(I));
			O->SetStringField(TEXT("t"), TEXT("a"));
			O->SetStringField(TEXT("e"), X.Array->ElementType.ToString());
			O->SetArrayField(TEXT("v"), A);
			break;
		}
		default: return MakeShared<FJsonValueNull>();
		}
		return MakeShared<FJsonValueObject>(O);
	};
	TSharedRef<TFunction<SV(const TSharedPtr<FJsonValue>&)>> Give = MakeShared<TFunction<SV(const TSharedPtr<FJsonValue>&)>>();
	*Give = [this, Give](const TSharedPtr<FJsonValue>& J2) -> SV
	{
		const TSharedPtr<FJsonObject>* O = nullptr;
		if (!J2 || !J2->TryGetObject(O)) return SV();
		const FString T = (*O)->GetStringField(TEXT("t"));
		if (T == TEXT("i")) return SV::MakeInt(int32((*O)->GetNumberField(TEXT("v"))));
		if (T == TEXT("f")) return SV::MakeFloat(float((*O)->GetNumberField(TEXT("v"))));
		if (T == TEXT("b")) return SV::MakeBool((*O)->GetBoolField(TEXT("v")));
		if (T == TEXT("s")) return SV::MakeString((*O)->GetStringField(TEXT("v")));
		if (T == TEXT("o")) return FormValue(CEData::ParseFormKey((*O)->GetStringField(TEXT("v"))), FName(*(*O)->GetStringField(TEXT("c"))));
		if (T == TEXT("a"))
		{
			TSharedPtr<CEScript::FScriptArray> A = PclGameArray(FName(*(*O)->GetStringField(TEXT("e"))));
			for (const TSharedPtr<FJsonValue>& I : (*O)->GetArrayField(TEXT("v"))) A->Items.Add((*Give)(I));
			return SV::MakeArray(A);
		}
		return SV();
	};
	const TCHAR* Sv = TEXT("System:SaveVar");
	auto FindKey = [](const TSharedPtr<FJsonObject>& O, const FString& Key) -> TSharedPtr<FJsonValue>
	{
		if (!O) return nullptr;
		for (const auto& P : O->Values) if (FString(P.Key).Equals(Key, ESearchCase::IgnoreCase)) return P.Value;
		return nullptr;
	};
	auto SetKey = [LoadNs, SaveNs, Keep](const FString& Ns, const FString& Key, const SV& Value)
	{
		if (Ns.IsEmpty() || Key.IsEmpty()) return false;
		TSharedPtr<FJsonObject> O = LoadNs(Ns);
		if (!O) O = MakeShared<FJsonObject>();
		O->SetField(Key.ToLower(), (*Keep)(Value));
		return SaveNs(Ns, O);
	};
	Reg(Sv, TEXT("SetValue"), [SetKey, Str, Arg](FNativeCall& C) { C.Result = SV::MakeBool(SetKey(Str(C, 0), Str(C, 1), Arg(C, 2))); });
	Reg(Sv, TEXT("SetArray"), [SetKey, Str, Arg](FNativeCall& C) { C.Result = SV::MakeBool(SetKey(Str(C, 0), Str(C, 1), Arg(C, 2))); });
	Reg(Sv, TEXT("GetValue"), [LoadNs, FindKey, Give, Str](FNativeCall& C) { C.Result = (*Give)(FindKey(LoadNs(Str(C, 0)), Str(C, 1))); });
	Reg(Sv, TEXT("GetArray"), [LoadNs, FindKey, Give, Str](FNativeCall& C) { const SV X = (*Give)(FindKey(LoadNs(Str(C, 0)), Str(C, 1))); C.Result = X.Type == EType::Array ? X : SV(); });
	Reg(Sv, TEXT("GetValueOrDefault"), [LoadNs, FindKey, Give, Str, Arg](FNativeCall& C) { const TSharedPtr<FJsonValue> Found = FindKey(LoadNs(Str(C, 0)), Str(C, 1)); C.Result = Found ? (*Give)(Found) : Arg(C, 2); });
	Reg(Sv, TEXT("ContainsKey"), [LoadNs, FindKey, Str](FNativeCall& C) { C.Result = SV::MakeBool(FindKey(LoadNs(Str(C, 0)), Str(C, 1)).IsValid()); });
	Reg(Sv, TEXT("ContainsNamespace"), [LoadNs, Str](FNativeCall& C) { C.Result = SV::MakeBool(LoadNs(Str(C, 0)).IsValid()); });
	Reg(Sv, TEXT("IsNamespaceValid"), [Str](FNativeCall& C) { const FString Ns = Str(C, 0); C.Result = SV::MakeBool(!Ns.IsEmpty() && !Ns.Contains(TEXT(" "))); });
	Reg(Sv, TEXT("Remove"), [LoadNs, SaveNs, Str](FNativeCall& C)
	{
		TSharedPtr<FJsonObject> O = LoadNs(Str(C, 0));
		const bool bThere = O && O->HasField(Str(C, 1).ToLower());
		if (bThere) { O->RemoveField(Str(C, 1).ToLower()); SaveNs(Str(C, 0), O); }
		C.Result = SV::MakeBool(bThere);
	});
	Reg(Sv, TEXT("Clear"), [this, NsKey, Str](FNativeCall& C) { C.Result = SV::MakeBool(State && State->PluginValues.Remove(NsKey(Str(C, 0))) > 0); });
	Reg(Sv, TEXT("GetNamespaces"), [this](FNativeCall& C)
	{
		TArray<FString> Out;
		if (State) for (const TPair<FString, FString>& P : State->PluginValues) if (P.Key.StartsWith(TEXT("PCL.SaveVar "))) Out.Add(P.Key.RightChop(12));
		C.Result = PclGameStrings(Out);
	});
	Reg(Sv, TEXT("GetKeys"), [LoadNs, Str](FNativeCall& C) { TArray<FString> Out; if (const TSharedPtr<FJsonObject> O = LoadNs(Str(C, 0))) for (const auto& P : O->Values) Out.Add(FString(P.Key)); C.Result = PclGameStrings(Out); });
	Reg(Sv, TEXT("GetValues"), [LoadNs, Give, Str](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = PclGameArray(TEXT("Var"));
		if (const TSharedPtr<FJsonObject> O = LoadNs(Str(C, 0))) for (const auto& P : O->Values) A->Items.Add((*Give)(P.Value));
		C.Result = SV::MakeArray(A);
	});
	Reg(Sv, TEXT("GetPairs"), [LoadNs, Give, Str, Struct, Set](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = PclGameArray(TEXT("System:Pairs#Pair"));
		if (const TSharedPtr<FJsonObject> O = LoadNs(Str(C, 0)))
		{
			for (const auto& P : O->Values) A->Items.Add(Struct(TEXT("System:Pairs#Pair"), [&](SV& S) { Set(S, TEXT("Name"), SV::MakeString(FString(P.Key))); Set(S, TEXT("value"), (*Give)(P.Value)); }));
		}
		C.Result = SV::MakeArray(A);
	});
	Reg(Sv, TEXT("SetPairs"), [SetKey, ArrayArg, Str, Get](FNativeCall& C)
	{
		bool bAll = ArrayArg(C, 1).IsValid();
		if (const TSharedPtr<CEScript::FScriptArray> A = ArrayArg(C, 1)) for (const SV& P : A->Items) bAll &= SetKey(Str(C, 0), Get(P, TEXT("Name")).AsString(), Get(P, TEXT("value")));
		C.Result = SV::MakeBool(bAll);
	});
}
