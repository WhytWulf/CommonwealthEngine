// SPDX-License-Identifier: MIT
// Garden of Eden's utilities, from its published declarations: strings, bits and colours, forms (flags, editor IDs,
// plugins), form lists, outfits, leveled lists, static collections, text files, reference searches and arrays.
// - Outfit edits are laid over the outfit's record (FCEFieldEdits), so actors dressed from it afterwards wear them.
// - Files are read from the setup's saved data first (where GoE's writes go), then the game's data folder; paths are
//   relative to Data, never outside it.
// - Engine internals (memory addresses, relocation IDs, change flags) have no meaning here: an address is the form's
//   game id in hex (GetFormByMemoryAddress takes it back), relocation lookups give 0, change flags none.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ActorRecords.h"
#include "CEData/DataVfs.h"
#include "CEData/RecordData.h"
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

	SV GoeUtilArray(FName Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		A->Items = MoveTemp(Items);
		if (A->Items.Num() > 128) A->Items.SetNum(128);
		return SV::MakeArray(A);
	}
	FString GoeSigText(uint32 T)
	{
		FString S;
		for (int32 b = 0; b < 4; ++b) S.AppendChar(TCHAR((T >> (8 * b)) & 0xFF));
		return S;
	}
	uint32 GoeSigOf(const FString& S)
	{
		const FString U = S.ToUpper();
		if (U.Len() != 4) return 0;
		uint32 T = 0;
		for (int32 b = 0; b < 4; ++b) T |= uint32(uint8(U[b])) << (8 * b);
		return T;
	}
	/** A data-relative path, cleaned: no drive, no "..". Empty if it would leave Data. */
	FString GoeDataPath(const FString& Name, const FString& Folder)
	{
		FString P = Folder.IsEmpty() ? Name : FPaths::Combine(Folder, Name);
		P.ReplaceInline(TEXT("\\"), TEXT("/"));
		while (P.StartsWith(TEXT("/"))) P.RightChopInline(1);
		if (P.StartsWith(TEXT("Data/"), ESearchCase::IgnoreCase)) P.RightChopInline(5);
		if (P.Contains(TEXT(":")) || P.Contains(TEXT(".."))) return FString();
		return P;
	}
}

