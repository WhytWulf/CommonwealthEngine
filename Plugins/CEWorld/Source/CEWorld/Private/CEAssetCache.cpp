// SPDX-License-Identifier: MIT
#include "CEWorld/CEAssetCache.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CETextureStreaming.h"
#include "CEMipGen.h"
#include "CEAssetCachePending.h"
#include "Misc/QueuedThreadPool.h"
#include "Misc/CoreDelegates.h"
#include "CEData/DdsFile.h"
#include "CEData/MaterialFile.h"
#include "CEData/NifFile.h"
#include "CEData/LandRecords.h"

#include "Async/ParallelFor.h"
#include "Async/Async.h"
#include "Tasks/Task.h"
#include "Engine/StaticMesh.h"
#include "Misc/Paths.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "DynamicRHI.h"
#include "CEWorld/CEAppearance.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MeshDescription.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshOperations.h"
#include "TextureResource.h"
#include "Engine/TextureCube.h"
#include "HAL/IConsoleManager.h"
#include "PhysicsEngine/BodySetup.h"
#include "Components/PrimitiveComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Components/MeshComponent.h"
#include "UObject/UObjectIterator.h"

namespace CEAssetCacheDetail
{
	/** What a NIF shape needs from the material system, resolved from the BGSM or the NIF itself. */
	struct FSurface
	{
		/** The NIF shader it was resolved with (lit shapes with a material file; not part of the key): what a material
		 *  swap resolves again with its own file (UCEAssetCache::GetSwappedMaterial). */
		TSharedPtr<const FNifShader> Source;
		FString Diffuse;
		FString Normal;
		FString SmoothSpec;
		/** Emissive: colour times multiplier (black = none), times the glow map when there is one. */
		FString Glow;
		FLinearColor Emissive = FLinearColor::Black;
		bool bTwoSided = false;
		bool bAlphaTest = false;
		bool bAlphaBlend = false;
		bool bDecal = false;
		bool bRefraction = false;
		/** Fraction of the screen the scene behind shifts at full normal-map tilt. */
		float RefractionStrength = 0.f;
		/** The resting animation holds this surface fully transparent. */
		bool bHidden = false;
		float AlphaThreshold = 0.5f;
		/** Environment mapped (the material file's cubemap shine, masked by the specular map): how metallic the
		 *  surface is drawn - a mirror wholly, glass and chrome a little; 0 for everything else. */
		float EnvMetal = 0.f;
		/** What colour its shine is: the average of its material file's cube map (the game adds that cube map over the
		 *  diffuse, so a gun's "dark grey metal" cube barely lifts its black paint); clean silver for a mirror. */
		FLinearColor EnvTint = FLinearColor(0.9f, 0.9f, 0.9f);
		/** A mirror's glass: reflects the room (planar reflection) where its specular map is clean. */
		bool bMirror = false;

		// Effect (unlit) surfaces.
		bool bEffect = false;
		bool bAdditive = false;
		bool bPaletteColor = false;
		bool bPaletteAlpha = false;
		bool bFalloff = false;
		FString Palette;
		FLinearColor Color = FLinearColor::White; // base colour times its scale; alpha = material alpha
		FVector4f Falloff = FVector4f(1, 1, 1, 1); // start angle, stop angle, start opacity, stop opacity
		float SoftDepth = 0.f; // game units; 0 = hard edges
		float LightingInfluence = 0.f; // 0 = unlit glow, 1 = fully lit by the scene
		/** Environment map shine (a cube map reflected off the surface, times the mask's red and EnvScale): glass, wings, eyes. */
		FString EnvMap;
		FString EnvMask;
		float EnvScale = 0.f;
		bool bClampU = false;
		bool bClampV = false;
		/** Actor skin: takes the face tint / the skin tone (see UCEAssetCache::GetSkinFlags). */
		bool bFaceGen = false;
		bool bSkinTint = false;
		bool bHairTint = false;
		/** Coloured through a palette (BGSM greyscale to palette: white-painted wood trim, the picket fences): the
		 *  diffuse's green across, row PaletteRow - (1 - vertex red) down. Empty: none. */
		FString ObjectPalette;
		float PaletteRow = 1.f;
		/** Skin shading (M_CE_Skin: light under the surface; the face's wrinkles) and eyes (M_CE_Eye); the material
		 *  file's specular multiplier and smoothness for those. */
		bool bSkin = false;
		bool bEye = false;
		FString Wrinkles;
		float SpecularMult = 1.f;
		float Smoothness = 1.f;
		/** Distant LOD (meshes/terrain/...): hidden in loaded cells. */
		bool bLod = false;
		/** The water surface of a distant LOD chunk: drawn with the worldspace's water material. */
		bool bLodWater = false;
		/** A placed water surface (BSWaterShaderProperty): the placing object's water type, set per component. */
		bool bWater = false;
		/** Sways in the wind (trees, plants, foliage): a wind material reading the sway baked into TexCoord1. */
		bool bWind = false;
		/** Leaf flutter on top of the sway (alpha-tested foliage). */
		bool bFlutter = false;
		FVector2f UVOffset = FVector2f::ZeroVector;
		FVector2f UVScale = FVector2f::UnitVector;
		/** UV units per second (animated offset in the NIF). */
		FVector2f UVScroll = FVector2f::ZeroVector;

		FString Key() const
		{
			FString K = FString::Printf(TEXT("%s|%s|%s|%s|%s|%d%d%d%d|%.3f|%g,%g,%g,%g|%g,%g"), *Diffuse, *Normal, *SmoothSpec, *Glow, *Emissive.ToString(),
				bTwoSided, bAlphaTest, bAlphaBlend, bDecal, AlphaThreshold, UVOffset.X, UVOffset.Y, UVScale.X, UVScale.Y, UVScroll.X, UVScroll.Y)
				+ FString::Printf(TEXT("|clamp%d%d%s%s"), bClampU, bClampV, bLod ? TEXT("|lod") : TEXT(""), bLodWater ? TEXT("|water") : TEXT(""))
				+ (bWater ? TEXT("|placedwater") : TEXT(""))
				+ (bWind ? TEXT("|wind") : TEXT(""))
				+ (bFaceGen ? TEXT("|facegen") : TEXT("")) + (bSkinTint ? TEXT("|skin") : TEXT("")) + (bHairTint ? TEXT("|hair") : TEXT(""))
				+ (ObjectPalette.IsEmpty() ? FString() : FString::Printf(TEXT("|pal%s@%g"), *ObjectPalette, PaletteRow));
			if (bSkin || bEye) K += FString::Printf(TEXT("|%s%s"), bSkin ? TEXT("sss") : TEXT("eye"), *Wrinkles);
			if (SpecularMult != 1.f || Smoothness != 1.f) K += FString::Printf(TEXT("|spec%g|%g"), SpecularMult, Smoothness);
			if (bRefraction)
			{
				K += FString::Printf(TEXT("|refr%g"), RefractionStrength);
			}
			if (EnvMetal > 0.f) K += FString::Printf(TEXT("|env%g%s|%s"), EnvMetal, bMirror ? TEXT("m") : TEXT(""), *EnvTint.ToString());
			if (bEffect)
			{
				K += FString::Printf(TEXT("|fx%d%d%d%d|%s|%s|%s|%g"), bAdditive, bPaletteColor, bPaletteAlpha, bFalloff, *Palette,
					*Color.ToString(), *Falloff.ToString(), SoftDepth) + FString::Printf(TEXT("|%g"), LightingInfluence);
				if (EnvScale > 0.f) K += FString::Printf(TEXT("|envmap%s|%s|%g"), *EnvMap, *EnvMask, EnvScale);
			}
			return K;
		}
	};

	/** A material as made (UCEAssetCache::MakeSurfaceMaterial): its surface, for swapping its material file. */
	struct FSwapSource
	{
		FSurface Surface;
	};
}
using CEAssetCacheDetail::FSurface;

namespace
{

	enum class ETextureRole : uint8 { Color, Normal, Linear, Cube };

static TAutoConsoleVariable<int32> CVarVertexAlphaCut(TEXT("ce.Render.VertexAlphaCutout"), 1,
	TEXT("Alpha-tested surfaces cut by their vertex colours' alpha as well as their texture's (the game's; leaf piles fade their edges into the ground with it). Takes effect for materials made after the change."));
// Registered with the module (not on first use) so the Settings menu's texture quality finds it before any texture loads.
static TAutoConsoleVariable<int32> CVarTextureMaxSize(TEXT("ce.Texture.MaxSize"), 2048,
	TEXT("Largest texture side kept (smaller mips are used above it); lower it on cards with little video memory. Applies to textures loaded from then on."));
static TAutoConsoleVariable<int32> CVarCharacterMaxSize(TEXT("ce.Texture.CharacterMaxSize"), 4096,
	TEXT("Largest side kept for people's textures (textures/actors/character/: skin, faces, hair, eyes) while ce.Texture.MaxSize is 2048 or more. They stream like the rest (and are kept ahead of the world's when video memory is short), so the extra size costs only when seen up close. 0: as ce.Texture.MaxSize. For textures loaded from then on."));
static TAutoConsoleVariable<bool> CVarGenerateMips(TEXT("ce.Texture.GenerateMips"), true,
	TEXT("Textures shipped with only their full size get a mip chain when loaded (so they stream and don't shimmer far off). For textures loaded after."));
static TAutoConsoleVariable<bool> CVarSwitchedGlow(TEXT("ce.Render.SwitchedGlow"), true,
	TEXT("Glow shapes a model's states switch (workshop bulbs' halos) drawn as a mesh of their own, shown while the thing is lit."));
	TAutoConsoleVariable<float> CVarEnvMetal(TEXT("ce.Render.EnvMetal"), 0.3f,
		TEXT("How metallic environment-mapped surfaces (window glass, chrome) are drawn, at the material's full mask scale (mirrors are wholly). 0: off. For meshes loaded after."));
	TAutoConsoleVariable<float> CVarEffectEnvMap(TEXT("ce.Render.EffectEnvMap"), 1.f,
		TEXT("Strength of effect surfaces' environment map shine (glass, insect wings, eyes), times each material's own. 0: off. For meshes loaded after."));
	TAutoConsoleVariable<bool> CVarSkinShading(TEXT("ce.Skin.Shading"), true,
		TEXT("Actor skin with light scattered under it (M_CE_Skin, Subsurface Profile) and glossy eyes (M_CE_Eye); off: drawn as any surface. For meshes loaded after."));
	TAutoConsoleVariable<float> CVarSkinWrinkles(TEXT("ce.Skin.Wrinkles"), 0.35f, TEXT("How much of the face's wrinkle normal map shows (0-1)."));
	TAutoConsoleVariable<float> CVarSkinPores(TEXT("ce.Skin.Pores"), 0.3f, TEXT("Strength of the tiling pore detail on skin (0 = none)."));
	TAutoConsoleVariable<float> CVarSkinPoreTiling(TEXT("ce.Skin.PoreTiling"), 14.f, TEXT("Pore detail repeats across a skin texture."));
	TAutoConsoleVariable<float> CVarSkinScatter(TEXT("ce.Skin.Scatter"), 1.f, TEXT("How far light spreads under skin (0-1)."));
	TAutoConsoleVariable<bool> CVarLogSurfaces(TEXT("ce.LogSurfaces"), false,
		TEXT("Log every mesh shape's material file, textures and blend flags as meshes load."));
	TAutoConsoleVariable<bool> CVarWind(TEXT("ce.Wind"), true, TEXT("Trees and plants sway in the wind. Applies to newly loaded meshes."));
	TAutoConsoleVariable<float> CVarWindDeadStiffness(TEXT("ce.Wind.DeadTrees"), 0.5f,
		TEXT("Sway of dead and burnt trees relative to living ones. Applies to newly loaded meshes."));
	TAutoConsoleVariable<float> CVarWindFlatRatio(TEXT("ce.Wind.FlatRatio"), 0.15f, TEXT("Meshes less tall than this times their width lie on the ground and get no wind. Applies to newly loaded meshes."));
	TAutoConsoleVariable<float> CVarWindFlutter(TEXT("ce.Wind.Flutter"), 2.5f, TEXT("Leaf flutter, cm at full wind. Applies to newly loaded meshes."));
	TAutoConsoleVariable<bool> CVarFoliageNotSolid(TEXT("ce.FoliageNotSolid"), true,
		TEXT("Alpha-tested grass, plant, vine and leaf shapes inside otherwise solid meshes get no collision (the game's Havok shapes leave them out)."));
	TAutoConsoleVariable<bool> CVarHavokStatic(TEXT("ce.Collision.HavokStatic"), true,
		TEXT("Static meshes whose Havok shapes are all convex pieces collide as those (as in the game) rather than as their drawn triangles."));
	TAutoConsoleVariable<bool> CVarLogCollision(TEXT("ce.LogCollision"), false,
		TEXT("Logs each mesh's Havok collision layers and whether it's solid to the player."));
	TAutoConsoleVariable<bool> CVarParticles(TEXT("ce.Particles"), true,
		TEXT("Draw meshes' particle systems (steam, dust, sparks). Applies to newly loaded meshes."));
	TAutoConsoleVariable<bool> CVarEffects(TEXT("ce.Effects"), true,
		TEXT("Draw effect surfaces (glow cards, light cones, FX). Applies to newly loaded meshes."));
	TAutoConsoleVariable<float> CVarEffectBrightness(TEXT("ce.EffectBrightness"), 1.f,
		TEXT("Multiplier on effect surface brightness (1 = as authored, relative to the current exposure). Applies to newly loaded materials."));
	TAutoConsoleVariable<int32> CVarDebugEffects(TEXT("ce.Debug.Effects"), 0,
		TEXT("Debugging effect surfaces: 1 = ignore palettes, 2 = ignore vertex colours, 4 = show palette colour, 8 = show vertex colour, 16 = show the environment map shine alone."));
	TAutoConsoleVariable<float> CVarEmissiveBrightness(TEXT("ce.EmissiveBrightness"), 1.f,
		TEXT("Multiplier on glowing surfaces (light fixtures, screens, signs): 1 = as authored, relative to the current exposure. Applies to newly loaded materials."));
	TAutoConsoleVariable<float> CVarDecalOffset(TEXT("ce.DecalOffset"), 0.15f,
		TEXT("How far (cm) decal surfaces are lifted off the surface they sit on. Applies to newly loaded materials."));
	TAutoConsoleVariable<bool> CVarNoNormalMaps(TEXT("ce.NoNormalMaps"), false,
		TEXT("Debug: don't apply normal maps (applies to materials created after it is set)."));
	TAutoConsoleVariable<bool> CVarCollisionNeedsHavok(TEXT("ce.CollisionNeedsHavok"), true,
		TEXT("Only meshes with Havok collision on a layer that blocks characters are solid, as in the game (grass and plants aren't). 0 = everything solid."));
	TAutoConsoleVariable<bool> CVarCollision(TEXT("ce.Collision"), true,
		TEXT("Give level meshes collision, cooked from their solid surfaces (not effects, decals or see-through surfaces). Applies to meshes built after it changes."));
	TAutoConsoleVariable<bool> CVarRefraction(TEXT("ce.Refraction"), true,
		TEXT("Draw refraction surfaces (water streams and drips, heat shimmer). Applies to newly loaded meshes."));
	TAutoConsoleVariable<float> CVarRefractionScale(TEXT("ce.RefractionScale"), 1.f,
		TEXT("Multiplier on refraction strength. Applies to newly loaded materials."));

	/** A mesh description for one group of a NIF's shapes, built off the game thread. */
	struct FPreparedGroup
	{
		int32 Part = INDEX_NONE;
		/** The skinned shapes (FNifShape::Skin), and their weights per vertex (vertex ids are 0, 1, 2... in order). */
		bool bSkinned = false;
		TArray<FNifSkinWeights> Skin;
		/** Nothing drawn: one triangle of the part's physics body so it can carry that body. */
		bool bPlaceholder = false;
		/** The glow shapes the model's states switch (FNifShader::GlowByState), drawn only while lit: no collision. */
		bool bGlow = false;
		/** Mesh-space group with skinned shapes (FNifShape::Bones): their bones, and each vertex's weights by vertex id. */
		TArray<FString> BoneNames;
		TArray<FCEBoneWeights> BoneWeights;
		FMeshDescription Description;
		/** The NIF shape behind each material slot, and whether the slot is solid. */
		TArray<int32> Shapes;
		/** Parallel to Shapes: the description vertex id of the shape's first vertex. */
		TArray<int32> FirstVertex;
		TArray<bool> SlotCollides;
		/** Alpha-tested foliage slots (not solid unless the mesh is nothing else). */
		TArray<bool> SlotFoliage;
		/** Bounds of the water surface shapes (BSWaterShaderProperty), mesh space; invalid without any. */
		FBox3f WaterBox = FBox3f(ForceInit);
		/** The mirror shapes' planes (mesh space). */
		TArray<FCEMirrorPlane> Mirrors;
		/** Shape counters only. */
		FCEAssetLoadStats Counts;
	};

	struct FParsedMesh
	{
		FString Path;
		bool bOk = false;
		FString Error;
		FNifMesh Nif;
		/** [0] the static shapes, then one per moving part, then the skinned shapes. */
		TArray<FPreparedGroup> Groups;
		/** A tree or plant: the whole mesh sways from its base. */
		bool bWindMesh = false;
		/** Its switched glow shapes (see FPreparedGroup::bGlow), if it has any. */
		TOptional<FPreparedGroup> Glow;
	};

	/** An effect shape with no texture whose glow the model's states switch (a workshop bulb's halo). */
	static bool IsSwitchedGlow(const FNifShape& Shape) { return Shape.Shader.bEffect && Shape.Shader.GlowByState.Num() > 0 && Shape.Part == INDEX_NONE; }

	struct FPreparedTexture
	{
		/** Shared with the other loads prepared at the same time that want the same file (one decode, held once). */
		TSharedPtr<CEAssetCacheDetail::FDecodedTexture, ESPMode::ThreadSafe> D;
		/** This load decodes it; the others wait for it before their prepare returns. */
		bool bDecodes = false;
	};

	EPixelFormat ToPixelFormat(EDdsFormat Format)
	{
		switch (Format)
		{
		case EDdsFormat::BC1: return PF_DXT1;
		case EDdsFormat::BC2: return PF_DXT3;
		case EDdsFormat::BC3: return PF_DXT5;
		case EDdsFormat::BC4: return PF_BC4;
		case EDdsFormat::BC5: return PF_BC5;
		case EDdsFormat::BC6H: return PF_BC6H;
		case EDdsFormat::BC7: return PF_BC7;
		case EDdsFormat::RGBA8: return PF_R8G8B8A8;
		case EDdsFormat::BGRA8: return PF_B8G8R8A8;
		default: return PF_Unknown;
		}
	}

	/** A flat texture's mips as Unreal platform data (null if none can be used). */
	FTexturePlatformData* BuildTexturePlatformData(const FDdsImage& Image, int32 MaxSize, int64& OutBytes)
	{
		const EPixelFormat Format = ToPixelFormat(Image.Format);
		if (Format == PF_Unknown || Image.Faces != 1)
		{
			return nullptr;
		}
		const int32 BlockX = GPixelFormats[Format].BlockSizeX;
		const int32 BlockY = GPixelFormats[Format].BlockSizeY;

		// Keep mips that fit the size limit and are whole blocks. A texture over the limit without smaller mips (some
		// mods ship 4K textures with no mip chain) keeps its full size rather than being dropped.
		bool bAnyFits = false;
		for (const FDdsImage::FMip& Mip : Image.Mips) bAnyFits |= Mip.Width <= MaxSize && Mip.Height <= MaxSize;
		TArray<const FDdsImage::FMip*> Mips;
		for (const FDdsImage::FMip& Mip : Image.Mips)
		{
			if (bAnyFits && (Mip.Width > MaxSize || Mip.Height > MaxSize))
			{
				continue;
			}
			if (Mip.Width % BlockX != 0 || Mip.Height % BlockY != 0)
			{
				break;
			}
			Mips.Add(&Mip);
		}
		if (Mips.Num() == 0)
		{
			return nullptr;
		}

		FTexturePlatformData* Platform = new FTexturePlatformData();
		Platform->SizeX = Mips[0]->Width;
		Platform->SizeY = Mips[0]->Height;
		Platform->SetNumSlices(1);
		Platform->PixelFormat = Format;
		for (const FDdsImage::FMip* Src : Mips)
		{
			FTexture2DMipMap* Mip = new FTexture2DMipMap(Src->Width, Src->Height, 1);
			Platform->Mips.Add(Mip);
			Mip->BulkData.Lock(LOCK_READ_WRITE);
			void* Dest = Mip->BulkData.Realloc(Src->Size);
			FMemory::Memcpy(Dest, Image.Data.GetData() + Src->Offset, Src->Size);
			Mip->BulkData.Unlock();
			OutBytes += Src->Size;
		}
		return Platform;
	}

	/** Streamed by on-screen size when it has mips to stream (Unreal streams square-or-not power-of-two sizes only). */
	bool CanStream(const FTexturePlatformData& Platform)
	{
		return Platform.Mips.Num() > 1 && FMath::IsPowerOfTwo(Platform.SizeX) && FMath::IsPowerOfTwo(Platform.SizeY);
	}

	/** People's textures (bodies, faces and their tints, hair, eyes): the game keeps them all under this folder. */
	bool IsCharacterTexture(const FString& Path)
	{
		return Path.StartsWith(TEXT("textures/actors/character/"), ESearchCase::IgnoreCase);
	}

	UTexture2D* CreateTexture(UObject* Outer, const FDdsImage& Image, ETextureRole Role, int32 MaxSize, int64& OutBytes, UCETextureMipProviderFactory* Stream = nullptr,
		bool bCharacter = false)
	{
		FTexturePlatformData* Platform = BuildTexturePlatformData(Image, MaxSize, OutBytes);
		if (!Platform)
		{
			return nullptr;
		}
		UTexture2D* Texture = NewObject<UTexture2D>(Outer, NAME_None, RF_Transient);
		Texture->SetPlatformData(Platform);
		Texture->bNotOfflineProcessed = true;
		Texture->NeverStream = true;
		Texture->SRGB = Role == ETextureRole::Color;
		Texture->CompressionSettings = Role == ETextureRole::Normal ? TC_Normalmap : (Role == ETextureRole::Linear ? TC_Masks : TC_Default);
		// People's textures in Unreal's character groups: the streamer loads them first and, when the pool is short,
		// takes mips from the world's before theirs (a face is looked at from close up; the pool ran 1-2 GB short at
		// 3440x1440 and the player's skin was drawn a mip down). The groups' size and filter settings are the world's.
		Texture->LODGroup = !bCharacter ? TEXTUREGROUP_World
			: Role == ETextureRole::Normal ? TEXTUREGROUP_CharacterNormalMap
			: Role == ETextureRole::Linear ? TEXTUREGROUP_CharacterSpecular
			: TEXTUREGROUP_Character;
		if (Stream && CanStream(*Platform))
		{
			CETextureStreaming::MakeStreamable(*Texture, *Stream);
		}
		Texture->UpdateResource();
		return Texture;
	}

	/** A cube map (six faces of the DDS, each mip holding all six in Unreal's order, which is the DDS's), read raw. */
	UTextureCube* CreateCubeTexture(UObject* Outer, const FDdsImage& Image, int32 MaxSize, int64& OutBytes)
	{
		const EPixelFormat Format = ToPixelFormat(Image.Format);
		if (Format == PF_Unknown || Image.Faces != 6)
		{
			return nullptr;
		}
		const int32 BlockX = GPixelFormats[Format].BlockSizeX;
		const int32 BlockY = GPixelFormats[Format].BlockSizeY;
		TArray<const FDdsImage::FMip*> Mips;
		for (const FDdsImage::FMip& Mip : Image.Mips)
		{
			if (Mips.IsEmpty() && Mip.Width > MaxSize && &Mip != &Image.Mips.Last()) continue;
			if (Mip.Width % BlockX != 0 || Mip.Height % BlockY != 0) break;
			Mips.Add(&Mip);
		}
		if (Mips.Num() == 0)
		{
			return nullptr;
		}
		UTextureCube* Texture = NewObject<UTextureCube>(Outer, NAME_None, RF_Transient);
		FTexturePlatformData* Platform = new FTexturePlatformData();
		Platform->SizeX = Mips[0]->Width;
		Platform->SizeY = Mips[0]->Height;
		Platform->SetIsCubemap(true);
		Platform->SetNumSlices(6);
		Platform->PixelFormat = Format;
		for (const FDdsImage::FMip* Src : Mips)
		{
			FTexture2DMipMap* Mip = new FTexture2DMipMap(Src->Width, Src->Height, 1);
			Platform->Mips.Add(Mip);
			Mip->BulkData.Lock(LOCK_READ_WRITE);
			uint8* Dest = static_cast<uint8*>(Mip->BulkData.Realloc(Src->Size * 6));
			for (int32 Face = 0; Face < 6; ++Face)
			{
				FMemory::Memcpy(Dest + Src->Size * Face, Image.Data.GetData() + Image.FaceStride * Face + Src->Offset, Src->Size);
			}
			Mip->BulkData.Unlock();
			OutBytes += Src->Size * 6;
		}
		Texture->SetPlatformData(Platform);
		Texture->bNotOfflineProcessed = true;
		Texture->NeverStream = true;
		Texture->SRGB = false; // added as it is, in display terms (see M_CE_Effect)
		Texture->LODGroup = TEXTUREGROUP_World;
		Texture->UpdateResource();
		return Texture;
	}

