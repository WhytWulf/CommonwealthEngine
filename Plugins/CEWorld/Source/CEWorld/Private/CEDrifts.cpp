// SPDX-License-Identifier: MIT
#include "CEDrifts.h"
#include "Async/Async.h"
#include "CEData/FormDatabase.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEWorldLog.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"

namespace
{
	TAutoConsoleVariable<int32> CVarDrifts(TEXT("ce.Drifts"), 1, TEXT("Snow and sand blown into drifts, solid underfoot (0: off)."));
	TAutoConsoleVariable<int32> CVarDriftSides(TEXT("ce.Drifts.Sides"), 3, TEXT("Where drifts pile: 1 windward (against what's in the wind's way), 2 lee (in its shelter), 3 both."));
	TAutoConsoleVariable<float> CVarDriftMax(TEXT("ce.Drifts.MaxDepth"), 180.f, TEXT("Deepest drift, cm."));
	TAutoConsoleVariable<int32> CVarDriftRadius(TEXT("ce.Drifts.Radius"), 2, TEXT("Drifts in the cells this many each way round the player."));
	TAutoConsoleVariable<float> CVarDriftSampleMs(TEXT("ce.Drifts.SampleMs"), 2.f, TEXT("Milliseconds a frame spent sampling cells for drifts."));
	TAutoConsoleVariable<float> CVarDriftSink(TEXT("ce.Drifts.Sink"), 12.f, TEXT("How far feet sink into a drift, cm (its collision lies this far under the surface)."));
	TAutoConsoleVariable<float> CVarDriftWalkSlope(TEXT("ce.Drifts.WalkSlope"), 38.f, TEXT("Steepest a drift's collision gets, degrees (below the walkable limit, so no bank is a wall)."));
	TAutoConsoleVariable<bool> CVarDriftHalfSquares(TEXT("ce.Drifts.HalfSquares"), true, TEXT("Where a bank ends at a wall or step, the half square over its three snowy corners is drawn (an edge along the diagonal, not a staircase)."));
	TAutoConsoleVariable<int32> CVarDriftDetail(TEXT("ce.Drifts.Detail"), 2, TEXT("Drawn squares to a sample's (1-4): finer, smoothly curved drift surfaces (collision stays on the samples)."));
	TAutoConsoleVariable<float> CVarDriftFillSlope(TEXT("ce.Drifts.FillSlope"), 0.45f, TEXT("Snow round narrow buried things (logs, kerbs): its slope from them, in rise per sample square (lower: rounder humps)."));
	TAutoConsoleVariable<float> CVarDriftFillMax(TEXT("ce.Drifts.FillMax"), 45.f, TEXT("Snow round narrow buried things: at most this much (cm) is added to bury them smoothly (0: off)."));
	TAutoConsoleVariable<float> CVarDriftCoverRoom(TEXT("ce.Drifts.CoverRoom"), 150.f, TEXT("A roof with at least this much room (cm) under it is a shelter: banks beside it slope down to its floor, none piles against its edge."));
	TAutoConsoleVariable<float> CVarDriftRound(TEXT("ce.Drifts.Round"), 10.f, TEXT("Smoothing passes over a drift's depth (more: rounder crests and edges)."));
	TAutoConsoleVariable<float> CVarDriftDoor(TEXT("ce.Drifts.DoorClear"), 250.f, TEXT("No drift within this many cm of a door."));

	constexpr int32 DN = FCEDrifts::Squares;
	constexpr int32 DV = FCEDrifts::Verts;
	// The samples a field looks at beyond its own cell (as far as a drift reaches): lee banks up to 36 squares (16 m).
	constexpr int32 LeeReach = 36;
	constexpr int32 WindReach = 14;
	constexpr int32 DriftRelax = 20;
	constexpr int32 DriftMargin = LeeReach + DriftRelax + 2;
	constexpr int32 DW = DV + 2 * DriftMargin;
	const double DriftStep = FFormDatabase::CellSize / DN * CEWorld::UnitsToCm;

	float DriftHash(int32 X, int32 Y)
	{
		uint32 H = uint32(X) * 0x8da6b343u ^ uint32(Y) * 0xd8163841u;
		H ^= H >> 13; H *= 0x85ebca6bu; H ^= H >> 16;
		return float(H & 0xFFFFFF) / float(0xFFFFFF);
	}
	/** Value noise on the global sample grid, cells of Scale samples. */
	float DriftNoise(int32 X, int32 Y, int32 Scale)
	{
		const int32 X0 = FMath::FloorToInt32(float(X) / Scale), Y0 = FMath::FloorToInt32(float(Y) / Scale);
		float Fx = float(X - X0 * Scale) / Scale, Fy = float(Y - Y0 * Scale) / Scale;
		Fx = Fx * Fx * (3.f - 2.f * Fx); Fy = Fy * Fy * (3.f - 2.f * Fy);
		return FMath::Lerp(FMath::Lerp(DriftHash(X0, Y0), DriftHash(X0 + 1, Y0), Fx), FMath::Lerp(DriftHash(X0, Y0 + 1), DriftHash(X0 + 1, Y0 + 1), Fx), Fy);
	}

	/** What a field is worked out from: the samples round a cell (its own and the margin into its neighbours). */
	struct FDriftInput
	{
		TArray<float> Top;
		TArray<uint8> Kind;
		TArray<float> Over;
		FIntPoint Origin; // global sample index of working (0, 0)
		FVector2f Wind;   // direction blown, in sample axes (game x, game y)
		int32 Sides = 3;
		float MaxDepth = 180.f;
		float Slope = 0.6f;
		int32 RoundPasses = 10;
	};
}

FCEDrifts::~FCEDrifts()
{
	Clear();
	for (TPair<FIntPoint, FCell>& Pair : Data)
	{
		if (Pair.Value.bPending) Pair.Value.Pending.Wait();
	}
}

FVector FCEDrifts::SamplePosition(const FIntPoint& Grid, int32 i, int32 j) const
{
	const double S = FFormDatabase::CellSize / DN;
	return CEWorld::ToUnrealPosition(FVector3f(float(Grid.X * FFormDatabase::CellSize + i * S), float(Grid.Y * FFormDatabase::CellSize + j * S), 0.f)) + AreaOrigin;
}

