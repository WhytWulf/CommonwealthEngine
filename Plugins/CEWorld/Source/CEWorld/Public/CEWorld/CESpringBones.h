// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "BonePose.h"

struct FNifCloth;
struct FNifClothCollider;
struct FNifNode;
struct FOcbpConfig;
struct FReferenceSkeleton;

/**
 * Secondary motion: bones that lag behind, bounce and swing as the body moves, on top of the animation. Two kinds:
 *  - jiggle: a point at the bone's centre of mass pulled back to where the animation puts it by a spring; the bone
 *    moves and turns by how far the point trails (body physics configs: OCBP's bones and settings);
 *  - swing: cloth bone chains (coats' CLOTH_BN_COAT_A_001...005 columns, which the game's cloth simulation moved):
 *    each row trails its animated place, hangs its link's length from the row above, and turns the cloth with it.
 * Lengths in cm, times in seconds. Each machine runs its own (nothing is sent: it's how things look, not where).
 */
struct CEWORLD_API FCESpringBone
{
	FName Bone;
	/** Pull back to the animated place (1/s²), extra pull growing with distance (1/(cm s²)), velocity damping (1/s). */
	float Stiffness = 0.f;
	float Stiffness2 = 0.f;
	float Damping = 0.f;
	/** Downward pull (cm/s²) beyond what the animation shows. */
	float Gravity = 0.f;
	/** Furthest the point trails, per axis of the bone. */
	FVector3f MaxOffset = FVector3f(10.f);
	/** Jiggle: the point's place in the bone's frame; how much of the trail moves the bone (per axis); how much turns it. */
	FVector3f CenterOfMass = FVector3f::ZeroVector;
	FVector3f Linear = FVector3f(1.f);
	FVector3f Rotational = FVector3f::ZeroVector;
	/** Swing: the row above in this list (INDEX_NONE: the top row, which stays where the animation puts it). */
	bool bSwing = false;
	int32 ChainParent = INDEX_NONE;
};

/** A capsule on a bone that swinging rows stay out of (a coat's legs, the head under physics hair). Bone frame, cm. */
struct CEWORLD_API FCESpringCollider
{
	FName Bone;
	FVector3f Start = FVector3f::ZeroVector;
	FVector3f End = FVector3f::ZeroVector;
	float StartRadius = 0.f;
	float EndRadius = 0.f;
};

/**
 * A model's authored cloth (FNifCloth) ready to simulate: particles in cm, each carried by up to two body bones (where
 * the body would take it), linked, kept within reach of where they're carried; the bones it moves each ride a triangle.
 */
struct CEWORLD_API FCEClothMesh
{
	struct FParticle
	{
		float InvMass = 1.f;
		float Radius = 0.f;
		/** How far it may stray from where the body carries it (cm), negative: any distance. */
		float MaxDistance = -1.f;
		/** How far along its normal, outward and inward (negative), it may stray (cm). */
		float MaxNormal = 0.f, MinNormal = 0.f;
		/** Its rest normal (pointing away from the body) in its first carrying bone's frame. */
		FVector3f LocalNormal = FVector3f::UpVector;
		static constexpr int32 MaxCarriers = 4;
		FName Bones[MaxCarriers];
		float Weights[MaxCarriers] = { 1.f, 0.f, 0.f, 0.f };
		/** Its rest place in each carrying bone's frame. */
		FVector3f Local[MaxCarriers] = { FVector3f::ZeroVector, FVector3f::ZeroVector, FVector3f::ZeroVector, FVector3f::ZeroVector };
	};
	struct FLink { int32 A = 0, B = 0; float Rest = 0.f, MinLength = 0.f, Stiffness = 1.f; };
	/** A bone it moves: its rest transform relative to the frame of the triangle starting at Triangles[Corner]. */
	struct FBone { FName Name; int32 Corner = 0; FTransform Local; };
	TArray<FParticle> Particles;
	TArray<FLink> Links;
	TArray<int32> Triangles;
	TArray<FBone> Bones;
	float RangeStiffness = 1.f;
	/** Downward pull (cm/s²). */
	float Gravity = 980.f;
};

