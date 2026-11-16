// SPDX-License-Identifier: MIT
#include "CEData/PluginScanner.h"
#include "CEData/PluginHeader.h"

#include "HAL/FileManager.h"
#include "Serialization/Archive.h"

bool CEData::ScanPlugin(const FString& FilePath, const FPluginHeader& Header, FPluginScanResult& Out, FString& OutError,
	TFunction<void(const FPluginRecordInfo&)> Visitor)
{
	Out = FPluginScanResult();

	TUniquePtr<FArchive> Ar(IFileManager::Get().CreateFileReader(*FilePath));
	if (!Ar)
	{
		OutError = FString::Printf(TEXT("Cannot open '%s'"), *FilePath);
		return false;
	}

	const FName Self(*Header.FileName);
	const TArray<FName> Masters = Header.MasterNames();
	const int64 FileSize = Ar->TotalSize();
	constexpr uint32 GroupTag = MakeTag("GRUP");
	constexpr uint32 HeaderTag = MakeTag("TES4");

	// Open groups: end offset and, for cell-children groups, the owning cell.
	struct FOpenGroup
	{
		int64 End = 0;
		FFormKey Cell;
		FFormKey World;
		int32 Type = -1;
	};
	TArray<FOpenGroup> Groups;

	int64 Pos = 0;
	while (Pos + 24 <= FileSize)
	{
		while (Groups.Num() > 0 && Pos >= Groups.Last().End)
		{
			Groups.Pop(EAllowShrinking::No);
		}

		Ar->Seek(Pos);
		uint32 Type = 0, Size = 0, Flags = 0, FormId = 0;
		*Ar << Type << Size << Flags << FormId;
		if (Ar->IsError())
		{
			OutError = FString::Printf(TEXT("'%s': read error at offset %lld"), *Header.FileName, Pos);
			return false;
		}

		if (Type == GroupTag)
		{
			// Group header is 24 bytes; its contents follow directly, so step into it.
			if (Size < 24)
			{
				OutError = FString::Printf(TEXT("'%s': corrupt group at offset %lld"), *Header.FileName, Pos);
				return false;
			}
			// A group running past the end (the file was cut short): its whole records still count; the one cut off
			// reports the problem.
			if (Pos + Size > FileSize)
			{
				Size = uint32(FileSize - Pos);
			}
			// For groups the third and fourth fields are the label and group type.
			const uint32 Label = Flags;
			const int32 GroupType = int32(FormId);
			FOpenGroup Group;
			Group.End = Pos + Size;
			Group.Type = GroupType;
			// 1 = worldspace children; label is the worldspace.
			Group.World = GroupType == 1 ? ResolveFileFormId(Label, Self, Masters) : Groups.Num() > 0 ? Groups.Last().World : FFormKey();
			// 6 = cell children, 8 = persistent children, 9 = temporary children; label is the cell. 7 = topic children
			// (dialogue responses); label is the topic (DIAL), kept in the same field.
			if (GroupType == 6 || GroupType == 7 || GroupType == 8 || GroupType == 9)
			{
				Group.Cell = ResolveFileFormId(Label, Self, Masters);
			}
			else if (Groups.Num() > 0)
			{
				Group.Cell = Groups.Last().Cell;
			}
			Groups.Add(Group);
			++Out.NumGroups;
			Pos += 24;
			continue;
		}

		if (Pos + 24 + int64(Size) > FileSize)
		{
			OutError = FString::Printf(TEXT("'%s': record %s at offset %lld overruns the file"), *Header.FileName, *TagToString(Type), Pos);
			return false;
		}

		if (Type != HeaderTag)
		{
			FPluginRecordInfo Info;
			Info.Type = Type;
			Info.Flags = Flags;
			Info.Form = ResolveFileFormId(FormId, Self, Masters);
			Info.Offset = Pos;
			Info.DataSize = Size;
			Info.bNewForm = Info.Form.Plugin == Self;
			Info.Cell = Groups.Num() > 0 ? Groups.Last().Cell : FFormKey();
			Info.World = Groups.Num() > 0 ? Groups.Last().World : FFormKey();
			Info.GroupType = Groups.Num() > 0 ? Groups.Last().Type : -1;

			++Out.NumRecords;
			Out.RecordsByType.FindOrAdd(Type)++;
			(Info.bNewForm ? Out.NumNewForms : Out.NumOverrides)++;
			Out.NumDeleted += Info.IsDeleted() ? 1 : 0;
			Out.NumCompressed += Info.IsCompressed() ? 1 : 0;

			if (Visitor)
			{
				Visitor(Info);
			}
		}
		Pos += 24 + int64(Size);
	}

	if (Pos != FileSize)
	{
		OutError = FString::Printf(TEXT("'%s': %lld trailing bytes after the last record"), *Header.FileName, FileSize - Pos);
		return false;
	}
	return true;
}
