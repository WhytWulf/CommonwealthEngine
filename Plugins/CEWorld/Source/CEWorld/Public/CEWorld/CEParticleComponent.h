// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "ProceduralMeshComponent.h"
#include "CEData/NifFile.h"
#include "CEParticleComponent.generated.h"

struct FCEParticleModel;

/**
 * A placed object's particle systems (FCEParticleModel: steam off a pipe, dust and sparks off Vault 111's gear door),
 * simulated on the CPU and drawn as camera-facing cards, one mesh section per system with its effect material.
 * Emitters run on their own controllers' keys, or on a sequence's (SetSequence) while one plays.
 * Placed at the object's transform; simulation is in world space (Unreal units).
 */
UCLASS()
class CEWORLD_API UCEParticleComponent : public UProceduralMeshComponent
{
	GENERATED_BODY()

public:
	UCEParticleComponent(const FObjectInitializer& ObjectInitializer);

	void SetModel(const FCEParticleModel* InModel);
	/** The sequence the object is playing and its time (empty name: none, emitters on their own controllers). */
	void SetSequence(const FString& Name, float Time);
	/** Frames of the object's moving parts in mesh space (emitters on a part ride it); empty = rest. */
	void SetPartFrames(TArray<FNifTransform>&& Frames) { PartFrames = MoveTemp(Frames); }
	/** Hidden objects stop emitting (what's out lives out its life). */
	void SetEmitting(bool bOn) { bEmitting = bOn; }
	bool IsEmitting() const { return bEmitting; }

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	int32 NumLiveParticles() const;

private:
	struct FParticle
	{
		FVector Position;
		FVector Velocity;
		float Age = 0.f;
		float Life = 1.f;
		float Size = 1.f;
		float Angle = 0.f;
		float Spin = 0.f;
		float FrameStart = 0.f;
		float FrameRate = 0.f;
		FLinearColor Color;
	};
	struct FSystemState
	{
		TArray<FParticle> Particles;
		float Owed = 0.f;
		bool bSection = false;
	};

	void Emit(int32 System, FSystemState& State, int32 Count);
	FTransform EmitterToWorld(const FNifParticleSystem& System) const;
	void BuildSections();

	const FCEParticleModel* Model = nullptr;
	TArray<FSystemState> States;
	const FNifSequence* Sequence = nullptr;
	float SequenceTime = 0.f;
	float IdleTime = 0.f;
	TArray<FNifTransform> PartFrames;
	bool bEmitting = true;
	FRandomStream Random;
};
