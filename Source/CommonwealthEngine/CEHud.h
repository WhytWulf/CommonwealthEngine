// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEJournal.h"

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
	explicit FCEHud(ACEPlayerController* InOwner);
	~FCEHud();

	/** bShown: false while a menu or the loading screen covers the view. */
	void Tick(float DeltaSeconds, bool bShown);
	/**
	 * The dialogue menu's HUD: only the subtitles stay (the game keeps what's said up while a reply is chosen), moved by
	 * Offset (stage units; XDI's fSubtitlesX/Y through the game's SetSubtitlePosition). Off puts everything back.
	 */
	void SetDialogueMode(bool bOn, const FVector2f& Offset = FVector2f::ZeroVector);
	bool IsDialogueMode() const { return bDialogueMode; }
	const TSharedPtr<CEUI::FSwfNode>& GetRoot() const { return Root; }
	/** A line in the top-left messages (Debug.Notification, "X added"): the movie's HUDMessageItem, queued. HUD widget
	 *  messages ("|...|", HUDFramework's) go to the widgets instead. */
	void PushMessage(const FString& Text);
	/** A spoken line's subtitle (and who says it), shown for Seconds. */
	void ShowSubtitle(const FString& Speaker, const FString& Text, float Seconds);
	void HideSubtitle();
	/** A quest update: the quest's name with "added" / "completed" / "failed" over its objectives, as the game shows. */
	void PushQuest(const FCEQuestNotice& Notice);
	/** A featured item taken: its message in the list and its animated Vault Boy (Swf, under Interface/) top left. */
	void ShowFeatured(const FString& Text, const FString& Swf, float Seconds);
	/**
	 * Scripts' UI.Set / UI.Get on the HUD movie (F4SE): "root1.<instance path>.<property>", the property visible,
	 * alpha / _alpha (0-100) or text / htmlText. False / unset if the movie has no such instance or property.
	 */
	bool SetScriptValue(const FString& Path, const FString& Value);
	TOptional<FString> GetScriptValue(const FString& Path);

private:
	bool Init();
	/** HUDFramework's side (made once, started when it can be). */
	void MakeWidgets();
	void Anchor();
	void UpdateMeters();
	void UpdateCompass(float Bearing);
	void UpdateCrosshair(bool bActivate);
	void LayoutRolloverHint();
	/** The item card under the rollover: what the item in reach does, is made of, weighs and is worth (null: none). */
	void ShowItemCard(const class FCEGameData* Data, const FFormKey& Item);
	/** The rollover: what's in reach in front of the player, with the button and what it does. Returns whether shown. */
	bool UpdateRollover();
	void UpdateAmmo();
	/** Plays the queued messages and quest updates (bShown false: time still passes, nothing new starts). */
	void UpdateNotifications(float DeltaSeconds, bool bShown);
	/** Lays out a holder's items top-down; drops those whose animation ended. */
	/** Stacks the items down the holder by their heights; TextPath (in each item) is measured so wrapped text gets its lines. */
	void Restack(CEUI::FSwfNode* Holder, TArray<TWeakPtr<CEUI::FSwfNode>>& Items, int32 EndFrameLabelOrLast, const TCHAR* TextPath = nullptr);
	CEUI::FSwfNode* Find(const TCHAR* Path) const;
	void Hide(const TCHAR* Path) const;
	void HideUnfilled(const TCHAR* Path);

	TWeakObjectPtr<ACEPlayerController> Owner;
	/** HUDFramework's widgets (CEHudFramework.h), started by their first message. */
	TUniquePtr<class FCEHudFramework> Widgets;
	TWeakObjectPtr<UGameViewportClient> Viewport;
	TSharedPtr<CEUI::FSwfLibrary> Library;
	TSharedPtr<CEUI::FSwfNode> Root;
	TSharedPtr<CEUI::SSwfView> View;
	bool bAdded = false;
	bool bFailed = false;
	/** Where the side groups sit on the 1280-wide stage (moved out to the screen's edges). */
	TMap<FString, FVector2f> Home;
	/** The compass letters (N, E, S, W) and their bearings. Clips the engine added are held weakly: scripts can take
	 *  them out of the movie now (HUD widgets see it as HUDMenu), and one gone is skipped. */
	TArray<TPair<TWeakPtr<CEUI::FSwfNode>, float>> Directions;
	TWeakPtr<CEUI::FSwfNode> RolloverHint;
	/** A workbench's second hint: R) Transfer. */
	TWeakPtr<CEUI::FSwfNode> TransferHint;
	FString CrosshairState;
	FString RolloverText;
	TArray<TWeakPtr<CEUI::FSwfNode>> ItemCardRows;
	FFormKey ItemCardShown;
	/** The record edits' revision the card was made with (a script's edit shows at once). */
	int32 ItemCardEdits = -1;
	TWeakObjectPtr<AActor> RolloverLogged;

	TArray<FString> PendingMessages;
	double SubtitleUntil = 0.0;
	bool bDialogueMode = false;
	/** The meters and compass put away for workshop mode. */
	bool bWorkshopHidden = false;
	/** What dialogue mode hid (to show again) and where the subtitles were. */
	TArray<TWeakPtr<CEUI::FSwfNode>> DialogueHidden;
	/** Parts of the movie the engine has nothing to show in yet (hidden at start): scripts showing them again (a HUD
	 * hidden for a scene and restored) would show the movie's placeholders ("RAIDER" and its icons over an empty bar). */
	TSet<const CEUI::FSwfNode*> Unfilled;
	FVector2f SubtitleHome = FVector2f::ZeroVector;
	TArray<FCEQuestNotice> PendingQuests;
	TArray<TWeakPtr<CEUI::FSwfNode>> MessageItems;
	TArray<TWeakPtr<CEUI::FSwfNode>> ObjectiveItems;
	int32 NextItem = 0;
	/** The quest header (QuestUpdates_mc): which quest, how long it has shown, how long it shows. */
	/** The featured item's Vault Boy: shown until then (game seconds of the HUD's clock). */
	double FeaturedUntil = 0.0;
	double HudClock = 0.0;
	FFormKey HeaderQuest;
	float HeaderAge = 0.f;
	float HeaderSeconds = 0.f;
};
