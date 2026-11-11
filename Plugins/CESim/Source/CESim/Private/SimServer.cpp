// SPDX-License-Identifier: MIT
#include "CESim/SimServer.h"

namespace CESim
{
	FSimServer::FSimServer(FConfig InConfig, FSendFn InSend, FKickFn InKick)
		: Config(MoveTemp(InConfig)), Send(MoveTemp(InSend)), Kick(MoveTemp(InKick))
	{
	}

	void FSimServer::OnConnected(FConnectionId Connection)
	{
		Clients.Add(Connection, FClient());
	}

	void FSimServer::OnDisconnected(FConnectionId Connection)
	{
		if (const FClient* Client = Clients.Find(Connection); Client && Client->bJoined)
		{
			UE_LOG(LogCESim, Log, TEXT("Player %u (%s) left"), Client->PlayerId, *Client->Name);
		}
		Clients.Remove(Connection);
	}

	void FSimServer::OnMessage(FConnectionId Connection, TConstArrayView<uint8> Bytes)
	{
		FClient* Client = Clients.Find(Connection);
		if (!Client)
		{
			return;
		}

		switch (PeekType(Bytes))
		{
		case EMessage::Hello:
		{
			FHello Hello;
			if (!Client->bJoined && Decode(Bytes, Hello))
			{
				HandleHello(Connection, *Client, Hello);
				return;
			}
			break;
		}
		case EMessage::SetRequest:
		{
			FSetRequest Request;
			if (Client->bJoined && Decode(Bytes, Request))
			{
				HandleSetRequest(Connection, *Client, Request);
				return;
			}
			break;
		}
		default:
			break;
		}
		Kick(Connection, TEXT("Malformed or unexpected message"));
	}

	void FSimServer::HandleHello(FConnectionId Connection, FClient& Client, const FHello& Hello)
	{
		FReject Reject;
		if (Hello.Protocol != ProtocolVersion)
		{
			Reject.Reason = FString::Printf(TEXT("Protocol version mismatch (server %u, client %u)"), ProtocolVersion, Hello.Protocol);
		}
		else
		{
			for (const FSharedMod& Mod : Config.SharedMods)
			{
				if (!Hello.SharedMods.Contains(Mod))
				{
					Reject.MissingMods.Add(Mod.FileName);
				}
			}
			for (const FSharedMod& Mod : Hello.SharedMods)
			{
				if (!Config.SharedMods.Contains(Mod))
				{
					Reject.ExtraMods.Add(Mod.FileName);
				}
			}
			if (Reject.MissingMods.Num() > 0 || Reject.ExtraMods.Num() > 0)
			{
				Reject.Reason = TEXT("Shared (Tier 3) mods don't match the server");
			}
		}

		if (!Reject.Reason.IsEmpty())
		{
			UE_LOG(LogCESim, Log, TEXT("Rejected '%s': %s"), *Hello.PlayerName, *Reject.Reason);
			Send(Connection, Encode(Reject));
			Kick(Connection, Reject.Reason);
			return;
		}

		Client.bJoined = true;
		Client.PlayerId = NextPlayerId++;
		Client.Name = Hello.PlayerName;

		FWelcome Welcome;
		Welcome.PlayerId = Client.PlayerId;
		Welcome.GameHours = GameHours;
		State.GenerateValueArray(Welcome.State);
		Send(Connection, Encode(Welcome));

		UE_LOG(LogCESim, Log, TEXT("Player %u (%s) joined"), Client.PlayerId, *Client.Name);
	}

	void FSimServer::HandleSetRequest(FConnectionId Connection, FClient& Client, const FSetRequest& Request)
	{
		const TOptional<int64> Current = GetValue(Request.Key);
		const bool bConflict = Request.bHasExpected && (!Current.IsSet() || Current.GetValue() != Request.Expected);
		if (bConflict)
		{
			FSetDenied Denied;
			Denied.RequestId = Request.RequestId;
			Denied.Key = Request.Key;
			Denied.bHasCurrent = Current.IsSet();
			Denied.Current = Current.Get(0);
			Send(Connection, Encode(Denied));
			return;
		}
		SetValue(Request.Key, Request.Value, Client.PlayerId);
	}

	void FSimServer::SetValue(const FFieldKey& Key, int64 Value, FPlayerId ByPlayer)
	{
		const FFieldChange Change{ Key, Value, ByPlayer };
		State.Add(Key, Change);
		for (TPair<FConnectionId, FClient>& Pair : Clients)
		{
			if (Pair.Value.bJoined)
			{
				Pair.Value.Outbox.Add(Change);
			}
		}
	}

	TOptional<int64> FSimServer::GetValue(const FFieldKey& Key) const
	{
		const FFieldChange* Found = State.Find(Key);
		return Found ? TOptional<int64>(Found->Value) : TOptional<int64>();
	}

	void FSimServer::AdvanceGameHours(double Hours)
	{
		GameHours += Hours;
		for (TPair<FConnectionId, FClient>& Pair : Clients)
		{
			Pair.Value.bGameHoursDirty |= Pair.Value.bJoined;
		}
	}

	void FSimServer::Flush()
	{
		for (TPair<FConnectionId, FClient>& Pair : Clients)
		{
			FClient& Client = Pair.Value;
			if (!Client.bJoined || (Client.Outbox.Num() == 0 && !Client.bGameHoursDirty))
			{
				continue;
			}
			FDelta Delta;
			Delta.bHasGameHours = Client.bGameHoursDirty;
			Delta.GameHours = GameHours;
			Delta.Changes = MoveTemp(Client.Outbox);
			Client.Outbox.Reset();
			Client.bGameHoursDirty = false;
			Send(Pair.Key, Encode(Delta));
		}
	}

	int32 FSimServer::NumJoined() const
	{
		int32 Count = 0;
		for (const TPair<FConnectionId, FClient>& Pair : Clients)
		{
			Count += Pair.Value.bJoined ? 1 : 0;
		}
		return Count;
	}

	FPlayerId FSimServer::GetPlayerId(FConnectionId Connection) const
	{
		const FClient* Client = Clients.Find(Connection);
		return Client && Client->bJoined ? Client->PlayerId : 0;
	}

	FString FSimServer::GetPlayerName(FPlayerId Player) const
	{
		for (const TPair<FConnectionId, FClient>& Pair : Clients)
		{
			if (Pair.Value.bJoined && Pair.Value.PlayerId == Player)
			{
				return Pair.Value.Name;
			}
		}
		return FString();
	}
}
