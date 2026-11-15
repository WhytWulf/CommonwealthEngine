// SPDX-License-Identifier: MIT
#include "CEWorld/CEIdleTree.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

void FCEIdleTree::Build(const FFormDatabase& Database)
{
	Idles.Reset();
	Children.Reset();
	for (const FFormKey& Key : Database.GetFormsOfType(CEData::MakeTag("IDLE")))
	{
		FRecordData Record;
		FString Error;
		FIdleInfo Idle;
		if (Database.Read(Key, Record, Error) && CEData::DecodeIdle(Record, Idle)) Add(Key, Idle);
	}
	Finish();
}

void FCEIdleTree::Add(const FFormKey& Key, const FIdleInfo& Idle)
{
	Idles.Add(Key, Idle);
}

void FCEIdleTree::Finish()
{
	TMap<FFormKey, TArray<FFormKey>> Unordered;
	for (const TPair<FFormKey, FIdleInfo>& Pair : Idles)
	{
		if (!Pair.Value.Parent.IsNull()) Unordered.FindOrAdd(Pair.Value.Parent).Add(Pair.Key);
	}
	Children.Reset();
	for (TPair<FFormKey, TArray<FFormKey>>& Pair : Unordered)
	{
		// Siblings chain by their previous sibling: start from those whose previous isn't among them, follow the chain.
		TArray<FFormKey>& Set = Pair.Value;
		Set.Sort([](const FFormKey& A, const FFormKey& B) { return A.ToString() < B.ToString(); }); // stable start for broken chains
		TMap<FFormKey, FFormKey> Next;
		for (const FFormKey& K : Set) Next.Add(Idles[K].PreviousSibling, K);
		TArray<FFormKey>& Out = Children.Add(Pair.Key);
		TSet<FFormKey> Placed;
		for (const FFormKey& Start : Set)
		{
			const FFormKey& Previous = Idles[Start].PreviousSibling;
			if (!Previous.IsNull() && Set.Contains(Previous)) continue;
			for (FFormKey At = Start; !At.IsNull() && !Placed.Contains(At);)
			{
				Out.Add(At);
				Placed.Add(At);
				const FFormKey* Following = Next.Find(At);
				At = Following ? *Following : FFormKey();
			}
		}
		for (const FFormKey& K : Set)
		{
			if (!Placed.Contains(K)) Out.Add(K); // a loop of siblings: keep them, after the rest
		}
	}
}

bool FCEIdleTree::Pick(const FFormKey& Root, TFunctionRef<bool(const FIdleInfo&)> Passes, FPick& Out) const
{
	const FIdleInfo* RootIdle = Idles.Find(Root);
	return PickUnder(Root, Passes, RootIdle ? RootIdle->Event : FString(), 0, Out);
}

bool FCEIdleTree::PickUnder(const FFormKey& Root, TFunctionRef<bool(const FIdleInfo&)> Passes, const FString& Inherited, int32 Depth, FPick& Out) const
{
	const TArray<FFormKey>* Kids = Children.Find(Root);
	if (!Kids || Depth > 32) return false;
	for (const FFormKey& Key : *Kids)
	{
		const FIdleInfo& Idle = Idles[Key];
		if (!Passes(Idle)) continue;
		const FString& Event = Idle.Event.IsEmpty() ? Inherited : Idle.Event;
		if (Children.Contains(Key) && (Idle.IsParent() || Idle.Event.IsEmpty()))
		{
			if (PickUnder(Key, Passes, Event, Depth + 1, Out)) return true;
			continue;
		}
		if (Event.IsEmpty()) continue; // nothing to play
		Out.Idle = Key;
		Out.Info = &Idle;
		Out.Event = Event;
		return true;
	}
	return false;
}
