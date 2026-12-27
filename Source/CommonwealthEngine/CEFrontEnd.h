// SPDX-License-Identifier: MIT
#pragma once

#include "CEData/McmConfig.h"
#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"
#include "Engine/TextureRenderTarget2D.h"
#include "CEWorld/CECharGen.h"
#include "CEData/ItemRecords.h"
#include "CETerminal.h"

class SWidget;
class SVerticalBox;
class ACEPlayerController;
class ACECharacter;
class UGameViewportClient;
namespace CEUI { class FSwfLibrary; class FSwfNode; class SSwfView; class FSwfMovie; namespace As3 { class FVm; struct FValue; } }

/**
 * The front end, local to each player: the main menu (shown on a start without -CECell), character creation (after
 * New Game, or `showracemenu`) and the pause menu (Esc). Slate, drawn over the view; character creation turns the
 * camera onto the player (ACECharacter::SetPortrait) and sends each change to the server as the new appearance, so
 * everyone sees it as it's made.
 */
namespace CEPipBoyTabs { struct FTab; }

class FCEFrontEnd
{
	friend class FCEWorkshopMode;
public:
	enum class EScreen : uint8 { None, MainMenu, CharGen, Pause, Multiplayer, Settings, PipBoy, Terminal, ModSettings, Load, Movie, Dialogue, Special, Container, Lockpick, Perks, Setup, NewGame };

	explicit FCEFrontEnd(ACEPlayerController* InOwner) : Owner(InOwner) {}
	/** Debug: select an item on INV (its page) and use it as E would. */
	void PipUseItem(const FFormKey& Item) { PipSelected = Item; PipUse(); }
	~FCEFrontEnd();

