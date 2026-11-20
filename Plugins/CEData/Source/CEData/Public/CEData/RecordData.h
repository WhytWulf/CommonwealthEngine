// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FArchive;

/**
 * One record's decoded subrecords (decompressed if the record was
 * compressed). Field values are read from the raw bytes on demand.
 * Format details follow public community documentation (xEdit definitions).
 */
struct CEDATA_API FRecordData
{
	struct FField
	{
		uint32 Tag = 0;
		int32 Offset = 0;
		int32 Size = 0;
	};

	uint32 Type = 0;
	uint32 Flags = 0;
	uint16 FormVersion = 0;
	FFormKey Form;
	/** Plugin the record was read from, and its masters (to resolve form IDs in fields). */
	FName Plugin;
	TArray<FName> Masters;

	TArray<uint8> Data;
	TArray<FField> Fields;
	/** Placed references: the base a Base Object Swapper file gives it instead of its NAME (FBaseObjectSwapper). */
	FFormKey BaseOverride;

	bool IsDeleted() const { return (Flags & 0x20) != 0; }
	bool IsInitiallyDisabled() const { return (Flags & 0x800) != 0; }

	int32 Count(uint32 Tag) const;
	/** Bytes of the Index-th field with this tag; empty if absent. */
	TConstArrayView<uint8> Get(uint32 Tag, int32 Index = 0) const;
	bool Has(uint32 Tag) const { return Count(Tag) > 0; }

	/** Zero-terminated string field (Windows-1252 treated as Latin-1). */
	FString GetString(uint32 Tag) const;
	/** A form ID field, resolved to a form key. Null if absent or zero. */
	FFormKey GetFormKey(uint32 Tag, int32 Offset = 0) const;
	FFormKey ResolveFormId(uint32 FileFormId) const;

	template <typename T>
	bool Read(uint32 Tag, int32 Offset, T& Out, int32 Index = 0) const
	{
		const TConstArrayView<uint8> Bytes = Get(Tag, Index);
		if (Offset < 0 || Offset + int32(sizeof(T)) > Bytes.Num())
		{
			return false;
		}
		FMemory::Memcpy(&Out, Bytes.GetData() + Offset, sizeof(T));
		return true;
	}

	/**
	 * Reads the record whose header starts at Offset. Handles zlib-compressed
	 * records and XXXX (oversized) fields.
	 */
	static bool ReadAt(FArchive& Ar, int64 Offset, FName Plugin, TConstArrayView<FName> Masters, FRecordData& Out, FString& OutError);

	/** Parses already-decompressed subrecord bytes into Fields. */
	bool ParseFields(FString& OutError);
};
