// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/HavokPhysics.h"

/**
 * Reader for Fallout 4 NIF meshes (Gamebryo 20.2.0.7, Bethesda stream 130),
 * written from the public NifTools format description. Reads the node tree
 * and static triangle shapes; geometry is baked into the file's root space in
 * game units and game axes (Z up, right-handed). Animation, collision,
 * skinning are ignored; particle systems are described (FNifParticleSystem), not drawn.
 */
struct CEDATA_API FNifShader
{
	/** Normalised material file path ("materials/..."), empty if none. */
	FString MaterialPath;
	/** Normalised texture paths from an embedded texture set: 0 diffuse, 1 normal, 2 glow, 7 smoothness/specular (others may be empty). */
	TArray<FString> Textures;
	/** BSEffectShaderProperty (glow cards, FX) rather than a lit surface. */
	bool bEffect = false;
	/** BSWaterShaderProperty: a placed water surface, drawn with the placing object's water type (ACTI WNAM). */
	bool bWater = false;
	/** Flags 1 bits (nif.xml Fallout4ShaderPropertyFlags1; checked against real decal and refraction meshes). */
	static constexpr uint32 Flags1Refraction = 0x00008000;
	static constexpr uint32 Flags1Decal = 0x04000000;
	static constexpr uint32 Flags1DynamicDecal = 0x08000000;

	static constexpr uint32 Flags1PaletteColor = 0x00000010;
	static constexpr uint32 Flags1PaletteAlpha = 0x00000020;
	static constexpr uint32 Flags1Falloff = 0x00000040;
	static constexpr uint32 Flags1EnvironmentMapping = 0x00000080;
	static constexpr uint32 Flags1SoftEffect = 0x40000000;
	static constexpr uint32 Flags2EffectLighting = 0x40000000;
	/** Flags 2 Tree_Anim: the vertex colours' alpha is how much the wind moves it (trees, grass, brambles), not opacity. */
	static constexpr uint32 Flags2TreeAnim = 0x20000000;
	/** Lighting shader: the surface gives off its emissive colour; with Flags2GlowMap, times the glow map (texture slot 2). */
	static constexpr uint32 Flags1OwnEmit = 0x00400000;
	/** Lighting shader: the normal map holds model-space normals (distant terrain LOD "_msn" maps), not tangent-space ones. */
	static constexpr uint32 Flags1ModelSpaceNormals = 0x00001000;
	static constexpr uint32 Flags2GlowMap = 0x00000040;

	bool IsDecal() const { return (Flags1 & (Flags1Decal | Flags1DynamicDecal)) != 0; }
	bool IsRefraction() const { return (Flags1 & Flags1Refraction) != 0; }

	/** BSLightingShaderProperty shader flags 1 and 2 as stored. */
	uint32 Flags1 = 0;
	uint32 Flags2 = 0;
	bool bTwoSided = false;
	bool bVertexColors = false;
	bool bAlphaBlend = false;
	bool bAlphaTest = false;
	uint8 AlphaThreshold = 128;
	/** NiAlphaProperty blend factors (6 = source alpha, 7 = inverse source alpha, 0 = one). */
	uint8 SourceBlend = 6;
	uint8 DestinationBlend = 7;