	/** Effect surface from its .bgem if there is one, else from the NIF's inline parameters. */
	FSurface ResolveEffect(const FNifShader& Shader, const FEffectMaterialFile* Material)
	{
		FSurface S;
		S.bEffect = true;
		uint8 Destination;
		if (Material)
		{
			S.Diffuse = Material->BaseTexture;
			S.Palette = Material->GrayscaleTexture;
			S.Normal = Material->NormalTexture;
			S.bTwoSided = Material->bTwoSided;
			S.bAlphaBlend = Material->AlphaBlendMode != 0;
			S.bRefraction = Material->bRefraction;
			S.bPaletteColor = !Material->GrayscaleTexture.IsEmpty() && !Material->bGrayscaleToPaletteAlpha;
			S.bPaletteAlpha = !Material->GrayscaleTexture.IsEmpty() && Material->bGrayscaleToPaletteAlpha;
			S.bFalloff = Material->bFalloff;
			S.Color = Material->BaseColor * Material->BaseColorScale;
			S.Color.A = Material->Alpha;
			S.Falloff = FVector4f(Material->FalloffStartAngle, Material->FalloffStopAngle, Material->FalloffStartOpacity, Material->FalloffStopOpacity);
			S.SoftDepth = Material->bSoft ? Material->SoftDepth : 0.f;
			S.LightingInfluence = Material->bEffectLighting ? FMath::Clamp(Material->LightingInfluence, 0.f, 1.f) : 0.f;
			S.bClampU = !Material->bTileU;
			S.bClampV = !Material->bTileV;
			S.UVOffset = Material->UVOffset;
			S.UVScale = Material->UVScale;
			if (Material->bEnvironmentMapping)
			{
				S.EnvMap = Material->EnvMapTexture;
				S.EnvMask = Material->EnvMapMaskTexture;
				S.EnvScale = Material->EnvMapScale;
			}
			Destination = uint8(Material->DestinationBlend);
		}
		else
		{
			S.Diffuse = Shader.EffectTexture;
			S.Palette = Shader.EffectPalette;
			S.Normal = Shader.EffectNormal;
			S.bTwoSided = Shader.bTwoSided;
			S.bAlphaBlend = Shader.bAlphaBlend;
			S.bRefraction = Shader.IsRefraction();
			S.bPaletteColor = !S.Palette.IsEmpty() && (Shader.Flags1 & FNifShader::Flags1PaletteColor);
			S.bPaletteAlpha = !S.Palette.IsEmpty() && (Shader.Flags1 & FNifShader::Flags1PaletteAlpha);
			S.bFalloff = (Shader.Flags1 & FNifShader::Flags1Falloff) != 0;
			S.Color = Shader.EffectColor * Shader.EffectColorScale;
			S.Color.A = Shader.EffectColor.A;
			S.Falloff = FVector4f(Shader.FalloffStartAngle, Shader.FalloffStopAngle, Shader.FalloffStartOpacity, Shader.FalloffStopOpacity);
			S.SoftDepth = (Shader.Flags1 & FNifShader::Flags1SoftEffect) ? Shader.EffectSoftDepth : 0.f;
			S.LightingInfluence = (Shader.Flags2 & FNifShader::Flags2EffectLighting) ? Shader.EffectLightingInfluence : 0.f;
			S.bClampU = Shader.EffectClampMode == 0 || Shader.EffectClampMode == 1;
			S.bClampV = Shader.EffectClampMode == 0 || Shader.EffectClampMode == 2;
			S.UVOffset = Shader.UVOffset;
			S.UVScale = Shader.UVScale;
			if (Shader.Flags1 & FNifShader::Flags1EnvironmentMapping)
			{
				S.EnvMap = Shader.EffectEnvMap;
				S.EnvMask = Shader.EffectEnvMask;
				S.EnvScale = Shader.EffectEnvScale;
			}
			Destination = Shader.DestinationBlend;
		}
		// Destination factor "one": light added on top (glows, light cones).
		S.bAdditive = S.bAlphaBlend && Destination == 0;
		S.EnvScale = S.EnvMap.IsEmpty() || S.bRefraction ? 0.f : FMath::Max(0.f, S.EnvScale * CVarEffectEnvMap.GetValueOnAnyThread());
		if (S.EnvScale <= 0.f)
		{
			S.EnvMap.Reset();
			S.EnvMask.Reset();
		}
		S.UVScroll = Shader.UVScroll;
		if (Shader.HeldAlpha.IsSet())
		{
			S.Color.A = Shader.HeldAlpha.GetValue();
			S.bHidden = S.bAlphaBlend && S.Color.A <= 0.f;
		}
		return S;
	}

	TAutoConsoleVariable<bool> CVarEnvTint(TEXT("ce.Render.EnvTint"), true,
		TEXT("Environment-mapped surfaces shine in their cube map's average colour (as the game adds the cube map), not clean silver. For meshes loaded after."));

	/** A cube map's average colour (linear), from its smallest mips of 4x4 or more; null if it can't be read. */
	TOptional<FLinearColor> CubeAverage(const FDataVfs& Vfs, const FString& Texture)
	{
		FString Path = Texture.ToLower().Replace(TEXT("\\"), TEXT("/"));
		if (Path.IsEmpty()) return {};
		if (!Path.StartsWith(TEXT("textures/"))) Path = TEXT("textures/") + Path;
		static FCriticalSection Lock;
		static TMap<FString, TOptional<FLinearColor>> Cache;
		{
			FScopeLock Guard(&Lock);
			if (const TOptional<FLinearColor>* Found = Cache.Find(Path)) return *Found;
		}
		TOptional<FLinearColor> Out;
		TArray64<uint8> Bytes;
		FString Error;
		FDdsImage Image;
		if (Vfs.ReadFile(Path, Bytes, Error) && CEData::ReadDds(MoveTemp(Bytes), Image, Error) && Image.Mips.Num())
		{
			int32 Mip = 0;
			while (Mip + 1 < Image.Mips.Num() && Image.Mips[Mip + 1].Width >= 4 && Image.Mips[Mip + 1].Height >= 4) ++Mip;
			const FDdsImage::FMip& M = Image.Mips[Mip];
			const int32 W = FMath::Max(4, M.Width), H = FMath::Max(4, M.Height);
			TArray<uint8> Rgba;
			Rgba.SetNumUninitialized(W * H * 4);
			FLinearColor Sum = FLinearColor::Transparent;
			int64 N = 0;
			for (int32 Face = 0; Face < Image.Faces; ++Face)
			{
				const int64 At = Face * Image.FaceStride + M.Offset;
				if (At + FDdsImage::MipSize(Image.Format, W, H) > Image.Data.Num()) break;
				if (!CEMipGen::DecodeBlocks(Image.Format, Image.Data.GetData() + At, W, H, Rgba.GetData())) break;
				const bool bBgra = Image.Format == EDdsFormat::BGRA8;
				for (int32 i = 0; i < W * H; ++i)
				{
					const uint8* P = Rgba.GetData() + i * 4;
					Sum += FLinearColor(FColor(bBgra ? P[2] : P[0], P[1], bBgra ? P[0] : P[2], 255));
					++N;
				}
			}
			if (N) Out = FLinearColor(Sum.R / N, Sum.G / N, Sum.B / N, 1.f);
		}
		UE_LOG(LogCEWorld, Verbose, TEXT("Env map %s: average %s"), *Path, Out ? *Out->ToString() : TEXT("unreadable"));
		FScopeLock Guard(&Lock);
		Cache.Add(Path, Out);
		return Out;
	}

	FSurface ResolveSurface(const FNifShader& Shader, const FMaterialFile* Material)
	{
		FSurface S;
		if (Material)
		{
			S.Diffuse = Material->Diffuse;
			S.Normal = Material->Normal;
			S.SmoothSpec = Material->SmoothSpec;
			if (Material->bEmitEnabled && Material->EmittanceMult > 0.f)
			{
				S.Emissive = Material->EmittanceColor * Material->EmittanceMult;
				S.Emissive.A = 1.f;
				S.Glow = Material->bGlowMap ? Material->Glow : FString();
			}
			S.bTwoSided = Material->bTwoSided;
			S.bAlphaTest = Material->bAlphaTest;
			// Tile flags 0 = clamped: grass cards' UVs run past the texture, whose edges are transparent.
			S.bClampU = !Material->bTileU;
			S.bClampV = !Material->bTileV;
			S.bAlphaBlend = Material->AlphaBlendMode != 0;
			S.bDecal = Material->bDecal || Shader.IsDecal();
			S.bRefraction = Material->bRefraction || Shader.IsRefraction();
			S.RefractionStrength = Material->bRefraction ? Material->RefractionPower : Shader.RefractionStrength;
			S.AlphaThreshold = Material->AlphaTestRef / 255.f;
			S.UVOffset = Material->UVOffset;
			// Environment mapping on a solid surface: a mirror (by its material's name) reflects wholly, the rest
			// (window glass, chrome, polished metal) a little more than plain paint would.
			if (Material->bEnvironmentMapping && !S.bAlphaBlend && !S.bRefraction && !S.bDecal && CVarEnvMetal.GetValueOnAnyThread() > 0.f)
			{
				const FString Path = Shader.MaterialPath.ToLower();
				S.bMirror = Path.Contains(TEXT("mirror"));
				// (A mirror's specular map is a mask: anything but grime is clean glass.)
				S.EnvMetal = S.bMirror ? 4.f : FMath::Clamp(Material->EnvMapMaskScale, 0.f, 1.f) * CVarEnvMetal.GetValueOnAnyThread();
			}
			S.UVScale = Material->UVScale;
			S.bFaceGen = Material->bFaceGen;
			S.bSkinTint = Material->bSkinTint;
			// Hair, or greyscale coloured by the hair colour gradient (beards and hairlines whatever their part type).
			S.bHairTint = Material->bHair || (Material->bGrayscaleToPaletteColor && Material->GrayscaleTexture.Contains(TEXT("haircolor")));
			if (!S.bHairTint && Material->bGrayscaleToPaletteColor && !Material->GrayscaleTexture.IsEmpty())
			{
				S.ObjectPalette = Material->GrayscaleTexture;
				S.PaletteRow = Material->GrayscaleToPaletteScale;
			}
			// Skin: what the game shades with its subsurface term (or tints as skin), drawn solid; eyes by their flag.
			const bool bSolid = !S.bAlphaBlend && !S.bAlphaTest && !S.bDecal && !S.bRefraction && !S.bHairTint;
			S.bSkin = bSolid && (Material->bSubsurface || Material->bFaceGen || Material->bSkinTint);
			S.bEye = bSolid && !S.bSkin && Material->bEye;
			if (S.bSkin || S.bEye) S.Wrinkles = S.bSkin ? Material->Wrinkles : FString();
			// (Every surface: its gloss and specular maps are scaled by these; drawn at 1 they were all glossier than made.)
			S.SpecularMult = Material->bSpecularEnabled ? Material->SpecularMult : 0.f;
			S.Smoothness = Material->Smoothness;
		}
		else
		{
			S.Diffuse = Shader.Textures.IsValidIndex(0) ? Shader.Textures[0] : FString();
			S.Normal = Shader.Textures.IsValidIndex(1) ? Shader.Textures[1] : FString();
			// Model-space normal maps would light the surface as if it faced sideways in a tangent-space material:
			// use the vertex normals instead until there's a model-space material.
			if (Shader.Flags1 & FNifShader::Flags1ModelSpaceNormals)
			{
				S.Normal.Reset();
			}
			S.SmoothSpec = Shader.Textures.IsValidIndex(7) ? Shader.Textures[7] : FString();
			if ((Shader.Flags1 & FNifShader::Flags1OwnEmit) && Shader.EmissiveMultiple > 0.f)
			{
				S.Emissive = Shader.EmissiveColor * Shader.EmissiveMultiple;
				S.Emissive.A = 1.f;
				S.Glow = (Shader.Flags2 & FNifShader::Flags2GlowMap) && Shader.Textures.IsValidIndex(2) ? Shader.Textures[2] : FString();
			}
			S.bTwoSided = Shader.bTwoSided;
			S.bAlphaTest = Shader.bAlphaTest;
			S.bAlphaBlend = Shader.bAlphaBlend;
			S.bDecal = Shader.IsDecal();
			S.bRefraction = Shader.IsRefraction();
			S.RefractionStrength = Shader.RefractionStrength;
			S.AlphaThreshold = Shader.AlphaThreshold / 255.f;
			S.UVOffset = Shader.UVOffset;
			S.UVScale = Shader.UVScale;
		}
		S.UVScroll = Shader.UVScroll;
		if (Shader.HeldRefraction.IsSet())
		{
			S.RefractionStrength = Shader.HeldRefraction.GetValue();
		}
		S.bHidden = Shader.HeldAlpha.IsSet() && Shader.HeldAlpha.GetValue() <= 0.f && S.bAlphaBlend;
		if (S.bRefraction && S.Diffuse == S.Normal)
		{
			S.Diffuse.Reset(); // refraction-only: slot 0 holds the normal map
		}
		return S;
	}
}

namespace CEAssetCacheDetail
{
	/** A texture file read and decoded for the loads that want it, until one of them commits it. */
	struct FDecodedTexture
	{
		FString Path;
		ETextureRole Role = ETextureRole::Color;
		FDdsImage Image;
		FString Error;
		bool bMissing = false;
		/** Shipped without mips and read on the game thread: the chain is made on a worker after the texture is up. */
		bool bMipsLater = false;
		/** Decoded: the fields above are final. */
		std::atomic<bool> bReady{false};
		/** A commit has had it: the image is gone (a later commit that still needs the texture reads it again). */
		std::atomic<bool> bCommitted{false};
		TSharedPtr<FCEPendingBudget, ESPMode::ThreadSafe> Budget;
		int64 HeldBytes = 0;

		/** Counts the decoded image as pending. */
		void Hold()
		{
			HeldBytes = Image.Data.Num();
			if (Budget && HeldBytes) Budget->Add(HeldBytes);
		}
		void Free()
		{
			Image = FDdsImage();
			if (Budget && HeldBytes) Budget->Remove(HeldBytes);
			HeldBytes = 0;
		}
		~FDecodedTexture() { Free(); }
	};

	/** A mesh parsed for the loads that want it (one parse for loads prepared at the same time). */
	struct FSharedMesh
	{
		FParsedMesh M;
		TArray<FSurface> Surfaces;
		/** Per particle system. */
		TArray<FSurface> ParticleSurfaces;
		/** The textures its surfaces use (before the known ones are left out), for the loads that share it. */
		TArray<TPair<FString, ETextureRole>> Wanted;
		/** Parsed: the fields above are final. */
		std::atomic<bool> bReady{false};
	};

	/** Pending bytes a load holds (its parsed meshes, an estimate) until it's committed or dropped. */
	struct FPendingHold
	{
		FPendingHold(TSharedRef<FCEPendingBudget, ESPMode::ThreadSafe> InBudget, int64 InBytes) : Budget(InBudget), Bytes(InBytes) { Budget->Add(Bytes); }
		~FPendingHold() { Budget->Remove(Bytes); }
		TSharedRef<FCEPendingBudget, ESPMode::ThreadSafe> Budget;
		int64 Bytes = 0;
	};

	/** Rough memory of a parsed mesh and its mesh descriptions. */
	int64 EstimateMeshBytes(const FParsedMesh& M)
	{
		int64 Bytes = 0;
		for (const FNifShape& Shape : M.Nif.Shapes)
		{
			Bytes += int64(Shape.Positions.Num()) * (36 + 80) + int64(Shape.Indices.Num()) * (4 + 14)
				+ int64(Shape.Skin.Num() + Shape.BoneWeights.Num()) * 32;
		}
		return Bytes;
	}

	/** Reads and decodes a texture (and makes its mips when it has none). */
	void DecodeTexture(const FDataVfs& Vfs, FDecodedTexture& T, bool bGameThread)
	{
		TArray64<uint8> Bytes;
		if (!Vfs.ReadFile(T.Path, Bytes, T.Error))
		{
			T.bMissing = true;
			return;
		}
		if (CEData::ReadDds(MoveTemp(Bytes), T.Image, T.Error) && T.Image.Mips.Num() == 1 && T.Role != ETextureRole::Cube
			&& CVarGenerateMips.GetValueOnAnyThread())
		{
			const int32 W = T.Image.Width, H = T.Image.Height;
			// Loads the game thread waits for (bodies, weapons) leave big mip chains to a worker: a 4K BC7 takes ~0.3 s to encode.
			if (bGameThread && int64(W) * H > 512 * 512)
			{
				T.bMipsLater = true;
				return;
			}
			const double MipStart = FPlatformTime::Seconds();
			FString Why;
			if (CEMipGen::GenerateMips(T.Image, T.Role == ETextureRole::Color, &Why))
			{
				UE_LOG(LogCEWorld, Log, TEXT("Mips generated for %s (%dx%d, %d levels, %.0f ms: %s)"), *T.Path, W, H, T.Image.Mips.Num(),
					(FPlatformTime::Seconds() - MipStart) * 1000.0, *Why);
			}
			else
			{
				UE_LOG(LogCEWorld, Verbose, TEXT("No mips generated for %s (%dx%d): %s"), *T.Path, W, H, *Why);
			}
		}
	}
}
using CEAssetCacheDetail::FDecodedTexture;

static TAutoConsoleVariable<int32> CVarPendingMaxMB(TEXT("ce.Cache.PendingMaxMB"), 2048,
	TEXT("Most memory (MB) loads may hold decoded but not yet made into Unreal objects (textures, meshes) while the game thread is busy: past it, workers wait before preparing more until the game thread catches up. 0: no cap."));
static TAutoConsoleVariable<float> CVarPendingMaxWait(TEXT("ce.Cache.PendingMaxWaitSeconds"), 30.f,
	TEXT("Longest a load's worker waits under ce.Cache.PendingMaxMB before going on anyway."));

/** Parsed files waiting to become Unreal objects; see UCEAssetCache::PrepareAssets. */
struct FCEPreparedAssets
{
	/** The parsed meshes' pending bytes (an estimate), let go once committed. */
	TSharedPtr<CEAssetCacheDetail::FPendingHold, ESPMode::ThreadSafe> MeshHold;
	/** Its meshes: parsed by this load, or shared with another prepared at the same time. */
	TArray<TSharedPtr<CEAssetCacheDetail::FSharedMesh, ESPMode::ThreadSafe>> Meshes;
	TArray<FPreparedTexture> Textures;
	int32 MeshesRequested = 0;
	int32 MaterialFilesMissing = 0;
	double ParseSeconds = 0;
	// Commit progress.
	int32 NextTexture = 0;
	int32 NextMesh = 0;
	bool bCounted = false;
};

bool UCEAssetCache::IsKnown(const FString& Path) const
{
	FReadScopeLock Lock(KnownLock);
	return Known.Contains(Path);
}

void UCEAssetCache::MarkKnown(const FString& Path)
{
	FWriteScopeLock Lock(KnownLock);
	Known.Add(Path);
}

UCEAssetCache::UCEAssetCache()
	: Pending(MakeShared<FCEPendingBudget, ESPMode::ThreadSafe>())
	, TexturesInFlight(MakeShared<TCEInFlight<FDecodedTexture>, ESPMode::ThreadSafe>())
	, MeshesInFlight(MakeShared<TCEInFlight<CEAssetCacheDetail::FSharedMesh>, ESPMode::ThreadSafe>())
{
}

FQueuedThreadPool& UCEAssetCache::GetPreparePool()
{
	static FQueuedThreadPool* Pool = []
	{
		if (!FPlatformProcess::SupportsMultithreading()) return GThreadPool;
		FQueuedThreadPool* Made = FQueuedThreadPool::Allocate();
		// As many as GThreadPool runs at once; a megabyte of stack each, as the editor's pool threads have. Below normal:
		// the game thread's own loads (bodies, weapons) and the task graph (where a prepare's parallel work runs) go first.
		Made->Create(FMath::Max(2, FPlatformMisc::NumberOfWorkerThreadsToSpawn()), 1024 * 1024, TPri_BelowNormal, TEXT("CEAssetPrepare"));
		FCoreDelegates::OnExit.AddLambda([Made] { Made->Destroy(); });
		return Made;
	}();
	return *Pool;
}

void UCEAssetCache::WaitForPendingRoom() const
{
	const int64 Cap = int64(FMath::Max(0, CVarPendingMaxMB.GetValueOnAnyThread())) << 20;
	if (Cap <= 0 || Pending->GetHeld() <= Cap)
	{
		return;
	}
	if (!bPendingGateLogged.exchange(true))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Pending assets over ce.Cache.PendingMaxMB (%.0f of %d MB): loads wait for the game thread to commit before preparing more"),
			Pending->GetHeld() / 1048576.0, CVarPendingMaxMB.GetValueOnAnyThread());
	}
	const double Start = FPlatformTime::Seconds();
	const FCEPendingBudget::EWait Result = Pending->WaitForRoom(Cap, FMath::Max(0.f, CVarPendingMaxWait.GetValueOnAnyThread()));
	Pending->CountWait(FPlatformTime::Seconds() - Start);
	if (Result == FCEPendingBudget::EWait::TimedOut)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Pending assets still over ce.Cache.PendingMaxMB after %.0f s (%.0f MB held): a load goes on anyway"),
			FPlatformTime::Seconds() - Start, Pending->GetHeld() / 1048576.0);
	}
}

void UCEAssetCache::LogPendingBurst()
{
	const FCEPendingBudget::FBurst B = Pending->TakeBurst();
	bPendingGateLogged = false;
	if (B.Decoded + B.Shared + B.MeshDuplicates == 0)
	{
		return;
	}
	// Loud for the big bursts (a save's load, a fast trip across cells); a body or a weapon on its own is Verbose.
	if (B.PeakBytes < (256ll << 20) && B.Waits == 0)
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Loads committed: peak %.0f MB pending; %d textures decoded, %d shared"), B.PeakBytes / 1048576.0, B.Decoded, B.Shared);
		return;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Loads committed: peak %.0f MB held prepared but uncommitted; %d textures decoded, %d decodes shared by loads prepared together; %d meshes also parsed by another load; gate waits %d (%.1f s)"),
		B.PeakBytes / 1048576.0, B.Decoded, B.Shared, B.MeshDuplicates, B.Waits, B.WaitSeconds);
}

void UCEAssetCache::Initialize(TSharedRef<const FCEGameData> InGameData)
{
	GameData = InGameData;
}

UStaticMesh* UCEAssetCache::FindMesh(const FString& MeshPath) const
{
	const TObjectPtr<UStaticMesh>* Found = Meshes.Find(MeshPath);
	if (Found) Touch(Found->Get());
	return Found ? Found->Get() : nullptr;
}

bool UCEAssetCache::FindNode(const FString& MeshPath, const FString& Node, FNifTransform& Out) const
{
	const TMap<FString, FNifTransform>* Named = NamedNodes.Find(MeshPath);
	const FNifTransform* Found = Named ? Named->Find(Node.ToLower()) : nullptr;
	if (Found) Out = *Found;
	return Found != nullptr;
}

const FCEAnimatedModel* UCEAssetCache::FindAnimated(const FString& MeshPath) const
{
	const TUniquePtr<FCEAnimatedModel>* Found = Animated.Find(MeshPath);
	return Found ? Found->Get() : nullptr;
}

UTexture2D* UCEAssetCache::FindTexture(const FString& Path) const
{
	const TObjectPtr<UTexture2D>* Found = Textures.Find(Path);
	if (Found) Touch(Found->Get());
	return Found ? Found->Get() : nullptr;
}

FString UCEAssetCache::FindTexturePath(const UTexture* Texture) const
{
	if (!Texture) return FString();
	for (const TPair<FString, TObjectPtr<UTexture2D>>& T : Textures)
	{
		if (T.Value.Get() == Texture) return T.Key;
	}
	return FString();
}

UMaterialInterface* UCEAssetCache::GetOpaqueBaseMaterial(bool bTwoSided)
{
	return GetBaseMaterial(bTwoSided ? EVariant::OpaqueTwoSided : EVariant::Opaque);
}