void FCEDrifts::Sample(const FIntPoint& Grid, FCell& Cell, double Deadline)
{
	ACECellActor* Actor = Cell.Actor.Get();
	ACEExteriorActor* Outside = Owner.Get();
	if (!Actor || !Outside) return;
	UWorld* World = Actor->GetWorld();
	if (Cell.Top.Num() != DV * DV)
	{
		Cell.Top.Init(0.f, DV * DV);
		Cell.Kind.Init(Nothing, DV * DV);
		Cell.Over.Init(-FLT_MAX, DV * DV);
		Cell.Rows = 0;
	}
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEDrifts), false);
	Params.AddIgnoredActor(Outside);
	const FCollisionObjectQueryParams Objects(ECC_WorldStatic);
	const TArray<FBox> Doors = Actor->GetDoorBoxes();
	UPrimitiveComponent* Landscape = Actor->GetLandscape();
	const double Clear = CVarDriftDoor.GetValueOnGameThread();
	while (Cell.Rows < DV && FPlatformTime::Seconds() < Deadline)
	{
		const int32 j = Cell.Rows++;
		for (int32 i = 0; i < DV; ++i)
		{
			const FVector At = SamplePosition(Grid, i, j);
			FHitResult Hit;
			const int32 k = j * DV + i;
			bool bHit = World->LineTraceSingleByObjectType(Hit, FVector(At.X, At.Y, 500000.0), FVector(At.X, At.Y, -500000.0), Objects, Params);
			// Through trees: a crown isn't a wall the snow piles on or a roof it lies on (banks were left hanging in the
			// branches); the ground under it is what counts.
			const ACECellActor* By = bHit ? Cast<ACECellActor>(Hit.GetActor()) : nullptr;
			if (By && By->IsTreeAt(Hit))
			{
				FCollisionQueryParams Through = Params;
				for (int32 Tries = 0; bHit && By && By->IsTreeAt(Hit) && Tries < 6; ++Tries)
				{
					Through.AddIgnoredComponent(Hit.GetComponent());
					bHit = World->LineTraceSingleByObjectType(Hit, FVector(At.X, At.Y, Hit.ImpactPoint.Z + 1.0), FVector(At.X, At.Y, -500000.0), Objects, Through);
					By = bHit ? Cast<ACECellActor>(Hit.GetActor()) : nullptr;
				}
			}
			if (!bHit)
			{
				Cell.Kind[k] = Nothing;
				continue;
			}
			Cell.Top[k] = float(Hit.ImpactPoint.Z);
			uint8 Kind = Hit.ImpactNormal.Z >= 0.6 ? Ground : Steep;
			// Drifts lie on the ground (the terrain, or what's laid on it: roads, rubble), not on roofs, cars or the
			// trees' crowns - those only shelter it or stop it.
			FHitResult Land;
			if (Landscape && Landscape->LineTraceComponent(Land, FVector(At.X, At.Y, 500000.0), FVector(At.X, At.Y, -500000.0), Params)
				&& Hit.ImpactPoint.Z - Land.ImpactPoint.Z > 60.0)
			{
				Kind = Kind == Ground ? Raised : Steep;
			}
			// A roof with room to stand under it (a porch, a shelter, a canopy): the floor beneath is what a bank beside it
			// meets (it ran up to the roof's edge in a cliff); the roof still shelters, as a wall would. (Under a roof
			// the trace starts a hand's width down, past its thickness; inside a wall's top it starts in the wall and
			// that's no roof.)
			Cell.Over[k] = -FLT_MAX;
			for (const double Below : { 25.0, 45.0 })
			{
				FHitResult Floor;
				const FVector Start(At.X, At.Y, Hit.ImpactPoint.Z - Below);
				if (World->LineTraceSingleByObjectType(Floor, Start, Start - FVector(0, 0, 3000.0), Objects, Params) && !Floor.bStartPenetrating && Floor.Distance > 1.0
					&& Floor.ImpactNormal.Z >= 0.6 && Hit.ImpactPoint.Z - Floor.ImpactPoint.Z >= CVarDriftCoverRoom.GetValueOnGameThread()
					&& !World->OverlapAnyTestByObjectType(Start, FQuat::Identity, Objects, FCollisionShape::MakeSphere(2.f), Params))
				{
					Cell.Over[k] = float(Hit.ImpactPoint.Z);
					Hit = Floor;
					Cell.Top[k] = float(Floor.ImpactPoint.Z);
					Kind = Covered;
					break;
				}
			}
			double Surface = 0.0;
			const FWaterType* Type = nullptr;
			if (Actor->FindWaterAt(Hit.ImpactPoint + FVector(0, 0, 1), Surface, Type)) Kind = Barred;
			for (const FBox& Door : Doors)
			{
				if (Door.ComputeSquaredDistanceToPoint(Hit.ImpactPoint) < Clear * Clear) { Kind = Barred; break; }
			}
			Cell.Kind[k] = Kind;
		}
	}
}

uint16 FCEDrifts::SampledNeighbours(const FIntPoint& Grid) const
{
	uint16 Bits = 0;
	for (int32 y = -1; y <= 1; ++y)
	{
		for (int32 x = -1; x <= 1; ++x)
		{
			const FCell* Other = Data.Find(Grid + FIntPoint(x, y));
			if (Other && Other->IsSampled()) Bits |= 1 << ((y + 1) * 3 + x + 1);
		}
	}
	return Bits;
}

