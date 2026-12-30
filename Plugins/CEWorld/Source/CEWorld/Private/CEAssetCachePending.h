// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeLock.h"
#include "Templates/SharedPointer.h"
#include <atomic>

/**
 * Memory held by prepared-but-uncommitted assets (UCEAssetCache::PrepareAssets decodes on workers, CommitAssets turns
 * the result into Unreal objects on the game thread), and the gate that holds workers back past a cap until the game
 * thread commits. Thread-safe; no UObjects, so it can be tested on its own.
 */
class FCEPendingBudget
{
public:
	enum class EWait : uint8
	{
		/** There was room. */
		Room,
		/** Over the cap, then room after a wait. */
		Waited,
		/** Over the cap, let through by a FReleaseScope (the game thread waits for a worker). */
		Released,
		/** Over the cap for longer than the wait allowed. */
		TimedOut,
	};

	void Add(int64 Bytes)
	{
		const int64 Now = Held.fetch_add(Bytes) + Bytes;
		int64 Seen = Peak.load();
		while (Now > Seen && !Peak.compare_exchange_weak(Seen, Now)) {}
	}
	void Remove(int64 Bytes) { Held.fetch_sub(Bytes); }
	int64 GetHeld() const { return Held.load(); }
	int64 GetPeak() const { return Peak.load(); }

	/** A decode one load did, that another load being prepared at the same time used too. */
	void CountShared() { ++Shared; }
	void CountDecoded(int32 N = 1) { Decoded += N; }
	/** A mesh another load was parsing at the same time. */
	void CountMeshDuplicate() { ++MeshDuplicates; }
	void CountWait(double Seconds) { WaitMicros += int64(Seconds * 1e6); ++Waits; }

	struct FBurst
	{
		int64 PeakBytes = 0;
		int32 Decoded = 0;
		int32 Shared = 0;
		int32 MeshDuplicates = 0;
		int32 Waits = 0;
		double WaitSeconds = 0;
	};
	/** What happened since the last call (peak held bytes, decodes, shared decodes, gate waits); starts the next. */
	FBurst TakeBurst()
	{
		FBurst B;
		B.PeakBytes = Peak.exchange(Held.load());
		B.Decoded = Decoded.exchange(0);
		B.Shared = Shared.exchange(0);
		B.MeshDuplicates = MeshDuplicates.exchange(0);
		B.Waits = Waits.exchange(0);
		B.WaitSeconds = WaitMicros.exchange(0) / 1e6;
		return B;
	}

	/**
	 * Blocks while more than Cap bytes are held (Cap <= 0: no cap), until there's room, a FReleaseScope is open, or
	 * MaxWaitSeconds have gone by. Workers only: the game thread is what makes room.
	 */
	EWait WaitForRoom(int64 Cap, double MaxWaitSeconds) const
	{
		if (Cap <= 0 || Held.load() <= Cap) return EWait::Room;
		const double Start = FPlatformTime::Seconds();
		for (;;)
		{
			if (Held.load() <= Cap) return EWait::Waited;
			if (ReleaseCount().load() > 0) return EWait::Released;
			if (FPlatformTime::Seconds() - Start >= MaxWaitSeconds) return EWait::TimedOut;
			FPlatformProcess::SleepNoStats(0.002f);
		}
	}

	/** Lets every gated worker through while open: around game-thread waits for a load's task (EndPlay). */
	struct FReleaseScope
	{
		FReleaseScope() { ++ReleaseCount(); }
		~FReleaseScope() { --ReleaseCount(); }
		FReleaseScope(const FReleaseScope&) = delete;
		FReleaseScope& operator=(const FReleaseScope&) = delete;
	};

private:
	static std::atomic<int32>& ReleaseCount()
	{
		static std::atomic<int32> Count{0};
		return Count;
	}
	std::atomic<int64> Held{0};
	std::atomic<int64> Peak{0};
	std::atomic<int32> Decoded{0};
	std::atomic<int32> Shared{0};
	std::atomic<int32> MeshDuplicates{0};
	std::atomic<int32> Waits{0};
	std::atomic<int64> WaitMicros{0};
};

/**
 * One in-flight entry per key, shared by every load that wants it while any of them holds it: the first asks for
 * one and fills it, the rest get the same one. Entries go when the last holder lets go (weak references), or by Remove
 * (once committed). Thread-safe.
 */
template <typename T>
class TCEInFlight
{
public:
	using FRef = TSharedRef<T, ESPMode::ThreadSafe>;

	/** The live entry for Key (bOutCreated false), or a new one from Make (bOutCreated true). */
	template <typename FMake>
	FRef FindOrAdd(const FString& Key, bool& bOutCreated, FMake&& Make)
	{
		FScopeLock Lock(&Mutex);
		if (const TWeakPtr<T, ESPMode::ThreadSafe>* Found = Map.Find(Key))
		{
			if (const TSharedPtr<T, ESPMode::ThreadSafe> Live = Found->Pin())
			{
				bOutCreated = false;
				return Live.ToSharedRef();
			}
		}
		FRef Made = Make();
		Map.Add(Key, Made);
		bOutCreated = true;
		if (++AddsSincePrune >= 512)
		{
			AddsSincePrune = 0;
			for (auto It = Map.CreateIterator(); It; ++It)
			{
				if (!It->Value.IsValid()) It.RemoveCurrent();
			}
		}
		return Made;
	}

	/** The live entry for Key, or null. */
	TSharedPtr<T, ESPMode::ThreadSafe> Find(const FString& Key)
	{
		FScopeLock Lock(&Mutex);
		const TWeakPtr<T, ESPMode::ThreadSafe>* Found = Map.Find(Key);
		return Found ? Found->Pin() : nullptr;
	}

	/** Forgets Key's entry if it's Entry (or gone): later loads make their own. */
	void Remove(const FString& Key, const T* Entry)
	{
		FScopeLock Lock(&Mutex);
		if (const TWeakPtr<T, ESPMode::ThreadSafe>* Found = Map.Find(Key))
		{
			const TSharedPtr<T, ESPMode::ThreadSafe> Live = Found->Pin();
			if (!Live || Live.Get() == Entry) Map.Remove(Key);
		}
	}

	int32 NumLive()
	{
		FScopeLock Lock(&Mutex);
		int32 N = 0;
		for (const auto& Pair : Map) N += Pair.Value.IsValid() ? 1 : 0;
		return N;
	}

private:
	FCriticalSection Mutex;
	TMap<FString, TWeakPtr<T, ESPMode::ThreadSafe>> Map;
	int32 AddsSincePrune = 0;
};