	/** Inline BSEffectShaderProperty parameters (used when there is no .bgem). */
	FString EffectTexture;
	FString EffectPalette;
	/** An effect shader's normal map (tangent space; "textures/..."), empty if unset. */
	FString EffectNormal;
	/** An effect shader's environment map (cube map), its mask and strength; drawn with Flags1EnvironmentMapping. */
	FString EffectEnvMap;
	FString EffectEnvMask;
	float EffectEnvScale = 1.f;
	FLinearColor EffectColor = FLinearColor::White;
	float EffectColorScale = 1.f;
	float FalloffStartAngle = 1.f;
	float FalloffStopAngle = 1.f;
	float FalloffStartOpacity = 1.f;
	float FalloffStopOpacity = 1.f;
	/** 0-1: how much scene lighting affects the effect (used when Flags2EffectLighting is set). */
	float EffectLightingInfluence = 0.f;
	/** Texture addressing: 0 clamp U and V, 1 clamp U wrap V, 2 wrap U clamp V, 3 wrap both. */
	uint8 EffectClampMode = 3;
	/** Soft effects fade out over this depth (game units) where they meet geometry behind them. */
	float EffectSoftDepth = 0.f;
	/** The effect block was read to its last byte (layout check). */
	bool bEffectBlockExact = false;
	/** Lighting shader emissive colour and multiplier (used with Flags1OwnEmit). */
	FLinearColor EmissiveColor = FLinearColor::Black;
	float EmissiveMultiple = 1.f;
	/** Lighting shader alpha and refraction strength (fraction of the screen at full normal-map tilt). */
	float Alpha = 1.f;
	float RefractionStrength = 0.f;
	/**
	 * Values a controller holds constant in the mesh's first animation (its resting state), e.g. a sink's
	 * water stream switched off. Unset when nothing holds the value or it varies over time.
	 */
	TOptional<float> HeldAlpha;
	/**
	 * An effect shape whose glow (emissive multiple) the model's sequences set: each sequence's level ("On" 1,
	 * "Off"/"UnpoweredOff"... 0 on a workshop bulb). Empty if nothing switches it.
	 */
	TArray<TPair<FString, float>> GlowByState;
	/** The level GlowByState gives State (case-insensitive), unset if it doesn't name it. */
	TOptional<float> GlowIn(const FString& State) const
	{
		for (const TPair<FString, float>& S : GlowByState) if (S.Key.Equals(State, ESearchCase::IgnoreCase)) return S.Value;
		return TOptional<float>();
	}
	TOptional<float> HeldRefraction;
	/** Looping UV offset animation, in UV units per second (0 = still). */
	FVector2f UVScroll = FVector2f::ZeroVector;
	/** Controllers on the shader property, and how many became UVScroll. */
	int32 NumControllers = 0;
	int32 NumScrollControllers = 0;
	/** Debugging: "Type:variable:cycle" for each controller. */
	FString ControllerSummary;
	FVector2f UVOffset = FVector2f::ZeroVector;
	FVector2f UVScale = FVector2f::UnitVector;
};

/** A rigid transform in NIF space: v' = Translation + Rotation(v) * Scale. */
struct CEDATA_API FNifTransform
{
	FQuat4f Rotation = FQuat4f::Identity;
	FVector3f Translation = FVector3f::ZeroVector;
	float Scale = 1.f;

	FVector3f Apply(const FVector3f& V) const { return Translation + Rotation.RotateVector(V) * Scale; }
	/** this after Inner: first Inner, then this. */
	FNifTransform Then(const FNifTransform& Inner) const
	{
		FNifTransform Out;
		Out.Translation = Apply(Inner.Translation);
		Out.Rotation = Rotation * Inner.Rotation;
		Out.Scale = Scale * Inner.Scale;
		return Out;
	}
	FNifTransform Inverse() const
	{
		FNifTransform Out;
		Out.Scale = Scale != 0.f ? 1.f / Scale : 1.f;
		Out.Rotation = Rotation.Inverse();
		Out.Translation = -(Out.Rotation.RotateVector(Translation) * Out.Scale);
		return Out;
	}
};

/**
 * A node an animation sequence moves (a door slab, a handle, a lid, a walkway bone). Its shapes are
 * stored in the node's own frame; the node's frame relative to mesh space is
 * PartToMesh(Parent) * ParentFrame * Local(t), where Local is Rest unless a track overrides it.
 */
struct CEDATA_API FNifPart
{
	FString Node;
	/** Enclosing moving part, or INDEX_NONE for mesh space. */
	int32 Parent = INDEX_NONE;
	/** From the node's parent's frame to the enclosing part's frame (or mesh space). */
	FNifTransform ParentFrame;
	/** The node's own local transform as stored (its rest pose). */
	FNifTransform Rest;
	/** An art object's attach point: the actor node it hangs from (FNifNode::AttachTo), else empty. */
	FString AttachTo;
	/**
	 * Hidden in the file (the node's hidden flag), shown only by a sequence's visibility keys: a see-through scope's
	 * lens and reticle, which its "scopeStartAiming" brings up.
	 */
	bool bStartsHidden = false;
};

