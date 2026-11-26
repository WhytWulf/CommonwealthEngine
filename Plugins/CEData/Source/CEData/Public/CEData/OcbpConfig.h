// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * A body physics config in OCBP's form (F4SE/Plugins/ocbp.ini, as modlists ship their presets): which bones get a
 * spring ([Attach], or [Attach.A] when the actor wears armour), each bone's settings section (stiffness, damping,
 * maxoffsetX..., linearX..., rotationalX..., cogOffsetX...), per-bone overrides ([Override:Bone], [Override.A:Bone]),
 * and who they apply to ([Whitelist] Bone=Race:female,Race2...). Read as data: values by name, as written.
 */
struct CEDATA_API FOcbpConfig
{
	bool bPlayerOnly = false;
	bool bNpcOnly = false;
	bool bDetectArmor = false;
	bool bUseWhitelist = false;
	bool bFemaleOnly = false;
	bool bMaleOnly = false;
	/** Bone -> settings section, in file order. */
	TArray<TPair<FString, FString>> Attach;
	TArray<TPair<FString, FString>> AttachArmored;
	/** Bone (lower case) -> (race editor id in lower case, sex: -1 either, 0 male, 1 female). */
	TMap<FString, TArray<TPair<FString, int8>>> Whitelist;
	/** Section (lower case) -> setting (lower case) -> value. */
	TMap<FString, TMap<FString, float>> Sections;
	/** Bone (lower case) -> settings replaced for that bone. */
	TMap<FString, TMap<FString, float>> Overrides;
	TMap<FString, TMap<FString, float>> OverridesArmored;

	/** Whether the config applies to an actor at all (player / NPC only, one sex only). */
	bool AppliesTo(bool bPlayer, bool bFemale) const;
	/**
	 * The bones that spring on an actor, each with its settings (section, then the bone's overrides): those of
	 * [Attach.A] if the config tells armour apart and the actor wears some, else [Attach]; whitelisted bones only for
	 * their races and sexes. Empty if the config doesn't apply.
	 */
	TArray<TPair<FString, TMap<FString, float>>> BonesFor(const FString& RaceEditorId, bool bFemale, bool bArmored, bool bPlayer) const;
};

namespace CEData
{
	CEDATA_API FOcbpConfig ReadOcbpConfig(const FString& Ini);
}