	void Show(EScreen Screen);
	/** The game's name for the menu a screen stands for ("PipboyMenu"), as scripts know it; empty if none. */
	static FString GameMenuName(EScreen Screen);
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
	/** The Pip-Boy's movie while it's open (for the uitree command). */
	const TSharedPtr<CEUI::FSwfNode>& GetPipBoyRoot() const { return PipRoot; }
	/** Turns the open Pip-Boy to a page (0 STAT .. 4 RADIO) and sub page. */
	void ShowPipBoyPage(int32 Tab, int32 SubTab) { PipSetTab(Tab, SubTab); }
	/** A mouse click on the open Pip-Boy at a fraction of its view (testing the mouse: the pipclick command). */
	void PipClickAt(float FractionX, float FractionY);
	/** The player's quest journal changed: the open Pip-Boy's QUESTS page follows. */
	void OnJournalChanged();
	/**
	 * The container menu (CEContainerMenu.cpp), from the server: a searched body's or container's name and contents
	 * (Id: one per opening). Opens the menu, refreshes it, or (Id 0) closes it.
	 */
	void ShowContainer(int32 Id, const FString& Name, const TArray<struct FCEInventoryItem>& Items, const TArray<struct FCEFormRef>& Equipped, bool bOwned = false,
		const TArray<int32>& Chances = TArray<int32>(), bool bWorkbench = false);
	/**
	 * Lockpicking (CELockpickScreen.cpp): the lock and a bobby pin. The mouse moves the pick, A/D (or the left button)
	 * turn the lock; it turns all the way only with the pick near the sweet spot, otherwise it sticks and the pick
	 * strains until it breaks. Tab leaves.
	 */
	void ShowLockpick(const struct FCEFormRef& Reference, int32 Level, float SweetSpotScale = 1.f, bool bUnbreakable = false);
	/** Tests (the picklock command): the pick to an angle and the lock turned for a while. */
	void TestPick(float Angle, float Seconds);
	/** The perk chart (CEPerkChart.cpp): opened from the Pip-Boy (back there when it closes) or play. */
	void OpenPerkChart(const FString& Select = FString());
	/** A key as the open container menu takes it (tests: the menukey command); false if it isn't open or takes no such key. */
	bool MenuKey(const FKey& Key);
	/** The container menu's movie while it's open (for the uitree command). */
	const TSharedPtr<CEUI::FSwfNode>& GetContainerRoot() const { return LootRoot; }
	/** A script's message box: shown until a button is picked (its index goes to the server). */
	void ShowMessageBox(int32 Id, const FString& Title, const FString& Text, const TArray<FString>& Buttons);
	/** A box of this player's own (no script's): the button picked goes to OnChosen, not to the host. */
	void ShowLocalMessageBox(const FString& Text, const TArray<FString>& Buttons, TFunction<void(int32)> OnChosen);
	/** Picks a button of the open message box (false if none is open). */
	bool ChooseMessageBoxButton(int32 Index);
	bool IsMessageBoxOpen() const { return MessageBoxId != INDEX_NONE; }
	/** A terminal page from the server (CETerminal.cpp): opens the terminal screen, or moves through its pages. */
	void ShowTerminalPage(const FCETerminalPage& InPage);
	/** Picks the open terminal's Nth visible line (false if there's none); backs out a page (or closes it). */
	bool TerminalPick(int32 Row);
	void TerminalBack();
	/** Opens a game menu for a script ("LooksMenu": character creation); false if there's none. Closing it tells the server. */
	bool OpenScriptMenu(const FString& Menu);
	/** Character creation is a new game's (not the barber's or a script's later): Looksmenu Player Rotation can be off there. */
	bool bCharGenNewGame = false;
	/** Looksmenu Player Rotation's controls (nothing without it): a drag with a mouse button, the wheel (bHolding: its
	 *  hold key is down), its put-back key. */
	void CharGenDragBy(const FKey& Button, const FVector2D& Delta, bool bHolding);
	void CharGenWheel(float Wheel, bool bHolding);
	bool CharGenKey(const FKey& Key, bool bShift);
	FVector2D GetCharGenPan() const { return CharGenPan; }
	float GetCharGenZoom() const { return CharGenZoom; }
	float GetCharGenYaw() const { return Yaw; }
	/** Esc on the mod settings screen: from a mod's pages back to the list of mods, from the list back to the pause menu. */
	void ModSettingsBack();
	/** For tests and the console (mcm command): opens a mod's settings (by its MCM name), on a page. */
	bool ShowModSettings(const FString& ModName, int32 Page);
	/** For tests and the console (mcmset): sets a mod's control (by its id, property or text) as the menu would; logs before and after. */
	bool SetModSetting(const FString& ModName, const FString& Control, const FString& Value);
	/**
	 * Saved sets of every mod's settings, as MCM Settings Manager keeps them (its slots: a modlist's shipped presets,
	 * and the player's). Applying sets each value as the menu would (actions and events included) and leaves values
	 * already right alone; mods not installed are skipped. Returns the values changed (-1: no such slot).
	 */
	TArray<struct FMcmPreset> GetMcmPresets();
	int32 ApplyMcmPreset(int32 Slot);
	/** Every mod's current values into a slot (0: a new one) under Name; the slot, or 0 if they can't be read here. */
	int32 SaveMcmPreset(int32 Slot, const FString& Name);

