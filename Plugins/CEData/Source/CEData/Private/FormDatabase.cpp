// SPDX-License-Identifier: MIT
#include "CEData/FormDatabase.h"
#include "CEData/BaseObjectSwap.h"
#include "CEData/RecordFilter.h"
#include "CEData/DataPath.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginScanner.h"

#include "HAL/FileManager.h"
#include "Misc/ScopeLock.h"
#include "Serialization/Archive.h"

namespace
{
	/** Record types that are placed instances inside cells. */
	bool IsPlacedType(uint32 Type)
	{
		using CEData::MakeTag;
		switch (Type)
		{
		case MakeTag("REFR"): case MakeTag("ACHR"): case MakeTag("PGRE"): case MakeTag("PMIS"):
		case MakeTag("PARW"): case MakeTag("PBEA"): case MakeTag("PFLA"): case MakeTag("PCON"):
		case MakeTag("PBAR"): case MakeTag("PHZD"):
			return true;
		default:
			return false;
		}
	}
}

FFormDatabase::FFormDatabase() = default;
FFormDatabase::~FFormDatabase() = default;

bool FFormDatabase::Build(const FLoadOrder& LoadOrder, FPathResolver ResolvePath, FString& OutError)
{
	Plugins.Reset();
	Locations.Reset();
	ReferenceCell.Reset();
	NavmeshCell.Reset();
	CellReferences.Reset();
	ScanIssues.Reset();
	InfoTopic.Reset();
	TopicInfos.Reset();
	CellNavmeshes.Reset();
	Cells.Reset();
	CellEditorIds.Reset();
	bCellEditorIdsBuilt = false;
	CellWorld.Reset();
	WorldPersistentCell.Reset();
	CellLand.Reset();
	Worlds.Reset();
	WorldGrids.Reset();
	PartialHistory.Reset();

	for (const FLoadOrder::FEntry& Entry : LoadOrder.GetEntries())
	{
		const int32 PluginIndex = Plugins.Num();
		TUniquePtr<FPluginFile>& File = Plugins.Add_GetRef(MakeUnique<FPluginFile>());
		File->Path = ResolvePath(Entry.Header.FileName);
		File->Name = Entry.Name;
		File->Masters = Entry.Header.MasterNames();

		FPluginScanResult Scan;
		const bool bOk = CEData::ScanPlugin(File->Path, Entry.Header, Scan, OutError, [&](const FPluginRecordInfo& Info)
		{
			// A record with FormID 0 (a few mods' navmeshes) is no form: indexed, it would answer every lookup of an empty key.
			if (Info.Form.IsNull()) return;
			// Later plugins overwrite earlier ones: the last record wins.
			FLocation Location{ PluginIndex, Info.Offset, Info.Type, Info.IsDeleted(), Info.IsPersistent() };
			// Partial forms (quests and topics adding to others', cells and worldspaces changing a few fields) keep
			// what they don't have from the version before: remember the versions.
			Location.bPartial = (Info.Flags & FRecordData::FlagPartialForm) && (Info.Type == CEData::MakeTag("QUST") || Info.Type == CEData::MakeTag("DIAL")
				|| Info.Type == CEData::MakeTag("CELL") || Info.Type == CEData::MakeTag("WRLD"));
			// Locations too: their reference lists (LCPR, LCSR...) are the master's, overrides adding theirs (ACxx).
			// And image space modifiers: an ENB's patch of one is passed over (no ENB here; see the script subsystem).
			if (const FLocation* Previous = Locations.Find(Info.Form); Previous && (Location.bPartial || PartialHistory.Contains(Info.Form) || Info.Type == CEData::MakeTag("LCTN")
				|| Info.Type == CEData::MakeTag("IMAD")))
			{
				TArray<FLocation>& History = PartialHistory.FindOrAdd(Info.Form);
				if (History.IsEmpty()) History.Add(*Previous);
				History.Add(Location);
			}
			Locations.Add(Info.Form, Location);
			if (Info.Type == CEData::MakeTag("CELL"))
			{
				if (Info.bNewForm)
				{
					Cells.Add(Info.Form);
				}
				if (!Info.World.IsNull())
				{
					CellWorld.Add(Info.Form, Info.World);
					// The worldspace-wide persistent cell sits directly in the worldspace's children group;
					// grid cells are in block / sub-block groups.
					if (Info.GroupType == 1)
					{
						WorldPersistentCell.Add(Info.World, Info.Form);
					}
				}
			}
			else if (Info.Type == CEData::MakeTag("WRLD") && Info.bNewForm)
			{
				Worlds.Add(Info.Form);
			}
			else if (Info.Type == CEData::MakeTag("LAND") && !Info.Cell.IsNull())
			{
				CellLand.Add(Info.Cell, Info.Form);
			}
			else if (IsPlacedType(Info.Type) && !Info.Cell.IsNull())
			{
				ReferenceCell.Add(Info.Form, Info.Cell);
			}
			else if (Info.Type == CEData::MakeTag("INFO") && Info.GroupType == 7 && !Info.Cell.IsNull())
			{
				InfoTopic.Add(Info.Form, Info.Cell);
				TopicInfos.FindOrAdd(Info.Cell).AddUnique(Info.Form);
			}
			else if (Info.Type == CEData::MakeTag("NAVM") && !Info.Cell.IsNull())
			{
				NavmeshCell.Add(Info.Form, Info.Cell);
			}
		});
		if (!bOk)
		{
			// The game's own master can't be done without; any other plugin that can't be read in full (truncated by
			// an interrupted download, damaged, from a format this reader doesn't know) keeps the records read before
			// the problem, and the load order goes on - one bad file doesn't stop the game.
			if (PluginIndex == 0)
			{
				return false;
			}
			UE_LOG(LogCEData, Warning, TEXT("Plugin %s read in part: %s"), *Entry.Header.FileName, *OutError);
			ScanIssues.Add(FString::Printf(TEXT("%s: %s"), *Entry.Header.FileName, *OutError));
			OutError.Reset();
		}
	}

	for (const TPair<FFormKey, FFormKey>& Pair : NavmeshCell)
	{
		CellNavmeshes.FindOrAdd(Pair.Value).Add(Pair.Key);
	}
	CellReferences.Reserve(Cells.Num());
	for (const TPair<FFormKey, FFormKey>& Pair : ReferenceCell)
	{
		CellReferences.FindOrAdd(Pair.Value).Add(Pair.Key);
	}
	return true;
}