void FCEDrifts::StartField(const FIntPoint& Grid, FCell& Cell, uint32 Key, const FVector2D& Wind, bool bSand)
{
	// The working samples: this cell's own (all its Verts), and the neighbours' out to the margin.
	FDriftInput In;
	In.Top.Init(0.f, DW * DW);
	In.Kind.Init(Nothing, DW * DW);
	In.Over.Init(-FLT_MAX, DW * DW);
	In.Origin = FIntPoint(Grid.X * DN - DriftMargin, Grid.Y * DN - DriftMargin);
	// Unreal y is game -y; samples run along game x and y.
	In.Wind = FVector2f(float(Wind.X), float(-Wind.Y)).GetSafeNormal();
	In.Sides = FMath::Clamp(CVarDriftSides.GetValueOnGameThread(), 1, 3);
	In.MaxDepth = FMath::Max(0.f, CVarDriftMax.GetValueOnGameThread()) * (bSand ? 0.85f : 1.f);
	// Loose snow stands at about 30 degrees and more when packed by the wind, dry sand about 33 (as steep).
	In.Slope = bSand ? 0.62f : 0.65f;
	In.RoundPasses = FMath::Clamp(FMath::RoundToInt32(CVarDriftRound.GetValueOnGameThread()), 0, DriftRelax);
	const FCell* Near[3][3];
	for (int32 y = 0; y < 3; ++y) for (int32 x = 0; x < 3; ++x)
	{
		const FCell* Other = Data.Find(Grid + FIntPoint(x - 1, y - 1));
		Near[y][x] = Other && Other->IsSampled() ? Other : nullptr;
	}
	for (int32 y = 0; y < DW; ++y)
	{
		for (int32 x = 0; x < DW; ++x)
		{
			const int32 lx = x - DriftMargin, ly = y - DriftMargin;
			const FCell* From = nullptr;
			int32 cx = 0, cy = 0;
			if (lx >= 0 && lx < DV && ly >= 0 && ly < DV) { From = &Cell; cx = lx; cy = ly; }
			else
			{
				const int32 gx = lx < 0 ? -1 : (lx >= DN ? 1 : 0), gy = ly < 0 ? -1 : (ly >= DN ? 1 : 0);
				From = Near[gy + 1][gx + 1];
				cx = lx - gx * DN; cy = ly - gy * DN;
				if (cx < 0 || cx >= DV || cy < 0 || cy >= DV) From = nullptr;
			}
			if (!From) continue;
			In.Top[y * DW + x] = From->Top[cy * DV + cx];
			In.Kind[y * DW + x] = From->Kind[cy * DV + cx];
			In.Over[y * DW + x] = From->Over.Num() == DV * DV ? From->Over[cy * DV + cx] : -FLT_MAX;
		}
	}
	Cell.PendingKey = Key;
	Cell.bPending = true;
	Cell.NeighboursSeen = SampledNeighbours(Grid);
	Cell.Pending = Async(EAsyncExecution::ThreadPool, [In = MoveTemp(In), Key]() -> FField
	{
		auto Idx = [](int32 x, int32 y) { return y * DW + x; };
		auto Known = [&In, &Idx](int32 x, int32 y) { return x >= 0 && y >= 0 && x < DW && y < DW && In.Kind[Idx(x, y)] != Nothing; };
		// How high what's there stands, as the wind meets it (a shelter's roof, not its floor).
		auto Height = [&In](int32 k) { return In.Kind[k] == Covered ? In.Over[k] : In.Top[k]; };
		// Faces: where the snow's way is stopped - a steep surface, or a step up from a neighbour (a wall's top, a car's).
		TArray<uint8> Face;
		Face.Init(0, DW * DW);
		for (int32 y = 1; y + 1 < DW; ++y) for (int32 x = 1; x + 1 < DW; ++x)
		{
			const int32 k = Idx(x, y);
			if (In.Kind[k] == Nothing) continue;
			bool bFace = In.Kind[k] == Steep;
			const int32 Off[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
			for (const auto& O : Off)
			{
				if (Known(x + O[0], y + O[1]) && Height(k) - Height(Idx(x + O[0], y + O[1])) > 35.f) bFace = true;
			}
			Face[k] = bFace;
		}
		const FVector2f Wd = In.Wind, Perp(-In.Wind.Y, In.Wind.X);
		// How high a wide thing stands at a point along the way, over the snow's height there (its width: the lowest
		// of three samples across the wind, so a pole or a trunk doesn't count).
		auto Rise = [&](int32 x, int32 y, float Along, float Base, bool& bStop) -> float
		{
			const FVector2f P = FVector2f(float(x), float(y)) + Wd * Along;
			const int32 px = FMath::RoundToInt32(P.X), py = FMath::RoundToInt32(P.Y);
			if (!Known(px, py)) { bStop = true; return 0.f; }
			if (!Face[Idx(px, py)]) return 0.f;
			float Low = Height(Idx(px, py));
			for (const float s : { -1.5f, 1.5f })
			{
				const FVector2f Q = P + Perp * s;
				const int32 qx = FMath::RoundToInt32(Q.X), qy = FMath::RoundToInt32(Q.Y);
				Low = Known(qx, qy) ? FMath::Min(Low, Height(Idx(qx, qy))) : Low;
			}
			return Low - Base;
		};
		const float S = float(DriftStep);
		TArray<float> Depth;
		Depth.Init(0.f, DW * DW);
		// Worked out over the cell and a band round it (the relaxation below reaches that far), so a bank across a
		// border comes out the same from both sides.
		const int32 From = DriftMargin - DriftRelax, To = DriftMargin + DV + DriftRelax;
		for (int32 y = From; y < To; ++y)
		{
			for (int32 x = From; x < To; ++x)
			{
				const int32 k = Idx(x, y);
				if (In.Kind[k] != Ground) continue;
				const float T = In.Top[k];
				float D = 0.f;
				if (In.Sides & 2)
				{
					// Lee: behind something wide, a bank from a third of its height at its foot, full a couple of
					// heights out, gone twelve heights out.
					bool bStop = false;
					for (int32 d = 1; d <= LeeReach && !bStop; ++d)
					{
						const float H = Rise(x, y, -float(d), T, bStop);
						if (H < 40.f) continue;
						const float Hh = FMath::Min(H, 300.f);
						const float X = d * S / Hh;
						const float F = X < 2.5f ? FMath::Lerp(0.35f, 1.f, X / 2.5f) : (X < 5.f ? 1.f : FMath::Max(0.f, 1.f - (X - 5.f) / 7.f));
						D = FMath::Max(D, 0.7f * Hh * F);
					}
				}
				if (In.Sides & 1)
				{
					// Windward: a ramp leaning on the first wide face in the wind's way, most of its height at the face,
					// out to two and a half heights.
					bool bStop = false;
					for (int32 d = 1; d <= WindReach && !bStop; ++d)
					{
						const float H = Rise(x, y, float(d), T, bStop);
						if (H < 40.f) continue;
						const float Hh = FMath::Min(H, 300.f);
						const float X = (d - 0.5f) * S / Hh;
						D = FMath::Max(D, 0.8f * Hh * FMath::Max(0.f, 1.f - X / 2.5f));
						break;
					}
				}
				// Not all alike: deeper and shallower along a bank.
				const int32 gx = In.Origin.X + x, gy = In.Origin.Y + y;
				D *= 0.7f + 0.6f * (0.7f * DriftNoise(gx, gy, 16) + 0.3f * DriftNoise(gx + 101, gy - 77, 5));
				// Eased into the deepest (a hard cap left long flat tops).
				const float Knee = 0.4f * In.MaxDepth, Room = In.MaxDepth - Knee;
				Depth[k] = D <= Knee ? D : Knee + Room * FMath::Tanh((D - Knee) / FMath::Max(Room, 1.f));
			}
		}
		// No steeper than it stands: each sample no higher than its neighbours' snow plus the slope (doors, water and the
		// open ground count; walls and what's unknown don't, so a bank still leans on a wall).
		const float Rise1 = In.Slope * S;
		for (int32 Pass = 0; Pass < DriftRelax; ++Pass)
		{
			const bool bBack = Pass & 1;
			for (int32 yy = From; yy < To; ++yy)
			{
				const int32 y = bBack ? To - 1 - (yy - From) : yy;
				for (int32 xx = From; xx < To; ++xx)
				{
					const int32 x = bBack ? To - 1 - (xx - From) : xx;
					const int32 k = Idx(x, y);
					if (Depth[k] <= 0.f) continue;
					const int32 Off[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
					for (const auto& O : Off)
					{
						const int32 n = Idx(x + O[0], y + O[1]);
						if (!Known(x + O[0], y + O[1]) || In.Kind[n] == Steep || ((In.Kind[n] == Ground || In.Kind[n] == Raised) && Face[n] && In.Top[n] > In.Top[k] + 35.f)) continue;
						const float Limit = In.Top[n] + Depth[n] + Rise1 - In.Top[k];
						if (Depth[k] > Limit) Depth[k] = FMath::Max(0.f, Limit);
					}
				}
			}
		}
		// Smoothed (over the snow, not into walls): a few passes, so a bank's crest and its edges round off.
		TArray<float> Smooth = Depth;
		for (int32 Pass = 0; Pass < In.RoundPasses; ++Pass)
		{
			for (int32 y = From + 1; y + 1 < To; ++y) for (int32 x = From + 1; x + 1 < To; ++x)
			{
				const int32 k = Idx(x, y);
				if (In.Kind[k] != Ground) continue;
				float Sum = 0.f, Weight = 0.f;
				for (int32 dy = -1; dy <= 1; ++dy) for (int32 dx = -1; dx <= 1; ++dx)
				{
					const int32 n = Idx(x + dx, y + dy);
					if ((In.Kind[n] != Ground && In.Kind[n] != Barred && In.Kind[n] != Raised && In.Kind[n] != Covered) || In.Top[n] > In.Top[k] + 35.f) continue;
					const float Wt = (dx == 0 && dy == 0) ? 2.f : 1.f;
					Sum += Depth[n] * Wt; Weight += Wt;
				}
				Smooth[k] = Weight > 0.f ? Sum / Weight : Depth[k];
			}
			Depth = Smooth;
		}
		FField Out;
		Out.Key = Key;
		Out.Depth.SetNumUninitialized(DV * DV);
		for (int32 y = 0; y < DV; ++y) for (int32 x = 0; x < DV; ++x) Out.Depth[y * DV + x] = Smooth[Idx(x + DriftMargin, y + DriftMargin)];
		return Out;
	});
}

void FCEDrifts::Build(const FIntPoint& Grid, FCell& Cell, float Amount, bool bSand)
{
	ACEExteriorActor* Outside = Owner.Get();
	if (!Outside) return;
	UProceduralMeshComponent* Mesh = Cell.Mesh.Get();
	Cell.BuiltAmount = Amount;
	Cell.BuiltKey = Cell.Field.Key;
	Cell.bBuiltSand = bSand;
	Cell.Solid.Reset();
	// Drawn: the surface, and skirts down from its open edges (a bank cut off by something in it was a sheet seen
	// from under). Solid: the same banks a little lower (feet sink in), smoothed and never steeper than one walks up.
	TArray<FVector> Positions, SolidPositions;
	TArray<int32> Triangles, SolidTriangles;
	TArray<FVector> Normals;
	TArray<FVector2D> UVs;
	TArray<FColor> Colors;
	TArray<FProcMeshTangent> Tangents;
	if (Amount > 0.02f && Cell.Field.Depth.Num() == DV * DV)
	{
		TArray<float> D;
		D.SetNumUninitialized(DV * DV);
		for (int32 k = 0; k < DV * DV; ++k) D[k] = Cell.Kind[k] == Ground ? Cell.Field.Depth[k] * Amount : 0.f;
		// Where each vertex goes: on the snow, sunk a little under the ground where there's none (the edges blend into
		// the cover), or - on a wall or what's otherwise not open ground - level with the snow beside it, inside the
		// wall, so a bank meets the face with no gap.
		TArray<float> Z;
		Z.SetNumUninitialized(DV * DV);
		for (int32 j = 0; j < DV; ++j) for (int32 i = 0; i < DV; ++i)
		{
			const int32 k = j * DV + i;
			if (D[k] > 1.f) { Z[k] = Cell.Top[k] + D[k]; continue; }
			float Best = -FLT_MAX;
			for (int32 dy = -1; dy <= 1; ++dy) for (int32 dx = -1; dx <= 1; ++dx)
			{
				const int32 x = i + dx, y = j + dy;
				if (x < 0 || y < 0 || x >= DV || y >= DV) continue;
				const int32 n = y * DV + x;
				if (D[n] > 1.f) Best = FMath::Max(Best, Cell.Top[n] + D[n]);
			}
			// (Something standing in the snow - higher than it, or lower and buried - meets it at its surface; open
			// ground, doorways and water at a bank's edge take the bank down under the ground.)
			if (Cell.Kind[k] == Nothing) Z[k] = Best;
			else if (Best > -FLT_MAX && (Cell.Top[k] > Best || Cell.Kind[k] == Steep || Cell.Kind[k] == Raised)) Z[k] = Best;
			else Z[k] = Cell.Top[k] - 4.f;
		}
		// Snow laid over something lower than the bank (a car, a low wall's top) ends in a slope down to the bare ground
		// beside it, not a cliff; where the thing stands higher than the snow it's hidden inside it and left be.
		{
			const float Steepest = float(DriftStep) * 0.9f;
			for (int32 Pass = 0; Pass < 6; ++Pass)
			{
				bool bChanged = false;
				for (int32 j = 0; j < DV; ++j) for (int32 i = 0; i < DV; ++i)
				{
					const int32 k = j * DV + i;
					if (D[k] > 1.f || Z[k] == -FLT_MAX || (Cell.Kind[k] != Nothing && Cell.Top[k] >= Z[k] - 4.f)) continue;
					for (int32 dy = -1; dy <= 1; ++dy) for (int32 dx = -1; dx <= 1; ++dx)
					{
						const int32 x = i + dx, y = j + dy;
						if ((dx == 0 && dy == 0) || x < 0 || y < 0 || x >= DV || y >= DV || Z[y * DV + x] == -FLT_MAX) continue;
						const int32 n = y * DV + x;
						const float Limit = Z[n] + Steepest * ((dx != 0 && dy != 0) ? UE_SQRT_2 : 1.f);
						if (Z[k] > Limit) { Z[k] = Limit; bChanged = true; }
					}
				}
				if (!bChanged) break;
			}
		}
		// Snow buries narrow things (a fallen log, a kerb, a low wall's top) rather than draping them in a crest: beside
		// snow lying higher, snow-covered ground rises to no steeper than ce.Drifts.FillSlope from it (by at most
		// ce.Drifts.FillMax), so the log is a smooth hump in the bank.
		{
			const float Gentle = float(DriftStep) * FMath::Clamp(CVarDriftFillSlope.GetValueOnGameThread(), 0.05f, 2.f);
			const float FillMax = FMath::Max(0.f, CVarDriftFillMax.GetValueOnGameThread()) * Amount;
			const TArray<float> Start = Z;
			for (int32 Pass = 0; Pass < 8 && FillMax > 0.f; ++Pass)
			{
				bool bChanged = false;
				for (int32 j = 0; j < DV; ++j) for (int32 i = 0; i < DV; ++i)
				{
					const int32 k = j * DV + i;
					if (D[k] <= 1.f || Z[k] == -FLT_MAX || Cell.Kind[k] != Ground) continue;
					float Want = Z[k];
					for (int32 dy = -1; dy <= 1; ++dy) for (int32 dx = -1; dx <= 1; ++dx)
					{
						const int32 x = i + dx, y = j + dy;
						if ((dx == 0 && dy == 0) || x < 0 || y < 0 || x >= DV || y >= DV) continue;
						const int32 n = y * DV + x;
						if (D[n] <= 1.f || Z[n] == -FLT_MAX) continue;
						Want = FMath::Max(Want, Z[n] - Gentle * ((dx != 0 && dy != 0) ? UE_SQRT_2 : 1.f));
					}
					Want = FMath::Min(Want, Start[k] + FillMax);
					if (Want > Z[k] + 0.5f) { Z[k] = Want; bChanged = true; }
				}
				if (!bChanged) break;
			}
		}
		// Rounded: the snow's own heights and the slopes laid over lower things, averaged with what's round them (bare
		// ground stays at the ground, and where something taller stands the snow still meets it).
		{
			auto Keep = [&](int32 k) { return Z[k] == -FLT_MAX || (D[k] <= 1.f && (Cell.Kind[k] == Ground || Cell.Kind[k] == Barred || Cell.Kind[k] == Covered || Cell.Top[k] >= Z[k] - 4.f)); };
			TArray<float> Next;
			for (int32 Pass = 0; Pass < 4; ++Pass)
			{
				Next = Z;
				for (int32 j = 1; j + 1 < DV; ++j) for (int32 i = 1; i + 1 < DV; ++i)
				{
					const int32 k = j * DV + i;
					if (Keep(k)) continue;
					float Sum = 2.f * Z[k], Weight = 2.f;
					for (int32 dy = -1; dy <= 1; ++dy) for (int32 dx = -1; dx <= 1; ++dx)
					{
						const int32 n = (j + dy) * DV + i + dx;
						if ((dx == 0 && dy == 0) || Z[n] == -FLT_MAX) continue;
						const float Wt = (dx != 0 && dy != 0) ? 0.7f : 1.f;
						Sum += Z[n] * Wt; Weight += Wt;
					}
					// Never below the ground it lies on.
					Next[k] = FMath::Max(Sum / Weight, Cell.Kind[k] == Nothing ? -FLT_MAX : Cell.Top[k] - 4.f);
				}
				Z = Next;
			}
		}
		// The solid surface: Sink under the drawn one, then cut down until no step between samples rises more than a
		// walkable slope (only ever lowered: what's left is ground or the thing standing there).
		const float S = float(DriftStep);
		const float Sink = FMath::Max(0.f, CVarDriftSink.GetValueOnGameThread());
		const float MaxRise = S * FMath::Tan(FMath::DegreesToRadians(FMath::Clamp(CVarDriftWalkSlope.GetValueOnGameThread(), 5.f, 60.f)));
		TArray<float> Solid = Z;
		for (int32 k = 0; k < DV * DV; ++k)
		{
			if (Solid[k] > -FLT_MAX && D[k] > 1.f) Solid[k] -= FMath::Min(Sink, D[k]);
		}
		for (int32 Pass = 0; Pass < 12; ++Pass)
		{
			const bool bBack = Pass & 1;
			bool bChanged = false;
			for (int32 jj = 0; jj < DV; ++jj) for (int32 ii = 0; ii < DV; ++ii)
			{
				const int32 i = bBack ? DV - 1 - ii : ii, j = bBack ? DV - 1 - jj : jj;
				const int32 k = j * DV + i;
				if (Solid[k] == -FLT_MAX) continue;
				const int32 Off[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 } };
				for (int32 o = 0; o < 8; ++o)
				{
					const int32 x = i + Off[o][0], y = j + Off[o][1];
					if (x < 0 || y < 0 || x >= DV || y >= DV || Solid[y * DV + x] == -FLT_MAX) continue;
					const float Limit = Solid[y * DV + x] + MaxRise * (o < 4 ? 1.f : UE_SQRT_2);
					if (Solid[k] > Limit) { Solid[k] = Limit; bChanged = true; }
				}
			}
			if (!bChanged) break;
		}
		TArray<int32> SolidIndex;
		SolidIndex.Init(INDEX_NONE, DV * DV);
		auto SolidVertex = [&](int32 i, int32 j) -> int32
		{
			const int32 k = j * DV + i;
			if (SolidIndex[k] == INDEX_NONE)
			{
				const FVector At = SamplePosition(Grid, i, j);
				SolidIndex[k] = SolidPositions.Add(FVector(At.X, At.Y, Solid[k]));
			}
			return SolidIndex[k];
		};
		// Facing up (front faces wind the other way round from Unreal's cross product).
		auto Tri = [](TArray<int32>& Out, const TArray<FVector>& P, int32 A, int32 B, int32 C, const FVector& Facing)
		{
			if (FVector::DotProduct(FVector::CrossProduct(P[B] - P[A], P[C] - P[A]), Facing) > 0.0) Swap(B, C);
			Out.Append({ A, B, C });
		};
		// The drawn surface is finer than the samples (ce.Drifts.Detail squares to a sample's), its heights a smooth curve
		// through them (Catmull-Rom, kept within the four round each point so a curve never overshoots into a bump).
		const int32 N = FMath::Clamp(CVarDriftDetail.GetValueOnGameThread(), 1, 4);
		const int32 FV = DN * N + 1;
		auto ZAt = [&](int32 i, int32 j, float Fallback)
		{
			i = FMath::Clamp(i, 0, DV - 1); j = FMath::Clamp(j, 0, DV - 1);
			const float V = Z[j * DV + i];
			return V == -FLT_MAX ? Fallback : V;
		};
		auto Curve = [](float P0, float P1, float P2, float P3, float T)
		{
			return P1 + 0.5f * T * (P2 - P0 + T * (2.f * P0 - 5.f * P1 + 4.f * P2 - P3 + T * (3.f * (P1 - P2) + P3 - P0)));
		};
		auto Height = [&](int32 i, int32 j, float Tx, float Ty) -> float
		{
			// i, j: the square's low corner (its four corners all have a height).
			const float C00 = Z[j * DV + i], C10 = Z[j * DV + FMath::Min(i + 1, DV - 1)], C01 = Z[FMath::Min(j + 1, DV - 1) * DV + i], C11 = Z[FMath::Min(j + 1, DV - 1) * DV + FMath::Min(i + 1, DV - 1)];
			const float Bilinear = FMath::Lerp(FMath::Lerp(C00, C10, Tx), FMath::Lerp(C01, C11, Tx), Ty);
			if (N == 1) return Bilinear;
			float Rows[4];
			for (int32 r = 0; r < 4; ++r)
			{
				const int32 y = j - 1 + r;
				Rows[r] = Curve(ZAt(i - 1, y, Bilinear), ZAt(i, y, Bilinear), ZAt(i + 1, y, Bilinear), ZAt(i + 2, y, Bilinear), Tx);
			}
			const float H = Curve(Rows[0], Rows[1], Rows[2], Rows[3], Ty);
			return FMath::Clamp(H, FMath::Min(FMath::Min(C00, C10), FMath::Min(C01, C11)), FMath::Max(FMath::Max(C00, C10), FMath::Max(C01, C11)));
		};
		TMap<int32, int32> Fine; // fine vertex (J * FV + I) -> index
		TArray<FIntPoint> FineAt; // per drawn vertex: its fine grid point
		auto Vertex = [&](int32 I, int32 J) -> int32
		{
			if (const int32* Found = Fine.Find(J * FV + I)) return *Found;
			const int32 i = FMath::Min(I / N, DN - 1), j = FMath::Min(J / N, DN - 1);
			const float Tx = float(I - i * N) / N, Ty = float(J - j * N) / N;
			const FVector A = SamplePosition(Grid, i, j), B = SamplePosition(Grid, i + 1, j + 1);
			const FVector At(FMath::Lerp(A.X, B.X, double(Tx)), FMath::Lerp(A.Y, B.Y, double(Ty)), double(Height(i, j, Tx, Ty)));
			const int32 Index = Positions.Add(At);
			UVs.Add(FVector2D(At.X, At.Y) / 100.0);
			// The snow's depth for the material (cm / 510 in red): how far a wader can press it down.
			const float Dp = FMath::Lerp(FMath::Lerp(D[j * DV + i], D[j * DV + i + 1], Tx), FMath::Lerp(D[(j + 1) * DV + i], D[(j + 1) * DV + i + 1], Tx), Ty);
			Colors.Add(FColor(uint8(FMath::Clamp(FMath::RoundToInt32(FMath::Max(Dp, 0.f) / 2.f), 0, 255)), 0, 0, 255));
			FineAt.Add(FIntPoint(I, J));
			Fine.Add(J * FV + I, Index);
			return Index;
		};
		// Open edges of the drawn surface: (a, b) -> the square's other corner, to know which way is out.
		TMap<uint64, TPair<FIntVector, int32>> Edges;
		auto Edge = [&](int32 A, int32 B, int32 Other)
		{
			const uint64 Key = (uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B));
			if (TPair<FIntVector, int32>* Seen = Edges.Find(Key)) ++Seen->Value;
			else Edges.Add(Key, TPair<FIntVector, int32>(FIntVector(A, B, Other), 1));
		};
		for (int32 j = 0; j < DN; ++j)
		{
			for (int32 i = 0; i < DN; ++i)
			{
				const int32 k[4] = { j * DV + i, j * DV + i + 1, (j + 1) * DV + i + 1, (j + 1) * DV + i };
				bool bAny = false, bAll = true;
				float Low = FLT_MAX, High = -FLT_MAX;
				for (const int32 q : k) { bAny |= D[q] > 3.f; bAll &= Z[q] > -FLT_MAX; Low = FMath::Min(Low, Z[q]); High = FMath::Max(High, Z[q]); }
				int32 NumMissing = 0;
				for (const int32 q : k) NumMissing += Z[q] == -FLT_MAX ? 1 : 0;
				// (One corner with nothing under it: the half over the other three is drawn below.)
				if (!bAny || NumMissing > 1) continue;
				// Solid wherever there's snow (cut down to a walkable slope, it never makes a wall to be stuck on).
				if (bAll)
				{
					const int32 a = SolidVertex(i, j), b = SolidVertex(i + 1, j), c = SolidVertex(i + 1, j + 1), d = SolidVertex(i, j + 1);
					Tri(SolidTriangles, SolidPositions, a, b, c, FVector::UpVector);
					Tri(SolidTriangles, SolidPositions, a, c, d, FVector::UpVector);
				}
				// (A square spanning more than this isn't snow: something taller than the bank stands in it. Snow over
				// lower things was sloped above to under a square's rise a square.)
				if (High - Low > float(DriftStep) * 2.f || !bAll)
				{
					if (!CVarDriftHalfSquares.GetValueOnAnyThread()) continue;
					// One corner far off the other three (on the wall's top, or down past its foot): the half of the
					// square the three span is still snow, so the bank's edge runs along the diagonal instead of
					// stepping square by square in a zigzag.
					int32 Odd = INDEX_NONE;
					for (int32 c = 0; c < 4 && Odd == INDEX_NONE; ++c)
					{
						float L = FLT_MAX, H = -FLT_MAX;
						bool bSnow = false;
						for (int32 e = 1; e < 4; ++e) { const int32 q = k[(c + e) % 4]; L = FMath::Min(L, Z[q]); H = FMath::Max(H, Z[q]); bSnow |= D[q] > 3.f; }
						if (bSnow && H - L <= float(DriftStep) * 2.f) Odd = c;
					}
					if (Odd == INDEX_NONE) continue;
					// The odd corner as the plane through the other three would have it, for the heights inside.
					float C[4] = { Z[k[0]], Z[k[1]], Z[k[2]], Z[k[3]] };
					C[Odd] = C[(Odd + 1) % 4] + C[(Odd + 3) % 4] - C[(Odd + 2) % 4];
					const FVector Lo = SamplePosition(Grid, i, j), Hi = SamplePosition(Grid, i + 1, j + 1);
					auto HalfVertex = [&](int32 a, int32 b) -> int32
					{
						// On the square's own edges (shared with its neighbours) as everywhere; inside it, flat over the three.
						// (Not on the two edges meeting at the odd corner: their shared points are pulled toward it.)
						const bool bShared = (b == 0 && Odd != 0 && Odd != 1) || (a == N && Odd != 1 && Odd != 2)
							|| (b == N && Odd != 2 && Odd != 3) || (a == 0 && Odd != 3 && Odd != 0)
							|| (a == N && b == 0 && Odd != 1) || (a == N && b == N && Odd != 2) || (a == 0 && b == N && Odd != 3);
						if (bShared) return Vertex(i * N + a, j * N + b);
						const float Tx = float(a) / N, Ty = float(b) / N;
						const float H = FMath::Lerp(FMath::Lerp(C[0], C[1], Tx), FMath::Lerp(C[3], C[2], Tx), Ty);
						const FVector At(FMath::Lerp(Lo.X, Hi.X, double(Tx)), FMath::Lerp(Lo.Y, Hi.Y, double(Ty)), double(H));
						const int32 Index = Positions.Add(At);
						UVs.Add(FVector2D(At.X, At.Y) / 100.0);
						const float Dp = FMath::Lerp(FMath::Lerp(D[k[0]], D[k[1]], Tx), FMath::Lerp(D[k[3]], D[k[2]], Tx), Ty);
						Colors.Add(FColor(uint8(FMath::Clamp(FMath::RoundToInt32(FMath::Max(Dp, 0.f) / 2.f), 0, 255)), 0, 0, 255));
						FineAt.Add(FIntPoint(i * N + a, j * N + b));
						return Index;
					};
					// Corners: 0 (0,0), 1 (1,0), 2 (1,1), 3 (0,1); which fine squares lie on the three's side, and which
					// the diagonal halves.
					for (int32 b = 0; b < N; ++b) for (int32 a = 0; a < N; ++a)
					{
						const bool bInside = Odd == 0 ? a + b >= N : Odd == 2 ? a + b <= N - 2 : Odd == 1 ? b > a : a > b;
						const bool bHalf = (Odd == 0 || Odd == 2) ? a + b == N - 1 : a == b;
						if (!bInside && !bHalf) continue;
						const int32 v0 = HalfVertex(a, b), v1 = HalfVertex(a + 1, b), v2 = HalfVertex(a + 1, b + 1), v3 = HalfVertex(a, b + 1);
						if (bInside)
						{
							Tri(Triangles, Positions, v0, v1, v2, FVector::UpVector);
							Tri(Triangles, Positions, v0, v2, v3, FVector::UpVector);
							Edge(v0, v1, v2); Edge(v1, v2, v0); Edge(v2, v3, v0); Edge(v3, v0, v2);
							continue;
						}
						// The half on the three's side of the diagonal.
						int32 t[3];
						if (Odd == 0) { t[0] = v1; t[1] = v2; t[2] = v3; }
						else if (Odd == 2) { t[0] = v0; t[1] = v1; t[2] = v3; }
						else if (Odd == 1) { t[0] = v0; t[1] = v2; t[2] = v3; }
						else { t[0] = v0; t[1] = v1; t[2] = v2; }
						Tri(Triangles, Positions, t[0], t[1], t[2], FVector::UpVector);
						Edge(t[0], t[1], t[2]); Edge(t[1], t[2], t[0]); Edge(t[2], t[0], t[1]);
					}
					continue;
				}
				for (int32 b = 0; b < N; ++b) for (int32 a = 0; a < N; ++a)
				{
					const int32 I = i * N + a, J = j * N + b;
					const int32 v0 = Vertex(I, J), v1 = Vertex(I + 1, J), v2 = Vertex(I + 1, J + 1), v3 = Vertex(I, J + 1);
					// Split along the lower diagonal (a fold follows the snow rather than cutting across a crest).
					const bool bOther = FMath::Abs(Positions[v0].Z - Positions[v2].Z) > FMath::Abs(Positions[v1].Z - Positions[v3].Z);
					const int32 p = bOther ? v1 : v0, q = bOther ? v2 : v1, r = bOther ? v3 : v2, s = bOther ? v0 : v3;
					Tri(Triangles, Positions, p, q, r, FVector::UpVector);
					Tri(Triangles, Positions, p, r, s, FVector::UpVector);
					Edge(p, q, r); Edge(q, r, p); Edge(r, s, p); Edge(s, p, r);
				}
			}
		}
		// Normals from the surface round each vertex.
		Normals.Init(FVector::ZeroVector, Positions.Num());
		for (int32 t = 0; t + 2 < Triangles.Num(); t += 3)
		{
			const FVector& A = Positions[Triangles[t]], & B = Positions[Triangles[t + 1]], & C = Positions[Triangles[t + 2]];
			FVector Nrm = FVector::CrossProduct(C - A, B - A);
			if (Nrm.Z < 0.0) Nrm = -Nrm;
			for (int32 e = 0; e < 3; ++e) Normals[Triangles[t + e]] += Nrm;
		}
		for (FVector& Nrm : Normals) Nrm = Nrm.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
		// Skirts: from each open edge straight down, under the ground (or into what stands there).
		const int32 Drawn = Positions.Num();
		for (const TPair<uint64, TPair<FIntVector, int32>>& Pair : Edges)
		{
			if (Pair.Value.Value != 1) continue;
			const int32 A = Pair.Value.Key.X, B = Pair.Value.Key.Y, C = Pair.Value.Key.Z;
			if (A >= Drawn || B >= Drawn) continue;
			auto Bottom = [&](int32 V)
			{
				// Down to the lowest ground or top beside it (so no edge is seen from under, even over a step), at
				// most 3 m.
				const FIntPoint P = FineAt[V];
				const int32 i0 = FMath::Clamp(P.X / N, 0, DV - 1), j0 = FMath::Clamp(P.Y / N, 0, DV - 1);
				double Low = Positions[V].Z - 80.0;
				for (int32 dj = -1; dj <= 2; ++dj) for (int32 di = -1; di <= 2; ++di)
				{
					const int32 x = i0 + di, y = j0 + dj;
					if (x < 0 || y < 0 || x >= DV || y >= DV) continue;
					const int32 q = y * DV + x;
					if (Cell.Kind[q] != Nothing) Low = FMath::Min(Low, double(Cell.Top[q]) - 15.0);
				}
				return FMath::Max(Low, Positions[V].Z - 300.0);
			};
			const double Ba = Bottom(A), Bb = Bottom(B);
			if (Positions[A].Z - Ba < 6.0 && Positions[B].Z - Bb < 6.0) continue;
			FVector Out = FVector::CrossProduct(Positions[B] - Positions[A], FVector::UpVector).GetSafeNormal2D();
			if (FVector::DotProduct(Out, Positions[C] - Positions[A]) > 0.0) Out = -Out;
			const int32 First = Positions.Num();
			const FVector Pa = Positions[A], Pb = Positions[B];
			const FVector2D Ua = UVs[A], Ub = UVs[B];
			const FVector Corners[4] = { Pa, Pb, FVector(Pb.X, Pb.Y, Bb), FVector(Pa.X, Pa.Y, Ba) };
			const FVector2D CornerUVs[4] = { Ua, Ub, Ub, Ua };
			for (int32 c = 0; c < 4; ++c)
			{
				Positions.Add(Corners[c]);
				UVs.Add(CornerUVs[c]);
				Colors.Add(FColor(0, 0, 0, 255));
				Normals.Add(Out);
			}
			Tri(Triangles, Positions, First, First + 1, First + 2, Out);
			Tri(Triangles, Positions, First, First + 2, First + 3, Out);
		}
		Tangents.Init(FProcMeshTangent(1, 0, 0), Positions.Num());
		Cell.Solid = MoveTemp(Solid);
		for (int32 k = 0; k < DV * DV; ++k) if (SolidIndex[k] == INDEX_NONE) Cell.Solid[k] = -FLT_MAX;
	}
	Cell.Triangles = Triangles.Num() / 3;
	if (Triangles.IsEmpty())
	{
		if (Mesh) { Mesh->DestroyComponent(); Cell.Mesh.Reset(); }
		Cell.Solid.Reset();
		return;
	}
	if (!Mesh)
	{
		Mesh = NewObject<UProceduralMeshComponent>(Outside);
		Mesh->bUseAsyncCooking = true;
		Mesh->bUseComplexAsSimpleCollision = true;
		Mesh->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		Mesh->SetMobility(EComponentMobility::Movable);
		Mesh->SetAbsolute(true, true, true);
		Mesh->SetupAttachment(Outside->GetRootComponent());
		Mesh->RegisterComponent();
		Cell.Mesh = Mesh;
	}
	if (!Material.IsValid())
	{
		if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Drift.M_CE_Drift")))
		{
			Material = UMaterialInstanceDynamic::Create(Base, Outside);
		}
		else
		{
			UE_LOG(LogCEWorld, Error, TEXT("Drifts: base material M_CE_Drift missing - run Scripts\\CreateMaterials.ps1"));
		}
	}
	Mesh->CreateMeshSection(0, Positions, Triangles, Normals, UVs, Colors, Tangents, false);
	// The solid surface: collides, never drawn.
	TArray<FVector> SolidNormals;
	SolidNormals.Init(FVector::UpVector, SolidPositions.Num());
	Mesh->CreateMeshSection(1, SolidPositions, SolidTriangles, SolidNormals, TArray<FVector2D>(), TArray<FColor>(), TArray<FProcMeshTangent>(), true);
	Mesh->SetMeshSectionVisible(1, false);
	// Waded hollows reach further than the mesh's own bounds by up to their depth: nothing to widen.
	if (Material.IsValid()) Mesh->SetMaterial(0, Material.Get());
}

