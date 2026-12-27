// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEFire.generated.h"

class ACECharacter;
class ACECellActor;
class UNiagaraComponent;
class UNiagaraSystem;
class UPointLightComponent;

/**
 * Fire and explosions in a fight. The server decides (CEFire.cpp): explosions from the game's data (EXPL: a grenade's
 * blast falling off from its inner to its outer radius, the fire hazard a molotov leaves, HAZD), fires on the ground
 * that burn for a while, hurt and set alight those in them, and creep outward; what catches from them (oil pools and
 * gas traps, which go off; dead brush and leaf piles); characters set alight (ACECharacter::SetOnFire). Every machine
 * draws the flames and their orange light (the game state's multicasts; a burning character's state replicates).
 */
UCLASS()
class COMMONWEALTHENGINE_API UCEFireSystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	static UCEFireSystem* Get(const UObject* WorldContext);

	// ---- server
	/** An explosion (EXPL) at At (Unreal world): its damage, its light and sound, and what it leaves (fire). False if
	 *  Explosion isn't one. */
	/** Near: a reference whose area and cell an object the explosion leaves goes into (else the instigator's or the host's). */
	bool Explode(const FVector& At, const FFormKey& Explosion, ACECharacter* Instigator, const FFormKey& Weapon, const FFormKey& Near = FFormKey());
	/** An explosion record by editor ID (null if none). */
	FFormKey ExplosionNamed(const TCHAR* EditorId) const;
	/** A fire on the ground at At: Radius cm, burning Seconds, hurting those in it (per second). Generation: how many
	 *  times removed from what started it (it creeps outward less each time). */
	void StartFire(const FVector& At, float Radius, float Seconds, float Dps, ACECharacter* Instigator, int32 Generation = 0, const FFormKey& Spell = FFormKey());
	/** Heat at At reaching Radius cm: fuel there (oil, gas) goes off, dry brush catches. */
	void IgniteNear(const FVector& At, float Radius, ACECharacter* Instigator);
	/** Whether At is in a fire now (server). */
	bool IsBurningAt(const FVector& At) const;

	// ---- every machine (from the game state's multicasts)
	void ShowFire(int32 Id, const FVector& At, float Radius, float Seconds);
	void HideFire(int32 Id);
	/** A fire burning, as clients are told of it (Until in server time). */
	struct FBurning { int32 Id = 0; FVector At = FVector::ZeroVector; float Radius = 0.f; double Until = 0.0; };
	/** Server: the fires burning now (late joiners get them through the game state). */
	TArray<FBurning> GetBurning() const;
	/** Clients: the fires the server has burning; ones not shown yet start, extended ones last longer, others go out. */
	/** Fires drawn here now (tests). */
	int32 NumFiresShown() const;
	void ApplyBurning(const TArray<FBurning>& HostFires, double ServerToLocal);
	void ShowExplosion(const FVector& At, float Radius, bool bFire);
	/** A burning character's flames and light (follow it). */
	void ShowBurning(AActor* Actor, bool bBurning);

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }
	virtual void Deinitialize() override;

private:
	struct FPatch
	{
		int32 Id = 0;
		FVector At = FVector::ZeroVector;
		float Radius = 100.f, Dps = 5.f;
		double Until = 0.0, NextTick = 0.0, NextSpread = 0.0;
		int32 Generation = 0;
		TWeakObjectPtr<ACECharacter> Instigator;
		/** What it does to those in it (its hazard's spell); none: Dps, and a chance of catching fire. */
		FFormKey Spell;
	};
	TArray<FPatch> Patches;
	int32 NextId = 1;

	/** What fire sets off or catches on, per loaded cell (found once). */
	struct FFuel
	{
		enum class EKind : uint8 { Oil, Gas, Brush };
		FFormKey Reference;
		FBox Box;
		EKind Kind = EKind::Brush;
		bool bSpent = false;
	};
	TMap<TWeakObjectPtr<ACECellActor>, TArray<FFuel>> Fuel;
	TArray<FFuel>& FuelOf(ACECellActor& Cell);
	void Ignite(FFuel& F, ACECharacter* Instigator);

	// ---- visuals
	struct FFlames
	{
		int32 Id = 0;
		TArray<TWeakObjectPtr<UNiagaraComponent>> Fx;
		TWeakObjectPtr<UPointLightComponent> Light;
		FVector At = FVector::ZeroVector;
		float Radius = 100.f, Phase = 0.f;
		double Until = 0.0, FadeUntil = 0.0;
	};
	TArray<FFlames> Flames;
	struct FBurningFx
	{
		TWeakObjectPtr<AActor> Actor;
		TWeakObjectPtr<UNiagaraComponent> Fx;
		TWeakObjectPtr<UPointLightComponent> Light;
		float Phase = 0.f;
	};
	TArray<FBurningFx> Burning;
	struct FFlash
	{
		TWeakObjectPtr<UPointLightComponent> Light;
		TWeakObjectPtr<UNiagaraComponent> Fx;
		double Start = 0.0;
		float Peak = 0.f;
	};
	TArray<FFlash> Flashes;
	TWeakObjectPtr<AActor> Holder;
	AActor* GetHolder();
	UNiagaraSystem* FireSystem();
	UPointLightComponent* MakeLight(float Radius);
	void TickServer(double Now);
	void TickVisuals(double Now, float DeltaTime);
};
