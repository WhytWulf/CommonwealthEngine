// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEData/QuestRecords.h"
#include "CEScript/ScriptVM.h" // TUniquePtr<FScriptVM> needs the full type where UHT generates code
#include "CEScriptSubsystem.generated.h"

struct FScriptPropertyValue;
struct FRecordData;
struct FPlacement;
class ACECellActor;
class FCEGameData;
class FCEQuests;
struct FCEScriptState;

/**
 * Runs the game's Papyrus scripts in the world (server side): attaches the scripts placed references and their base
 * objects carry (VMAD) as their cells load, with the property values set in the plugins, and sends them the game's
 * events (OnInit, OnLoad, OnUnload, OnActivate). Script objects outlive their cells, as in the game: a reference keeps
 * its scripts' variables and state when its cell unloads and loads again.
 */
/** A quest event the player is told about: the HUD shows it, the Pip-Boy's journal lists the quest. */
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

UCLASS()
class CEWORLD_API UCEScriptSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	UCEScriptSubsystem();
	virtual ~UCEScriptSubsystem() override;

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UCEScriptSubsystem, STATGROUP_Tickables); }
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }

	/** A cell finished loading / is unloading: binds its references' scripts and sends OnLoad / OnUnload. */
	void OnCellLoaded(ACECellActor* Cell);
	void OnCellUnloaded(ACECellActor* Cell);

	/** Whether a reference has scripts attached (so activating it means something even without moving parts). */
	bool HasScripts(const FFormKey& Reference) const;
	/** BlockActivation: the reference's default activation (doors opening, travel) is skipped; OnActivate still runs. */
	bool IsActivationBlocked(const FFormKey& Reference) const { return Blocked.Contains(Reference); }
	/** Disabled by a script (or from the start). */
	bool IsDisabled(const FFormKey& Reference) const { return Disabled.Contains(Reference); }
	/** Activated by someone (the player's reference): sends OnActivate(akActionRef). */
	void OnActivated(const FFormKey& Reference, const FFormKey& ActivatedBy);

	/** A character walked into / out of a trigger volume: sends OnTriggerEnter / OnTriggerLeave(akActionRef). */
	void OnTriggerEnter(const FFormKey& Trigger, const FFormKey& Actor);
	void OnTriggerLeave(const FFormKey& Trigger, const FFormKey& Actor);

	/** A reference's animation passed a text key / finished a sequence (from the cell's animated objects). */
	void OnAnimationEvent(const FFormKey& Reference, const FString& Event);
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
	bool PlayAnimationOn(const FFormKey& Reference, const FString& Name);

	/**
	 * The game's characters, for natives that read or change how an actor looks (LooksMenu's Overlays and BodyGen
	 * scripts); set by the game module, which owns them. Read: false if no character stands for the reference. Base:
	 * the actor's NPC_ (null for players).
	 */
	TFunction<bool(const FFormKey& Reference, struct FCEAppearance& Out)> ReadAppearance;
	TFunction<bool(const FFormKey& Reference, const struct FCEAppearance& Appearance)> WriteAppearance;
	TFunction<FFormKey(const FFormKey& Reference)> ActorBaseOf;
	/**
	 * Set by the game module for references it runs as characters (players, NPCs): their inventory (Count < 0
	 * removes; returns false if Reference isn't one), how many of an item they carry (-1: not a character), where
	 * they are and moving them (game units), and equipping. Other references keep their state here.
	 */
	TFunction<bool(const FFormKey& Reference, const FFormKey& Item, int32 Count)> ChangeCharacterInventory;
	TFunction<int32(const FFormKey& Reference, const FFormKey& Item)> CountCharacterItem;
	TFunction<bool(const FFormKey& Reference, FPlacement& Out)> LocateCharacter;
	TFunction<bool(const FFormKey& Reference, const FPlacement& To)> MoveCharacter;
	TFunction<bool(const FFormKey& Reference, const FFormKey& Item, bool bEquip)> EquipCharacterItem;
	/**
	 * Set by the game module. UseFurniture: an actor (a character's reference) uses placed furniture (a script's
	 * Activate); false if either isn't one. PlayGraphEvent: an event for the behaviour graph of the character a
	 * reference stands for, or of whoever uses it as furniture; false if none (PlayAnimation then tries the NIF).
	 */
	TFunction<bool(const FFormKey& Actor, const FFormKey& Furniture)> UseFurniture;
	TFunction<bool(const FFormKey& Reference, const FString& Event)> PlayGraphEvent;
	/** Text the player should see (Debug.Notification, Message.Show, objectives); set by the game module. */
	TFunction<void(const FString& Text)> ShowNotification;
	/** Quest started / objective shown / completed / failed; set by the game module (falls back to ShowNotification). */
	TFunction<void(const FCEQuestUpdate& Update)> ShowQuestUpdate;
	/** The quests the player has been told about, most recent first. */
	TArray<FCEJournalQuest> GetJournal() const;
	/** A string game setting (GMST, e.g. sQuestAddedText), translated; empty if none. */
	FString GetGameSettingString(const FString& Name) const;

	/** The game data scripts run against, and a record of it (false if missing). */
	TSharedPtr<const FCEGameData> GameData() const;
	bool ReadRecord(const FFormKey& Form, FRecordData& Out) const;

	/** The quests' state (stages, objectives, aliases); null until scripts run. */
	FCEQuests* GetQuests() const;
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
	/** A reference's base object (runtime references included). */
	FFormKey ReferenceBase(const FFormKey& Reference) const;

	/** Set by the game module: takes the players through a load door (to TeleportDoor's cell, at Arrival). */
	TFunction<void(const FFormKey& Door, const FFormKey& TeleportDoor, const struct FPlacement& Arrival)> TravelThrough;

	/**
	 * The console's "cgf": calls the global function Class.Function with arguments from text, typed by the function's
	 * parameters ("player" or "Plugin.esp|id" for objects, "none"); logs the result. False if there's no such function.
	 */
	bool CallGlobalFromConsole(const FString& Function, const TArray<FString>& Args);

	/**
	 * Surveys every script in the load order: the natives they declare, how often each is called, which are
	 * implemented. Writes the report to Path; returns its summary lines.
	 */
	FString SurveyNatives(const FString& Path);
	/** Every quest's alias fill methods, alias fields and flags, and the condition functions quests use; to Path. */
	FString SurveyQuests(const FString& Path);
	/** Natives called this session without an implementation, with call counts, most first. */
	FString DescribeMissingNatives() const;

	/** The player's reference (PlayerRef). */
	static FFormKey PlayerReference();
	/** For tests and the console: runs scripts until idle. */
	void Flush();
	CEScript::FScriptVM* GetVM() const { return VM.Get(); }