/** Keyframes for one node in a sequence. Channels without keys keep the node's rest value. */
struct CEDATA_API FNifTrack
{
	int32 Part = INDEX_NONE;
	TArray<TPair<float, FQuat4f>> Rotations;
	TArray<TPair<float, FVector3f>> Translations;
	TArray<TPair<float, float>> Scales;
	/** Shown or not over time (NiVisController; held from each key; empty = shown): the Pip-Boy on Vault 111's skeleton goes. */
	TArray<TPair<float, bool>> Visible;
	/**
	 * The part's texture offset over time (shader float controllers' U and V offset; held from each key): a TV's
	 * picture stepping through the frames of its atlas. Empty: as its material has it.
	 */
	TArray<TPair<float, float>> UOffset;
	TArray<TPair<float, float>> VOffset;
	bool SampleVisible(float Time) const;
	static float SampleHeld(const TArray<TPair<float, float>>& Keys, float Time);
};

/** A named NiControllerSequence of transform tracks ("Open", "Close", "Stage2", "Play01"...). */
/** A sequence's keys for one particle system's emitter (NiPSysEmitterCtlr): how many it spawns, and whether it spawns. */
struct CEDATA_API FNifEmitterTrack
{
	/** Index in FNifMesh::Particles. */
	int32 System = INDEX_NONE;
	/** Particles per second over time (linear between keys; empty = the system's own BirthRate). */
	TArray<TPair<float, float>> BirthRate;
	/** Emitting or not over time (held from each key; empty = on). */
	TArray<TPair<float, bool>> Active;
	float SampleBirthRate(float Time, float Default) const;
	bool SampleActive(float Time) const;
};

/**
 * A particle system (NiParticleSystem and its modifiers), read for drawing as camera-facing sprites: where its emitter
 * spawns particles and how they move, grow, colour and fade. Game units, mesh space (or the frame of the moving part
 * the emitter is on).
 */
struct CEDATA_API FNifParticleSystem
{
	FString Name;
	/** Moving part the emitter rides on (Emitter is in its frame), or INDEX_NONE (mesh space). */
	int32 Part = INDEX_NONE;
	/** The emitter's frame (volume emitters: their emitter object; mesh emitters: identity, points in Points). */
	FNifTransform Emitter;
	/** Particles stay where they were born when the emitter moves (else they move with it). */
	bool bWorldSpace = true;
	enum EShape : uint8 { Point, Box, Sphere, Cylinder, Mesh };
	uint8 Shape = Point;
	/** Box: width, height, depth (full sizes along X, Y, Z); sphere: radius in X; cylinder: radius in X, height (Z) in Y. */
	FVector3f Extent = FVector3f::ZeroVector;
	/** Mesh emitters: points on the emitting surfaces, in the emitter's frame (the part's, or mesh space), with their normals. */
	TArray<FVector3f> Points;
	TArray<FVector3f> PointNormals;
	/** Mesh emitters: 0 along the surface normal, 1 random, 2 along the emission axis (+ declination as for volumes). */
	uint8 VelocityType = 1;
	FVector3f EmissionAxis = FVector3f(1, 0, 0);
	/** Initial velocity: speed, and direction as declination from the emitter's Z axis and planar angle about it (radians). */
	float Speed = 0, SpeedVariation = 0, Declination = 0, DeclinationVariation = 0, PlanarAngle = 0, PlanarAngleVariation = 0;
	FLinearColor Color = FLinearColor::White;
	/** Size (half width of the sprite) and life (seconds). */
	float Radius = 1, RadiusVariation = 0, LifeSpan = 1, LifeSpanVariation = 0;
	/** Particles per second and whether it emits, when no sequence drives it (its own controller's values). */
	float BirthRate = 0;
	bool bActive = false;
	/** Its own controller loops its keys over this span (seconds) when no sequence drives it; keys as in a sequence. */
	FNifEmitterTrack Idle;
	float IdleStart = 0, IdleStop = 0;
	/** Constant acceleration (gravity modifiers summed), in mesh space; game units per second squared. */
	FVector3f Acceleration = FVector3f::ZeroVector;
	/** Fraction of its speed a particle loses per 1/30 s (drag modifiers). */
	float Drag = 0;
	/** Spin (radians per second, +- variation; random sign) and starting angle. */
	float RotationSpeed = 0, RotationSpeedVariation = 0, RotationAngle = 0, RotationAngleVariation = 0;
	bool bRandomRotationSign = false;
	/** Size over life (BSPSysScaleModifier: evenly spaced), and growing in / shrinking out (NiPSysGrowFadeModifier, seconds). */
	TArray<float> Scales;
	float GrowTime = 0, FadeTime = 0;
	/** Colour over life (BSPSysSimpleColorModifier); without it, Color throughout. */
	bool bSimpleColor = false;
	float FadeIn = 0, FadeOut = 1, Color1End = 0, Color1Start = 0, Color2End = 0, Color2Start = 0;
	FLinearColor Colors[3];
	/** Texture frames (u, width, v, height); empty = the whole texture. Animated over life with a BSPSysSubTexModifier. */
	TArray<FVector4f> Frames;
	bool bAnimateFrames = false;
	float StartFrame = 0, StartFrameFudge = 0, EndFrame = 0, LoopStartFrame = 0, LoopStartFrameFudge = 0, FrameCount = 0, FrameCountFudge = 0;
	/** Width / height; with bVelocityAligned the long side follows the particle's motion (sparks). */
	float AspectRatio = 1;
	bool bVelocityAligned = false;
	FNifShader Shader;

