// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEAppearance.generated.h"

class FCEGameData;

/** A form key that replicates: plugin name and local id (load-order independent, see FFormKey). */
USTRUCT()
struct CEWORLD_API FCEFormRef
{
	GENERATED_BODY()

	UPROPERTY()
	FName Plugin;
	UPROPERTY()
	uint32 LocalId = 0;

	FCEFormRef() = default;
	FCEFormRef(const FFormKey& Key) : Plugin(Key.Plugin), LocalId(Key.LocalId) {}
	FFormKey ToKey() const { return FFormKey(Plugin, LocalId); }
	bool IsNull() const { return Plugin.IsNone(); }
	friend bool operator==(const FCEFormRef& A, const FCEFormRef& B) { return A.Plugin == B.Plugin && A.LocalId == B.LocalId; }
};

/** A face morph setting: a race morph preset or slider id (as NPC_ MSDK) and its value (MSDV). */
USTRUCT()
struct CEWORLD_API FCEMorphValue
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 Key = 0;
	UPROPERTY()
	float Value = 0.f;

	friend bool operator==(const FCEMorphValue& A, const FCEMorphValue& B) { return A.Key == B.Key && FMath::IsNearlyEqual(A.Value, B.Value); }
};

/** A face sculpt region setting (see FFaceRegionValue): position and rotation per axis, and scale, each -1..1. */
USTRUCT()
struct CEWORLD_API FCEFaceRegion
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 Id = 0;
	UPROPERTY()
	FVector3f Position = FVector3f::ZeroVector;
	UPROPERTY()
	FVector3f Rotation = FVector3f::ZeroVector;
	UPROPERTY()
	float Scale = 0.f;

	bool IsZero() const { return Position.IsNearlyZero() && Rotation.IsNearlyZero() && FMath::IsNearlyZero(Scale); }
	friend bool operator==(const FCEFaceRegion& A, const FCEFaceRegion& B)
	{
		return A.Id == B.Id && A.Position.Equals(B.Position) && A.Rotation.Equals(B.Rotation) && FMath::IsNearlyEqual(A.Scale, B.Scale);
	}
};

/** A body slider setting (LooksMenu body morph, by its name in the body's morph files: "Boobs Big", "Waist"...). */
USTRUCT()
struct CEWORLD_API FCEBodyMorph
{
	GENERATED_BODY()

	UPROPERTY()
	FString Name;
	UPROPERTY()
	float Value = 0.f;
	/** Who set it (a KYWD, as LooksMenu's BodyGen.SetMorph takes; null: character creation, LooksMenu itself). The
	 * values a morph has under different keywords add up. */
	UPROPERTY()
	FCEFormRef Keyword;

	friend bool operator==(const FCEBodyMorph& A, const FCEBodyMorph& B) { return A.Name == B.Name && A.Keyword == B.Keyword && FMath::IsNearlyEqual(A.Value, B.Value); }
};

/**
 * A skin overlay worn (a tattoo, LooksMenu format): which (FLooksOverlay::Key), drawn over overlays of lower priority,
 * tinted by Tint (A = strength; 0 leaves its own colours), its texture moved by Offset and scaled by Scale.
 */
USTRUCT()
struct CEWORLD_API FCEOverlay
{
	GENERATED_BODY()

	UPROPERTY()
	FString Key;
	UPROPERTY()
	int32 Priority = 0;
	UPROPERTY()
	FLinearColor Tint = FLinearColor::Transparent;
	UPROPERTY()
	FVector2f Offset = FVector2f::ZeroVector;
	UPROPERTY()
	FVector2f Scale = FVector2f(1.f, 1.f);
	/** Its id on the actor (scripts name overlays by it: Overlays.Add returns it); see FCEAppearance::AddOverlay. */
	UPROPERTY()
	int32 Uid = 0;

	friend bool operator==(const FCEOverlay& A, const FCEOverlay& B)
	{
		return A.Key == B.Key && A.Uid == B.Uid && A.Priority == B.Priority && A.Tint.Equals(B.Tint) && A.Offset.Equals(B.Offset) && A.Scale.Equals(B.Scale);
	}
};

