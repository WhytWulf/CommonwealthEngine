// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/SoundRecords.h"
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
	friend FArchive& operator<<(FArchive& Ar, FPlacement& P) { return Ar << P.Position << P.Rotation << P.Scale; }
};

/**
 * Interior lighting from a cell's XCLL or a lighting template (LGTM).
 * Colours are stored sRGB bytes; distances in game units.
 */
struct CEDATA_API FCellLighting
{
	/** XCLL inherit flags: a set bit takes that group of values from the lighting template. */
	enum EInherit : uint32
	{
		InheritAmbient = 0x1,             // ambient and directional ambient colours
		InheritDirectional = 0x2,
		InheritFogColor = 0x4,            // near and far fog colours
		InheritFogNear = 0x8,
		InheritFogFar = 0x10,
		InheritDirectionalRotation = 0x20,
		InheritDirectionalFade = 0x40,
		InheritClipDistance = 0x80,
		InheritFogPower = 0x100,
		InheritFogMax = 0x200,
		InheritLightFadeDistances = 0x400,
		InheritAll = 0x7FF,
	};

	/** Directional ambient faces, in game axes. */
	enum EFace : int32 { XPos, XNeg, YPos, YNeg, ZPos, ZNeg, NumFaces };

	FColor Ambient = FColor::Black;
	/** Ambient colour for surfaces facing each axis direction (the cube the game actually lights with). */
	FColor DirectionalAmbient[NumFaces] = { FColor::Black, FColor::Black, FColor::Black, FColor::Black, FColor::Black, FColor::Black };
	bool bHasDirectionalAmbient = false;
	FColor Specular = FColor::Black;
	float FresnelPower = 1.f;
	FColor Directional = FColor::Black;
	FColor FogNearColor = FColor::Black;
	FColor FogFarColor = FColor::Black;
	float FogNear = 0.f;
	float FogFar = 0.f;
	float FogPower = 1.f;
	float FogMax = 1.f;
	float ClipDistance = 0.f;
	int32 DirectionalRotationXY = 0;
	int32 DirectionalRotationZ = 0;
	float DirectionalFade = 1.f;
	float LightFadeBegin = 0.f;
	float LightFadeEnd = 0.f;
	/** XCLL only (EInherit bits). */
	uint32 InheritFlags = 0;
};

/** Image space (IMGS): eye adaptation, bloom and colour grading for a cell. */
struct CEDATA_API FImageSpace
{
	FFormKey Form;
	FString EditorId;
	float EyeAdaptSpeed = 10.f;
	float BloomThreshold = 0.5f;
	float BloomScale = 0.2f;
	/** Exposure multiplier range the eye adaptation stays within. */
	float ExposureMin = 0.5f;
	float ExposureMax = 15.f;
	float SunlightScale = 1.f;
	float SkyScale = 1.f;
	/** Average scene luminance the eye adaptation aims for. */
	float MiddleGray = 0.18f;
	float Saturation = 1.f;
	float Brightness = 1.f;
	float Contrast = 1.f;
	float TintAmount = 0.f;
	FLinearColor Tint = FLinearColor::White;
	/** Image space modifiers only: their tint, on the picture after its colour is taken down (night vision's green). */
	FLinearColor Gain = FLinearColor::White;
	/** Image space modifiers only: the picture faded towards a colour (fade to black), by FadeAmount. */
	float FadeAmount = 0.f;
	FLinearColor Fade = FLinearColor::Black;
};

/**
 * An image space modifier (IMAD): changes to the image space, as curves over time. Each value has a multiplier and an
 * addend (fields n"IAD" and (n + 0x40)"IAD": 0 eye adaptation speed, 2 bloom threshold, 3 bloom scale, 4/5 the
 * exposure range, 6 sunlight, 7 sky, 0x11 saturation, 0x12 brightness, 0x13 contrast); the tint (TNAM) and fade (NAM3)
 * are colours with an alpha for how much. Keys are (time, value); the colours (time, R, G, B, A).
 */
