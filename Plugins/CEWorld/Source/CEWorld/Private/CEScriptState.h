// SPDX-License-Identifier: MIT
#pragma once

#include "CEData/StoryManagerRecords.h"
#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/QuestRecords.h"
#include "CEData/RenderRecords.h"
#include "CEData/ScriptData.h"
#include "CEScript/ScriptVM.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CESkeletalAdjustments.h"

class FCEGameData;

namespace CEScriptDetail
{
	/** A record or field type from its four letters. */
	constexpr uint32 Tag(const char (&S)[5]) { return uint32(uint8(S[0])) | uint32(uint8(S[1])) << 8 | uint32(uint8(S[2])) << 16 | uint32(uint8(S[3])) << 24; }
	/** Ini text ([Section] name=value) into "name:section" keys, lower case (CEFormNatives.cpp). */
	void ParseModIni(const FString& Text, TMap<FString, FString>& Out);
	/** Papyrus Common Library: whether the game running is a later one this session (its IsPostGameStart; CEPclNatives.cpp). */
	bool PclLaterGame();
	/** The game's form type number's record signature ("WEAP" for 43; CEPclGameNatives.cpp), empty if none. */
	FString PclFormTypeName(int32 Type);
}

/**
 * What scripts change about the game that isn't a character or a cell's own state: globals, quest state, values and
 * keywords on references, containers' contents, faction ranks, form lists... Everything is keyed by form and filled
 * lazily from the records on first use, so its cost follows what scripts touch, not the size of the load order.
 */
/** A story manager event: its type ('SCPT'...) and data by member ('L1', 'R1', 'K1' forms; 'V1' values). */
struct FCEStoryEvent
{
	uint32 Type = 0;
	TMap<uint16, FFormKey> Forms;
	TMap<uint16, float> Values;
};

struct FCEScriptState
{
	TSharedPtr<const FCEGameData> Data;
	TUniquePtr<FCEQuests> Quests;
	/** Decoded quests (null: not a quest), their scripts (fragments, alias scripts). */
	TMap<FFormKey, TSharedPtr<FQuestRecord>> QuestRecords;
	TMap<FFormKey, TSharedPtr<FScriptData>> QuestScripts;
	/** Alias script objects, both ways. */
	TMap<TPair<FFormKey, int32>, TSharedPtr<CEScript::FScriptGameObject>> AliasObjects;
	TMap<uint64, TPair<FFormKey, int32>> AliasOfHost;
	/** Non-reference forms whose scripts are attached. */
	TSet<FFormKey> BoundForms;
	/** Scripts attached whose property values are still to set (BindForm). */
	struct FPendingProperties
	{
		TSharedPtr<CEScript::FScriptGameObject> Object;
		FScriptAttachment Script;
	};
	TArray<FPendingProperties> PendingProperties;
	bool bSettingProperties = false;