	/** Colour (rgb) and opacity (a) at a fraction of its life, before the particle's own colour. */
	FLinearColor ColorAt(float Age) const;
	/** Size multiplier at a fraction of its life, and at an age in seconds of a life in seconds. */
	float ScaleAt(float Age, float Seconds, float Life) const;
};

struct CEDATA_API FNifSequence
{
	FString Name;
	/** Text keys (NiTextKeyExtraData): time and name ("start", "end", sound and animation events such as "opened"). */
	TArray<TPair<float, FString>> TextKeys;
	float StartTime = 0.f;
	float StopTime = 0.f;
	/** 0 loop, 1 reverse, 2 clamp (play once). */
	uint32 Cycle = 0;
	TArray<FNifTrack> Tracks;
	/** Emitters this sequence switches on, off and up (Vault 111's gear door: dust, steam and sparks as it rolls). */
	TArray<FNifEmitterTrack> Emitters;
};

/** A scene-graph node (NiNode and kin), for skeletons and the bone nodes skinned meshes carry. */
struct CEDATA_API FNifNode
{
	FString Name;
	/** Index in FNifMesh::Nodes, or INDEX_NONE for the root. */
	int32 Parent = INDEX_NONE;
	/** Relative to the parent (the root's own transform is ignored, as everywhere else). */
	FNifTransform Local;
	/** In mesh space. */
	FNifTransform World;
	/**
	 * An art object's attach point (NiStringsExtraData "AttachT" = "NamedNode&Pelvis"): the actor's node this one,
	 * and what's below it, hangs from ("Pelvis"); empty if none.
	 */
	FString AttachTo;
	/** Its extra data of plain values (NiBoolean/Integer/Float/String/Integers/Floats/StringsExtraData, BSXFlags): Kind
	 *  'b', 'i', 'f', 's' for one value, 'I', 'F', 'S' for lists; the values in Ints, Floats or Strings. */
	struct FExtraData
	{
		FString Name;
		TCHAR Kind = 0;
		TArray<int32> Ints;
		TArray<float> Floats;
		TArray<FString> Strings;
	};
	TArray<FExtraData> ExtraData;
};

/** A skinned vertex's bones (indices into FNifShape::Bones) and weights, summing to 1 (unused slots weigh 0). */
struct CEDATA_API FNifBoneWeights
{
	uint8 Bones[4] = { 0, 0, 0, 0 };
	float Weights[4] = { 0.f, 0.f, 0.f, 0.f };
};

/** How a skinned vertex follows the moving parts: up to four parts (INDEX_NONE = mesh space) and weights summing to 1. */
struct CEDATA_API FNifSkinWeights
{
	int16 Parts[4] = { INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE };
	float Weights[4] = { 0.f, 0.f, 0.f, 0.f };
};

