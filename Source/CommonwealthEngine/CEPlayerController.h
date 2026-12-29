// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "CESim/Protocol.h"
#include "CESim/SimClient.h"
#include "CELoadingScreen.h"
#include "CEFrontEnd.h"
#include "CEHud.h"
#include "CECustomMenus.h"
#include "CEWorkshopMode.h"
#include "CEJournal.h"
#include "CETerminal.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWorkshop.h"
#include "CEPlayerController.generated.h"

/** An item in a trade: what there is of it and its price each (caps; the server works prices out, the client shows them). */
USTRUCT()
struct FCEBarterItem
{
	GENERATED_BODY()

	UPROPERTY()
	FCEFormRef Item;
	UPROPERTY()
	int32 Count = 0;
	UPROPERTY()
	int32 Price = 0;
};

/** A perk's activate choice on what a friend looks at, as the host works it out for them. */
USTRUCT()
struct FCENetPerkChoice
{
	GENERATED_BODY()

	UPROPERTY()
	FCEFormRef Perk;
	UPROPERTY()
	int32 EntryId = 0;
	UPROPERTY()
	FString Label;
	/** 1 run immediately, 2 replace the default activation. */
	UPROPERTY()
	uint8 Flags = 0;
};

/** Something on the Pip-Boy's world map, as the server sends it to a player. */
USTRUCT()
struct FCEMapPin
{
	GENERATED_BODY()

	/** Game units, in the worldspace the player is in. */
	UPROPERTY()
	float X = 0.f;
	UPROPERTY()
	float Y = 0.f;
	/** The map page's linkage class (CityMarker, VaultMarker... QuestMarker). */
	UPROPERTY()
	FString Class;
	UPROPERTY()
	FString Name;
	/** 0 seen but not found, 1 found, 2 a quest target. */
	UPROPERTY()
	uint8 State = 0;
};


/**
 * Carries session messages between a player's FSimClient and the server's
 * FSimServer as framed byte arrays over reliable, ordered RPCs.
 *
 * For the host's own player on a listen server these RPCs run locally (no
 * network), so the host uses exactly the same code path as remote players.
 */
