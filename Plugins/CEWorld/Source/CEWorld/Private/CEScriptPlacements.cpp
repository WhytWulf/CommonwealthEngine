// SPDX-License-Identifier: MIT
#include "CEWorld/CEScriptPlacements.h"
#include "CEData/RecordData.h"

bool FCEScriptPlacements::Locate(const FFormKey& Reference, const TSharedPtr<const FRecordData>& Record, int32 Limit, FPlacement& Out)
{
	if (!Record) return false;
	if (const FEntry* Kept = Entries.Find(Reference); Kept && Kept->From.Pin() == Record)
	{
		if (Kept->bPlaced) Out = Kept->At;
		return Kept->bPlaced;
	}
	FPlacedReference Placed;
	const bool bPlaced = CEData::DecodeReference(*Record, Placed);
	++Decodes;
	if (Limit > 0 && Entries.Num() >= Limit && !Entries.Contains(Reference)) Entries.Reset();
	FEntry& Entry = Entries.FindOrAdd(Reference);
	Entry.From = Record;
	Entry.At = Placed.Placement;
	Entry.bPlaced = bPlaced;
	if (bPlaced) Out = Placed.Placement;
	return bPlaced;
}