float FCEDrifts::SolidHeight(const FIntPoint& Grid, const FCell& Cell, const FVector& At) const
{
	if (Cell.Solid.Num() != DV * DV) return -FLT_MAX;
	const FVector3f Game = CEWorld::ToGamePosition(At);
	const double S = FFormDatabase::CellSize / DN;
	const double U = (Game.X - Grid.X * FFormDatabase::CellSize) / S, V = (Game.Y - Grid.Y * FFormDatabase::CellSize) / S;
	const int32 i = FMath::FloorToInt32(U), j = FMath::FloorToInt32(V);
	if (i < 0 || j < 0 || i >= DN || j >= DN) return -FLT_MAX;
	const float Fx = float(U - i), Fy = float(V - j);
	const float H[4] = { Cell.Solid[j * DV + i], Cell.Solid[j * DV + i + 1], Cell.Solid[(j + 1) * DV + i], Cell.Solid[(j + 1) * DV + i + 1] };
	for (const float h : H) if (h == -FLT_MAX) return -FLT_MAX;
	return FMath::Lerp(FMath::Lerp(H[0], H[1], Fx), FMath::Lerp(H[2], H[3], Fx), Fy);
}

float FCEDrifts::SurfaceAt(const FVector& At) const
{
	const FVector3f Game = CEWorld::ToGamePosition(At);
	const FIntPoint Grid(FMath::FloorToInt32(Game.X / FFormDatabase::CellSize), FMath::FloorToInt32(Game.Y / FFormDatabase::CellSize));
	const FCell* Cell = Data.Find(Grid);
	return Cell && Cell->Mesh.IsValid() ? SolidHeight(Grid, *Cell, At) : -FLT_MAX;
}