UMaterialInterface* UCEAssetCache::GetBaseMaterial(EVariant Variant)
{
	if (BaseMaterials.Num() == 0)
	{
		static const TCHAR* Names[] = { TEXT("M_CE_Opaque"), TEXT("M_CE_OpaqueTwoSided"), TEXT("M_CE_Masked"), TEXT("M_CE_MaskedTwoSided"), TEXT("M_CE_Translucent"),
			TEXT("M_CE_Effect"), TEXT("M_CE_EffectTwoSided"), TEXT("M_CE_EffectAdditive"), TEXT("M_CE_EffectAdditiveTwoSided"),
			TEXT("M_CE_Refraction"), TEXT("M_CE_RefractionTwoSided"), TEXT("M_CE_LodOpaque"), TEXT("M_CE_LodMasked"), TEXT("M_CE_LodMaskedTwoSided"),
			TEXT("M_CE_OpaqueWind"), TEXT("M_CE_OpaqueTwoSidedWind"), TEXT("M_CE_MaskedWind"), TEXT("M_CE_MaskedTwoSidedWind"),
			TEXT("M_CE_Skin"), TEXT("M_CE_Eye") };
		static_assert(UE_ARRAY_COUNT(Names) == int32(EVariant::Num));
		for (const TCHAR* Name : Names)
		{
			UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, *FString::Printf(TEXT("/CEWorld/Materials/%s.%s"), Name, Name));
			if (!Material)
			{
				UE_LOG(LogCEWorld, Error, TEXT("Base material %s missing - run Scripts\\CreateMaterials.ps1. Using the default material."), Name);
				Material = UMaterial::GetDefaultMaterial(MD_Surface);
			}
			BaseMaterials.Add(Material);
		}
	}
	return BaseMaterials[int32(Variant)];
}

/** Grass, plants, vines and tree foliage, by material or texture path. */
static bool IsFoliagePath(const FString& Path)
{
	FString P = Path.ToLower();
	P.ReplaceCharInline(TEXT('\\'), TEXT('/'));
	return P.Contains(TEXT("landscape/grass")) || P.Contains(TEXT("landscape/plants")) || P.Contains(TEXT("landscape/trees"))
		|| P.Contains(TEXT("grass")) || P.Contains(TEXT("vine")) || P.Contains(TEXT("leaves")) || P.Contains(TEXT("ivy"))
		|| P.Contains(TEXT("branch")) || P.Contains(TEXT("pottedplant"));
}

/** Leaves, needles, grass, vines: what flutters (dead branches are alpha-tested too, but stay stiff). */
static bool IsLeafPath(const FString& Path)
{
	FString P = Path.ToLower();
	P.ReplaceCharInline(TEXT('\\'), TEXT('/'));
	static const TCHAR* Words[] = { TEXT("leaf"), TEXT("leaves"), TEXT("needle"), TEXT("grass"), TEXT("vine"), TEXT("ivy"), TEXT("fern"),
		TEXT("foliage"), TEXT("canopy"), TEXT("frond"), TEXT("bush"), TEXT("shrub"), TEXT("hedge"), TEXT("weed"), TEXT("flower") };
	for (const TCHAR* Word : Words)
	{
		if (P.Contains(Word)) return true;
	}
	return false;
}

/** Dead or burnt trees: they sway a little but their bare branches are stiff. */
static bool IsDeadTreePath(const FString& Path)
{
	const FString Name = FPaths::GetBaseFilename(Path);
	return Name.Contains(TEXT("dead")) || Name.Contains(TEXT("burnt")) || Name.Contains(TEXT("blasted")) || Name.Contains(TEXT("dry")) || Name.Contains(TEXT("snag"));
}

/** Trees and plants by mesh path; dead wood lying about doesn't sway. */
static bool IsWindMeshPath(const FString& Path)
{
	const bool bPlant = Path.Contains(TEXT("landscape/trees/")) || Path.Contains(TEXT("landscape/plants/")) || Path.Contains(TEXT("landscape/grass/"))
		|| Path.Contains(TEXT("/foliage/")) || Path.Contains(TEXT("/shrubs/")) || Path.Contains(TEXT("/bushes/"));
	static const TCHAR* Dead[] = { TEXT("stump"), TEXT("fallen"), TEXT("log"), TEXT("branchpile"), TEXT("debris"), TEXT("rock"), TEXT("root"), TEXT("lod") };
	if (!bPlant)
	{
		return false;
	}
	const FString Name = FPaths::GetBaseFilename(Path);
	for (const TCHAR* Word : Dead)
	{
		if (Name.Contains(Word)) return false;
	}
	return true;
}

/** A mesh's static shapes (Part = INDEX_NONE) or one moving part as a mesh description; any thread. */
/** A shape's material slot: S<shape>, or W<shape> for placed water (see UCEAssetCache::IsWaterSlot). */
static FName SlotName(const FSurface& Surface, int32 Shape)
{
	return FName(*FString::Printf(TEXT("%s%d"), Surface.bWater ? TEXT("W") : TEXT("S"), Shape));
}

static void PrepareGroup(const FParsedMesh& M, const TArray<FSurface>& Surfaces, int32 Part, FPreparedGroup& Out, bool bSkinnedGroup = false, bool bGlowGroup = false)
{
	Out.Part = Part;
	Out.bSkinned = bSkinnedGroup;
	Out.bGlow = bGlowGroup;
	auto InGroup = [&](const FNifShape& Shape)
	{
		if (bGlowGroup) return IsSwitchedGlow(Shape) && Shape.Skin.Num() == 0;
		return Shape.Part == Part && (Shape.Skin.Num() > 0) == bSkinnedGroup && !(IsSwitchedGlow(Shape) && CVarSwitchedGlow.GetValueOnAnyThread());
	};
	FMeshDescription& Description = Out.Description;
	FStaticMeshAttributes Attributes(Description);
	Attributes.Register();
	TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
	TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
	TVertexInstanceAttributesRef<FVector4f> Colors = Attributes.GetVertexInstanceColors();
	TPolygonGroupAttributesRef<FName> SlotNames = Attributes.GetPolygonGroupMaterialSlotNames();

	// Wind sway, baked into TexCoord1: x = sway in cm at full wind (rising with the square of the height above the
	// mesh's base; short plants bend further for their size than tall trees), y = leaf flutter in cm.
	const bool bBoneWeights = Part == INDEX_NONE && !bSkinnedGroup && M.Nif.Shapes.ContainsByPredicate([](const FNifShape& S) { return S.Part == INDEX_NONE && S.Bones.Num() > 0; });
	bool bAnyWind = false;
	float MinZ = FLT_MAX, MaxZ = -FLT_MAX;
	FBox3f Bounds(ForceInit);
	for (int32 s = 0; s < M.Nif.Shapes.Num(); ++s)
	{
		if (!InGroup(M.Nif.Shapes[s]) || !Surfaces.IsValidIndex(s) || !Surfaces[s].bWind) continue;
		bAnyWind = true;
	}
	if (bAnyWind && M.bWindMesh)
	{
		for (const FNifShape& Shape : M.Nif.Shapes)
		{
			if (!InGroup(Shape)) continue;
			for (const FVector3f& P : Shape.Positions)
			{
				const FVector3f U(CEWorld::ToUnrealPosition(P));
				if (!U.ContainsNaN()) { MinZ = FMath::Min(MinZ, U.Z); MaxZ = FMath::Max(MaxZ, U.Z); Bounds += U; }
			}
		}
	}
	const float Height = MaxZ > MinZ ? MaxZ - MinZ : 0.f;
	float Reach = Height > 1.f ? Height * FMath::Clamp(0.25f * FMath::Pow(100.f / Height, 0.6f), 0.02f, 0.25f) : 0.f;
	if (M.bWindMesh && M.Path.Contains(TEXT("landscape/trees/")))
	{
		// A tree wider than it is tall is lying down (fallen, whatever its name): it doesn't sway.
		const FVector3f Size = Bounds.IsValid ? Bounds.GetSize() : FVector3f::ZeroVector;
		if (Height < 0.6f * FMath::Max(Size.X, Size.Y))
		{
			Reach = 0.f;
		}
		else if (IsDeadTreePath(M.Path))
		{
			Reach *= CVarWindDeadStiffness.GetValueOnAnyThread();
		}
	}
	const float Flutter = CVarWindFlutter.GetValueOnAnyThread();
	if (bAnyWind)
	{
		UVs.SetNumChannels(2);
		++Out.Counts.WindMeshes;
	}

	for (int32 s = 0; s < M.Nif.Shapes.Num(); ++s)
	{
		const FNifShape& Shape = M.Nif.Shapes[s];
		if (!InGroup(Shape))
		{
			continue;
		}
		if (Shape.Shader.bEffect && !Surfaces[s].bLodWater && (!CVarEffects.GetValueOnAnyThread() || (Surfaces[s].Diffuse.IsEmpty() && !bGlowGroup)))
		{
			if (CVarLogSurfaces.GetValueOnAnyThread())
			{
				UE_LOG(LogCEWorld, Log, TEXT("Effect skipped %s [%s] mat=%s (no base texture) f1=%08x"), *M.Path, *Shape.Name, *Shape.Shader.MaterialPath, Shape.Shader.Flags1);
			}
			++Out.Counts.EffectShapesSkipped;
			continue;
		}
		if (Surfaces[s].bHidden)
		{
			++Out.Counts.HiddenShapes;
			continue;
		}
		// Effect refraction (BGEM) isn't drawn yet; lighting refraction that bends nothing at rest is invisible.
		if (Surfaces[s].bRefraction && (Surfaces[s].bEffect || Surfaces[s].RefractionStrength <= 0.f || !CVarRefraction.GetValueOnAnyThread()))
		{
			if (CVarLogSurfaces.GetValueOnAnyThread())
			{
				const FSurface& Sf = Surfaces[s];
				UE_LOG(LogCEWorld, Log, TEXT("Refraction skipped %s [%s] mat=%s normal=%s effect=%d strength=%g ctl=[%s]"), *M.Path, *Shape.Name,
					*Shape.Shader.MaterialPath, *Sf.Normal, Sf.bEffect, Sf.RefractionStrength, *Shape.Shader.ControllerSummary);
			}
			++Out.Counts.RefractionShapesSkipped;
			continue;
		}
		Out.Counts.RefractionShapes += Surfaces[s].bRefraction ? 1 : 0;
		Out.Counts.DecalShapes += Surfaces[s].bDecal ? 1 : 0;
		Out.Counts.EffectShapes += Shape.Shader.bEffect ? 1 : 0;
		++Out.Counts.Shapes;
		if (CVarLogSurfaces.GetValueOnAnyThread())
		{
			const FSurface& Sf = Surfaces[s];
			const FString Effect = Sf.bEffect
				? FString::Printf(TEXT(" EFFECT add=%d palette=%s pc=%d pa=%d falloff=%d %s color=%s soft=%g lit=%g clamp=%d%d"), Sf.bAdditive, *Sf.Palette,
					Sf.bPaletteColor, Sf.bPaletteAlpha, Sf.bFalloff, *Sf.Falloff.ToString(), *Sf.Color.ToString(), Sf.SoftDepth,
					Sf.LightingInfluence, Sf.bClampU, Sf.bClampV)
				: FString();
			UE_LOG(LogCEWorld, Log, TEXT("Surface %s [%s] mat=%s glow=%s emissive=%s diffuse=%s palette=%s@%g test=%d blend=%d two=%d vc=%d colors=%d f1=%08x f2=%08x scroll=%g,%g ctl=[%s]%s"),
				*M.Path, *Shape.Name, *Shape.Shader.MaterialPath, *Sf.Glow, *Sf.Emissive.ToString(), *Sf.Diffuse, *Sf.ObjectPalette, Sf.PaletteRow, Sf.bAlphaTest, Sf.bAlphaBlend, Sf.bTwoSided,
				Shape.Shader.bVertexColors, Shape.Colors.Num() > 0, Shape.Shader.Flags1, Shape.Shader.Flags2, Sf.UVScroll.X, Sf.UVScroll.Y, *Shape.Shader.ControllerSummary, *Effect);
		}
		const FName Slot = SlotName(Surfaces[s], s);
		const FPolygonGroupID Group = Description.CreatePolygonGroup();
		SlotNames[Group] = Slot;
		Out.Shapes.Add(s);
		Out.FirstVertex.Add(Description.Vertices().Num());
		{
			const FSurface& Sf = Surfaces[s];
			// See-through surfaces aren't solid (glass is drawn apart, cobwebs blend), except cut-outs that also blend:
			// chain-link, grates, mesh fences stop a character as in the game.
			// A shadow blocker (a box that keeps sunlight out of a shaft or room) only shades: Vault 111's entrance has one
			// round the lift shaft, its top just under the opening; solid (its own Havok not read), it held the rider up
			// as the lift went down.
			const bool bShadowBlocker = Shape.Name.StartsWith(TEXT("ShadowBlocker"), ESearchCase::IgnoreCase);
			const bool bSolid = !Sf.bEffect && !Sf.bDecal && !Sf.bRefraction && (!Sf.bAlphaBlend || Sf.bAlphaTest) && !Sf.bWater && !bShadowBlocker;
			const bool bFoliage = Sf.bAlphaTest && (IsFoliagePath(Shape.Shader.MaterialPath) || IsFoliagePath(Sf.Diffuse));
			Out.SlotCollides.Add(bSolid && !(bFoliage && CVarFoliageNotSolid.GetValueOnAnyThread()));
			Out.SlotFoliage.Add(bSolid && bFoliage);
		}

		const bool bColors = Shape.Shader.bVertexColors && Shape.Colors.Num() == Shape.Positions.Num();
		// Wind-weighted shapes' vertex alpha isn't opacity (materials cut and fade by it): opaque.
		const bool bWindAlpha = (Shape.Shader.Flags2 & FNifShader::Flags2TreeAnim) != 0;
		// This shape's bones in the group's list (only mesh-space groups of meshes with skinned shapes keep weights).
		TArray<uint16> ShapeBones;
		for (const FString& Bone : Shape.Bones) ShapeBones.Add(uint16(Out.BoneNames.AddUnique(Bone)));
		TArray<FVertexInstanceID> Instances;
		Instances.Reserve(Shape.Positions.Num());
		for (int32 v = 0; v < Shape.Positions.Num(); ++v)
		{
			const FVertexID Vertex = Description.CreateVertex();
			FVector3f Position(CEWorld::ToUnrealPosition(Shape.Positions[v]));
			if (Position.ContainsNaN())
			{
				// Non-finite vertices give ray tracing structures invalid bounds.
				Position = FVector3f::ZeroVector;
				++Out.Counts.NonFiniteVertices;
			}
			Positions[Vertex] = Position;
			if (Surfaces[s].bWater) Out.WaterBox += Position;
			const FVertexInstanceID Instance = Description.CreateVertexInstance(Vertex);
			Normals[Instance] = CEWorld::ToUnrealDirection(Shape.Normals[v]);
			UVs.Set(Instance, 0, Shape.UVs[v]);
			if (bAnyWind)
			{
				const FSurface& Sf = Surfaces[s];
				const float Up = Height > 0.f ? FMath::Clamp((Position.Z - MinZ) / Height, 0.f, 1.f) : 1.f;
				UVs.Set(Instance, 1, Sf.bWind ? FVector2f(M.bWindMesh ? Reach * Up * Up : 0.f, Sf.bFlutter ? Flutter * (M.bWindMesh ? Up : 1.f) : 0.f) : FVector2f::ZeroVector);
			}
			Colors[Instance] = bColors ? FVector4f(FLinearColor(Shape.Colors[v])) : FVector4f(1, 1, 1, 1);
			if (bWindAlpha) Colors[Instance].W = 1.f;
			Instances.Add(Instance);
			if (bSkinnedGroup) Out.Skin.Add(Shape.Skin[v]);
			if (bBoneWeights)
			{
				FCEBoneWeights& W = Out.BoneWeights.AddDefaulted_GetRef();
				if (Shape.BoneWeights.IsValidIndex(v))
				{
					for (int32 k = 0; k < 4; ++k)
					{
						const FNifBoneWeights& From = Shape.BoneWeights[v];
						W.Bones[k] = ShapeBones.IsValidIndex(From.Bones[k]) ? ShapeBones[From.Bones[k]] : 0;
						W.Weights[k] = From.Weights[k];
					}
				}
			}
		}
		// A mirror's glass: its plane and size, for its reflection. The shape may be frame and glass together: the
		// glass is the largest flat area facing the way the shape mostly faces (the frame's front stands proud of it).
		if (Surfaces[s].bMirror && !bSkinnedGroup && Shape.Positions.Num() >= 3)
		{
			struct FTri { FVector3f Mid; FVector3f Facing; float Area; int32 V[3]; };
			TArray<FTri> Tris;
			FVector3f Mean = FVector3f::ZeroVector;
			for (int32 t = 0; t + 2 < Shape.Indices.Num(); t += 3)
			{
				FTri T;
				FVector3f P[3], N = FVector3f::ZeroVector;
				for (int32 k = 0; k < 3; ++k)
				{
					T.V[k] = Shape.Indices[t + k];
					if (!Shape.Positions.IsValidIndex(T.V[k])) { N = FVector3f::ZeroVector; break; }
					P[k] = FVector3f(CEWorld::ToUnrealPosition(Shape.Positions[T.V[k]]));
					if (Shape.Normals.IsValidIndex(T.V[k])) N += FVector3f(CEWorld::ToUnrealDirection(Shape.Normals[T.V[k]]));
				}
				FVector3f Face = FVector3f::CrossProduct(P[1] - P[0], P[2] - P[0]);
				T.Area = 0.5f * Face.Size();
				if (T.Area <= 0.f || !N.Normalize() || !Face.Normalize()) continue;
				T.Mid = (P[0] + P[1] + P[2]) / 3.f;
				// The flat face's own normal (turned the way its vertex normals say it faces).
				T.Facing = FVector3f::DotProduct(Face, N) < 0.f ? -Face : Face;
				Mean += N * T.Area;
				Tris.Add(T);
			}
			if (Mean.Normalize())
			{
				// Area by depth along the facing (half-centimetre steps), of the triangles facing that way.
				TMap<int32, float> AreaAt;
				for (const FTri& T : Tris)
				{
					if (FVector3f::DotProduct(T.Facing, Mean) > 0.95f) AreaAt.FindOrAdd(FMath::RoundToInt(FVector3f::DotProduct(T.Mid, Mean) * 2.f)) += T.Area;
				}
				int32 Depth = 0;
				float Most = 0.f;
				for (const TPair<int32, float>& A : AreaAt) if (A.Value > Most) { Most = A.Value; Depth = A.Key; }
				FVector3f Sum = FVector3f::ZeroVector, Glass = FVector3f::ZeroVector;
				float Total = 0.f;
				FBox3f Box(ForceInit);
				for (const FTri& T : Tris)
				{
					if (FVector3f::DotProduct(T.Facing, Mean) <= 0.95f || FMath::Abs(FMath::RoundToInt(FVector3f::DotProduct(T.Mid, Mean) * 2.f) - Depth) > 1) continue;
					Sum += T.Mid * T.Area;
					Glass += T.Facing * T.Area;
					Total += T.Area;
					for (int32 k = 0; k < 3; ++k) Box += FVector3f(CEWorld::ToUnrealPosition(Shape.Positions[T.V[k]]));
				}
				if (Total > 0.f && Glass.Normalize())
				{
					FCEMirrorPlane& Plane = Out.Mirrors.AddDefaulted_GetRef();
					Plane.Center = FVector(Sum / Total);
					Plane.Normal = FVector(Glass);
					Plane.Radius = FVector(Box.GetExtent()).Size();
				}
			}
		}
		for (int32 t = 0; t + 2 < Shape.Indices.Num(); t += 3)
		{
			int32 Corner[3];
			CEWorld::ToUnrealTriangle(t, Corner);
			const FVertexInstanceID Tri[3] = { Instances[Shape.Indices[Corner[0]]], Instances[Shape.Indices[Corner[1]]], Instances[Shape.Indices[Corner[2]]] };
			if (Tri[0] != Tri[1] && Tri[1] != Tri[2] && Tri[0] != Tri[2])
			{
				Description.CreateTriangle(Group, Tri);
			}
		}
	}
	// Foliage in a solid mesh (grass on a mound, vines on a wall, a tree's leaves) is drawn but not
	// part of the game's Havok shape. A mesh that's all foliage (a hedge) keeps it all.
	if (!Out.SlotCollides.Contains(true))
	{
		for (int32 i = 0; i < Out.SlotCollides.Num(); ++i) Out.SlotCollides[i] = Out.SlotFoliage[i];
	}
	// A physics part with nothing drawn of its own (its triangles are all skinned): one triangle of its body, so it
	// has a mesh to carry the body (the component isn't drawn). Solid keyframed bodies too: Vault 111's gangway is a
	// skinned walkway whose floor and rails are Havok boxes on its bones, moved by the gear door's animation.
	if (Part != INDEX_NONE && !bSkinnedGroup && Description.Triangles().Num() == 0)
	{
		const FHavokBody* Body = M.Nif.Physics.Bodies.FindByPredicate([Part](const FHavokBody& B) { return B.bDynamic && B.Part == Part && B.Convexes.Num() > 0; });
		TArray<FVector3f> Points;
		if (Body) for (const FHavokConvex& C : Body->Convexes) Points.Append(C.Vertices);
		else
		{
			for (const FHavokBody& B : M.Nif.Physics.Bodies)
			{
				if (B.bDynamic || B.Part != Part || !B.bShapeComplete || FNifMesh::IsLayerPassable(B.Layer)) continue;
				for (const FHavokConvex& C : B.Convexes) Points.Append(C.Vertices);
			}
		}
		for (int32 a = 0; a < Points.Num() && !Out.bPlaceholder; ++a)
		{
			for (int32 b = a + 1; b < Points.Num() && !Out.bPlaceholder; ++b)
			{
				for (int32 c = b + 1; c < Points.Num() && !Out.bPlaceholder; ++c)
				{
					if (((Points[b] - Points[a]) ^ (Points[c] - Points[a])).SizeSquared() < 1.f) continue;
					const FPolygonGroupID Group = Description.CreatePolygonGroup();
					SlotNames[Group] = FName(TEXT("Body"));
					FVertexInstanceID Tri[3];
					const FVector3f Corners[3] = { Points[a], Points[c], Points[b] };
					for (int32 k = 0; k < 3; ++k)
					{
						const FVertexID Vertex = Description.CreateVertex();
						Positions[Vertex] = FVector3f(CEWorld::ToUnrealPosition(Corners[k]));
						Tri[k] = Description.CreateVertexInstance(Vertex);
						Normals[Tri[k]] = FVector3f::UpVector;
						UVs.Set(Tri[k], 0, FVector2f::ZeroVector);
						Colors[Tri[k]] = FVector4f(1, 1, 1, 1);
					}
					Description.CreateTriangle(Group, Tri);
					Out.bPlaceholder = true;
				}
			}
		}
	}
	if (Description.Triangles().Num() > 0)
	{
		FStaticMeshOperations::ComputeMikktTangents(Description, true);
	}
}

