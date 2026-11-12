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
class UExponentialHeightFogComponent;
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

	/** Where a player entering the cell stands (feet): the COC marker, else the middle of the geometry. */
	bool GetEntryPoint(FVector& OutLocation, FRotator& OutRotation) const;

	const FCEAssetLoadStats& GetLoadStats() const { return LoadStats; }
	int32 NumInstances() const { return InstanceCount; }
	int32 NumLights() const { return Lights.Num(); }

	virtual void Tick(float DeltaSeconds) override;

private:
	/** Cell ambient (sky light), exposure, grading and fog. */
	void ApplyCellLook(const FCellRenderList& List);

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UPostProcessComponent> PostProcess;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> Fog;

	UPROPERTY(VisibleAnywhere)
	TObjectPtr<USkyLightComponent> Ambient;

	/** Volumetric fog: a faint haze the cell's lights scatter in (halos, light shafts). Adds no colour of its own. */
	UPROPERTY(VisibleAnywhere)
	TObjectPtr<UExponentialHeightFogComponent> Haze;

	UPROPERTY(Transient)
	TObjectPtr<UTextureCube> AmbientCube;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> MeshComponents;

	UPROPERTY(Transient)
	TArray<TObjectPtr<ULocalLightComponent>> Lights;

	/**
	 * Room and portal visibility, as the game does it: only rooms seen from the
	 * camera's room through portals are drawn. Meshes and lights are grouped by
	 * the set of rooms they touch (a bit mask; 0 = outside every room, always drawn).
	 */
	struct FCullRoom
	{
		FTransform ToWorld;
		FVector Extents;
		double Volume = 0;
		/** Rooms open to this one without a portal. */
		TArray<int32> Linked;
	};
	struct FCullPortal
	{
		FVector Corners[4];
		FVector Center;
		FVector Normal;
		double HalfWidth = 0, HalfHeight = 0;
		int32 RoomA = INDEX_NONE;
		int32 RoomB = INDEX_NONE;
	};
	uint64 RoomMask(const FBox& WorldBox) const;
	int32 FindCameraRoom(const FVector& Location) const;
	/** Rooms visible from the camera, as a mask; all bits when the camera is outside every room. */
	uint64 ComputeVisibleRooms(const FVector& Location, const FMatrix& ViewProjection) const;
	void ApplyRoomVisibility(uint64 Visible);

	TArray<FCullRoom> CullRooms;
	TArray<FCullPortal> CullPortals;
	TArray<uint64> MeshComponentRooms;
	TArray<uint64> LightRooms;
	uint64 AppliedVisibleRooms = 0;
	bool bVisibilityApplied = false;
	int32 LastCameraRoom = -2;

	FCEAssetLoadStats LoadStats;
	int32 InstanceCount = 0;
	bool bHasEntry = false;
	FVector EntryLocation = FVector::ZeroVector;
	FRotator EntryRotation = FRotator::ZeroRotator;
	FBox Bounds = FBox(ForceInit);
};