bool FFormDatabase::ReadLocation(const FLocation& Location, FRecordData& Out, FString& OutError) const
{
	const FPluginFile& File = *Plugins[Location.Plugin];
	FScopeLock Lock(&File.Lock);
	if (!File.Reader)
	{
		File.Reader.Reset(IFileManager::Get().CreateFileReader(*File.Path));
		if (!File.Reader)
		{
			OutError = FString::Printf(TEXT("Cannot open '%s'"), *File.Path);
			return false;
		}
	}
	return FRecordData::ReadAt(*File.Reader, Location.Offset, File.Name, File.Masters, Out, OutError);
}

TArray<FRecordData> FFormDatabase::ReadAllVersions(const FFormKey& Form) const
{
	TArray<FRecordData> Out;
	FString Error;
	if (const TArray<FLocation>* History = PartialHistory.Find(Form))
	{
		for (const FLocation& L : *History) { FRecordData R; if (ReadLocation(L, R, Error)) Out.Add(MoveTemp(R)); }
		return Out;
	}
	FRecordData R;
	if (const FLocation* L = Locations.Find(Form); L && ReadLocation(*L, R, Error)) Out.Add(MoveTemp(R));
	return Out;
}

bool FFormDatabase::Read(const FFormKey& Form, FRecordData& Out, FString& OutError) const
{
	const FLocation* Location = Locations.Find(Form);
	if (!Location)
	{
		OutError = FString::Printf(TEXT("Form %s not found"), *Form.ToString());
		return false;
	}
	if (!ReadLocation(*Location, Out, OutError)) return false;
	if (const TArray<FLocation>* History = Location->bPartial ? PartialHistory.Find(Form) : nullptr)
	{
		// The last whole version, then each partial over it in load order.
		int32 First = History->Num() - 1;
		while (First > 0 && (*History)[First].bPartial) --First;
		FRecordData Merged;
		if (ReadLocation((*History)[First], Merged, OutError))
		{
			for (int32 i = First + 1; i < History->Num(); ++i)
			{
				FRecordData Partial;
				if (i == History->Num() - 1) Partial = Out;
				else if (!ReadLocation((*History)[i], Partial, OutError)) continue;
				FRecordData Next;
				if (CEData::MergePartialRecord(Merged, Partial, Next)) Merged = MoveTemp(Next);
				else Merged = MoveTemp(Partial); // (masters that don't line up: the partial alone, as before)
			}
			Out = MoveTemp(Merged);
		}
		OutError.Reset();
	}
	// Outside the file's lock: deciding a swap can read the reference's cell and location.
	if (BaseSwapper && (Out.Type == CEData::MakeTag("REFR") || Out.Type == CEData::MakeTag("ACHR")))
	{
		Out.BaseOverride = BaseSwapper->Swap(*this, Out, Out.GetFormKey(CEData::MakeTag("NAME")));
	}
	for (const TSharedPtr<const IRecordFilter>& Filter : RecordFilters) Filter->Apply(*this, Out);
	return true;
}