	/** The setup screen's choice (tests: "mods" or "base"): what to play, then the data loads and the main menu shows. */
	void PlaySetup(bool bBaseGame, bool bRemember = false);

private:
	TSharedRef<SWidget> BuildMainMenu();
	/** Before the game data loads: the mod list (each mod checked, FCEModCheck) or the game alone. */
	TSharedRef<SWidget> BuildSetup();
	void TickSetup();
	void FillSetupList();
	struct FSetupCheck;
	TSharedPtr<FSetupCheck> SetupCheck;
	TSharedPtr<class SVerticalBox> SetupList;
	bool bSetupListFilled = false;
	bool bSetupBaseGame = false;
	bool bSetupRemember = false;
	bool bSetupAllMods = false;
	TSharedRef<SWidget> BuildPause();
	TSharedRef<SWidget> BuildCharGen();
	TSharedRef<SWidget> BuildMultiplayer();
	TSharedRef<SWidget> BuildSettings();
	/** The New Game screen: the game's modifiers (FCEGameModifiers), then Start (single player) or Host (bNewGameHosts). */
	TSharedRef<SWidget> BuildNewGame();
	bool bNewGameHosts = false;
	EScreen NewGameBackTo = EScreen::MainMenu;
	TSharedRef<SWidget> BuildMessageBox();
	/** Saved games to load, newest first (from the main menu or the pause menu). */
	TSharedRef<SWidget> BuildLoad();
	TSharedRef<SWidget> BuildMovie();
public:
	/** Plays one of the game's videos (Data/Video/<Name>) full screen, skippable; OnDone runs after it (or at once,
	 *  false returned, if it can't play). */
	bool PlayMovie(const FString& Name, TFunction<void()> OnDone);
	/** The player's dialogue choices (positive, negative, neutral, question; empty ones not offered). */
	/** Flags (see UCEScriptSubsystem::ShowDialogueChoices): with XDI's, a list of any length instead of the four. */
	void ShowDialogueChoices(int32 Id, const TArray<FString>& Prompts, const TArray<uint8>& Flags = {});
	void ChooseDialogue(int32 Choice);
	void SkipMovie();
private:
	/** A video's file on disk (loose: Bink reads it itself), or empty. */
	FString VideoPath(const FString& Name) const;
	void StopMenuMovie();
	TWeakObjectPtr<class UCEMovie> FullMovie;
	TSharedRef<SWidget> BuildDialogue();
	/** Extended Dialogue Interface's list (its MCM settings: numbers, hotkeys, dimmed lines said, icons, brackets...). */
	TSharedRef<SWidget> BuildXdiDialogue();
	TArray<uint8> DialogueFlags;
public:
	/** The dialogue shown is XDI's list (its choices came with flags). */
	bool IsXdiDialogue() const { return !DialogueFlags.IsEmpty(); }
private:
	int32 DialogueSelected = 0;
	/** Game.ShowSPECIALMenu: the name and the seven S.P.E.C.I.A.L. values (each from 1, 21 points to spend, 10 at most). */
	TSharedRef<SWidget> BuildSpecial();
	TArray<int32> SpecialValues;
	FString SpecialName;
	int32 DialogueId = -1;
	TArray<FString> DialoguePrompts;
	TFunction<void()> MovieDone;
	/** The main menu's backdrop (Data/Video/MainMenuLoop.bk2). */
	TWeakObjectPtr<class UCEMovie> MenuMovie;
	bool bMenuMovieTried = false;
	TSharedPtr<class SBox> MenuBackdrop;
	TSharedRef<SWidget> BuildTerminal();
	/**
	 * Mod settings (CEModSettingsScreen.cpp): the mods' MCM pages (MCM/Config/<mod>/config.json) for mods whose plugins
	 * are loaded. Values are read and set through the scripts (the host's: clients see them but can't change them).
	 */
	TSharedRef<SWidget> BuildModSettings();
	void LoadModSettings();
	void OpenMod(int32 Mod, int32 Page);
	TArray<FMcmMod> McmMods;
	/** Mods' own translation files, by MCM name. */
	TMap<FString, TMap<FString, FString>> McmTranslations;
	bool bMcmLoaded = false;
	/** The open mod (INDEX_NONE: the list of mods) and its page. */
	int32 McmMod = INDEX_NONE;
	int32 McmPage = 0;
	/** The scripts' MCM.RefreshMenu count the open page was built at. */
	uint32 McmRefreshSeen = 0;
	/** The last preset applied or saved, for the mod list's status line. */
	FString McmPresetStatus;
	bool TerminalKey(const FKeyEvent& Event);
	/** The pages the player went through (the first is where the terminal opened), and the line picked out. */
	TArray<FCETerminalPage> TerminalPages;
	int32 TerminalRow = 0;
	/**
	 * The Pip-Boy (CEPipBoy.cpp): the game's PipboyMenu movie with its pages (STAT, INV, DATA, MAP, RADIO), driven
	 * from the player's state; INV lists by category, equips (E), drops (R).
	 */
	TSharedRef<SWidget> BuildPipBoy();
	void RefreshPipBoy();
	void PipSetTab(int32 Tab, int32 SubTab);
	/** The bar of button hints along the bottom (key, what it does). */
	void PipSetHints(const TArray<TPair<FString, FString>>& Hints);
	/** Lays out a movie's button hint bar (BSButtonHint per hint, centred, brackets round them) as the game's script does. */
	static void LayoutHints(CEUI::FSwfNode& Bar, const TSharedPtr<const CEUI::FSwfMovie>& Movie, CEUI::SSwfView& View, const TArray<TPair<FString, FString>>& Hints);
	void PipMoveSelection(int32 Delta);
	/** The mouse wheel: the map zooms; a list (or a quest's objectives, under the pointer) scrolls. */
	void PipWheel(float Delta, const FVector2D& Absolute);
	void PipUse();
	bool PipKey(const FKeyEvent& Event);
	void PipPointer(const FVector2D& Absolute, bool bClick);
	/** MAP: the world map texture with the player's marker (the local map is the same, closer in). */
	void PipRefreshMap();
public:
	/** The server's map pins came in: drawn if the map is up. */
	void OnMapPins();
private:
	/** DATA > QUESTS: the journal's quests, the selected one's description and objectives. */
	void PipRefreshQuests();
	void PipRefreshRadio();
	/** The radio page's wave: what the station plays, drawn a dozen times a second. */
	void PipRadioWave(float DeltaSeconds);
	float PipWaveWait = 0.f;
	/** The selected station on the radio page: tuned in, or off if it was the one playing. */
	void PipToggleRadio();
	/** A page's sub pages: its own, then any Pipboy Tabs add (see CEPipBoyTabs). */
	int32 PipSubCount(int32 Tab) const;
	/**
	 * How the Pip-Boy shows: the game's (the world blurred, the screen's dark behind the menu), or with Baka Fullscreen
	 * Pip-Boy (BakaFullscreenPipboy.dll, enabled in its MCM, and in power armour if it says only then) its settings:
	 * blur, a black backdrop (all over or just behind the menu, its own offset and scale) and its alpha, the menu's
	 * offset and scale, colour; the terminal's offset and scale; the INV item's place on the screen and size.
	 */
	struct FPipLook
	{
		bool bBaka = false;
		float Blur = 0.f, Black = 0.f, BlackBehindMenu = 0.f, Scale = 1.f;
		FVector2D Offset = FVector2D::ZeroVector;
		float BackgroundScale = 1.f;
		FVector2D BackgroundOffset = FVector2D::ZeroVector;
		float TerminalScale = 1.f;
		FVector2D TerminalOffset = FVector2D::ZeroVector;
		/** The INV item: its middle (0..1 across and down the screen; Baka's) and size, else in the menu's frame. */
		bool bItemOnScreen = false;
		FVector2D ItemAt = FVector2D(0.74, 0.36);
		float ItemScale = 1.f;
		bool bColour = true;
	};
	FPipLook PipLook() const;
	/** Baka Fullscreen Pip-Boy's backdrop movie (Interface/PipboyBackgroundMenu*.swf: a plain fill it colours and
	 *  places), black at Alpha, or a black fill if there's none; bSmall: the one the menu's size. */
	TSharedRef<SWidget> PipBackdrop(bool bSmall, float Alpha);
	TSharedRef<SWidget> PipBackdropView(const TSharedPtr<const CEUI::FSwfMovie>& Movie, float Alpha);
	float PipLookUnit() const;
	/** A Pipboy Tabs tab on the page shown (its sub page past the page's own), else null. */
	const struct CEPipBoyTabs::FTab* PipExtraTab() const;
	/** Draws a Pipboy Tabs tab in the Perks tab's layout (a list, the chosen row's description and picture). */
	void PipRefreshExtraTab(const CEPipBoyTabs::FTab& Tab);
	int32 PipExtraRows = 0;
	FString PipExtraPicture;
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
	/** The open message box. */
	int32 MessageBoxId = INDEX_NONE;
	FString MessageBoxTitle, MessageBoxText;
	TArray<FString> MessageBoxButtons;
	/** Boxes waiting behind the open one (each script waits for its own answer), and the screen to go back to. */
	struct FQueuedBox { int32 Id; FString Title, Text; TArray<FString> Buttons; };
	TArray<FQueuedBox> QueuedBoxes;
	TMap<int32, TFunction<void(int32)>> LocalBoxes;
	int32 NextLocalBox = -1000;
	/** The box, drawn over whatever screen is open (or play). */
	TSharedPtr<SWidget> BoxWidget;
	void ShowNextMessageBox();
	/** The game menu a script opened (its closing is reported), e.g. "LooksMenu" for character creation. */
	FString ScriptMenu;
	/** The title music's handle while the main menu plays it. */
	int32 MenuMusic = 0;
	/** The screen showing the script's menu (leaving it closes the menu). */
	EScreen ScriptMenuScreen = EScreen::None;
	/** Where the settings and multiplayer screens go back to. */
	EScreen BackTo = EScreen::MainMenu;