UCLASS()
class COMMONWEALTHENGINE_API ACEPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	ACEPlayerController();
	virtual ~ACEPlayerController() override;

	/** Server: who this player is to scripts (UCEScriptSubsystem::PlayerReferenceFor): 0 the host (PlayerRef), else
	 *  an id from their account (or name), the same each time they join this world. Set at login. */
	uint32 ScriptPlayerId = 0;
	/** This player's character's reference to scripts (PlayerRef for the host). */
	FFormKey MyScriptReference() const { return UCEScriptSubsystem::PlayerReferenceFor(ScriptPlayerId); }

	/** Client -> server. */
	UFUNCTION(Server, Reliable)
	void ServerReceiveFrame(const TArray<uint8>& Frame);

	// ---------------------------------------------------------------- settlements (CEPlayerWorkshop.cpp)
	/** Server -> client: into workshop mode at a workbench (activated, or V held in its build area). */
	/** Host to a friend: they're in Place (an interior, or a worldspace when bOutside) in area slot Slot; their
	 *  machine builds it (ACEGameState::LoadClientArea). */
	UFUNCTION(Client, Reliable)
	void ClientEnterArea(FName PlacePlugin, uint32 PlaceId, bool bOutside, int32 Slot);
	struct FPendingArea { FFormKey Place; bool bOutside = false; int32 Slot = 0; } PendingArea;
	bool bAreaPending = false;
	void DeliverArea();
	/** Server -> a friend: their values for the rows of the Pip-Boy's extra tabs (Pipboy Tabs): forms, kinds (1 an actor
	 *  value of theirs, 0 a global), values, in step. Sent when they change. */
	UFUNCTION(Client, Reliable)
	void ClientPipTabValues(const TArray<FCEFormRef>& Forms, const TArray<uint8>& Kinds, const TArray<float>& Values);
	/** A friend: the host's word on a Pip-Boy tab row's value (0 until it comes). */
	float PipTabValue(const FFormKey& Form, bool bActorValue) const { const float* V = PipTabValues.Find({ Form, bActorValue }); return V ? *V : 0.f; }
	TMap<TPair<FFormKey, bool>, float> PipTabValues;
	/** Server, a friend's controller: the forms the tabs read (found once), what was sent last, when to look again. */
	void SyncPipTabValues();
	TArray<TPair<FFormKey, bool>> PipTabForms;
	bool bPipTabFormsKnown = false;
	TArray<float> SentPipTabValues;
	double NextPipTabSync = 0.0;
	UFUNCTION(Client, Reliable)
	void ClientEnterWorkshop(FCEFormRef Workbench);
	/** Server -> client: what the workbench holds (components for building), after entering and after each change. */
	UFUNCTION(Client, Reliable)
	void ClientWorkshopStock(FCEFormRef Workbench, const TArray<FCEInventoryItem>& Stock, float People, float Happiness);
	/** Client -> server: build a recipe's object at a place (Unreal space, yaw in degrees). */
	UFUNCTION(Server, Reliable)
	void ServerWorkshopBuild(FCEFormRef Recipe, FCEFormRef Workbench, FVector Location, float Yaw);
	UFUNCTION(Server, Reliable)
	void ServerWorkshopMove(FCEFormRef Reference, FCEFormRef Workbench, FVector Location, float Yaw, bool bAnywhere);
	/** Place Everywhere's precise moves: a built thing's whole placement (game units, radians), host-checked. */
	UFUNCTION(Server, Reliable)
	void ServerWorkshopAdjust(FCEFormRef Reference, FCEFormRef Workbench, FVector GamePosition, FVector GameRotation, float Scale, bool bAnywhere);
	/** Client -> server: a wire between two things built (T in workshop mode). */
	UFUNCTION(Server, Reliable)
	void ServerWorkshopWire(FCEFormRef From, FCEFormRef To, FCEFormRef Workbench);
	/** Store something built, or scrap something of the world's, in a workshop. */
	UFUNCTION(Server, Reliable)
	void ServerWorkshopRemove(FCEFormRef Reference, FCEFormRef Workbench);
	/** Client -> server: something broken in the settlement put back (R on it), paid for with its repair cost. */
	UFUNCTION(Server, Reliable)
	void ServerWorkshopRepair(FCEFormRef Reference, FCEFormRef Workbench);
	/** Server -> client: the workbench's broken things that can be repaired (with its stock). */
	UFUNCTION(Client, Reliable)
	void ClientWorkshopRepairable(FCEFormRef Workbench, const TArray<FCEFormRef>& Broken);
	/** Client -> server: workshop mode wanted where the player stands (V held); entered if they're in a build area. */
	UFUNCTION(Server, Reliable)
	void ServerWorkshopHere();
	/** Client -> server: a workbench's inventory opened as a container (its rollover's R) Transfer). */
	UFUNCTION(Server, Reliable)
	void ServerWorkshopTransfer(FCEFormRef Workbench);
	/** The settlement workbench in the rollover now (set by the HUD; null: none): R transfers instead of reloading. */
	FFormKey RolloverWorkbench;
	/** A perk's activate choice in the rollover now (set by the HUD; null perk: none): R takes it instead of reloading. */
	FFormKey RolloverPerkTarget, RolloverPerk;
	int32 RolloverPerkEntry = 0;
	/** A perk choice there that replaces the default activation (flag 2): E runs it (the label is E's). */
	FFormKey RolloverDefaultPerk;
	int32 RolloverDefaultPerkEntry = 0;
	/**
	 * A friend's rollover: what only the host knows about what they look at (their perks' activate choices there,
	 * whether a container is empty). Asked when the target changes and every 2 s while it stays; the last answer kept.
	 */
	UFUNCTION(Server, Reliable)
	void ServerAskRollover(FCEFormRef Target);
	UFUNCTION(Client, Reliable)
	void ClientRolloverInfo(FCEFormRef Target, bool bEmpty, const TArray<FCENetPerkChoice>& Choices);
	struct FRolloverInfo { FFormKey Target; bool bEmpty = false; TArray<FCENetPerkChoice> Choices; double At = 0.0; } RolloverInfo;
	FFormKey RolloverAsked;
	double RolloverAskedAt = 0.0;
	/** A friend: asks again if Target is new or the last answer is old; the answer for Target (null until it comes). */
	const FRolloverInfo* RolloverInfoFor(const FFormKey& Target);
	/** Test (host): the activate choices the player's perks offer on a reference; Choose (0-based) takes one. */
	UFUNCTION(Exec)
	void perkchoices(const FString& Reference, int32 Choose = -1);
	/** The reference placeatme last made ("placed" in test commands). */
	FFormKey LastPlaced;
	/** Client -> server: a perk's activate choice taken on Target (the host asks its conditions again). */
	UFUNCTION(Server, Reliable)
	void ServerPerkActivate(FCEFormRef Target, FCEFormRef Perk, int32 EntryId);
	/** Server: sends a workbench's stock to this player. */
	void ServerWorkshopStockFor(const FFormKey& Workbench);
	/** Server: takes a cost from the workbench, then from what this player carries (junk broken down); false: not enough. */
	bool PayWorkshopCost(const FFormKey& Workbench, TConstArrayView<TPair<FFormKey, int32>> Cost);
	/** Server: the workbench whose workshop mode Who may use (its build area holds them), else null. */
	static const CEWorkshop::FWorkshop* WorkshopFor(APawn* Who, const FFormKey& Workbench, double Slack = 1500.0);
	class FCEWorkshopMode* GetWorkshopMode() const { return Workshop.Get(); }
	/** Scripted test steps on a client (-CEClientRun). */
	void TickClientScript();
	/** Tests: "enter <workbench>", "exit", "menu <i,j,...>", "pick <i>", "build", "grab", "store", "rotate <deg>", "key <name>". */
	UFUNCTION(Exec)
	void workshop(const FString& Command, const FString& Arg = TEXT(""));

	/** Server -> client. */
	UFUNCTION(Client, Reliable)
	void ClientReceiveFrame(const TArray<uint8>& Frame);

	/** Server -> client: a quest update (shown on the HUD unless quiet; kept in the journal). */
	UFUNCTION(Client, Reliable)
	void ClientQuestNotice(const FCEQuestNotice& Notice);
	/**
	 * Saved games. save [name] / load [name] (the newest when none, or the newest with part of the name); F5 quicksaves, F9 loads the quicksave. Only the
	 * host saves and loads (for everyone); a player who joined is told so.
	 */
	UFUNCTION(Exec)
	void save(const FString& Slot = TEXT(""));
	UFUNCTION(Exec)
	void load(const FString& Slot = TEXT(""));
	UFUNCTION(Server, Reliable)
	void ServerSaveGame(const FString& Slot);
	UFUNCTION(Server, Reliable)
	void ServerLoadGame(const FString& Slot);
	/** Server -> client: the loaded save had this player's character (no character creation). */
	UFUNCTION(Client, Reliable)
	void ClientLoadedCharacter();
	/** The subtitle shown goes (its line was skipped). */
	void HideSubtitle();
	/** A spoken line's subtitle on this player's HUD. */
	void ShowSubtitle(const FString& Speaker, const FString& Text, float Seconds);
	/** Floating Subtitles (po3_FloatingSubtitlesF4.dll): a line over its speaker's head. False if it isn't installed. */
	bool ShowFloatingSubtitle(AActor* Speaker, const FString& Name, const FString& Text, float Seconds);
	/** The speaker's floating line gone (cut short). */
	void HideFloatingSubtitle(AActor* Speaker);
	TSharedPtr<class SCEFloatingSubtitles> FloatingSubtitles;
	/** Server -> client: the player's dialogue choices (the pick goes back with ServerMessageBoxChosen). */
	UFUNCTION(Client, Reliable)
	void ClientDialogueChoices(int32 Id, const TArray<FString>& Prompts, const TArray<uint8>& Flags);
	/** Debug: picks a dialogue choice (0 positive, 1 negative, 2 neutral, 3 question). */
	UFUNCTION(Exec)
	void dialoguepick(int32 Choice);
	/** Debug: what the dialogue menu would show for a player response (INFO): its prompt, or with XDI its whole line. */
	UFUNCTION(Exec)
	void infoprompt(const FString& Info);
	/** Debug: closes the open menu screen as its Done/Back would (character creation, the Pip-Boy...). */
	UFUNCTION(Exec)
	void closemenu();
	/** The vanity camera (as tapping V): on or off; Yaw (degrees round the player, 180 = in front) and distance set it. */
	UFUNCTION(Exec)
	void vanity(float Yaw = -1000.f, float Distance = 0.f);
	/** Debug: lists a script's functions (or one, or those calling Needle) with their instructions, from its .pex. */
	UFUNCTION(Exec)
	void scriptdis(const FString& Script, const FString& Function = TEXT(""), const FString& Needle = TEXT(""));
	/** Debug: starts a scene (editor ID) / lists playing scenes. */
	/** Debug: an item into the pack as if picked up (a magazine teaches, a featured item shows its message). */
	UFUNCTION(Exec)
	void acquire(const FString& Item);
	UFUNCTION(Exec)
	void startscene(const FString& Scene, int32 Phase = 0, bool bForce = false);
	/** Server -> client: a line in the HUD's messages. */
	UFUNCTION(Client, Reliable)
	void ClientNotification(const FString& Text);
	/** Server -> client: a featured item taken (a perk magazine, a bobblehead): its message, animated Vault Boy and sting. */
	UFUNCTION(Client, Reliable)
	void ClientFeaturedItem(const FString& Text, const FString& Swf, float Seconds);
	/** Client -> server: what to put on the world map (sent back with ClientMapPins). */
	UFUNCTION(Server, Reliable)
	void ServerRequestMapPins();
	UFUNCTION(Client, Reliable)
	void ClientMapPins(const TArray<FCEMapPin>& Pins);
	const TArray<FCEMapPin>& GetMapPins() const { return MapPins; }
	/** Server -> client: a map marker found ("Discovered: ..." and the sound). */
	UFUNCTION(Client, Reliable)
	void ClientLocationDiscovered(const FString& Name);
	/** Server -> client: Game.ShowPerkVaultBoyOnHUD (the movie top left, the sound if any). */
	UFUNCTION(Client, Reliable)
	void ClientVaultBoy(const FString& Swf, FCEFormRef Sound);
	/** Server: the player took an item into their pack (from the world or a container): a book teaches what it teaches,
	 *  a featured item shows its message. */
	void NoteAcquired(const FFormKey& Item);
	/** Experience earned (and a new level, 0 if none): the HUD says so, the level-up sound plays. */
	UFUNCTION(Client, Reliable)
	void ClientXPGained(int32 Amount, int32 NewLevel);
	/** The perk chart (CEPerkChart.cpp): the next rank of a perk (by its first rank), or a point on S.P.E.C.I.A.L. */
	UFUNCTION(Server, Reliable)
	void ServerTakePerk(FCEFormRef Head);
	UFUNCTION(Server, Reliable)
	void ServerRaiseSpecial(int32 Index);
	/** Opens the perk chart (LevelUpMenu). */
	UFUNCTION(Exec)
	void perks(const FString& Select = TEXT(""));
	/** Debug: experience for the player. */
	UFUNCTION(Exec)
	void givexp(int32 Amount);
	/** Debug: adds (or with bAdd 0 removes) a perk rank by form or editor id; lists the player's perks with no argument. */
	UFUNCTION(Exec)
	void addperk(const FString& Perk = TEXT(""), int32 bAdd = 1);
	/** Debug: the perk chart's next rank of a perk (editor id or form of its first rank), as the chart would. */
	UFUNCTION(Exec)
	void takeperk(const FString& Perk);
	/** Debug: the player (or By, a character by editor id or reference) strikes Who for Damage (negative: down to -Damage percent of its health), as a hit would (assault, murder). */
	UFUNCTION(Exec)
	void hurt(const FString& Who, float Damage = 10.f, const FString& By = TEXT(""));
	/** Debug: By (a character by editor id or reference) lands a melee blow on Who with what it holds (its claws, fists),
	 *  a power attack if Power, through the whole hit (perks, blocks). */
	UFUNCTION(Exec)
	void strike(const FString& Who, const FString& By, int32 Power = 0);
	/** Test: Shots rounds of Weapon (form or editor ID) at Who from 3 m in front, Height cm above its feet (no shooter). */
	/** Test: the nearest Who (as strike's) says Text, overheard (not to the player), for Seconds. */
	UFUNCTION(Exec)
	void saytest(const FString& Who, const FString& Text, float Seconds = 4.f);
	UFUNCTION(Exec)
	void shotat(const FString& Who, const FString& Weapon, int32 Shots = 1, float Height = 120.f);
	/** Debug: the player's next hit lands as a critical (until VATS gives one). */
	UFUNCTION(Exec)
	void crit();
	/** Debug: changes Who's actor value (a form: Fallout4.esm:2E1 rads) by Amount, as ModValue. */
	UFUNCTION(Exec)
	void modav(const FString& Who, const FString& Value, float Amount);
	/** Debug: casts a spell, enchantment or potion (editor id or form) on someone, from the player (the game's "cast"). */
	UFUNCTION(Exec)
	void cast(const FString& Spell, const FString& Who = TEXT("player"));
	/** Debug: the player's crimes (crime factions, gold, hostility, stolen things); "clear" forgives them all. */
	UFUNCTION(Exec)
	void crime(const FString& Command = TEXT(""));
	/** Debug: sets S.P.E.C.I.A.L. (as the menu would, without its 28-point cap). */
	UFUNCTION(Exec)
	void setspecial(int32 S, int32 P, int32 E, int32 C, int32 I, int32 A, int32 L);
	/** Server -> client: a script's message box (the player's choice goes back with ServerMessageBoxChosen). */
	UFUNCTION(Client, Reliable)
	void ClientMessageBox(int32 Id, const FString& Title, const FString& Text, const TArray<FString>& Buttons);
	UFUNCTION(Server, Reliable)
	void ServerMessageBoxChosen(int32 Id, int32 Button);
	/** Server -> client: a terminal page (CETerminal.h); the player's picks and backing out go back with ServerTerminalChoose. */
	UFUNCTION(Client, Reliable)
	void ClientTerminalPage(const FCETerminalPage& Page);
	UFUNCTION(Server, Reliable)
	void ServerTerminalChoose(const FCEFormRef& Reference, const FCEFormRef& Root, const FCEFormRef& Terminal, int32 ItemId);
	/**
	 * Searching (CEPlayerContainer.cpp). Server: opens a corpse, or a placed container (CONT reference, contents kept
	 * by the scripts' state) for this player; what's in it goes to the client (the container menu) now and whenever
	 * it changes, until it's closed or the player walks away.
	 */
	/** A body searched, or (bLiving) a living NPC's trade (Actor.OpenInventory: companions, settlers). */
	void OpenContainer(class ACECharacter* Container, bool bLiving = false);
	/** The body being searched (host side; null for a container or on clients). */
	class ACECharacter* GetOpenedBody() const { return OpenedBody.Get(); }
	/** bRemote: opened by a script, from afar (no reach). */
	void OpenContainer(const FFormKey& Reference, const FFormKey& Base, const FVector& Location, bool bRemote = false);
	/** Server -> client: the open container (an id per opening; 0 closes the menu), its name and contents. */
	UFUNCTION(Client, Reliable)
	void ClientShowContainer(int32 Id, const FString& Name, const TArray<FCEInventoryItem>& Items, const TArray<FCEFormRef>& Equipped, bool bOwned, const TArray<int32>& Chances, bool bWorkbench);
	/** Moves up to Count of an item between the player and the open container (bTake: to the player). */
	UFUNCTION(Server, Reliable)
	void ServerTransferItem(FCEFormRef Item, int32 Count, bool bTake);
	UFUNCTION(Server, Reliable)
	void ServerTakeAll();
	/** A settlement workbench's Transfer: every piece of junk the player carries into it (the game's Store All Junk). */
	UFUNCTION(Server, Reliable)
	void ServerStoreAllJunkInOpened();
	UFUNCTION(Server, Reliable)
	void ServerCloseContainer();

	// ---------------------------------------------------------------- Photo Mode (CEPhotoMode.cpp)
	/** FO4 Photo Mode (f4pm.dll): its PhotoMenu.swf over a free camera; Esc leaves. The console's PhotoMode (its MCM
	 *  hotkey runs that) opens it. */
	UFUNCTION(Exec)
	void PhotoMode();
	void ClosePhotoMode();
	bool IsPhotoMode() const { return Photo.bOn; }
	/** The photo camera's view (and its depth of field and grading); false when not in Photo Mode. */
	bool PhotoView(struct FMinimalViewInfo& Out) const;
	struct FPhotoModeState
	{
		bool bOn = false;
		FVector Location = FVector::ZeroVector;
		FRotator Rotation = FRotator::ZeroRotator;
		float Fov = 70.f, DefaultFov = 70.f;
		float Roll = 0.f; // radians, as the menu sends it
		bool bDof = true, bDofTarget = false; // (the menu starts with depth of field on)
		float DofStrength = 0.5f, DofDistance = 200.f, DofRange = 300.f;
		float Brightness = 1.f, Saturation = 1.f, Contrast = 1.f, TintAlpha = 0.f, TintRed = 1.f, TintGreen = 1.f, TintBlue = 1.f;
		bool bPaused = false;
		float TimeMult = 1.f;
		bool bShowPlayer = true;
		float PlayerYaw = 0.f, PosX = 0.f, PosY = 0.f, PosZ = 0.f;
		FTransform PlayerStart;
		bool bMenuHidden = false;
		bool bHeld[6] = {};
		bool bFast = false;
	};
	FPhotoModeState Photo;
	void TickPhotoMode(float DeltaSeconds);
	/** Photo Mode's keys: the menu's (arrows, Q/E, F, Space, R, G), the camera's (WASD, Shift, the mouse). */
	bool PhotoModeKey(const FInputKeyEventArgs& Params);
	void ApplyPhotoPlayer();
	void SetPhotoMenuVisible(bool bVisible);
	void PhotoButton(int32 KeyCode, bool bPressed);
	/** Tests: a Photo Mode button (its key code: 81 Q, 69 E, 70 F, 32 Space, 82 R, 71 G) pressed and let go. */
	UFUNCTION(Exec)
	void photokey(int32 KeyCode);
	/** Tests: the photo camera moved (cm, along its heading) and turned (degrees). */
	UFUNCTION(Exec)
	void photocam(float Forward, float Right = 0.f, float Up = 0.f, float Yaw = 0.f, float Pitch = 0.f);

	// ---------------------------------------------------------------- Favourites (CEFavorites.cpp)
	/** In play: F opens the favourites, 1-9, 0, -, = use them. True if the key was theirs. */
	bool FavoritesKey(const FKey& Key);
	/** Uses (equips, or with ToggleEquip takes off) the favourite in Slot (0-11). */
	void UseQuickkey(int32 Slot);
	void OpenFavoritesMenu();
	void RefreshFavoritesMenu();
	void CloseFavoritesMenu();
	/** ToggleEquip (ToggleEquip.dll): a quick key on what's worn or drawn takes it off. */
	bool CanToggleEquip() const;
	/** Test: Item (editor id or Plugin:id) the favourite in Slot (0-11; -1 the first free). */
	UFUNCTION(Exec)
	void favorite(const FString& Item, int32 Slot = -1);
	/** Test: the quick key for Slot (0-11). */
	UFUNCTION(Exec)
	void quickkey(int32 Slot);
	/** Test: the favourites menu; IconBase >= 0 shows icon frames IconBase.. in its slots (to see which is which). */
	UFUNCTION(Exec)
	void favmenu(int32 IconBase = -1);
	int32 FavIconTest = -1;

	// ---------------------------------------------------------------- Rename Anything (CERename.cpp)
	/** Rename Anything (rename_anything.dll) is installed: the Pip-Boy renames items, setname anything. */
	bool CanRenameAnything() const;
	/** What's under the crosshair (a character, something built or placed), out to 20 m; its base too. */
	FFormKey LookedAtReference(FFormKey* OutBase = nullptr) const;
	/** Console (Rename Anything): setname "new name" on what's under the crosshair; no name restores the original.
	 *  (Typed as setname, which ProcessConsoleExec routes here: APlayerController has its own SetName.) */
	UFUNCTION(Exec)
	void renameref(const FString& Name = TEXT(""));
	virtual bool ProcessConsoleExec(const TCHAR* Cmd, FOutputDevice& Ar, UObject* Executor) override;
	/** Console: setname for a reference given by form key. */
	UFUNCTION(Exec)
	void setnameof(const FString& Reference, const FString& Name = TEXT(""));
	/** Debug: put a character (reference) on the line of sight, Distance cm ahead (ballistics tests). */
	UFUNCTION(Exec)
	void placeinline(const FString& Reference, float Distance);
	/** Debug: in the open Pip-Boy, select an item (form key) and use it (E: equip, read, play). */
	UFUNCTION(Exec)
	void pipuse(const FString& Item);
	/** Debug: a living NPC's trade (Actor.OpenInventory, forced). */
	UFUNCTION(Exec)
	void openinventory(const FString& Who);
	/** Debug: rename an item the player carries (by form key), as the Pip-Boy's T does. */
	UFUNCTION(Exec)
	void renameitem(const FString& Item, const FString& Name = TEXT(""));

	// ---------------------------------------------------------------- sleeping and waiting (CESleepWait.cpp)
	/** T: the wait menu while seated, the sleep menu in a bed (as the game allows). */
	void WaitPressed();
	/** Baka Wait Anywhere's hotkey: the wait menu anywhere, as its MCM switches allow. */
	void WaitAnywhere();
	void OpenSleepWaitMenu(bool bSleep, bool bAnywhere);
	/** Why resting isn't allowed now (the game's message), or empty. */
	FString RestBlockedReason(bool bSleep, bool bAnywhere) const;
	/** Rest the hours the menu shows (Hours < 0) or these; the clock runs on an hour at a time. */
	void SleepWaitAccept(int32 Hours);
	void CloseSleepWaitMenu();
	/** Client -> server: resting begins (bStart) or ends after Hours (the scripts' clock, sleep/wait events, healing). */
	UFUNCTION(Server, Reliable)
	void ServerRest(int32 Hours, bool bSleep, bool bStart, bool bInterrupted = false);
	/** Client -> server: an hour of resting passes on the world's clock. */
	UFUNCTION(Server, Reliable)
	void ServerPassRestHour(bool bSleep);
	/** Debug: the wait (0) or sleep (1) menu, anywhere; rest that many hours in it (-1: what it shows). */
	UFUNCTION(Exec)
	void waitmenu(int32 bSleep = 0);
	UFUNCTION(Exec)
	void waitaccept(int32 Hours = -1);

	// ---------------------------------------------------------------- weapon and armour workbenches (CEModBench.cpp)
	/** Server: the player uses furniture Base (placed as Reference at Where): a weapons or armour workbench opens its
	 *  menu (true); anything else is left to the caller. */
	bool StartModBench(const FFormKey& Reference, const FFormKey& Base, const FVector& Where);
	/** Server -> client: a workbench's menu (an id per opening; 0 closes it): its type (WBDT), the components its
	 *  settlement's workbench holds, and the mods the player can't make yet with what each needs (perks). */
	UFUNCTION(Client, Reliable)
	void ClientShowModBench(int32 Session, uint8 Bench, const TArray<FCEInventoryItem>& Stock, const TArray<FCEFormRef>& Locked, const TArray<FString>& LockedNeeds, bool bCanStoreJunk);
	/** Client -> server: the open workbench's Store All Junk (R): the player's junk into its settlement's workbench. */
	UFUNCTION(Server, Reliable)
	void ServerStoreAllJunk(int32 Session);
	/** Client -> server: fit Mod to the player's Item (made from its recipe, or its loose mod used). */
	UFUNCTION(Server, Reliable)
	void ServerCraftMod(int32 Session, FCEFormRef Item, FCEFormRef Mod);
	UFUNCTION(Server, Reliable)
	void ServerEndModBench(int32 Session);
	/** Server -> client: a chemistry station's / cooking's menu (CECraftBench.cpp): the recipes shown, with what each
	 *  still needs (empty: the player may make it; else the perks it takes). */
	UFUNCTION(Client, Reliable)
	void ClientShowCraftBench(int32 Session, uint8 Bench, const TArray<FCEInventoryItem>& Stock, const TArray<FCEFormRef>& Recipes, const TArray<FString>& Needs);
	/** Client -> server: make Recipe Times times at the open crafting bench. */
	UFUNCTION(Server, Reliable)
	void ServerCraftRecipe(int32 Session, FCEFormRef Recipe, int32 Times);
	/** Debug: a chemistry station's (0) or cooking's (1) menu, anywhere. */
	UFUNCTION(Exec)
	void craftbench(int32 bCooking = 0);
	/** Debug: a weapons (0) or armour (1) workbench's menu, anywhere. */
	UFUNCTION(Exec)
	void modbench(int32 bArmor = 0);
	/** Debug: the open workbench menu: "item i", "slot i", "mod i" select; "build", "close"; "dump" logs it all. */
	UFUNCTION(Exec)
	void modbenchkey(const FString& Action, int32 Index = 0);

	// ---------------------------------------------------------------- bartering (CEBarter.cpp)
	/** Server: trading with Vendor from its vendor faction's chest (Actor.ShowBarterMenu). */
	bool StartBarter(const FFormKey& Vendor, const FFormKey& Faction);
	/** Server -> client: a trade (an id per opening; 0 closes it): the vendor's stock with what each costs, what the
	 *  vendor pays for each of the player's things it buys, and its caps. */
	UFUNCTION(Client, Reliable)
	void ClientShowBarter(int32 Session, const FString& VendorName, const TArray<FCEBarterItem>& VendorItems, const TArray<FCEBarterItem>& SellPrices, int32 VendorCaps);
	/** Client -> server: the trade as offered (prices are worked out again there). */
	UFUNCTION(Server, Reliable)
	void ServerBarterTrade(int32 Session, const TArray<FCEBarterItem>& Buy, const TArray<FCEBarterItem>& Sell);
	UFUNCTION(Server, Reliable)
	void ServerEndBarter(int32 Session);
	/** Debug: trade with a placed actor (form key or editor id), as its dialogue would. */
	UFUNCTION(Exec)
	void barter(const FString& Reference);
	/** Debug: in the barter menu, move a row across (side 0 the player's, 1 the vendor's), accept (R), reset (T). */
	UFUNCTION(Exec)
	void barterkey(const FString& Action, int32 Side = 0, int32 Index = 0, int32 Count = 1);
	/** Debug: searches a placed actor (form key) wherever it is, as if activated. */
	UFUNCTION(Exec)
	void search(const FString& Reference);
	/** Debug: pickpockets someone (FindCharacterNamed) as if activated while sneaking; then lists each thing's chance. */
	UFUNCTION(Exec)
	void pickpocket(const FString& Who);
	/** Debug: takes (or, Put 1, slips in) Count of an item through the open container menu. */
	UFUNCTION(Exec)
	void containertake(const FString& Item, int32 Count = 1, int32 Put = 0);
	/** Debug: logs every material on an actor's ("player" or form key) mesh parts with its texture parameters (size, mips, resident mips). */
	UFUNCTION(Exec)
	void mattex(const FString& Reference);
	/** Debug: shows an impact (IPCT form key) where the view points, as a shot's; OnActor 1 as on a character (splatter behind). */
	UFUNCTION(Exec)
	void impact(const FString& Impact, int32 OnActor = 0);
	/** Debug: a placed actor's skeleton as a tree; bones its ragdoll simulates are marked, and each body part's bones counted. */
	UFUNCTION(Exec)
	void bonetree(const FString& Reference);
	/** Debug: enables (or with 0 disables) a placed reference, as a script's Enable / Disable does. */
	UFUNCTION(Exec)
	void enableref(const FString& Reference, int32 bOn = 1);
	/** Debug: lifts a script's screen fade (test shortcuts that skip the scene that fades back in). */
	UFUNCTION(Exec)
	void fadein();
	/** Debug: the placed containers (CONT) and locked doors within Radius cm, nearest first: reference, base, name, distance, lock. */
	UFUNCTION(Exec)
	void containers(float Radius = 2000.f);
	/** Debug: turn the view to a placed reference (Up cm above its origin). */
	/** Drops Count of an item from the player's inventory onto the ground in front, as the Pip-Boy's drop does. */
	UFUNCTION(Exec)
	void dropitem(const FString& Item, int32 Count = 1);
	UFUNCTION(Exec)
	void lookatref(const FString& Reference, float Up = 30.f);
	/** Debug: a key for the open menu (container menu: E, R, A, D, W, S, Tab). */
	UFUNCTION(Exec)
	void menukey(const FString& Key);
	/**
	 * Locks (CEPlayerLockpick.cpp). Server: Activate met a locked door or container. A key the player carries unlocks
	 * it (true: activate it again); otherwise they pick the lock (the lockpicking screen) if they can, or hear why not.
	 */
	bool TryLocked(const FFormKey& Reference);
	/** Server -> client: pick this lock (its level: 1..100). */
	UFUNCTION(Client, Reliable)
	void ClientStartLockpick(FCEFormRef Reference, int32 Level, float SweetSpotScale, bool bUnbreakable);
	/** Client -> server: the pick broke (one bobby pin used up), or (bOpened) the lock turned; or the player gave up (bQuit). */
	UFUNCTION(Server, Reliable)
	void ServerLockpickResult(FCEFormRef Reference, bool bOpened, bool bQuit);
	/** Debug: locks (or with 0 unlocks) a placed reference; Level >= 0 sets its lock level too. */
	UFUNCTION(Exec)
	void lockref(const FString& Reference, int32 bLock = 1, int32 Level = -1);
	/** Debug: on the lockpicking screen, the pick to Angle (degrees, 0 straight up, + right) and the lock turned for Seconds. */
	UFUNCTION(Exec)
	void picklock(float Angle, float Seconds = 1.f);
	/** Debug: saves the 3D lock's picture (the lockpicking rig's capture) to Saved/LockpickCapture.png. */
	UFUNCTION(Exec)
	void lockshot();
	/** Server -> client: a game menu a script opened ("LooksMenu"); its closing goes back with ServerMenuClosed. */
	UFUNCTION(Client, Reliable)
	void ClientOpenMenu(const FString& Menu);
	/** Server -> client: a mod's custom menu (UI.OpenMenu of one registered): its movie path and flags. */
	UFUNCTION(Client, Reliable)
	void ClientOpenCustomMenu(const FString& Menu, const FString& Path, int32 MenuFlags, int32 Depth);
	/** Server -> client: a script's UI.Set on one of the player's menus (the HUD: FCEHud::SetScriptValue). */
	UFUNCTION(Client, Reliable)
	void ClientSetMenuValue(const FString& Menu, const FString& Path, const FString& Value);
	/** A script's UI.Get on this (local) player's menus; unset if not shown here or no such value. */
	TOptional<FString> GetMenuValue(const FString& Menu, const FString& Path) const;
	/** Server -> client: a script's video (Game.PlayBink). */
	UFUNCTION(Client, Reliable)
	void ClientPlayMovie(const FString& Name);
	/** The script's video ended (or wasn't shown): the game goes on. */
	UFUNCTION(Server, Reliable)
	void ServerMovieFinished();
	UFUNCTION(Server, Reliable)
	void ServerMenuClosed(const FString& Menu);
	/** A game menu (by the game's name: "PipboyMenu", "ContainerMenu"...) opened here: scripts hear it. */
	UFUNCTION(Server, Reliable)
	void ServerMenuOpened(const FString& Menu);
	/** Server -> client: a script's UI.CloseMenu: closes that menu if it's the one shown. */
	UFUNCTION(Client, Reliable)
	void ClientCloseMenu(const FString& Menu);
	/** The S.P.E.C.I.A.L. menu's result: the name and the seven values (1-10 each). */
	UFUNCTION(Server, Reliable)
	void ServerSetSpecial(const FString& Name, const TArray<uint8>& Values);
	/** Server -> client: what scripts' input enable layers turn off (FCEInputDisabled flags). */
	UFUNCTION(Client, Reliable)
	void ClientSetInputDisabled(uint32 Flags);
	uint32 GetScriptInputDisabled() const { return ScriptInputDisabled; }
	/** Server -> client: first or third person, as a script forces it. */
	UFUNCTION(Client, Reliable)
	void ClientForceFirstPerson(bool bFirstPerson);
	/** The console's answer to the open message box (for tests): picks button Index (0 = the first). */
	UFUNCTION(Exec)
	void msgbox(int32 Index);
	/** Clicks the open Pip-Boy at a fraction of the screen (0-1), as the mouse would. */
	UFUNCTION(Exec)
	void pipclick(float X, float Y);
	/** Debug: opens a mod's custom menu (registered by its scripts, else Path's movie: "WheelMenu/WheelMenu"); "close Name" closes it. */
	UFUNCTION(Exec)
	void custommenu(const FString& Name, const FString& Path = TEXT(""), int32 Flags = 4);
	/** Debug: a key (Windows virtual-key code) pressed and let go on the custom menus. */
	UFUNCTION(Exec)
	void custommenukey(const FString& Name, int32 KeyCode);
	/** Debug: text typed into a custom menu (its focused text field), one character at a time. */
	UFUNCTION(Exec)
	void custommenutext(const FString& Name, const FString& Text);
	/** Debug: logs a custom menu's display tree (name, visible, alpha, place, scale) to Depth levels. */
	UFUNCTION(Exec)
	void custommenudump(const FString& Name, int32 Depth = 4);
	/** Debug: logs the game viewport's widget tree (type, visibility, size, opacity) to Depth levels. */
	UFUNCTION(Exec)
	void uiwidgets(int32 Depth = 6);
	/** Debug: a click on a custom menu at a point of its stage (its own pixels: 1280 x 720 for most); Right 1 right clicks, 2 only logs what's there. */
	UFUNCTION(Exec)
	void custommenuclick(const FString& Name, float X, float Y, int32 Right = 0);
	/** Debug: logs a custom menu's value by its dotted path (root1.x.y). */
	UFUNCTION(Exec)
	void custommenuget(const FString& Name, const FString& Path);
	/** Debug: opens (1) or shuts (0) a door or lid by reference, or "nearest" to the player. */
	UFUNCTION(Exec)
	void setopen(const FString& Reference, int32 bOpen = 1);
	/** Picks the open terminal's Nth visible line (0 first); termback backs out (Tab). */
	UFUNCTION(Exec)
	void termpick(int32 Row);
	UFUNCTION(Exec)
	void termback();
	/** The quests this player has been told about (the Pip-Boy's QUESTS). */
	const FCEJournal& GetJournal() const { return Journal; }

	/** Server side: frames and sends a whole message to this player. */
	void SendMessageToClient(const TArray<uint8>& Message);

	CESim::FSimClient* GetSimClient() const { return SimClient.Get(); }

	/** The game's toggle-collision console command: fly through walls and back. */
	UFUNCTION(Exec)
	void tcl();
	/** The game's god mode: players take no damage (ce.Combat.God; the host's setting, for everyone). */
	UFUNCTION(Exec)
	void tgm();
	/** Logs an interface movie's display tree (hud or pipboy), from a dotted instance path if given. */
	UFUNCTION(Exec)
	void uitree(const FString& Which, const FString& Path = TEXT(""), int32 Depth = 6);

	/** Names the object under the crosshair (reference, base, plugin, mesh, collision), like clicking it in the game's console. */
	UFUNCTION(Exec)
	void inspect();
	/** Spawns an NPC (base form "Fallout4.esm:019FD9") Distance cm in front of you, facing you (server). */
	UFUNCTION(Exec)
	void placeatme(const FString& Base, float Distance = 150.f, float Height = 0.f);
	/** Debugging: moves a reference ("Fallout4.esm:01CA7D", Codsworth) Distance cm in front of you (its character too). */
	UFUNCTION(Exec)
	void bring(const FString& Reference, float Distance = 300.f);
	/** Activates a reference by form ("Fallout4.esm:06D13C") as you would by pressing E on it (scripts and activate children). */
	UFUNCTION(Exec)
	void activateref(const FString& Reference);
	/** Debug: talk to someone (a reference "Fallout4.esm:0C5082") as activating them does, from wherever you are. */
	UFUNCTION(Exec)
	void talkto(const FString& Reference);
	/** Debug: someone says a dialogue line whatever its conditions: `sayinfo Fallout4.esm:0A7D38 Fallout4.esm:0AE7FF`. */
	UFUNCTION(Exec)
	void sayinfo(const FString& Reference, const FString& Info);
	/**
	 * Stands you Distance game units in front of a reference ("Fallout4.esm:075039"), facing it, so `activate` uses it as
	 * pressing E would (furniture seats you); a negative distance stands behind it. For testing.
	 */
	UFUNCTION(Exec)
	void approach(const FString& Reference, float Distance = 70.f);
	/** Moves you to a point in game units (feet at Z), like the game's SetPos; Yaw (degrees) turns you to face it if given. */
	UFUNCTION(Exec)
	void setpos(float X, float Y, float Z, float Yaw = -1000.f, float Pitch = 0.f);
	/** Lists props near you a character walks through (debugging collision). */
	UFUNCTION(Exec)
	void probecollision(float Radius = 3000.f);
	/** Debug: turn the view to a game-space point. */
	UFUNCTION(Exec)
	void lookat(float X, float Y, float Z);
	/** Tests: turns the view to Yaw/Pitch (degrees), first moving the body Forward cm along Yaw (out from under a roof). */
	UFUNCTION(Exec)
	void view(float Yaw, float Pitch, float Forward = 0.f);
	/** Aims the view at the nearest NPC whose base editor ID contains Who (at its body, wherever that lies). */
	UFUNCTION(Exec)
	void lookatnpc(const FString& Who, const FString& Bone = TEXT(""));
	/** Debug: what the nearest NPC whose base editor ID contains Who is doing (its AI's state). */
	UFUNCTION(Exec)
	void aiinfo(const FString& Who);
	/** Host, multiplayer tests: puts another player's body Distance cm ahead of this one, facing it. */
	UFUNCTION(Exec)
	void placeother(float Distance = 250.f);
	/** Opens a mod's settings page (its MCM name; empty: the list of mods). */
	UFUNCTION(Exec)
	void mcm(const FString& ModName, int32 Page = 0);
	/** Kills the player ("player") or the nearest character whose base editor ID contains Who (the game's kill). */
	UFUNCTION(Exec)
	void kill(const FString& Who = TEXT("player"));
	/** Debug: logs the behaviour graph events (containing Filter) of the nearest character whose base editor ID contains Who ("player": the player). */
	UFUNCTION(Exec)
	void graphevents(const FString& Who, const FString& Filter = TEXT(""));
	/** Debug: knocks the nearest character named Who ("player": the player) off its feet, flung backwards at Speed cm/s. */
	UFUNCTION(Exec)
	void knockdown(const FString& Who, float Speed = 500.f);
	/** Debug: logs, each frame for Seconds, how far Who's bones move (pops show as one big jump). */
	UFUNCTION(Exec)
	void watchpose(const FString& Who, float Seconds = 6.f);
	/** Debug: makes Who essential (down and bleeding out at no health, not dead). */
	UFUNCTION(Exec)
	void setessential(const FString& Who, int32 bOn = 1);
	/** Debug: Who lies down in the nearest bed (within 200 m); standup gets them out of whatever furniture they're in. */
	UFUNCTION(Exec)
	void usebed(const FString& Who);
	UFUNCTION(Exec)
	void standup(const FString& Who);
	/** Debug: sets Who's face expression morph (Mfg id 0-49, intensity 0-100) as LL_FourPlay's MfgMorph does; id -1 = neutral. */
	UFUNCTION(Exec)
	void mfg(const FString& Who, int32 Id, int32 Intensity = 100);
	/** Debug: a sound category's chain (itself up to the master), scripts' controls on it, what they make of its sounds. */
	UFUNCTION(Exec)
	void soundcat(const FString& Category);
	/** Debug: plays an art object (ARTO form key) on Who as VisualEffect.Play does, for Seconds (-1: until stopped; 0: stop). */
	UFUNCTION(Exec)
	void artobject(const FString& Who, const FString& Art, float Seconds = -1.f);
	/** Debug: sets off an explosion (EXPL editor ID) Distance in front of Who, as if thrown by the player (or By: another). */
	UFUNCTION(Exec)
	void blastat(const FString& Who, const FString& Explosion, float Distance = 200.f, const FString& By = TEXT(""));
	/** A character's active graph tree (fp 1: the player's first-person graph). */
	UFUNCTION(Exec)
	void graphtree(const FString& Who, int32 FirstPerson = 0);
	/** Debug: sends events (comma separated) to the player's first-person graph, logging which it answers. */
	UFUNCTION(Exec)
	void fpevent(const FString& Events);
	UFUNCTION(Exec)
	void fppipboy(int32 bIn);
	/** Baka's Quick-Boy key (its hotkey's script global): the Pip-Boy menu full screen or on the wrist. */
	void ToggleQuickBoy();
	/** Debug: as the Quick-Boy key. */
	UFUNCTION(Exec)
	void quickboy();
	/** Debug: writes the wrist Pip-Boy's screen texture to Saved/PipWrist.png. */
	UFUNCTION(Exec)
	void pipwristdump();
	/** The attack button, Count times (for test runs): fires or swings what's equipped. */
	UFUNCTION(Exec)
	void attack(int32 Count = 1);
	/** The attack button pressed and let go (left click): attacks, or in a conversation skips the line. */
	UFUNCTION(Exec)
	void click();
	/** Reload the drawn gun (R tapped). */
	UFUNCTION(Exec)
	void reload();
	/**
	 * NAF scenes (listen server / single player): "naf info"; "naf start <position> [who]" (the player, and the nearest
	 * character named Who); "naf stop" (every scene); "naf idle <clip under Meshes/> [who]" (NAF.PlayDynamicIdle);
	 * "naf idlestop [who]".
	 */
	UFUNCTION(Exec)
	void naf(const FString& Command, const FString& Arg = TEXT(""), const FString& Who = TEXT(""));
	/** Aim down the sights / block (the right button), 1 on, 0 off. */
	UFUNCTION(Exec)
	void aim(int32 bOn = 1);
	/** Debug: the mouse wheel turned Steps notches (up positive): a scope's Scroll Zoom, else the camera's zoom. */
	UFUNCTION(Exec)
	void wheel(int32 Steps = 1);
	/** Debug: Shift held (1) or let go (0): holding breath on a scope, else sprinting. Logs AP and the scope's sway. */
	UFUNCTION(Exec)
	void holdbreath(int32 bOn = 1);
	/** Debug: cuts off (or with Explode 1 bursts) the nearest NPC Who's body part (Head1, LeftArm1, ... or a node). */
	UFUNCTION(Exec)
	void dismember(const FString& Who, const FString& Part, int32 Explode = 0);
	/** Debug: logs a record's fields ("Plugin.esm:hex" or "TYPE:EditorId", e.g. NPC_:LvlRadroach), each as hex. */
	UFUNCTION(Exec)
	void dumprecord(const FString& Form);
	/** Lists a mesh's Havok bodies (the node each moves, shape pieces, mass) and joints. */
	UFUNCTION(Exec)
	void nifphysics(const FString& Path);
	/** Lists a model's drawn shapes: name, part, triangles, bounds, material (what collides when its Havok can't be read). */
	UFUNCTION(Exec)
	void nifshapes(const FString& Path);
	/** Every solid surface straight down through game X Y (from Z, 20 m deep): what each is, top first. */
	/** Debug: what blocks the player straight ahead (to Distance cm), traced at several heights: each thing named. */
	UFUNCTION(Exec)
	void traceahead(float Distance = 300.f);
	UFUNCTION(Exec)
	void traceat(float X, float Y, float Z);
	/** Placed models within Radius game units of the player whose path contains Filter ("leaf"), with where the ground is under each. */
	UFUNCTION(Exec)
	void nearrefs(float Radius = 500.f, const FString& Filter = TEXT(""));
	/** A moving reference's parts (a lift, a door): where each is now. */
	UFUNCTION(Exec)
	void animparts(const FString& Reference);
	/** Debug: lists data files (archives + loose) under a prefix with a suffix: counts by extension, then the first Max paths. */
	/** Debug: plays a sound: a SNDR editor ID or form ("Plugin.esm:hex"), or a data path (sound/... or music/...); "at" = 3D in front of you.
	 *  A file with an output model (SOPM editor ID or form) plays as a voice line through it (its effects and reverb send). */
	/** The Pip-Boy radio: a frequency or a station's name (part of it) tunes in, "off" turns it off; no argument lists stations. */
	UFUNCTION(Exec)
	void radio(const FString& What = TEXT(""));
	UFUNCTION(Exec)
	void playsound(const FString& What, const FString& Where = TEXT(""), const FString& OutputModel = TEXT(""));
	/** Debug: records what the player hears (the mixer's output; "reverb": the room reverb's alone) for Seconds, to Saved/AudioRecordings/<Name>.wav. */
	UFUNCTION(Exec)
	void audiorecord(float Seconds, const FString& Name = TEXT("record"), const FString& What = TEXT(""));
	/** Debug: music: "status", "stop", or a MUSC editor ID / form to push. */
	UFUNCTION(Exec)
	void music(const FString& What = TEXT("status"));
	/** Debug: what the sound system has loaded and playing. */
	UFUNCTION(Exec)
	void audio(const FString& Record = TEXT(""));
	/** Debug: decodes a data file (spaces as '+') now and logs its length, peak, RMS and a pitch estimate from zero crossings. */
	UFUNCTION(Exec)
	void audiocheck(const FString& Path);
	/** Debug: logs forms of a record type whose editor ID contains Part ("findforms SNDR UIPip"). */
	/** Debug: a quest's scenes (or one scene), their phases and actions, and the first line of each topic. */
	UFUNCTION(Exec)
	void scenes(const FString& QuestOrScene, int32 bLines = 1);
	/** Debug: a weapon's default mods and the properties they set. */
	UFUNCTION(Exec)
	void weaponmods(const FString& Weapon);
	/** Debug: an instance naming rules record (editor id or plugin:hex), rulesets and names with their keywords. */
	UFUNCTION(Exec)
	void innr(const FString& Rules);
	/** Fits an object mod (OMOD editor id or Plugin.esp:id) on the drawn weapon, in place of its own there; "none" takes them off. */
	UFUNCTION(Exec)
	void attachmod(const FString& Mod);
	/** Debug: records of a type (CELL, REFR ..) carrying a field (XOWN ..), with its bytes. */
	UFUNCTION(Exec)
	void findfield(const FString& Type, const FString& Field, int32 Max = 20);
	UFUNCTION(Exec)
	void findforms(const FString& Type, const FString& Part, int32 Max = 200);
	UFUNCTION(Exec)
	void vfsfind(const FString& Prefix, const FString& Suffix = TEXT(""), int32 Max = 40);
	/** Sets a mod's setting as the mod settings menu would (control by id, property or text). */
	UFUNCTION(Exec)
	void mcmset(const FString& ModName, const FString& Control, const FString& Value);
	/** Saved mod settings (MCM Settings Manager's slots): "list", "apply <slot>", "save <slot, 0 for new> <name>". */
	UFUNCTION(Exec)
	void mcmpreset(const FString& Args);

	/**
	 * The game's PlayGamebryoAnimation (pga): `pga <animation> [reference]` plays a NIF animation on the object under
	 * the crosshair (or the reference given, "Fallout4.esm:0330C3"); `pga` alone lists the object's animations.
	 */
	UFUNCTION(Exec)
	void pga(const FString& Animation, const FString& Reference);
	/** Test: ObjectReference.SetScale / Actor.SetAlpha on a reference ("Plugin.esm:ID", "player" = yours; host only). */
	UFUNCTION(Exec)
	void setscale(const FString& Reference, float Scale);
	UFUNCTION(Exec)
	void setalpha(const FString& Reference, float Alpha);
	/** What weather lies outdoors (wet, snow, sand 0..1, and the drift); with values (-1 keeps one), sets it (host). */
	UFUNCTION(Exec)
	void surface(float Wet = -1.f, float Snow = -1.f, float Sand = -1.f);
	/** Test: ObjectReference.TranslateTo by an offset (game units; turning Turn degrees about Z), at Speed units/s. */
	UFUNCTION(Exec)
	void translate(const FString& Reference, float X, float Y, float Z, float Speed = 50.f, float Turn = 0.f);
	/** Host: sends the first friend alone to an interior's entry (separate areas: tests). */
	UFUNCTION(Exec)
	void cocfriend(const FString& Cell);
	/** Host: goes alone to an interior's entry (friends keep the place left behind). */
	UFUNCTION(Exec)
	void cochost(const FString& Cell);
	/** The places held at once and who is in each (host), or the one built here (friend). */
	UFUNCTION(Exec)
	void areas();
	/** Walks for Seconds, Direction degrees from the way the camera faces (90 right, 180 back); for testing without key presses. */
	UFUNCTION(Exec)
	void walk(float Seconds = 2.f, float Direction = 0.f);
	double AutoWalkUntil = 0.0;
	/** Jumps once (as the jump key does); for testing without key presses. */
	UFUNCTION(Exec)
	void jump();
	/** Sprint held (1) or let go (0), as the sprint key; -1 just logs the AP left (and whether in the air). For testing. */
	UFUNCTION(Exec)
	void sprint(int32 On = 1);
	/** Degrees from facing the test walk goes (0 forward, 90 right, 180 back). */
	float AutoWalkDirection = 0.f;
	/** Turns the view steadily for Seconds (degrees a second; yaw + right, pitch + up), as a mouse would; for testing. */
	UFUNCTION(Exec)
	void turn(float Seconds, float YawRate, float PitchRate = 0.f);
	double AutoTurnUntil = 0.0;
	FVector2f AutoTurnRate = FVector2f::ZeroVector;
	/** Shoves the physics object under the crosshair (a hinged gate, a swing) away at Speed cm/s; for testing joints. */
	UFUNCTION(Exec)
	void poke(float Speed = 300.f);

	UFUNCTION(Server, Reliable)
	void ServerPlayAnimation(const FString& Animation, const FString& Reference);

	/** Time and weather, as the game's console has them: `gamehour 21`, `timescale 20`, `fw <weather>` (fade), `sw <weather>` (at once), `weather` (what it is now). */
	UFUNCTION(Exec)
	void gamehour(float Hour);
	UFUNCTION(Exec)
	void timescale(float Scale);
	UFUNCTION(Exec)
	void fw(const FString& Weather);
	UFUNCTION(Exec)
	void sw(const FString& Weather);
	/** blast [damage] [radius cm]: (host, testing) a blast where the view points: breakable things and props take it. */
	UFUNCTION(Exec)
	void blast(float Damage = 150.f, float Radius = 250.f);
	/** setup mods|base: the setup screen's choice (the mod list or the game alone), then the data loads. */
	UFUNCTION(Exec)
	void setup(const FString& Which);
	/** worldweather [climate|winter|gloom|storms]: the game world's weather setting (host), or what it is. */
	UFUNCTION(Exec)
	void worldweather(const FString& Mode);
	UFUNCTION(Exec)
	void weather();
	/** Logs the climate's weathers' god rays (GDRY): how strong each one's light shafts are. */
	UFUNCTION(Exec)
	void godrayssurvey();
	/** The game's travel commands: `coc <cell>` (interior; an exterior cell's editor ID goes outside), `cow <worldspace> <x> <y>`. */
	UFUNCTION(Exec)
	void coc(const FString& Cell);
	/** fov <degrees>: the camera's field of view (horizontal, kept in the settings, as Settings > Field of view);
	 *  0 shows it. The arms and weapon have their own: ce.Camera.FirstPersonFOV. */
	virtual void FOV(float NewFOV) override;
	/** Where the player is (game units, and Unreal cm), like the game's getpos. */
	UFUNCTION(Exec)
	void pos();
	/** The drifts built round the player (cells, depth, triangles). */
	UFUNCTION(Exec)
	void drifts();
	UFUNCTION(Exec)
	void cow(const FString& World, int32 X, int32 Y);
	/** Server: runs a sky command (see above) and tells this player the result. */
	UFUNCTION(Server, Reliable)
	void ServerSkyCommand(const FString& Command, const FString& Argument);
	UFUNCTION(Client, Reliable)
	void ClientShowMessage(const FString& Text);

	UFUNCTION(Server, Reliable)
	void ServerToggleNoClip();

	/** The game's PlayIdle on the player: `playidle <IDLE editor ID>` (e.g. IdleOutroPlayerWalk); `stopidle` ends it. */
	UFUNCTION(Exec)
	void playidle(const FString& Idle);
	UFUNCTION(Exec)
	void stopidle();
	/** Performs an action (AACT editor ID, e.g. ActionIdleFlavor): the idle its tree picks for the player plays. */
	UFUNCTION(Exec)
	void action(const FString& Action);
	UFUNCTION(Server, Reliable)
	void ServerAction(const FString& Action);
	/** Uses what the view looks at, as E does (doors, furniture; again to get up). */
	UFUNCTION(Exec)
	void activate();
	UFUNCTION(Server, Reliable)
	void ServerPlayIdle(const FString& Idle);

	/** The game's Activate (E): use the door or lid in front of the player. Start and direction are the player's view. */
	UFUNCTION(Server, Reliable)
	void ServerActivate(FVector_NetQuantize Start, FVector_NetQuantizeNormal Direction);
	/** Activating a power armour frame (FURN, FurnitureTypePowerArmor): in it. False if it isn't one. */
	bool EnterPowerArmor(const FFormKey& Reference, const FFormKey& Base);
	/** Out of the power armour worn (the frame left standing where they were, they a step behind it). */
	UFUNCTION(Server, Reliable)
	void ServerExitPowerArmor();
	/** Test: into the nearest power armour frame within Range cm (as activating it), or out of the one worn. */
	UFUNCTION(Exec)
	void powerarmor(int32 bIn = 1, float Range = 2000.f);

	/** The main menu's New: the server loads the new game's start cell (ce.NewGameCell); character creation follows. Also a console command. */
	UFUNCTION(Exec)
	void NewGame();
	UFUNCTION(Server, Reliable)
	void ServerNewGame();
	/** The game's ShowRaceMenu: character creation, on the player as they are. */
	UFUNCTION(Exec)
	void showracemenu();
	/** Debug: Looksmenu Player Rotation in character creation - a drag (rmb/lmb, pixels) with its key held, or "wheel" n
	 *  (+ in), or "reset"; logs the view. */
	UFUNCTION(Exec)
	void chargendrag(const FString& What, float X = 0.f, float Y = 0.f);
	/** Sets the player's body shape (thin, muscular, large; normalised), as character creation's sliders do. */
	UFUNCTION(Exec)
	void bodyshape(float Thin, float Muscular, float Large);
	/** Sets a face feature group's preset by group name and number (0: default), as character creation does. */
	UFUNCTION(Exec)
	void facepreset(const FString& Group, int32 Number);
	/** Sets face slider Index (from 0) to Value (-1 to 1). */
	UFUNCTION(Exec)
	void faceslider(int32 Index, float Value);
	/** Sculpts a face region, named without spaces or dashes ("NoseTip") or by id: position, rotation (-1..1), scale. */
	UFUNCTION(Exec)
	void facesculpt(const FString& Region, float X, float Y, float Z, float RotX = 0.f, float RotY = 0.f, float RotZ = 0.f, float Scale = 0.f);
	/**
	 * Sets a face tint option, by its name or texture name without spaces ("Dirt3", "FaceTat02_d") within an optional
	 * group ("SkinTone"; "*" = any): strength 0-1 (0 removes it) and colour number (from 1; 0 keeps the current one).
	 */
	UFUNCTION(Exec)
	void facetint(const FString& Group, const FString& Option, float Value, int32 Colour = 0);
	/** Wears (1) or takes off (0) a skin overlay, by name or key, spaces ignored (the first match). */
	UFUNCTION(Exec)
	void skinoverlay(const FString& Name, int32 bOn = 1);
	/** Front end: opens a screen (main, pause, multiplayer, settings, chargen, pipboy [page 0-4] [sub page], mods, terminal: a sample page). */
	UFUNCTION(Exec)
	void openmenu(const FString& Screen, int32 Page = -1, int32 SubPage = 0);
	/** Hosts a new game on the settings' port (as the multiplayer screen's button does). */
	UFUNCTION(Exec)
	void hostgame(int32 Port = 0);
	/** Joins a game (as the multiplayer screen's button does). */
	UFUNCTION(Exec)
	void joingame(const FString& Address);
	/** Opens this game to others (as the pause menu's button does). */
	UFUNCTION(Exec)
	void opentoothers();
	/** Surveys every script's natives (declared, called, implemented) into Saved/ScriptNativeSurvey.txt. */
	UFUNCTION(Exec)
	void scriptsurvey();
	/** Alias fills and condition functions every quest uses (Saved/QuestSurvey.txt). */
	UFUNCTION(Exec)
	void questsurvey();
	/** Every package procedure in the load order: in how many packages, used by how many NPCs and quest aliases, and
	 *  whether the AI carries it out (Saved/PackageSurvey.txt). */
	UFUNCTION(Exec)
	void packagesurvey();
	/**
	 * Debug: `npcproc <npc|near> <Procedure> [target: player|near|<reference>|none] [name=value,name=value]` gives an NPC
	 * a package of one procedure (Flee, UseWeapon, Activate, Guard, Range, Eat...), its target that, its location round
	 * itself, the named numbers and flags its inputs ("Volleys To Fire=2,Do No Damage?=1").
	 * `npcpack <npc|near> <package editor id|Plugin.esm:formid>` runs a package from the game data on an NPC instead.
	 */
	UFUNCTION(Exec)
	void npcpack(const FString& Who, const FString& Package);
	UFUNCTION(Exec)
	void npcproc(const FString& Who, const FString& Procedure, const FString& Target = TEXT("player"), const FString& Values = TEXT(""));
	/** Every condition in the load order by function: used how often, answered here or not (Saved/ConditionSurvey.txt). */
	UFUNCTION(Exec)
	void conditionsurvey();
	/** questsweep <plugin> [first] [count]: every quest of the plugin started in turn, a report in Saved/QuestSweep.txt
	 *  (a throwaway session: it changes the world). */
	UFUNCTION(Exec)
	void questsweep(const FString& Plugin, int32 First = 0, int32 Count = 0);
	/** Per plugin in load order: masters, start-up quests running, scripts missing, script errors (Saved/ModAudit.txt). */
	UFUNCTION(Exec)
	void modaudit(const FString& Only = TEXT(""));
	/** The game's quest console commands (quest by editor id or "Plugin.esm:hex"); host only. */
	UFUNCTION(Exec)
	void setstage(const FString& Quest, int32 Stage);
	UFUNCTION(Exec)
	void getstage(const FString& Quest);
	/** A global variable set as a script sets it (GameHour and GameDaysPassed move the world clock). Host. */
	UFUNCTION(Exec)
	void setglobal(const FString& Global, float Value);
	/** Debug: where the player (or a reference) is as scripts see it: cell, worldspace, location chain. */
	UFUNCTION(Exec)
	void whereami(const FString& Reference = TEXT(""));
	/** Debug: how a reference is drawn in the loaded cells (components, shared, hidden, collision) and whether scripts have it disabled. */
	UFUNCTION(Exec)
	void refdraw(const FString& Reference);
	/** Lists the scripts' distance watches and how far apart their references are now. */
	UFUNCTION(Exec)
	void watches();

	/** Debug: which archive or loose file provides a data path (e.g. textures/landscape/grass/x_d.dds), and a texture's format. */
	UFUNCTION(Exec)
	void whichfile(const FString& Path);
	UFUNCTION(Exec)
	void startquest(const FString& Quest);
	UFUNCTION(Exec)
	void stopquest(const FString& Quest);
	UFUNCTION(Exec)
	void completequest(const FString& Quest);
	UFUNCTION(Exec)
	void setobjectivedisplayed(const FString& Quest, int32 Objective, int32 bOn = 1);
	UFUNCTION(Exec)
	void setobjectivecompleted(const FString& Quest, int32 Objective, int32 bOn = 1);
	/** The scripts on a form or reference ("Plugin.esm:hex" or a quest's editor id) and their variables. */
	UFUNCTION(Exec)
	void scriptvars(const FString& Form);
	/** A quest's aliases: how each fills and what it holds. */
	UFUNCTION(Exec)
	void questaliases(const FString& Quest);
	/** Shows the running quests' shown objectives (the game's sqo). */
	UFUNCTION(Exec)
	void sqo();
	/** Logs natives scripts called this session that have no implementation yet. */
	UFUNCTION(Exec)
	void scriptmissing();
	/** Calls a global Papyrus function, as the game's console does: cgf "Class.Function" args... (server). */
	UFUNCTION(Exec)
	void cgf(const FString& Function, const FString& A1 = TEXT(""), const FString& A2 = TEXT(""), const FString& A3 = TEXT(""), const FString& A4 = TEXT(""), const FString& A5 = TEXT(""));
	/** Calls a function of a form's script as an MCM hotkey does: cqf "Plugin.esp|id" Function [args] (server). */
	UFUNCTION(Exec)
	void cqf(const FString& Form, const FString& Function, const FString& A1 = TEXT(""), const FString& A2 = TEXT(""), const FString& A3 = TEXT(""));
	/** Sets the player's LooksMenu skin override by key or id ("none": the race's skin). */
	UFUNCTION(Exec)
	void skin(const FString& Id);
	/** A worn skin overlay's settings: tint colour and opacity (A 0: its own colours), offset, size, layer. */
	UFUNCTION(Exec)
	void tattooset(const FString& Name, float R, float G, float B, float A, float OffsetU = 0.f, float OffsetV = 0.f, float Size = 1.f, int32 Layer = 0);
	/** Sets a body slider (LooksMenu body morph; "_" for spaces in its name, as "Boobs_Big"). 0 removes it; "*" all. */
	UFUNCTION(Exec)
	void bodymorph(const FString& Name, float Value);
	/** Applies a LooksMenu preset by name (part of it will do; "_" for spaces). */
	UFUNCTION(Exec)
	void looksmenupreset(const FString& Name);
	/**
	 * Inventory commands, as the game's: an item by editor ID ("Stimpak", "10mm") or "Plugin.esp|hexid". additem and
	 * removeitem change what the player carries (server); equipitem / unequipitem equip a carried item; inv lists it.
	 */
	UFUNCTION(Exec)
	void additem(const FString& Item, int32 Count = 1);
	UFUNCTION(Exec)
	void removeitem(const FString& Item, int32 Count = 1);
	UFUNCTION(Exec)
	void equipitem(const FString& Item);
	/** Debug: gives a character (you, or a reference "Fallout4.esm:0A7D38") an animation flavor keyword
	 *  (AnimFlavorHoldingBaby), as Actor.ChangeAnimFlavor does; "none" clears it. */
	UFUNCTION(Exec)
	void animflavor(const FString& Keyword, const FString& Reference = TEXT(""));
	UFUNCTION(Exec)
	void unequipitem(const FString& Item);
	UFUNCTION(Exec)
	void inv();
	/** Draws (1) or holsters (0) the weapon, as R does. */
	UFUNCTION(Exec)
	void drawweapon(int32 bDrawn = 1);
	UFUNCTION(Server, Reliable)
	void ServerAddItem(FCEFormRef Item, int32 Count);
	/** The Pip-Boy (Tab): opens or closes it. */
	void TogglePipBoy();
	/** The Pip-Boy light (Tab held): on (1), off (0), or switched (no argument). */
	UFUNCTION(Exec)
	void pipboylight(int32 On = -1);
	/** Sneaking on (1), off (0) or toggled (as Ctrl does). */
	UFUNCTION(Exec)
	void sneak(int32 On = -1);
	/** Host, testing: breaks the light nearest the player (as a shot would). */
	UFUNCTION(Exec)
	void breaklight();
	/** Logs the light components within Radius cm (default 3000) of the player: owner, kind, brightness, range, state. */
	UFUNCTION(Exec)
	void lights(float Radius = 3000.f);
	/** Tests: presses a key (an Unreal key name: Tab, E...) through Slate, as if typed, and lets it go after Hold seconds. */
	UFUNCTION(Exec)
	void presskey(const FString& Key, float Hold = 0.1f);
	/** Swaps the player's head part of a kind (HDPT type: 2 eyes, 3 hair...) for Part ("Plugin.esp|id" or "Plugin.esp:id"), or "none". */
	UFUNCTION(Exec)
	void headpart(int32 Type, const FString& Part);
	/** Takes off everything the player wears. */
	UFUNCTION(Exec)
	void unequipall();
	/** Switches the player's sex (the race's first preset for it), as character creation's Sex row does. */
	UFUNCTION(Exec)
	void sexchange();
	/** Logs the tint groups and options on offer, and the first overlays matching Filter. */
	UFUNCTION(Exec)
	void listtints(const FString& Filter = TEXT(""));
	/** Esc: the pause menu, or back out of the open one. */
	void ToggleMenu();
	class FCEFrontEnd* GetFrontEnd() const { return FrontEnd.Get(); }
	/** Mods' own Flash menus open here (F4SE custom menus). */
	class FCECustomMenus* GetCustomMenus() const { return CustomMenus.Get(); }
	/** A menu is up that has the mouse (a message box such as the workshop's scrap question, the wait menu, the Pip-Boy,
	 *  a container, a mod's Flash menu that takes input...): mouse buttons are the menu's, not attack or aim. */
	bool IsMenuOnScreen() const;

	/** Console lines for our settings ("ce.Something 1") go to the console variables directly: the engine's own "CE"
	 *  command (custom events) would otherwise take them, since "ce." reads as that command. */
	virtual FString ConsoleCommand(const FString& Command, bool bWriteToLog = true) override;

	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;
	/** Keys pressed and released go to scripts registered for them (the host's player: the scripts' player). */
	virtual bool InputKey(const FInputKeyEventArgs& Params) override;
	/** When this client's -CEClientRun script started (its pawn arrived); -1 before. */
	double ClientScriptStart = -1.0;