TSharedRef<FCEPreparedAssets> UCEAssetCache::PrepareAssets(const TArray<FString>& MeshPaths, const TArray<FString>& ColorTextures,
	const TArray<FString>& NormalTextures, const TArray<FString>& LinearTextures) const
{
	check(GameData.IsValid());
	const FDataVfs& Vfs = GameData->GetVfs();
	// Workers hold back while too much is prepared and waiting for the game thread (it makes room by committing).
	const bool bGameThread = IsInGameThread();
	if (!bGameThread) WaitForPendingRoom();
	TSharedRef<FCEPreparedAssets> P = MakeShared<FCEPreparedAssets>();
	// The meshes this load parses (handed to their shared entries once done), and those another load is parsing. The
	// game thread neither shares nor waits (and its actor loads parse more: ActorRequests).
	using CEAssetCacheDetail::FSharedMesh;
	TArray<FParsedMesh> Parsed;
	TArray<FSharedMesh*> Owned;
	TArray<FSharedMesh*> Borrowed;
	for (const FString& Path : TSet<FString>(MeshPaths))
	{
		if (!IsKnown(Path))
		{
			bool bFirst = true;
			auto Make = [] { return MakeShared<FSharedMesh, ESPMode::ThreadSafe>(); };
			TSharedPtr<FSharedMesh, ESPMode::ThreadSafe> Shared = bGameThread ? TSharedPtr<FSharedMesh, ESPMode::ThreadSafe>(Make())
				: TSharedPtr<FSharedMesh, ESPMode::ThreadSafe>(MeshesInFlight->FindOrAdd(Path, bFirst, Make));
			P->Meshes.Add(Shared);
			if (bFirst)
			{
				Parsed.AddDefaulted_GetRef().Path = Path;
				Owned.Add(Shared.Get());
			}
			else
			{
				Borrowed.Add(Shared.Get());
				Pending->CountMeshDuplicate();
			}
		}
	}
	P->MeshesRequested = P->Meshes.Num();
	const double Start = FPlatformTime::Seconds();

	// 1. Meshes.
	ParallelFor(Parsed.Num(), [&](int32 i)
	{
		FParsedMesh& M = Parsed[i];
		TArray64<uint8> Bytes;
		if (Vfs.ReadFile(M.Path, Bytes, M.Error))
		{
			bool bActor = false;
			{
				FReadScopeLock Lock(ActorRequestsLock);
				bActor = ActorRequests.Contains(M.Path);
			}
			M.bOk = CEData::ReadNif(Bytes, M.Nif, M.Error, bActor);
		}
	});

	// 2. Material files.
	TMap<FString, TSharedPtr<FMaterialFile>> MaterialFiles;
	TMap<FString, TSharedPtr<FEffectMaterialFile>> EffectFiles;
	for (const FParsedMesh& M : Parsed)
	{
		for (const FNifParticleSystem& System : M.Nif.Particles)
		{
			if (System.Shader.bEffect && !System.Shader.MaterialPath.IsEmpty()) EffectFiles.Add(System.Shader.MaterialPath);
		}
		for (const FNifShape& Shape : M.Nif.Shapes)
		{
			if (!Shape.Shader.MaterialPath.IsEmpty())
			{
				if (Shape.Shader.bEffect)
				{
					EffectFiles.Add(Shape.Shader.MaterialPath);
				}
				else
				{
					MaterialFiles.Add(Shape.Shader.MaterialPath);
				}
			}
		}
	}
	{
		TArray<FString> Paths;
		EffectFiles.GetKeys(Paths);
		TArray<TSharedPtr<FEffectMaterialFile>> Results;
		Results.SetNum(Paths.Num());
		ParallelFor(Paths.Num(), [&](int32 i)
		{
			TArray64<uint8> Bytes;
			FString Error;
			TSharedPtr<FEffectMaterialFile> File = MakeShared<FEffectMaterialFile>();
			if (Vfs.ReadFile(Paths[i], Bytes, Error) && CEData::ReadEffectMaterialFile(Bytes, *File, Error))
			{
				Results[i] = File;
			}
		});
		for (int32 i = 0; i < Paths.Num(); ++i)
		{
			EffectFiles[Paths[i]] = Results[i];
			P->MaterialFilesMissing += Results[i] ? 0 : 1;
		}
	}
	{
		TArray<FString> Paths;
		MaterialFiles.GetKeys(Paths);
		TArray<TSharedPtr<FMaterialFile>> Results;
		Results.SetNum(Paths.Num());
		ParallelFor(Paths.Num(), [&](int32 i)
		{
			TArray64<uint8> Bytes;
			FString Error;
			TSharedPtr<FMaterialFile> File = MakeShared<FMaterialFile>();
			if (Vfs.ReadFile(Paths[i], Bytes, Error) && CEData::ReadMaterialFile(Bytes, *File, Error))
			{
				Results[i] = File;
			}
		});
		for (int32 i = 0; i < Paths.Num(); ++i)
		{
			MaterialFiles[Paths[i]] = Results[i];
			P->MaterialFilesMissing += Results[i] ? 0 : 1;
		}
	}

	// 3. Surfaces and their textures.
	TMap<FString, ETextureRole> TextureRoles;
	TArray<TArray<TPair<FString, ETextureRole>>> Wanted;
	Wanted.SetNum(Parsed.Num());
	int32 WantedBy = INDEX_NONE;
	auto WantTexture = [&](const FString& Path, ETextureRole Role)
	{
		if (Path.IsEmpty()) return;
		if (Wanted.IsValidIndex(WantedBy)) Wanted[WantedBy].Emplace(Path, Role);
		if (!IsKnown(Path))
		{
			TextureRoles.Add(Path, Role);
		}
	};
	TArray<TArray<FSurface>> Surfaces;
	TArray<TArray<FSurface>> ParticleSurfaces;
	Surfaces.SetNum(Parsed.Num());
	ParticleSurfaces.SetNum(Parsed.Num());
	for (int32 m = 0; m < Parsed.Num(); ++m)
	{
		WantedBy = m;
		// Particles: effect surfaces drawn on camera-facing cards (two-sided: the cards may be seen from behind).
		for (const FNifParticleSystem& System : Parsed[m].Nif.Particles)
		{
			const TSharedPtr<FEffectMaterialFile>* File = EffectFiles.Find(System.Shader.MaterialPath);
			FSurface Surface = System.Shader.bEffect ? ResolveEffect(System.Shader, File && File->IsValid() ? File->Get() : nullptr) : FSurface();
			Surface.bTwoSided = true;
			ParticleSurfaces[m].Add(Surface);
			WantTexture(Surface.Diffuse, ETextureRole::Color);
			WantTexture(Surface.Normal, ETextureRole::Normal);
			WantTexture(Surface.EnvMap, ETextureRole::Cube);
			WantTexture(Surface.EnvMask, ETextureRole::Linear);
		}
		for (const FNifShape& Shape : Parsed[m].Nif.Shapes)
		{
			if (Shape.Shader.bEffect)
			{
				const TSharedPtr<FEffectMaterialFile>* File = EffectFiles.Find(Shape.Shader.MaterialPath);
				const FSurface Surface = ResolveEffect(Shape.Shader, File && File->IsValid() ? File->Get() : nullptr);
				Surfaces[m].Add(Surface);
				WantTexture(Surface.Diffuse, ETextureRole::Color);
				WantTexture(Surface.Palette, ETextureRole::Color);
				WantTexture(Surface.Normal, ETextureRole::Normal);
				WantTexture(Surface.EnvMap, ETextureRole::Cube);
				WantTexture(Surface.EnvMask, ETextureRole::Linear);
				continue;
			}
			if (Shape.Shader.bWater)
			{
				FSurface Surface;
				Surface.bWater = true;
				Surfaces[m].Add(Surface);
				continue;
			}
			const TSharedPtr<FMaterialFile>* File = MaterialFiles.Find(Shape.Shader.MaterialPath);
			FSurface Surface = ResolveSurface(Shape.Shader, File && File->IsValid() ? File->Get() : nullptr);
			if (File && File->IsValid()) Surface.Source = MakeShared<FNifShader>(Shape.Shader);
			if (Surface.EnvMetal > 0.f && !Surface.bMirror && File && File->IsValid() && CVarEnvTint.GetValueOnAnyThread())
			{
				if (const TOptional<FLinearColor> Tint = CubeAverage(Vfs, (*File)->EnvMap)) Surface.EnvTint = *Tint;
			}
			Surfaces[m].Add(Surface);
			WantTexture(Surface.Diffuse, ETextureRole::Color);
			WantTexture(Surface.Normal, ETextureRole::Normal);
			WantTexture(Surface.SmoothSpec, ETextureRole::Linear);
			WantTexture(Surface.Glow, ETextureRole::Color);
			WantTexture(Surface.Palette, ETextureRole::Color);
			WantTexture(Surface.ObjectPalette, ETextureRole::Color);
			WantTexture(Surface.Wrinkles, ETextureRole::Normal);
		}
	}
	WantedBy = INDEX_NONE;
	for (const FString& Path : ColorTextures) WantTexture(Path, ETextureRole::Color);
	for (const FString& Path : NormalTextures) WantTexture(Path, ETextureRole::Normal);
	for (const FString& Path : LinearTextures) WantTexture(Path, ETextureRole::Linear);

	// Wind: trees and plants sway from their base; foliage elsewhere (vines, hedges on buildings) only flutters.
	for (int32 i = 0; i < Parsed.Num(); ++i)
	{
		FParsedMesh& M = Parsed[i];
		if (!M.bOk || !CVarWind.GetValueOnAnyThread() || M.Path.StartsWith(TEXT("meshes/terrain/")))
		{
			continue;
		}
		M.bWindMesh = IsWindMeshPath(M.Path);
		// Lying on the ground (leaf piles, litter, fallen branches): no sway and no flutter, whatever the texture.
		// By name, and by shape: much wider than it is tall.
		bool bGround = false;
		{
			const FString Name = FPaths::GetBaseFilename(M.Path);
			static const TCHAR* Ground[] = { TEXT("pile"), TEXT("litter"), TEXT("debris"), TEXT("groundcover"), TEXT("forestfloor"), TEXT("fallen"), TEXT("decal") };
			for (const TCHAR* Word : Ground)
			{
				bGround |= Name.Contains(Word);
			}
			FBox3f Box(ForceInit);
			for (const FNifShape& Shape : M.Nif.Shapes)
			{
				if (Shape.Part != INDEX_NONE) continue;
				for (const FVector3f& Pos : Shape.Positions) if (!Pos.ContainsNaN()) Box += Pos;
			}
			const FVector3f Size = Box.IsValid ? Box.GetSize() : FVector3f::ZeroVector;
			bGround |= Box.IsValid && Size.Z < CVarWindFlatRatio.GetValueOnAnyThread() * FMath::Max(Size.X, Size.Y);
		}
		if (bGround)
		{
			M.bWindMesh = false;
			continue;
		}
		TArray<FSurface>& MeshSurfaces = Surfaces[i];
		for (int32 s = 0; s < MeshSurfaces.Num() && s < M.Nif.Shapes.Num(); ++s)
		{
			FSurface& Sf = MeshSurfaces[s];
			const FNifShape& Shape = M.Nif.Shapes[s];
			if (Sf.bEffect || Sf.bDecal || Sf.bRefraction || Sf.bAlphaBlend || Shape.Part != INDEX_NONE)
			{
				continue;
			}
			Sf.bFlutter = Sf.bAlphaTest && !IsDeadTreePath(M.Path) && (IsLeafPath(Shape.Shader.MaterialPath) || IsLeafPath(Sf.Diffuse));
			Sf.bWind = M.bWindMesh || Sf.bFlutter;
		}
	}

	for (int32 i = 0; i < Parsed.Num(); ++i)
	{
		if (Parsed[i].Path.StartsWith(TEXT("meshes/terrain/")))
		{
			for (FSurface& Surface : Surfaces[i])
			{
				Surface.bLod = true;
				// A chunk's only effect shape is its water.
				if (Surface.bEffect)
				{
					Surface.bLodWater = true;
					Surface.bEffect = Surface.bRefraction = false;
				}
			}
		}
	}

	// 4. Mesh descriptions (the static shapes, then each moving part), with tangents.
	ParallelFor(Parsed.Num(), [&](int32 i)
	{
		FParsedMesh& M = Parsed[i];
		if (!M.bOk)
		{
			return;
		}
		M.Groups.SetNum(1 + M.Nif.Parts.Num());
		for (int32 g = 0; g < M.Groups.Num(); ++g)
		{
			PrepareGroup(M, Surfaces[i], g - 1, M.Groups[g]);
		}
		if (M.Nif.Parts.Num() > 0 && M.Nif.Shapes.ContainsByPredicate([](const FNifShape& S) { return S.Skin.Num() > 0; }))
		{
			PrepareGroup(M, Surfaces[i], INDEX_NONE, M.Groups.AddDefaulted_GetRef(), true);
		}
		if (CVarSwitchedGlow.GetValueOnAnyThread() && M.Nif.Shapes.ContainsByPredicate([](const FNifShape& S) { return IsSwitchedGlow(S); }))
		{
			PrepareGroup(M, Surfaces[i], INDEX_NONE, M.Glow.Emplace(), false, true);
		}
	});

	{
		int64 MeshBytes = 0;
		for (const FParsedMesh& M : Parsed) MeshBytes += CEAssetCacheDetail::EstimateMeshBytes(M);
		if (MeshBytes > 0) P->MeshHold = MakeShared<CEAssetCacheDetail::FPendingHold, ESPMode::ThreadSafe>(Pending.ToSharedRef(), MeshBytes);
	}
	// Hand this load's meshes over (loads sharing them wait for that), then take the textures of those another parsed.
	for (int32 i = 0; i < Owned.Num(); ++i)
	{
		FSharedMesh& Shared = *Owned[i];
		Shared.M = MoveTemp(Parsed[i]);
		Shared.Surfaces = MoveTemp(Surfaces[i]);
		Shared.ParticleSurfaces = MoveTemp(ParticleSurfaces[i]);
		Shared.Wanted = MoveTemp(Wanted[i]);
		Shared.bReady = true;
	}
	for (const FSharedMesh* Shared : Borrowed)
	{
		while (!Shared->bReady) FPlatformProcess::SleepNoStats(0.001f);
		for (const TPair<FString, ETextureRole>& W : Shared->Wanted) WantTexture(W.Key, W.Value);
	}

	// 5. Textures: read and decode. Loads prepared at the same time share one decode per file (held once, handed to
	// whichever commits first); the game thread takes only finished ones, and decodes the rest itself.
	if (!bGameThread && TextureRoles.Num() > 0) WaitForPendingRoom();
	TArray<int32> Decodes;
	for (const TPair<FString, ETextureRole>& Pair : TextureRoles)
	{
		FPreparedTexture& T = P->Textures.AddDefaulted_GetRef();
		auto Make = [&]()
		{
			TSharedRef<FDecodedTexture, ESPMode::ThreadSafe> D = MakeShared<FDecodedTexture, ESPMode::ThreadSafe>();
			D->Path = Pair.Key;
			D->Role = Pair.Value;
			D->Budget = Pending;
			return D;
		};
		if (bGameThread)
		{
			const TSharedPtr<FDecodedTexture, ESPMode::ThreadSafe> Found = TexturesInFlight->Find(Pair.Key);
			T.bDecodes = !(Found && Found->bReady && !Found->bCommitted);
			T.D = T.bDecodes ? TSharedPtr<FDecodedTexture, ESPMode::ThreadSafe>(Make()) : Found;
		}
		else
		{
			T.D = TexturesInFlight->FindOrAdd(Pair.Key, T.bDecodes, Make);
		}
		if (T.bDecodes)
		{
			Decodes.Add(P->Textures.Num() - 1);
		}
		else
		{
			Pending->CountShared();
		}
	}
	ParallelFor(Decodes.Num(), [&](int32 k)
	{
		FDecodedTexture& D = *P->Textures[Decodes[k]].D;
		CEAssetCacheDetail::DecodeTexture(Vfs, D, bGameThread);
		D.Hold();
		D.bReady = true;
	});
	Pending->CountDecoded(Decodes.Num());
	// The decodes other loads are doing for this one: finished before it's handed over.
	for (const FPreparedTexture& T : P->Textures)
	{
		while (!T.D->bReady) FPlatformProcess::SleepNoStats(0.001f);
	}
	P->ParseSeconds = FPlatformTime::Seconds() - Start;
	return P;
}

void UCEAssetCache::LoadActorModels(const TArray<FString>& Paths, FCEAssetLoadStats& Stats)
{
	check(IsInGameThread());
	TArray<FString> Missing;
	for (const FString& Path : Paths)
	{
		if (Path.IsEmpty() || ActorModels.Contains(Path)) continue;
		{
			FWriteScopeLock Lock(ActorRequestsLock);
			ActorRequests.Add(Path);
		}
		Missing.Add(Path);
		FWriteScopeLock Lock(KnownLock);
		Known.Remove(Path); // read again, keeping what actors need
	}
	if (Missing.Num() == 0) return;
	LoadMeshes(Missing, Stats);
	FWriteScopeLock Lock(ActorRequestsLock);
	for (const FString& Path : Missing) ActorRequests.Remove(Path);
}

void UCEAssetCache::LoadMeshes(const TArray<FString>& MeshPaths, FCEAssetLoadStats& Stats)
{
	check(IsInGameThread());
	const TSharedRef<FCEPreparedAssets> Prepared = PrepareAssets(MeshPaths, {}, {});
	CommitAssets(*Prepared, Stats, DBL_MAX);
}

