// SPDX-License-Identifier: MIT
// Forms by id and plugin, globals, form lists, keywords on forms, game settings, messages; and the natives of F4SE
// (its own script and its additions to the game's classes) and of F4SE plugins scripts commonly call (MCM).
//
// F4SE's natives are declared by F4SE's own .pex files in the load order (they replace the game's Form.pex,
// Actor.pex... with versions declaring more natives). Nothing of F4SE is loaded: each declaration is matched here by
// class and name, as any other native, so scripts written for F4SE run where their natives are implemented, and get
// the declared type's default (logged once) where they aren't. A load order without F4SE has no such declarations.
#include "CEWorld/CEDamage.h"
#include "CEData/ItemRecords.h"
#include "CEWorld/CEInventory.h"
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "Misc/Paths.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "Misc/FileHelper.h"
#include "HAL/IConsoleManager.h"

using namespace CEScript;

static TAutoConsoleVariable<FString> CVarF4SEVersion(TEXT("ce.Scripts.F4SEVersion"), TEXT("0.6.23"),
	TEXT("The F4SE version scripts are told (major.minor.beta[.release]). F4SE itself is never loaded."));
static TAutoConsoleVariable<int32> CVarSupVersion(TEXT("ce.Scripts.SupF4SEVersion"), 1000,
	TEXT("The SUP F4SE version scripts are told (SUP_F4SE.GetSUPF4SEVersion). Only the SUP functions the engine has work."));
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;

	/** [Section] name=value lines, keyed "name:section" in lower case (MCM's setting ids). */
	void ParseIni(const FString& Text, TMap<FString, FString>& Out)
	{
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines);
		FString Section;
		for (const FString& Raw : Lines)
		{
			const FString Line = Raw.TrimStartAndEnd();
			if (Line.IsEmpty() || Line[0] == ';' || Line[0] == '#') continue;
			if (Line[0] == '[')
			{
				Section = Line.Mid(1, Line.Len() - 2).TrimStartAndEnd().ToLower();
				continue;
			}
			FString Key, Value;
			if (!Line.Split(TEXT("="), &Key, &Value)) continue;
			// A comment after the value starts with whitespace then ';' (values themselves have ';': "103;0" hotkeys, saved slots).
			for (int32 i = 1; i < Value.Len(); ++i)
			{
				if (Value[i] == ';' && FChar::IsWhitespace(Value[i - 1])) { Value.LeftInline(i); break; }
			}
			if (Value.StartsWith(TEXT(";"))) Value.Reset();
			Out.Add(Key.TrimStartAndEnd().ToLower() + TEXT(":") + Section, Value.TrimStartAndEnd());
		}
	}
}

void CEScriptDetail::ParseModIni(const FString& Text, TMap<FString, FString>& Out) { ParseIni(Text, Out); }

TMap<FString, FString>& UCEScriptSubsystem::McmSettings(const FString& ModName)
{
	if (!State && !EnsureVM())
	{
		// No scripts here (a client, or scripts off): nothing kept.
		static TMap<FString, FString> None;
		None.Reset();
		return None;
	}
	TSharedPtr<TMap<FString, FString>>& Settings = State->McmSettings.FindOrAdd(ModName.ToLower());
	if (!Settings)
	{
		Settings = MakeShared<TMap<FString, FString>>();
		const TSharedPtr<const FCEGameData> Data = GameData();
		// As MCM reads them: the mod's defaults, then its settings file.
		for (const FString& Path : { FString::Printf(TEXT("mcm/config/%s/settings.ini"), *ModName), FString::Printf(TEXT("mcm/settings/%s.ini"), *ModName) })
		{
			TArray64<uint8> Bytes;
			FString Error;
			if (!Data || !Data->GetVfs().ReadFile(Path.ToLower(), Bytes, Error)) continue;
			FString Text;
			FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
			ParseIni(Text, *Settings);
		}
		// Then the player's changes from the mod settings menu (ours: the game's files are never written).
		FString Text;
		if (FFileHelper::LoadFileToString(Text, *FPaths::Combine(FCEGameData::SavedDir(), TEXT("MCM"), TEXT("Settings"), ModName + TEXT(".ini"))))
		{
			TMap<FString, FString> Changed;
			ParseIni(Text, Changed);
			State->McmChanged.FindOrAdd(ModName.ToLower()).Append(Changed);
			Settings->Append(Changed);
		}
	}
	return *Settings;
}

void UCEScriptSubsystem::SetGivenName(const FFormKey& Form, const FString& Name)
{
	if (Form.IsNull() || !State) return;
	if (Name.IsEmpty()) State->FormNames.Remove(Form);
	else State->FormNames.Add(Form, Name);
}

FString UCEScriptSubsystem::GetGivenName(const FFormKey& Form) const
{
	const FString* Given = State ? State->FormNames.Find(Form) : nullptr;
	return Given ? *Given : FString();
}

const TMap<FFormKey, FString>& UCEScriptSubsystem::GetGivenNames() const
{
	static const TMap<FFormKey, FString> None;
	return State ? State->FormNames : None;
}

