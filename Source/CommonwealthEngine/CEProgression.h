// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEWorld/CEAppearance.h"
#include "CEProgression.generated.h"

/** A player's standing with a crime faction (CECharacterCrime.cpp). */
USTRUCT()
struct FCECrimeRecord
{
	GENERATED_BODY()
	UPROPERTY()
	FCEFormRef Faction;
	UPROPERTY()
	int32 GoldNonViolent = 0;
	UPROPERTY()
	int32 GoldViolent = 0;
	/** Its members attack the player on sight. */
	UPROPERTY()
	bool bEnemy = false;
	/** The game day (GameDaysPassed) it lets the player off (0: not until scripts say so). */
	UPROPERTY()
	float ForgiveDay = 0.f;
};

/** Things the player carries that were stolen, and from whom. */
USTRUCT()
struct FCEStolenItem
{
	GENERATED_BODY()
	UPROPERTY()
	FCEFormRef Item;
	UPROPERTY()
	FCEFormRef Owner;
	UPROPERTY()
	int32 Count = 0;
};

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
	/** Crimes seen, by crime faction. */
	UPROPERTY()
	TArray<FCECrimeRecord> Crimes;
	UPROPERTY()
	TArray<FCEStolenItem> Stolen;
};
