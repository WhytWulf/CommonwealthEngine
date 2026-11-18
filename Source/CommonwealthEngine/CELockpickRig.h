// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "PreviewScene.h"
#include "CELockpickRig.generated.h"

/**
 * The game's lockpicking models (Interface\LockPicking\LockPickLock01.nif: frame, lock cylinder, screwdriver;
 * LockPick01.nif: the bobby pin), posed by their own sequences (Intro, Rotate; PickDamage, PickBreak) in a preview
 * world of their own (their own lights; none of the game's fog, sky or image space) and captured into a texture the
 * lockpicking screen shows. Client only; one while the screen is up.
 */
UCLASS()
class ACELockpickRig : public AActor
{
	GENERATED_BODY()

public:
	ACELockpickRig();

	/** Loads the models and makes the capture (Width x Height); false if the models aren't in the game data. */
	bool Build(int32 Width, int32 Height);
	/**
	 * Poses everything: Since the screen opened (the lock's intro) and PickSince this pin went in (its intro), the pick's angle (degrees, 0 up, + right), the lock's turn
	 * (0..1 of its 90 degrees), how hard the pick strains (0..1: it shakes) and seconds since it broke (< 0: whole).
	 */
	void Pose(float Since, float PickSince, float PickDegrees, float Turn, float Strain, float Broken);
	class UTextureRenderTarget2D* GetTarget() const { return Target; }
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;

private:
	struct FPiece
	{
		const struct FCEAnimatedModel* Model = nullptr;
		TArray<class UStaticMeshComponent*> Parts;
	};
	bool BuildPiece(class UCEAssetCache& Cache, const FString& Path, FPiece& Out);
	void PosePiece(const FPiece& Piece, const struct FNifSequence* Sequence, float Time, const FTransform& World);
	FPiece Lock;
	FPiece Pick;
	/** Where the keyhole is (Unreal, relative to the rig): what the pick and lock turn about (the Y axis). */
	FVector Keyhole = FVector::ZeroVector;

	UPROPERTY()
	TObjectPtr<class USceneCaptureComponent2D> Capture;
	UPROPERTY()
	TObjectPtr<class UTextureRenderTarget2D> Target;
	UPROPERTY()
	TArray<TObjectPtr<class UPointLightComponent>> Lights;
	UPROPERTY()
	TArray<TObjectPtr<class UActorComponent>> Owned;
	/** The rig's own world (see the class comment). */
	TUniquePtr<class FPreviewScene> Scene;
};
