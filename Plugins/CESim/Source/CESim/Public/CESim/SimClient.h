// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CESim/Protocol.h"
#include "Templates/Function.h"

namespace CESim
{
	/**
	 * A client's mirror of the authoritative world state. The host's own
	 * player uses exactly the same class as remote players.
	 */
	class CESIM_API FSimClient
	{
	public:
		enum class EState : uint8
		{
			Idle,
			Connecting,
			Joined,
			Rejected,
		};

		using FSendFn = TFunction<void(TArray<uint8>&&)>;

		FSimClient(FString InPlayerName, TArray<FSharedMod> InSharedMods, FSendFn InSend);

		/** Sends the Hello. */
		void Start();
		void OnMessage(TConstArrayView<uint8> Bytes);

		/**
		 * Asks the server to change a value. With Expected set, the request
		 * only succeeds if the value is still Expected when the server sees it.
		 * Returns the request ID (matches OnDenied).
		 */
		uint32 RequestSet(const FFieldKey& Key, int64 Value, TOptional<int64> Expected = {});

		EState GetState() const { return State; }
		FPlayerId GetPlayerId() const { return PlayerId; }
		const FReject& GetRejection() const { return Rejection; }
		double GetGameHours() const { return GameHours; }
		TOptional<int64> GetValue(const FFieldKey& Key) const;
		/** Who caused the current value (0 = the world), if known. */
		FPlayerId GetLastChangedBy(const FFieldKey& Key) const;

		/** Called for each applied change (snapshot and deltas). */
		TFunction<void(const FFieldChange&)> OnChanged;
		/** Called when a request lost to an earlier change. */
		TFunction<void(const FSetDenied&)> OnDenied;
		/** Called once on Welcome or Reject. */
		TFunction<void(EState)> OnStateChanged;

	private:
		void Apply(const FFieldChange& Change);

		FString PlayerName;
		TArray<FSharedMod> SharedMods;
		FSendFn Send;
		EState State = EState::Idle;
		FPlayerId PlayerId = 0;
		FReject Rejection;
		double GameHours = 0;
		TMap<FFieldKey, FFieldChange> Values;
		uint32 NextRequestId = 1;
	};
}