void UCEScriptSubsystem::RegisterFormNatives()
{
	FScriptVM& V = *VM;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return;
	for (const FLoadOrder::FEntry& Entry : Data->GetLoadOrder().GetEntries()) State->Plugins.Add(Entry.Name.ToString().ToLower());

	// The game's full form ids: a plugin's load index (or FE + light index) above its local id.
	auto FullFormId = [Data](const FFormKey& Form) -> int32
	{
		const FLoadOrder::FEntry* Entry = Data->GetLoadOrder().Find(Form.Plugin);
		if (!Entry) return int32(Form.LocalId);
		if (Entry->LightIndex != INDEX_NONE) return int32(0xFE000000u | (uint32(Entry->LightIndex) << 12) | (Form.LocalId & 0xFFF));
		return int32((uint32(FMath::Max(Entry->FullIndex, 0)) << 24) | (Form.LocalId & 0xFFFFFF));
	};
	auto FromFile = [Data](uint32 Id, const FString& File) -> FFormKey
	{
		const FLoadOrder::FEntry* Entry = Data->GetLoadOrder().Find(FName(*File));
		if (!Entry) return FFormKey();
		const FFormKey Key(Entry->Name, Entry->LightIndex != INDEX_NONE ? (Id & 0xFFF) : (Id & 0xFFFFFF));
		return Data->GetDatabase().Find(Key) ? Key : FFormKey();
	};
	auto FromFullId = [Data](uint32 Id) -> FFormKey
	{
		const uint32 Index = Id >> 24;
		for (const FLoadOrder::FEntry& Entry : Data->GetLoadOrder().GetEntries())
		{
			const bool bMatch = Index == 0xFE ? Entry.LightIndex == int32((Id >> 12) & 0xFFF) : Entry.FullIndex == int32(Index);
			if (!bMatch) continue;
			const FFormKey Key(Entry.Name, Index == 0xFE ? (Id & 0xFFF) : (Id & 0xFFFFFF));
			return Data->GetDatabase().Find(Key) ? Key : FFormKey();
		}
		return FFormKey();
	};

	// ---------------------------------------------------------------- Game
	const FName Game(TEXT("Game"));
	V.RegisterNative(Game, TEXT("GetFormFromFile"), [this, FromFile](FNativeCall& C)
	{
		const FFormKey Form = C.Args.Num() >= 2 ? FromFile(uint32(C.Args[0].AsInt()), C.Args[1].AsString()) : FFormKey();
		C.Result = FormValue(Form, TEXT("Form"));
	});
	V.RegisterNative(Game, TEXT("GetForm"), [this, FromFullId](FNativeCall& C)
	{
		C.Result = FormValue(C.Args.Num() ? FromFullId(uint32(C.Args[0].AsInt())) : FFormKey(), TEXT("Form"));
	});
	V.RegisterNative(Game, TEXT("IsPluginInstalled"), [this](FNativeCall& C)
	{
		C.Result = SV::MakeBool(C.Args.Num() && State->Plugins.Contains(C.Args[0].AsString().ToLower()));
	});
	// Game settings (GMST): scripts' changes, else the record's value.
	auto Setting = [this, Data](const FString& Name, float& Out, FString* OutString) -> bool
	{
		if (const float* Set = State->GameSettings.Find(Name.ToLower()))
		{
			Out = *Set;
			return true;
		}
		const FFormKey Form = Data->GetDatabase().FindByEditorId(Tag("GMST"), Name);
		FRecordData R;
		if (!ReadRecord(Form, R)) return CEWorld::BuiltInGameSetting(Name, Out);
		const TConstArrayView<uint8> Value = R.Get(Tag("DATA"));
		const TCHAR Kind = Name.IsEmpty() ? 0 : FChar::ToLower(Name[0]);
		if (Kind == 's' && OutString) { *OutString = Data->GetText(R, Tag("DATA")); return true; }
		if (Value.Num() < 4) return false;
		if (Kind == 'f') FMemory::Memcpy(&Out, Value.GetData(), 4);
		else { int32 I; FMemory::Memcpy(&I, Value.GetData(), 4); Out = Kind == 'b' ? float(I != 0) : float(I); }
		return true;
	};
	V.RegisterNative(Game, TEXT("GetGameSettingFloat"), [Setting](FNativeCall& C) { float F = 0.f; if (C.Args.Num()) Setting(C.Args[0].AsString(), F, nullptr); C.Result = SV::MakeFloat(F); });
	V.RegisterNative(Game, TEXT("GetGameSettingInt"), [Setting](FNativeCall& C) { float F = 0.f; if (C.Args.Num()) Setting(C.Args[0].AsString(), F, nullptr); C.Result = SV::MakeInt(int32(F)); });
	V.RegisterNative(Game, TEXT("GetGameSettingString"), [Setting](FNativeCall& C) { float F = 0.f; FString S; if (C.Args.Num()) Setting(C.Args[0].AsString(), F, &S); C.Result = SV::MakeString(S); });
	for (const TCHAR* Name : { TEXT("SetGameSettingFloat"), TEXT("SetGameSettingInt"), TEXT("SetGameSettingBool") })
	{
		V.RegisterNative(Game, Name, [this](FNativeCall& C)
		{
			if (C.Args.Num() < 2) return;
			const FString Key = C.Args[0].AsString();
			// (A difficulty multiplier of 0 is what a script that read one from us before they had their built-in
			// values wrote back: nobody's damage would count. Refused.)
			float BuiltIn = 0.f;
			if (C.Args[1].AsFloat() == 0.f && CEWorld::BuiltInGameSetting(Key, BuiltIn))
			{
				UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s set to 0 refused (the game's own is %.2f)"), *Key, BuiltIn);
				return;
			}
			State->GameSettings.Add(Key.ToLower(), C.Args[1].AsFloat());
		});
	}
	V.RegisterNative(Game, TEXT("RewardPlayerXP"), [this](FNativeCall& C)
	{
		const int32 Amount = C.Args.Num() ? C.Args[0].AsInt() : 0;
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: the player is rewarded %d XP"), Amount);
		if (RewardPlayerXP && Amount > 0) RewardPlayerXP(Amount);
	});

	// ---------------------------------------------------------------- Form
	const FName Form(TEXT("Form"));
	V.RegisterNative(Form, TEXT("GetFormID"), [this, FullFormId](FNativeCall& C) { C.Result = SV::MakeInt(FullFormId(FormOf(C.Self))); });
	V.RegisterNative(Form, TEXT("GetName"), [this, Data](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		const FString* Given = State->FormNames.Find(Me);
		C.Result = SV::MakeString(Given ? *Given : Data->GetDisplayName(Me));
	});
	V.RegisterNative(Form, TEXT("SetName"), [this](FNativeCall& C) { if (C.Args.Num() > 0) SetGivenName(FormOf(C.Self), C.Args[0].AsString()); });
	// Rename Anything (rename_anything.dll): a reference's own name, set or taken off (an empty name), never its base's.
	if (Data && Data->HasF4sePlugin(TEXT("rename_anything.dll")))
	{
		V.RegisterNative(TEXT("RenameAnything"), TEXT("GetRefName"), [this, Data](FNativeCall& C)
		{
			const FFormKey Ref = ArgForm(C, 0);
			const FString Given = GetGivenName(Ref);
			C.Result = SV::MakeString(!Given.IsEmpty() ? Given : Data->GetDisplayName(ReferenceBase(Ref)));
		});
		V.RegisterNative(TEXT("RenameAnything"), TEXT("SetRefName"), [this](FNativeCall& C)
		{
			const FFormKey Ref = ArgForm(C, 0);
			if (!Ref.IsNull()) SetGivenName(Ref, C.Args.Num() > 1 ? C.Args[1].AsString() : FString());
			C.Result = SV::MakeBool(!Ref.IsNull());
		});
	}
	// F4SE biped slot masks (Armor, ArmorAddon, Race: BOD2's first word; bit n = slot 30 + n).
	auto SlotMaskOf = [this](const FFormKey& F) -> int32
	{
		if (const int32* Set = State->SlotMasks.Find(F)) return *Set;
		FRecordData R;
		uint32 Mask = 0;
		return ReadRecord(F, R) && R.Read(Tag("BOD2"), 0, Mask) ? int32(Mask) : 0;
	};
	V.RegisterNative(Form, TEXT("GetSlotMask"), [this, SlotMaskOf](FNativeCall& C) { C.Result = SV::MakeInt(SlotMaskOf(FormOf(C.Self))); });
	V.RegisterNative(Form, TEXT("SetSlotMask"), [this](FNativeCall& C) { if (C.Args.Num()) State->SlotMasks.Add(FormOf(C.Self), C.Args[0].AsInt()); });
	V.RegisterNative(Form, TEXT("AddSlotToMask"), [this, SlotMaskOf](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		const int32 Mask = SlotMaskOf(Me) | (C.Args.Num() ? C.Args[0].AsInt() : 0);
		State->SlotMasks.Add(Me, Mask);
		C.Result = SV::MakeInt(Mask);
	});
	V.RegisterNative(Form, TEXT("RemoveSlotFromMask"), [this, SlotMaskOf](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		const int32 Mask = SlotMaskOf(Me) & ~(C.Args.Num() ? C.Args[0].AsInt() : 0);
		State->SlotMasks.Add(Me, Mask);
		C.Result = SV::MakeInt(Mask);
	});
	// GetMaskForSlot(slot): the mask of CK slot 30-61.
	V.RegisterNative(Form, TEXT("GetMaskForSlot"), [](FNativeCall& C)
	{
		const int32 Slot = C.Args.Num() ? C.Args[0].AsInt() : 0;
		C.Result = SV::MakeInt(Slot >= 30 && Slot <= 61 ? int32(1u << (Slot - 30)) : 0);
	});
	V.RegisterNative(Form, TEXT("GetEditorID"), [this](FNativeCall& C) { FRecordData R; C.Result = SV::MakeString(ReadRecord(FormOf(C.Self), R) ? R.GetString(Tag("EDID")) : FString()); });
	// Keywords: the record's (KWDA) plus scripts' changes on references (see the reference natives).
	auto FormHasKeyword = [this](const FFormKey& Target, const FFormKey& Keyword)
	{
		if (Keyword.IsNull()) return false;
		if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Target); Removed && Removed->Contains(Keyword)) return false;
		if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(Target); Added && Added->Contains(Keyword)) return true;
		FRecordData R;
		if (!ReadRecord(Target, R)) return false;
		const TConstArrayView<uint8> K = R.Get(Tag("KWDA"));
		for (int32 o = 0; o + 4 <= K.Num(); o += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, K.GetData() + o, 4);
			if (R.ResolveFormId(Id) == Keyword) return true;
		}
		return false;
	};
	V.RegisterNative(Form, TEXT("HasKeyword"), [this, FormHasKeyword](FNativeCall& C) { C.Result = SV::MakeBool(FormHasKeyword(FormOf(C.Self), ArgForm(C, 0))); });
	// Any keyword in a form list: its record's and those scripts added, a list in it counting as its keywords. A
	// reference has its base's and mods' keywords too (the legendary quest's rules look at the weapon it placed).
	V.RegisterNative(Form, TEXT("HasKeywordInFormList"), [this, FormHasKeyword](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		const uint32 MyType = FormType(Me);
		const bool bReference = MyType == Tag("REFR") || MyType == Tag("ACHR") || State->Created.Contains(Me) || State->InContainer.Contains(Me);
		TFunction<bool(const FFormKey&, int32)> Any = [&](const FFormKey& List, int32 Depth) -> bool
		{
			FRecordData R;
			TArray<FFormKey> Forms;
			if (ReadRecord(List, R))
			{
				for (int32 i = 0; i < R.Count(Tag("LNAM")); ++i)
				{
					uint32 Id = 0;
					if (R.Read(Tag("LNAM"), 0, Id, i) && Id) Forms.Add(R.ResolveFormId(Id));
				}
			}
			if (const TArray<FFormKey>* Added = State->ListAdded.Find(List)) Forms.Append(*Added);
			for (const FFormKey& F : Forms)
			{
				if (FormType(F) == Tag("FLST")) { if (Depth < 4 && Any(F, Depth + 1)) return true; continue; }
				if (bReference && ReferenceKeywordCheck ? ReferenceKeywordCheck(Me, F) : FormHasKeyword(Me, F)) return true;
			}
			return false;
		};
		C.Result = SV::MakeBool(Any(ArgForm(C, 0), 0));
	});
	auto ItemField = [this](const FFormKey& Item, int32 WhichValue) -> float
	{
		// The item as decoded (WEAP keeps them in DNAM), scripts' base edits applied; else DATA: value (int), weight (float).
		const TSharedPtr<const FCEGameData> Data = GameData();
		FItemRecordInfo Info;
		if (Data && CEWorld::ReadItem(*Data, Item, Info) && Info.Kind != EItemKind::None) return WhichValue == 0 ? float(Info.Value) : Info.Weight;
		FRecordData R;
		if (!ReadRecord(Item, R)) return 0.f;
		int32 Value = 0;
		float Weight = 0.f;
		R.Read(Tag("DATA"), 0, Value);
		R.Read(Tag("DATA"), 4, Weight);
		return WhichValue == 0 ? float(Value) : Weight;
	};
	V.RegisterNative(Form, TEXT("GetGoldValue"), [this, ItemField](FNativeCall& C) { C.Result = SV::MakeInt(int32(ItemField(FormOf(C.Self), 0))); });
	V.RegisterNative(Form, TEXT("GetWeight"), [this, ItemField](FNativeCall& C) { C.Result = SV::MakeFloat(ItemField(FormOf(C.Self), 1)); });
	// F4SE: SetGoldValue / SetWeight change the base form (every copy; CEWorld::ReadItem gives them).
	auto SetBase = [this](const FFormKey& Item, FCEItemEdit::EStat Stat, float Value)
	{
		if (Item.IsNull()) return;
		State->BaseItemEdits.FindOrAdd(Item).Stats.Add(uint8(Stat), Value);
		CEWorld::SetBaseItemEdits(State->BaseItemEdits);
		++State->WeaponEditRevision;
	};
	V.RegisterNative(Form, TEXT("SetGoldValue"), [this, SetBase](FNativeCall& C) { SetBase(FormOf(C.Self), FCEItemEdit::Value, float(FMath::Max(C.Args.Num() ? C.Args[0].AsInt() : 0, 0))); });
	V.RegisterNative(Form, TEXT("SetWeight"), [this, SetBase](FNativeCall& C) { SetBase(FormOf(C.Self), FCEItemEdit::Weight, FMath::Max(C.Args.Num() ? C.Args[0].AsFloat() : 0.f, 0.f)); });
	V.RegisterNative(Form, TEXT("PlayerKnows"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });

	// ---------------------------------------------------------------- Faction: the player's crimes against it
	const FName FactionType(TEXT("Faction"));
	auto CrimeGold = [this](FNativeCall& C, int32 Kind) { C.Result = SV::MakeInt(GetPlayerCrimeGold ? GetPlayerCrimeGold(FormOf(C.Self), Kind) : 0); };
	V.RegisterNative(FactionType, TEXT("GetCrimeGold"), [CrimeGold](FNativeCall& C) { CrimeGold(C, 0); });
	V.RegisterNative(FactionType, TEXT("GetCrimeGoldNonViolent"), [CrimeGold](FNativeCall& C) { CrimeGold(C, 1); });
	V.RegisterNative(FactionType, TEXT("GetCrimeGoldViolent"), [CrimeGold](FNativeCall& C) { CrimeGold(C, 2); });
	V.RegisterNative(FactionType, TEXT("ModCrimeGold"), [this](FNativeCall& C)
	{
		// (amount, violent)
		if (SetPlayerCrimeGold && C.Args.Num()) SetPlayerCrimeGold(FormOf(C.Self), C.Args[0].AsInt(), C.Args.Num() > 1 && C.Args[1].AsBool() ? 2 : 1, true);
	});
	V.RegisterNative(FactionType, TEXT("SetCrimeGold"), [this](FNativeCall& C) { if (SetPlayerCrimeGold && C.Args.Num()) SetPlayerCrimeGold(FormOf(C.Self), C.Args[0].AsInt(), 1, false); });
	V.RegisterNative(FactionType, TEXT("SetCrimeGoldViolent"), [this](FNativeCall& C) { if (SetPlayerCrimeGold && C.Args.Num()) SetPlayerCrimeGold(FormOf(C.Self), C.Args[0].AsInt(), 2, false); });
	V.RegisterNative(FactionType, TEXT("PlayerPayCrimeGold"), [this](FNativeCall& C)
	{
		// Paid off: no gold, no hostility (no jail: the game's has none either).
		if (SetPlayerCrimeGold) SetPlayerCrimeGold(FormOf(C.Self), 0, 0, false);
		if (SetPlayerEnemy) SetPlayerEnemy(FormOf(C.Self), false);
	});
	V.RegisterNative(FactionType, TEXT("IsPlayerEnemy"), [this](FNativeCall& C) { C.Result = SV::MakeBool(IsPlayerEnemy && IsPlayerEnemy(FormOf(C.Self))); });
	V.RegisterNative(FactionType, TEXT("SetPlayerEnemy"), [this](FNativeCall& C) { if (SetPlayerEnemy) SetPlayerEnemy(FormOf(C.Self), C.Args.Num() ? C.Args[0].AsBool() : true); });
	V.RegisterNative(FactionType, TEXT("SendAssaultAlarm"), [](FNativeCall&) {});
	V.RegisterNative(FactionType, TEXT("GetFactionReaction"), [this](FNativeCall& C)
	{
		// Of the faction towards an actor: through its XNAM to the actor's factions (0 neutral, 1 enemy, 2 ally, 3 friend).
		int32 Out = 0;
		FRecordData R;
		const FFormKey Other = ArgForm(C, 0);
		if (ReadRecord(FormOf(C.Self), R))
		{
			for (int32 i = 0; i < R.Count(Tag("XNAM")); ++i)
			{
				const TConstArrayView<uint8> B = R.Get(Tag("XNAM"), i);
				uint32 Id = 0;
				if (B.Num() >= 12 && R.Read(Tag("XNAM"), 0, Id, i) && GetFactionRank(Other, R.ResolveFormId(Id)) >= 0) Out = FMath::Max<int32>(Out, B[8]);
			}
		}
		C.Result = SV::MakeInt(Out);
	});

	// ---------------------------------------------------------------- GlobalVariable
	const FName Global(TEXT("GlobalVariable"));
	auto GetGlobal = [this](const FFormKey& G) { return GlobalValue(G); };
	V.RegisterNative(Global, TEXT("GetValue"), [this, GetGlobal](FNativeCall& C) { C.Result = SV::MakeFloat(GetGlobal(FormOf(C.Self))); });
	V.RegisterNative(Global, TEXT("GetValueInt"), [this, GetGlobal](FNativeCall& C) { C.Result = SV::MakeInt(int32(GetGlobal(FormOf(C.Self)))); });
	V.RegisterNative(Global, TEXT("SetValue"), [this](FNativeCall& C) { SetGlobalValue(FormOf(C.Self), C.Args.Num() ? C.Args[0].AsFloat() : 0.f); });
	V.RegisterNative(Global, TEXT("SetValueInt"), [this](FNativeCall& C) { SetGlobalValue(FormOf(C.Self), C.Args.Num() ? float(C.Args[0].AsInt()) : 0.f); });
	V.RegisterNative(Global, TEXT("Mod"), [this, GetGlobal](FNativeCall& C)
	{
		const FFormKey G = FormOf(C.Self);
		const float Value = GetGlobal(G) + (C.Args.Num() ? C.Args[0].AsFloat() : 0.f);
		SetGlobalValue(G, Value);
		C.Result = SV::MakeFloat(Value);
	});

	// ---------------------------------------------------------------- FormList: the record's forms (LNAM) then scripts' additions
	const FName List(TEXT("FormList"));
	auto ListForms = [this](const FFormKey& L)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		if (ReadRecord(L, R))
		{
			for (int32 i = 0; i < R.Count(Tag("LNAM")); ++i)
			{
				const TConstArrayView<uint8> B = R.Get(Tag("LNAM"), i);
				uint32 Id = 0;
				if (B.Num() >= 4) FMemory::Memcpy(&Id, B.GetData(), 4);
				if (Id) Out.Add(R.ResolveFormId(Id));
			}
		}
		if (const TArray<FFormKey>* Added = State->ListAdded.Find(L)) Out.Append(*Added);
		return Out;
	};
	V.RegisterNative(List, TEXT("GetSize"), [this, ListForms](FNativeCall& C) { C.Result = SV::MakeInt(ListForms(FormOf(C.Self)).Num()); });
	V.RegisterNative(List, TEXT("GetAt"), [this, ListForms](FNativeCall& C)
	{
		const TArray<FFormKey> Forms = ListForms(FormOf(C.Self));
		const int32 i = C.Args.Num() ? C.Args[0].AsInt() : -1;
		C.Result = Forms.IsValidIndex(i) ? FormValue(Forms[i], TEXT("Form")) : SV();
	});
	V.RegisterNative(List, TEXT("HasForm"), [this, ListForms](FNativeCall& C) { C.Result = SV::MakeBool(ListForms(FormOf(C.Self)).Contains(ArgForm(C, 0))); });
	V.RegisterNative(List, TEXT("Find"), [this, ListForms](FNativeCall& C) { C.Result = SV::MakeInt(ListForms(FormOf(C.Self)).IndexOfByKey(ArgForm(C, 0))); });
	V.RegisterNative(List, TEXT("AddForm"), [this](FNativeCall& C)
	{
		const FFormKey Item = ArgForm(C, 0);
		if (!Item.IsNull()) State->ListAdded.FindOrAdd(FormOf(C.Self)).AddUnique(Item);
	});
	V.RegisterNative(List, TEXT("RemoveAddedForm"), [this](FNativeCall& C)
	{
		if (TArray<FFormKey>* Added = State->ListAdded.Find(FormOf(C.Self))) Added->Remove(ArgForm(C, 0));
	});
	V.RegisterNative(List, TEXT("Revert"), [this](FNativeCall& C) { State->ListAdded.Remove(FormOf(C.Self)); });
	V.RegisterNative(List, TEXT("GetArray"), [this, ListForms](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("Form");
		for (const FFormKey& F : ListForms(FormOf(C.Self))) Array->Items.Add(FormValue(F, TEXT("Form")));
		C.Result = SV::MakeArray(Array);
	});
	// Leveled lists: what scripts add (form, level, count) is laid into the list wherever it's read (spawns, loot).
	for (const TCHAR* Leveled : { TEXT("LeveledItem"), TEXT("LeveledActor") })
	{
		V.RegisterNative(Leveled, TEXT("AddForm"), [this](FNativeCall& C)
		{
			const FFormKey Form = ArgForm(C, 0);
			if (Form.IsNull()) return;
			FCELeveledInjections::FEntry Entry;
			Entry.Form = Form;
			Entry.Level = C.Args.Num() > 1 ? FMath::Max(1, C.Args[1].AsInt()) : 1;
			Entry.Count = C.Args.Num() > 2 ? FMath::Max(1, C.Args[2].AsInt()) : 1;
			State->LeveledAdded.FindOrAdd(FormOf(C.Self)).Add(Entry);
			State->PushLeveledAdded();
		});
		V.RegisterNative(Leveled, TEXT("Revert"), [this](FNativeCall& C)
		{
			if (State->LeveledAdded.Remove(FormOf(C.Self))) State->PushLeveledAdded();
		});
	}

	// ---------------------------------------------------------------- Message: a notification, or a message box the player answers
	const FName Message(TEXT("Message"));
	auto ShowMessage = [this, Data](FNativeCall& C)
	{
		FRecordData R;
		const FFormKey Me = FormOf(C.Self);
		FString Text = ReadRecord(Me, R) ? Data->GetText(R, Tag("DESC")) : FString();
		// (No text: its title, else none: a box of buttons alone, as Conquest's campsite menu is. Not the editor ID.)
		if (Text.IsEmpty() && R.Type == Tag("MESG")) Text = Data->GetText(R, Tag("FULL"));
		// %.0f and friends take the call's numbers, in turn, at their precision; %% is a percent sign.
		{
			FString Out;
			int32 Next = 0;
			for (int32 p = 0; p < Text.Len(); ++p)
			{
				if (Text[p] != TEXT('%')) { Out.AppendChar(Text[p]); continue; }
				if (p + 1 < Text.Len() && Text[p + 1] == TEXT('%')) { Out.AppendChar(TEXT('%')); ++p; continue; }
				int32 End = p + 1, Precision = -1;
				while (End < Text.Len() && (FChar::IsDigit(Text[End]) || Text[End] == TEXT('-') || Text[End] == TEXT('+') || Text[End] == TEXT(' '))) ++End;
				if (End < Text.Len() && Text[End] == TEXT('.'))
				{
					int32 Digits = End + 1;
					while (Digits < Text.Len() && FChar::IsDigit(Text[Digits])) ++Digits;
					Precision = FCString::Atoi(*Text.Mid(End + 1, Digits - End - 1));
					End = Digits;
				}
				if (End >= Text.Len() || !FChar::IsAlpha(Text[End])) { Out.AppendChar(Text[p]); continue; }
				const float V = C.Args.IsValidIndex(Next) ? C.Args[Next].AsFloat() : 0.f;
				++Next;
				const TCHAR Kind = FChar::ToLower(Text[End]);
				if (Kind == TEXT('d') || Kind == TEXT('i') || Kind == TEXT('u')) Out += FString::Printf(TEXT("%d"), FMath::RoundToInt(V));
				else Out += FString::Printf(TEXT("%.*f"), FMath::Clamp(Precision < 0 ? 6 : Precision, 0, 9), V);
				p = End;
			}
			Text = MoveTemp(Out);
		}
		// Its quest's alias names, globals and script-set tokens (<Alias=...>, <Global=...>, <Token.Name=...>).
		Text = ExpandQuestText(R.GetFormKey(Tag("QNAM")), Text);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: message %s: %s"), *Me.ToString(), *Text);
		// A message box (DNAM bit 0): the player picks a button, and the script carries on with its index.
		uint32 Flags = 0;
		R.Read(Tag("DNAM"), 0, Flags);
		if ((Flags & 1) && ShowMessageBox && C.Self && !Text.StartsWith(TEXT("|HUDFramework|")))
		{
			FCEMessageBox Box;
			Box.Text = Text;
			Box.Title = Data->GetDisplayName(Me);
			const FLoadOrder::FEntry* Plugin = Data->GetLoadOrder().Find(R.Plugin);
			const bool bLocalized = Plugin && Plugin->Header.IsLocalized();
			for (int32 i = 0; i < R.Count(Tag("ITXT")); ++i)
			{
				const TConstArrayView<uint8> Field = R.Get(Tag("ITXT"), i);
				FString Button;
				if (bLocalized && Field.Num() == 4)
				{
					uint32 Id = 0;
					FMemory::Memcpy(&Id, Field.GetData(), 4);
					Button = Data->GetLocalizedString(R.Plugin, Id);
				}
				else if (Field.Num())
				{
					Button = FString(UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(Field.GetData())));
				}
				Box.Buttons.Add(Button.IsEmpty() ? FString::Printf(TEXT("%d"), i + 1) : Button);
			}
			if (Box.Buttons.IsEmpty()) Box.Buttons.Add(TEXT("OK"));
			const uint64 Stack = C.StackId;
			TWeakObjectPtr<UCEScriptSubsystem> WeakThis(this);
			if (ShowMessageBox(Box, [WeakThis, Stack, Me](int32 Chosen)
			{
				if (!WeakThis.IsValid() || !WeakThis->VM) return;
				UE_LOG(LogCEWorld, Log, TEXT("Scripts: message box %s: button %d chosen"), *Me.ToString(), Chosen);
				WeakThis->VM->Resume(Stack, FScriptValue::MakeInt(Chosen));
			}))
			{
				C.bPending = true;
				return;
			}
		}
		// HUDFramework's widgets talk through messages ("|HUDFramework|GenericUpdate|...") its HUD movie takes before
		// they're shown: the HUD passes those to the widgets.
		if (ShowNotification && !Text.IsEmpty()) ShowNotification(Text);
		C.Result = SV::MakeInt(0);
	};
	// Debug.MessageBox(text): a box with OK; the script doesn't wait for it.
	V.RegisterNative(FName(TEXT("Debug")), TEXT("MessageBox"), [this](FNativeCall& C)
	{
		const FString Text = C.Args.Num() ? C.Args[0].AsString() : FString();
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: Debug.MessageBox: %s"), *Text);
		if (!ShowMessageBox || Text.IsEmpty()) return;
		FCEMessageBox Box;
		Box.Text = Text;
		Box.Buttons.Add(TEXT("OK"));
		ShowMessageBox(Box, [](int32) {});
	});
	V.RegisterNative(FName(TEXT("Debug")), TEXT("Notification"), [this](FNativeCall& C)
	{
		const FString Text = C.Args.Num() ? C.Args[0].AsString() : FString();
		if (ShowNotification && !Text.IsEmpty()) ShowNotification(Text);
	});
	V.RegisterNative(FName(TEXT("Game")), TEXT("ShowPerkVaultBoyOnHUD"), [this](FNativeCall& C)
	{
		const FString Swf = C.Args.Num() ? C.Args[0].AsString() : FString();
		const FFormKey Sound = C.Args.Num() > 1 ? FormOf(C.Args[1].Object) : FFormKey();
		// Only a movie: HUD mods pass their own commands through it ("| HUDFramework | LoadWidget | ..."), for the
		// HUD's widgets (as notifications are).
		if (Swf.Contains(TEXT("|")) && ShowNotification) ShowNotification(Swf);
		else if (ShowVaultBoy && Swf.EndsWith(TEXT(".swf"), ESearchCase::IgnoreCase)) ShowVaultBoy(Swf, Sound);
	});
	// HUDFramework's own F4SE plugin's functions (its scripts use notifications instead, but these say the same).
	const FName HudFrameworkNative(TEXT("HUDFrameworkNative"));
	V.RegisterNative(HudFrameworkNative, TEXT("SendMessageRaw"), [this](FNativeCall& C)
	{
		if (ShowNotification && C.Args.Num()) ShowNotification(C.Args[0].AsString());
	});
	V.RegisterNative(HudFrameworkNative, TEXT("SendMessage"), [this](FNativeCall& C)
	{
		if (!ShowNotification || C.Args.Num() < 2) return;
		FString Text = FString::Printf(TEXT("| %s | %d |"), *C.Args[0].AsString(), C.Args[1].AsInt());
		for (int32 i = 2; i < C.Args.Num(); ++i) Text += FString::Printf(TEXT(" %g |"), C.Args[i].AsFloat());
		ShowNotification(Text);
	});
	V.RegisterNative(Message, TEXT("Show"), ShowMessage);
	V.RegisterNative(Message, TEXT("ShowAsHelpMessage"), ShowMessage);
	V.RegisterNative(Message, TEXT("ResetHelpMessage"), [](FNativeCall&) {});
	V.RegisterNative(Message, TEXT("UnshowAsHelpMessage"), [](FNativeCall&) {});
	V.RegisterNative(Message, TEXT("ClearHelpMessages"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- F4SE
	// The version reported (ce.Scripts.F4SEVersion) is only for scripts that check it before using F4SE functions:
	// nothing here depends on a game executable's version, so a game update changes nothing for these natives.
	const FName F4SE(TEXT("F4SE"));
	auto VersionPart = [](int32 Part)
	{
		TArray<FString> Parts;
		CVarF4SEVersion.GetValueOnGameThread().ParseIntoArray(Parts, TEXT("."));
		return Parts.IsValidIndex(Part) ? FCString::Atoi(*Parts[Part]) : 0;
	};
	V.RegisterNative(F4SE, TEXT("GetVersion"), [VersionPart](FNativeCall& C) { C.Result = SV::MakeInt(VersionPart(0)); });
	V.RegisterNative(F4SE, TEXT("GetVersionMinor"), [VersionPart](FNativeCall& C) { C.Result = SV::MakeInt(VersionPart(1)); });
	V.RegisterNative(F4SE, TEXT("GetVersionBeta"), [VersionPart](FNativeCall& C) { C.Result = SV::MakeInt(VersionPart(2)); });
	// The release number: the cvar's fourth part if given, else the release of the load order's own F4SE scripts
	// (F4SE.GetScriptVersionRelease, a constant), so scripts comparing the two (Universal Disassembler) find them matching.
	V.RegisterNative(F4SE, TEXT("GetVersionRelease"), [VersionPart, &V](FNativeCall& C)
	{
		int32 Release = VersionPart(3);
		const FScriptClass* Class = Release ? nullptr : V.GetClass(TEXT("F4SE"));
		const FScriptFunction* F = Class ? Class->FindFunction(TEXT("GetScriptVersionRelease"), NAME_None) : nullptr;
		if (F && F->Pex && F->Pex->Code.Num() && F->Pex->Code[0].Op == EPexOp::Return && F->Pex->Code[0].Args.Num()
			&& F->Pex->Code[0].Args[0].Type == EPexValueType::Int)
		{
			Release = F->Pex->Code[0].Args[0].Int;
		}
		C.Result = SV::MakeInt(Release);
	});
	// Libraries the engine does when their DLL is installed (as F4SE would report them loaded).
	const bool bAvf = Data && Data->HasF4sePlugin(TEXT("ActorVelocityFramework.dll"));
	V.RegisterNative(F4SE, TEXT("GetPluginVersion"), [bAvf](FNativeCall& C)
	{
		const FString Name = C.Args.Num() ? C.Args[0].AsString().ToLower() : FString();
		static TSet<FString> Asked;
		if (!Asked.Contains(Name)) { Asked.Add(Name); UE_LOG(LogCEWorld, Log, TEXT("Scripts: F4SE.GetPluginVersion(\"%s\") asked"), *Name); }
		// F4SE answers -1 for a plugin that isn't loaded (mods test "!= -1"): only the ones the engine does itself are.
		static const TSet<FString> Done = { TEXT("mcm"), TEXT("f4mcm"), TEXT("f4ee"), TEXT("naf"), TEXT("nativeanimationframework"), TEXT("hhs") };
		const bool bInstalled = Done.Contains(Name) || (bAvf && Name == TEXT("actorvelocityframework"));
		C.Result = SV::MakeInt(Name == TEXT("mcm") ? 1 : bInstalled ? 0 : -1);
	});
	// SUP F4SE (a utility F4SE plugin): whether a plugin DLL is loaded, as scripts check before using one. True only
	// for the F4SE plugins the engine does itself (NAF, MCM, Garden of Eden/F4EE's LooksMenu, High Heels).
	const FName Sup(TEXT("SUP_F4SE"));
	V.RegisterNative(Sup, TEXT("IsDLLLoaded"), [](FNativeCall& C)
	{
		FString Name = C.Args.Num() ? FPaths::GetBaseFilename(C.Args[0].AsString()).ToLower() : FString();
		static const TSet<FString> Done = { TEXT("naf"), TEXT("nativeanimationframework"), TEXT("mcm"), TEXT("f4mcm"), TEXT("f4ee"), TEXT("hhs") };
		const bool bLoaded = Done.Contains(Name);
		static TSet<FString> Asked;
		if (!Asked.Contains(Name)) { Asked.Add(Name); UE_LOG(LogCEWorld, Log, TEXT("Scripts: SUP_F4SE.IsDLLLoaded(\"%s\") -> %d"), *C.Args[0].AsString(), bLoaded); }
		C.Result = SV::MakeBool(bLoaded);
	});
	V.RegisterNative(Sup, TEXT("GetSUPF4SEVersion"), [](FNativeCall& C) { C.Result = SV::MakeInt(CVarSupVersion.GetValueOnGameThread()); });
	// The recipes that make an object (scrapping mods read what an item is made of from them).
	V.RegisterNative(Sup, TEXT("GetAllConstructibleObjectsFromForm"), [this, Data](FNativeCall& C)
	{
		if (!State->bRecipesByCreated)
		{
			State->bRecipesByCreated = true;
			const FFormDatabase& Db = Data->GetDatabase();
			FString Error;
			for (const FFormKey& Recipe : Db.GetFormsOfType(Tag("COBJ")))
			{
				FRecordData R;
				if (!Db.Read(Recipe, R, Error)) continue;
				const FFormKey Created = R.GetFormKey(Tag("CNAM"));
				if (!Created.IsNull()) State->RecipesByCreated.FindOrAdd(Created).Add(Recipe);
			}
		}
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("ConstructibleObject");
		if (const TArray<FFormKey>* Recipes = State->RecipesByCreated.Find(ArgForm(C, 0)))
		{
			for (const FFormKey& Recipe : *Recipes) Array->Items.Add(FormValue(Recipe, TEXT("ConstructibleObject")));
		}
		C.Result = SV::MakeArray(Array);
	});
	V.RegisterNative(Sup, TEXT("DebugPrintSUP"), [](FNativeCall& C)
	{
		if (C.Args.Num()) UE_LOG(LogCEWorld, Verbose, TEXT("SUP: %s"), *C.Args[0].AsString());
	});
	// Math additions.
	const FName MathClass(TEXT("Math"));
	V.RegisterNative(MathClass, TEXT("LeftShift"), [](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(C.Args[0].AsInt()) << (C.Args[1].AsInt() & 31))); });
	V.RegisterNative(MathClass, TEXT("RightShift"), [](FNativeCall& C) { C.Result = SV::MakeInt(int32(uint32(C.Args[0].AsInt()) >> (C.Args[1].AsInt() & 31))); });
	V.RegisterNative(MathClass, TEXT("LogicalAnd"), [](FNativeCall& C) { C.Result = SV::MakeInt(C.Args[0].AsInt() & C.Args[1].AsInt()); });
	V.RegisterNative(MathClass, TEXT("LogicalOr"), [](FNativeCall& C) { C.Result = SV::MakeInt(C.Args[0].AsInt() | C.Args[1].AsInt()); });
	V.RegisterNative(MathClass, TEXT("LogicalXor"), [](FNativeCall& C) { C.Result = SV::MakeInt(C.Args[0].AsInt() ^ C.Args[1].AsInt()); });
	V.RegisterNative(MathClass, TEXT("LogicalNot"), [](FNativeCall& C) { C.Result = SV::MakeInt(~C.Args[0].AsInt()); });
	V.RegisterNative(MathClass, TEXT("Log"), [](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Loge(FMath::Max(1e-30f, C.Args[0].AsFloat()))); });
	V.RegisterNative(MathClass, TEXT("Exp"), [](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::Exp(C.Args[0].AsFloat())); });

	// ---------------------------------------------------------------- MCM (Mod Configuration Menu, an F4SE plugin)
	// Settings come from the mod's files as MCM reads them: defaults in MCM/Config/<mod>/settings.ini, the user's in
	// MCM/Settings/<mod>.ini. Changes by scripts are kept for the session.
	auto Mod = [this](const FString& ModName) -> TMap<FString, FString>& { return McmSettings(ModName); };
	// F4SE external events (ScriptObject.RegisterForExternalEvent): how mods hear from MCM.
	const FName ScriptObjectClass(TEXT("ScriptObject"));
	V.RegisterNative(ScriptObjectClass, TEXT("RegisterForExternalEvent"), [this](FNativeCall& C)
	{
		if (C.Args.Num() < 2 || !C.Self) return;
		const FString Event = C.Args[0].AsString().ToLower();
		State->ExternalListeners.RemoveAll([&](const FCEScriptState::FExternalListener& L) { return !L.Listener.IsValid() || (L.Event == Event && L.Listener == C.Self); });
		State->ExternalListeners.Add({ Event, C.Self, FName(*C.Args[1].AsString()) });
	});
	V.RegisterNative(ScriptObjectClass, TEXT("UnregisterForExternalEvent"), [this](FNativeCall& C)
	{
		if (C.Args.Num() < 1 || !C.Self) return;
		const FString Event = C.Args[0].AsString().ToLower();
		State->ExternalListeners.RemoveAll([&](const FCEScriptState::FExternalListener& L) { return !L.Listener.IsValid() || (L.Event == Event && L.Listener == C.Self); });
	});
	const FName MCM(TEXT("MCM"));
	V.RegisterNative(MCM, TEXT("IsInstalled"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	// The MCM this stands in for is 1.39-era (textFromStringProperty, RefreshMenu, hotkeys): mods gate features on the
	// code (Real Handcuffs wants 6 or more, else it ignores MCM and keeps its defaults). 9: past every gate seen.
	V.RegisterNative(MCM, TEXT("GetVersionCode"), [](FNativeCall& C) { C.Result = SV::MakeInt(9); });
	// RefreshMenu: the open menu is built again (its texts, lists and values as scripts have them now).
	V.RegisterNative(MCM, TEXT("RefreshMenu"), [this](FNativeCall&) { ++McmRefreshCount; });
	auto McmValue = [Mod](const FNativeCall& C) -> const FString*
	{
		return C.Args.Num() >= 2 ? Mod(C.Args[0].AsString()).Find(C.Args[1].AsString().ToLower()) : nullptr;
	};
	V.RegisterNative(MCM, TEXT("GetModSettingInt"), [McmValue](FNativeCall& C) { const FString* S = McmValue(C); C.Result = SV::MakeInt(S ? FCString::Atoi(**S) : -1); });
	V.RegisterNative(MCM, TEXT("GetModSettingFloat"), [McmValue](FNativeCall& C) { const FString* S = McmValue(C); C.Result = SV::MakeFloat(S ? FCString::Atof(**S) : -1.f); });
	V.RegisterNative(MCM, TEXT("GetModSettingBool"), [McmValue](FNativeCall& C) { const FString* S = McmValue(C); C.Result = SV::MakeBool(S && (FCString::Atoi(**S) != 0 || S->Equals(TEXT("true"), ESearchCase::IgnoreCase))); });
	V.RegisterNative(MCM, TEXT("GetModSettingString"), [McmValue](FNativeCall& C) { const FString* S = McmValue(C); C.Result = SV::MakeString(S ? *S : FString()); });
	for (const TCHAR* Name : { TEXT("SetModSettingInt"), TEXT("SetModSettingFloat"), TEXT("SetModSettingBool"), TEXT("SetModSettingString") })
	{
		V.RegisterNative(MCM, Name, [Mod](FNativeCall& C)
		{
			if (C.Args.Num() >= 3) Mod(C.Args[0].AsString()).Add(C.Args[1].AsString().ToLower(), C.Args[2].AsString());
		});
	}
}

void UCEScriptSubsystem::CallGlobalFunction(const FString& Script, const FString& Function, TArray<FScriptValue> Args)
{
	if (!EnsureVM() || Script.IsEmpty() || Function.IsEmpty()) return;
	const FScriptClass* Class = VM->GetClass(FName(*Script));
	if (!Class || !Class->FindFunction(FName(*Function), NAME_None))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Scripts: no global function %s.%s (a menu called it)"), *Script, *Function);
		return;
	}
	VM->Call(nullptr, FName(*Function), MoveTemp(Args), FName(*Script));
}

