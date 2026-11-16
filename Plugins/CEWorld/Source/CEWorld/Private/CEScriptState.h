// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/QuestRecords.h"
#include "CEData/RenderRecords.h"
#include "CEData/ScriptData.h"
#include "CEScript/ScriptVM.h"
#include "CEWorld/CEQuests.h"

class FCEGameData;

/**
 * What scripts change about the game that isn't a character or a cell's own state: globals, quest state, values and
 * keywords on references, containers' contents, faction ranks, form lists... Everything is keyed by form and filled
 * lazily from the records on first use, so its cost follows what scripts touch, not the size of the load order.
 */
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
	/** Actor values on references: current values, and base values set by scripts. */
	TMap<FFormKey, TMap<FFormKey, float>> Values;
	TMap<FFormKey, TMap<FFormKey, float>> BaseValues;
	TMap<FFormKey, TSet<FFormKey>> KeywordsAdded;
	TMap<FFormKey, TSet<FFormKey>> KeywordsRemoved;
	/** Contents of references that aren't characters (from their base's CNTO on first use). */
	TMap<FFormKey, TMap<FFormKey, int32>> Inventories;
	TMap<FFormKey, TMap<FFormKey, int32>> FactionRanks;
	TMap<FFormKey, TSet<FFormKey>> Perks;
	TMap<FFormKey, TSet<FFormKey>> Spells;
	/** (reference, keyword) -> linked reference set by SetLinkedRef (null target = unlinked). */
	TMap<TPair<FFormKey, FFormKey>, FFormKey> Links;
	TMap<FFormKey, int32> LockLevels;
	TMap<FFormKey, bool> Locked;
	TSet<FFormKey> Dead;
	TSet<FFormKey> Destroyed;
	TSet<FFormKey> Deleted;
	TSet<FFormKey> Essential;
	TSet<FFormKey> Protected;
	TSet<FFormKey> Teammates;
	TSet<FFormKey> MapMarkers;
	TSet<FFormKey> ScenesPlaying;
	/** References moved by scripts that aren't characters (game units). */
	TMap<FFormKey, FPlacement> Moved;
	/** References scripts created (PlaceAtMe): their base. Their keys are in a plugin of their own (RuntimePlugin). */
	TMap<FFormKey, FFormKey> Created;
	/** Where each was created (the reference it was placed at: its cell and location are that one's). */
	TMap<FFormKey, FFormKey> CreatedAt;
	uint32 NextCreated = 1;
	/** Inventory event filters per script ((object, script class) -> forms; a null form matches every item). */
	TMap<TPair<uint64, FName>, TArray<FFormKey>> InventoryFilters;
	/** Script objects that aren't forms (input layers): kept alive while the game runs. */
	TArray<TSharedPtr<CEScript::FScriptGameObject>> Detached;
	/** Sound instances scripts started (ids only until sounds play). */
	int32 NextSoundId = 1;
	/** Unique actors (NPC_) -> their placed reference; built on first use. */
	TMap<FFormKey, FFormKey> UniqueActorRefs;
	bool bUniqueActorIndex = false;
	/** Plugin file names in lower case. */
	TSet<FString> Plugins;
	/** Game settings changed by scripts (by editor id, lower case). */
	TMap<FString, float> GameSettings;
	/** MCM settings: mod -> "name:section" (lower case) -> value; loaded per mod on first use. */
	TMap<FString, TSharedPtr<TMap<FString, FString>>> McmSettings;
};
