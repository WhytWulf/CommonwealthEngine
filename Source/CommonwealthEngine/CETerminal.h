// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CEAppearance.h"
#include "CETerminal.generated.h"

/**
 * A terminal screen as the server worked it out for one player (conditions are the scripts' business, so the
 * server decides what shows): the header, the body texts that hold, the menu lines that hold, and a page of text
 * when a line showing one was picked. The player's choices go back with ServerTerminalChoose.
 */
USTRUCT()
struct FCETerminalPage
{
	GENERATED_BODY()

	/** Refresh: the same page again, as it is now; dropped if the player isn't on it any more. */
	enum ENav : uint8 { Open, Push, Replace, ToTop, Refresh };

	/** The placed terminal, the terminal it opened on, and the (sub)terminal this page is. */
	UPROPERTY() FCEFormRef Reference;
	UPROPERTY() FCEFormRef Root;
	UPROPERTY() FCEFormRef Terminal;
	/** How it goes on the player's stack of pages (ENav). */
	UPROPERTY() uint8 Nav = Open;
	UPROPERTY() FString Header;
	UPROPERTY() FString Body;
	UPROPERTY() TArray<FString> Items;
	/** Each line's item id (ITID), to answer with. */
	UPROPERTY() TArray<int32> ItemIds;
	/** A page of text shown over the menu (a "display text" line picked); empty for the menu. */
	UPROPERTY() FString Text;
};
