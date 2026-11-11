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

	int64 Pos = 0;
	while (Pos + 24 <= FileSize)
	{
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
			if (Size < 24 || Pos + Size > FileSize)
			{
				OutError = FString::Printf(TEXT("'%s': corrupt group at offset %lld"), *Header.FileName, Pos);
				return false;
			}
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
