// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CELeveling.h"
#include "GameFramework/GameModeBase.h"
#include "CESim/Protocol.h"
#include "CESim/SimServer.h"
#include "CEData/RenderRecords.h"
#include "CEPlacedActors.h"
#include "CESaveGame.h"
#include "CEGameMode.generated.h"

class ACEPlayerController;
class ACECellActor;

/**
 * Exists only on the server (the host's process). Owns the authoritative
 * FSimServer and connects it to player controllers.
 *
 * Start a listen server with "<map>?listen"; without ?listen the same code
 * runs as single player with networking closed.
 */
UCLASS()
class COMMONWEALTHENGINE_API ACEGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	/** The loaded cell (server). */
	ACECellActor* GetCellActor() const { return CellActor; }

	ACEGameMode();
	virtual ~ACEGameMode() override;

	virtual void InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage) override;
	virtual void StartPlay() override;
	virtual void Logout(AController* Exiting) override;
	/** A joining player catches up on the journal. */
	virtual void PostLogin(APlayerController* NewPlayer) override;
	virtual void PreLogin(const FString& Options, const FString& Address, const FUniqueNetIdRepl& UniqueId, FString& ErrorMessage) override;
	/** Someone joining a game under way appears beside a player already in it (not at the map's origin, which can be
	 *  under the floor or inside a quest's trigger). */
	virtual APawn* SpawnDefaultPawnFor_Implementation(AController* NewPlayer, AActor* StartSpot) override;
	virtual void Tick(float DeltaSeconds) override;

	/** Server: opens or closes a door or lid in the loaded cell, for everyone. */
	bool SetDoorOpen(const FFormKey& Door, bool bOpen);

	/** Server: activate along a player's view (E). Load doors move everyone to the destination cell. */
	void Activate(APlayerController* Who, const FVector& Start, const FVector& Direction);

	/** A player answered a script's message box (ACEPlayerController::ServerMessageBoxChosen). */
	void MessageBoxChosen(int32 Id, int32 Button);
	/** Terminals (CETerminalServer.cpp): a player starts using one; asks for a page or picks a line (ItemId < 0: just the page). */
	void OpenTerminal(class ACEPlayerController* PC, const FFormKey& Reference, const FFormKey& Terminal);
	void TerminalRequest(class ACEPlayerController* PC, const FFormKey& Reference, const FFormKey& Root, const FFormKey& Terminal, int32 ItemId);
	bool BuildTerminalPage(const FFormKey& Reference, const FFormKey& Root, const FFormKey& Terminal, struct FCETerminalPage& Out);

	/** Called by ACEPlayerController::ServerReceiveFrame. */
	void ReceiveFrame(ACEPlayerController* From, const TArray<uint8>& Frame);

	CESim::FSimServer* GetSimServer() const { return Server.Get(); }

	/** The main menu's New: loads the start cell (with the loading screen up) and places the players there. */
	void NewGame(const FString& CellName);
	/** A new game from the prologue ([CommonwealthEngine.WorldStart] PrologueQuest / PrologueStart). False if none is set up. */
	bool NewGameFromPrologue();
	/** Loads the place a reference is in (outside: the worldspace around it) and puts the players on it, facing its way. */
	bool StartAtReference(const FFormKey& Reference, FString& OutError, TFunction<void()> OnArrived = nullptr);
	/** While the prologue plays, it's single player: nobody else joins until it ends. */
	bool IsProloguePlaying() const;

	/**
	 * Saved games (CEGameModeSave.cpp). Saves the game as it is now (the host's: everyone's characters by name); a
	 * message for the player. Refused while loading or travelling.
	 */
	FString SaveGame(const FString& Slot, bool bAutosave = false);
	/** Loads a save: a fresh world (players who are connected come along), the scripts and places as they were. */
	FString LoadGame(const FString& Slot);
	/** The name a player goes by (what they joined with); the host's own name for the local player. */
	FString PlayerNameOf(const APlayerController* Controller) const;
	/** The next free numbered slot ("Save 0007"). */
	static FString NextSaveSlot();

	/** The game's `coc <cell>`: everyone to an interior cell (editor ID or Plugin.esm:ID). Returns what happened. */
	FString CenterOnCell(const FString& CellName);
	/** The game's `cow <worldspace> <x> <y>`: everyone outside, on the ground in the middle of grid square (X, Y). */
	FString CenterOnWorld(const FString& WorldName, int32 X, int32 Y);

