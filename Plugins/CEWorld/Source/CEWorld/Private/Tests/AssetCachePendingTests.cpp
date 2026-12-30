// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEAssetCachePending.h"
#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEAssetCachePendingShareTest, "CommonwealthEngine.World.AssetCachePendingShare",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEAssetCachePendingShareTest::RunTest(const FString&)
{
	struct FEntry
	{
		FEntry(TSharedRef<FCEPendingBudget, ESPMode::ThreadSafe> InBudget) : Budget(InBudget) {}
		~FEntry() { Budget->Remove(Bytes); }
		TSharedRef<FCEPendingBudget, ESPMode::ThreadSafe> Budget;
		int64 Bytes = 0;
	};
	TSharedRef<FCEPendingBudget, ESPMode::ThreadSafe> Budget = MakeShared<FCEPendingBudget, ESPMode::ThreadSafe>();
	TCEInFlight<FEntry> InFlight;

	// Eight loads prepared at once, each wanting the same 16 files: one decode per file, held once.
	constexpr int32 Loads = 8, Files = 16, FileBytes = 1 << 20;
	TArray<TArray<TSharedRef<FEntry, ESPMode::ThreadSafe>>> Held;
	Held.SetNum(Loads);
	std::atomic<int32> Decodes{0};
	ParallelFor(Loads, [&](int32 l)
	{
		for (int32 f = 0; f < Files; ++f)
		{
			bool bCreated = false;
			TSharedRef<FEntry, ESPMode::ThreadSafe> E = InFlight.FindOrAdd(FString::Printf(TEXT("textures/f%d.dds"), f), bCreated,
				[&] { return MakeShared<FEntry, ESPMode::ThreadSafe>(Budget); });
			if (bCreated)
			{
				++Decodes;
				E->Bytes = FileBytes;
				Budget->Add(FileBytes);
				Budget->CountDecoded();
			}
			else
			{
				Budget->CountShared();
			}
			Held[l].Add(E);
		}
	});
	TestEqual(TEXT("one decode per file"), Decodes.load(), Files);
	TestEqual(TEXT("held once"), Budget->GetHeld(), int64(Files) * FileBytes);
	TestEqual(TEXT("live entries"), InFlight.NumLive(), Files);

	// The first commit takes them out of flight; a later load decodes its own.
	{
		const TSharedPtr<FEntry, ESPMode::ThreadSafe> First = InFlight.Find(TEXT("textures/f0.dds"));
		TestTrue(TEXT("found"), First.IsValid());
		InFlight.Remove(TEXT("textures/f0.dds"), First.Get());
	}
	bool bCreated = false;
	InFlight.FindOrAdd(TEXT("textures/f0.dds"), bCreated, [&] { return MakeShared<FEntry, ESPMode::ThreadSafe>(Budget); });
	TestTrue(TEXT("after commit, a new decode"), bCreated);

	// Every load let go: nothing pending, nothing in flight.
	Held.Reset();
	TestEqual(TEXT("nothing held"), Budget->GetHeld(), int64(0));
	TestEqual(TEXT("nothing live"), InFlight.NumLive(), 0);
	const FCEPendingBudget::FBurst Burst = Budget->TakeBurst();
	TestEqual(TEXT("burst peak"), Burst.PeakBytes, int64(Files) * FileBytes);
	TestEqual(TEXT("burst decoded"), Burst.Decoded, Files);
	TestEqual(TEXT("burst shared"), Burst.Shared, (Loads - 1) * Files);
	TestEqual(TEXT("next burst starts empty"), Budget->TakeBurst().Decoded, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEAssetCachePendingGateTest, "CommonwealthEngine.World.AssetCachePendingGate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEAssetCachePendingGateTest::RunTest(const FString&)
{
	FCEPendingBudget Budget;
	const int64 Cap = 100;
	TestTrue(TEXT("no cap"), Budget.WaitForRoom(0, 0.0) == FCEPendingBudget::EWait::Room);
	Budget.Add(50);
	TestTrue(TEXT("under the cap"), Budget.WaitForRoom(Cap, 0.0) == FCEPendingBudget::EWait::Room);
	Budget.Add(100);
	TestTrue(TEXT("over the cap: times out"), Budget.WaitForRoom(Cap, 0.02) == FCEPendingBudget::EWait::TimedOut);

	// A worker held back until the game thread commits (removes bytes).
	TFuture<FCEPendingBudget::EWait> Worker = Async(EAsyncExecution::Thread, [&Budget, Cap] { return Budget.WaitForRoom(Cap, 10.0); });
	FPlatformProcess::Sleep(0.05f);
	TestFalse(TEXT("worker waits while over"), Worker.IsReady());
	Budget.Remove(100);
	TestTrue(TEXT("worker goes once there's room"), Worker.Get() == FCEPendingBudget::EWait::Waited);

	// A release scope (the game thread waiting for the worker's task) lets it through at once.
	Budget.Add(100);
	TFuture<FCEPendingBudget::EWait> Held = Async(EAsyncExecution::Thread, [&Budget, Cap] { return Budget.WaitForRoom(Cap, 10.0); });
	FPlatformProcess::Sleep(0.02f);
	{
		const FCEPendingBudget::FReleaseScope Release;
		TestTrue(TEXT("released"), Held.Get() == FCEPendingBudget::EWait::Released);
	}
	TestTrue(TEXT("scope closed: gated again"), Budget.WaitForRoom(Cap, 0.01) == FCEPendingBudget::EWait::TimedOut);
	TestEqual(TEXT("peak"), Budget.GetPeak(), int64(150));
	return true;
}

#endif
