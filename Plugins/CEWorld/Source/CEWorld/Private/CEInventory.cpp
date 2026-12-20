// SPDX-License-Identifier: MIT
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEItemEdit.h"
#include <atomic>
#include "CEWorld/CEGameData.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/NamingRules.h"
#include "Misc/ScopeLock.h"
#include "HAL/IConsoleManager.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

int32 CEWorld::AddToInventory(TArray<FCEInventoryItem>& Items, const FFormKey& Item, int32 Count)
{
	if (Item.IsNull() || Count <= 0) return InventoryCount(Items, Item);
	const FCEFormRef Ref(Item);
	for (FCEInventoryItem& Entry : Items)
	{
		if (Entry.Item == Ref) return Entry.Count += Count;
	}
	Items.Add({ Ref, Count });
	return Count;
}

int32 CEWorld::RemoveFromInventory(TArray<FCEInventoryItem>& Items, const FFormKey& Item, int32 Count)
{
	const FCEFormRef Ref(Item);
	for (int32 i = 0; i < Items.Num(); ++i)
	{
		if (!(Items[i].Item == Ref)) continue;
		const int32 Taken = FMath::Clamp(Count, 0, Items[i].Count);
		Items[i].Count -= Taken;
		if (Items[i].Count <= 0) Items.RemoveAt(i);
		return Taken;
	}
	return 0;
}

int32 CEWorld::InventoryCount(const TArray<FCEInventoryItem>& Items, const FFormKey& Item)
{
	const FCEFormRef Ref(Item);
	const FCEInventoryItem* Found = Items.FindByPredicate([&](const FCEInventoryItem& E) { return E.Item == Ref; });
	return Found ? Found->Count : 0;
}

TArray<FCEFormRef> CEWorld::WearApparel(TArray<FCEFormRef>& Worn, const FFormKey& Item, TFunctionRef<uint32(const FFormKey&)> SlotsOf)
{
	TArray<FCEFormRef> Off;
	const FCEFormRef Ref(Item);
	if (Worn.Contains(Ref)) return Off;
	const uint32 Slots = SlotsOf(Item);
	for (int32 i = 0; i < Worn.Num(); ++i)
	{
		if (Slots & SlotsOf(Worn[i].ToKey()))
		{
			Off.Add(Worn[i]);
			Worn.RemoveAt(i--);
		}
	}
	Worn.Add(Ref);
	return Off;
}

namespace
{
	// The base forms' script edits (plain data, read from any thread that reads items).
	FRWLock BaseEditsLock;
	TMap<FFormKey, FCEItemEdit> BaseEdits;
	std::atomic<int32> BaseEditsRevision{ 0 };
}

void CEWorld::SetBaseItemEdits(const TMap<FFormKey, FCEItemEdit>& Edits)
{
	FWriteScopeLock Lock(BaseEditsLock);
	BaseEdits = Edits;
	++BaseEditsRevision;
}

bool CEWorld::ApplyBaseItemEdit(const FFormKey& Item, FItemRecordInfo& Info)
{
	FReadScopeLock Lock(BaseEditsLock);
	const FCEItemEdit* Edit = BaseEdits.Find(Item);
	if (!Edit) return false;
	Edit->ApplyTo(Info);
	return true;
}

int32 CEWorld::GetBaseItemEditRevision() { return BaseEditsRevision.load(); }

bool CEWorld::ReadItem(const FCEGameData& Data, const FFormKey& Item, FItemRecordInfo& Out)
{
	FRecordData Record;
	FString Error;
	if (Item.IsNull() || !Data.GetDatabase().Read(Item, Record, Error) || !CEData::DecodeItem(Record, Out)) return false;
	if (BaseEditsRevision.load()) ApplyBaseItemEdit(Item, Out);
	return true;
}

