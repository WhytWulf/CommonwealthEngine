// SPDX-License-Identifier: MIT
// Ground grass: what the game scatters over the land where a land texture with grasses (LTEX GNAM -> GRAS) is
// painted, by the grass's density, slope limits and distance from water. Built near the player, a cell at a time, as
// instanced meshes. Grasses are grown in Unreal as clumps of curved blades the size of the game's model, coloured by
// their kind, swaying in the wind materials like the trees; ground clutter (rubble, rocks, twigs, debris) keeps the
// game's own models. ce.Grass 2 uses the game's models for everything, 0 turns it off.

#include "CEWorld/CEGroundGrass.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEDrifts.h"
#include "CEData/FormDatabase.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "StaticMeshAttributes.h"

namespace
{
	TAutoConsoleVariable<int32> CVarGrass(TEXT("ce.Grass"), 1,
		TEXT("Ground grass: 0 none, 1 Unreal-grown grass (the game's models for rubble, rocks and twigs), 2 the game's models. Applies to cells loaded after the change."));
	TAutoConsoleVariable<float> CVarGrassPerQuad(TEXT("ce.Grass.PerQuad"), 3.f,
		TEXT("Ground grass clumps per land quad (128 x 128 game units) at density 100 and full coverage."));
	TAutoConsoleVariable<float> CVarGrassDistance(TEXT("ce.Grass.Distance"), 6000.f, TEXT("How far (cm) ground grass is drawn."));
	TAutoConsoleVariable<bool> CVarGrassShadows(TEXT("ce.Grass.Shadows"), false, TEXT("Ground grass casts shadows (costly)."));
	TAutoConsoleVariable<float> CVarGrassBudgetMs(TEXT("ce.Grass.BudgetMs"), 1.5f, TEXT("Milliseconds a frame for making ground grass components (a cell's are spread over frames)."));
	TAutoConsoleVariable<int32> CVarGrassLog(TEXT("ce.Grass.Log"), 0, TEXT("Logs ground grass built per cell (2: each grass, how it is drawn)."));

	bool GrassHasAny(const FString& S, std::initializer_list<const TCHAR*> Words)
	{
		for (const TCHAR* W : Words) if (S.Contains(W)) return true;
		return false;
	}

	/** A grass's colours (base, tip) by its kind, from its name and model. */
	void GrassColors(const FGrassInfo& G, FLinearColor& Base, FLinearColor& Tip)
	{
		const FString N = (G.EditorId + TEXT(" ") + G.Model).ToLower();
		if (GrassHasAny(N, { TEXT("dried"), TEXT("dry"), TEXT("dead"), TEXT("blasted"), TEXT("hill"), TEXT("valley"), TEXT("cracked"), TEXT("mud"), TEXT("bent"),
			TEXT("wheat"), TEXT("straw"), TEXT("glowing"), TEXT("sand"), TEXT("desert"), TEXT("shrub") }))
		{
			Base = FLinearColor(0.20f, 0.16f, 0.09f);
			Tip = FLinearColor(0.52f, 0.44f, 0.27f);
		}
		else if (GrassHasAny(N, { TEXT("marsh"), TEXT("swamp"), TEXT("bog"), TEXT("reed") }))
		{
			Base = FLinearColor(0.10f, 0.11f, 0.05f);
			Tip = FLinearColor(0.34f, 0.36f, 0.17f);
		}
		else if (GrassHasAny(N, { TEXT("beach"), TEXT("coast"), TEXT("dune") }))
		{
			Base = FLinearColor(0.17f, 0.17f, 0.10f);
			Tip = FLinearColor(0.48f, 0.47f, 0.30f);
		}
		else
		{
			// Forest and other grasses: a muted, wasteland green going to straw at the tips.
			Base = FLinearColor(0.08f, 0.11f, 0.05f);
			Tip = FLinearColor(0.33f, 0.36f, 0.19f);
		}
	}

