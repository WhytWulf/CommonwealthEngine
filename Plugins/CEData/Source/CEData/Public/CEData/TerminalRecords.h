// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/Conditions.h"

struct FRecordData;

/**
 * A terminal (TERM): its header and body texts and its menu. Texts are given as field indices into the record
 * (localized plugins store string ids; the game data resolves them). Format per public xEdit definitions.
 */
struct CEDATA_API FTerminalInfo
{
	enum class EItemType : uint8 { Submenu = 4, ReturnToTop = 5, ForceRedraw = 6, DisplayText = 8 };

	struct FBody
	{
		int32 TextField = INDEX_NONE;
		TArray<FCondition> Conditions;
	};
	struct FItem
	{
		/** ITXT: the line shown in the menu. */
		int32 TextField = INDEX_NONE;
		/** ANAM. */
		uint8 Type = 0;
		/** ITID: what its script fragment and OnMenuItemRun know it by. */
		uint16 Id = 0;
		/** UNAM: the page it shows (DisplayText). */
		int32 ShowField = INDEX_NONE;
		/** TNAM: the terminal it opens (Submenu). */
		FFormKey Submenu;
		TArray<FCondition> Conditions;
	};

	/** WNAM: the welcome line at the top. */
	int32 HeaderField = INDEX_NONE;
	TArray<FBody> Bodies;
	TArray<FItem> Items;
};

namespace CEData
{
	CEDATA_API bool DecodeTerminal(const FRecordData& Record, FTerminalInfo& Out);
}
