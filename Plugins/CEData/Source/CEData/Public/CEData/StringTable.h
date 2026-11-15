// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * A localized plugin's strings (Strings\<plugin>_<language>.STRINGS / .DLSTRINGS / .ILSTRINGS): names, descriptions
 * and dialogue that records refer to by number instead of holding the text. Layout: count, data size, a directory of
 * (id, offset into the data), then the data: zero-terminated strings, or for DL/IL files each preceded by its length.
 */
namespace CEData
{
	CEDATA_API bool ParseStringTable(TConstArrayView<uint8> File, bool bLengthPrefixed, TMap<uint32, FString>& Out, FString& OutError);
	/** The table's file paths for a plugin ("Fallout4.esm", "en"): strings/fallout4_en.strings and the DL / IL ones. */
	CEDATA_API TArray<FString> StringTablePaths(const FString& Plugin, const FString& Language);
}
