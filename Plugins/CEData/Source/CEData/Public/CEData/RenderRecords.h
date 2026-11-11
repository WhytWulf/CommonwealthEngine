// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "Templates/Function.h"

struct FRecordData;
class FFormDatabase;
class FLoadOrder;

/**
 * Decoded records needed to draw a cell. Field layouts follow public
 * community documentation (xEdit definitions); where a layout is uncertain
 * the decoder only reads the parts it is sure of and the rest stays default.
 */

/** Position in game units, rotation in radians (as stored). */
struct CEDATA_API FPlacement
{
	FVector3f Position = FVector3f::ZeroVector;
	FVector3f Rotation = FVector3f::ZeroVector;
	float Scale = 1.f;
};

struct CEDATA_API FCellLighting
{
	FColor Ambient = FColor::Black;
	FColor Directional = FColor::Black;
	FColor FogNearColor = FColor::Black;
	FColor FogFarColor = FColor::Black;
	float FogNear = 0.f;
	float FogFar = 0.f;
	float FogPower = 1.f;
	float FogMax = 1.f;
	int32 DirectionalRotationXY = 0;
	int32 DirectionalRotationZ = 0;
	float DirectionalFade = 1.f;
	float LightFadeBegin = 0.f;
	float LightFadeEnd = 0.f;
};

struct CEDATA_API FCellInfo
{
	FFormKey Form;
	FString EditorId;
	bool bInterior = false;
	bool bHasLighting = false;
	FCellLighting Lighting;
	FFormKey LightingTemplate;
};

struct CEDATA_API FLightInfo
{
	uint32 Radius = 0;
	FColor Color = FColor::White;
	uint32 Flags = 0;
	float FalloffExponent = 1.f;
	float FieldOfView = 0.f;
	float NearClip = 0.f;
	float Fade = 1.f;
};

struct CEDATA_API FPlacedReference
{
	FFormKey Form;
	FFormKey Base;
	uint32 Type = 0;
	FPlacement Placement;
	bool bInitiallyDisabled = false;
	bool bDeleted = false;
	/** XRDS: light radius override, 0 = none. */
	float RadiusOverride = 0.f;
};

/** A part of a static collection (SCOL): one base object placed many times. */
struct CEDATA_API FStaticCollectionPart
{
	FFormKey Base;
	TArray<FPlacement> Placements;
};

struct CEDATA_API FBaseObject
{
	FFormKey Form;
	uint32 Type = 0;
	FString EditorId;
	/** Mesh path as stored in MODL, relative to the Meshes folder. */
	FString Model;
	bool bIsLight = false;
	FLightInfo Light;
	TArray<FStaticCollectionPart> Parts;
};

namespace CEData
{
	CEDATA_API bool DecodeCell(const FRecordData& Record, FCellInfo& Out);
	CEDATA_API bool DecodeReference(const FRecordData& Record, FPlacedReference& Out);
	CEDATA_API bool DecodeBaseObject(const FRecordData& Record, FBaseObject& Out);

	/** Data path of a MODL value: "Meshes\\Foo.nif" or "Foo.nif" -> "meshes/foo.nif". */
	CEDATA_API FString MeshDataPath(const FString& Model);

	/**
	 * Engine-defined marker objects (Fallout4.esm forms below 0x800, e.g.
	 * COCMarkerHeading) and editor-only marker meshes ("meshes/marker*").
	 */
	CEDATA_API bool IsMarker(const FBaseObject& Base);
}

/** Everything to draw one cell, flattened. */
struct CEDATA_API FCellRenderList
{
	struct FItem
	{
		FFormKey Reference;
		FFormKey Base;
		uint32 BaseType = 0;
		/** Normalised data path ("meshes/..."), empty for lights without a mesh. */
		FString MeshPath;
		/** The reference's placement. */
		FPlacement Placement;
		/**
		 * For static-collection parts: the part's placement relative to the
		 * collection reference. The renderer composes it with Placement, so the
		 * rotation convention lives in one place.
		 */
		bool bHasLocal = false;
		FPlacement Local;
		bool bIsLight = false;
		FLightInfo Light;
	};

	/** Editor/engine markers (COC, heading, x-markers): not drawn, but useful for placement. */
	struct FMarker
	{
		FFormKey Reference;
		FFormKey Base;
		FString BaseEditorId;
		FPlacement Placement;
	};

	FCellInfo Cell;
	TArray<FItem> Items;
	TArray<FMarker> Markers;

	int32 NumReferences = 0;
	int32 NumDeleted = 0;
	int32 NumInitiallyDisabled = 0;
	int32 NumMissingBase = 0;
	int32 NumNoMesh = 0;
	int32 NumActors = 0;
	int32 NumDecodeErrors = 0;
	/** First few decode errors, for reporting. */
	TArray<FString> Errors;
	int32 NumCollectionsCombined = 0;
	int32 NumCollectionsExpanded = 0;
};

namespace CEData
{
	/**
	 * Builds the render list for a cell. Actors (ACHR) are counted but skipped
	 * for now. Static collections use their combined mesh when MeshExists says
	 * it is available (or when no MeshExists is given), otherwise their parts.
	 */
	CEDATA_API bool BuildCellRenderList(const FFormDatabase& Database, const FFormKey& Cell, FCellRenderList& Out, FString& OutError,
		TFunction<bool(const FString& MeshPath)> MeshExists = nullptr);

	/**
	 * Archives the game mounts, in order: the ini lists (startup, texture index,
	 * resource lists) and then each plugin's "<name> - Main.ba2" and
	 * "<name> - Textures.ba2" in load order. Ini contents are given lowest
	 * priority first (e.g. Fallout4.ini, then Fallout4Custom.ini); later
	 * values override earlier ones per key. Only archives for which Exists()
	 * is true are returned.
	 */
	CEDATA_API TArray<FString> GetArchiveLoadList(TConstArrayView<FString> IniContents, const FLoadOrder& LoadOrder,
		TFunctionRef<bool(const FString& ArchiveFileName)> Exists);
}
