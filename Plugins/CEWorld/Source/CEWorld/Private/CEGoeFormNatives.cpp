// SPDX-License-Identifier: MIT
// Garden of Eden's remaining form functions, from its published declarations: terminals (edits the terminal pages
// show: UCEScriptSubsystem::TerminalEdits), weather (WTHR fields, numbers laid over the record so the sky follows),
// locations, furniture, topics, scenes, books, holotapes, flora, object mods, recipes, factions, condition checks and
// ProcessActors.
// - Weather layouts as the engine's weather reader has them (Weather.cpp): NAM0 colours (component-major, eight
//   times), FNAM fog floats, DATA bytes, DALC per time (six faces, specular, fresnel power), cloud layers PNAM colours /
//   JNAM alphas (layer-major), QNAM / RNAM speeds, NAM1 disabled layers, WGDR god rays, SNAM sounds.
// - Fields a record doesn't have, and texts and forms set on records, are kept for the session and given back.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/Conditions.h"
#include "CEData/ItemRecords.h"
#include "CEData/QuestRecords.h"
#include "CEData/RecordData.h"
#include "CEData/TerminalRecords.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	SV GoeFormArray(FName Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		A->Items = MoveTemp(Items);
		if (A->Items.Num() > 128) A->Items.SetNum(128);
		return SV::MakeArray(A);
	}
}

