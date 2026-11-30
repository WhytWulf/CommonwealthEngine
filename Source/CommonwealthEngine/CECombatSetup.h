// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/CombatRecords.h"

/** An NPC's (or player's) combat side, read from its records once (ACECharacter::LoadCombat). */
struct FCECombatSetup
{
	uint8 Aggression = 0;
	/** 0 cowardly (keeps away from any fight), 1 cautious (runs when hurt), 2 average, 3 brave, 4 foolhardy. */
	uint8 Confidence = 2;
	/** 0 helps nobody, 1 helps allies, 2 helps friends and allies (fights whoever is fighting them). */
	uint8 Assistance = 0;
	bool bAggroRadius = false;
	/** Cm: within this it attacks those it doesn't like, whatever its aggression (0: no aggro radius). */
	double AggroRadius = 0.0;
	/** Its factions and each one's reactions. */
	TArray<FFactionInfo> Factions;
	/** CRIF: where crimes it sees are reported. */
	FFormKey CrimeFaction;
	TArray<FActorAttack> Attacks;
	FFormKey UnarmedWeapon;
	float UnarmedDamage = 2.f;
	float BaseHealth = 50.f;
	/** Its actor values (PRPS: its own, then its race's): S.P.E.C.I.A.L., resistances, damage multipliers. */
	TArray<TPair<FFormKey, float>> Values;
	/** NPCs' perks (PRKR, from the template giving its spell list): creatures' and raiders' damage perks. */
	TSet<FFormKey> Perks;
	/** Its race's body parts (BPTD): where hits land, their multipliers and limbs. */
	TArray<FBodyPartInfo> BodyParts;
	FString EditorId;
};