TConstArrayView<FFormKey> FFormDatabase::GetCellNavmeshes(const FFormKey& Cell) const
{
	const TArray<FFormKey>* Meshes = CellNavmeshes.Find(Cell);
	return Meshes ? TConstArrayView<FFormKey>(*Meshes) : TConstArrayView<FFormKey>();
}

TConstArrayView<FFormKey> FFormDatabase::GetCellReferences(const FFormKey& Cell) const
{
	const TArray<FFormKey>* Refs = CellReferences.Find(Cell);
	return Refs ? TConstArrayView<FFormKey>(*Refs) : TConstArrayView<FFormKey>();
}

FFormKey FFormDatabase::FindCellByEditorId(const FString& EditorId) const
{
	FScopeLock Lock(&EditorIdLock);
	if (!bCellEditorIdsBuilt)
	{
		bCellEditorIdsBuilt = true;
		for (const FFormKey& Cell : Cells)
		{
			FRecordData Record;
			FString Error;
			if (Read(Cell, Record, Error))
			{
				const FString Id = Record.GetString(CEData::MakeTag("EDID"));
				if (!Id.IsEmpty())
				{
					CellEditorIds.Add(Id.ToLower(), Cell);
				}
			}
		}
	}
	const FFormKey* Found = CellEditorIds.Find(EditorId.ToLower());
	return Found ? *Found : FFormKey();
}

FFormKey FFormDatabase::FindByEditorId(uint32 Type, const FString& EditorId) const
{
	FScopeLock Lock(&EditorIdLock);
	TMap<FString, FFormKey>* Ids = TypeEditorIds.Find(Type);
	if (!Ids)
	{
		Ids = &TypeEditorIds.Add(Type);
		for (const TPair<FFormKey, FLocation>& Pair : Locations)
		{
			if (Pair.Value.Type != Type || Pair.Value.bDeleted) continue;
			FRecordData Record;
			FString Error;
			if (!Read(Pair.Key, Record, Error)) continue;
			const FString Id = Record.GetString(CEData::MakeTag("EDID"));
			if (!Id.IsEmpty()) Ids->Add(Id.ToLower(), Pair.Key);
		}
	}
	const FFormKey* Found = Ids->Find(EditorId.ToLower());
	return Found ? *Found : FFormKey();
}

