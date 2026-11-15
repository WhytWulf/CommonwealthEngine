// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/ActorRecords.h"

class FCEGameData;
struct FCEAppearance;

/** Which behaviour files and animation folders an actor runs (from its race's behaviour project and subgraph data). */
struct CEWORLD_API FCEActorBehavior
{
	/** Behaviour project (data path, "meshes/actors/character/raiderproject.hkx") and its folder ("meshes/actors/character/"). */
	FString Project;
	FString ProjectFolder;
	/** The subgraph the root graph swaps in (data path), and where its clips are looked up first (data paths ending in "/"). */
	FString Subgraph;
	TArray<FString> AnimationFolders;
};

namespace CEWorld
{
	/**
	 * The behaviour for an appearance's race and sex: its project, and of the race's subgraphs (its template race's, plus
	 * its additive race's) the one for Role and perspective whose actor keywords the actor all has and whose target
	 * keywords the target (the equipped weapon, the furniture) all has, most keywords winning. Keywords are editor ids.
	 */
	CEWORLD_API bool ResolveBehavior(const FCEGameData& Data, const FCEAppearance& Appearance, const TArray<FString>& ActorKeywords,
		const TArray<FString>& TargetKeywords, FRaceSubgraph::ERole Role, bool bFirstPerson, FCEActorBehavior& Out, FString& OutError);

	/**
	 * The data path of a clip a behaviour graph names ("Animations\\\\1HM\\\\WalkForward.hkt"): the first folder holding a file
	 * of that name (as .hkx), else the name as written, relative to the project folder. Empty if neither exists.
	 */
	/**
	 * The files an idle's animation (FIdleInfo::AnimationFile, a data path) can be: "$(subgraph)" is each of the running
	 * subgraph's animation folders in turn (the first with a match wins) and "*" any run of characters; the game plays
	 * one of them. Find lists data paths by prefix and suffix (FDataVfs::FindPaths). Sorted; empty if none exist.
	 */
	CEWORLD_API TArray<FString> ResolveIdleAnimation(const FString& AnimationFile, const TArray<FString>& SubgraphFolders,
		TFunctionRef<TArray<FString>(const FString& Prefix, const FString& Suffix)> Find, TFunctionRef<bool(const FString&)> Exists);

	CEWORLD_API FString ResolveClip(const FString& ClipName, const FString& ProjectFolder, const TArray<FString>& Folders,
		TFunctionRef<bool(const FString&)> Exists);
}