TArray<FCEInventoryItem> CEWorld::StartingInventory(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed, int32 Level)
{
	const FFormKey Source = CEWorld::ResolveNpc(Data, Npc, FNpcInfo::UseInventory, Seed, FMath::Max(1, Level));
	TArray<FCEInventoryItem> Items = Source.IsNull() ? TArray<FCEInventoryItem>() : RollInventory(Data, Source, Seed, Level);
	for (const FCEInventoryItem& Part : BuiltInItems(Data, Npc, Seed, Level)) AddToInventory(Items, Part.Item.ToKey(), Part.Count);
	return Items;
}

TArray<FCEInventoryItem> CEWorld::BuiltInItems(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed, int32 Level)
{
	TArray<FCEInventoryItem> Items;
	// A robot's parts (its object template's mods, as its body is built from) carry what they add to the actor: an arm
	// its weapon (a Mr. Handy's saw, pincer and flamer). NPC_ mod property 1 is the inventory; 2 = add.
	FRecordData Record;
	FString Error;
	FNpcInfo Info;
	const FFormKey Traits = CEWorld::ResolveNpc(Data, Npc, FNpcInfo::UseTraits, Seed, FMath::Max(1, Level));
	if (!Traits.IsNull() && Data.GetDatabase().Read(Traits, Record, Error) && CEData::DecodeNpc(Record, Info))
	{
		for (const FFormKey& Mod : Info.TemplateMods)
		{
			FRecordData ModRecord;
			FObjectModInfo ModInfo;
			if (!Data.GetDatabase().Read(Mod, ModRecord, Error) || !CEData::DecodeObjectMod(ModRecord, ModInfo)) continue;
			for (const FObjectModInfo::FProperty& P : ModInfo.Properties)
			{
				if (P.Property != 1 || P.ValueType != 4 || P.Function != 2 || P.Form.IsNull()) continue;
				TArray<FCEInventoryItem> Given = RollInventoryEntry(Data, P.Form, FMath::Max<int32>(1, int32(P.Value2)), Seed, Level);
				for (const FCEInventoryItem& G : Given) AddToInventory(Items, G.Item.ToKey(), G.Count);
			}
		}
	}
	return Items;
}

TArray<FCEInventoryItem> CEWorld::RollInventory(const FCEGameData& Data, const FFormKey& Form, uint32 Seed, int32 Level)
{
	FRecordData Record;
	FString Error;
	if (Form.IsNull() || !Data.GetDatabase().Read(Form, Record, Error)) return TArray<FCEInventoryItem>();
	TArray<FInventoryEntry> Entries;
	CEData::DecodeInventory(Record, Entries);
	return RollEntries(Data, Entries, Seed, Level);
}

TArray<FCEInventoryItem> CEWorld::RollInventoryEntry(const FCEGameData& Data, const FFormKey& Item, int32 Count, uint32 Seed, int32 Level)
{
	FInventoryEntry Entry;
	Entry.Item = Item;
	Entry.Count = Count;
	return RollEntries(Data, { Entry }, Seed, Level);
}