bool UCEAssetCache::CommitAssets(FCEPreparedAssets& P, FCEAssetLoadStats& Stats, double Deadline)
{
	check(IsInGameThread());
	if (!P.bCounted)
	{
		P.bCounted = true;
		Stats.MeshesRequested += P.MeshesRequested;
		Stats.MaterialFilesMissing += P.MaterialFilesMissing;
		Stats.ParseSeconds += P.ParseSeconds;
	}
	const double Start = FPlatformTime::Seconds();
	ON_SCOPE_EXIT { Stats.BuildSeconds += FPlatformTime::Seconds() - Start; };

	// Textures first: materials need them.
	for (; P.NextTexture < P.Textures.Num(); ++P.NextTexture)
	{
		if (FPlatformTime::Seconds() > Deadline)
		{
			return false;
		}
		FDecodedTexture& Shared = *P.Textures[P.NextTexture].D;
		MarkKnown(Shared.Path);
		TexturesInFlight->Remove(Shared.Path, &Shared);
		if (Textures.Contains(Shared.Path) || CubeTextures.Contains(Shared.Path) || FailedTextures.Contains(Shared.Path))
		{
			Shared.bCommitted = true;
			Shared.Free();
			continue;
		}
		// Shared with a load committed earlier, and let go of since (cache trim): read again.
		TSharedPtr<FDecodedTexture, ESPMode::ThreadSafe> Again;
		if (Shared.bCommitted)
		{
			Again = MakeShared<FDecodedTexture, ESPMode::ThreadSafe>();
			Again->Path = Shared.Path;
			Again->Role = Shared.Role;
			CEAssetCacheDetail::DecodeTexture(GameData->GetVfs(), *Again, true);
		}
		FDecodedTexture& T = Again ? *Again : Shared;
		Shared.bCommitted = true;
		ON_SCOPE_EXIT { T.Free(); Shared.Free(); }; // the file bytes
		const int32 MaxSizeSetting = CVarTextureMaxSize.GetValueOnGameThread();
		int32 MaxSize = FMath::Clamp(MaxSizeSetting > 0 ? MaxSizeSetting : MaxTextureSize, 256, 8192);
		// People's textures keep more (a 4K body or face drawn at 2048 looked soft up close), except at low quality.
		const bool bCharacter = T.Role != ETextureRole::Cube && IsCharacterTexture(T.Path);
		if (bCharacter && MaxSize >= 2048) MaxSize = FMath::Clamp(FMath::Max(MaxSize, CVarCharacterMaxSize.GetValueOnGameThread()), 256, 8192);
		// Over the video memory budget: smaller mips (a quarter of the memory a step), rather than running the card out
		// of memory (textures then come out black or blank: the player's skin after the vault, Save 0028).
		const int64 Budget = GetTextureBudget();
		const bool bOver = Budget > 0 && LiveTextureBytes > Budget;
		if (bOver != bTexturesOverBudget)
		{
			bTexturesOverBudget = bOver;
			UE_LOG(LogCEWorld, Log, TEXT("Textures %s budget (%.0f of %.0f MB)%s"), bOver ? TEXT("over") : TEXT("back within"),
				LiveTextureBytes / 1048576.0, Budget / 1048576.0, bOver && !CETextureStreaming::IsEnabled() ? TEXT(": textures loaded from now on keep at most 1024 (512 past 125%)") : TEXT(""));
		}
		// Streamed textures keep every mip: the streamer fits what's drawn into the pool (the budget).
		const bool bStream = CETextureStreaming::IsEnabled();
		if (bStream)
		{
			CETextureStreaming::ApplyPoolSize(Budget);
			if (!MipProviderFactory) MipProviderFactory = NewObject<UCETextureMipProviderFactory>(this);
		}
		if (bOver && !bStream) MaxSize = FMath::Min(MaxSize, LiveTextureBytes > Budget + Budget / 4 ? 512 : 1024);
		UTexture* Texture = nullptr;
		if (T.Image.Mips.Num() > 0 && T.Role == ETextureRole::Cube)
		{
			// Cube maps are few (shared shine maps) and small: kept for the session.
			if (UTextureCube* Cube = CreateCubeTexture(this, T.Image, MaxSize, Stats.TextureBytes))
			{
				CubeTextures.Add(T.Path, Cube);
				Texture = Cube;
			}
			else if (T.Image.Faces != 6)
			{
				// A flat texture named as an environment map (the game's eye "cube map" is one): no shine, no complaint.
				FailedTextures.Add(T.Path);
				continue;
			}
			else if (T.Error.IsEmpty())
			{
				T.Error = TEXT("unsupported cube map format");
			}
		}
		else if (T.Image.Mips.Num() > 0)
		{
			if (UTexture2D* Flat = CreateTexture(this, T.Image, T.Role, MaxSize, Stats.TextureBytes, bStream ? MipProviderFactory.Get() : nullptr, bCharacter))
			{
				Textures.Add(T.Path, Flat);
				LiveTextureBytes += Flat->CalcTextureMemorySizeEnum(TMC_ResidentMips);
				Touch(Flat);
				Texture = Flat;
				if (T.bMipsLater)
				{
					GenerateMipsLater(*Flat, T.Path, MoveTemp(T.Image), T.Role == ETextureRole::Color, MaxSize, bStream);
				}
			}
		}
		if (Texture)
		{
			++Stats.Textures;
		}
		else
		{
			FailedTextures.Add(T.Path);
			if (T.bMissing)
			{
				++Stats.TexturesMissing;
			}
			else
			{
				++Stats.TexturesFailed;
				if (Stats.Errors.Num() < 20) Stats.Errors.Add(FString::Printf(TEXT("%s: %s"), *T.Path, *T.Error));
			}
		}
	}

	auto GetMaterial = [&](const FSurface& Surface) -> UMaterialInterface* { return MakeSurfaceMaterial(Surface, Stats); };

	for (; P.NextMesh < P.Meshes.Num(); ++P.NextMesh)
	{
		if (FPlatformTime::Seconds() > Deadline)
		{
			return false;
		}
		const int32 m = P.NextMesh;
		CEAssetCacheDetail::FSharedMesh& Shared = *P.Meshes[m];
		FParsedMesh& M = Shared.M;
		const double MeshStart = FPlatformTime::Seconds();
		const double CollisionBefore = Stats.CollisionSeconds;
		ON_SCOPE_EXIT
		{
			const double Ms = (FPlatformTime::Seconds() - MeshStart) * 1000.0;
			if (Ms > 20.0)
			{
				UE_LOG(LogCEWorld, Verbose, TEXT("Slow mesh build: %s %.0f ms (collision %.0f ms), %d shapes"), *M.Path, Ms,
					(Stats.CollisionSeconds - CollisionBefore) * 1000.0, M.Nif.Shapes.Num());
			}
		};

		MarkKnown(M.Path);
		MeshesInFlight->Remove(M.Path, &Shared);
		if (M.bOk && ActorRequests.Contains(M.Path) && !ActorModels.Contains(M.Path))
		{
			// An actor model or skeleton: nodes, and the mesh-space shapes with their bone weights.
			TUniquePtr<FCEActorModel> Actor = MakeUnique<FCEActorModel>();
			Actor->Nodes = M.Nif.Nodes;
			Actor->ConnectParents = M.Nif.ConnectParents;
			Actor->ConnectChildren = M.Nif.ConnectChildren;
			Actor->ClothColliders = M.Nif.ClothColliders;
			Actor->Cloth = M.Nif.Cloth;
			if (!M.Nif.BodyTri.IsEmpty()) Actor->BodyTri = CEData::MeshDataPath(M.Nif.BodyTri);
			if (M.Groups.Num() > 0)
			{
				const FPreparedGroup& G = M.Groups[0];
				Actor->Bones = G.BoneNames;
				const FMeshDescription& D = G.Description;
				FStaticMeshConstAttributes A(D);
				const TVertexAttributesConstRef<FVector3f> Positions = A.GetVertexPositions();
				const TVertexInstanceAttributesConstRef<FVector3f> Normals = A.GetVertexInstanceNormals();
				const TVertexInstanceAttributesConstRef<FVector3f> Tangents = A.GetVertexInstanceTangents();
				const TVertexInstanceAttributesConstRef<float> Signs = A.GetVertexInstanceBinormalSigns();
				const TVertexInstanceAttributesConstRef<FVector2f> UVs = A.GetVertexInstanceUVs();
				const TVertexInstanceAttributesConstRef<FVector4f> Colors = A.GetVertexInstanceColors();
				int32 Slot = 0;
				for (const FPolygonGroupID Group : D.PolygonGroups().GetElementIDs())
				{
					const int32 s = G.Shapes.IsValidIndex(Slot) ? G.Shapes[Slot] : INDEX_NONE;
					const int32 First = G.FirstVertex.IsValidIndex(Slot) ? G.FirstVertex[Slot] : 0;
					++Slot;
					if (s == INDEX_NONE) continue;
					FCEActorSection& Section = Actor->Sections.AddDefaulted_GetRef();
					Section.ShapeVertices = M.Nif.Shapes[s].Positions.Num();
					Section.Material = GetMaterial(Shared.Surfaces[s]);
					Section.Shape = M.Nif.Shapes[s].Name;
					if (Section.Material) ActorMaterials.AddUnique(Section.Material);
					TMap<FVertexInstanceID, int32> Local;
					for (const FTriangleID Triangle : D.GetPolygonGroupTriangles(Group))
					{
						for (const FVertexInstanceID Instance : D.GetTriangleVertexInstances(Triangle))
						{
							int32* Found = Local.Find(Instance);
							if (!Found)
							{
								const FVertexID Vertex = D.GetVertexInstanceVertex(Instance);
								Found = &Local.Add(Instance, Section.Positions.Num());
								Section.Positions.Add(Positions[Vertex]);
								Section.Normals.Add(Normals[Instance]);
								Section.Tangents.Add(FVector4f(Tangents[Instance], Signs[Instance]));
								Section.UVs.Add(UVs.Get(Instance, 0));
								Section.Colors.Add(FLinearColor(Colors[Instance]).ToFColor(false));
								Section.Weights.Add(G.BoneWeights.IsValidIndex(Vertex.GetValue()) ? G.BoneWeights[Vertex.GetValue()] : FCEBoneWeights());
								Section.SourceVertex.Add(Vertex.GetValue() - First);
							}
							Section.Triangles.Add(*Found);
						}
					}
					if (Section.Triangles.Num() == 0) Actor->Sections.Pop();
				}
			}
			ActorModels.Add(M.Path, MoveTemp(Actor));
		}
		if (Meshes.Contains(M.Path) || FailedMeshes.Contains(M.Path) || Animated.Contains(M.Path))
		{
			continue; // another load got here first
		}
		if (!M.bOk)
		{
			FailedMeshes.Add(M.Path);
			++Stats.MeshesFailed;
			if (Stats.Errors.Num() < 20) Stats.Errors.Add(FString::Printf(TEXT("%s: %s"), *M.Path, *M.Error));
			continue;
		}

		// One mesh for the static shapes, one per moving part (doors, lids); see FNifMesh::Parts.
		auto BuildGroup = [&](FPreparedGroup& G) -> UStaticMesh*
		{
			Stats.EffectShapesSkipped += G.Counts.EffectShapesSkipped;
			Stats.WindMeshes += G.Counts.WindMeshes;
			Stats.HiddenShapes += G.Counts.HiddenShapes;
			Stats.RefractionShapesSkipped += G.Counts.RefractionShapesSkipped;
			Stats.RefractionShapes += G.Counts.RefractionShapes;
			Stats.DecalShapes += G.Counts.DecalShapes;
			Stats.EffectShapes += G.Counts.EffectShapes;
			Stats.Shapes += G.Counts.Shapes;
			Stats.NonFiniteVertices += G.Counts.NonFiniteVertices;
			FMeshDescription& Description = G.Description;
			const TArray<bool>& SlotCollides = G.SlotCollides;
			TArray<FStaticMaterial> StaticMaterials;
			for (const int32 s : G.Shapes)
			{
				const FName Slot = SlotName(Shared.Surfaces[s], s);
				StaticMaterials.Add(FStaticMaterial(GetMaterial(Shared.Surfaces[s]), Slot));
			}
			if (G.bPlaceholder)
			{
				StaticMaterials.Add(FStaticMaterial(nullptr, FName(TEXT("Body"))));
			}
			if (Description.Triangles().Num() == 0)
			{
				return nullptr; // e.g. effect-only meshes
			}

			UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
			Mesh->GetStaticMaterials() = MoveTemp(StaticMaterials);
			UStaticMesh::FBuildMeshDescriptionsParams Params;
			Params.bFastBuild = true;
			Params.bCommitMeshDescription = false;
			Params.bMarkPackageDirty = false;
			Params.bBuildSimpleCollision = false;
			// Collision is cooked from the render triangles, which needs them kept in CPU memory.
			const bool bCollision = CVarCollision.GetValueOnGameThread() && SlotCollides.Contains(true)
				&& (M.Nif.BlocksCharacters() || !CVarCollisionNeedsHavok.GetValueOnGameThread());
			if (G.Part == INDEX_NONE)
			{
				FString Layers;
				for (const uint8 Layer : M.Nif.CollisionLayers) Layers += FString::Printf(TEXT("%d "), Layer);
				int32 Foliage = 0;
				for (int32 i = 0; i < G.SlotFoliage.Num(); ++i) Foliage += G.SlotFoliage[i] && !SlotCollides[i] ? 1 : 0;
				const FString Note = FString::Printf(TEXT("havok=%d layers=[%s] solid=%d (%d foliage shapes not solid)"), M.Nif.bHasCollision, *Layers.TrimEnd(), bCollision, Foliage);
				CollisionNotes.Add(M.Path, Note);
				if (CVarLogCollision.GetValueOnGameThread())
				{
					UE_LOG(LogCEWorld, Log, TEXT("Collision %s: %s"), *M.Path, *Note);
				}
			}
			Params.bAllowCpuAccess = bCollision;
			Mesh->bAllowCPUAccess = bCollision;
			UCEAssetCache::InitUVDensities(*Mesh);
			if (!Mesh->BuildFromMeshDescriptions({ &Description }, Params))
			{
				++Stats.MeshesFailed;
				return nullptr;
			}
			// Lumen's surface cache: trees and plants by their bounds (leaves everywhere), the rest fitted.
			if (!G.bGlow)
			{
				const bool bFoliage = G.SlotFoliage.Contains(true);
				BuildLumenCards(*Mesh, Description, bFoliage ? ELumenCards::Bounds : ELumenCards::Fitted, bFoliage);
			}
			if (G.WaterBox.IsValid)
			{
				WaterBounds.Add(Mesh, FBox(G.WaterBox));
			}
			if (G.Mirrors.Num()) MirrorPlanes.Add(Mesh, G.Mirrors);
			if (G.bGlow) return Mesh; // light only: nothing to collide with
			const FHavokBody* PhysicsBody = G.Part == INDEX_NONE ? nullptr : M.Nif.Physics.Bodies.FindByPredicate(
				[&G](const FHavokBody& B) { return B.bDynamic && B.Part == G.Part && B.Convexes.Num() > 0; });
			const FHavokBody* FreeBody = G.Part == INDEX_NONE && M.Nif.Parts.Num() == 0 && CVarCollision.GetValueOnGameThread() ? FreeBodyOf(M.Nif) : nullptr;
			// A static mesh whose Havok is all convex pieces: those, as the game collides (and built its navmeshes round),
			// not the drawn triangles (leaves, overhangs, decorative detail).
			FHavokBody StaticShape;
			bool bStaticShape = false;
			if (G.Part == INDEX_NONE && M.Nif.Parts.Num() == 0 && !FreeBody && bCollision && CVarHavokStatic.GetValueOnGameThread() && M.Nif.Physics.Bodies.Num() > 0)
			{
				bStaticShape = true;
				for (const FHavokBody& B : M.Nif.Physics.Bodies)
				{
					if (B.bDynamic || !B.bShapeComplete || B.Part != INDEX_NONE) { bStaticShape = false; break; }
					if (!FNifMesh::IsLayerPassable(B.Layer)) StaticShape.Convexes.Append(B.Convexes);
				}
				bStaticShape &= StaticShape.Convexes.Num() > 0;
			}
			// A moving part's keyframed Havok (a lift's floor, a hatch's leaves): moved by the animation, not simulated,
			// but solid wherever the animation puts it.
			FHavokBody KeyframedShape;
			if (!PhysicsBody && G.Part != INDEX_NONE && CVarCollision.GetValueOnGameThread())
			{
				for (const FHavokBody& B : M.Nif.Physics.Bodies)
				{
					if (!B.bDynamic && B.Part == G.Part && B.bShapeComplete && !FNifMesh::IsLayerPassable(B.Layer)) KeyframedShape.Convexes.Append(B.Convexes);
				}
			}
			if (PhysicsBody)
			{
				BuildBodyCollision(*Mesh, *PhysicsBody);
			}
			else if (KeyframedShape.Convexes.Num() > 0)
			{
				BuildBodyCollision(*Mesh, KeyframedShape);
				if (CVarLogCollision.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Collision %s part %d: keyframed Havok (%d pieces)"), *M.Path, G.Part, KeyframedShape.Convexes.Num());
			}
			else if (bStaticShape)
			{
				BuildBodyCollision(*Mesh, StaticShape);
				++Stats.HavokShapeMeshes;
				if (CVarLogCollision.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Collision %s: Havok convex shape (%d pieces)"), *M.Path, StaticShape.Convexes.Num());
			}
			else if (FreeBody)
			{
				// Collides as the game's Havok shape does, wherever it's placed (and can be simulated: see FindFreeBody).
				BuildBodyCollision(*Mesh, *FreeBody);
				FreeBodies.Add(M.Path, *FreeBody);
			}
			else if (bCollision)
			{
				BuildCollision(*Mesh, SlotCollides, Stats, Deadline < DBL_MAX);
			}
			return Mesh;
		};
		UStaticMesh* const Static = M.Groups.Num() > 0 ? BuildGroup(M.Groups[0]) : nullptr;
		if (M.Glow.IsSet())
		{
			if (UStaticMesh* Glow = BuildGroup(*M.Glow))
			{
				FCESwitchedGlow& Entry = GlowMeshes.Add(M.Path);
				Entry.Mesh = Glow;
				for (const FNifShape& Shape : M.Nif.Shapes)
				{
					if (!IsSwitchedGlow(Shape)) continue;
					for (const TPair<FString, float>& S : Shape.Shader.GlowByState) Entry.States.FindOrAdd(S.Key) = FMath::Max(Entry.States.FindRef(S.Key), S.Value);
				}
			}
		}
		if (M.Nif.ConnectParents.Num() > 0) ConnectPoints.Add(M.Path, M.Nif.ConnectParents);
		if (M.Nif.AddOnNodes.Num() > 0) AddOnNodes.Add(M.Path, M.Nif.AddOnNodes);
		{
			// Trigger bodies, as boxes round their shapes (in their part's rest frame when on a moving part).
			TArray<FBox3f> Triggers;
			auto BodyBox = [&M](const FHavokBody& B)
			{
				const FNifTransform ToMesh = B.Part != INDEX_NONE ? M.Nif.PartToMesh(B.Part, nullptr, 0.f) : FNifTransform();
				FBox3f Box(ForceInit);
				for (const FHavokConvex& Convex : B.Convexes)
				{
					for (const FVector3f& V : Convex.Vertices) Box += ToMesh.Apply(V);
					if (Convex.Vertices.Num()) Box = Box.ExpandBy(Convex.Radius * ToMesh.Scale);
				}
				return Box;
			};
			for (const FHavokBody& B : M.Nif.Physics.Bodies)
			{
				if (B.Layer != 12) continue;
				const FBox3f Box = BodyBox(B);
				if (Box.IsValid) Triggers.Add(Box);
				UE_LOG(LogCEWorld, Verbose, TEXT("Asset cache: %s trigger on '%s' (body info at %s): %s"), *M.Path, *B.Node, *B.Position.ToString(), *Box.ToString());
			}
			// Named nodes of the meshes scripts work with by node (not every rock's and wall's).
			if (Triggers.Num() || M.Nif.ConnectParents.Num() || M.Nif.Parts.Num() || !M.Nif.BehaviorGraph.IsEmpty())
			{
				TMap<FString, FNifTransform>& Named = NamedNodes.FindOrAdd(M.Path);
				Named.Reset();
				for (const FNifNode& N : M.Nif.Nodes) if (!N.Name.IsEmpty()) Named.FindOrAdd(N.Name.ToLower(), N.World);
				// Solid bodies by the nodes they hang under (a conveyor's belt surfaces under its belt node).
				TMap<FString, TArray<FNodeBody>>& Under = NodeBodies.FindOrAdd(M.Path);
				Under.Reset();
				for (const FHavokBody& B : M.Nif.Physics.Bodies)
				{
					if (B.Layer == 12 || B.Node.IsEmpty()) continue;
					const FBox3f Box = BodyBox(B);
					if (!Box.IsValid) continue;
					int32 At = M.Nif.Nodes.IndexOfByPredicate([&B](const FNifNode& N) { return N.Name == B.Node; });
					const FNodeBody Entry{ Box, At != INDEX_NONE ? M.Nif.Nodes[At].World : FNifTransform() };
					for (int32 Guard = 0; At != INDEX_NONE && Guard < 64; ++Guard)
					{
						const FNifNode& N = M.Nif.Nodes[At];
						if (!N.Name.IsEmpty()) Under.FindOrAdd(N.Name.ToLower()).Add(Entry);
						At = N.Parent;
					}
				}
			}
			if (Triggers.Num()) TriggerBoxes.Add(M.Path, MoveTemp(Triggers));
		}
		if (M.Nif.Parts.Num() > 0)
		{
			TUniquePtr<FCEAnimatedModel> ModelPtr = MakeUnique<FCEAnimatedModel>();
			FCEAnimatedModel& Model = *ModelPtr;
			Model.Parts = M.Nif.Parts;
			Model.BehaviorGraph = M.Nif.BehaviorGraph;
			Model.Sequences = M.Nif.Sequences;
			Model.Physics = M.Nif.Physics;
			if (CVarLogCollision.GetValueOnGameThread())
			{
				for (const FHavokBody& B : M.Nif.Physics.Bodies)
				{
					UE_LOG(LogCEWorld, Log, TEXT("Collision %s body on %s: part %d, %s, layer %d, %d pieces%s"), *M.Path, *B.Node, B.Part,
						B.bDynamic ? TEXT("dynamic") : TEXT("keyframed"), B.Layer, B.Convexes.Num(), B.bShapeComplete ? TEXT("") : TEXT(", shape not all read"));
				}
			}
			for (int32 Part = 0; Part < M.Nif.Parts.Num(); ++Part)
			{
				UStaticMesh* PartMesh = M.Groups.IsValidIndex(Part + 1) ? BuildGroup(M.Groups[Part + 1]) : nullptr;
				Model.HiddenParts.Add(M.Groups.IsValidIndex(Part + 1) && M.Groups[Part + 1].bPlaceholder);
				Model.PartMeshes.Add(PartMesh);
				int32 Order = INDEX_NONE;
				for (const FNifShape& Shape : M.Nif.Shapes) if (Shape.Part == Part) Order = FMath::Max(Order, Shape.DrawOrder);
				Model.PartDrawOrder.Add(Order);
				if (PartMesh)
				{
					PartMeshes.Add(PartMesh);
				}
			}
			// Skinned shapes: one section per material slot, vertices as the description has them (with tangents).
			if (M.Groups.Num() > M.Nif.Parts.Num() + 1 && M.Groups.Last().bSkinned)
			{
				FPreparedGroup& G = M.Groups.Last();
				Stats.Shapes += G.Counts.Shapes;
				const FMeshDescription& D = G.Description;
				FStaticMeshConstAttributes A(D);
				const TVertexAttributesConstRef<FVector3f> Positions = A.GetVertexPositions();
				const TVertexInstanceAttributesConstRef<FVector3f> Normals = A.GetVertexInstanceNormals();
				const TVertexInstanceAttributesConstRef<FVector3f> Tangents = A.GetVertexInstanceTangents();
				const TVertexInstanceAttributesConstRef<float> Signs = A.GetVertexInstanceBinormalSigns();
				const TVertexInstanceAttributesConstRef<FVector2f> UVs = A.GetVertexInstanceUVs();
				const TVertexInstanceAttributesConstRef<FVector4f> Colors = A.GetVertexInstanceColors();
				int32 Slot = 0;
				for (const FPolygonGroupID Group : D.PolygonGroups().GetElementIDs())
				{
					const int32 s = G.Shapes.IsValidIndex(Slot) ? G.Shapes[Slot] : INDEX_NONE;
					++Slot;
					if (s == INDEX_NONE) continue;
					FCESkinnedSection& Section = Model.Skinned.AddDefaulted_GetRef();
					Section.Material = GetMaterial(Shared.Surfaces[s]);
					if (Section.Material) SkinnedMaterials.AddUnique(Section.Material);
					TMap<FVertexInstanceID, int32> Local;
					for (const FTriangleID Triangle : D.GetPolygonGroupTriangles(Group))
					{
						for (const FVertexInstanceID Instance : D.GetTriangleVertexInstances(Triangle))
						{
							int32* Found = Local.Find(Instance);
							if (!Found)
							{
								const FVertexID Vertex = D.GetVertexInstanceVertex(Instance);
								Found = &Local.Add(Instance, Section.Positions.Num());
								Section.Positions.Add(Positions[Vertex]);
								Section.Normals.Add(Normals[Instance]);
								Section.Tangents.Add(FVector4f(Tangents[Instance], Signs[Instance]));
								Section.UVs.Add(UVs.Get(Instance, 0));
								Section.Colors.Add(FLinearColor(Colors[Instance]).ToFColor(false));
								Section.Skin.Add(G.Skin.IsValidIndex(Vertex.GetValue()) ? G.Skin[Vertex.GetValue()] : FNifSkinWeights());
							}
							Section.Triangles.Add(*Found);
						}
					}
					if (Section.Triangles.Num() == 0) Model.Skinned.Pop();
				}
			}
			Animated.Add(M.Path, MoveTemp(ModelPtr));
		}
		if (M.bOk && M.Nif.Particles.Num() > 0 && !ParticleModels.Contains(M.Path) && CVarParticles.GetValueOnGameThread())
		{
			TUniquePtr<FCEParticleModel> Particles = MakeUnique<FCEParticleModel>();
			Particles->Systems = M.Nif.Particles;
			for (int32 i = 0; i < Particles->Systems.Num(); ++i)
			{
				const FSurface& Surface = Shared.ParticleSurfaces[i];
				UMaterialInterface* Material = Surface.bEffect && !Surface.Diffuse.IsEmpty() && !Surface.bHidden ? GetMaterial(Surface) : nullptr;
				if (Material) ParticleMaterials.AddUnique(Material);
				Particles->Materials.Add(Material);
			}
			for (const FNifSequence& Sequence : M.Nif.Sequences)
			{
				if (Sequence.Emitters.IsEmpty()) continue;
				FNifSequence& Kept = Particles->Sequences.Add_GetRef(Sequence);
				Kept.Tracks.Reset();
			}
			UE_LOG(LogCEWorld, Verbose, TEXT("Particles: %s: %d systems, %d sequences drive them"), *M.Path, Particles->Systems.Num(), Particles->Sequences.Num());
			ParticleModels.Add(M.Path, MoveTemp(Particles));
		}
		if (!Static && !Animated.Contains(M.Path))
		{
			if (ParticleModels.Contains(M.Path)) continue;
			FailedMeshes.Add(M.Path);
			continue;
		}
		if (Static)
		{
			Meshes.Add(M.Path, Static);
			Touch(Static);
			if (M.bWindMesh) WindMeshes.Add(Static);
		}
		++Stats.MeshesBuilt;
		}
	// Everything is an Unreal object now: the parsed meshes go with the load, no longer pending.
	P.MeshHold.Reset();
	if (Pending->GetHeld() <= 0) LogPendingBurst();
	// Placing before the collision is cooked would leave the cell's objects without it.
	return CookingCount == 0;
}

UMaterialInterface* UCEAssetCache::MakeSurfaceMaterial(const FSurface& Surface, FCEAssetLoadStats& Stats)
{
	if (Surface.bLodWater)
	{
		return GetWaterMaterial(LodWater, true);
	}
	if (Surface.bWater)
	{
		// Until the cell sets the placing object's own type.
		return GetWaterMaterial(LodWater, false, true);
	}
	const FString Key = Surface.Key();
	if (const TObjectPtr<UMaterialInstanceDynamic>* Found = Materials.Find(Key))
	{
		Touch(Found->Get());
		return *Found;
	}
	// Blended decals draw blended (soft edges) even when they also alpha-test.
	const EVariant Variant = Surface.bRefraction ? (Surface.bTwoSided ? EVariant::RefractionTwoSided : EVariant::Refraction)
		: Surface.bEffect
		? (Surface.bAdditive ? (Surface.bTwoSided ? EVariant::EffectAdditiveTwoSided : EVariant::EffectAdditive)
			: (Surface.bTwoSided ? EVariant::EffectTwoSided : EVariant::Effect))
		: Surface.bDecal && Surface.bAlphaBlend ? EVariant::Translucent
		: Surface.bLod ? (Surface.bAlphaTest ? (Surface.bTwoSided ? EVariant::LodMaskedTwoSided : EVariant::LodMasked) : EVariant::LodOpaque)
		: Surface.bAlphaTest
		? (Surface.bWind ? (Surface.bTwoSided ? EVariant::MaskedTwoSidedWind : EVariant::MaskedWind) : (Surface.bTwoSided ? EVariant::MaskedTwoSided : EVariant::Masked))
		: Surface.bAlphaBlend ? EVariant::Translucent
		: Surface.bWind ? (Surface.bTwoSided ? EVariant::OpaqueTwoSidedWind : EVariant::OpaqueWind)
		: Surface.bSkin && CVarSkinShading.GetValueOnGameThread() ? EVariant::Skin
		: Surface.bEye && CVarSkinShading.GetValueOnGameThread() ? EVariant::Eye
		: (Surface.bTwoSided ? EVariant::OpaqueTwoSided : EVariant::Opaque);
	UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GetBaseMaterial(Variant), this);
	bool bIncomplete = false;
	{
		// (ce.Debug.MaterialFilter: log the textures of materials whose textures' paths contain it.)
		static IConsoleVariable* Filter = IConsoleManager::Get().RegisterConsoleVariable(TEXT("ce.Debug.MaterialFilter"), TEXT(""),
			TEXT("Log each material made whose diffuse or normal texture path contains this text, with its textures."));
		const FString F = Filter->GetString();
		if (!F.IsEmpty() && (Surface.Diffuse.Contains(F) || Surface.Normal.Contains(F)))
		{
			const UTexture2D* D = FindTexture(Surface.Diffuse);
			const UTexture2D* Sm = FindTexture(Surface.SmoothSpec);
			UE_LOG(LogCEWorld, Log, TEXT("Material%s: base %s, test %d (%.3f) two %d wind %d; specular x%g smoothness x%g, map %s (%s %dx%d srgb %d); diffuse %s (%s %dx%d) normal %s (loaded %d, normal %d)%s"), Surface.bEffect ? TEXT(" (effect)") : TEXT(""),
				*GetNameSafe(GetBaseMaterial(Variant)), Surface.bAlphaTest, Surface.AlphaThreshold, Surface.bTwoSided, Surface.bWind, Surface.SpecularMult, Surface.Smoothness, *Surface.SmoothSpec,
				Sm ? GPixelFormats[Sm->GetPixelFormat()].Name : TEXT("-"), Sm ? Sm->GetSizeX() : 0, Sm ? Sm->GetSizeY() : 0, Sm ? int32(Sm->SRGB) : -1, *Surface.Diffuse,
				D ? GPixelFormats[D->GetPixelFormat()].Name : TEXT("-"), D ? D->GetSizeX() : 0, D ? D->GetSizeY() : 0, *Surface.Normal,
				D ? 1 : 0, FindTexture(Surface.Normal) ? 1 : 0,
				Surface.EnvScale > 0.f ? *FString::Printf(TEXT(" env %s x%g (cube %d) mask %s"), *Surface.EnvMap, Surface.EnvScale,
					CubeTextures.Contains(Surface.EnvMap) ? 1 : 0, *Surface.EnvMask) : TEXT(""));
		}
	}
	if (IsSoftGround(Surface.Diffuse)) Mid->SetScalarParameterValue(TEXT("SoftGround"), 1.f);
	if (UTexture2D* T = FindTexture(Surface.Diffuse)) Mid->SetTextureParameterValue(TEXT("Diffuse"), T);
	else if (Surface.bEffect && Surface.Diffuse.IsEmpty())
	{
		// An effect with no texture (a bulb's halo): its colour alone.
		static TWeakObjectPtr<UTexture2D> White;
		if (!White.IsValid()) White = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
		if (White.IsValid()) Mid->SetTextureParameterValue(TEXT("Diffuse"), White.Get());
	}
	else if (!Surface.Diffuse.IsEmpty() && !FailedTextures.Contains(Surface.Diffuse))
	{
		// Asked for, not failed, yet not here (let go before the mesh using it was built): drawn white this time;
		// not kept, so the next use loads it again.
		bIncomplete = true;
		static TSet<FString> Warned;
		if (!Warned.Contains(Surface.Diffuse) && Warned.Num() < 50)
		{
			Warned.Add(Surface.Diffuse);
			UE_LOG(LogCEWorld, Warning, TEXT("Material %s: texture %s isn't loaded (drawn white)"), *Key, *Surface.Diffuse);
		}
	}
	if (UTexture2D* T = CVarNoNormalMaps.GetValueOnGameThread() ? nullptr : FindTexture(Surface.Normal)) Mid->SetTextureParameterValue(TEXT("Normal"), T);
	if (UTexture2D* T = FindTexture(Surface.SmoothSpec)) Mid->SetTextureParameterValue(TEXT("SmoothSpec"), T);
	if (UTexture2D* T = FindTexture(Surface.Glow)) Mid->SetTextureParameterValue(TEXT("Glow"), T);
	if (UTexture2D* T = Surface.ObjectPalette.IsEmpty() ? nullptr : FindTexture(Surface.ObjectPalette))
	{
		// (Mode 2 of the hair remap: see HAIR_UV.)
		static TSet<FString> Told;
		if (Told.Num() < 20 && !Told.Contains(Surface.ObjectPalette))
		{
			Told.Add(Surface.ObjectPalette);
			UE_LOG(LogCEWorld, Log, TEXT("Material %s: coloured through palette %s, row %g"), *Surface.Diffuse, *Surface.ObjectPalette, Surface.PaletteRow);
		}
		Mid->SetVectorParameterValue(TEXT("HairRemap"), FLinearColor(2.f, Surface.PaletteRow, 0.f, 0.f));
		Mid->SetTextureParameterValue(TEXT("HairLUT"), T);
	}
	if (Surface.SpecularMult != 1.f) Mid->SetScalarParameterValue(TEXT("SpecularScale"), Surface.SpecularMult);
	if (Surface.Smoothness != 1.f) Mid->SetScalarParameterValue(TEXT("SmoothScale"), Surface.Smoothness);
	if (Surface.EnvMetal > 0.f)
	{
		Mid->SetScalarParameterValue(TEXT("EnvMetal"), Surface.EnvMetal);
		Mid->SetVectorParameterValue(TEXT("EnvTint"), Surface.EnvTint);
	}
	if (Surface.bSkin)
	{
		UTexture2D* Wrinkles = FindTexture(Surface.Wrinkles);
		if (Wrinkles) Mid->SetTextureParameterValue(TEXT("Wrinkles"), Wrinkles);
		Mid->SetScalarParameterValue(TEXT("WrinkleWeight"), Wrinkles ? CVarSkinWrinkles.GetValueOnGameThread() : 0.f);
		Mid->SetScalarParameterValue(TEXT("PoreStrength"), CVarSkinPores.GetValueOnGameThread());
		Mid->SetScalarParameterValue(TEXT("PoreTiling"), CVarSkinPoreTiling.GetValueOnGameThread());
		Mid->SetScalarParameterValue(TEXT("Scatter"), CVarSkinScatter.GetValueOnGameThread());
	}
	if (!Surface.bEffect && !Surface.bRefraction)
	{
		const FLinearColor E = FMath::Max3(Surface.Emissive.R, Surface.Emissive.G, Surface.Emissive.B) > 0.f ? Surface.Emissive * CVarEmissiveBrightness.GetValueOnGameThread() : FLinearColor::Black;
		Mid->SetVectorParameterValue(TEXT("Emissive"), FLinearColor(E.R, E.G, E.B, 1.f));
		Stats.EmissiveMaterials += FMath::Max3(Surface.Emissive.R, Surface.Emissive.G, Surface.Emissive.B) > 0.f ? 1 : 0;
	}
	Mid->SetVectorParameterValue(TEXT("UVTransform"), FLinearColor(Surface.UVOffset.X, Surface.UVOffset.Y, Surface.UVScale.X, Surface.UVScale.Y));
	Mid->SetVectorParameterValue(TEXT("UVScroll"), FLinearColor(Surface.UVScroll.X, Surface.UVScroll.Y, 0, 0));
	// The masked materials' opacity mask is alpha - AlphaThreshold + 0.5, made for a 0.5 clip; Unreal clips at the
	// base material's own value (0.333 unless set), so the threshold is shifted to keep the game's rule (drawn
	// where alpha reaches its test value). Unshifted, a low test value (lawn grass clumps' 39) kept every pixel:
	// whole cards drawn as white triangles.
	Mid->SetScalarParameterValue(TEXT("AlphaThreshold"), Surface.AlphaThreshold + 0.5f - Mid->GetOpacityMaskClipValue());
	// The vertex colour's alpha counts in the test, as in the game: leaf piles' edges are painted out with it (drawn
	// without, each pile ended in a hard rim standing off the pavement, its shadow under it). Not hair (its vertex
	// colours are its tint) nor distant LOD.
	Mid->SetScalarParameterValue(TEXT("VertexAlphaCut"), Surface.bAlphaTest && !Surface.bHairTint && !Surface.bLod && !Surface.bEffect && CVarVertexAlphaCut.GetValueOnGameThread() ? 1.f : 0.f);
	if (Surface.bLod && LodMask)
	{
		Mid->SetTextureParameterValue(TEXT("LoadedCells"), LodMask);
		Mid->SetVectorParameterValue(TEXT("MaskInfo"), LodMaskInfo);
	}
	// Clamped texture axes (the material's tile flags): UVs past the edge repeat the edge texels.
	Mid->SetVectorParameterValue(TEXT("UVClamp"), FLinearColor(Surface.bClampU, Surface.bClampV, 0, 0));
	// Decals lie on the surface they mark; lift them a little along the normal so they don't flicker against it.
	Mid->SetScalarParameterValue(TEXT("DecalOffset"), Surface.bDecal ? CVarDecalOffset.GetValueOnGameThread() : 0.f);
	if (Surface.bRefraction)
	{
		Mid->SetScalarParameterValue(TEXT("RefractionStrength"), Surface.RefractionStrength * CVarRefractionScale.GetValueOnGameThread());
	}
	if (Surface.bEffect)
	{
		if (UTexture2D* T = FindTexture(Surface.Palette)) Mid->SetTextureParameterValue(TEXT("Palette"), T);
		if (const TObjectPtr<UTextureCube>* Cube = Surface.EnvScale > 0.f ? CubeTextures.Find(Surface.EnvMap) : nullptr)
		{
			Mid->SetTextureParameterValue(TEXT("EnvMap"), Cube->Get());
			Mid->SetScalarParameterValue(TEXT("EnvScale"), Surface.EnvScale);
			if (UTexture2D* T = FindTexture(Surface.EnvMask))
			{
				Mid->SetTextureParameterValue(TEXT("EnvMask"), T);
				Mid->SetScalarParameterValue(TEXT("EnvMasked"), 1.f);
			}
		}
		Mid->SetVectorParameterValue(TEXT("EffectColor"), Surface.Color);
		Mid->SetScalarParameterValue(TEXT("LightingInfluence"), Surface.LightingInfluence);
		Mid->SetScalarParameterValue(TEXT("SoftDepth"), float(Surface.SoftDepth * CEWorld::UnitsToCm));
		Mid->SetVectorParameterValue(TEXT("Falloff"), FLinearColor(Surface.Falloff.X, Surface.Falloff.Y, Surface.Falloff.Z, Surface.Falloff.W));
		Mid->SetVectorParameterValue(TEXT("EffectFlags"), FLinearColor(Surface.bPaletteColor, Surface.bPaletteAlpha, Surface.bFalloff,
			CVarEffectBrightness.GetValueOnGameThread()));
		const int32 Debug = CVarDebugEffects.GetValueOnGameThread();
		Mid->SetVectorParameterValue(TEXT("EffectDebug"), FLinearColor((Debug & 1) ? 1.f : 0.f, (Debug & 2) ? 1.f : 0.f, (Debug & 16) ? 1.f : 0.f,
			(Debug & 8) ? 2.f : (Debug & 4) ? 1.f : 0.f));
	}
	if (!bIncomplete) Materials.Add(Key, Mid);
	// (What it was made from, for material swaps: lit surfaces with a material file.)
	if (Surface.Source.IsValid() && !bIncomplete)
	{
		if (SwapSources.Num() > 4 * Materials.Num() + 1024)
		{
			for (auto It = SwapSources.CreateIterator(); It; ++It) if (!It.Key().ResolveObjectPtr()) It.RemoveCurrent();
		}
		SwapSources.Add(Mid, MakeShared<CEAssetCacheDetail::FSwapSource>(CEAssetCacheDetail::FSwapSource{ Surface }));
	}
	Touch(Mid);
	if (Surface.bFaceGen || Surface.bSkinTint || Surface.bHairTint)
	{
		SkinFlags.Add(Mid, uint8((Surface.bFaceGen ? 1 : 0) | (Surface.bSkinTint ? 2 : 0) | (Surface.bHairTint ? 4 : 0)));
	}
	++Stats.Materials;
	return Mid;
}

UMaterialInterface* UCEAssetCache::GetSwappedMaterial(UMaterialInterface* Original, const TMap<FString, FString>& Swaps)
{
	check(IsInGameThread());
	if (!Original || Swaps.IsEmpty() || !GameData) return nullptr;
	const TSharedPtr<const CEAssetCacheDetail::FSwapSource>* Found = SwapSources.Find(Original);
	if (!Found || !Found->IsValid() || !(*Found)->Surface.Source.IsValid()) return nullptr;
	const FSurface& Was = (*Found)->Surface;
	const FString* To = Swaps.Find(Was.Source->MaterialPath);
	if (!To) return nullptr;
	TSharedPtr<FMaterialFile>& File = SwapFiles.FindOrAdd(*To);
	if (!File.IsValid())
	{
		TArray64<uint8> Bytes;
		FString Error;
		TSharedPtr<FMaterialFile> Read = MakeShared<FMaterialFile>();
		if (!GameData->GetVfs().ReadFile(*To, Bytes, Error) || !CEData::ReadMaterialFile(Bytes, *Read, Error))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Material swap %s -> %s: %s"), *Was.Source->MaterialPath, **To, *Error);
			SwapFiles.Remove(*To);
			return nullptr;
		}
		File = Read;
	}
	TSharedRef<FNifShader> Shader = MakeShared<FNifShader>(*Was.Source);
	Shader->MaterialPath = *To;
	FSurface Now = ResolveSurface(*Shader, File.Get());
	Now.Source = Shader;
	// (What the model's own pass decided stays: wind, distant LOD.)
	Now.bWind = Was.bWind;
	Now.bFlutter = Was.bFlutter;
	Now.bLod = Was.bLod;
	if (Now.EnvMetal > 0.f && !Now.bMirror && CVarEnvTint.GetValueOnGameThread())
	{
		if (const TOptional<FLinearColor> Tint = CubeAverage(GameData->GetVfs(), File->EnvMap)) Now.EnvTint = *Tint;
	}
	FCEAssetLoadStats Stats;
	TArray<FString> Color, Normal, Linear;
	for (const FString* T : { &Now.Diffuse, &Now.Glow, &Now.ObjectPalette }) if (!T->IsEmpty() && !FindTexture(*T)) Color.Add(*T);
	if (!Now.Normal.IsEmpty() && !FindTexture(Now.Normal)) Normal.Add(Now.Normal);
	if (!Now.SmoothSpec.IsEmpty() && !FindTexture(Now.SmoothSpec)) Linear.Add(Now.SmoothSpec);
	if (Color.Num() || Normal.Num() || Linear.Num()) LoadTextures(Color, Normal, Stats, Linear);
	UMaterialInterface* Made = MakeSurfaceMaterial(Now, Stats);
	UE_LOG(LogCEWorld, Verbose, TEXT("Material swap %s -> %s: %s"), *Was.Source->MaterialPath, **To, *GetNameSafe(Made));
	return Made;
}

