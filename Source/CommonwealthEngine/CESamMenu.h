// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class ACEPlayerController;

/**
 * The Screen Archer Menu (ScreenArcherMenu.dll's Interface/ScreenArcherMenu.swf), stage 1: posing. The movie runs as
 * a custom menu (FCECustomMenus); its BGSCodeObj is filled here: the menus (F4SE/Plugins/SAM/Data, Extensions and
 * Override JSON, read through the game data) compiled to the objects the movie reads, and the "sam" functions those
 * menus name, done over CESam (CESamPosing.h) for posing, idles, poses and positioning, a free camera and a pause.
 * The Looks pages work too (the Looks menu on the player, body morphs, hair and hair colour; CESamLooks.h). Every other
 * page answers "not supported" (and logs it once). Edits are the host's; a client's menu says so and changes nothing.
 *
 * `sm` toggles it (also `sm reloadmenus`, `sm flycam`, `sm pause`, `sm close`; for tests `sm open <menu>` opens a page
 * and `sm call <function> [args]` calls a code object function and logs its result); SAM's natives reach it through
 * UCEScriptSubsystem::SamMenuCommand / SamLatentReply.
 */
namespace CESamMenu
{
	/** The local player's custom menus were made / are going (FCECustomMenus's constructor and destructor). */
	void Attach(ACEPlayerController* PC);
	void Detach(ACEPlayerController* PC);

	bool Open(ACEPlayerController* PC);
	void Close();
	bool IsOpen();

	/** A menu's JSON (one SAM/Data file) compiled as the movie reads it, as JSON text, and the functions in it the
	 *  movie couldn't call ("path: why"). Empty text if it isn't a JSON object. For tests. */
	FString CompileMenuJson(const FString& Json, TArray<FString>& OutBadFunctions);
}
