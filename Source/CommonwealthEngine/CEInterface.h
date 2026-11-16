// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEUI/SwfLibrary.h"

class UGameInstance;

namespace CEInterface
{
	/** The game's interface movies (Interface/*.swf from the loaded data), once the game data is ready; else null. */
	TSharedPtr<CEUI::FSwfLibrary> GetLibrary(UGameInstance* Instance);

	/** The HUD colour and the Pip-Boy colour (sRGB 0..1): the user's Fallout4Prefs.ini if found, else the game's defaults. */
	FLinearColor GetHudColor();
	FLinearColor GetPipBoyColor();
}
