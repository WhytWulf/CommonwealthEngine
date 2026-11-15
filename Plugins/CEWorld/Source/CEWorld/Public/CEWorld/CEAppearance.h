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
	/** Hair colour (CLFM; null: the hair's own). */
	UPROPERTY()
	FCEFormRef HairColor;
	/** Face shape: the race's morph presets and sliders that are set (see FRaceInfo::MorphGroups / MorphSliders). */
	UPROPERTY()
	TArray<FCEMorphValue> Morphs;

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
		return A.Race == B.Race && A.bFemale == B.bFemale && A.HeadParts == B.HeadParts && A.Weights.Equals(B.Weights) && A.Worn == B.Worn
			&& A.HairColor == B.HairColor && A.Morphs == B.Morphs;
	}
};

/** What an appearance draws: a skeleton, the body models (naked skin), and the head models. Mesh data paths. */
struct CEWORLD_API FCEActorLook
{
	FString Skeleton;
	TArray<FString> Body;
	TArray<FString> Head;
	/** Parallel to Head: takes the hair colour (hair, beards, brows and their extra parts). */
	TArray<bool> HeadIsHair;
	/** Hair colour: the gradient texture and its row (0-1); no texture for the hair's own colour. */
	FString HairLut;
	float HairRow = 0.f;
	/** Parallel to Head: the part's character creation morph file (.tri, data path), or empty. */
	TArray<FString> HeadMorphFiles;
	/** Face shape: morph names and weights, applied from each head part's morph file (the ones it has). */
	TArray<TPair<FString, float>> FaceMorphs;
	/** Body shape: scale per bone (the race's "_skin" bones), applied on top of the animated pose. */
	TArray<TPair<FName, FVector3f>> BoneScales;
};

namespace CEWorld
{
	/**
	 * The NPC_ that gives an actor base (an NPC_ or a leveled list of them, LVLN) one of its parts (FNpcInfo::Use*
	 * flag; 0 for the base itself): leveled lists pick an entry (by Seed, at level 1), templates are followed. Null if
	 * nothing resolves.
	 */
	CEWORLD_API FFormKey ResolveNpc(const FCEGameData& Data, const FFormKey& Base, uint16 Part, uint32 Seed);
	/**
	 * An actor base's look (the player's default before character creation is the Player NPC_): race, sex, face and
	 * body from its traits template if it uses one; it wears its default outfit (from its inventory template). Seed picks from leveled lists, so a placed actor looks the same
	 * every time.
	 */
	CEWORLD_API FCEAppearance AppearanceOf(const FCEGameData& Data, const FFormKey& Npc, uint32 Seed = 0);
	/** The models an appearance draws. False (and OutError) if its race can't be read. */
	CEWORLD_API bool ResolveLook(const FCEGameData& Data, const FCEAppearance& Appearance, FCEActorLook& Out, FString& OutError);
}
