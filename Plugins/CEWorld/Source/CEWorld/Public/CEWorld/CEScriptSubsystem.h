// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CECoordinates.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEData/McmConfig.h"
#include "CEData/QuestRecords.h"
#include "CEData/RenderRecords.h"
#include "CEData/TerminalRecords.h"
#include "CEScript/ScriptVM.h" // TUniquePtr<FScriptVM> needs the full type where UHT generates code
#include "CEWorld/CEItemEdit.h"
#include "CEWorld/CEScriptPlacements.h"
#include "CEWorld/CENafScenes.h"
#include "CEScriptSubsystem.generated.h"

struct FScriptPropertyValue;
struct FRecordData;
struct FPlacement;
class ACECellActor;
class FCEGameData;
class FCEQuests;
struct FCEScriptState;

/** What scripts did to an actor's high heels (HHS.psc): a height of their own, or the height stopped. */
struct FCEHeelOverride
{
	/** Game units; negative: none (the worn shoes' own). */
	float Height = -1.f;
	bool bStopped = false;
};

/**
 * Runs the game's Papyrus scripts in the world (server side): attaches the scripts placed references and their base
 * objects carry (VMAD) as their cells load, with the property values set in the plugins, and sends them the game's
 * events (OnInit, OnLoad, OnUnload, OnActivate). Script objects outlive their cells, as in the game: a reference keeps
 * its scripts' variables and state when its cell unloads and loads again.
 */
/** A quest event the player is told about: the HUD shows it, the Pip-Boy's journal lists the quest. */
/** A message box a script shows (Message.Show): its text and buttons, in order (the script gets the index chosen). */
struct FCEMessageBox
{
	FString Title;
	FString Text;
	TArray<FString> Buttons;
};

/**
 * What the players can't do while scripts' input enable layers say so (InputEnableLayer.DisablePlayerControls...):
 * a control is off while any live layer turns it off.
 */
/**
 * A trade a mod's own plugin arranges (Commonwealth Home Shopping's shop terminal): the next barter with a SellerBase
 * character trades as Faction's vendor (its chest, what it buys), prices times BuyMult / SellMult, and what the player
 * buys goes to DeliverTo instead of their pockets when that's set.
 */
struct FCEBarterDeal
{
	FFormKey SellerBase;
	FFormKey Faction;
	/** The name the barter menu shows (the vendor stood in for), else the seller's. */
	FString Name;
	float BuyMult = 1.f, SellMult = 1.f;
	/** The vendor buys nothing (custom orders). */
	bool bNoSelling = false;
	FFormKey DeliverTo;
	/** After each trade: caps the player paid for what they bought and got for what they sold. */
	TFunction<void(int64 Paid, int64 Earned)> OnTrade;
	TFunction<void()> OnClose;
};

struct FCEInputDisabled
{
	enum : uint32
	{
		Movement = 1 << 0, Fighting = 1 << 1, CamSwitch = 1 << 2, Looking = 1 << 3, Sneaking = 1 << 4, Menu = 1 << 5,
		Activate = 1 << 6, Journal = 1 << 7, VATS = 1 << 8, Favorites = 1 << 9, Running = 1 << 10, Sprinting = 1 << 11,
		Jumping = 1 << 12, FastTravel = 1 << 13, ZKey = 1 << 14
	};
	uint32 Flags = 0;
	bool Has(uint32 Control) const { return (Flags & Control) != 0; }
	bool operator==(const FCEInputDisabled& Other) const { return Flags == Other.Flags; }
};

struct FCEQuestUpdate
{
	/** Description: the quest's journal text changed (not shown on the HUD). */
	enum class EKind : uint8 { Added, Completed, Failed, Objective, ObjectiveCompleted, ObjectiveFailed, Description };
	EKind Kind = EKind::Objective;
	FFormKey Quest;
	FString QuestName;
	/** The quest's type (QUST DNAM): 1 main, 6 miscellaneous, 7 side, ... */
	uint8 QuestType = 0;
	/** The objective (objective kinds, and Added when an objective started the quest), else INDEX_NONE. */
	int32 ObjectiveIndex = INDEX_NONE;
	FString Objective;
	/** The quest's journal text: its latest stage's log entry. */
	FString Description;
};

/** A quest in the player's journal (the Pip-Boy's DATA > QUESTS). */
struct FCEJournalQuest
{
	struct FObjective
	{
		int32 Index = 0;
		FString Text;
		bool bCompleted = false;
		bool bFailed = false;
	};
	FFormKey Quest;
	FString Name;
	FString Description;
	/** The quest's type (QUST DNAM): 1 main, 6 miscellaneous, 7 side, ... */
	uint8 Type = 0;
	bool bCompleted = false;
	bool bFailed = false;
	/** Shown objectives, in index order. */
	TArray<FObjective> Objectives;
};

/** A line said aloud: who, the voice file (data path; empty if none), the subtitle, and how long it lasts. */
struct FCESpokenLine
{
	FFormKey Speaker;
	FString VoicePath;
	FString Subtitle;
	float Seconds = 0.f;
	/** The line's audio output override (INFO ONAM, a SOPM), if any. */
	FFormKey OutputModel;
	/** Said in the player's conversation (a greeting, a dialogue scene with their choices), not overheard. */
	bool bToPlayer = false;
};

/** A face's expression: per Mfg id (CEWorld::MfgMorphName) an intensity 0-100 (fewer entries: the rest 0). */
struct FCEFaceExpression
{
	TArray<uint8> Values;
	int32 Revision = 0;
};

/** Papyrus Common Library events (CEPclEvents.cpp): what the engine tells it, and one field an event is filtered by. */
enum class EPclEvent : uint8
{
	Activate, OpenClose, Death, LifeState, Combat, Hit, Furniture, Equip, ContainerChange, Destruction, LoadUnload, Trigger,
	CellAttach, CellEnterExit, Location, MagicEffect, Menu, Animation, Button, Crosshair, PerkPoints, PipBoyLight, PreSave,
	PostSave, PostLoad,
};
struct FPclEventField
{
	/** 'o' a form (a reference and its base), 'i' a number, 's' a text. */
	TCHAR Kind = 'o';
	FFormKey Form, Base;
	int32 Int = 0;
	FString Text;
};
struct FPclRegistration;
struct FPclEventTable;

