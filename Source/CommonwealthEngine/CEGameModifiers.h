// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEGameModifiers.generated.h"

/**
 * The rules a game is started with, chosen on the New Game screen (single player, or hosting): the world's weather,
 * level scaling and the like. A game keeps them for good (saved with it); in multiplayer they're the host's, and
 * everyone's machine sees them (the game state replicates them). The choices are remembered for the next new game.
 *
 * To add one: a field here (with its default), a row in FCEFrontEnd::BuildNewGame, its ini key in FCESettings and a
 * line in FCESaveGame (with a save version) - then read it through FCEGameModifiers::Of(World).
 */
USTRUCT()
struct FCEGameModifiers
{
	GENERATED_BODY()

	/** The world's weather (ECEWorldWeather: 0 the climate's, 1 winter, 2 fog gloom, 3 storms, 4 sand). */
	UPROPERTY()
	uint8 WorldWeather = 0;
	/** The level enemies and loot scale to: 0 the host's, 1 the highest player's, 2 the average. */
	UPROPERTY()
	uint8 LevelsFrom = 0;
	/** Encounter zones take the players' level again on every visit (else: locked from the first, as the game does). */
	UPROPERTY()
	bool bZoneLevelsFollow = false;
	/** Props that leave no hole when gone (furniture, set dressing, clutter) break apart. */
	UPROPERTY()
	bool bBreakableProps = true;
	/** Enemies grow tougher, call reinforcements and coordinate more with more players near. */
	UPROPERTY()
	bool bPartyScaling = true;
	/** Creatures and feral ghouls stalk unseen (a shimmer) before they strike; players with high Perception spot them. */
	UPROPERTY()
	bool bCreatureAmbush = true;

	/** The modifiers of the game World is playing (its game state's), else those the next new game starts with. */
	static const FCEGameModifiers& Of(const UWorld* World);
	/** What a new game starts with: the remembered choices, then the command line's (-CEWorldWeather=). */
	static FCEGameModifiers ForNewGame();
	/** "Weather Winter Wonderland, levels from the host, ..." for the log. */
	FString Describe() const;
};
