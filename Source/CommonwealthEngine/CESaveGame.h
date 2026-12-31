// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEInventory.h"
#include "CEProgression.h"
#include "CEGameModifiers.h"

/**
 * Saved games (the host's): where everyone is, the time and weather, each player's character (by player name, so
 * friends get theirs back when they rejoin), the characters around them, and the scripts' whole state.
 *
 * Files: Saved/SaveGames/Commonwealth/<slot>.cesave. A header (what the load menu shows) followed by the body; the
 * load order is kept so a save from a different set of mods can say so.
 */
struct FCESavedCharacter
{
	/** Players: their name. NPCs: empty. */
	FString Name;
	/** NPCs: their placed reference. */
	FFormKey Reference;
	/** Unreal space: feet, facing (players: their view). */
	FVector Location = FVector::ZeroVector;
	FRotator Rotation = FRotator::ZeroRotator;
	bool bHasAppearance = false;
	FCEAppearance Appearance;
	TArray<FCEInventoryItem> Inventory;
	FFormKey Weapon;
	bool bWeaponDrawn = false;
	float Health = 0.f;
	float HealthMax = 0.f;
	/** Players: S.P.E.C.I.A.L. (empty: not chosen), level, experience and perks (from version 2). */
	TArray<uint8> Special;
	FCEProgression Progression;
	/** Players: the Pip-Boy isn't on the arm yet (from version 3). */
	bool bPipboyHidden = false;
	/** Players: names they gave things they carry (from version 8). */
	TArray<FCEGivenName> ItemNames;
	/** NPCs: the carried items that are their outfit (from version 9). */
	TArray<FFormKey> OutfitPieces;
	/** Players: notes read and marked (from version 10). */
	TArray<FFormKey> ReadNotes, MarkedNotes;
	/** Players: favourites by slot, null where empty (from version 13). */
	TArray<FFormKey> Favorites;
	/** Players: mods fitted at workbenches (from version 11). */
	TArray<FCEItemMods> CraftedMods;
	/**
	 * Not saved: whether a restore puts it back where it was. Players are; NPCs as CEPlacedActors::KeepsPlace and
	 * KeepsSavedPlace say (the others go back to their placements, or where scripts moved them).
	 */
	bool bKeepPlace = true;
	/** Not saved: where scripts had it when this was remembered (game position), to tell if one has moved it since. */
	TOptional<FVector3f> MovedWas;
	void Serialize(FArchive& Ar, uint32 Version);
};

struct FCESaveHeader
{
	/** The file's name without extension. */
	FString Slot;
	FString PlayerName;
	/** Where (the cell's or worldspace's name). */
	FString Location;
	FDateTime SavedAt;
	float GameHour = 0.f;
	TArray<FString> Plugins;
	bool bAutosave = false;
	/** "Quicksave", "Autosave" or the player's name. */
	FString Describe() const;
};

/** An encounter zone's level (FCELeveling). */
struct FCESavedZone
{
	FFormKey Zone;
	int32 Level = 1;
	float LastHour = 0.f;
};

/** The sequence scripts last played on an object, and how many seconds before the save it started. */
struct FCESavedAnimation
{
	FFormKey Reference;
	FString Sequence;
	double Elapsed = 0.0;
};

struct FCESaveGame
{
	FCESaveHeader Header;
	bool bExterior = false;
	/** The interior cell, or the worldspace when outside. */
	FFormKey Place;
	float Hour = 10.f;
	float TimeScale = 20.f;
	FFormKey Weather;
	/** The world weather setting (ECEWorldWeather); saves before version 4 have none (the player's setting then). */
	TOptional<uint8> WorldWeather;
	/** Encounter zones' levels (version 5). */
	TArray<FCESavedZone> ZoneLevels;
	/** Reinforcements still about (version 6): they go once no player is near. */
	TArray<FFormKey> Reinforcements;
	/** Doors and lids opened or shut, as they were left (version 7). */
	TArray<TPair<FFormKey, bool>> Doors;
	/** The sequence scripts last played on each object (Vault 111's gear door rolled open, the Pip-Boy taken off the
	 *  skeleton) and how many seconds before the save it started (version 14). */
	TArray<FCESavedAnimation> Animations;
	/** The rules the game was started with (version 12; older saves: the weather above, the rest the next new game's). */
	TOptional<FCEGameModifiers> Modifiers;
	TArray<FCESavedCharacter> Players;
	TArray<FCESavedCharacter> Npcs;
	/** UCEScriptSubsystem::SaveState. */
	TArray<uint8> Scripts;

	bool Write(FString& OutError) const;
	/** Reads a slot (just the header when bHeaderOnly). */
	bool Read(const FString& Slot, bool bHeaderOnly, FString& OutError);
};

namespace CESave
{
	FString Directory();
	FString PathOf(const FString& Slot);
	/** Every save, newest first (kept briefly: the menus ask every frame). */
	TArray<FCESaveHeader> List();
	/** Drops the kept list (a save was written). */
	void Forget();
	/** A slot name from what a player typed (letters, digits, spaces, - and _). */
	FString CleanSlot(const FString& Name);
}
