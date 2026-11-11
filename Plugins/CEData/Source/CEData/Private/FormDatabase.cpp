// SPDX-License-Identifier: MIT
#include "CEData/FormDatabase.h"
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
	CellReferences.Reset();
	Cells.Reset();
	CellEditorIds.Reset();
	bCellEditorIdsBuilt = false;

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
			// Later plugins overwrite earlier ones: the last record wins.
			Locations.Add(Info.Form, FLocation{ PluginIndex, Info.Offset, Info.Type, Info.IsDeleted() });
			if (Info.Type == CEData::MakeTag("CELL") && Info.bNewForm)
			{
				Cells.Add(Info.Form);
			}
			else if (IsPlacedType(Info.Type) && !Info.Cell.IsNull())
			{
				ReferenceCell.Add(Info.Form, Info.Cell);
			}
		});
		if (!bOk)
		{
			return false;
		}
	}

	CellReferences.Reserve(Cells.Num());
	for (const TPair<FFormKey, FFormKey>& Pair : ReferenceCell)
	{
		CellReferences.FindOrAdd(Pair.Value).Add(Pair.Key);
	}
	return true;
}

bool FFormDatabase::Read(const FFormKey& Form, FRecordData& Out, FString& OutError) const
{
	const FLocation* Location = Locations.Find(Form);
	if (!Location)
	{
		OutError = FString::Printf(TEXT("Form %s not found"), *Form.ToString());
		return false;
	}
	const FPluginFile& File = *Plugins[Location->Plugin];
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
	return FRecordData::ReadAt(*File.Reader, Location->Offset, File.Name, File.Masters, Out, OutError);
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