UCLASS()
class CEWORLD_API UCEScriptSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	UCEScriptSubsystem();
	virtual ~UCEScriptSubsystem() override;

	virtual void Tick(float DeltaTime) override;
	/** Reports a profile window still open (ce.Scripts.Profile): the world closing (a save loading, travel) ends it. */
	virtual void Deinitialize() override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UCEScriptSubsystem, STATGROUP_Tickables); }
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }

	/** A cell finished loading / is unloading: binds its references' scripts and sends OnLoad / OnUnload. */
	void OnCellLoaded(ACECellActor* Cell);
	void OnCellUnloaded(ACECellActor* Cell);

	/** Whether a reference has scripts attached (so activating it means something even without moving parts). */
	bool HasScripts(const FFormKey& Reference) const;
	/** BlockActivation: the reference's default activation (doors opening, travel) is skipped; OnActivate still runs. */
	bool IsActivationBlocked(const FFormKey& Reference) const { return Blocked.Contains(Reference); }
	/** BlockActivation(true, abHideActivateText = true): no prompt, and the player can't activate it at all (MQ101's
	 *  front door until the doorbell). */
	bool IsActivationHidden(const FFormKey& Reference) const { return BlockedHidden.Contains(Reference); }
	/**
	 * Whether a reference is disabled now: by a script, else as its record (or the world start) has it, and through
	 * its enable parent chain (XESP; an "opposite" child is enabled while its parent is disabled).
	 */
	bool IsDisabled(const FFormKey& Reference) const;
	/** Enables or disables a reference (and its enable children), as the script natives do; picked-up items too. */
	void SetEnabled(const FFormKey& Reference, bool bEnabled);

	/**
	 * Settlements (UCEWorkshopSubsystem drives these on the host). Something built: a new reference of Base, placed,
	 * linked to its workbench (WorkshopItemKeyword) and announced to both (OnWorkshopObjectPlaced). Kept in the save.
	 */
	FFormKey WorkshopPlace(const FFormKey& Base, const FPlacement& Placement, const FFormKey& Workbench);
	/** Something dropped (Count of the item Base) lying at Placement: a new reference, kept like built things (no
	 *  workbench) until it's picked up. */
	FFormKey PlaceDroppedItem(const FFormKey& Base, int32 Count, const FPlacement& Placement);
	/** How many a dropped reference is (0 if it isn't one). */
	int32 GetDroppedCount(const FFormKey& Reference) const;
	/**
	 * How many a player activating this reference picks up: a dropped item's count, a script-placed item's stack (a
	 * machine's ten rounds of ammo); 0 for anything that isn't an item lying loose.
	 */
	int32 GetPickupCount(const FFormKey& Reference) const;
	/** A script-placed item picked up: out of the world for good (its count went into the taker's inventory). */
	void TakeItemReference(const FFormKey& Reference);
	/** Whether a base is a thing carried in inventories (ammo, misc items, weapons, armour, aid, books, keys, notes). */
	bool IsInventoryItemBase(const FFormKey& Base) const;
	/** Whether a reference (or its base, its race, what it wears) has a keyword, as HasKeyword asks. */
	bool HasKeyword(const FFormKey& Reference, const FFormKey& Keyword) const { return ReferenceHasKeyword(Reference, Keyword); }
	/** Moved (OnWorkshopObjectMoved). */
	void WorkshopMove(const FFormKey& Reference, const FPlacement& Placement);
	/** Stored or scrapped: something built is gone; a reference of the world's is scrapped for good (disabled, and
	 *  listed so every player hides it). OnWorkshopObjectDestroyed. */
	void WorkshopRemove(const FFormKey& Reference);
	/** Things destroyed (SetDestroyed, broken) that are this workbench's (linked to it by WorkshopItemKeyword): what can be repaired. */
	TArray<FFormKey> GetWorkshopDestroyed(const FFormKey& Workbench) const;
	/** One of them put back: not destroyed any more, and OnWorkshopObjectRepaired on the workbench and on it. */
	void WorkshopRepair(const FFormKey& Reference, const FFormKey& Workbench);
	/** A wire joining two things built (a reference of Base, placed at its middle). */
	FFormKey WorkshopPlaceWire(const FFormKey& Base, const FPlacement& Placement, const FFormKey& Workbench, const FFormKey& From, const FFormKey& To);
	/** Wires: the two ends (empty for anything else). */
	struct FWorkshopPlaced { FFormKey Reference; FFormKey Base; FFormKey Workbench; FPlacement Placement; FFormKey WireFrom, WireTo; };
	TArray<FWorkshopPlaced> GetWorkshopPlaced() const;
	/** References of the world scrapped in settlements. */
	TArray<FFormKey> GetWorkshopRemoved() const;
	bool IsWorkshopPlaced(const FFormKey& Reference) const;
	/** Whether conditions on the player hold (a recipe's perks and quest progress); unknown functions hold. */
	bool PlayerConditionsHold(TConstArrayView<struct FCondition> Conditions);
	/** The item a recipe is judged for (a workbench's: ModdedItemHasKeyword reads its keywords); unset after. */
	void SetConditionItemKeywords(TOptional<TArray<FFormKey>> Keywords) { ConditionItemKeywords = MoveTemp(Keywords); }
	/** A form list's entries as the game has them now (its record's, then scripts' AddForm). */
	TArray<FFormKey> GetListContents(const FFormKey& List) const;
	/** Fires once the workshop state was read from a save (so what's drawn can be rebuilt). */
	TMulticastDelegate<void()> OnWorkshopRestored;
	/** A reference's enabled state changed (directly or through its enable parent); cells loaded show it. */
	TMulticastDelegate<void(const FFormKey& Reference, bool bEnabled)> OnEnableChanged;

	// ---------------------------------------------------------------- what remote players see (the game module replicates it)
	/** Host: a reference enabled or disabled by itself (SetEnabled; its enable children follow on every machine). */
	TMulticastDelegate<void(const FFormKey& Reference, bool bEnabled)> OnEnableOverride;
	/** Host: the enable overrides were replaced wholesale (a save was read). */
	TMulticastDelegate<void()> OnEnableOverridesReset;
	/** Lights shot out (kept in saves; the game module replicates them to remote players). */
	bool IsLightBroken(const FFormKey& Reference) const { return BrokenLights.Contains(Reference); }
	const TSet<FFormKey>& GetBrokenLights() const { return BrokenLights; }
	/** A light shot out: on the host by a shot or blow, on remote players as the host has it. Loaded cells show it
	 *  (OnLightBroken); false if it already was. */
	bool BreakLight(const FFormKey& Reference);
	TMulticastDelegate<void(const FFormKey& Reference)> OnLightBroken;
	/** The broken lights were replaced wholesale (a save was read). */
	TMulticastDelegate<void()> OnBrokenLightsReset;
	const TMap<FFormKey, bool>& GetEnableOverrides() const { return EnableOverrides; }
	/** Remote players: one of the host's enable overrides (these machines run no scripts of their own). */
	void ApplyHostEnable(const FFormKey& Reference, bool bEnabled);
	/** Host: an object played one of its model's sequences (ACECellActor::PlayAnimation). */
	TMulticastDelegate<void(const FFormKey& Reference, const FString& Sequence)> OnObjectAnimation;
	/** Host: a door or lid opened or closed in a loaded cell (by a player, a script or a character). */
	TMulticastDelegate<void(const FFormKey& Reference, bool bOpen)> OnDoorChanged;
	/** How a door (or lid) was left, if anyone has opened or shut it this game (set by the game state; saved with the game):
	 *  cells and settlements show it so as they load. */
	TFunction<TOptional<bool>(const FFormKey& Reference)> SavedDoorState;
	/** The sequence each object last played on the host, and when it started (HostClock's seconds), so a cell loaded
	 *  later (a remote player's, or the host's own again or from a save) shows it as far along as it is. */
	struct FHostAnimation { FString Sequence; double Start = 0.0; };
	TMap<FFormKey, FHostAnimation> HostAnimations;
	TFunction<double()> HostClock;
	/** A loaded cell's objects brought to the host's animations. */
	void ApplyHostAnimations(class ACECellActor& Cell) const;
	/** Remote players: which of a loaded cell's references follow an enable parent (the host learns it running scripts). */
	void NoteEnableChildren(const class ACECellActor& Cell);
	/** Activated by someone (the player's reference): sends OnActivate(akActionRef). */
	void OnActivated(const FFormKey& Reference, const FFormKey& ActivatedBy);
	/**
	 * A door or lid started opening or closing (however: activated, a script's SetOpen, an NPC): OnOpen / OnClose
	 * (akActionRef: who last activated it, if anyone just did), sent on the next tick.
	 */
	void OnOpenChanged(const FFormKey& Reference, bool bOpen);
	/**
	 * The NIF sequence a model's behaviour graph (the NIF's BSBehaviorGraphExtraData) starts in: a TV's IdleA (its
	 * screen off), shown as its cell loads until a script runs the graph. Empty if it starts in none.
	 */
	FString InitialObjectGraphSequence(const FString& BehaviorGraph);
	/** A terminal menu line's or page's conditions, run on the terminal's reference (functions not known here hold). */
	bool TerminalConditionsHold(TConstArrayView<struct FCondition> Conditions, const FFormKey& Reference);
	/** A terminal menu item was picked: its fragment (Fragment_Terminal_NN(akTerminalRef)), then OnMenuItemRun. */
	void OnTerminalItem(const FFormKey& Terminal, int32 ItemId, const FFormKey& Reference);
	/**
	 * What scripts changed on a terminal (Garden of Eden's terminal functions), for the terminal pages: its lines (their
	 * order, types, submenus, ids; lines added or removed), and texts in place of its records' (header WNAM, title NAM0,
	 * body texts by index, a line's text / response / page by its id).
	 */
	struct FTerminalEdits
	{
		TOptional<FString> Header, Title;
		TMap<int32, FString> Bodies;
		struct FText { TOptional<FString> Item, Response, Display; };
		TMap<int32, FText> Lines;
		TOptional<TArray<FTerminalInfo::FItem>> Items;
	};
	TMap<FFormKey, FTerminalEdits> TerminalEdits;
	/** Lays a terminal's edits over its decoded record (lines). */
	void ApplyTerminalEdits(const FFormKey& Terminal, FTerminalInfo& Info) const
	{
		if (const FTerminalEdits* E = TerminalEdits.Find(Terminal); E && E->Items) Info.Items = *E->Items;
	}
	/** A terminal text as scripts left it: Kind 0 header, 1 body (Key its index), 2 line (Key its id), 3 line's page. Raw if unchanged. */
	FString TerminalText(const FFormKey& Terminal, int32 Kind, int32 Key, const FString& Raw) const
	{
		const FTerminalEdits* E = TerminalEdits.Find(Terminal);
		if (!E) return Raw;
		if (Kind == 0) return E->Header ? *E->Header : Raw;
		if (Kind == 1) { const FString* B = E->Bodies.Find(Key); return B ? *B : Raw; }
		const FTerminalEdits::FText* T = E->Lines.Find(Key);
		if (!T) return Raw;
		if (Kind == 2) return T->Item ? *T->Item : Raw;
		return T->Display ? *T->Display : Raw;
	}

	/** A character walked into / out of a trigger volume: sends OnTriggerEnter / OnTriggerLeave(akActionRef). */
	void OnTriggerEnter(const FFormKey& Trigger, const FFormKey& Actor);
	void OnTriggerLeave(const FFormKey& Trigger, const FFormKey& Actor);
	/** Who's inside a trigger (kept for GetTriggerObjectCount, whether its scripts are told yet or not). */
	void NoteTriggerOccupant(const FFormKey& Trigger, const FFormKey& Actor, bool bInside);
	/** A script's SetActivateTextOverride for a reference (the rollover's verb), else empty. */
	FString GetActivateTextOverride(const FFormKey& Reference) const;
	/** Sets it (empty: the reference's own again). */
	void SetActivateTextOverride(const FFormKey& Reference, const FString& Text);

	/** A reference's animation passed a text key / finished a sequence (from the cell's animated objects). */
	void OnAnimationEvent(const FFormKey& Reference, const FString& Event);
	/**
	 * The player's character changed sex (character creation). At the mirror (Game.SetInChargen) the game tells the
	 * scripts (the player's SwitchesToFemale / SwitchesToMale and ChargenSkeletonReset graph events): the prologue
	 * swaps the spouse standing beside the player then. Switching back puts the actors those scripts enabled,
	 * disabled or moved where they were for that sex.
	 */
	void OnPlayerSexChanged(bool bFemale);
	bool IsInCharGen() const { return bInCharGen; }
	/** The mode the last Game.ShowRaceMenu asked for (0: character creation, with the sex switch). */
	int32 GetRaceMenuMode() const { return RaceMenuMode; }
	/**
	 * Placed objects' own behaviour graphs (their model's BSBehaviorGraphExtraData: the cryopod, consoles, the vault
	 * gear door), run for their events: made when first sent an event or listened to. Send: false if the reference
	 * has no graph. What they raise reaches scripts as the object's animation events.
	 */
	bool SendObjectGraphEvent(const FFormKey& Reference, const FString& Event);
	bool HasObjectGraph(const FFormKey& Reference) const;
	/** A script's PlayAnimation on an object with a graph: the event, handled now; true if the graph moved to a sequence. */
	bool PlayOnObjectGraph(const FFormKey& Reference, const FString& Event);
	/** Whether a script waits on or listens for a reference's animation events (cheap; for per-frame callers). */
	bool WantsAnimationEvents(const FFormKey& Reference) const;
	void OnAnimationFinished(const FFormKey& Reference, const FString& Sequence);

	/** Plays a named animation on a reference, wherever its cell is; false if it has no such sequence. */
	bool PlayAnimationOn(const FFormKey& Reference, const FString& Name, bool bLogMissing = true);

	/**
	 * The game's characters, for natives that read or change how an actor looks (LooksMenu's Overlays and BodyGen
	 * scripts); set by the game module, which owns them. Read: false if no character stands for the reference. Base:
	 * the actor's NPC_ (null for players).
	 */
	TFunction<bool(const FFormKey& Reference, struct FCEAppearance& Out)> ReadAppearance;
	TFunction<bool(const FFormKey& Reference, const struct FCEAppearance& Appearance)> WriteAppearance;
	TFunction<FFormKey(const FFormKey& Reference)> ActorBaseOf;
	/** The game module: the height (game units) an actor's worn shoes give it under HHS (0: none), for its natives. */
	TFunction<float(const FFormKey& Reference)> WornHeelHeight;
	/**
	 * NAF scenes (the Native Animation Framework, done by the engine; CENafScenes.h): the game module fills in their
	 * host (who the actors are, showing their parts) and the scripts drive them through NAF's natives.
	 */
	FCENafScenes& GetNafScenes() { return NafScenes; }
	/** Set by the game module: the loaded actors within Radius (game units) of a point (game space). */
	TFunction<TArray<FFormKey>(const FVector3f& Center, float Radius, bool bIncludeDead)> FindActorsNear;
	/** The game module: whether the actor is swimming. */
	TFunction<bool(const FFormKey& Reference)> IsSwimming;
	/** Scripts' high heels changes for an actor (HHS natives), null for none. */
	const FCEHeelOverride* FindHeelOverride(const FFormKey& Reference) const;
	/** SAF's skeletal adjustments on an actor (CESafNatives.cpp), null if none were ever made for it. */
	const struct FCESafActor* FindSafActor(const FFormKey& Reference) const;
	/** SAM natives -> the menu (game module). Command: "toggle", "open", "close", "reregister", "reload",
	 *  "push", "pop", "popto", "notify", "log", "title", "error", "success"; Arg: menu name or text. Also "flycam",
	 *  "pause", "alignment" (SAM.ToggleFlyCam/ToggleGamePause/ToggleAlignment) and "flycamroll" (Arg: degrees). */
	TFunction<void(const FString& Command, const FString& Arg)> SamMenuCommand;
	/** SAM.SetValues/SetItems/SetNames replies -> the menu's pending latent call. Type is the menu's RESULT
	 *  code (5 values, 6 items, 7 names); Names may be empty. Values are the script's values (CEScript::FScriptValue:
	 *  AsString/AsFloat/AsBool, Type says which it is); convert in the menu. */
	TFunction<void(int32 Type, const TArray<FString>& Names, const TArray<CEScript::FScriptValue>& Values)> SamLatentReply;
	/** Calls Script.Function (global, or on Self if Self is set) with Args; Done runs once with the result, or with
	 *  bOk false after TimeoutSeconds. Returns false if the function doesn't exist. Script may be empty when Self is set
	 *  (the first of Self's scripts that has Function). Host only (CESamPosing.cpp). */
	bool CallForMenu(const FString& Script, const FString& Function, FFormKey Self, TArray<CEScript::FScriptValue> Args,
		float TimeoutSeconds, TFunction<void(bool bOk, const CEScript::FScriptValue& Result)> Done);
	/** The Screen Archer Menu's posing (CESamPosing.h) and SAM natives (CESamNatives.cpp) reach the SAF state here. */
	friend struct FCESamAccess;
	/** An actor's face expression (Mfg morphs), null if scripts never set one; Revision changes with every change. */
	const struct FCEFaceExpression* FindFaceExpression(const FFormKey& Reference) const;
	/** Sets an actor's face expression: per Mfg id (CEWorld::MfgMorphName), 0-100; empty = neutral. */
	void SetFaceExpression(const FFormKey& Reference, TArray<uint8>&& Values);
	/** Edits scripts made to what Holder holds of Weapon (InstanceData), or null; Revision changes with any edit. */
	/** Image space modifiers on the view now (scripts' ImageSpaceModifier.Apply, the player's magic effects, a scope),
	 *  applied over the weather's or cell's image space. */
	void ApplyImageSpaceModifiers(struct FImageSpace& Space);
	bool HasImageSpaceModifiers() const { return ImageSpaceModifiers.Num() > 0; }
	/** What scripts set on sound categories (SoundCategory.SetVolume, Mute, Pause, SetFrequency), for whose ears: the
	 *  host's (Player null) or a friend's (scripts running for them, their MCM). Not saved, as in the game. */
	struct FSoundCategoryControl
	{
		FFormKey Player;
		FFormKey Category;
		float Volume = 1.f;
		float Frequency = 1.f;
		bool bMuted = false;
		bool bPaused = false;
	};
	const TArray<FSoundCategoryControl>& GetSoundCategoryControls() const { return SoundCategoryControls; }
	uint32 GetSoundCategoryRevision() const { return SoundCategoryRevision; }
	/** Changes a sound category's controls for the acting player's ears (as SoundCategory's natives do). */
	void ControlSoundCategory(const FFormKey& Category, TFunctionRef<void(FSoundCategoryControl&)> Change);
	/** Puts on (null: takes off) the image space modifier a source shows, one per source ("scope", a magic effect, a
	 *  script's IMAD), fading in or out over FadeSeconds. */
	void SetImageSpaceModifier(FName Source, const FFormKey& Imad, float Strength = 1.f, float FadeSeconds = 0.f, const FFormKey& ForPlayer = FFormKey());
	struct FActiveImageSpaceModifier
	{
		FName Source;
		FFormKey Form;
		/** Whose view it's on: null, the host's (or, scripts', everyone's); else that player's alone. */
		FFormKey Player;
		/** Client: one of the host's (replaced with each update). */
		bool bFromHost = false;
		double Start = 0.0;
		float Strength = 1.f, FadeIn = 0.f;
		/** Taking off: when it began fading out, and over how long (negative: not going). */
		double FadeOutStart = -1.0;
		float FadeOut = 0.f;
	};
	/** The player whose view this machine draws (clients: their own; null = the host's). */
	const TArray<FActiveImageSpaceModifier>& GetActiveImageSpaceModifiers() const { return ImageSpaceModifiers; }
	void SetViewingPlayer(const FFormKey& Player) { ViewingPlayer = IsPlayerReference(Player) && Player != PlayerReference() ? Player : FFormKey(); }
	/** Host: the modifiers scripts put on (ImageSpaceModifier.Apply and the like), which every player sees, and those
	 *  on one remote player's view (their magic effects, scripts run for them). */
	TArray<FActiveImageSpaceModifier> GetScriptImageSpaceModifiers() const;
	/** Client: the host's script modifiers, times already in this machine's world time (own ones, a scope, stay). */
	void SetHostImageSpaceModifiers(TArray<FActiveImageSpaceModifier>&& Modifiers);
	static bool IsScriptImageSpaceSource(FName Source);
	const FCEWeaponEdit* FindWeaponEdit(const FFormKey& Holder, const FFormKey& Weapon) const;
	int32 GetWeaponEditRevision() const;
	/**
	 * The console's cgf: "Script.Function" and its arguments (player, Plugin.esp:XXXXXX references, numbers, true/false,
	 * "quoted" strings), the result logged.
	 */
	FString RunConsoleFunction(const FString& Line);
	/**
	 * Set by the game module for references it runs as characters (players, NPCs): their inventory (Count < 0
	 * removes; returns false if Reference isn't one), how many of an item they carry (-1: not a character), where
	 * they are and moving them (game units), and equipping. Other references keep their state here.
	 */
	TFunction<bool(const FFormKey& Reference, const FFormKey& Item, int32 Count)> ChangeCharacterInventory;
	/** The ground under a game-space point (within a few metres up or down): Z moved onto it. False if none. */
	TFunction<bool(FVector3f& Position)> FindGround;
	TFunction<int32(const FFormKey& Reference, const FFormKey& Item)> CountCharacterItem;
	/** The items a character here carries (false if it isn't here). */
	TFunction<bool(const FFormKey& Reference, TArray<FFormKey>& OutItems)> ListCharacterItems;
	TFunction<bool(const FFormKey& Reference, FPlacement& Out)> LocateCharacter;
	/** Where a named node of a reference's model is (PlaceAtNode, MoveToNode); false if its model hasn't one. */
	bool LocateNode(const FFormKey& Reference, const FString& Node, FPlacement& Out) const;
	/** Where a character here stands, in Unreal space (false if it isn't here): which area it's in. */
	TFunction<bool(const FFormKey& Reference, FVector& Out)> LocateCharacterBody;
	TFunction<bool(const FFormKey& Reference, const FPlacement& To)> MoveCharacter;
	/** MoveTo a reference somewhere else (another cell or worldspace): the player travels there. False: not that case. */
	TFunction<bool(const FFormKey& Reference, const FFormKey& Target, const FPlacement& To)> MoveToReference;
	TFunction<bool(const FFormKey& Reference, const FFormKey& Item, bool bEquip)> EquipCharacterItem;
	/**
	 * Set by the game module. UseFurniture: an actor (a character's reference) uses placed furniture (a script's
	 * Activate); false if either isn't one. PlayGraphEvent: an event for the behaviour graph of the character a
	 * reference stands for, or of whoever uses it as furniture; false if none (PlayAnimation then tries the NIF).
	 */
	/** bSnap: a script's SnapIntoInteraction (the first free place, not the nearest one). */
	TFunction<bool(const FFormKey& Actor, const FFormKey& Furniture, bool bSnap)> UseFurniture;
	/** An actor in that furniture gets up from it (activating the seat you're in: MQ102 opens the player's cryopod so); false if not in it. */
	TFunction<bool(const FFormKey& Actor, const FFormKey& Furniture)> GetUpFrom;
	TFunction<bool(const FFormKey& Reference, const FString& Event)> PlayGraphEvent;
	/** Text the player should see (Debug.Notification, Message.Show, objectives); set by the game module. */
	TFunction<void(const FString& Text)> ShowNotification;
	/** Whether the (host) player plays with a gamepad (Game.UsingGamepad). */
	TFunction<bool()> UsingGamepad;
	/** The references a quest's objective points at now (what its target aliases hold). */
	TArray<FFormKey> GetObjectiveTargets(const FFormKey& Quest, int32 Objective);
	/** Map markers: shown on the map (AddToMap, or seen from near enough), and found (been near, or fast travel allowed). */
	bool IsMapMarkerShown(const FFormKey& Marker) const;
	bool IsMapMarkerDiscovered(const FFormKey& Marker) const;
	/** Shows a marker (bDiscovered: and finds it). True if that changed anything. */
	bool RevealMapMarker(const FFormKey& Marker, bool bDiscovered);
	/** Game.ShowPerkVaultBoyOnHUD: an animated Vault Boy movie (under Interface/) top left, and a sound (SNDR, may be null). */
	TFunction<void(const FString& Swf, const FFormKey& Sound)> ShowVaultBoy;
	/** Sound.Play: a descriptor (SNDR) at a reference (null: not placed), heard by everyone; an instance id (0: nothing
	 *  plays). OnDone, if given, when it has finished (PlayAndWait). */
	TFunction<int32(const FFormKey& Descriptor, const FFormKey& Source, TFunction<void()> OnDone)> PlaySound;
	TFunction<void(int32 Instance)> StopSound;
	TFunction<void(int32 Instance, float Volume)> SetSoundVolume;
	/** MusicType.Add / Remove: a quest's music over the place's. */
	TFunction<void(const FFormKey& MusicType, bool bAdd)> ChangeMusic;
	/** Dialogue: a line spoken (voice and subtitle for everyone). */
	TFunction<void(const FCESpokenLine& Line)> SpeakLine;
	/** A line cut short (skipped): its speaker's voice and subtitle stop. */
	TFunction<void(const FFormKey& Speaker)> StopSpeaking;
	/** Whether the player is in a conversation: a scene offering them dialogue choices is playing. */
	bool IsPlayerInConversation() const;
	/** Who's in the player's conversation now: the player, whoever's greeting them, the actors of dialogue scenes offering choices. */
	TSet<FFormKey> PlayerConversationActors() const;
	/** The player clicked through: the lines being said in their conversation (theirs, and those of the actors in the
	 *  scene with them) end now and the next follows. False if none was being said. */
	bool SkipConversationLine();
	/** Lines being said by the speakers chosen end now, and each speaker's next follows (a click through a scene the
	 *  player is only watching). False if none was being said. */
	bool SkipLines(TFunctionRef<bool(const FFormKey& Speaker)> Which);
	/** The player's dialogue choices (positive, negative, neutral, question; empty = not offered); OnChosen with the
	 *  index picked. False if it can't be shown (the first is taken). */
	/** Flags (one each, or none: the game's four): 1 said before, 2 leads back into the scene, 4 XDI's list, bits 4-5 its category. */
	TFunction<bool(const TArray<FString>& Prompts, const TArray<uint8>& Flags, TFunction<void(int32 Choice)> OnChosen)> ShowDialogueChoices;
	/** A scene's packages for an actor while its action runs (empty: back to its own). */
	TFunction<void(const FFormKey& Actor, const TArray<FFormKey>& Packages)> SetScenePackages;
	/** Whether an actor is on its way somewhere its package sends it (a scene's package action lasts until it arrives). */
	TFunction<bool(const FFormKey& Actor)> IsActorTravelling;
	/** Actor.EvaluatePackage: the actor picks its package again now, and walks its procedure tree afresh (an ambusher sprung). */
	TFunction<void(const FFormKey& Actor)> EvaluatePackage;

	/** What a quest alias holds now (null if empty). */
	FFormKey GetAliasReference(const FFormKey& Quest, int32 Alias) const;
	/** A reference's linked reference by keyword (null: the unkeyworded link): what scripts set, else its record's. */
	FFormKey LinkedReference(const FFormKey& Reference, const FFormKey& Keyword);
	/** The packages an actor's quest aliases give it (running quests, the highest priority first). */
	TArray<FFormKey> GetAliasPackages(const FFormKey& Actor);
	/**
	 * Keywords a reference has beyond its records': those scripts added, and those of the running quests' aliases it
	 * fills (the Kellogg memory's SpouseMale alias: AnimFurnMaleSpouse, which picks the spouse's pod animations).
	 * OutRemoved: those scripts took off (they win over the rest).
	 */
	TArray<FFormKey> GetScriptKeywords(const FFormKey& Reference, TArray<FFormKey>* OutRemoved = nullptr) const;
	/** Alias keywords alone (see GetScriptKeywords). */
	bool AliasGivesKeyword(const FFormKey& Reference, const FFormKey& Keyword) const;
	/** A keyword scripts put on a form itself (LL_FourPlay AddKeywordToForm: true) or took off it (false); unset:
	 *  its record decides. */
	TOptional<bool> FormKeywordFromScripts(const FFormKey& Form, const FFormKey& Keyword) const;
	/** Scenes (CESceneRunner.cpp). */
	/** Starts a scene: it begins once its actors are here (bForce: now, whoever's missing). */
	bool StartScene(const FFormKey& Scene, int32 Phase = 0, bool bForce = false);
	void StopScene(const FFormKey& Scene);
	/** The running scene an actor plays a part in (null if none). */
	FFormKey SceneOfActor(const FFormKey& Actor) const;
	FString DescribeScenes() const;
	/** A reference says a dialogue line (INFO) whatever its conditions (debugging). */
	void SayLineNow(const FFormKey& Speaker, const FFormKey& Info) { SayInfo(Speaker, Info, FFormKey(), false, nullptr); }
	/** A reference says a topic's first response that holds; OnDone once it has been said. */
	void SayTopic(const FFormKey& Speaker, const FFormKey& Topic, const FFormKey& Quest, bool bSilent, TFunction<void()> OnDone);
	/**
	 * Talked to (the player activates a living actor): it says its greeting, the first greeting topic (SNAM GREE) of a
	 * running quest, highest priority first, with a response that holds for it. False if it has none (OnDone not called).
	 */
	bool Greet(const FFormKey& Speaker, TFunction<void()> OnDone);
	/**
	 * A line of a dialogue subtype (DIAL SNAM: HELO hello, NOTC into combat, ATCK attacking, HIT_ hit, DETH dying, FLEE,
	 * TAUT, COTN combat over, TRES trespass...), said by Speaker to Target out of conversation: the first topic of that
	 * subtype (running quests' first, by priority) with a response that holds for them. False if none (or Speaker is
	 * already saying something).
	 */
	bool SayBark(const FFormKey& Speaker, uint32 Subtype, const FFormKey& Target = FFormKey());
	/** Whether Speaker is saying a line now. */
	bool IsSpeaking(const FFormKey& Speaker) const;
	/**
	 * A story manager event between two actors (Type: 'ADIA' two people near each other might talk, 'AHEL' one said
	 * hello to the other): Actor1, Actor2 and Actor1's location as its data. True if it started a quest.
	 */
	bool SendActorStoryEvent(uint32 Type, const FFormKey& Actor1, const FFormKey& Actor2);
	/** Where a reference is (game units): a character's live position, else its placement. */
	bool FindReference(const FFormKey& Reference, FPlacement& Out) const { return LocateReference(Reference, Out); }
	/**
	 * Multiplayer areas: the Unreal origin of the area a reference is in (CEWorld::AreaOrigin; zero in single player),
	 * which its game placement is measured from: the cell scripts moved it to if that's loaded, else where its
	 * character stands, else its own cell.
	 */
	FVector GetReferenceOrigin(const FFormKey& Reference) const;
	/** A position in a reference's area (its placement, or one measured in its cell) in Unreal space. */
	FVector ToUnrealAt(const FFormKey& Reference, const FVector3f& Position) const { return CEWorld::ToUnrealPosition(Position) + GetReferenceOrigin(Reference); }
	/**
	 * A message box (Message.Show on a MESG flagged as one): shown to a player, who picks a button; OnChosen gets its
	 * index (the script waits for it). False if it can't be shown (the message then goes to the HUD and 0 is chosen).
	 */
	TFunction<bool(const FCEMessageBox& Box, TFunction<void(int32 Button)> OnChosen)> ShowMessageBox;
	/** A menu opened or closed for the player (the game's menu names: "LooksMenu", "SPECIALMenu"...): OnMenuOpenCloseEvent. */
	void OnMenuOpenClose(const FString& Menu, bool bOpening);
	/** UI.CloseMenu: the game module closes the player's menu by the game's name ("PipboyMenu"); false if it isn't open. */
	TFunction<bool(const FString& Menu)> CloseMenu;
	/** Whether a script's SetEssential (on the reference, or on its actor base) or an alias holding it (running quest,
	 *  alias flag Essential) makes an actor essential. */
	bool IsScriptEssential(const FFormKey& Reference, const FFormKey& Base) const;
	/** Debug: marks a reference essential (as its script's SetEssential would). */
	void SetScriptEssential(const FFormKey& Reference, bool bEssential);
	/** Protected (only the player may kill it): a script's SetProtected, or an alias flagged Protected holding it. */
	bool IsScriptProtected(const FFormKey& Reference, const FFormKey& Base) const;
	/** The flags (ALST FNAM) of every alias of a running quest that holds the reference, together. */
	uint32 AliasFlagsOf(const FFormKey& Reference);
	/** Whether an item someone carries is a quest's (the game won't let it be dropped): a running quest's alias flagged
	 *  Quest Object holds a reference of that base which is in their inventory (put there, or picked up). */
	bool IsQuestItemCarried(const FFormKey& Holder, const FFormKey& Base);
	// ---- magic (CEMagic.cpp): spells, enchantments, potions; their effects on actors, and effects' scripts
	/**
	 * Casts a spell (SPEL), enchantment (ENCH), potion or ingredient on Target: each effect whose conditions hold
	 * starts (its archetype: health and other values changed, at once or over its duration; its scripts as an
	 * ActiveMagicEffect hear OnEffectStart / OnEffectFinish; the target hears OnMagicEffectApply). Abilities last until
	 * dispelled. Returns the effects started. Scale multiplies magnitudes.
	 */
	int32 CastSpell(const FFormKey& Spell, const FFormKey& Caster, const FFormKey& Target, float Scale = 1.f, bool bConstant = false);
	/** An aimed spell's projectile fired from Source at Target (FireSpellProjectile); false if it has none. */
	bool FireAimedSpell(const FFormKey& Spell, const FFormKey& Source, const FFormKey& Target, FFormKey& OutHit);
	/** Ends a spell's effects on Target (all its effects if Spell is null). */
	void DispelSpell(const FFormKey& Target, const FFormKey& Spell);
	/** Ends the hostile or detrimental effects with a duration on Target (abilities stay); returns how many. */
	int32 DispelHarmfulEffects(const FFormKey& Target);
	/** The magic effects running on Target. */
	TArray<FFormKey> ActiveMagicEffectsOn(const FFormKey& Target) const;
	/** Game: an effect changing an actor's health (Delta < 0 hurts; bFire: a fire effect), and showing it burning. */
	TFunction<void(const FFormKey& Target, const FFormKey& Caster, float Delta)> ChangeActorHealth;
	TFunction<void(const FFormKey& Target, const FFormKey& Caster, float Seconds)> ShowEffectBurning;
	/** Game: whether a reference is an actor it has a character for (effects only land on actors). */
	TFunction<bool(const FFormKey& Reference)> IsLiveActor;
	/** Game: a harmful effect's magnitude after the target resists it (MGEF resist value: rad resistance against a
	 *  hazard's rads), on the game's curve for that resistance; unset or unknown: unchanged. */
	TFunction<float(const FFormKey& Target, const FFormKey& ResistValue, float Magnitude)> ResistedMagnitude;

	/** SetActorCause: whom an object's damage is blamed on (a trap set off by someone). */
	TMap<FFormKey, FFormKey> ActorCauses;
	/** Made the player's teammate by a script (SetPlayerTeammate: a companion). */
	bool IsPlayerTeammate(const FFormKey& Reference) const;
	/** A script's IgnoreFriendlyHits on it. */
	bool IsIgnoringFriendlyHits(const FFormKey& Reference) const;
	/**
	 * Placed objects' destruction (saved): damage taken, and the stage reached as scripts number it (0 intact, then
	 * the base's DEST stage index + 1). The game's destruction system keeps it.
	 */
	void GetDestruction(const FFormKey& Reference, float& OutDamage, int32& OutStage) const;
	void SetDestruction(const FFormKey& Reference, float Damage, int32 Stage, bool bDestroyed);
	/** Every damaged reference with its stage (to redraw them as cells load). */
	TArray<TPair<FFormKey, int32>> GetDestructionStages() const;
	/** Scripts hear OnDestructionStageChanged(old, new). */
	void NotifyDestructionStageChanged(const FFormKey& Reference, int32 OldStage, int32 NewStage);
	/** DamageObject (a script hurting an object, Source the actor it blames: SetActorCause, or none), ClearDestruction. */
	TFunction<void(const FFormKey& Reference, float Damage, const FFormKey& Source)> DamageReference;
	TFunction<void(const FFormKey& Reference)> ClearReferenceDestruction;
	/** Weapon.Fire(akSource, akAmmo): one shot of Weapon from Source (a reference: along its facing; a character: at what
	 *  it faces), its projectile's explosion where it lands, else the weapon's damage to a character it hits. */
	TFunction<void(const FFormKey& Source, const FFormKey& Weapon, const FFormKey& Ammo)> FireWeaponFrom;
	/** Terminal.ShowOnPipboy: the terminal's menu on the host's Pip-Boy (as a holotape's). */
	TFunction<void(const FFormKey& Terminal)> ShowTerminal;
	/** A character in the world's own state for a condition (weapon out, worn keywords, health, movement...): unset if it
	 *  isn't here or the function isn't one the body answers. Conditions ask this first. */
	TFunction<TOptional<float>(const FFormKey& Actor, const struct FCondition& Condition)> ActorCondition;
	/** An essential actor went down (OnEnterBleedout to it and its aliases). */
	void NotifyEnterBleedout(const FFormKey& Actor);
	/** Set by the game module: the level's experience threshold (Game.GetXPForLevel). */
	TFunction<int32(int32 Level)> XPForLevel;
	/** Set by the game module: an autosave now (Game.RequestAutoSave). */
	TFunction<void()> RequestAutoSave;
	/** Set by the game module: the reference under the host player's crosshair (LL_FourPlay.LastCrossHairRef). */
	TFunction<FFormKey()> CrosshairReference;
	/** A script placed an explosion (PlaceAtMe of an EXPL: a trap going off) at Where (game space), Source the reference
	 *  it was placed at. The game sets it off. */
	TFunction<void(const FFormKey& Explosion, const FVector3f& Where, const FFormKey& Source)> PlaceExplosion;
	/**
	 * Set by the game module: Spell.Cast of an aimed spell from Source at Target (another reference): its projectile
	 * flies from Source through Target (its range at most), its explosion going off where it lands. OutHit is the
	 * character it struck (the spell's effects go to it), null if none. False if it couldn't be fired.
	 */
	TFunction<bool(const FFormKey& Projectile, const FFormKey& Source, const FFormKey& Target, FFormKey& OutHit)> FireSpellProjectile;
	/**
	 * A new reference of Base at Position (Unreal space; an explosion's placed object), in the area and cell of Near.
	 * Its scripts start (OnInit). Null if it couldn't be made.
	 */
	FFormKey PlaceReferenceAt(const FFormKey& Base, const FVector& Position, const FFormKey& Near);
	/** Tests: the newest reference scripts made of Base (null if none). */
	FFormKey LatestCreatedOf(const FFormKey& Base) const;
	/** Set by the game module: whether the host player looks through their own eyes (Game.GetCameraState). */
	TFunction<bool()> IsFirstPerson;
	/**
	 * Set by the game module: opens a game menu scripts ask for (Game.ShowRaceMenu: "LooksMenu"; ShowSPECIALMenu:
	 * "SPECIALMenu"...) for the player; false if there's none here. Its closing is reported with OnMenuOpenClose.
	 */
	TFunction<bool(const FString& Menu)> OpenMenu;
	/** Set by the game module: Actor.ShowBarterMenu, trading with Vendor from its vendor faction's chest (false: can't show it). */
	TFunction<bool(const FFormKey& Vendor, const FFormKey& Faction)> OpenBarter;
	/** The deal a plugin arranged for the next barter (see FCEBarterDeal), and the one for a vendor if it's theirs. */
	TSharedPtr<FCEBarterDeal> BarterDeal;
	TSharedPtr<FCEBarterDeal> BarterDealFor(const FFormKey& Vendor) const;
	/** Plugins told of every trade made (the vendor and the faction it traded as), by plugin. */
	TMap<FName, TFunction<void(const FFormKey& Vendor, const FFormKey& Faction)>> OnBarterTraded;
	/** Game.PlayBink: a video ("Intro.bk2", under Data/Video) full screen for the player. */
	TFunction<bool(const FString& Name)> PlayMovie;
	/** Scripts' UI.Set / UI.Get (F4SE) on the host's menus by instance path ("root1.A.B.visible"); the game module's. */
	TFunction<bool(const FString& Menu, const FString& Path, const FString& Value)> SetMenuValue;
	TFunction<TOptional<FString>(const FString& Menu, const FString& Path)> GetMenuValue;
	/** A mod's own Flash menu (F4SE UI.RegisterCustomMenu): its movie (Data/Interface/<Path>.swf) and the menu's flags. */
	struct FCustomMenu
	{
		FString Name;
		FString Path;
		FString Root;
		int32 MenuFlags = 0, MovieFlags = 0, ExtendedFlags = 0, Depth = 6;
	};
	/** A custom menu registered by that name (any case); null if none. */
	const FCustomMenu* FindCustomMenu(const FString& Name) const { return CustomMenus.Find(Name.ToLower()); }
	/** Scripts' UI.Get / Set / Invoke on a custom menu the host shows (the game module's); unset when it isn't open. */
	TFunction<TOptional<CEScript::FScriptValue>(const FString& Menu, const FString& Path)> GetMenuVar;
	TFunction<bool(const FString& Menu, const FString& Path, const CEScript::FScriptValue& Value)> SetMenuVar;
	TFunction<TOptional<CEScript::FScriptValue>(const FString& Menu, const FString& Path, const TArray<CEScript::FScriptValue>& Args)> InvokeMenu;
	/** UI.Load: a movie (Interface/...) loaded into the display object at Source in an open menu; Done(success, the
	 *  loaded movie's path) once it has. False if it can't start (Done isn't called then). */
	TFunction<bool(const FString& Menu, const FString& Source, const FString& Asset, TFunction<void(bool, const FString&)> Done)> LoadIntoMenu;
	/**
	 * A mod DLL's object for menus (f4se.plugins.<Name>: Fallout 4 Outfit System's), done by the engine: the methods it
	 * has, and a call to one (run there and then, as the menu waits for the answer). An answer that's an array whose
	 * element type is "__object__" is given to the menu as an object of key, value pairs.
	 */
	struct FMenuPlugin
	{
		TArray<FString> Methods;
		TFunction<CEScript::FScriptValue(const FString& Method, const TArray<CEScript::FScriptValue>& Args)> Call;
	};
	TMap<FString, FMenuPlugin> MenuPlugins;
	/** A global function of a script (a menu's CallGlobalFunctionNoWait), run when the VM gets to it. */
	void CallGlobalFunction(const FString& Script, const FString& Function, TArray<CEScript::FScriptValue> Args);
	/** Calls a function on a form's script (runtime form id; Script empty = whichever of its scripts has it), as F4SE's
	 *  CallFunctionNoWait does for menus. False if the form or function isn't there. */
	bool CallFormFunction(uint32 FormId, const FString& Script, const FString& Function, TArray<CEScript::FScriptValue> Args);
	/** A form value's id as the game numbers it (load index in the top byte); 0 if it isn't a form. */
	int32 FullFormIdOf(const CEScript::FScriptValue& Value) const;
	/** The form a game form id names (FullFormIdOf's inverse; menus' {__type__, __handleLow__} forms), as Type; None
	 *  if there's no such form. */
	CEScript::FScriptValue FormValueOfFullId(uint32 Id, const FString& Type);
	/** The player's video ended (or was skipped): the script that played it carries on, and scenes run again. */
	void OnMovieFinished();
	/** A script's video is playing: the game waits for it (scenes hold). */
	bool IsMoviePlaying() const { return MovieStartedAt >= 0.0; }
	/** Actors a script sent to another cell (the spouse into the Kellogg memory): reference -> cell. */
	const TMap<FFormKey, FFormKey>& GetMovedCells() const { return MovedCells; }
	/** Test commands (bring): the actor is in this interior cell from now on, as a script's MoveTo there would have it. */
	void NoteMovedIntoCell(const FFormKey& Reference, const FFormKey& Cell) { if (!Cell.IsNull()) { MovedCells.Add(Reference, Cell); MovedWorlds.Remove(Reference); } }
	/** Where a script put a reference, if it did. */
	bool GetMovedPlacement(const FFormKey& Reference, FPlacement& Out) const;
	/** The placed actors (ACHR) among those, into Out: only if their number isn't Count any more (then it's updated, and
	 *  this is true), or bAnyway. */
	bool GetMovedActors(TArray<FFormKey>& Out, int32& Count, bool bAnyway = false) const;
	/** Physics moved a thing scripts placed (a machine's output rolling down a belt): where it is now, for scripts and saves. */
	void SetMovedPlacement(const FFormKey& Reference, const FPlacement& Placement);
	/**
	 * Conveyor belts (ApplyConveyorBelt on a Contraptions belt or machine): the node whose top carries things, the
	 * speed in that node's frame (game units a second), and whether it runs. The workshop moves what lies on them.
	 */
	struct FConveyorBelt { FString Node; FVector3f Velocity = FVector3f::ZeroVector; bool bOn = false; bool bReverse = false; };
	const TMap<FFormKey, FConveyorBelt>& GetConveyorBelts() const { return ConveyorBelts; }
	/** Set by the workshop: a push (game-space direction, Havok impulse) on a thing that isn't a character; false if it can't move. */
	TFunction<bool(const FFormKey& Reference, const FVector3f& Direction, float Magnitude)> ApplyObjectImpulse;
	/** An actor sat in furniture or got up from it (the game module tells): OnSit / OnGetUp for its scripts. */
	void NotifyFurniture(const FFormKey& Actor, const FFormKey& Furniture, bool bSat);
	/** Set by the game module: the players' input enable layers changed (what's disabled now: see FCEInputDisabled). */
	TFunction<void(const struct FCEInputDisabled& Disabled)> SetInputDisabled;
	/** Set by the game module: the camera to first (true) or third person (Game.ForceFirstPerson / ForceThirdPerson). */
	TFunction<void(bool bFirstPerson)> ForceFirstPerson;
	/** Set by the game module: an effect shader starts on a reference (Seconds < 0: until stopped) or stops (Seconds == 0). */
	TFunction<void(const FFormKey& Reference, const FFormKey& Shader, float Seconds)> PlayEffectShader;
	/** The effect shaders playing on a reference (EffectShader.Play), with the seconds left (< 0: until stopped). */
	TArray<TPair<FFormKey, float>> GetEffectShaders(const FFormKey& Reference) const;
	/** Set by the game module: an art object (ARTO, VisualEffect) on a reference for Seconds (-1: until stopped; 0: stop). */
	TFunction<void(const FFormKey& Reference, const FFormKey& Art, float Seconds)> PlayArtObject;
	/** The art objects scripts and effects put on a reference, still on: art, seconds left (-1: until stopped). */
	TArray<TPair<FFormKey, float>> GetArtObjects(const FFormKey& Reference) const;
	/** Puts an art object on a reference (Seconds as PlayArtObject) and remembers it for when its character comes. */
	void SetArtObject(const FFormKey& Reference, const FFormKey& Art, float Seconds);
	/** Set by the game module: a character plays an idle (Actor.PlayIdle); false if it can't. */
	TFunction<bool(const FFormKey& Actor, const FFormKey& Idle)> PlayCharacterIdle;
	/** Quest started / objective shown / completed / failed; set by the game module (falls back to ShowNotification). */
	TFunction<void(const FCEQuestUpdate& Update)> ShowQuestUpdate;
	/** The quests the player has been told about, most recent first. */
	TArray<FCEJournalQuest> GetJournal() const;
	/** A string game setting (GMST, e.g. sQuestAddedText), translated; empty if none. */
	FString GetGameSettingString(const FString& Name) const;
	/** A number game setting (GMST f..., i..., b...): as scripts set it, else the record's, else Default. */
	float GetGameSettingFloat(const FString& Name, float Default = 0.f) const;

	/** The game data scripts run against, and a record of it (false if missing). */
	TSharedPtr<const FCEGameData> GameData() const;
	/** See GetReferenceItems. */
	TMap<FFormKey, int32>& ReferenceContents(const FFormKey& Reference);
	/**
	 * An actor into a power armour frame (a FURN reference: its pieces and frame armour worn, the frame gone from the
	 * world), or out of the one it's in (Frame null: the pieces back in it, standing where the actor is). Script state, so saved.
	 */
	void SwitchPowerArmor(const FFormKey& Actor, const FFormKey& Frame);
	/** A power armour piece's health, kept on what holds it (its frame, or the actor wearing it without one): Max if
	 *  it's never been hurt. Script state, so saved. */
	float GetPowerArmorPieceHealth(const FFormKey& Holder, const FFormKey& Piece, float Max) const;
	void SetPowerArmorPieceHealth(const FFormKey& Holder, const FFormKey& Piece, float Health);
	/** The frame (FURN reference) an actor is in; null if none. */
	FFormKey PowerArmorOf(const FFormKey& Actor) const;
	/** An actor's own power armour (an NPC's PFRN): a frame of that base made by it and stepped into, the first time only. */
	void GiveOwnPowerArmor(const FFormKey& Actor, const FFormKey& FrameBase);
	/** The frame armour (ARMO, isPowerArmorFrame) a frame furniture base is worn as. */
	FFormKey PowerArmorFrameArmor(const FFormKey& Furniture) const;
	TMap<FFormKey, uint32> ReferenceItemRevisions;
	bool ReadRecord(const FFormKey& Form, FRecordData& Out) const;
	/** An actor value that harm raises (AVIF AVFL 0x04000000; only Rads in the base game): damage adds to it, restoring takes
	 *  it back down to 0, and it never goes below 0. */
	bool IsInvertedValue(const FFormKey& Value) const;
	/** An actor base's sex (1 = female): the player's (reference or base) is the one chosen at character creation, others their ACBS flag. */
	int32 SexOf(const FFormKey& BaseOrPlayer) const;
	/**
	 * Records read on the game thread, kept (the game data doesn't change while it's loaded): an alias fill tests its
	 * conditions on every loaded reference, each reading its base, cell and globals, and read from the files every
	 * time that took over a second outdoors. Emptied when it grows past ce.Scripts.RecordCache entries.
	 */
	mutable TMap<FFormKey, TSharedPtr<const FRecordData>> RecordCache;
	mutable TWeakPtr<const FCEGameData> RecordCacheData;
	/** A record as the record cache keeps it (shared, no copy); null if there is none. Off the game thread or with the
	 *  cache off: a copy read now. */
	TSharedPtr<const FRecordData> SharedRecord(const FFormKey& Form) const;
	/** Placed references' decoded placements, each kept while its record is the one the record cache holds. */
	mutable FCEScriptPlacements Placements;
	/** Where a reference's record places it (decoded once; see Placements). */
	bool RecordPlacement(const FFormKey& Reference, FPlacement& Out) const;
	/** ce.Scripts.Profile: the window being measured, and what the game thread and the script ticks took in it. */
	struct FScriptProfileWindow
	{
		bool bOn = false;
		uint32 SeenRequest = 0;
		double Seconds = 0.0;
		double StartedAt = 0.0;
		double GameThreadMs = 0.0;
		int32 Frames = 0;
		double VMTickMs = 0.0;
		double OtherTickMs = 0.0;
	};
	FScriptProfileWindow ProfileWindow;
	/** Starts, stops and reports the profile window (each frame, before scripts run). */
	void TickProfile();
	/** Logs the window's measurement and ends it; bLoad: a save load is about to replace the VM, so this logs what was
	 *  measured so far and the window goes on (counting again) for the time it has left. */
	void ReportProfile(bool bLoad = false);

	/** The quests' state (stages, objectives, aliases); null until scripts run. */
	FCEQuests* GetQuests() const;
	/** How scripts and quest aliases change an actor's factions: joined (rank 0 or more; an alias's factions too) and
	 *  left. Generation goes up with any change (characters rebuild what they fight by). */
	void GetFactionChanges(const FFormKey& Reference, TArray<FFormKey>& OutAdded, TArray<FFormKey>& OutRemoved);
	uint32 GetFactionGeneration() const;
	/** Rank 0 if an alias holding the reference puts it in the faction, else -2 (not a member that way). */
	int32 AliasFactionRank(const FFormKey& Reference, const FFormKey& Faction);
	/** The vendor faction an actor trades for: the first faction it's in (by its base or scripts) with a vendor chest (VENC). */
	FFormKey GetVendorFaction(const FFormKey& Actor);
	/** Scripts changed a faction membership. */
	void NoteFactionChange() { ++FactionGeneration; }
	/** Each script on a form or reference with its variables' values, one line per variable (for the console). */
	TArray<FString> DescribeScripts(const FFormKey& Form) const;
	/** A quest's alias scripts and their property values as the record sets them (alias id: script(name=value...)). */
	TArray<FString> DescribeAliasScripts(const FFormKey& Quest) const;
	/** A quest by editor id ("MQ102") or "Plugin.esm:hex" (null if none). */
	FFormKey FindQuest(const FString& NameOrId) const;
	/** As the console's setstage / startquest: the quest's scripts attached first, so its fragments run. */
	bool SetQuestStage(const FFormKey& Quest, int32 Stage);
	bool StartQuest(const FFormKey& Quest);
	/** A quest's name / an objective's text, translated. */
	FString GetQuestText(const FFormKey& Quest, int32 Objective = INDEX_NONE) const;
	/** Fills a quest text's tokens: <Alias=Name> (the alias's reference / location name), <Global=Name> (a global's value). */
	FString ExpandQuestText(const FFormKey& Quest, const FString& Text) const;
	/** A global variable's value (scripts' changes, else the record's). */
	float GlobalValue(const FFormKey& Global) const;
	/** What the dialogue menu shows for a player response (INFO): its prompt, or with XDI the whole line. */
	FString DialoguePromptOf(const FFormKey& Info) { return InfoPrompt(Info); }
	/** A reference's base object (runtime references included). */
	FFormKey ReferenceBase(const FFormKey& Reference) const;
	/** A reference of Base that Holder carries as itself (AddItem of a reference), else null. */
	FFormKey HeldReferenceOf(const FFormKey& Holder, const FFormKey& Base) const;
	/** Holder dropped one of Base from their inventory: a reference of it they carry goes down as itself (its scripts
	 *  hear it leave: OnContainerChanged). False if they carry none (the item drops as a new one). */
	bool DropHeldReference(const FFormKey& Holder, const FFormKey& Base);
	/** Holder equipped (or took off) Base: a reference of it they carry hears it (OnEquipped / OnUnequipped). A scripted
	 *  item carried as a plain item becomes one first (in the game every scripted item in a pack runs its scripts). */
	void EquipHeldReference(const FFormKey& Holder, const FFormKey& Base, bool bEquip);

	/** Set by the game module: takes the players through a load door (to TeleportDoor's cell, at Arrival). */
	/** Opens a container's menu for the (host) player, however far it is: scripts activating one for the player
	 *  (remote storage, Rogg No-Strip Items Manager's lists in a holding cell). */
	TFunction<bool(const FFormKey& Reference, const FFormKey& Base)> OpenContainerForPlayer;
	TFunction<void(const FFormKey& Door, const FFormKey& TeleportDoor, const struct FPlacement& Arrival)> TravelThrough;

	/**
	 * The console's "cgf": calls the global function Class.Function with arguments from text, typed by the function's
	 * parameters ("player" or "Plugin.esp|id" for objects, "none"); logs the result. False if there's no such function.
	 */
	bool CallGlobalFromConsole(const FString& Function, const TArray<FString>& Args);

	/**
	 * MCM (the mod settings menu; CEMcm.cpp). A control's value as text: "1"/"0" for switchers, numbers, an option's
	 * index; empty if it has no value or the form / property isn't there.
	 */
	FString McmGetValue(const FString& ModName, const struct FMcmControl& Control);
	/** A control's text: a script's string property for textFromStringProperty ones (as it is now), else its own. */
	FString McmGetText(const struct FMcmControl& Control);
	/** MCM.RefreshMenu: counts up each time a script asks for the open menu to be shown again. */
	uint32 GetMcmRefreshCount() const { return McmRefreshCount; }
	uint32 McmRefreshCount = 0;
	/**
	 * Sets a control's value as MCM does: an ini setting (the player's changes kept in Saved/MCM/Settings, never the
	 * game's files), a global, or a script's property; then its action, and OnMCMSettingChange for ini settings.
	 */
	void McmSetValue(const FString& ModName, const struct FMcmControl& Control, const FString& Value);
	/** Ini settings ("name:Section" -> value) kept as the player's own (Saved/MCM/Settings/<mod>.ini), without events. */
	void McmStoreSettings(const FString& ModName, const TArray<TPair<FString, FString>>& Values);
	/** A control's action (a button's press), with Value for "{value}". */
	void McmRunAction(const struct FMcmControl& Control, const FString& Value);
	/** OnMCMMenuOpen / OnMCMMenuClose to the mod's listeners. */
	void McmMenuEvent(const FString& ModName, bool bOpen);
	/** MCM hotkeys: a mod's hotkey bound to a key (Windows virtual-key code; modifiers 1 Shift, 2 Ctrl, 4 Alt; 0 code
	 *  unbinds), saved in Saved/MCM/Settings/Keybinds.json as MCM keeps them. And what's bound (mod, id) -> "code;mods". */
	void McmSetHotkey(const FString& ModName, const FString& Id, int32 KeyCode, int32 Modifiers);
	TMap<FString, FString> McmHotkeys(const FString& ModName);
	/** Runs an MCM action (a control's, a hotkey's) with Value for "{value}". */
	void McmRunActionOf(const struct FMcmAction& Action, const FString& Value, const FString& Context);
	/** Game: runs a console command (MCM RunConsoleCommand actions). */
	TFunction<void(const FString& Command)> RunConsoleCommand;
	/** The mod's ini settings: its defaults (MCM/Config/<mod>/settings.ini), its MCM/Settings/<mod>.ini, the player's changes. */
	TMap<FString, FString>& McmSettings(const FString& ModName);
	/**
	 * Combat (the game module's side; CECombatNatives.cpp). Actor values as scripts see them: the current value
	 * (scripts' and combat's changes), the base (set, else the base object's PRPS).
	 */
	float GetActorValue(const FFormKey& Reference, const FFormKey& Value) const;
	float GetActorBaseValue(const FFormKey& Reference, const FFormKey& Value) const;
	/** Sets a base value (and the current one with it); bIfUnset: only if nothing set it yet (a script may have). */
	void SetActorBaseValue(const FFormKey& Reference, const FFormKey& Value, float Base, bool bIfUnset = false);
	void SetActorCurrentValue(const FFormKey& Reference, const FFormKey& Value, float Current);
	bool IsActorDead(const FFormKey& Reference) const;
	/** Made unconscious by a script (SetUnconscious). */
	bool IsActorUnconscious(const FFormKey& Reference) const;
	/** How see-through scripts made an actor (Actor.SetAlpha; 1 = solid), and whether a magic effect makes it invisible
	 *  (the Invisibility archetype: a Stealth Boy). */
	float GetActorAlpha(const FFormKey& Reference) const;
	void SetActorAlpha(const FFormKey& Reference, float Alpha);
	/** ObjectReference.SetScale: where it is now, at that scale (characters grow or shrink about their feet). */
	void SetReferenceScale(const FFormKey& Reference, float Scale);
	/** Host: placed objects (not actors) scripts moved or scaled, gave a material swap or an effect shader. */
	struct FScriptObjectLook
	{
		bool bPlaced = false;
		FPlacement Placement;
		FFormKey MaterialSwap, Shader;
		/** Gliding there (TranslateTo): from where, since when (world seconds, the host's), how long. */
		bool bGliding = false;
		FPlacement From;
		double GlideStart = 0.0;
		float GlideSeconds = 0.f;
	};
	/**
	 * TranslateTo and the spline translations: an object glides there at Speed (units/s; 0 or a character: there at
	 * once), turning at most RotationSpeed degrees/s (0: no limit), then OnTranslationAlmostComplete and
	 * OnTranslationComplete. Its moved place is the end at once (saves keep it there); where it is meanwhile is part way.
	 */
	void StartTranslation(const FFormKey& Reference, const FPlacement& To, float Speed, float RotationSpeed);
	/** Where a reference is now to scripts (characters, script-moved and gliding references, else as placed). */
	bool GetReferencePlacement(const FFormKey& Reference, FPlacement& Out) const { return LocateReference(Reference, Out); }
	/** StopTranslation: stays where it is now. */
	void StopTranslation(const FFormKey& Reference);
	struct FGlide
	{
		FPlacement From, To;
		double Start = 0.0;
		float Seconds = 0.f;
		bool bAlmostSent = false;
	};
	TMap<FFormKey, FGlide> Glides;
	void TickGlides();
	void GetScriptObjectLooks(TMap<FFormKey, FScriptObjectLook>& Out) const;
	/** Tests: Base placed at At (PlaceAtMe), then what SetMaterialSwap and EffectShader.Play (held) do to it. */
	FFormKey TestPlaceWithLook(const FFormKey& Base, const FFormKey& At, const FFormKey& Swap, const FFormKey& Shader);
	bool IsActorInvisible(const FFormKey& Reference) const;
	/** Mods scripts fitted to an item someone carries (AttachModToInventoryItem: a legendary's), and a number that
	 *  changes whenever any do. */
	TArray<FFormKey> GetItemMods(const FFormKey& Holder, const FFormKey& Item) const;
	uint32 GetItemModsRevision() const { return ItemModsRevision; }
	/** Every kind of item's script mods held by one reference (null: none). */
	const TMap<FFormKey, TArray<FFormKey>>* GetHeldItemMods(const FFormKey& Holder) const;
	/** AttachModToInventoryItem's model (host): Holder's kind of Item carries Mod. */
	void AttachHeldItemMod(const FFormKey& Holder, const FFormKey& Item, const FFormKey& Mod);
	/** BlockActivation's model (host). */
	void BlockActivation(const FFormKey& Reference, bool bBlock, bool bHideText);
	/**
	 * Containers and other non-character references' inventories (kept in the scripts' state, so saved with it):
	 * on first use, the base's CNTO with leveled lists rolled (by the reference, so the same each new game).
	 * Change: Count < 0 removes; returns how many actually moved. Revision: changes whenever the contents do.
	 */
	TArray<struct FCEInventoryItem> GetReferenceItems(const FFormKey& Reference);
	int32 ChangeReferenceItem(const FFormKey& Reference, const FFormKey& Item, int32 Count);
	uint32 GetReferenceItemsRevision(const FFormKey& Reference) const;
	/** OnItemRemoved (bRemoved) or OnItemAdded to Container's scripts: Count of Item went to / came from Other. */
	void NotifyItemMoved(const FFormKey& Container, const FFormKey& Item, int32 Count, bool bRemoved, const FFormKey& Other);

	/** A door's or container's lock: whether it's locked now, its level (1..100 pickable; 251 barred, 252 chained,
	 *  253 terminal, 254 inaccessible, 255 key only) and its key (null: none). From the reference's XLOC until scripts
	 *  or the player change it. */
	struct FLock
	{
		bool bLocked = false;
		int32 Level = 0;
		FFormKey Key;
	};
	FLock GetLock(const FFormKey& Reference) const;
	/** Locks or unlocks (a key, a picked lock, a script): OnLockStateChanged to its scripts, OnLockChanged here. */
	void SetLocked(const FFormKey& Reference, bool bLocked);
	void SetLockLevel(const FFormKey& Reference, int32 Level);
	/** A lock level's name as the game shows it (Novice .. Master, Barred, Chained, Terminal, Inaccessible, Requires Key). */
	FString GetLockLevelName(int32 Level) const;
	TMulticastDelegate<void(const FFormKey& Reference, bool bLocked)> OnLockChanged;
	/** Whether an actor has a perk (scripts' AddPerk; the player's perks). */
	bool HasPerk(const FFormKey& Actor, const FFormKey& Perk) const;

	// ---------------------------------------------------------------- perks (CEPerks.cpp)
	/** A perk rank's record (decoded once); null if the form isn't a perk. */
	const struct FPerkRecord* GetPerkRecord(const FFormKey& Perk) const;
	/** An actor's perks: the player's from the game module (GetPlayerPerks), others' from their base's PRKR plus scripts' changes. */
	TSet<FFormKey> GetPerks(const FFormKey& Actor) const;
	/**
	 * An entry point's value for an actor with these perks: Value as the game starts it, changed by every matching
	 * effect (by priority) whose conditions hold: tab 0 on the owner, tab i on TabSubjects[i - 1] (a weapon, a target,
	 * a lock...). OwnerValue, if set, answers conditions on the owner first (a player who isn't the scripts' player:
	 * their own S.P.E.C.I.A.L., level and perks). Functions not known count as not holding.
	 */
	float ApplyPerkEntryPoint(const FFormKey& Owner, const TSet<FFormKey>& Perks, uint8 EntryPoint, float Value,
		TConstArrayView<FFormKey> TabSubjects = {}, TFunction<TOptional<float>(const struct FCondition&)> OwnerValue = nullptr,
		TFunction<TOptional<float>(int32 Tab, const struct FCondition&)> TabValue = nullptr);
	/** Whether conditions hold for an owner, with OwnerValue first (see ApplyPerkEntryPoint); unknown functions as bUnknownHolds. */
	bool OwnerConditionsHold(TConstArrayView<struct FCondition> Conditions, const FFormKey& Owner, bool bUnknownHolds,
		const TFunction<TOptional<float>(const struct FCondition&)>& OwnerValue);
	/** An activate choice a perk adds (entry point Activate, function Add Activate Choice): its label, and its entry. */
	struct FPerkActivateChoice
	{
		FFormKey Perk;
		uint16 EntryId = 0;
		FString Label;
		/** 1 run immediately, 2 replace the default activation. */
		uint16 Flags = 0;
	};
	/** The activate choices Actor's perks offer on Target now (tab 0 conditions on the actor, tab 1 on the target). */
	TArray<FPerkActivateChoice> GetPerkActivateChoices(const FFormKey& Actor, const FFormKey& Target);
	/** Tests: logs each condition of Perk's activate entries for Actor on Target, with what it answers. */
	void ExplainPerkActivate(const FFormKey& Actor, const FFormKey& Target, const FFormKey& Perk);
	/** Runs one of them (its conditions asked again): the perk's fragment for the entry, given the target and the actor. */
	bool RunPerkActivateChoice(const FFormKey& Actor, const FFormKey& Target, const FFormKey& Perk, uint16 EntryId);
	/** A perk's description (DESC), as the game shows it. */
	FString GetPerkDescription(const FFormKey& Perk) const;
	/**
	 * Set by the game module: the scripts' player (the host) is a character it owns, and so are its level and perks.
	 * Each is asked about one player (PlayerRef: the player scripts act for; a friend's reference: theirs).
	 * GetPlayerPerks fills the set (false: no player yet); ChangePlayerPerk adds or removes one (AddPerk / RemovePerk on
	 * the player); RewardPlayerXP gives experience (Game.RewardPlayerXP: every player).
	 */
	TFunction<bool(const FFormKey& Player, TSet<FFormKey>& Out)> GetPlayerPerks;
	/** Perks mods' own F4SE plugins (done engine-side) give the player while they're installed (not saved with them). */
	TSet<FFormKey> PluginPlayerPerks;
	TFunction<void(const FFormKey& Player, const FFormKey& Perk, bool bAdd)> ChangePlayerPerk;
	TFunction<int32(const FFormKey& Player)> GetPlayerLevel;
	/** A loaded actor's level (0: not loaded: its base's is used). */
	TFunction<int32(const FFormKey& Reference)> GetActorLevel;
	/** The level a placed reference's leveled contents (a container's) roll at: its encounter zone's (0: unknown, the lowest). */
	TFunction<int32(const FFormKey& Reference, const FFormKey& Cell)> GetContentsLevel;
	TFunction<void(int32 Amount)> RewardPlayerXP;
	/**
	 * The player's standing with a crime faction (Faction.GetCrimeGold, ModCrimeGold, SetPlayerEnemy...): the game's,
	 * kept per player (the host's for scripts). Kind: 0 all crime gold, 1 non-violent, 2 violent.
	 */
	TFunction<int32(const FFormKey& Faction, int32 Kind)> GetPlayerCrimeGold;
	TFunction<void(const FFormKey& Faction, int32 Gold, int32 Kind, bool bAdd)> SetPlayerCrimeGold;
	TFunction<bool(const FFormKey& Faction)> IsPlayerEnemy;
	TFunction<void(const FFormKey& Faction, bool bEnemy)> SetPlayerEnemy;
	/** A reference's rank in a faction: the scripts' (AddToFaction...), else its base's SNAM; -2 if not a member. */
	int32 GetFactionRank(const FFormKey& Reference, const FFormKey& Faction);
	/** An actor died (or came back: bDead false): the dead set, and OnDying / OnDeath with the killer (null: none). */
	void SetActorDead(const FFormKey& Reference, bool bDead, const FFormKey& Killer = FFormKey(), bool bEvents = true);
	/** OnCombatStateChanged (0 not in combat, 1 in combat, 2 searching) to the actor's scripts. */
	void NotifyCombatState(const FFormKey& Reference, const FFormKey& Target, int32 CombatState);
	/** OnHit to the scripts that asked (RegisterForHitEvent) about Target: (target, aggressor, weapon...). */
	void NotifyHit(const FFormKey& Target, const FFormKey& Aggressor, const FFormKey& Weapon);
	/** Set by the game module: a script killed an actor (Kill; the killer may be null). */
	TFunction<void(const FFormKey& Actor, const FFormKey& Killer)> OnKillActor;
	/** Set by the game module: a script started combat (Target set) or stopped it (null). */
	TFunction<void(const FFormKey& Actor, const FFormKey& Target)> OnStartCombat;
	/** Set by the game module: an actor's combat state (0 none, 1 in combat, 2 searching) and target. */
	TFunction<int32(const FFormKey& Actor, FFormKey* OutTarget)> CombatStateOf;
	/** Everyone in combat with the actor: whom it fights and who fights it (GetAllCombatTargets). */
	TFunction<TArray<FFormKey>(const FFormKey& Actor)> CombatTargetsOf;
	/** Set by the game module: whether an actor is sneaking, and whether Observer has noticed it (always, if not). */
	TFunction<bool(const FFormKey& Actor)> IsSneakingOf;
	TFunction<bool(const FFormKey& Actor, const FFormKey& Observer)> IsDetectedByOf;
	/** Set by the game module: what scripts ask of a character ("WeaponDrawn", "Sprinting", "Running", "Talking", "Equipped" Arg item, "Hostile" Arg actor). */
	TFunction<bool(const FFormKey& Actor, FName Query, const FFormKey& Arg)> ActorQuery;
	/** Set by the game module: a character's vectors in game axes and units ("Velocity" units/s, "Forward" and "Up"
	 *  unit vectors, "Eye" a position, "Angle" its rotation in degrees x/y/z, "OnGround" X 1 or 0). False: no such character. */
	TFunction<bool(const FFormKey& Actor, FName What, FVector3f& Out)> ActorVector;
	/** Set by the game module: a script's push (Actor Velocity Framework), game units/s from Start to End over Seconds. */
	TFunction<void(const FFormKey& Actor, const FVector3f& Start, const FVector3f& End, float Seconds, bool bGravity)> PushActor;
	/** The reference a character actor stands for in scripts (none if it isn't one). */
	TFunction<FFormKey(const AActor* Actor)> ReferenceOfActor;
	/** A new reference of Base where At is, with its scripts (as PlaceAtMe): for the console. */
	FFormKey PlaceNewReference(const FFormKey& Base, const FFormKey& At) { return CreateReference(Base, At); }
	/** References scripts created (PlaceAtMe, PlaceActorAtMe) whose base is an actor (NPC_, LVLN), still enabled and not
	 *  deleted: reference -> base. The game module spawns their characters where they were put (GetMovedPlacement). */
	TArray<TPair<FFormKey, FFormKey>> GetCreatedActors() const;
	/** References scripts created whose base isn't an actor (PlaceAtMe of furniture, a prop, a flag), in the world now
	 *  (enabled, not deleted, not in a container, not a workshop build or a dropped item): reference, base, placement. */
	struct FCreatedObject { FFormKey Reference; FFormKey Base; FPlacement Placement; FFormKey Space; /** Interior cell, or worldspace. */ };
	TArray<FCreatedObject> GetCreatedObjects() const;
	/** References scripts made or moved that are in the world now (enabled, not deleted, not in a container): each with
	 *  its base and where it is (game units). A frame someone stepped out of, something placed at a marker. */
	void ForEachLooseReference(TFunctionRef<void(const FFormKey& Reference, const FFormKey& Base, const FPlacement& At)> Visit) const;
	/** A script-created actor's character was spawned (OnLoad) or removed (OnUnload). Others: nothing. */
	void NotifyCreatedActorLoaded(const FFormKey& Reference, bool bLoaded);
	/** A built thing got power or lost it (a wire, a generator): OnPowerOn(akPowerGenerator) / OnPowerOff. */
	void NotifyPower(const FFormKey& Reference, bool bPowered);
	/** A thing built or placed by a script came near a player (its 3D loaded) or went: OnLoad / OnUnload. */
	void NotifyObjectLoaded(const FFormKey& Reference, bool bLoaded);
	/** Puts a reference somewhere (as a script's SetPosition would, for one with no character yet). */
	void SetReferencePlacement(const FFormKey& Reference, const FPlacement& To);
	/** Set by the game module: a character's form ("EquippedWeapon", "Furniture"). */
	TFunction<FFormKey(const FFormKey& Actor, FName Query)> ActorForm;
	/** The player's favourites (FavoritesManager.GetFavorites). */
	TFunction<TArray<FFormKey>()> PlayerFavorites;
	/** Set by the game module: the acting player's favourites made these, slot by slot (null clears one; FavoritesManager.SetFavorites). */
	TFunction<void(const TArray<FFormKey>& Items)> SetPlayerFavorites;
	/** Whether what an actor wears or wields has Keyword, its mods' keywords included (Actor.WornHasKeyword). */
	TFunction<bool(const FFormKey& Actor, const FFormKey& Keyword)> ActorWornHasKeyword;
	/** Keywords of an item someone carries, its mods' included (that item's own HasKeyword, when it's carried as itself). */
	TFunction<TArray<FFormKey>(const FFormKey& Holder, const FFormKey& Item)> CarriedItemKeywords;
	/** Fits (or takes off) an object mod on an item someone carries, in place of the one at its attach point (the
	 *  item's own AttachMod / RemoveMod); false if Holder isn't someone who carries things. */
	TFunction<bool(const FFormKey& Holder, const FFormKey& Item, const FFormKey& Mod, bool bAttach)> CarriedItemMod;
	/** An actor's equipped weapon as it is (record, fitted mods, script edits); false if none (InstanceData). */
	TFunction<bool(const FFormKey& Actor, FFormKey& Weapon, struct FItemRecordInfo& Out)> HeldWeaponInfo;
	/** Perk.IsEligible: whether a character meets a perk rank's requirements (level, S.P.E.C.I.A.L., conditions). */
	TFunction<bool(const FFormKey& Actor, const FFormKey& Perk)> PerkEligible;
	/** Game.PassTime: the clock moves on (hours). */
	TFunction<void(float Hours)> PassGameHours;
	/** The world clock's hour (keeps counting past 24): what GetCurrentTime and the time-span conditions read. Unset: the
	 *  scripts' own clock (which follows the world's only by running at the same rate, not `gamehour` or the save's hour). */
	TFunction<float()> WorldGameHour;
	/** Moves the world clock (hours since the game began): scripts setting GameHour or GameDaysPassed. */
	TFunction<void(double Hours)> SetWorldGameHour;
	/** A global set by a script; the clock's globals move the world clock. */
	void SetGlobalValue(const FFormKey& Global, float Value);
	/** Game.AddPerkPoints: the player gets more to spend. */
	TFunction<void(int32 Points)> AddPlayerPerkPoints;
	/** The acting player's perk points left to spend (LevelUpMenuEx's GetPP). */
	TFunction<int32()> GetPlayerPerkPoints;
	/** Game.ShowAllMapMarkers: every placed map marker (all worldspaces). */
	TFunction<TArray<FFormKey>()> AllMapMarkers;
	/** Actor.PathToReference: the character walks there (pace 0 walk .. 1 run); OnDone(arrived). False: it can't set off. */
	TFunction<bool(const FFormKey& Actor, const FFormKey& Target, float Pace, TFunction<void(bool)> OnDone)> PathActorTo;
	/** Debug.EnableAI(false): every character but the players stands as it is. */
	bool IsGlobalAIOff() const { return bGlobalAIOff; }
	/** Set by the game module: scripts tell a character ("DrawWeapon", "UnequipAll", "SetOutfit" Arg outfit). */
	TFunction<void(const FFormKey& Actor, FName Command, const FFormKey& Arg)> ActorCommand;
	/**
	 * Set by the game module: SetAnimationVariable<Float|Int|Bool> on a character (Type 0 float, 1 int, 2 bool): into its
	 * behaviour graph on every machine. False: no such character (an object's graph, kept here, gets it instead).
	 */
	TFunction<bool(const FFormKey& Actor, FName Variable, uint8 Type, float Value)> SetActorGraphVariable;
	/** Set by the game module: a character's behaviour graph variable as it is now; unset if no character or no such variable. */
	TFunction<TOptional<float>(const FFormKey& Actor, FName Variable)> GetActorGraphVariable;
	/** The graph variables scripts set on a reference (kept in saves): name, type (0 float, 1 int, 2 bool), value. */
	void GetAnimationVariables(const FFormKey& Reference, TArray<TTuple<FName, uint8, float>>& Out) const;
	/** The race scripts gave an actor (Actor.SetRace; kept in saves); none: its own. */
	FFormKey GetScriptRace(const FFormKey& Actor) const;
	void SetScriptRace(const FFormKey& Actor, const FFormKey& Race);
	/** Set by the game module: scripts' weather (Weather null: release the override) and what it is now. */
	TFunction<void(const FFormKey& Weather, bool bInstant, bool bOverride)> SetWeather;
	TFunction<FFormKey()> GetWeather;
	/** The weather fading out and how far the new one has come (1: done). */
	TFunction<FFormKey()> GetOutgoingWeather;
	TFunction<float()> GetWeatherTransition;
	/** Game.ShakeCamera: the players' views shake (Strength 0..1, Seconds; 0: a moment). */
	TFunction<void(const FFormKey& Source, float Strength, float Seconds)> ShakeCamera;
	/** CreateDetectionEvent: Owner makes a noise at Where (sound level 0..100: silent, normal 50, loud 100). */
	TFunction<void(const FFormKey& Where, const FFormKey& Owner, int32 Level)> DetectionEvent;
	/** A faction's relation to another that scripts set (0 neutral, 1 enemy, 2 ally, 3 friend), -1 if none. */
	int32 GetFactionReactionOverride(const FFormKey& Faction, const FFormKey& Other) const;
	/** The player went somewhere else by a load door, fast travel or a script moving them (OnPlayerTeleport). */
	void NotifyPlayerTeleport();
	/** The host player's view changed (OnPlayerCameraState(aiOldState, aiNewState): 0 first person, 8 third person). */
	void NotifyCameraState(int32 OldState, int32 NewState);
	/** The player rests: the scripts' clock moves on Hours, with OnPlayerSleepStart/Stop or OnPlayerWaitStart/Stop
	 *  around it (bStart: the start event, with the end it's to be; else the stop, then the time passing first). */
	void NotifyPlayerRest(bool bStart, bool bSleep, double Hours, bool bInterrupted, const FFormKey& Bed);
	/** Names scripts (Form.SetName) or the player (Rename Anything's setname) gave forms and references: empty
	 *  takes the name back off. Kept in the save; the game state shows them to everyone. */
	void SetGivenName(const FFormKey& Form, const FString& Name);
	FString GetGivenName(const FFormKey& Form) const;
	const TMap<FFormKey, FString>& GetGivenNames() const;
	/** Baka Wait Anywhere's BakaWaitAnywhere.Wait() (its hotkey): the game asks for the wait menu. */
	TFunction<void()> WaitAnywhere;
	/** Baka Fullscreen Pip-Boy's BakaFullscreenPipboy.ToggleQuickBoy() (its hotkey): full screen and the wrist swap. */
	TFunction<void()> ToggleQuickBoy;
	/** The cell a reference is in now: a character's under where it stands (the player has no record), else its record's. */
	FFormKey CurrentCellOf(const FFormKey& Reference);
	/** Debug: a reference's cell, worldspace and location chain as scripts see them (GetParentCell, GetCurrentLocation). */
	FString DescribeWhere(const FFormKey& Reference);
	// The scripts' distance watches, each with how far apart its two references are now (debugging).
	TArray<FString> DescribeDistanceWatches();
	/**
	 * What scripts changed on an NPC's look and clothes that its records don't have (ChangeHeadPart, SetOutfit), for the
	 * game module to apply when the character loads. ApplyScriptLook: true if it changed Look. ScriptOutfitOf: null if none.
	 */
	bool ApplyScriptLook(const FFormKey& Reference, struct FCEAppearance& Look) const;
	FFormKey ScriptOutfitOf(const FFormKey& Reference) const;
	/** The animation flavor scripts gave an actor (ChangeAnimFlavor); null if none. */
	FFormKey AnimFlavorOf(const FFormKey& Reference) const;
	/** The outfit Fallout 4 Outfit System shows on a character (by its saved choice) put on its look; true if it changed. */
	bool ApplyShownOutfit(const FFormKey& Reference, struct FCEAppearance& Look) const;
	/** Puts a head part (HDPT) on a look in place of the one of its kind, or takes it off; false if nothing changed. */
	bool ChangeHeadPartOf(struct FCEAppearance& Look, const FFormKey& Part, bool bRemove) const;
	/** The (host) player pressed or let go of a key (CEWorld::ScanCodeOf): OnKeyDown/Up and OnControlDown/Up to the scripts registered. */
	void OnPlayerKey(int32 ScanCode, bool bDown);
	/** The (host) player's Pip-Boy light went on or off (Garden of Eden's OnPipBoyLightChange). */
	void NotifyPipboyLight(bool bOn);
	/** Garden of Eden events: Handler (a global function) on each script registered for Event. */
	/** Garden of Eden's events: Handler (a global function) on each script registered for Event; Subject: the actor or
	 *  reference the event is about, for scripts that registered for one only (null: any). */
	void SendGoEEvent(FName Event, FName Handler, const TArray<CEScript::FScriptValue>& Args, const FFormKey& Subject = FFormKey());
	/** Papyrus Common Library's System:Events: something happened (the forms, numbers and text each event takes are
	 *  listed with it in CEPclEvents.cpp). Cheap when no script listens. */
	void NotifyPclEvent(EPclEvent Event, const FFormKey& A, const FFormKey& B = FFormKey(), const FFormKey& C = FFormKey(), int32 I1 = 0, int32 I2 = 0, const FString& Text = FString());
	bool HasPclListeners(const TCHAR* Event);
	/** The player got perk points (levelling, Game.AddPerkPoints): Garden of Eden's OnPerkPointIncrease. */
	void NotifyPerkPointsGained(int32 Points);

	/** Sends an F4SE external event to its listeners (RegisterForExternalEvent). */
	void SendExternalEvent(const FString& Event, const TArray<CEScript::FScriptValue>& Args);

	/**
	 * Surveys every script in the load order: the natives they declare, how often each is called, which are
	 * implemented. Writes the report to Path; returns its summary lines.
	 */
	FString SurveyNatives(const FString& Path);
	/** Every quest's alias fill methods, alias fields and flags, and the condition functions quests use; to Path. */
	/**
	 * Quest sweep (questsweep): every quest of a plugin started in turn (one each half second), its errors and missing
	 * natives caught from the log while it runs, then stopped; a report of which wouldn't start (and why), which threw
	 * errors and which had aliases that couldn't be worked out. For a throwaway session: it changes the world.
	 */
	void StartQuestSweep(const FString& Plugin, int32 First, int32 Count, const FString& ReportPath);
	void TickQuestSweep();
	TSharedPtr<struct FCEQuestSweep> QuestSweep;
	FString SurveyQuests(const FString& Path);
	/** Every condition in the load order (dialogue, packages, scenes, quests, perks, idles, recipes, effects, terminals,
	 *  messages) by function: how often each is used, and whether it's answered here (by Body for a character, then the
	 *  scripts' conditions) for a sample of its uses on Subject. Written to Path; returns the summary. */
	FString SurveyConditions(const FString& Path, const FFormKey& Subject, TFunction<TOptional<float>(const FCondition&)> Body);
	/** The mod audit (CEModAudit.cpp): per plugin in load order, written to Path; Only filters by plugin name. Returns the summary. */
	FString AuditMods(const FString& Path, const FString& Only);
	/** Natives called this session without an implementation, with call counts, most first. */
	FString DescribeMissingNatives() const;

	/**
	 * Saving (CEScriptSave.cpp): everything scripts changed (quests, globals, values, enabled references, containers...)
	 * and the scripts themselves (variables, states, waiting stacks, timers, registrations). Empty if scripts aren't up.
	 */
	TArray<uint8> SaveState(FString* OutSummary = nullptr);
	/** Replaces the scripts' state with a saved one; before any cell loads (the start-game quests don't run again). */
	bool LoadState(const TArray<uint8>& Bytes, FString& OutError);
	/** The player's reference (PlayerRef): the host's character. */
	static FFormKey PlayerReference();
	/**
	 * Players in scripts (multiplayer): the host is PlayerRef; each other player has a reference of its own
	 * ("<player>", their id). Scripts a player sets going (activating, entering a trigger, talking, a timer they started)
	 * run for that player: Game.GetPlayer() and PlayerRef mean them there (the VM's acting context = their id).
	 */
	static FFormKey PlayerReferenceFor(uint32 PlayerId);
	static bool IsPlayerReference(const FFormKey& Reference);
	/** The id a player reference stands for (0: the host, or not a player). */
	static uint32 PlayerIdOf(const FFormKey& Reference);
	/** The player the running script acts for (PlayerRef outside scripts, or scripts the host's world set going). */
	FFormKey ActingPlayer() const;
	TArray<FSoundCategoryControl> SoundCategoryControls;
	uint32 SoundCategoryRevision = 0;
	/** While alive, scripts started outside scripts run for this player (an event the game sends on their behalf). */
	struct CEWORLD_API FScopedActingPlayer
	{
		UCEScriptSubsystem* Scripts; uint64 Was = 0;
		FScopedActingPlayer(UCEScriptSubsystem* InScripts, const FFormKey& Player);
		~FScopedActingPlayer();
	};
	/** A radio's state as scripts left it (SetRadioOn, MakeRadioReceiver), else bDefault (its RADR starts active). */
	bool IsRadioOn(const FFormKey& Reference, bool bDefault) const;
	/** A radio's frequency as scripts set it (SetRadioFrequency), else Default. */
	float RadioFrequencyOf(const FFormKey& Reference, float Default) const;
	/** What scripts set on references that clients need to present them (activation blocks, placed radios), as the host
	 *  has it: read on the host, set on clients (whose scripts don't run). */
	struct FHostReferenceState
	{
		TSet<FFormKey> Blocked, BlockedHidden, RadioOn, RadioOff;
		TMap<FFormKey, float> RadioFrequency;
		/** Scripts' own words for activating references (SetActivateTextOverride). */
		TMap<FFormKey, FString> ActivateText;
	};
	FHostReferenceState GetHostReferenceState() const;
	void SetHostReferenceState(FHostReferenceState&& From);
	/** The host player's Pip-Boy radio, kept in saves ("on frequency"; empty: never set). */
	void SetPlayerRadioSaved(bool bOn, float Frequency);
	bool GetPlayerRadioSaved(bool& bOn, float& Frequency) const;
	/** Radio lines (scene radio actions) go out through this: the line, its transmitter and the station's quest. */
	TFunction<void(const FCESpokenLine& Line, const FFormKey& Quest, bool bMusic)> BroadcastLine;
	/** The game module put the (host) player's saved character back (inventory and all): OnPlayerLoadGame can go out. */
	void OnPlayerCharacterRestored() { bPlayerCharacterRestored = true; }
	/** For tests and the console: runs scripts until idle. */
	void Flush();
	CEScript::FScriptVM* GetVM() const { return VM.Get(); }

