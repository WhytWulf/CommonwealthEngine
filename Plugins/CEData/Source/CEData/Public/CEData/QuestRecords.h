// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/Conditions.h"
#include "CEData/FormKey.h"

struct FRecordData;

/** Text in a record: a string table id (localized plugins) or the text itself. */
struct CEDATA_API FRecordText
{
	uint32 Id = 0;
	FString Inline;
	bool IsEmpty() const { return Id == 0 && Inline.IsEmpty(); }
};

/**
 * A quest (QUST): its flags, stages with their log entries, objectives, and aliases with how each is filled. Layout from
 * public community documentation (xEdit's FO4 definitions), checked against the game's records.
 */
struct CEDATA_API FQuestRecord
{
	enum EFlags : uint16
	{
		StartGameEnabled = 0x0001,
		AllowRepeatedStages = 0x0008,
		RunOnce = 0x0100,
	};
	enum EStageFlags : uint8
	{
		/** Set when the quest starts. */
		StartUpStage = 0x02,
		/** Set when the quest stops. */
		ShutDownStage = 0x04,
	};
	struct FLogEntry
	{
		uint8 Flags = 0; // QSDT: 0x1 complete quest, 0x2 fail quest
		TArray<FCondition> Conditions;
		FRecordText Text;
		FFormKey NextQuest;
	};
	struct FStage
	{
		int32 Index = 0;
		uint8 Flags = 0;
		TArray<FLogEntry> LogEntries;
	};
	struct FObjective
	{
		int32 Index = 0;
		uint32 Flags = 0;
		FRecordText Text;
		/** Aliases whose references the objective points at. */
		TArray<int32> TargetAliases;
	};
	struct FAlias
	{
		enum class EKind : uint8 { Reference, Location, Collection };
		EKind Kind = EKind::Reference;
		int32 Id = 0;
		FString Name;
		/** FNAM: 0x2 optional, 0x4 quest object, 0x10 allow dead, 0x40 essential, 0x80 allow disabled, 0x400 protected... */
		uint32 Flags = 0;
		/** Fill: a forced reference / location (ALFR), a unique actor's reference (ALUA), a specific location (ALFL). */
		FFormKey ForcedReference;
		FFormKey UniqueActor;
		FFormKey SpecificLocation;
		/** Fill: the reference of a location ref type (ALRT) in another alias's location (ALFA). */
		int32 LocationAlias = INDEX_NONE;
		FFormKey LocationRefType;
		/** Fill: another quest's alias (ALEQ / ALEA). */
		FFormKey ExternalQuest;
		int32 ExternalAlias = INDEX_NONE;
		/** Fill: a new reference of an object (ALCO) placed at an alias (ALCA, low bits). */
		FFormKey CreateObject;
		int32 CreateAtAlias = INDEX_NONE;
		/** Fill: a reference linked to / from another alias's reference (ALNA, ALNT: 0 linked ref, 1 linked from). */
		int32 NearAlias = INDEX_NONE;
		int32 NearType = 0;
		/** Fill: from the story manager event that started the quest (ALFE / ALFD). */
		bool bFromEvent = false;
		/** Which of the event's data (ALFD): two characters, e.g. 'L1' (location), 'R1' / 'R2' (references), packed
		 *  first character low. */
		uint16 EventMember = 0;
		/** The alias's conditions: a reference / location matching them fills it when nothing else says (and filter others). */
		TArray<FCondition> Conditions;
		TArray<FFormKey> Keywords;
		TArray<FFormKey> Packages;
		/** Factions (ALFC) its reference is in while it holds it (captives, a mod's peaceful aggressors). */
		TArray<FFormKey> Factions;
		/** Spells (ALSP) on its reference while it holds it: abilities a mod gives the player through its quest. */
		TArray<FFormKey> Spells;
		FRecordText DisplayName;
		bool IsOptional() const { return (Flags & 0x2) != 0; }
		/** Find matching reference: only in the loaded area (0x20), the closest (0x2000). */
		bool IsInLoadedArea() const { return (Flags & 0x20) != 0; }
	};

	FString EditorId;
	FRecordText Name;
	uint16 Flags = 0;
	uint8 Priority = 0;
	uint8 Type = 0;
	/** Dialogue conditions (before NEXT). */
	TArray<FCondition> Conditions;
	/** Story manager conditions (after NEXT): checked when an event would start the quest. */
	TArray<FCondition> EventConditions;
	/** The story manager event type that starts it (ENAM, e.g. 'SCPT'), 0 if none. */
	uint32 EventType = 0;
	TArray<FStage> Stages;
	TArray<FObjective> Objectives;
	TArray<FAlias> Aliases;

	bool IsStartGameEnabled() const { return (Flags & StartGameEnabled) != 0; }
	const FStage* FindStage(int32 Index) const { return Stages.FindByPredicate([Index](const FStage& S) { return S.Index == Index; }); }
	const FAlias* FindAlias(int32 Id) const { return Aliases.FindByPredicate([Id](const FAlias& A) { return A.Id == Id; }); }
	const FObjective* FindObjective(int32 Index) const { return Objectives.FindByPredicate([Index](const FObjective& O) { return O.Index == Index; }); }
};

/** One of a location's static references (LCSR / ACSR): a reference of a location ref type. */
struct CEDATA_API FLocationReference
{
	FFormKey RefType;
	FFormKey Reference;
	FFormKey CellOrWorld;
	FIntPoint Grid = FIntPoint::ZeroValue;
};

namespace CEData
{
	/** Decodes a QUST. bLocalized: the plugin's texts are string table ids. */
	CEDATA_API bool DecodeQuest(const FRecordData& Record, bool bLocalized, FQuestRecord& Out, FString* OutError = nullptr);
	/** A location's (LCTN) static references, persistent (LCPR is separate) and actor ones (ACSR, LCSR). */
	CEDATA_API void DecodeLocationReferences(const FRecordData& Record, TArray<FLocationReference>& Out);
	/** A text field as stored. */
	CEDATA_API FRecordText ReadText(TConstArrayView<uint8> Field, bool bLocalized);
}
