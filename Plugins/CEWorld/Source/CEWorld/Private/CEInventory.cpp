// SPDX-License-Identifier: MIT
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEGameData.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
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

bool CEWorld::ReadItem(const FCEGameData& Data, const FFormKey& Item, FItemRecordInfo& Out)
{
	FRecordData Record;
	FString Error;
	return !Item.IsNull() && Data.GetDatabase().Read(Item, Record, Error) && CEData::DecodeItem(Record, Out);
}

TArray<FCEInventoryItem> CEWorld::StartingInventory(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed)
{
	const FFormKey Source = CEWorld::ResolveNpc(Data, Npc, FNpcInfo::UseInventory, Seed);
	return Source.IsNull() ? TArray<FCEInventoryItem>() : RollInventory(Data, Source, Seed);
}

TArray<FCEInventoryItem> CEWorld::RollInventory(const FCEGameData& Data, const FFormKey& Form, uint32 Seed)
{
	TArray<FCEInventoryItem> Items;
	FRecordData Record;
	FString Error;
	if (Form.IsNull() || !Data.GetDatabase().Read(Form, Record, Error)) return Items;
	TArray<FInventoryEntry> Entries;
	CEData::DecodeInventory(Record, Entries);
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
			// Level 1: entries at the lowest level there is (as actors' looks pick).
			uint16 Lowest = MAX_uint16;
			for (const FLeveledList::FEntry& Entry : List.Entries) Lowest = FMath::Min(Lowest, Entry.Level);
			TArray<const FLeveledList::FEntry*> Choices;
			for (const FLeveledList::FEntry& Entry : List.Entries) if (Entry.Level <= FMath::Max<uint16>(1, Lowest)) Choices.Add(&Entry);
			if (Choices.IsEmpty()) return;
			Give(*Choices[int32(Roll(uint32(Choices.Num())))]);
			return;
		}
		if (CEData::IsItemType(R.Type)) AddToInventory(Items, Item, Count);
	};
	for (const FInventoryEntry& Entry : Entries) Add(Entry.Item, Entry.Count, 0);
	return Items;
}