private:
	uint32 FactionGeneration = 0;
	uint32 ItemModsRevision = 1;
	TSet<FFormKey> BrokenLights;
	void SetEnabledImpl(const FFormKey& Reference, bool bEnabled, bool bHere);
	bool EnsureVM();
	TSharedRef<CEScript::FScriptGameObject> GetObject(const FFormKey& Form);
	FName NativeClassOf(const FFormKey& Form) const;
	CEScript::FScriptValue ToValue(const FScriptPropertyValue& V, FName Type);
	void BindReference(const FFormKey& Reference);
	void RegisterGameNatives();
	/** LooksMenu's natives (Overlays, BodyGen), on the characters' appearance; see CELooksMenuNatives.cpp. */
	void RegisterLooksMenuNatives();
	/** High Heels System's natives (HHS); see CEHighHeelsNatives.cpp. */
	void RegisterBakaPasNatives();
	void RegisterHighHeelsNatives();
	/** NAF's natives (NAF, NAFBridge, NAF_Utils) on the engine's NAF scenes; see CENafNatives.cpp. */
	void RegisterNafNatives();
	void TickNaf();
	/** A NAF scene event for the scripts registered for it (its name comes from NAF's own script, asked once). */
	void SendNafEvent(int32 Kind, TFunction<TArray<CEScript::FScriptValue>()> Args);
	FCENafScenes NafScenes;
	FRandomStream NafRandom{ 0x4E4146 };
	/** NAF's event names (SceneStartEvent()...), as its script gives them; asked for once. */
	TArray<FString> NafEventNames;
	bool bNafEventNamesAsked = false;
	TArray<TPair<int32, TFunction<TArray<CEScript::FScriptValue>()>>> NafPendingEvents;
	TSet<FFormKey> NafUnusable;
	bool bNafRescalerDisabled = false;
	/** Forms, globals, form lists, game settings, messages, F4SE and its plugins' natives (CEFormNatives.cpp). */
	void RegisterFormNatives();
	/** Combat: StartCombat, IsInCombat, hit events (CECombatNatives.cpp). */
	void RegisterCombatNatives();
	void RegisterSceneNatives();
	void TickScenes();
	FFormKey SceneActor(const struct FCESceneRun& Run, int32 Alias) const;
	void EndScene(const TSharedPtr<struct FCESceneRun>& Run);
	bool IsSceneActionComplete(const FFormKey& Scene, int32 ActionIndex) const;
	void RunSceneFragment(struct FCESceneRun& Run, int32 Which);
	void RunPhaseFragment(struct FCESceneRun& Run, int32 Phase, int32 Which);
	void EnterPhase(const TSharedPtr<struct FCESceneRun>& Run, int32 Phase);
	void StartAction(const TSharedPtr<struct FCESceneRun>& Run, int32 Index);
	/** bUnknownHolds: a condition this engine can't evaluate counts as holding (scenes) or not (greetings: a line for a
	 *  situation we can't see is worse than another). Target: who the line is said to (conditions run on the target);
	 *  unset, those conditions are unknown. */
	FFormKey PickInfo(const FFormKey& Topic, const FFormKey& Speaker, const FFormKey& Quest, bool bUnknownHolds = true,
		const FFormKey& Target = FFormKey());
	const struct FDialogueInfo* DialogueInfo(const FFormKey& Info);
	/** A line can be said now: not said once already (or too lately), its and its group's conditions holding. */
	bool InfoHolds(const FFormKey& Info, const FFormKey& Speaker, const FFormKey& Quest, bool bUnknownHolds = true, const FFormKey& Target = FFormKey());
	/** Extended Dialogue Interface: its keyword on the scene, and XDI.dll there. */
	bool IsXdiScene(const struct FSceneRecord& Scene) const;
	/** XDI: the first line that holds in a topic's rows [Row, RowEnd) (RowEnd < 0: to the end). */
	FFormKey PickRowInfo(const FFormKey& Topic, int32 Row, int32 RowEnd, const FFormKey& Speaker, const FFormKey& Quest);
	void StartXdiChoices(const TSharedPtr<struct FCESceneRun>& Run, int32 Index, const FFormKey& Actor, TFunction<void()> Done);
	static int32 ScenePhaseIndex(const struct FSceneRecord& Scene, const FString& Name);
	/** A line's scene link (TSCE, its phase by name): into the scene if it's running, else starting it there. */
	void FollowSceneLink(const FFormKey& Scene, const FString& PhaseName);
	FString InfoText(const FFormKey& Info, const struct FRecordText& Text) const;
	FString InfoPrompt(const FFormKey& Info);
	/** Its voice type (VTCK): an actor's, through its levelled list and template to the one it came out as. */
	FFormKey VoiceTypeFormOf(const FFormKey& Speaker);
	FString VoiceTypeOf(const FFormKey& Speaker);
	float VoiceSeconds(const FString& Path, const FString& Text) const;
	void SayInfo(const FFormKey& Speaker, const FFormKey& Info, const FFormKey& Quest, bool bSilent, TFunction<void()> OnDone);
	/** A scene radio action's own sound (a station's song): on air from the speaker for its length, then OnDone. */
	void BroadcastSound(const FFormKey& Speaker, const FFormKey& Sound, const FFormKey& Quest, TFunction<void()> OnDone);
	bool SceneActorsReady(const struct FCESceneRun& Run, FString* OutMissing = nullptr) const;
	void BeginScene(const TSharedPtr<struct FCESceneRun>& Run);
	/** Scenes running or waiting for their actors, with the phase each is at (for saves). */
	TArray<TPair<FFormKey, int32>> RunningScenes() const;
	/** A saved scene going on where it was: at its phase, without its begin and phase-start fragments run again. */
	bool ResumeScene(const FFormKey& Scene, int32 Phase);
	bool bStartingResumed = false;
	/** The player's location as last seen: a change sends OnLocationChange (old, new). */
	FFormKey LastPlayerLocation;
	bool bPlayerLocationKnown = false;
	double NextLocationCheck = 0.0;
	void TickPlayerLocation();
	void OnQuestStartedForScenes(const FFormKey& Quest, bool bStarted);
	/** Actors a script moved to another cell (MoveTo): where they are now (until the game is saved and loaded). */
	TMap<FFormKey, FFormKey> MovedCells;
	/** References a script moved outside, into a worldspace other than their record's (a start mod's marker): -> world. */
	TMap<FFormKey, FFormKey> MovedWorlds;
	uint64 MovieStack = 0;
	double MovieStartedAt = -1.0;
	bool bInPlayBink = false;
	/** Game.SetInChargen (saving and waiting off): character creation at the mirror. */
	bool bInCharGen = false;
	int32 RaceMenuMode = 0;
	/** References scripts enabled, disabled or moved during character creation. */
	TSet<FFormKey> CharGenTouched;
	/** How the actors round the player stood for each sex (0 male, 1 female) when the player last left it. */
	struct FCharGenActor { bool bDisabled = false; bool bPlaced = false; FPlacement At; };
	TMap<FFormKey, FCharGenActor> CharGenSides[2];
	TMap<FFormKey, TSharedPtr<struct FCESceneRun>> SceneRuns;
	/** Lines being said: who, how long until heard out, and what says the next when it's over (a skip calls it
	 *  early). The time counts real seconds, as the voice plays: a frame longer than the world lets game time step
	 *  (a hitch) would otherwise leave the scene behind its own voice. */
	struct FActiveLine
	{
		FFormKey Speaker;
		float Remaining = 0.f;
		/** The frame it began: that frame's time had passed before it was said. */
		uint64 Frame = 0;
		TWeakPtr<TFunction<void()>> Next;
	};
	TMap<int32, FActiveLine> ActiveLines;
	void TickLines();
	/** Actors greeting the player (talked to, or force-greeting): a conversation until what they say is said. */
	TMap<FFormKey, int32> Greeting;
	/** The target of the dialogue line whose conditions are being tested (PickInfo), for conditions run on the target. */
	FFormKey ConditionTarget;
	/** Speech challenges' results (INFO INCC): by the speaker the player challenged (and the player), 1 passed 0 failed. */
	TMap<FFormKey, int32> SpeechChallengeResults;
	TOptional<TArray<FFormKey>> ConditionItemKeywords;
	/** The player says Info to Speaker: a speech challenge on it is rolled (charisma against its difficulty) and kept. */
	void RollSpeechChallenge(const FFormKey& Info, const FFormKey& Speaker);
	int32 NextLineId = 1;
	TMap<FFormKey, TSharedPtr<struct FDialogueInfo>> DialogueInfos;
	TMap<FFormKey, FName> DialogueInfoPlugins;
	/** Greeting topics (topic, its quest), highest priority first; read on the first greeting. */
	TArray<TPair<FFormKey, FFormKey>> GreetingTopics;
	/** Topics (topic, quest) by subtype, best first, for SayBark. */
	TMap<uint32, TArray<TPair<FFormKey, FFormKey>>> BarkTopics;
	bool bBarksIndexed = false;
	bool bGreetingsIndexed = false;
	/** A line's voice file by its file name ("0001f0f9_1.fuz"), whatever voice type folder it's in, per plugin (built on first use). */
	TMap<FName, TMap<FString, FString>> VoiceFilesByName;
	FString FindVoiceFileAnyType(const FFormKey& Info, int32 Response);
	bool bQuestScenesIndexed = false;
	TMap<FFormKey, TArray<TPair<FFormKey, uint32>>> QuestScenes;
	/** Sound, SoundCategory, MusicType. */
	void RegisterSoundNatives();
	/** Reference -> shader -> world time it ends (< 0: until stopped). */
	TMap<FFormKey, TMap<FFormKey, double>> EffectShaders;
	TMap<FFormKey, TMap<FFormKey, double>> ArtObjects;
	/** References known to be actors (or not), for GetScriptObjectLooks. */
	mutable TMap<FFormKey, bool> ActorReferenceCache;
	/** Quests, aliases, scenes (CEQuestNatives.cpp). */
	void RegisterQuestNatives();
	void RegisterStoryNatives();
	/** Runs a story manager event through the tree: true if it started a quest. */
	bool SendStoryEvent(const struct FCEStoryEvent& Event);
	bool RunStoryNode(const FFormKey& Node);
	/** Whether the quest's required aliases filled from the event being run could be (each a reference of the event's
	 *  that matches its conditions, different ones unless they allow reuse). */
	bool EventAliasesCanFill(const struct FQuestRecord& Record, const FFormKey& Quest);
	void BuildStoryTree();
	/** A reference's location as the game has it: its cell's (XLCN), else for an exterior the location whose cells
	 *  (LCEC) hold its grid cell, else its worldspace's. A location is its own. */
	FFormKey ReferenceLocation(const FFormKey& Reference);
	/** GetEventData (576) on the event being run. Unset: no event, or a test not known here. */
	TOptional<float> StoryEventCondition(const struct FCondition& C, const FFormKey& Quest);
	/** The event a story manager run is starting quests for (their event aliases fill from it). */
	const struct FCEStoryEvent* StoryEvent = nullptr;
	/** Where the references asked about are, while a story event runs (its conditions ask often). */
	TMap<FFormKey, FFormKey> StoryEventLocations;
	/** References and actors: values, keywords, inventory, factions, placement (CEReferenceNatives.cpp). */
	void RegisterReferenceNatives();
	/** The players: input enable layers, menus, camera, idles, image space effects (CEPlayerNatives.cpp). */
	void RegisterPlayerNatives();
	void RegisterMoreNatives();
	void RegisterQuestFlowNatives();
	/** Characters inside each trigger now (GetTriggerObjectCount), as overlaps begin and end. */
	TMap<FFormKey, TSet<FFormKey>> TriggerOccupants;
	/** How many of Component an item is (1: the component itself; a misc item's CVPA count). */
	int32 ComponentsIn(const FFormKey& Item, const FFormKey& Component);
	/** Script-extender libraries' functions (CELibraryNatives.cpp): Papyrus Common Library, Garden of Eden, Lighthouse. */
	void RegisterLibraryNatives();
	void RegisterPclNatives();
	void RegisterPclValueNatives();
	void RegisterPclGameNatives();
	/** Workshop Framework's power grid DLLs (WSFWIdentifier, PowerGridTools) and F4SE's power grid functions. */
	void RegisterPowerGridNatives();
	void RegisterScriptRunnerNatives();
	/** Vanilla, LL_FourPlay, Lighthouse and F4SE UI functions the AAF mods use (CEExtraNatives.cpp). */
	void RegisterExtraNatives();
	/** Mods' own F4SE plugins behind their Flash menus (Fast AddItem Menu...), done here (CEModMenuNatives.cpp). */
	void RegisterModMenuNatives();
	/** Commonwealth Home Shopping's plugin (CEChsNatives.cpp). */
	void RegisterChsNatives();
	/** Custom Magazine Gacha Shop's minigame natives (AddUniqueManga.dll): CEGachaNatives.cpp. */
	void RegisterGachaNatives();
	/** SAF's natives (SAF.dll; the Screen Archer Menu's skeletal adjustments); see CESafNatives.cpp. */
	void RegisterSafNatives();
	/** F4SE's form extras and SUP F4SE's helpers (CEF4seFormNatives.cpp). */
	void RegisterF4seFormNatives();
	bool bGlobalAIOff = false;
	void RegisterApiNatives();
	bool LoadSafFile(const FString& Name, const TCHAR* Folder, FString& OutName, TArray<TPair<FString, struct FCESafTransform>>& OutNodes) const;
	int32 AddSafAdjustment(const FFormKey& Reference, struct FCESafAdjustment Adjustment);
	struct FCEModMenuState& ModMenuState();
	TSharedPtr<struct FCEModMenuState> ModMenus;
	void RegisterMagicNatives();
	/** Indexes the persistent references once (by base, by what they link to). */
	void EnsurePersistentIndex();
	void TickMagic(float DeltaTime);
	struct FActiveEffect
	{
		int32 Id = 0;
		FFormKey Target, Caster, Spell, Effect;
		/** Which of the spell's effect items it is (one spell can list the same effect several times, each with its own
		 *  conditions: Sunlight Alignment Tweak's dawn and dusk per worldspace). */
		int32 Item = 0;
		uint32 Archetype = 0, Flags = 0;
		FFormKey Value, SecondValue;
		float SecondWeight = 0.f;
		float Magnitude = 0.f, Duration = 0.f, Elapsed = 0.f, Applied = 0.f;
		/** Lasts until dispelled (an ability). */
		bool bConstant = false;
		bool bFire = false;
		/** Its image space modifier, shown while it's on the player. */
		FFormKey ImageSpaceModifier;
		/** Its hit shader (a glow on the one it's on, while it lasts), and a cloak's spell and when it next casts it. */
		FFormKey HitShader, CloakSpell, HitArt;
		float CloakIn = 0.f;
		/** The perk it gives the one it's on while it lasts (its effect's DATA perk). */
		FFormKey Perk;
		TSharedPtr<CEScript::FScriptGameObject> Object;
	};
	TArray<FActiveEffect> ActiveEffects;
	/** Constant spells held (abilities, worn enchantments): their effects' conditions are looked at again every second,
	 *  each effect starting and ending as they come and go (as the game's do). */
	struct FHeldSpell { FFormKey Spell, Caster; float Scale = 1.f; bool bForceConstant = false; };
	TMap<FFormKey, TArray<FHeldSpell>> HeldSpells;
	/** Spells whose effects have conditions (worth looking at again), by spell. */
	TMap<FFormKey, bool> SpellConditional;
	/** The abilities the player's perks give (PRKE type 1), as last put on; and each perk's abilities. */
	TSet<FFormKey> PlayerPerkAbilities;
	TMap<FFormKey, TArray<FFormKey>> PerkAbilityCache;
	float HeldCheckIn = 0.f;
	void RecheckHeldSpells();
	void SyncPlayerPerkAbilities();
	/** Quest aliases' spells (ALSP) on the references they hold, off again when the alias lets go or its quest stops. */
	TMap<FFormKey, FConveyorBelt> ConveyorBelts;
	TMap<FFormKey, TSet<FFormKey>> AliasSpellsGiven;
	void SyncAliasSpells();
	/** Perks the magic effects on an actor give it (Beast Master's taming perk comes by an ability). */
	void AddEffectPerks(const FFormKey& Actor, TSet<FFormKey>& Out) const;
	TArray<FActiveImageSpaceModifier> ImageSpaceModifiers;
	TMap<FFormKey, TSharedPtr<const struct FImageSpaceModifier>> ImageSpaceModifierRecords;
	const struct FImageSpaceModifier* ImageSpaceModifierRecord(const FFormKey& Form);
	/** The modifier ApplyCrossFade last put on (RemoveCrossFade takes it off). */
	/** Per player (null key: the host's) the modifier cross-faded to last. */
	TMap<FFormKey, FFormKey> CrossFadeModifiers;
	FFormKey ViewingPlayer;
	int32 NextEffectId = 1;
	/** Health effects change, gathered (target, caster) and given to the game twice a second (not every frame). */
	TMap<TPair<FFormKey, FFormKey>, float> PendingHealth;
	float HealthFlushIn = 0.f;
	void FlushEffectHealth();
	/** RegisterForMagicEffectApplyEvent: target, and the effect (or formlist) it waits for. */
	struct FMagicListener { FFormKey Target, Effect; TWeakPtr<CEScript::FScriptInstance> Listener; };
	TArray<FMagicListener> MagicListeners;
	void StartEffect(FActiveEffect& E);
	void EndEffect(FActiveEffect& E);
	/** An effect's value change on its target (Delta added; health through the game). */
	void ChangeEffectValue(const FActiveEffect& E, const FFormKey& Value, float Delta);
	FActiveEffect* EffectOfInstance(const TSharedPtr<CEScript::FScriptInstance>& Instance);
	/** Menus open for the player now (lower case), from OnMenuOpenClose: UI.IsMenuOpen. */
	TSet<FString> OpenMenus;
	/** Custom menus mods registered (lower-case name). */
	TMap<FString, FCustomMenu> CustomMenus;
	/** A reference's keywords as scripts see them (record, base, scripts' changes); set by the reference natives. */
	TFunction<bool(const FFormKey& Reference, const FFormKey& Keyword)> ReferenceKeywordCheck;
	bool ReferenceHasKeyword(const FFormKey& Reference, const FFormKey& Keyword) const { return ReferenceKeywordCheck && ReferenceKeywordCheck(Reference, Keyword); }
	/** Papyrus Common Library: strings scripts added, changed (a value) or removed (unset) over the game's translations. */
	TMap<FString, TOptional<FString>> PclTranslationEdits;
	/** PCL's function and command runners (PCL/Functions/*.ini, PCL/Commands/*.txt): run once the game is up. */
	bool bPclStartupPending = true;
	bool bPclFromSave = false;
	float PclStartupWait = 0.f;
	void RunPclStartup();
	/** Papyrus Script Runner's OnGameStart (the first game this session) / OnGameLoad (after a save). */
	void RunScriptRunnerStartup(bool bFromSave);
	/** The console's selected reference: one a script picked (Papyrus Script Runner), else the crosshair's. */
	FFormKey ConsoleSelectedReference() const;
	FFormKey ConsoleSelected;
	void TickMoreNatives(float DeltaTime);
	/** Script objects registered for a game event (RegisterForPlayerTeleport...), by registration name. */
	TMap<FName, TArray<TWeakPtr<CEScript::FScriptInstance>>> GameEventListeners;
	/** Script objects made without a form (Papyrus Common Library's ScriptObject.Create): kept while the game runs. */
	TArray<TSharedPtr<CEScript::FScriptGameObject>> FreeScriptObjects;
	// Papyrus Common Library events (CEPclEvents.cpp).
	TSharedPtr<FPclEventTable> PclEventTable;
	TMap<int32, double> PclKeyDownAt;
	FFormKey PclLastCrosshair, PclLastCell;
	TSet<FString> PclOpenMenus;
	FPclEventTable& PclEvents();
	void SavePclEvents();
	bool PclEntryMatches(const FString& Entry, const FPclEventField& Field) const;
	void SendPclEvent(const TCHAR* Event, TConstArrayView<FPclEventField> Fields, TFunctionRef<void(CEScript::FScriptValue& Args)> Fill, int32 Flags = 0);
	void CallPclReceiver(const FPclRegistration& R, TArray<CEScript::FScriptValue> Args);
	FPclEventField PclRef(const FFormKey& Reference) const;
	void PclSetRef(CEScript::FScriptValue& Args, const TCHAR* BaseMember, const TCHAR* RefMember, const FFormKey& Reference, const TCHAR* RefType = TEXT("ObjectReference"));
	void PclSet(CEScript::FScriptValue& Args, const TCHAR* Member, CEScript::FScriptValue Value);
	void RegisterPclEventNatives();
	void RegisterPclNetImmerseNatives();
	void RegisterPclDataNatives();
	/** Garden of Eden (CEGoe*.cpp). */
	void RegisterGoeFieldNatives();
	void RegisterGoeInventoryNatives();
	void RegisterGoeUtilityNatives();
	void RegisterGoeActorNatives();
	void RegisterGoeReferenceNatives();
	void RegisterGoeQuestNatives();
	void RegisterGoeFormNatives();
	/** A holder's items in the engine's order (GoE's item indexes), and how many of one it has. */
	TArray<FFormKey> GoeItems(const FFormKey& Holder);
	int32 GoeItemCount(const FFormKey& Holder, const FFormKey& Item);
	/** Calls a registered native as a script would (Self the object it's called on). Latent natives don't wait. */
	CEScript::FScriptValue CallNativeOn(FName Class, FName Function, const CEScript::FScriptValue& Self, TArray<CEScript::FScriptValue> Args);
	bool PclReceiverIs(const CEScript::FScriptValue& Receiver, const FPclRegistration& R);
	bool PclAnyRegistration(TFunctionRef<bool(const FPclRegistration&)> Which, bool bRemove);
	static FString PclRegistrationScript(const FPclRegistration& R);
	/** A reference's model as PCL's NetImmerse functions see it (CEPclNetImmerse.cpp), read once per file. */
	TSharedPtr<const struct FNifMesh> PclModelOf(const FFormKey& Reference);
	TMap<FString, TSharedPtr<const struct FNifMesh>> PclModels;
	void TickPclEvents();
	void SendGameEvent(FName Registration, FName Event, const TArray<CEScript::FScriptValue>& Args);
	/** RegisterForDistanceLessThanEvent / GreaterThan: one-shot, checked a few times a second. */
	// One end of a distance watch: a reference, or a reference alias (Papyrus takes either; the alias is looked up at
	// each check and handed back as itself in the event).
	struct FWatchEnd
	{
		FFormKey Ref, Quest; int32 Alias = INDEX_NONE; CEScript::FScriptValue Value;
		bool operator==(const FWatchEnd& O) const { return Ref == O.Ref && Quest == O.Quest && Alias == O.Alias; }
	};
	struct FDistanceWatch { TWeakPtr<CEScript::FScriptInstance> Listener; FWatchEnd A, B; float Distance = 0.f; bool bLess = true; };
	FWatchEnd WatchEndOf(const CEScript::FNativeCall& Call, int32 Index) const;
	FFormKey WatchRef(const FWatchEnd& End) const;
	TArray<FDistanceWatch> DistanceWatches;
	/** SnapIntoInteraction calls whose actor or furniture wasn't there yet (both still loading where a script just
	 *  moved them): tried again until they take, for a while. */
	struct FPendingSnap { FFormKey Actor, Furniture; float SecondsLeft = 20.f; };
	TArray<FPendingSnap> PendingSnaps;
	float DistanceClock = 0.f;
	/** RegisterForDetectionLOSGain / Lost and RegisterForDirectLOSGain / Lost: one-shot, sent (OnGainLOS, OnLostLOS)
	 *  as soon as the viewer sees (or no longer sees) the target, at once if it already does. */
	struct FLosWatch { TWeakPtr<CEScript::FScriptInstance> Listener; FFormKey Viewer, Target; bool bGain = true; bool bDetection = true; };
	TArray<FLosWatch> LosWatches;
	/** Whether Viewer sees Target now: Detection also needs Target in front of it (or close by). */
	bool HasLineOfSight(const FFormKey& Viewer, const FFormKey& Target, bool bDetection) const;
	/** RegisterForTrackedStatsEvent(stat, threshold). */
	struct FStatWatch { TWeakPtr<CEScript::FScriptInstance> Listener; FString Stat; int32 Threshold = 0; };
	TArray<FStatWatch> StatWatches;
	/** F4SE RegisterForFurnitureEvent: who hears OnFurnitureEvent, about which actors / furniture (empty: all). */
	struct FFurnitureWatch { TWeakPtr<CEScript::FScriptInstance> Listener; TArray<FFormKey> Filter; };
	TArray<FFurnitureWatch> FurnitureWatches;
	/** RegisterForKey (scan code) / RegisterForControl (control name, lower-cased). */
	TMap<int32, TArray<TWeakPtr<CEScript::FScriptInstance>>> KeyListeners;
	TMap<FString, TArray<TWeakPtr<CEScript::FScriptInstance>>> ControlListeners;
	/** When each key went down (for OnKeyUp's held time). */
	TMap<int32, double> KeysDown;
	// MCM hotkeys (CEMcm.cpp)
	void McmLoadHotkeys();
	void McmSaveHotkeys();
	void McmHotkeyKey(int32 Code, bool bDown, float Held);
	bool bMcmHotkeysLoaded = false;
	TArray<struct FMcmKeyBinding> McmBindings;
	/** "mod|id" (lower case) -> its action. */
	TMap<FString, struct FMcmKeybind> McmHotkeyActions;
	/** SendEvent hotkeys held down (by key): to hear OnControlUp. */
	TMap<int32, FString> McmHeld;
	void TickPlayerNatives();
	void UpdateInputLayers();
	struct FInputLayer
	{
		TSharedPtr<CEScript::FScriptGameObject> Object;
		/** The script's handle: the layer ends when no script holds it. */
		TWeakPtr<CEScript::FScriptInstance> Instance;
		uint32 Disabled = 0;
	};
	TArray<FInputLayer> InputLayers;
	FCEInputDisabled InputDisabled;
	/** RegisterForMenuOpenCloseEvent: menu name (lower case) -> scripts to tell. */
	TMap<FString, TArray<TWeakPtr<CEScript::FScriptInstance>>> MenuListeners;
	/** Menu events for the next frame (menus with nothing to show them open and close). */
	TArray<TPair<FString, bool>> PendingMenuEvents;

	// Shared by the native files.
	uint32 FormType(const FFormKey& Form) const;
	CEScript::FScriptValue FormValue(const FFormKey& Form, FName Type);
	FFormKey ArgForm(const CEScript::FNativeCall& Call, int32 Index) const;
	const FQuestRecord* QuestRecord(const FFormKey& Quest);
	/** A quest alias's script object (ReferenceAlias, LocationAlias or RefCollectionAlias). */
	TSharedRef<CEScript::FScriptGameObject> AliasObject(const FFormKey& Quest, int32 Alias);
	/** The quest and alias id an alias instance stands for (null quest if it isn't one). */
	TPair<FFormKey, int32> AliasOf(const TSharedPtr<CEScript::FScriptInstance>& Instance) const;
	/** Attaches a non-reference form's scripts (quests: theirs, the fragment script, the aliases'). */
	void BindForm(const FFormKey& Form);
	/**
	 * After a load: forms the save says were bound whose scripts an older engine never attached (a perk's script it
	 * couldn't cast to then) get them now, and saved properties left None that name one of them are filled in.
	 */
	void RepairUnattachedScripts();
	/** Args for an event of Reference sent to an alias: a reference collection's get the sender first. */
	TArray<CEScript::FScriptValue> AliasEventArgs(const CEScript::FScriptGameObject& Alias, const FFormKey& Reference, const TArray<CEScript::FScriptValue>& Args);
	/** Sends a reference's event to its scripts and to the scripts of the aliases holding it. */
	void SendRefEvent(const FFormKey& Reference, FName Event, TArray<CEScript::FScriptValue> Args = {});
	/** A trigger volume a script moved (Start Me Up's bathroom trigger): its box goes where it was put, in a loaded cell. */
	void MoveTriggerIfAny(const FFormKey& Reference, const FPlacement& To);
	/**
	 * A condition's value for scripts' purposes (quest stages, alias fills): Subject is the run-on-subject reference
	 * (or location), Quest resolves alias parameters. Unset for functions not known here (CEScriptConditions.cpp).
	 */
	TOptional<float> ScriptCondition(const struct FCondition& C, const FFormKey& Subject, const FFormKey& Quest);
	/** Whether conditions hold; functions not known count as bUnknownHolds, and set *bOutUnknown. */
	bool ScriptConditions(TConstArrayView<struct FCondition> Conditions, const FFormKey& Subject, const FFormKey& Quest, bool bUnknownHolds,
		bool* bOutUnknown = nullptr);
	/** What fills an alias by search (near alias, location ref type, matching conditions); unset if undecidable. */
	TOptional<FFormKey> FindAliasFill(const FFormKey& Quest, const FQuestRecord::FAlias& Alias);
	/** A collection alias's members by its conditions: the loaded references and (unless only the loaded area) the
	 *  persistent ones, as the game searches. Unset: filled by scripts or another way not handled here. */
	TOptional<TArray<FFormKey>> FindCollectionFill(const FFormKey& Quest, const FQuestRecord::FAlias& Alias);
	/** Placed actors (ACHR) of an actor base (index built once, in parallel, on first use). */
	TConstArrayView<FFormKey> PlacedActorsOf(const FFormKey& Base);
	/** Starts the quests marked start game enabled (once, as a new game does). */
	void StartGameQuests();
	/** Starts start game enabled quests: all (a new game), or after a load the ones that never ran. */
	void StartGameEnabledQuests(bool bAfterLoad);
	/** Where a reference is (game units): a character's live position, else its placement. */
	bool LocateReference(const FFormKey& Reference, FPlacement& Out) const;
	/** A condition-matched alias's first candidates: the characters in the world (only them if the alias is for actors
	 *  only) and the loaded cells' references, the closest to the player first if the alias asks for the closest. */
	TArray<FFormKey> LoadedAliasCandidates(const FQuestRecord::FAlias& Alias) const;
	/** A new reference of Base where At is (PlaceAtMe, create-object aliases), with Base's scripts attached. */
	FFormKey CreateReference(const FFormKey& Base, const FFormKey& At);
	/** A created reference is now where At is (made or moved there): its space (PlacedIn). */
	void NotePlacedIn(const FFormKey& Reference, const FFormKey& At);
	/** OnItemAdded / OnItemRemoved: only to scripts with an inventory event filter matching Item, as the game does. */
	void SendInventoryEvent(const FFormKey& Reference, FName Event, const FFormKey& Item, TArray<CEScript::FScriptValue> Args);
	ACECellActor* FindCellActor(const FFormKey& Reference) const;
	/** The default activation of a reference (doors open and close); false if it has none here. */
	/** A door opens or closes; a load door takes the player through (only when the player is the one using it). */
	bool DefaultActivate(const FFormKey& Reference, bool bByPlayer = true);
	FFormKey FormOf(const TSharedPtr<CEScript::FScriptInstance>& Instance) const;

	TUniquePtr<CEScript::FScriptVM> VM;
	TMap<FFormKey, TSharedPtr<CEScript::FScriptGameObject>> Objects;
	TMap<uint64, FFormKey> ObjectForms;
	/** References already bound (scripts attached once; reloading the cell sends OnLoad again). */
	TSet<FFormKey> Bound;
	TMap<TObjectKey<ACECellActor>, TArray<FFormKey>> CellScripted;
	TSet<FFormKey> Blocked;
	TSet<FFormKey> BlockedHidden;
	/** Clients: the host's placed radios (SetHostReferenceState). */
	TOptional<FHostReferenceState> HostReferences;
	/** Activate parents (XAPR) the other way round: parent -> references it activates too. */
	TMap<FFormKey, TArray<FFormKey>> ActivateChildren;
	int32 ActivationDepth = 0;
	/** Enable / Disable by scripts (true: enabled), over what records say. */
	TMap<FFormKey, bool> EnableOverrides;
	/** Each reference's own start state and enable parent, read once. */
	struct FEnableInfo { bool bStartsDisabled = false; FFormKey Parent; bool bOpposite = false; };
	const FEnableInfo& EnableInfo(const FFormKey& Reference) const;
	mutable TMap<FFormKey, FEnableInfo> EnableInfos;
	/** Enable parents (XESP) the other way round, for the loaded cells: parent -> its children. */
	TMap<FFormKey, TArray<FFormKey>> EnableChildren;
	/** RegisterForAnimationEvent: (source, event in lower case) -> scripts to send OnAnimationEvent to. */
	TMap<TPair<FFormKey, FString>, TArray<TWeakPtr<CEScript::FScriptInstance>>> AnimationListeners;
	/** PlayAnimationAndWait: resumed by the event, or when the sequence ends without it. */
	/** Deadline: the script clock (Clock) it gives up at (returning false); 0 none (the animation's end ends it). */
	struct FAnimationWait { FFormKey Reference; FString Event; uint64 StackId = 0; double Deadline = 0.0; };
	TArray<FAnimationWait> AnimationWaits;
	/** Object graphs by reference (a null runtime: looked, it has none). */
	TMap<FFormKey, TSharedPtr<class FCEBehaviorRuntime>> ObjectGraphs;
	class FCEBehaviorRuntime* ObjectGraph(const FFormKey& Reference);
	void TickObjectGraphs(float DeltaTime);
	/** The NIF sequence each object graph's active state shows, as last played on the model. */
	TMap<FFormKey, FString> ObjectGraphLooks;
	/** Plays the object graph's current sequence on its model if it changed; true if it did. */
	bool SyncObjectGraphLook(const FFormKey& Reference);
	/** An object graph playing Havok clips (baby Shaun): its skeleton's parts posed from them, each tick. */
	void PoseObjectFromGraph(const FFormKey& Reference, const class FCEBehaviorRuntime& Graph);
	/** Each behaviour graph's start state's NIF sequence (empty: none), worked out once. */
	TMap<FString, FString> InitialGraphSequences;
	TMap<TPair<FFormKey, FName>, CEScript::FScriptValue> AnimationVariables;
	/** OnOpen / OnClose waiting for the tick (so the activation that caused it is known), and who activated what last. */
	TArray<TPair<FFormKey, bool>> PendingOpenEvents;
	TMap<FFormKey, TPair<FFormKey, double>> LastActivatedBy;
	void SendOpenEvents();

	double Clock = 0.0;
	uint64 NextHostId = 1;
	bool bGameQuestsStarted = false;
	/** A game was loaded: OnPlayerLoadGame goes out once the player's character is in the world (its inventory there). */
	bool bPlayerLoadGamePending = false;
	/** A save just loaded: start game enabled quests that never ran get tried (Tick, under the loading screen). */
	bool bStartQuestsAfterLoad = false;
	bool bPlayerCharacterRestored = false;
	/** Real seconds scripts have been held after a load, waiting for the player to be in the world. */
	float LoadHoldSeconds = 0.f;
	double PlayerLoadGameSince = 0.0;
	/** Player-driven events (activation, triggers) from before the start-game quests started: run after, in order, as
	 *  in the game, where those quests are running before the world is. */
	TArray<TFunction<void()>> HeldEvents;
	TSharedPtr<FCEScriptState> State; // (shared: the generated code destroys the subsystem where FCEScriptState is incomplete)
};
