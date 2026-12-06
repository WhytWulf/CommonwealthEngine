// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/Conditions.h"
#include "CEData/FormKey.h"
#include "CEData/QuestRecords.h"

struct FRecordData;

/**
 * A scene (SCEN): phases run in order, each until its actions are done; actors are the parent quest's aliases.
 * Layout from public community documentation (xEdit's FO4 definitions).
 */
struct CEDATA_API FSceneRecord
{
	enum EFlags : uint32
	{
		BeginOnQuestStart = 0x01,
		StopOnQuestEnd = 0x02,
		Interruptible = 0x10,
		HasPlayerDialogue = 0x20,
		PreventPlayerExit = 0x40,
	};
	struct FPhase
	{
		FString Name;
		TArray<FCondition> StartConditions;
		TArray<FCondition> CompletionConditions;
		/** Parent quest stage set when it starts / completes (-1 none). */
		int16 StageOnStart = -1;
		int16 StageOnCompletion = -1;
	};
	struct FActor
	{
		int32 Alias = -1;
		uint32 Flags = 0;
		uint32 Behaviour = 0;
	};
	enum class EAction : uint16 { Dialogue, Package, Timer, PlayerDialogue, StartScene, NpcResponseDialogue, Radio };
	struct FStartScene
	{
		FFormKey Scene;
		int32 Phase = 0;
		FString PhaseName;
	};
	struct FAction
	{
		enum EFlags : uint32
		{
			RunOnEndOfPhase = 1u << 14,
			FaceTarget = 1u << 15,
			Looping = 1u << 16,
			HeadtrackPlayer = 1u << 17,
			IgnoreForCompletion = 1u << 19,
		};
		EAction Type = EAction::Timer;
		FString Name;
		int32 Alias = -1;
		uint32 Index = 0;
		uint32 Flags = 0;
		uint32 StartPhase = 0;
		uint32 EndPhase = 0;
		/** Dialogue / radio: the topic. Looping: seconds between repeats. */
		FFormKey Topic;
		float LoopMin = 0.f, LoopMax = 0.f;
		/** Package: the packages the actor runs while it's on. */
		TArray<FFormKey> Packages;
		/** Timer. */
		float TimerMin = 0.f, TimerMax = 0.f;
		int16 TimerStage = -1;
		/** Player dialogue (and NPC response dialogue): the player's four choices, then the NPC's answers to each
		 *  (positive, negative, neutral, question). */
		FFormKey PlayerTopics[4];
		FFormKey NpcTopics[4];
		int32 DialogueTarget = -1;
		/** Start scene. */
		TArray<FStartScene> StartScenes;
		/** Radio: a sound instead of (or with) a topic. */
		FFormKey Sound;
	};

	FString EditorId;
	uint32 Flags = 0;
	FFormKey Quest;
	/** Parent quest stage set when the whole scene begins / ends (-1 none): the prologue's coffee scene moves the
	 *  story on (stage 70) as it ends. */
	int16 StageOnBegin = -1;
	int16 StageOnEnd = -1;
	TArray<FPhase> Phases;
	TArray<FActor> Actors;
	TArray<FAction> Actions;
	/** KWDA (XDI's keyword marks a scene whose player topics hold any number of choices). */
	TArray<FFormKey> Keywords;
};

/** A dialogue response (INFO): conditions for saying it, its lines (each a voice file and subtitle), and what it does. */
struct CEDATA_API FDialogueInfo
{
	enum EFlags : uint16
	{
		StartSceneOnEnd = 0x0001,
		Random = 0x0002,
		SayOnce = 0x0004,
		RandomEnd = 0x0020,
		EndRunningScene = 0x0040,
		ForceSubtitle = 0x0200,
		NoLip = 0x0800,
	};
	struct FResponse
	{
		/** Its number in the voice file's name (<info>_<number>.fuz). */
		uint8 Number = 1;
		FFormKey Emotion;
		/** A sound to play instead of a voice file (rare). */
		FFormKey Sound;
		FRecordText Text;
		FFormKey SpeakerIdle;
		FFormKey ListenerIdle;
	};
	FString EditorId;
	uint16 Flags = 0;
	/** Game hours before it's said again (ENAM, 0: any time; up to a day). */
	float ResetHours = 0.f;
	/** Another response whose lines (and voice files) this one uses. */
	FFormKey Shared;
	FFormKey Group;
	TArray<FResponse> Responses;
	TArray<FCondition> Conditions;
	/** What the player's choice reads (player dialogue). */
	FRecordText Prompt;
	FFormKey Speaker;
	FFormKey StartScene;
	FString StartScenePhase;
	int32 ForcedAlias = -1;
	/** Parent quest stage at its start / end (0 none). */
	/** The parent quest's stage set as the line starts / ends (TIQS; -1 none, signed). */
	int32 StageOnBegin = -1;
	int32 StageOnEnd = -1;
	/** A speech challenge on saying it (INCC): 0 none, 1 easy, 2 medium, 3 hard, 4 always succeeds, 5..7 repeatable easy..hard. */
	uint8 Challenge = 0;
};

namespace CEData
{
	CEDATA_API bool DecodeScene(const FRecordData& Record, FSceneRecord& Out);
	CEDATA_API bool DecodeDialogueInfo(const FRecordData& Record, bool bLocalized, FDialogueInfo& Out);
	/** A voice file's data path: sound/voice/<plugin>/<voice type>/<info id, 8 hex>_<response>.fuz. */
	CEDATA_API FString VoiceFilePath(const FFormKey& Info, const FString& VoiceType, int32 Response);
}
