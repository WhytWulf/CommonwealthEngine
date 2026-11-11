// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class FArchive;

/**
 * The TES4 header record at the start of every plugin (ESM/ESP/ESL), written
 * from public community documentation of the format.
 */
struct CEDATA_API FPluginHeader
{
	/** File name as on disk, e.g. "Fallout4.esm". */
	FString FileName;

	/** Raw TES4 record flags. */
	uint32 RecordFlags = 0;
	uint16 FormVersion = 0;

	/** HEDR */
	float Version = 0.f;
	int32 NumRecords = 0;
	uint32 NextObjectId = 0;

	FString Author;
	FString Description;
	TArray<FString> Masters;

	/** Loads in the master section: ESM flag, or .esm/.esl extension. */
	bool IsMaster() const;
	/** Uses the shared light (FE) slot: ESL flag, or .esl extension. */
	bool IsLight() const;
	/** Strings live in separate .strings files. */
	bool IsLocalized() const { return (RecordFlags & 0x80) != 0; }

	TArray<FName> MasterNames() const;

	/** Reads only the header record. FileName is set from the path. */
	static bool ReadFromFile(const FString& FilePath, FPluginHeader& Out, FString& OutError);
	static bool Read(FArchive& Ar, const FString& FileName, FPluginHeader& Out, FString& OutError);
};

namespace CEData
{
	/** "TES4" style four-character tag from a little-endian uint32. */
	CEDATA_API FString TagToString(uint32 Tag);
	constexpr uint32 MakeTag(const char (&S)[5]) { return uint32(uint8(S[0])) | (uint32(uint8(S[1])) << 8) | (uint32(uint8(S[2])) << 16) | (uint32(uint8(S[3])) << 24); }
}