private:
	/** Server: characters for the loaded cells' placed actors (spawned as cells load, removed as they unload). */
	void TickActors();
	TMap<FFormKey, TWeakObjectPtr<class ACECharacter>> PlacedCharacters;
	/** Where each of them last stood outside (TickActors). */
	TMap<FFormKey, CEPlacedActors::FStanding> PlacedStandings;
	/** The players' companions, to undo what following did to their placements once they're dismissed. */
	TMap<FFormKey, CEPlacedActors::FFollowing> Following;
	/** Living, with no character, keeping a place that isn't theirs for good: let go of only for the limit, or as a save
	 *  had them. Until the ground there is gone and not coming (CEPlacedActors::KeepsWaiting). */
	TSet<FFormKey> Waiting;
	/** Dismissed companions who haven't gone yet. */
	TMap<FFormKey, CEPlacedActors::FReturning> Returning;
	/** Where the characters of actors scripts made are (they have no home cell to say). */
	TMap<FFormKey, CEPlacedActors::FMadeHere> MadeHere;
	/** Placed actors scripts have put somewhere (refreshed as their number changes, and now and then). */
	TArray<FFormKey> MovedActors;
	int32 MovedCount = -1;
	double NextMovedLook = 0.0;
	/** Follows who joins and leaves the players' side. */
	void TickFollowing();
	/** The loaded cell or the exterior square's cell at an Unreal position (null: none). */
	FFormKey CellUnder(const FVector& At) const;
	/** The cell a character stands in, though everyone may have left there this frame. */
	FFormKey CellStoodIn(const FFormKey& Reference, const class ACECharacter& Body) const;
	/** Has the place it stands in gone (CEPlacedActors::IsStranded)? */
	bool IsStranded(const FFormKey& Reference, const class ACECharacter& Body, const TSet<FFormKey>& LoadedCells) const;
	/** Notes a character's place as where it is now. */
	void PlaceHere(const FFormKey& Reference, const class ACECharacter& Body);

	/** Server: every character in this world by its placed reference (GetActorReference; players and other
	 *  characters without one under the null key), so scripts' lookups cost one map lookup instead of a walk over all
	 *  characters. Filled as characters spawn and InitAsNpc sets their reference; emptied as they end play. Weak:
	 *  destroyed ones count as missing. */
	TMap<FFormKey, TArray<TWeakObjectPtr<class ACECharacter>, TInlineAllocator<1>>> CharactersByReference;
	FDelegateHandle CharacterSpawnedHandle;
	void IndexCharacter(class ACECharacter& Character);
	void HandleActorSpawned(AActor* Actor);
	UFUNCTION()
	void HandleIndexedCharacterEndPlay(AActor* Actor, EEndPlayReason::Type Reason);
public:
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	/** Server: the character whose placed reference this is (what scripts' Find matched by walking every character:
	 *  GetActorReference() == Reference), or null. Not for PlayerRef / player references: those go by controller. */
	class ACECharacter* FindCharacterByReference(const FFormKey& Reference) const;
	/** Server: a character's placed reference was set or changed (InitAsNpc); OldReference: what it was before. */
	void ReindexCharacter(class ACECharacter& Character, const FFormKey& OldReference);
public:
	/** Before an NPC is built (InitAsNpc): its levels from where it stands (FCELeveling). */
	void LevelNpc(class ACECharacter& Character, const FFormKey& Base, const FFormKey& Reference, const FFormKey& Cell);
	FCELeveling& GetLeveling() { return Leveling; }
	/** References of the reinforcements still about (CEReinforcements.cpp), for saves. */
	const TArray<FFormKey>& GetReinforcements() const { return Reinforcements; }
	void SetReinforcements(const TArray<FFormKey>& List) { Reinforcements = List; }
private:
	/** Server: squads fighting two or more players send for more of their own (from behind them, out of sight); those
	 *  leave again once no player is near. */
	void TickReinforcements();
	TArray<FFormKey> Reinforcements;
	TMap<FFormKey, TWeakObjectPtr<class ACECharacter>> ReinforcementTargets;
	TSet<TWeakObjectPtr<class ACECharacter>> Reinforced;
	double NextReinforceCheck = 0.0;
	FCELeveling Leveling;
	/** Where built actors (turrets) were last placed (see TickActors): moved since, their characters follow. */
	TMap<FFormKey, FPlacement> BuiltActorPlacements;
	double NextActorSync = 0.0;
	uint32 GetOrCreateConnection(ACEPlayerController* Controller);
	ACEPlayerController* FindController(uint32 Connection) const;
	void TickNetTest();
	void LoadStartCell(const FString& CellName);
	/** Replaces the loaded cell (null CellActor on failure). */
	bool SwitchToCell(const FFormKey& Cell, FString& OutError);
	/** Replaces the loaded cell with a worldspace's exterior around Center (Unreal space). */
	bool SwitchToExterior(const FFormKey& World, const FVector& Center, FString& OutError, bool bBlocking = true);
	/** The first surface straight below a point (or the point itself if there's none). */
	FVector GroundBelow(const FVector& Location) const;
	/** Load door travel: XTEL's destination door's cell, arriving at Arrival. Who went through (null: everyone goes;
	 *  in multiplayer a player's own door takes only them). */
	bool TravelThroughDoor(const FFormKey& DestinationDoor, const FPlacement& Arrival, FString& OutError, const FFormKey& InCell = FFormKey(), APlayerController* Who = nullptr);
	/** Teleports every player (or Only that one): feet at Floor (or eyes at Floor when bEyes), facing Rotation. */
	void PlacePlayers(const FVector& Location, const FRotator& Rotation, bool bEyes, bool bFree, APlayerController* Only = nullptr);