void FCEDrifts::LiftOut(const FIntPoint& Grid, const FCell& Cell)
{
	ACEExteriorActor* Outside = Owner.Get();
	UWorld* World = Outside ? Outside->GetWorld() : nullptr;
	if (!World) return;
	// A bank grown (or rebuilt) round someone standing there: up onto it, not shut inside.
	for (TActorIterator<ACharacter> It(World); It; ++It)
	{
		ACharacter* Body = *It;
		if (!Body->HasAuthority() && !Body->IsLocallyControlled()) continue;
		const UCapsuleComponent* Capsule = Body->GetCapsuleComponent();
		if (!Capsule || !Body->GetActorEnableCollision() || Body->GetCharacterMovement() == nullptr || !Body->GetCharacterMovement()->IsMovingOnGround()) continue;
		const FVector At = Body->GetActorLocation();
		const double Feet = At.Z - Capsule->GetScaledCapsuleHalfHeight();
		const float Surface = SolidHeight(Grid, Cell, At);
		if (Surface == -FLT_MAX || Feet >= Surface - 2.0 || Feet < Surface - 2.0 * Capsule->GetScaledCapsuleHalfHeight()) continue;
		Body->SetActorLocation(At + FVector(0, 0, Surface - Feet + 2.0), false, nullptr, ETeleportType::TeleportPhysics);
		UE_LOG(LogCEWorld, Log, TEXT("Drifts: %s lifted %.0f cm out of a bank"), *Body->GetName(), Surface - Feet);
	}
}