	UTexture2D* PaintBlade(UObject* Outer, const FLinearColor& Base, const FLinearColor& Tip, int32 Seed)
	{
		// A blade's colour from root to tip, with faint streaks across (rows: v 0 = tip, 1 = root).
		constexpr int32 W = 16, H = 64;
		FRandomStream R(Seed);
		UTexture2D* Texture = UTexture2D::CreateTransient(W, H, PF_B8G8R8A8);
		if (!Texture) return nullptr;
		Texture->SRGB = true;
		FTexture2DMipMap& Mip = Texture->GetPlatformData()->Mips[0];
		FColor* Dest = static_cast<FColor*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
		for (int32 y = 0; y < H; ++y)
		{
			const float T = 1.f - float(y) / float(H - 1); // 1 at the tip
			const FLinearColor Row = FMath::Lerp(Base, Tip, FMath::Pow(T, 0.8f));
			for (int32 x = 0; x < W; ++x)
			{
				const float Streak = 0.9f + 0.2f * R.FRand();
				Dest[y * W + x] = (Row * Streak).GetClamped(0.f, 1.f).ToFColor(true);
			}
		}
		Mip.BulkData.Unlock();
		Texture->UpdateResource();
		return Texture;
	}

	/** Where a grass may grow by the water (its rule; Depth = water height minus ground, units; no water: none). */
	bool WaterAllows(const FGrassInfo& G, bool bWater, float Depth)
	{
		const float Units = G.UnitsFromWater;
		if (!bWater) Depth = -1.0e9f; // no water: the ground's far above any
		const float Above = -Depth; // how far the ground is above the water
		switch (G.WaterRule)
		{
		case 0: return Above >= Units;                       // above, at least
		case 1: return Above >= 0.f && Above <= Units;       // above, at most
		case 2: return Depth >= Units;                       // below, at least
		case 3: return Depth >= 0.f && Depth <= Units;       // below, at most
		case 4: return FMath::Abs(Above) >= Units;           // either, at least
		case 5: return FMath::Abs(Above) <= Units;           // either, at most
		case 6: return Above >= 0.f ? Above <= Units : true; // either, at most above
		case 7: return Above <= 0.f ? Depth <= Units : true; // either, at most below
		default: return true;
		}
	}
}

int32 CEWorld::GroundGrassStyle()
{
	return FMath::Clamp(CVarGrass.GetValueOnAnyThread(), 0, 2);
}

bool CEWorld::IsGrassBlades(const FGrassInfo& Grass)
{
	const FString N = (Grass.EditorId + TEXT(" ") + Grass.Model).ToLower();
	if (GrassHasAny(N, { TEXT("rubble"), TEXT("rock"), TEXT("twig"), TEXT("debris"), TEXT("oyster"), TEXT("trash"), TEXT("pebble"), TEXT("gravel"), TEXT("leaves"),
		TEXT("leaf"), TEXT("litter"), TEXT("bone"), TEXT("brick"), TEXT("hightech"), TEXT("flower"), TEXT("mushroom"), TEXT("fern"), TEXT("asphalt"), TEXT("grassphalt") }))
	{
		return false;
	}
	return GrassHasAny(N, { TEXT("grass"), TEXT("reed"), TEXT("weed"), TEXT("wheat") });
}

