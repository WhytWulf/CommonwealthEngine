// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Skeletal adjustments (SAF, the Screen Archer Menu's F4SE framework, SAF.dll), done by the engine when the mod is
 * installed: scripts (SAMFormer during AAF scenes, PenPos) put named sets of bone offsets on actors, read from
 * Data/F4SE/Plugins/SAF/Adjustments/<name>.json or made on the spot, and the actor is drawn with them on top of its
 * animation (as the body's own shape is: translation added in the parent's space, rotation on top, scale multiplied).
 *
 * Adjustment files, as mods ship them: version 1 is { "name", "version": 1, "transforms": { node: transform } }, the
 * older ones just { node: transform }. A transform is x, y, z (game units), yaw, pitch, roll (degrees) and scale,
 * numbers or numbers in strings, any of them missing.
 */
struct CEWORLD_API FCESafTransform
{
	FVector3f Position = FVector3f::ZeroVector;
	float Yaw = 0.f, Pitch = 0.f, Roll = 0.f;
	float Scale = 1.f;

	bool IsIdentity() const;
	/** As a bone offset on the engine's skeletons (Unreal space), Weight of the way (an adjustment's scale). */
	FTransform3f ToBoneOffset(float Weight = 1.f) const;
	bool operator==(const FCESafTransform& O) const = default;
	/** For script saves (CEScriptSave.cpp). */
	friend FArchive& operator<<(FArchive& Ar, FCESafTransform& T) { return Ar << T.Position << T.Yaw << T.Pitch << T.Roll << T.Scale; }
};

struct CEWORLD_API FCESafAdjustment
{
	int32 Handle = 0;
	FString Name;
	/** The plugin that made it (RemoveModAdjustments), "" for none. */
	FString Esp;
	/** The adjustment file it was loaded from ("" if made by a script). */
	FString File;
	FString Type = TEXT("Default");
	float Scale = 1.f;
	/** Node -> its offset, in the order set. */
	TArray<TPair<FString, FCESafTransform>> Nodes;

	const FCESafTransform* Find(const FString& Node) const;
	void Set(const FString& Node, const FCESafTransform& T);
	void Reset(const FString& Node);
	friend FArchive& operator<<(FArchive& Ar, FCESafAdjustment& A) { return Ar << A.Handle << A.Name << A.Esp << A.File << A.Type << A.Scale << A.Nodes; }
};

/** An actor's adjustments, in the order made, and what was changed last (Revision rises with each change). */
struct CEWORLD_API FCESafActor
{
	TArray<FCESafAdjustment> Adjustments;
	FVector2f EyeCoords = FVector2f::ZeroVector;
	int32 Revision = 0;

	FCESafAdjustment* Find(int32 Handle);
	const FCESafAdjustment* Find(int32 Handle) const;
	/** Every node's offset in the order applied (a bone in more than one adjustment is listed for each). */
	TArray<TPair<FName, FTransform3f>> BoneOffsets() const;
	/** (Revision isn't saved: a loaded actor's counts on from where its character last drew it; see CEScriptSave.cpp.) */
	friend FArchive& operator<<(FArchive& Ar, FCESafActor& A) { return Ar << A.Adjustments << A.EyeCoords; }
};

namespace CESaf
{
	/** Reads an adjustment file; false if it isn't one. OutName: its "name" ("" for the older files). */
	CEWORLD_API bool Parse(const FString& Json, FString& OutName, TArray<TPair<FString, FCESafTransform>>& OutNodes);
	/** Writes one as version 1 (with a "type" field if Type is given: "pose" for SAM's poses). */
	CEWORLD_API FString Write(const FString& Name, TConstArrayView<TPair<FString, FCESafTransform>> Nodes, const TCHAR* Type = nullptr);
	/** "Data/F4SE/Plugins/SAF/Adjustments/<Name>.json" as a data path (lower case; Name may have folders, a .json or not). */
	CEWORLD_API FString AdjustmentPath(const FString& Name, const TCHAR* Folder = TEXT("adjustments"));
	/** Whether a script's or the menu's file name stays where it's put: relative, no ".." segment, no ':' or wildcard. */
	CEWORLD_API bool IsSafeName(const FString& Name);
	/** <SavedRoot>/<folder>/<name>.json (lower case, folders kept), or "" if Name isn't safe or the path would leave
	 *  <SavedRoot>/<folder>. SavedRoot: Saved/Setups/<setup>/SAF. */
	CEWORLD_API FString SavedFilePath(const FString& SavedRoot, const FString& Name, const TCHAR* Folder = TEXT("adjustments"));
	/** Whether a full path on disk is a file under <SavedRoot>/<folder> (after collapsing ".."). */
	CEWORLD_API bool IsSavedFile(const FString& SavedRoot, const FString& Path, const TCHAR* Folder);
}
