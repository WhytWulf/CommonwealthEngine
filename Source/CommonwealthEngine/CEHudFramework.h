// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class ACEPlayerController;
class UGameViewportClient;
namespace CEUI { class FSwfLibrary; class SSwfView; namespace As3 { class FMoviePlayer; } }

/**
 * HUDFramework's widgets (its HUDFramework.swf and the mods' widget movies it loads), over the HUD. The game's
 * HUDMenu.swf, patched by the mod, hands HUDFramework the messages its scripts send as notifications
 * ("| HUDFramework | LoadWidget | ... |", "|HUDFramework|GenericUpdate|...|", "| <widget> | <command> | ... |");
 * here the HUD is drawn natively, so HUDFramework.swf runs by itself on a stage the HUD's size (1280x720, laid out as
 * the HUD), set up as it sets itself up inside HUDMenu, and gets those messages the same way (its callback).
 */
class FCEHudFramework
{
public:
	explicit FCEHudFramework(ACEPlayerController* InOwner);
	~FCEHudFramework();

	/** A notification's text that's a HUD widget message ("|...|"), for HUDFramework. */
	static bool IsWidgetMessage(const FString& Text);
	/** Passes a widget message on (starting HUDFramework first). False if HUDFramework isn't installed. */
	bool Message(const FString& Text);
	/** bShown: the HUD is up. */
	void Tick(float DeltaSeconds, bool bShown);

private:
	bool Start();

	TWeakObjectPtr<ACEPlayerController> Owner;
	TWeakObjectPtr<UGameViewportClient> Viewport;
	TSharedPtr<CEUI::FSwfLibrary> Library;
	TUniquePtr<CEUI::As3::FMoviePlayer> Player;
	TSharedPtr<CEUI::SSwfView> View;
	bool bFailed = false;
	/** Messages that came before HUDFramework could start (the game data still loading). */
	TArray<FString> Pending;
	void Deliver(const FString& Text);
};