UStaticMesh* UCEAssetCache::GetGrassClump(const FGrassInfo& Grass, int32 Variant)
{
	const FString Key = FString::Printf(TEXT("%s|%d"), *Grass.Form.ToString(), Variant);
	if (const TObjectPtr<UStaticMesh>* Found = GrassClumps.Find(Key)) return *Found;
	FRandomStream R(int32(HashCombine(GetTypeHash(Grass.Form), uint32(Variant) * 7919u + 3u)));
	// Its size: the game model's bounds (game units), within reason.
	const FVector3f Size = (Grass.BoundsMax - Grass.BoundsMin) * float(CEWorld::UnitsToCm);
	const float Height = FMath::Clamp(Size.Z > 1.f ? Size.Z : 45.f, 15.f, 160.f);
	const float Spread = FMath::Clamp(0.5f * FMath::Max(Size.X, Size.Y), 10.f, 70.f);

	FMeshDescription Description;
	FStaticMeshAttributes Attributes(Description);
	Attributes.Register();
	TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
	TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
	TVertexInstanceAttributesRef<FVector4f> Colors = Attributes.GetVertexInstanceColors();
	UVs.SetNumChannels(2);
	const FPolygonGroupID Group = Description.CreatePolygonGroup();
	Attributes.GetPolygonGroupMaterialSlotNames()[Group] = TEXT("Blades");
	// Sway (TexCoord1.x, cm at full wind; see the wind material): grass bends far for its size.
	const float Reach = Height * 0.4f;
	const int32 Blades = FMath::Clamp(int32(Spread * Spread / 60.f), 10, 40);
	constexpr int32 Segments = 4;
	for (int32 b = 0; b < Blades; ++b)
	{
		const float A = R.FRandRange(0.f, 2.f * PI);
		const float D = Spread * FMath::Sqrt(R.FRand()) * 0.7f;
		const FVector3f Root(FMath::Cos(A) * D, FMath::Sin(A) * D, -2.f);
		// Outward lean (more at the clump's edge) and a twist so blades face every way.
		const float Lean = FMath::DegreesToRadians(R.FRandRange(4.f, 14.f) + 22.f * D / Spread);
		const FVector3f Out = FVector3f(FMath::Cos(A + R.FRandRange(-0.6f, 0.6f)), FMath::Sin(A + R.FRandRange(-0.6f, 0.6f)), 0.f).GetSafeNormal();
		const float Face = R.FRandRange(0.f, 2.f * PI);
		const FVector3f Across(FMath::Cos(Face), FMath::Sin(Face), 0.f);
		const float Len = Height * R.FRandRange(0.55f, 1.f);
		const float Width = FMath::Clamp(Height * 0.035f, 0.6f, 2.5f) * R.FRandRange(0.7f, 1.3f);
		FVertexInstanceID Prev[2];
		for (int32 s = 0; s <= Segments; ++s)
		{
			const float T = float(s) / Segments;
			// Curving over as it rises (the lean grows with the square of the height).
			const FVector3f P = Root + FVector3f(0, 0, Len * T * FMath::Cos(Lean * T)) + Out * (Len * FMath::Sin(Lean) * T * T);
			const float HalfW = Width * (1.f - 0.85f * T);
			FVertexInstanceID Now[2];
			for (int32 Side = 0; Side < 2; ++Side)
			{
				const FVertexID V = Description.CreateVertex();
				Positions[V] = P + Across * (Side ? HalfW : -HalfW);
				const FVertexInstanceID I = Description.CreateVertexInstance(V);
				// Lit mostly from above, as a meadow is (blade normals alone make it speckle).
				Normals[I] = (FVector3f::UpVector * 0.75f + Out * 0.25f).GetSafeNormal();
				UVs.Set(I, 0, FVector2f(Side ? 1.f : 0.f, 1.f - T));
				UVs.Set(I, 1, FVector2f(Reach * T * T, 0.6f * T));
				Colors[I] = FVector4f(1, 1, 1, 1);
				Now[Side] = I;
			}
			if (s > 0)
			{
				Description.CreateTriangle(Group, { Prev[0], Now[0], Now[1] });
				Description.CreateTriangle(Group, { Prev[0], Now[1], Prev[1] });
			}
			Prev[0] = Now[0];
			Prev[1] = Now[1];
		}
	}
	// Its material: painted blades (shade varied per variant by the grass's colour range), two-sided, swaying.
	FLinearColor Base, Tip;
	GrassColors(Grass, Base, Tip);
	const float Shade = 1.f + FMath::Clamp(Grass.ColorRange, 0.f, 1.f) * 0.35f * (Variant - 1);
	UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GetBaseMaterial(EVariant::OpaqueTwoSidedWind), this);
	Mid->SetTextureParameterValue(TEXT("Diffuse"), PaintBlade(this, Base * Shade, Tip * Shade, int32(GetTypeHash(Key))));
	Mid->SetVectorParameterValue(TEXT("UVTransform"), FLinearColor(0, 0, 1, 1));
	Mid->SetVectorParameterValue(TEXT("Emissive"), FLinearColor(0, 0, 0, 1));

	UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
	Mesh->GetStaticMaterials().Add(FStaticMaterial(Mid, TEXT("Blades")));
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	Params.bBuildSimpleCollision = false;
	InitUVDensities(*Mesh);
	if (!Mesh->BuildFromMeshDescriptions({ &Description }, Params)) return nullptr;
	WindMeshes.Add(Mesh);
	GrassClumps.Add(Key, Mesh);
	UE_LOG(LogCEWorld, Log, TEXT("Grass clump %s (%s) %d: %d blades, %.0f cm tall, %.0f cm across"), *Grass.EditorId, *Grass.Form.ToString(), Variant, Blades, Height, Spread * 2.f);
	return Mesh;
}

