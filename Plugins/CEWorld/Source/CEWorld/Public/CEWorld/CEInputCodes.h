// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "InputCoreTypes.h"

/**
 * Key codes as script extenders give them to scripts (RegisterForKey, OnKeyDown, Input.GetMappedKey, MCM hotkeys):
 * Windows virtual-key codes for the keyboard (what the game's input events carry), 256+ for mouse buttons (256 left, 257 right, 258 middle, 259-263 the rest,
 * 264/265 wheel up/down), 266+ for gamepad buttons. And the game's control names with their default keys.
 */
namespace CEWorld
{
	/** The scan code of a key, 0 if it has none. */
	CEWORLD_API int32 ScanCodeOf(const FKey& Key);
	/** The key with a scan code (EKeys::Invalid if none). */
	CEWORLD_API FKey KeyOfScanCode(int32 Code);
	/** A control's default key (keyboard and mouse), 0 if the control isn't known ("Activate" -> E). */
	CEWORLD_API int32 DefaultControlKey(const FString& Control);
	/** The control a key is the default for, empty if none. */
	CEWORLD_API FString ControlOfKey(int32 Code);
}