/**
 * A face tint layer setting (as NPC_ TETI + TEND): the race's tint option index, its strength (0-1), and its colour, a
 * template colour of the option (Template, its index) or an explicit one (Template -1).
 */
USTRUCT()
struct CEWORLD_API FCETint
{
	GENERATED_BODY()

	UPROPERTY()
	uint16 Index = 0;
	UPROPERTY()
	float Value = 0.f;
	UPROPERTY()
	int16 Template = -1;
	UPROPERTY()
	FColor Color = FColor::White;

	friend bool operator==(const FCETint& A, const FCETint& B)
	{
		return A.Index == B.Index && FMath::IsNearlyEqual(A.Value, B.Value) && A.Template == B.Template && A.Color == B.Color;
	}
};

/**
 * How a character looks: chosen in character creation (later the barber and surgeon), owned by its player,
 * replicated to everyone. Small on purpose: each machine builds the meshes from its own copy of the game data.
 * Forms a machine doesn't have (a mod it lacks) fall back to the race's defaults there.
 */
USTRUCT()
struct CEWORLD_API FCEAppearance
{
	GENERATED_BODY()

	UPROPERTY()
	FCEFormRef Race;
	UPROPERTY()
	bool bFemale = false;
	/** Head, eyes, mouth, hair, beard... (HDPT); each brings its extra parts along. */
	UPROPERTY()
	TArray<FCEFormRef> HeadParts;
	/** Body shape: thin, muscular, fat (adding up to 1). */
	UPROPERTY()
	FVector3f Weights = FVector3f(1.f / 3.f, 1.f / 3.f, 1.f / 3.f);
	/** Worn armour and clothes (ARMO): they replace the skin wherever their slots cover it. */
	UPROPERTY()
	TArray<FCEFormRef> Worn;
	/**
	 * An outfit shown in place of what's worn (an outfit system's look, as Fallout 4 Outfit System gives): when
	 * bShowOutfit, these are drawn instead of Worn, which still counts for everything else. Worn items listed in
	 * OutfitAlwaysShown show anyway (taking their slots first); with bOutfitOverWorn, worn pieces on slots the outfit
	 * leaves free show too.
	 */
	UPROPERTY()
	bool bShowOutfit = false;
	UPROPERTY()
	bool bOutfitOverWorn = false;
	UPROPERTY()
	TArray<FCEFormRef> ShownOutfit;
	UPROPERTY()
	TArray<FCEFormRef> OutfitAlwaysShown;
	/** Parts built on (OMOD, with what they include): a robot's body is these, its race has no skin. */
	UPROPERTY()
	TArray<FCEFormRef> Parts;
	/** Hair colour (CLFM; null: the hair's own). */
	UPROPERTY()
	FCEFormRef HairColor;
	/** The face's texture set (TXST; null: the face part's own). NPCs' FTST. */
	UPROPERTY()
	FCEFormRef FaceTextures;
	/** The NPC whose face the game baked (FaceGen: its tints drawn into a face texture shipped with its plugin); null
	 *  for players, whose tints are drawn live. */
	UPROPERTY()
	FCEFormRef FaceGen;
	/** Face shape: the race's morph presets and sliders that are set (see FRaceInfo::MorphGroups / MorphSliders). */
	UPROPERTY()
	TArray<FCEMorphValue> Morphs;

	/** Face sculpt: the regions that are set (see FFaceRegion). */
	UPROPERTY()
	TArray<FCEFaceRegion> FaceRegions;

	/** Face tint layers that are set (skin tone, makeup, dirt, scars, freckles, face tattoos...), see FRaceTintOption. */
	UPROPERTY()
	TArray<FCETint> Tints;
	/** Skin overlays (LooksMenu format: body tattoos and the like), in the order they were put on. */
	UPROPERTY()
	TArray<FCEOverlay> Overlays;

