// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEShotEffects.generated.h"

struct FHitResult;
class UDecalComponent;

class UStaticMeshComponent;
class UPointLightComponent;
class UNiagaraComponent;
class UMaterialInstanceDynamic;

/**
 * What shooting looks like, on each machine for itself (cosmetic; the server's multicasts say what was fired): a
 * round's tracer streaking from the muzzle to where it stopped, the muzzle's flash, a flamer's stream of fire, and
 * where a round strikes: its mark, sound and puff (the weapon's impact data set, by the surface struck).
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

	/**
	 * Server: the impact (IPCT) a round from Weapon makes on what Hit struck: the weapon's impact data set (INAM; else
	 * the game's BulletImpactSet), its entry for the surface's material. With no collision materials, the surface is
	 * guessed from the texture it's drawn with (concrete, metal, wood, dirt...). Null: none.
	 */
	static FFormKey FindImpact(const UObject* WorldContext, const FFormKey& Weapon, const FHitResult& Hit);
	/**
	 * The impact a weapon's impact data set gives a material (MATT): a creature's from its race's impact material
	 * (MaterialActorInsect, MaterialActorSkin), else that material's parents'. None if the set has none for it.
	 */
	static FFormKey FindImpactOnMaterial(const UObject* WorldContext, const FFormKey& Weapon, const FFormKey& Material);
	/** A race's impact material (its NAM4). */
	static FFormKey RaceImpactMaterial(const UObject* WorldContext, const FFormKey& Race);
	/**
	 * Each machine: an impact's mark (a decal of its texture set), sound and a puff of dust or sparks (or its own particle
	 * model's burst, blood), at Where facing Normal. On a character (bOnActor) the mark goes on what's behind it, as the
	 * game's splatter does, not floating where the body was.
	 */
	static void Impact(const UObject* WorldContext, const FVector& Where, const FVector& Normal, const FFormKey& Impact, bool bOnActor = false);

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

	/** An impact as shown: its decal's material (null: no mark), size range (cm), sound and puff. */
	struct FImpactLook
	{
		/** One per cell of the texture (a 2x2 sheet of marks unless its decal data says no subtextures); one is picked per mark. */
		TArray<TWeakObjectPtr<UMaterialInstanceDynamic>, TInlineAllocator<4>> Decals;
		FVector2f Width = FVector2f(6.f, 9.f), Height = FVector2f(6.f, 9.f);
		FFormKey Sound;
		/** 0 none, 1 dust, 2 sparks. */
		uint8 Puff = 1;
		/** Its own model (blood sprays): played as particles, or shown as a mesh for Duration. */
		FString ParticleModel;
		float Duration = 0.25f;
	};
	struct FBurst
	{
		TWeakObjectPtr<class UCEParticleComponent> Component;
		TWeakObjectPtr<UStaticMeshComponent> Mesh;
		FString Sequence;
		float SequenceStart = 0.f;
		double Start = 0.0, End = 0.0;
	};
	TArray<FBurst> Bursts;
	TMap<FFormKey, FImpactLook> ImpactLooks;
	/** An impact data set's entries: the material's editor ID (lower case) and its impact. */
	TMap<FFormKey, TArray<TPair<FString, FFormKey>>> ImpactSets;
	const FImpactLook& LookOf(const FFormKey& Impact);
	/** The marks, oldest first (no more than ce.Fx.ImpactDecals). */
	TArray<TWeakObjectPtr<UDecalComponent>> Decals;
	struct FPuff
	{
		TWeakObjectPtr<UNiagaraComponent> Component;
		double StopAt = 0.0, RemoveAt = 0.0;
	};
	TArray<FPuff> Puffs;
	/** Keeps the decal materials (and their textures) loaded. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> KeptDecalMaterials;
};
