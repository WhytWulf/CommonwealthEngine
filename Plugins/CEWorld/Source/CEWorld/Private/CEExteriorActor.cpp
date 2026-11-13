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

static TAutoConsoleVariable<int32> CVarExteriorRadius(TEXT("ce.Exterior.Radius"), 2,
	TEXT("Exterior cells loaded each way around the viewer (2 = 5 x 5 cells, about 290 m across)."));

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
	const double Start = FPlatformTime::Seconds();
	const FIntPoint Grid = GridAt(Center);
	UpdateCells(Grid, MAX_int32);
	UE_LOG(LogCEWorld, Log, TEXT("Exterior %s (%s): %d cells around (%d, %d) in %.2f s"), *Record.GetString(CEData::MakeTag("EDID")),
		*World.ToString(), Cells.Num(), Grid.X, Grid.Y, FPlatformTime::Seconds() - Start);
	return true;
}

bool ACEExteriorActor::LoadGridCell(const FIntPoint& Grid)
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
	ACECellActor* Actor = GetWorld()->SpawnActor<ACECellActor>();
	if (!Actor->LoadExteriorCell(Cell, Options, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Exterior cell (%d, %d) %s: %s"), Grid.X, Grid.Y, *Cell.ToString(), *Error);
		Actor->Destroy();
		return false;
	}
	Cells.Add(Grid, Actor);
	const FCEAssetLoadStats& Stats = Actor->GetLoadStats();
	if (Stats.LandLayersMissingTexture > 0 || Stats.LandLayersDropped > 0)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Exterior cell (%d, %d): %d terrain layers, %d without a texture, %d dropped (over six)"),
			Grid.X, Grid.Y, Stats.LandLayers, Stats.LandLayersMissingTexture, Stats.LandLayersDropped);
	}
	return true;
}

void ACEExteriorActor::UpdateCells(const FIntPoint& Center, int32 MaxLoads)
{
	const int32 Radius = FMath::Clamp(CVarExteriorRadius.GetValueOnGameThread(), 0, 8);
	// Unload cells more than a cell beyond the radius (the extra cell avoids reloading at a boundary).
	for (auto It = Cells.CreateIterator(); It; ++It)
	{
		const FIntPoint D = It->Key - Center;
		if (FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) > Radius + 1)
		{
			if (It->Value)
			{
				It->Value->Destroy();
			}
			It.RemoveCurrent();
		}
	}
	// Load missing cells, nearest first.
	TArray<FIntPoint> Missing;
	for (int32 Y = -Radius; Y <= Radius; ++Y)
	{
		for (int32 X = -Radius; X <= Radius; ++X)
		{
			const FIntPoint Grid = Center + FIntPoint(X, Y);
			if (!Cells.Contains(Grid) && !Empty.Contains(Grid))
			{
				Missing.Add(Grid);
			}
		}
	}
	Missing.Sort([&](const FIntPoint& A, const FIntPoint& B) { return (A - Center).SizeSquared() < (B - Center).SizeSquared(); });
	for (int32 i = 0; i < Missing.Num() && i < MaxLoads; ++i)
	{
		if (!LoadGridCell(Missing[i]))
		{
			Empty.Add(Missing[i]);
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
	// One new cell per frame keeps the hitches short while walking.
	UpdateCells(GridAt(Controller->PlayerCameraManager->GetCameraLocation()), 1);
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
