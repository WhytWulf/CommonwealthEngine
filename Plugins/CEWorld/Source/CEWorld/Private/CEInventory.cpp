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
	TArray<FCEInventoryItem> Items;
	const FFormKey Source = CEWorld::ResolveNpc(Data, Npc, FNpcInfo::UseInventory, Seed);
	FRecordData Record;
	FString Error;
	if (Source.IsNull() || !Data.GetDatabase().Read(Source, Record, Error)) return Items;
	TArray<FInventoryEntry> Entries;
	CEData::DecodeInventory(Record, Entries);
	uint32 Pick = Seed * 2654435761u + 1;
	TFunction<void(const FFormKey&, int32, int32)> Add = [&](const FFormKey& Form, int32 Count, int32 Depth)
	{
		FRecordData R;
		FString E;
		if (Depth > 6 || !Data.GetDatabase().Read(Form, R, E)) return;
		if (R.Type == CEData::MakeTag("LVLI"))
		{
			FLeveledList List;
			if (!CEData::DecodeLeveledList(R, List) || List.Entries.IsEmpty()) return;
			if (List.Flags & 0x4)
			{
				for (const FLeveledList::FEntry& Entry : List.Entries) Add(Entry.Form, Count * Entry.Count, Depth + 1);
				return;
			}
			// Level 1: entries at the lowest level there is (as actors' looks pick).
			uint16 Lowest = MAX_uint16;
			for (const FLeveledList::FEntry& Entry : List.Entries) Lowest = FMath::Min(Lowest, Entry.Level);
			TArray<const FLeveledList::FEntry*> Choices;
			for (const FLeveledList::FEntry& Entry : List.Entries) if (Entry.Level <= FMath::Max<uint16>(1, Lowest)) Choices.Add(&Entry);
			if (Choices.IsEmpty()) return;
			const FLeveledList::FEntry* Chosen = Choices[int32(Pick % uint32(Choices.Num()))];
			Pick = Pick * 1103515245u + 12345u;
			Add(Chosen->Form, Count * Chosen->Count, Depth + 1);
			return;
		}
		if (CEData::IsItemType(R.Type)) AddToInventory(Items, Form, Count);
	};
	for (const FInventoryEntry& Entry : Entries) Add(Entry.Item, Entry.Count, 0);
	return Items;
}