TArray<FCEInventoryItem> CEWorld::RollEntries(const FCEGameData& Data, const TArray<FInventoryEntry>& Entries, uint32 Seed, int32 Level)
{
	TArray<FCEInventoryItem> Items;
	uint32 Pick = Seed * 2654435761u + 1;
	auto Roll = [&Pick](uint32 Range) { Pick = Pick * 1103515245u + 12345u; return (Pick >> 8) % FMath::Max(Range, 1u); };
	TFunction<void(const FFormKey&, int32, int32)> Add = [&](const FFormKey& Item, int32 Count, int32 Depth)
	{
		FRecordData R;
		FString E;
		if (Depth > 6 || Count <= 0 || !Data.GetDatabase().Read(Item, R, E)) return;
		if (R.Type == CEData::MakeTag("LVLI"))
		{
			FLeveledList List;
			if (!CEData::DecodeLeveledList(R, List) || List.Entries.IsEmpty()) return;
			// The list's chance of nothing, then each entry's own.
			if (List.ChanceNone > 0 && Roll(100) < List.ChanceNone) return;
			auto Give = [&](const FLeveledList::FEntry& Entry)
			{
				if (Entry.ChanceNone > 0 && Roll(100) < Entry.ChanceNone) return;
				Add(Entry.Form, Count * Entry.Count, Depth + 1);
			};
			if (List.Flags & 0x4)
			{
				for (const FLeveledList::FEntry& Entry : List.Entries) Give(Entry);
				return;
			}
			// By level (the game's pick: entries up to it; none: nothing). No level known: the lowest entries.
			const TArray<const FLeveledList::FEntry*> Choices = List.Eligible(Level > 0 ? Level : 0, Level <= 0);
			if (Choices.IsEmpty()) return;
			Give(*Choices[int32(Roll(uint32(Choices.Num())))]);
			return;
		}
		if (CEData::IsItemType(R.Type)) AddToInventory(Items, Item, Count);
	};
	for (const FInventoryEntry& Entry : Entries) Add(Entry.Item, Entry.Count, 0);
	return Items;
}

bool CEWorld::DescribeWeaponUse(const FCEGameData& Data, const FFormKey& Weapon, FCEWeaponUse& Out, TConstArrayView<FFormKey> Attached)
{
	Out = FCEWeaponUse();
	if (!ReadItem(Data, Weapon, Out.Info) || Out.Info.Kind != EItemKind::Weapon) return false;
	ApplyWeaponMods(Data, Out.Info, Attached);
	Out.Weapon = Weapon;
	Out.Damage = float(Out.Info.TotalDamage());
	Out.Capacity = Out.Info.Capacity;
	Out.bRanged = Out.Info.Animation == EWeaponAnimation::Gun || Out.Info.Animation == EWeaponAnimation::Bow;
	Out.bThrown = Out.Info.Animation == EWeaponAnimation::Grenade;
	if (!Out.bRanged && !Out.bThrown) return true;
	// The round's projectile (the weapon's own, else its ammo's): how far it goes, whether it's a flame, what it sets off.
	FItemRecordInfo Ammo;
	FRecordData Record;
	FString Error;
	FProjectileInfo Projectile;
	FFormKey ProjectileForm = Out.Info.Projectile;
	if (ProjectileForm.IsNull() && ReadItem(Data, Out.Info.Ammo, Ammo)) ProjectileForm = Ammo.Projectile;
	if (!ProjectileForm.IsNull() && Data.GetDatabase().Read(ProjectileForm, Record, Error) && CEData::DecodeProjectile(Record, Projectile))
	{
		Out.Explosion = Projectile.Explosion;
		Out.Fuse = Projectile.Fuse();
		Out.bFlame = (Projectile.Type & (FProjectileInfo::Flame | FProjectileInfo::Cone)) != 0;
		Out.Range = Projectile.Range * UnitsToCm;
		// (Bullets are "missiles" too, but fast: those are there at once.)
		Out.bFlies = Out.bThrown || (!Out.bFlame && (Projectile.Type & (FProjectileInfo::Missile | FProjectileInfo::Lobber | FProjectileInfo::Arrow)) != 0
			&& (Projectile.Speed * UnitsToCm < 12000.0 || !Projectile.Explosion.IsNull()));
		Out.Speed = FMath::Max(300.0, double(Projectile.Speed) * UnitsToCm);
		Out.Gravity = FMath::Max(0.f, Projectile.Gravity) * 980.0;
		Out.ProjectileModel = Projectile.Model;
	}
	if (Out.Range <= 0.0) Out.Range = (Out.Info.MaxRange > 0.f ? Out.Info.MaxRange : 4000.f) * UnitsToCm;
	// As NPCs fire: an automatic in quick succession, others at the weapon's own pace (its attack delay) or a little slower.
	const double Speed = FMath::Max(Out.Info.Speed, 0.2f);
	Out.ShotInterval = Out.bFlame ? 0.1 : Out.Info.IsAutomatic() ? 0.11 / Speed : FMath::Max(0.35, double(Out.Info.AttackDelay) * 1.6) / Speed;
	return true;
}