private:
	bool EnsureVM();
	TSharedRef<CEScript::FScriptGameObject> GetObject(const FFormKey& Form);
	FName NativeClassOf(const FFormKey& Form) const;
	CEScript::FScriptValue ToValue(const FScriptPropertyValue& V, FName Type);
	void BindReference(const FFormKey& Reference);
	void RegisterGameNatives();
	/** LooksMenu's natives (Overlays, BodyGen), on the characters' appearance; see CELooksMenuNatives.cpp. */
	void RegisterLooksMenuNatives();
	/** Forms, globals, form lists, game settings, messages, F4SE and its plugins' natives (CEFormNatives.cpp). */
	void RegisterFormNatives();
	/** Quests, aliases, scenes (CEQuestNatives.cpp). */
	void RegisterQuestNatives();
	/** References and actors: values, keywords, inventory, factions, placement (CEReferenceNatives.cpp). */
	void RegisterReferenceNatives();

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
	/** Sends a reference's event to its scripts and to the scripts of the aliases holding it. */
	void SendRefEvent(const FFormKey& Reference, FName Event, TArray<CEScript::FScriptValue> Args = {});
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
	/** Placed actors (ACHR) of an actor base (index built once, in parallel, on first use). */
	TConstArrayView<FFormKey> PlacedActorsOf(const FFormKey& Base);
	/** Starts the quests marked start game enabled (once, as a new game does). */
	void StartGameQuests();
	/** Where a reference is (game units): a character's live position, else its placement. */
	bool LocateReference(const FFormKey& Reference, FPlacement& Out) const;
	void SetEnabled(const FFormKey& Reference, bool bEnabled);
	/** A new reference of Base where At is (PlaceAtMe, create-object aliases), with Base's scripts attached. */
	FFormKey CreateReference(const FFormKey& Base, const FFormKey& At);
	/** OnItemAdded / OnItemRemoved: only to scripts with an inventory event filter matching Item, as the game does. */
	void SendInventoryEvent(const FFormKey& Reference, FName Event, const FFormKey& Item, TArray<CEScript::FScriptValue> Args);
	ACECellActor* FindCellActor(const FFormKey& Reference) const;
	/** The default activation of a reference (doors open and close); false if it has none here. */
	bool DefaultActivate(const FFormKey& Reference);
	FFormKey FormOf(const TSharedPtr<CEScript::FScriptInstance>& Instance) const;

	TUniquePtr<CEScript::FScriptVM> VM;
	TMap<FFormKey, TSharedPtr<CEScript::FScriptGameObject>> Objects;
	TMap<uint64, FFormKey> ObjectForms;
	/** References already bound (scripts attached once; reloading the cell sends OnLoad again). */
	TSet<FFormKey> Bound;
	TMap<TObjectKey<ACECellActor>, TArray<FFormKey>> CellScripted;
	TSet<FFormKey> Blocked;
	/** Activate parents (XAPR) the other way round: parent -> references it activates too. */
	TMap<FFormKey, TArray<FFormKey>> ActivateChildren;
	int32 ActivationDepth = 0;
	TSet<FFormKey> Disabled;
	/** RegisterForAnimationEvent: (source, event in lower case) -> scripts to send OnAnimationEvent to. */
	TMap<TPair<FFormKey, FString>, TArray<TWeakPtr<CEScript::FScriptInstance>>> AnimationListeners;
	/** PlayAnimationAndWait: resumed by the event, or when the sequence ends without it. */
	struct FAnimationWait { FFormKey Reference; FString Event; uint64 StackId = 0; };
	TArray<FAnimationWait> AnimationWaits;
	/** Object graphs by reference (a null runtime: looked, it has none). */
	TMap<FFormKey, TSharedPtr<class FCEBehaviorRuntime>> ObjectGraphs;
	class FCEBehaviorRuntime* ObjectGraph(const FFormKey& Reference);
	void TickObjectGraphs(float DeltaTime);
	/** The NIF sequence each object graph's active state shows, as last played on the model. */
	TMap<FFormKey, FString> ObjectGraphLooks;
	/** Plays the object graph's current sequence on its model if it changed; true if it did. */
	bool SyncObjectGraphLook(const FFormKey& Reference);
	TMap<TPair<FFormKey, FName>, CEScript::FScriptValue> AnimationVariables;

	double Clock = 0.0;
	uint64 NextHostId = 1;
	bool bGameQuestsStarted = false;
	/** Player-driven events (activation, triggers) from before the start-game quests started: run after, in order, as
	 *  in the game, where those quests are running before the world is. */
	TArray<TFunction<void()>> HeldEvents;
	TSharedPtr<FCEScriptState> State; // (shared: the generated code destroys the subsystem where FCEScriptState is incomplete)
};
