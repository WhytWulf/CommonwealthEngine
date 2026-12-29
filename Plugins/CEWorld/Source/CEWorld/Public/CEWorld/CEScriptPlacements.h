// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/RenderRecords.h"

struct FRecordData;

/**
 * Placed references' placements as their records give them, decoded once: scripts ask where things are many times a
 * frame (a mod scanning every loaded reference each frame), and each answer was a record copy and a decode. An entry
 * holds while the record it was decoded from is still the one the record cache keeps: a record edit or a new game
 * data replaces that record, and the next ask decodes again. Game thread only (the script subsystem's).
 */
class FCEScriptPlacements
{
public:
	/** Where Record (Reference's record, as the record cache holds it) places it; false if it doesn't decode. Keeps the
	 *  answer (emptied first once it holds Limit entries; 0 = no limit). */
	bool Locate(const FFormKey& Reference, const TSharedPtr<const FRecordData>& Record, int32 Limit, FPlacement& Out);
	void Reset() { Entries.Reset(); }
	int32 Num() const { return Entries.Num(); }
	/** Records decoded so far (tests: a kept answer doesn't decode again). */
	int32 NumDecodes() const { return Decodes; }

	/**
	 * The order a reference's place is asked in: a character's live position first, then where scripts or the
	 * workshop moved it (or are gliding it), then its record. The kept placements only ever stand for the last.
	 */
	static bool LocateInOrder(TFunctionRef<bool(FPlacement&)> Character, TFunctionRef<bool(FPlacement&)> Moved,
		TFunctionRef<bool(FPlacement&)> Record, FPlacement& Out)
	{
		return Character(Out) || Moved(Out) || Record(Out);
	}

private:
	struct FEntry
	{
		TWeakPtr<const FRecordData> From;
		FPlacement At;
		bool bPlaced = false;
	};
	TMap<FFormKey, FEntry> Entries;
	int32 Decodes = 0;
};
