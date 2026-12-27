// SPDX-License-Identifier: MIT
// Settlement building's side of the script state: what was built and scrapped (saved with the game), and the events
// workshop scripts hear (OnWorkshopObjectPlaced / Moved / Destroyed, on the workbench and on the object).
#include "CEScriptState.h"
#include "CEData/Conditions.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"

using namespace CEScript;

namespace
{
	FFormKey WorkshopItemKeyword(const FCEGameData* Data)
	{
		static FFormKey Cached;
		if (Cached.IsNull() && Data) Cached = Data->GetDatabase().FindByEditorId(CEData::MakeTag("KYWD"), TEXT("WorkshopItemKeyword"));
		return Cached;
	}
}

FFormKey UCEScriptSubsystem::WorkshopPlace(const FFormKey& Base, const FPlacement& Placement, const FFormKey& Workbench)
{
	if (!State || Base.IsNull()) return FFormKey();
	const FFormKey Ref = CreateReference(Base, FFormKey());
	State->Moved.Add(Ref, Placement);
	State->WorkshopPlaced.Add(Ref, Workbench);
	// In the workbench's space (what scripts place at it - a machine's output - is there too).
	NotePlacedIn(Ref, Workbench);
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (const FFormKey Kw = WorkshopItemKeyword(Data.Get()); !Kw.IsNull()) State->Links.Add({ Ref, Kw }, Workbench);
	if (EnsureVM())
	{
		auto Obj = [this](const FFormKey& F) { return FScriptValue::MakeObject(VM->InstanceAs(GetObject(F), TEXT("ObjectReference"))); };
		SendRefEvent(Workbench, TEXT("OnWorkshopObjectPlaced"), { Obj(Ref) });
		SendRefEvent(Ref, TEXT("OnWorkshopObjectPlaced"), { Obj(Workbench) });
	}
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: built %s (%s) at %s for %s"), *Ref.ToString(), *Base.ToString(), *FVector(Placement.Position).ToCompactString(), *Workbench.ToString());
	return Ref;
}

FFormKey UCEScriptSubsystem::PlaceDroppedItem(const FFormKey& Base, int32 Count, const FPlacement& Placement)
{
	if (!State || Base.IsNull() || Count <= 0) return FFormKey();
	const FFormKey Ref = CreateReference(Base, FFormKey());
	State->Moved.Add(Ref, Placement);
	State->WorkshopPlaced.Add(Ref, FFormKey());
	State->DroppedCounts.Add(Ref, Count);
	UE_LOG(LogCEWorld, Log, TEXT("Dropped %d of %s as %s at %s"), Count, *Base.ToString(), *Ref.ToString(), *FVector(Placement.Position).ToCompactString());
	return Ref;
}

int32 UCEScriptSubsystem::GetDroppedCount(const FFormKey& Reference) const
{
	return State ? State->DroppedCounts.FindRef(Reference) : 0;
}

bool UCEScriptSubsystem::IsInventoryItemBase(const FFormKey& Base) const
{
	FRecordData R;
	if (Base.IsNull() || !ReadRecord(Base, R)) return false;
	static const uint32 Types[] = { CEData::MakeTag("MISC"), CEData::MakeTag("AMMO"), CEData::MakeTag("WEAP"), CEData::MakeTag("ARMO"), CEData::MakeTag("ALCH"),
		CEData::MakeTag("BOOK"), CEData::MakeTag("KEYM"), CEData::MakeTag("INGR"), CEData::MakeTag("NOTE") };
	for (const uint32 T : Types) if (R.Type == T) return true;
	return false;
}

int32 UCEScriptSubsystem::GetPickupCount(const FFormKey& Reference) const
{
	if (!State || State->InContainer.Contains(Reference) || State->Deleted.Contains(Reference)) return 0;
	if (const int32 Dropped = State->DroppedCounts.FindRef(Reference)) return Dropped;
	const FFormKey* Base = State->Created.Find(Reference);
	if (!Base || State->WorkshopPlaced.Contains(Reference)) return 0;
	return IsInventoryItemBase(*Base) ? 1 : 0;
}

void UCEScriptSubsystem::TakeItemReference(const FFormKey& Reference)
{
	if (!State) return;
	State->DroppedCounts.Remove(Reference);
	State->Moved.Remove(Reference);
	State->Deleted.Add(Reference);
	SetEnabled(Reference, false);
}

FFormKey UCEScriptSubsystem::WorkshopPlaceWire(const FFormKey& Base, const FPlacement& Placement, const FFormKey& Workbench, const FFormKey& From, const FFormKey& To)
{
	const FFormKey Ref = WorkshopPlace(Base, Placement, Workbench);
	if (!Ref.IsNull()) State->WorkshopWires.Add(Ref, { From, To });
	return Ref;
}

void UCEScriptSubsystem::WorkshopMove(const FFormKey& Reference, const FPlacement& Placement)
{
	if (!State) return;
	State->Moved.Add(Reference, Placement);
	const FFormKey* Workbench = State->WorkshopPlaced.Find(Reference);
	if (Workbench && EnsureVM())
	{
		SendRefEvent(*Workbench, TEXT("OnWorkshopObjectMoved"), { FScriptValue::MakeObject(VM->InstanceAs(GetObject(Reference), TEXT("ObjectReference"))) });
		SendRefEvent(Reference, TEXT("OnWorkshopObjectMoved"), { FScriptValue::MakeObject(VM->InstanceAs(GetObject(*Workbench), TEXT("ObjectReference"))) });
	}
}

