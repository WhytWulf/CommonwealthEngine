// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEQuests.h"
#include "Misc/AutomationTest.h"

/** Quest rules: starting fills aliases and sets the start-up stage; stages run once; the first passing log entry is used. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEQuestsTest, "CommonwealthEngine.World.Quests",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEQuestsTest::RunTest(const FString&)
{
	const FName Plugin(TEXT("Test.esm"));
	const FFormKey Quest(Plugin, 1), Next(Plugin, 2), Door(Plugin, 10), Other(Plugin, 11);
	FQuestRecord Q;
	Q.Stages.Add({ 0, FQuestRecord::StartUpStage, { {} } });
	FQuestRecord::FLogEntry Conditional;
	Conditional.Conditions.AddDefaulted();
	Conditional.Flags = 0x2; // fails the quest
	FQuestRecord::FLogEntry Fallback;
	Fallback.Flags = 0x1; // completes it
	Fallback.NextQuest = Next;
	Q.Stages.Add({ 20, 0, { Conditional, Fallback } });
	Q.Stages.Add({ 30, FQuestRecord::ShutDownStage, {} });
	FQuestRecord::FAlias A;
	A.Id = 0;
	A.ForcedReference = Door;
	Q.Aliases.Add(A);
	FQuestRecord N;
	N.Stages.Add({ 5, FQuestRecord::StartUpStage, {} });

	TArray<FString> Log;
	FCEQuests::FHost Host;
	Host.GetRecord = [&](const FFormKey& K) -> const FQuestRecord* { return K == Quest ? &Q : K == Next ? &N : nullptr; };
	Host.FillAlias = [](const FFormKey&, const FQuestRecord::FAlias& Alias) { return TOptional<FFormKey>(Alias.ForcedReference); };
	bool bConditionHolds = false;
	Host.CheckConditions = [&](const FFormKey&, const FQuestRecord::FLogEntry&) { return bConditionHolds; };
	Host.RunFragment = [&](const FFormKey& K, int32 Stage, int32 Entry) { Log.Add(FString::Printf(TEXT("fragment %u:%d:%d"), K.LocalId, Stage, Entry)); };
	Host.SendEvent = [&](const FFormKey& K, FName Event, int32 Stage, int32) { Log.Add(FString::Printf(TEXT("%s %u:%d"), *Event.ToString(), K.LocalId, Stage)); };
	FCEQuests Quests(MoveTemp(Host));

	TestTrue(TEXT("starts"), Quests.Start(Quest));
	TestTrue(TEXT("running"), Quests.IsRunning(Quest));
	TestEqual(TEXT("alias filled"), Quests.GetAlias(Quest, 0), Door);
	TestTrue(TEXT("start-up stage done"), Quests.IsStageDone(Quest, 0));
	TestEqual(TEXT("init, then the start-up stage"), Log, TArray<FString>{ TEXT("OnQuestInit 1:0"), TEXT("fragment 1:0:0"), TEXT("OnStageSet 1:0") });
	TestEqual(TEXT("alias holds the door"), Quests.AliasesHolding(Door).Num(), 1);

	Log.Reset();
	TestTrue(TEXT("stage 20"), Quests.SetStage(Quest, 20));
	TestEqual(TEXT("current stage"), Quests.GetStage(Quest), 20);
	TestTrue(TEXT("fallback entry used: completed"), Quests.IsCompleted(Quest) && !Quests.IsFailed(Quest));
	TestTrue(TEXT("next quest started"), Quests.IsRunning(Next) && Quests.IsStageDone(Next, 5));
	TestFalse(TEXT("stage runs once"), Quests.SetStage(Quest, 20));
	TestFalse(TEXT("no such stage"), Quests.SetStage(Quest, 99));

	Quests.SetObjective(Quest, 10, FCEQuests::EObjective::Completed, true);
	TestTrue(TEXT("completing shows it"), Quests.GetObjective(Quest, 10, FCEQuests::EObjective::Displayed));
	TestEqual(TEXT("one shown"), Quests.GetShownObjectives().Num(), 1);

	Quests.AddToCollection(Quest, 3, Other);
	TestEqual(TEXT("collection"), Quests.GetCollection(Quest, 3).Num(), 1);
	Log.Reset();
	Quests.Stop(Quest);
	TestFalse(TEXT("stopped"), Quests.IsRunning(Quest));
	TestTrue(TEXT("shut-down stage ran"), Quests.IsStageDone(Quest, 30));
	TestTrue(TEXT("aliases cleared"), Quests.GetAlias(Quest, 0).IsNull() && Quests.GetCollection(Quest, 3).IsEmpty());
	TestEqual(TEXT("nothing holds the door"), Quests.AliasesHolding(Door).Num(), 0);
	TestTrue(TEXT("shutdown event last"), Log.Num() > 0 && Log.Last() == TEXT("OnQuestShutdown 1:0"));

	// A required alias that finds nothing: the quest doesn't start; optional, it does.
	const FFormKey Strict(Plugin, 3);
	FQuestRecord S;
	FQuestRecord::FAlias Missing;
	Missing.Id = 0;
	S.Aliases.Add(Missing);
	FQuestRecord::FAlias Filled;
	Filled.Id = 1;
	Filled.ForcedReference = Door;
	S.Aliases.Insert(Filled, 0);
	{
		FCEQuests::FHost H;
		H.GetRecord = [&](const FFormKey& K) -> const FQuestRecord* { return K == Strict ? &S : nullptr; };
		H.FillAlias = [](const FFormKey&, const FQuestRecord::FAlias& Alias) { return TOptional<FFormKey>(Alias.ForcedReference); };
		FCEQuests Q2(MoveTemp(H));
		TestFalse(TEXT("required alias empty: no start"), Q2.Start(Strict));
		TestFalse(TEXT("not running"), Q2.IsRunning(Strict));
		TestEqual(TEXT("filled aliases undone"), Q2.AliasesHolding(Door).Num(), 0);
		S.Aliases[1].Flags = 0x2; // optional
		TestTrue(TEXT("optional: starts"), Q2.Start(Strict));
	}

	// SetStage on a stopped quest starts it; the condition now holds: the first entry (fail).
	Quests.Reset(Quest);
	bConditionHolds = true;
	TestTrue(TEXT("stage starts the quest"), Quests.SetStage(Quest, 20) && Quests.IsRunning(Quest));
	TestTrue(TEXT("conditional entry: failed"), Quests.IsFailed(Quest));
	return true;
}

#endif
