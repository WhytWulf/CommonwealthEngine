// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/** A Havok animation skeleton (hkaSkeleton): bones, their parents and the reference pose, in game units. */
struct CEDATA_API FHavokSkeleton
{
	FString Name;
	TArray<FString> Bones;
	/** Parent bone of each bone (INDEX_NONE for a root). */
	TArray<int32> Parents;
	/** Each bone's rest transform relative to its parent. */
	TArray<FTransform3f> ReferencePose;
};

/**
 * A Havok animation (hkaAnimation + hkaAnimationBinding), decoded to a pose per frame. Transforms are each track's
 * bone relative to its parent, in game units (as FHavokSkeleton::ReferencePose).
 */
struct CEDATA_API FHavokAnimation
{
	float Duration = 0.f;
	/** Seconds between frames; poses are sampled at 0, FrameDuration, ... up to Duration. */
	float FrameDuration = 1.f / 30.f;
	int32 NumFrames = 0;
	int32 NumTracks = 0;
	/** The skeleton bone (index in the bound skeleton) each track moves. */
	TArray<int32> TrackToBone;
	/** Name of the skeleton the binding was made for (the root bone's name, in the game's files). */
	FString SkeletonName;
	/** Additive animations (blend hint) add to a pose instead of replacing it. */
	bool bAdditive = false;
	/** Poses: Frames[Frame * NumTracks + Track]. */
	TArray<FTransform3f> Frames;
	/** Root motion (hkaDefaultAnimatedReferenceFrame): position (game units) and heading (radians, in W) over Duration, evenly sampled. */
	TArray<FVector4f> RootMotion;

	const FTransform3f& Pose(int32 Frame, int32 Track) const { return Frames[Frame * NumTracks + Track]; }
};

namespace CEData
{
	/** The first hkaSkeleton in a packfile (an actor's skeleton.hkx). */
	CEDATA_API bool ReadHavokSkeleton(TConstArrayView<uint8> Packfile, FHavokSkeleton& Out, FString& OutError);
	/** The first animation in a packfile and its binding, decoded to poses. Spline-compressed and interleaved animations. */
	CEDATA_API bool ReadHavokAnimation(TConstArrayView<uint8> Packfile, FHavokAnimation& Out, FString& OutError);
}