struct FCEGrassPending
{
	FIntPoint Cell;
	TSharedPtr<const FCEGroundCover> Cover; // keeps the grass infos alive
	TArray<TPair<const FGrassInfo*, int32>> Kinds; // grass and variant
	TArray<TArray<FTransform>> Transforms;
	int32 Next = 0;
	int32 Instances = 0, Components = 0;
	double PlaceMs = 0.0, MakeMs = 0.0;
	int32 Frames = 0;
};

void ACEExteriorActor::DriftsChanged(const FIntPoint& Grid)
{
	TArray<TWeakObjectPtr<UHierarchicalInstancedStaticMeshComponent>>* Made = GrassCells.Find(Grid);
	if (!Made) return;
	if (GrassPending.IsValid() && GrassPending->Cell == Grid) GrassPending.Reset();
	for (const TWeakObjectPtr<UHierarchicalInstancedStaticMeshComponent>& W : *Made)
	{
		if (UHierarchicalInstancedStaticMeshComponent* C = W.Get()) { GrassComponents.Remove(C); C->DestroyComponent(); }
	}
	GrassCells.Remove(Grid); // made again (the nearest cell without grass gets it)
}

void ACEExteriorActor::ClearGroundGrass()
{
	GrassPending.Reset();
	for (UHierarchicalInstancedStaticMeshComponent* C : GrassComponents) if (C) C->DestroyComponent();
	GrassComponents.Reset();
	GrassCells.Reset();
}

