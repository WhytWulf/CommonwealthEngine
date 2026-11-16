// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class ACEPlayerController;
class UGameViewportClient;
namespace CEUI { class FSwfLibrary; class FSwfNode; class SSwfView; }

/**
 * The HUD, drawn from the game's own HUDMenu.swf: health and action point meters, the compass, the crosshair, the
 * ammo count and the rollover ("E) Take Stimpak") — the movie's instances driven from the player's state, the
 * widgets the engine has nothing for yet kept hidden. Tinted with the user's HUD colour; local to each player.
 */
class FCEHud
{
public:
	explicit FCEHud(ACEPlayerController* InOwner) : Owner(InOwner) {}
	~FCEHud();

	/** bShown: false while a menu or the loading screen covers the view. */
	void Tick(float DeltaSeconds, bool bShown);
	const TSharedPtr<CEUI::FSwfNode>& GetRoot() const { return Root; }

private:
	bool Init();
	void Anchor();
	void UpdateMeters();
	void UpdateCompass(float Bearing);
	void UpdateCrosshair(bool bActivate);
	/** The rollover: what's in reach in front of the player, with the button and what it does. Returns whether shown. */
	bool UpdateRollover();
	void UpdateAmmo();
	CEUI::FSwfNode* Find(const TCHAR* Path) const;
	void Hide(const TCHAR* Path) const;

	TWeakObjectPtr<ACEPlayerController> Owner;
	TWeakObjectPtr<UGameViewportClient> Viewport;
	TSharedPtr<CEUI::FSwfLibrary> Library;
	TSharedPtr<CEUI::FSwfNode> Root;
	TSharedPtr<CEUI::SSwfView> View;
	bool bAdded = false;
	bool bFailed = false;
	/** Where the side groups sit on the 1280-wide stage (moved out to the screen's edges). */
	TMap<FString, FVector2f> Home;
	/** The compass letters (N, E, S, W) and their bearings. */
	TArray<TPair<CEUI::FSwfNode*, float>> Directions;
	CEUI::FSwfNode* RolloverHint = nullptr;
	FString CrosshairState;
	FString RolloverText;
};
