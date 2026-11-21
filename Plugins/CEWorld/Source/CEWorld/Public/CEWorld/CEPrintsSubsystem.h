// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEPrintsSubsystem.generated.h"

class UTextureRenderTarget2D;
class UMaterialInstanceDynamic;
class UPrimitiveComponent;

/** A print's shape (M_CE_PrintStamp): a boot or shoe, a paw/hoof/crater (round with a rim), something laid or dragged. */
enum class ECEPrintShape : uint8 { Foot, Round, Oval };

/** One print pressed into the ground. */
struct FCEPrint
{
	/** Where on the ground (Unreal space) and the way its front points (Unreal yaw, degrees). */
	FVector Location = FVector::ZeroVector;
	float Yaw = 0.f;
	/** Its size (cm): front to back, side to side. */
	float Length = 28.f, Width = 11.f;
	/** How far it presses (1: a full print) and how much of what's there it replaces (0..1). */
	float Depth = 1.f, Strength = 1.f;
	ECEPrintShape Shape = ECEPrintShape::Foot;
};

/**
 * Prints in the ground: feet, paws, things that land, roll or are dragged, shots. Drawn into a top-down map round the
 * camera (RT_CE_Prints, tiling the world) that fades over ce.Prints.Seconds; the surface materials show it as hollows
 * in snow and in wet ground (elsewhere it shows nothing). Local only: every machine presses its own prints from what
 * it sees (animation events, physics, replicated shots), so nothing is sent for them.
 */
UCLASS()
class CEWORLD_API UCEPrintsSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Presses a print (ignored outside the map's window round the camera). */
	static void Add(const UObject* WorldContext, const FCEPrint& Print);
	/** A simulated body (clutter, a ragdoll): leaves marks where it lands, rolls or is dragged while it's awake. */
	static void TrackBody(UPrimitiveComponent* Body);

	virtual void Tick(float DeltaSeconds) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UCEPrintsSubsystem, STATGROUP_Tickables); }
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }
	virtual void Deinitialize() override;

	/** The map's width (cm): it repeats every this many cm. */
	static constexpr double Span = 4096.0;

private:
	TArray<FCEPrint> Pending;
	UPROPERTY()
	TObjectPtr<UTextureRenderTarget2D> Target;
	UPROPERTY()
	TObjectPtr<UMaterialInstanceDynamic> Fade;
	/** One per print drawn in a frame (a canvas draws them all later, each with its own values). */
	UPROPERTY()
	TArray<TObjectPtr<UMaterialInstanceDynamic>> Stamps;
	bool bReady = false, bFailed = false;
	FVector2D Centre = FVector2D::ZeroVector;
	bool bCentred = false;
	double FadeDue = 0.0;
	/** Bodies being watched: where each was, how fast it fell, where it last left a mark. */
	struct FBody
	{
		FVector Last = FVector::ZeroVector;
		double FallSpeed = 0.0;
		FVector LastMark = FVector(1e12);
	};
	TMap<TWeakObjectPtr<UPrimitiveComponent>, FBody> Bodies;

	bool Prepare();
	void WatchBodies(float DeltaSeconds, const FVector& Camera);
	void Draw(double Now);
};
