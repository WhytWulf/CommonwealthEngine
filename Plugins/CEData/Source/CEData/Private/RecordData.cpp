// SPDX-License-Identifier: MIT
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"

#include "Misc/Compression.h"
#include "Serialization/Archive.h"

namespace
{
	constexpr uint32 FlagCompressed = 0x40000;
	constexpr uint32 MaxRecordSize = 64 * 1024 * 1024;
}

int32 FRecordData::Count(uint32 Tag) const
{
	int32 N = 0;
	for (const FField& F : Fields)
	{
		N += F.Tag == Tag ? 1 : 0;
	}
	return N;
}

TConstArrayView<uint8> FRecordData::Get(uint32 Tag, int32 Index) const
{
	for (const FField& F : Fields)
	{
		if (F.Tag == Tag && Index-- == 0)
		{
			return TConstArrayView<uint8>(Data.GetData() + F.Offset, F.Size);
		}
	}
	return {};
}

FString FRecordData::GetString(uint32 Tag) const
{
	const TConstArrayView<uint8> Bytes = Get(Tag);
	int32 Len = 0;
	while (Len < Bytes.Num() && Bytes[Len] != 0)
	{
		++Len;
	}
	return FString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Len);
}

FFormKey FRecordData::ResolveFormId(uint32 FileFormId) const
{
	return CEData::ResolveFileFormId(FileFormId, Plugin, Masters);
}

FFormKey FRecordData::GetFormKey(uint32 Tag, int32 Offset) const
{
	if (Offset == 0 && Tag == CEData::MakeTag("NAME") && !BaseOverride.IsNull()) return BaseOverride;
	uint32 Raw = 0;
	return Read(Tag, Offset, Raw) ? ResolveFormId(Raw) : FFormKey();
}

bool FRecordData::ParseFields(FString& OutError)
{
	Fields.Reset();
	int32 Pos = 0;
	uint32 NextSize = 0;
	while (Pos + 6 <= Data.Num())
	{
		FField Field;
		uint16 Size16 = 0;
		FMemory::Memcpy(&Field.Tag, Data.GetData() + Pos, 4);
		FMemory::Memcpy(&Size16, Data.GetData() + Pos + 4, 2);
		Pos += 6;
		Field.Offset = Pos;
		Field.Size = NextSize ? int32(NextSize) : Size16;
		NextSize = 0;
		if (Field.Size < 0 || Pos + Field.Size > Data.Num())
		{
			OutError = FString::Printf(TEXT("%s field %s overruns the record"), *Form.ToString(), *CEData::TagToString(Field.Tag));
			return false;
		}
		if (Field.Tag == CEData::MakeTag("XXXX") && Field.Size >= 4)
		{
			FMemory::Memcpy(&NextSize, Data.GetData() + Pos, 4);
		}
		else
		{
			Fields.Add(Field);
		}
		Pos += Field.Size;
	}
	if (Pos != Data.Num())
	{
		OutError = FString::Printf(TEXT("%s has %d stray bytes after its fields"), *Form.ToString(), Data.Num() - Pos);
		return false;
	}
	return true;
}

bool FRecordData::ReadAt(FArchive& Ar, int64 Offset, FName Plugin, TConstArrayView<FName> Masters, FRecordData& Out, FString& OutError)
{
	Out = FRecordData();
	Out.Plugin = Plugin;
	Out.Masters = TArray<FName>(Masters);

	Ar.Seek(Offset);
	uint32 Size = 0, FormId = 0, VersionControl = 0;
	uint16 Unknown = 0;
	Ar << Out.Type << Size << Out.Flags << FormId << VersionControl << Out.FormVersion << Unknown;
	if (Ar.IsError() || Size > MaxRecordSize || Offset + 24 + int64(Size) > Ar.TotalSize())
	{
		OutError = FString::Printf(TEXT("%s: bad record header at offset %lld"), *Plugin.ToString(), Offset);
		return false;
	}
	Out.Form = CEData::ResolveFileFormId(FormId, Plugin, Masters);

	TArray<uint8> Raw;
	Raw.SetNumUninitialized(Size);
	Ar.Serialize(Raw.GetData(), Size);
	if (Ar.IsError())
	{
		OutError = FString::Printf(TEXT("%s: read error at offset %lld"), *Plugin.ToString(), Offset);
		return false;
	}

	if ((Out.Flags & FlagCompressed) != 0)
	{
		uint32 Unpacked = 0;
		if (Raw.Num() < 4)
		{
			OutError = FString::Printf(TEXT("%s: compressed record too small"), *Out.Form.ToString());
			return false;
		}
		FMemory::Memcpy(&Unpacked, Raw.GetData(), 4);
		if (Unpacked > MaxRecordSize)
		{
			OutError = FString::Printf(TEXT("%s: compressed record claims %u bytes"), *Out.Form.ToString(), Unpacked);
			return false;
		}
		Out.Data.SetNumUninitialized(Unpacked);
		// A record can be "compressed" to zero bytes (seen in real mods); zlib can't
		// be asked for an empty output, and there's nothing to decode anyway.
		if (Unpacked > 0 && !FCompression::UncompressMemory(NAME_Zlib, Out.Data.GetData(), Unpacked, Raw.GetData() + 4, Raw.Num() - 4))
		{
			OutError = FString::Printf(TEXT("%s: decompression failed"), *Out.Form.ToString());
			return false;
		}
	}
	else
	{
		Out.Data = MoveTemp(Raw);
	}
	return Out.ParseFields(OutError);
}
