// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class ACEPlayerController;
class UGameViewportClient;
namespace CEUI { class FSwfLibrary; class FSwfNode; class SSwfView; namespace As3 { class FMoviePlayer; } }

/**
 * HUDFramework's widgets (its HUDFramework.swf and the mods' widget movies it loads), over the HUD. The game's
 * HUDMenu.swf, patched by the mod, hands HUDFramework the messages its scripts send as notifications
 * ("| HUDFramework | LoadWidget | ... |", "|HUDFramework|GenericUpdate|...|", "| <widget> | <command> | ... |");
 * here the HUD is drawn natively, so HUDFramework.swf runs by itself on a stage the HUD's size (1280x720, laid out as
 * the HUD), set up as it sets itself up inside HUDMenu, and gets those messages the same way (its callback).
 *
 * The native HUD's movie is shown to these scripts as HUDMenu (the stage's first child, as widgets inside the game's
 * HUD find it: iHUD moves and reads its meters, compass and crosshair), and Papyrus UI.Get / Set / Invoke / Load on
 * "HUDMenu" reach it through this player (FCECustomMenus): its clips change, the HUD draws them.
 */
class FCEHudFramework
{
public:
	/** HudRoot: the native HUD's movie (null while it isn't made yet). */
	FCEHudFramework(ACEPlayerController* InOwner, TFunction<TSharedPtr<CEUI::FSwfNode>()> InHudRoot);
	~FCEHudFramework();

	/** A notification's text that's a HUD widget message ("|...|"), for HUDFramework. */
	static bool IsWidgetMessage(const FString& Text);
	/** Passes a widget message on (starting HUDFramework first). False if HUDFramework isn't installed. */
	bool Message(const FString& Text);
	/** bShown: the HUD is up. Starts HUDFramework once it can (when it's installed). */
	void Tick(float DeltaSeconds, bool bShown);
	/** A value scripts read on one of the HUD's clips (its path in the HUD movie), as the HUD movie's own scripts keep
	 *  it there: a meter's Percent (0-1). Nothing until the HUD is shown to the scripts. */
	void SetHudNumber(const TCHAR* ClipPath, const TCHAR* Property, double Value);

private:
	bool Start();
	/** Shows the HUD's movie to the scripts as HUDMenu (once there's one), and offers it to Papyrus's UI functions. */
	void AttachHud();

	TWeakObjectPtr<ACEPlayerController> Owner;
	TWeakObjectPtr<UGameViewportClient> Viewport;
	TSharedPtr<CEUI::FSwfLibrary> Library;
	/** Shared so the custom menus can hold it weakly (UI.* on "HUDMenu"). */
	TSharedPtr<CEUI::As3::FMoviePlayer> Player;
	TSharedPtr<CEUI::SSwfView> View;
	bool bFailed = false;
	TFunction<TSharedPtr<CEUI::FSwfNode>()> HudRoot;
	/** The HUD movie shown to the scripts (kept: the HUD's own goes with the HUD). */
	TSharedPtr<CEUI::FSwfNode> AttachedHud;
	/** Until the next binding of clips the HUD placed since. */
	float RefreshIn = 0.f;
	/** Messages that came before HUDFramework could start (the game data still loading). */
	TArray<FString> Pending;
	void Deliver(const FString& Text);
};
