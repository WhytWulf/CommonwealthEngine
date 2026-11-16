// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CECharGen.h"
#include "CEData/ItemRecords.h"

class SWidget;
class SVerticalBox;
class ACEPlayerController;
class ACECharacter;
class UGameViewportClient;

/**
 * The front end, local to each player: the main menu (shown on a start without -CECell), character creation (after
 * New Game, or `showracemenu`) and the pause menu (Esc). Slate, drawn over the view; character creation turns the
 * camera onto the player (ACECharacter::SetPortrait) and sends each change to the server as the new appearance, so
 * everyone sees it as it's made.
 */
class FCEFrontEnd
{
public:
	enum class EScreen : uint8 { None, MainMenu, CharGen, Pause, Multiplayer, Settings, PipBoy };

	explicit FCEFrontEnd(ACEPlayerController* InOwner) : Owner(InOwner) {}
	~FCEFrontEnd();

	void Show(EScreen Screen);
	void Hide() { Show(EScreen::None); }
	EScreen GetScreen() const { return Screen; }
	/** Hosts a new game others can join (a listen server on the settings' port), then character creation. */
	void HostGame();
	/** Opens the game being played to others (listen on the settings' port) without leaving it. */
	void OpenToOthers();
	/** Joins the game at the settings' join address. */
	void JoinGame();
	/** Esc on a sub-screen (settings, multiplayer): saves and goes back to where it was opened from. */
	void Back();
	void Tick(float DeltaSeconds);

private:
	TSharedRef<SWidget> BuildMainMenu();
	TSharedRef<SWidget> BuildPause();
	TSharedRef<SWidget> BuildCharGen();
	TSharedRef<SWidget> BuildMultiplayer();
	TSharedRef<SWidget> BuildSettings();
	/** The Pip-Boy (CEPipBoy.cpp): STAT, INV (by category: equip, unequip, drop), DATA / MAP / RADIO to come. */
	TSharedRef<SWidget> BuildPipBoy();
	void RefreshPipBoy();
	/** An item's record, decoded once. */
	const FItemRecordInfo* ItemInfo(const FFormKey& Item);

	/** Rebuilds the character creation rows (after the race or sex changed what's offered). */
	void RefreshCharGenRows();
	void SetInputForMenu(bool bMenu);

	ACECharacter* GetBody() const;
	TSharedPtr<const class FCEGameData> GetData() const;
	/** Reads what's offered for the working appearance's race and sex (cached until either changes). */
	void UpdateOptions();
	/** Sends the working appearance to the server. */
	void Apply();
	void ApplyPreset(int32 Index);

	TWeakObjectPtr<ACEPlayerController> Owner;
	TWeakObjectPtr<UGameViewportClient> Viewport;
	TSharedPtr<SWidget> Widget;
	EScreen Screen = EScreen::None;
	/** Where the settings and multiplayer screens go back to. */
	EScreen BackTo = EScreen::MainMenu;

	// Pip-Boy.
	enum class EPipTab : uint8 { Stat, Inv, Data, Map, Radio };
	EPipTab PipTab = EPipTab::Inv;
	/** INV's category (EItemKind, with notes, keys and books shown under Misc). */
	EItemKind PipCategory = EItemKind::Weapon;
	FFormKey PipSelected;
	TSharedPtr<SVerticalBox> PipBody;
	int32 PipRevision = -1;
	TMap<FFormKey, FItemRecordInfo> ItemInfos;

	// Character creation.
	TSharedPtr<SVerticalBox> Rows;
	FCEAppearance Working;
	FCECharGenOptions Options;
	FFormKey OptionsRace;
	bool bOptionsFemale = false;
	bool bOptionsValid = false;
	int32 PresetIndex = -1;
	/** The LooksMenu preset last applied (-1: none). */
	int32 LooksPresetIndex = -1;
	/** The face sculpt region the sculpt rows edit. */
	int32 SculptIndex = 0;
	/** The tint group, and the option in it, the tint rows edit. */
	int32 TintGroupIndex = 0;
	int32 TintOptionIndex = 0;
	/** The body slider the body slider rows edit. */
	int32 BodySliderIndex = 0;
	/** The skin overlay the overlay rows show. */
	int32 OverlayIndex = 0;
	/** What was worn before the Clothes row took it off (to put back). */
	TArray<FCEFormRef> TakenOff;
	bool bFace = true;
	float Yaw = 0.f;
	float Turning = 0.f;
};