private:
	/** IsMenuOnScreen last tick (a menu coming up lets go of a held attack or aim). */
	bool bMenuWasOnScreen = false;
	uint32 ScriptInputDisabled = 0;
	/** Server: the container this player has open (a body, or a placed container), and its contents' revision last sent. */
	TWeakObjectPtr<class ACECharacter> OpenedBody;
	/** Server: the lock this player is picking (null: none). */
	FFormKey PickingLock;
	/** Server: which Locksmith ranks a lock level needs, and whether this player has it (else the message why not). */
	bool CanPick(int32 Level, FString& OutWhyNot) const;
	FFormKey OpenedBox;
	/** The open container is a settlement's workbench (its Transfer): Store All Junk is offered. */
	bool bOpenedWorkbench = false;
	FFormKey OpenedBoxBase;
	FVector OpenedBoxAt = FVector::ZeroVector;
	bool bOpenedRemote = false;
	int32 OpenedId = 0;
	int64 SentContainerRevision = -1;
	bool IsContainerOpen() const { return OpenedId != 0; }
	void CloseOpenedContainer(const TCHAR* Why);
	/** Forgets what's open (a placed container's lid shuts if nobody else has it open). */
	void ReleaseOpened();
	void SendContainer();
	bool CanSearch(const class ACECharacter& Container, bool bLiving = false) const;
	bool bOpenedLiving = false;
	/** Pickpocketing the opened one (CETheft.cpp): each take or plant a roll; worn things aren't listed. */
	bool bOpenedPickpocket = false;
	int32 PickpocketChance(const FFormKey& Item, int32 Count) const;
	/** The roll for moving Count of Item; caught: the menu shuts, a crime against them. */
	bool RollPickpocket(const FFormKey& Item, int32 Count, bool bTake);
