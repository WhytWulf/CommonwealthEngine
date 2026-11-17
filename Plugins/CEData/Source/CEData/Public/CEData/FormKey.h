// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Load-order-independent identity of a form: the plugin that created it plus
 * the form's local ID inside that plugin (24 bits).
 *
 * This is what saves and the network protocol store, so reordering plugins or
 * having different client-only plugins never changes a form's identity.
 * Runtime form IDs (with a load-order index in the top byte) are derived from
 * it by FLoadOrder.
 *
 * FName comparison is case-insensitive, matching how plugin filenames behave.
 */
struct CEDATA_API FFormKey
{
	FName Plugin;
	uint32 LocalId = 0;

	FFormKey() = default;
	FFormKey(FName InPlugin, uint32 InLocalId) : Plugin(InPlugin), LocalId(InLocalId & 0x00FFFFFF) {}

	bool IsNull() const { return Plugin.IsNone(); }

	/** "Fallout4.esm:000A7D34" */
	FString ToString() const;

	friend bool operator==(const FFormKey& A, const FFormKey& B) { return A.LocalId == B.LocalId && A.Plugin == B.Plugin; }
	friend bool operator!=(const FFormKey& A, const FFormKey& B) { return !(A == B); }
	friend uint32 GetTypeHash(const FFormKey& Key) { return HashCombine(GetTypeHash(Key.Plugin), ::GetTypeHash(Key.LocalId)); }
	/** Saves: the plugin by file name (load order positions change between games), the id within it. */
	friend FArchive& operator<<(FArchive& Ar, FFormKey& Key)
	{
		FString Name = Key.Plugin.IsNone() ? FString() : Key.Plugin.ToString();
		Ar << Name << Key.LocalId;
		if (Ar.IsLoading()) Key.Plugin = Name.IsEmpty() ? NAME_None : FName(*Name);
		return Ar;
	}
};

namespace CEData
{
	/**
	 * Resolves a form ID as written inside a plugin file. The top byte indexes
	 * the plugin's own master list; an index equal to the number of masters
	 * (or higher) means the plugin itself. Returns a null key for ID 0.
	 */
	CEDATA_API FFormKey ResolveFileFormId(uint32 FileFormId, FName Self, TConstArrayView<FName> Masters);
}
