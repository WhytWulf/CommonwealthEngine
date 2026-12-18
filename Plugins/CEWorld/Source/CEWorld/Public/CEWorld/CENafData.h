// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

class FCEGameData;

/**
 * Native Animation Framework (NAF, an F4SE plugin) scene data, read by the engine from the load order's Data/NAF/*.xml
 * files (each names its kind with dataSet="..."): animations (one clip per actor), animation groups (stages),
 * positions (what a scene plays, its tags and furniture), position trees, races (each skeleton's start/stop events),
 * furniture groups and equipment sets. Written from those data files and NAF's script declarations only.
 */
namespace CENaf
{
	/** One actor's part of an animation. */
	struct FSlot
	{
		/** The clip (under Meshes/, as written: "Actors\Character\Animations\...hkx"). */
		FString File;
		/** "F", "M" or empty (anyone). */
		FString Gender;
		/** NAF's skeleton name ("Human", "Deathclaw"...). */
		FString Skeleton = TEXT("Human");
		FString StartEquipmentSet, StopEquipmentSet;
		TArray<FString> Actions;
	};

	struct FAnimation
	{
		FString Id;
		TArray<FSlot> Slots;
		/** Per slot: x, y, z (game units) and a turn (degrees) from the scene's place. */
		TArray<FVector4f> Offsets;
	};

	struct FStage
	{
		FString Animation;
		float Weight = 1.f;
		/** Plays of its clip before the next stage (0: one, as NAF counts the unset). */
		int32 Loops = 0;
	};

	struct FAnimationGroup
	{
		FString Id;
		bool bSequential = true;
		TArray<FStage> Stages;
	};

	struct FBranch
	{
		FString Id;
		FString Position;
		/** Seconds before it moves on by itself (0: it waits to be chosen). */
		float Time = 0.f;
		int32 Parent = INDEX_NONE;
		TArray<int32> Children;
	};

	struct FTree
	{
		FString Id;
		bool bStrictExiting = false;
		/** Branches in file order; the first top-level one is where the tree starts. */
		TArray<FBranch> Branches;
	};

	struct FPosition
	{
		FString Id;
		/** One of these: a single animation, a group of stages, or a tree of positions. */
		FString Animation, AnimationGroup, Tree;
		TArray<FString> Tags;
		/** The furniture group it's played on (empty: anywhere). */
		FString Location;
		bool bHidden = false;
		FString StartMorphSet, StopMorphSet, StartEquipmentSet, StopEquipmentSet;
		/** Per slot, added to the animation's. */
		TArray<FVector4f> Offsets;
	};

	struct FRace
	{
		FFormKey Race;
		FString Skeleton;
		/** The graph event that starts a dynamic animation on it (dyn_ActivationLoop for humans) and the one that ends it. */
		FString StartEvent, StopEvent, Graph;
		bool bRequiresReset = false;
	};

	struct FFurnitureGroup
	{
		FString Id;
		TArray<FFormKey> Forms;
	};

	/** An equipment set's rule: who it's for and what it does to them. */
	struct FEquipmentRule
	{
		/** -1 anyone, 0 males, 1 females. */
		int32 Female = -1;
		FString Skeleton;
		TArray<int32> UnEquipSlots;
		TArray<int32> ReEquipSlots;
		bool bReEquipAll = false;
		TArray<FFormKey> Add, Remove;
	};

	struct FEquipmentSet
	{
		FString Id;
		TArray<FEquipmentRule> Rules;
	};

	/** An action (actionData): what an actor's slot in an animation does to them while it plays. */
	struct FAction
	{
		FString Id;
		/** A face expression (mfgSetData) and equipment sets, for the actor itself ("self"). */
		FString MfgSet, StartEquipmentSet, StopEquipmentSet;
	};

	/** A face expression (mfgSetData): Mfg morph ids (CEWorld::MfgMorphName) and intensities 0-100. */
	struct FMfgSet
	{
		FString Id;
		TArray<TPair<int32, uint8>> Settings;
	};

	/** Who a scene is for, as position matching sees them. */
	struct FActorTraits
	{
		bool bFemale = false;
		FString Skeleton = TEXT("Human");
	};