FString UCEScriptSubsystem::RunConsoleFunction(const FString& Line)
{
	// Words, "quoted" ones whole.
	TArray<FString> Words;
	FString Word;
	bool bQuoted = false, bHad = false;
	for (const TCHAR Ch : Line)
	{
		if (Ch == TEXT('"')) { bQuoted = !bQuoted; bHad = true; continue; }
		if (!bQuoted && FChar::IsWhitespace(Ch))
		{
			if (bHad || !Word.IsEmpty()) Words.Add(Word);
			Word.Reset();
			bHad = false;
			continue;
		}
		Word.AppendChar(Ch);
	}
	if (bHad || !Word.IsEmpty()) Words.Add(Word);
	FString Script, Function;
	if (Words.IsEmpty() || !Words[0].Split(TEXT("."), &Script, &Function)) return TEXT("cgf Script.Function args...");
	if (!EnsureVM()) return TEXT("Scripts aren't running.");
	const FScriptClass* Class = VM->GetClass(FName(*Script));
	// self:<form> first: a member function, called on that form as a Script.
	TSharedPtr<FScriptInstance> On;
	if (Words.Num() > 1 && Words[1].StartsWith(TEXT("self:"), ESearchCase::IgnoreCase))
	{
		const FString R = Words[1].Mid(5);
		const FScriptValue Value = FormValue(R.Equals(TEXT("player"), ESearchCase::IgnoreCase) ? PlayerReference() : CEData::ParseFormKey(R), FName(*Script));
		On = Value.Object;
		if (!On) return FString::Printf(TEXT("%s isn't a %s"), *R, *Script);
		Words.RemoveAt(1);
	}
	if (!Class || !Class->FindFunction(FName(*Function), NAME_None)) return FString::Printf(TEXT("No function %s.%s"), *Script, *Function);
	TArray<FScriptValue> Args;
	for (int32 i = 1; i < Words.Num(); ++i)
	{
		const FString& W = Words[i];
		FFormKey Form = W.Equals(TEXT("player"), ESearchCase::IgnoreCase) ? PlayerReference() : (W.Contains(TEXT(".esm:")) || W.Contains(TEXT(".esp:")) || W.Contains(TEXT(".esl:")) || W.StartsWith(TEXT("<runtime>:"))) ? CEData::ParseFormKey(W) : FFormKey();
		// edid:<TYPE>:<editor id> - a form by its editor ID (edid:PERK:Gunslinger01).
		if (W.StartsWith(TEXT("edid:"), ESearchCase::IgnoreCase) && W.Len() > 10)
		{
			const TSharedPtr<const FCEGameData> D = GameData();
			if (D) Form = D->GetDatabase().FindByEditorId(uint32(W[5] & 0xFF) | uint32(W[6] & 0xFF) << 8 | uint32(W[7] & 0xFF) << 16 | uint32(W[8] & 0xFF) << 24, W.Mid(10));
			if (Form.IsNull()) return FString::Printf(TEXT("No form %s"), *W);
		}
		// receiver:<Script>.<Function> - a Papyrus Common Library receiver for a global function (System:Events tests).
		if (W.StartsWith(TEXT("receiver:"), ESearchCase::IgnoreCase))
		{
			FString RScript, RFunction;
			W.Mid(9).Split(TEXT("."), &RScript, &RFunction, ESearchCase::IgnoreCase, ESearchDir::FromEnd);
			FScriptValue Receiver = VM->NewStruct(TEXT("System:ScriptReceivers#ScriptReceiver"));
			if (FScriptValue* M = FScriptVM::StructMember(Receiver, TEXT("ObjectName"))) *M = FScriptValue::MakeString(RScript);
			if (FScriptValue* M = FScriptVM::StructMember(Receiver, TEXT("FunctionName"))) *M = FScriptValue::MakeString(RFunction);
			Args.Add(Receiver);
			continue;
		}
		// instance:<ref or base form>[@slot] - an InstanceData Owner (the reference and its weapon slot, or a biped slot 0-31).
		if (W.StartsWith(TEXT("instance:"), ESearchCase::IgnoreCase))
		{
			FString R = W.Mid(9), SlotText;
			int32 Slot = 41;
			if (R.Split(TEXT("@"), &R, &SlotText)) Slot = FCString::Atoi(*SlotText);
			const FFormKey Key = R.Equals(TEXT("player"), ESearchCase::IgnoreCase) ? PlayerReference() : CEData::ParseFormKey(R);
			FScriptValue OwnerForm = FormValue(Key, TEXT("ObjectReference"));
			if (OwnerForm.Type != FScriptValue::EType::Object || !OwnerForm.Object) OwnerForm = FormValue(Key, TEXT("Form"));
			FScriptValue Owner = VM->NewStruct(TEXT("InstanceData#Owner"));
			if (FScriptValue* M = FScriptVM::StructMember(Owner, TEXT("owner"))) *M = OwnerForm;
			if (FScriptValue* M = FScriptVM::StructMember(Owner, TEXT("slotIndex"))) *M = FScriptValue::MakeInt(Slot);
			Args.Add(Owner);
			continue;
		}
		// A reference as one; a base form (no reference to be) as a Form.
		if (!Form.IsNull())
		{
			FScriptValue Value = FormValue(Form, TEXT("ObjectReference"));
			if (Value.Type != FScriptValue::EType::Object || !Value.Object) Value = FormValue(Form, TEXT("Form"));
			Args.Add(MoveTemp(Value));
		}
		else if (W.Equals(TEXT("true"), ESearchCase::IgnoreCase) || W.Equals(TEXT("false"), ESearchCase::IgnoreCase)) Args.Add(FScriptValue::MakeBool(W.Equals(TEXT("true"), ESearchCase::IgnoreCase)));
		else if (W.IsNumeric() && !W.Contains(TEXT("."))) Args.Add(FScriptValue::MakeInt(FCString::Atoi(*W)));
		else if (W.IsNumeric()) Args.Add(FScriptValue::MakeFloat(FCString::Atof(*W)));
		else Args.Add(FScriptValue::MakeString(W));
	}
	const FString Name = Script + TEXT(".") + Function;
	VM->Call(On, FName(*Function), MoveTemp(Args), On ? NAME_None : FName(*Script), [this, Name](const FScriptValue& Result)
	{
		UE_LOG(LogCEWorld, Log, TEXT("cgf %s -> %s"), *Name, VM ? *VM->Describe(Result) : *Result.AsString());
	});
	return FString::Printf(TEXT("Called %s"), *Name);
}