void FCEDrifts::UpdateWaders()
{
	UMaterialInstanceDynamic* Mid = Material.Get();
	ACEExteriorActor* Outside = Owner.Get();
	UWorld* World = Outside ? Outside->GetWorld() : nullptr;
	if (!Mid || !World) return;
	FVector View = FVector::ZeroVector;
	if (APlayerController* Viewer = World->GetFirstPlayerController())
	{
		FRotator Rot;
		Viewer->GetPlayerViewPoint(View, Rot);
	}
	// The nearest few within reach of the view press hollows; everyone works out their own (it's only drawn).
	TArray<TPair<double, FVector4f>> Near;
	for (TActorIterator<ACharacter> It(World); It; ++It)
	{
		const ACharacter* Body = *It;
		const UCapsuleComponent* Capsule = Body->GetCapsuleComponent();
		if (!Capsule || Body->IsHidden()) continue;
		const FVector At = Body->GetActorLocation();
		const double Distance = FVector::DistSquared(At, View);
		if (Distance > FMath::Square(4000.0)) continue;
		const double Feet = At.Z - Capsule->GetScaledCapsuleHalfHeight();
		Near.Emplace(Distance, FVector4f(float(At.X), float(At.Y), float(Feet), float(FMath::Max(45.0, Capsule->GetScaledCapsuleRadius() * 2.4))));
	}
	Near.Sort([](const TPair<double, FVector4f>& A, const TPair<double, FVector4f>& B) { return A.Key < B.Key; });
	static const FName Names[8] = { TEXT("Push0"), TEXT("Push1"), TEXT("Push2"), TEXT("Push3"), TEXT("Push4"), TEXT("Push5"), TEXT("Push6"), TEXT("Push7") };
	for (int32 n = 0; n < 8; ++n)
	{
		const FVector4f P = Near.IsValidIndex(n) ? Near[n].Value : FVector4f(0, 0, 0, 0);
		Mid->SetVectorParameterValue(Names[n], FLinearColor(P.X, P.Y, P.Z, P.W));
	}
}