struct CEDATA_API FImageSpaceModifier
{
	FFormKey Form;
	FString EditorId;
	/** Plays its curves over Duration and ends (explosion flashes, fades); otherwise it holds its first values until
	 *  removed (a scope's night vision, hold at black). */
	bool bAnimated = false;
	float Duration = 0.f;
	struct CEDATA_API FCurve
	{
		TArray<FVector2f> Keys;
		float Eval(float Time, float Default) const;
	};
	static constexpr int32 NumValues = 21;
	FCurve Mult[NumValues], Add[NumValues];
	struct FColorKey { float Time = 0.f; FLinearColor Color; };
	TArray<FColorKey> Tint, Fade;
	static FLinearColor EvalColor(const TArray<FColorKey>& Keys, float Time, const FLinearColor& Default);
	/** Space as this modifier makes it Seconds after it began, at Strength (0..1). */
	void ApplyTo(FImageSpace& Space, float Seconds, float Strength) const;
};

struct CEDATA_API FCellInfo
{
	FFormKey Form;
	FString EditorId;
	bool bInterior = false;
	bool bHasLighting = false;
	FCellLighting Lighting;
	FFormKey LightingTemplate;
	FFormKey ImageSpace;
	/** Exterior water: DATA flag 0x2, at the XCLW height (FLT_MAX or none = the worldspace's default). */
	bool bHasWater = false;
	/** False: use the worldspace's default water height. */
	bool bHasWaterHeight = false;
	float WaterHeight = 0.f;
	/** XCWT; null: the worldspace's water. */
	FFormKey WaterType;
	/** XCMO: the music type played here (null: none / the worldspace's). */
	FFormKey MusicType;
	/** XCAS: the acoustic space (its looping ambience). */
	FFormKey AcousticSpace;
	/** XCLR: the regions an exterior cell is in (weather, sounds, map names). */
	TArray<FFormKey> Regions;
};

/** A water type (WATR) as far as drawing its surface needs. */
struct CEDATA_API FWaterType
{
	FString EditorId;
	FColor ShallowColor = FColor(57, 54, 34);
	FColor DeepColor = FColor(47, 48, 41);
	FColor ReflectionColor = FColor(84, 78, 56);
	/**
	 * DNAM fog: how deep (game units) the water's fog reaches; we read it as the distance the bottom fades out over
	 * (ocean 3007, Sanctuary's creek 471, murky and marsh water 250-300, troughs 18-36). Our reading, not documented.
	 */
	float FogDepth = 8192.f;
	/** Opacity at the surface and at full fog depth (0 = clear). Most types are clear at the surface (0) and opaque deep (1). */
	float ShallowAlpha = 0.f;
	float DeepAlpha = 1.f;
	/** Fog seen from below the surface: colour, strength and the game's near and far distances (game units; near is often negative). */
	FColor UnderwaterColor = FColor(84, 78, 56);
	float UnderwaterFogAmount = 1.f;
	float UnderwaterFogNear = 0.f;
	float UnderwaterFogFar = 1000.f;
	/** Normal maps of the three noise layers (NAM2-4), normalised data paths. */
	FString NoiseTextures[3];
	/** NAM0 "linear velocity" (xEdit): which way and how fast the water flows, game axes. River types point along
	 * their course (ExtCreekSanctuaryWater south, ExtRiverCharlesUpper north); placed pieces with a current (REFR XWCU)
	 * repeat the same vector. Drives the surface noise scroll. */
	FVector2f Scroll = FVector2f::ZeroVector;
	/** XNAM: the spell drinking it casts on the drinker (most water: WaterRadiationDrinking, a little health and rads). */
	FFormKey ConsumeSpell;
	/** YNAM: the spell being in it casts, again and again (WaterRadiationHazard: rads, by its own conditions). */
	FFormKey ContactSpell;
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
	/** NAM0: the gobo (beam pattern) texture a spot light projects (data path), or empty. */
	FString Gobo;
};