	/** What a scene asks for (NAF's SceneSettings). */
	struct FQuery
	{
		/** A position by name; empty: any that fits. */
		FString Position;
		/** Comma separated: any of IncludeTags, none of ExcludeTags, all of RequireTags. */
		FString IncludeTags, ExcludeTags, RequireTags;
		/** The furniture base it's played on (null: none, so only positions without one). */
		FFormKey Furniture;
	};

	struct CEWORLD_API FData
	{
		TMap<FString, FAnimation> Animations;
		TMap<FString, FAnimationGroup> Groups;
		TMap<FString, FTree> Trees;
		TMap<FString, FPosition> Positions;
		TMap<FFormKey, FRace> Races;
		TMap<FString, FFurnitureGroup> Furniture;
		TMap<FString, FEquipmentSet> EquipmentSets;
		TMap<FString, FAction> Actions;
		TMap<FString, FMfgSet> MfgSets;
		/** The expression a slot's actions give its actor (its first action with one), or null. */
		const FMfgSet* SlotFace(const FSlot& Slot) const;
		/** Keywords that keep a worn item on (protected equipment). */
		TArray<FFormKey> ProtectedKeywords;
		/** Files read. */
		int32 Files = 0;

		/** Reads one file's text (any data set) into this; later files override earlier entries by id. */
		void AddFile(const FString& Text, const FString& Name);
		/** The skeleton of a race (NAF's race data; "Human" for races neither it nor InferRaces gave one; empty for a race
		 *  InferRaces found no skeleton for, so no slot fits it). */
		FString SkeletonOf(const FFormKey& Race) const;
		/** Races without a skeleton named for them in the data that couldn't be given one (creature races only). */
		TSet<FFormKey> NoSkeleton;
		/**
		 * Gives the load order's races the race data doesn't list one: a race with the same skeleton model as a listed race
		 * takes that race's entry (Fallout4.esm's raider dogs share the dogs' skeleton), else one whose skeleton is under
		 * Actors\Character\ is "Human", else (a creature no data was written for) it gets none. Models as the RACE records
		 * store them (ANAM, male's or else female's). Returns the races given a listed race's entry.
		 */
		int32 InferRaces(TConstArrayView<TPair<FFormKey, FString>> RaceSkeletons);
		/** The animation a position starts with (its own, its group's first stage, its tree's first branch's). */
		const FAnimation* FirstAnimation(const FPosition& Position) const;
		/**
		 * The positions the actors can play, each with the order of actors for its slots (Order[slot] = index into
		 * Actors), sorted by id. A named position is only checked for fitting (gender is relaxed when strict
		 * matching finds no order). Hidden positions are left out of an unnamed search.
		 */
		struct FMatch { const FPosition* Position = nullptr; TArray<int32> Order; };
		TArray<FMatch> FindPositions(TConstArrayView<FActorTraits> Actors, const FQuery& Query) const;
		/** A slot order that fits the actors to the animation, or false. */
		static bool FitActors(const FAnimation& Animation, TConstArrayView<FActorTraits> Actors, bool bStrictGender, TArray<int32>& OutOrder);
	};

	/** The load order's NAF data (Data/NAF/*.xml), read once per game data. */
	CEWORLD_API TSharedRef<const FData> LoadData(const FCEGameData& GameData);

	/**
	 * Checks the data's animations against the load order: each slot's skeleton has a race, its clip is in the data, reads,
	 * and was made for that race's skeleton (the skeleton its binding names, and bone indices within it: tracks are bound
	 * by index, so a clip for another skeleton moves the wrong bones). Creature slots only unless bHumans. Writes one line
	 * per problem and a summary to the log; returns the number of slots with a problem.
	 */
	CEWORLD_API int32 AuditClips(const FData& Data, const FCEGameData& GameData, bool bHumans);

	/** "x,y,z,rot:x,y,z,rot" -> per-slot offsets. */
	CEWORLD_API TArray<FVector4f> ParseOffsets(const FString& Text);
	/** Comma separated, trimmed; empty entries dropped. */
	CEWORLD_API TArray<FString> SplitList(const FString& Text);
	/** "BODY", "33", "HEAD"... -> biped slot number (30-61), or -1. */
	CEWORLD_API int32 BipedSlot(const FString& Name);
}
