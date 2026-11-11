// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "CEData/FormKey.h"
#include "CEWorld/CEAssetCache.h"
#include "CECellActor.generated.h"

class UInstancedStaticMeshComponent;
class UPostProcessComponent;
class ULocalLightComponent;

/** One loaded interior cell: instanced meshes and lights built from the cell's render list. */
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
	/** Interiors use fixed exposure (ce.ExposureBias) so dark rooms aren't auto-brightened into glare. */
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPostProcessComponent> PostProcess;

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
