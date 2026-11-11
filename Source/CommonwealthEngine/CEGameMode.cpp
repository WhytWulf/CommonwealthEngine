// SPDX-License-Identifier: MIT
#include "CEGameMode.h"
#include "CEPlayerController.h"
#include "CENetConfig.h"
#include "CommonwealthEngine.h"

#include "CESim/SimClient.h"
#include "CESim/SimServer.h"
#include "GameFramework/GameSession.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

ACEGameMode::ACEGameMode()
{
	PlayerControllerClass = ACEPlayerController::StaticClass();
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bTickEvenWhenPaused = true;
}

ACEGameMode::~ACEGameMode() = default;

void ACEGameMode::InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage)
{
	Super::InitGame(MapName, Options, ErrorMessage);

	CESim::FSimServer::FConfig Config;
	Config.SharedMods = CENet::SharedModsFromCommandLine();

	Server = MakeUnique<CESim::FSimServer>(MoveTemp(Config),
		[this](uint32 Connection, TArray<uint8>&& Message)
		{
			if (ACEPlayerController* Controller = FindController(Connection))
			{
				Controller->SendMessageToClient(Message);
			}
		},
		[this](uint32 Connection, const FString& Reason)
		{
			if (ACEPlayerController* Controller = FindController(Connection))
			{
				UE_LOG(LogCommonwealth, Log, TEXT("Kicking connection %u: %s"), Connection, *Reason);
				++NumKicked;
				PendingKicks.Add({ Controller, FPlatformTime::Seconds() + 1.0 });
			}
		});

	FParse::Value(FCommandLine::Get(), TEXT("CENetTest="), NetTest);
	NetTestStart = FPlatformTime::Seconds();
	UE_LOG(LogCommonwealth, Log, TEXT("Session server started (%d shared mods)%s"), CENet::SharedModsFromCommandLine().Num(),
		NetTest.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(", net test '%s'"), *NetTest));
}

uint32 ACEGameMode::GetOrCreateConnection(ACEPlayerController* Controller)
{
	if (const uint32* Existing = Connections.Find(Controller))
	{
		return *Existing;
	}
	const uint32 Connection = NextConnection++;
	Connections.Add(Controller, Connection);
	Server->OnConnected(Connection);
	return Connection;
}

ACEPlayerController* ACEGameMode::FindController(uint32 Connection) const
{
	for (const TPair<TWeakObjectPtr<ACEPlayerController>, uint32>& Pair : Connections)
	{
		if (Pair.Value == Connection)
		{
			return Pair.Key.Get();
		}
	}
	return nullptr;
}

void ACEGameMode::ReceiveFrame(ACEPlayerController* From, const TArray<uint8>& Frame)
{
	if (!Server || !From)
	{
		return;
	}
	const uint32 Connection = GetOrCreateConnection(From);
	TArray<uint8> Message;
	if (Assemblers.FindOrAdd(Connection).Add(Frame, Message))
	{
		Server->OnMessage(Connection, Message);
	}
}

void ACEGameMode::Logout(AController* Exiting)
{
	if (ACEPlayerController* Controller = Cast<ACEPlayerController>(Exiting))
	{
		if (const uint32* Connection = Connections.Find(Controller))
		{
			Server->OnDisconnected(*Connection);
			Assemblers.Remove(*Connection);
			Connections.Remove(Controller);
		}
	}
	Super::Logout(Exiting);
}

void ACEGameMode::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (!Server)
	{
		return;
	}

	Server->Flush();

	const double Now = FPlatformTime::Seconds();
	for (int32 i = PendingKicks.Num() - 1; i >= 0; --i)
	{
		if (Now >= PendingKicks[i].Value)
		{
			if (ACEPlayerController* Controller = PendingKicks[i].Key.Get(); Controller && GameSession)
			{
				GameSession->KickPlayer(Controller, FText::FromString(TEXT("Rejected by server")));
			}
			PendingKicks.RemoveAt(i);
		}
	}

	if (!NetTest.IsEmpty())
	{
		TickNetTest();
	}
}

void ACEGameMode::TickNetTest()
{
	auto Finish = [this](bool bPass, const FString& Detail)
	{
		UE_LOG(LogCommonwealth, Display, TEXT("%s %s"), bPass ? TEXT("CE_NETTEST_SERVER_PASS") : TEXT("CE_NETTEST_SERVER_FAIL"), *Detail);
		NetTest.Reset();
		FPlatformMisc::RequestExitWithStatus(false, bPass ? 0 : 1);
	};

	if (FPlatformTime::Seconds() - NetTestStart > 90.0)
	{
		Finish(false, TEXT("timed out"));
		return;
	}

	if (NetTest == TEXT("server"))
	{
		// Pass once the remote player (2) has joined, changed the quest stage and left,
		// and the host's own client mirror shows that change credited to player 2.
		bNetTestSawRemoteJoin |= Server->NumJoined() >= 2;
		const CESim::FFieldKey Key = CENet::TestQuestStage();
		const ACEPlayerController* HostController = nullptr;
		for (const TPair<TWeakObjectPtr<ACEPlayerController>, uint32>& Pair : Connections)
		{
			if (Pair.Key.IsValid() && Pair.Key->IsLocalController())
			{
				HostController = Pair.Key.Get();
			}
		}
		const CESim::FSimClient* HostMirror = HostController ? HostController->GetSimClient() : nullptr;
		if (bNetTestSawRemoteJoin && Server->NumJoined() == 1 && HostMirror
			&& HostMirror->GetValue(Key).Get(-1) == 20 && HostMirror->GetLastChangedBy(Key) == 2)
		{
			Finish(true, TEXT("host mirror shows stage 20 by player 2 after the remote client left"));
		}
	}
	else if (NetTest == TEXT("server_reject"))
	{
		if (NumKicked >= 1 && Server->NumJoined() == 1)
		{
			Finish(true, TEXT("mismatched client was rejected and kicked; host still joined"));
		}
	}
}