TArray<FFormKey> FFormDatabase::GetAllPersistentReferences() const
{
	TArray<FFormKey> Out;
	for (const TPair<FFormKey, FLocation>& Pair : Locations)
	{
		if (Pair.Value.bPersistent && !Pair.Value.bDeleted && ReferenceCell.Contains(Pair.Key)) Out.Add(Pair.Key);
	}
	return Out;
}

TArray<FFormKey> FFormDatabase::GetFormsOfType(uint32 Type) const
{
	TArray<FFormKey> Out;
	for (const TPair<FFormKey, FLocation>& Pair : Locations)
	{
		if (Pair.Value.Type == Type && !Pair.Value.bDeleted) Out.Add(Pair.Key);
	}
	return Out;
}

FFormKey FFormDatabase::FindWorldByEditorId(const FString& EditorId) const
{
	for (const FFormKey& World : Worlds)
	{
		FRecordData Record;
		FString Error;
		if (Read(World, Record, Error) && Record.GetString(CEData::MakeTag("EDID")).Equals(EditorId, ESearchCase::IgnoreCase))
		{
			return World;
		}
	}
	return FFormKey();
}

FFormKey FFormDatabase::GetCellWorld(const FFormKey& Cell) const
{
	const FFormKey* Found = CellWorld.Find(Cell);
	return Found ? *Found : FFormKey();
}

bool FFormDatabase::GetCellGrid(const FFormKey& Cell, FIntPoint& OutGrid) const
{
	const FFormKey World = GetCellWorld(Cell);
	if (World.IsNull())
	{
		return false;
	}
	const FIntPoint* Found = GetWorldGrid(World).CellGrid.Find(Cell);
	if (Found)
	{
		OutGrid = *Found;
	}
	return Found != nullptr;
}

FFormKey FFormDatabase::FindExteriorCell(const FFormKey& World, const FIntPoint& Grid) const
{
	const FFormKey* Found = GetWorldGrid(World).Cells.Find(Grid);
	return Found ? *Found : FFormKey();
}

TArray<FFormKey> FFormDatabase::GetPersistentReferences(const FFormKey& World, const FIntPoint& Grid) const
{
	const TArray<FFormKey>* Found = GetWorldGrid(World).Persistent.Find(Grid);
	return Found ? *Found : TArray<FFormKey>();
}

const FFormDatabase::FWorldGrid& FFormDatabase::GetWorldGrid(const FFormKey& World) const
{
	FScopeLock Lock(&WorldGridLock);
	if (const TUniquePtr<FWorldGrid>* Existing = WorldGrids.Find(World))
	{
		return **Existing;
	}
	TUniquePtr<FWorldGrid>& Grid = WorldGrids.Add(World, MakeUnique<FWorldGrid>());
	const FFormKey* Persistent = WorldPersistentCell.Find(World);
	for (const TPair<FFormKey, FFormKey>& Pair : CellWorld)
	{
		if (Pair.Value != World || (Persistent && Pair.Key == *Persistent))
		{
			continue;
		}
		FRecordData Record;
		FString Error;
		int32 X = 0, Y = 0;
		if (Read(Pair.Key, Record, Error) && Record.Read(CEData::MakeTag("XCLC"), 0, X) && Record.Read(CEData::MakeTag("XCLC"), 4, Y))
		{
			Grid->Cells.Add(FIntPoint(X, Y), Pair.Key);
			Grid->CellGrid.Add(Pair.Key, FIntPoint(X, Y));
		}
	}
	if (Persistent)
	{
		for (const FFormKey& Ref : GetCellReferences(*Persistent))
		{
			FRecordData Record;
			FString Error;
			float X = 0.f, Y = 0.f;
			if (Read(Ref, Record, Error) && Record.Read(CEData::MakeTag("DATA"), 0, X) && Record.Read(CEData::MakeTag("DATA"), 4, Y))
			{
				const FIntPoint Square(FMath::FloorToInt32(X / CellSize), FMath::FloorToInt32(Y / CellSize));
				Grid->Persistent.FindOrAdd(Square).Add(Ref);
			}
		}
	}
	return *Grid;
}
