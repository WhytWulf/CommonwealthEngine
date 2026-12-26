// SPDX-License-Identifier: MIT
// Garden of Eden's inventory by index ("Nth item": GetNthItemName, EquipNthItem, GetItemIndexesByKeywords...), item
// handles and inventory dumps, from its published declarations. An inventory's items are listed in the order the
// engine keeps them (one entry per item form, as ObjectReference.GetInventoryItems gives them); index n is the n-th.
// - What's done to an item goes through the engine's own functions (RemoveItem, DropObject, EquipItem, AttachMod...),
//   so events and saves follow as they do for those.
// - Names given to an item, equip locks and keywords added to its instance are kept for that holder's item for the
//   session; the item's own name and keywords come from its record and fitted mods.
// - Handles: a number for a holder's item, valid while they still carry it.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ItemRecords.h"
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

	SV GoeInvArray(FName Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		A->Items = MoveTemp(Items);
		if (A->Items.Num() > 128) A->Items.SetNum(128);
		return SV::MakeArray(A);
	}
	FString GoeInvKey(const FFormKey& Holder, const FFormKey& Item) { return Holder.ToString() + TEXT("|") + Item.ToString(); }
}

TArray<FFormKey> UCEScriptSubsystem::GoeItems(const FFormKey& Holder)
{
	TArray<FFormKey> Out;
	if (Holder.IsNull()) return Out;
	if (ListCharacterItems && ListCharacterItems(Holder, Out)) return Out;
	for (const TPair<FFormKey, int32>& I : ReferenceContents(Holder)) if (I.Value > 0) Out.Add(I.Key);
	return Out;
}

int32 UCEScriptSubsystem::GoeItemCount(const FFormKey& Holder, const FFormKey& Item)
{
	if (CountCharacterItem)
	{
		const int32 N = CountCharacterItem(Holder, Item);
		if (N >= 0) return N;
	}
	const int32* N = ReferenceContents(Holder).Find(Item);
	return N ? *N : 0;
}

SV UCEScriptSubsystem::CallNativeOn(FName Class, FName Function, const SV& Self, TArray<SV> Args)
{
	const TSharedPtr<FNativeFunction> Native = VM ? VM->FindNative(Class, Function) : nullptr;
	if (!Native) return SV();
	FNativeCall Inner(*VM);
	Inner.Self = Self.Type == EType::Object ? Self.Object : nullptr;
	Inner.Args = Args;
	(*Native)(Inner);
	return Inner.Result;
}

