// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * A FaceGen morph file (.tri, "FRTRI003"), as head parts' chargen morphs use: the base mesh's vertex count and, per
 * named morph, an offset for every vertex (game units, mesh space). Layout, worked out from the game's files: a 64-byte
 * header (magic, vertices, triangles, quads, labelled vertices, labelled surface points, UVs, extension flags,
 * difference morphs, stat morphs, stat morph vertices), the vertices and stat morph vertices (3 floats each),
 * triangles (3 ints), quads (4 ints), UVs (2 floats) and their triangle/quad indices (when there are UVs), then the
 * difference morphs: a length-prefixed name, a scale, and per vertex three int16s times the scale.
 */
struct CEDATA_API FTriMorphs
{
	int32 NumVertices = 0;
	TMap<FString, TArray<FVector3f>> Morphs;
};

/** One morph of a body morph file: the vertices it moves (index in the NIF shape) and their offsets (game units). */
struct CEDATA_API FBodyTriMorph
{
	TArray<int32> Vertices;
	TArray<FVector3f> Offsets;
};

/**
 * A body morph file (BodySlide's .tri, "PIRT"), named by a body or clothing NIF's "BODYTRI" extra data: per NIF shape
 * name, its morphs by slider name ("Boobs Big", "Waist"...); names compare without case. Layout, worked out from the
 * files: magic, u16 shape count, then per shape a u8-length name and u16 morph count, per morph a u8-length name, a
 * float scale, u16 vertex count and per vertex u16 index + three int16s times the scale. A section of UV morphs follows
 * in the same shape (two int16s per vertex); it isn't kept.
 */
struct CEDATA_API FBodyTriMorphs
{
	TMap<FString, TMap<FString, FBodyTriMorph>> Shapes;
};

namespace CEData
{
	CEDATA_API bool ReadTri(TConstArrayView64<uint8> Bytes, FTriMorphs& Out, FString& OutError);
	CEDATA_API bool ReadBodyTri(TConstArrayView64<uint8> Bytes, FBodyTriMorphs& Out, FString& OutError);
}
