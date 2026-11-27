// SPDX-License-Identifier: MIT
#include "CEWorld/CEShotEffects.h"
#include "Components/PointLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/GameInstance.h"
#include "HAL/IConsoleManager.h"

namespace
{
	/** How fast a tracer travels (slower than a real round, so it reads), and how long its streak is (cm). */
	TAutoConsoleVariable<float> CVarTracerSpeed(TEXT("ce.Fx.TracerSpeed"), 30000.f, TEXT("How fast shots' tracers streak (cm/s); low to look at them."));
	constexpr double TracerLength = 260.0;
	constexpr double FlashSeconds = 0.05;
	const TCHAR* const TracerMaterialPath = TEXT("/CEWorld/Materials/M_CE_Tracer.M_CE_Tracer");
	const TCHAR* const FlamerSystemPath = TEXT("/CEWorld/Effects/NS_CE_Flamer.NS_CE_Flamer");
}

void UCEShotEffects::Deinitialize()
{
	if (AActor* H = Holder.Get()) H->Destroy();
	Holder.Reset();
	Super::Deinitialize();
}

TStatId UCEShotEffects::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UCEShotEffects, STATGROUP_Tickables);
}

AActor* UCEShotEffects::GetHolder()
{
	if (AActor* H = Holder.Get()) return H;
	FActorSpawnParameters Params;
	Params.ObjectFlags |= RF_Transient;
	AActor* H = GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
	if (!H) return nullptr;
	USceneComponent* Root = NewObject<USceneComponent>(H, TEXT("Root"));
	H->SetRootComponent(Root);
	Root->RegisterComponent();
	Holder = H;
	return H;
}

void UCEShotEffects::Shot(const UObject* WorldContext, const FVector& From, const FVector& To)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	if (!Self || World->GetNetMode() == NM_DedicatedServer || FVector::DistSquared(From, To) < 1.0) return;
	AActor* H = Self->GetHolder();
	if (!H) return;
	const double Now = World->GetTimeSeconds();
	// The tracer.
	UStaticMeshComponent* Mesh = nullptr;
	while (!Mesh && Self->FreeTracers.Num()) Mesh = Self->FreeTracers.Pop().Get();
	if (!Mesh)
	{
		static TWeakObjectPtr<UStaticMesh> Cylinder;
		if (!Cylinder.IsValid()) Cylinder = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
		UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, TracerMaterialPath);
		if (!Cylinder.IsValid() || !Material) return;
		Mesh = NewObject<UStaticMeshComponent>(H);
		Mesh->SetStaticMesh(Cylinder.Get());
		Mesh->SetMaterial(0, Material);
		Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Mesh->SetCastShadow(false);
		Mesh->SetMobility(EComponentMobility::Movable);
		Mesh->SetupAttachment(H->GetRootComponent());
		Mesh->RegisterComponent();
	}
	Mesh->SetVisibility(false);
	Self->Tracers.Add({ Mesh, From, To, Now });
	// The flash.
	UPointLightComponent* Light = nullptr;
	while (!Light && Self->FreeFlashes.Num()) Light = Self->FreeFlashes.Pop().Get();
	if (!Light)
	{
		Light = NewObject<UPointLightComponent>(H);
		Light->SetCastShadows(false);
		Light->SetLightColor(FLinearColor(1.f, 0.62f, 0.3f));
		Light->SetAttenuationRadius(450.f);
		Light->SetMobility(EComponentMobility::Movable);
		Light->SetupAttachment(H->GetRootComponent());
		Light->RegisterComponent();
	}
	Light->SetWorldLocation(From);
	Light->SetIntensity(6000.f);
	Light->SetVisibility(true);
	Self->Flashes.Add({ Light, Now + FlashSeconds });
}

void UCEShotEffects::Flame(const UObject* WorldContext, const AActor* Owner, const FVector& From, const FVector& Dir, float Seconds)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	if (!Self || World->GetNetMode() == NM_DedicatedServer || Dir.IsNearlyZero()) return;
	AActor* H = Self->GetHolder();
	if (!H) return;
	const double Until = World->GetTimeSeconds() + Seconds;
	const FRotator Facing = FRotationMatrix::MakeFromZ(Dir.GetSafeNormal()).Rotator();
	for (FStream& S : Self->Streams)
	{
		UNiagaraComponent* C = S.Component.Get();
		if (S.Owner.Get() != Owner || !C) continue;
		C->SetWorldLocationAndRotation(From, Facing);
		if (!C->IsActive()) C->Activate(true);
		S.Until = Until;
		S.From = From;
		S.Dir = Dir.GetSafeNormal();
		return;
	}
	static TWeakObjectPtr<UNiagaraSystem> System;
	if (!System.IsValid()) System = LoadObject<UNiagaraSystem>(nullptr, FlamerSystemPath);
	if (!System.IsValid()) return;
	UNiagaraComponent* C = NewObject<UNiagaraComponent>(H);
	C->SetAsset(System.Get());
	C->SetAutoDestroy(false);
	C->SetupAttachment(H->GetRootComponent());
	C->SetWorldLocationAndRotation(From, Facing);
	C->RegisterComponent();
	C->Activate(true);
	FStream& S = Self->Streams.AddDefaulted_GetRef();
	S.Component = C;
	S.Owner = Owner;
	S.Until = Until;
	S.From = From;
	S.Dir = Dir.GetSafeNormal();
	S.Phase = FMath::FRand() * 100.f;
	UPointLightComponent* Light = NewObject<UPointLightComponent>(H);
	Light->SetIntensityUnits(ELightUnits::Candelas);
	Light->SetLightColor(FLinearColor(1.f, 0.45f, 0.12f));
	Light->SetAttenuationRadius(1100.f);
	Light->SetSourceRadius(60.f);
	Light->SetCastShadows(false);
	Light->SetIntensity(0.f);
	Light->SetupAttachment(H->GetRootComponent());
	Light->RegisterComponent();
	S.Light = Light;
}