void UCEScriptSubsystem::RegisterGoeInventoryNatives()
{
	FScriptVM& V = *VM;
	struct FKept
	{
		TMap<FString, FString> Names;
		TSet<FString> Locked;
		TMap<FString, TArray<FFormKey>> AddedKeywords, RemovedKeywords;
		TMap<int32, TPair<FFormKey, FFormKey>> Handles;
		TMap<FString, int32> HandleOf;
		int32 NextHandle = 1;
	};
	TSharedRef<FKept> Kept = MakeShared<FKept>();
	auto Reg = [&V](const TCHAR* Name, FNativeFunction Fn)
	{
		for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, Name, Fn);
	};
	auto Int = [](const FNativeCall& C, int32 i, int32 Default = 0) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default = false) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	// The holder (arg 0) and its item at the index (arg 1).
	auto Nth = [this, Int](const FNativeCall& C, int32 IndexArg = 1) -> TPair<FFormKey, FFormKey>
	{
		const FFormKey Holder = ArgForm(C, 0);
		const TArray<FFormKey> Items = GoeItems(Holder);
		const int32 i = Int(C, IndexArg, -1);
		return { Holder, Items.IsValidIndex(i) ? Items[i] : FFormKey() };
	};
	auto Ref = [this](const FFormKey& K) { return FormValue(K, TEXT("ObjectReference")); };
	auto Hex = [this](const FFormKey& Item, bool bPrefix)
	{
		const int32 Id = FullFormIdOf(FormValue(Item, TEXT("Form")));
		return FString::Printf(TEXT("%s%08X"), bPrefix ? TEXT("0x") : TEXT(""), uint32(Id));
	};
	// The item's record with its mods on.
	auto Info = [this](const FFormKey& Holder, const FFormKey& Item, FItemRecordInfo& Out)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || !CEWorld::ReadItem(*Data, Item, Out)) return false;
		const TArray<FFormKey> Mods = GetItemMods(Holder, Item);
		if (Out.Kind == EItemKind::Weapon) CEWorld::ApplyWeaponMods(*Data, Out, Mods);
		else if (Out.Kind == EItemKind::Apparel) CEWorld::ApplyArmorMods(*Data, Out, Mods);
		return true;
	};
	auto Name = [this, Kept](const FFormKey& Holder, const FFormKey& Item)
	{
		if (const FString* N = Kept->Names.Find(GoeInvKey(Holder, Item))) return *N;
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data ? CEWorld::InstanceName(*Data, Item, GetItemMods(Holder, Item)) : FString();
	};
	auto Keywords = [this, Kept](const FFormKey& Holder, const FFormKey& Item)
	{
		TArray<FFormKey> Out = CarriedItemKeywords ? CarriedItemKeywords(Holder, Item) : TArray<FFormKey>();
		if (Out.IsEmpty()) Out = GetScriptKeywords(Item);
		if (const TArray<FFormKey>* Add = Kept->AddedKeywords.Find(GoeInvKey(Holder, Item))) for (const FFormKey& K : *Add) Out.AddUnique(K);
		if (const TArray<FFormKey>* Remove = Kept->RemovedKeywords.Find(GoeInvKey(Holder, Item))) for (const FFormKey& K : *Remove) Out.Remove(K);
		return Out;
	};
	auto Equipped = [this](const FFormKey& Holder, const FFormKey& Item)
	{
		return CallNativeOn(TEXT("Actor"), TEXT("IsEquipped"), FormValue(Holder, TEXT("Actor")), { FormValue(Item, TEXT("Form")) }).AsBool();
	};
	auto Favourite = [this](const FFormKey& Holder, const FFormKey& Item) { return IsPlayerReference(Holder) && PlayerFavorites && PlayerFavorites().Contains(Item); };
	auto Indexes = [this](const FFormKey& Holder, TFunctionRef<bool(const FFormKey&)> Which)
	{
		TArray<SV> Out;
		const TArray<FFormKey> Items = GoeItems(Holder);
		for (int32 i = 0; i < Items.Num(); ++i) if (Which(Items[i])) Out.Add(SV::MakeInt(i));
		return GoeInvArray(TEXT("Int"), MoveTemp(Out));
	};
	auto Forms = [this](const TArray<FFormKey>& In, FName Type) { TArray<SV> Out; for (const FFormKey& K : In) Out.Add(FormValue(K, Type)); return GoeInvArray(Type, MoveTemp(Out)); };

	// ---------------------------------------------------------------- What is there
	Reg(TEXT("GetInventoryItemCount"), [this](FNativeCall& C) { C.Result = SV::MakeInt(GoeItems(ArgForm(C, 0)).Num()); });
	Reg(TEXT("GetNthItemBaseID"), [this, Nth](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? 0 : FullFormIdOf(FormValue(I.Value, TEXT("Form")))); });
	Reg(TEXT("GetNthItemHexFormID"), [Nth, Hex, Bool](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeString(I.Value.IsNull() ? FString() : Hex(I.Value, Bool(C, 2))); });
	Reg(TEXT("GetNthItemCount"), [this, Nth](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? 0 : GoeItemCount(I.Key, I.Value)); });
	Reg(TEXT("GetNthItemName"), [Nth, Name](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeString(I.Value.IsNull() ? FString() : Name(I.Key, I.Value)); });
	Reg(TEXT("GetNthItemIsEquipped"), [Nth, Equipped](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : Equipped(I.Key, I.Value) ? 1 : 0); });
	Reg(TEXT("GetNthItemIsFavorite"), [Nth, Favourite](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : Favourite(I.Key, I.Value) ? 1 : 0); });
	Reg(TEXT("GetNthItemIsEquipStateLocked"), [Nth, Kept](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : Kept->Locked.Contains(GoeInvKey(I.Key, I.Value)) ? 1 : 0); });
	Reg(TEXT("GetNthItemIsTemporary"), [Nth](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : 0); });
	Reg(TEXT("GetNthItemIsQuestItem"), [this, Nth](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : IsQuestItemCarried(I.Key, I.Value) ? 1 : 0); });
	Reg(TEXT("GetNthQuestItemOwnerQuest"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetNthItemIndexInStack"), [Nth](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : 0); });
	Reg(TEXT("GetNthItemUniqueID"), [Nth](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(0); });
	Reg(TEXT("GetNthItemValue"), [Nth, Info](FNativeCall& C) { const auto I = Nth(C); FItemRecordInfo X; C.Result = SV::MakeInt(!I.Value.IsNull() && Info(I.Key, I.Value, X) ? X.Value : 0); });
	Reg(TEXT("GetNthItemWeight"), [Nth, Info](FNativeCall& C) { const auto I = Nth(C); FItemRecordInfo X; C.Result = SV::MakeFloat(!I.Value.IsNull() && Info(I.Key, I.Value, X) ? X.Weight : 0.f); });
	Reg(TEXT("GetNthItemRefID"), [this, Nth, Hex, Bool](FNativeCall& C)
	{
		// The reference of that item it holds, if it holds one as itself.
		const auto I = Nth(C);
		FString Out;
		if (State && !I.Value.IsNull())
		{
			for (const TPair<FFormKey, FFormKey>& In : State->InContainer)
			{
				if (In.Value == I.Key && ReferenceBase(In.Key) == I.Value) { Out = Hex(In.Key, Bool(C, 2)); break; }
			}
		}
		C.Result = SV::MakeString(Out);
	});
	Reg(TEXT("GetNthItemPersistentPromoters"), [](FNativeCall& C) { C.Result = GoeInvArray(TEXT("String"), {}); });
	Reg(TEXT("LogNthItemMemoryInfo"), [Nth, Name, this](FNativeCall& C)
	{
		const auto I = Nth(C);
		const FString Text = I.Value.IsNull() ? FString() : FString::Printf(TEXT("%s %s x%d"), *I.Value.ToString(), *Name(I.Key, I.Value), GoeItemCount(I.Key, I.Value));
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: GoE item: %s"), *Text);
		C.Result = SV::MakeString(Text);
	});
	Reg(TEXT("HasInstanceData"), [Nth, Info](FNativeCall& C) { const auto I = Nth(C); FItemRecordInfo X; C.Result = SV::MakeBool(!I.Value.IsNull() && Info(I.Key, I.Value, X) && X.IsEquippable()); });

	// ---------------------------------------------------------------- Keywords and mods
	Reg(TEXT("GetNthItemInstanceDataAllKeywords"), [Nth, Keywords, Forms](FNativeCall& C) { const auto I = Nth(C); C.Result = Forms(I.Value.IsNull() ? TArray<FFormKey>() : Keywords(I.Key, I.Value), TEXT("Keyword")); });
	Reg(TEXT("GetNthItemInstanceDataHasKeyword"), [this, Nth, Keywords](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : Keywords(I.Key, I.Value).Contains(ArgForm(C, 2)) ? 1 : 0); });
	Reg(TEXT("AddKeywordToNthItemInstanceData"), [this, Nth, Kept](FNativeCall& C)
	{
		const auto I = Nth(C);
		const FFormKey K = ArgForm(C, 2);
		if (I.Value.IsNull() || K.IsNull()) return;
		Kept->AddedKeywords.FindOrAdd(GoeInvKey(I.Key, I.Value)).AddUnique(K);
		if (TArray<FFormKey>* R = Kept->RemovedKeywords.Find(GoeInvKey(I.Key, I.Value))) R->Remove(K);
	});
	Reg(TEXT("RemoveKeywordFromNthItemInstanceData"), [this, Nth, Kept](FNativeCall& C)
	{
		const auto I = Nth(C);
		const FFormKey K = ArgForm(C, 2);
		if (I.Value.IsNull() || K.IsNull()) return;
		Kept->RemovedKeywords.FindOrAdd(GoeInvKey(I.Key, I.Value)).AddUnique(K);
		if (TArray<FFormKey>* A = Kept->AddedKeywords.Find(GoeInvKey(I.Key, I.Value))) A->Remove(K);
	});
	Reg(TEXT("GetNthItemMods"), [this, Nth, Forms](FNativeCall& C) { const auto I = Nth(C); C.Result = Forms(I.Value.IsNull() ? TArray<FFormKey>() : GetItemMods(I.Key, I.Value), TEXT("ObjectMod")); });
	Reg(TEXT("GetNthItemHasMod"), [this, Nth](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : GetItemMods(I.Key, I.Value).Contains(ArgForm(C, 2)) ? 1 : 0); });
	Reg(TEXT("GetNthItemLegendaryMod"), [this, Nth](FNativeCall& C)
	{
		// The fitted mod in a legendary attach point (its keyword's editor ID names it).
		const auto I = Nth(C);
		C.Result = SV();
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (I.Value.IsNull() || !Data) return;
		for (const FFormKey& M : GetItemMods(I.Key, I.Value))
		{
			FRecordData R;
			FObjectModInfo Mod;
			FRecordData AP;
			if (ReadRecord(M, R) && CEData::DecodeObjectMod(R, Mod) && !Mod.AttachPoint.IsNull() && ReadRecord(Mod.AttachPoint, AP)
				&& AP.GetString(Tag("EDID")).Contains(TEXT("Legendary")))
			{
				C.Result = FormValue(M, TEXT("ObjectMod"));
				return;
			}
		}
	});
	Reg(TEXT("GetNthItemAttachParentKeywords"), [this, Nth, Forms](FNativeCall& C)
	{
		// The item's attach parent slots (APPR), and those its fitted mods open.
		const auto I = Nth(C);
		TArray<FFormKey> Out;
		FRecordData R;
		if (!I.Value.IsNull() && ReadRecord(I.Value, R))
		{
			const TConstArrayView<uint8> Bytes = R.Get(Tag("APPR"));
			for (int32 o = 0; o + 4 <= Bytes.Num(); o += 4) { uint32 Id = 0; FMemory::Memcpy(&Id, Bytes.GetData() + o, 4); if (Id) Out.AddUnique(R.ResolveFormId(Id)); }
			for (const FFormKey& M : GetItemMods(I.Key, I.Value))
			{
				FRecordData MR;
				FObjectModInfo Mod;
				if (ReadRecord(M, MR) && CEData::DecodeObjectMod(MR, Mod)) for (const FFormKey& K : Mod.AttachParentSlots) Out.AddUnique(K);
			}
		}
		C.Result = Forms(Out, TEXT("Keyword"));
	});
	Reg(TEXT("AttachModToNthItem"), [this, Nth](FNativeCall& C)
	{
		const auto I = Nth(C);
		const FFormKey Mod = ArgForm(C, 2);
		C.Result = SV::MakeInt(!I.Value.IsNull() && !Mod.IsNull() && CarriedItemMod && CarriedItemMod(I.Key, I.Value, Mod, true) ? 1 : 0);
	});
	Reg(TEXT("RemoveModFromNthItem"), [this, Nth](FNativeCall& C)
	{
		const auto I = Nth(C);
		const FFormKey Mod = ArgForm(C, 2);
		C.Result = SV::MakeInt(!I.Value.IsNull() && !Mod.IsNull() && CarriedItemMod && CarriedItemMod(I.Key, I.Value, Mod, false) ? 1 : 0);
	});
	Reg(TEXT("GetKeywordItemCount"), [this, Keywords](FNativeCall& C)
	{
		const FFormKey Holder = ArgForm(C, 0), K = ArgForm(C, 1);
		int32 N = 0;
		for (const FFormKey& Item : GoeItems(Holder)) if (Keywords(Holder, Item).Contains(K)) N += GoeItemCount(Holder, Item);
		C.Result = SV::MakeInt(N);
	});

	// ---------------------------------------------------------------- Weapon and apparel stats
	Reg(TEXT("GetNthItemRange"), [this, Nth](FNativeCall& C)
	{
		const auto I = Nth(C);
		const TSharedPtr<const FCEGameData> Data = GameData();
		CEWorld::FCEWeaponUse Use;
		C.Result = SV::MakeFloat(!I.Value.IsNull() && Data && CEWorld::DescribeWeaponUse(*Data, I.Value, Use, GetItemMods(I.Key, I.Value)) ? Use.Info.MaxRange : 0.f);
	});
	Reg(TEXT("GetNthItemRateOfFire"), [this, Nth](FNativeCall& C)
	{
		// Shots a second, as the player fires it.
		const auto I = Nth(C);
		FItemRecordInfo X;
		const TSharedPtr<const FCEGameData> Data = GameData();
		bool bOk = !I.Value.IsNull() && Data && CEWorld::ReadItem(*Data, I.Value, X) && X.Kind == EItemKind::Weapon;
		if (bOk) CEWorld::ApplyWeaponMods(*Data, X, GetItemMods(I.Key, I.Value));
		C.Result = SV::MakeFloat(bOk ? float(1.0 / CEWorld::PlayerShotInterval(X)) : 0.f);
	});
	Reg(TEXT("GetNthItemAccuracy"), [this, Nth](FNativeCall& C)
	{
		// The weapon's accuracy bonus (DNAM).
		const auto I = Nth(C);
		FRecordData R;
		uint8 X = 0;
		C.Result = SV::MakeFloat(!I.Value.IsNull() && ReadRecord(I.Value, R) && R.Type == Tag("WEAP") && R.Read(Tag("DNAM"), 105, X) ? float(X) : 0.f);
	});
	auto TypeList = [this, Nth, Info](const TCHAR* Struct, bool bApparel)
	{
		const FString S = Struct;
		return [this, Nth, Info, S, bApparel](FNativeCall& C)
		{
			const auto I = Nth(C);
			FItemRecordInfo X;
			TArray<SV> Out;
			if (!I.Value.IsNull() && Info(I.Key, I.Value, X) && (X.Kind == EItemKind::Apparel) == bApparel)
			{
				for (const TPair<FFormKey, int32>& T : X.DamageTypes)
				{
					SV E = VM->NewStruct(FName(*S));
					if (SV* M = FScriptVM::StructMember(E, TEXT("damagetype"))) *M = FormValue(T.Key, TEXT("Form"));
					if (SV* M = FScriptVM::StructMember(E, TEXT("value"))) *M = SV::MakeFloat(float(T.Value));
					Out.Add(E);
				}
			}
			C.Result = GoeInvArray(FName(*S), MoveTemp(Out));
		};
	};
	Reg(TEXT("GetNthItemDamageTypes"), TypeList(TEXT("GardenOfEden3#DamageTypeData"), false));
	Reg(TEXT("GetNthItemResistances"), TypeList(TEXT("GardenOfEden3#ResistanceData"), true));
	// Biped slots: bit n is slot 30 + n (ARMO BOD2; with addons, theirs too).
	auto Slots = [this](const FFormKey& Item, bool bAddons)
	{
		FRecordData R;
		uint32 Mask = 0;
		if (!ReadRecord(Item, R)) return Mask;
		R.Read(Tag("BOD2"), 0, Mask);
		if (bAddons && R.Type == Tag("ARMO"))
		{
			for (int32 i = 0; i < R.Count(Tag("MODL")); ++i)
			{
				uint32 Id = 0;
				FRecordData A;
				uint32 AddonMask = 0;
				if (R.Read(Tag("MODL"), 0, Id, i) && Id && ReadRecord(R.ResolveFormId(Id), A) && A.Read(Tag("BOD2"), 0, AddonMask)) Mask |= AddonMask;
			}
		}
		return Mask;
	};
	Reg(TEXT("GetNthItemBipedSlotsValue"), [Nth, Slots](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? 0 : int32(Slots(I.Value, false))); });
	Reg(TEXT("GetNthItemBipedSlots"), [Nth, Slots, Bool](FNativeCall& C)
	{
		const auto I = Nth(C);
		const uint32 Mask = I.Value.IsNull() ? 0 : Slots(I.Value, Bool(C, 2));
		TArray<SV> Out;
		for (int32 b = 0; b < 32; ++b) if (Mask & (1u << b)) Out.Add(SV::MakeInt(30 + b));
		C.Result = GoeInvArray(TEXT("Int"), MoveTemp(Out));
	});
	Reg(TEXT("GetNthItemHasBipedSlot"), [Nth, Slots, Int](FNativeCall& C)
	{
		const auto I = Nth(C);
		const int32 Slot = Int(C, 2) - 30;
		C.Result = SV::MakeInt(I.Value.IsNull() ? -1 : Slot >= 0 && Slot < 32 && (Slots(I.Value, false) & (1u << Slot)) ? 1 : 0);
	});
	Reg(TEXT("GetNthItemsBipedSlotsOverlap"), [this, Slots, Int](FNativeCall& C)
	{
		const TArray<FFormKey> Items = GoeItems(ArgForm(C, 0));
		const int32 A = Int(C, 1, -1), B = Int(C, 2, -1);
		C.Result = SV::MakeInt(Items.IsValidIndex(A) && Items.IsValidIndex(B) ? ((Slots(Items[A], false) & Slots(Items[B], false)) ? 1 : 0) : -1);
	});

	// ---------------------------------------------------------------- Finding items
	Reg(TEXT("GetFavoriteItemIndexes"), [this, Indexes, Favourite](FNativeCall& C) { const FFormKey H = ArgForm(C, 0); C.Result = Indexes(H, [&](const FFormKey& I) { return Favourite(H, I); }); });
	Reg(TEXT("GetQuestItemIndexes"), [this, Indexes](FNativeCall& C) { const FFormKey H = ArgForm(C, 0); C.Result = Indexes(H, [&](const FFormKey& I) { return IsQuestItemCarried(H, I); }); });
	Reg(TEXT("GetItemIndexesByFormID"), [this, Indexes, Int](FNativeCall& C)
	{
		const int32 Id = Int(C, 1);
		C.Result = Indexes(ArgForm(C, 0), [&](const FFormKey& I) { return FullFormIdOf(FormValue(I, TEXT("Form"))) == Id; });
	});
	Reg(TEXT("GetItemIndexesByHexFormID"), [this, Indexes, Str](FNativeCall& C)
	{
		FString H = Str(C, 1);
		if (H.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) H.RightChopInline(2);
		const int32 Id = int32(FCString::Strtoui64(*H, nullptr, 16));
		C.Result = Indexes(ArgForm(C, 0), [&](const FFormKey& I) { return FullFormIdOf(FormValue(I, TEXT("Form"))) == Id; });
	});
	Reg(TEXT("GetItemIndexesByName"), [this, Name, Str, Bool](FNativeCall& C)
	{
		const FFormKey H = ArgForm(C, 0);
		const FString Want = Str(C, 1);
		const bool bExact = Bool(C, 2), bReversed = Bool(C, 3);
		TArray<SV> Out;
		const TArray<FFormKey> Items = GoeItems(H);
		for (int32 i = 0; i < Items.Num(); ++i)
		{
			const FString N = Name(H, Items[i]);
			const bool bMatch = bExact ? N.Equals(Want, ESearchCase::IgnoreCase) : N.Contains(Want);
			if (bMatch != bReversed) Out.Add(SV::MakeInt(i));
		}
		C.Result = GoeInvArray(TEXT("Int"), MoveTemp(Out));
	});
	auto AnyAll = [this](const FNativeCall& C, int32 ListArg, int32 AllArg, TFunctionRef<TArray<FFormKey>(const FFormKey&)> Has)
	{
		TArray<FFormKey> Want;
		if (C.Args.IsValidIndex(ListArg) && C.Args[ListArg].Type == EType::Array && C.Args[ListArg].Array)
		{
			for (const SV& X : C.Args[ListArg].Array->Items) if (X.Type == EType::Object) Want.Add(FormOf(X.Object));
		}
		const bool bAll = C.Args.IsValidIndex(AllArg) && C.Args[AllArg].AsBool();
		TArray<SV> Out;
		const TArray<FFormKey> Items = GoeItems(ArgForm(C, 0));
		for (int32 i = 0; i < Items.Num() && Want.Num(); ++i)
		{
			const TArray<FFormKey> Have = Has(Items[i]);
			int32 N = 0;
			for (const FFormKey& W : Want) if (Have.Contains(W)) ++N;
			if (bAll ? N == Want.Num() : N > 0) Out.Add(SV::MakeInt(i));
		}
		return GoeInvArray(TEXT("Int"), MoveTemp(Out));
	};
	Reg(TEXT("GetItemIndexesByKeywords"), [this, AnyAll, Keywords](FNativeCall& C) { const FFormKey H = ArgForm(C, 0); C.Result = AnyAll(C, 1, 2, [&](const FFormKey& I) { return Keywords(H, I); }); });
	Reg(TEXT("GetItemIndexesByMods"), [this, AnyAll](FNativeCall& C) { const FFormKey H = ArgForm(C, 0); C.Result = AnyAll(C, 1, 2, [&](const FFormKey& I) { return GetItemMods(H, I); }); });
	Reg(TEXT("GetItemIndexesByAttachParentKeywords"), [this, AnyAll](FNativeCall& C)
	{
		C.Result = AnyAll(C, 1, 2, [this](const FFormKey& I)
		{
			TArray<FFormKey> Out;
			FRecordData R;
			if (ReadRecord(I, R))
			{
				const TConstArrayView<uint8> Bytes = R.Get(Tag("APPR"));
				for (int32 o = 0; o + 4 <= Bytes.Num(); o += 4) { uint32 Id = 0; FMemory::Memcpy(&Id, Bytes.GetData() + o, 4); if (Id) Out.Add(R.ResolveFormId(Id)); }
			}
			return Out;
		});
	});
	Reg(TEXT("GetItemIndexesByFormType"), [this, Indexes, Str](FNativeCall& C)
	{
		// A record signature ("WEAP", "ARMO", "ALCH"...).
		const FString Type = Str(C, 1).ToUpper();
		C.Result = Indexes(ArgForm(C, 0), [&](const FFormKey& I)
		{
			const uint32 T = FormType(I);
			FString S;
			for (int32 b = 0; b < 4; ++b) S.AppendChar(TCHAR((T >> (8 * b)) & 0xFF));
			return S == Type;
		});
	});

	// ---------------------------------------------------------------- Doing things with them
	auto ItemValue = [this](const FFormKey& Item) { return FormValue(Item, TEXT("Form")); };
	Reg(TEXT("RemoveNthItem"), [this, Nth, Ref, ItemValue, Int](FNativeCall& C)
	{
		const auto I = Nth(C);
		if (I.Value.IsNull()) { C.Result = SV::MakeBool(false); return; }
		CallNativeOn(TEXT("ObjectReference"), TEXT("RemoveItem"), Ref(I.Key), { ItemValue(I.Value), SV::MakeInt(Int(C, 2, 1)), SV::MakeBool(true), SV() });
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("TransferNthItem"), [this, Nth, Ref, ItemValue, Int](FNativeCall& C)
	{
		const auto I = Nth(C);
		const FFormKey To = ArgForm(C, 2);
		if (I.Value.IsNull() || To.IsNull()) { C.Result = SV::MakeBool(false); return; }
		CallNativeOn(TEXT("ObjectReference"), TEXT("RemoveItem"), Ref(I.Key), { ItemValue(I.Value), SV::MakeInt(Int(C, 3, 1)), SV::MakeBool(true), Ref(To) });
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("CopyNthItem"), [this, Nth, Ref, ItemValue, Int](FNativeCall& C)
	{
		const auto I = Nth(C);
		const FFormKey To = ArgForm(C, 2);
		if (I.Value.IsNull() || To.IsNull()) { C.Result = SV::MakeBool(false); return; }
		CallNativeOn(TEXT("ObjectReference"), TEXT("AddItem"), Ref(To), { ItemValue(I.Value), SV::MakeInt(Int(C, 3, 1)), SV::MakeBool(true) });
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("DropNthItem"), [this, Nth, Ref, ItemValue, Int](FNativeCall& C)
	{
		const auto I = Nth(C);
		C.Result = I.Value.IsNull() ? SV() : CallNativeOn(TEXT("ObjectReference"), TEXT("DropObject"), Ref(I.Key), { ItemValue(I.Value), SV::MakeInt(Int(C, 2, 1)) });
	});
	Reg(TEXT("DropNthItemEx"), [this, Nth, Ref, ItemValue, Int](FNativeCall& C)
	{
		// Dropped, then put at the target.
		const auto I = Nth(C);
		if (I.Value.IsNull()) { C.Result = SV(); return; }
		const SV Dropped = CallNativeOn(TEXT("ObjectReference"), TEXT("DropObject"), Ref(I.Key), { ItemValue(I.Value), SV::MakeInt(Int(C, 3, 1)) });
		const FFormKey At = ArgForm(C, 2);
		if (!At.IsNull() && Dropped.Type == EType::Object) CallNativeOn(TEXT("ObjectReference"), TEXT("MoveTo"), Dropped, { Ref(At), SV::MakeFloat(0.f), SV::MakeFloat(0.f), SV::MakeFloat(0.f), SV::MakeBool(true) });
		C.Result = Dropped;
	});
	Reg(TEXT("EquipNthItem"), [this, Nth, ItemValue, Bool, Kept](FNativeCall& C)
	{
		const auto I = Nth(C);
		if (I.Value.IsNull()) { C.Result = SV::MakeBool(false); return; }
		const bool bLock = Bool(C, 3);
		CallNativeOn(TEXT("Actor"), TEXT("EquipItem"), FormValue(I.Key, TEXT("Actor")), { ItemValue(I.Value), SV::MakeBool(bLock), SV::MakeBool(!Bool(C, 2, true)) });
		if (bLock) Kept->Locked.Add(GoeInvKey(I.Key, I.Value));
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("UnequipNthItem"), [this, Nth, ItemValue, Bool, Kept](FNativeCall& C)
	{
		const auto I = Nth(C);
		if (I.Value.IsNull()) { C.Result = SV::MakeBool(false); return; }
		const FString K = GoeInvKey(I.Key, I.Value);
		if (Kept->Locked.Contains(K) && !Bool(C, 3)) { C.Result = SV::MakeBool(false); return; }
		Kept->Locked.Remove(K);
		CallNativeOn(TEXT("Actor"), TEXT("UnequipItem"), FormValue(I.Key, TEXT("Actor")), { ItemValue(I.Value), SV::MakeBool(false), SV::MakeBool(!Bool(C, 2, true)) });
		C.Result = SV::MakeBool(true);
	});
	Reg(TEXT("SetEquipStateLocked"), [Nth, Bool, Kept](FNativeCall& C)
	{
		const auto I = Nth(C);
		if (I.Value.IsNull()) { C.Result = SV::MakeBool(false); return; }
		if (Bool(C, 2)) Kept->Locked.Add(GoeInvKey(I.Key, I.Value)); else Kept->Locked.Remove(GoeInvKey(I.Key, I.Value));
		C.Result = SV::MakeBool(true);
	});
	auto Rename = [Nth, Str, Kept](FNativeCall& C)
	{
		const auto I = Nth(C);
		if (I.Value.IsNull()) { C.Result = SV::MakeBool(false); return; }
		const FString N = Str(C, 2);
		if (N.IsEmpty()) Kept->Names.Remove(GoeInvKey(I.Key, I.Value)); else Kept->Names.Add(GoeInvKey(I.Key, I.Value), N);
		C.Result = SV::MakeBool(true);
	};
	Reg(TEXT("ChangeNthItemDisplayName"), Rename);
	Reg(TEXT("SetNthItemName"), Rename);
	Reg(TEXT("RemoveNthItemDisplayName"), [Nth, Kept](FNativeCall& C) { const auto I = Nth(C); if (!I.Value.IsNull()) Kept->Names.Remove(GoeInvKey(I.Key, I.Value)); });
	Reg(TEXT("UpdateInventoryItemData"), [Nth](FNativeCall& C) { C.Result = SV::MakeBool(!Nth(C).Value.IsNull()); });
	// A container's contents rolled again from its record (actors keep theirs).
	Reg(TEXT("ResetInventory"), [this](FNativeCall& C)
	{
		const FFormKey Holder = ArgForm(C, 0);
		if (State && !Holder.IsNull() && !(IsLiveActor && IsLiveActor(Holder))) State->Inventories.Remove(Holder);
	});
	Reg(TEXT("DestroyInventoryList"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- Lists and files
	auto Lines = [this, Name, Equipped, Favourite, Kept](const FFormKey& Holder, const FNativeCall* C)
	{
		auto Flag = [C](int32 i, bool Default) { return C && C->Args.IsValidIndex(i) ? C->Args[i].AsBool() : Default; };
		TArray<FString> Out;
		const TArray<FFormKey> Items = GoeItems(Holder);
		for (int32 i = 0; i < Items.Num(); ++i)
		{
			FString L;
			if (Flag(1, true)) L += FString::Printf(TEXT("[%d] "), i);
			L += Name(Holder, Items[i]);
			if (Flag(2, true)) L += FString::Printf(TEXT(" (%d)"), GoeItemCount(Holder, Items[i]));
			if (Flag(3, true) && Equipped(Holder, Items[i])) L += TEXT(" [E]");
			if (Flag(4, true) && Favourite(Holder, Items[i])) L += TEXT(" [F]");
			if (Flag(6, true) && Kept->Locked.Contains(GoeInvKey(Holder, Items[i]))) L += TEXT(" [L]");
			if (Flag(7, true) && IsQuestItemCarried(Holder, Items[i])) L += TEXT(" [Q]");
			Out.Add(L);
		}
		return Out;
	};
	Reg(TEXT("PrintInventoryItems"), [this, Lines](FNativeCall& C)
	{
		TArray<SV> Out;
		for (const FString& L : Lines(ArgForm(C, 0), &C)) Out.Add(SV::MakeString(L));
		C.Result = GoeInvArray(TEXT("String"), MoveTemp(Out));
	});
	// Files go under the setup's saved data (GameFiles/Data), never the game's own folder.
	auto WriteLines = [](const FString& Name, const TArray<FString>& Lines)
	{
		FString Rel = FPaths::GetCleanFilename(Name);
		if (Rel.IsEmpty()) return false;
		if (FPaths::GetExtension(Rel).IsEmpty()) Rel += TEXT(".txt");
		const FString Path = FPaths::Combine(FCEGameData::SavedDir(), TEXT("GameFiles"), TEXT("Data"), TEXT("GardenOfEden"), Rel);
		return FFileHelper::SaveStringArrayToFile(Lines, *Path);
	};
	Reg(TEXT("ExportInventory"), [this, Lines, WriteLines, Str](FNativeCall& C) { C.Result = SV::MakeBool(WriteLines(Str(C, 1), Lines(ArgForm(C, 0), nullptr))); });

	// ---------------------------------------------------------------- Handles
	auto HandleFor = [Kept](const FFormKey& Holder, const FFormKey& Item)
	{
		const FString K = GoeInvKey(Holder, Item);
		if (const int32* H = Kept->HandleOf.Find(K)) return *H;
		const int32 H = Kept->NextHandle++;
		Kept->HandleOf.Add(K, H);
		Kept->Handles.Add(H, { Holder, Item });
		return H;
	};
	Reg(TEXT("GetNthItemHandle"), [Nth, HandleFor](FNativeCall& C) { const auto I = Nth(C); C.Result = SV::MakeInt(I.Value.IsNull() ? 0 : HandleFor(I.Key, I.Value)); });
	Reg(TEXT("GetItemHandles"), [this, HandleFor](FNativeCall& C)
	{
		const FFormKey H = ArgForm(C, 0);
		TArray<SV> Out;
		for (const FFormKey& I : GoeItems(H)) Out.Add(SV::MakeInt(HandleFor(H, I)));
		C.Result = GoeInvArray(TEXT("Int"), MoveTemp(Out));
	});
	Reg(TEXT("IsItemHandleValid"), [this, Kept, Int](FNativeCall& C)
	{
		const TPair<FFormKey, FFormKey>* P = Kept->Handles.Find(Int(C, 0));
		C.Result = SV::MakeBool(P && GoeItemCount(P->Key, P->Value) > 0);
	});
	Reg(TEXT("GetItemByHandle"), [this, Kept, Int, Ref](FNativeCall& C)
	{
		SV S = VM->NewStruct(TEXT("GardenOfEden3#InventoryItemHandle"));
		if (const TPair<FFormKey, FFormKey>* P = Kept->Handles.Find(Int(C, 0)))
		{
			const int32 Index = GoeItems(P->Key).IndexOfByKey(P->Value);
			if (SV* M = FScriptVM::StructMember(S, TEXT("itemindex"))) *M = SV::MakeInt(Index);
			if (SV* M = FScriptVM::StructMember(S, TEXT("owner"))) *M = Index >= 0 ? Ref(P->Key) : SV();
		}
		C.Result = S;
	});
	Reg(TEXT("DumpItemHandles"), [Kept, WriteLines, Str](FNativeCall& C)
	{
		TArray<FString> Out;
		for (const TPair<int32, TPair<FFormKey, FFormKey>>& H : Kept->Handles) Out.Add(FString::Printf(TEXT("%d %s %s"), H.Key, *H.Value.Key.ToString(), *H.Value.Value.ToString()));
		C.Result = SV::MakeBool(WriteLines(Str(C, 0), Out));
	});
}
