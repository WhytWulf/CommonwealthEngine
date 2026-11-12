// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "CESim/Protocol.h"
#include "CESim/SimServer.h"
#include "CEGameMode.generated.h"

class ACEPlayerController;
class ACECellActor;

/**
 * Exists only on the server (the host's process). Owns the authoritative
 * FSimServer and connects it to player controllers.
 *
 * Start a listen server with "<map>?listen"; without ?listen the same code
 * runs as single player with networking closed.
 */
UCLASS()
class COMMONWEALTHENGINE_API ACEGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	/** The loaded cell (server). */
	ACECellActor* GetCellActor() const { return CellActor; }

	ACEGameMode();
	virtual ~ACEGameMode() override;

	virtual void InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage) override;
	virtual void StartPlay() override;
	virtual void Logout(AController* Exiting) override;
	virtual void Tick(float DeltaSeconds) override;

	/** Called by ACEPlayerController::ServerReceiveFrame. */
	void ReceiveFrame(ACEPlayerController* From, const TArray<uint8>& Frame);

	CESim::FSimServer* GetSimServer() const { return Server.Get(); }

private:
	uint32 GetOrCreateConnection(ACEPlayerController* Controller);
	ACEPlayerController* FindController(uint32 Connection) const;
	void TickNetTest();
	void LoadStartCell(const FString& CellName);
	void TickScreenshot();

	TUniquePtr<CESim::FSimServer> Server;
	TMap<TWeakObjectPtr<ACEPlayerController>, uint32> Connections;
	TMap<uint32, CESim::FFrameAssembler> Assemblers;
	uint32 NextConnection = 1;

	/** Kicks wait briefly so the Reject message is delivered first. */
	TArray<TPair<TWeakObjectPtr<ACEPlayerController>, double>> PendingKicks;
	int32 NumKicked = 0;

	FString NetTest;
	double NetTestStart = 0;
	bool bNetTestSawRemoteJoin = false;

	UPROPERTY(Transient)
	TObjectPtr<ACECellActor> CellActor;

	/** -CEShot=<file>: screenshot after the cell settles, then quit. */
	FString ShotPath;
	double ShotTime = 0;
	int32 ShotIndex = 0;
	bool bShotPending = false;
	FRotator ShotBaseRotation = FRotator::ZeroRotator;
	/** Reads the settled eye-adaptation exposure for the screenshot log. */
	TSharedPtr<class FCEExposureProbe, ESPMode::ThreadSafe> ExposureProbe;
	/** Frame timing over the settle period before each screenshot. */
	double ShotFrameSeconds = 0;
	double ShotGpuMs = 0;
	int32 ShotFrames = 0;
};