bool UCEScriptSubsystem::CallFormFunction(uint32 FormId, const FString& Script, const FString& Function, TArray<FScriptValue> Args)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!EnsureVM() || !Data || Function.IsEmpty()) return false;
	const FFormKey Form = Data->GetLoadOrder().FromRuntimeId(FormId);
	if (Form.IsNull() || !Data->GetDatabase().Find(Form)) return false;
	const FName Name(*Function);
	for (const TSharedPtr<FScriptInstance>& Instance : GetObject(Form)->Scripts)
	{
		if (!Instance || !Instance->Class || (!Script.IsEmpty() && !Instance->Class->IsA(FName(*Script)))) continue;
		if (!Instance->Class->FindFunction(Name, Instance->State)) continue;
		VM->Call(Instance, Name, MoveTemp(Args));
		return true;
	}
	UE_LOG(LogCEWorld, Warning, TEXT("Scripts: %s has no function %s%s%s (a menu called it)"), *Form.ToString(), *Script, Script.IsEmpty() ? TEXT("") : TEXT("."), *Function);
	return false;
}

FScriptValue UCEScriptSubsystem::FormValueOfFullId(uint32 Id, const FString& Type)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Id == 0) return FScriptValue();
	// The player (no record of its own).
	if (Id == 0x14) return FormValue(PlayerReference(), FName(Type.IsEmpty() ? TEXT("Form") : *Type));
	const uint32 Index = Id >> 24;
	FFormKey Key;
	for (const FLoadOrder::FEntry& Entry : Data->GetLoadOrder().GetEntries())
	{
		if (Index == 0xFE ? Entry.LightIndex != int32((Id >> 12) & 0xFFF) : Entry.FullIndex != int32(Index)) continue;
		Key = FFormKey(Entry.Name, Index == 0xFE ? (Id & 0xFFF) : (Id & 0xFFFFFF));
		if (!Data->GetDatabase().Find(Key)) Key = FFormKey();
		break;
	}
	// Forms made this session (FullFormIdOf gives their own number).
	if (Key.IsNull() && Index == 0) Key = CEData::ParseFormKey(FString::Printf(TEXT("<runtime>:%06X"), Id));
	if (Key.IsNull()) return FScriptValue();
	return FormValue(Key, FName(Type.IsEmpty() ? TEXT("Form") : *Type));
}

int32 UCEScriptSubsystem::FullFormIdOf(const FScriptValue& Value) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	const FFormKey Form = Value.Type == FScriptValue::EType::Object ? FormOf(Value.Object) : FFormKey();
	if (!Data || Form.IsNull()) return 0;
	const FLoadOrder::FEntry* Entry = Data->GetLoadOrder().Find(Form.Plugin);
	if (!Entry) return int32(Form.LocalId);
	if (Entry->LightIndex != INDEX_NONE) return int32(0xFE000000u | (uint32(Entry->LightIndex) << 12) | (Form.LocalId & 0xFFF));
	return int32((uint32(FMath::Max(Entry->FullIndex, 0)) << 24) | (Form.LocalId & 0xFFFFFF));
}
