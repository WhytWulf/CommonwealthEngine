// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"

class ACECellActor;
class ACEExteriorActor;
class UMaterialInstanceDynamic;
class UProceduralMeshComponent;

/**
 * Drifts: snow or sand blown into banks by the wind, solid underfoot. Our model (the game has none).
 *
 * Each loaded outdoor cell is sampled from above on a grid (128 squares a side, about 46 cm): the top of whatever is
 * solid there (terrain, rocks, walls, cars, roofs), and whether snow could lie on it (flat enough, not water, not by a
 * door). Then the wind (the direction the snow travelled) is swept across the samples:
 * - windward: snow piles against anything wide that stands in its way, a ramp leaning on the face it hits;
 * - lee: in the shelter behind something wide it drops out, a long bank peaking a few heights downwind;
 * both no higher than the thing that made them (and ce.Drifts.MaxDepth), no steeper than loose snow or sand stands,
 * nothing on roads' crowns or tops (they're scoured, not sheltered), and never in the way of a door.
 * The banks are drawn and collide as one mesh per cell (M_CE_Drift), grown or shrunk with how much lies (the snow
 * cover, or the sand cover in a sand storm). Everyone works them out from the same world, weather and wind, so they
 * need nothing sent over the network.
 */
class FCEDrifts
{
public:
	explicit FCEDrifts(ACEExteriorActor* InOwner) : Owner(InOwner) {}
	~FCEDrifts();

	/**
	 * Per frame. Amount: how much lies (0..1); bSand: sand, not snow; Wind: the direction it was blown (Unreal xy,
	 * unit). Samples new cells, works out fields and (re)builds meshes, a little each frame.
	 */
	void Update(const TMap<FIntPoint, TObjectPtr<ACECellActor>>& Cells, const FIntPoint& Center, float Amount, bool bSand, const FVector2D& Wind);
	/** Drops every mesh and field (cells keep their samples). */
	void Clear();
	/** For the console: what's built where. */
	FString Describe() const;
	/** The built drift's surface (cm, Unreal z) over a point, -FLT_MAX where there's none: ground grass under a deep
	 *  bank isn't drawn (it poked through). */
	float SurfaceAt(const FVector& At) const;

	static constexpr int32 Squares = 128;
	static constexpr int32 Verts = Squares + 1;

private:
	/** Raised: flat but well above the terrain (a roof, a car's, a deck, a platform): no drift starts there, but banks
	 *  beside it slope down onto it rather than end in a cliff. Covered: under a roof with room to stand beneath (a
	 *  porch, a shelter): Top is the floor there, Over the roof; no snow falls there, a bank slopes down to it. */
	enum : uint8 { Nothing = 0, Ground = 1, Steep = 2, Barred = 3, Raised = 4, Covered = 5 };
	struct FField
	{
		TArray<float> Depth; // cm at full amount, Verts x Verts
		uint32 Key = 0;
	};
	struct FCell
	{
		TWeakObjectPtr<ACECellActor> Actor;
		TArray<float> Top;    // cm, Unreal z; Verts x Verts
		TArray<uint8> Kind;
		TArray<float> Over;   // cm, the roof over a Covered sample (-FLT_MAX elsewhere)
		int32 Rows = 0;       // sampled so far
		bool bSampledFrozen = false;
		bool IsSampled() const { return Rows >= Verts; }
		FField Field;
		TFuture<FField> Pending;
		bool bPending = false;
		uint32 PendingKey = 0;
		/** Neighbours sampled when the field was worked out (bits, 3x3): a new one means work it out again. */
		uint16 NeighboursSeen = 0;
		float BuiltAmount = -1.f;
		uint32 BuiltKey = 0;
		bool bBuiltSand = false;
		TWeakObjectPtr<UProceduralMeshComponent> Mesh;
		int32 Triangles = 0;
		/** The built collision's height (cm, Unreal z) at each sample, -FLT_MAX where there's none. */
		TArray<float> Solid;
	};
	TMap<FIntPoint, FCell> Data;
	TWeakObjectPtr<ACEExteriorActor> Owner;
	/** The exterior's area origin (CEWorld::AreaOrigin), taken on the game thread in Update. */
	FVector AreaOrigin = FVector::ZeroVector;
	TWeakObjectPtr<UMaterialInstanceDynamic> Material;

	void Sample(const FIntPoint& Grid, FCell& Cell, double Deadline);
	uint16 SampledNeighbours(const FIntPoint& Grid) const;
	void StartField(const FIntPoint& Grid, FCell& Cell, uint32 Key, const FVector2D& Wind, bool bSand);
	void Build(const FIntPoint& Grid, FCell& Cell, float Amount, bool bSand);
	FVector SamplePosition(const FIntPoint& Grid, int32 i, int32 j) const;
	/** The collision's height under a point in the cell (-FLT_MAX: none there). */
	float SolidHeight(const FIntPoint& Grid, const FCell& Cell, const FVector& At) const;
	/** Moves anyone a rebuilt bank would have shut inside up onto it. */
	void LiftOut(const FIntPoint& Grid, const FCell& Cell);
	/** Tells the material where the nearest characters stand (the hollows they press). */
	void UpdateWaders();
};
