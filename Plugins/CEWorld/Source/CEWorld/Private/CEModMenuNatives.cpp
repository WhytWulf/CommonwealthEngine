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
#include "CEData/RenderRecords.h"
#include "Algo/Reverse.h"
#include "CEScript/ScriptVM.h"
#include "CEData/DataVfs.h"
#include "CEData/LooksMenuPresets.h"
#include "CEWorld/CEAppearance.h"
#include "Containers/Ticker.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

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
		/** Apparel: the biped slots it covers (bit n = slot 30 + n). */
		uint32 Slots = 0;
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

	// ---- Ultimate Outfit Menu
	/** Who is being dressed (the player, or the NPC in front of them). */
	FFormKey OcmTarget;
	/** checkFrontNPC's answer, kept for openOutfitMenu. */
	FFormKey OcmFrontNpc;
	/** The plugins with apparel (indexes into AimPlugins) and which the search looks in. */
	TArray<int32> OcmFiles;
	TSet<int32> OcmInactive;
	/** The target's apparel as listed (the menu's stack address is the index). */
	TArray<FFormKey> OcmOwned;
	/** Apparel given to try on from the search (taken back by "unequip searched"). */
	TSet<FFormKey> OcmTried;
	/** The last search's results. */
	TArray<int32> OcmSearchPlugin;
	TArray<FFormKey> OcmSearch;

	// ---- Fallout 4 Outfit System
	/** A named outfit: the apparel it shows, and its flags (keep_original: worn pieces still show where it leaves
	 *  slots free; favorite; others kept as found). */
	struct FF4osOutfit
	{
		FString Name;
		TArray<FFormKey> Items;
		bool bKeepOriginal = false;
		bool bFavorite = false;
		TArray<FString> OtherFlags;
	};
	bool bF4osLoaded = false;
	TArray<FF4osOutfit> F4osOutfits;
	/** Apparel that always shows whatever outfit is on (the exclude list). */
	TArray<FFormKey> F4osExclude;
	/** Who the menu is dressing, and the outfit it had selected when it closed. */
	FFormKey F4osTarget;
	FString F4osLast;
	/** The exclude screen's lists as given (by name) and what they are. */
	TArray<FFormKey> F4osExcludeShown, F4osInventoryShown;
	/** Characters SetEnabled(false) took out of it, and the outfit SetRandomOutfit put on last. */
	TSet<FFormKey> F4osDisabled;
	FString F4osLastRandom;

	FF4osOutfit* FindF4osOutfit(const FString& Name)
	{
		return F4osOutfits.FindByPredicate([&Name](const FF4osOutfit& O) { return O.Name.Equals(Name, ESearchCase::IgnoreCase); });
	}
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
				Item.Slots = Info.Slots;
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

namespace
{
	// ------------------------------------------------------------------------------------ Fallout 4 Outfit System
	// Outfits are files: the mod's own (Data/F4SE/Plugins/F4OS/Outfits/<name>.f4oss) and the player's, written to
	// Saved/F4SE/Plugins/F4OS/Outfits (never the game's folders), which take their place by name; a saved one holding
	// "deleted" takes a shipped one away. Each line is a flag (keep_original, favorite...) or an item "Plugin.esp|id".
	const TCHAR* F4osMenuName = TEXT("OutfitSystemInterface");
	const TCHAR* F4osDefaultName = TEXT("Default");

	FString F4osSavedDir() { return FPaths::Combine(FCEGameData::SavedDir(), TEXT("F4SE"), TEXT("Plugins"), TEXT("F4OS")); }