void ACEExteriorActor::UpdateGroundGrass(const FVector& Camera)
{
	if (CEWorld::GroundGrassStyle() == 0) { if (GrassComponents.Num()) ClearGroundGrass(); return; }
	const FVector3f Game = CEWorld::ToGamePosition(Camera);
	const FIntPoint Here(FMath::FloorToInt(Game.X / FFormDatabase::CellSize), FMath::FloorToInt(Game.Y / FFormDatabase::CellSize));
	// A cell's grass being made: on with it (a little a frame), then the next.
	if (GrassPending.IsValid())
	{
		const FIntPoint Cell = GrassPending->Cell;
		const bool bGone = !Cells.Contains(Cell) || !GrassCells.Contains(Cell) || FMath::Max(FMath::Abs(Cell.X - Here.X), FMath::Abs(Cell.Y - Here.Y)) > 2;
		if (bGone) GrassPending.Reset();
		else if (!ContinueGroundGrass(FMath::Max(0.0005, double(CVarGrassBudgetMs.GetValueOnGameThread()) / 1000.0))) return;
	}
	// Cells far off (or unloaded) let theirs go.
	TArray<FIntPoint> Gone;
	for (const TPair<FIntPoint, TArray<TWeakObjectPtr<UHierarchicalInstancedStaticMeshComponent>>>& C : GrassCells)
	{
		const bool bFar = FMath::Max(FMath::Abs(C.Key.X - Here.X), FMath::Abs(C.Key.Y - Here.Y)) > 2;
		if (bFar || !Cells.Contains(C.Key)) Gone.Add(C.Key);
	}
	for (const FIntPoint& G : Gone)
	{
		for (const TWeakObjectPtr<UHierarchicalInstancedStaticMeshComponent>& W : GrassCells[G])
		{
			if (UHierarchicalInstancedStaticMeshComponent* C = W.Get()) { GrassComponents.Remove(C); C->DestroyComponent(); }
		}
		GrassCells.Remove(G);
	}
	// The nearest cell within reach without its grass yet gets it (one a frame).
	const float Reach = FMath::Max(1000.f, CVarGrassDistance.GetValueOnGameThread());
	const int32 Ring = FMath::Clamp(FMath::CeilToInt(Reach / float(FFormDatabase::CellSize * CEWorld::UnitsToCm)), 1, 2);
	FIntPoint Best;
	double BestDistance = TNumericLimits<double>::Max();
	for (int32 dy = -Ring; dy <= Ring; ++dy)
		for (int32 dx = -Ring; dx <= Ring; ++dx)
		{
			const FIntPoint G(Here.X + dx, Here.Y + dy);
			if (GrassCells.Contains(G)) continue;
			const TObjectPtr<ACECellActor>* Cell = Cells.Find(G);
			if (!Cell || !*Cell) continue;
			// Nearest edge of the cell to the camera.
			const float Cx = FMath::Clamp(Game.X, float(G.X * FFormDatabase::CellSize), float((G.X + 1) * FFormDatabase::CellSize));
			const float Cy = FMath::Clamp(Game.Y, float(G.Y * FFormDatabase::CellSize), float((G.Y + 1) * FFormDatabase::CellSize));
			const double Distance = FVector2D(Cx - Game.X, Cy - Game.Y).Size() * CEWorld::UnitsToCm;
			if (Distance > Reach || Distance >= BestDistance) continue;
			Best = G;
			BestDistance = Distance;
		}
	if (BestDistance == TNumericLimits<double>::Max()) return;
	GrassCells.Add(Best);
	const TSharedPtr<const FCEGroundCover> Cover = Cells[Best]->GetGroundCover();
	if (Cover) BuildGroundGrass(Cover);
}