	TMap<FFormKey, float> Globals;
	TMap<FFormKey, TArray<FFormKey>> ListAdded;
	/** Leveled lists: what LeveledItem/LeveledActor.AddForm added (level, count), laid into them as they're read. */
	TMap<FFormKey, TArray<FCELeveledInjections::FEntry>> LeveledAdded;
	/** Hands LeveledAdded to the game data's record reading (after it changes, a load, a new game). */
	void PushLeveledAdded() const { if (Data) Data->GetLeveledInjections().Set(LeveledAdded); CEWorld::SetBaseItemEdits(BaseItemEdits); CEWorld::PushRecordEdits(Data, RecordEdits); }
	/** Actor values on references: current values, and base values set by scripts. */
	TMap<FFormKey, TMap<FFormKey, float>> Values;
	TMap<FFormKey, TMap<FFormKey, float>> BaseValues;
	TMap<FFormKey, TSet<FFormKey>> KeywordsAdded;
	TMap<FFormKey, TSet<FFormKey>> KeywordsRemoved;
	/** Contents of references that aren't characters (from their base's CNTO on first use). */
	TMap<FFormKey, TMap<FFormKey, int32>> Inventories;
	/** Garden of Eden events (GardenOfEdenEvents.RegisterFor...): event -> scripts whose global handler hears it. Not
	 *  saved: the mods register again as a game loads. */
	TMap<FName, TSet<FName>> GoEEventScripts;
	TMap<FFormKey, TMap<FFormKey, int32>> FactionRanks;
	TMap<FFormKey, TSet<FFormKey>> Perks;
	/** Actors whose perks were filled from their base's PRKR; decoded perk records (null: not a perk). */
	TSet<FFormKey> PerksSeeded;
	TMap<FFormKey, TSharedPtr<struct FPerkRecord>> PerkRecords;
	/** Actor values' defaults (AVIF NAM0), read once each. */
	TMap<FFormKey, float> ValueDefaults;
	TMap<FFormKey, TSet<FFormKey>> Spells;
	/** (reference, keyword) -> linked reference set by SetLinkedRef (null target = unlinked). */
	TMap<TPair<FFormKey, FFormKey>, FFormKey> Links;
	TMap<FFormKey, int32> LockLevels;
	TMap<FFormKey, bool> Locked;
	TSet<FFormKey> Dead;
	/** Corpses eaten (Actor.StartCannibal: Cannibal's Eat): the game's HasBeenEaten, so each is eaten once. */
	TSet<FFormKey> Eaten;
	/** BodyGen morphs set on actors never loaded (LooksMenu keeps them per actor): "name\nkeyword" -> value, put on
	 *  the body when it first comes (ApplyScriptLook); after that its own look carries them. */
	TMap<FFormKey, TMap<FString, float>> UnloadedMorphs;
	/** RegisterForHitEvent: one hit each (the game's registrations are one-shot). Null aggressor: any. */
	struct FHitListener { FFormKey Target; FFormKey Aggressor; TWeakPtr<CEScript::FScriptInstance> Listener; };
	TArray<FHitListener> HitListeners;
	TSet<FFormKey> Destroyed;
	/** Placed objects' destruction (DEST): damage taken, and the stage reached (index into the base's stages; -1 none). */
	TMap<FFormKey, float> DestructionDamage;
	TMap<FFormKey, int32> DestructionStages;
	TSet<FFormKey> Deleted;
	/** References put into a container or inventory (AddItem of a reference): who holds each. They keep their scripts
	 *  and come back out as themselves (Drop, RemoveItem to elsewhere); the holder counts one of their base item. */
	TMap<FFormKey, FFormKey> InContainer;
	TSet<FFormKey> Essential;
	TSet<FFormKey> Protected;
	TSet<FFormKey> Teammates;
	/** Faction relations scripts set (SetEnemy / SetAlly): (faction, other) -> 0 neutral, 1 enemy, 2 ally, 3 friend. */
	TMap<TPair<FFormKey, FFormKey>, int32> FactionReactions;
	/** Actor and reference states scripts set (CEMoreNatives.cpp). */
	TSet<FFormKey> Ghosts;
	TSet<FFormKey> Restrained;
	TSet<FFormKey> Unconscious;
	TSet<FFormKey> IgnoringFriendlyHits;
	TMap<FFormKey, FFormKey> CrimeFactions;
	TMap<FFormKey, FFormKey> Outfits;
	TMap<FFormKey, int32> MotionTypes;
	TSet<FFormKey> ClearedLocations;
	TSet<FFormKey> EverClearedLocations;
	/** Game.IncrementStat / QueryStat (lower-cased names). */
	TMap<FString, int32> Stats;
	/** ObjectReference.AddTextReplacementData(label, form): <Token.Name=label> in messages (lower-cased labels). */
	TMap<FString, FFormKey> TextTokens;
	/** ReferenceAlias.ApplyToRef: references given an alias's data (its packages) without filling it. */
	TMap<FFormKey, TArray<TPair<FFormKey, int32>>> AppliedAliases;
	/** ObjectReference.AttachMod / RemoveMod: object mods scripts put on placed references. */
	TMap<FFormKey, TArray<FFormKey>> ReferenceMods;
	/** ObjectReference.AttachModToInventoryItem: mods fitted to items someone carries (holder -> item -> mods; a
	 *  legendary's). They go with the item when it moves to another inventory. */
	TMap<FFormKey, TMap<FFormKey, TArray<FFormKey>>> ItemMods;
	/** Fallout 4 Outfit System: the outfit (by name) each character shows instead of what they wear. */
	TMap<FFormKey, FString> ShownOutfits;
	/** What mods' own F4SE plugins (done engine-side) keep in their co-save, by key ("CHS.Day"...). */
	TMap<FString, FString> PluginValues;
	/** Location.SetKeywordData(keyword, value): (location, keyword) -> value. */
	TMap<TPair<FFormKey, FFormKey>, float> LocationKeywordData;
	/** Form.SetName: names scripts gave forms (shown instead of the record's FULL). */
	TMap<FFormKey, FString> FormNames;
	/** Form.SetSlotMask and kin (F4SE): biped slots scripts gave armour, addons and races for this session (as F4SE, not saved). */
	TMap<FFormKey, int32> SlotMasks;
	/** Actor flags scripts set that only matter to systems the engine doesn't have yet (kept so they read back). */
	TSet<FFormKey> HiddenFromStealthMeter;
	TMap<FFormKey, bool> AllowPCDialogue;
	TMap<FFormKey, FFormKey> CombatStyles;
	TMap<FFormKey, FFormKey> AnimFlavors;
	/** Actor.ChangeHeadPart on NPCs: parts scripts put on (in order) or took off, applied again whenever they load. */
	TMap<FFormKey, TArray<FFormKey>> HeadPartsAdded;
	TMap<FFormKey, TArray<FFormKey>> HeadPartsRemoved;
	TSet<FFormKey> MapMarkers;
	/** Map markers found (by going near, or AddToMap allowing fast travel): shown in full on the map. */
	TSet<FFormKey> DiscoveredMarkers;
	TSet<FFormKey> ScenesPlaying;
	/** References moved by scripts that aren't characters (game units). */
	TMap<FFormKey, FPlacement> Moved;
	/** References scripts created (PlaceAtMe): their base. Their keys are in a plugin of their own (RuntimePlugin). */
	TMap<FFormKey, FFormKey> Created;
	/** Where each was created (the reference it was placed at: its cell and location are that one's). */
	TMap<FFormKey, FFormKey> CreatedAt;
	/** The space each created reference is in now: its interior cell, or the worldspace it's out in. */
	TMap<FFormKey, FFormKey> PlacedIn;
	uint32 NextCreated = 1;
	/** Inventory event filters per script ((object, script class) -> forms; a null form matches every item). */
	TMap<TPair<uint64, FName>, TArray<FFormKey>> InventoryFilters;
	/** Script objects that aren't forms (input layers): kept alive while the game runs. */
	TArray<TSharedPtr<CEScript::FScriptGameObject>> Detached;
	/** Sound instances scripts started (ids only until sounds play). */
	int32 NextSoundId = 1;
	/** Actor bases (NPC_) -> their placed references; built on first use. */
	TMap<FFormKey, TArray<FFormKey>> ActorsByBase;
	bool bActorIndex = false;
	/** Persistent placed references by base (quest collections filled by conditions search these). */
	TMap<FFormKey, TArray<FFormKey>> PersistentByBase;
	/** Persistent references whose base has a keyword, by keyword (built on first ask; not saved). */
	TMap<FFormKey, TArray<FFormKey>> PersistentByKeyword;
	TArray<FFormKey> PersistentReferences;
	/** The persistent references that are actors (ACHR): what an actors-only alias (0x40000) searches. */
	TArray<FFormKey> PersistentActors;
	/** Persistent references by what they link to (XLKR): what the game keeps as a reference's linked children. */
	TMap<FFormKey, TArray<FFormKey>> PersistentLinkedTo;
	bool bPersistentIndex = false;
	/** The build those indexes come from (CEScriptIndexes.h): started on a worker when scripts first see the game data,
	 *  and kept across loads of the same game data. */
	TSharedPtr<class FCEScriptIndexBuild> IndexBuild;
	/** The story manager's nodes (read once), each node's children in order, the event nodes. */
	TMap<FFormKey, FStoryNode> StoryNodes;
	TMap<FFormKey, TArray<FFormKey>> StoryChildren;
	TArray<FFormKey> StoryEventNodes;
	bool bStoryTree = false;
	/** Exterior cells' locations (LCTN LCEC: a world and its cells' grid), the most specific location per cell. */
	TMap<TPair<FFormKey, FIntPoint>, FFormKey> ExteriorLocations;
	bool bExteriorLocations = false;
	/** Recipes (COBJ) by the object they create, built when first asked (SUP_F4SE.GetAllConstructibleObjectsFromForm). */
	TMap<FFormKey, TArray<FFormKey>> RecipesByCreated;
	bool bRecipesByCreated = false;
	/** When a node (and a node's quest) last started something, in game hours (for HNAM / RNAM). */
	TMap<FFormKey, double> StoryNodeRun;
	TMap<TPair<FFormKey, FFormKey>, double> StoryQuestRun;
	/** When each dialogue response was last said, in game hours (its say once and hours until it's said again). */
	TMap<FFormKey, double> InfosSaid;
	/** Each actor's voice type as it came out (levelled lists and templates followed once; not saved). */
	TMap<FFormKey, FFormKey> VoiceTypes;
	/** Locations' parents (PNAM), read once. */
	TMap<FFormKey, FFormKey> LocationParents;
	/** What alias searches and conditions read of a reference, read once. */
	struct FRefInfo
	{
		FFormKey Base;
		FFormKey Cell;
		TArray<FFormKey> RefTypes;
		/** (keyword, target) */
		TArray<TPair<FFormKey, FFormKey>> Links;
	};
	TMap<FFormKey, FRefInfo> RefInfos;
	/** Per cell: reference -> the references in the cell linking to it. */
	TMap<FFormKey, TMap<FFormKey, TArray<FFormKey>>> CellLinkedFrom;
	/** References of the cells loaded now, by cell. */
	TMap<FFormKey, TArray<FFormKey>> LoadedCells;
	TArray<FFormKey> Locations;
	/** Location -> the cells in it (XLCN), built once on first use. */
	TMap<FFormKey, TArray<FFormKey>> LocationCells;
	bool bLocationCells = false;
	/** Plugin file names in lower case. */
	TSet<FString> Plugins;
	/** Game settings changed by scripts (by editor id, lower case). */
	TMap<FString, float> GameSettings;
	/** MCM settings: mod -> "name:section" (lower case) -> value; loaded per mod on first use. */
	TMap<FString, TSharedPtr<TMap<FString, FString>>> McmSettings;
	/** Settings the player changed in the mod settings menu, per mod (lower case): kept in Saved/MCM/Settings/<mod>.ini. */
	TMap<FString, TMap<FString, FString>> McmChanged;
	/** F4SE external events ("OnMCMSettingChange|ModName", lower case): who listens, and the function they're called on. */
	struct FExternalListener { FString Event; TWeakPtr<CEScript::FScriptInstance> Listener; FName Callback; };
	TArray<FExternalListener> ExternalListeners;
	/** HHS natives' changes to actors' high heels (CEHighHeelsNatives.cpp). */
	TMap<FFormKey, FCEHeelOverride> HeelOverrides;
	/** SAF natives' skeletal adjustments, per actor (CESafNatives.cpp); handles count up over every actor. */
	TMap<FFormKey, FCESafActor> SafActors;
	/** Actors' face expressions (Mfg natives, NAF morph sets); FaceRevision counts every change. Not saved: the game
	 *  doesn't keep them either (scripts set them again). */
	TMap<FFormKey, FCEFaceExpression> FaceExpressions;
	int32 FaceRevision = 0;
	/** LL_FourPlay's fly camera setting (SetFlyCam, SetFlyCamSpeedMult). */
	bool bFlyCam = false;
	float FlyCamSpeed = 1.f;
	/** F4SE form edits scripts made (CEF4seFormNatives.cpp): world model paths, default objects, body weights, tagged forms. */
	TMap<FFormKey, FString> WorldModelPaths;
	TMap<FFormKey, FFormKey> DefaultObjects;
	TMap<FFormKey, FVector3f> BodyWeights;
	TSet<FFormKey> TaggedForms;
	/** (holder, weapon) -> InstanceData edits; the revision counts every edit. */
	/** InstanceData edits per (holder, item): a held weapon, worn apparel, a weapon lying about (holder = the reference). */
	TMap<TPair<FFormKey, FFormKey>, FCEItemEdit> WeaponEdits;
	/** Edits to base forms (Form.SetWeight / SetGoldValue, InstanceData on a base): every copy (CEWorld::ReadItem). */
	TMap<FFormKey, FCEItemEdit> BaseItemEdits;
	/** Edits to records (recipes, components, junk, object mods, embedded mods, location parents): CEWorld::PushRecordEdits. */
	FCERecordEdits RecordEdits;
	/** Location -> the encounter zone naming it (built on first ask; not saved). */
	TMap<FFormKey, FFormKey> LocationZones;
	int32 WeaponEditRevision = 0;
	int32 SafNextHandle = 1;
	/** Start game enabled quests already tried (a new game's, or after a load): not tried again on later loads. */
	TSet<FFormKey> StartQuestsTried;
	/** Settlements: what was built (reference -> its workbench) and references of the world scrapped. */
	TMap<FFormKey, FFormKey> WorkshopPlaced;
	/** Dropped items lying in the world (among WorkshopPlaced, no workbench): how many each is. */
	TMap<FFormKey, int32> DroppedCounts;
	TSet<FFormKey> WorkshopRemoved;
	/** Wires built (a wire's reference -> the two things it joins). */
	TMap<FFormKey, TPair<FFormKey, FFormKey>> WorkshopWires;
	/** Quests the player has been told about, in the order they were (the journal). */
	TArray<FFormKey> Journal;
	/** Each quest's journal text (its latest stage's log entry). */
	TMap<FFormKey, FString> QuestLog;
	/** Small per-reference script state, by what it is (saved as is): forms (an owner set by SetActorOwner, a killer,
	 *  an animation archetype...), flags (AI switched off, doing a favour, harvested...) and text (activate text). */
	TMap<FName, TMap<FFormKey, FFormKey>> RefForms;
	TMap<FName, TSet<FFormKey>> RefFlags;
	TMap<FName, TMap<FFormKey, FString>> RefTexts;
	/** Location links scripts made (AddLinkedLocation) and unmade, by keyword: (location, keyword) -> linked. */
	TMap<TPair<FFormKey, FFormKey>, TArray<FFormKey>> LocationLinks;
	/** Relationship ranks scripts set (SetRelationshipRank), each way: (actor base, other base) -> rank. */
	TMap<TPair<FFormKey, FFormKey>, int32> RelationshipRanks;
	/** Topics by keyword (DIAL KNAM: custom topics SayCustom picks from), built on first use; not saved. */
	TMap<FFormKey, TArray<FFormKey>> CustomTopics;
	bool bCustomTopics = false;
	/** Packages run by quests' aliases (ALPC) -> the quest, built on first use; not saved. */
	TMap<FFormKey, FFormKey> PackageQuests;
	bool bPackageQuests = false;
};
