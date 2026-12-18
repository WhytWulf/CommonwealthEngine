// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEWorld/CENafData.h"

/** What one actor of a NAF scene plays, and where (game space): handed to the game module to show. */
struct FCENafPlay
{
	/** The clip, a data path under Meshes/ ("meshes/actors/character/animations/...hkx"). */
	FString File;
	/** Where its feet go and the way it faces (game space: units; heading in radians, clockwise from north). */
	FVector3f Position = FVector3f::ZeroVector;
	float Heading = 0.f;
	/** The graph events that start and end a dynamic animation for its race (NAF race data; humans' by default). */
	FString StartEvent, StopEvent;
	/** When the clip's time 0 was (the server's world time) and how fast it plays: every actor of a scene shares them. */
	double StartTime = 0.0;
	float Speed = 1.f;
};

/**
 * NAF scenes (the engine's own Native Animation Framework): a group of actors put in place and played a position from
 * the load order's NAF data, in step, until its time is up or it's stopped. Server side; the game module shows each
 * actor's part (Host.Play) and replicates it. Positions with stages move through them (an animation group's, a tree's
 * timed branches); scripts hear of starts, ends and changes through the events (SceneStart, SceneEnd...).
 */
class CEWORLD_API FCENafScenes
{
public:
	/** An actor as the scenes see it. */
	struct FActor
	{
		FVector3f Position = FVector3f::ZeroVector;
		float Heading = 0.f;
		bool bFemale = false;
		FFormKey Race;
		bool bDead = false;
		bool bInCombat = false;
	};
	struct FHost
	{
		/** False if the actor isn't loaded (or isn't an actor). */
		TFunction<bool(const FFormKey& Actor, FActor& Out)> Describe;
		/** A reference's place and base (a scene's position reference: furniture, a marker). */
		TFunction<bool(const FFormKey& Reference, FVector3f& Position, float& Heading, FFormKey& Base)> Placement;
		/** Shows (Play set) or ends (null) an actor's part. */
		TFunction<void(const FFormKey& Actor, const FCENafPlay* Play)> Play;
		/** Whether a clip's file is in the data (unset: every clip is taken to be). */
		TFunction<bool(const FString& File)> ClipExists;
		/** A clip's length in seconds (0 if it can't be read). */
		TFunction<float(const FString& File)> ClipDuration;
		/** Equipment sets (undressing, redressing): applied to an actor. */
		TFunction<void(const FFormKey& Actor, const CENaf::FEquipmentSet& Set)> ApplyEquipmentSet;
		/** Face expressions (mfgSets, from the actors' actions): set on an actor, or null for a neutral face again. */
		TFunction<void(const FFormKey& Actor, const CENaf::FMfgSet* Set)> ApplyFace;
	};
	enum class EEvent : uint8 { Start, StartFailed, End, PositionChange, TreePositionChange };
	/** A scene started, ended, changed position...: (event, scene id, actors, position, tree position). */
	TFunction<void(EEvent Event, uint32 Scene, const TArray<FFormKey>& Actors, const FString& Position, const FString& TreePosition)> OnEvent;

	struct FSettings
	{
		CENaf::FQuery Query;
		/** Seconds (< 0: until stopped; 0: the default). */
		float Duration = 0.f;
		FFormKey PositionReference;
		bool bIgnoreCombat = false;
	};
	struct FResult
	{
		bool bOk = false;
		uint32 Scene = 0;
		/** Why not (NAF's ValidateSceneParams wording). */
		FString Error;
	};

	FHost Host;
	/** Scene length when the caller gives none (seconds). */
	float DefaultDuration = 60.f;

	void SetData(TSharedPtr<const CENaf::FData> InData) { Data = MoveTemp(InData); }
	const CENaf::FData* GetData() const { return Data.Get(); }

	/** Checks a scene could start: empty if so, else why not. */
	FString Validate(TConstArrayView<FFormKey> Actors, const FSettings& Settings, TArray<CENaf::FData::FMatch>* OutMatches = nullptr) const;
	/** Starts a scene now (a random fitting position unless one is named). */
	FResult Start(TConstArrayView<FFormKey> Actors, const FSettings& Settings, double Now, FRandomStream& Random);
	void Stop(uint32 Scene, double Now);
	/** Moves a scene to another position (one the actors fit). */
	bool SetPosition(uint32 Scene, const FString& Position, double Now);
	void SetSpeed(uint32 Scene, float Speed, double Now);
	/** Moves stages and trees on, ends scenes whose time is up or whose actors are gone. */
	void Tick(double Now, FRandomStream& Random);

	bool IsRunning(uint32 Scene) const { return Scenes.Contains(Scene); }
	/** The scene an actor is in (0: none). */
	uint32 SceneOf(const FFormKey& Actor) const;
	struct FInfo
	{
		TArray<FFormKey> Actors;
		FString Position, TreePosition, Animation;
		TArray<FString> Files, Tags;
		FFormKey LocationReference;
		double StartedAt = 0.0, EndsAt = -1.0, AnimationStart = 0.0;
		float Duration = -1.f, Speed = 1.f;
	};
	bool GetInfo(uint32 Scene, FInfo& Out) const;
	TArray<uint32> GetScenes() const { TArray<uint32> Out; Scenes.GetKeys(Out); return Out; }
	/** Ends every scene (a load, the world going away). */
	void StopAll(double Now);

private:
	struct FScene
	{
		uint32 Id = 0;
		TArray<FFormKey> Actors;
		/** Slot -> index into Actors, for the animation playing. */
		TArray<int32> Order;
		/** Actors whose face the scene set (put back to neutral when it no longer does). */
		TSet<FFormKey> Faces;
		FString Position;
		FString TreeId;
		int32 Branch = INDEX_NONE;
		double BranchStarted = 0.0;
		FString GroupId;
		int32 Stage = 0;
		double StageEnds = -1.0;
		FString Animation;
		double AnimationStart = 0.0;
		float Speed = 1.f;
		FVector3f Place = FVector3f::ZeroVector;
		float Heading = 0.f;
		FFormKey LocationReference;
		double StartedAt = 0.0, EndsAt = -1.0;
		float Duration = -1.f;
	};
	TSharedPtr<const CENaf::FData> Data;
	TMap<uint32, FScene> Scenes;
	uint32 NextId = 1;

	/** Puts the scene on a position: its tree's start, its group's first stage, or its own animation. */
	bool EnterPosition(FScene& Scene, const CENaf::FPosition& Position, double Now, bool bFromTree);
	bool PlayAnimation(FScene& Scene, const FString& AnimationId, double Now, int32 Loops);
	void ApplyEquipment(const FScene& Scene, bool bStart);
	void End(uint32 Scene, double Now);
	void Emit(EEvent Event, const FScene& Scene, const FString& TreePosition = FString());
};
