// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CESim/Protocol.h"
#include "CESim/SimClient.h"
#include "CESim/SimServer.h"

#include "Misc/AutomationTest.h"

using namespace CESim;

namespace
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	/**
	 * In-process session: one server, any number of clients, with queued
	 * delivery in both directions (like a network, messages arrive later and
	 * in order). Every message goes through frame splitting/reassembly.
	 */
	class FLoopbackSession
	{
	public:
		explicit FLoopbackSession(TArray<FSharedMod> ServerMods = {})
		{
			Server = MakeUnique<FSimServer>(FSimServer::FConfig{ MoveTemp(ServerMods) },
				[this](FSimServer::FConnectionId Id, TArray<uint8>&& Bytes) { Queue(ToClient.FindOrAdd(Id), Bytes); },
				[this](FSimServer::FConnectionId Id, const FString&) { Kicked.Add(Id); });
		}

		FSimClient& AddClient(const FString& Name, TArray<FSharedMod> Mods = {})
		{
			const FSimServer::FConnectionId Id = NextId++;
			Server->OnConnected(Id);
			TUniquePtr<FSimClient>& Client = Clients.Add(Id, MakeUnique<FSimClient>(Name, MoveTemp(Mods),
				[this, Id](TArray<uint8>&& Bytes) { Queue(ToServer.FindOrAdd(Id), Bytes); }));
			Client->Start();
			return *Client;
		}

		void Disconnect(FSimClient& Client)
		{
			for (auto& Pair : Clients)
			{
				if (Pair.Value.Get() == &Client)
				{
					Server->OnDisconnected(Pair.Key);
				}
			}
		}

		/** Delivers everything queued, server first, until quiet. */
		void Pump()
		{
			for (int32 Round = 0; Round < 10; ++Round)
			{
				bool bAny = Deliver(ToServer, [this](uint32 Id, const TArray<uint8>& M) { Server->OnMessage(Id, M); });
				Server->Flush();
				bAny |= Deliver(ToClient, [this](uint32 Id, const TArray<uint8>& M) { if (Clients.Contains(Id)) Clients[Id]->OnMessage(M); });
				if (!bAny)
				{
					return;
				}
			}
		}

		TUniquePtr<FSimServer> Server;
		TSet<FSimServer::FConnectionId> Kicked;

	private:
		using FQueues = TMap<uint32, TArray<TArray<uint8>>>;

		static void Queue(TArray<TArray<uint8>>& Q, const TArray<uint8>& Message)
		{
			Q.Append(SplitFrames(Message));
		}

		template <typename F>
		static bool Deliver(FQueues& Queues, F Handle)
		{
			bool bAny = false;
			for (auto& Pair : Queues)
			{
				FFrameAssembler Assembler;
				TArray<TArray<uint8>> Frames = MoveTemp(Pair.Value);
				Pair.Value.Reset();
				for (const TArray<uint8>& Frame : Frames)
				{
					TArray<uint8> Message;
					if (Assembler.Add(Frame, Message))
					{
						Handle(Pair.Key, Message);
						bAny = true;
					}
				}
			}
			return bAny;
		}

		TMap<uint32, TUniquePtr<FSimClient>> Clients;
		FQueues ToServer;
		FQueues ToClient;
		uint32 NextId = 100;
	};

	const FFieldKey QuestStage{ FFormKey(TEXT("Fallout4.esm"), 0x01ED75), Fields::QuestStage };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESimFramesTest, "CommonwealthEngine.Sim.Frames", TestFlags)
