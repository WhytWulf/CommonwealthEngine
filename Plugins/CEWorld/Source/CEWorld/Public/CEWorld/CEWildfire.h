// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "CEData/FormKey.h"
#include "CEWildfire.generated.h"

class ACECellActor;
class UNiagaraComponent;
class UNiagaraSystem;
class UPointLightComponent;

/** One burning object: its fires (Niagara) and the flickering light it casts. */
USTRUCT()
struct FCEBurning
{
	GENERATED_BODY()

	FFormKey Reference;
	FVector LightAt = FVector::ZeroVector;
	float Size = 1.f;
	float Phase = 0.f;
	UPROPERTY()
	TArray<TObjectPtr<UNiagaraComponent>> Fires;
	UPROPERTY()
	TObjectPtr<UPointLightComponent> Light;
};

/**
 * Fire weather (NAC's firestorm and the like, by editor ID): small fires take hold on dead trees, stumps, logs, leaf
 * piles and dead brush near the viewer, and embers blow through the air. Which objects burn comes from the
 * reference and the shared game clock alone, so every player sees the same ones alight; the fires come and go as
 * the storm builds and passes. Drawn with Niagara (/CEWorld/Effects, built by Scripts/CreateEffects.ps1), turned
 * to face downwind.
 */
UCLASS()
class CEWORLD_API UCEWildfireComponent : public USceneComponent
{
	GENERATED_BODY()
public:
	/**
	 * Amount: how much fire weather there is (0..1); Wind: the direction it blows toward (Unreal XY) and its
	 * strength; GameHours: the shared clock (continuous hours).
	 */
	void Update(const FVector& Camera, float Amount, const FVector2D& Wind, float WindStrength, double GameHours,
		const TMap<FIntPoint, TObjectPtr<ACECellActor>>& Cells, float DeltaSeconds);

	/** Whether a weather's editor ID is fire weather (ce.Fire.Weathers). */
	static bool IsFireWeather(const FString& EditorId);

	/** The share of objects burning at a fire amount (deterministic per reference and stretch of game time). */
	static bool ShouldBurn(const FFormKey& Reference, double GameHours, float Amount);

	int32 NumBurning() const { return Burning.Num(); }

private:
	void Ignite(const FFormKey& Reference, const FBox& Box, ACECellActor* Cell);
	void Extinguish(FCEBurning& Item);
	void UpdateEmbers(const FVector& Camera, bool bOn);

	UPROPERTY(Transient)
	TArray<FCEBurning> Burning;
	/** Ember volumes by grid cell around the viewer. */
	UPROPERTY(Transient)
	TMap<FIntPoint, TObjectPtr<UNiagaraComponent>> Embers;
	UPROPERTY(Transient)
	TObjectPtr<UNiagaraSystem> FireSystem;
	UPROPERTY(Transient)
	TObjectPtr<UNiagaraSystem> EmberSystem;
	FRotator WindRotation = FRotator::ZeroRotator;
	double NextScan = 0.0;
	FVector LastScan = FVector(1e30);
	float Time = 0.f;
	bool bLoadFailed = false;
};
