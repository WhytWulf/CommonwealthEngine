// SPDX-License-Identifier: MIT
#include "CEWorld/CEMirrors.h"
#include "CEWorld/CEWorldLog.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/PlanarReflectionComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"

namespace
{
	TAutoConsoleVariable<bool> CVarMirrors(TEXT("ce.Render.Mirrors"), true,
		TEXT("The nearest mirror in view reflects the room (a planar reflection: the scene drawn again)."));
	TAutoConsoleVariable<float> CVarMirrorRange(TEXT("ce.Render.MirrorRange"), 1500.f, TEXT("Cm: how near a mirror has to be to reflect."));
	TAutoConsoleVariable<float> CVarMirrorMinSize(TEXT("ce.Render.MirrorMinSize"), 25.f,
		TEXT("Cm: mirrors smaller than this (from the middle to a corner: a car's wing mirror) keep their shine only."));
	TAutoConsoleVariable<float> CVarMirrorQuality(TEXT("ce.Render.MirrorQuality"), 75.f, TEXT("The reflection's resolution, percent of the screen's (25-100)."));
}

void UCEMirrorSubsystem::Add(const UObject* Owner, const FVector& Center, const FVector& Normal, double Radius)
{
	Mirrors.Add({ Owner, Center, Normal, FMath::Max(Radius, 10.0) });
	UE_LOG(LogCEWorld, Log, TEXT("Mirror at %s facing %s (%.0f cm)"), *Center.ToCompactString(), *Normal.ToCompactString(), Radius);
}

void UCEMirrorSubsystem::RemoveAll(const UObject* Owner)
{
	Mirrors.RemoveAll([Owner](const FMirror& M) { return M.Owner.Get() == Owner || !M.Owner.IsValid(); });
	Shown = INDEX_NONE;
}

void UCEMirrorSubsystem::Deinitialize()
{
	if (ReflectionActor) ReflectionActor->Destroy();
	ReflectionActor = nullptr;
	Reflection = nullptr;
	Super::Deinitialize();
}

void UCEMirrorSubsystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	const APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	const APlayerCameraManager* Camera = PC ? PC->PlayerCameraManager.Get() : nullptr;
	int32 Best = INDEX_NONE;
	if (Camera && CVarMirrors.GetValueOnGameThread() && Mirrors.Num())
	{
		const FVector Eye = Camera->GetCameraLocation();
		const FVector Look = Camera->GetCameraRotation().Vector();
		// (The horizontal field of view; the vertical is narrower, so this errs towards showing.)
		const double HalfFov = FMath::DegreesToRadians(FMath::Clamp(Camera->GetFOVAngle(), 10.f, 170.f) * 0.5);
		const double Range = CVarMirrorRange.GetValueOnGameThread();
		double BestDistance = Range;
		for (int32 i = 0; i < Mirrors.Num(); ++i)
		{
			const FMirror& M = Mirrors[i];
			if (M.Radius < CVarMirrorMinSize.GetValueOnGameThread()) continue;
			const FVector To = M.Center - Eye;
			const double Distance = To.Size();
			if (Distance - M.Radius > BestDistance) continue;
			// In front of the glass, and the glass on screen (its reach allowed for).
			if (FVector::DotProduct(-To, M.Normal) <= 1.0) continue;
			if (Distance > M.Radius)
			{
				const double Angle = FMath::Acos(FMath::Clamp(FVector::DotProduct(To / Distance, Look), -1.0, 1.0));
				if (Angle - FMath::Asin(FMath::Min(M.Radius / Distance, 1.0)) > HalfFov) continue;
			}
			BestDistance = FMath::Max(0.0, Distance - M.Radius);
			Best = i;
		}
	}
	if (Best != INDEX_NONE && !Reflection)
	{
		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		ReflectionActor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
		Reflection = NewObject<UPlanarReflectionComponent>(ReflectionActor, TEXT("MirrorReflection"));
		// Only the glass (and what's within a few centimetres of its plane, facing as it does) takes the reflection,
		// not the wall it hangs on.
		Reflection->DistanceFromPlaneFadeoutStart = 2.f;
		Reflection->DistanceFromPlaneFadeoutEnd = 5.f;
		Reflection->AngleFromPlaneFadeStart = 10.f;
		Reflection->AngleFromPlaneFadeEnd = 20.f;
		Reflection->PrefilterRoughness = 0.f;
		Reflection->bShowPreviewPlane = false;
		Reflection->SetMobility(EComponentMobility::Movable);
		ReflectionActor->SetRootComponent(Reflection);
		Reflection->RegisterComponent();
	}
	if (!Reflection) return;
	if (Best == INDEX_NONE)
	{
		if (Reflection->IsVisible()) Reflection->SetVisibility(false);
		Shown = INDEX_NONE;
		return;
	}
	Reflection->ScreenPercentage = FMath::Clamp(CVarMirrorQuality.GetValueOnGameThread(), 25.f, 100.f);
	if (Best != Shown)
	{
		const FMirror& M = Mirrors[Best];
		Reflection->SetWorldLocationAndRotation(M.Center, FRotationMatrix::MakeFromZ(M.Normal).Rotator());
		UE_LOG(LogCEWorld, Log, TEXT("Mirror reflection: the mirror at %s (of %d)"), *M.Center.ToCompactString(), Mirrors.Num());
		Shown = Best;
	}
	if (!Reflection->IsVisible()) Reflection->SetVisibility(true);
}