void UCEAssetCache::GetSwapTextures(const TMap<FString, FString>& Swaps, TArray<FString>& OutColor, TArray<FString>& OutNormal, TArray<FString>& OutLinear) const
{
	if (!GameData) return;
	TSet<FString> Read;
	for (const TPair<FString, FString>& S : Swaps)
	{
		if (Read.Contains(S.Value)) continue;
		Read.Add(S.Value);
		TArray64<uint8> Bytes;
		FString Error;
		FMaterialFile File;
		if (!GameData->GetVfs().ReadFile(S.Value, Bytes, Error) || !CEData::ReadMaterialFile(Bytes, File, Error)) continue;
		if (!File.Diffuse.IsEmpty()) OutColor.AddUnique(File.Diffuse);
		if (File.bGlowMap && !File.Glow.IsEmpty()) OutColor.AddUnique(File.Glow);
		if (File.bGrayscaleToPaletteColor && !File.GrayscaleTexture.IsEmpty()) OutColor.AddUnique(File.GrayscaleTexture);
		if (!File.Normal.IsEmpty()) OutNormal.AddUnique(File.Normal);
		if (!File.SmoothSpec.IsEmpty()) OutLinear.AddUnique(File.SmoothSpec);
	}
}

bool UCEAssetCache::ApplyMaterialSwaps(UMeshComponent& Component, const TMap<FString, FString>& Swaps)
{
	if (Swaps.IsEmpty()) return false;
	bool bAny = false;
	for (int32 i = 0; i < Component.GetNumMaterials(); ++i)
	{
		if (UMaterialInterface* Swapped = GetSwappedMaterial(Component.GetMaterial(i), Swaps))
		{
			Component.SetMaterial(i, Swapped);
			bAny = true;
		}
	}
	return bAny;
}

UMaterialInterface* UCEAssetCache::GetOverlayMaterial(const FString& MaterialPath)
{
	if (const TObjectPtr<UMaterialInterface>* Found = OverlayMaterials.Find(MaterialPath)) return *Found;
	TObjectPtr<UMaterialInterface>& Slot = OverlayMaterials.Add(MaterialPath);
	TArray64<uint8> Bytes;
	FString Error;
	FEffectMaterialFile File;
	if (!GameData || !GameData->GetVfs().ReadFile(MaterialPath, Bytes, Error) || !CEData::ReadEffectMaterialFile(Bytes, File, Error) || File.BaseTexture.IsEmpty())
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Overlay material %s: %s"), *MaterialPath, Error.IsEmpty() ? TEXT("no texture") : *Error);
		return nullptr;
	}
	FCEAssetLoadStats Stats;
	LoadTextures({ File.BaseTexture }, File.NormalTexture.IsEmpty() ? TArray<FString>() : TArray<FString>{ File.NormalTexture }, Stats);
	UTexture2D* Base = FindTexture(File.BaseTexture);
	if (!Base)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Overlay material %s: texture %s missing"), *MaterialPath, *File.BaseTexture);
		return nullptr;
	}
	// Lit like the skin under it (its normal map, usually the body's), blended by the texture's alpha, lifted a little
	// off the skin so it doesn't fight it for depth (M_CE_Overlay).
	if (!OverlayBaseMaterial)
	{
		OverlayBaseMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Overlay.M_CE_Overlay"));
		if (!OverlayBaseMaterial)
		{
			UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_Overlay missing - run Scripts\\CreateMaterials.ps1. Skin overlays not drawn."));
			OverlayBaseMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
		}
	}
	if (OverlayBaseMaterial == UMaterial::GetDefaultMaterial(MD_Surface)) return nullptr;
	UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(OverlayBaseMaterial, this);
	Mid->SetTextureParameterValue(TEXT("Diffuse"), Base);
	if (UTexture2D* Normal = FindTexture(File.NormalTexture)) Mid->SetTextureParameterValue(TEXT("Normal"), Normal);
	Mid->SetVectorParameterValue(TEXT("UVTransform"), FLinearColor(File.UVOffset.X, File.UVOffset.Y, File.UVScale.X, File.UVScale.Y));
	Slot = Mid;
	return Mid;
}

UTextureRenderTarget2D* UCEAssetCache::BakeFaceTint(UObject* WorldContext, UTexture* Face, TConstArrayView<FCETintLayer> Layers, int32 Size)
{
	if (!TintLayerMaterial)
	{
		TintLayerMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_TintLayer.M_CE_TintLayer"));
		if (!TintLayerMaterial)
		{
			UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_TintLayer missing - run Scripts\\CreateMaterials.ps1. Faces drawn without tints."));
			TintLayerMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
		}
	}
	if (!Face || TintLayerMaterial == UMaterial::GetDefaultMaterial(MD_Surface)) return nullptr;
	TArray<FString> Paths;
	for (const FCETintLayer& L : Layers) Paths.AddUnique(L.Texture);
	FCEAssetLoadStats Stats;
	LoadTextures(Paths, {}, Stats);
	TArray<TPair<const FCETintLayer*, UTexture2D*>> Draw;
	for (const FCETintLayer& L : Layers)
	{
		if (UTexture2D* T = FindTexture(L.Texture); T && L.Amount > 0.f) Draw.Emplace(&L, T);
		else if (!T) UE_LOG(LogCEWorld, Verbose, TEXT("Face tint: %s missing"), *L.Texture);
	}
	if (Draw.IsEmpty()) return nullptr;
	// The bake is drawn from the mips its textures have in video memory then: a streamed texture starts at its smallest
	// (64x64) and grows as the streamer gets to it, so the player's face, baked as the game loaded, kept that blur for
	// good. Textures not wholly in memory are asked for in full and the face is drawn again once they are there
	// (UpdateFaceTints; waiting for them here held the game up for seconds behind the mip generation).
	TArray<FCETintLayer> Layered;
	TArray<UTexture2D*> LayerTextures;
	for (const TPair<const FCETintLayer*, UTexture2D*>& D : Draw)
	{
		Layered.Add(*D.Key);
		LayerTextures.Add(D.Value);
	}
	UTextureRenderTarget2D* Out = NewObject<UTextureRenderTarget2D>(this);
	Out->RenderTargetFormat = RTF_RGBA8_SRGB;
	Out->TargetGamma = 1.f; // the target encodes sRGB itself; the canvas mustn't add display gamma on top
	Out->bAutoGenerateMips = true;
	Out->ClearColor = FLinearColor::Black;
	Out->InitAutoFormat(Size, Size);
	Out->UpdateResourceImmediate(true);
	DrawFaceTint(WorldContext, *Out, *Face, Layered, LayerTextures);

	int32 Short = 0;
	auto AskWhole = [&Short](UTexture* T)
	{
		UTexture2D* T2 = Cast<UTexture2D>(T);
		if (!T2 || !T2->IsStreamable() || T2->GetNumResidentMips() >= T2->GetNumMips()) return;
		T2->SetForceMipLevelsToBeResident(30.f);
		++Short;
	};
	AskWhole(Face);
	for (UTexture2D* T : LayerTextures) AskWhole(T);
	const UTexture2D* Face2 = Cast<UTexture2D>(Face);
	FString List;
	for (const FCETintLayer& L : Layered)
	{
		List += FString::Printf(TEXT(" [%s %.2f b%d %s]"), *FPaths::GetBaseFilename(L.Texture), L.Amount, L.Blend, *L.Color.ToFColor(false).ToHex().Left(6));
	}
	UE_LOG(LogCEWorld, Log, TEXT("Face tint: %s (%dx%d, %d of %d mips in video memory) baked at %d with %d layers%s:%s"), *TexturePathOf(Face),
		Face2 ? Face2->GetSizeX() : 0, Face2 ? Face2->GetSizeY() : 0, Face2 ? Face2->GetNumResidentMips() : 0, Face2 ? Face2->GetNumMips() : 0, Size, Layered.Num(),
		Short ? *FString::Printf(TEXT("; %d textures not wholly in memory yet, drawn again when they are"), Short) : TEXT(""), *List);
	if (Short)
	{
		FPendingFaceTint& P = PendingFaceTints.AddDefaulted_GetRef();
		P.Out = Out;
		P.WorldContext = WorldContext;
		P.Face.Reset(Face);
		for (UTexture2D* T : LayerTextures) P.Textures.Emplace(T);
		P.Layers = MoveTemp(Layered);
		P.Since = FPlatformTime::Seconds();
	}
	return Out;
}

void UCEAssetCache::DrawFaceTint(UObject* WorldContext, UTextureRenderTarget2D& Out, UTexture& Face, TConstArrayView<FCETintLayer> Layers, TConstArrayView<UTexture2D*> LayerTextures)
{
	const int32 Size = Out.SizeX;
	UTextureRenderTarget2D* Scratch = nullptr;
	if (Layers.Num() > 1)
	{
		TObjectPtr<UTextureRenderTarget2D>& S = TintScratch.FindOrAdd(Size);
		if (!S)
		{
			S = NewObject<UTextureRenderTarget2D>(this);
			S->RenderTargetFormat = RTF_RGBA8_SRGB;
			S->TargetGamma = 1.f;
			S->bAutoGenerateMips = true;
			S->ClearColor = FLinearColor::Black;
			S->InitAutoFormat(Size, Size);
			S->UpdateResourceImmediate(true);
		}
		Scratch = S;
	}
	// Each layer reads the face so far and writes the other target; the last one writes Out.
	UTexture* Source = &Face;
	for (int32 k = 0; k < Layers.Num() && k < LayerTextures.Num(); ++k)
	{
		UTextureRenderTarget2D* Target = (Layers.Num() - 1 - k) % 2 == 0 ? &Out : Scratch;
		const FCETintLayer& L = Layers[k];
		UTexture2D* Texture = LayerTextures[k];
		if (!Texture || !Target) continue;
		const EPixelFormat Format = Texture->GetPixelFormat();
		const bool bDecoded = Texture->SRGB && Format != PF_BC4 && Format != PF_BC5 && Format != PF_BC6H;
		// A detail is drawn where its alpha is; one without alpha (the game's eyeliner and eyeshadow "_d" masks are
		// BC1) is a mask like the others, or it would paint the whole face its colour.
		const bool bHasAlpha = Format != PF_DXT1 && Format != PF_BC4 && Format != PF_BC5 && Format != PF_BC6H && Format != PF_G8;
		const bool bDetail = L.bDetail && bHasAlpha;
		UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(TintLayerMaterial, this);
		Mid->SetTextureParameterValue(TEXT("Base"), Source);
		Mid->SetTextureParameterValue(TEXT("Layer"), Texture);
		Mid->SetVectorParameterValue(TEXT("LayerColor"), L.Color);
		Mid->SetVectorParameterValue(TEXT("LayerInfo"), FLinearColor(L.Amount, float(L.Blend), bDetail ? 1.f : 0.f, bDecoded ? 1.f : 0.f));
		UKismetRenderingLibrary::DrawMaterialToRenderTarget(WorldContext, Target, Mid);
		Source = Target;
	}
}

void UCEAssetCache::UpdateFaceTints()
{
	const double Now = FPlatformTime::Seconds();
	auto Whole = [](const UObject* O)
	{
		const UTexture2D* T = Cast<UTexture2D>(O);
		return !T || !T->IsStreamable() || T->GetNumResidentMips() >= T->GetNumMips();
	};
	for (int32 i = PendingFaceTints.Num() - 1; i >= 0; --i)
	{
		FPendingFaceTint& P = PendingFaceTints[i];
		UTextureRenderTarget2D* Out = P.Out.Get();
		UObject* Context = P.WorldContext.Get();
		UTexture* Face = Cast<UTexture>(P.Face.Get());
		if (!Out || !Context || !Face)
		{
			PendingFaceTints.RemoveAtSwap(i);
			continue;
		}
		bool bReady = Whole(Face);
		for (const TStrongObjectPtr<UObject>& T : P.Textures) bReady &= Whole(T.Get());
		// (Given up on after 30 s: drawn with what there is, as the streamer may never fit it all.)
		if (!bReady && Now - P.Since < 30.0) continue;
		TArray<UTexture2D*> Layered;
		for (const TStrongObjectPtr<UObject>& T : P.Textures) Layered.Add(Cast<UTexture2D>(T.Get()));
		DrawFaceTint(Context, *Out, *Face, P.Layers, Layered);
		UE_LOG(LogCEWorld, Log, TEXT("Face tint: %s drawn again %s, %.1f s after the first"), *TexturePathOf(Face),
			bReady ? TEXT("with its textures wholly in memory") : TEXT("with the mips there are"), Now - P.Since);
		PendingFaceTints.RemoveAtSwap(i);
	}
}

void UCEAssetCache::ReportTextures(int32 Count) const
{
	struct FRow { const UTexture2D* Texture; const FString* Path; int64 Resident; int64 Full; };
	TArray<FRow> Rows;
	int64 Resident = 0, Full = 0, PeopleResident = 0, PeopleFull = 0, Fixed = 0;
	for (const TPair<FString, TObjectPtr<UTexture2D>>& P : Textures)
	{
		const UTexture2D* T = P.Value;
		if (!T) continue;
		const FRow Row{ T, &P.Key, T->CalcTextureMemorySizeEnum(TMC_ResidentMips), T->CalcTextureMemorySizeEnum(TMC_AllMips) };
		Rows.Add(Row);
		Resident += Row.Resident;
		Full += Row.Full;
		if (!T->IsStreamable()) Fixed += Row.Resident;
		if (IsCharacterTexture(P.Key)) { PeopleResident += Row.Resident; PeopleFull += Row.Full; }
	}
	Rows.Sort([](const FRow& A, const FRow& B) { return A.Resident > B.Resident; });
	constexpr double MB = 1048576.0;
	UE_LOG(LogCEWorld, Log, TEXT("Textures: %d, %.0f MB in video memory of %.0f MB with every mip (%.0f MB never streamed); people's %.0f of %.0f MB"),
		Rows.Num(), Resident / MB, Full / MB, Fixed / MB, PeopleResident / MB, PeopleFull / MB);
	for (int32 i = 0; i < FMath::Min(Count, Rows.Num()); ++i)
	{
		const FRow& R = Rows[i];
		UE_LOG(LogCEWorld, Log, TEXT("  %6.1f MB (of %6.1f) %s %dx%d %s, %d of %d mips, %s%s"), R.Resident / MB, R.Full / MB, *R.Texture->GetName(), R.Texture->GetSizeX(),
			R.Texture->GetSizeY(), GPixelFormats[R.Texture->GetPixelFormat()].Name, R.Texture->GetNumResidentMips(), R.Texture->GetNumMips(),
			UTexture::GetTextureGroupString(TextureGroup(R.Texture->LODGroup.GetValue())), R.Texture->IsStreamable() ? TEXT("") : TEXT(" (not streamed)"));
		UE_LOG(LogCEWorld, Log, TEXT("           %s"), **R.Path);
	}
}

namespace
{
	FAutoConsoleCommand CmdTextureReport(TEXT("texreport"),
		TEXT("Logs the textures taking the most video memory (texreport [count], default 40; not ce.*: the engine takes a command starting CE as its custom event): file, size, mips in memory, streaming group."),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			const int32 Count = Args.Num() ? FMath::Max(1, FCString::Atoi(*Args[0])) : 40;
			for (TObjectIterator<UCEAssetCache> It; It; ++It)
			{
				if (!It->HasAnyFlags(RF_ClassDefaultObject)) It->ReportTextures(Count);
			}
		}));
}

