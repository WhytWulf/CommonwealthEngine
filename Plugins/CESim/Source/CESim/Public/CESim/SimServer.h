// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CESim/Protocol.h"
#include "Templates/Function.h"

namespace CESim
{
	/**
	 * The authoritative world state. Runs inside the host's process (listen
	 * server). Every client, including the host's own, talks to it only
	 * through messages.
	 *
	 * Rules implemented here:
	 *  - Join handshake: protocol version and the shared (Tier 3) mod list must
	 *    match exactly; otherwise the client is rejected with the differences.
	 *  - Changes are credited to the player whose request caused them.
	 *  - Conflicting requests resolve first come, first served: a request can
	 *    state the value it expects; if another change landed first, it is
	 *    denied and told the current value.
	 */
	class CESIM_API FSimServer
	{
	public:
		using FConnectionId = uint32;
		using FSendFn = TFunction<void(FConnectionId, TArray<uint8>&&)>;
		using FKickFn = TFunction<void(FConnectionId, const FString& Reason)>;

		struct FConfig
		{
			TArray<FSharedMod> SharedMods;
		};

		FSimServer(FConfig InConfig, FSendFn InSend, FKickFn InKick);

		// Transport events
		void OnConnected(FConnectionId Connection);
		void OnDisconnected(FConnectionId Connection);
		void OnMessage(FConnectionId Connection, TConstArrayView<uint8> Bytes);

		/** Sends each joined client the changes made since its last delta. Call once per tick. */
		void Flush();

		// Authoritative API for server-side game logic
		void SetValue(const FFieldKey& Key, int64 Value, FPlayerId ByPlayer);
		TOptional<int64> GetValue(const FFieldKey& Key) const;
		void AdvanceGameHours(double Hours);
		double GetGameHours() const { return GameHours; }

		int32 NumJoined() const;
		/** Player ID for a joined connection, 0 otherwise. */
		FPlayerId GetPlayerId(FConnectionId Connection) const;
		FString GetPlayerName(FPlayerId Player) const;

	private:
		struct FClient
		{
			bool bJoined = false;
			FPlayerId PlayerId = 0;
			FString Name;
			TArray<FFieldChange> Outbox;
			bool bGameHoursDirty = false;
		};

		void HandleHello(FConnectionId Connection, FClient& Client, const FHello& Hello);
		void HandleSetRequest(FConnectionId Connection, FClient& Client, const FSetRequest& Request);

		FConfig Config;
		FSendFn Send;
		FKickFn Kick;
		TMap<FConnectionId, FClient> Clients;
		TMap<FFieldKey, FFieldChange> State;
		double GameHours = 0;
		FPlayerId NextPlayerId = 1;
	};
}
