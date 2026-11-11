// SPDX-License-Identifier: MIT
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/RenderRecords.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<float> CVarExposureBias(TEXT("ce.ExposureBias"), 0.f,
		TEXT("Manual exposure bias (EV) for interior cells."));
	TAutoConsoleVariable<float> CVarLightIntensity(TEXT("ce.LightIntensity"), 3.f,
		TEXT("Unreal light intensity for a game light with fade 1.0."));
	TAutoConsoleVariable<float> CVarAmbientScale(TEXT("ce.AmbientScale"), 1.f,
		TEXT("Multiplier on the cell's ambient colour (added to surfaces as emissive)."));

	// LIGH DATA flags.
	constexpr uint32 LightNegative = 0x4;
	constexpr uint32 LightOffByDefault = 0x20;
	constexpr uint32 LightShadowSpot = 0x400;
	constexpr uint32 LightShadowHemi = 0x800;
	constexpr uint32 LightShadowOmni = 0x1000;
	constexpr uint32 LightNonShadowSpot = 0x4000;
}

ACECellActor::ACECellActor()
{
	PrimaryActorTick.bCanEverTick = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent->SetMobility(EComponentMobility::Static);
	PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcess"));
	PostProcess->SetupAttachment(RootComponent);
	PostProcess->bUnbound = true;
	FPostProcessSettings& Settings = PostProcess->Settings;
	Settings.bOverride_AutoExposureMethod = true;
	Settings.AutoExposureMethod = AEM_Manual;
	Settings.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	Settings.AutoExposureApplyPhysicalCameraExposure = false;
	Settings.bOverride_AutoExposureBias = true;
}

