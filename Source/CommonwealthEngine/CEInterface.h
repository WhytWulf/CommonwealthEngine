// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEUI/SwfLibrary.h"

class FCEGameData;
class UGameInstance;
namespace CEUI { class FSwfNode; class SSwfView; }

namespace CEInterface
{
	/** The game's interface movies (Interface/*.swf from the loaded data), once the game data is ready; else null. */
	TSharedPtr<CEUI::FSwfLibrary> GetLibrary(UGameInstance* Instance);

	/**
	 * The HUD colour and the Pip-Boy colour (sRGB 0..1), as Settings' "HUD and Pip-Boy colour" says: Fallout green (the
	 * game's defaults) or another preset, or the game's settings (the user's Fallout4Prefs.ini if found, else the defaults).
	 * Cheap: menus may read it every frame.
	 */
	FLinearColor GetHudColor();
	FLinearColor GetPipBoyColor();
	/** The opacity of the dark outline drawn behind the HUD (Settings' "HUD outline"); 0 for none. */
	float GetHudShadow();

	/**
	 * A name without the sorting tags modlists add for icon UIs: leading "[RadFood] " / "(Mod) " / "{Tag} " and the
	 * components FIS appends ("Shovel{{{Steel, Wood}}}" is "Shovel"). FallUI shows them as icons; without its scripts
	 * they're noise.
	 */
	FString WithoutTags(FString Name);

	/** Flash HTML text as plain text: <br> and </p> become line breaks, other tags go, &lt; &gt; &amp; &quot; decoded. */
	FString PlainFromHtml(FString Text);

	/**
	 * Whether a weapon or apparel with these mods on (Attached: the holder's, a legendary's that the legendary quest
	 * fitted; and its own default ones) is a legendary: one of them fits a legendary attach point (its keyword's editor
	 * ID names it, "ap_Legendary"), as the legendary quest's mods do. The menus' isLegendary / LegendaryIcon_mc star.
	 */
	/**
	 * A list entry's markers after its name, as the game's entry scripts lay them out (ItemListEntry, InvListEntry): the
	 * first shown one Gap past the end of the name's line (its getLineMetrics width; no further than the field, as the
	 * game cuts the name to it), each next one half the one before's width + 10 further. Hidden ones take no room.
	 */
	void PlaceEntryIcons(const CEUI::SSwfView& View, const CEUI::FSwfNode& Text, float Gap, TConstArrayView<CEUI::FSwfNode*> Icons);

	bool IsLegendary(const TSharedPtr<const FCEGameData>& Data, const FFormKey& Item, TConstArrayView<FFormKey> Attached);
}
