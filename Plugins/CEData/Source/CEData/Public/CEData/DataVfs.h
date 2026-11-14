// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class FBa2Archive;

/**
 * The game's view of the Data folder: loose files plus mounted BA2 archives.
 *
 * Resolution rules (matching the original game):
 *  - A loose file in the Data folder always wins over any archive.
 *  - Between archives, the one mounted later wins.
 *
 * Under Mod Organizer 2 the loose root is simply the game's Data folder; MO2's
 * virtual file system makes the merged mod folders appear there.
 *
 * Thread safety: mount everything first (single thread); after that, Exists,
 * Locate and ReadFile may be called from any thread.
 */
class CEDATA_API FDataVfs
{
public:
	/** Where a path was resolved from. */
	struct FLocation
	{
		bool bLoose = false;
		/** Archive file path, or the loose file path when bLoose. */
		FString Source;
	};

	FDataVfs();
	FDataVfs(const FDataVfs&) = delete;
	FDataVfs& operator=(const FDataVfs&) = delete;
	~FDataVfs();

	/** Sets the folder searched for loose files. Empty = no loose files. */
	void SetLooseRoot(const FString& DataFolder);

	/**
	 * Alternative to a loose root: an explicit map of normalised data path ->
	 * full file path (e.g. merged from MO2 mod folders). Takes precedence over
	 * the loose root.
	 */
	void SetLooseIndex(TMap<FString, FString> NormalizedToFullPath);

	/** Mounts an archive above all previously mounted ones. */
	bool MountArchive(const FString& ArchivePath, FString& OutError);

	int32 NumArchives() const { return Archives.Num(); }

	bool Exists(FStringView Path) const;
	/**
	 * Every path the VFS can read (archives and the loose index; not a loose root's folder tree) that starts with
	 * Prefix and ends with Suffix (normalised spelling, e.g. "meshes/actors/", ".hkx"), sorted.
	 */
	TArray<FString> FindPaths(FStringView Prefix, FStringView Suffix) const;
	bool Locate(FStringView Path, FLocation& OutLocation) const;

	/**
	 * Reads a file's bytes. Textures from texture archives come back as a
	 * complete .dds file, so callers see the same bytes as a loose file.
	 */
	bool ReadFile(FStringView Path, TArray64<uint8>& OutData, FString& OutError) const;

private:
	struct FArchiveRef
	{
		int32 Archive = INDEX_NONE;
		int32 Entry = INDEX_NONE;
	};

	FString LoosePathFor(const FString& NormalizedPath) const;

	FString LooseRoot;
	TMap<FString, FString> LooseIndex;
	TArray<TUniquePtr<FBa2Archive>> Archives;
	/** Winning archive entry per normalised path. */
	TMap<FString, FArchiveRef> Index;
};