namespace
{
	TAutoConsoleVariable<bool> CVarInstanceNames(TEXT("ce.Items.InstanceNames"), true, TEXT("Weapons and apparel are named by their instance naming rules (INNR) with their mods on."));

	/** A naming rules record as names: per ruleset, its names by index with their texts read. */
	struct FReadRules
	{
		struct FName { FString Text; TArray<FFormKey> Keywords; bool bProperty = false; };
		TArray<TArray<FName>> Rulesets;
	};

	TSharedPtr<const FReadRules> ReadRules(const FCEGameData& Data, const FFormKey& Rules)
	{
		static FCriticalSection Lock;
		static TMap<TPair<const FCEGameData*, FFormKey>, TSharedPtr<const FReadRules>> Cache;
		const TPair<const FCEGameData*, FFormKey> Key(&Data, Rules);
		{
			FScopeLock Guard(&Lock);
			if (const TSharedPtr<const FReadRules>* Found = Cache.Find(Key)) return *Found;
		}
		TSharedPtr<FReadRules> Out;
		FRecordData R;
		FString Error;
		FNamingRules Info;
		if (Data.GetDatabase().Read(Rules, R, Error) && CEData::DecodeNamingRules(R, Info))
		{
			Out = MakeShared<FReadRules>();
			for (FNamingRules::FRuleset& Set : Info.Rulesets)
			{
				Set.Names.StableSort([](const FNamingRules::FName& A, const FNamingRules::FName& B) { return A.Index < B.Index; });
				TArray<FReadRules::FName>& Names = Out->Rulesets.AddDefaulted_GetRef();
				for (const FNamingRules::FName& N : Set.Names) Names.Add({ Data.GetFieldText(R, N.TextField), N.Keywords, N.bHasProperty });
			}
		}
		FScopeLock Guard(&Lock);
		Cache.Add(Key, Out);
		return Out;
	}
}

FString CEWorld::InstanceName(const FCEGameData& Data, const FFormKey& Item, TConstArrayView<FFormKey> Attached)
{
	const FString Own = Data.GetDisplayName(Item);
	FItemRecordInfo Info;
	if (!CVarInstanceNames.GetValueOnAnyThread() || !ReadItem(Data, Item, Info) || Info.NamingRules.IsNull()) return Own;
	if (Info.Kind == EItemKind::Weapon) ApplyWeaponMods(Data, Info, Attached);
	else if (Info.Kind == EItemKind::Apparel) ApplyArmorMods(Data, Info, Attached);
	else return Own;
	const TSharedPtr<const FReadRules> Rules = ReadRules(Data, Info.NamingRules);
	if (!Rules) return Own;
	const TSet<FFormKey> Has(Info.Keywords);
	TArray<FString> Parts;
	for (const TArray<FReadRules::FName>& Names : Rules->Rulesets)
	{
		for (const FReadRules::FName& N : Names)
		{
			// (Property tests aren't read yet: a name with one isn't taken.)
			if (N.bProperty || N.Keywords.ContainsByPredicate([&](const FFormKey& K) { return !Has.Contains(K); })) continue;
			FString Text = N.Text.Replace(TEXT("*"), *Own).TrimStartAndEnd();
			// (A sorting tag the item's own name already starts with, as sorter patches put in names too, isn't doubled.)
			const bool bHadTag = Text.StartsWith(TEXT("[")) && !N.Text.Contains(TEXT("*")) && Own.Contains(Text);
			if (!Text.IsEmpty() && !bHadTag) Parts.Add(MoveTemp(Text));
			break;
		}
	}
	return Parts.IsEmpty() ? Own : FString::Join(Parts, TEXT(" "));
}