struct CEWORLD_API FCESpringBoneSet
{
	/** Chain parents come before their rows. */
	TArray<FCESpringBone> Bones;
	TArray<FCESpringCollider> Colliders;
	TArray<FCEClothMesh> Cloth;
	bool IsEmpty() const { return Bones.IsEmpty() && Cloth.IsEmpty(); }
};

namespace CEWorld
{
	/**
	 * A body physics config's bones for one actor (FOcbpConfig::BonesFor), as springs: OCBP's settings mapped onto
	 * ours (its stiffness, damping, maxoffset, cogOffset, linear and rotational per axis; game units to cm, its axes to
	 * ours). Only bones the skeleton has.
	 */
	CEWORLD_API void AddOcbpSprings(const TArray<TPair<FString, TMap<FString, float>>>& Bones, const FReferenceSkeleton& Skeleton, FCESpringBoneSet& Out);
	/**
	 * Cloth bone chains in a model's skeleton: bones named for cloth and numbered (coats' CLOTH_BN_COAT_A_001, _002...,
	 * physics hair's Hair_L_Cloth00, 01...) grouped by the rest of the name, each row hanging from the nearest row above
	 * it in its group (a row with none above is the chain's top). Only bones the leader's skeleton doesn't have (Leader
	 * null: all).
	 */
	CEWORLD_API void AddClothChains(const FReferenceSkeleton& Skeleton, const FReferenceSkeleton* Leader, FCESpringBoneSet& Out);
	/**
	 * The model's cloth colliders (FNifMesh::ClothColliders) on bones the skeleton has, in their bones' frames: Nodes are
	 * the model's own (where it places those bones).
	 */
	/**
	 * A model's authored cloth (FNifCloth: what the game simulates) on the skeleton: its particles carried by the body
	 * bones the cloth data gives them, else by the nearest of the model's own body bones (SkinBones, not the ones the
	 * cloth moves); Nodes the model's (its bones' rest places). Returns how many bones it moves (0: none it can, or ce.Physics.AuthoredCloth is off).
	 */
	CEWORLD_API int32 AddCloth(const FNifCloth& Cloth, TConstArrayView<FNifNode> Nodes, TConstArrayView<FString> SkinBones, const FReferenceSkeleton& Skeleton, FCESpringBoneSet& Out);
	CEWORLD_API void AddClothColliders(TConstArrayView<FNifClothCollider> Colliders, TConstArrayView<FNifNode> Nodes, const FReferenceSkeleton& Skeleton, FCESpringBoneSet& Out);
}

/** The springs' state, stepped on the animation thread each time the pose is evaluated. */
struct CEWORLD_API FCESpringSim
{
	/** Moves Set's bones in Pose (local transforms), for a component placed at ComponentToWorld, DeltaSeconds on. */
	void Apply(const FCESpringBoneSet& Set, FCompactPose& Pose, const FTransform& ComponentToWorld, float DeltaSeconds);

private:
	struct FPoint
	{
		FVector Position = FVector::ZeroVector;
		FVector Velocity = FVector::ZeroVector;
		FVector LastTarget = FVector::ZeroVector;
		bool bStarted = false;
	};
	TArray<FPoint> Points;
	TArray<int32> Compact;
	TArray<int32> ColliderCompact;
	struct FClothState
	{
		TArray<FVector> Position, Previous, Carried, CarriedBefore, Normal;
		/** Per particle, its carrying bones' compact indices (MaxCarriers each, INDEX_NONE: none). */
		TArray<int32> Carriers;
		/** The moved bones' compact indices, and their order (parents first). */
		TArray<int32> BoneCompact;
		TArray<int32> BoneOrder;
		bool bStarted = false;
	};
	TArray<FClothState> Cloths;
	const void* MappedSet = nullptr;
	const void* MappedSkeleton = nullptr;
	int32 MappedBones = 0;
	TArray<FTransform> ComponentSpace;
	float LogClock = 0.f;
	double MaxTrail = 0.0;
	FName MaxBone;
	int32 Degenerate = 0;
	int32 Contacts = 0;
};