void FCEDrifts::Clear()
{
	for (TPair<FIntPoint, FCell>& Pair : Data)
	{
		if (UProceduralMeshComponent* Mesh = Pair.Value.Mesh.Get())
		{
			Mesh->DestroyComponent();
			if (ACEExteriorActor* Outside = Owner.Get()) Outside->DriftsChanged(Pair.Key);
		}
		Pair.Value.Mesh.Reset();
		Pair.Value.BuiltAmount = -1.f;
		Pair.Value.BuiltKey = 0;
		Pair.Value.Triangles = 0;
	}
}

void FCEDrifts::Update(const TMap<FIntPoint, TObjectPtr<ACECellActor>>& Cells, const FIntPoint& Center, float Amount, bool bSand, const FVector2D& Wind)
{
	if (Owner.IsValid()) AreaOrigin = Owner->GetOrigin();
	// Cells gone (or rebuilt as new actors): their drifts go with them.
	for (auto It = Data.CreateIterator(); It; ++It)
	{
		const TObjectPtr<ACECellActor>* Now = Cells.Find(It->Key);
		if (Now && *Now && It->Value.Actor.Get() == *Now) continue;
		if (It->Value.bPending) continue; // let its work finish first
		if (UProceduralMeshComponent* Mesh = It->Value.Mesh.Get()) Mesh->DestroyComponent();
		It.RemoveCurrent();
	}
	if (!CVarDrifts.GetValueOnGameThread() || Amount <= 0.02f)
	{
		bool bAny = false;
		for (const TPair<FIntPoint, FCell>& Pair : Data) bAny |= Pair.Value.Mesh.IsValid();
		if (bAny) Clear();
		return;
	}
	const int32 Radius = FMath::Max(0, CVarDriftRadius.GetValueOnGameThread());
	// The wind in sixteen directions (a small turn of the weather's wind doesn't rebuild everything).
	const double Angle = FMath::Atan2(Wind.Y, Wind.X);
	const int32 Sector = (FMath::RoundToInt32(Angle / (UE_DOUBLE_PI / 8.0)) % 16 + 16) % 16;
	const FVector2D Blown(FMath::Cos(Sector * UE_DOUBLE_PI / 8.0), FMath::Sin(Sector * UE_DOUBLE_PI / 8.0));
	const uint32 Key = 1 + Sector + 16 * (FMath::Clamp(CVarDriftSides.GetValueOnGameThread(), 1, 3) + 4 * (bSand ? 1 : 0))
		+ 1024 * uint32(FMath::Clamp(CVarDriftMax.GetValueOnGameThread(), 0.f, 1000.f));
	// In tenths: each step rebuilds every mesh (and its collision).
	const float Quantized = FMath::Clamp(FMath::RoundToFloat(Amount * 10.f) / 10.f, 0.f, 1.f);

	// Nearest first.
	TArray<FIntPoint> Order;
	for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Pair : Cells)
	{
		const FIntPoint D = Pair.Key - Center;
		if (Pair.Value && FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) <= Radius) Order.Add(Pair.Key);
	}
	Order.Sort([&](const FIntPoint& A, const FIntPoint& B) { return (A - Center).SizeSquared() < (B - Center).SizeSquared(); });
	const double Deadline = FPlatformTime::Seconds() + CVarDriftSampleMs.GetValueOnGameThread() / 1000.0;
	bool bBuilt = false;
	for (const FIntPoint& Grid : Order)
	{
		ACECellActor* Actor = Cells[Grid];
		FCell& Cell = Data.FindOrAdd(Grid);
		// Ice comes and goes with the weather: what lies over the water then is another thing.
		const bool bFrozenNow = Actor->IsWaterFrozen();
		if (Cell.Actor.Get() != Actor || (Cell.IsSampled() && Cell.bSampledFrozen != bFrozenNow))
		{
			if (Cell.bPending) continue;
			Cell.Actor = Actor;
			Cell.Rows = 0;
			Cell.Top.Reset();
			Cell.Field = FField();
			Cell.bSampledFrozen = bFrozenNow;
		}
		if (!Cell.IsSampled())
		{
			if (FPlatformTime::Seconds() < Deadline) Sample(Grid, Cell, Deadline);
			if (!Cell.IsSampled()) continue;
		}
		if (Cell.bPending)
		{
			if (!Cell.Pending.IsReady()) continue;
			Cell.Field = Cell.Pending.Get();
			// Built again even under the same key: a field worked out again once a neighbour was sampled has banks
			// across the border the old mesh lacked (it kept a wall where the neighbour's samples were unknown).
			Cell.BuiltKey = 0;
			Cell.bPending = false;
		}
		const uint16 Seen = SampledNeighbours(Grid);
		if (Cell.Field.Key != Key || (Seen & ~Cell.NeighboursSeen) != 0)
		{
			if (!Cell.bPending)
			{
				const double F0 = FPlatformTime::Seconds();
				StartField(Grid, Cell, Key, Blown, bSand);
				const double FieldMs = (FPlatformTime::Seconds() - F0) * 1000.0;
				if (FieldMs > 10.0) UE_LOG(LogCEWorld, Log, TEXT("Drifts: cell (%d, %d) took %.0f ms to start its field"), Grid.X, Grid.Y, FieldMs);
			}
			// Until it's done, the old drifts stay (if any).
			continue;
		}
		// One mesh a frame.
		if (!bBuilt && (Cell.BuiltKey != Cell.Field.Key || !FMath::IsNearlyEqual(Cell.BuiltAmount, Quantized) || Cell.bBuiltSand != bSand))
		{
			const double B0 = FPlatformTime::Seconds();
			Build(Grid, Cell, Quantized, bSand);
			LiftOut(Grid, Cell);
			if (ACEExteriorActor* Outside = Owner.Get()) Outside->DriftsChanged(Grid);
			bBuilt = true;
			const double BuildMs = (FPlatformTime::Seconds() - B0) * 1000.0;
			if (BuildMs > 20.0) UE_LOG(LogCEWorld, Log, TEXT("Drifts: cell (%d, %d) took %.0f ms to build"), Grid.X, Grid.Y, BuildMs);
			UE_LOG(LogCEWorld, Verbose, TEXT("Drifts: cell (%d, %d) %s x %.2f, %d triangles"), Grid.X, Grid.Y, bSand ? TEXT("sand") : TEXT("snow"), Quantized, Cell.Triangles);
		}
	}
	UpdateWaders();
	// Cells out of range drop their meshes (the samples stay while the cell's loaded).
	for (TPair<FIntPoint, FCell>& Pair : Data)
	{
		const FIntPoint D = Pair.Key - Center;
		if (FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) <= Radius) continue;
		if (UProceduralMeshComponent* Mesh = Pair.Value.Mesh.Get())
		{
			Mesh->DestroyComponent();
			if (ACEExteriorActor* Outside = Owner.Get()) Outside->DriftsChanged(Pair.Key);
		}
		Pair.Value.Mesh.Reset();
		Pair.Value.BuiltAmount = -1.f;
		Pair.Value.BuiltKey = 0;
	}
}