struct CEDATA_API FNifShape
{
	FString Name;
	/** Moving part this shape belongs to (positions in that part's frame), or INDEX_NONE (mesh space). */
	int32 Part = INDEX_NONE;
	/**
	 * Under a BSOrderedNode: its place in that node's children (drawn in that order, later on top: a TV's picture
	 * layers, its glass over them), 0-based. INDEX_NONE: sorted by distance as usual.
	 */
	int32 DrawOrder = INDEX_NONE;
	TArray<FVector3f> Positions;
	TArray<FVector3f> Normals;
	TArray<FVector2f> UVs;
	/** Empty when the shape has no vertex colours. */
	TArray<FColor> Colors;
	TArray<uint32> Indices;
	FNifShader Shader;
	/**
	 * Skinned on moving bones: one entry per vertex. Positions and normals are in mesh space at the parts' rest pose
	 * (Part is INDEX_NONE); a vertex moves with the weighted blend of its parts' motion from that rest.
	 */
	TArray<FNifSkinWeights> Skin;
	/**
	 * Any skinned shape (outside moving parts): its bones' node names and each vertex's bone weights. Positions and
	 * normals are posed by the bones as the file places them (see FNifMesh::Nodes), so a skeleton in that pose draws
	 * them as stored.
	 */
	TArray<FString> Bones;
	TArray<FNifBoneWeights> BoneWeights;
};

/** A named point where another model attaches (weapon parts: "P-Barrel" on a receiver takes a barrel's "C-Barrel"). */
struct CEDATA_API FNifConnectPoint
{
	FString Name;
	/** In mesh space. */
	FNifTransform Transform;
	/** The node it's on (empty: the root). */
	FString Node;
};

/**
 * A body part cloth keeps out of (BSClothExtraData's Havok cloth collidables: a coat's legs, physics hair's head and
 * neck): a capsule, its radius growing from Start to End. Mesh space, game units.
 */
struct CEDATA_API FNifClothCollider
{
	FString Name;
	/** The node it moves with: the one its name gives ("Collidable_Head001": HEAD), else the nearest to its frame. */
	FString Node;
	FVector3f Origin = FVector3f::ZeroVector;
	FVector3f Start = FVector3f::ZeroVector;
	FVector3f End = FVector3f::ZeroVector;
	float StartRadius = 0.f;
	float EndRadius = 0.f;
};

/**
 * A model's cloth as the game simulates it (BSClothExtraData's Havok cloth): particles linked into a mesh, some fixed
 * to the body, the rest free within reach of where the body would carry them; the bones the cloth moves each ride on
 * one of its triangles. Mesh space, game units.
 */
struct CEDATA_API FNifCloth
{
	/** A body bone carrying a particle: its rest place in that bone's frame, and the bone's share. */
	struct FCarrier { FString Bone; FVector3f Local = FVector3f::ZeroVector; float Weight = 0.f; };
	/** Carriers: where the body takes it (the game's skinned reference mesh); empty if the data didn't say. */
	struct FParticle { FVector3f Rest = FVector3f::ZeroVector; float InvMass = 1.f; float Radius = 0.f; TArray<FCarrier, TInlineAllocator<4>> Carriers; };
	/** Kept at Rest length; MinLength below it it may shrink to (Rest: rigid; 0: stretch-limiting only). */
	struct FLink { uint16 A = 0, B = 0; float Rest = 0.f, MinLength = 0.f, Stiffness = 1.f; };
	/** How far a particle may stray from where the body carries it: in all, and along the cloth's normal outward and inward (MinNormal, negative). */
	struct FRange { uint16 Particle = 0; float MaxDistance = 0.f, MaxNormal = 0.f, MinNormal = 0.f; };
	/** A bone the cloth moves, on the triangle whose first index is Triangles[Corner]. */
	struct FBone { FString Name; int32 Corner = 0; };
	TArray<FParticle> Particles;
	TArray<FLink> Links;
	TArray<FRange> Ranges;
	float RangeStiffness = 1.f;
	TArray<uint16> Triangles;
	TArray<FBone> Bones;
	FVector3f Gravity = FVector3f(0.f, 0.f, -686.7f);
};

struct CEDATA_API FNifMesh
{
	TArray<FNifShape> Shapes;
	/** Every node, parents before children (a skeleton's bones; the bone nodes a skinned mesh carries). */
	TArray<FNifNode> Nodes;
	/** Nodes moved by animation sequences or by jointed Havok bodies (see Physics); empty for static meshes. Skinned shapes on moving bones
	 * carry per-vertex part weights (FNifShape::Skin); with ce.Nif.SplitSkinned they're cut into rigid pieces instead, one per part. */
	TArray<FNifPart> Parts;
	/** Sequences with tracks on Parts or on particle emitters. */
	TArray<FNifSequence> Sequences;
	/** Particle systems (steam, dust, sparks, drips). */
	TArray<FNifParticleSystem> Particles;

