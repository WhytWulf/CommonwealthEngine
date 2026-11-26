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

void FRecordData::AppendField(TArray<uint8>& Data, uint32 Tag, TConstArrayView<uint8> Bytes)
{
	auto Put = [&Data](const void* P, int32 N) { Data.Append(static_cast<const uint8*>(P), N); };
	if (Bytes.Num() > 0xFFFF)
	{
		const uint32 X = CEData::MakeTag("XXXX");
		const uint16 Four = 4, Zero = 0;
		const uint32 Size = uint32(Bytes.Num());
		Put(&X, 4); Put(&Four, 2); Put(&Size, 4);
		Put(&Tag, 4); Put(&Zero, 2);
	}
	else
	{
		const uint16 Size = uint16(Bytes.Num());
		Put(&Tag, 4); Put(&Size, 2);
	}
	Data.Append(Bytes.GetData(), Bytes.Num());
}

namespace
{
	/** Fields that belong with the one before them (a condition's string parameters) group under its tag. */
	uint32 GroupTag(uint32 Tag)
	{
		if (Tag == CEData::MakeTag("CIS1") || Tag == CEData::MakeTag("CIS2")) return CEData::MakeTag("CTDA");
		return Tag;
	}

	/** A quest's sections: 0 before NEXT (dialogue conditions...), 1 from NEXT (event conditions), 2 stages, 3 objectives, 4 aliases. */
	TArray<int32> QuestSections(const FRecordData& R)
	{
		TArray<int32> Out;
		int32 S = 0;
		for (const FRecordData::FField& F : R.Fields)
		{
			if (F.Tag == CEData::MakeTag("NEXT") && S < 1) S = 1;
			else if (F.Tag == CEData::MakeTag("INDX") && S < 2) S = 2;
			else if (F.Tag == CEData::MakeTag("QOBJ") && S < 3) S = 3;
			else if ((F.Tag == CEData::MakeTag("ANAM") || F.Tag == CEData::MakeTag("ALST") || F.Tag == CEData::MakeTag("ALLS")) && S < 4) S = 4;
			Out.Add(S);
		}
		return Out;
	}
}

bool CEData::MergePartialRecord(const FRecordData& Base, const FRecordData& Partial, FRecordData& Out)
{
	const uint32 Edid = MakeTag("EDID"), Next = MakeTag("NEXT");
	bool bChanges = false;
	for (const FRecordData::FField& F : Partial.Fields) bChanges |= F.Tag != Edid;
	if (!bChanges)
	{
		Out = Base;
		return true;
	}
	// The partial's form IDs read against its masters; the earlier version's must read the same against them.
	if (Base.Plugin != Partial.Plugin)
	{
		if (Partial.Masters.Num() <= Base.Masters.Num() || Partial.Masters[Base.Masters.Num()] != Base.Plugin) return false;
		for (int32 i = 0; i < Base.Masters.Num(); ++i) if (Partial.Masters[i] != Base.Masters[i]) return false;
	}
	const bool bQuest = Partial.Type == MakeTag("QUST");
	const TArray<int32> BaseSection = bQuest ? QuestSections(Base) : TArray<int32>();
	const TArray<int32> PartSection = bQuest ? QuestSections(Partial) : TArray<int32>();
	auto SectionOf = [bQuest](const TArray<int32>& Sections, int32 i) { return bQuest ? Sections[i] : 0; };
	const int32 NumSections = bQuest ? 5 : 1;

	TArray<uint8> Data;
	auto Emit = [&Data](const FRecordData& R, const FRecordData::FField& F) { FRecordData::AppendField(Data, F.Tag, TConstArrayView<uint8>(R.Data.GetData() + F.Offset, F.Size)); };
	for (int32 Section = 0; Section < NumSections; ++Section)
	{
		TSet<uint32> PartialTags;
		bool bPartialHas = false;
		for (int32 i = 0; i < Partial.Fields.Num(); ++i)
		{
			if (SectionOf(PartSection, i) != Section) continue;
			PartialTags.Add(GroupTag(Partial.Fields[i].Tag));
			bPartialHas |= Partial.Fields[i].Tag != Edid && Partial.Fields[i].Tag != Next;
		}
		if (Section >= 2 && bPartialHas)
		{
			// Stages, objectives and aliases are lists: the partial's replace the earlier ones whole.
			for (int32 i = 0; i < Partial.Fields.Num(); ++i) if (SectionOf(PartSection, i) == Section) Emit(Partial, Partial.Fields[i]);
			continue;
		}
		// Field by field: each kind the partial has replaces that kind, where it first was.
		TSet<uint32> Done;
		for (int32 i = 0; i < Base.Fields.Num(); ++i)
		{
			if (SectionOf(BaseSection, i) != Section) continue;
			const uint32 Group = GroupTag(Base.Fields[i].Tag);
			if (!PartialTags.Contains(Group)) { Emit(Base, Base.Fields[i]); continue; }
			if (Done.Contains(Group)) continue;
			Done.Add(Group);
			for (int32 j = 0; j < Partial.Fields.Num(); ++j)
			{
				if (SectionOf(PartSection, j) == Section && GroupTag(Partial.Fields[j].Tag) == Group) Emit(Partial, Partial.Fields[j]);
			}
		}
		for (int32 j = 0; j < Partial.Fields.Num(); ++j)
		{
			if (SectionOf(PartSection, j) == Section && !Done.Contains(GroupTag(Partial.Fields[j].Tag))) Emit(Partial, Partial.Fields[j]);
		}
	}
	FRecordData Merged;
	Merged.Type = Partial.Type;
	Merged.Flags = Partial.Flags & ~FRecordData::FlagPartialForm;
	Merged.FormVersion = Partial.FormVersion;
	Merged.Form = Partial.Form;
	Merged.Plugin = Partial.Plugin;
	Merged.Masters = Partial.Masters;
	Merged.BaseOverride = Partial.BaseOverride;
	Merged.Data = MoveTemp(Data);
	FString Error;
	if (!Merged.ParseFields(Error)) return false;
	Out = MoveTemp(Merged);
	return true;
}