struct CEDATA_API FPlacedReference
{
	FFormKey Form;
	FFormKey Base;
	uint32 Type = 0;
	FPlacement Placement;
	bool bInitiallyDisabled = false;
	bool bDeleted = false;
	/** XESP: enabled while this reference is (or, if opposite, while it isn't). Mods hide vanilla objects with
	 * the player as an opposite parent. */
	FFormKey EnableParent;
	bool bEnableParentOpposite = false;
	/** XRDS: light radius offset added to the base light's radius (often negative; like XLIG's offsets). */
	float RadiusOffset = 0.f;
	/** XLIG: per-reference light adjustments, added to the base light's values. */
	float LightFadeOffset = 0.f;
	float LightFovOffset = 0.f;
	/** XPRM primitive (room, portal and occlusion markers): half-extents in game units and shape (1 box, 2 sphere, 3 portal box, 4 plane). */
	FVector3f PrimitiveExtents = FVector3f::ZeroVector;
	uint32 PrimitiveType = 0;
	/** XPOD (portal markers): the two rooms the portal joins. */
	FFormKey PortalOrigin;
	FFormKey PortalDestination;
	/** XLRM (room markers): rooms open to this one without a portal; they're seen together. */
	TArray<FFormKey> LinkedRooms;
	/** XAPR: activating any of these also activates this reference (a button working a lift, a lever a gate). */
	TArray<FFormKey> ActivateParents;
	/** ONAM (doors): starts open. */
	bool bOpenByDefault = false;
	/** XTEL (load doors): the door on the other side and where a traveller arrives (position, rotation; no scale). */
	bool bHasTeleport = false;
	FFormKey TeleportDoor;
	FPlacement TeleportPlacement;
	/** XBSD (bendable splines: wires, ropes): the reference sits halfway along; the ends are at +/- HalfExtents (game units, rotated with the reference). */
	bool bHasSpline = false;
	float SplineSlack = 0.f;
	float SplineThickness = 1.f;
	FVector3f SplineHalfExtents = FVector3f::ZeroVector;
	bool bSplineDetachedEnd = false;
	/**
	 * XRGD (placed skeletons, corpses): a saved ragdoll pose, one entry per Havok body of the mesh in body order:
	 * that body's node transform relative to its parent node (the first relative to the reference), radians.
	 */
	TArray<FPlacement> RagdollPose;
	/** XRGD's first byte per entry (the body or bone it poses). */
	TArray<uint8> RagdollBones;
	/** ACHR flag 0x200: placed as a corpse (the dead in Vault 111's pods). */
	bool bStartsDead = false;
	/** XCNT: how many of the base this reference is (a box of ammo on a shelf). */
	int32 Count = 1;
	/** XMSP: a material swap (MSWP) of its own, over its base's (a car's colour, a cleaner or dirtier wall). */
	FFormKey MaterialSwap;
};

/** Bendable spline type (BNDS): how its wires look and sway. */
struct CEDATA_API FSplineType
{
	float Tiles = 1.f;
	/** Tiles counts per 100 units of length rather than per wire. */
	bool bTilesPerLength = false;
	int32 Slices = 4;
	FLinearColor Color = FLinearColor::White;
	float WindSensibility = 0.f;
	float WindFlexibility = 0.f;
	/** TNAM texture set (TXST). */
	FFormKey TextureSet;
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
	/** MODS: the model's material swap (MSWP), if any. */
	FFormKey ModelSwap;
	bool bIsLight = false;
	FLightInfo Light;
	TArray<FStaticCollectionPart> Parts;
	bool bIsSpline = false;
	/** DOOR FNAM flags (0x02 automatic: a load door that takes you through when you walk into it). */
	uint8 DoorFlags = 0;
	FSplineType Spline;
	/** Activators that are water (ponds, rivers, puddles): ACTI WNAM, the water type (WATR) their surface uses. */
	FFormKey WaterType;
	/** Sounds (SNDR): looping (ACTI/MSTT/TACT SNAM, a sound marker's SDSC, a door's BNAM), activation (ACTI VNAM),
	 *  a door's or container's open and close. */
	FFormKey LoopingSound;
	FFormKey ActivateSound;
	/** Activators that are radios (RADR). */
	bool bIsRadio = false;
	FRadioReceiver Radio;
	FFormKey OpenSound;
	FFormKey CloseSound;
	/** Sound markers (SOUN) with REPT: play every Min-Max seconds instead of once. */
	bool bSoundRepeats = false;
	float SoundRepeatMin = 0.f;
	float SoundRepeatMax = 0.f;
};