	const FNifSequence* FindSequence(const FString& Name) const
	{
		return Sequences.FindByPredicate([&](const FNifSequence& S) { return S.Name.Equals(Name, ESearchCase::IgnoreCase); });
	}
	/** A part's frame in mesh space at Time in Sequence (null = rest pose). */
	FNifTransform PartToMesh(int32 Part, const FNifSequence* Sequence, float Time) const;
	static FNifTransform PartToMesh(TConstArrayView<FNifPart> Parts, int32 Part, const FNifSequence* Sequence, float Time);
	/** Block types seen but not drawn (for diagnostics), with counts. */
	TMap<FString, int32> SkippedBlocks;
	/** Its cloth (BSClothExtraData), if it has any and it could be read. */
	TArray<FNifCloth> Cloth;
	/** What its cloth (BSClothExtraData) collides with; empty without cloth. */
	TArray<FNifClothCollider> ClothColliders;
	/** The body morph file (BodySlide .tri, "BODYTRI" extra data) as written, relative to Meshes; empty if none. */
	FString BodyTri;
	/** The object's own behaviour graph (BSBehaviorGraphExtraData: a project, relative to Meshes); empty if none. */
	FString BehaviorGraph;
	/**
	 * The bounding box a skeleton gives its character (BSBound "BBX": centre and half extents, game units): the size
	 * of the creature's character controller. Zero extents if none.
	 */
	FVector3f BoundCenter = FVector3f::ZeroVector;
	FVector3f BoundHalfExtents = FVector3f::ZeroVector;
	/** Points others attach to (BSConnectPoint::Parents, "P-..."), and the points this attaches by (::Children, "C-..."). */
	TArray<FNifConnectPoint> ConnectParents;
	/**
	 * Add-on nodes (BSValueNode "AddOnNode..."): where the game hangs an ADDN record's light, sound or effect, by the
	 * ADDN's index (its DATA). Transform: in mesh space, or the part's frame if Part is set.
	 */
	struct FAddOnNode { FString Name; int32 Index = 0; FNifTransform Transform; int32 Part = INDEX_NONE; };
	TArray<FAddOnNode> AddOnNodes;
	TArray<FString> ConnectChildren;
	int32 NumEffectShapes = 0;
	/** Has a Havok collision object: only those meshes are solid in the game (grass and most plants aren't). */
	bool bHasCollision = false;
	/** Collision layers of the Havok bodies found (Fallout 4 layer numbers, e.g. 1 static, 15 non-collidable). */
	TArray<uint8> CollisionLayers;
	/** Havok bodies and constraints. Dynamic bodies held by a supported constraint move parts of their own (Parts). */
	FHavokPhysics Physics;
	/** Whether a walking character bumps into this mesh: it has collision, on at least one layer that blocks characters. */
	bool BlocksCharacters() const;
	/** Layers characters pass through: water, trigger, non-collidable, cloud trap, portal, small debris, acoustic space, projectile zone, gas trap, shell casing. */
	static bool IsLayerPassable(uint8 Layer);
};

namespace CEData
{
	/**
	 * bActorModel: a character's or creature's model, posed by its skeleton: nothing in it is split into moving parts
	 * (its own sequences and a behaviour-graph tag animate nothing here), the skinned shapes stay whole.
	 */
	CEDATA_API bool ReadNif(TConstArrayView64<uint8> Bytes, FNifMesh& Out, FString& OutError, bool bActorModel = false);

	/**
	 * Normalises a material path as stored in a NIF or record. Authoring tools
	 * sometimes store absolute paths ("C:\...\Data\Materials\X.BGSM"); everything
	 * up to "materials/" is dropped.
	 */
	CEDATA_API FString MaterialDataPath(const FString& Path);

	/** "Foo\\Bar_d.dds" or "Textures\\Foo\\Bar_d.dds" -> "textures/foo/bar_d.dds". Empty stays empty. */
	CEDATA_API FString TextureDataPath(const FString& Path);
}
