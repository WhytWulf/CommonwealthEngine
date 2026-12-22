// SPDX-License-Identifier: MIT
// More of the game's and F4SE's script API, done from the records (F4SE is never loaded; these are its declared
// functions, answered as their names and callers use them):
// - Form: GetDescription, Get/SetIconPath, Get/SetMessageIconPath, Get/SetEnchantment (WEAP/ARMO EITM; a set one is
//   every copy's, CEWorld::ReadItem), Get/SetEnchantmentValue (EAMT), Get/SetEquipType (ETYP), Get/SetRaceForm (RNAM),
//   HasWorldModel; object profiling (nothing to do).
// - Perk: GetLevel, GetNumRanks, IsPlayable, IsHidden (DATA), GetNextPerk (NNAM), GetSWFPath (FNAM), IsEligible (the
//   character's requirement check).
// - HeadPart: GetType (PNAM), Get/HasExtraPart(s) (HNAM), IsExtraPart (DATA 0x10), Get/SetValidRaces (RNAM).
// - ActorBase: GetClass (CNAM), GetLevel (ACBS); Armor.GetArmorAddons (MODL), ArmorAddon.GetAdditionalRaces (MODL).
// - ConstructibleObject: GetCreatedObject (CNAM), GetPriority (INTV), setters remembered and answered.
// - EncounterZone: location, rank, levels, flags (DATA), set ones remembered; Location.GetEncounterZone (the zone
//   naming it).
// - Debug: EnableAI (everyone's), SetGodMode, CenterOnCell; Game: PassTime, AddPerkPoints, ShowAllMapMarkers,
//   GetPluginDependencies, SetGameSettingString; Utility frame rate and memory; the rest of their presentation calls
//   (title sequence, boot sequence...) have nothing to do here.
// - Actor.IsOverEncumbered, ObjectReference.GetInventoryWeight; workshop resource damage (none is done here).
// Set values sit in the script state's general maps (RefForms / RefTexts, saved), keyed by what they are.

#include "CEScriptState.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEData/QuestRecords.h"
#include "CEData/RenderRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"
#include "CEData/LoadOrder.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "Misc/App.h"
#include "Algo/Sort.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;

	SV ArrayOf(const TCHAR* Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = Type;
		Out->Items = MoveTemp(Items);
		return SV::MakeArray(Out);
	}

	/** Every form id in every copy of a field. */
	TArray<FFormKey> AllForms(const FRecordData& R, uint32 Field)
	{
		TArray<FFormKey> Out;
		for (int32 i = 0; i < R.Count(Field); ++i)
		{
			const TConstArrayView<uint8> B = R.Get(Field, i);
			for (int32 o = 0; o + 4 <= B.Num(); o += 4)
			{
				uint32 Id;
				FMemory::Memcpy(&Id, B.GetData() + o, 4);
				if (const FFormKey K = Id ? R.ResolveFormId(Id) : FFormKey(); !K.IsNull()) Out.AddUnique(K);
			}
		}
		return Out;
	}
}

