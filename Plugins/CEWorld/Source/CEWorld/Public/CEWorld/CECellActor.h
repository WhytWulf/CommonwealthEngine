// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "CEData/FormKey.h"
#include "CEWorld/CEAssetCache.h"
#include "CECellActor.generated.h"

class UInstancedStaticMeshComponent;
class UMaterialInstanceDynamic;
class UPostProcessComponent;
class USkyLightComponent;
class UTextureCube;
class ULocalLightComponent;
struct FCellRenderList;

/**
 * One loaded interior cell: instanced meshes and lights built from the cell's
 * render list, plus the cell's look: directional ambient (a sky light whose
 * cubemap holds the six face colours, so screen-space AO darkens it), fog and
 * the image space's eye adaptation and colour grading.
 *
 * Lighting mode (ce.Lighting): 0 = game-style (the cell's ambient light, no
 * dynamic GI, screen-space AO and reflections), 1 = Lumen (global
 * illumination from the lights; the cell ambient is scaled by
 * ce.LumenAmbientScale so it isn't counted twice).
 */
UCLASS()
class CEWORLD_API ACECellActor : public AActor
{
	GENERATED_BODY()

public:
	ACECellActor();

	/** Builds the cell's contents. Blocks while meshes and textures load. */
	bool LoadCell(const FFormKey& Cell, FString& OutError);

	/** Where a player entering the cell starts: the COC marker, else the middle of the geometry. */
	bool GetEntryPoint(FVector& OutLocation, FRotator& OutRotation) const;

	const FCEAssetLoadStats& GetLoadStats() const { return LoadStats; }
	int32 NumInstances() const { return InstanceCount; }
	int32 NumLights() const { return Lights.Num(); }

private:
	/** Cell ambient (sky light), exposure, grading and fog. */
	void ApplyCellLook(const FCellRenderList& List);

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPostProcessComponent> PostProcess;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> Fog;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USkyLightComponent> Ambient;

	UPROPERTY(Transient)
	TObjectPtr<UTextureCube> AmbientCube;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> MeshComponents;

	UPROPERTY(Transient)
	TArray<TObjectPtr<ULocalLightComponent>> Lights;

	FCEAssetLoadStats LoadStats;
	int32 InstanceCount = 0;
	bool bHasEntry = false;
	FVector EntryLocation = FVector::ZeroVector;
	FRotator EntryRotation = FRotator::ZeroRotator;
	FBox Bounds = FBox(ForceInit);
};
