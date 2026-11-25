// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/Conditions.h"

struct FRecordData;

/**
 * A story manager node (SMEN event node, SMBN branch node, SMQN quest node). The story manager is a tree: an event
 * node per event type ('SCPT', 'LCLD', 'KILL'...) whose children are branches and quest nodes, each with conditions on
 * the event. Siblings are ordered through PreviousSibling (first: none). Layout from public community documentation
 * (xEdit definitions).
 */
struct CEDATA_API FStoryNode
{
	enum class EKind : uint8 { Event, Branch, Quest };
	EKind Kind = EKind::Branch;
	FString EditorId;
	FFormKey Parent;
	FFormKey PreviousSibling;
	TArray<FCondition> Conditions;
	/** DNAM: node flags (0x1 random order, 0x2 warn if no child quest started). */
	uint16 NodeFlags = 0;
	/** DNAM (quest nodes): 0x1 do all before repeating, 0x2 shares event, 0x4 number of quests to run (NumToRun). */
	uint16 QuestFlags = 0;
	/** XNAM: max concurrent quests (0: no limit). */
	uint32 MaxConcurrent = 0;
	/** MNAM: quests to run when QuestFlags & 0x4. */
	uint32 NumToRun = 0;
	/** HNAM: game hours before the node runs again (0: any time). */
	float HoursUntilReset = 0.f;
	/** ENAM (event nodes): the event type, four characters packed first character low (as stored). */
	uint32 EventType = 0;
	struct FQuest
	{
		FFormKey Quest;
		uint32 Flags = 0;
		/** RNAM: game hours before this quest runs from here again. */
		float HoursUntilReset = 0.f;
	};
	TArray<FQuest> Quests;

	bool IsRandom() const { return (NodeFlags & 0x1) != 0; }
	bool SharesEvent() const { return (QuestFlags & 0x2) != 0; }
};

namespace CEData
{
	/** Decodes an SMEN / SMBN / SMQN record. False for other records. */
	CEDATA_API bool DecodeStoryNode(const FRecordData& Record, FStoryNode& Out);
	/** An event data member id ('L1', 'R1', 'K1', 'V1'...) as stored: two characters, first low. */
	constexpr uint16 StoryMember(const char (&S)[3]) { return uint16(uint8(S[0])) | uint16(uint8(S[1])) << 8; }
}
