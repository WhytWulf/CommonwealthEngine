// SPDX-License-Identifier: MIT
// What mods' own F4SE plugins (DLLs) do for their custom Flash menus, done by the engine: each mod's Papyrus side
// declares the plugin's functions as natives (AIM_AddItemMenu_F4SE...), its menu calls them through
// f4se.CallGlobalFunctionNoWait, and the plugin answers by calling functions in the menu. Worked out from the menus'
// own scripts (what they call, what they expect called on them) and the mods' compiled Papyrus; nothing of the
// plugins themselves is used.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;

}

/** What the menus' plugins keep between calls. */
struct FCEModMenuState
{
	// ---- Fast AddItem Menu
	struct FAimItem
	{
		FFormKey Form;
		FString Name;
		/** The menu's item types: 1 guns, 2 melee, 3 grenades and mines, 4 ammo, 5 apparel, 6 aid, 7 misc and junk,
		 *  8 weapon mods, 9 apparel mods, 10 other mods, 11 books and magazines, 12 holotapes, 13 keys. */
		int32 Type = 0;
	};
	struct FAimPlugin
	{
		FName Name;
		bool bBaseGame = false;
		bool bChecked = false;
		TArray<FAimItem> Items;
	};
	bool bAimBuilt = false;
	TArray<FAimPlugin> AimPlugins;
	int32 AimSelected = INDEX_NONE;
};

namespace
{
	const TCHAR* AimMenu = TEXT("AIM_addItemMenu");

	/** Every item players can get, by the plugin that made it, in load order (plugins with none left out). */
	void BuildAimItems(const FCEGameData& Data, FCEModMenuState& S)
	{
		S.bAimBuilt = true;
		const double Start = FPlatformTime::Seconds();
		const FFormDatabase& Db = Data.GetDatabase();
		const uint32 Types[] = { Tag("WEAP"), Tag("AMMO"), Tag("ARMO"), Tag("ALCH"), Tag("MISC"), Tag("BOOK"), Tag("KEYM"), Tag("NOTE") };
		TMap<FName, TArray<FFormKey>> ByPlugin;
		TArray<FFormKey> Mods;
		Db.ForEachForm([&](const FFormKey& Key, const FFormDatabase::FLocation& Where)
		{
			if (Where.bDeleted) return;
			if (Where.Type == Tag("OMOD")) { Mods.Add(Key); return; }
			for (uint32 T : Types) if (Where.Type == T) { ByPlugin.FindOrAdd(Key.Plugin).Add(Key); return; }
		});
		// Loose mods (an object mod's LNAM): what they fit, from the mod's form type.
		TMap<FFormKey, int32> LooseMods;
		for (const FFormKey& Mod : Mods)
		{
			FRecordData R;
			FString Error;
			if (!Db.Read(Mod, R, Error)) continue;
			const TConstArrayView<uint8> Loose = R.Get(Tag("LNAM"));
			if (Loose.Num() < 4) continue;
			uint32 Id = 0;
			FMemory::Memcpy(&Id, Loose.GetData(), 4);
			const FFormKey Item = R.ResolveFormId(Id);
			if (Item.IsNull()) continue;
			const TConstArrayView<uint8> D = R.Get(Tag("DATA"));
			uint32 Target = 0;
			if (D.Num() >= 14) FMemory::Memcpy(&Target, D.GetData() + 10, 4);
			LooseMods.Add(Item, Target == Tag("WEAP") ? 8 : Target == Tag("ARMO") ? 9 : 10);
		}
		const TArray<FString>& Base = FLoadOrder::BaseGamePlugins();
		int32 NumItems = 0;
		for (const FLoadOrder::FEntry& Entry : Data.GetLoadOrder().GetEntries())
		{
			const TArray<FFormKey>* Forms = ByPlugin.Find(Entry.Name);
			if (!Forms) continue;
			FCEModMenuState::FAimPlugin P;
			P.Name = Entry.Name;
			const FString File = Entry.Name.ToString();
			P.bBaseGame = Base.ContainsByPredicate([&File](const FString& B) { return B.Equals(File, ESearchCase::IgnoreCase); })
				|| File.StartsWith(TEXT("cc"), ESearchCase::IgnoreCase);
			for (const FFormKey& Form : *Forms)
			{
				FRecordData R;
				FString Error;
				FItemRecordInfo Info;
				if (!Db.Read(Form, R, Error) || !CEData::DecodeItem(R, Info) || Info.bNonPlayable) continue;
				FCEModMenuState::FAimItem Item;
				Item.Form = Form;
				Item.Name = Data.GetText(R, Tag("FULL")).TrimStartAndEnd();
				if (Item.Name.IsEmpty()) continue;
				switch (Info.Kind)
				{
				case EItemKind::Weapon:
					Item.Type = Info.Animation == EWeaponAnimation::Grenade || Info.Animation == EWeaponAnimation::Mine ? 3
						: Info.Animation == EWeaponAnimation::Gun || Info.Animation == EWeaponAnimation::Bow || Info.Animation == EWeaponAnimation::Staff ? 1 : 2;
					break;
				case EItemKind::Ammo: Item.Type = 4; break;
				case EItemKind::Apparel: Item.Type = 5; break;
				case EItemKind::Aid: Item.Type = 6; break;
				case EItemKind::Book: Item.Type = 11; break;
				case EItemKind::Note: Item.Type = 12; break;
				case EItemKind::Key: Item.Type = 13; break;
				default:
				{
					const int32* Mod = LooseMods.Find(Form);
					Item.Type = Mod ? *Mod : 7;
				}
				}
				P.Items.Add(MoveTemp(Item));
			}
			if (P.Items.IsEmpty()) continue;
			P.Items.Sort([](const FCEModMenuState::FAimItem& A, const FCEModMenuState::FAimItem& B) { return A.Name < B.Name; });
			NumItems += P.Items.Num();
			S.AimPlugins.Add(MoveTemp(P));
		}
		UE_LOG(LogCEWorld, Log, TEXT("Fast AddItem Menu: %d items from %d plugins (%.2f s)"), NumItems, S.AimPlugins.Num(), FPlatformTime::Seconds() - Start);
	}
}

