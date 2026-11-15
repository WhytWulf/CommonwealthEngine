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

namespace CEData
{
	CEDATA_API bool ReadTri(TConstArrayView64<uint8> Bytes, FTriMorphs& Out, FString& OutError);
}
