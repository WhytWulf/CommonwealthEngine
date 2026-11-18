// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CEAppearance.h"
#include "CEProgression.generated.h"

/** A player's experience, level and perks (CECharacterProgression.cpp): the server's, replicated to its owner. */
USTRUCT()
struct FCEProgression
{
	GENERATED_BODY()
	UPROPERTY()
	int32 Level = 1;
	UPROPERTY()
	float XP = 0.f;
	/** Points to spend on perks (or S.P.E.C.I.A.L.): one a level. */
	UPROPERTY()
	int32 PerkPoints = 0;
	/** Every perk rank held (each rank is a record of its own: Locksmith01, Locksmith02...). */
	UPROPERTY()
	TArray<FCEFormRef> Perks;
	/** The player's own base perks (the Player NPC_'s PRKR) have been given. */
	UPROPERTY()
	bool bSeeded = false;
};