namespace CEData
{
	CEDATA_API bool DecodeCell(const FRecordData& Record, FCellInfo& Out);
	CEDATA_API bool DecodeReference(const FRecordData& Record, FPlacedReference& Out);
	CEDATA_API bool DecodeBaseObject(const FRecordData& Record, FBaseObject& Out);
	/** LGTM: same values as a cell's XCLL (no inherit flags). */
	CEDATA_API bool DecodeLightingTemplate(const FRecordData& Record, FCellLighting& Out);
	CEDATA_API bool DecodeWaterType(const FRecordData& Record, FWaterType& Out);
	/**
	 * How far you see through a water type (metres): its fog depth scaled so the Commonwealth's ocean (3007 units)
	 * comes out at 20 m, times Clarity, within 0.5..40 m (our choice; lake ~9 m, Sanctuary's creek ~3 m, murky ~2 m).
	 */
	CEDATA_API float WaterVisibilityMeters(const FWaterType& Type, float Clarity = 1.f);
	/** Light lost per metre (single-layer water extinction): 95% gone over the visibility distance. */
	CEDATA_API float WaterExtinctionPerMeter(const FWaterType& Type, float Clarity = 1.f);
	/**
	 * Per-channel extinction weights (mean 1) for light through the water: red and blue go faster than green, as in
	 * natural coastal water, biased by the type's underwater colour (the channels it lacks fade first). Our model.
	 */
	CEDATA_API FVector3f WaterChannelWeights(const FWaterType& Type);
	CEDATA_API bool DecodeImageSpace(const FRecordData& Record, FImageSpace& Out);
	CEDATA_API bool DecodeImageSpaceModifier(const FRecordData& Record, FImageSpaceModifier& Out);