void UCEScriptSubsystem::RegisterGoeFormNatives()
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
	auto Items = [](const FNativeCall& C, int32 i) -> TArray<SV> { if (C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Array && C.Args[i].Array) return C.Args[i].Array->Items; return {}; };
	auto Forms = [this](const TArray<FFormKey>& In, FName Type) { TArray<SV> Out; for (const FFormKey& K : In) Out.Add(FormValue(K, Type)); return GoeFormArray(Type, MoveTemp(Out)); };
	auto Call = [this](const TCHAR* Class, const TCHAR* Function, const SV& Self, TArray<SV> Args = {}) { return CallNativeOn(Class, Function, Self, MoveTemp(Args)); };
	auto Text = [this](const FFormKey& Form, const char (&Field)[5])
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		FRecordData R;
		return Data && ReadRecord(Form, R) ? Data->GetText(R, Tag(Field)) : FString();
	};
	// Session values for what records don't take (texts, forms): by form and name.
	TSharedRef<TMap<FString, SV>> Kept = MakeShared<TMap<FString, SV>>();
	auto KeptKey = [](const FFormKey& F, const TCHAR* Name, int32 i = 0) { return F.ToString() + TEXT("|") + Name + FString::Printf(TEXT("|%d"), i); };
	// A number laid over a record's field (only if the record has it there).
	auto Lay = [this](const FFormKey& Form, uint32 Field, int32 Offset, const void* Bytes, int32 Size, int32 FieldIndex = 0)
	{
		FRecordData R;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || !ReadRecord(Form, R) || FieldIndex != 0 || R.Get(Field).Num() < Offset + Size || Offset < 0) return false;
		Data->GetFieldEdits().Set(Form, Field, Offset, TConstArrayView<uint8>(static_cast<const uint8*>(Bytes), Size));
		RecordCache.Remove(Form);
		return true;
	};
	auto FileId = [this](const FFormKey& In, const FFormKey& Form)
	{
		FRecordData R;
		if (Form.IsNull() || !ReadRecord(In, R)) return uint32(0);
		int32 Index = R.Masters.IndexOfByKey(Form.Plugin);
		if (Index == INDEX_NONE && Form.Plugin == R.Plugin) Index = R.Masters.Num();
		return Index == INDEX_NONE ? uint32(0) : (uint32(Index) << 24) | (Form.LocalId & 0xFFFFFF);
	};

	// ================================================================ Terminals
	auto Terminal = [this](const FFormKey& T, FRecordData& R, FTerminalInfo& Info)
	{
		if (!ReadRecord(T, R) || !CEData::DecodeTerminal(R, Info)) return false;
		ApplyTerminalEdits(T, Info);
		return true;
	};
	auto Edits = [this](const FFormKey& T) -> FTerminalEdits& { return TerminalEdits.FindOrAdd(T); };
	// The lines, ready to edit (the record's, the first time).
	auto Lines = [this, Terminal, Edits](const FFormKey& T) -> TArray<FTerminalInfo::FItem>*
	{
		FRecordData R;
		FTerminalInfo Info;
		if (!Terminal(T, R, Info)) return nullptr;
		FTerminalEdits& E = Edits(T);
		if (!E.Items) E.Items = Info.Items;
		return &*E.Items;
	};
	auto FieldText = [this](const FFormKey& T, int32 Field) { const TSharedPtr<const FCEGameData> Data = GameData(); FRecordData R; return Data && Field != INDEX_NONE && ReadRecord(T, R) ? Data->GetFieldText(R, Field) : FString(); };
	auto LineOf = [this, Terminal](const FFormKey& T, int32 Id, FTerminalInfo& Info) -> const FTerminalInfo::FItem*
	{
		FRecordData R;
		if (!Terminal(T, R, Info)) return nullptr;
		return Info.Items.FindByPredicate([Id](const FTerminalInfo::FItem& I) { return I.Id == Id; });
	};
	Reg(TEXT("GetTerminalMenuItemCount"), [this, Terminal](FNativeCall& C) { FRecordData R; FTerminalInfo I; C.Result = SV::MakeInt(Terminal(ArgForm(C, 0), R, I) ? I.Items.Num() : 0); });
	Reg(TEXT("GetTerminalBodyTextCount"), [this, Terminal](FNativeCall& C) { FRecordData R; FTerminalInfo I; C.Result = SV::MakeInt(Terminal(ArgForm(C, 0), R, I) ? I.Bodies.Num() : 0); });
	Reg(TEXT("GetMenuItemIDByIndex"), [this, Terminal, Int](FNativeCall& C) { FRecordData R; FTerminalInfo I; const int32 i = Int(C, 1, -1); C.Result = SV::MakeInt(Terminal(ArgForm(C, 0), R, I) && I.Items.IsValidIndex(i) ? I.Items[i].Id : -1); });
	Reg(TEXT("GetMenuItemIndexByID"), [this, Terminal, Int](FNativeCall& C) { FRecordData R; FTerminalInfo I; const int32 Id = Int(C, 1); C.Result = SV::MakeInt(Terminal(ArgForm(C, 0), R, I) ? I.Items.IndexOfByPredicate([Id](const FTerminalInfo::FItem& X) { return X.Id == Id; }) : -1); });
	Reg(TEXT("GetNthMenuItemType"), [this, LineOf, Int](FNativeCall& C) { FTerminalInfo I; const FTerminalInfo::FItem* L = LineOf(ArgForm(C, 0), Int(C, 1), I); C.Result = SV::MakeInt(L ? L->Type : -1); });
	Reg(TEXT("GetNthMenuItemSubmenu"), [this, LineOf, Int](FNativeCall& C) { FTerminalInfo I; const FTerminalInfo::FItem* L = LineOf(ArgForm(C, 0), Int(C, 1), I); C.Result = FormValue(L ? L->Submenu : FFormKey(), TEXT("Terminal")); });
	Reg(TEXT("GetNthMenuItemItemText"), [this, LineOf, FieldText, Int](FNativeCall& C)
	{
		FTerminalInfo I;
		const FFormKey T = ArgForm(C, 0);
		const FTerminalInfo::FItem* L = LineOf(T, Int(C, 1), I);
		C.Result = SV::MakeString(L ? TerminalText(T, 2, L->Id, FieldText(T, L->TextField)) : FString());
	});
	Reg(TEXT("GetNthMenuItemDisplayText"), [this, LineOf, FieldText, Int](FNativeCall& C)
	{
		FTerminalInfo I;
		const FFormKey T = ArgForm(C, 0);
		const FTerminalInfo::FItem* L = LineOf(T, Int(C, 1), I);
		C.Result = SV::MakeString(L ? TerminalText(T, 3, L->Id, FieldText(T, L->ShowField)) : FString());
	});
	Reg(TEXT("GetNthMenuItemResponseText"), [this, LineOf, Int](FNativeCall& C)
	{
		FTerminalInfo I;
		const FFormKey T = ArgForm(C, 0);
		const FTerminalInfo::FItem* L = LineOf(T, Int(C, 1), I);
		const FTerminalEdits* E = TerminalEdits.Find(T);
		const FTerminalEdits::FText* X = E && L ? E->Lines.Find(L->Id) : nullptr;
		C.Result = SV::MakeString(X && X->Response ? *X->Response : FString());
	});
	auto SetLineText = [this, Lines, Int, Str](int32 Which)
	{
		return [this, Lines, Int, Str, Which](FNativeCall& C)
		{
			const FFormKey T = ArgForm(C, 0);
			const int32 Id = Int(C, 1);
			TArray<FTerminalInfo::FItem>* L = Lines(T);
			if (!L || !L->ContainsByPredicate([Id](const FTerminalInfo::FItem& I) { return I.Id == Id; })) { C.Result = SV::MakeBool(false); return; }
			FTerminalEdits::FText& X = TerminalEdits.FindOrAdd(T).Lines.FindOrAdd(Id);
			(Which == 0 ? X.Item : Which == 1 ? X.Response : X.Display) = Str(C, 2);
			C.Result = SV::MakeBool(true);
		};
	};
	Reg(TEXT("SetNthMenuItemItemText"), SetLineText(0));
	Reg(TEXT("SetNthMenuItemResponseText"), SetLineText(1));
	Reg(TEXT("SetNthMenuItemDisplayText"), SetLineText(2));
	Reg(TEXT("SetNthMenuItemType"), [this, Lines, Int](FNativeCall& C)
	{
		TArray<FTerminalInfo::FItem>* L = Lines(ArgForm(C, 0));
		const int32 Id = Int(C, 1);
		FTerminalInfo::FItem* I = L ? L->FindByPredicate([Id](const FTerminalInfo::FItem& X) { return X.Id == Id; }) : nullptr;
		if (I) I->Type = uint8(Int(C, 2));
		C.Result = SV::MakeBool(I != nullptr);
	});
	Reg(TEXT("SetNthMenuItemSubmenu"), [this, Lines, Int](FNativeCall& C)
	{
		TArray<FTerminalInfo::FItem>* L = Lines(ArgForm(C, 0));
		const int32 Id = Int(C, 1);
		FTerminalInfo::FItem* I = L ? L->FindByPredicate([Id](const FTerminalInfo::FItem& X) { return X.Id == Id; }) : nullptr;
		if (I) I->Submenu = ArgForm(C, 2);
		C.Result = SV::MakeBool(I != nullptr);
	});
	Reg(TEXT("RemoveNthMenuItem"), [this, Lines, Int](FNativeCall& C)
	{
		TArray<FTerminalInfo::FItem>* L = Lines(ArgForm(C, 0));
		const int32 Id = Int(C, 1);
		C.Result = SV::MakeBool(L && L->RemoveAll([Id](const FTerminalInfo::FItem& X) { return X.Id == Id; }) > 0);
	});
	Reg(TEXT("CreateTerminalMenuItem"), [this, Lines, Int, Str](FNativeCall& C)
	{
		// (terminal, id, type, index, item text, response text, display text, submenu)
		const FFormKey T = ArgForm(C, 0);
		TArray<FTerminalInfo::FItem>* L = Lines(T);
		const int32 Id = Int(C, 1);
		if (!L || L->ContainsByPredicate([Id](const FTerminalInfo::FItem& X) { return X.Id == Id; })) { C.Result = SV::MakeBool(false); return; }
		FTerminalInfo::FItem I;
		I.Id = uint16(Id);
		I.Type = uint8(Int(C, 2));
		I.Submenu = ArgForm(C, 7);
		const int32 At = FMath::Clamp(Int(C, 3, L->Num()), 0, L->Num());
		L->Insert(I, At);
		FTerminalEdits::FText& X = TerminalEdits.FindOrAdd(T).Lines.FindOrAdd(Id);
		X.Item = Str(C, 4);
		X.Response = Str(C, 5);
		X.Display = Str(C, 6);
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("SetMenuItemID"), [this, Lines, Int, Bool](FNativeCall& C)
	{
		// (terminal, new id, id, index, permit overlap)
		TArray<FTerminalInfo::FItem>* L = Lines(ArgForm(C, 0));
		const int32 NewId = Int(C, 1), Id = Int(C, 2), Index = Int(C, 3, -1);
		if (!L || (!Bool(C, 4) && L->ContainsByPredicate([NewId](const FTerminalInfo::FItem& X) { return X.Id == NewId; }))) { C.Result = SV::MakeBool(false); return; }
		FTerminalInfo::FItem* I = L->IsValidIndex(Index) && (*L)[Index].Id == Id ? &(*L)[Index] : L->FindByPredicate([Id](const FTerminalInfo::FItem& X) { return X.Id == Id; });
		if (I) I->Id = uint16(NewId);
		C.Result = SV::MakeBool(I != nullptr);
	});
	Reg(TEXT("SetMenuItemIndex"), [this, Lines, Int](FNativeCall& C)
	{
		// (terminal, new index, id, index)
		TArray<FTerminalInfo::FItem>* L = Lines(ArgForm(C, 0));
		const int32 NewIndex = Int(C, 1), Id = Int(C, 2);
		const int32 From = L ? L->IndexOfByPredicate([Id](const FTerminalInfo::FItem& X) { return X.Id == Id; }) : INDEX_NONE;
		if (From == INDEX_NONE) { C.Result = SV::MakeBool(false); return; }
		const FTerminalInfo::FItem I = (*L)[From];
		L->RemoveAt(From);
		L->Insert(I, FMath::Clamp(NewIndex, 0, L->Num()));
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("LogNthMenuItemData"), [this, LineOf, FieldText, Int](FNativeCall& C)
	{
		FTerminalInfo I;
		const FFormKey T = ArgForm(C, 0);
		const FTerminalInfo::FItem* L = LineOf(T, Int(C, 1), I);
		const FString Out = L ? FString::Printf(TEXT("id %d type %d submenu %s \"%s\""), L->Id, L->Type, *L->Submenu.ToString(), *TerminalText(T, 2, L->Id, FieldText(T, L->TextField))) : FString();
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: GoE terminal %s line: %s"), *T.ToString(), *Out);
		C.Result = SV::MakeString(Out);
	});
	Reg(TEXT("GetNthBodyText"), [this, Terminal, FieldText, Int](FNativeCall& C)
	{
		FRecordData R;
		FTerminalInfo I;
		const FFormKey T = ArgForm(C, 0);
		const int32 b = Int(C, 1, -1);
		C.Result = SV::MakeString(Terminal(T, R, I) && I.Bodies.IsValidIndex(b) ? TerminalText(T, 1, b, FieldText(T, I.Bodies[b].TextField)) : FString());
	});
	Reg(TEXT("SetNthBodyText"), [this, Terminal, Int, Str](FNativeCall& C)
	{
		FRecordData R;
		FTerminalInfo I;
		const FFormKey T = ArgForm(C, 0);
		const int32 b = Int(C, 1, -1);
		const bool bOk = Terminal(T, R, I) && I.Bodies.IsValidIndex(b);
		if (bOk) TerminalEdits.FindOrAdd(T).Bodies.Add(b, Str(C, 2));
		C.Result = SV::MakeBool(bOk);
	});
	Reg(TEXT("GetWelcomeText"), [this, Terminal, FieldText](FNativeCall& C) { FRecordData R; FTerminalInfo I; const FFormKey T = ArgForm(C, 0); C.Result = SV::MakeString(Terminal(T, R, I) ? TerminalText(T, 0, 0, FieldText(T, I.HeaderField)) : FString()); });
	Reg(TEXT("SetWelcomeText"), [this, Str](FNativeCall& C) { const FFormKey T = ArgForm(C, 0); if (FormType(T) == Tag("TERM")) TerminalEdits.FindOrAdd(T).Header = Str(C, 1); C.Result = SV::MakeBool(FormType(T) == Tag("TERM")); });
	Reg(TEXT("GetHeaderText"), [this, Text](FNativeCall& C) { const FTerminalEdits* E = TerminalEdits.Find(ArgForm(C, 0)); C.Result = SV::MakeString(E && E->Title ? *E->Title : Text(ArgForm(C, 0), "NAM0")); });
	Reg(TEXT("SetHeaderText"), [this, Str](FNativeCall& C) { const FFormKey T = ArgForm(C, 0); if (FormType(T) == Tag("TERM")) TerminalEdits.FindOrAdd(T).Title = Str(C, 1); C.Result = SV::MakeBool(FormType(T) == Tag("TERM")); });

	// ================================================================ Weather
	auto Rgb = [](TConstArrayView<uint8> B, int32 At) { return At + 3 <= B.Num() ? int32((B[At] << 16) | (B[At + 1] << 8) | B[At + 2]) : 0; };
	auto Read = [this](const FFormKey& W, const char (&Field)[5], FRecordData& R, int32 Index = 0) { return ReadRecord(W, R) ? R.Get(Tag(Field), Index) : TConstArrayView<uint8>(); };
	auto LayRgb = [Lay](const FFormKey& W, const char (&Field)[5], int32 At, int32 Colour, int32 Index = 0)
	{
		const uint8 B[3] = { uint8((Colour >> 16) & 0xFF), uint8((Colour >> 8) & 0xFF), uint8(Colour & 0xFF) };
		return Lay(W, Tag(Field), At, B, 3, Index);
	};
	constexpr int32 Times = 8;
	Reg(TEXT("GetWeatherColorData"), [this, Read, Rgb, Int](FNativeCall& C) { FRecordData R; C.Result = SV::MakeInt(Rgb(Read(ArgForm(C, 0), "NAM0", R), (Int(C, 1) * Times + Int(C, 2)) * 4)); });
	Reg(TEXT("SetWeatherColorData"), [this, LayRgb, Int](FNativeCall& C) { C.Result = SV::MakeBool(LayRgb(ArgForm(C, 0), "NAM0", (Int(C, 1) * Times + Int(C, 2)) * 4, Int(C, 3))); });
	Reg(TEXT("GetWeatherCloudColorData"), [this, Read, Rgb, Int](FNativeCall& C) { FRecordData R; C.Result = SV::MakeInt(Rgb(Read(ArgForm(C, 0), "PNAM", R), (Int(C, 1) * Times + Int(C, 2)) * 4)); });
	Reg(TEXT("SetWeatherCloudColorData"), [this, LayRgb, Int](FNativeCall& C) { C.Result = SV::MakeBool(LayRgb(ArgForm(C, 0), "PNAM", (Int(C, 1) * Times + Int(C, 2)) * 4, Int(C, 3))); });
	Reg(TEXT("GetWeatherCloudAlpha"), [this, Int](FNativeCall& C) { FRecordData R; float A = 0.f; C.Result = SV::MakeFloat(ReadRecord(ArgForm(C, 0), R) && R.Read(Tag("JNAM"), (Int(C, 1) * Times + Int(C, 2)) * 4, A) ? A : 0.f); });
	Reg(TEXT("SetWeatherCloudAlpha"), [this, Lay, Int, Float](FNativeCall& C) { const float A = Float(C, 3); C.Result = SV::MakeBool(Lay(ArgForm(C, 0), Tag("JNAM"), (Int(C, 1) * Times + Int(C, 2)) * 4, &A, 4)); });
	Reg(TEXT("GetWeatherDirectionalAmbientLightingColorValue"), [this, Rgb, Int](FNativeCall& C) { FRecordData R; C.Result = SV::MakeInt(ReadRecord(ArgForm(C, 0), R) ? Rgb(R.Get(Tag("DALC"), Int(C, 1)), Int(C, 2) * 4) : 0); });
	Reg(TEXT("SetWeatherDirectionalAmbientLightingColorValue"), [this, Int](FNativeCall& C)
	{
		// DALC repeats per time of day; edits lay over the first field of a tag, so only time 0 takes them.
		const int32 Colour = Int(C, 3);
		const uint8 B[3] = { uint8((Colour >> 16) & 0xFF), uint8((Colour >> 8) & 0xFF), uint8(Colour & 0xFF) };
		const TSharedPtr<const FCEGameData> Data = GameData();
		FRecordData R;
		const bool bOk = Int(C, 1) == 0 && Data && ReadRecord(ArgForm(C, 0), R) && R.Get(Tag("DALC")).Num() >= Int(C, 2) * 4 + 3;
		if (bOk) { Data->GetFieldEdits().Set(ArgForm(C, 0), Tag("DALC"), Int(C, 2) * 4, B); RecordCache.Remove(ArgForm(C, 0)); }
		C.Result = SV::MakeBool(bOk);
	});
	Reg(TEXT("GetWeatherDirectionalAmbientLightingColorFresnelPower"), [this, Int](FNativeCall& C) { FRecordData R; float F = 0.f; C.Result = SV::MakeFloat(ReadRecord(ArgForm(C, 0), R) && R.Read(Tag("DALC"), 28, F, Int(C, 1)) ? F : 0.f); });
	Reg(TEXT("SetWeatherDirectionalAmbientLightingColorFresnelPower"), [this, Lay, Int, Float](FNativeCall& C) { const float F = Float(C, 2); C.Result = SV::MakeBool(Lay(ArgForm(C, 0), Tag("DALC"), 28, &F, 4, Int(C, 1))); });
	Reg(TEXT("GetWeatherFogData"), [this, Int](FNativeCall& C) { FRecordData R; float F = 0.f; C.Result = SV::MakeFloat(ReadRecord(ArgForm(C, 0), R) && R.Read(Tag("FNAM"), Int(C, 1) * 4, F) ? F : 0.f); });
	Reg(TEXT("SetWeatherFogData"), [this, Lay, Int, Float](FNativeCall& C) { const float F = Float(C, 2); C.Result = SV::MakeBool(Lay(ArgForm(C, 0), Tag("FNAM"), Int(C, 1) * 4, &F, 4)); });
	Reg(TEXT("GetWeatherData"), [this, Int](FNativeCall& C) { FRecordData R; uint8 B = 0; C.Result = SV::MakeInt(ReadRecord(ArgForm(C, 0), R) && R.Read(Tag("DATA"), Int(C, 1), B) ? B : 0); });
	Reg(TEXT("SetWeatherData"), [this, Lay, Int](FNativeCall& C) { const uint8 B = uint8(FMath::Clamp(Int(C, 2), 0, 255)); C.Result = SV::MakeBool(Lay(ArgForm(C, 0), Tag("DATA"), Int(C, 1), &B, 1)); });
	auto Speed = [this, Int](const char (&Field)[5]) { const uint32 T = Tag(Field); return [this, Int, T](FNativeCall& C) { FRecordData R; uint8 B = 127; C.Result = SV::MakeInt(ReadRecord(ArgForm(C, 0), R) && R.Read(T, Int(C, 1), B) ? int32(B) - 127 : 0); }; };
	auto SetSpeed = [this, Lay, Int](const char (&Field)[5]) { const uint32 T = Tag(Field); return [this, Lay, Int, T](FNativeCall& C) { const uint8 B = uint8(FMath::Clamp(Int(C, 2) + 127, 0, 255)); C.Result = SV::MakeBool(Lay(ArgForm(C, 0), T, Int(C, 1), &B, 1)); }; };
	Reg(TEXT("GetWeatherCloudLayerSpeedX"), Speed("QNAM"));
	Reg(TEXT("GetWeatherCloudLayerSpeedY"), Speed("RNAM"));
	Reg(TEXT("SetWeatherCloudLayerSpeedX"), SetSpeed("QNAM"));
	Reg(TEXT("SetWeatherCloudLayerSpeedY"), SetSpeed("RNAM"));
	Reg(TEXT("GetWeatherCloudTexture"), [this, Int, Kept, KeptKey](FNativeCall& C)
	{
		const FFormKey W = ArgForm(C, 0);
		const int32 l = Int(C, 1);
		if (const SV* K = Kept->Find(KeptKey(W, TEXT("Cloud"), l))) { C.Result = *K; return; }
		FRecordData R;
		const char T[5] = { char('0' + FMath::Clamp(l, 0, 31)), '0', 'T', 'X', 0 };
		C.Result = SV::MakeString(ReadRecord(W, R) ? R.GetString(Tag(T)) : FString());
	});
	Reg(TEXT("SetWeatherCloudTexture"), [this, Int, Str, Kept, KeptKey](FNativeCall& C) { Kept->Add(KeptKey(ArgForm(C, 0), TEXT("Cloud"), Int(C, 1)), SV::MakeString(Str(C, 2))); C.Result = SV::MakeBool(!ArgForm(C, 0).IsNull()); });
	Reg(TEXT("GetWeatherCouldLayerCount"), [this](FNativeCall& C)
	{
		FRecordData R;
		uint32 Disabled = 0;
		int32 N = 0;
		if (ReadRecord(ArgForm(C, 0), R))
		{
			R.Read(Tag("NAM1"), 0, Disabled);
			for (int32 l = 0; l < 32; ++l) { const char T[5] = { char('0' + l), '0', 'T', 'X', 0 }; N += R.Has(Tag(T)) && !(Disabled & (1u << l)); }
		}
		C.Result = SV::MakeInt(N);
	});
	Reg(TEXT("SetWeatherCouldLayerCount"), [this, Lay, Int](FNativeCall& C)
	{
		// The first N layers on, the rest off (NAM1 disabled bits).
		const int32 N = FMath::Clamp(Int(C, 1), 0, 32);
		const uint32 Disabled = N >= 32 ? 0u : ~((1u << N) - 1u);
		C.Result = SV::MakeBool(Lay(ArgForm(C, 0), Tag("NAM1"), 0, &Disabled, 4));
	});
	Reg(TEXT("GetWeatherGodRays"), [this, Int](FNativeCall& C) { FRecordData R; C.Result = FormValue(ReadRecord(ArgForm(C, 0), R) ? R.GetFormKey(Tag("WGDR"), Int(C, 1) * 4) : FFormKey(), TEXT("Form")); });
	Reg(TEXT("SetWeatherGodRays"), [this, Lay, FileId, Int](FNativeCall& C) { const uint32 Id = FileId(ArgForm(C, 0), ArgForm(C, 2)); C.Result = SV::MakeBool(Id && Lay(ArgForm(C, 0), Tag("WGDR"), Int(C, 1) * 4, &Id, 4)); });
	Reg(TEXT("GetWeatherSounds"), [this](FNativeCall& C)
	{
		FRecordData R;
		TArray<SV> Out;
		if (ReadRecord(ArgForm(C, 0), R))
		{
			for (int32 i = 0; i < R.Count(Tag("SNAM")); ++i)
			{
				uint32 Id = 0, Type = 0;
				if (!R.Read(Tag("SNAM"), 0, Id, i)) continue;
				R.Read(Tag("SNAM"), 4, Type, i);
				SV S = VM->NewStruct(TEXT("GardenOfEden3#WeatherSound"));
				if (SV* M = FScriptVM::StructMember(S, TEXT("soundform"))) *M = FormValue(R.ResolveFormId(Id), TEXT("Form"));
				if (SV* M = FScriptVM::StructMember(S, TEXT("type"))) *M = SV::MakeInt(int32(Type));
				Out.Add(S);
			}
		}
		C.Result = GoeFormArray(TEXT("GardenOfEden3#WeatherSound"), MoveTemp(Out));
	});
	Reg(TEXT("SetWeatherSounds"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("UpdateWeatherSounds"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("GetWeatherVolatilityMult"), [this](FNativeCall& C) { FRecordData R; uint8 B = 0; C.Result = SV::MakeFloat(ReadRecord(ArgForm(C, 0), R) && R.Read(Tag("TNAM"), 4, B) ? B / 255.f : 0.f); });
	Reg(TEXT("SetWeatherVolatilityMult"), [this, Lay, Float](FNativeCall& C) { const uint8 B = uint8(FMath::Clamp(FMath::RoundToInt(Float(C, 1) * 255.f), 0, 255)); C.Result = SV::MakeBool(Lay(ArgForm(C, 0), Tag("TNAM"), 4, &B, 1)); });
	for (const TCHAR* K : { TEXT("VisibilityMult"), TEXT("SunGlareLensFlare"), TEXT("SkyStatics") })
	{
		const FString Name = K;
		Reg(*(TEXT("GetWeather") + Name), [this, Kept, KeptKey, Name](FNativeCall& C)
		{
			const SV* V = Kept->Find(KeptKey(ArgForm(C, 0), *Name));
			C.Result = V ? *V : Name == TEXT("VisibilityMult") ? SV::MakeFloat(1.f) : Name == TEXT("SkyStatics") ? GoeFormArray(TEXT("Static"), {}) : SV();
		});
		Reg(*(TEXT("SetWeather") + Name), [this, Kept, KeptKey, Name](FNativeCall& C) { if (C.Args.IsValidIndex(1)) Kept->Add(KeptKey(ArgForm(C, 0), *Name), C.Args[1]); C.Result = SV::MakeBool(!ArgForm(C, 0).IsNull()); });
	}
	Reg(TEXT("GetWeatherFogColorScales"), [this, Kept, KeptKey, Int](FNativeCall& C) { const SV* V = Kept->Find(KeptKey(ArgForm(C, 0), TEXT("FogScale"), Int(C, 1) * 16 + Int(C, 2))); C.Result = V ? *V : SV::MakeFloat(1.f); });
	Reg(TEXT("SetWeatherFogColorScales"), [this, Kept, KeptKey, Int, Float](FNativeCall& C) { Kept->Add(KeptKey(ArgForm(C, 0), TEXT("FogScale"), Int(C, 1) * 16 + Int(C, 2)), SV::MakeFloat(Float(C, 3, 1.f))); C.Result = SV::MakeBool(true); });

	// ================================================================ Locations
	auto LocRefs = [this](const FFormKey& L)
	{
		TArray<FLocationReference> Out;
		FRecordData R;
		if (ReadRecord(L, R)) CEData::DecodeLocationReferences(R, Out);
		return Out;
	};
	// LCUN: unique NPCs (actor base, reference, location; 12 bytes each).
	auto Uniques = [this](const FFormKey& L, bool bRefs)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		if (!ReadRecord(L, R)) return Out;
		const TConstArrayView<uint8> B = R.Get(Tag("LCUN"));
		for (int32 o = 0; o + 12 <= B.Num(); o += 12) { uint32 Id = 0; FMemory::Memcpy(&Id, B.GetData() + o + (bRefs ? 4 : 0), 4); if (Id) Out.AddUnique(R.ResolveFormId(Id)); }
		return Out;
	};
	auto Ids = [this](const TArray<FFormKey>& In) { TArray<SV> Out; for (const FFormKey& K : In) Out.Add(SV::MakeInt(FullFormIdOf(FormValue(K, TEXT("Form"))))); return GoeFormArray(TEXT("Int"), MoveTemp(Out)); };
	Reg(TEXT("GetUniqueNPCs"), [this, Uniques, Forms](FNativeCall& C) { C.Result = Forms(Uniques(ArgForm(C, 0), false), TEXT("ActorBase")); });
	Reg(TEXT("GetUniqueActors"), [this, Uniques, Forms](FNativeCall& C) { C.Result = Forms(Uniques(ArgForm(C, 0), true), TEXT("Actor")); });
	Reg(TEXT("GetUniqueActorRefIDs"), [this, Uniques, Ids](FNativeCall& C) { C.Result = Ids(Uniques(ArgForm(C, 0), true)); });
	Reg(TEXT("GetSpecialRefs"), [this, LocRefs, Forms](FNativeCall& C) { TArray<FFormKey> Out; for (const FLocationReference& L : LocRefs(ArgForm(C, 0))) Out.AddUnique(L.Reference); C.Result = Forms(Out, TEXT("ObjectReference")); });
	Reg(TEXT("GetSpecialRefRefIDs"), [this, LocRefs, Ids](FNativeCall& C) { TArray<FFormKey> Out; for (const FLocationReference& L : LocRefs(ArgForm(C, 0))) Out.AddUnique(L.Reference); C.Result = Ids(Out); });
	Reg(TEXT("GetLocationRefTypes"), [this, LocRefs, Forms](FNativeCall& C) { TArray<FFormKey> Out; for (const FLocationReference& L : LocRefs(ArgForm(C, 0))) Out.AddUnique(L.RefType); C.Result = Forms(Out, TEXT("LocationRefType")); });
	Reg(TEXT("GetCellKeys"), [](FNativeCall& C) { C.Result = GoeFormArray(TEXT("Int"), {}); });
	Reg(TEXT("GetParentSpaceIDs"), [this](FNativeCall& C)
	{
		// The location's parents (PNAM chain).
		TArray<SV> Out;
		FFormKey L = ArgForm(C, 0);
		for (int32 Guard = 0; Guard < 16 && !L.IsNull(); ++Guard)
		{
			FRecordData R;
			if (!ReadRecord(L, R)) break;
			L = R.GetFormKey(Tag("PNAM"));
			if (!L.IsNull()) Out.Add(SV::MakeInt(FullFormIdOf(FormValue(L, TEXT("Location")))));
		}
		C.Result = GoeFormArray(TEXT("Int"), MoveTemp(Out));
	});

	// ================================================================ Cells
	Reg(TEXT("GetCellWorldSpace"), [this](FNativeCall& C) { const TSharedPtr<const FCEGameData> D = GameData(); C.Result = FormValue(D ? D->GetDatabase().GetCellWorld(ArgForm(C, 0)) : FFormKey(), TEXT("WorldSpace")); });
	Reg(TEXT("SetCellWorldSpace"), [](FNativeCall&) {});
	Reg(TEXT("IsCellBuffered"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State && State->LoadedCells.Contains(ArgForm(C, 0))); });
	Reg(TEXT("GetCellReferences"), [this, Forms](FNativeCall& C)
	{
		const FFormKey Cell = ArgForm(C, 0);
		TArray<FFormKey> Out;
		if (State) if (const TArray<FFormKey>* L = State->LoadedCells.Find(Cell)) Out = *L;
		if (Out.IsEmpty()) if (const TSharedPtr<const FCEGameData> D = GameData()) Out = TArray<FFormKey>(D->GetDatabase().GetCellReferences(Cell));
		C.Result = Forms(Out, TEXT("ObjectReference"));
	});
	// CELL DATA flags (u16): 0x1 interior... "can't wait" and "player followers can't travel here" as the CK has them.
	auto CellFlag = [this](uint16 Bit) { return [this, Bit](FNativeCall& C) { FRecordData R; uint16 F = 0; C.Result = SV::MakeBool(ReadRecord(ArgForm(C, 0), R) && R.Read(Tag("DATA"), 0, F) && (F & Bit)); }; };
	Reg(TEXT("GetCantWaitHere"), CellFlag(0x200));
	Reg(TEXT("GetPlayerFollowersCantTravelHere"), CellFlag(0x1000));

	// ================================================================ Other forms
	Reg(TEXT("GetFurnitureMarkerKeyword"), [this, Int, Kept, KeptKey](FNativeCall& C)
	{
		const FFormKey F = ArgForm(C, 0);
		const int32 i = Int(C, 1);
		if (const SV* K = Kept->Find(KeptKey(F, TEXT("MarkerKw"), i))) { C.Result = *K; return; }
		FRecordData R;
		uint32 Id = 0;
		C.Result = FormValue(ReadRecord(F, R) && R.Read(Tag("FNMK"), 0, Id, i) && Id ? R.ResolveFormId(Id) : FFormKey(), TEXT("Keyword"));
	});
	Reg(TEXT("SetFurnitureMarkerKeyword"), [this, Int, Kept, KeptKey](FNativeCall& C) { Kept->Add(KeptKey(ArgForm(C, 0), TEXT("MarkerKw"), Int(C, 1)), FormValue(ArgForm(C, 2), TEXT("Keyword"))); C.Result = SV::MakeBool(true); });
	Reg(TEXT("NumFurnitureMarkers"), [this](FNativeCall& C) { FRecordData R; C.Result = SV::MakeInt(ReadRecord(ArgForm(C, 0), R) ? FMath::Max(R.Count(Tag("FNPR")), R.Count(Tag("ENAM"))) : 0); });
	// Forms of a record field, or what scripts set in their place.
	auto FormField = [this, Kept, KeptKey](const TCHAR* Name, const char (&Field)[5], const TCHAR* Type)
	{
		const FString N = Name, T = Type;
		const uint32 F = Tag(Field);
		return [this, Kept, KeptKey, N, T, F](FNativeCall& C)
		{
			const FFormKey Form = ArgForm(C, 0);
			if (const SV* K = Kept->Find(KeptKey(Form, *N))) { C.Result = *K; return; }
			FRecordData R;
			C.Result = FormValue(ReadRecord(Form, R) ? R.GetFormKey(F) : FFormKey(), FName(*T));
		};
	};
	auto SetKept = [this, Kept, KeptKey](const TCHAR* Name, bool bReturnsBool)
	{
		const FString N = Name;
		return [this, Kept, KeptKey, N, bReturnsBool](FNativeCall& C) { if (C.Args.IsValidIndex(1)) Kept->Add(KeptKey(ArgForm(C, 0), *N), C.Args[1]); if (bReturnsBool) C.Result = SV::MakeBool(!ArgForm(C, 0).IsNull()); };
	};
	Reg(TEXT("GetAssociatedForm"), FormField(TEXT("Assoc"), "NAM1", TEXT("Form")));
	Reg(TEXT("SetAssociatedForm"), SetKept(TEXT("Assoc"), true));
	Reg(TEXT("GetTopicInfoScene"), FormField(TEXT("InfoScene"), "TSCE", TEXT("Scene")));
	Reg(TEXT("GetTopicInfoResetGlobal"), FormField(TEXT("ResetGlobal"), "RGLB", TEXT("GlobalVariable")));
	Reg(TEXT("SetTopicInfoResetGlobal"), SetKept(TEXT("ResetGlobal"), false));
	Reg(TEXT("GetParentTopic"), [this](FNativeCall& C) { const TSharedPtr<const FCEGameData> D = GameData(); C.Result = FormValue(D ? D->GetDatabase().GetInfoTopic(ArgForm(C, 0)) : FFormKey(), TEXT("Topic")); });
	Reg(TEXT("GetTalkingActivatorVoiceType"), FormField(TEXT("Voice"), "VNAM", TEXT("VoiceType")));
	Reg(TEXT("SetTalkingActivatorVoiceType"), SetKept(TEXT("Voice"), false));
	Reg(TEXT("GetLoopingSound"), FormField(TEXT("Loop"), "SNAM", TEXT("Sound")));
	Reg(TEXT("SetLoopingSound"), SetKept(TEXT("Loop"), false));
	Reg(TEXT("GetProduceForm"), FormField(TEXT("Produce"), "PFIG", TEXT("Form")));
	Reg(TEXT("SetProduceForm"), SetKept(TEXT("Produce"), true));
	Reg(TEXT("GetBookInventoryArt"), FormField(TEXT("InvArt"), "INAM", TEXT("Static")));
	Reg(TEXT("SetBookInventoryArt"), SetKept(TEXT("InvArt"), false));
	Reg(TEXT("GetPerkSound"), FormField(TEXT("PerkSound"), "SNAM", TEXT("Sound")));
	Reg(TEXT("SetPerkSound"), SetKept(TEXT("PerkSound"), true));
	Reg(TEXT("GetSceneTemplate"), FormField(TEXT("SceneTemplate"), "TNAM", TEXT("Scene")));
	Reg(TEXT("SetSceneTemplate"), SetKept(TEXT("SceneTemplate"), false));
	for (const TCHAR* Which : { TEXT("OnBeginIdle"), TEXT("OnEndIdle"), TEXT("OnChangeIdle") })
	{
		const FString W = Which;
		Reg(*(TEXT("GetPackageEventData") + W), [this, Kept, KeptKey, W](FNativeCall& C) { const SV* K = Kept->Find(KeptKey(ArgForm(C, 0), *W)); C.Result = K ? *K : SV(); });
		Reg(*(TEXT("SetPackageEventData") + W), SetKept(*W, true));
	}
	Reg(TEXT("GetBookText"), [this, Text](FNativeCall& C) { C.Result = SV::MakeString(Text(ArgForm(C, 0), "DESC")); });
	Reg(TEXT("GetProgramFile"), [this, Kept, KeptKey](FNativeCall& C) { const SV* K = Kept->Find(KeptKey(ArgForm(C, 0), TEXT("Program"))); FRecordData R; C.Result = K ? *K : SV::MakeString(ReadRecord(ArgForm(C, 0), R) ? R.GetString(Tag("PNAM")) : FString()); });
	Reg(TEXT("SetProgramFile"), SetKept(TEXT("Program"), false));
	Reg(TEXT("GetObjectModDescription"), [this, Text](FNativeCall& C) { C.Result = SV::MakeString(Text(ArgForm(C, 0), "DESC")); });
	Reg(TEXT("GetLooseMod"), [this](FNativeCall& C) { FRecordData R; FObjectModInfo M; C.Result = FormValue(ReadRecord(ArgForm(C, 0), R) && CEData::DecodeObjectMod(R, M) ? M.LooseMod : FFormKey(), TEXT("MiscObject")); });
	TSharedRef<TMap<FFormKey, TArray<FFormKey>>> ModsOfLoose = MakeShared<TMap<FFormKey, TArray<FFormKey>>>();
	TSharedRef<bool> bLooseIndexed = MakeShared<bool>(false);
	Reg(TEXT("GetObjectMods"), [this, ModsOfLoose, bLooseIndexed, Forms](FNativeCall& C)
	{
		if (!*bLooseIndexed)
		{
			*bLooseIndexed = true;
			if (const TSharedPtr<const FCEGameData> D = GameData())
			{
				for (const FFormKey& M : D->GetDatabase().GetFormsOfType(Tag("OMOD")))
				{
					FRecordData R;
					FString Error;
					FObjectModInfo Info;
					if (D->GetDatabase().Read(M, R, Error) && CEData::DecodeObjectMod(R, Info) && !Info.LooseMod.IsNull()) ModsOfLoose->FindOrAdd(Info.LooseMod).Add(M);
				}
			}
		}
		const TArray<FFormKey>* L = ModsOfLoose->Find(ArgForm(C, 0));
		C.Result = Forms(L ? *L : TArray<FFormKey>(), TEXT("ObjectMod"));
	});
	Reg(TEXT("GetRecipeFilterKeywords"), [this, Forms](FNativeCall& C)
	{
		// COBJ FNAM: the category keywords it's listed under.
		TArray<FFormKey> Out;
		FRecordData R;
		if (ReadRecord(ArgForm(C, 0), R)) { const TConstArrayView<uint8> B = R.Get(Tag("FNAM")); for (int32 o = 0; o + 4 <= B.Num(); o += 4) { uint32 Id = 0; FMemory::Memcpy(&Id, B.GetData() + o, 4); if (Id) Out.Add(R.ResolveFormId(Id)); } }
		C.Result = Forms(Out, TEXT("Keyword"));
	});
	Reg(TEXT("DoArmorSlotsOverlap"), [this](FNativeCall& C)
	{
		FRecordData A, B;
		uint32 MA = 0, MB = 0;
		C.Result = SV::MakeBool(ReadRecord(ArgForm(C, 0), A) && ReadRecord(ArgForm(C, 1), B) && A.Read(Tag("BOD2"), 0, MA) && B.Read(Tag("BOD2"), 0, MB) && (MA & MB));
	});
	Reg(TEXT("GetFactionMembers"), [this, Call, Forms](FNativeCall& C)
	{
		FPlacement P;
		TArray<FFormKey> Out;
		const SV Faction = C.Args.IsValidIndex(0) ? C.Args[0] : SV();
		if (FindActorsNear && Faction.Type == EType::Object && LocateReference(PlayerReference(), P))
			for (const FFormKey& A : FindActorsNear(P.Position, 1.0e9f, true)) if (Call(TEXT("Actor"), TEXT("IsInFaction"), FormValue(A, TEXT("Actor")), { Faction }).AsBool()) Out.Add(A);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	Reg(TEXT("GetAliasID"), [this](FNativeCall& C)
	{
		const TSharedPtr<FScriptInstance> A = C.Args.IsValidIndex(0) && C.Args[0].Type == EType::Object ? C.Args[0].Object : nullptr;
		C.Result = SV::MakeInt(A ? AliasOf(A).Value : -1);
	});
	Reg(TEXT("IsScenePhaseRunning"), [this, Call](FNativeCall& C) { C.Result = SV::MakeBool(C.Args.IsValidIndex(0) && Call(TEXT("Scene"), TEXT("IsPlaying"), C.Args[0]).AsBool()); });
	Reg(TEXT("GetActorsInScene"), [this, Call, Forms](FNativeCall& C)
	{
		// The actors of the scene's quest aliases while it plays.
		TArray<FFormKey> Out;
		FRecordData R;
		FCEQuests* Q = GetQuests();
		const FFormKey Scene = ArgForm(C, 0);
		if (Q && ReadRecord(Scene, R) && C.Args.IsValidIndex(0) && Call(TEXT("Scene"), TEXT("IsPlaying"), C.Args[0]).AsBool())
		{
			const FFormKey Quest = R.GetFormKey(Tag("PNAM"));
			for (int32 i = 0; i < R.Count(Tag("ALID")); ++i) { int32 Id = -1; if (R.Read(Tag("ALID"), 0, Id, i)) { const FFormKey A = Q->GetAlias(Quest, Id); if (!A.IsNull()) Out.AddUnique(A); } }
		}
		C.Result = Forms(Out, TEXT("Actor"));
	});
	Reg(TEXT("GetRaceSizeType"), [this, Kept, KeptKey](FNativeCall& C) { const SV* K = Kept->Find(KeptKey(ArgForm(C, 0), TEXT("Size"))); C.Result = K ? *K : SV::MakeInt(1); });
	Reg(TEXT("SetRaceSizeType"), SetKept(TEXT("Size"), true));
	Reg(TEXT("SetUsesTemplate"), [](FNativeCall&) {});
	Reg(TEXT("UpdateMusicType"), [](FNativeCall&) {});
	Reg(TEXT("GetUseTargetForRadialBlur"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("GetUseTargetForDepthOfField"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("SetUseTargetForRadialBlur"), [](FNativeCall&) {});
	Reg(TEXT("SetUseTargetForDepthOfField"), [](FNativeCall&) {});
	Reg(TEXT("IsPackageActorAtTargetRef"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("GetPackageActorCount"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	Reg(TEXT("SetPlayerCharGenRace"), [](FNativeCall&) {});
	Reg(TEXT("SetPlayerFacialComplexityTexture"), [](FNativeCall&) {});

	// ================================================================ Conditions on a form, checked now
	// (holder, action ref, target ref, condition index (-1 all), identifiers, override values, override cases)
	auto Checked = [this, Int, Items](FNativeCall& C, int32 What)
	{
		FRecordData R;
		TArray<FCondition> Conditions;
		if (ReadRecord(ArgForm(C, 0), R)) CEData::DecodeConditions(R, Conditions);
		const FFormKey Subject = ArgForm(C, 1).IsNull() ? PlayerReference() : ArgForm(C, 1);
		const int32 Only = Int(C, 3, -1);
		const TArray<SV> Values = Items(C, 6), Cases = Items(C, 7);
		TArray<SV> Out;
		for (int32 i = 0; i < Conditions.Num(); ++i)
		{
			if (Only >= 0 && i != Only) continue;
			FCondition Cond = Conditions[i];
			if (Values.IsValidIndex(i)) Cond.Value = Values[i].AsFloat();
			if (Cases.IsValidIndex(i)) Cond.Compare = FCondition::ECompare(FMath::Clamp(Cases[i].AsInt(), 0, 5));
			const float Value = ScriptCondition(Cond, Subject, FFormKey()).Get(0.f);
			if (What == 0) Out.Add(SV::MakeBool(Cond.Test(Value, Cond.Value)));
			else if (What == 1) Out.Add(SV::MakeFloat(Value));
			else Out.Add(SV::MakeInt(int32(Cond.Compare)));
		}
		C.Result = GoeFormArray(What == 0 ? TEXT("Bool") : What == 1 ? TEXT("Float") : TEXT("Int"), MoveTemp(Out));
	};
	Reg(TEXT("GetConditionComparisonResults"), [Checked](FNativeCall& C) { Checked(C, 0); });
	Reg(TEXT("GetConditionComparisonValues"), [Checked](FNativeCall& C) { Checked(C, 1); });
	Reg(TEXT("GetConditionComparisonCases"), [Checked](FNativeCall& C) { Checked(C, 2); });

	// ================================================================ ProcessActors: FindActors over a given list
	Reg(TEXT("ProcessActors"), [this, Call, Items, Int, Float, Str, Forms](FNativeCall& C)
	{
		// (actors, must-have keywords, exclude keywords, must mode, exclude mode, origin, distance, life state, 3D loaded,
		//  hostile, sex, min level, max level, combat target, its keyword, name, return mode, order): modes 1 = all; states
		//  -1 any, 1 yes, 0 no; levels -1 no bound; nearest first when there's an origin.
		auto KeywordsAt = [&](int32 i) { TArray<FFormKey> K; for (const SV& X : Items(C, i)) if (X.Type == EType::Object) K.Add(FormOf(X.Object)); return K; };
		const TArray<FFormKey> Must = KeywordsAt(1), Not = KeywordsAt(2);
		const bool bMustAll = Int(C, 3) == 1, bNotAll = Int(C, 4) == 1;
		const FFormKey Origin = ArgForm(C, 5);
		const float Distance = Float(C, 6);
		const int32 Life = Int(C, 7, -1), Loaded = Int(C, 8, -1), Hostile = Int(C, 9, -1), Sex = Int(C, 10, -1), MinLevel = Int(C, 11, -1), MaxLevel = Int(C, 12, -1);
		const FFormKey Target = ArgForm(C, 13), TargetKw = ArgForm(C, 14);
		const FString Name = Str(C, 15);
		FPlacement O;
		const bool bOrigin = !Origin.IsNull() && LocateReference(Origin, O);
		TArray<TPair<float, FFormKey>> Kept;
		for (const SV& X : Items(C, 0))
		{
			if (X.Type != EType::Object) continue;
			const FFormKey A = FormOf(X.Object);
			auto Count = [&](const TArray<FFormKey>& K) { int32 N = 0; for (const FFormKey& W : K) N += ReferenceHasKeyword(A, W); return N; };
			if (Must.Num() && (bMustAll ? Count(Must) < Must.Num() : Count(Must) == 0)) continue;
			if (Not.Num() && (bNotAll ? Count(Not) == Not.Num() : Count(Not) > 0)) continue;
			float D = 0.f;
			FPlacement P;
			if (bOrigin) { if (!LocateReference(A, P)) continue; D = FVector3f::Dist(P.Position, O.Position); if (Distance > 0.f && D > Distance) continue; }
			if (Life >= 0 && Call(TEXT("Actor"), TEXT("IsDead"), X).AsBool() == (Life == 1)) continue;
			if (Loaded >= 0 && Call(TEXT("ObjectReference"), TEXT("Is3DLoaded"), X).AsBool() != (Loaded == 1)) continue;
			if (Hostile >= 0 && (ActorQuery && ActorQuery(A, TEXT("Hostile"), PlayerReference())) != (Hostile == 1)) continue;
			if (Sex >= 0) { const SV B = Call(TEXT("Actor"), TEXT("GetLeveledActorBase"), X); if (Call(TEXT("ActorBase"), TEXT("GetSex"), B).AsInt() != Sex) continue; }
			const int32 Level = (MinLevel >= 0 || MaxLevel >= 0) ? Call(TEXT("Actor"), TEXT("GetLevel"), X).AsInt() : 0;
			if (MinLevel >= 0 && Level < MinLevel) continue;
			if (MaxLevel >= 0 && Level > MaxLevel) continue;
			if (!Target.IsNull() || !TargetKw.IsNull())
			{
				const SV T = Call(TEXT("Actor"), TEXT("GetCombatTarget"), X);
				const FFormKey TK = T.Type == EType::Object ? FormOf(T.Object) : FFormKey();
				if (!Target.IsNull() && TK != Target) continue;
				if (!TargetKw.IsNull() && (TK.IsNull() || !ReferenceHasKeyword(TK, TargetKw))) continue;
			}
			if (!Name.IsEmpty() && !Call(TEXT("ObjectReference"), TEXT("GetDisplayName"), X).AsString().Contains(Name)) continue;
			Kept.Emplace(D, A);
		}
		if (bOrigin) Kept.Sort([](const TPair<float, FFormKey>& A, const TPair<float, FFormKey>& B) { return A.Key < B.Key; });
		TArray<FFormKey> Out;
		for (const TPair<float, FFormKey>& K : Kept) Out.Add(K.Value);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	Reg(TEXT("LogPersistentRefs"), [this](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> D = GameData();
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: GoE LogPersistentRefs: %d persistent references in the load order"), D ? D->GetDatabase().GetAllPersistentReferences().Num() : 0);
		C.Result = SV::MakeBool(true);
	});
}
