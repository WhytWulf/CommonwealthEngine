// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Reads a Mod Organizer 2 instance (portable or global) so tools and tests can
 * see the same Data folder the game would see under MO2, without launching
 * through MO2. In normal play MO2's virtual file system does this for us.
 *
 * Priority (highest first): overwrite, enabled mods from the top of
 * modlist.txt down, then the game's own Data folder.
 */
struct CEDATA_API FMo2Instance
{
	FString InstanceDir;
	FString ProfileName;
	FString ProfileDir;
	FString GameDir;
	FString ModsDir;
	FString OverwriteDir;
	/** Enabled mod folder names, highest priority first. */
	TArray<FString> EnabledMods;
	/** The load order (plugins.txt): the profile's, or for a plain install the game's own in %LOCALAPPDATA%. */
	FString PluginsTxtPath;

	/**
	 * Loads an instance. ProfileOverride may be empty to use the instance's
	 * selected profile. Paths come from ModOrganizer.ini (base_directory,
	 * mod_directory, overwrite_directory, profiles_directory, gamePath).
	 */
	static bool Load(const FString& InstanceDir, const FString& ProfileOverride, FMo2Instance& Out, FString& OutError);

	/**
	 * A game installed without a mod manager (or with one that deploys into Data, as Vortex does): no mods, the Data
	 * folder as it is, the load order from %LOCALAPPDATA%/Fallout4/plugins.txt and the ini files from
	 * Documents/My Games/Fallout4 (ProfileDir). GameDir is the folder with Data in it.
	 */
	static bool LoadPlainGame(const FString& GameDir, FMo2Instance& Out, FString& OutError);

	/** Where Fallout 4 is installed (Steam's or GOG's registry entry, else Steam's default folder); empty if not found. */
	static FString FindInstalledGame();

	FString GameDataDir() const;

	/** Active plugins from the profile's plugins.txt, in order. */
	TArray<FString> ReadActivePlugins() const;

	/** Creation Club plugins listed in the game's Fallout4.ccc (present or not). */
	TArray<FString> ReadCccPlugins() const;

	/**
	 * Winning full path for every file directly in the Data root (plugins,
	 * archives), keyed by lower-case file name.
	 */
	TMap<FString, FString> BuildDataRootIndex() const;

	/**
	 * Winning full path for every file anywhere under Data (all folders), keyed
	 * by normalised data path ("meshes/foo.nif"). Walks every enabled mod, so
	 * it can take a while on large setups.
	 */
	TMap<FString, FString> BuildDataIndex() const;

	/** MO2 writes paths in ini files as @ByteArray(...) with doubled backslashes. */
	static FString UnwrapIniValue(const FString& Value);
};