	// Pip-Boy.
	enum class EPipTab : uint8 { Stat, Inv, Data, Map, Radio };
	EPipTab PipTab = EPipTab::Inv;
	/** The sub page shown on each page (INV: the category). */
	int32 PipSubTab[5] = { 0, 0, 0, 0, 0 };
	FFormKey PipSelected;
	/** Rename Anything: the name box over the Pip-Boy (T on an item). */
	void PipStartRename();
	/** Reading a note or book (E on it): its text over the Pip-Boy; W/S scroll, E/Tab/Esc close. */
	void PipRead(const FFormKey& Item);
	void PipEndRead();
	TSharedPtr<SWidget> PipReadPanel;
	TSharedPtr<class SScrollBox> PipReadScroll;
	/** A holotape (E on it): its sound played here, its scene or terminal by the server. */
	void PipPlayHolotape(const FFormKey& Item);
	/** Unread Notes (UnreadNotes.dll): its ini's settings, and the item's state there (0 unread, 1 read, 2 marked). */
	struct FUnreadNotes { bool bOn = false; float Brightness = 0.5f; FString Suffix, MarkSuffix; FKey Toggle, Mark; };
	FUnreadNotes UnreadNotesSettings() const;
	uint8 NoteState(const FFormKey& Item) const;
	void PipEndRename();
	TSharedPtr<class SOverlay> PipOverlay;
	TWeakPtr<SWidget> PipInput;
	TSharedPtr<SWidget> PipRenamePanel;
	TSharedPtr<class SEditableTextBox> PipRenameBox;
	/** The first list row shown (or SPECIAL's selected row). */
	int32 PipScroll = 0;
	/** The quest page's objectives: scrolled by the wheel over them (when more than fit), for which quest, how many. */
	int32 PipObjectiveScroll = 0;
	FFormKey PipObjectiveQuest;
	int32 PipObjectiveCount = 0;
	static constexpr int32 PipObjectivesShown = 5;
	/** The Pip-Boy's hum while it's up (an audio handle). */
	int32 PipHum = 0;
	int32 PipRevision = -1;
	TMap<FFormKey, FItemRecordInfo> ItemInfos;
	TSharedPtr<CEUI::FSwfLibrary> PipLibrary;
	TSharedPtr<CEUI::FSwfNode> PipRoot;
	/** The page movie under the menu's root. */
	CEUI::FSwfNode* PipPage = nullptr;
	TSharedPtr<CEUI::SSwfView> PipView;
	/** The Pip-Boy on the wrist (CEPipBoyWrist.cpp): the menu drawn into a texture on the model's screen. */
	bool PipWristWanted() const;
	void PipWristBegin(const TSharedRef<SWidget>& Menu);
	void PipWristEnd();
	void PipWristDraw(float DeltaSeconds);
	bool bPipWristShown = false;
	/** The INV page's item in 3D (CEPipItem3D): its renderer (kept while the game runs) and where it's drawn. */
	TSharedPtr<class FCEPipItem3D> PipItem3D;
	TSharedPtr<class SCEPipItem3D> PipItemView;
	TSharedRef<SWidget> PipItemWidget(const FPipLook& Look, bool bOnScreen);
	void PipItemTick(float DeltaSeconds);
	FVector2D PipWristSize = FVector2D(876.0, 700.0);
	TSharedPtr<class FWidgetRenderer> PipRenderer;
	TStrongObjectPtr<class UTextureRenderTarget2D> PipTarget;
	TSharedPtr<SWidget> PipWristWidget;
	/** Baka Fullscreen Pip-Boy's Quick-Boy: its key (MCM) swaps full screen and the wrist; kept until swapped back. */
	bool bQuickBoy = false;
	bool QuickBoyEnabled() const;
	FKey QuickBoyKey() const;
public:
	void ToggleQuickBoy();
	/** Debug: the wrist screen's texture as a PNG. */
	void DumpPipWrist(const FString& Path) const;
private:
	struct FPipRow { FFormKey Item; FString Name; int32 Count = 0; bool bEquipped = false; };
	TArray<FPipRow> PipRows;
	TArray<FPipRow> LootRows[2];
	/** The world map picture (kept alive while its brush is drawn), its brush, and how far in it's zoomed. */
	/**
	 * The container menu (CEContainerMenu.cpp): the game's ContainerMenu movie, the player's things on the left, the
	 * container's on the right; E moves the selected stack across, R takes everything, A / D change sides.
	 */
	TSharedRef<SWidget> BuildContainer();
	void RefreshContainer();
	bool ContainerKey(const FKeyEvent& Event);
	void ContainerPointer(const FVector2D& Absolute, bool bClick);
	void ContainerMove(int32 Delta);
	void ContainerTransfer();
	void ContainerTakeAll();
	int32 LootId = 0;
	FString LootName;
	TArray<struct FCEInventoryItem> LootItems;
	TArray<struct FCEFormRef> LootEquipped;
	/** Pickpocketing: each listed thing's chance (percent), shown beside it. */
	TMap<FFormKey, int32> LootChances;
	/** Someone else's: taking is stealing. */
	bool bLootOwned = false;
	/** The container is a settlement workbench (Transfer): T stores all junk. */
	bool bLootWorkbench = false;
	// The perk chart (CEPerkChart.cpp).
	struct FPerkChartEntry
	{
		/** The first rank, and every rank in order (NNAM). */
		FFormKey Head;
		TArray<FFormKey> Ranks;
		FString Name;
		/** The S.P.E.C.I.A.L. it asks for (0..6; 7: none) and how much. */
		int32 Special = 7;
		int32 Required = 0;
		FString Swf;
	};
	TSharedRef<SWidget> BuildPerkChart();
	void BuildPerkChartList();
	void RefreshPerkChart();
	bool PerkChartKey(const FKey& Key);
	void PerkChartPointer(const FVector2D& Absolute, bool bClick);
	void PerkChartMove(int32 Delta);
	void PerkChartUse();
	const struct FPerkRecord* PerkRecord(const FFormKey& Perk);
	int32 PerkRanksHeld(const FPerkChartEntry& Entry) const;
	bool PerkRankAvailable(const FFormKey& Rank);
	TMap<FFormKey, TSharedPtr<struct FPerkRecord>> PerkRecords;
	/** What's listed: the chart's (perks asking for S.P.E.C.I.A.L.), or with the others too (X). */
	TArray<FPerkChartEntry> PerkChart;
	TArray<FPerkChartEntry> PerkChartSpecial;
	TArray<FPerkChartEntry> PerkChartAll;
	bool bPerkChartOthers = false;
	bool bPerkChartBuilt = false;
	/** The list picked out (0 perks, 1 S.P.E.C.I.A.L.), the rows picked out, the first perk row shown. */
	int32 PerkSide = 0;
	int32 PerkSelected = 0;
	int32 PerkSpecial = 0;
	int32 PerkScroll = 0;
	int32 PerkRevision = -1;
	float PerkFillScale = 0.f;
	FFormKey PerkBoyShown;
	EScreen PerkChartFrom = EScreen::None;
	bool bPerkMouseSeen = false;
	FVector2D PerkMouseAt = FVector2D::ZeroVector;
	TSharedPtr<CEUI::FSwfLibrary> PerkLibrary;
	TSharedPtr<CEUI::FSwfNode> PerkRoot;
	TSharedPtr<CEUI::SSwfView> PerkView;
	TSharedRef<SWidget> BuildLockpick();
	void TickLockpick(float DeltaSeconds);
	bool LockpickKey(const FKey& Key, bool bDown);
	/** The mouse points the pick (degrees from straight up, + right); it stays put while the lock turns. */
	void LockpickAim(float Angle);
	int32 LockpickPins() const;
public:
	/** The lockpicking screen's state (drawn by its view). */
	struct FLockpick
	{
		FFormKey Reference;
		int32 Level = 1;
		FString LevelName;
		/** Degrees: the pick (-90..90, 0 up), the lock's turn (0..90), the sweet spot, its width and the give round it. */
		float Pick = 0.f;
		float Turn = 0.f;
		float SweetSpot = 0.f;
		float Width = 30.f;
		float Give = 45.f;
		/** The pick's strength left (1 new, 0 broken) and how hard it's straining now (0..1, shakes it). */
		float Health = 1.f;
		float Strain = 0.f;
		bool bTurning = false;
		/** Keys (and mouse buttons) held that turn the lock. */
		TSet<FKey> Held;
		/** Tests: seconds left of turning; the test aims the pick (the mouse doesn't). */
		float TestTurn = 0.f;
		bool bTestAim = false;
		int32 StrainSound = 0;
		/** Seconds since the screen opened, since this pin went in, and since it broke (< 0: it hasn't). */
		float Since = 0.f;
		float PickSince = 0.f;
		float Broken = -1.f;
		/** The game's 3D lock and pin (null: drawn flat). */
		TWeakObjectPtr<class ACELockpickRig> Rig;
		int32 TurnSound = 0;
		int32 Pins = 0;
		/** The player's perks: pins never break (Locksmith's last rank). */
		bool bUnbreakable = false;
		/** Remember Lockpick Angle (RememberPickAngleUpdated.dll): a new pick goes in where the broken one was, not upright. */
		bool bRememberAngle = false;
	};
	const FLockpick& GetLockpick() const { return Lock; }
private:
	FLockpick Lock;
	/** The side picked out: 0 the player's, 1 the container's. */
	int32 LootSide = 1;
	FFormKey LootSelected[2];
	int32 LootScroll[2] = { 0, 0 };
	/** Where the picked-out row was (what takes its place when it goes across). */
	int32 LootIndex[2] = { 0, 0 };
	int32 LootRevision = -1;
	TSharedPtr<CEUI::FSwfLibrary> LootLibrary;
	TSharedPtr<CEUI::FSwfNode> LootRoot;
	TSharedPtr<CEUI::SSwfView> LootView;
	TStrongObjectPtr<class UTexture2D> PipMapTexture;
	TSharedPtr<struct FSlateBrush> PipMapBrush;
	float PipMapZoom = 1.f;
	/** The map markers' size on the page (ce.Map.MarkerScale). */
	float PipMapMarkerScale = 0.6f;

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
	/** Looksmenu Player Rotation (LooksmenuPlayerRotation.dll and its .ini): drags over the character turn, move and
	 *  zoom the view while its key is held. Off without the DLL. */
	struct FCharGenDrag
	{
		bool bOn = false;
		float Sensitivity = 0.1f;
		FKey Rotate, LeftRight, UpDown, Reset;
		/** The key to hold: 0 none, 1 shift, 2 control, 3 alt. */
		int32 Hold = 1;
		bool bWheelZoom = true;
	};
	FCharGenDrag CharGenDrag() const;
	FVector2D CharGenPan = FVector2D::ZeroVector;
	float CharGenZoom = 1.f;
	/** Looks Menu Temp Scroll's scroll bar (its MCM look), kept while the list shows it. */
	TUniquePtr<struct FScrollBarStyle> CharGenScrollStyle;
	float CharGenScrollWidth = 0.f, CharGenScrollMinHeight = 20.f;
	bool bCharGenScrollStyled = false;
	FMargin CharGenScrollPadding;
	void LoadCharGenScrollStyle();
	float Turning = 0.f;

