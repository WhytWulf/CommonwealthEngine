// SPDX-License-Identifier: MIT
#include "CEJournal.h"

FCEQuestNotice::FCEQuestNotice(const FCEQuestUpdate& U)
	: Kind(uint8(U.Kind)), Quest(U.Quest), QuestName(U.QuestName), QuestType(U.QuestType), ObjectiveIndex(U.ObjectiveIndex), Objective(U.Objective), Description(U.Description)
{
}

void FCEJournal::Apply(const FCEQuestNotice& Notice)
{
	using EKind = FCEQuestUpdate::EKind;
	const FFormKey Key = Notice.Quest.ToKey();
	int32 At = Quests.IndexOfByPredicate([&](const FCEJournalQuest& Q) { return Q.Quest == Key; });
	if (At == INDEX_NONE)
	{
		At = 0;
		FCEJournalQuest Q;
		Q.Quest = Key;
		Quests.Insert(MoveTemp(Q), 0);
	}
	FCEJournalQuest& Q = Quests[At];
	Q.Name = Notice.QuestName;
	Q.Type = Notice.QuestType;
	if (!Notice.Description.IsEmpty()) Q.Description = Notice.Description;
	Q.bCompleted |= Notice.GetKind() == EKind::Completed;
	Q.bFailed |= Notice.GetKind() == EKind::Failed;
	if (Notice.ObjectiveIndex == INDEX_NONE) return;
	FCEJournalQuest::FObjective* O = Q.Objectives.FindByPredicate([&](const FCEJournalQuest::FObjective& E) { return E.Index == Notice.ObjectiveIndex; });
	if (!O)
	{
		O = &Q.Objectives.AddDefaulted_GetRef();
		O->Index = Notice.ObjectiveIndex;
	}
	O->Text = Notice.Objective;
	O->bCompleted |= Notice.GetKind() == EKind::ObjectiveCompleted;
	O->bFailed |= Notice.GetKind() == EKind::ObjectiveFailed;
	Q.Objectives.Sort([](const FCEJournalQuest::FObjective& A, const FCEJournalQuest::FObjective& B) { return A.Index < B.Index; });
}

TArray<FCEQuestNotice> FCEJournal::Snapshot(const TArray<FCEJournalQuest>& Journal)
{
	using EKind = FCEQuestUpdate::EKind;
	TArray<FCEQuestNotice> Out;
	// Oldest first, so applying them in order keeps the journal's order.
	for (int32 i = Journal.Num() - 1; i >= 0; --i)
	{
		const FCEJournalQuest& Q = Journal[i];
		auto Make = [&](EKind Kind)
		{
			FCEQuestNotice& N = Out.AddDefaulted_GetRef();
			N.Kind = uint8(Kind);
			N.Quest = FCEFormRef(Q.Quest);
			N.QuestName = Q.Name;
			N.QuestType = Q.Type;
			N.Description = Q.Description;
			N.bQuiet = true;
			return &N;
		};
		Make(EKind::Added);
		for (const FCEJournalQuest::FObjective& O : Q.Objectives)
		{
			FCEQuestNotice* N = Make(O.bFailed ? EKind::ObjectiveFailed : O.bCompleted ? EKind::ObjectiveCompleted : EKind::Objective);
			N->ObjectiveIndex = O.Index;
			N->Objective = O.Text;
		}
		if (Q.bCompleted) Make(EKind::Completed);
		if (Q.bFailed) Make(EKind::Failed);
	}
	return Out;
}
