// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEJournal.generated.h"

/** A quest update as sent to a player (FCEQuestUpdate over the network). */
USTRUCT()
struct FCEQuestNotice
{
	GENERATED_BODY()

	/** FCEQuestUpdate::EKind. */
	UPROPERTY()
	uint8 Kind = 0;
	UPROPERTY()
	FCEFormRef Quest;
	UPROPERTY()
	FString QuestName;
	UPROPERTY()
	uint8 QuestType = 0;
	UPROPERTY()
	int32 ObjectiveIndex = INDEX_NONE;
	UPROPERTY()
	FString Objective;
	UPROPERTY()
	FString Description;
	/** Only for the journal (a player catching up on joining), not shown on the HUD. */
	UPROPERTY()
	bool bQuiet = false;

	FCEQuestNotice() = default;
	explicit FCEQuestNotice(const FCEQuestUpdate& U);
	FCEQuestUpdate::EKind GetKind() const { return FCEQuestUpdate::EKind(Kind); }
};

/**
 * One player's quest journal, kept from the quest notices the player was sent: what the Pip-Boy's QUESTS list shows.
 * The server's scripts own the quests; each player only keeps what they were told.
 */
class FCEJournal
{
public:
	void Apply(const FCEQuestNotice& Notice);
	/** Most recently added first. */
	const TArray<FCEJournalQuest>& GetQuests() const { return Quests; }
	/** The notices that rebuild a journal (for a player joining). */
	static TArray<FCEQuestNotice> Snapshot(const TArray<FCEJournalQuest>& Journal);

private:
	TArray<FCEJournalQuest> Quests;
};
