// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FFormDatabase;
struct FLandData;

/**
 * What a surface is made of, as the game's data says: material types (MATT: a name, a parent material) that
 * collision shapes name by Havok material id, and that land textures (LTEX MNAM) name directly. Footsteps (an
 * impact data set: a sound per material) and impacts look a surface's material up, then its parents'.
 *
 * A Havok material id is the CRC-32 of the material's lower-case name (MATT MNAM; the reflected polynomial with no
 * initial or final inversion: nif.xml's SkyrimHavokMaterial values are the same ids, Wood = 500811281). Mods' meshes
 * and materials work the same way, so a mod's new MATT is found by its name.
 */
struct CEDATA_API FSurfaceMaterials
{
	struct FMaterial
	{
		FFormKey Form;
		FFormKey Parent;
		FString EditorId;
		/** MNAM: the material's name (its Havok material is this name's id). */
		FString Name;
		uint32 HavokId = 0;
	};

	/** Reads every MATT of the load order (once per load order: a few hundred small records). */
	void Build(const FFormDatabase& Database);
	/** Adds one material (Build does this per MATT; tests build tables by hand). */
	void Add(const FMaterial& Material);
	int32 Num() const { return ByForm.Num(); }

	const FMaterial* Find(const FFormKey& Material) const { return ByForm.Find(Material); }
	/** The material a collision shape's Havok id names; null if none does. */
	FFormKey FindByHavokId(uint32 Id) const { const FFormKey* Found = ByHavokId.Find(Id); return Found ? *Found : FFormKey(); }
	/** The material with this name (MNAM, as collision names it: "Water", "Snow", "Concrete"); null if none. */
	FFormKey FindByName(FStringView Name) const;
	/** For the console: the material whose editor ID or name is Part, else the first whose editor ID contains it. */
	FFormKey FindByEditorIdPart(const FString& Part) const;
	/** Its parent material (null at the root or for unknown materials). */
	FFormKey ParentOf(const FFormKey& Material) const { const FMaterial* M = Find(Material); return M ? M->Parent : FFormKey(); }
	/** Editor ID for logs ("?" if unknown, "none" if null). */
	FString Describe(const FFormKey& Material) const;

	/**
	 * Of the materials an impact data set lists (in its order), the one that fits Surface: Surface itself, else its
	 * nearest parent listed. INDEX_NONE if none is (the caller falls back to the set's first).
	 */
	int32 PickListed(TConstArrayView<FFormKey> Listed, const FFormKey& Surface) const;

	/**
	 * A mesh's surface for something standing on it, from its solid collision's Havok ids (the shapes' own first; see
	 * ReadNifSurfaceMaterials) and its model path. One known material: that. Several: the one the path names (it or a
	 * parent: "woodfloor" -> Wood, "stonestep" -> Concrete, by the materials' names), else the first (the shapes' own
	 * before their triangles'); never one the collision lacks. None known (no collision materials, or ids no MATT
	 * names): a material the path names, if any. Null if nothing fits.
	 * Triangles' own materials aren't read (Havok's compressed mesh shapes); a mesh of several materials gets one.
	 */
	FFormKey ChooseForMesh(TConstArrayView<uint32> HavokIds, const FString& MeshPath) const;

private:
	/** A material whose name (or a parent's) is a word of Path (at least 4 letters), the longest such name. */
	FFormKey NamedInPath(const FString& Path, TConstArrayView<FFormKey> Among) const;
	TMap<FFormKey, FMaterial> ByForm;
	TMap<uint32, FFormKey> ByHavokId;
};

namespace CEData
{
	/** Bethesda's Havok material id for a material name (CRC-32 of its lower case; "Wood" -> 500811281). */
	CEDATA_API uint32 HavokMaterialId(FStringView Name);

	/**
	 * The Havok material ids of a NIF's solid collision (bodies on layers characters don't pass through), in order:
	 * each shape's own material, then those its triangles use. Reads only the physics systems' Havok data (found by
	 * the packfile signature), not the drawn shapes: cheap enough for a footstep's first step on a mesh.
	 */
	CEDATA_API void ReadNifSurfaceMaterials(TConstArrayView64<uint8> Nif, TArray<uint32>& Out);

	/**
	 * The land texture (LTEX) showing most at a point of a cell's terrain (game units from the cell's south-west corner):
	 * the quadrant's base and its painted layers, blended as drawn (each layer over those before it). Null when the
	 * base shows most and the quadrant has none (the worldspace's default land texture).
	 */
	CEDATA_API FFormKey DominantLandTexture(const FLandData& Land, float X, float Y);

	/** A land texture's material type (LTEX MNAM); null if it has none. */
	CEDATA_API FFormKey ReadLandTextureMaterial(const FFormDatabase& Database, const FFormKey& LandTexture);
}
