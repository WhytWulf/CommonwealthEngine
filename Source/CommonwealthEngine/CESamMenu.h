// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class ACEPlayerController;

/**
 * The Screen Archer Menu (ScreenArcherMenu.dll's Interface/ScreenArcherMenu.swf), stage 1: posing. The movie runs as
 * a custom menu (FCECustomMenus); its BGSCodeObj is filled here: the menus (F4SE/Plugins/SAM/Data, Extensions and
 * Override JSON, read through the game data) compiled to the objects the movie reads, and the "sam" functions those
 * menus name, done over CESam (CESamPosing.h) for posing, idles, poses and positioning, a free camera and a pause.
 * Every other page answers "not supported". Posing edits are the host's; a client's menu says so and changes nothing.
 *
 * `sm` toggles it (also `sm reloadmenus`, `sm flycam`, `sm pause`, `sm close`); SAM's natives reach it through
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
}