void UCEShotEffects::Projectile(const UObject* WorldContext, const AActor* Shooter, const FVector& From, const FVector& Velocity, float Gravity, const FString& Model, float Seconds)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	if (!Self || World->GetNetMode() == NM_DedicatedServer || Model.IsEmpty()) return;
	UCEWorldSubsystem* WorldData = World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = WorldData ? WorldData->GetAssetCache() : nullptr;
	AActor* H = Self->GetHolder();
	if (!Cache || !H) return;
	UStaticMesh* Mesh = Cache->FindMesh(Model);
	if (!Mesh)
	{
		FCEAssetLoadStats Stats;
		Cache->LoadMeshes({ Model }, Stats);
		Mesh = Cache->FindMesh(Model);
	}
	if (!Mesh) return;
	UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(H);
	C->SetStaticMesh(Mesh);
	C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	C->SetMobility(EComponentMobility::Movable);
	C->SetupAttachment(H->GetRootComponent());
	C->SetWorldLocation(From);
	C->RegisterComponent();
	Self->Flying.Add({ C, Shooter, From, Velocity, Gravity, World->GetTimeSeconds() + Seconds });
}

void UCEShotEffects::Tick(float DeltaTime)
{
	const double Now = GetWorld()->GetTimeSeconds();
	for (int32 i = Flying.Num() - 1; i >= 0; --i)
	{
		FFlying& F = Flying[i];
		UStaticMeshComponent* C = F.Mesh.Get();
		const FVector Next = F.At + F.Velocity * DeltaTime;
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEProjectileFx), false, F.Shooter.Get());
		FCollisionObjectQueryParams Objects;
		Objects.AddObjectTypesToQuery(ECC_WorldStatic);
		Objects.AddObjectTypesToQuery(ECC_Pawn);
		const bool bHit = GetWorld()->LineTraceSingleByObjectType(Hit, F.At, Next, Objects, Params);
		if (!C || bHit || Now >= F.Until)
		{
			if (C) C->DestroyComponent();
			Flying.RemoveAtSwap(i);
			continue;
		}
		F.At = Next;
		F.Velocity.Z -= F.Gravity * DeltaTime;
		// The game's models point along their +Y (imported mirrored in Y: Unreal's -Y).
		C->SetWorldLocationAndRotation(F.At, FRotationMatrix::MakeFromY(-F.Velocity.GetSafeNormal()).Rotator());
	}
	for (int32 i = Tracers.Num() - 1; i >= 0; --i)
	{
		FTracer& T = Tracers[i];
		UStaticMeshComponent* Mesh = T.Mesh.Get();
		const FVector Path = T.To - T.From;
		const double Total = Path.Size();
		// The streak's head runs from the muzzle to the end, its tail TracerLength behind (no further back than the muzzle).
		const double Head = (Now - T.Start) * FMath::Max(100.f, CVarTracerSpeed.GetValueOnGameThread());
		if (!Mesh || Head - TracerLength >= Total)
		{
			if (Mesh) { Mesh->SetVisibility(false); FreeTracers.Add(Mesh); }
			Tracers.RemoveAtSwap(i);
			continue;
		}
		const FVector Dir = Path / Total;
		const double A = FMath::Clamp(Head - TracerLength, 0.0, Total), B = FMath::Clamp(Head, 0.0, Total);
		if (B - A < 1.0) { Mesh->SetVisibility(false); continue; }
		// The engine's cylinder: 100 cm tall along Z, 100 cm across.
		Mesh->SetWorldTransform(FTransform(FRotationMatrix::MakeFromZ(Dir).ToQuat(), T.From + Dir * ((A + B) * 0.5), FVector(0.018, 0.018, (B - A) / 100.0)));
		Mesh->SetVisibility(true);
	}
	for (int32 i = Flashes.Num() - 1; i >= 0; --i)
	{
		UPointLightComponent* Light = Flashes[i].Light.Get();
		if (Light && Now < Flashes[i].Until) continue;
		if (Light) { Light->SetVisibility(false); FreeFlashes.Add(Light); }
		Flashes.RemoveAtSwap(i);
	}
	for (FStream& S : Streams)
	{
		UNiagaraComponent* C = S.Component.Get();
		if (C && C->IsActive() && Now >= S.Until) C->Deactivate(); // the flames already thrown burn out
		// Its glow: up quickly while it fires, dying down with the flames after; flickering.
		const float Want = Now < S.Until ? 1.f : 0.f;
		S.Glow = FMath::FInterpTo(S.Glow, Want, DeltaTime, Want > S.Glow ? 12.f : 3.f);
		if (UPointLightComponent* L = S.Light.Get())
		{
			const float Flicker = 0.75f + 0.15f * FMath::Sin(float(Now) * 9.f + S.Phase) + 0.1f * FMath::FRand();
			L->SetWorldLocation(S.From + S.Dir * 250.0);
			L->SetIntensity(S.Glow * 260.f * Flicker);
			L->SetVisibility(S.Glow > 0.01f);
		}
	}
}