void UCEScriptSubsystem::RegisterApiNatives()
{
	FScriptVM& V = *VM;
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Int = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : 0; };
	auto Forms = [this](const TCHAR* Type, const TArray<FFormKey>& Keys)
	{
		TArray<SV> Items;
		for (const FFormKey& K : Keys) Items.Add(FormValue(K, Type));
		return ArrayOf(Type, MoveTemp(Items));
	};
	// A set value (RefTexts / RefForms under Key) or the record's.
	auto SetText = [this](const TCHAR* Key, const FFormKey& Form, const FString& Value) { if (!Form.IsNull()) State->RefTexts.FindOrAdd(FName(Key)).Add(Form, Value); };
	auto GivenText = [this](const TCHAR* Key, const FFormKey& Form) -> const FString* { const TMap<FFormKey, FString>* M = State->RefTexts.Find(FName(Key)); return M ? M->Find(Form) : nullptr; };
	auto SetForm = [this](const TCHAR* Key, const FFormKey& Form, const FFormKey& Value) { if (!Form.IsNull()) State->RefForms.FindOrAdd(FName(Key)).Add(Form, Value); };
	auto GivenForm = [this](const TCHAR* Key, const FFormKey& Form) -> const FFormKey* { const TMap<FFormKey, FFormKey>* M = State->RefForms.Find(FName(Key)); return M ? M->Find(Form) : nullptr; };
	auto RecordText = [this](const FFormKey& Form, uint32 Field)
	{
		FRecordData R;
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data && ReadRecord(Form, R) ? Data->GetText(R, Field) : FString();
	};
	auto RecordString = [this](const FFormKey& Form, uint32 Field)
	{
		FRecordData R;
		return ReadRecord(Form, R) ? R.GetString(Field) : FString();
	};
	auto RecordForm = [this](const FFormKey& Form, uint32 Field, int32 Offset = 0)
	{
		FRecordData R;
		return ReadRecord(Form, R) ? R.GetFormKey(Field, Offset) : FFormKey();
	};
	auto RecordByte = [this](const FFormKey& Form, uint32 Field, int32 Offset)
	{
		FRecordData R;
		uint8 B = 0;
		if (ReadRecord(Form, R)) R.Read(Field, Offset, B);
		return B;
	};
	// A base form's edit, for every copy (CEWorld::ReadItem gives it).
	auto EditBase = [this](const FFormKey& Item, TFunctionRef<void(FCEItemEdit&)> Change)
	{
		if (Item.IsNull()) return;
		Change(State->BaseItemEdits.FindOrAdd(Item));
		CEWorld::SetBaseItemEdits(State->BaseItemEdits);
		++State->WeaponEditRevision;
	};
	auto Nothing = [](FNativeCall&) {};

	// ---------------------------------------------------------------- Form
	const FName Form(TEXT("Form"));
	V.RegisterNative(Form, TEXT("GetDescription"), [Self, RecordText](FNativeCall& C) { C.Result = SV::MakeString(RecordText(Self(C), Tag("DESC"))); });
	V.RegisterNative(Form, TEXT("GetIconPath"), [Self, GivenText, RecordString](FNativeCall& C)
	{
		const FString* Given = GivenText(TEXT("IconPath"), Self(C));
		C.Result = SV::MakeString(Given ? *Given : RecordString(Self(C), Tag("ICON")));
	});
	V.RegisterNative(Form, TEXT("SetIconPath"), [Self, Str, SetText](FNativeCall& C) { SetText(TEXT("IconPath"), Self(C), Str(C, 0)); });
	V.RegisterNative(Form, TEXT("GetMessageIconPath"), [Self, GivenText, RecordString](FNativeCall& C)
	{
		const FString* Given = GivenText(TEXT("MessageIconPath"), Self(C));
		C.Result = SV::MakeString(Given ? *Given : RecordString(Self(C), Tag("MICO")));
	});
	V.RegisterNative(Form, TEXT("SetMessageIconPath"), [Self, Str, SetText](FNativeCall& C) { SetText(TEXT("MessageIconPath"), Self(C), Str(C, 0)); });
	V.RegisterNative(Form, TEXT("GetEnchantment"), [this, Self](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		FItemRecordInfo Info;
		const bool bItem = Data && CEWorld::ReadItem(*Data, Self(C), Info);
		C.Result = FormValue(bItem && Info.Enchantments.Num() ? Info.Enchantments[0] : FFormKey(), TEXT("Enchantment"));
	});
	V.RegisterNative(Form, TEXT("SetEnchantment"), [this, Self, EditBase](FNativeCall& C)
	{
		const FFormKey E = ArgForm(C, 0);
		EditBase(Self(C), [&E](FCEItemEdit& Edit) { Edit.Forms.Add(uint8(FCEItemEdit::Enchantment), E); });
	});
	V.RegisterNative(Form, TEXT("GetEnchantmentValue"), [this, Self, GivenText](FNativeCall& C)
	{
		if (const FString* Given = GivenText(TEXT("EnchantmentValue"), Self(C))) { C.Result = SV::MakeInt(FCString::Atoi(**Given)); return; }
		FRecordData R;
		uint16 Amount = 0;
		if (ReadRecord(Self(C), R)) R.Read(Tag("EAMT"), 0, Amount);
		C.Result = SV::MakeInt(Amount);
	});
	V.RegisterNative(Form, TEXT("SetEnchantmentValue"), [Self, Int, SetText](FNativeCall& C) { SetText(TEXT("EnchantmentValue"), Self(C), FString::FromInt(Int(C, 0))); });
	V.RegisterNative(Form, TEXT("GetEquipType"), [this, Self](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		FItemRecordInfo Info;
		FFormKey Slot = Data && CEWorld::ReadItem(*Data, Self(C), Info) ? Info.EquipType : FFormKey();
		if (Slot.IsNull()) { FRecordData R; if (ReadRecord(Self(C), R)) Slot = R.GetFormKey(Tag("ETYP")); }
		C.Result = FormValue(Slot, TEXT("EquipSlot"));
	});
	V.RegisterNative(Form, TEXT("SetEquipType"), [this, Self, EditBase](FNativeCall& C)
	{
		const FFormKey Slot = ArgForm(C, 0);
		EditBase(Self(C), [&Slot](FCEItemEdit& Edit) { Edit.Forms.Add(uint8(FCEItemEdit::EquipType), Slot); });
	});
	V.RegisterNative(Form, TEXT("GetRaceForm"), [this, Self, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("RaceForm"), Self(C));
		C.Result = FormValue(Given ? *Given : RecordForm(Self(C), Tag("RNAM")), TEXT("Race"));
	});
	V.RegisterNative(Form, TEXT("SetRaceForm"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("RaceForm"), Self(C), ArgForm(C, 0)); });
	V.RegisterNative(Form, TEXT("HasWorldModel"), [this, Self](FNativeCall& C)
	{
		// (Apparel's MODL are its addons; its world model is MOD2.)
		FRecordData R;
		C.Result = SV::MakeBool(ReadRecord(Self(C), R) && R.Count(FormType(Self(C)) == Tag("ARMO") ? Tag("MOD2") : Tag("MODL")) > 0);
	});
	for (const TCHAR* Class : { TEXT("Form"), TEXT("Alias"), TEXT("ActiveMagicEffect") })
	{
		V.RegisterNative(Class, TEXT("StartObjectProfiling"), Nothing);
		V.RegisterNative(Class, TEXT("StopObjectProfiling"), Nothing);
	}

	// ---------------------------------------------------------------- Perk (DATA: trait, level, ranks, playable, hidden)
	const FName Perk(TEXT("Perk"));
	V.RegisterNative(Perk, TEXT("GetLevel"), [Self, RecordByte](FNativeCall& C) { C.Result = SV::MakeInt(RecordByte(Self(C), Tag("DATA"), 1)); });
	V.RegisterNative(Perk, TEXT("GetNumRanks"), [Self, RecordByte](FNativeCall& C) { C.Result = SV::MakeInt(RecordByte(Self(C), Tag("DATA"), 2)); });
	V.RegisterNative(Perk, TEXT("IsPlayable"), [Self, RecordByte](FNativeCall& C) { C.Result = SV::MakeBool(RecordByte(Self(C), Tag("DATA"), 3) != 0); });
	V.RegisterNative(Perk, TEXT("IsHidden"), [Self, RecordByte](FNativeCall& C) { C.Result = SV::MakeBool(RecordByte(Self(C), Tag("DATA"), 4) != 0); });
	V.RegisterNative(Perk, TEXT("GetNextPerk"), [this, Self, RecordForm](FNativeCall& C) { C.Result = FormValue(RecordForm(Self(C), Tag("NNAM")), TEXT("Perk")); });
	V.RegisterNative(Perk, TEXT("GetSWFPath"), [Self, RecordString](FNativeCall& C) { C.Result = SV::MakeString(RecordString(Self(C), Tag("FNAM"))); });
	V.RegisterNative(Perk, TEXT("IsEligible"), [this, Self](FNativeCall& C)
	{
		const FFormKey Who = ArgForm(C, 0);
		C.Result = SV::MakeBool(PerkEligible ? PerkEligible(Who.IsNull() ? ActingPlayer() : Who, Self(C)) : false);
	});

	// ---------------------------------------------------------------- HeadPart
	const FName HeadPart(TEXT("HeadPart"));
	V.RegisterNative(HeadPart, TEXT("GetType"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		uint32 Type = 0;
		if (ReadRecord(Self(C), R)) R.Read(Tag("PNAM"), 0, Type);
		C.Result = SV::MakeInt(int32(Type));
	});
	V.RegisterNative(HeadPart, TEXT("GetExtraParts"), [this, Self, Forms](FNativeCall& C)
	{
		FRecordData R;
		C.Result = Forms(TEXT("HeadPart"), ReadRecord(Self(C), R) ? AllForms(R, Tag("HNAM")) : TArray<FFormKey>());
	});
	V.RegisterNative(HeadPart, TEXT("HasExtraPart"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		C.Result = SV::MakeBool(ReadRecord(Self(C), R) && AllForms(R, Tag("HNAM")).Contains(ArgForm(C, 0)));
	});
	V.RegisterNative(HeadPart, TEXT("IsExtraPart"), [Self, RecordByte](FNativeCall& C) { C.Result = SV::MakeBool((RecordByte(Self(C), Tag("DATA"), 0) & 0x10) != 0); });
	V.RegisterNative(HeadPart, TEXT("GetValidRaces"), [this, Self, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("ValidRaces"), Self(C));
		C.Result = FormValue(Given ? *Given : RecordForm(Self(C), Tag("RNAM")), TEXT("FormList"));
	});
	V.RegisterNative(HeadPart, TEXT("SetValidRaces"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("ValidRaces"), Self(C), ArgForm(C, 0)); });

	// ---------------------------------------------------------------- ActorBase, Armor, ArmorAddon
	V.RegisterNative(TEXT("ActorBase"), TEXT("GetClass"), [this, Self, RecordForm](FNativeCall& C) { C.Result = FormValue(RecordForm(Self(C), Tag("CNAM")), TEXT("Class")); });
	V.RegisterNative(TEXT("ActorBase"), TEXT("GetLevel"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		int16 Level = 0;
		if (ReadRecord(Self(C), R)) R.Read(Tag("ACBS"), 6, Level);
		C.Result = SV::MakeInt(Level);
	});
	V.RegisterNative(TEXT("ActorBase"), TEXT("HasHeadPartOverlays"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(TEXT("Armor"), TEXT("GetArmorAddons"), [this, Self, Forms](FNativeCall& C)
	{
		FRecordData R;
		C.Result = Forms(TEXT("ArmorAddon"), ReadRecord(Self(C), R) ? AllForms(R, Tag("MODL")) : TArray<FFormKey>());
	});
	V.RegisterNative(TEXT("ArmorAddon"), TEXT("GetAdditionalRaces"), [this, Self, Forms](FNativeCall& C)
	{
		FRecordData R;
		C.Result = Forms(TEXT("Race"), ReadRecord(Self(C), R) ? AllForms(R, Tag("MODL")) : TArray<FFormKey>());
	});

	// ---------------------------------------------------------------- ConstructibleObject (CNAM, INTV count/priority)
	const FName Cobj(TEXT("ConstructibleObject"));
	V.RegisterNative(Cobj, TEXT("GetCreatedObject"), [this, Self, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("CreatedObject"), Self(C));
		C.Result = FormValue(Given ? *Given : RecordForm(Self(C), Tag("CNAM")), TEXT("Form"));
	});
	V.RegisterNative(Cobj, TEXT("SetCreatedObject"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("CreatedObject"), Self(C), ArgForm(C, 0)); });
	V.RegisterNative(Cobj, TEXT("GetPriority"), [this, Self, GivenText](FNativeCall& C)
	{
		if (const FString* Given = GivenText(TEXT("CobjPriority"), Self(C))) { C.Result = SV::MakeInt(FCString::Atoi(**Given)); return; }
		FRecordData R;
		uint16 Priority = 0;
		if (ReadRecord(Self(C), R)) R.Read(Tag("INTV"), 2, Priority);
		C.Result = SV::MakeInt(Priority);
	});
	V.RegisterNative(Cobj, TEXT("SetPriority"), [Self, Int, SetText](FNativeCall& C) { SetText(TEXT("CobjPriority"), Self(C), FString::FromInt(Int(C, 0))); });
	V.RegisterNative(Cobj, TEXT("SetWorkbenchKeyword"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("WorkbenchKeyword"), Self(C), ArgForm(C, 0)); });
	V.RegisterNative(Cobj, TEXT("SetCreatedCount"), [Self, Int, SetText](FNativeCall& C) { SetText(TEXT("CobjCount"), Self(C), FString::FromInt(Int(C, 0))); });

	// ---------------------------------------------------------------- EncounterZone (DATA: owner, location, rank, min level, flags, max level)
	const FName Zone(TEXT("EncounterZone"));
	auto ZoneByte = [this, GivenText](const FFormKey& Z, const TCHAR* Key, int32 Offset) -> int32
	{
		if (const FString* Given = GivenText(Key, Z)) return FCString::Atoi(**Given);
		FRecordData R;
		int8 B = 0;
		if (ReadRecord(Z, R)) R.Read(Tag("DATA"), Offset, B);
		return B;
	};
	V.RegisterNative(Zone, TEXT("GetLocation"), [this, Self, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("ZoneLocation"), Self(C));
		C.Result = FormValue(Given ? *Given : RecordForm(Self(C), Tag("DATA"), 4), TEXT("Location"));
	});
	V.RegisterNative(Zone, TEXT("SetLocation"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("ZoneLocation"), Self(C), ArgForm(C, 0)); State->LocationZones.Reset(); });
	V.RegisterNative(Zone, TEXT("GetRank"), [Self, ZoneByte](FNativeCall& C) { C.Result = SV::MakeInt(ZoneByte(Self(C), TEXT("ZoneRank"), 8)); });
	V.RegisterNative(Zone, TEXT("GetMinLevel"), [Self, ZoneByte](FNativeCall& C) { C.Result = SV::MakeInt(ZoneByte(Self(C), TEXT("ZoneMinLevel"), 9)); });
	V.RegisterNative(Zone, TEXT("GetMaxLevel"), [Self, ZoneByte](FNativeCall& C) { C.Result = SV::MakeInt(ZoneByte(Self(C), TEXT("ZoneMaxLevel"), 11)); });
	V.RegisterNative(Zone, TEXT("SetRank"), [Self, Int, SetText](FNativeCall& C) { SetText(TEXT("ZoneRank"), Self(C), FString::FromInt(Int(C, 0))); });
	V.RegisterNative(Zone, TEXT("SetMinLevel"), [Self, Int, SetText](FNativeCall& C) { SetText(TEXT("ZoneMinLevel"), Self(C), FString::FromInt(Int(C, 0))); });
	V.RegisterNative(Zone, TEXT("SetMaxLevel"), [Self, Int, SetText](FNativeCall& C) { SetText(TEXT("ZoneMaxLevel"), Self(C), FString::FromInt(Int(C, 0))); });
	// Flags: 0x1 never resets, 0x8 workshop.
	auto ZoneFlag = [this, GivenText](const FFormKey& Z, uint8 Flag)
	{
		const FString Key = FString::Printf(TEXT("ZoneFlag%d"), Flag);
		if (const FString* Given = GivenText(*Key, Z)) return Given->ToBool();
		FRecordData R;
		uint8 Flags = 0;
		if (ReadRecord(Z, R)) R.Read(Tag("DATA"), 10, Flags);
		return (Flags & Flag) != 0;
	};
	V.RegisterNative(Zone, TEXT("IsNeverResetable"), [Self, ZoneFlag](FNativeCall& C) { C.Result = SV::MakeBool(ZoneFlag(Self(C), 0x1)); });
	V.RegisterNative(Zone, TEXT("IsWorkshop"), [Self, ZoneFlag](FNativeCall& C) { C.Result = SV::MakeBool(ZoneFlag(Self(C), 0x8)); });
	V.RegisterNative(Zone, TEXT("SetNeverResetable"), [Self, SetText](FNativeCall& C) { SetText(TEXT("ZoneFlag1"), Self(C), (C.Args.Num() == 0 || C.Args[0].AsBool()) ? TEXT("true") : TEXT("false")); });
	V.RegisterNative(Zone, TEXT("SetWorkshop"), [Self, SetText](FNativeCall& C) { SetText(TEXT("ZoneFlag8"), Self(C), (C.Args.Num() == 0 || C.Args[0].AsBool()) ? TEXT("true") : TEXT("false")); });
	V.RegisterNative(TEXT("Location"), TEXT("GetEncounterZone"), [this, Self, GivenForm](FNativeCall& C)
	{
		// The zone naming this location (zones point at locations, not the other way).
		if (State->LocationZones.IsEmpty())
		{
			if (const TSharedPtr<const FCEGameData> Data = GameData())
			{
				for (const FFormKey& Z : Data->GetDatabase().GetFormsOfType(Tag("ECZN")))
				{
					FRecordData R;
					const FFormKey* Given = GivenForm(TEXT("ZoneLocation"), Z);
					const FFormKey Loc = Given ? *Given : (ReadRecord(Z, R) ? R.GetFormKey(Tag("DATA"), 4) : FFormKey());
					if (!Loc.IsNull()) State->LocationZones.Add(Loc, Z);
				}
			}
			State->LocationZones.Add(FFormKey(), FFormKey()); // (built)
		}
		C.Result = FormValue(State->LocationZones.FindRef(Self(C)), TEXT("EncounterZone"));
	});
	V.RegisterNative(TEXT("Location"), TEXT("SetEncounterZone"), [this, Self](FNativeCall& C)
	{
		State->LocationZones.Reset();
		const FFormKey Z = ArgForm(C, 0);
		if (!Z.IsNull()) State->RefForms.FindOrAdd(TEXT("ZoneLocation")).Add(Z, Self(C));
	});

	// ---------------------------------------------------------------- Debug
	const FName Debug(TEXT("Debug"));
	V.RegisterNative(Debug, TEXT("EnableAI"), [this](FNativeCall& C)
	{
		bGlobalAIOff = !(C.Args.Num() == 0 || C.Args[0].AsBool());
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: AI %s for everyone"), bGlobalAIOff ? TEXT("off") : TEXT("on"));
	});
	V.RegisterNative(Debug, TEXT("SetGodMode"), [](FNativeCall& C)
	{
		if (IConsoleVariable* God = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.God"))) God->Set(C.Args.Num() > 0 && C.Args[0].AsBool(), ECVF_SetByCode);
	});
	auto CenterOnCell = [this, Str](FNativeCall& C) { if (RunConsoleCommand && !Str(C, 0).IsEmpty()) RunConsoleCommand(TEXT("coc ") + Str(C, 0)); };
	V.RegisterNative(Debug, TEXT("CenterOnCell"), CenterOnCell);
	V.RegisterNative(Debug, TEXT("CenterOnCellAndWait"), CenterOnCell);
	V.RegisterNative(Debug, TEXT("ShowRefPosition"), [this](FNativeCall& C)
	{
		FPlacement P;
		const FFormKey Ref = ArgForm(C, 0);
		if (LocateReference(Ref, P)) UE_LOG(LogCEWorld, Log, TEXT("Papyrus: %s is at %s"), *Ref.ToString(), *P.Position.ToString());
	});
	for (const TCHAR* Name : { TEXT("EnableMenus"), TEXT("SetFootIK"), TEXT("DBSendPlayerPosition"), TEXT("EnableCollisions"), TEXT("PlayerMoveToAndWait") })
	{
		V.RegisterNative(Debug, Name, Nothing);
	}

	// ---------------------------------------------------------------- Game
	const FName Game(TEXT("Game"));
	V.RegisterNative(Game, TEXT("PassTime"), [this, Int](FNativeCall& C)
	{
		// The sky's clock and the scripts' (GetCurrentGameTime, game-time waits).
		const int32 Hours = Int(C, 0);
		if (Hours <= 0) return;
		if (PassGameHours) PassGameHours(float(Hours));
		VM->SetGameHours(VM->GetGameHours() + Hours);
	});
	V.RegisterNative(Game, TEXT("AddPerkPoints"), [this, Int](FNativeCall& C) { if (AddPlayerPerkPoints) AddPlayerPerkPoints(Int(C, 0)); });
	V.RegisterNative(Game, TEXT("ShowAllMapMarkers"), [this](FNativeCall&)
	{
		// Every marker shown and as good as found (fast travel there).
		const TArray<FFormKey> All = AllMapMarkers ? AllMapMarkers() : TArray<FFormKey>();
		for (const FFormKey& M : All) { State->MapMarkers.Add(M); State->DiscoveredMarkers.Add(M); }
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: all %d map markers shown"), All.Num());
	});
	V.RegisterNative(Game, TEXT("GetPluginDependencies"), [this, Str](FNativeCall& C)
	{
		// A plugin's masters (its header's), by file name.
		TArray<SV> Items;
		const FString Name = Str(C, 0);
		if (const TSharedPtr<const FCEGameData> Data = GameData())
		{
			for (const FLoadOrder::FEntry& E : Data->GetLoadOrder().GetEntries())
			{
				if (!E.Name.ToString().Equals(Name, ESearchCase::IgnoreCase)) continue;
				for (const FString& M : E.Header.Masters) Items.Add(SV::MakeString(M));
				break;
			}
		}
		C.Result = ArrayOf(TEXT("String"), MoveTemp(Items));
	});
	V.RegisterNative(Game, TEXT("SetGameSettingString"), [this, Str](FNativeCall& C)
	{
		if (!Str(C, 0).IsEmpty()) State->PluginValues.Add(TEXT("GameSettingString ") + Str(C, 0), Str(C, 1));
	});
	for (const TCHAR* Name : { TEXT("ShowPipboyBootSequence"), TEXT("ShowTitleSequenceMenu"), TEXT("HideTitleSequenceMenu"), TEXT("StartTitleSequence"),
		TEXT("ShowFirstPersonGeometry"), TEXT("SetSittingRotation"), TEXT("SetPlayerReportCrime"), TEXT("RequestModel"),
		TEXT("InitializeMarkerDistances"), TEXT("ClearTempEffects"), TEXT("ShowTrainingMenu"), TEXT("ClearPrison"), TEXT("ServeTime") })
	{
		V.RegisterNative(Game, Name, Nothing);
	}

	// ---------------------------------------------------------------- Utility: frame rate and memory
	const FName Utility(TEXT("Utility"));
	auto Fps = [](FNativeCall& C) { C.Result = SV::MakeFloat(FApp::GetDeltaTime() > 0.0 ? float(1.0 / FApp::GetDeltaTime()) : 60.f); };
	V.RegisterNative(Utility, TEXT("GetAverageFrameRate"), Fps);
	V.RegisterNative(Utility, TEXT("GetMinFrameRate"), Fps);
	V.RegisterNative(Utility, TEXT("GetMaxFrameRate"), Fps);
	V.RegisterNative(Utility, TEXT("GetCurrentMemory"), [](FNativeCall& C) { C.Result = SV::MakeInt(int32(FMath::Min<uint64>(FPlatformMemory::GetStats().UsedPhysical / 1024, MAX_int32))); });
	V.RegisterNative(Utility, TEXT("OverBudget"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Utility, TEXT("GetBudgetCount"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Utility, TEXT("GetCurrentBudget"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Utility, TEXT("GetBudgetLimit"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Utility, TEXT("GetBudgetName"), [](FNativeCall& C) { C.Result = SV::MakeString(FString()); });
	for (const TCHAR* Name : { TEXT("StartFrameRateCapture"), TEXT("EndFrameRateCapture"), TEXT("CaptureFrameRate"), TEXT("EnterTestData"), TEXT("PostStartUpTimes") })
	{
		V.RegisterNative(Utility, Name, Nothing);
	}

	// ---------------------------------------------------------------- Actor / ObjectReference odds and ends
	const FName Actor(TEXT("Actor"));
	const FName Ref(TEXT("ObjectReference"));
	V.RegisterNative(Actor, TEXT("IsOverEncumbered"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(Self(C), TEXT("OverEncumbered"), FFormKey())); });
	V.RegisterNative(Ref, TEXT("GetInventoryWeight"), [this, Self](FNativeCall& C)
	{
		FVector3f W = FVector3f::ZeroVector;
		if (ActorVector && ActorVector(Self(C), TEXT("CarriedWeight"), W)) { C.Result = SV::MakeFloat(W.X); return; }
		// A container: its items' weights.
		float Sum = 0.f;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Data) for (const TPair<FFormKey, int32>& Item : ReferenceContents(Self(C)))
		{
			FItemRecordInfo Info;
			if (CEWorld::ReadItem(*Data, Item.Key, Info)) Sum += Info.Weight * Item.Value;
		}
		C.Result = SV::MakeFloat(Sum);
	});
	V.RegisterNative(Actor, TEXT("IsInKillMove"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Ref, TEXT("GetItemHealthPercent"), [](FNativeCall& C) { C.Result = SV::MakeFloat(1.f); });
	V.RegisterNative(Ref, TEXT("IsLockBroken"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Ref, TEXT("RemoveDependentAnimatedObjectReference"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	// Workshop resources: nothing here is damaged.
	V.RegisterNative(Ref, TEXT("GetResourceDamage"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });
	V.RegisterNative(Ref, TEXT("GetWorkshopResourceDamage"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });
	V.RegisterNative(Ref, TEXT("RecalculateResources"), Nothing);

	// ---------------------------------------------------------------- the rest of what mods call
	// A reference's owner: one a script set (SetActorRefOwner...), else its record's XOWN (as CEQuestFlowNatives).
	auto OwnerOf = [this](const FFormKey& Reference)
	{
		if (const TMap<FFormKey, FFormKey>* Set = State->RefForms.Find(TEXT("Owner")); Set && Set->Contains(Reference)) return (*Set)[Reference];
		FRecordData R;
		return ReadRecord(Reference, R) ? R.GetFormKey(Tag("XOWN")) : FFormKey();
	};
	// The base a reference was made from (created ones keep theirs; the player's is the player base).
	auto BaseOf = [this](const FFormKey& Reference) -> FFormKey
	{
		if (const FFormKey* Made = State->Created.Find(Reference)) return *Made;
		if (IsPlayerReference(Reference)) return FFormKey(FName(TEXT("Fallout4.esm")), 0x7);
		return ReferenceBase(Reference);
	};
	auto InFaction = [this](const FFormKey& Actor, const FFormKey& Faction)
	{
		const TMap<FFormKey, int32>* Ranks = State->FactionRanks.Find(Actor);
		if (Ranks && Ranks->Contains(Faction)) return (*Ranks)[Faction] >= 0;
		return ActorQuery && ActorQuery(Actor, TEXT("InFaction"), Faction);
	};
	// GetWorkshopOwnedObjects(akActor): the workbench's objects (linked to it by WorkshopItemKeyword) the actor owns
	// (its bed, its crops, its post).
	V.RegisterNative(Ref, TEXT("GetWorkshopOwnedObjects"), [this, Self, OwnerOf, BaseOf](FNativeCall& C)
	{
		TArray<SV> Items;
		const FFormKey Bench = Self(C), Who = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Kw = Data ? Data->GetDatabase().FindByEditorId(Tag("KYWD"), TEXT("WorkshopItemKeyword")) : FFormKey();
		if (!Bench.IsNull() && !Who.IsNull() && !Kw.IsNull())
		{
			TSet<FFormKey> Candidates;
			for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) Candidates.Append(Cell.Value);
			for (const TPair<TPair<FFormKey, FFormKey>, FFormKey>& L : State->Links) if (L.Value == Bench) Candidates.Add(L.Key.Key);
			for (const TPair<FFormKey, FFormKey>& Made : State->Created) Candidates.Add(Made.Key);
			EnsurePersistentIndex();
			if (const TArray<FFormKey>* Children = State->PersistentLinkedTo.Find(Bench)) Candidates.Append(*Children);
			for (const FFormKey& R : Candidates)
			{
				if (R == Bench || IsDisabled(R) || LinkedReference(R, Kw) != Bench) continue;
				const FFormKey Owner = OwnerOf(R);
				if (!Owner.IsNull() && (Owner == Who || Owner == BaseOf(Who))) Items.Add(FormValue(R, TEXT("ObjectReference")));
			}
		}
		C.Result = ArrayOf(TEXT("ObjectReference"), MoveTemp(Items));
	});
	// RemoveItemByComponent(akComponent, aiCount, abSilent, akOtherContainer): items with that component taken until
	// that many components are gone (the component's own item first), into the other container if there is one.
	V.RegisterNative(Ref, TEXT("RemoveItemByComponent"), [this, Self, Int](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Component = ArgForm(C, 0), Other = ArgForm(C, 3);
		int32 Left = FMath::Max(1, C.Args.IsValidIndex(1) ? Int(C, 1) : 1);
		auto Change = [this](const FFormKey& Holder, const FFormKey& Item, int32 Count)
		{
			if (ChangeCharacterInventory && ChangeCharacterInventory(Holder, Item, Count)) return;
			ChangeReferenceItem(Holder, Item, Count);
		};
		TArray<TPair<FFormKey, int32>> Held;
		TArray<FFormKey> Items;
		if (ListCharacterItems && ListCharacterItems(Me, Items)) for (const FFormKey& I : Items) Held.Emplace(I, CountCharacterItem ? CountCharacterItem(Me, I) : 0);
		else for (const TPair<FFormKey, int32>& I : ReferenceContents(Me)) Held.Emplace(I.Key, I.Value);
		Held.StableSort([&Component](const TPair<FFormKey, int32>& A, const TPair<FFormKey, int32>& B) { return (A.Key == Component) > (B.Key == Component); });
		for (const TPair<FFormKey, int32>& I : Held)
		{
			const int32 Per = I.Key == Component ? 1 : ComponentsIn(I.Key, Component);
			int32 Taken = 0;
			for (int32 n = 0; n < I.Value && Left > 0 && Per > 0; ++n, ++Taken) Left -= Per;
			if (Taken <= 0) continue;
			Change(Me, I.Key, -Taken);
			if (!Other.IsNull()) Change(Other, I.Key, Taken);
			if (Left <= 0) break;
		}
	});
	V.RegisterNative(Ref, TEXT("RemoveAllModsFromInventoryItem"), [this, Self](FNativeCall& C)
	{
		if (TMap<FFormKey, TArray<FFormKey>>* Held = State->ItemMods.Find(Self(C)); Held && Held->Remove(ArgForm(C, 0)) > 0) ++ItemModsRevision;
	});
	// GetLocRefTypes(): its own (XLRT) and those scripts gave it.
	V.RegisterNative(Ref, TEXT("GetLocRefTypes"), [this, Self, Forms](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		TArray<FFormKey> Types;
		FRecordData R;
		if (ReadRecord(Me, R)) Types = AllForms(R, Tag("XLRT"));
		if (const FCEScriptState::FRefInfo* Info = State->RefInfos.Find(Me)) for (const FFormKey& T : Info->RefTypes) Types.AddUnique(T);
		C.Result = Forms(TEXT("LocationRefType"), Types);
	});
	// A map marker one can fast travel to: found (and shown).
	V.RegisterNative(Ref, TEXT("CanFastTravelToMarker"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->DiscoveredMarkers.Contains(Self(C))); });
	// The zone a reference is in: its cell's (XEZN), else its location's (the zone naming it, or a parent's).
	auto ZoneOf = [this, GivenForm](const FFormKey& Reference)
	{
		FRecordData Cell;
		const FFormKey CellKey = CurrentCellOf(Reference);
		if (const FFormKey Z = !CellKey.IsNull() && ReadRecord(CellKey, Cell) ? Cell.GetFormKey(Tag("XEZN")) : FFormKey(); !Z.IsNull()) return Z;
		if (State->LocationZones.IsEmpty())
		{
			if (const TSharedPtr<const FCEGameData> Data = GameData())
			{
				for (const FFormKey& Z : Data->GetDatabase().GetFormsOfType(Tag("ECZN")))
				{
					FRecordData R;
					const FFormKey* Given = GivenForm(TEXT("ZoneLocation"), Z);
					const FFormKey Loc = Given ? *Given : (ReadRecord(Z, R) ? R.GetFormKey(Tag("DATA"), 4) : FFormKey());
					if (!Loc.IsNull()) State->LocationZones.Add(Loc, Z);
				}
			}
			State->LocationZones.Add(FFormKey(), FFormKey()); // (built)
		}
		FFormKey At = ReferenceLocation(Reference);
		for (int32 Depth = 0; !At.IsNull() && Depth < 16; ++Depth)
		{
			if (const FFormKey Z = State->LocationZones.FindRef(At); !Z.IsNull()) return Z;
			FRecordData L;
			At = ReadRecord(At, L) ? L.GetFormKey(Tag("PNAM")) : FFormKey();
		}
		return FFormKey();
	};
	// CalculateEncounterLevel(aiDifficulty): the player's level held within its zone's levels (easy and hard a step
	// either side, as the game's leveled lists' difficulty does).
	V.RegisterNative(Ref, TEXT("CalculateEncounterLevel"), [this, Self, Int, ZoneOf, ZoneByte](FNativeCall& C)
	{
		int32 Level = GetPlayerLevel ? GetPlayerLevel(PlayerReference()) : 1;
		static constexpr float Scale[5] = { 0.5f, 1.f, 1.5f, 2.f, 2.5f };
		Level = FMath::Max(1, FMath::RoundToInt(Level * Scale[FMath::Clamp(Int(C, 0), 0, 4)]));
		if (const FFormKey Z = ZoneOf(Self(C)); !Z.IsNull())
		{
			const int32 Min = ZoneByte(Z, TEXT("ZoneMinLevel"), 9), Max = ZoneByte(Z, TEXT("ZoneMaxLevel"), 11);
			Level = FMath::Max(Level, Min);
			if (Max > 0) Level = FMath::Min(Level, Max);
		}
		C.Result = SV::MakeInt(Level);
	});
	// Radios: the frequency set, else the activator's (RADR: sound model, frequency, volume...).
	V.RegisterNative(Ref, TEXT("GetRadioFrequency"), [this, Self, GivenText, BaseOf](FNativeCall& C)
	{
		if (const FString* Given = GivenText(TEXT("RadioFrequency"), Self(C))) { C.Result = SV::MakeFloat(FCString::Atof(**Given)); return; }
		FRecordData R;
		float F = 0.f;
		if (ReadRecord(BaseOf(Self(C)), R)) R.Read(Tag("RADR"), 4, F);
		C.Result = SV::MakeFloat(F);
	});
	V.RegisterNative(Ref, TEXT("SetRadioFrequency"), [Self, SetText](FNativeCall& C) { SetText(TEXT("RadioFrequency"), Self(C), FString::SanitizeFloat(C.Args.Num() ? C.Args[0].AsFloat() : 0.f)); });
	// SplineTranslateToRefNode(target, node, tangent, speed, rotation speed): glides there, as SplineTranslateTo (the
	// node's offset isn't known here: the reference's own place).
	V.RegisterNative(Ref, TEXT("SplineTranslateToRefNode"), [this, Self](FNativeCall& C)
	{
		FPlacement P, Mine;
		if (!LocateReference(ArgForm(C, 0), P)) return;
		if (LocateReference(Self(C), Mine)) P.Scale = Mine.Scale; // (its own size kept)
		StartTranslation(Self(C), P, C.Args.IsValidIndex(3) ? C.Args[3].AsFloat() : 0.f, C.Args.IsValidIndex(4) ? C.Args[4].AsFloat() : 0.f);
	});
	// Material swaps: the one set, else the reference's own (XMSP); drawn as placed (ApplyMaterialSwap is quiet too).
	V.RegisterNative(Ref, TEXT("GetMaterialSwap"), [this, Self, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("MaterialSwap"), Self(C));
		C.Result = FormValue(Given ? *Given : RecordForm(Self(C), Tag("XMSP")), TEXT("MatSwap"));
	});
	V.RegisterNative(Ref, TEXT("SetMaterialSwap"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("MaterialSwap"), Self(C), ArgForm(C, 0)); });
	// GetConnectPoints(): its model's snap points (BSConnectPoint::Parents) where they are in the world.
	V.RegisterNative(Ref, TEXT("GetConnectPoints"), [this, Self, BaseOf](FNativeCall& C)
	{
		TArray<SV> Items;
		const FFormKey Me = Self(C);
		FPlacement P;
		UCEWorkshopSubsystem* Workshop = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
		if (Workshop && LocateReference(Me, P))
		{
			const FTransform Ref = CEWorld::ToUnrealTransform(P);
			for (const UCEWorkshopSubsystem::FSnapPoint& S : Workshop->SnapPointsOf(BaseOf(Me)))
			{
				const FTransform W = S.Local * Ref;
				const FVector3f At = CEWorld::ToGamePosition(W.GetLocation());
				const FVector3f Fwd = CEWorld::ToUnrealDirection(FVector3f(W.GetRotation().GetForwardVector()));
				SV Point = VM->NewStruct(TEXT("ObjectReference#ConnectPoint"));
				auto Set = [&Point](const TCHAR* Name, SV Value) { if (SV* M = FScriptVM::StructMember(Point, Name)) *M = MoveTemp(Value); };
				Set(TEXT("parent"), SV::MakeString(FString()));
				Set(TEXT("name"), SV::MakeString(S.Name));
				Set(TEXT("x"), SV::MakeFloat(At.X));
				Set(TEXT("y"), SV::MakeFloat(At.Y));
				Set(TEXT("z"), SV::MakeFloat(At.Z));
				// (Heading clockwise from north, pitch down positive, as the game's angles.)
				Set(TEXT("yaw"), SV::MakeFloat(FMath::RadiansToDegrees(FMath::Atan2(Fwd.X, Fwd.Y))));
				Set(TEXT("pitch"), SV::MakeFloat(FMath::RadiansToDegrees(-FMath::Asin(FMath::Clamp(Fwd.Z, -1.f, 1.f)))));
				Set(TEXT("roll"), SV::MakeFloat(0.f));
				Set(TEXT("scale"), SV::MakeFloat(float(W.GetScale3D().X)));
				Items.Add(MoveTemp(Point));
			}
		}
		C.Result = ArrayOf(TEXT("ObjectReference#ConnectPoint"), MoveTemp(Items));
	});
	// Machines and sound the world doesn't run here (conveyors, fans) or that has nothing to pause.
	for (const TCHAR* Name : { TEXT("ConveyorBeltOn"), TEXT("ApplyFanMotor"), TEXT("PauseAudio"), TEXT("ResumeAudio") }) V.RegisterNative(Ref, Name, Nothing);

	// Actor
	// DogDropItems(): what the dog carries in its mouth (whatever it holds that it isn't wearing) put down.
	V.RegisterNative(Actor, TEXT("DogDropItems"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		TArray<FFormKey> Items;
		if (!ListCharacterItems || !ListCharacterItems(Me, Items)) return;
		int32 Dropped = 0;
		for (const FFormKey& Item : Items)
		{
			if (Dropped >= 8) break;
			if (ActorQuery && ActorQuery(Me, TEXT("Equipped"), Item)) continue;
			const int32 N = CountCharacterItem ? CountCharacterItem(Me, Item) : 1;
			if (N <= 0 || !ChangeCharacterInventory || !ChangeCharacterInventory(Me, Item, -N)) continue;
			FFormKey Made;
			for (int32 i = 0; i < FMath::Min(N, 16); ++i) Made = CreateReference(Item, Me); // (a stack drops as a few, as DropObject)
			SendInventoryEvent(Me, TEXT("OnItemRemoved"), Item, { FormValue(Item, TEXT("Form")), SV::MakeInt(N), FormValue(Made, TEXT("ObjectReference")), SV() });
			++Dropped;
		}
	});
	auto Flag = [this](const TCHAR* Kind) -> TSet<FFormKey>& { return State->RefFlags.FindOrAdd(FName(Kind)); };
	V.RegisterNative(Actor, TEXT("SetPlayerControls"), [Self, Flag](FNativeCall& C) { if (C.Args.Num() && C.Args[0].AsBool()) Flag(TEXT("PlayerControls")).Add(Self(C)); else Flag(TEXT("PlayerControls")).Remove(Self(C)); });
	V.RegisterNative(Actor, TEXT("GetPlayerControls"), [Self, Flag](FNativeCall& C) { C.Result = SV::MakeBool(Flag(TEXT("PlayerControls")).Contains(Self(C))); });
	V.RegisterNative(Actor, TEXT("IsIntimidated"), [Self, Flag](FNativeCall& C) { C.Result = SV::MakeBool(Flag(TEXT("Intimidated")).Contains(Self(C))); });
	V.RegisterNative(Actor, TEXT("SetForcedLandingMarker"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("ForcedLandingMarker"), Self(C), ArgForm(C, 0)); });
	// GetLightLevel(): how lit it stands, the game's scale (about 0 dark to 100 daylight).
	V.RegisterNative(Actor, TEXT("GetLightLevel"), [this, Self](FNativeCall& C)
	{
		FVector3f L = FVector3f::ZeroVector;
		C.Result = SV::MakeFloat(ActorVector && ActorVector(Self(C), TEXT("LightLevel"), L) ? L.X * 100.f : 50.f);
	});
	// IsProtected(): set so by a script, else its base's flag (ACBS 0x800).
	V.RegisterNative(Actor, TEXT("IsProtected"), [this, Self, BaseOf, Flag](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Base = BaseOf(Me);
		FRecordData R;
		uint32 Acbs = 0;
		C.Result = SV::MakeBool(State->Protected.Contains(Me) || Flag(TEXT("BaseProtected")).Contains(Base) || (ReadRecord(Base, R) && R.Read(Tag("ACBS"), 0, Acbs) && (Acbs & 0x800)));
	});
	// PathToReference(target, walk/run 0..1): walks there; the script goes on when it arrives (true) or can't (false).
	V.RegisterNative(Actor, TEXT("PathToReference"), [this, Self](FNativeCall& C)
	{
		C.Result = SV::MakeBool(false);
		if (!PathActorTo) return;
		const uint64 Stack = C.StackId;
		TWeakObjectPtr<UCEScriptSubsystem> WeakThis(this);
		// (Called later, on arriving or giving up: never before the stack is waiting.)
		if (PathActorTo(Self(C), ArgForm(C, 0), C.Args.IsValidIndex(1) ? C.Args[1].AsFloat() : 0.5f, [WeakThis, Stack](bool bArrived)
		{
			if (WeakThis.IsValid() && WeakThis->VM) WeakThis->VM->Resume(Stack, SV::MakeBool(bArrived));
		}))
		{
			C.bPending = true;
		}
	});
	// StartFrenzyAttack(chance, interval): the game's frenzied creatures lash out at whoever is near; their combat here
	// picks its own targets already.
	V.RegisterNative(Actor, TEXT("StartFrenzyAttack"), Nothing);
	// WouldBeStealing(akObject): it's someone else's (owned by another actor or base, or a faction it's not in).
	V.RegisterNative(Actor, TEXT("WouldBeStealing"), [this, Self, OwnerOf, BaseOf, InFaction](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Thing = ArgForm(C, 0);
		FFormKey Owner = OwnerOf(Thing);
		// Unowned things in an owned cell are the cell's owner's.
		if (Owner.IsNull())
		{
			FRecordData Cell;
			const FFormKey CellKey = CurrentCellOf(Thing);
			if (!CellKey.IsNull() && ReadRecord(CellKey, Cell)) Owner = Cell.GetFormKey(Tag("XOWN"));
		}
		bool bTheirs = false;
		if (!Owner.IsNull() && Owner != Me && Owner != BaseOf(Me))
		{
			bTheirs = FormType(Owner) == Tag("FACT") ? !InFaction(Me, Owner) : true;
		}
		C.Result = SV::MakeBool(bTheirs);
	});
	// ActorBase.SetOutfit(akOutfit, abSleepOutfit): everyone of that base wears it (those loaded now, and those that
	// load later).
	V.RegisterNative(TEXT("ActorBase"), TEXT("SetOutfit"), [this, Self, SetForm](FNativeCall& C)
	{
		const FFormKey Base = Self(C), Outfit = ArgForm(C, 0);
		if (Base.IsNull() || (C.Args.IsValidIndex(1) && C.Args[1].AsBool())) return;
		SetForm(TEXT("BaseOutfit"), Base, Outfit);
		TSet<FFormKey> Loaded;
		for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) Loaded.Append(Cell.Value);
		for (const TPair<FFormKey, FFormKey>& Made : State->Created) if (Made.Value == Base) Loaded.Add(Made.Key);
		for (const FFormKey& R : Loaded)
		{
			if (ReferenceBase(R) != Base && State->Created.FindRef(R) != Base) continue;
			State->Outfits.Add(R, Outfit);
			if (ActorCommand) ActorCommand(R, TEXT("SetOutfit"), Outfit);
		}
	});

	// Cells, water, factions, furniture
	V.RegisterNative(TEXT("Cell"), TEXT("GetWaterType"), [this, Self, RecordForm](FNativeCall& C) { C.Result = FormValue(RecordForm(Self(C), Tag("XCWT")), TEXT("WaterType")); });
	// WATR XNAM: the spell drinking it casts (YNAM: touching it).
	V.RegisterNative(TEXT("WaterType"), TEXT("GetConsumeSpell"), [this, Self, RecordForm](FNativeCall& C) { C.Result = FormValue(RecordForm(Self(C), Tag("XNAM")), TEXT("Spell")); });
	V.RegisterNative(TEXT("WaterType"), TEXT("GetContactSpell"), [this, Self, RecordForm](FNativeCall& C) { C.Result = FormValue(RecordForm(Self(C), Tag("YNAM")), TEXT("Spell")); });
	// IsFactionInCrimeGroup(akOther): the two share a crime group (CRGR: a form list of factions) or are the same.
	V.RegisterNative(TEXT("Faction"), TEXT("IsFactionInCrimeGroup"), [this, Self, RecordForm](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Other = ArgForm(C, 0);
		bool bShared = !Me.IsNull() && Me == Other;
		for (const FFormKey& F : { Me, Other })
		{
			if (bShared) break;
			const FFormKey Group = RecordForm(F, Tag("CRGR"));
			if (Group.IsNull()) continue;
			const TArray<FFormKey> Members = GetListContents(Group);
			bShared = Members.Contains(F == Me ? Other : Me);
		}
		C.Result = SV::MakeBool(bShared);
	});
	// Furniture.GetAssociatedForm(): NAM1 (a mounted gun's weapon...).
	V.RegisterNative(TEXT("Furniture"), TEXT("GetAssociatedForm"), [this, Self, RecordForm](FNativeCall& C) { C.Result = FormValue(RecordForm(Self(C), Tag("NAM1")), TEXT("Form")); });

	// Locations: their static references (LCSR / ACSR) by ref type, the master's and each override's.
	auto LocationRefs = [this](const FFormKey& Location, const FFormKey& RefType)
	{
		TArray<FFormKey> Out;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || Location.IsNull()) return Out;
		TArray<FLocationReference> Refs;
		for (const FRecordData& Version : Data->GetDatabase().ReadAllVersions(Location)) CEData::DecodeLocationReferences(Version, Refs);
		for (const FLocationReference& L : Refs) if (L.RefType == RefType && !L.Reference.IsNull()) Out.AddUnique(L.Reference);
		return Out;
	};
	V.RegisterNative(TEXT("Location"), TEXT("HasRefType"), [this, Self, LocationRefs](FNativeCall& C) { C.Result = SV::MakeBool(!LocationRefs(Self(C), ArgForm(C, 0)).IsEmpty()); });
	auto CountLife = [this, Self, LocationRefs](bool bAlive)
	{
		return [this, Self, LocationRefs, bAlive](FNativeCall& C)
		{
			int32 N = 0;
			for (const FFormKey& R : LocationRefs(Self(C), ArgForm(C, 0)))
			{
				if (FormType(R) != Tag("ACHR") || IsDisabled(R)) continue;
				if (IsActorDead(R) != bAlive) ++N;
			}
			C.Result = SV::MakeInt(N);
		};
	};
	V.RegisterNative(TEXT("Location"), TEXT("GetRefTypeAliveCount"), CountLife(true));
	V.RegisterNative(TEXT("Location"), TEXT("GetRefTypeDeadCount"), CountLife(false));
	// HasCommonParent(akOther, akFilter): a location both are inside (with that keyword, if one is given).
	V.RegisterNative(TEXT("Location"), TEXT("HasCommonParent"), [this, Self](FNativeCall& C)
	{
		auto Parents = [this](FFormKey At)
		{
			TArray<FFormKey> Out;
			for (int32 Depth = 0; !At.IsNull() && Depth < 16; ++Depth)
			{
				FRecordData L;
				At = ReadRecord(At, L) ? L.GetFormKey(Tag("PNAM")) : FFormKey();
				if (!At.IsNull()) Out.AddUnique(At);
			}
			return Out;
		};
		const FFormKey Filter = ArgForm(C, 1);
		const TArray<FFormKey> Mine = Parents(Self(C)), Theirs = Parents(ArgForm(C, 0));
		bool bCommon = false;
		for (const FFormKey& P : Mine)
		{
			if (!Theirs.Contains(P)) continue;
			if (Filter.IsNull()) { bCommon = true; break; }
			FRecordData L;
			if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(P); Added && Added->Contains(Filter)) { bCommon = true; break; }
			if (ReadRecord(P, L) && AllForms(L, Tag("KWDA")).Contains(Filter)) { bCommon = true; break; }
		}
		C.Result = SV::MakeBool(bCommon);
	});

	V.RegisterNative(TEXT("ScriptObject"), TEXT("UnregisterForAllRadiationDamageEvents"), [this](FNativeCall& C)
	{
		if (TArray<TWeakPtr<FScriptInstance>>* L = GameEventListeners.Find(TEXT("RadiationDamageEvent"))) L->RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
	});

	// ================================================================ Lighthouse Papyrus Extender (the clear ones)
	// From the functions' names and declarations (its documentation couldn't be read): what they plainly mean. Its
	// version still says "not installed" (CELibraryNatives.cpp), so mods that check keep their fallbacks; those that
	// call without checking get answers. Codes and indexes the declarations don't explain are left out.
	const FName Lh(TEXT("Lighthouse"));
	auto Fl = [](const FNativeCall& C, int32 i, float D = 0.f) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : D; };
	auto Bo = [](const FNativeCall& C, int32 i, bool D = false) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : D; };
	auto Arr = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) && C.Args[i].Type == SV::EType::Array ? C.Args[i].Array : TSharedPtr<CEScript::FScriptArray>(); };
	auto FormsIn = [this, Arr](const FNativeCall& C, int32 i)
	{
		TArray<FFormKey> Out;
		if (const TSharedPtr<CEScript::FScriptArray> A = Arr(C, i)) for (const SV& V : A->Items) Out.Add(FormOf(V.Object));
		return Out;
	};
	// Arrays: CreateArray<T>(size, fill), ResizeArray<T>(array, size, fill), SortArray<T>(array, descending, start, end).
	for (const TPair<const TCHAR*, const TCHAR*>& T : { TPair<const TCHAR*, const TCHAR*>(TEXT("Actor"), TEXT("Actor")), { TEXT("Bool"), TEXT("Bool") },
		{ TEXT("COBJ"), TEXT("ConstructibleObject") }, { TEXT("Float"), TEXT("Float") }, { TEXT("Form"), TEXT("Form") }, { TEXT("Int"), TEXT("Int") },
		{ TEXT("Ref"), TEXT("ObjectReference") }, { TEXT("String"), TEXT("String") } })
	{
		const FName Element(T.Value);
		V.RegisterNative(Lh, FName(FString(TEXT("CreateArray")) + T.Key), [Element, Int](FNativeCall& C)
		{
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = Element;
			A->Items.Init(C.Args.IsValidIndex(1) ? C.Args[1] : SV(), FMath::Clamp(Int(C, 0), 0, 128));
			C.Result = SV::MakeArray(A);
		});
		V.RegisterNative(Lh, FName(FString(TEXT("ResizeArray")) + T.Key), [Element, Int, Arr](FNativeCall& C)
		{
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = Element;
			if (const TSharedPtr<CEScript::FScriptArray> In = Arr(C, 0)) A->Items = In->Items;
			const int32 N = FMath::Clamp(Int(C, 1), 0, 128);
			if (A->Items.Num() > N) A->Items.SetNum(N);
			while (A->Items.Num() < N) A->Items.Add(C.Args.IsValidIndex(2) ? C.Args[2] : SV());
			C.Result = SV::MakeArray(A);
		});
	}
	for (const TCHAR* T : { TEXT("Float"), TEXT("Int"), TEXT("String") })
	{
		const FString Kind(T);
		V.RegisterNative(Lh, FName(TEXT("SortArray") + Kind), [Kind, Int, Bo, Arr](FNativeCall& C)
		{
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = FName(*Kind);
			if (const TSharedPtr<CEScript::FScriptArray> In = Arr(C, 0)) A->Items = In->Items;
			const int32 Num = A->Items.Num();
			// (Start and end are indexes, inclusive; an end below the start or past the array: to its end.)
			const int32 Start = FMath::Clamp(Int(C, 2), 0, FMath::Max(Num - 1, 0));
			int32 End = C.Args.IsValidIndex(3) ? Int(C, 3) : Num - 1;
			if (End < Start || End >= Num) End = Num - 1;
			const bool bDown = Bo(C, 1);
			if (Num > 1 && End > Start)
			{
				TArrayView<SV> Part(A->Items.GetData() + Start, End - Start + 1);
				Algo::Sort(Part, [&Kind, bDown](const SV& X, const SV& Y)
				{
					const bool bLess = Kind == TEXT("String") ? X.AsString().Compare(Y.AsString(), ESearchCase::IgnoreCase) < 0
						: Kind == TEXT("Int") ? X.AsInt() < Y.AsInt() : X.AsFloat() < Y.AsFloat();
					const bool bMore = Kind == TEXT("String") ? X.AsString().Compare(Y.AsString(), ESearchCase::IgnoreCase) > 0
						: Kind == TEXT("Int") ? X.AsInt() > Y.AsInt() : X.AsFloat() > Y.AsFloat();
					return bDown ? bMore : bLess;
				});
			}
			C.Result = SV::MakeArray(A);
		});
	}
	V.RegisterNative(Lh, TEXT("RemoveKeywordFromArray"), [this, Arr](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Keyword");
		const FFormKey Drop = ArgForm(C, 1);
		if (const TSharedPtr<CEScript::FScriptArray> In = Arr(C, 0)) for (const SV& K : In->Items) if (FormOf(K.Object) != Drop) A->Items.Add(K);
		C.Result = SV::MakeArray(A);
	});
	// Maths.
	auto Choose = [](int32 N, int32 K) { if (K < 0 || K > N) return 0.0; double R = 1.0; for (int32 i = 1; i <= K; ++i) R = R * (N - K + i) / i; return R; };
	V.RegisterNative(Lh, TEXT("BinomialCoefficient"), [Int, Choose](FNativeCall& C) { C.Result = SV::MakeInt(int32(FMath::Min(Choose(Int(C, 0), Int(C, 1)), double(MAX_int32)))); });
	auto Binomial = [Choose](int32 N, double P, int32 K) { return Choose(N, K) * FMath::Pow(P, double(K)) * FMath::Pow(1.0 - P, double(N - K)); };
	V.RegisterNative(Lh, TEXT("BinomialDistribution"), [Int, Fl, Binomial](FNativeCall& C) { C.Result = SV::MakeFloat(float(Binomial(Int(C, 0), Fl(C, 1), Int(C, 2)))); });
	V.RegisterNative(Lh, TEXT("BinomialDistributionCumulative"), [Int, Fl, Binomial](FNativeCall& C)
	{
		double Sum = 0.0;
		for (int32 k = 0; k <= FMath::Min(Int(C, 2), Int(C, 0)); ++k) Sum += Binomial(Int(C, 0), Fl(C, 1), k);
		C.Result = SV::MakeFloat(float(FMath::Min(Sum, 1.0)));
	});
	auto Poisson = [](double L, int32 K) { double R = FMath::Exp(-L); for (int32 i = 1; i <= K; ++i) R *= L / i; return K < 0 ? 0.0 : R; };
	V.RegisterNative(Lh, TEXT("PoissonDistribution"), [Int, Fl, Poisson](FNativeCall& C) { C.Result = SV::MakeFloat(float(Poisson(Fl(C, 0), Int(C, 1)))); });
	V.RegisterNative(Lh, TEXT("PoissonCumulativeProbability"), [Int, Fl, Poisson](FNativeCall& C)
	{
		double Sum = 0.0;
		for (int32 k = 0; k <= Int(C, 1); ++k) Sum += Poisson(Fl(C, 0), k);
		C.Result = SV::MakeFloat(float(FMath::Min(Sum, 1.0)));
	});
	V.RegisterNative(Lh, TEXT("LogAddExp"), [Fl](FNativeCall& C)
	{
		const double X = Fl(C, 0), Y = Fl(C, 1), M = FMath::Max(X, Y);
		C.Result = SV::MakeFloat(float(M + FMath::Loge(FMath::Exp(X - M) + FMath::Exp(Y - M))));
	});
	// A normal spread over the range (its middle the mean, six deviations across), held inside it.
	V.RegisterNative(Lh, TEXT("GaussianDistribution"), [Fl](FNativeCall& C)
	{
		const float Lo = Fl(C, 0), Hi = Fl(C, 1);
		const float U1 = FMath::Max(FMath::FRand(), 1e-6f), U2 = FMath::FRand();
		const float Z = FMath::Sqrt(-2.f * FMath::Loge(U1)) * FMath::Cos(2.f * PI * U2);
		C.Result = SV::MakeFloat(FMath::Clamp((Lo + Hi) * 0.5f + Z * (Hi - Lo) / 6.f, FMath::Min(Lo, Hi), FMath::Max(Lo, Hi)));
	});
	// Strings and numbers.
	V.RegisterNative(Lh, TEXT("IncludesSuffix"), [Str, Bo](FNativeCall& C) { C.Result = SV::MakeBool(Str(C, 0).EndsWith(Str(C, 1), Bo(C, 2) ? ESearchCase::CaseSensitive : ESearchCase::IgnoreCase)); });
	V.RegisterNative(Lh, TEXT("ToUpper"), [Str](FNativeCall& C) { C.Result = SV::MakeString(Str(C, 0).ToUpper()); });
	V.RegisterNative(Lh, TEXT("IntToHex"), [Int, Bo](FNativeCall& C)
	{
		FString S = FString::Printf(TEXT("%X"), uint32(Int(C, 0)));
		while (S.Len() < Int(C, 1)) S = TEXT("0") + S;
		C.Result = SV::MakeString(Bo(C, 2) ? TEXT("0x") + S : S);
	});
	V.RegisterNative(Lh, TEXT("IntToBin"), [Int, Bo](FNativeCall& C)
	{
		uint32 N = uint32(Int(C, 0));
		FString S;
		do { S = ((N & 1) ? TEXT("1") : TEXT("0")) + S; N >>= 1; } while (N);
		while (S.Len() < Int(C, 1)) S = TEXT("0") + S;
		C.Result = SV::MakeString(Bo(C, 2) ? TEXT("0b") + S : S);
	});
	V.RegisterNative(Lh, TEXT("HexToInt"), [Str](FNativeCall& C)
	{
		FString S = Str(C, 0).TrimStartAndEnd();
		if (S.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) S.RightChopInline(2);
		C.Result = SV::MakeInt(int32(FCString::Strtoui64(*S, nullptr, 16)));
	});
	V.RegisterNative(Lh, TEXT("GetSystemTime"), [](FNativeCall& C)
	{
		// (Year, month, day of the week (0 Sunday), day, hour, minute, second, millisecond: the system clock's fields.)
		const FDateTime Now = FDateTime::Now();
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Int");
		for (const int32 V : { Now.GetYear(), Now.GetMonth(), int32((int32(Now.GetDayOfWeek()) + 1) % 7), Now.GetDay(), Now.GetHour(), Now.GetMinute(), Now.GetSecond(), Now.GetMillisecond() }) A->Items.Add(SV::MakeInt(V));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Lh, TEXT("DoNothing"), Nothing);
	// A mod asking to crash the game (its own sanity checks): said in the log, not done.
	V.RegisterNative(Lh, TEXT("CrashTheGame"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Error, TEXT("Lighthouse.CrashTheGame from %s: %s (not crashing)"), *Str(C, 0), *Str(C, 1)); });

	// Forms and records.
	V.RegisterNative(Lh, TEXT("GetFormByEditorID"), [this, Str](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString Name = Str(C, 0);
		FFormKey Found;
		if (Data && !Name.IsEmpty())
		{
			for (const TCHAR* T : { TEXT("QUST"), TEXT("GLOB"), TEXT("KYWD"), TEXT("FLST"), TEXT("MISC"), TEXT("WEAP"), TEXT("ARMO"), TEXT("AMMO"), TEXT("ALCH"),
				TEXT("BOOK"), TEXT("NPC_"), TEXT("FACT"), TEXT("SPEL"), TEXT("MGEF"), TEXT("PERK"), TEXT("LVLI"), TEXT("LVLN"), TEXT("COBJ"), TEXT("OMOD"),
				TEXT("MESG"), TEXT("ACTI"), TEXT("CONT"), TEXT("FURN"), TEXT("STAT"), TEXT("SOUN"), TEXT("SNDR"), TEXT("AVIF"), TEXT("RACE"), TEXT("LCTN"),
				TEXT("CELL"), TEXT("WRLD"), TEXT("WTHR"), TEXT("IDLE"), TEXT("PACK"), TEXT("ENCH"), TEXT("EXPL"), TEXT("PROJ"), TEXT("HAZD"), TEXT("LIGH"),
				TEXT("OTFT"), TEXT("TERM"), TEXT("NOTE"), TEXT("KEYM"), TEXT("INGR"), TEXT("DOOR"), TEXT("SCEN"), TEXT("LCRT"), TEXT("ECZN"), TEXT("CMPO") })
			{
				Found = Data->GetDatabase().FindByEditorId(uint32(T[0]) | (uint32(T[1]) << 8) | (uint32(T[2]) << 16) | (uint32(T[3]) << 24), Name);
				if (!Found.IsNull()) break;
			}
		}
		C.Result = FormValue(Found, TEXT("Form"));
	});
	V.RegisterNative(Lh, TEXT("IsFormInMod"), [this, Str](FNativeCall& C) { const FFormKey F = ArgForm(C, 0); C.Result = SV::MakeBool(!F.IsNull() && F.Plugin.ToString().Equals(Str(C, 1), ESearchCase::IgnoreCase)); });
	// Made while playing (placed by scripts), not in a plugin.
	V.RegisterNative(Lh, TEXT("IsDynamicForm"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State->Created.Contains(ArgForm(C, 0))); });
	V.RegisterNative(Lh, TEXT("GetFormWeight"), [this](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		FItemRecordInfo Info;
		C.Result = SV::MakeFloat(Data && CEWorld::ReadItem(*Data, ArgForm(C, 0), Info) ? Info.Weight : 0.f);
	});
	V.RegisterNative(Lh, TEXT("GetArmorHealth"), [this](FNativeCall& C) { FRecordData R; uint32 H = 0; if (ReadRecord(ArgForm(C, 0), R)) R.Read(Tag("DATA"), 8, H); C.Result = SV::MakeInt(int32(H)); });
	// Ammo: DNAM projectile (0), flags (4), damage (8).
	V.RegisterNative(Lh, TEXT("GetAmmoProjectile"), [this, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("AmmoProjectile"), ArgForm(C, 0));
		C.Result = FormValue(Given ? *Given : RecordForm(ArgForm(C, 0), Tag("DNAM"), 0), TEXT("Projectile"));
	});
	V.RegisterNative(Lh, TEXT("SetAmmoProjectile"), [this, SetForm](FNativeCall& C) { SetForm(TEXT("AmmoProjectile"), ArgForm(C, 0), ArgForm(C, 1)); });
	V.RegisterNative(Lh, TEXT("GetAmmoDamage"), [this, GivenText](FNativeCall& C)
	{
		if (const FString* Given = GivenText(TEXT("AmmoDamage"), ArgForm(C, 0))) { C.Result = SV::MakeFloat(FCString::Atof(**Given)); return; }
		FRecordData R;
		float D = 0.f;
		if (ReadRecord(ArgForm(C, 0), R)) R.Read(Tag("DNAM"), 8, D);
		C.Result = SV::MakeFloat(D);
	});
	V.RegisterNative(Lh, TEXT("SetAmmoDamage"), [this, Fl, SetText](FNativeCall& C) { SetText(TEXT("AmmoDamage"), ArgForm(C, 0), FString::SanitizeFloat(Fl(C, 1))); });
	// Leveled lists: LVLD chance none, LVLG its global, LVLF flags (0x4 use all).
	V.RegisterNative(Lh, TEXT("GetLeveledListChanceNone"), [this, GivenText](FNativeCall& C)
	{
		if (const FString* Given = GivenText(TEXT("ChanceNone"), ArgForm(C, 0))) { C.Result = SV::MakeInt(FCString::Atoi(**Given)); return; }
		FRecordData R;
		uint8 N = 0;
		if (ReadRecord(ArgForm(C, 0), R)) R.Read(Tag("LVLD"), 0, N);
		C.Result = SV::MakeInt(N);
	});
	V.RegisterNative(Lh, TEXT("SetLeveledListChanceNone"), [this, Int, SetText](FNativeCall& C) { SetText(TEXT("ChanceNone"), ArgForm(C, 0), FString::FromInt(FMath::Clamp(Int(C, 1), 0, 100))); });
	V.RegisterNative(Lh, TEXT("GetChanceNoneGlobal"), [this, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("ChanceNoneGlobal"), ArgForm(C, 0));
		C.Result = FormValue(Given ? *Given : RecordForm(ArgForm(C, 0), Tag("LVLG")), TEXT("GlobalVariable"));
	});
	V.RegisterNative(Lh, TEXT("SetChanceNoneGlobal"), [this, SetForm](FNativeCall& C) { SetForm(TEXT("ChanceNoneGlobal"), ArgForm(C, 0), ArgForm(C, 1)); });
	V.RegisterNative(Lh, TEXT("GetUseAll"), [this, RecordByte](FNativeCall& C) { C.Result = SV::MakeBool((RecordByte(ArgForm(C, 0), Tag("LVLF"), 0) & 0x4) != 0); });
	// Actor bases: ZNAM combat style, INAM death item, SNAM factions, PRKR perks, ACBS flags (0x10 auto-calc, 0x80 PC level mult).
	auto BaseForm = [this, BaseOf](const FFormKey& F) { return FormType(F) == Tag("NPC_") ? F : BaseOf(F); };
	V.RegisterNative(Lh, TEXT("GetActorBaseCombatStyle"), [this, BaseForm, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("CombatStyle"), BaseForm(ArgForm(C, 0)));
		C.Result = FormValue(Given ? *Given : RecordForm(BaseForm(ArgForm(C, 0)), Tag("ZNAM")), TEXT("CombatStyle"));
	});
	V.RegisterNative(Lh, TEXT("GetCombatStyle"), [this, BaseForm, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("CombatStyle"), ArgForm(C, 0));
		if (!Given) Given = GivenForm(TEXT("CombatStyle"), BaseForm(ArgForm(C, 0)));
		C.Result = FormValue(Given ? *Given : RecordForm(BaseForm(ArgForm(C, 0)), Tag("ZNAM")), TEXT("CombatStyle"));
	});
	V.RegisterNative(Lh, TEXT("SetFormCombatStyle"), [this, SetForm](FNativeCall& C) { SetForm(TEXT("CombatStyle"), ArgForm(C, 0), ArgForm(C, 1)); });
	V.RegisterNative(Lh, TEXT("GetDeathItem"), [this, BaseForm, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("DeathItem"), BaseForm(ArgForm(C, 0)));
		C.Result = FormValue(Given ? *Given : RecordForm(BaseForm(ArgForm(C, 0)), Tag("INAM")), TEXT("LeveledItem"));
	});
	V.RegisterNative(Lh, TEXT("SetDeathItem"), [this, BaseForm, SetForm](FNativeCall& C) { SetForm(TEXT("DeathItem"), BaseForm(ArgForm(C, 0)), ArgForm(C, 1)); });
	V.RegisterNative(Lh, TEXT("GetFactions"), [this, BaseForm, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		if (ReadRecord(BaseForm(ArgForm(C, 0)), R))
		{
			// (SNAM: faction, rank; one each.)
			for (int32 i = 0; i < R.Count(Tag("SNAM")); ++i)
			{
				const TConstArrayView<uint8> B = R.Get(Tag("SNAM"), i);
				uint32 Id = 0;
				if (B.Num() >= 4) FMemory::Memcpy(&Id, B.GetData(), 4);
				if (const FFormKey F = Id ? R.ResolveFormId(Id) : FFormKey(); !F.IsNull()) Out.AddUnique(F);
			}
		}
		C.Result = Forms(TEXT("Faction"), Out);
	});
	V.RegisterNative(Lh, TEXT("GetPerkCount"), [this, BaseForm](FNativeCall& C) { FRecordData R; C.Result = SV::MakeInt(ReadRecord(BaseForm(ArgForm(C, 0)), R) ? R.Count(Tag("PRKR")) : 0); });
	auto AcbsFlag = [this, BaseForm](const FFormKey& F, uint32 Flag) { FRecordData R; uint32 A = 0; return ReadRecord(BaseForm(F), R) && R.Read(Tag("ACBS"), 0, A) && (A & Flag); };
	V.RegisterNative(Lh, TEXT("HasAutoCalcStats"), [AcbsFlag, this](FNativeCall& C) { C.Result = SV::MakeBool(AcbsFlag(ArgForm(C, 0), 0x10)); });
	V.RegisterNative(Lh, TEXT("HasPCLevelMult"), [AcbsFlag, this](FNativeCall& C) { C.Result = SV::MakeBool(AcbsFlag(ArgForm(C, 0), 0x80)); });
	V.RegisterNative(Lh, TEXT("IsKeywordInNPCForm"), [this, BaseForm](FNativeCall& C)
	{
		FRecordData R;
		C.Result = SV::MakeBool(ReadRecord(BaseForm(ArgForm(C, 0)), R) && AllForms(R, Tag("KWDA")).Contains(ArgForm(C, 1)));
	});
	// Cells and locations: FULL names (or one a script gave), XCLW water height, exteriors, a location's children (PNAM).
	V.RegisterNative(Lh, TEXT("GetCellName"), [this, GivenText, RecordText](FNativeCall& C)
	{
		const FString* Given = GivenText(TEXT("CellName"), ArgForm(C, 0));
		C.Result = SV::MakeString(Given ? *Given : RecordText(ArgForm(C, 0), Tag("FULL")));
	});
	V.RegisterNative(Lh, TEXT("SetCellName"), [this, Str, SetText](FNativeCall& C) { SetText(TEXT("CellName"), ArgForm(C, 0), Str(C, 1)); });
	V.RegisterNative(Lh, TEXT("IsExterior"), [this, RecordByte](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Cell = ArgForm(C, 0);
		C.Result = SV::MakeBool(!Cell.IsNull() && !(RecordByte(Cell, Tag("DATA"), 0) & 1) && Data && !Data->GetDatabase().GetCellWorld(Cell).IsNull());
	});
	V.RegisterNative(Lh, TEXT("GetLocationName"), [this, RecordText](FNativeCall& C) { C.Result = SV::MakeString(RecordText(ArgForm(C, 0), Tag("FULL"))); });
	TSharedRef<TMap<FFormKey, TArray<FFormKey>>> ChildLocations = MakeShared<TMap<FFormKey, TArray<FFormKey>>>();
	V.RegisterNative(Lh, TEXT("GetChildLocations"), [this, Forms, ChildLocations](FNativeCall& C)
	{
		if (ChildLocations->IsEmpty())
		{
			if (const TSharedPtr<const FCEGameData> Data = GameData())
			{
				for (const FFormKey& L : Data->GetDatabase().GetFormsOfType(Tag("LCTN")))
				{
					FRecordData R;
					if (ReadRecord(L, R)) if (const FFormKey P = R.GetFormKey(Tag("PNAM")); !P.IsNull()) ChildLocations->FindOrAdd(P).Add(L);
				}
			}
			ChildLocations->Add(FFormKey()); // (built)
		}
		const TArray<FFormKey>* Kids = ChildLocations->Find(ArgForm(C, 0));
		C.Result = Forms(TEXT("Location"), Kids ? *Kids : TArray<FFormKey>());
	});
	V.RegisterNative(Lh, TEXT("GetAllMapMarkers"), [this, Forms](FNativeCall& C) { C.Result = Forms(TEXT("ObjectReference"), AllMapMarkers ? AllMapMarkers() : TArray<FFormKey>()); });
	V.RegisterNative(Lh, TEXT("GetMapMarkerName"), [this, RecordText](FNativeCall& C) { C.Result = SV::MakeString(RecordText(ArgForm(C, 0), Tag("FULL"))); });
	// A load door's other side (XTEL: the door it leads to).
	V.RegisterNative(Lh, TEXT("GetDoorDestination"), [this, GivenForm, RecordForm](FNativeCall& C)
	{
		const FFormKey* Given = GivenForm(TEXT("DoorDestination"), ArgForm(C, 0));
		C.Result = FormValue(Given ? *Given : RecordForm(ArgForm(C, 0), Tag("XTEL")), TEXT("ObjectReference"));
	});
	// Recipes making a form (COBJ CNAM), at a workbench keyword (BNAM) and in a menu category (FNAM), if given.
	TSharedRef<TMap<FFormKey, TArray<FFormKey>>> MadeBy = MakeShared<TMap<FFormKey, TArray<FFormKey>>>();
	V.RegisterNative(Lh, TEXT("GetParentCOBJs"), [this, Forms, MadeBy](FNativeCall& C)
	{
		if (MadeBy->IsEmpty())
		{
			if (const TSharedPtr<const FCEGameData> Data = GameData())
			{
				for (const FFormKey& Cobj : Data->GetDatabase().GetFormsOfType(Tag("COBJ")))
				{
					FRecordData R;
					if (ReadRecord(Cobj, R)) if (const FFormKey Made = R.GetFormKey(Tag("CNAM")); !Made.IsNull()) MadeBy->FindOrAdd(Made).Add(Cobj);
				}
			}
			MadeBy->Add(FFormKey()); // (built)
		}
		const FFormKey Bench = ArgForm(C, 1), Category = ArgForm(C, 2);
		TArray<FFormKey> Out;
		if (const TArray<FFormKey>* All = MadeBy->Find(ArgForm(C, 0)))
		{
			for (const FFormKey& Cobj : *All)
			{
				FRecordData R;
				if (!ReadRecord(Cobj, R)) continue;
				if (!Bench.IsNull() && R.GetFormKey(Tag("BNAM")) != Bench) continue;
				if (!Category.IsNull() && !AllForms(R, Tag("FNAM")).Contains(Category)) continue;
				Out.Add(Cobj);
			}
		}
		C.Result = Forms(TEXT("ConstructibleObject"), Out);
	});

	// Actors.
	auto Loaded = [this](bool bDead)
	{
		TArray<FFormKey> Out;
		FPlacement P;
		if (FindActorsNear && LocateReference(ActingPlayer(), P)) Out = FindActorsNear(P.Position, 1.0e7f, bDead);
		return Out;
	};
	auto Distance = [this](const FFormKey& A, const FFormKey& B)
	{
		FPlacement Pa, Pb;
		return LocateReference(A, Pa) && LocateReference(B, Pb) ? FVector3f::Dist(Pa.Position, Pb.Position) : TNumericLimits<float>::Max();
	};
	auto Closest = [this, Distance](const FFormKey& From, const TArray<FFormKey>& Among, TFunctionRef<bool(const FFormKey&)> Accept)
	{
		FFormKey Best;
		float BestD = TNumericLimits<float>::Max();
		for (const FFormKey& R : Among)
		{
			if (R == From || !Accept(R)) continue;
			const float D = Distance(From, R);
			if (D < BestD) { BestD = D; Best = R; }
		}
		return Best;
	};
	V.RegisterNative(Lh, TEXT("GetClosestActorFromRef"), [this, Bo, Loaded, Closest](FNativeCall& C)
	{
		const bool bNoPlayer = Bo(C, 1), bDead = Bo(C, 2);
		C.Result = FormValue(Closest(ArgForm(C, 0), Loaded(bDead), [&](const FFormKey& R) { return !(bNoPlayer && IsPlayerReference(R)); }), TEXT("Actor"));
	});
	V.RegisterNative(Lh, TEXT("GetClosestActorWithKeyword"), [this, Bo, Loaded, Closest](FNativeCall& C)
	{
		const FFormKey Kw = ArgForm(C, 1);
		const bool bNoPlayer = Bo(C, 2), bDead = Bo(C, 3);
		C.Result = FormValue(Closest(ArgForm(C, 0), Loaded(bDead), [&](const FFormKey& R) { return !(bNoPlayer && IsPlayerReference(R)) && ReferenceHasKeyword(R, Kw); }), TEXT("Actor"));
	});
	V.RegisterNative(Lh, TEXT("GetActorsByVerticalDistance"), [this, Int, Bo, Forms](FNativeCall& C)
	{
		FPlacement At;
		TArray<FFormKey> Out;
		if (FindActorsNear && LocateReference(ArgForm(C, 0), At))
		{
			for (const FFormKey& R : FindActorsNear(At.Position, float(Int(C, 3)), Bo(C, 4)))
			{
				FPlacement P;
				if (R == ArgForm(C, 0) || !LocateReference(R, P)) continue;
				const float Dz = P.Position.Z - At.Position.Z;
				if (Dz <= Int(C, 1) && -Dz <= Int(C, 2)) Out.Add(R);
			}
		}
		C.Result = Forms(TEXT("Actor"), Out);
	});
	V.RegisterNative(Lh, TEXT("GetHighActorsByRace"), [this, Bo, Loaded, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		for (const FFormKey& A : Loaded(Bo(C, 1))) if (ReadRecord(ReferenceBase(A), R) && R.GetFormKey(Tag("RNAM")) == ArgForm(C, 0)) Out.Add(A);
		C.Result = Forms(TEXT("Actor"), Out);
	});
	V.RegisterNative(Lh, TEXT("GetHighActorsInCombat"), [this, Loaded, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		for (const FFormKey& A : Loaded(false)) if (CombatStateOf && CombatStateOf(A, nullptr) != 0) Out.Add(A);
		C.Result = Forms(TEXT("Actor"), Out);
	});
	V.RegisterNative(Lh, TEXT("GetHighDeadActors"), [this, Bo, Loaded, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		const bool bNotEssential = Bo(C, 0);
		for (const FFormKey& A : Loaded(true))
		{
			if (!IsActorDead(A)) continue;
			FRecordData R;
			uint32 Acbs = 0;
			if (bNotEssential && ReadRecord(ReferenceBase(A), R) && R.Read(Tag("ACBS"), 0, Acbs) && (Acbs & 0x2)) continue;
			Out.Add(A);
		}
		C.Result = Forms(TEXT("Actor"), Out);
	});
	V.RegisterNative(Lh, TEXT("GetNumActorsInHigh"), [Loaded](FNativeCall& C) { C.Result = SV::MakeInt(Loaded(true).Num()); });
	V.RegisterNative(Lh, TEXT("GetFollowerCount"), [this](FNativeCall& C) { int32 N = 0; for (const FFormKey& T : State->Teammates) N += !IsActorDead(T); C.Result = SV::MakeInt(N); });
	V.RegisterNative(Lh, TEXT("IsFollowing"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State->Teammates.Contains(ArgForm(C, 0))); });
	V.RegisterNative(Lh, TEXT("IsFollowingActor"), [this](FNativeCall& C) { C.Result = SV::MakeBool(IsPlayerReference(ArgForm(C, 1)) && State->Teammates.Contains(ArgForm(C, 0))); });
	V.RegisterNative(Lh, TEXT("GetRunningPackage"), [this](FNativeCall& C) { C.Result = FormValue(ActorForm ? ActorForm(ArgForm(C, 0), TEXT("CurrentPackage")) : FFormKey(), TEXT("Package")); });
	V.RegisterNative(Lh, TEXT("GetActorFactionsFromList"), [this, InFaction, FormsIn, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		for (const FFormKey& F : FormsIn(C, 1)) if (!F.IsNull() && InFaction(ArgForm(C, 0), F)) Out.AddUnique(F);
		C.Result = Forms(TEXT("Faction"), Out);
	});
	V.RegisterNative(Lh, TEXT("HasFactionFromList"), [this, InFaction, FormsIn](FNativeCall& C)
	{
		bool bAny = false;
		for (const FFormKey& F : FormsIn(C, 1)) bAny |= !F.IsNull() && InFaction(ArgForm(C, 0), F);
		C.Result = SV::MakeBool(bAny);
	});
	V.RegisterNative(Lh, TEXT("IsInGodMode"), [](FNativeCall& C) { const IConsoleVariable* G = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.God")); C.Result = SV::MakeBool(G && G->GetBool()); });
	V.RegisterNative(Lh, TEXT("IsImmortal"), [](FNativeCall& C) { const IConsoleVariable* G = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.God")); C.Result = SV::MakeBool(G && G->GetBool()); });
	V.RegisterNative(Lh, TEXT("GetPlayerHeading"), [this](FNativeCall& C) { FVector3f A = FVector3f::ZeroVector; if (ActorVector) ActorVector(ActingPlayer(), TEXT("Angle"), A); C.Result = SV::MakeFloat(A.Z); });
	V.RegisterNative(Lh, TEXT("IsInKillMove"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	// Weapons held: the equipped weapon's ammo (DNAM 0), magazine (DNAM 52), keywords; ammo carried in magazines' worth.
	auto Held = [this](const FFormKey& Actor) { return ActorForm ? ActorForm(Actor, TEXT("EquippedWeapon")) : FFormKey(); };
	V.RegisterNative(Lh, TEXT("GetWeaponAmmoType"), [this, Held, RecordForm](FNativeCall& C) { C.Result = FormValue(RecordForm(Held(ArgForm(C, 0)), Tag("DNAM"), 0), TEXT("Ammo")); });
	auto Capacity = [this, Held](const FFormKey& Actor) { FRecordData R; uint16 N = 0; if (ReadRecord(Held(Actor), R)) R.Read(Tag("DNAM"), 52, N); return int32(N); };
	V.RegisterNative(Lh, TEXT("GetWeaponAmmoCapacity"), [Capacity, this](FNativeCall& C) { C.Result = SV::MakeInt(Capacity(ArgForm(C, 0))); });
	V.RegisterNative(Lh, TEXT("GetWeaponMagCount"), [this, Held, Capacity, Bo, RecordForm](FNativeCall& C)
	{
		const FFormKey Actor = ArgForm(C, 0), Ammo = RecordForm(Held(Actor), Tag("DNAM"), 0);
		const int32 Cap = Capacity(Actor), Carried = !Ammo.IsNull() && CountCharacterItem ? CountCharacterItem(Actor, Ammo) : 0;
		C.Result = SV::MakeInt(Cap <= 0 ? 0 : Bo(C, 1) ? Carried / Cap : (Carried + Cap - 1) / Cap);
	});
	V.RegisterNative(Lh, TEXT("IsKeywordOnWeapon"), [this, Held](FNativeCall& C)
	{
		FRecordData R;
		C.Result = SV::MakeBool(ReadRecord(Held(ArgForm(C, 0)), R) && AllForms(R, Tag("KWDA")).Contains(ArgForm(C, 1)));
	});
	V.RegisterNative(Lh, TEXT("GetWeightInContainer"), [this](FNativeCall& C)
	{
		FVector3f W = FVector3f::ZeroVector;
		if (ActorVector && ActorVector(ArgForm(C, 0), TEXT("CarriedWeight"), W)) { C.Result = SV::MakeFloat(W.X); return; }
		float Sum = 0.f;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Data) for (const TPair<FFormKey, int32>& Item : ReferenceContents(ArgForm(C, 0)))
		{
			FItemRecordInfo Info;
			if (CEWorld::ReadItem(*Data, Item.Key, Info)) Sum += Info.Weight * Item.Value;
		}
		C.Result = SV::MakeFloat(Sum);
	});
	V.RegisterNative(Lh, TEXT("AddItem32"), [this, Int](FNativeCall& C)
	{
		const FFormKey Ref = ArgForm(C, 0), Item = ArgForm(C, 1);
		const int32 N = Int(C, 2);
		if (Ref.IsNull() || Item.IsNull() || N <= 0) return;
		if (!ChangeCharacterInventory || !ChangeCharacterInventory(Ref, Item, N)) ChangeReferenceItem(Ref, Item, N);
	});
	// DrinkPotion(actor, potion): taken as if from the inventory (used up if carried, its effects on them).
	V.RegisterNative(Lh, TEXT("DrinkPotion"), [this](FNativeCall& C)
	{
		const FFormKey Actor = ArgForm(C, 0), Potion = ArgForm(C, 1);
		if (Actor.IsNull() || Potion.IsNull()) return;
		if (CountCharacterItem && CountCharacterItem(Actor, Potion) > 0 && EquipCharacterItem && EquipCharacterItem(Actor, Potion, true)) return;
		CastSpell(Potion, Actor, Actor);
	});
	// Magic on an actor: its active effects (by effect, or by the spell, potion or enchantment that gave them).
	auto EffectsOn = [this](const FFormKey& Actor, const FFormKey& From)
	{
		TArray<const FActiveEffect*> Out;
		for (const FActiveEffect& E : ActiveEffects) if (E.Target == Actor && (From.IsNull() || E.Effect == From || E.Spell == From)) Out.Add(&E);
		return Out;
	};
	V.RegisterNative(Lh, TEXT("GetActiveEffects"), [this, EffectsOn, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), FFormKey())) Out.AddUnique(E->Effect);
		C.Result = Forms(TEXT("MagicEffect"), Out);
	});
	V.RegisterNative(Lh, TEXT("HasActiveMagicEffect"), [this, EffectsOn](FNativeCall& C) { C.Result = SV::MakeBool(!ArgForm(C, 1).IsNull() && !EffectsOn(ArgForm(C, 0), ArgForm(C, 1)).IsEmpty()); });
	// (Several of the same: the strongest; the longest.)
	V.RegisterNative(Lh, TEXT("GetMagnitude"), [this, EffectsOn](FNativeCall& C) { float M = 0.f; for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), ArgForm(C, 1))) M = FMath::Max(M, E->Magnitude); C.Result = SV::MakeFloat(M); });
	V.RegisterNative(Lh, TEXT("GetDuration"), [this, EffectsOn](FNativeCall& C) { float D = 0.f; for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), ArgForm(C, 1))) D = FMath::Max(D, E->Duration); C.Result = SV::MakeFloat(D); });
	V.RegisterNative(Lh, TEXT("GetElapsedTime"), [this, EffectsOn](FNativeCall& C) { float T = 0.f; for (const FActiveEffect* E : EffectsOn(ArgForm(C, 0), ArgForm(C, 1))) T = FMath::Max(T, E->Elapsed); C.Result = SV::MakeFloat(T); });
	// References: those with any of the whitelist (when there is one) and none of the blacklist; the closest with a keyword.
	V.RegisterNative(Lh, TEXT("FilterRefArrayByKeywords"), [this, Arr, FormsIn](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("ObjectReference");
		const TArray<FFormKey> White = FormsIn(C, 1), Black = FormsIn(C, 2);
		if (const TSharedPtr<CEScript::FScriptArray> In = Arr(C, 0))
		{
			for (const SV& V : In->Items)
			{
				const FFormKey R = FormOf(V.Object);
				bool bIn = White.IsEmpty();
				for (const FFormKey& K : White) bIn |= ReferenceHasKeyword(R, K);
				for (const FFormKey& K : Black) bIn &= !ReferenceHasKeyword(R, K);
				if (bIn) A->Items.Add(V);
			}
		}
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Lh, TEXT("FindClosestReferenceWithKeyword"), [this, FormsIn, Closest](FNativeCall& C)
	{
		const FFormKey Kw = ArgForm(C, 2);
		C.Result = FormValue(Closest(ArgForm(C, 0), FormsIn(C, 1), [&](const FFormKey& R) { return Kw.IsNull() || ReferenceHasKeyword(R, Kw); }), TEXT("ObjectReference"));
	});
	// Menus redraw from what they hold each time here: nothing to update.
	V.RegisterNative(Lh, TEXT("UpdateBarterMenu"), Nothing);
	V.RegisterNative(Lh, TEXT("UpdateContainerMenu"), Nothing);

	// ================================================================ the vanilla and F4SE functions left (for other mod lists)
	// Faction ranks: ModFactionRank(faction, by) changes a member's rank (not joining).
	V.RegisterNative(Actor, TEXT("ModFactionRank"), [this, Self, Int](FNativeCall& C)
	{
		const int32 Rank = GetFactionRank(Self(C), ArgForm(C, 0));
		if (Rank < 0) return;
		State->FactionRanks.FindOrAdd(Self(C)).Add(ArgForm(C, 0), FMath::Clamp(Rank + Int(C, 1), 0, 127));
	});
	// Relationships (RELA DATA: parent, child, rank (u16), pad, flags, association type @12); ASTP DATA flag 1 = family.
	auto Relation = [this, BaseOf](const FFormKey& A, const FFormKey& B, TFunctionRef<bool(const FFormKey& Association)> Accept)
	{
		const FFormKey BaseA = BaseOf(A), BaseB = BaseOf(B);
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || BaseA.IsNull() || BaseB.IsNull()) return false;
		for (const FFormKey& Rela : Data->GetDatabase().GetFormsOfType(Tag("RELA")))
		{
			FRecordData R;
			uint32 Parent = 0, Child = 0, Assoc = 0;
			if (!ReadRecord(Rela, R) || !R.Read(Tag("DATA"), 0, Parent) || !R.Read(Tag("DATA"), 4, Child)) continue;
			const FFormKey P = R.ResolveFormId(Parent), Ch = R.ResolveFormId(Child);
			if (!((P == BaseA && Ch == BaseB) || (P == BaseB && Ch == BaseA))) continue;
			R.Read(Tag("DATA"), 12, Assoc);
			if (Accept(Assoc ? R.ResolveFormId(Assoc) : FFormKey())) return true;
		}
		return false;
	};
	V.RegisterNative(Actor, TEXT("HasAssociation"), [this, Self, Relation](FNativeCall& C)
	{
		const FFormKey Want = ArgForm(C, 0);
		C.Result = SV::MakeBool(Relation(Self(C), ArgForm(C, 1), [&](const FFormKey& A) -> bool { return !A.IsNull() && (Want.IsNull() || A == Want); }));
	});
	V.RegisterNative(Actor, TEXT("HasFamilyRelationship"), [this, Self, Relation, RecordByte](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Relation(Self(C), ArgForm(C, 0), [&](const FFormKey& A) -> bool { return !A.IsNull() && (RecordByte(A, Tag("DATA"), 0) & 1) != 0; }));
	});
	V.RegisterNative(Actor, TEXT("HasParentRelationship"), [this, Self, Relation, RecordString](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Relation(Self(C), ArgForm(C, 0), [&](const FFormKey& A) -> bool
		{
			return !A.IsNull() && RecordString(A, Tag("EDID")).Contains(TEXT("Parent"));
		}));
	});
	// Caps carried (the game's gold is its caps: Caps001).
	V.RegisterNative(Actor, TEXT("GetGoldAmount"), [this, Self](FNativeCall& C)
	{
		C.Result = SV::MakeInt(CountCharacterItem ? CountCharacterItem(Self(C), FFormKey(FName(TEXT("Fallout4.esm")), 0xF)) : 0);
	});
	V.RegisterNative(Actor, TEXT("GetForcedLandingMarker"), [this, Self, GivenForm](FNativeCall& C)
	{
		const FFormKey* M = GivenForm(TEXT("ForcedLandingMarker"), Self(C));
		C.Result = M ? FormValue(*M, TEXT("ObjectReference")) : SV();
	});
	// Skyrim's, left in the game's Actor script and doing nothing in it (shields, horses, arrows, souls, arrest,
	// bribes, flight, spells in hands, eye textures): the answers the game gives.
	for (const TCHAR* Quiet : { TEXT("ClearArrested"), TEXT("ClearExtraArrows"), TEXT("DogPlaceInMouth"), TEXT("EquipSpell"), TEXT("UnequipSpell"),
		TEXT("SendTrespassAlarm"), TEXT("SetAttackActorOnSight"), TEXT("SetBribed"), TEXT("SetEyeTexture"), TEXT("SetIntimidated"),
		TEXT("SetPlayerResistingArrest"), TEXT("SetVehicle"), TEXT("ClearForcedMovement"), TEXT("ForceMovementDirection"),
		TEXT("ForceMovementDirectionRamp"), TEXT("ForceMovementRotationSpeed"), TEXT("ForceMovementRotationSpeedRamp"), TEXT("ForceMovementSpeed"),
		TEXT("ForceMovementSpeedRamp"), TEXT("ForceTargetAngle"), TEXT("ForceTargetDirection"), TEXT("ForceTargetSpeed") })
	{
		V.RegisterNative(Actor, Quiet, Nothing);
	}
	for (const TCHAR* No : { TEXT("CanFlyHere"), TEXT("IsAllowedToFly"), TEXT("IsArrested"), TEXT("IsArrestingTarget"), TEXT("IsBeingRidden"),
		TEXT("IsBribed"), TEXT("IsPlayersLastRiddenHorse"), TEXT("TrapSoul"), TEXT("WillIntimidateSucceed"), TEXT("IsAlarmed"), TEXT("IsTrespassing"),
		TEXT("IsGuard"), TEXT("IsSeatOccupied") })
	{
		V.RegisterNative(Actor, No, [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	}
	// (Every actor walks the ground here: strafes, doesn't fly.)
	V.RegisterNative(Actor, TEXT("CanStrafe"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Actor, TEXT("CanMoveVertical"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Actor, TEXT("GetBribeAmount"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Actor, TEXT("WouldRefuseCommand"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Actor, TEXT("GetEquippedShield"), [](FNativeCall& C) { C.Result = SV(); });
	V.RegisterNative(TEXT("ActorBase"), TEXT("GetGiftFilter"), [](FNativeCall& C) { C.Result = SV(); });
	V.RegisterNative(TEXT("Game"), TEXT("GetPlayersLastRiddenHorse"), [](FNativeCall& C) { C.Result = SV(); });
	V.RegisterNative(TEXT("Game"), TEXT("AdvanceSkill"), Nothing);
	V.RegisterNative(TEXT("Game"), TEXT("IncrementSkill"), Nothing);
	// The owner's doors in the cell they're in: unlocked.
	V.RegisterNative(Actor, TEXT("UnLockOwnedDoorsInCell"), [this, Self, OwnerOf, BaseOf, InFaction](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Me = Self(C), MyBase = BaseOf(Me), Cell = CurrentCellOf(Me);
		if (!Data || Cell.IsNull()) return;
		for (const FFormKey& R : Data->GetDatabase().GetCellReferences(Cell))
		{
			if (FormType(ReferenceBase(R)) != Tag("DOOR")) continue;
			const FFormKey Owner = OwnerOf(R);
			if (!Owner.IsNull() && (Owner == MyBase || Owner == Me || (FormType(Owner) == Tag("FACT") && InFaction(Me, Owner)))) SetLocked(R, false);
		}
	});
	// The grabbed reference: nothing is held up in the hands here.
	V.RegisterNative(TEXT("Game"), TEXT("GetPlayerGrabbedRef"), [](FNativeCall& C) { C.Result = SV(); });
	V.RegisterNative(TEXT("Game"), TEXT("QuitToMainMenu"), [](FNativeCall&) { UE_LOG(LogCEWorld, Warning, TEXT("Scripts: Game.QuitToMainMenu asked for (no return to the menu mid-game here; ignored)")); });
	V.RegisterNative(TEXT("Debug"), TEXT("QuitGame"), [](FNativeCall&)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Scripts: Debug.QuitGame"));
		FPlatformMisc::RequestExit(false, TEXT("Debug.QuitGame"));
	});

	// Factions: crime the player can pay (caps), expulsion, infamy (the crime gold they have: none builds up apart
	// here), stolen goods (none tracked), jail (none in this game).
	const FName Fact(TEXT("Faction"));
	auto Crime = [this](const FFormKey& F, int32 Kind) { return GetPlayerCrimeGold ? GetPlayerCrimeGold(F, Kind) : 0; };
	V.RegisterNative(Fact, TEXT("CanPayCrimeGold"), [this, Self, Crime](FNativeCall& C)
	{
		const int32 Caps = CountCharacterItem ? CountCharacterItem(ActingPlayer(), FFormKey(FName(TEXT("Fallout4.esm")), 0xF)) : 0;
		C.Result = SV::MakeBool(Caps >= Crime(Self(C), 0));
	});
	V.RegisterNative(Fact, TEXT("GetInfamy"), [Self, Crime](FNativeCall& C) { C.Result = SV::MakeInt(Crime(Self(C), 0)); });
	V.RegisterNative(Fact, TEXT("GetInfamyNonViolent"), [Self, Crime](FNativeCall& C) { C.Result = SV::MakeInt(Crime(Self(C), 1)); });
	V.RegisterNative(Fact, TEXT("GetInfamyViolent"), [Self, Crime](FNativeCall& C) { C.Result = SV::MakeInt(Crime(Self(C), 2)); });
	V.RegisterNative(Fact, TEXT("GetStolenItemValueCrime"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Fact, TEXT("GetStolenItemValueNoCrime"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Fact, TEXT("IsPlayerExpelled"), [this, Self, Flag](FNativeCall& C) { C.Result = SV::MakeBool(Flag(TEXT("Expelled")).Contains(Self(C))); });
	V.RegisterNative(Fact, TEXT("SetPlayerExpelled"), [this, Self, Flag](FNativeCall& C)
	{
		if (!C.Args.IsValidIndex(0) || C.Args[0].AsBool()) Flag(TEXT("Expelled")).Add(Self(C)); else Flag(TEXT("Expelled")).Remove(Self(C));
	});
	V.RegisterNative(Fact, TEXT("SendPlayerToJail"), [this, Self](FNativeCall& C) { UE_LOG(LogCEWorld, Log, TEXT("Scripts: SendPlayerToJail by %s (no jails in this game; ignored)"), *Self(C).ToString()); });

	// Magic: hostile if any of its effects is (MGEF DATA flags 0x1); Scroll.Cast as a spell.
	auto Hostile = [this](const FFormKey& Magic)
	{
		FRecordData R;
		if (!ReadRecord(Magic, R)) return false;
		for (const FFormKey& Effect : AllForms(R, Tag("EFID")))
		{
			FRecordData M;
			uint32 F = 0;
			if (ReadRecord(Effect, M) && M.Read(Tag("DATA"), 0, F) && (F & 0x1)) return true;
		}
		return false;
	};
	for (const TCHAR* Type : { TEXT("Enchantment"), TEXT("Potion"), TEXT("Ingredient") })
	{
		V.RegisterNative(Type, TEXT("IsHostile"), [Self, Hostile](FNativeCall& C) { C.Result = SV::MakeBool(Hostile(Self(C))); });
	}
	V.RegisterNative(TEXT("Ingredient"), TEXT("LearnEffect"), Nothing);
	V.RegisterNative(TEXT("Ingredient"), TEXT("LearnAllEffects"), Nothing);
	V.RegisterNative(TEXT("Ingredient"), TEXT("LearnNextEffect"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(TEXT("Scroll"), TEXT("Cast"), [this, Self](FNativeCall& C)
	{
		const FFormKey Source = ArgForm(C, 0), Target = ArgForm(C, 1);
		CastSpell(Self(C), Source, Target.IsNull() ? Source : Target);
	});
	V.RegisterNative(TEXT("MagicEffect"), TEXT("GetAssociatedSkill"), [](FNativeCall& C) { C.Result = SV::MakeString(FString()); });
	V.RegisterNative(TEXT("LeveledSpell"), TEXT("AddForm"), Nothing);
	V.RegisterNative(TEXT("LeveledSpell"), TEXT("Revert"), Nothing);
	V.RegisterNative(TEXT("ShaderParticleGeometry"), TEXT("Apply"), Nothing);
	V.RegisterNative(TEXT("ShaderParticleGeometry"), TEXT("Remove"), Nothing);

	// Dialogue: said already (the scenes' record of lines spoken).
	V.RegisterNative(TEXT("TopicInfo"), TEXT("HasBeenSaid"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->InfosSaid.Contains(Self(C))); });
	// Packages: PKCU (data input count, template, version).
	V.RegisterNative(TEXT("Package"), TEXT("GetTemplate"), [this, Self, RecordForm](FNativeCall& C)
	{
		const FFormKey T = RecordForm(Self(C), Tag("PKCU"), 4);
		C.Result = T.IsNull() ? SV() : FormValue(T, TEXT("Package"));
	});
	// Weather: one of a kind (0 pleasant, 1 cloudy, 2 rainy, 3 snow; WTHR DATA flags @11) from the current climate, else
	// any; the sky: full outdoors, interior indoors.
	V.RegisterNative(TEXT("Weather"), TEXT("FindWeather"), [this, Int](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const int32 Kind = Int(C, 0);
		if (!Data || Kind < 0 || Kind > 3) { C.Result = SV(); return; }
		const uint8 Want = uint8(1u << Kind);
		auto IsKind = [&](const FFormKey& W) { FRecordData R; uint8 F = 0; return ReadRecord(W, R) && R.Read(Tag("DATA"), 11, F) && (F & Want); };
		TArray<FFormKey> Climate, Any;
		const FFormKey Cell = CurrentCellOf(ActingPlayer());
		const FFormKey World = Cell.IsNull() ? FFormKey() : Data->GetDatabase().GetCellWorld(Cell);
		FRecordData Wrld, Clmt;
		if (!World.IsNull() && ReadRecord(World, Wrld) && ReadRecord(Wrld.GetFormKey(Tag("CNAM")), Clmt))
		{
			// (CLMT WLST: weather, chance, global; 12 bytes each.)
			const TConstArrayView<uint8> L = Clmt.Get(Tag("WLST"));
			for (int32 o = 0; o + 4 <= L.Num(); o += 12)
			{
				uint32 Id = 0;
				FMemory::Memcpy(&Id, L.GetData() + o, 4);
				if (const FFormKey W = Id ? Clmt.ResolveFormId(Id) : FFormKey(); !W.IsNull() && IsKind(W)) Climate.AddUnique(W);
			}
		}
		if (Climate.IsEmpty()) for (const FFormKey& W : Data->GetDatabase().GetFormsOfType(Tag("WTHR"))) if (IsKind(W)) Any.Add(W);
		const TArray<FFormKey>& From = Climate.Num() ? Climate : Any;
		C.Result = From.Num() ? FormValue(From[FMath::RandHelper(From.Num())], TEXT("Weather")) : SV();
	});
	V.RegisterNative(TEXT("Weather"), TEXT("GetSkyMode"), [this](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Cell = CurrentCellOf(ActingPlayer());
		C.Result = SV::MakeInt(Data && !Cell.IsNull() && !Data->GetDatabase().GetCellWorld(Cell).IsNull() ? 3 : 1);
	});

	// Encounter zones: the loaded actors in them (with / without a linked reference of a keyword).
	auto ZoneActors = [this, ZoneOf, Loaded](const FFormKey& Zone, const FFormKey& Need, const FFormKey& Without)
	{
		TArray<FFormKey> Out;
		for (const FFormKey& A : Loaded(true))
		{
			if (ZoneOf(A) != Zone) continue;
			if (!Need.IsNull() && LinkedReference(A, Need).IsNull()) continue;
			if (!Without.IsNull() && !LinkedReference(A, Without).IsNull()) continue;
			Out.Add(A);
		}
		return Out;
	};
	V.RegisterNative(TEXT("EncounterZone"), TEXT("GetActors"), [this, Self, ZoneActors, Forms](FNativeCall& C) { C.Result = Forms(TEXT("Actor"), ZoneActors(Self(C), ArgForm(C, 0), ArgForm(C, 1))); });
	V.RegisterNative(TEXT("EncounterZone"), TEXT("CountActors"), [this, Self, ZoneActors](FNativeCall& C) { C.Result = SV::MakeInt(ZoneActors(Self(C), ArgForm(C, 0), ArgForm(C, 1)).Num()); });

	// References.
	V.RegisterNative(TEXT("Activator"), TEXT("IsRadio"), [this, Self](FNativeCall& C) { FRecordData R; C.Result = SV::MakeBool(ReadRecord(Self(C), R) && R.Has(Tag("RADR"))); });
	V.RegisterNative(Ref, TEXT("GetRadioVolume"), [this, Self, BaseOf](FNativeCall& C)
	{
		FRecordData R;
		float Vol = 0.f;
		if (ReadRecord(BaseOf(Self(C)), R)) R.Read(Tag("RADR"), 8, Vol);
		C.Result = SV::MakeFloat(Vol);
	});
	// A load door's other side's cell (XTEL: the door there).
	V.RegisterNative(Ref, TEXT("GetTeleportCell"), [this, Self, RecordForm](FNativeCall& C)
	{
		const FFormKey Other = RecordForm(Self(C), Tag("XTEL"));
		const FFormKey Cell = Other.IsNull() ? FFormKey() : CurrentCellOf(Other);
		C.Result = Cell.IsNull() ? SV() : FormValue(Cell, TEXT("Cell"));
	});
	// Activate parents (XAPR on the child: parent, delay).
	V.RegisterNative(Ref, TEXT("IsActivateChild"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		bool bChild = false;
		if (ReadRecord(ArgForm(C, 0), R))
		{
			for (int32 i = 0; i < R.Count(Tag("XAPR")) && !bChild; ++i)
			{
				const TConstArrayView<uint8> B = R.Get(Tag("XAPR"), i);
				uint32 Id = 0;
				if (B.Num() >= 4) FMemory::Memcpy(&Id, B.GetData(), 4);
				bChild = Id && R.ResolveFormId(Id) == Self(C);
			}
		}
		C.Result = SV::MakeBool(bChild);
	});
	V.RegisterNative(Ref, TEXT("GetTransitionCell"), [](FNativeCall& C) { C.Result = SV(); });
	V.RegisterNative(Ref, TEXT("IsRefInTransitionCell"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	// Scrap(workshop): as the player would in workshop mode.
	V.RegisterNative(Ref, TEXT("Scrap"), [this, Self](FNativeCall& C)
	{
		UCEWorkshopSubsystem* W = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
		C.Result = SV::MakeBool(W && W->HostScrapOrStore(Self(C), ArgForm(C, 0), false));
	});
	// KnockAreaEffect(magnitude, radius): the actors around pushed away from it.
	V.RegisterNative(Ref, TEXT("KnockAreaEffect"), [this, Self](FNativeCall& C)
	{
		FPlacement At;
		const float Magnitude = C.Args.IsValidIndex(0) ? C.Args[0].AsFloat() : 1.f, Radius = C.Args.IsValidIndex(1) ? C.Args[1].AsFloat() : 0.f;
		if (!FindActorsNear || !ActorCommand || Radius <= 0.f || !LocateReference(Self(C), At)) return;
		for (const FFormKey& A : FindActorsNear(At.Position, Radius, false))
		{
			if (A != Self(C)) ActorCommand(A, FName(*FString::Printf(TEXT("PushAway %s %.1f"), *Self(C).ToString(), Magnitude)), Self(C));
		}
	});
	// Synced animations (SS: the pair at once): each plays its own (a character's graph, else the object's).
	auto Anim = [this](const FFormKey& Ref, const FString& Name) { return !Ref.IsNull() && ((PlayGraphEvent && PlayGraphEvent(Ref, Name)) || SendObjectGraphEvent(Ref, Name)); };
	V.RegisterNative(Ref, TEXT("PlaySyncedAnimationSS"), [this, Self, Str, Anim](FNativeCall& C)
	{
		const bool A = Anim(Self(C), Str(C, 0)), B = Anim(ArgForm(C, 1), Str(C, 2));
		C.Result = SV::MakeBool(A || B);
	});
	V.RegisterNative(Ref, TEXT("PlaySyncedAnimationAndWaitSS"), [this, Self, Str, Anim](FNativeCall& C)
	{
		const bool A = Anim(Self(C), Str(C, 0)), B = Anim(ArgForm(C, 2), Str(C, 3));
		C.Result = SV::MakeBool(A || B);
	});
	for (const TCHAR* Quiet : { TEXT("ForceRemoveRagdollFromWorld"), TEXT("PlayTerrainEffect"), TEXT("PreloadExteriorCell"), TEXT("ReverseConveyorBelt"),
		TEXT("SetAttractionActive"), TEXT("SetConveyorBeltVelocity"), TEXT("TetherToHorse") })
	{
		V.RegisterNative(Ref, Quiet, Nothing);
	}
	V.RegisterNative(Ref, TEXT("IsConveyorBeltOn"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Ref, TEXT("IsFanMotorOn"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });

	// Cells: public (kept); fog changes aren't drawn (the weather's fog is).
	V.RegisterNative(TEXT("Cell"), TEXT("SetPublic"), [this, Self, Flag](FNativeCall& C)
	{
		if (!C.Args.IsValidIndex(0) || C.Args[0].AsBool()) Flag(TEXT("PublicCell")).Add(Self(C)); else Flag(TEXT("PublicCell")).Remove(Self(C));
	});
	for (const TCHAR* Fog : { TEXT("SetFogColor"), TEXT("SetFogPlanes"), TEXT("SetFogPower") }) V.RegisterNative(TEXT("Cell"), Fog, Nothing);
	// F4SE forms.
	V.RegisterNative(TEXT("DefaultObject"), TEXT("GetDefaultObject"), [this, Str](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey D = Data ? Data->GetDatabase().FindByEditorId(Tag("DFOB"), Str(C, 0)) : FFormKey();
		C.Result = D.IsNull() ? SV() : FormValue(D, TEXT("DefaultObject"));
	});
	V.RegisterNative(TEXT("EquipSlot"), TEXT("GetParents"), [this, Self, Forms](FNativeCall& C)
	{
		FRecordData R;
		C.Result = Forms(TEXT("EquipSlot"), ReadRecord(Self(C), R) ? AllForms(R, Tag("PNAM")) : TArray<FFormKey>());
	});
	V.RegisterNative(TEXT("FavoritesManager"), TEXT("IsTaggedForm"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State->TaggedForms.Contains(ArgForm(C, 0))); });
	V.RegisterNative(TEXT("WaterType"), TEXT("SetConsumeSpell"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("WaterConsume"), Self(C), ArgForm(C, 0)); });
	V.RegisterNative(TEXT("WaterType"), TEXT("SetContactSpell"), [this, Self, SetForm](FNativeCall& C) { SetForm(TEXT("WaterContact"), Self(C), ArgForm(C, 0)); });
	// MatSwap.GetRemapData: MSWP's substitutions (BNAM original path, SNAM replacement, CNAM colour index; in that order).
	V.RegisterNative(TEXT("MatSwap"), TEXT("GetRemapData"), [this, Self](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("MatSwap#RemapData");
		FRecordData R;
		if (ReadRecord(Self(C), R))
		{
			auto Text = [&R](uint32 Field, int32 i) { const TConstArrayView<uint8> B = R.Get(Field, i); return B.Num() ? FString(UTF8_TO_TCHAR(reinterpret_cast<const char*>(B.GetData()))) : FString(); };
			for (int32 i = 0; i < R.Count(Tag("BNAM")) && A->Items.Num() < 128; ++i)
			{
				SV Entry = VM->NewStruct(TEXT("MatSwap#RemapData"));
				if (SV* M = FScriptVM::StructMember(Entry, TEXT("source"))) *M = SV::MakeString(Text(Tag("BNAM"), i));
				if (SV* M = FScriptVM::StructMember(Entry, TEXT("target"))) *M = SV::MakeString(Text(Tag("SNAM"), i));
				float Index = 0.f;
				R.Read(Tag("CNAM"), 0, Index, i);
				if (SV* M = FScriptVM::StructMember(Entry, TEXT("colorIndex"))) *M = SV::MakeFloat(Index);
				A->Items.Add(MoveTemp(Entry));
			}
		}
		C.Result = SV::MakeArray(A);
	});
	// F4SE furniture events: OnFurnitureEvent(actor, furniture, getting up) to those registered (filter: an actor, a
	// furniture reference or base, a form list or an array of them; none = all).
	V.RegisterNative(TEXT("ScriptObject"), TEXT("RegisterForFurnitureEvent"), [this](FNativeCall& C)
	{
		if (!C.Self) return;
		FFurnitureWatch W{ C.Self, {} };
		if (C.Args.IsValidIndex(0))
		{
			const SV& F = C.Args[0];
			if (F.Type == SV::EType::Array && F.Array) { for (const SV& X : F.Array->Items) if (X.Object) W.Filter.Add(FormOf(X.Object)); }
			else if (F.Object) W.Filter.Add(FormOf(F.Object));
		}
		FurnitureWatches.Add(MoveTemp(W));
	});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("UnregisterForFurnitureEvent"), [this](FNativeCall& C) { FurnitureWatches.RemoveAll([&](const FFurnitureWatch& W) { return W.Listener.Pin() == C.Self; }); });
	V.RegisterNative(TEXT("ScriptObject"), TEXT("UnregisterForAllTrackedStatsEvents"), [this](FNativeCall& C) { StatWatches.RemoveAll([&](const FStatWatch& W) { return W.Listener.Pin() == C.Self; }); });

	// ================================================================ LevelUpMenuEx (PRKF.dll) and Pipboy Tabs (PipboyTabs.dll)
	if (const TSharedPtr<const FCEGameData> Data = GameData(); Data && Data->HasF4sePlugin(TEXT("PRKF.dll")))
	{
		// Tag skills (a skill actor value marked for its bonus): kept, asked. Its traits menu is its own SWF's: not shown.
		const FName Prkf(TEXT("PRKF:PRKF"));
		V.RegisterNative(Prkf, TEXT("AddTagSkillAV"), [this, Flag](FNativeCall& C) { if (!ArgForm(C, 0).IsNull()) Flag(TEXT("PRKF TagSkill")).Add(ArgForm(C, 0)); });
		V.RegisterNative(Prkf, TEXT("RemoveTagSkillAV"), [this, Flag](FNativeCall& C) { Flag(TEXT("PRKF TagSkill")).Remove(ArgForm(C, 0)); });
		V.RegisterNative(Prkf, TEXT("IsTagSkillAV"), [this, Flag](FNativeCall& C) { C.Result = SV::MakeBool(Flag(TEXT("PRKF TagSkill")).Contains(ArgForm(C, 0))); });
		V.RegisterNative(Prkf, TEXT("OpenTraitsMenuFL"), [this](FNativeCall& C) { UE_LOG(LogCEWorld, Log, TEXT("PRKF: traits menu (%s) asked for; not shown here"), *ArgForm(C, 0).ToString()); });
		V.RegisterNative(Prkf, TEXT("OpenTagSkillsMenu"), [](FNativeCall&) { UE_LOG(LogCEWorld, Log, TEXT("PRKF: tag skills menu asked for; not shown here")); });
		// Its menu (its MCM hotkey, levelupmenuex_open): the perk chart, which is its LevelUpMenu.swf.
		V.RegisterNative(Prkf, TEXT("OpenMenu"), [this](FNativeCall&) { if (!OpenMenu || !OpenMenu(TEXT("LevelUpMenu"))) UE_LOG(LogCEWorld, Log, TEXT("PRKF: menu asked for, none to open")); });
		// (The chart shows the replicated points and ranks each frame: nothing to refresh.)
		V.RegisterNative(Prkf, TEXT("UpdateMenu"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
		// Perk points: the acting player's. AddPP gives some and answers what's left.
		V.RegisterNative(Prkf, TEXT("GetPP"), [this](FNativeCall& C) { C.Result = SV::MakeInt(GetPlayerPerkPoints ? GetPlayerPerkPoints() : 0); });
		V.RegisterNative(Prkf, TEXT("AddPP"), [this, Int](FNativeCall& C)
		{
			if (AddPlayerPerkPoints && Int(C, 0) != 0) AddPlayerPerkPoints(Int(C, 0));
			C.Result = SV::MakeInt(GetPlayerPerkPoints ? GetPlayerPerkPoints() : 0);
		});
		// Skill points (its skills pages, which no list here fills): kept per player, saved with the stats.
		auto SkillPoints = [this]() -> int32& { return State->Stats.FindOrAdd(FString::Printf(TEXT("prkf skill points %s"), *ActingPlayer().ToString()).ToLower()); };
		V.RegisterNative(Prkf, TEXT("GetSP"), [SkillPoints](FNativeCall& C) { C.Result = SV::MakeInt(SkillPoints()); });
		V.RegisterNative(Prkf, TEXT("AddSP"), [SkillPoints, Int](FNativeCall& C)
		{
			int32& Points = SkillPoints();
			Points = FMath::Max(0, Points + Int(C, 0));
			C.Result = SV::MakeInt(Points);
		});
	}
	if (const TSharedPtr<const FCEGameData> Data = GameData(); Data && Data->HasF4sePlugin(TEXT("PipboyTabs.dll")))
	{
		// Notes (messages) marked read in its notes tabs.
		const FName Pbt(TEXT("PBT:PBT"));
		V.RegisterNative(Pbt, TEXT("AddReadedNoteMESG"), [this, Flag](FNativeCall& C) { if (!ArgForm(C, 0).IsNull()) Flag(TEXT("PBT ReadNote")).Add(ArgForm(C, 0)); });
		V.RegisterNative(Pbt, TEXT("RemoveReadedNoteMESG"), [this, Flag](FNativeCall& C) { Flag(TEXT("PBT ReadNote")).Remove(ArgForm(C, 0)); });
		V.RegisterNative(Pbt, TEXT("IsReadedNoteMESG"), [this, Flag](FNativeCall& C) { C.Result = SV::MakeBool(Flag(TEXT("PBT ReadNote")).Contains(ArgForm(C, 0))); });
	}
	// A script declaring its own event handler native (MUTATION's TQuest.OnGameLoad): the game has nothing to run either.
	V.RegisterNative(TEXT("MUTA:Types:TQuest"), TEXT("OnGameLoad"), Nothing);
}
