// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "../CEJournal.h"
#include "Misc/AutomationTest.h"

namespace
{
	FCEQuestNotice Notice(FCEQuestUpdate::EKind Kind, uint32 Quest, int32 Objective = INDEX_NONE, const TCHAR* Text = TEXT(""))
	{
		FCEQuestUpdate U;
		U.Kind = Kind;
		U.Quest = FFormKey(FName(TEXT("Test.esm")), Quest);
		U.QuestName = FString::Printf(TEXT("Quest %u"), Quest);
		U.ObjectiveIndex = Objective;
		U.Objective = Text;
		return FCEQuestNotice(U);
	}
}

/** The journal a player keeps from quest notices, and the snapshot a joining player is sent. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEJournalTest, "CommonwealthEngine.Game.Journal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEJournalTest::RunTest(const FString&)
{
	using EKind = FCEQuestUpdate::EKind;
	FCEJournal J;
	J.Apply(Notice(EKind::Added, 1, 10, TEXT("Exit the vault")));
	J.Apply(Notice(EKind::Added, 2, 5, TEXT("Find it")));
	J.Apply(Notice(EKind::ObjectiveCompleted, 1, 10, TEXT("Exit the vault")));
	J.Apply(Notice(EKind::Objective, 1, 20, TEXT("Explore")));
	FCEQuestNotice Log = Notice(EKind::Description, 1);
	Log.Description = TEXT("Out at last.");
	J.Apply(Log);
	J.Apply(Notice(EKind::Completed, 2));

	const TArray<FCEJournalQuest>& Q = J.GetQuests();
	if (!TestEqual(TEXT("two quests"), Q.Num(), 2)) return false;
	TestEqual(TEXT("most recently added first"), Q[0].Quest.LocalId, 2u);
	TestTrue(TEXT("completed"), Q[0].bCompleted);
	const FCEJournalQuest& First = Q[1];
	TestEqual(TEXT("description"), First.Description, FString(TEXT("Out at last.")));
	if (!TestEqual(TEXT("objectives"), First.Objectives.Num(), 2)) return false;
	TestTrue(TEXT("first objective done"), First.Objectives[0].Index == 10 && First.Objectives[0].bCompleted);
	TestTrue(TEXT("second open"), First.Objectives[1].Index == 20 && !First.Objectives[1].bCompleted);

	// A joining player rebuilds the same journal, quietly.
	FCEJournal Joined;
	const TArray<FCEQuestNotice> Snapshot = FCEJournal::Snapshot(Q);
	TestTrue(TEXT("snapshot is quiet"), Snapshot.Num() > 0 && !Snapshot.ContainsByPredicate([](const FCEQuestNotice& N) { return !N.bQuiet; }));
	for (const FCEQuestNotice& N : Snapshot) Joined.Apply(N);
	const TArray<FCEJournalQuest>& R = Joined.GetQuests();
	if (!TestEqual(TEXT("same quests"), R.Num(), 2)) return false;
	for (int32 i = 0; i < 2; ++i)
	{
		TestEqual(TEXT("same order"), R[i].Quest, Q[i].Quest);
		TestEqual(TEXT("same state"), R[i].bCompleted, Q[i].bCompleted);
		TestEqual(TEXT("same description"), R[i].Description, Q[i].Description);
		TestEqual(TEXT("same objectives"), R[i].Objectives.Num(), Q[i].Objectives.Num());
	}
	TestTrue(TEXT("objective state kept"), R[1].Objectives[0].bCompleted && !R[1].Objectives[1].bCompleted);
	return true;
}

#endif
