// SPDX-License-Identifier: MIT
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Camera/PlayerCameraManager.h"
#include "GameFramework/Pawn.h"

static TAutoConsoleVariable<int32> CVarExteriorRadius(TEXT("ce.Exterior.Radius"), 2,
	TEXT("Exterior cells loaded each way around the viewer (2 = 5 x 5 cells, about 290 m across)."));
static TAutoConsoleVariable<float> CVarExteriorFrameBudget(TEXT("ce.Exterior.FrameBudgetMs"), 4.f,
	TEXT("Game-thread time per frame for turning streamed-in cells into meshes and placing them (milliseconds). Reading and parsing happen on worker threads."));
static TAutoConsoleVariable<float> CVarDebugAutoFly(TEXT("ce.Debug.AutoFly"), 0.f,
	TEXT("Diagnostics: moves the player straight ahead to exercise cell streaming: flies at this speed (game units per second) in no-clip, walks otherwise."));
static TAutoConsoleVariable<float> CVarHitchLog(TEXT("ce.Exterior.HitchLogMs"), 50.f,
	TEXT("Logs outdoor frames longer than this (milliseconds), with how many cells were loading; 0 = off."));
static TAutoConsoleVariable<int32> CVarExteriorMaxLoading(TEXT("ce.Exterior.MaxLoading"), 3,
	TEXT("Exterior cells read and parsed in the background at once."));

ACEExteriorActor::ACEExteriorActor()
{
	PrimaryActorTick.bCanEverTick = true;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));

	// A clear late-morning sky until weather and time of day are read from the game.
	Sun = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Sun"));
	Sun->SetupAttachment(RootComponent);
	Sun->SetMobility(EComponentMobility::Movable);
	Sun->SetIntensity(8.f);
	Sun->SetAtmosphereSunLight(true);
	Sun->SetRelativeRotation(FRotator(-40.f, 135.f, 0.f));
	Sun->SetCastShadows(true);
	Sun->DynamicShadowDistanceMovableLight = 30000.f;
	Atmosphere = CreateDefaultSubobject<USkyAtmosphereComponent>(TEXT("Atmosphere"));
	Atmosphere->SetupAttachment(RootComponent);
	SkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight"));
	SkyLight->SetupAttachment(RootComponent);
	SkyLight->SetMobility(EComponentMobility::Movable);
	SkyLight->bRealTimeCapture = true;
	Fog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("Fog"));
	Fog->SetupAttachment(RootComponent);
	// Light haze. Height fog thins with altitude above the actor (Unreal z = 0), and the Commonwealth's
	// ground sits thousands of units up, so keep the falloff gentle.
	Fog->SetFogDensity(0.002f);
	Fog->SetFogHeightFalloff(0.01f);
	PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcess"));
	PostProcess->SetupAttachment(RootComponent);
	PostProcess->bUnbound = true;
	FPostProcessSettings& S = PostProcess->Settings;
	S.bOverride_AutoExposureBias = true;
	S.AutoExposureBias = -0.7f;
	S.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	S.AutoExposureApplyPhysicalCameraExposure = false;
	S.bOverride_DynamicGlobalIlluminationMethod = true;
	S.DynamicGlobalIlluminationMethod = EDynamicGlobalIlluminationMethod::None;
	S.bOverride_ReflectionMethod = true;
	S.ReflectionMethod = EReflectionMethod::ScreenSpace;
}

FIntPoint ACEExteriorActor::GridAt(const FVector& Location)
{
	const FVector3f Game = CEWorld::ToGamePosition(Location);
	return FIntPoint(FMath::FloorToInt32(Game.X / FFormDatabase::CellSize), FMath::FloorToInt32(Game.Y / FFormDatabase::CellSize));
}