FString FCEDrifts::Describe() const
{
	FString Out;
	int32 Total = 0;
	for (const TPair<FIntPoint, FCell>& Pair : Data)
	{
		const FCell& C = Pair.Value;
		float Deepest = 0.f;
		for (const float D : C.Field.Depth) Deepest = FMath::Max(Deepest, D);
		Out += FString::Printf(TEXT("\n  (%d, %d): sampled %d/%d rows, field %s, deepest %.0f cm, built x %.2f %s, %d triangles"), Pair.Key.X, Pair.Key.Y,
			C.Rows, DV, C.bPending ? TEXT("working") : (C.Field.Key ? TEXT("ready") : TEXT("none")), Deepest, C.BuiltAmount, C.bBuiltSand ? TEXT("sand") : TEXT("snow"), C.Triangles);
		Total += C.Triangles;
	}
	// Along the player's view (ground only): each sample's kind, top, field depth and built collision, for looking into a
	// bank that came out wrong.
	const UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
	const APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (const APawn* Pawn = PC ? PC->GetPawn() : nullptr)
	{
		const FVector Forward = FVector(PC->GetControlRotation().Vector().X, PC->GetControlRotation().Vector().Y, 0.0).GetSafeNormal();
		Out += TEXT("\n  along the view (m: kind top depth solid over):");
		static const TCHAR* Kinds[] = { TEXT("none"), TEXT("ground"), TEXT("steep"), TEXT("barred"), TEXT("raised"), TEXT("covered") };
		for (int32 Step = 0; Step <= 24; ++Step)
		{
			const FVector At = Pawn->GetActorLocation() + Forward * (Step * 40.0);
			const FVector3f Game = CEWorld::ToGamePosition(At);
			const FIntPoint Grid(FMath::FloorToInt32(Game.X / FFormDatabase::CellSize), FMath::FloorToInt32(Game.Y / FFormDatabase::CellSize));
			const FCell* C = Data.Find(Grid);
			if (!C || !C->IsSampled()) continue;
			const double S = FFormDatabase::CellSize / DN;
			const int32 i = FMath::Clamp(FMath::RoundToInt32((Game.X - Grid.X * FFormDatabase::CellSize) / S), 0, DN), j = FMath::Clamp(FMath::RoundToInt32((Game.Y - Grid.Y * FFormDatabase::CellSize) / S), 0, DN);
			const int32 k = j * DV + i;
			Out += FString::Printf(TEXT("\n    %.1f: %s top %.0f depth %.0f solid %.0f over %.0f"), Step * 0.4, Kinds[FMath::Min<int32>(C->Kind[k], 5)], C->Top[k],
				C->Field.Depth.IsValidIndex(k) ? C->Field.Depth[k] : -1.f, C->Solid.IsValidIndex(k) ? C->Solid[k] : -1.f, C->Over.IsValidIndex(k) ? C->Over[k] : -1.f);
		}
	}
	return FString::Printf(TEXT("Drifts: %d cells, %d triangles%s"), Data.Num(), Total, *Out);
}
