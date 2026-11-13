// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "CEData/FormKey.h"
#include "CEWorld/CECellActor.h"
#include "Async/Future.h"
#include "CEExteriorActor.generated.h"

struct FCEPreparedAssets;
class UStaticMeshComponent;
class UTexture2D;

class UDirectionalLightComponent;
class USkyAtmosphereComponent;
class USkyLightComponent;
class UExponentialHeightFogComponent;
class UPostProcessComponent;

/**
 * An exterior worldspace (the Commonwealth...): the grid cells around the viewer, each an
 * ACECellActor with its terrain and references, plus the sky, sun, fog and exposure they share.
 *
 * Cells stream in as the viewer moves (ce.Exterior.Radius cells each way) and out once they're
 * more than a cell beyond that. Weather and time of day are fixed for now.
 *
 * Beyond the loaded cells, the worldspace's distant LOD: pre-built terrain (.btr) and object (.bto)
 * chunks of 4, 8, 16 and 32 cells, in nested rings around the viewer. LOD materials hide themselves in
 * loaded cells via a mask texture with one texel per cell.
 */
UCLASS()
class CEWORLD_API ACEExteriorActor : public AActor
{
	GENERATED_BODY()

public:
	ACEExteriorActor();

	/** Starts the worldspace around Center (Unreal space): loads the cells around it now. */
	bool LoadWorld(const FFormKey& World, const FVector& Center, FString& OutError);
	const FFormKey& GetWorldSpace() const { return WorldForm; }

	/** Activation across the loaded cells (see ACECellActor::ActivateAlong). */
	ACECellActor::FActivation ActivateAlong(const FVector& Start, const FVector& Direction, float Reach, const AActor* Ignore);
	/** The loaded cell containing a position (Unreal space), or null. */
	ACECellActor* FindCellAt(const FVector& Location) const;
	int32 NumLoadedCells() const { return Cells.Num(); }

	/** Grid square (game units / 4096) of an Unreal-space position. */
	static FIntPoint GridAt(const FVector& Location);

	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;

private:
	/** Unloads far cells and starts loading missing ones nearest Center (at most MaxStarts more in flight). */
	void UpdateCells(const FIntPoint& Center, int32 MaxStarts);
	/** Starts a grid square's background load; false if the worldspace has no cell there. */
	bool StartGridCell(const FIntPoint& Grid);
	/** Works on loading cells, nearest Center first, until Deadline. */
	void ContinueLoads(const FIntPoint& Center, double Deadline);

	/** Distant LOD: picks the chunks wanted around Center and starts loading missing ones. */
	void UpdateLod(const FIntPoint& Center);
	/** Turns loaded LOD chunks into components until Deadline; drops unwanted chunks once nothing is loading. */
	void ContinueLod(double Deadline);
	void SetCellLoaded(const FIntPoint& Grid, bool bLoaded);
	void FlushLodMask();
	FString LodPath(const FIntVector& Chunk, bool bObjects) const;
	/** The object chunk drawn with a terrain chunk (a coarser one for the finest levels), or X = 0 for none. */
	FIntVector LodObjectChunk(const FIntVector& Chunk) const;

	FFormKey WorldForm;
	/** Lower-case worldspace editor ID: the LOD files' folder and prefix. */
	FString WorldName;
	FString LodWaterNoise;
	float DefaultLandHeight = 0.f;
	FIntPoint LastCenter = FIntPoint(MAX_int32, MAX_int32);
	double LastUnloadMs = 0, LastLoadMs = 0;
	float DefaultWaterHeight = 0.f;
	FFormKey DefaultWaterType;

	UPROPERTY(Transient)
	TMap<FIntPoint, TObjectPtr<ACECellActor>> Cells;
	/** Cells still loading (not yet placed). */
	UPROPERTY(Transient)
	TMap<FIntPoint, TObjectPtr<ACECellActor>> Loading;
	/** Grid squares with no cell, or whose cell failed to load: not retried. */
	TSet<FIntPoint> Empty;

	/** LOD chunks (level, X, Y) on screen, terrain and objects. */
	UPROPERTY(Transient)
	TMap<FIntVector, TObjectPtr<UStaticMeshComponent>> LodTerrain;
	UPROPERTY(Transient)
	TMap<FIntVector, TObjectPtr<UStaticMeshComponent>> LodObjects;
	struct FLodLoad
	{
		FIntVector Chunk;
		TFuture<TSharedPtr<FCEPreparedAssets>> Task;
		TSharedPtr<FCEPreparedAssets> Prepared;
	};
	TArray<FLodLoad> LodLoads;
	TSet<FIntVector> LodWanted;
	FIntPoint LodCenter = FIntPoint(MAX_int32, MAX_int32);
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LodMask;
	TArray<uint8> LodMaskData;
	bool bLodMaskDirty = false;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UDirectionalLightComponent> Sun;
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USkyAtmosphereComponent> Atmosphere;
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USkyLightComponent> SkyLight;
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UExponentialHeightFogComponent> Fog;
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPostProcessComponent> PostProcess;
};