	/** The cell's lighting with every group whose inherit flag is set taken from the template. */
	CEDATA_API FCellLighting ResolveLighting(const FCellLighting& Cell, const FCellLighting& Template);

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
		/** Disabled when the cell loads (itself or through its enable parent): built hidden, for scripts to enable. */
		bool bStartsDisabled = false;
		bool bIsLight = false;
		FLightInfo Light;
		/** The base's water type, for meshes with a water surface (see FBaseObject::WaterType). */
		FFormKey WaterType;
		/** See FPlacedReference::RagdollPose. */
		TArray<FPlacement> RagdollPose;
		/** See FPlacedReference::Count. */
		int32 Count = 1;
		/** Material swaps (MSWP) it's drawn with, in order: its model's (MODS), then the reference's (XMSP). */
		TArray<FFormKey> MaterialSwaps;
	};

	/** Editor/engine markers (COC, heading, x-markers): not drawn, but useful for placement. */
	struct FMarker
	{
		FFormKey Reference;
		FFormKey Base;
		FString BaseEditorId;
		FPlacement Placement;
		/** The base's record type (STAT, FURN for sit/lean markers, IDLM for idle markers...). */
		uint32 BaseType = 0;
		/** The reference's primitive (XPRM), if any: half extents (game units) and shape (1 box, 2 sphere...). */
		FVector3f PrimitiveExtents = FVector3f::ZeroVector;
		uint32 PrimitiveType = 0;
		/** Disabled when the cell loads (a script may enable it). */
		bool bStartsDisabled = false;
	};

	/**
	 * Room bounds (an oriented box) and the portals joining rooms. The game
	 * draws only the rooms visible from the camera's room through portals.
	 */
	struct FRoom
	{
		FFormKey Reference;
		FPlacement Placement;
		FVector3f Extents = FVector3f::ZeroVector;
		/** Indices into Rooms of rooms open to this one without a portal (seen together). */
		TArray<int32> LinkedRooms;
	};
	struct FPortal
	{
		FFormKey Reference;
		FPlacement Placement;
		/** Half width (X) and half height (Z) of the opening; Y is its (thin) depth. */
		FVector3f Extents = FVector3f::ZeroVector;
		/** Indices into Rooms. */
		int32 RoomA = INDEX_NONE;
		int32 RoomB = INDEX_NONE;
	};

	FCellInfo Cell;
	/** The cell's lighting after applying its lighting template. */
	FCellLighting Lighting;
	bool bHasImageSpace = false;
	FImageSpace ImageSpace;
	TArray<FItem> Items;
	TArray<FMarker> Markers;

	/** Placed actors (ACHR): who (an NPC_ or a leveled list of them) and where; the world spawns characters for them. */
	struct FActor
	{
		FFormKey Reference;
		FFormKey Base;
		FPlacement Placement;
		/** Disabled at the start (itself or by its enable parent): only there once a script enables it. */
		bool bStartsDisabled = false;
		/** A corpse from the start, lying as RagdollPose says (see FPlacedReference). */
		bool bStartsDead = false;
		TArray<FPlacement> RagdollPose;
		TArray<uint8> RagdollBones;
	};
	TArray<FActor> Actors;

	/** Every door reference (drawn or not: load doors are often invisible markers). */
	struct FDoor
	{
		FFormKey Reference;
		FString MeshPath;
		FPlacement Placement;
		bool bOpenByDefault = false;
		bool bHasTeleport = false;
		FFormKey TeleportDoor;
		FPlacement TeleportPlacement;
		/** Automatic: walking into it travels (the hidden load doors at the bottom of lifts and shafts). */
		bool bAutomatic = false;
		/** Disabled when the cell loads (a script may enable it): kept for its travel, not drawn. */
		bool bStartsDisabled = false;
		FFormKey OpenSound;
		FFormKey CloseSound;
	};
	TArray<FDoor> Doors;

	/** Placed sound: sound markers (SOUN) and things that hum (activators, movable statics with a looping sound). */
	struct FSound
	{
		FFormKey Reference;
		FFormKey Descriptor;
		FPlacement Placement;
		bool bRepeats = false;
		float RepeatMin = 0.f;
		float RepeatMax = 0.f;
	};
	TArray<FSound> Sounds;

	/** Placed acoustic spaces (ASPC references): their primitive (half extents, game units; 1 box, 2 sphere). */
	struct FAcousticVolume
	{
		FFormKey Reference;
		FFormKey Space;
		FPlacement Placement;
		FVector3f Extents = FVector3f::ZeroVector;
		uint32 Shape = 1;
	};
	TArray<FAcousticVolume> AcousticSpaces;

	/** Radios placed here (activators with RADR): what they play is broadcast on their frequency. */
	struct FRadio
	{
		FFormKey Reference;
		FFormKey Base;
		FPlacement Placement;
		FRadioReceiver Receiver;
	};
	TArray<FRadio> Radios;

	/** Placed hazards (PHZD of a HAZD: radiation round glowing barrels and craters, lingering fires): their spell on
	 *  those within reach, again each target interval. */
	struct FHazard
	{
		FFormKey Reference;
		FFormKey Base;
		FPlacement Placement;
	};
	TArray<FHazard> Hazards;

	/** Bendable splines (power lines, wires, ropes): drawn as sagging tubes between their two ends. */
	struct FSpline
	{
		FFormKey Reference;
		FFormKey Base;
		/** Ends, game units. */
		FVector3f Start = FVector3f::ZeroVector;
		FVector3f End = FVector3f::ZeroVector;
		float Slack = 0.f;
		float Thickness = 1.f;
		FSplineType Type;
		/** From the texture set: normalised data paths (empty = none). */
		FString Diffuse;
		FString Normal;
	};
	TArray<FSpline> Splines;
	TArray<FRoom> Rooms;
	TArray<FPortal> Portals;

	int32 NumReferences = 0;
	int32 NumDeleted = 0;
	int32 NumInitiallyDisabled = 0;
	/** Hidden because of their enable parent (XESP), typically mods removing vanilla objects. */
	int32 NumDisabledByParent = 0;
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
	 * ExtraReferences are included as if they were in the cell (an exterior cell's share of its
	 * worldspace's persistent references).
	 */
	/**
	 * Whether a reference starts enabled: not initially disabled, and its enable parent chain (XESP) agrees.
	 * The player (Fallout4.esm:000014) counts as enabled. Scripts that enable or disable things later aren't
	 * run. Cache (optional) remembers results across calls.
	 */
	CEDATA_API bool IsReferenceInitiallyEnabled(const FFormDatabase& Database, const FFormKey& Reference, TMap<FFormKey, bool>* Cache = nullptr);
	/**
	 * References disabled from the start whatever the plugins say (the world as the opening leaves it: see
	 * [CommonwealthEngine.WorldStart] in DefaultGame.ini). Their enable children follow them.
	 */
	CEDATA_API void SetStartDisabled(const TArray<FFormKey>& References);
	CEDATA_API bool IsStartDisabled(const FFormKey& Reference);
	/**
	 * The opening is being played (its quest started): the world is as the plugins have it, not as the opening leaves
	 * it, so the world start's disabled references and poses no longer apply.
	 */
	CEDATA_API void EndWorldStart();
	CEDATA_API bool IsWorldStartActive();
	/** "Fallout4.esm:0244EC" -> key (null if malformed). */
	CEDATA_API FFormKey ParseFormKey(const FString& Text);

	CEDATA_API bool BuildCellRenderList(const FFormDatabase& Database, const FFormKey& Cell, FCellRenderList& Out, FString& OutError,
		TFunction<bool(const FString& MeshPath)> MeshExists = nullptr, TConstArrayView<FFormKey> ExtraReferences = {});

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