bool ACEExteriorActor::LoadWorld(const FFormKey& World, const FVector& Center, FString& OutError)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> Data = Subsystem ? Subsystem->GetGameData(OutError) : nullptr;
	if (!Data)
	{
		return false;
	}
	FRecordData Record;
	if (!Data->GetDatabase().Read(World, Record, OutError) || Record.Type != CEData::MakeTag("WRLD"))
	{
		OutError = FString::Printf(TEXT("%s is not a worldspace %s"), *World.ToString(), *OutError);
		return false;
	}
	WorldForm = World;
	// DNAM: default land height, default water height.
	Record.Read(CEData::MakeTag("DNAM"), 0, DefaultLandHeight);
	Record.Read(CEData::MakeTag("DNAM"), 4, DefaultWaterHeight);
	DefaultWaterType = Record.GetFormKey(CEData::MakeTag("NAM2"));
	const double Start = FPlatformTime::Seconds();
	const FIntPoint Grid = GridAt(Center);
	// The first batch loads completely (in parallel) before play starts, so there's ground to stand on.
	UpdateCells(Grid, MAX_int32);
	while (Loading.Num() > 0)
	{
		const int32 Before = Loading.Num();
		ContinueLoads(Grid, DBL_MAX);
		if (Loading.Num() == Before)
		{
			FPlatformProcess::Sleep(0.002f); // waiting on worker threads
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Exterior %s (%s): %d cells around (%d, %d) in %.2f s"), *Record.GetString(CEData::MakeTag("EDID")),
		*World.ToString(), Cells.Num(), Grid.X, Grid.Y, FPlatformTime::Seconds() - Start);
	return true;
}

bool ACEExteriorActor::StartGridCell(const FIntPoint& Grid)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(Error);
	const FFormKey Cell = Data ? Data->GetDatabase().FindExteriorCell(WorldForm, Grid) : FFormKey();
	if (Cell.IsNull())
	{
		return false;
	}
	ACECellActor::FExteriorOptions Options;
	Options.PersistentReferences = Data->GetDatabase().GetPersistentReferences(WorldForm, Grid);
	Options.DefaultLandHeight = DefaultLandHeight;
	Options.DefaultWaterHeight = DefaultWaterHeight;
	Options.DefaultWaterType = DefaultWaterType;
	ACECellActor* Actor = GetWorld()->SpawnActor<ACECellActor>();
	Actor->BeginLoadExteriorCell(Cell, Options);
	Loading.Add(Grid, Actor);
	return true;
}

void ACEExteriorActor::ContinueLoads(const FIntPoint& Center, double Deadline)
{
	TArray<FIntPoint> Order;
	Loading.GetKeys(Order);
	Order.Sort([&](const FIntPoint& A, const FIntPoint& B) { return (A - Center).SizeSquared() < (B - Center).SizeSquared(); });
	for (const FIntPoint& Grid : Order)
	{
		if (FPlatformTime::Seconds() > Deadline)
		{
			break;
		}
		ACECellActor* Actor = Loading[Grid];
		FString Error;
		const ACECellActor::ELoadProgress Progress = Actor ? Actor->ContinueLoad(Deadline, Error) : ACECellActor::ELoadProgress::Failed;
		if (Progress == ACECellActor::ELoadProgress::Loading)
		{
			continue;
		}
		Loading.Remove(Grid);
		if (Progress == ACECellActor::ELoadProgress::Failed)
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Exterior cell (%d, %d): %s"), Grid.X, Grid.Y, *Error);
			if (Actor) Actor->Destroy();
			Empty.Add(Grid);
			continue;
		}
		Cells.Add(Grid, Actor);
		const FCEAssetLoadStats& Stats = Actor->GetLoadStats();
		if (Stats.LandLayersMissingTexture > 0 || Stats.LandLayersDropped > 0)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Exterior cell (%d, %d): %d terrain layers, %d without a texture, %d dropped (over six)"),
				Grid.X, Grid.Y, Stats.LandLayers, Stats.LandLayersMissingTexture, Stats.LandLayersDropped);
		}
	}
}

void ACEExteriorActor::UpdateCells(const FIntPoint& Center, int32 MaxStarts)
{
	const int32 Radius = FMath::Clamp(CVarExteriorRadius.GetValueOnGameThread(), 0, 8);
	// Unload cells more than a cell beyond the radius (the extra cell avoids reloading at a boundary).
	auto Far = [&](const FIntPoint& Grid) { const FIntPoint D = Grid - Center; return FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) > Radius + 1; };
	for (TMap<FIntPoint, TObjectPtr<ACECellActor>>* Map : { &Cells, &Loading })
	{
		for (auto It = Map->CreateIterator(); It; ++It)
		{
			if (Far(It->Key))
			{
				if (It->Value)
				{
					It->Value->Destroy();
				}
				It.RemoveCurrent();
			}
		}
	}
	// Start missing cells, nearest first.
	TArray<FIntPoint> Missing;
	for (int32 Y = -Radius; Y <= Radius; ++Y)
	{
		for (int32 X = -Radius; X <= Radius; ++X)
		{
			const FIntPoint Grid = Center + FIntPoint(X, Y);
			if (!Cells.Contains(Grid) && !Loading.Contains(Grid) && !Empty.Contains(Grid))
			{
				Missing.Add(Grid);
			}
		}
	}
	Missing.Sort([&](const FIntPoint& A, const FIntPoint& B) { return (A - Center).SizeSquared() < (B - Center).SizeSquared(); });
	int32 Started = 0;
	for (const FIntPoint& Grid : Missing)
	{
		if (Started >= MaxStarts)
		{
			break;
		}
		if (StartGridCell(Grid))
		{
			++Started;
		}
		else
		{
			Empty.Add(Grid);
		}
	}
}

void ACEExteriorActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (WorldForm.IsNull())
	{
		return;
	}
	const APlayerController* Controller = GetWorld()->GetFirstPlayerController();
	if (!Controller || !Controller->PlayerCameraManager)
	{
		return;
	}
	const float HitchMs = CVarHitchLog.GetValueOnGameThread();
	if (HitchMs > 0.f && DeltaSeconds * 1000.f > HitchMs && GetWorld()->GetTimeSeconds() > 2.0)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Hitch: %.0f ms frame (%d cells loading, %d loaded; last frame's streaming: unload %.1f ms, load %.1f ms)"),
			DeltaSeconds * 1000.f, Loading.Num(), Cells.Num(), LastUnloadMs, LastLoadMs);
	}
	if (const float Fly = CVarDebugAutoFly.GetValueOnGameThread(); Fly > 0.f && Controller->GetPawn())
	{
		APawn* Pawn = Controller->GetPawn();
		const FVector Ahead = FRotator(0, Controller->GetControlRotation().Yaw, 0).Vector();
		if (Pawn->GetActorEnableCollision())
		{
			Pawn->AddMovementInput(Ahead, 1.f); // on foot: walk, so streamed-in collision gets exercised
		}
		else
		{
			Pawn->SetActorLocation(Pawn->GetActorLocation() + Ahead * Fly * CEWorld::UnitsToCm * FMath::Min(DeltaSeconds, 0.1f));
		}
	}
	const FIntPoint Center = GridAt(Controller->PlayerCameraManager->GetCameraLocation());
	double T0 = FPlatformTime::Seconds();
	UpdateCells(Center, FMath::Max(0, CVarExteriorMaxLoading.GetValueOnGameThread() - Loading.Num()));
	const double T1 = FPlatformTime::Seconds();
	ContinueLoads(Center, T1 + CVarExteriorFrameBudget.GetValueOnGameThread() / 1000.0);
	LastUnloadMs = (T1 - T0) * 1000.0;
	LastLoadMs = (FPlatformTime::Seconds() - T1) * 1000.0;
}

void ACEExteriorActor::EndPlay(const EEndPlayReason::Type Reason)
{
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Cells)
	{
		if (Pair.Value)
		{
			Pair.Value->Destroy();
		}
	}
	Cells.Reset();
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Loading)
	{
		if (Pair.Value)
		{
			Pair.Value->Destroy();
		}
	}
	Loading.Reset();
	Super::EndPlay(Reason);
}

ACECellActor* ACEExteriorActor::FindCellAt(const FVector& Location) const
{
	const TObjectPtr<ACECellActor>* Found = Cells.Find(GridAt(Location));
	return Found ? Found->Get() : nullptr;
}

ACECellActor::FActivation ACEExteriorActor::ActivateAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore)
{
	// The viewer's cell first, then its neighbours (a door can belong to the next cell over).
	TArray<ACECellActor*> Order;
	if (ACECellActor* Here = FindCellAt(Start))
	{
		Order.Add(Here);
	}
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Cells)
	{
		const FIntPoint D = Pair.Key - GridAt(Start);
		if (Pair.Value && FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) <= 1)
		{
			Order.AddUnique(Pair.Value);
		}
	}
	for (ACECellActor* Cell : Order)
	{
		ACECellActor::FActivation Result = Cell->ActivateAlong(Start, Direction, Reach, Ignore);
		if (!Result.Description.IsEmpty())
		{
			return Result;
		}
	}
	return ACECellActor::FActivation();
}