	const FCEOverlay* FindOverlay(const FString& Key) const { return Overlays.FindByPredicate([&](const FCEOverlay& O) { return O.Key == Key; }); }
	FCEOverlay* FindOverlay(const FString& Key) { return Overlays.FindByPredicate([&](const FCEOverlay& O) { return O.Key == Key; }); }
	FCEOverlay* FindOverlayByUid(int32 Uid) { return Overlays.FindByPredicate([&](const FCEOverlay& O) { return O.Uid == Uid; }); }
	/** Puts an overlay on with a new uid (one above the highest worn); returns the uid. */
	int32 AddOverlay(FCEOverlay Overlay)
	{
		int32 Uid = 0;
		for (const FCEOverlay& O : Overlays) Uid = FMath::Max(Uid, O.Uid);
		Overlay.Uid = Uid + 1;
		Overlays.Add(MoveTemp(Overlay));
		return Uid + 1;
	}

	/** A LooksMenu skin override (FLooksSkin::Key: "<plugin>|<id>"), or empty for the race's own skin. */
	UPROPERTY()
	FString Skin;

	/** Body sliders that are set (LooksMenu body morphs; BodyGen picks them for NPCs). */
	UPROPERTY()
	TArray<FCEBodyMorph> BodyMorphs;

	/** A body slider's value under a keyword (null: character creation's own). */
	float GetBodyMorph(const FString& Name, const FCEFormRef& Keyword = FCEFormRef()) const
	{
		const FCEBodyMorph* M = BodyMorphs.FindByPredicate([&](const FCEBodyMorph& V) { return V.Name == Name && V.Keyword == Keyword; });
		return M ? M->Value : 0.f;
	}
	/** Sets a body slider under a keyword (0 removes it). */
	void SetBodyMorph(const FString& Name, float Value, const FCEFormRef& Keyword = FCEFormRef())
	{
		BodyMorphs.RemoveAll([&](const FCEBodyMorph& V) { return V.Name == Name && V.Keyword == Keyword; });
		if (!FMath::IsNearlyZero(Value)) BodyMorphs.Add({ Name, Value, Keyword });
	}

	/** A tint layer's setting (null if unset). */
	const FCETint* FindTint(uint16 Index) const { return Tints.FindByPredicate([Index](const FCETint& T) { return T.Index == Index; }); }
	/** Sets a tint layer (a value of zero removes it). */
	void SetTint(const FCETint& Tint)
	{
		Tints.RemoveAll([&](const FCETint& T) { return T.Index == Tint.Index; });
		if (Tint.Value > 0.f) Tints.Add(Tint);
	}

	/** A region's setting (zero if unset). */
	FCEFaceRegion GetFaceRegion(uint32 Id) const
	{
		const FCEFaceRegion* R = FaceRegions.FindByPredicate([Id](const FCEFaceRegion& V) { return V.Id == Id; });
		FCEFaceRegion Out;
		Out.Id = Id;
		return R ? *R : Out;
	}
	/** Sets a region (all zero removes it). */
	void SetFaceRegion(const FCEFaceRegion& Value)
	{
		FaceRegions.RemoveAll([&](const FCEFaceRegion& V) { return V.Id == Value.Id; });
		if (!Value.IsZero()) FaceRegions.Add(Value);
	}

	/** The value of a morph key (0 if unset). */
	float GetMorph(uint32 Key) const { const FCEMorphValue* M = Morphs.FindByPredicate([Key](const FCEMorphValue& V) { return V.Key == Key; }); return M ? M->Value : 0.f; }
	/** Sets a morph key (0 removes it). */
	void SetMorph(uint32 Key, float Value)
	{
		Morphs.RemoveAll([Key](const FCEMorphValue& V) { return V.Key == Key; });
		if (!FMath::IsNearlyZero(Value)) Morphs.Add({ Key, Value });
	}

	bool IsSet() const { return !Race.IsNull(); }
	friend bool operator==(const FCEAppearance& A, const FCEAppearance& B)
	{
		return A.Race == B.Race && A.bFemale == B.bFemale && A.HeadParts == B.HeadParts && A.Weights.Equals(B.Weights) && A.Worn == B.Worn && A.Parts == B.Parts
			&& A.HairColor == B.HairColor && A.FaceTextures == B.FaceTextures && A.FaceGen == B.FaceGen && A.Morphs == B.Morphs && A.FaceRegions == B.FaceRegions && A.Tints == B.Tints && A.Overlays == B.Overlays
			&& A.BodyMorphs == B.BodyMorphs && A.Skin == B.Skin && A.bShowOutfit == B.bShowOutfit && A.bOutfitOverWorn == B.bOutfitOverWorn
			&& A.ShownOutfit == B.ShownOutfit && A.OutfitAlwaysShown == B.OutfitAlwaysShown;
	}
};