void UCEScriptSubsystem::WorkshopRemove(const FFormKey& Reference)
{
	if (!State) return;
	if (const FFormKey* Workbench = State->WorkshopPlaced.Find(Reference))
	{
		const FFormKey Bench = *Workbench;
		State->DroppedCounts.Remove(Reference);
		if (!Bench.IsNull() && EnsureVM()) SendRefEvent(Bench, TEXT("OnWorkshopObjectDestroyed"), { FScriptValue::MakeObject(VM->InstanceAs(GetObject(Reference), TEXT("ObjectReference"))) });
		State->WorkshopPlaced.Remove(Reference);
		State->WorkshopWires.Remove(Reference);
		State->Moved.Remove(Reference);
		State->Deleted.Add(Reference);
		for (auto It = State->Links.CreateIterator(); It; ++It) if (It.Key().Key == Reference) It.RemoveCurrent();
		SetEnabled(Reference, false);
		UE_LOG(LogCEWorld, Log, TEXT("Workshop: stored %s"), *Reference.ToString());
		return;
	}
	State->WorkshopRemoved.Add(Reference);
	SetEnabled(Reference, false);
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: scrapped %s"), *Reference.ToString());
}

TArray<FFormKey> UCEScriptSubsystem::GetWorkshopDestroyed(const FFormKey& Workbench) const
{
	TArray<FFormKey> Out;
	if (!State || Workbench.IsNull()) return Out;
	const TSharedPtr<const FCEGameData> Data = GameData();
	const FFormKey Kw = WorkshopItemKeyword(Data.Get());
	if (Kw.IsNull()) return Out;
	for (const FFormKey& Ref : State->Destroyed)
	{
		const FFormKey* Bench = State->Links.Find({ Ref, Kw });
		if (Bench && *Bench == Workbench && !State->Deleted.Contains(Ref) && !State->WorkshopRemoved.Contains(Ref)) Out.Add(Ref);
	}
	return Out;
}

void UCEScriptSubsystem::WorkshopRepair(const FFormKey& Reference, const FFormKey& Workbench)
{
	if (!State || Reference.IsNull()) return;
	State->Destroyed.Remove(Reference);
	State->DestructionDamage.Remove(Reference);
	State->DestructionStages.Remove(Reference);
	if (ClearReferenceDestruction) ClearReferenceDestruction(Reference);
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: repaired %s for %s"), *Reference.ToString(), *Workbench.ToString());
	if (!EnsureVM()) return;
	auto Obj = [this](const FFormKey& F) { return FScriptValue::MakeObject(VM->InstanceAs(GetObject(F), TEXT("ObjectReference"))); };
	if (!Workbench.IsNull()) SendRefEvent(Workbench, TEXT("OnWorkshopObjectRepaired"), { Obj(Reference) });
	SendRefEvent(Reference, TEXT("OnWorkshopObjectRepaired"), { Obj(Workbench) });
}

TArray<UCEScriptSubsystem::FWorkshopPlaced> UCEScriptSubsystem::GetWorkshopPlaced() const
{
	TArray<FWorkshopPlaced> Out;
	if (!State) return Out;
	for (const TPair<FFormKey, FFormKey>& P : State->WorkshopPlaced)
	{
		FWorkshopPlaced& W = Out.AddDefaulted_GetRef();
		W.Reference = P.Key;
		W.Workbench = P.Value;
		if (const FFormKey* Base = State->Created.Find(P.Key)) W.Base = *Base;
		if (const FPlacement* At = State->Moved.Find(P.Key)) W.Placement = *At;
		if (const TPair<FFormKey, FFormKey>* Ends = State->WorkshopWires.Find(P.Key)) { W.WireFrom = Ends->Key; W.WireTo = Ends->Value; }
	}
	return Out;
}

TArray<FFormKey> UCEScriptSubsystem::GetWorkshopRemoved() const
{
	return State ? State->WorkshopRemoved.Array() : TArray<FFormKey>();
}

bool UCEScriptSubsystem::IsWorkshopPlaced(const FFormKey& Reference) const
{
	return State && State->WorkshopPlaced.Contains(Reference);
}

TArray<FFormKey> UCEScriptSubsystem::GetListContents(const FFormKey& List) const
{
	TArray<FFormKey> Out;
	FRecordData R;
	if (ReadRecord(List, R))
	{
		for (int32 i = 0; i < R.Count(CEData::MakeTag("LNAM")); ++i)
		{
			uint32 Id = 0;
			if (R.Read(CEData::MakeTag("LNAM"), 0, Id, i) && Id) Out.Add(R.ResolveFormId(Id));
		}
	}
	if (State) if (const TArray<FFormKey>* Added = State->ListAdded.Find(List)) for (const FFormKey& F : *Added) Out.AddUnique(F);
	return Out;
}

bool UCEScriptSubsystem::PlayerConditionsHold(TConstArrayView<FCondition> Conditions)
{
	return Conditions.IsEmpty() || ScriptConditions(Conditions, ActingPlayer(), FFormKey(), true);
}
