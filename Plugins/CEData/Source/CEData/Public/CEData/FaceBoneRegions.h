// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/** How far a face sculpt region moves one bone: per axis, at -1 (Minima) and +1 (Maxima). Game units and degrees. */
struct CEDATA_API FFaceRegionBone
{
	FName Bone;
	FVector3f MinPosition = FVector3f::ZeroVector, MaxPosition = FVector3f::ZeroVector;
	FVector3f MinRotation = FVector3f::ZeroVector, MaxRotation = FVector3f::ZeroVector;
	FVector3f MinScale = FVector3f::ZeroVector, MaxScale = FVector3f::ZeroVector;
};

/**
 * A face sculpt region ("Nose - Tip", "Jaw - Outer"...) from a race's facial bone regions file
 * (meshes/actors/character/characterassets/<race editor id>facialboneregions<male|female>.txt, JSON): its id (an NPC_
 * FMRI value), name, and the face bones it moves.
 */
struct CEDATA_API FFaceRegion
{
	uint32 Id = 0;
	FString Name;
	TArray<FFaceRegionBone> Bones;
	bool bNeck = false;
	/** What character creation ties to it: the race's morph group whose presets are its types ("Nose"), the race's
	 *  morph sliders it moves (MSID ids; "Eyelids - Top"), the head part it colours ("Eyes"), the tint group it
	 *  colours ("Brows"). Empty when there's none. */
	FString MorphGroup;
	TArray<uint32> MorphSliders;
	FString HeadPartType;
	FString TintGroup;
};

/** A region's setting (NPC_ FMRS): position, rotation (each axis -1..1) and scale (-1..1). */
struct CEDATA_API FFaceRegionValue
{
	uint32 Id = 0;
	FVector3f Position = FVector3f::ZeroVector;
	FVector3f Rotation = FVector3f::ZeroVector;
	float Scale = 0.f;
};

/** One bone's sculpt offset in game terms: translation (units), rotation (degrees, XYZ), scale added to 1. */
struct CEDATA_API FFaceBoneOffset
{
	FName Bone;
	FVector3f Translation = FVector3f::ZeroVector;
	FVector3f RotationDegrees = FVector3f::ZeroVector;
	FVector3f Scale = FVector3f::ZeroVector;
};

namespace CEData
{
	CEDATA_API bool ParseFaceRegions(const FString& Json, TArray<FFaceRegion>& Out, FString& OutError);
	/** The regions file for a race (by editor id) and sex: "meshes/actors/character/characterassets/humanracefacialboneregionsmale.txt". */
	CEDATA_API FString FaceRegionsPath(const FString& RaceEditorId, bool bFemale);
	/**
	 * Bone offsets for region settings: each value v on an axis moves v * Maxima when positive, -v * Minima when negative
	 * (Minima are negative). A bone in several set regions gets their sum. Unknown region ids are skipped.
	 */
	CEDATA_API TArray<FFaceBoneOffset> FaceBoneOffsets(TConstArrayView<FFaceRegion> Regions, TConstArrayView<FFaceRegionValue> Values);
}