	bool F4osParse(const FString& Text, FCEModMenuState::FF4osOutfit& Out)
	{
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines);
		bool bDeleted = false;
		for (const FString& Raw : Lines)
		{
			const FString Line = Raw.TrimStartAndEnd();
			if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT(";"))) continue;
			if (Line.Contains(TEXT("|")))
			{
				const FFormKey Item = CEData::ParseLooksForm(Line);
				if (!Item.IsNull()) Out.Items.AddUnique(Item);
			}
			else if (Line.Equals(TEXT("keep_original"), ESearchCase::IgnoreCase)) Out.bKeepOriginal = true;
			else if (Line.Equals(TEXT("favorite"), ESearchCase::IgnoreCase)) Out.bFavorite = true;
			else if (Line.Equals(TEXT("deleted"), ESearchCase::IgnoreCase)) bDeleted = true;
			else Out.OtherFlags.Add(Line);
		}
		return !bDeleted;
	}

	FString F4osText(const FCEModMenuState::FF4osOutfit& O)
	{
		FString Text;
		if (O.bKeepOriginal) Text += TEXT("keep_original\r\n");
		if (O.bFavorite) Text += TEXT("favorite\r\n");
		for (const FString& Flag : O.OtherFlags) Text += Flag + TEXT("\r\n");
		for (const FFormKey& Item : O.Items) Text += FString::Printf(TEXT("%s|%06X\r\n"), *Item.Plugin.ToString(), Item.LocalId);
		return Text;
	}

	/** A name an outfit file can have. */
	bool F4osValidName(const FString& Name)
	{
		if (Name.IsEmpty() || Name.Len() > 64 || Name.Equals(F4osDefaultName, ESearchCase::IgnoreCase)) return false;
		for (TCHAR C : Name) if (FCString::Strchr(TEXT("\\/:*?\"<>|"), C) || C < 32) return false;
		return Name.TrimStartAndEnd() == Name && Name != TEXT(".") && Name != TEXT("..");
	}

	void F4osSave(const FCEModMenuState::FF4osOutfit& O, bool bDeleted = false)
	{
		const FString Path = FPaths::Combine(F4osSavedDir(), TEXT("Outfits"), O.Name + TEXT(".f4oss"));
		FFileHelper::SaveStringToFile(bDeleted ? FString(TEXT("deleted\r\n")) : F4osText(O), *Path);
	}

	void F4osSaveExclude(const FCEModMenuState& S)
	{
		FString Text;
		for (const FFormKey& Item : S.F4osExclude) Text += FString::Printf(TEXT("%s|%06X\r\n"), *Item.Plugin.ToString(), Item.LocalId);
		FFileHelper::SaveStringToFile(Text, *FPaths::Combine(F4osSavedDir(), TEXT("Exclude.txt")));
	}

	void F4osLoad(const FCEGameData& Data, FCEModMenuState& S)
	{
		if (S.bF4osLoaded) return;
		S.bF4osLoaded = true;
		TMap<FString, FCEModMenuState::FF4osOutfit> ByName;
		TArray<FString> Order;
		auto Take = [&](const FString& FileName, const FString& Text)
		{
			FCEModMenuState::FF4osOutfit O;
			O.Name = FPaths::GetBaseFilename(FileName);
			const FString Key = O.Name.ToLower();
			if (!F4osParse(Text, O)) { ByName.Remove(Key); return; }
			if (!ByName.Contains(Key)) Order.Add(Key);
			ByName.Add(Key, MoveTemp(O));
		};
		for (const FString& Path : Data.GetVfs().FindPaths(TEXT("f4se/plugins/f4os/outfits/"), TEXT(".f4oss")))
		{
			TArray64<uint8> Bytes;
			FString Error, Text;
			if (!Data.GetVfs().ReadFile(Path, Bytes, Error)) continue;
			FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
			// The file's own name as shipped (the archive index is lower case: keep what it says).
			Take(FPaths::GetCleanFilename(Path), Text);
		}
		TArray<FString> Saved;
		IFileManager::Get().FindFiles(Saved, *FPaths::Combine(F4osSavedDir(), TEXT("Outfits"), TEXT("*.f4oss")), true, false);
		for (const FString& File : Saved)
		{
			FString Text;
			if (FFileHelper::LoadFileToString(Text, *FPaths::Combine(F4osSavedDir(), TEXT("Outfits"), File))) Take(File, Text);
		}
		for (const FString& Key : Order) if (FCEModMenuState::FF4osOutfit* O = ByName.Find(Key)) S.F4osOutfits.Add(MoveTemp(*O));
		FString Text;
		if (FFileHelper::LoadFileToString(Text, *FPaths::Combine(F4osSavedDir(), TEXT("Exclude.txt"))))
		{
			TArray<FString> Lines;
			Text.ParseIntoArrayLines(Lines);
			for (const FString& Line : Lines) if (const FFormKey Item = CEData::ParseLooksForm(Line.TrimStartAndEnd()); !Item.IsNull()) S.F4osExclude.AddUnique(Item);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Fallout 4 Outfit System: %d outfits, %d always shown"), S.F4osOutfits.Num(), S.F4osExclude.Num());
	}

	/** A colour setting ("RRGGBB") as a number, -1 if unset. */
	int32 F4osColor(const FString& Hex)
	{
		const FString H = Hex.TrimStartAndEnd().Replace(TEXT("#"), TEXT("")).Replace(TEXT("0x"), TEXT(""));
		if (H.IsEmpty()) return -1;
		for (TCHAR C : H) if (!FChar::IsHexDigit(C)) return -1;
		return int32(FParse::HexNumber(*H) & 0xFFFFFF);
	}
}

bool UCEScriptSubsystem::ApplyShownOutfit(const FFormKey& Reference, FCEAppearance& Look) const
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!State || !Data) return false;
	const FString* Name = State->ShownOutfits.Find(Reference);
	FCEModMenuState& S = const_cast<UCEScriptSubsystem*>(this)->ModMenuState();
	if (Name) F4osLoad(*Data, S);
	const FCEModMenuState::FF4osOutfit* O = Name && !S.F4osDisabled.Contains(Reference) ? S.FindF4osOutfit(*Name) : nullptr;
	FCEAppearance Next = Look;
	Next.bShowOutfit = O != nullptr;
	Next.bOutfitOverWorn = O && O->bKeepOriginal;
	Next.ShownOutfit.Reset();
	Next.OutfitAlwaysShown.Reset();
	if (O)
	{
		for (const FFormKey& Item : O->Items) Next.ShownOutfit.Add(FCEFormRef(Item));
		for (const FFormKey& Item : S.F4osExclude) Next.OutfitAlwaysShown.Add(FCEFormRef(Item));
	}
	if (Next == Look) return false;
	Look = MoveTemp(Next);
	return true;
}

FCEModMenuState& UCEScriptSubsystem::ModMenuState()
{
	if (!ModMenus) ModMenus = MakeShared<FCEModMenuState>();
	return *ModMenus;
}

