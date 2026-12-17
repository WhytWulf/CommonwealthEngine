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
		C.Result = SV::MakeBool(PerkEligible ? PerkEligible(Who.IsNull() ? PlayerReference() : Who, Self(C)) : false);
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
		TEXT("ShowFirstPersonGeometry"), TEXT("SetPlayerRadioFrequency"), TEXT("SetSittingRotation"), TEXT("SetPlayerReportCrime"), TEXT("RequestModel"),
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
		if (Reference == PlayerReference()) return FFormKey(FName(TEXT("Fallout4.esm")), 0x7);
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
		int32 Level = GetPlayerLevel ? GetPlayerLevel() : 1;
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
	// SplineTranslateToRefNode(target, node, tangent, speed, rotation speed): there at once, as SplineTranslateTo (the
	// node's offset isn't known here: the reference's own place).
	V.RegisterNative(Ref, TEXT("SplineTranslateToRefNode"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		FPlacement P;
		if (!LocateReference(ArgForm(C, 0), P)) return;
		if (!MoveCharacter || !MoveCharacter(Me, P))
		{
			State->Moved.Add(Me, P);
			MoveTriggerIfAny(Me, P);
		}
		SendRefEvent(Me, TEXT("OnTranslationComplete"));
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
}
