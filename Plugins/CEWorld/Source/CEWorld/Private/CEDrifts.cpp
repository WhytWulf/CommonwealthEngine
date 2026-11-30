// SPDX-License-Identifier: MIT
#include "CEDrifts.h"
#include "Async/Async.h"
#include "CEData/FormDatabase.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEWorldLog.h"
#include "Engine/World.h"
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
		FIntPoint Origin; // global sample index of working (0, 0)
		FVector2f Wind;   // direction blown, in sample axes (game x, game y)
		int32 Sides = 3;
		float MaxDepth = 180.f;
		float Slope = 0.6f;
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
	return CEWorld::ToUnrealPosition(FVector3f(float(Grid.X * FFormDatabase::CellSize + i * S), float(Grid.Y * FFormDatabase::CellSize + j * S), 0.f));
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
			if (!World->LineTraceSingleByObjectType(Hit, FVector(At.X, At.Y, 500000.0), FVector(At.X, At.Y, -500000.0), Objects, Params))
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
				Kind = Steep;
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
	In.Origin = FIntPoint(Grid.X * DN - DriftMargin, Grid.Y * DN - DriftMargin);
	// Unreal y is game -y; samples run along game x and y.
	In.Wind = FVector2f(float(Wind.X), float(-Wind.Y)).GetSafeNormal();
	In.Sides = FMath::Clamp(CVarDriftSides.GetValueOnGameThread(), 1, 3);
	In.MaxDepth = FMath::Max(0.f, CVarDriftMax.GetValueOnGameThread()) * (bSand ? 0.85f : 1.f);
	// Loose snow stands at about 30 degrees and more when packed by the wind, dry sand about 33 (as steep).
	In.Slope = bSand ? 0.62f : 0.65f;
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
		}
	}
	Cell.PendingKey = Key;
	Cell.bPending = true;
	Cell.NeighboursSeen = SampledNeighbours(Grid);
	Cell.Pending = Async(EAsyncExecution::ThreadPool, [In = MoveTemp(In), Key]() -> FField
	{
		auto Idx = [](int32 x, int32 y) { return y * DW + x; };
		auto Known = [&In, &Idx](int32 x, int32 y) { return x >= 0 && y >= 0 && x < DW && y < DW && In.Kind[Idx(x, y)] != Nothing; };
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
				if (Known(x + O[0], y + O[1]) && In.Top[k] - In.Top[Idx(x + O[0], y + O[1])] > 35.f) bFace = true;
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
			float Low = In.Top[Idx(px, py)];
			for (const float s : { -1.5f, 1.5f })
			{
				const FVector2f Q = P + Perp * s;
				const int32 qx = FMath::RoundToInt32(Q.X), qy = FMath::RoundToInt32(Q.Y);
				Low = Known(qx, qy) ? FMath::Min(Low, In.Top[Idx(qx, qy)]) : Low;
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
				Depth[k] = FMath::Min(D, In.MaxDepth);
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
						if (!Known(x + O[0], y + O[1]) || In.Kind[n] == Steep || (In.Kind[n] == Ground && Face[n] && In.Top[n] > In.Top[k] + 35.f)) continue;
						const float Limit = In.Top[n] + Depth[n] + Rise1 - In.Top[k];
						if (Depth[k] > Limit) Depth[k] = FMath::Max(0.f, Limit);
					}
				}
			}
		}
		// Smoothed (over the snow, not into walls).
		TArray<float> Smooth = Depth;
		for (int32 y = From + 1; y + 1 < To; ++y) for (int32 x = From + 1; x + 1 < To; ++x)
		{
			const int32 k = Idx(x, y);
			if (In.Kind[k] != Ground) continue;
			float Sum = 0.f, Weight = 0.f;
			for (int32 dy = -1; dy <= 1; ++dy) for (int32 dx = -1; dx <= 1; ++dx)
			{
				const int32 n = Idx(x + dx, y + dy);
				if ((In.Kind[n] != Ground && In.Kind[n] != Barred) || In.Top[n] > In.Top[k] + 35.f) continue;
				const float Wt = (dx == 0 && dy == 0) ? 2.f : 1.f;
				Sum += Depth[n] * Wt; Weight += Wt;
			}
			Smooth[k] = Weight > 0.f ? Sum / Weight : Depth[k];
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
	TArray<FVector> Positions;
	TArray<int32> Triangles;
	TArray<FVector> Normals;
	TArray<FVector2D> UVs;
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
			else if (Best > -FLT_MAX && (Cell.Top[k] > Best || Cell.Kind[k] == Steep)) Z[k] = Best;
			else Z[k] = Cell.Top[k] - 4.f;
		}
		TArray<int32> Index;
		Index.Init(INDEX_NONE, DV * DV);
		auto Vertex = [&](int32 i, int32 j) -> int32
		{
			const int32 k = j * DV + i;
			if (Index[k] == INDEX_NONE)
			{
				const FVector At = SamplePosition(Grid, i, j);
				Index[k] = Positions.Add(FVector(At.X, At.Y, Z[k]));
				UVs.Add(FVector2D(At.X, At.Y) / 100.0);
			}
			return Index[k];
		};
		for (int32 j = 0; j < DN; ++j)
		{
			for (int32 i = 0; i < DN; ++i)
			{
				const int32 k[4] = { j * DV + i, j * DV + i + 1, (j + 1) * DV + i + 1, (j + 1) * DV + i };
				bool bAny = false, bAll = true;
				float Low = FLT_MAX, High = -FLT_MAX;
				for (const int32 q : k) { bAny |= D[q] > 3.f; bAll &= Z[q] > -FLT_MAX; Low = FMath::Min(Low, Z[q]); High = FMath::Max(High, Z[q]); }
				// (A square spanning more than a metre isn't snow: something tall stands in it.)
				if (!bAny || !bAll || High - Low > 100.f) continue;
				const int32 a = Vertex(i, j), b = Vertex(i + 1, j), c = Vertex(i + 1, j + 1), d = Vertex(i, j + 1);
				// Facing up (front faces wind the other way round from Unreal's cross product).
				auto Tri = [&](int32 A, int32 B, int32 C)
				{
					if (FVector::DotProduct(FVector::CrossProduct(Positions[B] - Positions[A], Positions[C] - Positions[A]), FVector::UpVector) > 0.0) Swap(B, C);
					Triangles.Append({ A, B, C });
				};
				Tri(a, b, c);
				Tri(a, c, d);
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
		Tangents.Init(FProcMeshTangent(1, 0, 0), Positions.Num());
	}
	Cell.Triangles = Triangles.Num() / 3;
	if (Triangles.IsEmpty())
	{
		if (Mesh) { Mesh->DestroyComponent(); Cell.Mesh.Reset(); }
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
	Mesh->CreateMeshSection(0, Positions, Triangles, Normals, UVs, TArray<FColor>(), Tangents, true);
	if (Material.IsValid()) Mesh->SetMaterial(0, Material.Get());
}

void FCEDrifts::Clear()
{
	for (TPair<FIntPoint, FCell>& Pair : Data)
	{
		if (UProceduralMeshComponent* Mesh = Pair.Value.Mesh.Get()) Mesh->DestroyComponent();
		Pair.Value.Mesh.Reset();
		Pair.Value.BuiltAmount = -1.f;
		Pair.Value.BuiltKey = 0;
		Pair.Value.Triangles = 0;
	}
}

void FCEDrifts::Update(const TMap<FIntPoint, TObjectPtr<ACECellActor>>& Cells, const FIntPoint& Center, float Amount, bool bSand, const FVector2D& Wind)
{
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
			bBuilt = true;
			const double BuildMs = (FPlatformTime::Seconds() - B0) * 1000.0;
			if (BuildMs > 20.0) UE_LOG(LogCEWorld, Log, TEXT("Drifts: cell (%d, %d) took %.0f ms to build"), Grid.X, Grid.Y, BuildMs);
			UE_LOG(LogCEWorld, Verbose, TEXT("Drifts: cell (%d, %d) %s x %.2f, %d triangles"), Grid.X, Grid.Y, bSand ? TEXT("sand") : TEXT("snow"), Quantized, Cell.Triangles);
		}
	}
	// Cells out of range drop their meshes (the samples stay while the cell's loaded).
	for (TPair<FIntPoint, FCell>& Pair : Data)
	{
		const FIntPoint D = Pair.Key - Center;
		if (FMath::Max(FMath::Abs(D.X), FMath::Abs(D.Y)) <= Radius) continue;
		if (UProceduralMeshComponent* Mesh = Pair.Value.Mesh.Get()) Mesh->DestroyComponent();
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
	return FString::Printf(TEXT("Drifts: %d cells, %d triangles%s"), Data.Num(), Total, *Out);
}
