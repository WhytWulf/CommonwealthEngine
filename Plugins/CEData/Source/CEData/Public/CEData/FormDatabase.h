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
		/** Placed references: persistent (record flag 0x400). */
		bool bPersistent = false;
		/** A partial form (FRecordData::FlagPartialForm): read laid over the versions before it. */
		bool bPartial = false;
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
	/** Every winning form, in no particular order. */
	void ForEachForm(TFunctionRef<void(const FFormKey&, const FLocation&)> Visit) const
	{
		for (const TPair<FFormKey, FLocation>& Pair : Locations) Visit(Pair.Key, Pair.Value);
	}
	/** File name of a plugin by its index in the load order (FLocation::Plugin). */
	FName GetPluginName(int32 Index) const { return Plugins.IsValidIndex(Index) ? Plugins[Index]->Name : NAME_None; }

	/** Reads the winning record of a form. A placed reference comes with its swapped base (SetBaseObjectSwapper). */
	bool Read(const FFormKey& Form, FRecordData& Out, FString& OutError) const;
	/** Every version of a form kept (in load order: forms with partial overrides, locations), else just the winning one. */
	TArray<FRecordData> ReadAllVersions(const FFormKey& Form) const;
	/** Base Object Swapper rules every placed reference read goes through (set once, while loading). */
	void SetBaseObjectSwapper(TSharedPtr<const class FBaseObjectSwapper> Swapper) { BaseSwapper = MoveTemp(Swapper); }
	/** Something every record read goes through, after the ones added before it (added while loading). */
	void AddRecordFilter(TSharedPtr<const class IRecordFilter> Filter) { if (Filter) RecordFilters.Add(MoveTemp(Filter)); }

	/**
	 * Placed references (REFR, ACHR, projectiles...) whose winning record sits
	 * in this cell's children. Includes deleted ones; callers filter.
	 */
	TConstArrayView<FFormKey> GetCellReferences(const FFormKey& Cell) const;
	/** Navmeshes (NAVM) whose winning record sits in this cell's children. */
	TConstArrayView<FFormKey> GetCellNavmeshes(const FFormKey& Cell) const;

	/** All CELL forms. */
	const TArray<FFormKey>& GetCells() const { return Cells; }

	/** The cell a placed reference is in (null if unknown). */
	FFormKey GetReferenceCell(const FFormKey& Reference) const
	{
		const FFormKey* Found = ReferenceCell.Find(Reference);
		return Found ? *Found : FFormKey();
	}

	/** Plugins that couldn't be read in full (kept with the records read before the problem). */
	const TArray<FString>& GetScanIssues() const { return ScanIssues; }
	/** The topic (DIAL) a dialogue response (INFO) belongs to (null if unknown). */
	FFormKey GetInfoTopic(const FFormKey& Info) const
	{
		const FFormKey* Found = InfoTopic.Find(Info);
		return Found ? *Found : FFormKey();
	}
	/** A topic's (DIAL) responses (INFO), in the order the plugins list them. */
	TConstArrayView<FFormKey> GetTopicInfos(const FFormKey& Topic) const
	{
		const TArray<FFormKey>* Found = TopicInfos.Find(Topic);
		return Found ? TConstArrayView<FFormKey>(*Found) : TConstArrayView<FFormKey>();
	}
	/** Finds a cell by editor ID (case-insensitive). Reads cell records on first use. */
	FFormKey FindCellByEditorId(const FString& EditorId) const;

	// Exteriors. A worldspace's cells sit on a grid of 4096-unit squares (XCLC); its persistent references
	// all live in one worldspace-wide cell and are sorted into grid squares here by position.

	/** The winning form of a record type (e.g. MakeTag("IDLE")) with an editor ID (case-insensitive); null if none.
	 *  Indexes that type's editor IDs on first use. */
	FFormKey FindByEditorId(uint32 Type, const FString& EditorId) const;

	/** Every winning, undeleted persistent placed reference (REFR, ACHR...), in no particular order: what the game
	 *  searches outside the loaded area (quest aliases filled by conditions). */
	TArray<FFormKey> GetAllPersistentReferences() const;

	/** Every winning, undeleted form of a record type (e.g. MakeTag("IDLE")), in no particular order. */
	TArray<FFormKey> GetFormsOfType(uint32 Type) const;

	/** Finds a worldspace by editor ID (case-insensitive). */
	FFormKey FindWorldByEditorId(const FString& EditorId) const;
	/** The worldspace an exterior cell belongs to (null for interiors). */
	FFormKey GetCellWorld(const FFormKey& Cell) const;
	/** An exterior cell's grid square. Reads the worldspace's cells on first use. */
	bool GetCellGrid(const FFormKey& Cell, FIntPoint& OutGrid) const;
	/** The exterior cell at a grid square (null if the worldspace has none there). */
	FFormKey FindExteriorCell(const FFormKey& World, const FIntPoint& Grid) const;
	/** A worldspace's persistent cell (its persistent references: map markers, quest targets...), null if none. */
	FFormKey GetWorldPersistentCell(const FFormKey& World) const { const FFormKey* Found = WorldPersistentCell.Find(World); return Found ? *Found : FFormKey(); }
	/** Persistent references of a worldspace whose position falls in a grid square. */
	TArray<FFormKey> GetPersistentReferences(const FFormKey& World, const FIntPoint& Grid) const;
	/** An exterior cell's LAND (terrain) record, null if none. */
	FFormKey GetCellLand(const FFormKey& Cell) const
	{
		const FFormKey* Found = CellLand.Find(Cell);
		return Found ? *Found : FFormKey();
	}
	/** Grid square size in game units. */
	static constexpr float CellSize = 4096.f;

private:
	TSharedPtr<const class FBaseObjectSwapper> BaseSwapper;
	TArray<TSharedPtr<const class IRecordFilter>> RecordFilters;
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
	/** Every version, in load order, of forms with a partial override. */
	TMap<FFormKey, TArray<FLocation>> PartialHistory;
	bool ReadLocation(const FLocation& Location, FRecordData& Out, FString& OutError) const;
	TMap<FFormKey, FFormKey> ReferenceCell;
	TMap<FFormKey, FFormKey> NavmeshCell;
	TMap<FFormKey, FFormKey> InfoTopic;
	TMap<FFormKey, TArray<FFormKey>> TopicInfos;
	TArray<FString> ScanIssues;
	TMap<FFormKey, TArray<FFormKey>> CellReferences;
	TMap<FFormKey, TArray<FFormKey>> CellNavmeshes;
	TArray<FFormKey> Cells;

	TMap<FFormKey, FFormKey> CellWorld;
	TMap<FFormKey, FFormKey> WorldPersistentCell;
	TMap<FFormKey, FFormKey> CellLand;
	TArray<FFormKey> Worlds;

	struct FWorldGrid
	{
		TMap<FIntPoint, FFormKey> Cells;
		TMap<FFormKey, FIntPoint> CellGrid;
		TMap<FIntPoint, TArray<FFormKey>> Persistent;
	};
	/** Built per worldspace on first use (reads its cell and persistent reference records). */
	const FWorldGrid& GetWorldGrid(const FFormKey& World) const;
	mutable FCriticalSection WorldGridLock;
	mutable TMap<FFormKey, TUniquePtr<FWorldGrid>> WorldGrids;

	mutable FCriticalSection EditorIdLock;
	mutable TMap<FString, FFormKey> CellEditorIds;
	mutable bool bCellEditorIdsBuilt = false;
	mutable TMap<uint32, TMap<FString, FFormKey>> TypeEditorIds;
};