void UCEAssetCache::GenerateMipsLater(UTexture2D& Texture, const FString& Path, FDdsImage&& Image, bool bSRGB, int32 MaxSize, bool bStream)
{
	TSharedRef<FDdsImage> Shared = MakeShared<FDdsImage>(MoveTemp(Image));
	TWeakObjectPtr<UCEAssetCache> WeakCache(this);
	TWeakObjectPtr<UTexture2D> WeakTexture(&Texture);
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [Shared, WeakCache, WeakTexture, Path, bSRGB, MaxSize, bStream]
	{
		const double Start = FPlatformTime::Seconds();
		FString Why;
		if (!CEMipGen::GenerateMips(*Shared, bSRGB, &Why))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("No mips generated for %s: %s"), *Path, *Why);
			return;
		}
		const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
		AsyncTask(ENamedThreads::GameThread, [Shared, WeakCache, WeakTexture, Path, MaxSize, bStream, Ms, Why]
		{
			UCEAssetCache* Cache = WeakCache.Get();
			UTexture2D* Texture = WeakTexture.Get();
			if (!Cache || !Texture) return; // let go of meanwhile
			int64 Bytes = 0;
			FTexturePlatformData* Platform = BuildTexturePlatformData(*Shared, MaxSize, Bytes);
			if (!Platform) return;
			const int64 Before = Texture->CalcTextureMemorySizeEnum(TMC_ResidentMips);
			Texture->SetPlatformData(Platform); // releases the resource and the single-mip data
			if (bStream && Cache->MipProviderFactory && CanStream(*Platform))
			{
				CETextureStreaming::MakeStreamable(*Texture, *Cache->MipProviderFactory);
			}
			Texture->UpdateResource(); // materials sample through the texture reference, which now points at the new resource
			Cache->LiveTextureBytes += Texture->CalcTextureMemorySizeEnum(TMC_ResidentMips) - Before;
			UE_LOG(LogCEWorld, Log, TEXT("Mips generated for %s (%dx%d, %d levels, %.0f ms on a worker: %s)"), *Path, Shared->Width, Shared->Height,
				Platform->Mips.Num(), Ms, *Why);
		});
	});
}

void UCEAssetCache::LoadTextures(const TArray<FString>& ColorTextures, const TArray<FString>& NormalTextures, FCEAssetLoadStats& Stats,
	const TArray<FString>& LinearTextures)
{
	check(IsInGameThread());
	const TSharedRef<FCEPreparedAssets> Prepared = PrepareAssets({}, ColorTextures, NormalTextures, LinearTextures);
	CommitAssets(*Prepared, Stats, DBL_MAX);
}

UMaterialInterface* UCEAssetCache::GetLandscapeMaterial()
{
	if (!LandscapeMaterial)
	{
		LandscapeMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Landscape.M_CE_Landscape"));
		if (!LandscapeMaterial)
		{
			UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_Landscape missing - run Scripts\\CreateMaterials.ps1. Using the default material."));
			LandscapeMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
		}
	}
	return LandscapeMaterial;
}

static TAutoConsoleVariable<float> CVarWaterTileCm(TEXT("ce.Water.TileCm"), 1500.f,
	TEXT("Size of one repeat of a water surface's noise texture (cm). Not in the game data; tuned by eye."));
static TAutoConsoleVariable<float> CVarWaterScrollScale(TEXT("ce.Water.ScrollScale"), 0.02f,
	TEXT("Water noise scroll speed: the water type's NAM0 direction times this, in texture repeats per second. Tuned by eye."));

static TAutoConsoleVariable<float> CVarWaterScatter(TEXT("ce.Water.Scatter"), 1.f,
	TEXT("How strongly water scatters light back: cloudy where the water type is murky, faint where it's clear (0 = none, only darkening)."));
static TAutoConsoleVariable<float> CVarWaterClarity(TEXT("ce.Water.Clarity"), 1.f,
	TEXT("Scales how far you see into water: 1 = the bottom fades out over the water type's fog depth."));
static TAutoConsoleVariable<float> CVarWaterCrestLight(TEXT("ce.Water.CrestLight"), 1.f,
	TEXT("Low sunlight glowing through wave crests when looking towards it (0 = off)."));
static TAutoConsoleVariable<float> CVarWaterContactFoam(TEXT("ce.Water.ContactFoam"), 1.f,
	TEXT("Foam where rocks, posts, boats and people meet the water, 0..1 (0 = off, and costs nothing)."));
static TAutoConsoleVariable<float> CVarWaterContactFoamWidth(TEXT("ce.Water.ContactFoamWidth"), 16.f,
	TEXT("How far contact foam reaches from what it surrounds (cm)."));
static TAutoConsoleVariable<float> CVarWaterDetail(TEXT("ce.Water.Detail"), 1.f,
	TEXT("Strength of the small and fine ripples on water (0 = only the broad ones, and three noise samples a pixel fewer)."));
static TAutoConsoleVariable<float> CVarWaterWhiteWater(TEXT("ce.Water.WhiteWater"), 1.f,
	TEXT("White water where a current runs fast over shallows or down a slope (0 = off)."));

static TAutoConsoleVariable<float> CVarWaterCreekTint(TEXT("ce.Water.CreekTint"), 1.f,
	TEXT("How much a creek's bed is darkened and greened by the water over it (0 = not at all). Only placed creeks: rivers, lakes and the sea aren't changed."));

bool UCEAssetCache::IsSoftGround(const FString& Diffuse)
{
	// By the texture's name: earth, mud, sand, gravel, leaf litter, grass and moss take prints when wet; paving, rock,
	// metal and wood don't (checked first: "rockdirt" is rock).
	const FString D = FPaths::GetBaseFilename(Diffuse).ToLower() + TEXT("|") + FPaths::GetPath(Diffuse).ToLower();
	for (const TCHAR* Hard : { TEXT("concrete"), TEXT("asphalt"), TEXT("road"), TEXT("sidewalk"), TEXT("brick"), TEXT("rock"), TEXT("stone"),
		TEXT("cliff"), TEXT("metal"), TEXT("wood"), TEXT("tile"), TEXT("pavement"), TEXT("curb") })
	{
		if (D.Contains(Hard)) return false;
	}
	for (const TCHAR* Soft : { TEXT("dirt"), TEXT("mud"), TEXT("soil"), TEXT("sand"), TEXT("gravel"), TEXT("ground"), TEXT("leaves"), TEXT("leaf"),
		TEXT("litter"), TEXT("forestfloor"), TEXT("grass"), TEXT("moss"), TEXT("earth"), TEXT("swamp") })
	{
		if (D.Contains(Soft)) return true;
	}
	return false;
}

UMaterialInterface* UCEAssetCache::GetSplineMaterial(const FString& Diffuse, const FString& Normal)
{
	const FString Key = Diffuse + TEXT("|") + Normal;
	if (const TObjectPtr<UMaterialInterface>* Found = SplineMaterials.Find(Key))
	{
		return *Found;
	}
	UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GetBaseMaterial(EVariant::OpaqueTwoSided), this);
	if (UTexture2D* T = FindTexture(Diffuse)) Mid->SetTextureParameterValue(TEXT("Diffuse"), T);
	if (UTexture2D* T = FindTexture(Normal)) Mid->SetTextureParameterValue(TEXT("Normal"), T);
	Mid->SetVectorParameterValue(TEXT("Emissive"), FLinearColor(0, 0, 0, 1));
	return SplineMaterials.Add(Key, Mid);
}

const TArray<FCEMirrorPlane>* UCEAssetCache::GetMirrorPlanes(const UStaticMesh* Mesh) const
{
	return MirrorPlanes.Find(Mesh);
}

FBox UCEAssetCache::GetWaterBounds(const UStaticMesh* Mesh) const
{
	const FBox* Found = WaterBounds.Find(Mesh);
	return Found ? *Found : FBox(ForceInit);
}

void UCEAssetCache::InitUVDensities(UStaticMesh& Mesh)
{
	if (FPlatformProperties::HasEditorOnlyData()) return; // the editor measures them
	for (FStaticMaterial& M : Mesh.GetStaticMaterials())
	{
		if (!M.UVChannelData.IsInitialized()) M.UVChannelData = FMeshUVChannelInfo(1.f);
	}
}

bool UCEAssetCache::IsWaterSlot(FName Slot)
{
	const FString Name = Slot.ToString();
	return Name.Len() > 1 && Name[0] == TEXT('W') && FChar::IsDigit(Name[1]);
}

static TAutoConsoleVariable<float> CVarWaterPlacedDepth(TEXT("ce.Water.PlacedDepth"), 1000.f,
	TEXT("Depth (cm) placed water meshes (ponds, creeks) are treated as having: they carry no depth, so no shore foam. Tuned by eye."));

FCEWaterOptics UCEAssetCache::WaterOptics(const FWaterType& Type, float Clarity, float Scatter)
{
	// Our model; the game only gives colours and a fog depth. Murkiness: 1 when you see 1.5 m or less, 0 from 20 m (the ocean).
	const float Visibility = CEData::WaterVisibilityMeters(Type, Clarity);
	const float Murk = 1.f - FMath::Clamp(FMath::Loge(Visibility / 1.5f) / FMath::Loge(20.f / 1.5f), 0.f, 1.f);
	// What fades first: silt and peat take blue, clear water takes red (only mildly, or pale rock under it turns turquoise).
	const FVector3f Weights = FMath::Lerp(CEData::WaterChannelWeights(Type), FVector3f(1.3f, 0.85f, 0.85f), 0.7f * (1.f - Murk));
	// From above you see less far than from within: past 10 m the clearest waters gain little (the ocean's 20 m is 13).
	const float FromAbove = Visibility > 10.f ? 10.f + (Visibility - 10.f) * 0.3f : Visibility;
	const FVector3f Extinction = Weights * CEData::WaterExtinctionPerMeter(Type, Clarity) * (Visibility / FromAbove);
	// The colour scattered back: the deep colour, towards the shallow one with silt in it and towards blue-green without.
	// Murky water sends back more of it (cloudy) and more evenly; clear water carries sunlight on forwards.
	const FLinearColor Deep = FLinearColor::FromSRGBColor(Type.DeepColor), Shallow = FLinearColor::FromSRGBColor(Type.ShallowColor);
	const FLinearColor Color = FMath::Lerp(Deep, Shallow, 0.5f * Murk) * FMath::Lerp(FLinearColor(0.8f, 1.f, 1.05f), FLinearColor::White, Murk);
	const float Gain = FMath::Lerp(2.5f, 4.f, Murk) * FMath::Max(Scatter, 0.f);
	const FVector3f Albedo(FMath::Clamp(Color.R * Gain, 0.f, 0.9f), FMath::Clamp(Color.G * Gain, 0.f, 0.9f), FMath::Clamp(Color.B * Gain, 0.f, 0.9f));
	FCEWaterOptics Out;
	Out.Scattering = Albedo * Extinction;
	Out.Absorption = Extinction - Out.Scattering;
	Out.PhaseG = FMath::Lerp(0.35f, 0.15f, Murk);
	return Out;
}

FLinearColor UCEAssetCache::WaterFlow(const FWaterType& Type, float CmPerSecond)
{
	// Game X east, Y north; Unreal world Y is south. Vanilla speeds: lakes 0.3-0.5, the ocean 0.48, wide rivers 0.43,
	// Sanctuary's creek 0.86: only faster than the big waters counts as fast.
	const float Speed = Type.Scroll.Size();
	return FLinearColor(Type.Scroll.X * CmPerSecond, -Type.Scroll.Y * CmPerSecond, Speed * CmPerSecond, FMath::SmoothStep(0.5f, 1.f, Speed));
}

FLinearColor UCEAssetCache::WaterBedTint(const FWaterType& Type, bool bPlaced, float Strength)
{
	// Tuned by eye: about half the light comes back, a little more of the green (the engine counts the way down too).
	// None up to the pace of rivers and lakes, all of it a little below the Sanctuary creeks' 0.84 and 0.86.
	const float Creek = bPlaced ? FMath::SmoothStep(0.5f, 0.8f, Type.Scroll.Size()) : 0.f;
	return FLinearColor(0.64f, 0.48f, 0.62f, 0.f) * (Creek * FMath::Max(Strength, 0.f));
}

UMaterialInterface* UCEAssetCache::GetWaterMaterial(const FWaterType& Type, bool bLod, bool bPlaced)
{
	const FString Key = Type.EditorId + TEXT("|") + Type.NoiseTextures[0] + (bLod ? TEXT("|lod") : TEXT("")) + (bPlaced ? TEXT("|placed") : TEXT(""));
	if (const TObjectPtr<UMaterialInterface>* Found = WaterMaterials.Find(Key))
	{
		return *Found;
	}
	UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, bLod ? TEXT("/CEWorld/Materials/M_CE_LodWater.M_CE_LodWater") : TEXT("/CEWorld/Materials/M_CE_Water.M_CE_Water"));
	if (!Base)
	{
		UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_Water missing - run Scripts\\CreateMaterials.ps1. Using the default material."));
		return WaterMaterials.Add(Key, UMaterial::GetDefaultMaterial(MD_Surface));
	}
	UMaterialInstanceDynamic* Material = UMaterialInstanceDynamic::Create(Base, this);
	if (UTexture2D* Noise = FindTexture(Type.NoiseTextures[0]))
	{
		Material->SetTextureParameterValue(TEXT("Noise"), Noise);
	}
	if (bPlaced && !bLod)
	{
		// No depth channel and often small or indoors: flat (the flow still shows in the ripples).
		Material->SetScalarParameterValue(TEXT("WaveHeight"), 0.f);
		Material->SetScalarParameterValue(TEXT("Foam"), 0.f);
	}
	if (bLod && LodMask)
	{
		Material->SetTextureParameterValue(TEXT("LoadedCells"), LodMask);
		Material->SetVectorParameterValue(TEXT("MaskInfo"), LodMaskInfo);
	}
	const FWaterLook& Look = WaterLooks.Add(Key, FWaterLook{ Type, bLod, bPlaced });
	ApplyWaterLook(*Material, Look);
	return WaterMaterials.Add(Key, Material);
}

void UCEAssetCache::ApplyWaterLook(UMaterialInstanceDynamic& Material, const FWaterLook& Look)
{
	const FWaterType& Type = Look.Type;
	const float TileCm = FMath::Max(1.f, CVarWaterTileCm.GetValueOnGameThread());
	const FLinearColor Flow = WaterFlow(Type, CVarWaterScrollScale.GetValueOnGameThread() * TileCm);
	const FCEWaterOptics Optics = WaterOptics(Type, CVarWaterClarity.GetValueOnGameThread(), CVarWaterScatter.GetValueOnGameThread());
	Material.SetScalarParameterValue(TEXT("TileScale"), 1.f / TileCm);
	Material.SetVectorParameterValue(TEXT("Flow"), Flow);
	Material.SetVectorParameterValue(TEXT("Scattering"), FLinearColor(Optics.Scattering.X, Optics.Scattering.Y, Optics.Scattering.Z, 0.f));
	Material.SetVectorParameterValue(TEXT("Absorption"), FLinearColor(Optics.Absorption.X, Optics.Absorption.Y, Optics.Absorption.Z, 0.f));
	Material.SetScalarParameterValue(TEXT("PhaseG"), Optics.PhaseG);
	Material.SetScalarParameterValue(TEXT("SurfaceOpacity"), Type.ShallowAlpha);
	if (Look.bLod) return; // distant water has none of the rest
	// Still ponds only gather a thin line of scum; troughs and basins (you can't see a metre into them) nothing.
	float Contact = FMath::Clamp(CVarWaterContactFoam.GetValueOnGameThread(), 0.f, 1.f);
	if (Look.bPlaced) Contact *= CEData::WaterVisibilityMeters(Type) < 1.f ? 0.f : FMath::Lerp(0.35f, 1.f, Flow.A);
	Material.SetVectorParameterValue(TEXT("ContactFoam"), FLinearColor(Contact, FMath::Max(CVarWaterContactFoamWidth.GetValueOnGameThread(), 1.f), 0.f, 0.f));
	Material.SetScalarParameterValue(TEXT("Detail"), FMath::Max(CVarWaterDetail.GetValueOnGameThread(), 0.f));
	Material.SetScalarParameterValue(TEXT("WhiteWater"), FMath::Max(CVarWaterWhiteWater.GetValueOnGameThread(), 0.f));
	Material.SetVectorParameterValue(TEXT("BedTint"), WaterBedTint(Type, Look.bPlaced, CVarWaterCreekTint.GetValueOnGameThread()));
	Material.SetScalarParameterValue(TEXT("CrestLight"), FMath::Max(CVarWaterCrestLight.GetValueOnGameThread(), 0.f));
	if (Look.bPlaced) Material.SetScalarParameterValue(TEXT("FixedDepth"), FMath::Max(CVarWaterPlacedDepth.GetValueOnGameThread(), 0.f));
}

void UCEAssetCache::RefreshWaterLooks()
{
	for (const TPair<FString, FWaterLook>& P : WaterLooks)
	{
		const TObjectPtr<UMaterialInterface>* Found = WaterMaterials.Find(P.Key);
		if (UMaterialInstanceDynamic* Material = Found ? Cast<UMaterialInstanceDynamic>(Found->Get()) : nullptr) ApplyWaterLook(*Material, P.Value);
	}
}

/** Called after any console variable changes: water already drawn follows its own settings at once. */
static void OnWaterSettings()
{
	static TArray<float> Last;
	TArray<float> Now;
	for (TAutoConsoleVariable<float>* V : { &CVarWaterTileCm, &CVarWaterScrollScale, &CVarWaterScatter, &CVarWaterClarity, &CVarWaterCrestLight, &CVarWaterContactFoam,
		&CVarWaterContactFoamWidth, &CVarWaterDetail, &CVarWaterWhiteWater, &CVarWaterPlacedDepth, &CVarWaterCreekTint })
	{
		Now.Add((*V)->GetFloat());
	}
	if (Now == Last) return;
	Last = MoveTemp(Now);
	for (TObjectIterator<UCEAssetCache> It; It; ++It) It->RefreshWaterLooks();
}
static FAutoConsoleVariableSink WaterSettingsSink(FConsoleCommandDelegate::CreateStatic(&OnWaterSettings));

static TAutoConsoleVariable<float> CVarLandTexturesPerCell(TEXT("ce.Landscape.TexturesPerCell"), 12.f,
	TEXT("How many times terrain textures repeat across an exterior cell (4096 units). Applies to cells loaded afterwards."));

static TAutoConsoleVariable<FString> CVarLandDefaultMaterial(TEXT("ce.Landscape.DefaultMaterial"),
	TEXT("materials/landscape/ground/commonwealthdefault01.bgsm"),
	TEXT("Terrain quadrants with no base texture (no BTXT) are painted with this material's textures. The game's rule isn't in its data; this is the Commonwealth's default ground (used by its LCWDefault01 land textures), an assumption."));

const TPair<FString, FString>& UCEAssetCache::ResolveLandTexture(const FFormKey& LandTexture)
{
	if (const TPair<FString, FString>* Found = LandTextures.Find(LandTexture))
	{
		return *Found;
	}
	return LandTextures.Add(LandTexture, ReadLandTexturePaths(LandTexture));
}

TPair<FString, FString> UCEAssetCache::ReadLandTexturePaths(const FFormKey& LandTexture) const
{
	TPair<FString, FString> Paths;
	FLandTexture Texture;
	FString Error;
	if (LandTexture.IsNull())
	{
		Texture.Material = CVarLandDefaultMaterial.GetValueOnAnyThread().ToLower();
		Texture.Diffuse.Reset();
	}
	if (LandTexture.IsNull() || CEData::ReadLandTexture(GameData->GetDatabase(), LandTexture, Texture, Error))
	{
		Paths = { Texture.Diffuse, Texture.Normal };
		if (Paths.Key.IsEmpty() && !Texture.Material.IsEmpty())
		{
			// Texture sets that name a material: use its textures.
			TArray64<uint8> Bytes;
			FMaterialFile File;
			if (GameData->GetVfs().ReadFile(Texture.Material, Bytes, Error) && CEData::ReadMaterialFile(Bytes, File, Error))
			{
				Paths = { File.Diffuse, File.Normal };
			}
		}
	}
	return Paths;
}

UStaticMesh* UCEAssetCache::BuildLandscape(const FLandData& Land, float DefaultHeight, FCEAssetLoadStats& Stats)
{
	check(IsInGameThread());
	constexpr int32 N = FLandData::Size;
	constexpr int32 Q = FLandData::QuadrantSize;
	constexpr int32 MaxLayers = 6; // M_CE_Landscape: base + six painted layers
	const double Start = FPlatformTime::Seconds();

	// Per quadrant: the base and the (at most six) layers that cover the most ground, in painting order.
	struct FQuadrantLayers
	{
		TArray<FFormKey> Textures; // [0] = base
		TArray<const TArray<float>*> Weights; // per layer after the base
	};
	FQuadrantLayers Quadrants[4];
	TArray<FString> Diffuse, Normal;
	for (int32 q = 0; q < 4; ++q)
	{
		const FLandData::FQuadrant& Source = Land.Quadrants[q];
		TArray<int32> Keep;
		for (int32 l = 0; l < Source.Layers.Num(); ++l) Keep.Add(l);
		if (Keep.Num() > MaxLayers)
		{
			auto Coverage = [&](int32 l) { float Sum = 0.f; for (float W : Source.Layers[l].Weights) Sum += W; return Sum; };
			Keep.Sort([&](int32 A, int32 B) { return Coverage(A) > Coverage(B); });
			Stats.LandLayersDropped += Keep.Num() - MaxLayers;
			Keep.SetNum(MaxLayers);
			Keep.Sort();
		}
		Quadrants[q].Textures.Add(Source.Base);
		for (int32 l : Keep)
		{
			Quadrants[q].Textures.Add(Source.Layers[l].Texture);
			Quadrants[q].Weights.Add(&Source.Layers[l].Weights);
		}
		for (const FFormKey& Texture : Quadrants[q].Textures)
		{
			const TPair<FString, FString>& Paths = ResolveLandTexture(Texture);
			Diffuse.Add(Paths.Key);
			Normal.Add(Paths.Value);
		}
	}
	LoadTextures(Diffuse, Normal, Stats);

	FMeshDescription Description;
	FStaticMeshAttributes Attributes(Description);
	Attributes.Register();
	TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
	TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
	TVertexInstanceAttributesRef<FVector4f> Colors = Attributes.GetVertexInstanceColors();
	TPolygonGroupAttributesRef<FName> SlotNames = Attributes.GetPolygonGroupMaterialSlotNames();
	UVs.SetNumChannels(4);

	const bool bHeights = Land.Heights.Num() == N * N;
	auto Height = [&](int32 Row, int32 Col)
	{
		Row = FMath::Clamp(Row, 0, N - 1);
		Col = FMath::Clamp(Col, 0, N - 1);
		return bHeights ? Land.Heights[Row * N + Col] : DefaultHeight;
	};
	const float Repeats = FMath::Max(0.01f, CVarLandTexturesPerCell.GetValueOnGameThread());
	TArray<FStaticMaterial> StaticMaterials;
	for (int32 q = 0; q < 4; ++q)
	{
		const FQuadrantLayers& Layers = Quadrants[q];
		// Material per distinct layer set.
		FString Key = TEXT("land");
		for (const FFormKey& Texture : Layers.Textures) Key += TEXT("|") + Texture.ToString();
		UMaterialInterface* Material = nullptr;
		if (const TObjectPtr<UMaterialInstanceDynamic>* Found = Materials.Find(Key))
		{
			Material = *Found;
		}
		else
		{
			UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GetLandscapeMaterial(), this);
			for (int32 l = 0; l < Layers.Textures.Num(); ++l)
			{
				const TPair<FString, FString>& Paths = ResolveLandTexture(Layers.Textures[l]);
				++Stats.LandLayers;
				if (!FindTexture(Paths.Key))
				{
					++Stats.LandLayersMissingTexture;
					UE_LOG(LogCEWorld, Verbose, TEXT("Land texture %s: no diffuse ('%s')"), *Layers.Textures[l].ToString(), *Paths.Key);
				}
				if (UTexture2D* T = FindTexture(Paths.Key)) Mid->SetTextureParameterValue(*FString::Printf(TEXT("Diffuse%d"), l), T);
				Mid->SetVectorParameterValue(*FString::Printf(TEXT("Soft%d"), l), FLinearColor(IsSoftGround(Paths.Key) ? 1.f : 0.f, 0, 0, 0));
				if (UTexture2D* T = FindTexture(Paths.Value)) Mid->SetTextureParameterValue(*FString::Printf(TEXT("Normal%d"), l), T);
			}
			Mid->SetScalarParameterValue(TEXT("TileScale"), 1.f);
			Materials.Add(Key, Mid);
			Material = Mid;
		}
		const FName Slot(*FString::Printf(TEXT("Q%d"), q));
		const FPolygonGroupID Group = Description.CreatePolygonGroup();
		SlotNames[Group] = Slot;
		StaticMaterials.Add(FStaticMaterial(Material, Slot));

		// The quadrant's 17 x 17 points (its own vertices, since neighbouring quadrants blend other layers).
		const int32 Row0 = q >= 2 ? Q - 1 : 0;
		const int32 Col0 = (q & 1) ? Q - 1 : 0;
		TArray<FVertexInstanceID> Instances;
		Instances.Reserve(Q * Q);
		for (int32 r = 0; r < Q; ++r)
		{
			for (int32 c = 0; c < Q; ++c)
			{
				const int32 Row = Row0 + r, Col = Col0 + c;
				const FVertexID Vertex = Description.CreateVertex();
				Positions[Vertex] = FVector3f(CEWorld::ToUnrealPosition(FVector3f(Col * FLandData::Spacing, Row * FLandData::Spacing, Height(Row, Col))));
				const FVertexInstanceID Instance = Description.CreateVertexInstance(Vertex);
				// Normal from the height slope (central differences).
				const FVector3f GameNormal = FVector3f(
					(Height(Row, Col - 1) - Height(Row, Col + 1)) / (2.f * FLandData::Spacing),
					(Height(Row - 1, Col) - Height(Row + 1, Col)) / (2.f * FLandData::Spacing), 1.f).GetSafeNormal();
				Normals[Instance] = CEWorld::ToUnrealDirection(GameNormal);
				UVs.Set(Instance, 0, FVector2f(float(Col), float(-Row)) * (Repeats / float(N - 1)));
				float W[MaxLayers] = {};
				for (int32 l = 0; l < Layers.Weights.Num(); ++l) W[l] = (*Layers.Weights[l])[r * Q + c];
				UVs.Set(Instance, 1, FVector2f(W[0], W[1]));
				UVs.Set(Instance, 2, FVector2f(W[2], W[3]));
				UVs.Set(Instance, 3, FVector2f(W[4], W[5]));
				Colors[Instance] = Land.Colors.Num() == N * N ? FVector4f(FLinearColor(Land.Colors[Row * N + Col])) : FVector4f(1, 1, 1, 1);
				Instances.Add(Instance);
			}
		}
		for (int32 r = 0; r + 1 < Q; ++r)
		{
			for (int32 c = 0; c + 1 < Q; ++c)
			{
				// Counter-clockwise seen from above in game space, as the game's own meshes.
				const FVertexInstanceID A = Instances[r * Q + c], B = Instances[r * Q + c + 1];
				const FVertexInstanceID C = Instances[(r + 1) * Q + c], D = Instances[(r + 1) * Q + c + 1];
				Description.CreateTriangle(Group, { A, B, D });
				Description.CreateTriangle(Group, { A, D, C });
			}
		}
	}
	FStaticMeshOperations::ComputeMikktTangents(Description, true);

	UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
	Mesh->GetStaticMaterials() = MoveTemp(StaticMaterials);
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	Params.bBuildSimpleCollision = false;
	const bool bCollision = CVarCollision.GetValueOnGameThread() != 0;
	Params.bAllowCpuAccess = bCollision;
	Mesh->bAllowCPUAccess = bCollision;
	UCEAssetCache::InitUVDensities(*Mesh);
	if (!Mesh->BuildFromMeshDescriptions({ &Description }, Params))
	{
		++Stats.MeshesFailed;
		return nullptr;
	}
	BuildLumenCards(*Mesh, Description, ELumenCards::Bounds); // (a height field: the top card sees all of it)
	if (bCollision)
	{
		BuildCollision(*Mesh, { true, true, true, true }, Stats);
	}
	// Not cached: the cell's component keeps it alive while the cell is loaded.
	Stats.BuildSeconds += FPlatformTime::Seconds() - Start;
	UE_LOG(LogCEWorld, Verbose, TEXT("Landscape build: %.0f ms"), (FPlatformTime::Seconds() - Start) * 1000.0);
	return Mesh;
}