	// Character creation as the game shows it: its Interface/LooksMenu.swf (LooksMenu's, with its body sliders,
	// overlays, skins and presets) run by the ActionScript player, its calls answered from Working (CELooksMenu.cpp).
	// Without the movie, the list above (BuildCharGen).
	bool OpenLooksMovie();
	void CloseLooksMovie();
	void TickLooksMovie(float DeltaSeconds);
	/** The face regions the movie lists (FacialBoneRegions), made or brought up to date with Working. */
	void LooksSyncRegions(bool bRebuild);
	void LooksSetWeightPoint();
	bool LooksKey(const FKey& Key);
	int32 LooksMode() const;
	void LooksOptionsChanged();
	bool bLooksMovie = false;
	bool bLooksClosing = false;
	/** Working changed: sent to the server at most this often (sculpting drags change it every frame). */
	bool bLooksDirty = false;
	double LooksSentAt = 0.0;
	/** What an undo point saved (CreateUndoPoint; UndoLastAction goes back to it). */
	FCEAppearance LooksUndo;
	/** The region the colour, type and intensity calls are for (SetCurrentBoneRegionID). */
	uint32 LooksRegion = MAX_uint32;
	/** The kind of list GetFeatureData last filled (AST_*), and for which region or extras group. */
	int32 LooksFeature = 7;
	uint32 LooksFeatureId = MAX_uint32;
	/** The extras categories: tint groups (indices in Options.TintGroups) neither the skin tone nor a region's. */
	TArray<int32> LooksExtras;
	/** A detail shown for a moment (SetDetailIntensity's temporary form): which, and how it was before. */
	int32 LooksTempGroup = INDEX_NONE, LooksTempOption = INDEX_NONE;
	TOptional<FCETint> LooksTempWas;
	/** The face region under the cursor (an index in Options.SculptRegions, or INDEX_NONE), as the movie was told. */
	int32 LooksHover = INDEX_NONE;
	/** The cursor (stage units) and whether it's over the face (not the movie's panel), this frame. */
	FVector2f LooksCursor = FVector2f::ZeroVector;
	bool bLooksCursorOnFace = false;
	/** A left-button drag sculpting (from the face, in sculpt mode): where the cursor was last frame. */
	bool bLooksDragging = false;
	FVector2f LooksDragFrom = FVector2f::ZeroVector;
	/** Where each face bone is relative to the head bone at rest (the race's face-bones skeleton; Unreal space):
	 *  picking places them on the head as it is, whether or not the head is a sculpted (face-bones) one. */
	TMap<FName, FTransform> LooksFaceRest;
	bool bLooksFaceRestTried = false;
	void LooksBuildFaceRest();
	/** Where a face bone (as the regions name it) is now: the body's own bone when it has the face bones (a sculpted
	 *  face, so it follows the sculpting), else its rest place on the head bone (Head: that bone's world transform). */
	FVector LooksFaceBoneAt(const class USkeletalMeshComponent& Mesh, const FName& Bone, const FTransform& Rest, const FTransform& Head) const;
	/** The region under a cursor at Cursor (stage units, the stage StageSize filling the view as SSwfView lays it),
	 *  INDEX_NONE if none in Reach (stage units): the face bones as the camera sees them. */
	int32 LooksPick(const FVector2f& Cursor, const FVector2f& StageSize, float Reach) const;
	/** The face region lit on the head (M_CE_FaceHighlight over its bones; made when first wanted). */
	TWeakObjectPtr<class UMaterialInstanceDynamic> LooksHighlight;
	/** The region last lit choosing one (an Id): sculpting goes on showing it. */
	uint32 LooksLitId = MAX_uint32;
	/** Lights Region (an index in Options.SculptRegions) on the face, where its bones are now; INDEX_NONE: none. */
	void LooksShowHighlight(int32 Region);
	/** The list's slider rows: their names given more room (the sliders start further right). */
	void LooksFitSliderNames(CEUI::As3::FVm& Vm, const CEUI::As3::FValue& Menu);
};
