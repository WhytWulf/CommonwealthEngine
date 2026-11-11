// SPDX-License-Identifier: MIT
#include "CESim/SimClient.h"

namespace CESim
{
	FSimClient::FSimClient(FString InPlayerName, TArray<FSharedMod> InSharedMods, FSendFn InSend)
		: PlayerName(MoveTemp(InPlayerName)), SharedMods(MoveTemp(InSharedMods)), Send(MoveTemp(InSend))
	{
	}

	void FSimClient::Start()
	{
		State = EState::Connecting;
		FHello Hello;
		Hello.PlayerName = PlayerName;
		Hello.SharedMods = SharedMods;
		Send(Encode(Hello));
	}

	void FSimClient::OnMessage(TConstArrayView<uint8> Bytes)
	{
		switch (PeekType(Bytes))
		{
		case EMessage::Welcome:
		{
			FWelcome Welcome;
			if (State == EState::Connecting && Decode(Bytes, Welcome))
			{
				State = EState::Joined;
				PlayerId = Welcome.PlayerId;
				GameHours = Welcome.GameHours;
				for (const FFieldChange& Change : Welcome.State)
				{
					Apply(Change);
				}
				if (OnStateChanged) OnStateChanged(State);
			}
			break;
		}
		case EMessage::Reject:
		{
			if (State == EState::Connecting && Decode(Bytes, Rejection))
			{
				State = EState::Rejected;
				if (OnStateChanged) OnStateChanged(State);
			}
			break;
		}
		case EMessage::Delta:
		{
			FDelta Delta;
			if (State == EState::Joined && Decode(Bytes, Delta))
			{
				if (Delta.bHasGameHours)
				{
					GameHours = Delta.GameHours;
				}
				for (const FFieldChange& Change : Delta.Changes)
				{
					Apply(Change);
				}
			}
			break;
		}
		case EMessage::SetDenied:
		{
			FSetDenied Denied;
			if (State == EState::Joined && Decode(Bytes, Denied) && OnDenied)
			{
				OnDenied(Denied);
			}
			break;
		}
		default:
			UE_LOG(LogCESim, Warning, TEXT("Client ignored unexpected message type %u"), uint32(PeekType(Bytes)));
			break;
		}
	}

	uint32 FSimClient::RequestSet(const FFieldKey& Key, int64 Value, TOptional<int64> Expected)
	{
		FSetRequest Request;
		Request.RequestId = NextRequestId++;
		Request.Key = Key;
		Request.Value = Value;
		Request.bHasExpected = Expected.IsSet();
		Request.Expected = Expected.Get(0);
		Send(Encode(Request));
		return Request.RequestId;
	}

	TOptional<int64> FSimClient::GetValue(const FFieldKey& Key) const
	{
		const FFieldChange* Found = Values.Find(Key);
		return Found ? TOptional<int64>(Found->Value) : TOptional<int64>();
	}

	FPlayerId FSimClient::GetLastChangedBy(const FFieldKey& Key) const
	{
		const FFieldChange* Found = Values.Find(Key);
		return Found ? Found->ByPlayer : 0;
	}

	void FSimClient::Apply(const FFieldChange& Change)
	{
		Values.Add(Change.Key, Change);
		if (OnChanged)
		{
			OnChanged(Change);
		}
	}
}
