// SPDX-License-Identifier: MIT
#include "CEScriptIndexes.h"

#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "Async/ParallelFor.h"

namespace
{
	using CEData::MakeTag;

	void AddForms(const FRecordData& R, uint32 Field, TArray<FFormKey>& Into)
	{
		const TConstArrayView<uint8> B = R.Get(Field);
		for (int32 o = 0; o + 4 <= B.Num(); o += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, B.GetData() + o, 4);
			if (Id) Into.AddUnique(R.ResolveFormId(Id));
		}
	}
}

void FCEScriptIndexes::Build(const FFormDatabase& Db, FCEScriptIndexes& Out)
{
	const double Start = FPlatformTime::Seconds();
	// Every persistent reference and every placed actor, each read once. (Records are read and let go: what's kept is
	// form keys, a few MB for a big load order.)
	Out.PersistentReferences = Db.GetAllPersistentReferences();
	TArray<FFormKey> Refs = Out.PersistentReferences;
	const int32 NumPersistent = Refs.Num();
	{
		const TSet<FFormKey> Persistent(Out.PersistentReferences);
		for (const FFormKey& A : Db.GetFormsOfType(MakeTag("ACHR"))) if (!Persistent.Contains(A)) Refs.Add(A);
	}
	struct FRef
	{
		FFormKey Name, Base;
		bool bRead = false, bActor = false, bDeleted = false;
		TArray<FFormKey, TInlineAllocator<2>> Links;
	};
	TArray<FRef> Info;
	Info.SetNum(Refs.Num());
	ParallelFor(Refs.Num(), [&](int32 i)
	{
		FRecordData R;
		FString E;
		if (!Db.Read(Refs[i], R, E)) return;
		FRef& F = Info[i];
		F.bRead = true;
		F.bDeleted = R.IsDeleted();
		F.bActor = R.Type == MakeTag("ACHR");
		F.Name = R.GetFormKey(MakeTag("NAME"));
		F.Base = R.BaseOverride.IsNull() ? F.Name : R.BaseOverride;
		for (int32 j = 0; j < R.Count(MakeTag("XLKR")); ++j)
		{
			uint32 Target = 0;
			if (R.Read(MakeTag("XLKR"), 4, Target, j) && Target) F.Links.Add(R.ResolveFormId(Target));
		}
	}, EParallelForFlags::BackgroundPriority);
	for (int32 i = 0; i < Refs.Num(); ++i)
	{
		const FRef& F = Info[i];
		if (!F.bRead) continue;
		if (F.bActor && !F.bDeleted && !F.Name.IsNull()) Out.ActorsByBase.FindOrAdd(F.Name).Add(Refs[i]);
		if (i >= NumPersistent) continue;
		if (!F.Base.IsNull()) Out.PersistentByBase.FindOrAdd(F.Base).Add(Refs[i]);
		if (F.bActor) Out.PersistentActors.Add(Refs[i]);
		for (const FFormKey& T : F.Links) if (!T.IsNull()) Out.PersistentLinkedTo.FindOrAdd(T).AddUnique(Refs[i]);
	}
	Out.PlacedActors = 0;
	for (const TPair<FFormKey, TArray<FFormKey>>& A : Out.ActorsByBase) Out.PlacedActors += A.Value.Num();

	// The persistent references' bases' keywords (an actor base reads as the game data gives it: distributed keywords
	// in), and an actor base's race's.
	TArray<FFormKey> Bases;
	Out.PersistentByBase.GetKeys(Bases);
	TArray<TArray<FFormKey>> Keywords;
	Keywords.SetNum(Bases.Num());
	ParallelFor(Bases.Num(), [&](int32 i)
	{
		FRecordData R;
		FString E;
		if (!Db.Read(Bases[i], R, E)) return;
		AddForms(R, MakeTag("KWDA"), Keywords[i]);
		if (R.Type != MakeTag("NPC_")) return;
		const FFormKey Race = R.GetFormKey(MakeTag("RNAM"));
		FRecordData RaceRecord;
		if (!Race.IsNull() && Db.Read(Race, RaceRecord, E)) AddForms(RaceRecord, MakeTag("KWDA"), Keywords[i]);
	}, EParallelForFlags::BackgroundPriority);
	for (int32 i = 0; i < Bases.Num(); ++i)
	{
		if (Keywords[i].Num()) Out.BaseKeywords.Add(Bases[i], MoveTemp(Keywords[i]));
	}
	Out.BuildSeconds = FPlatformTime::Seconds() - Start;
}

TArray<FFormKey> FCEScriptIndexes::PersistentWithKeyword(const FFormKey& Keyword) const
{
	TArray<FFormKey> Out;
	for (const TPair<FFormKey, TArray<FFormKey>>& Of : PersistentByBase)
	{
		const TArray<FFormKey>* Has = BaseKeywords.Find(Of.Key);
		if (Has && Has->Contains(Keyword)) Out.Append(Of.Value);
	}
	return Out;
}

TSharedRef<FCEScriptIndexBuild> FCEScriptIndexBuild::Start(const TSharedRef<const FCEGameData>& Data)
{
	TSharedRef<FCEScriptIndexBuild> Build = MakeShared<FCEScriptIndexBuild>();
	Build->For = Data;
	// (The task holds the game data until it's done; the build's owner holds only a weak pointer to it.)
	Build->Task = UE::Tasks::Launch(TEXT("CEScriptIndexes"), [Data, Indexes = Build->Indexes]
	{
		FCEScriptIndexes::Build(Data->GetDatabase(), *Indexes);
	}, UE::Tasks::ETaskPriority::BackgroundNormal);
	return Build;
}

const FCEScriptIndexes& FCEScriptIndexBuild::Get(double* OutWaitSeconds) const
{
	const double Start = FPlatformTime::Seconds();
	if (!Task.IsCompleted()) Task.Wait();
	if (OutWaitSeconds) *OutWaitSeconds = FPlatformTime::Seconds() - Start;
	return *Indexes;
}
