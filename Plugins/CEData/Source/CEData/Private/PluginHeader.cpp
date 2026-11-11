// SPDX-License-Identifier: MIT
#include "CEData/PluginHeader.h"

#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Serialization/Archive.h"

namespace
{
	constexpr uint32 FlagMaster = 0x1;
	constexpr uint32 FlagLight = 0x200;
	constexpr uint32 MaxHeaderSize = 16 * 1024 * 1024;

	FString ReadZString(const uint8* Data, int32 Size)
	{
		int32 Len = 0;
		while (Len < Size && Data[Len] != 0)
		{
			++Len;
		}
		return FString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(Data), Len);
	}

	bool HasExtension(const FString& FileName, const TCHAR* Ext)
	{
		return FPaths::GetExtension(FileName).Equals(Ext, ESearchCase::IgnoreCase);
	}
}

FString CEData::TagToString(uint32 Tag)
{
	ANSICHAR Chars[5] = { ANSICHAR(Tag & 0xFF), ANSICHAR((Tag >> 8) & 0xFF), ANSICHAR((Tag >> 16) & 0xFF), ANSICHAR(Tag >> 24), 0 };
	return FString(Chars);
}

bool FPluginHeader::IsMaster() const
{
	return (RecordFlags & FlagMaster) != 0 || HasExtension(FileName, TEXT("esm")) || HasExtension(FileName, TEXT("esl"));
}

bool FPluginHeader::IsLight() const
{
	return (RecordFlags & FlagLight) != 0 || HasExtension(FileName, TEXT("esl"));
}

TArray<FName> FPluginHeader::MasterNames() const
{
	TArray<FName> Names;
	Names.Reserve(Masters.Num());
	for (const FString& Master : Masters)
	{
		Names.Add(FName(*Master));
	}
	return Names;
}

bool FPluginHeader::ReadFromFile(const FString& FilePath, FPluginHeader& Out, FString& OutError)
{
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*FilePath));
	if (!Reader)
	{
		OutError = FString::Printf(TEXT("Cannot open '%s'"), *FilePath);
		return false;
	}
	return Read(*Reader, FPaths::GetCleanFilename(FilePath), Out, OutError);
}

bool FPluginHeader::Read(FArchive& Ar, const FString& FileName, FPluginHeader& Out, FString& OutError)
{
	Out = FPluginHeader();
	Out.FileName = FileName;

	uint32 Type = 0, DataSize = 0, FormId = 0, VersionControl = 0;
	uint16 Unknown = 0;
	Ar << Type << DataSize << Out.RecordFlags << FormId << VersionControl << Out.FormVersion << Unknown;

	if (Ar.IsError() || Type != CEData::MakeTag("TES4"))
	{
		OutError = FString::Printf(TEXT("'%s' is not a plugin (no TES4 header)"), *FileName);
		return false;
	}
	if (DataSize > MaxHeaderSize || int64(DataSize) > Ar.TotalSize() - Ar.Tell())
	{
		OutError = FString::Printf(TEXT("'%s' has a corrupt header size"), *FileName);
		return false;
	}

	TArray<uint8> Data;
	Data.SetNumUninitialized(DataSize);
	Ar.Serialize(Data.GetData(), DataSize);
	if (Ar.IsError())
	{
		OutError = FString::Printf(TEXT("'%s' header is truncated"), *FileName);
		return false;
	}

	// Subrecords: 4-byte tag, 2-byte size; XXXX gives a 32-bit size for the next one.
	int64 Pos = 0;
	uint32 NextSizeOverride = 0;
	while (Pos + 6 <= DataSize)
	{
		uint32 Tag = 0;
		uint16 Size16 = 0;
		FMemory::Memcpy(&Tag, Data.GetData() + Pos, 4);
		FMemory::Memcpy(&Size16, Data.GetData() + Pos + 4, 2);
		Pos += 6;

		const uint32 Size = NextSizeOverride ? NextSizeOverride : Size16;
		NextSizeOverride = 0;
		if (Pos + Size > DataSize)
		{
			OutError = FString::Printf(TEXT("'%s' header subrecord %s overruns the record"), *FileName, *CEData::TagToString(Tag));
			return false;
		}
		const uint8* Sub = Data.GetData() + Pos;

		if (Tag == CEData::MakeTag("XXXX") && Size >= 4)
		{
			FMemory::Memcpy(&NextSizeOverride, Sub, 4);
		}
		else if (Tag == CEData::MakeTag("HEDR") && Size >= 12)
		{
			FMemory::Memcpy(&Out.Version, Sub, 4);
			FMemory::Memcpy(&Out.NumRecords, Sub + 4, 4);
			FMemory::Memcpy(&Out.NextObjectId, Sub + 8, 4);
		}
		else if (Tag == CEData::MakeTag("CNAM"))
		{
			Out.Author = ReadZString(Sub, Size);
		}
		else if (Tag == CEData::MakeTag("SNAM"))
		{
			Out.Description = ReadZString(Sub, Size);
		}
		else if (Tag == CEData::MakeTag("MAST"))
		{
			Out.Masters.Add(ReadZString(Sub, Size));
		}
		Pos += Size;
	}
	return true;
}