void ACEExteriorActor::BuildGroundGrass(const TSharedPtr<const FCEGroundCover>& CoverPtr)
{
	const double Start = FPlatformTime::Seconds();
	const FCEGroundCover& Cover = *CoverPtr;
	constexpr int32 N = FLandData::Size;
	constexpr int32 Q = FLandData::QuadrantSize;
	const FLandData& Land = Cover.Land;
	const bool bHeights = Land.Heights.Num() == N * N;
	auto Height = [&](int32 Row, int32 Col)
	{
		Row = FMath::Clamp(Row, 0, N - 1);
		Col = FMath::Clamp(Col, 0, N - 1);
		return bHeights ? Land.Heights[Row * N + Col] : Cover.DefaultHeight;
	};
	auto HeightAt = [&](float Row, float Col)
	{
		const int32 R0 = FMath::FloorToInt(Row), C0 = FMath::FloorToInt(Col);
		const float Fr = Row - R0, Fc = Col - C0;
		return FMath::Lerp(FMath::Lerp(Height(R0, C0), Height(R0, C0 + 1), Fc), FMath::Lerp(Height(R0 + 1, C0), Height(R0 + 1, C0 + 1), Fc), Fr);
	};
	const FVector3f Origin(Cover.Grid.X * FFormDatabase::CellSize, Cover.Grid.Y * FFormDatabase::CellSize, 0.f);
	const float PerQuad = FMath::Max(0.f, CVarGrassPerQuad.GetValueOnGameThread());
	FRandomStream R(int32(HashCombine(GetTypeHash(Cover.Grid), 0x6A5Du)));
	constexpr int32 Variants = 3;
	// Per grass and variant: its instances.
	TMap<TPair<FFormKey, int32>, TArray<FTransform>> Placed;
	TMap<FFormKey, const FGrassInfo*> Infos;
	for (int32 q = 0; q < 4; ++q)
	{
		const FLandData::FQuadrant& Quadrant = Land.Quadrants[q];
		const int32 Row0 = q >= 2 ? Q - 1 : 0;
		const int32 Col0 = (q & 1) ? Q - 1 : 0;
		for (int32 r = 0; r < Q - 1; ++r)
			for (int32 c = 0; c < Q - 1; ++c)
			{
				// How much of each texture shows over this quad (layers painted over the base, in order).
				TArray<TPair<FFormKey, float>, TInlineAllocator<8>> Shown;
				Shown.Emplace(Quadrant.Base, 1.f);
				for (const FLandData::FLayer& Layer : Quadrant.Layers)
				{
					float W = 0.f;
					if (Layer.Weights.Num() == Q * Q)
					{
						W = 0.25f * (Layer.Weights[r * Q + c] + Layer.Weights[r * Q + c + 1] + Layer.Weights[(r + 1) * Q + c] + Layer.Weights[(r + 1) * Q + c + 1]);
					}
					if (W <= 0.f) continue;
					for (TPair<FFormKey, float>& S : Shown) S.Value *= 1.f - W;
					Shown.Emplace(Layer.Texture, W);
				}
				for (const TPair<FFormKey, float>& S : Shown)
				{
					const TArray<FGrassInfo>* Grasses = S.Value > 0.05f ? Cover.Grasses.Find(S.Key) : nullptr;
					if (!Grasses) continue;
					for (const FGrassInfo& G : *Grasses)
					{
						const float Expected = S.Value * G.Density / 100.f * PerQuad;
						int32 Count = FMath::FloorToInt(Expected);
						if (R.FRand() < Expected - Count) ++Count;
						for (int32 k = 0; k < Count; ++k)
						{
							const float Row = Row0 + r + R.FRand(), Col = Col0 + c + R.FRand();
							const float Z = HeightAt(Row, Col);
							// Slope (degrees) from the ground's normal.
							const FVector3f Normal = FVector3f(HeightAt(Row, Col - 0.5f) - HeightAt(Row, Col + 0.5f), HeightAt(Row - 0.5f, Col) - HeightAt(Row + 0.5f, Col), FLandData::Spacing).GetSafeNormal();
							const float Slope = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Normal.Z, -1.f, 1.f)));
							if (Slope < G.MinSlope || Slope > G.MaxSlope) continue;
							if (!WaterAllows(G, Cover.bWater, Cover.WaterHeight - Z)) continue;
							const FVector Where = CEWorld::ToUnrealPosition(Origin + FVector3f(Col * FLandData::Spacing, Row * FLandData::Spacing, Z)) + GetOrigin();
							FQuat Turn = FQuat(FVector::UpVector, R.FRandRange(0.f, 2.f * PI));
							if (G.Flags & 0x4) Turn = FQuat::FindBetweenNormals(FVector::UpVector, FVector(CEWorld::ToUnrealDirection(Normal))) * Turn;
							const float Tall = 1.f + R.FRandRange(-1.f, 1.f) * FMath::Clamp(G.HeightRange, 0.f, 0.8f);
							const FVector Scale = (G.Flags & 0x2) ? FVector(Tall) : FVector(1.0, 1.0, Tall);
							Placed.FindOrAdd({ G.Form, R.RandRange(0, Variants - 1) }).Add(FTransform(Turn, Where, Scale));
							Infos.Add(G.Form, &G);
						}
					}
				}
			}
	}
	TSharedRef<FCEGrassPending> Pending = MakeShared<FCEGrassPending>();
	Pending->Cell = Cover.Grid;
	Pending->Cover = CoverPtr;
	for (TPair<TPair<FFormKey, int32>, TArray<FTransform>>& P : Placed)
	{
		Pending->Kinds.Add({ Infos[P.Key.Key], P.Key.Value });
		Pending->Transforms.Add(MoveTemp(P.Value));
	}
	Pending->PlaceMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	GrassPending = Pending;
}