public:
	/**
	 * Separate areas (CEGameModeAreas.cpp; SPEC "Separate areas"). The host's own place is CellActor / Exterior, in
	 * slot HostSlot; places only friends are in are OtherAreas, each in its own slot (CEWorld::AreaOrigin), unseen
	 * here but simulated. A player's area is the slot their body is in.
	 */
	struct FHostArea
	{
		FFormKey Place; // the interior cell, or the worldspace
		bool bExterior = false;
		int32 Slot = 0;
		TWeakObjectPtr<ACECellActor> Cell;
		TWeakObjectPtr<class ACEExteriorActor> Exterior;
	};
private:
	TArray<FHostArea> OtherAreas;
	int32 HostSlot = 0;
	/** While the host goes somewhere on their own (their load door in multiplayer): friends keep the place it leaves. */
	bool bHostOnlyTravel = false;
	/** Before the host's place is replaced (SwitchToCell / SwitchToExterior): keeps or drops the old one; true if the
	 *  new place is one already held for friends (now the host's). */
	bool ReplaceHostArea(const FFormKey& Place);
	int32 FreeAreaSlot() const;
	bool AnyPlayerInSlot(int32 Slot, const APlayerController* Except = nullptr) const;
	FFormKey HostPlace() const;
	/** A friend goes through a load door (or is sent to a cell's entry) on their own: their place is loaded (or
	 *  joined) in its own slot and only they move. */
	bool TravelFriend(APlayerController* Who, const FFormKey& DestinationDoor, const FPlacement& Arrival, FString& OutError, const FFormKey& InCell = FFormKey(), bool bAtEntry = false);
	/** Friends arriving outside: held (no gravity) until the ground round them is in. */
	struct FFriendArrival { TWeakObjectPtr<APlayerController> Who; FVector Location; FRotator Facing; bool bFree = false; double Start = 0; };
	TArray<FFriendArrival> FriendArrivals;
	/** What each remote player was last told to load (ACEPlayerController::ClientEnterArea). */
	TMap<TWeakObjectPtr<APlayerController>, FString> SentAreas;
	/** Every frame: arrivals, empty places unloaded, friends told their area, only the host's place seen here. */
	void TickAreas();
	/** The player controller a script's player reference is (null: none, or the host's when not a player). */
	APlayerController* ControllerOfScriptPlayer(const FFormKey& Player) const;
public:
	/** `cocfriend <cell>` (tests, host console): sends the first friend alone to an interior's entry. */
	FString SendFriendToCell(const FString& CellName);
	/** `cochost <cell>` (tests): the host goes alone to an interior's entry, as through their own load door. */
	FString SendHostToCell(const FString& CellName);
	FString NetTestOutsideCell() const;
	const TArray<FHostArea>& GetOtherAreas() const { return OtherAreas; }
	int32 GetHostSlot() const { return HostSlot; }
