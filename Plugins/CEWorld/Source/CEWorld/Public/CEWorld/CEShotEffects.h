// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEShotEffects.generated.h"

class UStaticMeshComponent;
class UPointLightComponent;
class UNiagaraComponent;
class UMaterialInstanceDynamic;

/**
 * What shooting looks like, on each machine for itself (cosmetic; the server's multicasts say what was fired): a
 * round's tracer streaking from the muzzle to where it stopped, the muzzle's flash, a flamer's stream of fire.
 * Pooled: a firefight reuses a handful of components rather than spawning actors.
 */
UCLASS()
class CEWORLD_API UCEShotEffects : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	/** A round from From that stopped at To (a hit, or its range), with a flash at the muzzle. */
	static void Shot(const UObject* WorldContext, const FVector& From, const FVector& To);
	/** A flamer's stream from From along Dir, kept up for Seconds (renewed while it fires). One per Owner. */
	static void Flame(const UObject* WorldContext, const AActor* Owner, const FVector& From, const FVector& Dir, float Seconds);

	/**
	 * A round that flies (a bloatfly's maggot, a missile): its model (mesh data path) from From at Velocity (cm/s), falling
	 * at Gravity (cm/s²), until it meets something solid or someone (not Shooter) or Seconds pass. The server decides what
	 * it hits; this is how it looks on the way.
	 */
	static void Projectile(const UObject* WorldContext, const AActor* Shooter, const FVector& From, const FVector& Velocity, float Gravity, const FString& Model, float Seconds);

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }
	virtual void Deinitialize() override;

private:
	AActor* GetHolder();
	struct FTracer
	{
		TWeakObjectPtr<UStaticMeshComponent> Mesh;
		FVector From = FVector::ZeroVector, To = FVector::ZeroVector;
		double Start = 0.0;
	};
	struct FFlash
	{
		TWeakObjectPtr<UPointLightComponent> Light;
		double Until = 0.0;
	};
	struct FStream
	{
		TWeakObjectPtr<UNiagaraComponent> Component;
		TWeakObjectPtr<const AActor> Owner;
		double Until = 0.0;
		/** The stream's orange glow, a little way along it; and where it's pointed. */
		TWeakObjectPtr<UPointLightComponent> Light;
		FVector From = FVector::ZeroVector, Dir = FVector::ForwardVector;
		float Glow = 0.f, Phase = 0.f;
	};
	struct FFlying
	{
		TWeakObjectPtr<UStaticMeshComponent> Mesh;
		TWeakObjectPtr<const AActor> Shooter;
		FVector At = FVector::ZeroVector, Velocity = FVector::ZeroVector;
		float Gravity = 0.f;
		double Until = 0.0;
	};
	TArray<FFlying> Flying;
	/** Components live on this actor (so they stay referenced); everything here is weak. */
	TWeakObjectPtr<AActor> Holder;
	TArray<FTracer> Tracers;
	TArray<TWeakObjectPtr<UStaticMeshComponent>> FreeTracers;
	TArray<FFlash> Flashes;
	TArray<TWeakObjectPtr<UPointLightComponent>> FreeFlashes;
	TArray<FStream> Streams;
};
