// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/RecordData.h"
#include "HAL/CriticalSection.h"
#include "Templates/Function.h"

class FLoadOrder;

/**
 * Index of every form in the load order: where its winning (last-loaded)
 * record lives, and which placed references belong to each cell.
 *
 * Only record headers are read while building; record contents are read on
 * demand. Reads are thread-safe.
 */
class CEDATA_API FFormDatabase
{
public:
	struct FLocation
	{
		int32 Plugin = INDEX_NONE;
		int64 Offset = 0;
		uint32 Type = 0;
		bool bDeleted = false;
	};

	using FPathResolver = TFunctionRef<FString(const FString& PluginFileName)>;

	FFormDatabase();
	~FFormDatabase();
	FFormDatabase(const FFormDatabase&) = delete;
	FFormDatabase& operator=(const FFormDatabase&) = delete;

	/** Indexes all plugins of the load order. ResolvePath returns a plugin's file path. */
	bool Build(const FLoadOrder& LoadOrder, FPathResolver ResolvePath, FString& OutError);

	int32 NumForms() const { return Locations.Num(); }
	int32 NumPlugins() const { return Plugins.Num(); }
	const FLocation* Find(const FFormKey& Form) const { return Locations.Find(Form); }

	/** Reads the winning record of a form. */
	bool Read(const FFormKey& Form, FRecordData& Out, FString& OutError) const;

	/**
	 * Placed references (REFR, ACHR, projectiles...) whose winning record sits
	 * in this cell's children. Includes deleted ones; callers filter.
	 */
	TConstArrayView<FFormKey> GetCellReferences(const FFormKey& Cell) const;

	/** All CELL forms. */
	const TArray<FFormKey>& GetCells() const { return Cells; }

	/** The cell a placed reference is in (null if unknown). */
	FFormKey GetReferenceCell(const FFormKey& Reference) const
	{
		const FFormKey* Found = ReferenceCell.Find(Reference);
		return Found ? *Found : FFormKey();
	}

	/** Finds a cell by editor ID (case-insensitive). Reads cell records on first use. */
	FFormKey FindCellByEditorId(const FString& EditorId) const;

private:
	struct FPluginFile
	{
		FString Path;
		FName Name;
		TArray<FName> Masters;
		mutable FCriticalSection Lock;
		mutable TUniquePtr<FArchive> Reader;
	};

	TArray<TUniquePtr<FPluginFile>> Plugins;
	TMap<FFormKey, FLocation> Locations;
	TMap<FFormKey, FFormKey> ReferenceCell;
	TMap<FFormKey, TArray<FFormKey>> CellReferences;
	TArray<FFormKey> Cells;

	mutable FCriticalSection EditorIdLock;
	mutable TMap<FString, FFormKey> CellEditorIds;
	mutable bool bCellEditorIdsBuilt = false;
};