/**
 * A face tint layer to draw onto the face texture: a grey mask coloured by Color, or a detail texture ("_d") with its
 * own colour and alpha, times Color; blended by Amount with Blend (ETintBlend). Colours are as stored (sRGB, 0-1).
 */
struct CEWORLD_API FCETintLayer
{
	FString Texture;
	bool bDetail = false;
	FLinearColor Color = FLinearColor::White;
	float Amount = 1.f;
	uint8 Blend = 0;
};

/** A skin overlay to draw: its material (.bgem), the biped slot (minus 30) whose skin it lies on, and its settings. */
struct CEWORLD_API FCEOverlayDraw
{
	FString Material;
	int32 Slot = 3;
	FLinearColor Tint = FLinearColor::Transparent;
	FVector2f Offset = FVector2f::ZeroVector;
	FVector2f Scale = FVector2f(1.f, 1.f);
};

/** Textures standing in for a model's own (from a texture set), data paths; empty keeps the model's. */
struct CEWORLD_API FCETextureSwap
{
	FString Diffuse;
	FString Normal;
	FString SmoothSpec;
	bool IsEmpty() const { return Diffuse.IsEmpty() && Normal.IsEmpty() && SmoothSpec.IsEmpty(); }
};

/** What an appearance draws: a skeleton, the body models (naked skin), and the head models. Mesh data paths. */
struct CEWORLD_API FCEActorLook
{
	FString Skeleton;
	/** The race flies (held up off the ground). */
	bool bFlies = false;
	TArray<FString> Body;
	/** Parallel to Body: the biped slots each covers (bit n = slot 30 + n). */
	TArray<uint32> BodySlots;
	/** Parallel to Body: the skin textures for its skin materials (the addon's skin texture set), or empty. */
	TArray<FCETextureSwap> BodySkinTextures;
	/** First person (players): the arms and what's worn on them as the game shows them in first person (addons' first-person
	 *  models, on the first-person skeleton), with their skin textures. */
	TArray<FString> FirstPersonBody;
	TArray<FCETextureSwap> FirstPersonSkinTextures;
	/** Parallel to FirstPersonBody: the biped slots each covers (as BodySlots; overlays on the first-person arms). */
	TArray<uint32> FirstPersonSlots;
	/** Art objects what's worn shows on the body (armour addons' ONAM: Mr. Handy's thruster flame): their models, hung
	 *  from the skeleton's nodes their AttachT names. */
	TArray<FString> ArtObjects;
	/** Face tint layers, in drawing order, onto the head's face texture (its "facegen" material). Empty: the face as is. */
	TArray<FCETintLayer> FaceTint;
	/** The face texture is the NPC's baked one (FaceGen), tints included. */
	bool bFaceBaked = false;
	/** Skin tone for the rest of the skin (materials with the skin tint flag): sRGB colour, A = strength (0: none). */
	FLinearColor SkinTone = FLinearColor::Transparent;
	/** Skin overlays, in drawing order (lowest priority first). */
	TArray<FCEOverlayDraw> Overlays;
	TArray<FString> Head;
	/** Parallel to Head: takes the hair colour (hair, beards, brows and their extra parts). */
	TArray<bool> HeadIsHair;
	/** Parallel to Head: the textures for its skin materials (the part's texture set; the face's from a skin override). */
	TArray<FCETextureSwap> HeadTextures;
	/** Hair colour: the gradient texture and its row (0-1); no texture for the hair's own colour. */
	FString HairLut;
	float HairRow = 0.f;
	/** Parallel to Head: the part's character creation morph file (.tri, data path), or empty. */
	TArray<FString> HeadMorphFiles;
	/** Parallel to Head: the part's expression morph file (.tri, data path: the Mfg morphs faces move by), or empty. */
	TArray<FString> HeadExpressionFiles;
	/** Face shape: morph names and weights, applied from each head part's morph file (the ones it has). */
	TArray<TPair<FString, float>> FaceMorphs;
	/** Body sliders: morph names and weights, applied to body and clothes models that have a body morph file. */
	TArray<TPair<FString, float>> BodyMorphs;
	/**
	 * Face sculpt: per face bone, an offset on top of the animated pose (Unreal units: translation in cm, rotation,
	 * scale added to 1). Needs the face-bones skeleton and head parts (the "_faceBones.nif" variants), which the look
	 * uses when the race has a regions file and they exist.
	 */
	TArray<TPair<FName, FTransform3f>> FaceBones;
	/** The race's own skeleton, which animations and behaviours are made for (Skeleton may be its face-bones variant). */
	FString AnimationSkeleton;
	/** Body shape: scale per bone (the race's "_skin" bones), applied on top of the animated pose. */
	TArray<TPair<FName, FVector3f>> BoneScales;
};