bool FCESimFramesTest::RunTest(const FString&)
{
	for (int32 Size : { 0, 1, MaxFramePayload - 1, MaxFramePayload, MaxFramePayload + 1, 5000 })
	{
		TArray<uint8> Message;
		for (int32 i = 0; i < Size; ++i)
		{
			Message.Add(uint8(i * 31));
		}
		const TArray<TArray<uint8>> Frames = SplitFrames(Message);
		TestEqual(FString::Printf(TEXT("frame count for %d bytes"), Size), Frames.Num(), FMath::Max(1, (Size + MaxFramePayload - 1) / MaxFramePayload));

		FFrameAssembler Assembler;
		TArray<uint8> Out;
		int32 Completed = 0;
		for (const TArray<uint8>& Frame : Frames)
		{
			TestTrue(TEXT("frame within limit"), Frame.Num() <= MaxFramePayload + 1);
			Completed += Assembler.Add(Frame, Out) ? 1 : 0;
		}
		TestEqual(TEXT("one message completes"), Completed, 1);
		TestEqual(FString::Printf(TEXT("round trip %d bytes"), Size), Out, Message);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESimProtocolTest, "CommonwealthEngine.Sim.Protocol", TestFlags)
bool FCESimProtocolTest::RunTest(const FString&)
{
	FWelcome Welcome;
	Welcome.PlayerId = 7;
	Welcome.GameHours = 12.5;
	Welcome.State = { { QuestStage, 30, 2 } };
	FWelcome Back;
	TestTrue(TEXT("welcome decodes"), Decode(Encode(Welcome), Back));
	TestEqual(TEXT("player id"), Back.PlayerId, 7u);
	TestEqual(TEXT("hours"), Back.GameHours, 12.5);
	TestTrue(TEXT("state"), Back.State.Num() == 1 && Back.State[0].Key == QuestStage && Back.State[0].Value == 30 && Back.State[0].ByPlayer == 2);

	FDelta WrongType;
	TestFalse(TEXT("wrong type rejected"), Decode(Encode(Welcome), WrongType));

	TArray<uint8> Corrupt = Encode(Welcome);
	Corrupt.SetNum(Corrupt.Num() - 3);
	TestFalse(TEXT("truncated rejected"), Decode(Corrupt, Back));

	TArray<uint8> HugeCount = Encode(FDelta());
	// Delta layout: type(1) + bHasGameHours(4) + hours(8) + count(4)
	const int32 Huge = 0x7FFFFFFF;
	FMemory::Memcpy(HugeCount.GetData() + 13, &Huge, 4);
	FDelta Delta;
	TestFalse(TEXT("huge array count rejected"), Decode(HugeCount, Delta));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESimJoinTest, "CommonwealthEngine.Sim.JoinAndSnapshot", TestFlags)
bool FCESimJoinTest::RunTest(const FString&)
{
	FLoopbackSession Session;
	FSimClient& Host = Session.AddClient(TEXT("Host"));
	Session.Pump();
	TestEqual(TEXT("host joined"), Host.GetState(), FSimClient::EState::Joined);
	TestEqual(TEXT("host is player 1"), Host.GetPlayerId(), 1u);

	Host.RequestSet(QuestStage, 10);
	Session.Server->AdvanceGameHours(3.0);
	Session.Pump();
	TestEqual(TEXT("host sees own change"), Host.GetValue(QuestStage).Get(-1), int64(10));
	TestEqual(TEXT("credited to host"), Host.GetLastChangedBy(QuestStage), 1u);
	TestEqual(TEXT("host sees time"), Host.GetGameHours(), 3.0);

	// A late joiner gets everything in the snapshot.
	FSimClient& Friend = Session.AddClient(TEXT("Friend"));
	Session.Pump();
	TestEqual(TEXT("friend joined"), Friend.GetState(), FSimClient::EState::Joined);
	TestEqual(TEXT("friend is player 2"), Friend.GetPlayerId(), 2u);
	TestEqual(TEXT("snapshot has quest stage"), Friend.GetValue(QuestStage).Get(-1), int64(10));
	TestEqual(TEXT("snapshot keeps who did it"), Friend.GetLastChangedBy(QuestStage), 1u);
	TestEqual(TEXT("snapshot has time"), Friend.GetGameHours(), 3.0);
	TestEqual(TEXT("server count"), Session.Server->NumJoined(), 2);

	// Changes from one player reach everyone, credited to them.
	Friend.RequestSet(QuestStage, 20);
	Session.Pump();
	TestEqual(TEXT("host sees friend's change"), Host.GetValue(QuestStage).Get(-1), int64(20));
	TestEqual(TEXT("credited to friend"), Host.GetLastChangedBy(QuestStage), 2u);

	Session.Disconnect(Friend);
	TestEqual(TEXT("friend left"), Session.Server->NumJoined(), 1);
	TestEqual(TEXT("world state survives a leave"), Session.Server->GetValue(QuestStage).Get(-1), int64(20));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESimFirstComeTest, "CommonwealthEngine.Sim.FirstComeFirstServed", TestFlags)
bool FCESimFirstComeTest::RunTest(const FString&)
{
	FLoopbackSession Session;
	FSimClient& A = Session.AddClient(TEXT("A"));
	FSimClient& B = Session.AddClient(TEXT("B"));
	Session.Pump();
	A.RequestSet(QuestStage, 10);
	Session.Pump();

	// Both choose a branch from stage 10 at the same time; A's request arrives first.
	TArray<FSetDenied> DeniedA, DeniedB;
	A.OnDenied = [&](const FSetDenied& D) { DeniedA.Add(D); };
	B.OnDenied = [&](const FSetDenied& D) { DeniedB.Add(D); };
	A.RequestSet(QuestStage, 100, 10);
	const uint32 BRequest = B.RequestSet(QuestStage, 200, 10);
	Session.Pump();

	TestEqual(TEXT("first request wins"), Session.Server->GetValue(QuestStage).Get(-1), int64(100));
	TestEqual(TEXT("both see the winner"), B.GetValue(QuestStage).Get(-1), int64(100));
	TestEqual(TEXT("A not denied"), DeniedA.Num(), 0);
	if (TestEqual(TEXT("B denied once"), DeniedB.Num(), 1))
	{
		TestEqual(TEXT("denial matches request"), DeniedB[0].RequestId, BRequest);
		TestTrue(TEXT("denial carries the current value"), DeniedB[0].bHasCurrent && DeniedB[0].Current == 100);
	}
	TestEqual(TEXT("credited to A"), B.GetLastChangedBy(QuestStage), A.GetPlayerId());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESimRejectTest, "CommonwealthEngine.Sim.RejectsModMismatch", TestFlags)
bool FCESimRejectTest::RunTest(const FString&)
{
	const FSharedMod Weapons{ TEXT("NewWeapons.esp"), 111 };
	const FSharedMod Quests{ TEXT("NewQuests.esm"), 222 };
	FLoopbackSession Session({ Weapons, Quests });

	FSimClient& Good = Session.AddClient(TEXT("Good"), { Quests, Weapons }); // order doesn't matter
	FSimClient& Missing = Session.AddClient(TEXT("Missing"), { Weapons });
	FSimClient& Outdated = Session.AddClient(TEXT("Outdated"), { Weapons, { TEXT("NewQuests.esm"), 999 } });
	FSimClient& Extra = Session.AddClient(TEXT("Extra"), { Weapons, Quests, { TEXT("Mine.esp"), 5 } });
	Session.Pump();

	TestEqual(TEXT("matching client joins"), Good.GetState(), FSimClient::EState::Joined);
	TestEqual(TEXT("missing mod rejected"), Missing.GetState(), FSimClient::EState::Rejected);
	TestEqual(TEXT("missing list"), Missing.GetRejection().MissingMods, TArray<FString>({ TEXT("NewQuests.esm") }));
	TestEqual(TEXT("different version rejected"), Outdated.GetState(), FSimClient::EState::Rejected);
	TestTrue(TEXT("version shows as missing and extra"),
		Outdated.GetRejection().MissingMods.Contains(TEXT("NewQuests.esm")) && Outdated.GetRejection().ExtraMods.Contains(TEXT("NewQuests.esm")));
	TestEqual(TEXT("extra shared mod rejected"), Extra.GetState(), FSimClient::EState::Rejected);
	TestEqual(TEXT("extra list"), Extra.GetRejection().ExtraMods, TArray<FString>({ TEXT("Mine.esp") }));
	TestEqual(TEXT("three kicked"), Session.Kicked.Num(), 3);
	TestEqual(TEXT("only one joined"), Session.Server->NumJoined(), 1);
	return true;
}

#endif