void UCEScriptSubsystem::RegisterGoeUtilityNatives()
{
	FScriptVM& V = *VM;
	auto Reg = [&V](const TCHAR* Name, FNativeFunction Fn)
	{
		for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, Name, Fn);
	};
	auto Int = [](const FNativeCall& C, int32 i, int32 Default = 0) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default = 0.f) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default = false) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Items = [](const FNativeCall& C, int32 i) -> TArray<SV>
	{
		if (C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Array && C.Args[i].Array) return C.Args[i].Array->Items;
		return {};
	};
	auto FormsArg = [this, Items](const FNativeCall& C, int32 i)
	{
		TArray<FFormKey> Out;
		for (const SV& X : Items(C, i)) if (X.Type == EType::Object) { const FFormKey K = FormOf(X.Object); if (!K.IsNull()) Out.Add(K); }
		return Out;
	};
	auto Forms = [this](const TArray<FFormKey>& In, FName Type) { TArray<SV> Out; for (const FFormKey& K : In) Out.Add(FormValue(K, Type)); return GoeUtilArray(Type, MoveTemp(Out)); };
	auto S = [](const FString& X) { return SV::MakeString(X); };

	// ---------------------------------------------------------------- Strings
	auto LastDigits = [](const FString& Src)
	{
		int32 End = Src.Len();
		while (End > 0 && !FChar::IsDigit(Src[End - 1])) --End;
		int32 Start = End;
		while (Start > 0 && FChar::IsDigit(Src[Start - 1])) --Start;
		return Src.Mid(Start, End - Start);
	};
	Reg(TEXT("ExtractLastDigits"), [Str, LastDigits](FNativeCall& C)
	{
		// Only digits ending the text count.
		const FString Src = Str(C, 0);
		int32 Start = Src.Len();
		while (Start > 0 && FChar::IsDigit(Src[Start - 1])) --Start;
		C.Result = SV::MakeString(Src.Mid(Start));
	});
	Reg(TEXT("ExtractLastOccuranceOfDigits"), [Str, LastDigits](FNativeCall& C) { C.Result = SV::MakeString(LastDigits(Str(C, 0))); });
	Reg(TEXT("ExtractLastQuotedText"), [Str](FNativeCall& C)
	{
		const FString Src = Str(C, 0);
		const int32 Close = Src.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
		const int32 Open = Close > 0 ? Src.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromEnd, Close) : INDEX_NONE;
		C.Result = SV::MakeString(Open >= 0 ? Src.Mid(Open + 1, Close - Open - 1) : FString());
	});
	Reg(TEXT("EraseStr"), [Str, Int](FNativeCall& C)
	{
		const FString Src = Str(C, 0);
		const int32 From = FMath::Clamp(Int(C, 1), 0, Src.Len()), To = FMath::Clamp(Int(C, 2), From, Src.Len());
		C.Result = SV::MakeString(Src.Left(From) + Src.Mid(To));
	});
	Reg(TEXT("CapitalizeStr"), [Str](FNativeCall& C)
	{
		FString Src = Str(C, 0);
		bool bStart = true;
		for (TCHAR& Ch : Src) { if (FChar::IsAlpha(Ch)) { if (bStart) Ch = FChar::ToUpper(Ch); bStart = false; } else if (FChar::IsWhitespace(Ch)) bStart = true; }
		C.Result = SV::MakeString(Src);
	});
	Reg(TEXT("ToUpperStr"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).ToUpper()); });
	Reg(TEXT("ToLowerStr"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).ToLower()); });
	Reg(TEXT("ReplaceStr"), [Str](FNativeCall& C) { const FString From = Str(C, 1); C.Result = SV::MakeString(From.IsEmpty() ? Str(C, 0) : Str(C, 0).Replace(*From, *Str(C, 2), ESearchCase::CaseSensitive)); });
	Reg(TEXT("SubStr"), [Str, Int](FNativeCall& C) { const int32 Len = Int(C, 2); C.Result = SV::MakeString(Len > 0 ? Str(C, 0).Mid(FMath::Max(0, Int(C, 1)), Len) : Str(C, 0).Mid(FMath::Max(0, Int(C, 1)))); });
	Reg(TEXT("StrFind"), [Str, Int, Bool](FNativeCall& C)
	{
		C.Result = SV::MakeInt(Str(C, 0).Find(Str(C, 1), Bool(C, 3) ? ESearchCase::CaseSensitive : ESearchCase::IgnoreCase, ESearchDir::FromStart, FMath::Max(0, Int(C, 2))));
	});
	Reg(TEXT("StrLength"), [Str](FNativeCall& C) { C.Result = SV::MakeInt(Str(C, 0).Len()); });
	Reg(TEXT("IntToHex"), [Int, Bool](FNativeCall& C) { C.Result = SV::MakeString(FString::Printf(TEXT("%s%08X"), Bool(C, 1) ? TEXT("0x") : TEXT(""), uint32(Int(C, 0)))); });
	Reg(TEXT("HexFormIDToInt"), [Str](FNativeCall& C)
	{
		FString H = Str(C, 0).TrimStartAndEnd();
		if (H.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) H.RightChopInline(2);
		C.Result = SV::MakeInt(int32(uint32(FCString::Strtoui64(*H, nullptr, 16))));
	});
	Reg(TEXT("GetWordsInStringAsArray"), [Str](FNativeCall& C)
	{
		TArray<FString> Parts;
		Str(C, 0).ParseIntoArrayWS(Parts);
		TArray<SV> Out;
		for (const FString& P : Parts) Out.Add(SV::MakeString(P));
		C.Result = GoeUtilArray(TEXT("String"), MoveTemp(Out));
	});
	Reg(TEXT("GetCommaDelimitedStringAsArray"), [Str](FNativeCall& C)
	{
		TArray<FString> Parts;
		Str(C, 0).ParseIntoArray(Parts, TEXT(","), true);
		TArray<SV> Out;
		for (const FString& P : Parts) Out.Add(SV::MakeString(P.TrimStartAndEnd()));
		C.Result = GoeUtilArray(TEXT("String"), MoveTemp(Out));
	});

	// ---------------------------------------------------------------- Numbers
	Reg(TEXT("SetBit"), [Int](FNativeCall& C) { const int32 B = Int(C, 1); C.Result = SV::MakeInt(B >= 0 && B < 32 ? int32(uint32(Int(C, 0)) | (1u << B)) : Int(C, 0)); });
	Reg(TEXT("UnsetBit"), [Int](FNativeCall& C) { const int32 B = Int(C, 1); C.Result = SV::MakeInt(B >= 0 && B < 32 ? int32(uint32(Int(C, 0)) & ~(1u << B)) : Int(C, 0)); });
	Reg(TEXT("BitwiseAnd"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(Int(C, 0) & Int(C, 1)); });
	Reg(TEXT("BitwiseOr"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(Int(C, 0) | Int(C, 1)); });
	Reg(TEXT("BitwiseXor"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(Int(C, 0) ^ Int(C, 1)); });
	Reg(TEXT("BitwiseNot"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(~Int(C, 0)); });
	Reg(TEXT("BitwiseLeftShift"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(Int(C, 0)) << FMath::Clamp(Int(C, 1), 0, 31))); });
	Reg(TEXT("BitwiseRightShift"), [Int](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(Int(C, 0)) >> FMath::Clamp(Int(C, 1), 0, 31))); });
	Reg(TEXT("RGBToInt"), [Int](FNativeCall& C) { C.Result = SV::MakeInt((FMath::Clamp(Int(C, 0), 0, 255) << 16) | (FMath::Clamp(Int(C, 1), 0, 255) << 8) | FMath::Clamp(Int(C, 2), 0, 255)); });
	Reg(TEXT("IntToRGB"), [Int](FNativeCall& C)
	{
		const int32 X = Int(C, 0);
		C.Result = GoeUtilArray(TEXT("Int"), { SV::MakeInt((X >> 16) & 0xFF), SV::MakeInt((X >> 8) & 0xFF), SV::MakeInt(X & 0xFF) });
	});
	Reg(TEXT("GetRandomIntFromArray"), [Items, Int](FNativeCall& C) { const TArray<SV> A = Items(C, 0); C.Result = A.IsEmpty() ? SV::MakeInt(Int(C, 1)) : SV::MakeInt(A[FMath::RandRange(0, A.Num() - 1)].AsInt()); });
	Reg(TEXT("GetRandomFloatFromArray"), [Items, Float](FNativeCall& C) { const TArray<SV> A = Items(C, 0); C.Result = A.IsEmpty() ? SV::MakeFloat(Float(C, 1)) : SV::MakeFloat(A[FMath::RandRange(0, A.Num() - 1)].AsFloat()); });

	// ---------------------------------------------------------------- Forms
	auto EditorId = [this](const FFormKey& K) { FRecordData R; return ReadRecord(K, R) ? R.GetString(Tag("EDID")) : FString(); };
	Reg(TEXT("IsPlayer"), [this](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); C.Result = SV::MakeBool(!K.IsNull() && (IsPlayerReference(K) || K == ReferenceBase(PlayerReference()))); });
	Reg(TEXT("IsInitialized"), [this](FNativeCall& C) { FRecordData R; C.Result = SV::MakeBool(ReadRecord(ArgForm(C, 0), R) || IsPlayerReference(ArgForm(C, 0))); });
	Reg(TEXT("IsNullptrForm"), [this](FNativeCall& C) { C.Result = SV::MakeBool(ArgForm(C, 0).IsNull()); });
	Reg(TEXT("GetFormEditorID"), [this, EditorId](FNativeCall& C) { C.Result = SV::MakeString(EditorId(ArgForm(C, 0))); });
	Reg(TEXT("GetFormTypeAsString"), [this](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); C.Result = SV::MakeString(K.IsNull() ? FString() : IsPlayerReference(K) ? TEXT("ACHR") : GoeSigText(FormType(K))); });
	Reg(TEXT("LookupPluginNameByForm"), [this](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); C.Result = SV::MakeString(K.IsNull() ? FString() : K.Plugin.ToString()); });
	auto LastPlugin = [this](const FFormKey& K)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || K.IsNull()) return FString();
		const TArray<FRecordData> All = Data->GetDatabase().ReadAllVersions(K);
		return All.Num() ? All.Last().Plugin.ToString() : K.Plugin.ToString();
	};
	Reg(TEXT("GetLastOverridePluginFile"), [this, LastPlugin](FNativeCall& C) { C.Result = SV::MakeString(LastPlugin(ArgForm(C, 0))); });
	Reg(TEXT("GetLeveledListOverrideName"), [this, LastPlugin](FNativeCall& C) { C.Result = SV::MakeString(LastPlugin(ArgForm(C, 0))); });
	// Record flags (persistent 0x400, initially disabled 0x800...), with those scripts set.
	TSharedRef<TMap<FFormKey, uint32>> FlagsSet = MakeShared<TMap<FFormKey, uint32>>(), FlagsCleared = MakeShared<TMap<FFormKey, uint32>>();
	auto Flags = [this, FlagsSet, FlagsCleared](const FFormKey& K)
	{
		FRecordData R;
		uint32 F = ReadRecord(K, R) ? R.Flags : 0;
		if (const uint32* X = FlagsSet->Find(K)) F |= *X;
		if (const uint32* X = FlagsCleared->Find(K)) F &= ~*X;
		return F;
	};
	Reg(TEXT("GetFormFlagsAsInt"), [this, Flags](FNativeCall& C) { C.Result = SV::MakeInt(int32(Flags(ArgForm(C, 0)))); });
	Reg(TEXT("GetFormFlagsAsHex"), [this, Flags](FNativeCall& C) { C.Result = SV::MakeString(FString::Printf(TEXT("0x%08X"), Flags(ArgForm(C, 0)))); });
	Reg(TEXT("GetIsFormFlagSet"), [this, Flags, Int](FNativeCall& C) { C.Result = SV::MakeBool((Flags(ArgForm(C, 0)) & uint32(Int(C, 1))) != 0); });
	Reg(TEXT("SetFormFlag"), [this, Bool, Int, FlagsSet, FlagsCleared](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		const uint32 F = uint32(Int(C, 2));
		if (K.IsNull() || !F) { C.Result = SV::MakeBool(false); return; }
		if (Bool(C, 1)) { FlagsSet->FindOrAdd(K) |= F; if (uint32* X = FlagsCleared->Find(K)) *X &= ~F; }
		else { FlagsCleared->FindOrAdd(K) |= F; if (uint32* X = FlagsSet->Find(K)) *X &= ~F; }
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("GetChangeFlagsAsInt"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	Reg(TEXT("GetChangeFlagsAsHex"), [](FNativeCall& C) { C.Result = SV::MakeString(TEXT("0x00000000")); });
	Reg(TEXT("GetIsChangeFlagSet"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("SetChangeFlag"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	auto FormOfHex = [this](const FString& In)
	{
		FString H = In.TrimStartAndEnd();
		if (H.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) H.RightChopInline(2);
		const SV F = FormValueOfFullId(uint32(FCString::Strtoui64(*H, nullptr, 16)), TEXT("Form"));
		return F.Type == EType::Object ? FormOf(F.Object) : FFormKey();
	};
	Reg(TEXT("IsPersistent"), [this, Str, Bool, FormOfHex](FNativeCall& C)
	{
		// Editor persistence is the record's flag (0x400); refs the engine keeps for scripts count as promoted.
		const FFormKey K = FormOfHex(Str(C, 0));
		FRecordData R;
		const bool bEditor = ReadRecord(K, R) && (R.Flags & 0x400) != 0;
		const bool bPromoted = !K.IsNull() && State && (State->Created.Contains(K) || State->InContainer.Contains(K));
		const bool bWantEditor = Bool(C, 1), bWantPromoted = Bool(C, 2), bAll = Bool(C, 3);
		if (!bWantEditor && !bWantPromoted) { C.Result = SV::MakeBool(bEditor || bPromoted); return; }
		C.Result = SV::MakeBool(bAll ? (!bWantEditor || bEditor) && (!bWantPromoted || bPromoted) : (bWantEditor && bEditor) || (bWantPromoted && bPromoted));
	});
	Reg(TEXT("ForceEvaluatePersistence"), [this, Str, FormOfHex](FNativeCall& C) { C.Result = SV::MakeBool(!FormOfHex(Str(C, 0)).IsNull()); });
	Reg(TEXT("SetEditorPersistence"), [this, Str, FormOfHex](FNativeCall& C) { C.Result = SV::MakeBool(!FormOfHex(Str(C, 0)).IsNull()); });
	Reg(TEXT("GetMemoryAddress"), [this](FNativeCall& C) { const FFormKey K = ArgForm(C, 0); C.Result = SV::MakeString(K.IsNull() ? FString() : FString::Printf(TEXT("0x%08X"), uint32(FullFormIdOf(C.Args[0])))); });
	Reg(TEXT("GetFormByMemoryAddress"), [this, Str](FNativeCall& C)
	{
		FString H = Str(C, 0);
		if (H.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) H.RightChopInline(2);
		C.Result = FormValueOfFullId(uint32(FCString::Strtoui64(*H, nullptr, 16)), TEXT("Form"));
	});
	Reg(TEXT("GetRelocationIDToOffset"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	Reg(TEXT("GetRelocationIDToOffsetAsString"), [](FNativeCall& C) { C.Result = SV::MakeString(FString()); });
	Reg(TEXT("ConvertOffsetToRelocationID"), [](FNativeCall& C) { C.Result = SV::MakeString(FString()); });
	Reg(TEXT("LogRelocationIDToOffsetAsString"), [](FNativeCall&) {});
	Reg(TEXT("IsHeadingMarker"), [this, EditorId](FNativeCall& C) { C.Result = SV::MakeBool(EditorId(ReferenceBase(ArgForm(C, 0)).IsNull() ? ArgForm(C, 0) : ReferenceBase(ArgForm(C, 0))).Contains(TEXT("MarkerHeading"))); });
	Reg(TEXT("IsHeadtrackMarker"), [this, EditorId](FNativeCall& C) { C.Result = SV::MakeBool(EditorId(ReferenceBase(ArgForm(C, 0)).IsNull() ? ArgForm(C, 0) : ReferenceBase(ArgForm(C, 0))).Contains(TEXT("Headtrack"))); });
	auto Forward = [this](const TCHAR* Class, const TCHAR* Function)
	{
		return [this, Class, Function](FNativeCall& C) { C.Result = CallNativeOn(Class, Function, SV(), TArray<SV>(C.Args)); };
	};
	Reg(TEXT("GetFormByEditorID"), Forward(TEXT("Lighthouse"), TEXT("GetFormByEditorID")));
	Reg(TEXT("AddKeywordToForm"), Forward(TEXT("LL_FourPlay"), TEXT("AddKeywordToForm")));
	Reg(TEXT("RemoveKeywordFromForm"), Forward(TEXT("LL_FourPlay"), TEXT("DelKeywordFromForm")));
	Reg(TEXT("GetINISetting"), [this, Str](FNativeCall& C) { C.Result = CallNativeOn(TEXT("Utility"), TEXT("GetINIString"), SV(), { SV::MakeString(Str(C, 0)) }); });
	// Forms of a type whose name is the one given.
	auto ByName = [this, Str, Forms](uint32 T, const TCHAR* Type)
	{
		const FName TypeName = Type;
		return [this, Str, Forms, T, TypeName](FNativeCall& C)
		{
			const TSharedPtr<const FCEGameData> Data = GameData();
			const FString Want = Str(C, 0);
			TArray<FFormKey> Out;
			if (Data && !Want.IsEmpty())
			{
				for (const FFormKey& K : Data->GetDatabase().GetFormsOfType(T))
				{
					if (Data->GetDisplayName(K).Equals(Want, ESearchCase::IgnoreCase)) Out.Add(K);
					if (Out.Num() >= 128) break;
				}
			}
			C.Result = Forms(Out, TypeName);
		};
	};
	Reg(TEXT("GetKeywordsByFullName"), ByName(Tag("KYWD"), TEXT("Keyword")));
	Reg(TEXT("GetQuestsByFullName"), ByName(Tag("QUST"), TEXT("Quest")));
	Reg(TEXT("GetFormListsByFullName"), ByName(Tag("FLST"), TEXT("FormList")));
	Reg(TEXT("GetActorBasesByFullName"), ByName(Tag("NPC_"), TEXT("ActorBase")));
	Reg(TEXT("GetHeadPartsByFullName"), ByName(Tag("HDPT"), TEXT("HeadPart")));

	// ---------------------------------------------------------------- Form lists
	Reg(TEXT("ReturnFormListAsArray"), [this, Forms](FNativeCall& C) { C.Result = Forms(GetListContents(ArgForm(C, 0)), TEXT("Form")); });
	Reg(TEXT("NumScriptAddedForms"), [this](FNativeCall& C) { const TArray<FFormKey>* A = State ? State->ListAdded.Find(ArgForm(C, 0)) : nullptr; C.Result = SV::MakeInt(A ? A->Num() : 0); });
	Reg(TEXT("AddFormsToFormList"), [this, FormsArg](FNativeCall& C)
	{
		const FFormKey List = ArgForm(C, 0);
		const TArray<FFormKey> Add = FormsArg(C, 1);
		if (List.IsNull() || Add.IsEmpty() || !State) { C.Result = SV::MakeBool(false); return; }
		for (const FFormKey& K : Add) State->ListAdded.FindOrAdd(List).AddUnique(K);
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("MergeFormLists"), [this, FormsArg, Bool](FNativeCall& C)
	{
		const FFormKey List = ArgForm(C, 0);
		if (List.IsNull() || !State) { C.Result = SV::MakeBool(false); return; }
		const bool bAdded = Bool(C, 2);
		for (const FFormKey& Other : FormsArg(C, 1))
		{
			TArray<FFormKey> From = GetListContents(Other);
			if (!bAdded) if (const TArray<FFormKey>* A = State->ListAdded.Find(Other)) for (const FFormKey& K : *A) From.Remove(K);
			for (const FFormKey& K : From) if (K != List) State->ListAdded.FindOrAdd(List).AddUnique(K);
		}
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("GetFormListRefIDs"), [this](FNativeCall& C)
	{
		TArray<SV> Out;
		for (const FFormKey& K : GetListContents(ArgForm(C, 0))) Out.Add(SV::MakeInt(FullFormIdOf(FormValue(K, TEXT("Form")))));
		C.Result = GoeUtilArray(TEXT("Int"), MoveTemp(Out));
	});
	Reg(TEXT("GetFormListReferences"), [this, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		for (const FFormKey& K : GetListContents(ArgForm(C, 0))) if (!ReferenceBase(K).IsNull() || IsPlayerReference(K)) Out.Add(K);
		C.Result = Forms(Out, TEXT("ObjectReference"));
	});
	Reg(TEXT("GetFormListFullName"), [this](FNativeCall& C) { const TSharedPtr<const FCEGameData> Data = GameData(); C.Result = SV::MakeString(Data ? Data->GetDisplayName(ArgForm(C, 0)) : FString()); });

	// ---------------------------------------------------------------- Outfits (laid over the record)
	auto OutfitItems = [this](const FFormKey& Outfit)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		if (ReadRecord(Outfit, R)) CEData::DecodeOutfit(R, Out);
		return Out;
	};
	auto SetOutfit = [this](const FFormKey& Outfit, const TArray<FFormKey>& Parts)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return false;
		Data->GetFieldEdits().SetForms(Outfit, Tag("INAM"), Parts);
		RecordCache.Remove(Outfit);
		return true;
	};
	Reg(TEXT("GetOutfitForms"), [this, OutfitItems, Forms](FNativeCall& C) { C.Result = Forms(OutfitItems(ArgForm(C, 0)), TEXT("Form")); });
	Reg(TEXT("AddToOutfitForms"), [this, OutfitItems, SetOutfit](FNativeCall& C)
	{
		const FFormKey O = ArgForm(C, 0), Add = ArgForm(C, 1);
		TArray<FFormKey> Parts = OutfitItems(O);
		if (O.IsNull() || Add.IsNull() || FormType(O) != Tag("OTFT") || Parts.Contains(Add)) { C.Result = SV::MakeBool(false); return; }
		Parts.Add(Add);
		C.Result = SV::MakeBool(SetOutfit(O, Parts));
	});
	Reg(TEXT("RemoveOutfitForm"), [this, OutfitItems, SetOutfit](FNativeCall& C)
	{
		const FFormKey O = ArgForm(C, 0);
		TArray<FFormKey> Parts = OutfitItems(O);
		C.Result = SV::MakeBool(Parts.Remove(ArgForm(C, 1)) > 0 && SetOutfit(O, Parts));
	});
	Reg(TEXT("RemoveNthOutfitForm"), [this, OutfitItems, SetOutfit, Int](FNativeCall& C)
	{
		const FFormKey O = ArgForm(C, 0);
		TArray<FFormKey> Parts = OutfitItems(O);
		const int32 i = Int(C, 1, -1);
		if (!Parts.IsValidIndex(i)) { C.Result = SV::MakeBool(false); return; }
		Parts.RemoveAt(i);
		C.Result = SV::MakeBool(SetOutfit(O, Parts));
	});
	Reg(TEXT("RemoveAllOutfitForms"), [this, SetOutfit](FNativeCall& C) { const FFormKey O = ArgForm(C, 0); C.Result = SV::MakeBool(FormType(O) == Tag("OTFT") && SetOutfit(O, {})); });

	// ---------------------------------------------------------------- Leveled lists (with script additions)
	auto Leveled = [this](const FFormKey& List)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		FLeveledList L;
		if (ReadRecord(List, R) && CEData::DecodeLeveledList(R, L)) for (const FLeveledList::FEntry& E : L.Entries) Out.Add(E.Form);
		if (State) if (const TArray<FCELeveledInjections::FEntry>* A = State->LeveledAdded.Find(List)) for (const FCELeveledInjections::FEntry& E : *A) Out.Add(E.Form);
		return Out;
	};
	Reg(TEXT("GetLeveledListForms"), [this, Leveled, Forms](FNativeCall& C) { C.Result = Forms(Leveled(ArgForm(C, 0)), TEXT("Form")); });
	Reg(TEXT("GetLeveledListSize"), [this, Leveled](FNativeCall& C) { C.Result = SV::MakeInt(Leveled(ArgForm(C, 0)).Num()); });
	Reg(TEXT("GetLeveledListFormByIndex"), [this, Leveled, Int](FNativeCall& C) { const TArray<FFormKey> L = Leveled(ArgForm(C, 0)); const int32 i = Int(C, 1, -1); C.Result = L.IsValidIndex(i) ? FormValue(L[i], TEXT("Form")) : SV(); });
	Reg(TEXT("GetLeveledListFormIndex"), [this, Leveled](FNativeCall& C) { C.Result = SV::MakeInt(Leveled(ArgForm(C, 0)).IndexOfByKey(ArgForm(C, 1))); });
	Reg(TEXT("HasLeveledListForm"), [this, Leveled](FNativeCall& C) { C.Result = SV::MakeBool(Leveled(ArgForm(C, 0)).Contains(ArgForm(C, 1))); });
	Reg(TEXT("GetStaticCollectionForms"), [this, Forms](FNativeCall& C)
	{
		// SCOL: each part's ONAM (its static), followed by its placements.
		TArray<FFormKey> Out;
		FRecordData R;
		if (ReadRecord(ArgForm(C, 0), R) && R.Type == Tag("SCOL"))
		{
			for (int32 i = 0; i < R.Count(Tag("ONAM")); ++i) { uint32 Id = 0; if (R.Read(Tag("ONAM"), 0, Id, i) && Id) Out.AddUnique(R.ResolveFormId(Id)); }
		}
		C.Result = Forms(Out, TEXT("Form"));
	});

	// ---------------------------------------------------------------- Arrays
	Reg(TEXT("RemovePlayerFromArray"), [this, FormsArg, Forms](FNativeCall& C)
	{
		TArray<FFormKey> In = FormsArg(C, 0);
		In.RemoveAll([this](const FFormKey& K) { return IsPlayerReference(K); });
		C.Result = Forms(In, TEXT("ObjectReference"));
	});
	Reg(TEXT("GetMatchingElementCount"), [this, FormsArg](FNativeCall& C)
	{
		const TArray<FFormKey> A = FormsArg(C, 0), B = FormsArg(C, 1);
		int32 N = 0;
		for (const FFormKey& K : A) N += B.Contains(K);
		C.Result = SV::MakeInt(N);
	});
	// "Sorting" keeps the elements that pass (reversed: those that don't), in their order.
	Reg(TEXT("SortFormsByForms"), [this, FormsArg, Forms, Bool](FNativeCall& C)
	{
		const TArray<FFormKey> Src = FormsArg(C, 0), Want = FormsArg(C, 1);
		const bool bRev = Bool(C, 2);
		TArray<FFormKey> Out;
		for (const FFormKey& K : Src) if (Want.Contains(K) != bRev) Out.Add(K);
		C.Result = Forms(Out, TEXT("Form"));
	});
	Reg(TEXT("SortFormsBySourcePlugins"), [this, FormsArg, Forms, Items, Bool](FNativeCall& C)
	{
		TSet<FString> Plugins;
		for (const SV& P : Items(C, 1)) Plugins.Add(P.AsString().ToLower());
		const bool bRev = Bool(C, 2);
		TArray<FFormKey> Out;
		for (const FFormKey& K : FormsArg(C, 0)) if (Plugins.Contains(K.Plugin.ToString().ToLower()) != bRev) Out.Add(K);
		C.Result = Forms(Out, TEXT("Form"));
	});
	auto RefName = [this](const FFormKey& R)
	{
		const SV N = CallNativeOn(TEXT("ObjectReference"), TEXT("GetDisplayName"), FormValue(R, TEXT("ObjectReference")), {});
		return N.AsString();
	};
	Reg(TEXT("SortRefsByName"), [this, FormsArg, Forms, Str, Bool, RefName](FNativeCall& C)
	{
		const FString Want = Str(C, 1);
		const bool bExact = Bool(C, 2), bRev = Bool(C, 3);
		TArray<FFormKey> Out;
		for (const FFormKey& K : FormsArg(C, 0))
		{
			const FString N = RefName(K);
			if ((bExact ? N.Equals(Want, ESearchCase::IgnoreCase) : N.Contains(Want)) != bRev) Out.Add(K);
		}
		C.Result = Forms(Out, TEXT("ObjectReference"));
	});
	Reg(TEXT("SortRefsByDeleted"), [this, FormsArg, Forms, Bool](FNativeCall& C)
	{
		const bool bRemoveDeleted = Bool(C, 1);
		TArray<FFormKey> Out;
		for (const FFormKey& K : FormsArg(C, 0))
		{
			const bool bDeleted = CallNativeOn(TEXT("ObjectReference"), TEXT("IsDeleted"), FormValue(K, TEXT("ObjectReference")), {}).AsBool();
			if (bDeleted != bRemoveDeleted) Out.Add(K);
		}
		C.Result = Forms(Out, TEXT("ObjectReference"));
	});
	Reg(TEXT("SortReferencesByIsInSameSpace"), [this, FormsArg, Forms, Bool](FNativeCall& C)
	{
		const FFormKey With = ArgForm(C, 1);
		const bool bSame = Bool(C, 2, true);
		auto Space = [this](const FFormKey& R) { const FFormKey Cell = CurrentCellOf(R); const TSharedPtr<const FCEGameData> D = GameData(); const FFormKey W = D ? D->GetDatabase().GetCellWorld(Cell) : FFormKey(); return W.IsNull() ? Cell : W; };
		const FFormKey Mine = Space(With);
		TArray<FFormKey> Out;
		for (const FFormKey& K : FormsArg(C, 0)) if ((Space(K) == Mine) == bSame) Out.Add(K);
		C.Result = Forms(Out, TEXT("ObjectReference"));
	});
	Reg(TEXT("GetHostileCount"), [this, FormsArg](FNativeCall& C)
	{
		const SV Player = FormValue(PlayerReference(), TEXT("Actor"));
		int32 N = 0;
		for (const FFormKey& K : FormsArg(C, 0)) N += CallNativeOn(TEXT("Actor"), TEXT("IsHostileToActor"), FormValue(K, TEXT("Actor")), { Player }).AsBool();
		C.Result = SV::MakeInt(N);
	});
	Reg(TEXT("EvaluatePackageForAll"), [this, FormsArg, Bool](FNativeCall& C)
	{
		int32 N = 0;
		for (const FFormKey& K : FormsArg(C, 0)) { CallNativeOn(TEXT("Actor"), TEXT("EvaluatePackage"), FormValue(K, TEXT("Actor")), { SV::MakeBool(Bool(C, 1)) }); ++N; }
		C.Result = SV::MakeInt(N);
	});
	Reg(TEXT("AddRefsToRefColl"), [this, Items](FNativeCall& C)
	{
		const SV Coll = C.Args.IsValidIndex(1) ? C.Args[1] : SV();
		int32 N = 0;
		if (Coll.Type == EType::Object) for (const SV& R : Items(C, 0)) if (R.Type == EType::Object) { CallNativeOn(TEXT("RefCollectionAlias"), TEXT("AddRef"), Coll, { R }); ++N; }
		C.Result = SV::MakeInt(N);
	});

	// ---------------------------------------------------------------- Reference searches (loaded references near a point)
	auto Around = [this](const FFormKey& Origin, float Radius, TFunctionRef<bool(const FFormKey&)> Match)
	{
		TArray<TPair<float, FFormKey>> Found;
		FPlacement Me;
		if (!State || !LocateReference(Origin.IsNull() ? ActingPlayer() : Origin, Me)) return Found;
		TSet<FFormKey> Candidates;
		for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) Candidates.Append(Cell.Value);
		for (const TPair<FFormKey, FFormKey>& Made : State->Created) Candidates.Add(Made.Key);
		Candidates.Add(ActingPlayer());
		for (const FFormKey& R : Candidates)
		{
			FPlacement P;
			if (R == Origin || IsDisabled(R) || !LocateReference(R, P)) continue;
			const float D = FVector3f::Dist(P.Position, Me.Position);
			if ((Radius <= 0.f || D <= Radius) && Match(R)) Found.Emplace(D, R);
		}
		Found.Sort([](const TPair<float, FFormKey>& A, const TPair<float, FFormKey>& B) { return A.Key < B.Key; });
		return Found;
	};
	auto Refs = [this](const TArray<TPair<float, FFormKey>>& Found, FName Type)
	{
		TArray<SV> Out;
		for (const TPair<float, FFormKey>& F : Found) Out.Add(FormValue(F.Value, Type));
		return GoeUtilArray(Type, MoveTemp(Out));
	};
	auto IsActor = [this](const FFormKey& R) { return IsPlayerReference(R) || FormType(ReferenceBase(R)) == Tag("NPC_"); };
	Reg(TEXT("FindAllReferencesByArray"), [this, FormsArg, Around, Refs, Float](FNativeCall& C)
	{
		// Bases, or keywords the references (or their bases) have.
		const TArray<FFormKey> Want = FormsArg(C, 0);
		TArray<FFormKey> Bases, Keywords;
		for (const FFormKey& K : Want) (FormType(K) == Tag("KYWD") ? Keywords : Bases).Add(K);
		C.Result = Refs(Around(ArgForm(C, 1), Float(C, 2), [&](const FFormKey& R)
		{
			if (Bases.Contains(ReferenceBase(R))) return true;
			for (const FFormKey& K : Keywords) if (ReferenceHasKeyword(R, K)) return true;
			return false;
		}), TEXT("ObjectReference"));
	});
	Reg(TEXT("FindAllReferencesWithName"), [this, Items, Around, Refs, Float, Bool, RefName](FNativeCall& C)
	{
		TArray<FString> Names;
		for (const SV& N : Items(C, 0)) Names.Add(N.AsString());
		const bool bExact = Bool(C, 3), bRev = Bool(C, 4);
		C.Result = Refs(Around(ArgForm(C, 1), Float(C, 2), [&](const FFormKey& R)
		{
			const FString N = RefName(R);
			bool bHit = false;
			for (const FString& W : Names) if (bExact ? N.Equals(W, ESearchCase::IgnoreCase) : (!N.IsEmpty() && N.Contains(W))) { bHit = true; break; }
			return bHit != bRev;
		}), TEXT("ObjectReference"));
	});
	auto TypesArg = [Items](const FNativeCall& C, int32 i) { TSet<uint32> T; for (const SV& X : Items(C, i)) if (const uint32 Sig = GoeSigOf(X.AsString())) T.Add(Sig); return T; };
	auto BaseSig = [this](const FFormKey& R) { return IsPlayerReference(R) ? Tag("NPC_") : FormType(ReferenceBase(R)); };
	Reg(TEXT("FindAllReferencesWithFormType"), [this, TypesArg, BaseSig, Around, Refs, Float](FNativeCall& C)
	{
		const TSet<uint32> Types = TypesArg(C, 0);
		C.Result = Refs(Around(ArgForm(C, 1), Float(C, 2), [&](const FFormKey& R) { return Types.Contains(BaseSig(R)); }), TEXT("ObjectReference"));
	});
	Reg(TEXT("FindClosestReferencesWithFormType"), [this, TypesArg, BaseSig, Around, Float](FNativeCall& C)
	{
		const TSet<uint32> Types = TypesArg(C, 0);
		const TArray<TPair<float, FFormKey>> F = Around(ArgForm(C, 1), Float(C, 2), [&](const FFormKey& R) { return Types.Contains(BaseSig(R)); });
		C.Result = F.Num() ? FormValue(F[0].Value, TEXT("ObjectReference")) : SV();
	});
	auto HasAllOrAny = [](const TArray<FFormKey>& Want, bool bAll, TFunctionRef<bool(const FFormKey&)> Has)
	{
		if (Want.IsEmpty()) return false;
		for (const FFormKey& W : Want) { const bool bHas = Has(W); if (bAll && !bHas) return false; if (!bAll && bHas) return true; }
		return bAll;
	};
	Reg(TEXT("FindAllReferencesWithItem"), [this, FormsArg, Around, Refs, Float, Bool, HasAllOrAny](FNativeCall& C)
	{
		const TArray<FFormKey> Want = FormsArg(C, 0);
		const bool bAll = Bool(C, 3);
		C.Result = Refs(Around(ArgForm(C, 1), Float(C, 2), [&](const FFormKey& R) { return HasAllOrAny(Want, bAll, [&](const FFormKey& I) { return GoeItemCount(R, I) > 0; }); }), TEXT("ObjectReference"));
	});
	Reg(TEXT("FindAllReferencesWithItemKeywords"), [this, FormsArg, Around, Refs, Float, Bool, HasAllOrAny](FNativeCall& C)
	{
		const TArray<FFormKey> Want = FormsArg(C, 0);
		const bool bAll = Bool(C, 3);
		C.Result = Refs(Around(ArgForm(C, 1), Float(C, 2), [&](const FFormKey& R)
		{
			const TArray<FFormKey> Held = GoeItems(R);
			if (Held.IsEmpty()) return false;
			return HasAllOrAny(Want, bAll, [&](const FFormKey& K) { for (const FFormKey& I : Held) if (GetScriptKeywords(I).Contains(K)) return true; return false; });
		}), TEXT("ObjectReference"));
	});
	auto ActorsWith = [this, FormsArg, Around, Refs, Float, Bool, HasAllOrAny, IsActor](const TCHAR* Test)
	{
		const FString T = Test;
		return [this, FormsArg, Around, Refs, Float, Bool, HasAllOrAny, IsActor, T](FNativeCall& C)
		{
			const TArray<FFormKey> Want = FormsArg(C, 0);
			const bool bAll = Bool(C, 3);
			C.Result = Refs(Around(ArgForm(C, 1), Float(C, 2), [&](const FFormKey& R)
			{
				if (!IsActor(R)) return false;
				const SV Me = FormValue(R, TEXT("Actor"));
				return HasAllOrAny(Want, bAll, [&](const FFormKey& W) { return CallNativeOn(TEXT("Actor"), FName(*T), Me, { FormValue(W, TEXT("Form")) }).AsBool(); });
			}), TEXT("Actor"));
		};
	};
	Reg(TEXT("GetActorsWithPerks"), ActorsWith(TEXT("HasPerk")));
	Reg(TEXT("GetActorsWithSpells"), ActorsWith(TEXT("HasSpell")));
	Reg(TEXT("GetActorsInFactions"), ActorsWith(TEXT("IsInFaction")));
	Reg(TEXT("GetAllActors"), [this, Around, Refs, IsActor](FNativeCall& C)
	{
		C.Result = Refs(Around(FFormKey(), 0.f, [&](const FFormKey& R) { return IsActor(R); }), TEXT("Actor"));
	});

	// ---------------------------------------------------------------- Text files
	auto ReadText = [this](const FString& Name, const FString& Folder, FString& Out)
	{
		const FString Rel = GoeDataPath(Name, Folder);
		if (Rel.IsEmpty()) return false;
		const FString Saved = FPaths::Combine(FCEGameData::SavedDir(), TEXT("GameFiles"), TEXT("Data"), Rel);
		if (FPaths::FileExists(Saved)) return FFileHelper::LoadFileToString(Out, *Saved);
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data || !Data->GetVfs().ReadFile(Rel, Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	auto FileSize = [this](const FString& Name, const FString& Folder) -> int64
	{
		const FString Rel = GoeDataPath(Name, Folder);
		if (Rel.IsEmpty()) return -1;
		const FString Saved = FPaths::Combine(FCEGameData::SavedDir(), TEXT("GameFiles"), TEXT("Data"), Rel);
		if (FPaths::FileExists(Saved)) return IFileManager::Get().FileSize(*Saved);
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error;
		return Data && Data->GetVfs().ReadFile(Rel, Bytes, Error) ? Bytes.Num() : -1;
	};
	auto LinesOf = [ReadText](const FString& Name, const FString& Folder)
	{
		FString Text;
		TArray<FString> Lines;
		if (ReadText(Name, Folder, Text)) Text.ParseIntoArrayLines(Lines, false);
		return Lines;
	};
	Reg(TEXT("DoesFileExist"), [FileSize, Str](FNativeCall& C) { C.Result = SV::MakeBool(FileSize(Str(C, 0), Str(C, 1)) >= 0); });
	Reg(TEXT("DoesPEXFileExist"), [FileSize, Str](FNativeCall& C)
	{
		FString N = Str(C, 0);
		if (!N.EndsWith(TEXT(".pex"), ESearchCase::IgnoreCase)) N += TEXT(".pex");
		const FString Folder = Str(C, 1).IsEmpty() ? FString(TEXT("Scripts")) : Str(C, 1);
		C.Result = SV::MakeBool(FileSize(N, Folder) >= 0);
	});
	Reg(TEXT("GetFileSize"), [FileSize, Str](FNativeCall& C) { C.Result = SV::MakeInt(int32(FMath::Min<int64>(FileSize(Str(C, 0), Str(C, 1)), MAX_int32))); });
	Reg(TEXT("GetFileSizeKB"), [FileSize, Str](FNativeCall& C) { const int64 N = FileSize(Str(C, 0), Str(C, 1)); C.Result = SV::MakeFloat(N < 0 ? -1.f : float(double(N) / 1024.0)); });
	Reg(TEXT("CountLinesOfFile"), [LinesOf, Str](FNativeCall& C) { C.Result = SV::MakeInt(LinesOf(Str(C, 0), Str(C, 1)).Num()); });
	Reg(TEXT("GetLinesFromFile"), [LinesOf, Str](FNativeCall& C)
	{
		TArray<SV> Out;
		for (const FString& L : LinesOf(Str(C, 0), Str(C, 1))) Out.Add(SV::MakeString(L));
		C.Result = GoeUtilArray(TEXT("String"), MoveTemp(Out));
	});
	// Lines counted from 0 (not documented; mods ask for line 0 first).
	Reg(TEXT("GetLineFromFile"), [LinesOf, Str, Int](FNativeCall& C) { const TArray<FString> L = LinesOf(Str(C, 0), Str(C, 2)); const int32 i = Int(C, 1, -1); C.Result = SV::MakeString(L.IsValidIndex(i) ? L[i] : FString()); });
	Reg(TEXT("GetHexFormIDFromFile"), [LinesOf, Str, Int](FNativeCall& C)
	{
		const TArray<FString> L = LinesOf(Str(C, 0), Str(C, 2));
		const int32 i = Int(C, 1, -1);
		FString Out;
		if (L.IsValidIndex(i))
		{
			// The first run of hex digits on the line (after an optional 0x).
			const FString Line = L[i];
			int32 At = Line.Find(TEXT("0x"), ESearchCase::IgnoreCase);
			At = At >= 0 ? At + 2 : 0;
			while (At < Line.Len() && !FChar::IsHexDigit(Line[At])) ++At;
			while (At < Line.Len() && FChar::IsHexDigit(Line[At])) Out.AppendChar(Line[At++]);
		}
		C.Result = SV::MakeString(Out);
	});

	// ---------------------------------------------------------------- Timestamps (seconds of real time, by id)
	TSharedRef<TMap<int32, double>> Stamps = MakeShared<TMap<int32, double>>();
	TSharedRef<int32> NextStamp = MakeShared<int32>(1);
	Reg(TEXT("GenerateTimeStamp"), [Stamps, NextStamp](FNativeCall& C) { const int32 Id = (*NextStamp)++; Stamps->Add(Id, FPlatformTime::Seconds()); C.Result = SV::MakeInt(Id); });
	Reg(TEXT("RenewTimeStamp"), [Stamps, Int](FNativeCall& C) { Stamps->Add(Int(C, 0), FPlatformTime::Seconds()); C.Result = SV::MakeBool(true); });
	Reg(TEXT("IsTimeStampValid"), [Stamps, Int](FNativeCall& C) { C.Result = SV::MakeBool(Stamps->Contains(Int(C, 0))); });
	Reg(TEXT("GetElapsedTimeSinceTimeStamp"), [Stamps, Int](FNativeCall& C) { const double* T = Stamps->Find(Int(C, 0)); C.Result = SV::MakeFloat(T ? float(FPlatformTime::Seconds() - *T) : -1.f); });
	Reg(TEXT("GetTimeStampAsString"), [Stamps, Int](FNativeCall& C) { const double* T = Stamps->Find(Int(C, 0)); C.Result = SV::MakeString(T ? FString::Printf(TEXT("%.3f"), FPlatformTime::Seconds() - *T) : FString()); });

	// ---------------------------------------------------------------- Logging switches (the engine's own logs stand in)
	for (const TCHAR* Name : { TEXT("EnableLogging"), TEXT("EnableOnHitEventLogging"), TEXT("EnableOnActivateGlobalEventLogging"), TEXT("EnableOnCombatStateChangedEventLogging"),
		TEXT("EnableOnMenuOpenCloseEventLogging"), TEXT("EnableOnCellAttachDetachEventLogging"), TEXT("EnableConditionRunnerLogging") })
	{
		Reg(Name, [](FNativeCall&) {});
	}
	Reg(TEXT("LogScriptsData"), [this](FNativeCall&) { UE_LOG(LogCEWorld, Log, TEXT("Scripts: GoE LogScriptsData (see scriptsurvey for the engine's script data)")); });

	// ---------------------------------------------------------------- Message boxes calling a global function back
	Reg(TEXT("CreateMessageBox"), [this, Str](FNativeCall& C)
	{
		FCEMessageBox Box;
		Box.Title = Str(C, 0);
		Box.Text = Str(C, 1);
		for (int32 i = 4; i < 8; ++i) if (!Str(C, i).IsEmpty()) Box.Buttons.Add(Str(C, i));
		if (Box.Buttons.IsEmpty()) Box.Buttons.Add(TEXT("OK"));
		const FName Script = *Str(C, 2), Function = *Str(C, 3);
		TWeakObjectPtr<UCEScriptSubsystem> Weak(this);
		C.Result = SV::MakeBool(ShowMessageBox && ShowMessageBox(Box, [Weak, Script, Function](int32 Button)
		{
			if (UCEScriptSubsystem* Me = Weak.Get(); Me && Me->VM && !Script.IsNone() && !Function.IsNone()) Me->VM->Call(nullptr, Function, { SV::MakeInt(Button) }, Script);
		}));
	});
}