namespace CEWorld
{
	/** Face expression ("Mfg") morphs: how many there are, and each id's morph in the heads' expression .tri files. */
	constexpr int32 NumMfgMorphs = 50;
	/** The expression morph an Mfg id moves (LL_FourPlay's Mfg natives, NAF/AAF morph sets), NAME_None if out of range. */
	CEWORLD_API FName MfgMorphName(int32 Id);
	/**
	 * The NPC_ that gives an actor base (an NPC_ or a leveled list of them, LVLN) one of its parts (FNpcInfo::Use*
	 * flag; 0 for the base itself): leveled lists pick an entry (by Seed, at level 1), templates are followed. Null if
	 * nothing resolves.
	 */
	CEWORLD_API FFormKey ResolveNpc(const FCEGameData& Data, const FFormKey& Base, uint16 Part, uint32 Seed, int32 Level = 1);
	/**
	 * An actor base's look (the player's default before character creation is the Player NPC_): race, sex, face and
	 * body from its traits template if it uses one; it wears its default outfit (from its inventory template). Seed picks from leveled lists, so a placed actor looks the same
	 * every time.
	 */
	/** An outfit's (OTFT) armour, leveled entries picked by Seed. */
	CEWORLD_API TArray<FFormKey> OutfitItems(const FCEGameData& Data, const FFormKey& Outfit, uint32 Seed = 0, int32 Level = 0);
	CEWORLD_API FCEAppearance AppearanceOf(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed = 0, int32 Level = 1);
	/**
	 * The race the body is built on: a power armour frame's wearer stands in the frame (PowerArmorRace: its skeleton,
	 * behaviour and first-person rig), keeping their own race for everything else; otherwise the actor's race.
	 */
	CEWORLD_API FFormKey BodyRaceOf(const FCEGameData& Data, const FCEAppearance& Appearance);
	/** Whether an item is power armour (keyword ArmorTypePower: a frame or a piece). */
	CEWORLD_API bool IsPowerArmorItem(const FCEGameData& Data, const FFormKey& Item);
	/** Whether a furniture base is a power armour frame standing in the world (keyword FurnitureTypePowerArmor). */
	CEWORLD_API bool IsPowerArmorFurniture(const FCEGameData& Data, const FFormKey& Furniture);
	/** Whether an item is a power armour frame (keyword isPowerArmorFrame). */
	CEWORLD_API bool IsPowerArmorFrame(const FCEGameData& Data, const FFormKey& Item);
	/** The models an appearance draws. False (and OutError) if its race can't be read. */
	CEWORLD_API bool ResolveLook(const FCEGameData& Data, const FCEAppearance& Appearance, FCEActorLook& Out, FString& OutError);
	/** A skeleton's face-bones variant ("..._female_facebones.nif", else "..._facebones.nif"; data path), empty if
	 *  the data has none. What face sculpting poses (ResolveLook uses it once a face is sculpted). */
	CEWORLD_API FString FaceBonesSkeleton(const FCEGameData& Data, const FString& Skeleton, bool bFemale);
}
