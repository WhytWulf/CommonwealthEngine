// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEMirrors.generated.h"

class UPlanarReflectionComponent;

/**
 * Mirrors that reflect the room: the game draws a mirror's glass with a cubemap's shine (its material's environment
 * map, masked by its specular map); here the nearest mirror in view gets a planar reflection, so the player sees
 * themselves in it, face and all (the body hidden from its own first-person view is drawn in reflections). The glass
 * is drawn metallic where its specular map is bright, rough where its gloss is low: grime and cracks dull it.
 *
 * One reflection at a time (each one draws the scene again); ce.Render.Mirrors 0 turns them off.
 */
UCLASS()
class CEWORLD_API UCEMirrorSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	/** A mirror's glass placed by Owner (a cell): its middle, the way it faces and its reach, in the world. */
	void Add(const UObject* Owner, const FVector& Center, const FVector& Normal, double Radius);
	void RemoveAll(const UObject* Owner);
	int32 Num() const { return Mirrors.Num(); }

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UCEMirrorSubsystem, STATGROUP_Tickables); }
	virtual void Deinitialize() override;

private:
	struct FMirror
	{
		TWeakObjectPtr<const UObject> Owner;
		FVector Center;
		FVector Normal;
		double Radius;
	};
	TArray<FMirror> Mirrors;
	UPROPERTY(Transient)
	TObjectPtr<AActor> ReflectionActor;
	UPROPERTY(Transient)
	TObjectPtr<UPlanarReflectionComponent> Reflection;
	int32 Shown = INDEX_NONE;
};
