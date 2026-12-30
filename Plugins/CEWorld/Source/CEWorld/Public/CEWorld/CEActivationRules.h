// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Which placed object E uses (ACECellActor::ResolveActivation), as pure rules: what the crosshair is straight on wins
 * over the guesses activation makes for things that barely collide (an object whose middle passes near the line of
 * sight, a door's box the ray enters, the lid nearest the hit). The HUD's prompt and the activation share one
 * resolver, so these rules decide both.
 */
namespace CEActivation
{
	/** Taken into the inventory when used (weapons, ammo, junk, food...). */
	CEWORLD_API bool IsPickupType(uint32 BaseType);
	/**
	 * Something the crosshair can be put straight on to use: an item, a container, a terminal, furniture, a door, or
	 * an activator with a script (a caps stash, a button). An activator without one is scenery to E.
	 */
	CEWORLD_API bool IsDirectlyUsable(uint32 BaseType, bool bScripted);
	/**
	 * May a guess of type GuessType (found by nearness, not hit) take the activation when the ray hit something of
	 * DirectType (0: nothing of this cell)? Only when what was hit isn't usable itself.
	 */
	CEWORLD_API bool MayGuessOver(uint32 DirectType, bool bDirectScripted, uint32 GuessType);
}