private:
	void TickScreenshot();
	/** -CERun="5:coc Vault111Cryo|12:obj gc|14:cow Commonwealth -20 21": console commands at set times (seconds), for tests. */
	void TickScript();
	/** Map markers near players found, in sight shown (CEMapMarkers.cpp). */
	void TickMapMarkers();
	double NextMarkerCheck = 0.0;
	/** Startup and door travel wait a frame or two so the loading screen is drawn before the (blocking) load. */
	void TickPendingLoads();
	FString PendingStartCell;
	/** ?CELoad=<slot>: the save to load once the game data is in (instead of a start cell). */
	FString PendingLoadSlot;
	/** A loaded save: its characters wait for their bodies (players by name, NPCs as they spawn). */
	void BeginLoadedGame(const FString& Slot);
	void TickLoadedPlayers();
	TMap<FString, FCESavedCharacter> LoadedPlayers;
	FString LoadedHostName;
	/** Through a load door: an autosave once everyone has arrived (ce.Save.Autosave). */
	bool bAutosavePending = false;
	/**
	 * Placed NPCs not spawned now but met before: from a loaded save, or remembered as their cells unloaded (what
	 * they carry, whether dead). Saves write these with the spawned ones.
	 */
	TMap<FFormKey, FCESavedCharacter> RememberedNpcs;
	TSet<TWeakObjectPtr<APlayerController>> RestoredPlayers;
	double LoadedAt = 0.0;
	/** Started at the main menu: no cell yet, so the players float (nothing to stand on) until New loads one. */
	bool bFrontEnd = false;
	/** Outside, the start waits for the area round StartCenter to stream in before placing the players. */
	TOptional<FVector> StartCenter;
	bool bPendingPrologue = false;
	void FinishStartCell();
	/** A load door into an exterior: the players are held (no gravity) at the arrival until the area is in. */
	struct FPendingArrival { FVector Location; FRotator Facing; bool bFree = false; FString Name; double Start = 0; TFunction<void()> OnArrived; TWeakObjectPtr<APlayerController> Only; };
	TOptional<FPendingArrival> PendingArrival;
	/** Scripts' open message boxes: id -> what to do with the button chosen. */
	TMap<int32, TFunction<void(int32)>> MessageBoxes;
	int32 NextMessageBoxId = 1;
	struct FPendingTravel { FFormKey Door; FPlacement Arrival; int32 Frames = 0; FFormKey Cell; TWeakObjectPtr<APlayerController> Who; };
	/** Friends' own load doors, taken next frame (TickAreas). */
	TArray<FPendingTravel> FriendTravels;
	TOptional<FPendingTravel> PendingTravel;
	/** What waits for the player to arrive (a script sat them in furniture where they're going). */
	TArray<TFunction<void()>> AfterTravel;
	TArray<TPair<double, FString>> Script;
	bool bScriptParsed = false;

	TUniquePtr<CESim::FSimServer> Server;
	TMap<TWeakObjectPtr<ACEPlayerController>, uint32> Connections;
	TMap<uint32, CESim::FFrameAssembler> Assemblers;
	uint32 NextConnection = 1;

	/** Kicks wait briefly so the Reject message is delivered first. */
	TArray<TPair<TWeakObjectPtr<ACEPlayerController>, double>> PendingKicks;
	int32 NumKicked = 0;

	FString NetTest;
	double NetTestStart = 0;
	bool bNetTestSawRemoteJoin = false;
	double NetTestDoorTime = 0;
	double NetTestKnockAt = 0.0;
	FFormKey NetTestAnimated, NetTestLoose;
	/** server_build: the settlement, the recipe, and what was built where (Unreal). */
	FFormKey NetTestBench, NetTestBuilt;
	bool NetTestKnockPending = false;
	/** server_sync: a static with a model swap, the swap, a shader, and the reference scripts placed of it. */
	FFormKey NetTestSwapped, NetTestSwap, NetTestShader, NetTestPlaced;
	/** server_sync: the friend's combat race before and after SetRace. */
	FFormKey NetTestHumanRace, NetTestGhoulRace;
	bool bNetTestCombatRace = false;
	FFormKey NetTestPhysics;
	FFormKey NetTestPhysicsControl;
	int32 NetTestPerkProbes = 0;
	double NetTestPerkProbeAt = 0.0;
	FFormKey NetTestPerkCorpse;
	FFormKey NetTestPerkNpc;
	bool bNetTestPerkNpcKilled = false;
	bool bNetTestPerkNpcTried = false;
	int32 NetTestPhysicsSamples = 0;
	double NetTestPhysicsAt = 0.0;
	FVector NetTestBuildAt = FVector::ZeroVector;
	/** Scenario sneak: when the host's next step is due, and which. */
	double NetTestSneakAt = 0;
	int32 NetTestSneakStep = 0;
	/** server_door: a reference disabled and an object animated before anyone joins (what a late joiner must see). */
	bool bNetTestWorldSet = false;
	FFormKey NetTestClutter, NetTestImad;
	/** server_roam: the friend moved away outdoors (step), where to, when. */
	int32 NetTestRoamStep = 0;
	FVector NetTestRoamTarget = FVector::ZeroVector;
	double NetTestRoamAt = 0;
	bool bNetTestRoamOk = false;

	UPROPERTY(Transient)
	TObjectPtr<ACECellActor> CellActor;

	UPROPERTY(Transient)
	TObjectPtr<class ACEExteriorActor> Exterior;

	/** -CEShot=<file>: screenshot after the cell settles, then quit. */
	FString ShotPath;
	/** -CERun and -CEQuitAfter's clock: game time, going on (in real time) while the game is paused (Photo Mode). */
	double ScriptClock = 0, PausedSeconds = 0;
	double ShotTime = 0;
	int32 ShotIndex = 0;
	bool bShotPending = false;
	FRotator ShotBaseRotation = FRotator::ZeroRotator;
	/** Reads the settled eye-adaptation exposure for the screenshot log. */
	TSharedPtr<class FCEExposureProbe, ESPMode::ThreadSafe> ExposureProbe;
	/** Frame timing over the settle period before each screenshot. */
	double ShotFrameSeconds = 0;
	double ShotGpuMs = 0;
	int32 ShotFrames = 0;
};