void UCEScriptSubsystem::RegisterModMenuNatives()
{
	FScriptVM& V = *VM;
	RegisterChsNatives();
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

	// ---------------------------------------------------------------- Ultimate Outfit Menu (OutfitChangeMenu.dll)
	// The menu: on the left the target's apparel (click to wear or take off), on the right a search of every apparel
	// item in the game by slot (click to try on, right click to keep), with the plugins it searches chosen in a list.
	// Its functions take no arguments: what was clicked is read from the menu (root.clickOutfitFormID...).
	const FName Ocm(TEXT("OCM_outfitMenu_F4SE"));
	const TCHAR* OcmMenu = TEXT("OCM_outfitChangeMenu");
	auto Global = [this](const TCHAR* EditorId, float Default)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Form = Data ? Data->GetDatabase().FindByEditorId(Tag("GLOB"), EditorId) : FFormKey();
		return Form.IsNull() ? Default : GlobalValue(Form);
	};
	auto MenuInt = [this](const TCHAR* Menu, const TCHAR* Path, int32 Default) -> int32
	{
		const TOptional<SV> V = GetMenuVar ? GetMenuVar(Menu, Path) : TOptional<SV>();
		if (!V) return Default;
		return V->Type == SV::EType::Float ? int32(V->AsFloat()) : V->AsInt();
	};
	auto RuntimeId = [this](const FFormKey& Form) -> int32
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data ? int32(Data->GetLoadOrder().ToRuntimeId(Form)) : 0;
	};
	auto FromRuntime = [this](int32 Id) -> FFormKey
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data ? Data->GetLoadOrder().FromRuntimeId(uint32(Id)) : FFormKey();
	};
	// Apparel's slots (0 if it isn't playable apparel).
	auto SlotsOf = [this](const FFormKey& Item) -> uint32
	{
		FRecordData R;
		FItemRecordInfo Info;
		if (!ReadRecord(Item, R) || !CEData::DecodeItem(R, Info) || Info.Kind != EItemKind::Apparel || Info.bNonPlayable) return 0;
		return Info.Slots ? Info.Slots : 0x80000000u;
	};
	auto Wearing = [this](const FFormKey& Item) { return ActorQuery && ActorQuery(ModMenuState().OcmTarget, TEXT("Equipped"), Item); };
	auto WornSlots = [this, SlotsOf, Wearing]() -> uint32
	{
		uint32 Mask = 0;
		for (const FFormKey& Item : ModMenuState().OcmOwned) if (Wearing(Item)) Mask |= SlotsOf(Item);
		return Mask;
	};
	// The target's apparel into the left list: name, form id, stack address, worn; then the slots worn.
	auto OcmShowOwned = [this, Invoke, OcmMenu, SlotsOf, Wearing, WornSlots, RuntimeId]()
	{
		FCEModMenuState& S = ModMenuState();
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return;
		TArray<FFormKey> Items;
		if (!ListCharacterItems || !ListCharacterItems(S.OcmTarget, Items)) Items.Reset();
		S.OcmOwned.Reset();
		for (const FFormKey& Item : Items) if (SlotsOf(Item)) S.OcmOwned.Add(Item);
		S.OcmOwned.Sort([&Data](const FFormKey& A, const FFormKey& B) { return Data->GetDisplayName(A) < Data->GetDisplayName(B); });
		TArray<SV> Flat;
		for (int32 i = 0; i < S.OcmOwned.Num(); ++i)
		{
			Flat.Append({ SV::MakeString(Data->GetDisplayName(S.OcmOwned[i])), SV::MakeInt(RuntimeId(S.OcmOwned[i])), SV::MakeInt(i), SV::MakeBool(Wearing(S.OcmOwned[i])) });
		}
		Flat.Add(SV::MakeInt(int32(WornSlots())));
		Invoke(OcmMenu, TEXT("root1.populateOutfitDatas"), MoveTemp(Flat));
	};
	// Worn marks after a change: stack address and worn for each, then the slots worn.
	auto OcmMarks = [this, Invoke, OcmMenu, Wearing, WornSlots]()
	{
		FCEModMenuState& S = ModMenuState();
		TArray<SV> Flat;
		for (int32 i = 0; i < S.OcmOwned.Num(); ++i) Flat.Append({ SV::MakeInt(i), SV::MakeBool(Wearing(S.OcmOwned[i])) });
		Flat.Add(SV::MakeInt(int32(WornSlots())));
		Invoke(OcmMenu, TEXT("root1.allEquipMarkerChange"), MoveTemp(Flat));
	};
	auto OcmWear = [this](const FFormKey& Item, bool bWear)
	{
		const FFormKey Target = ModMenuState().OcmTarget;
		if (!EquipCharacterItem || Item.IsNull() || Target.IsNull()) return;
		if (bWear && CountCharacterItem && CountCharacterItem(Target, Item) <= 0 && ChangeCharacterInventory) ChangeCharacterInventory(Target, Item, 1);
		EquipCharacterItem(Target, Item, bWear);
	};
	auto OcmFiles = [this, Invoke, OcmMenu, AimData]()
	{
		FCEModMenuState* S = AimData();
		if (!S) return;
		S->OcmFiles.Reset();
		TArray<SV> Flat;
		for (int32 i = 0; i < S->AimPlugins.Num(); ++i)
		{
			int32 N = 0;
			for (const FCEModMenuState::FAimItem& Item : S->AimPlugins[i].Items) N += Item.Type == 5;
			if (!N) continue;
			S->OcmFiles.Add(i);
			Flat.Append({ SV::MakeInt(i), SV::MakeString(S->AimPlugins[i].Name.ToString()), SV::MakeInt(N), SV::MakeBool(!S->OcmInactive.Contains(i)) });
		}
		Invoke(OcmMenu, TEXT("root1.parentFiles.populateFiles"), MoveTemp(Flat));
	};
	V.RegisterNative(Ocm, TEXT("checkExternalEventRegistered"), [Listening](FNativeCall& C) { C.Result = SV::MakeBool(Listening(TEXT("OCM_OUTFIT_CLICK"))); });
	// The NPC the player faces (closest within a few metres, in front), for dressing them.
	V.RegisterNative(Ocm, TEXT("checkFrontNPC"), [this](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("Actor");
		FCEModMenuState& S = ModMenuState();
		S.OcmFrontNpc = FFormKey();
		const FFormKey Player = PlayerReference();
		FFormKey Best = CrosshairReference ? CrosshairReference() : FFormKey();
		FPlacement Me;
		if ((Best.IsNull() || !IsLiveActor || !IsLiveActor(Best)) && LocateReference(Player, Me) && FindActorsNear)
		{
			Best = FFormKey();
			const FVector2f Facing(FMath::Sin(Me.Rotation.Z), FMath::Cos(Me.Rotation.Z));
			float BestScore = TNumericLimits<float>::Max();
			for (const FFormKey& Other : FindActorsNear(Me.Position, 350.f, false))
			{
				FPlacement At;
				if (Other == Player || !LocateReference(Other, At)) continue;
				const FVector2f To(At.Position.X - Me.Position.X, At.Position.Y - Me.Position.Y);
				const float Distance = To.Size();
				if (Distance < 1.f || FVector2f::DotProduct(To / Distance, Facing) < 0.5f) continue;
				if (Distance < BestScore) { BestScore = Distance; Best = Other; }
			}
		}
		if (!Best.IsNull() && Best != Player)
		{
			S.OcmFrontNpc = Best;
			Out->Items.Add(FormValue(Best, TEXT("Actor")));
		}
		C.Result = SV::MakeArray(Out);
	});
	V.RegisterNative(Ocm, TEXT("openOutfitMenu"), [this, Invoke, OcmMenu, Global, OcmFiles, OcmShowOwned](FNativeCall& C)
	{
		FCEModMenuState& S = ModMenuState();
		const TSharedPtr<const FCEGameData> Data = GameData();
		// gOCM_processMenu: 1 the player, 2 the NPC checkFrontNPC found.
		const bool bPlayer = int32(Global(TEXT("gOCM_processMenu"), 1.f)) != 2 || S.OcmFrontNpc.IsNull();
		S.OcmTarget = bPlayer ? PlayerReference() : S.OcmFrontNpc;
		S.OcmTried.Reset();
		const FFormKey Base = ReferenceBase(S.OcmTarget);
		const FString* Given = State->FormNames.Find(S.OcmTarget);
		const FString Name = Given ? *Given : Data ? Data->GetDisplayName(Base.IsNull() ? S.OcmTarget : Base) : FString();
		// Language, search order, camera Y / Z inverted, file order, is the player, the NPC's name, AI stopped, camera speed.
		Invoke(OcmMenu, TEXT("root1.swfVariableInit"), { SV::MakeString(TEXT("en")), SV::MakeInt(int32(Global(TEXT("OCM_searchSortingType"), 0.f))),
			SV::MakeInt(int32(Global(TEXT("gOCM_invertCameraY"), 0.f))), SV::MakeInt(int32(Global(TEXT("gOCM_invertCameraZ"), 0.f))),
			SV::MakeInt(int32(Global(TEXT("OCM_fileSortingType"), 0.f))), SV::MakeBool(bPlayer), SV::MakeString(Name),
			SV::MakeInt(int32(Global(TEXT("gUOM_StopAI"), 0.f))), SV::MakeFloat(Global(TEXT("gUOM_CameraSpeedMult"), 1.f)) });
		OcmFiles();
		OcmShowOwned();
		C.Result = SV::MakeBool(true);
	});
	// Closing: what was tried on from the search and taken off again goes (the menu says so); what's worn stays.
	V.RegisterNative(Ocm, TEXT("closeOutfitMenu"), [this, Wearing](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		for (const FFormKey& Item : S.OcmTried)
		{
			if (!Wearing(Item) && ChangeCharacterInventory) ChangeCharacterInventory(S.OcmTarget, Item, -1);
		}
		S.OcmTarget = S.OcmFrontNpc = FFormKey();
		S.OcmTried.Reset();
		S.OcmSearch.Reset();
	});
	// A plugin ticked or unticked for the search.
	V.RegisterNative(Ocm, TEXT("fileClick"), [this, MenuInt, OcmMenu](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		const int32 Index = MenuInt(OcmMenu, TEXT("root1.fileBoxIndex"), INDEX_NONE);
		const TOptional<SV> Active = GetMenuVar ? GetMenuVar(OcmMenu, TEXT("root1.fileBoxActive")) : TOptional<SV>();
		if (Index == INDEX_NONE || !Active) return;
		if (Active->AsBool()) S.OcmInactive.Remove(Index); else S.OcmInactive.Add(Index);
	});
	// 0 all ticked, 1 none (the menu shows those itself), 2 the game's own ticked, 3 untick them.
	V.RegisterNative(Ocm, TEXT("fileButton"), [this, MenuInt, OcmMenu, Invoke](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		const int32 Button = MenuInt(OcmMenu, TEXT("root1.fileButtonSelectValue"), -1);
		for (int32 i : S.OcmFiles)
		{
			bool bActive;
			if (Button == 0 || Button == 1) bActive = Button == 0;
			else if ((Button == 2 || Button == 3) && S.AimPlugins[i].bBaseGame)
			{
				bActive = Button == 2;
				Invoke(OcmMenu, TEXT("root1.parentFiles.fileSelectOrRelease"), { SV::MakeInt(i), SV::MakeBool(bActive) });
			}
			else continue;
			if (bActive) S.OcmInactive.Remove(i); else S.OcmInactive.Add(i);
		}
	});
	// Something of the target's clicked: worn or taken off.
	V.RegisterNative(Ocm, TEXT("onOutfitClick"), [this, MenuInt, OcmMenu, OcmWear, Wearing, OcmMarks](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		const int32 Address = MenuInt(OcmMenu, TEXT("root1.clickOutfitStackAddress"), INDEX_NONE);
		if (!S.OcmOwned.IsValidIndex(Address)) return;
		const FFormKey Item = S.OcmOwned[Address];
		OcmWear(Item, !Wearing(Item));
		OcmMarks();
	});
	// Hover: plugin, form id, its slots and the slots worn; over something not worn, what wearing it would take off.
	V.RegisterNative(Ocm, TEXT("hoverInfo"), [this, MenuInt, OcmMenu, Invoke, FromRuntime, SlotsOf, Wearing, WornSlots](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		const TSharedPtr<const FCEGameData> Data = GameData();
		const int32 Id = MenuInt(OcmMenu, TEXT("root1.hoverFormID"), 0);
		const FFormKey Item = FromRuntime(Id);
		if (!Data || Item.IsNull()) return;
		const uint32 Slots = SlotsOf(Item);
		Invoke(OcmMenu, TEXT("root1.showHoverInfo"), { SV::MakeString(Item.Plugin.ToString()), SV::MakeInt(Id), SV::MakeInt(int32(Slots)), SV::MakeInt(int32(WornSlots())) });
		if (Wearing(Item)) return;
		TArray<SV> Off;
		for (const FFormKey& Other : S.OcmOwned) if (Other != Item && Wearing(Other) && (SlotsOf(Other) & Slots)) Off.Add(SV::MakeString(Data->GetDisplayName(Other)));
		Invoke(OcmMenu, TEXT("root1.setAlreadyEquippedText"), MoveTemp(Off));
	});
	// The search: apparel in the ticked plugins covering any slot asked for (all if none) and none of those excluded,
	// in the order chosen (0 plugin order, 1 reversed, 2 random).
	V.RegisterNative(Ocm, TEXT("searchRun"), [this, Invoke, OcmMenu, AimData, Global, RuntimeId](FNativeCall&)
	{
		FCEModMenuState* S = AimData();
		if (!S) return;
		uint32 Want = 0, Exclude = 0;
		if (InvokeMenu)
		{
			const TOptional<SV> Flags = InvokeMenu(OcmMenu, TEXT("root1.searchSlotContainer.getSlotFlags"), {});
			if (Flags && Flags->Type == SV::EType::Array && Flags->Array && Flags->Array->Items.Num() >= 2)
			{
				Want = uint32(Flags->Array->Items[0].AsInt());
				Exclude = uint32(Flags->Array->Items[1].AsInt());
			}
		}
		S->OcmSearch.Reset();
		TArray<TPair<FString, FFormKey>> Found;
		for (int32 i : S->OcmFiles)
		{
			if (S->OcmInactive.Contains(i)) continue;
			for (const FCEModMenuState::FAimItem& Item : S->AimPlugins[i].Items)
			{
				if (Item.Type != 5 || (Want && !(Item.Slots & Want)) || (Item.Slots & Exclude)) continue;
				Found.Add({ Item.Name, Item.Form });
			}
		}
		const int32 Order = int32(Global(TEXT("OCM_searchSortingType"), 0.f));
		if (Order == 1) Algo::Reverse(Found);
		else if (Order == 2) for (int32 i = Found.Num() - 1; i > 0; --i) Found.Swap(i, FMath::RandRange(0, i));
		TArray<SV> Flat;
		for (const TPair<FString, FFormKey>& F : Found)
		{
			S->OcmSearch.Add(F.Value);
			Flat.Append({ SV::MakeString(F.Key), SV::MakeInt(RuntimeId(F.Value)) });
		}
		Invoke(OcmMenu, TEXT("root1.populateSearchOutfitDatas"), MoveTemp(Flat));
	});
	// A search result clicked: tried on (given if the target hasn't one).
	V.RegisterNative(Ocm, TEXT("clickSearchOutfit"), [this, MenuInt, OcmMenu, FromRuntime, OcmWear, OcmShowOwned](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		const FFormKey Item = FromRuntime(MenuInt(OcmMenu, TEXT("root1.searchClickOutfitFormID"), 0));
		if (Item.IsNull()) return;
		if (!CountCharacterItem || CountCharacterItem(S.OcmTarget, Item) <= 0) S.OcmTried.Add(Item);
		OcmWear(Item, true);
		OcmShowOwned();
	});
	// Right click on a search result: the target keeps it.
	V.RegisterNative(Ocm, TEXT("addSearchOutfit"), [this, FromRuntime, OcmShowOwned](FNativeCall& C)
	{
		FCEModMenuState& S = ModMenuState();
		const FFormKey Item = C.Args.Num() ? FromRuntime(C.Args[0].AsInt()) : FFormKey();
		if (Item.IsNull()) return;
		if (!S.OcmTried.Remove(Item) && ChangeCharacterInventory) ChangeCharacterInventory(S.OcmTarget, Item, 1);
		OcmShowOwned();
	});
	// Random: from the search, one piece after another that doesn't share a slot with what was picked, tried on.
	V.RegisterNative(Ocm, TEXT("searchRandom"), [this, SlotsOf, OcmWear, OcmShowOwned](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		TArray<FFormKey> Pool = S.OcmSearch;
		for (int32 i = Pool.Num() - 1; i > 0; --i) Pool.Swap(i, FMath::RandRange(0, i));
		uint32 Taken = 0;
		for (const FFormKey& Item : Pool)
		{
			const uint32 Slots = SlotsOf(Item);
			if (!Slots || (Slots & Taken)) continue;
			Taken |= Slots;
			if (!CountCharacterItem || CountCharacterItem(S.OcmTarget, Item) <= 0) S.OcmTried.Add(Item);
			OcmWear(Item, true);
		}
		OcmShowOwned();
	});
	// Take back what was only tried on.
	V.RegisterNative(Ocm, TEXT("searchAllUnequip"), [this, OcmWear, OcmShowOwned](FNativeCall&)
	{
		FCEModMenuState& S = ModMenuState();
		for (const FFormKey& Item : S.OcmTried)
		{
			OcmWear(Item, false);
			if (ChangeCharacterInventory) ChangeCharacterInventory(S.OcmTarget, Item, -1);
		}
		S.OcmTried.Reset();
		OcmShowOwned();
	});
	V.RegisterNative(Ocm, TEXT("menuAllUnequip"), [this, Wearing, OcmWear, OcmMarks](FNativeCall&)
	{
		for (const FFormKey& Item : TArray<FFormKey>(ModMenuState().OcmOwned)) if (Wearing(Item)) OcmWear(Item, false);
		OcmMarks();
	});
	// Camera zoom on the wheel, search by name (the game's text box), the confirm box and the log export aren't done:
	// the menu works without them.
	for (const TCHAR* Name : { TEXT("cameraWheel"), TEXT("openSearchbyNameWindow"), TEXT("openSearchConfirm"), TEXT("exportLog") })
	{
		V.RegisterNative(Ocm, Name, [Name](FNativeCall&) { UE_LOG(LogCEWorld, Verbose, TEXT("Ultimate Outfit Menu: %s not done"), Name); });
	}

	// ---------------------------------------------------------------- Fallout 4 Outfit System (Fallout4OutfitSystem.dll)
	// Named outfits a character shows in place of what they wear (what they wear still counts). Its menu
	// (OutfitSystemInterface) talks to the plugin's object, f4se.plugins.Fallout4OutfitSystem: what it asks for and what
	// it gets back were read from the menu's script; the outfits are files (see F4osLoad).
	auto F4os = [this]() -> FCEModMenuState*
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return nullptr;
		FCEModMenuState& S = ModMenuState();
		F4osLoad(*Data, S);
		return &S;
	};
	auto F4osRefresh = [this](const FFormKey& Actor)
	{
		FCEAppearance Look;
		if (!ReadAppearance || !WriteAppearance || !ReadAppearance(Actor, Look)) return;
		if (ApplyShownOutfit(Actor, Look)) WriteAppearance(Actor, Look);
	};
	auto F4osRefreshAll = [this, F4osRefresh]()
	{
		if (!State) return;
		TArray<FFormKey> Actors;
		State->ShownOutfits.GetKeys(Actors);
		for (const FFormKey& Actor : Actors) F4osRefresh(Actor);
	};
	auto F4osName = [this](const FFormKey& Item) -> FString
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data ? Data->GetDisplayName(Item) : FString();
	};
	// The target's apparel: what it wears (bWornOnly), else everything it has.
	auto F4osApparel = [this](const FFormKey& Actor, bool bWornOnly) -> TArray<FFormKey>
	{
		TArray<FFormKey> Items, Out;
		if (!ListCharacterItems || !ListCharacterItems(Actor, Items)) return Out;
		for (const FFormKey& Item : Items)
		{
			FRecordData R;
			FItemRecordInfo Info;
			if (!ReadRecord(Item, R) || !CEData::DecodeItem(R, Info) || Info.Kind != EItemKind::Apparel || Info.bNonPlayable) continue;
			if (bWornOnly && !(ActorQuery && ActorQuery(Actor, TEXT("Equipped"), Item))) continue;
			Out.Add(Item);
		}
		return Out;
	};
	auto F4osOpen = [this, F4os](bool /*bConsole: the console's pick, here the one aimed at too*/)
	{
		FCEModMenuState* S = F4os();
		if (!S) return;
		const FFormKey Aimed = CrosshairReference ? CrosshairReference() : FFormKey();
		S->F4osTarget = !Aimed.IsNull() && IsLiveActor && IsLiveActor(Aimed) ? Aimed : PlayerReference();
		const FString Key = FString(F4osMenuName).ToLower();
		if (!CustomMenus.Contains(Key))
		{
			FCustomMenu M;
			M.Name = F4osMenuName;
			M.Path = F4osMenuName;
			M.Root = TEXT("root1");
			M.MenuFlags = 0x04 | 0x08 | 0x10 | 0x80000;
			M.Depth = 6;
			CustomMenus.Add(Key, M);
		}
		if (OpenMenu) OpenMenu(F4osMenuName);
	};
	const FName F4osMcm(TEXT("Fallout4OutfitSystemMCM"));
	V.RegisterNative(F4osMcm, TEXT("StartInterface"), [F4osOpen](FNativeCall&) { F4osOpen(false); });
	V.RegisterNative(F4osMcm, TEXT("StartInterfaceConsole"), [F4osOpen](FNativeCall&) { F4osOpen(true); });
	// SetEnabled(on, actors): those characters show their outfit again, or what they wear.
	V.RegisterNative(F4osMcm, TEXT("SetEnabled"), [this, F4os, F4osRefresh](FNativeCall& C)
	{
		FCEModMenuState* S = F4os();
		if (!S || C.Args.Num() < 2 || C.Args[1].Type != SV::EType::Array || !C.Args[1].Array) return;
		const bool bOn = C.Args[0].AsBool();
		for (const SV& A : C.Args[1].Array->Items)
		{
			const FFormKey Actor = A.Type == SV::EType::Object ? FormOf(A.Object) : FFormKey();
			if (Actor.IsNull()) continue;
			if (bOn) S->F4osDisabled.Remove(Actor);
			else S->F4osDisabled.Add(Actor);
			F4osRefresh(Actor);
		}
	});
	// A random outfit on the player (favourites only, and not the last one, as the settings say).
	V.RegisterNative(F4osMcm, TEXT("SetRandomOutfit"), [this, F4os, F4osRefresh](FNativeCall&)
	{
		FCEModMenuState* S = F4os();
		if (!S || !State) return;
		TMap<FString, FString>& Settings = McmSettings(TEXT("Fallout4OutfitSystem"));
		auto Flag = [&Settings](const TCHAR* Key) { const FString* V = Settings.Find(Key); return V && FCString::Atof(**V) != 0.f; };
		const bool bFavourites = Flag(TEXT("fonlyfavorate:random")), bNotLast = Flag(TEXT("fwithoutprev:random"));
		TArray<const FCEModMenuState::FF4osOutfit*> Pool;
		for (const FCEModMenuState::FF4osOutfit& O : S->F4osOutfits)
		{
			if ((bFavourites && !O.bFavorite) || (bNotLast && O.Name.Equals(S->F4osLastRandom, ESearchCase::IgnoreCase))) continue;
			Pool.Add(&O);
		}
		if (Pool.IsEmpty()) return;
		const FString Name = Pool[FMath::RandRange(0, Pool.Num() - 1)]->Name;
		S->F4osLastRandom = Name;
		State->ShownOutfits.Add(PlayerReference(), Name);
		F4osRefresh(PlayerReference());
	});

	FMenuPlugin Plugin;
	Plugin.Methods = { TEXT("Initialize"), TEXT("GetTransStrings"), TEXT("GetSizeArray"), TEXT("LoadList"), TEXT("GetInfo"), TEXT("GetNowInfo"),
		TEXT("GetDefaultName"), TEXT("LoadInfo"), TEXT("GetFav"), TEXT("SetFav"), TEXT("GetOutfitInfo"), TEXT("SetOutfitInfo"), TEXT("SetOutfit"),
		TEXT("BuildOutfit"), TEXT("ChangeOutfit"), TEXT("DeleteOutfit"), TEXT("RemoveItem"), TEXT("AddToPlayer"), TEXT("OpenAsCont"),
		TEXT("LoadExclude"), TEXT("LoadInventory"), TEXT("AddExclude"), TEXT("RemoveExclude"), TEXT("AllowInput"), TEXT("Log"), TEXT("Close") };
	TWeakObjectPtr<UCEScriptSubsystem> WeakThis(this);
	Plugin.Call = [WeakThis, F4os, F4osRefresh, F4osRefreshAll, F4osName, F4osApparel](const FString& Method, const TArray<SV>& Args) -> SV
	{
		UCEScriptSubsystem* Self = WeakThis.Get();
		FCEModMenuState* S = Self ? F4os() : nullptr;
		const TSharedPtr<const FCEGameData> Data = Self ? Self->GameData() : nullptr;
		if (!S || !Data) return SV();
		auto Str = [&Args](int32 i) { return Args.IsValidIndex(i) ? Args[i].AsString() : FString(); };
		auto Strings = [](const TArray<FString>& Items, const TCHAR* Type = TEXT("String"))
		{
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = Type;
			for (const FString& I : Items) A->Items.Add(SV::MakeString(I));
			return SV::MakeArray(A);
		};
		auto Names = [&F4osName](const TArray<FFormKey>& Items)
		{
			TArray<FString> Out;
			for (const FFormKey& I : Items) Out.Add(F4osName(I));
			return Out;
		};
		const FFormKey Target = S->F4osTarget.IsNull() ? UCEScriptSubsystem::PlayerReference() : S->F4osTarget;
		TMap<FFormKey, FString>& Shown = Self->State->ShownOutfits;
		if (Method == TEXT("Initialize"))
		{
			// Then the menu is shown with the outfit selected last time (as the plugin calls its ShowMenu).
			const FString Last = S->F4osLast;
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakThis, Last](float)
			{
				if (UCEScriptSubsystem* Me = WeakThis.Get(); Me && Me->InvokeMenu) Me->InvokeMenu(F4osMenuName, TEXT("root.ShowMenu"), { SV::MakeString(Last) });
				return false;
			}));
			return SV();
		}
		if (Method == TEXT("GetTransStrings"))
		{
			// The plugin's text for the menu (F4SE/Plugins/F4OS/L10N/<language>.txt: a key, spaces, the text).
			TMap<FString, FString>& Settings = Self->McmSettings(TEXT("Fallout4OutfitSystem"));
			const FString* Lang = Settings.Find(TEXT("sinterfacelang:debug"));
			TArray<FString> Pairs;
			for (const FString& Language : { Lang && !Lang->IsEmpty() ? *Lang : FString(TEXT("en")), FString(TEXT("en")) })
			{
				TArray64<uint8> Bytes;
				FString Error, Text;
				if (!Data->GetVfs().ReadFile(FString::Printf(TEXT("f4se/plugins/f4os/l10n/%s.txt"), *Language.ToLower()), Bytes, Error)) continue;
				FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
				TArray<FString> Lines;
				Text.ParseIntoArrayLines(Lines);
				for (const FString& Line : Lines)
				{
					int32 Space = INDEX_NONE;
					for (int32 i = 0; i < Line.Len(); ++i) if (FChar::IsWhitespace(Line[i])) { Space = i; break; }
					if (Space <= 0) continue;
					Pairs.Add(Line.Left(Space));
					Pairs.Add(Line.Mid(Space).TrimStartAndEnd());
				}
				break;
			}
			return Strings(Pairs, TEXT("__object__"));
		}
		if (Method == TEXT("GetSizeArray"))
		{
			// Text sizes (big buttons, small buttons, lists, labels), anchor, x, y, scale, background alpha, then the
			// colours (text, background, border, highlight background and border, favourite off / on; -1 unset).
			TMap<FString, FString>& Settings = Self->McmSettings(TEXT("Fallout4OutfitSystem"));
			auto Num = [&Settings](const TCHAR* Key, double Default) { const FString* V = Settings.Find(Key); return V && !V->IsEmpty() ? FCString::Atod(**V) : Default; };
			auto Color = [&Settings](const TCHAR* Key) { const FString* V = Settings.Find(Key); return V ? F4osColor(*V) : -1; };
			TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
			A->ElementType = TEXT("Var");
			for (const TPair<const TCHAR*, double>& N : TArray<TPair<const TCHAR*, double>>{ { TEXT("fbigbuttontextsize:interface"), 48 }, { TEXT("fsmallbuttontextsize:interface"), 36 },
				{ TEXT("flisttextsize:interface"), 30 }, { TEXT("flabeltextsize:interface"), 20 }, { TEXT("fanchortype:interface"), 0 }, { TEXT("fxposition:interface"), 0 },
				{ TEXT("fyposition:interface"), 0 }, { TEXT("finterfacescale:interface"), 1 }, { TEXT("fbackgroundalpha:interface"), 1 } })
			{
				A->Items.Add(SV::MakeFloat(float(Num(N.Key, N.Value))));
			}
			for (const TCHAR* Key : { TEXT("stextcolor:interface"), TEXT("sdefaultbackgroundcolor:interface"), TEXT("sdefaultbordercolor:interface"),
				TEXT("shighlightbackgroundcolor:interface"), TEXT("shighlightbordercolor:interface"), TEXT("sfavdefaultcolor:interface"), TEXT("sfavselectedcolor:interface") })
			{
				A->Items.Add(SV::MakeInt(Color(Key)));
			}
			return SV::MakeArray(A);
		}
		if (Method == TEXT("LoadList"))
		{
			TArray<FString> List = { F4osDefaultName };
			for (const FCEModMenuState::FF4osOutfit& O : S->F4osOutfits) List.Add(O.Name);
			return Strings(List);
		}
		if (Method == TEXT("GetInfo"))
		{
			const FString Name = Target == UCEScriptSubsystem::PlayerReference() ? FString(TEXT("Player")) : Data->GetDisplayName(Self->ReferenceBase(Target));
			return SV::MakeString(Name);
		}
		if (Method == TEXT("GetNowInfo"))
		{
			const FString* Now = Shown.Find(Target);
			return SV::MakeString(Now && S->FindF4osOutfit(*Now) ? *Now : FString(F4osDefaultName));
		}
		if (Method == TEXT("GetDefaultName")) return SV::MakeString(F4osDefaultName);
		if (Method == TEXT("LoadInfo"))
		{
			// An outfit's items; none named: what the target wears now (what a new outfit would be made of).
			const FString Name = Str(0);
			if (Name.IsEmpty()) return Strings(Names(F4osApparel(Target, true)));
			const FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Name);
			return Strings(O ? Names(O->Items) : TArray<FString>());
		}
		if (Method == TEXT("GetFav")) { const FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Str(0)); return SV::MakeBool(O && O->bFavorite); }
		if (Method == TEXT("SetFav"))
		{
			if (FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Str(0))) { O->bFavorite = Args.IsValidIndex(1) && Args[1].AsBool(); F4osSave(*O); }
			return SV();
		}
		if (Method == TEXT("GetOutfitInfo")) { const FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Str(0)); return SV::MakeBool(O && O->bKeepOriginal); }
		if (Method == TEXT("SetOutfitInfo"))
		{
			if (FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Str(0)))
			{
				O->bKeepOriginal = Args.IsValidIndex(1) && Args[1].AsBool();
				F4osSave(*O);
				F4osRefreshAll();
			}
			return SV();
		}
		if (Method == TEXT("SetOutfit"))
		{
			const FString Name = Str(0);
			if (Name.Equals(F4osDefaultName, ESearchCase::IgnoreCase)) Shown.Remove(Target);
			else if (const FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Name)) Shown.Add(Target, O->Name);
			else return SV::MakeBool(false);
			F4osRefresh(Target);
			return SV::MakeBool(true);
		}
		if (Method == TEXT("BuildOutfit"))
		{
			// A new outfit of what the target wears now.
			const FString Name = Str(0).TrimStartAndEnd();
			if (!F4osValidName(Name) || S->FindF4osOutfit(Name)) return SV::MakeBool(false);
			FCEModMenuState::FF4osOutfit O;
			O.Name = Name;
			O.Items = F4osApparel(Target, true);
			F4osSave(O);
			S->F4osOutfits.Add(MoveTemp(O));
			return SV::MakeBool(true);
		}
		if (Method == TEXT("ChangeOutfit"))
		{
			const FString From = Str(0), To = Str(1).TrimStartAndEnd();
			FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(From);
			if (!O || !F4osValidName(To) || (S->FindF4osOutfit(To) && !To.Equals(From, ESearchCase::IgnoreCase))) return SV::MakeBool(false);
			F4osSave(*O, true);
			O->Name = To;
			F4osSave(*O);
			for (TPair<FFormKey, FString>& P : Shown) if (P.Value.Equals(From, ESearchCase::IgnoreCase)) P.Value = To;
			return SV::MakeBool(true);
		}
		if (Method == TEXT("DeleteOutfit"))
		{
			const FString Name = Str(0);
			FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Name);
			if (!O) return SV::MakeBool(false);
			F4osSave(*O, true);
			S->F4osOutfits.RemoveAll([&Name](const FCEModMenuState::FF4osOutfit& X) { return X.Name.Equals(Name, ESearchCase::IgnoreCase); });
			F4osRefreshAll();
			for (auto It = Shown.CreateIterator(); It; ++It) if (It->Value.Equals(Name, ESearchCase::IgnoreCase)) It.RemoveCurrent();
			return SV::MakeBool(true);
		}
		if (Method == TEXT("RemoveItem"))
		{
			FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Str(0));
			const int32 Index = Args.IsValidIndex(1) ? Args[1].AsInt() : -1;
			if (!O || !O->Items.IsValidIndex(Index)) return SV::MakeBool(false);
			O->Items.RemoveAt(Index);
			F4osSave(*O);
			F4osRefreshAll();
			return SV::MakeBool(true);
		}
		if (Method == TEXT("AddToPlayer"))
		{
			// The outfit's items the player hasn't got, given to them.
			const FCEModMenuState::FF4osOutfit* O = S->FindF4osOutfit(Str(0));
			if (!O || !Self->ChangeCharacterInventory) return SV::MakeBool(false);
			const FFormKey Player = UCEScriptSubsystem::PlayerReference();
			for (const FFormKey& Item : O->Items)
			{
				if (!Self->CountCharacterItem || Self->CountCharacterItem(Player, Item) <= 0) Self->ChangeCharacterInventory(Player, Item, 1);
			}
			return SV::MakeBool(true);
		}
		if (Method == TEXT("LoadExclude"))
		{
			S->F4osExcludeShown = S->F4osExclude;
			return Strings(Names(S->F4osExcludeShown), TEXT("__labels__"));
		}
		if (Method == TEXT("LoadInventory"))
		{
			S->F4osInventoryShown.Reset();
			for (const FFormKey& Item : F4osApparel(Target, false)) if (!S->F4osExclude.Contains(Item)) S->F4osInventoryShown.Add(Item);
			return Strings(Names(S->F4osInventoryShown), TEXT("__labels__"));
		}
		if (Method == TEXT("AddExclude") || Method == TEXT("RemoveExclude"))
		{
			const bool bAdd = Method == TEXT("AddExclude");
			const TArray<FFormKey>& From = bAdd ? S->F4osInventoryShown : S->F4osExcludeShown;
			const FString Label = Str(0);
			const FFormKey* Item = From.FindByPredicate([&](const FFormKey& I) { return F4osName(I) == Label; });
			if (!Item) return SV::MakeBool(false);
			if (bAdd) S->F4osExclude.AddUnique(*Item);
			else S->F4osExclude.Remove(*Item);
			F4osSaveExclude(*S);
			F4osRefreshAll();
			return SV::MakeBool(true);
		}
		if (Method == TEXT("Close"))
		{
			S->F4osLast = Str(0);
			if (Self->CloseMenu) Self->CloseMenu(F4osMenuName);
			return SV();
		}
		if (Method == TEXT("OpenAsCont"))
		{
			// Editing an outfit as a container isn't done: its items are taken off one by one in the menu instead.
			if (Self->ShowNotification) Self->ShowNotification(TEXT("Fallout 4 Outfit System: editing an outfit as a container isn't available."));
			return SV();
		}
		return SV();  // AllowInput, Log: nothing to do (the menu has the keys while open).
	};
	MenuPlugins.Add(TEXT("Fallout4OutfitSystem"), MoveTemp(Plugin));
}