FCEModMenuState& UCEScriptSubsystem::ModMenuState()
{
	if (!ModMenus) ModMenus = MakeShared<FCEModMenuState>();
	return *ModMenus;
}

void UCEScriptSubsystem::RegisterModMenuNatives()
{
	FScriptVM& V = *VM;
	auto Invoke = [this](const TCHAR* Menu, const TCHAR* Path, TArray<SV> Args)
	{
		if (InvokeMenu) InvokeMenu(Menu, Path, Args);
	};
	auto Listening = [this](const TCHAR* Event)
	{
		const FString Lower = FString(Event).ToLower();
		return State && State->ExternalListeners.ContainsByPredicate([&Lower](const FCEScriptState::FExternalListener& L) { return L.Event == Lower && L.Listener.IsValid(); });
	};

	// ---------------------------------------------------------------- Fast AddItem Menu (AddItemMenuF4.dll)
	const FName Aim(TEXT("AIM_AddItemMenu_F4SE"));
	auto AimData = [this]() -> FCEModMenuState*
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return nullptr;
		FCEModMenuState& S = ModMenuState();
		if (!S.bAimBuilt) BuildAimItems(*Data, S);
		return &S;
	};
	// The items of some plugins into the menu's lists: name, runtime form id, type, for each.
	auto AimShow = [this, Invoke](FCEModMenuState& S, TFunctionRef<bool(int32 Plugin)> Which, const FString& Search)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return;
		TArray<SV> Flat;
		for (int32 i = 0; i < S.AimPlugins.Num(); ++i)
		{
			if (!Which(i)) continue;
			for (const FCEModMenuState::FAimItem& Item : S.AimPlugins[i].Items)
			{
				if (!Search.IsEmpty() && !Item.Name.Contains(Search)) continue;
				Flat.Add(SV::MakeString(Item.Name));
				Flat.Add(SV::MakeInt(int32(Data->GetLoadOrder().ToRuntimeId(Item.Form))));
				Flat.Add(SV::MakeInt(Item.Type));
			}
		}
		// (A rest parameter: the values each an argument, as the plugin calls it.)
		Invoke(AimMenu, TEXT("root1.populateItemDatas"), MoveTemp(Flat));
	};
	V.RegisterNative(Aim, TEXT("checkExternalEventRegistered"), [Listening](FNativeCall& C) { C.Result = SV::MakeBool(Listening(TEXT("AIM_ADDITEM_EVENT"))); });
	V.RegisterNative(Aim, TEXT("openAddItemMenu"), [this, Invoke, AimData](FNativeCall& C)
	{
		FCEModMenuState* S = AimData();
		if (!S) { C.Result = SV::MakeBool(false); return; }
		S->AimSelected = INDEX_NONE;
		// The ammo of the weapon in hand (its "+ammo" button).
		int32 AmmoId = 0;
		if (const TSharedPtr<const FCEGameData> Data = GameData(); Data && ActorForm)
		{
			FRecordData R;
			FItemRecordInfo Info;
			const FFormKey Weapon = ActorForm(PlayerReference(), TEXT("EquippedWeapon"));
			if (!Weapon.IsNull() && ReadRecord(Weapon, R) && CEData::DecodeItem(R, Info) && !Info.Ammo.IsNull()) AmmoId = int32(Data->GetLoadOrder().ToRuntimeId(Info.Ammo));
		}
		auto Global = [this](const TCHAR* EditorId, float Default)
		{
			const TSharedPtr<const FCEGameData> Data = GameData();
			const FFormKey Form = Data ? Data->GetDatabase().FindByEditorId(Tag("GLOB"), EditorId) : FFormKey();
			return Form.IsNull() ? Default : GlobalValue(Form);
		};
		// Language (its translation file), the game's own text-entry box (no: the menu's own field), text size, wheel
		// step, ammo, gamepad.
		Invoke(AimMenu, TEXT("root1.swfVariableInit"), { SV::MakeString(TEXT("en")), SV::MakeBool(false), SV::MakeInt(int32(Global(TEXT("gAIM_textHeight"), 0.f))),
			SV::MakeInt(int32(Global(TEXT("gAIM_wheelStep"), 3.f))), SV::MakeInt(AmmoId), SV::MakeBool(false) });
		TArray<SV> Files;
		for (int32 i = 0; i < S->AimPlugins.Num(); ++i)
		{
			const FCEModMenuState::FAimPlugin& P = S->AimPlugins[i];
			Files.Append({ SV::MakeInt(i), SV::MakeString(P.Name.ToString()), SV::MakeInt(P.Items.Num()), SV::MakeBool(P.bChecked) });
		}
		Invoke(AimMenu, TEXT("root1.parentFiles.populateFiles"), MoveTemp(Files));
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Aim, TEXT("closeAddItemMenu"), [](FNativeCall&) {});
	V.RegisterNative(Aim, TEXT("clickFileBox"), [AimData, AimShow](FNativeCall& C)
	{
		FCEModMenuState* S = AimData();
		if (!S || !C.Args.Num()) return;
		S->AimSelected = C.Args[0].AsInt();
		AimShow(*S, [S](int32 i) { return i == S->AimSelected; }, FString());
	});
	V.RegisterNative(Aim, TEXT("rightClickFileBox"), [AimData](FNativeCall& C)
	{
		FCEModMenuState* S = AimData();
		if (S && C.Args.Num() >= 2 && S->AimPlugins.IsValidIndex(C.Args[0].AsInt())) S->AimPlugins[C.Args[0].AsInt()].bChecked = C.Args[1].AsBool();
	});
	// 0 check all, 1 uncheck all (the menu shows those itself), 2 check the game's own, 3 uncheck them.
	V.RegisterNative(Aim, TEXT("clickFileSelectButton"), [AimData, Invoke](FNativeCall& C)
	{
		FCEModMenuState* S = AimData();
		if (!S || !C.Args.Num()) return;
		const int32 Button = C.Args[0].AsInt();
		for (int32 i = 0; i < S->AimPlugins.Num(); ++i)
		{
			FCEModMenuState::FAimPlugin& P = S->AimPlugins[i];
			if (Button <= 1) P.bChecked = Button == 0;
			else if (P.bBaseGame)
			{
				P.bChecked = Button == 2;
				Invoke(AimMenu, TEXT("root1.parentFiles.fileSelectOrRelease"), { SV::MakeInt(i), SV::MakeBool(P.bChecked) });
			}
		}
	});
	// searchItem(where: 0 every plugin, 1 the checked ones, 2 the one selected; text; selected plugin).
	V.RegisterNative(Aim, TEXT("searchItem"), [AimData, AimShow](FNativeCall& C)
	{
		FCEModMenuState* S = AimData();
		if (!S || C.Args.Num() < 2) return;
		const int32 Where = C.Args[0].AsInt();
		const int32 Selected = C.Args.Num() >= 3 ? C.Args[2].AsInt() : S->AimSelected;
		AimShow(*S, [S, Where, Selected](int32 i) { return Where == 0 || (Where == 1 ? S->AimPlugins[i].bChecked : i == Selected); }, C.Args[1].AsString().TrimStartAndEnd());
	});
	// The game's text-entry box instead of the menu's field: not offered (swfVariableInit says so).
	V.RegisterNative(Aim, TEXT("requestSearch"), [](FNativeCall&) {});
	V.RegisterNative(Aim, TEXT("clickItemBox"), [this](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || C.Args.Num() < 2) return;
		const FFormKey Item = Data->GetLoadOrder().FromRuntimeId(uint32(C.Args[0].AsInt()));
		const int32 Count = FMath::Clamp(C.Args[1].AsInt(), 1, 1000000);
		if (Item.IsNull()) return;
		const FFormKey Player = PlayerReference();
		if (!ChangeCharacterInventory || !ChangeCharacterInventory(Player, Item, Count)) return;
		SendInventoryEvent(Player, TEXT("OnItemAdded"), Item, { FormValue(Item, TEXT("Form")), SV::MakeInt(Count), SV(), SV() });
	});
	// The materials button: 300 of each crafting component's scrap item.
	V.RegisterNative(Aim, TEXT("clickCheatMaterials"), [this](FNativeCall&)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || !ChangeCharacterInventory) return;
		TArray<FFormKey> Components;
		Data->GetDatabase().ForEachForm([&](const FFormKey& Key, const FFormDatabase::FLocation& Where) { if (Where.Type == Tag("CMPO") && !Where.bDeleted) Components.Add(Key); });
		const FFormKey Player = PlayerReference();
		for (const FFormKey& Component : Components)
		{
			FRecordData R;
			if (!ReadRecord(Component, R)) continue;
			const TConstArrayView<uint8> Scrap = R.Get(Tag("MNAM"));
			if (Scrap.Num() < 4) continue;
			uint32 Id = 0;
			FMemory::Memcpy(&Id, Scrap.GetData(), 4);
			const FFormKey Item = R.ResolveFormId(Id);
			if (!Item.IsNull() && Data->GetDatabase().Find(Item)) ChangeCharacterInventory(Player, Item, 300);
		}
	});
	// W over an item: its plugin and editor id.
	V.RegisterNative(Aim, TEXT("itemPluginInfo"), [this, Invoke](FNativeCall&)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const TOptional<SV> Id = GetMenuVar ? GetMenuVar(AimMenu, TEXT("root1.itemHoverFormID")) : TOptional<SV>();
		if (!Data || !Id) return;
		const FFormKey Item = Data->GetLoadOrder().FromRuntimeId(uint32(Id->AsInt()));
		FRecordData R;
		if (Item.IsNull() || !ReadRecord(Item, R)) return;
		Invoke(AimMenu, TEXT("root1.showHoverInfo"), { SV::MakeString(Item.Plugin.ToString()), SV::MakeString(R.GetString(Tag("EDID"))) });
	});
	V.RegisterNative(Aim, TEXT("rightClickItemBox"), [](FNativeCall&) {});
}