bool ACECellActor::LoadCell(const FFormKey& Cell, FString& OutError)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!Subsystem)
	{
		OutError = TEXT("no game instance");
		return false;
	}
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(OutError);
	if (!Data)
	{
		return false;
	}

	double Start = FPlatformTime::Seconds();
	const FDataVfs& Vfs = Data->GetVfs();
	FCellRenderList List;
	if (!CEData::BuildCellRenderList(Data->GetDatabase(), Cell, List, OutError, [&](const FString& Path) { return Vfs.Exists(Path); }))
	{
		return false;
	}
	const double ListTime = FPlatformTime::Seconds() - Start;

	TArray<FString> MeshPaths;
	for (const FCellRenderList::FItem& Item : List.Items)
	{
		if (!Item.MeshPath.IsEmpty()) MeshPaths.Add(Item.MeshPath);
	}
	UCEAssetCache* Cache = Subsystem->GetAssetCache();
	// The game lights in roughly gamma space; treat the ambient bytes as plain 0-1 values.
	const FColor Ambient = List.Cell.Lighting.Ambient;
	Cache->SetAmbient(FLinearColor(Ambient.R / 255.f, Ambient.G / 255.f, Ambient.B / 255.f) * CVarAmbientScale.GetValueOnGameThread());
	PostProcess->Settings.AutoExposureBias = CVarExposureBias.GetValueOnGameThread();
	Cache->LoadMeshes(MeshPaths, LoadStats);

	Start = FPlatformTime::Seconds();
	TMap<UStaticMesh*, UInstancedStaticMeshComponent*> ByMesh;
	for (const FCellRenderList::FItem& Item : List.Items)
	{
		FTransform World = CEWorld::ToUnrealTransform(Item.Placement);
		if (Item.bHasLocal)
		{
			World = CEWorld::ToUnrealTransform(Item.Local) * World;
		}

		if (UStaticMesh* Mesh = Item.MeshPath.IsEmpty() ? nullptr : Cache->FindMesh(Item.MeshPath))
		{
			UInstancedStaticMeshComponent*& Component = ByMesh.FindOrAdd(Mesh);
			if (!Component)
			{
				Component = NewObject<UInstancedStaticMeshComponent>(this);
				Component->SetMobility(EComponentMobility::Static);
				Component->SetStaticMesh(Mesh);
				Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				Component->SetupAttachment(RootComponent);
				MeshComponents.Add(Component);
			}
			Component->AddInstance(World, /*bWorldSpace*/ true);
			++InstanceCount;
			Bounds += Mesh->GetBounds().GetBox().TransformBy(World);
		}

		if (Item.bIsLight && !(Item.Light.Flags & (LightNegative | LightOffByDefault)) && Item.Light.Radius > 0)
		{
			const bool bSpot = (Item.Light.Flags & (LightShadowSpot | LightNonShadowSpot)) != 0;
			ULocalLightComponent* Light = nullptr;
			if (bSpot)
			{
				USpotLightComponent* Spot = NewObject<USpotLightComponent>(this);
				Spot->SetOuterConeAngle(FMath::Clamp(Item.Light.FieldOfView * 0.5f, 1.f, 89.f));
				Spot->SetInnerConeAngle(FMath::Clamp(Item.Light.FieldOfView * 0.35f, 0.f, 89.f));
				Light = Spot;
			}
			else
			{
				Light = NewObject<UPointLightComponent>(this);
			}
			UPointLightComponent* Point = CastChecked<UPointLightComponent>(Light);
			Point->bUseInverseSquaredFalloff = false;
			Point->LightFalloffExponent = FMath::Max(0.1f, Item.Light.FalloffExponent);
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetAttenuationRadius(float(Item.Light.Radius * CEWorld::UnitsToCm));
			Light->SetLightColor(FLinearColor(FColor(Item.Light.Color.R, Item.Light.Color.G, Item.Light.Color.B)));
			Light->SetIntensity(FMath::Max(0.f, Item.Light.Fade) * CVarLightIntensity.GetValueOnGameThread());
			Light->SetCastShadows((Item.Light.Flags & (LightShadowSpot | LightShadowHemi | LightShadowOmni)) != 0);
			// Spot lights shine along the reference's forward (+Y in game space).
			FTransform LightTransform = World;
			if (bSpot)
			{
				const FVector Forward = World.GetRotation().RotateVector(FVector(0, -1, 0));
				LightTransform.SetRotation(Forward.ToOrientationQuat());
			}
			LightTransform.SetScale3D(FVector::OneVector);
			Light->SetupAttachment(RootComponent);
			Light->SetWorldTransform(LightTransform);
			Lights.Add(Light);
		}
	}
	for (UInstancedStaticMeshComponent* Component : MeshComponents)
	{
		Component->RegisterComponent();
	}
	for (ULocalLightComponent* Light : Lights)
	{
		Light->RegisterComponent();
	}

	for (const FCellRenderList::FMarker& Marker : List.Markers)
	{
		if (Marker.BaseEditorId.Equals(TEXT("COCMarkerHeading"), ESearchCase::IgnoreCase))
		{
			bHasEntry = true;
			EntryLocation = CEWorld::ToUnrealPosition(Marker.Placement.Position) + FVector(0, 0, 120);
			EntryRotation = CEWorld::ToUnrealRotation(Marker.Placement.Rotation).Rotator();
			EntryRotation.Pitch = EntryRotation.Roll = 0;
			break;
		}
	}

	UE_LOG(LogCEWorld, Log, TEXT("Cell %s (%s): %d refs -> %d items, %d markers; %d meshes built (%d failed), %d shapes, %d effect shapes skipped, ")
		TEXT("%d materials (%d .bgsm missing), %d textures (%d missing, %d failed, %.0f MB); %d instances in %d components, %d lights. ")
		TEXT("List %.2fs, parse %.2fs, build %.2fs, place %.2fs"),
		*List.Cell.EditorId, *Cell.ToString(), List.NumReferences, List.Items.Num(), List.Markers.Num(),
		LoadStats.MeshesBuilt, LoadStats.MeshesFailed, LoadStats.Shapes, LoadStats.EffectShapesSkipped,
		LoadStats.Materials, LoadStats.MaterialFilesMissing, LoadStats.Textures, LoadStats.TexturesMissing, LoadStats.TexturesFailed,
		LoadStats.TextureBytes / (1024.0 * 1024.0), InstanceCount, MeshComponents.Num(), Lights.Num(),
		ListTime, LoadStats.ParseSeconds, LoadStats.BuildSeconds, FPlatformTime::Seconds() - Start);
	for (const FString& Error : LoadStats.Errors)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("  %s"), *Error);
	}
	return true;
}

bool ACECellActor::GetEntryPoint(FVector& OutLocation, FRotator& OutRotation) const
{
	if (bHasEntry)
	{
		OutLocation = EntryLocation;
		OutRotation = EntryRotation;
		return true;
	}
	if (Bounds.IsValid)
	{
		OutLocation = Bounds.GetCenter();
		OutRotation = FRotator::ZeroRotator;
		return true;
	}
	return false;
}