bool ACEExteriorActor::ContinueGroundGrass(double BudgetSeconds)
{
	FCEGrassPending& Pending = *GrassPending;
	const double Start = FPlatformTime::Seconds();
	UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache();
	const int32 Style = CEWorld::GroundGrassStyle();
	const float Reach = FMath::Max(1000.f, CVarGrassDistance.GetValueOnGameThread());
	TArray<TWeakObjectPtr<UHierarchicalInstancedStaticMeshComponent>>* Out = GrassCells.Find(Pending.Cell);
	++Pending.Frames;
	// At least one a frame, so a slow one (a clump mesh made the first time) still gets done.
	while (Pending.Next < Pending.Kinds.Num() && (Pending.Next == 0 || FPlatformTime::Seconds() - Start < BudgetSeconds || Out == nullptr))
	{
		const int32 i = Pending.Next++;
		if (!Out) continue;
		const FGrassInfo& G = *Pending.Kinds[i].Key;
		const int32 Variant = Pending.Kinds[i].Value;
		const TArray<FTransform>& Transforms = Pending.Transforms[i];
		const bool bBlades = Style == 1 && CEWorld::IsGrassBlades(G);
		UStaticMesh* Mesh = bBlades ? Cache->GetGrassClump(G, Variant) : Cache->FindMesh(G.Model);
		if (CVarGrassLog.GetValueOnGameThread() >= 2 && Variant == 0)
		{
			UE_LOG(LogCEWorld, Log, TEXT("  grass %s (%s) %s: %s, %d placed"), *G.EditorId, *G.Form.ToString(), *G.Model, bBlades ? TEXT("blades") : Mesh ? TEXT("game model") : TEXT("no model"), Transforms.Num());
		}
		if (!Mesh) continue;
		// Under a drift deeper than about half its height: buried (blades poked out of the banks).
		TArray<FTransform> Shown;
		const TArray<FTransform>* Use = &Transforms;
		if (Drifts.IsValid())
		{
			const float Tall = Mesh->GetBounds().BoxExtent.Z * 2.f;
			Shown.Reserve(Transforms.Num());
			for (const FTransform& T : Transforms)
			{
				const float Surface = Drifts->SurfaceAt(T.GetLocation());
				if (Surface != -FLT_MAX && Surface - T.GetLocation().Z > 0.4f * Tall * T.GetScale3D().Z) continue;
				Shown.Add(T);
			}
			Use = &Shown;
			if (Shown.IsEmpty()) continue;
		}
		UHierarchicalInstancedStaticMeshComponent* H = NewObject<UHierarchicalInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
		H->SetStaticMesh(Mesh);
		H->SetMobility(EComponentMobility::Static);
		H->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		H->SetCastShadow(CVarGrassShadows.GetValueOnGameThread());
		H->SetCullDistances(int32(Reach * 0.8f), int32(Reach));
		H->bAffectDistanceFieldLighting = false;
		// Not attached: static, where the actor's root moves (placed in world space anyway).
		H->RegisterComponent();
		H->AddInstances(*Use, false, true);
		GrassComponents.Add(H);
		Out->Add(H);
		Pending.Instances += Use->Num();
		++Pending.Components;
	}
	Pending.MakeMs += (FPlatformTime::Seconds() - Start) * 1000.0;
	if (Pending.Next < Pending.Kinds.Num()) return false;
	if (CVarGrassLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Ground grass for cell %d,%d: %d instances in %d components, %.1f ms placing, %.1f ms making over %d frames"), Pending.Cell.X, Pending.Cell.Y,
			Pending.Instances, Pending.Components, Pending.PlaceMs, Pending.MakeMs, Pending.Frames);
	}
	GrassPending.Reset();
	return true;
}