public:
	/** Server: activated while sneaking: pickpocket Target (false: not someone who can be). */
	bool StartPickpocket(class ACECharacter* Target);
private:
	/** Whether a body's outfit pieces (worn, not carried) are listed to take, and which they are. */
	bool ShowsOutfitOf(const class ACECharacter& Body) const;
	TArray<FFormKey> OutfitPiecesOf(const class ACECharacter& Body) const;
	bool InSearchRange() const;
	TArray<FCEInventoryItem> OpenedItems() const;
	int64 OpenedRevision() const;
	/** Moves up to Count of Item out of (bTake) or into the open container; how many moved. */
	int32 MoveOpened(const FFormKey& Item, int32 Count, bool bTake);
	FFormKey OpenedReference() const;
	void TickContainer();
	void TickNetTest();
	void FinishNetTest(const TCHAR* Which, bool bPass, const FString& Detail);

	TUniquePtr<CESim::FSimClient> SimClient;
	TUniquePtr<class FCELoadingScreen> LoadingScreen;
	TUniquePtr<class FCEFrontEnd> FrontEnd;
	TUniquePtr<class FCEHud> Hud;
	TUniquePtr<class FCECustomMenus> CustomMenus;
	TUniquePtr<class FCEWorkshopMode> Workshop;
	int32 PendingDialogue = -1;
	FCEJournal Journal;
	/** After New (or joining a game): open character creation once the area has loaded and the body is built. */
	bool bCharGenWhenReady = false;
	double CharGenRequested = 0.0;
	TSharedPtr<class IInputProcessor> MenuKey;
	/** Keys InputKey has had (presskey sees whether the viewport sent its key on). */
	int32 KeysHeard = 0;
	/** Opens the console from the key left of 1 on any keyboard layout (see CEPlayerController.cpp). */
	TSharedPtr<class IInputProcessor> ConsoleKey;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	CESim::FFrameAssembler Assembler;

	// Scripted network test (-CENetTest=...), see Scripts/NetTest.ps1
	FString NetTest;
	int32 NetTestStep = 0;
	double NetTestStart = 0;
	bool bNetTestDenied = false;
	bool bNetTestSawGlide = false;
	/** client_sync: the host's ragdoll seen followed here (its root where the knock began, the largest gap seen). */
	bool bNetTestRagdollFollowed = false;
	/** client_sync: the host, knocked down before this player joined, found lying down. */
	bool bNetTestSawHostDown = false;
	bool bNetTestPlacedLogged = false;
	bool bNetTestPhysicsLogged = false;
	bool bNetTestRolloverSeen = false;
	/** Sync test: Cannibal's Eat offered on a dead NPC (taken then), then no longer once eaten. */
	bool bNetTestPerkSeen = false, bNetTestPerkGone = false;
	double NetTestPerkTakenAt = 0.0;
	double NetTestPhysicsDrift = -1.0;
	TOptional<FVector> NetTestRagdollFrom;
	float NetTestRagdollGap = 0.f;
	/** client_roam: where this player first stood; since when standing far from there, at what height. */
	TOptional<FVector> NetTestRoamFrom;
	double NetTestRoamSince = 0;
	int32 NetTestRoamStep = 0;
	double NetTestRoamZ = 0;
	int64 NetTestDeniedCurrent = 0;
	TArray<FCEMapPin> MapPins;

	// Bartering: the server's side of a trade...
	void SendBarter();
	FFormKey BarterVendor, BarterFaction, BarterChest;
	int32 BarterSession = 0;
	/** A plugin's deal this trade runs under (FCEBarterDeal), if any. */
	TSharedPtr<struct FCEBarterDeal> BarterDealInUse;
	// ... and the client's: the menu, what's offered each way.
	void RefreshSleepWaitClock();
	void TickRest();
	void StopRest(bool bInterrupted);
	bool bRestSleeping = false;
	int32 RestHoursLeft = 0, RestHoursDone = 0;
	FTimerHandle RestTimer;
	/** The open sleep/wait menu's clock, kept current (as the game sends it while the menu is up). */
	FTimerHandle SleepWaitClockTimer;
	// Workbenches: the server's side...
	void SendModBench();
	int32 ModBenchSession = 0;
	FFormKey ModBenchReference, ModBenchWorkbench;
	FVector ModBenchWhere = FVector::ZeroVector;
	uint8 ModBenchType = 0;
	FFormKey ModBenchBase;
	/** Paid from the bench's settlement workbench first, then what Me carries (junk broken down as needed). */
	bool PayBenchComponents(class ACECharacter& Me, const TArray<TPair<FFormKey, int32>>& Components);
	void SendCraftBench();
	// ... and the client's: the menu, and where it is in it.
	void OpenModMenu();
	void RefreshModMenu();
	void ModMenuSelectItem(int32 Index);
	void ModMenuFillMods(int32 SlotIndex);
	void ModMenuFillRequirements();
	bool ModMenuCanBuild() const;
	void ModMenuBuild();
	void ModMenuEnsureSelection();
	void CloseModMenu(bool bTellServer);
	int32 ShownModBench = 0;
	uint8 ShownModBenchType = 0;
	TMap<FFormKey, int32> ModBenchStock;
	/** The open bench stands in a settlement: Store All Junk is offered. */
	bool bModBenchCanStoreJunk = false;
	TMap<FFormKey, FString> ModBenchLocked;
	TArray<FFormKey> ModMenuItems;
	int32 ModMenuItem = INDEX_NONE, ModMenuSlot = INDEX_NONE, ModMenuMod = INDEX_NONE;
	double ModMenuInventoryMode = 0.0;
	TArray<FFormKey> ModMenuSlotPoints;
	TArray<FFormKey> ModMenuOptions;
	// A crafting bench's menu (the same ExamineMenu, in its cooking mode): its recipes by category.
	bool IsCraftMenu() const;
	/** The workbench's item in 3D before the camera (CEItemPreview.cpp): local, rebuilt as the item or mod looked at changes. */
	void TickItemPreview(float DeltaSeconds);
	void ClearItemPreview();
	TWeakObjectPtr<AActor> ItemPreview;
	FFormKey PreviewItem;
	TArray<FFormKey> PreviewMods;
	float PreviewYaw = 0.f, PreviewZoom = 1.f, PreviewScale = 1.f;
	void RefreshCraftMenu(bool bOpening);
	void CraftMenuFillRecipes(int32 CategoryIndex);
	void CraftMenuFillRequirements();
	bool CraftMenuCanBuild() const;
	void CraftMenuBuild();
	TMap<FFormKey, FString> CraftRecipes;
	TArray<FFormKey> CraftCategories;
	FTimerHandle CraftListWatch;
	void OpenBarterMenu();
	void RefreshBarterMenu();
	void BarterTransfer(int32 Index, int32 Count, bool bFromVendor);
	void BarterAccept();
	void BarterReset();
	void CloseBarterMenu(bool bTellServer);
	int32 BarterDelta() const;
	int32 BarterPrice(const FFormKey& Item, bool bBuying) const;
	int32 ShownBarterSession = 0;
	FString BarterVendorName;
	TArray<FCEBarterItem> BarterStock;
	TMap<FFormKey, int32> BarterSellPrices;
	int32 BarterVendorCaps = 0;
	TMap<FFormKey, int32> BarterBuying, BarterSelling;
	TArray<FFormKey> BarterPlayerRows, BarterVendorRows;
};
