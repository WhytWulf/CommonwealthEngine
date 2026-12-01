// SPDX-License-Identifier: MIT
// Editing a record's fields in place (RobCo Patcher, Spell Perk Item Distributor).
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/RecordData.h"

/** A record's fields as an editable list; Commit writes them back (only if something changed). */
struct FRecordEdit
{
	FRecordData& R;
	TArray<TPair<uint32, TArray<uint8>>> Fields;
	bool bChanged = false;

	explicit FRecordEdit(FRecordData& In) : R(In)
	{
		for (const FRecordData::FField& F : R.Fields)
		{
			Fields.Emplace(F.Tag, TArray<uint8>(R.Data.GetData() + F.Offset, F.Size));
		}
	}

	int32 Find(uint32 Tag) const
	{
		return Fields.IndexOfByPredicate([Tag](const TPair<uint32, TArray<uint8>>& F) { return F.Key == Tag; });
	}
	int32 Num(uint32 Tag) const
	{
		int32 N = 0;
		for (const auto& F : Fields) N += F.Key == Tag;
		return N;
	}
	/** Where a new field of a repeated kind goes: after the last one (and the extra data following it). */
	int32 InsertAfterLast(uint32 Tag, uint32 Extra = 0) const
	{
		int32 At = INDEX_NONE;
		for (int32 i = 0; i < Fields.Num(); ++i) if (Fields[i].Key == Tag) At = i;
		if (At == INDEX_NONE) return Fields.Num();
		++At;
		while (Extra && At < Fields.Num() && Fields[At].Key == Extra) ++At;
		return At;
	}

	/** A form as a form ID inside this record. A plugin the record's file doesn't list as a master is listed after
	 *  the file itself (which is listed too, so its own IDs keep meaning it). 0 if the list is full. */
	uint32 Encode(const FFormKey& Key)
	{
		int32 Index = R.Masters.IndexOfByKey(Key.Plugin);
		if (Index == INDEX_NONE && Key.Plugin == R.Plugin) Index = R.Masters.Num();
		if (Index == INDEX_NONE)
		{
			if (!R.Masters.Contains(R.Plugin)) R.Masters.Add(R.Plugin);
			Index = R.Masters.Add(Key.Plugin);
		}
		return Index < 0xFF ? (uint32(Index) << 24) | (Key.LocalId & 0xFFFFFF) : 0;
	}
	FFormKey Decode(uint32 Raw) const { return R.ResolveFormId(Raw); }

	static uint32 U32(const TArray<uint8>& B, int32 At) { uint32 V = 0; if (At >= 0 && At + 4 <= B.Num()) FMemory::Memcpy(&V, B.GetData() + At, 4); return V; }
	template <typename T>
	bool Set(uint32 Tag, int32 Offset, const T& Value)
	{
		const int32 I = Find(Tag);
		if (I == INDEX_NONE || Offset + int32(sizeof(T)) > Fields[I].Value.Num()) return false;
		FMemory::Memcpy(Fields[I].Value.GetData() + Offset, &Value, sizeof(T));
		bChanged = true;
		return true;
	}
	template <typename T>
	bool Get(uint32 Tag, int32 Offset, T& Out) const
	{
		const int32 I = Find(Tag);
		if (I == INDEX_NONE || Offset + int32(sizeof(T)) > Fields[I].Value.Num()) return false;
		FMemory::Memcpy(&Out, Fields[I].Value.GetData() + Offset, sizeof(T));
		return true;
	}
	/** A count field kept in step with the fields it counts (added before the first of them if missing). */
	void SetCount(uint32 CountTag, uint32 Tag, int32 Bytes)
	{
		const uint32 N = uint32(Num(Tag));
		TArray<uint8> Value;
		Value.SetNumZeroed(Bytes);
		FMemory::Memcpy(Value.GetData(), &N, FMath::Min(Bytes, 4));
		const int32 I = Find(CountTag);
		if (I != INDEX_NONE) Fields[I].Value = MoveTemp(Value);
		else
		{
			const int32 First = Find(Tag);
			Fields.Insert(TPair<uint32, TArray<uint8>>(CountTag, MoveTemp(Value)), First == INDEX_NONE ? Fields.Num() : First);
		}
	}

	/** Form IDs packed in one field (KWDA, APPR), with an optional count field (KSIZ). */
	template <typename TEntry>
	void AddToFormArray(uint32 Tag, uint32 CountTag, const TArray<TEntry>& Add)
	{
		int32 I = Find(Tag);
		TSet<FFormKey> Have;
		if (I != INDEX_NONE)
		{
			for (int32 At = 0; At + 4 <= Fields[I].Value.Num(); At += 4) Have.Add(Decode(U32(Fields[I].Value, At)));
		}
		TArray<uint8> Extra;
		for (const TEntry& E : Add)
		{
			if (Have.Contains(E.Form)) continue;
			const uint32 Id = Encode(E.Form);
			if (!Id) continue;
			Have.Add(E.Form);
			Extra.Append(reinterpret_cast<const uint8*>(&Id), 4);
		}
		if (Extra.IsEmpty()) return;
		if (I == INDEX_NONE)
		{
			I = Fields.Num();
			if (CountTag)
			{
				const int32 C = Find(CountTag);
				if (C != INDEX_NONE) I = C + 1;
			}
			Fields.Insert(TPair<uint32, TArray<uint8>>(Tag, TArray<uint8>()), I);
		}
		Fields[I].Value.Append(Extra);
		bChanged = true;
		if (CountTag)
		{
			const uint32 N = uint32(Fields[I].Value.Num() / 4);
			const int32 C = Find(CountTag);
			TArray<uint8> Value(reinterpret_cast<const uint8*>(&N), 4);
			if (C != INDEX_NONE) Fields[C].Value = Value;
			else Fields.Insert(TPair<uint32, TArray<uint8>>(CountTag, Value), I);
		}
	}

	/** One form ID per field (SPLO, LNAM), skipping ones already there. */
	template <typename TEntry>
	void AddFormFields(uint32 Tag, uint32 CountTag, const TArray<TEntry>& Add)
	{
		TSet<FFormKey> Have;
		for (const auto& F : Fields) if (F.Key == Tag) Have.Add(Decode(U32(F.Value, 0)));
		bool bAdded = false;
		for (const TEntry& E : Add)
		{
			if (Have.Contains(E.Form)) continue;
			const uint32 Id = Encode(E.Form);
			if (!Id) continue;
			Have.Add(E.Form);
			Fields.Insert(TPair<uint32, TArray<uint8>>(Tag, TArray<uint8>(reinterpret_cast<const uint8*>(&Id), 4)), InsertAfterLast(Tag));
			bAdded = true;
		}
		if (!bAdded) return;
		bChanged = true;
		if (CountTag) SetCount(CountTag, Tag, 4);
	}

	void Commit()
	{
		if (!bChanged) return;
		TArray<uint8> Data;
		for (const auto& F : Fields) FRecordData::AppendField(Data, F.Key, F.Value);
		R.Data = MoveTemp(Data);
		FString Error;
		R.ParseFields(Error);
	}
};
