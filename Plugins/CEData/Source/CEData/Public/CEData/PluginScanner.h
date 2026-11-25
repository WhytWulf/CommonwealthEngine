// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "Templates/Function.h"

struct FPluginHeader;

/** One record found while scanning a plugin (header only; data not decoded). */
struct CEDATA_API FPluginRecordInfo
{
	uint32 Type = 0;
	uint32 Flags = 0;
	FFormKey Form;
	/** File offset of the record header. */
	int64 Offset = 0;
	uint32 DataSize = 0;
	/** True if the plugin creates this form; false if it overrides another plugin's form. */
	bool bNewForm = false;
	/**
	 * For records inside a cell's children groups (placed references, actors,
	 * navmeshes...): the cell they belong to. For dialogue responses (INFO, group type 7): their topic (DIAL).
	 * Null otherwise.
	 */
	FFormKey Cell;
	/** For records inside a worldspace's children (exterior cells, their references, LAND): the worldspace. */
	FFormKey World;
	/** Type of the innermost group holding the record (1 = worldspace children, 5 = exterior sub-block, 9 = temporary children...). -1 at top level. */
	int32 GroupType = -1;

	bool IsDeleted() const { return (Flags & 0x20) != 0; }
	/** Placed references: persistent (always about, wherever the player is). */
	bool IsPersistent() const { return (Flags & 0x400) != 0; }
	bool IsCompressed() const { return (Flags & 0x40000) != 0; }
};

/** Summary of a whole plugin's contents. */
struct CEDATA_API FPluginScanResult
{
	TMap<uint32, int32> RecordsByType;
	int32 NumRecords = 0;
	int32 NumGroups = 0;
	int32 NumNewForms = 0;
	int32 NumOverrides = 0;
	int32 NumDeleted = 0;
	int32 NumCompressed = 0;
};

namespace CEData
{
	/**
	 * Walks every group and record in a plugin, reading only record headers,
	 * so it's fast even for Fallout4.esm. The optional visitor sees each record.
	 */
	CEDATA_API bool ScanPlugin(const FString& FilePath, const FPluginHeader& Header, FPluginScanResult& Out, FString& OutError,
		TFunction<void(const FPluginRecordInfo&)> Visitor = nullptr);
}