static TAutoConsoleVariable<bool> CVarWaterPlain(TEXT("ce.Water.Plain"), false,
	TEXT("Debug: draw cell water grids with the engine's default material (shows where the water mesh is)."));

UStaticMesh* UCEAssetCache::BuildWaterSurface(const TArray<float>& Depths, UMaterialInterface* Material, FCEAssetLoadStats& Stats)
{
	constexpr int32 N = FLandData::Size;
	if (Depths.Num() != N * N)
	{
		return nullptr;
	}
	// Quads whose corners are all this far above the water (game units) are dry land: no water there.
	constexpr float DryMargin = 48.f;
	FMeshDescription Description;
	FStaticMeshAttributes Attributes(Description);
	Attributes.Register();
	TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
	TVertexInstanceAttributesRef<FVector3f> Tangents = Attributes.GetVertexInstanceTangents();
	TVertexInstanceAttributesRef<float> Signs = Attributes.GetVertexInstanceBinormalSigns();
	TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
	UVs.SetNumChannels(2);
	const FPolygonGroupID Group = Description.CreatePolygonGroup();
	Attributes.GetPolygonGroupMaterialSlotNames()[Group] = TEXT("Water");

	TArray<FVertexInstanceID> Instances;
	Instances.Init(INDEX_NONE, N * N);
	auto Instance = [&](int32 Row, int32 Col)
	{
		FVertexInstanceID& Id = Instances[Row * N + Col];
		if (Id == INDEX_NONE)
		{
			const FVertexID Vertex = Description.CreateVertex();
			Positions[Vertex] = FVector3f(CEWorld::ToUnrealPosition(FVector3f(Col * FLandData::Spacing, Row * FLandData::Spacing, 0.f)));
			Id = Description.CreateVertexInstance(Vertex);
			Normals[Id] = FVector3f(0, 0, 1);
			Tangents[Id] = FVector3f(1, 0, 0);
			Signs[Id] = 1.f;
			UVs.Set(Id, 0, FVector2f(float(Col), float(Row)) / float(N - 1));
			UVs.Set(Id, 1, FVector2f(Depths[Row * N + Col] * CEWorld::UnitsToCm, 0.f));
		}
		return Id;
	};
	int32 Quads = 0;
	for (int32 r = 0; r + 1 < N; ++r)
	{
		for (int32 c = 0; c + 1 < N; ++c)
		{
			if (!CEData::IsWaterQuadWet(Depths, r, c, DryMargin))
			{
				continue;
			}
			const FVertexInstanceID A = Instance(r, c), B = Instance(r, c + 1), C = Instance(r + 1, c), D = Instance(r + 1, c + 1);
			// Counter-clockwise seen from above in game space, as the terrain.
			Description.CreateTriangle(Group, { A, B, D });
			Description.CreateTriangle(Group, { A, D, C });
			++Quads;
		}
	}
	if (Quads == 0)
	{
		return nullptr;
	}
	if (CVarWaterPlain.GetValueOnGameThread()) Material = UMaterial::GetDefaultMaterial(MD_Surface);
	UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
	Mesh->GetStaticMaterials().Add(FStaticMaterial(Material, TEXT("Water")));
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	Params.bBuildSimpleCollision = false;
	UCEAssetCache::InitUVDensities(*Mesh);
	if (!Mesh->BuildFromMeshDescriptions({ &Description }, Params))
	{
		++Stats.MeshesFailed;
		return nullptr;
	}
	return Mesh;
}

void UCEAssetCache::BuildCollision(UStaticMesh& Mesh, const TArray<bool>& SlotCollides, FCEAssetLoadStats& Stats, bool bAsync)
{
	const double Start = FPlatformTime::Seconds();
	FStaticMeshLODResources& LOD = Mesh.GetRenderData()->LODResources[0];
	bool bAny = false;
	for (int32 i = 0; i < LOD.Sections.Num(); ++i)
	{
		FStaticMeshSection& Section = LOD.Sections[i];
		Section.bEnableCollision = SlotCollides.IsValidIndex(Section.MaterialIndex) && SlotCollides[Section.MaterialIndex];
#if WITH_EDITORONLY_DATA
		// Editor builds read the per-section flag from the section info map.
		FMeshSectionInfo Info = Mesh.GetSectionInfoMap().Get(0, i);
		Info.bEnableCollision = Section.bEnableCollision;
		Mesh.GetSectionInfoMap().Set(0, i, Info);
#endif
		bAny |= Section.bEnableCollision;
	}
	UBodySetup* Body = Mesh.GetBodySetup();
	if (bAny && Body)
	{
		// The mesh's own triangles as collision; both sides, since many level pieces are single-sided shells.
		Body->CollisionTraceFlag = CTF_UseComplexAsSimple;
		Body->bDoubleSidedGeometry = true;
		if (bAsync)
		{
			++CookingCount;
			Body->CreatePhysicsMeshesAsync(FOnAsyncPhysicsCookFinished::CreateWeakLambda(this, [this](bool) { --CookingCount; }));
		}
		else
		{
			Body->CreatePhysicsMeshes();
		}
		++Stats.CollisionMeshes;
	}
	Stats.CollisionSeconds += FPlatformTime::Seconds() - Start;
}

void UCEAssetCache::BuildBodyCollision(UStaticMesh& Mesh, const FHavokBody& Body)
{
	if (!Mesh.GetBodySetup())
	{
		Mesh.CreateBodySetup();
	}
	UBodySetup* Setup = Mesh.GetBodySetup();
	Setup->AggGeom.EmptyElements();
	for (const FHavokConvex& Convex : Body.Convexes)
	{
		const double Radius = Convex.Radius * CEWorld::UnitsToCm;
		if (Convex.Vertices.Num() == 1 || (Convex.Vertices.Num() == 2 && Radius > 0.5))
		{
			const FVector A = CEWorld::ToUnrealPosition(Convex.Vertices[0]);
			const FVector B = CEWorld::ToUnrealPosition(Convex.Vertices.Last());
			if (Convex.Vertices.Num() == 1)
			{
				Setup->AggGeom.SphereElems.Add(FKSphereElem(FMath::Max(Radius, 1.0)));
				Setup->AggGeom.SphereElems.Last().Center = A;
			}
			else
			{
				FKSphylElem Capsule(Radius, (B - A).Size());
				Capsule.Center = (A + B) * 0.5;
				Capsule.Rotation = FRotationMatrix::MakeFromZ((B - A).GetSafeNormal()).Rotator();
				Setup->AggGeom.SphylElems.Add(Capsule);
			}
			continue;
		}
		FKConvexElem Hull;
		for (const FVector3f& V : Convex.Vertices)
		{
			Hull.VertexData.Add(CEWorld::ToUnrealPosition(V));
		}
		Hull.UpdateElemBox();
		Setup->AggGeom.ConvexElems.Add(MoveTemp(Hull));
	}
	// Traces hit the same simple shapes.
	Setup->CollisionTraceFlag = CTF_UseSimpleAsComplex;
	Setup->InvalidatePhysicsData();
	Setup->CreatePhysicsMeshes();
}

const FHavokBody* UCEAssetCache::FreeBodyOf(const FNifMesh& Mesh)
{
	if (Mesh.Physics.Bodies.Num() != 1 || Mesh.Physics.Constraints.Num() > 0)
	{
		return nullptr;
	}
	const FHavokBody& Body = Mesh.Physics.Bodies[0];
	const bool bClutterLayer = Body.Layer == 4 || Body.Layer == 5 || Body.Layer == 10 || Body.Layer == 19 || Body.Layer == 20 || Body.Layer == 25 || Body.Layer == 29;
	return Body.bDynamic && Body.Part == INDEX_NONE && Body.Convexes.Num() > 0 && bClutterLayer ? &Body : nullptr;
}

bool UCEAssetCache::HasSimpleCollision(const UStaticMesh* Mesh)
{
	const UBodySetup* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
	return Body && Body->AggGeom.GetElementCount() > 0;
}

bool UCEAssetCache::HasCollision(const UStaticMesh* Mesh)
{
	const UBodySetup* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
	return Body && Body->CollisionTraceFlag == CTF_UseComplexAsSimple;
}

namespace
{
	TAutoConsoleVariable<float> CVarCacheGrace(TEXT("ce.Cache.Grace"), 90.f,
		TEXT("Cached meshes, materials and textures unused this long (seconds) and drawn by nothing are let go when cells unload."));
	TAutoConsoleVariable<float> CVarCacheTrimInterval(TEXT("ce.Cache.TrimInterval"), 15.f,
		TEXT("Least time between cache trims (seconds); 0 never trims."));
	TAutoConsoleVariable<float> CVarCacheGraceOverBudget(TEXT("ce.Cache.GraceOverBudget"), 15.f,
		TEXT("ce.Cache.Grace while the textures are over their video memory budget (ce.Texture.BudgetMB / BudgetFraction)."));
	TAutoConsoleVariable<int32> CVarTextureBudgetMB(TEXT("ce.Texture.BudgetMB"), 0,
		TEXT("Video memory the world's textures may take (MB); past it, textures loaded from then on keep smaller mips. 0: ce.Texture.BudgetFraction of the card's memory."));
	TAutoConsoleVariable<float> CVarTextureBudgetFraction(TEXT("ce.Texture.BudgetFraction"), 0.4f,
		TEXT("Share of the card's dedicated video memory the world's textures may take when ce.Texture.BudgetMB is 0 (0: no budget). The rest is the renderer's (shadows, screen buffers) and meshes'."));
}

int64 UCEAssetCache::GetTextureBudget() const
{
	if (const int32 MB = CVarTextureBudgetMB.GetValueOnAnyThread(); MB > 0) return int64(MB) * 1048576;
	const float Fraction = CVarTextureBudgetFraction.GetValueOnAnyThread();
	if (Fraction <= 0.f) return 0;
	static int64 Dedicated = -1;
	if (Dedicated < 0)
	{
		FTextureMemoryStats Stats;
		RHIGetTextureMemoryStats(Stats);
		Dedicated = FMath::Max<int64>(0, Stats.DedicatedVideoMemory);
		UE_LOG(LogCEWorld, Log, TEXT("Texture budget: %.0f MB of video memory, %.0f%% for textures"), Dedicated / 1048576.0, Fraction * 100.f);
	}
	return Dedicated > 0 ? int64(double(Dedicated) * Fraction) : 0;
}

void UCEAssetCache::Trim(UWorld* World, bool bForce)
{
	CETextureStreaming::UpdateVideoMemory();
	if (PendingFaceTints.Num()) UpdateFaceTints();
	const double Now = FPlatformTime::Seconds();
	const float Interval = CVarCacheTrimInterval.GetValueOnGameThread();
	if (!World || (!bForce && (Interval <= 0.f || Now - LastTrim < Interval))) return;
	LastTrim = Now;
	const double Start = Now;

	// What's drawn now, and what the cache holds on to for other reasons.
	TSet<const UObject*> InUse;
	TArray<UMaterialInterface*> Used;
	auto AddMaterial = [&](const UMaterialInterface* Material) { if (Material) InUse.Add(Material); };
	for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
	{
		UPrimitiveComponent* Component = *It;
		if (!IsValid(Component) || Component->GetWorld() != World) continue;
		Used.Reset();
		Component->GetUsedMaterials(Used, false);
		for (const UMaterialInterface* M : Used) AddMaterial(M);
		if (const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(Component))
		{
			if (const UStaticMesh* Mesh = Static->GetStaticMesh())
			{
				InUse.Add(Mesh);
				for (const FStaticMaterial& M : Mesh->GetStaticMaterials()) AddMaterial(M.MaterialInterface);
			}
		}
		else if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Component))
		{
			if (const USkinnedAsset* Asset = Skinned->GetSkinnedAsset()) InUse.Add(Asset);
		}
	}
	for (const UStaticMesh* Mesh : PartMeshes)
	{
		if (!Mesh) continue;
		InUse.Add(Mesh);
		for (const FStaticMaterial& M : Mesh->GetStaticMaterials()) AddMaterial(M.MaterialInterface);
	}
	// Animated models' static shapes too (kept with their models, see below).
	for (const TPair<FString, TUniquePtr<FCEAnimatedModel>>& P : Animated)
	{
		const TObjectPtr<UStaticMesh>* Static = Meshes.Find(P.Key);
		if (!Static || !*Static) continue;
		InUse.Add(*Static);
		for (const FStaticMaterial& M : (*Static)->GetStaticMaterials()) AddMaterial(M.MaterialInterface);
	}
	for (const UMaterialInterface* M : SkinnedMaterials) AddMaterial(M);
	for (const UMaterialInterface* M : ActorMaterials) AddMaterial(M);
	for (const UMaterialInterface* M : BaseMaterials) AddMaterial(M);
	for (const TPair<FString, TObjectPtr<UMaterialInterface>>& P : WaterMaterials) AddMaterial(P.Value);
	for (const TPair<FString, TObjectPtr<UMaterialInterface>>& P : SplineMaterials) AddMaterial(P.Value);
	for (const TPair<FString, TObjectPtr<UMaterialInterface>>& P : OverlayMaterials) AddMaterial(P.Value);
	for (const TPair<FString, TObjectPtr<USkeletalMesh>>& P : SkeletalMeshes)
	{
		if (P.Value) for (const FSkeletalMaterial& M : P.Value->GetMaterials()) AddMaterial(M.MaterialInterface);
	}
	for (const TPair<FString, TObjectPtr<USkeletalMesh>>& P : MorphedMeshes)
	{
		if (P.Value) for (const FSkeletalMaterial& M : P.Value->GetMaterials()) AddMaterial(M.MaterialInterface);
	}

	// Over the texture budget, what nothing draws goes sooner.
	const int64 Budget = GetTextureBudget();
	const double Grace = FMath::Max(0.f, Budget > 0 && LiveTextureBytes > Budget ? FMath::Min(CVarCacheGrace.GetValueOnGameThread(), CVarCacheGraceOverBudget.GetValueOnGameThread())
		: CVarCacheGrace.GetValueOnGameThread());
	auto Stale = [&](const UObject* Object)
	{
		if (!Object) return true;
		if (InUse.Contains(Object)) return false;
		const double* Used = LastUse.Find(Object);
		return !Used || Now - *Used > Grace;
	};
	int32 DroppedMeshes = 0, DroppedMaterials = 0, DroppedTextures = 0;
	// What goes is forgotten as known too, so the next cell that wants it reads it again (kept known, a dropped texture
	// was skipped by every later load and drawn white: the wasteland's ground and rocks after the vault).
	TArray<FString> Forget;
	for (auto It = Meshes.CreateIterator(); It; ++It)
	{
		// An animated model's static shapes stay with it: the model (kept for good, cell actors point at it) makes a load
		// skip the path, so a dropped body was never built again (the gear door console after Kellogg's memory: lid
		// and button only).
		if (!Stale(It->Value) || Animated.Contains(It->Key)) continue;
		Forget.Add(It->Key);
		It.RemoveCurrent();
		++DroppedMeshes;
	}
	for (auto It = Materials.CreateIterator(); It; ++It)
	{
		if (!Stale(It->Value)) continue;
		It.RemoveCurrent();
		++DroppedMaterials;
	}
	// Textures any kept or drawn material still uses stay.
	TSet<const UTexture*> Needed;
	auto AddTextures = [&](const UObject* Object)
	{
		const UMaterialInstance* Instance = Cast<UMaterialInstance>(Object);
		for (int32 Depth = 0; Instance && Depth < 8; ++Depth)
		{
			for (const FTextureParameterValue& P : Instance->TextureParameterValues) if (P.ParameterValue) Needed.Add(P.ParameterValue);
			Instance = Cast<UMaterialInstance>(Instance->Parent);
		}
	};
	for (const UObject* Object : InUse) AddTextures(Object);
	for (const TPair<FString, TObjectPtr<UMaterialInstanceDynamic>>& P : Materials) AddTextures(P.Value);
	int64 DroppedBytes = 0, KeptBytes = 0;
	for (auto It = Textures.CreateIterator(); It; ++It)
	{
		UTexture2D* Texture = It->Value;
		if (Texture && (Needed.Contains(Texture) || !Stale(Texture)))
		{
			KeptBytes += Texture->CalcTextureMemorySizeEnum(TMC_ResidentMips);
			continue;
		}
		if (Texture) DroppedBytes += Texture->CalcTextureMemorySizeEnum(TMC_ResidentMips);
		Forget.Add(It->Key);
		It.RemoveCurrent();
		++DroppedTextures;
	}
	LiveTextureBytes = KeptBytes;
	if (Forget.Num())
	{
		FWriteScopeLock Lock(KnownLock);
		for (const FString& Path : Forget) Known.Remove(Path);
	}
	for (auto It = LastUse.CreateIterator(); It; ++It)
	{
		if (!It.Key().ResolveObjectPtr()) It.RemoveCurrent();
	}
	for (auto It = WindMeshes.CreateIterator(); It; ++It)
	{
		if (!It->ResolveObjectPtr()) It.RemoveCurrent();
	}
	if (DroppedMeshes + DroppedMaterials + DroppedTextures > 0)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Cache trim: let go of %d meshes, %d materials, %d textures (%.0f MB); %d textures kept (%.0f MB) in %.1f ms"),
			DroppedMeshes, DroppedMaterials, DroppedTextures, DroppedBytes / 1048576.0, Textures.Num(), KeptBytes / 1048576.0,
			(FPlatformTime::Seconds() - Start) * 1000.0);
		if (GEngine && DroppedBytes > 64ll * 1024 * 1024) GEngine->ForceGarbageCollection(true);
	}
}

/** Sections of triangles (an actor model's, or an animated model's skinned ones) as one static mesh, a slot each. */
template <typename FSection>
static UStaticMesh* BuildMeshFromSections(UObject* Outer, const TArray<FSection>& Sections, bool bCollision)
{
	FMeshDescription Description;
	FStaticMeshAttributes Attributes(Description);
	Attributes.Register();
	TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
	TVertexInstanceAttributesRef<FVector3f> Tangents = Attributes.GetVertexInstanceTangents();
	TVertexInstanceAttributesRef<float> Signs = Attributes.GetVertexInstanceBinormalSigns();
	TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
	TVertexInstanceAttributesRef<FVector4f> Colors = Attributes.GetVertexInstanceColors();
	UVs.SetNumChannels(1);
	UStaticMesh* Mesh = NewObject<UStaticMesh>(Outer, NAME_None, RF_Transient);
	int32 Triangles = 0;
	for (int32 s = 0; s < Sections.Num(); ++s)
	{
		const FSection& Section = Sections[s];
		const FName Slot(*FString::Printf(TEXT("S%d"), s));
		const FPolygonGroupID Group = Description.CreatePolygonGroup();
		Attributes.GetPolygonGroupMaterialSlotNames()[Group] = Slot;
		Mesh->GetStaticMaterials().Add(FStaticMaterial(Section.Material ? Section.Material : UMaterial::GetDefaultMaterial(MD_Surface), Slot));
		TArray<FVertexInstanceID> Instances;
		Instances.Reserve(Section.Positions.Num());
		for (int32 v = 0; v < Section.Positions.Num(); ++v)
		{
			const FVertexID Vertex = Description.CreateVertex();
			Positions[Vertex] = Section.Positions[v];
			const FVertexInstanceID Id = Description.CreateVertexInstance(Vertex);
			Normals[Id] = Section.Normals.IsValidIndex(v) ? Section.Normals[v] : FVector3f::UpVector;
			Tangents[Id] = Section.Tangents.IsValidIndex(v) ? FVector3f(Section.Tangents[v]) : FVector3f::ForwardVector;
			Signs[Id] = Section.Tangents.IsValidIndex(v) && Section.Tangents[v].W < 0.f ? -1.f : 1.f;
			UVs.Set(Id, 0, Section.UVs.IsValidIndex(v) ? Section.UVs[v] : FVector2f::ZeroVector);
			Colors[Id] = Section.Colors.IsValidIndex(v) ? FVector4f(FLinearColor(Section.Colors[v])) : FVector4f(1.f, 1.f, 1.f, 1.f);
			Instances.Add(Id);
		}
		for (int32 t = 0; t + 2 < Section.Triangles.Num(); t += 3)
		{
			const int32 A = Section.Triangles[t], B = Section.Triangles[t + 1], C = Section.Triangles[t + 2];
			if (!Instances.IsValidIndex(A) || !Instances.IsValidIndex(B) || !Instances.IsValidIndex(C) || A == B || B == C || A == C) continue;
			Description.CreateTriangle(Group, { Instances[A], Instances[B], Instances[C] });
			++Triangles;
		}
	}
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	Params.bBuildSimpleCollision = bCollision;
	UCEAssetCache::InitUVDensities(*Mesh);
	if (Triangles == 0 || !Mesh->BuildFromMeshDescriptions({ &Description }, Params)) return nullptr;
	UCEAssetCache::BuildLumenCards(*Mesh, Description, UCEAssetCache::ELumenCards::Bounds);
	return Mesh;
}

UStaticMesh* UCEAssetCache::BuildPosedMesh(const FString& Path)
{
	if (const TObjectPtr<UStaticMesh>* Found = PosedMeshes.Find(Path)) return *Found;
	const FCEActorModel* Model = FindActorModel(Path);
	if (!Model || Model->Sections.IsEmpty()) return nullptr;
	UStaticMesh* Mesh = BuildMeshFromSections(this, Model->Sections, false);
	if (Mesh) PosedMeshes.Add(Path, Mesh);
	return Mesh;
}

UStaticMesh* UCEAssetCache::BuildRestMesh(const FString& Path)
{
	const FString Key = TEXT("rest:") + Path;
	if (const TObjectPtr<UStaticMesh>* Found = PosedMeshes.Find(Key)) return *Found;
	const FCEAnimatedModel* Model = FindAnimated(Path);
	if (!Model || Model->Skinned.IsEmpty()) return nullptr;
	// At rest the skin is where the file has it (mesh space).
	UStaticMesh* Mesh = BuildMeshFromSections(this, Model->Skinned, true);
	if (Mesh) PosedMeshes.Add(Key, Mesh);
	return Mesh;
}
