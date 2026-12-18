// SPDX-License-Identifier: MIT
// Grown plants: trees and bushes made here, in Unreal, in place of the game's models (ce.Trees.Grown: off, Sanctuary,
// everywhere). Each stands where the original stood and fills about the same space (its model's bounds), grown from a
// seed: a trunk (or a bush's stems) of tapering bark tubes, branches splitting off by the golden angle and bending
// towards the light (conifers' whorls droop), twigs, and leaf or needle cards whose picture is painted here too. The
// bark keeps the original's own material where it has one. Food plants, flowers, vines, grass, stumps, logs and other
// dead wood on the ground stay the game's. A few shapes per model, picked per reference, so neighbours differ; every
// machine grows the same ones (nothing is sent). Wind sways them as it does the game's plants (TexCoord1).
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/PluginHeader.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInstance.h"
#include "MeshDescription.h"
#include "StaticMeshAttributes.h"
#include "TextureResource.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"
#include "PhysicsEngine/BodySetup.h"
#include "Animation/TransformProviderData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Engine/SkeletalMesh.h"
#include "AssetCompilingManager.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Engine/World.h"
#include "Subsystems/WorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<int32> CVarGrown(TEXT("ce.Trees.Grown"), 2,
		TEXT("Trees and bushes grown in Unreal in place of the game's models: 0 off, 1 around Sanctuary, 2 everywhere. Applies to cells loaded after."));
	TAutoConsoleVariable<int32> CVarGrownVariants(TEXT("ce.Trees.Variants"), 3, TEXT("Grown shapes per model (references pick one)."));
	TAutoConsoleVariable<bool> CVarNaniteFoliage(TEXT("ce.Trees.NaniteFoliage"), true,
		TEXT("Where trees and bushes are grown (ce.Trees.Grown): use Unreal plant species with Nanite foliage (Megaplants, Procedural Vegetation Editor plants) found in the project, where there's one of the kind. Applies to cells loaded after."));
	TAutoConsoleVariable<float> CVarFoliageSeason(TEXT("ce.Trees.FoliageSeason"), 1.f,
		TEXT("Foliage species' autumn (Unreal's foliage parameter collection's Season Strength): the Commonwealth's maples turn."));
	TAutoConsoleVariable<float> CVarFoliageHealth(TEXT("ce.Trees.FoliageHealth"), 1.f,
		TEXT("Foliage species' health (the collection's Health; 10 lush, lower browner and sicker)."));
	TAutoConsoleVariable<bool> CVarFoliageLog(TEXT("ce.Trees.FoliageLog"), false, TEXT("Logs the foliage species found and picked."));
	TAutoConsoleVariable<float> CVarGrownLeaves(TEXT("ce.Trees.LeafDensity"), 1.f, TEXT("Grown plants' leaf cards, times. Applies to plants grown after."));

	enum class EForm : uint8 { Broadleaf, Conifer, Dead, Bush, DeadBush };
	enum class ELeaf : uint8 { Broad, Maple, Needle, Small };

	struct FProfile
	{
		EForm Form = EForm::Broadleaf;
		ELeaf Leaf = ELeaf::Broad;
		/** Leaf colours (sRGB). */
		FColor Colors[3] = { FColor(70, 110, 40), FColor(90, 120, 45), FColor(60, 95, 35) };
		float Density = 1.f;
		/** Conifers: a pine's crown (high and round on a bare trunk), not a spruce's cone to the ground. */
		bool bPine = false;
	};

	bool HasAny(const FString& S, std::initializer_list<const TCHAR*> Words)
	{
		for (const TCHAR* W : Words) if (S.Contains(W)) return true;
		return false;
	}

	/** Which plants are grown, and how, by the model's path (lower case data path). */
	bool Classify(uint32 BaseType, const FString& Path, FProfile& Out)
	{
		if (BaseType != CEData::MakeTag("STAT") && BaseType != CEData::MakeTag("TREE")) return false;
		const bool bTree = Path.Contains(TEXT("landscape/trees/"));
		const bool bPlant = Path.Contains(TEXT("landscape/plants/"));
		if (!bTree && !bPlant) return false;
		const FString Name = FPaths::GetBaseFilename(Path);
		// Dead wood on the ground, groups of several trees, distant models; food, flowers, vines, grass.
		if (HasAny(Name, { TEXT("stump"), TEXT("log"), TEXT("root"), TEXT("branchpile"), TEXT("fallen"), TEXT("cluster"), TEXT("lod"), TEXT("debris"),
			TEXT("vine"), TEXT("grass"), TEXT("flower"), TEXT("ivy"), TEXT("moss"), TEXT("fungus"), TEXT("mushroom"), TEXT("leafpile"), TEXT("lily"),
			TEXT("cattail"), TEXT("kelp"), TEXT("reed"), TEXT("fern"), TEXT("thistle"), TEXT("mutfruit"), TEXT("tato"), TEXT("corn"), TEXT("carrot"),
			TEXT("gourd"), TEXT("melon"), TEXT("razorgrain"), TEXT("bloodleaf"), TEXT("tarberry"), TEXT("silt"), TEXT("bean"), TEXT("glow") }))
		{
			return false;
		}
		const bool bDead = HasAny(Name, { TEXT("dead"), TEXT("burnt"), TEXT("blasted"), TEXT("snag"), TEXT("dry") });
		if (bTree)
		{
			if (HasAny(Name, { TEXT("undergrowth") }))
			{
				Out.Form = EForm::Bush;
				Out.Leaf = ELeaf::Broad;
				Out.Colors[0] = FColor(150, 90, 30); Out.Colors[1] = FColor(120, 110, 40); Out.Colors[2] = FColor(165, 60, 30);
				return true;
			}
			if (!HasAny(Name, { TEXT("tree"), TEXT("sapling"), TEXT("cedar"), TEXT("spruce"), TEXT("pine"), TEXT("elm"), TEXT("maple"), TEXT("birch"),
				TEXT("oak"), TEXT("willow"), TEXT("aspen"), TEXT("fir") }))
			{
				return false;
			}
			if (bDead) { Out.Form = EForm::Dead; return true; }
			if (HasAny(Name, { TEXT("spruce"), TEXT("pine"), TEXT("cedar"), TEXT("fir") }))
			{
				Out.Form = EForm::Conifer;
				Out.Leaf = ELeaf::Needle;
				Out.bPine = Name.Contains(TEXT("pine"));
				Out.Colors[0] = FColor(62, 92, 52); Out.Colors[1] = FColor(78, 106, 56); Out.Colors[2] = FColor(88, 100, 50);
				return true;
			}
			Out.Form = EForm::Broadleaf;
			if (Name.Contains(TEXT("chargen")))
			{
				// Before the war: summer green.
				Out.Leaf = ELeaf::Broad;
				Out.Colors[0] = FColor(64, 112, 38); Out.Colors[1] = FColor(84, 128, 44); Out.Colors[2] = FColor(52, 96, 34);
			}
			else if (Name.Contains(TEXT("elm")))
			{
				Out.Leaf = ELeaf::Broad;
				Out.Colors[0] = FColor(150, 130, 45); Out.Colors[1] = FColor(120, 118, 48); Out.Colors[2] = FColor(170, 120, 40);
			}
			else
			{
				// The Commonwealth's maples: autumn.
				Out.Leaf = ELeaf::Maple;
				Out.Colors[0] = FColor(190, 95, 30); Out.Colors[1] = FColor(165, 50, 28); Out.Colors[2] = FColor(200, 150, 45);
			}
			return true;
		}
		// Plants: bushes and shrubs only.
		if (!HasAny(Name, { TEXT("shrub"), TEXT("bush"), TEXT("hedge"), TEXT("holly"), TEXT("privet"), TEXT("forsythia"), TEXT("creosote"),
			TEXT("bramble"), TEXT("boxwood"), TEXT("juniper"), TEXT("sage") }))
		{
			return false;
		}
		if (bDead) { Out.Form = EForm::DeadBush; return true; }
		Out.Form = EForm::Bush;
		Out.Leaf = ELeaf::Small;
		if (Name.Contains(TEXT("holly")))
		{
			Out.Colors[0] = FColor(30, 60, 30); Out.Colors[1] = FColor(40, 72, 34); Out.Colors[2] = FColor(120, 30, 25);
		}
		else if (Name.Contains(TEXT("forsythia")))
		{
			Out.Colors[0] = FColor(200, 170, 50); Out.Colors[1] = FColor(150, 140, 50); Out.Colors[2] = FColor(110, 120, 45);
		}
		else if (Name.Contains(TEXT("bramble")))
		{
			Out.Colors[0] = FColor(80, 70, 35); Out.Colors[1] = FColor(105, 60, 35); Out.Colors[2] = FColor(70, 80, 40);
			Out.Density = 0.6f;
		}
		else if (Name.Contains(TEXT("creosote")))
		{
			Out.Colors[0] = FColor(90, 100, 50); Out.Colors[1] = FColor(110, 110, 55); Out.Colors[2] = FColor(80, 85, 45);
		}
		else
		{
			// Hedges and shrubs gone wild after the war: green going brown.
			Out.Colors[0] = FColor(70, 95, 40); Out.Colors[1] = FColor(110, 100, 45); Out.Colors[2] = FColor(130, 80, 35);
		}
		return true;
	}

	// ---- Painted textures ---------------------------------------------------------------------------------------

	struct FPaintCanvas
	{
		int32 Size;
		TArray<FLinearColor> Pixels; // straight colour, A = coverage
		explicit FPaintCanvas(int32 InSize) : Size(InSize) { Pixels.Init(FLinearColor(0, 0, 0, 0), Size * Size); }
		void Put(int32 X, int32 Y, const FLinearColor& C)
		{
			if (X < 0 || Y < 0 || X >= Size || Y >= Size) return;
			Pixels[Y * Size + X] = FLinearColor(C.R, C.G, C.B, 1.f);
		}
		/** A line of a width (pixels). */
		void Line(FVector2f A, FVector2f B, float Width, const FLinearColor& C)
		{
			const FVector2f D = B - A;
			const float Len = D.Size();
			const int32 Steps = FMath::Max(1, FMath::CeilToInt(Len * 2.f));
			const int32 R = FMath::Max(0, FMath::CeilToInt(Width * 0.5f));
			for (int32 s = 0; s <= Steps; ++s)
			{
				const FVector2f P = A + D * (float(s) / Steps);
				for (int32 y = -R; y <= R; ++y)
					for (int32 x = -R; x <= R; ++x)
						if (FVector2f(x, y).SizeSquared() <= FMath::Square(Width * 0.5f + 0.25f)) Put(FMath::RoundToInt(P.X) + x, FMath::RoundToInt(P.Y) + y, C);
			}
		}
		/** A leaf from Base pointing along Angle: Length long, Width wide; Lobes > 0 for a maple's points. */
		void Leaf(FVector2f Base, float Angle, float Length, float Width, const FLinearColor& C, int32 Lobes)
		{
			const FVector2f Along(FMath::Cos(Angle), FMath::Sin(Angle)), Across(-Along.Y, Along.X);
			const int32 R = FMath::CeilToInt(Length + Width);
			for (int32 y = -R; y <= R; ++y)
			{
				for (int32 x = -R; x <= R; ++x)
				{
					const FVector2f P(x, y);
					const float u = FVector2f::DotProduct(P, Along) / Length, v = FVector2f::DotProduct(P, Across);
					if (u < 0.f || u > 1.f) continue;
					float Half = 0.5f * Width * FMath::Pow(FMath::Sin(PI * u), 0.75f);
					if (Lobes > 0) Half *= 0.7f + 0.3f * FMath::Abs(FMath::Sin(PI * Lobes * u));
					if (FMath::Abs(v) > Half) continue;
					// Darker towards the edge, a pale midrib.
					const float Edge = FMath::Abs(v) / FMath::Max(Half, 0.01f);
					float Shade = FMath::Lerp(1.08f, 0.8f, Edge * Edge) * FMath::Lerp(1.05f, 0.9f, u);
					if (FMath::Abs(v) < 0.7f) Shade *= 1.15f;
					Put(FMath::RoundToInt(Base.X + P.X), FMath::RoundToInt(Base.Y + P.Y), C * Shade);
				}
			}
		}
	};

	FLinearColor Vary(const FColor& C, FRandomStream& R, float Amount = 0.12f)
	{
		const float k = 1.f + R.FRandRange(-Amount, Amount);
		return FLinearColor(C.R / 255.f * k * R.FRandRange(0.94f, 1.06f), C.G / 255.f * k, C.B / 255.f * k * R.FRandRange(0.94f, 1.06f), 1.f);
	}

	/** A cluster of leaves (or a sprig of needles) on a card, centred. */
	void PaintLeaves(FPaintCanvas& Canvas, const FProfile& P, int32 Seed)
	{
		FRandomStream R(Seed);
		const float S = float(Canvas.Size);
		const FVector2f Centre(S * 0.5f, S * 0.5f);
		const FLinearColor Twig(0.16f, 0.11f, 0.07f, 1.f);
		if (P.Leaf == ELeaf::Needle)
		{
			// Sprigs from the card's lower middle fanning up and out, needles both sides.
			for (int32 k = 0; k < 5; ++k)
			{
				const float A = FMath::DegreesToRadians(-90.f + R.FRandRange(-55.f, 55.f));
				const FVector2f From = FVector2f(S * 0.5f, S * 0.92f) + FVector2f(R.FRandRange(-10.f, 10.f), 0.f);
				const FVector2f Dir(FMath::Cos(A), FMath::Sin(A));
				const float Len = S * R.FRandRange(0.55f, 0.8f);
				Canvas.Line(From, From + Dir * Len, 2.f, Twig);
				const FVector2f Side(-Dir.Y, Dir.X);
				for (float t = 6.f; t < Len; t += 2.5f)
				{
					const FVector2f At = From + Dir * t;
					const float NLen = FMath::Lerp(S * 0.09f, S * 0.05f, t / Len);
					for (const float Sgn : { -1.f, 1.f })
					{
						const FVector2f N = (Dir * 0.55f + Side * Sgn).GetSafeNormal();
						Canvas.Line(At, At + N * NLen * R.FRandRange(0.8f, 1.1f), 1.3f, Vary(P.Colors[R.RandRange(0, 2)], R, 0.18f));
					}
				}
			}
			return;
		}
		const bool bSmall = P.Leaf == ELeaf::Small;
		const int32 Count = bSmall ? 70 : 22;
		for (int32 k = 0; k < Count; ++k)
		{
			// Leaves round the middle, each on a stalk from it.
			const float A = R.FRandRange(0.f, 2.f * PI);
			const float D = S * (bSmall ? 0.42f : 0.3f) * FMath::Sqrt(R.FRand());
			const FVector2f Base = Centre + FVector2f(FMath::Cos(A), FMath::Sin(A)) * D;
			const float Length = S * (bSmall ? R.FRandRange(0.07f, 0.11f) : R.FRandRange(0.16f, 0.24f));
			const float Out = A + R.FRandRange(-0.7f, 0.7f);
			if (!bSmall) Canvas.Line(Centre, Base, 1.6f, Twig);
			Canvas.Leaf(Base, Out, Length, Length * (P.Leaf == ELeaf::Maple ? 0.85f : bSmall ? 0.55f : 0.45f), Vary(P.Colors[R.RandRange(0, 2)], R),
				P.Leaf == ELeaf::Maple ? 3 : 0);
		}
	}

	/** Bark for plants whose model has none to lend (bushes): streaky grey-brown. */
	void PaintBark(FPaintCanvas& Canvas, int32 Seed)
	{
		FRandomStream R(Seed);
		TArray<float> Columns;
		Columns.SetNum(Canvas.Size);
		for (float& C : Columns) C = R.FRandRange(0.75f, 1.15f);
		for (int32 y = 0; y < Canvas.Size; ++y)
			for (int32 x = 0; x < Canvas.Size; ++x)
			{
				const float k = Columns[x] * (0.92f + 0.08f * FMath::Sin(y * 0.21f + Columns[(x + 7) % Canvas.Size] * 6.f));
				Canvas.Pixels[y * Canvas.Size + x] = FLinearColor(0.23f * k, 0.18f * k, 0.13f * k, 1.f);
			}
	}

	/** A canvas as a texture with its mips; empty pixels take the painted ones' average colour (no dark fringes). */
	UTexture2D* MakeTexture(UObject* Outer, FPaintCanvas& Canvas, bool bAlpha)
	{
		FLinearColor Sum(0, 0, 0, 0);
		for (const FLinearColor& C : Canvas.Pixels) if (C.A > 0.f) Sum += FLinearColor(C.R, C.G, C.B, 1.f);
		const FLinearColor Fill = Sum.A > 0.f ? Sum / Sum.A : FLinearColor(0.2f, 0.2f, 0.2f, 1.f);
		TArray<FLinearColor> Level = Canvas.Pixels;
		for (FLinearColor& C : Level) if (C.A <= 0.f) C = FLinearColor(Fill.R, Fill.G, Fill.B, 0.f);
		UTexture2D* Texture = NewObject<UTexture2D>(Outer, NAME_None, RF_Transient);
		FTexturePlatformData* Platform = new FTexturePlatformData();
		Platform->SizeX = Platform->SizeY = Canvas.Size;
		Platform->SetNumSlices(1);
		Platform->PixelFormat = PF_B8G8R8A8;
		int32 Size = Canvas.Size, MipIndex = 0;
		while (Size >= 1)
		{
			FTexture2DMipMap* Mip = new FTexture2DMipMap(Size, Size, 1);
			Platform->Mips.Add(Mip);
			Mip->BulkData.Lock(LOCK_READ_WRITE);
			FColor* Dest = reinterpret_cast<FColor*>(Mip->BulkData.Realloc(int64(Size) * Size * sizeof(FColor)));
			for (int32 i = 0; i < Size * Size; ++i)
			{
				const FLinearColor& C = Level[i];
				Dest[i] = FColor(uint8(FMath::Clamp(C.R, 0.f, 1.f) * 255.f), uint8(FMath::Clamp(C.G, 0.f, 1.f) * 255.f), uint8(FMath::Clamp(C.B, 0.f, 1.f) * 255.f),
					bAlpha ? uint8(FMath::Clamp(C.A, 0.f, 1.f) * 255.f) : 255);
			}
			Mip->BulkData.Unlock();
			if (Size == 1) break;
			// Next mip: colour weighted by coverage; coverage nudged up so distant foliage doesn't thin away.
			const int32 Half = Size / 2;
			TArray<FLinearColor> Next;
			Next.SetNum(Half * Half);
			++MipIndex;
			for (int32 y = 0; y < Half; ++y)
				for (int32 x = 0; x < Half; ++x)
				{
					FLinearColor C(0, 0, 0, 0), Plain(0, 0, 0, 0);
					float A = 0.f;
					for (int32 j = 0; j < 4; ++j)
					{
						const FLinearColor& S = Level[(2 * y + j / 2) * Size + 2 * x + j % 2];
						C += S * S.A;
						Plain += S;
						A += S.A;
					}
					const FLinearColor Colour = A > 0.f ? C / A : Plain / 4.f;
					Next[y * Half + x] = FLinearColor(Colour.R, Colour.G, Colour.B, FMath::Min(1.f, A / 4.f * (1.f + 0.12f * MipIndex)));
				}
			Level = MoveTemp(Next);
			Size = Half;
		}
		Texture->SetPlatformData(Platform);
		Texture->bNotOfflineProcessed = true;
		Texture->NeverStream = true;
		Texture->SRGB = true;
		Texture->LODGroup = TEXTUREGROUP_World;
		Texture->UpdateResource();
		return Texture;
	}

	// ---- Growing --------------------------------------------------------------------------------------------------

	enum ESlot : int32 { SlotTrunk, SlotBark, SlotLeaves, SlotCount };

	struct FBuilder
	{
		FMeshDescription Description;
		FStaticMeshAttributes Attributes{ Description };
		TVertexAttributesRef<FVector3f> Positions;
		TVertexInstanceAttributesRef<FVector3f> Normals, Tangents;
		TVertexInstanceAttributesRef<float> Signs;
		TVertexInstanceAttributesRef<FVector2f> UVs;
		struct FTri { FVertexInstanceID A, B, C; };
		TArray<FTri> Tris[SlotCount];
		float MinZ = 0.f, Height = 1.f, Reach = 0.f, Flutter = 0.f;
		bool bWind = true;

		FBuilder()
		{
			Attributes.Register();
			Positions = Attributes.GetVertexPositions();
			Normals = Attributes.GetVertexInstanceNormals();
			Tangents = Attributes.GetVertexInstanceTangents();
			Signs = Attributes.GetVertexInstanceBinormalSigns();
			UVs = Attributes.GetVertexInstanceUVs();
			UVs.SetNumChannels(2);
		}
		FVertexInstanceID Vertex(const FVector3f& P, const FVector3f& N, const FVector3f& T, const FVector2f& UV, bool bLeaf)
		{
			const FVertexID V = Description.CreateVertex();
			Positions[V] = P;
			const FVertexInstanceID I = Description.CreateVertexInstance(V);
			Normals[I] = N;
			Tangents[I] = T;
			Signs[I] = 1.f;
			UVs.Set(I, 0, UV);
			const float Up = FMath::Clamp((P.Z - MinZ) / FMath::Max(Height, 1.f), 0.f, 1.f);
			UVs.Set(I, 1, bWind ? FVector2f(Reach * Up * Up, bLeaf ? Flutter * Up : 0.f) : FVector2f::ZeroVector);
			return I;
		}
		/** A triangle facing Facing (Unreal draws the side its vertices run clockwise round, seen from there). */
		void Tri(int32 Slot, FVertexInstanceID A, FVertexInstanceID B, FVertexInstanceID C, const FVector3f& Facing)
		{
			const FVector3f PA = Positions[Description.GetVertexInstanceVertex(A)], PB = Positions[Description.GetVertexInstanceVertex(B)],
				PC = Positions[Description.GetVertexInstanceVertex(C)];
			if (FVector3f::DotProduct(FVector3f::CrossProduct(PB - PA, PC - PA), Facing) > 0.f) Swap(B, C);
			Tris[Slot].Add({ A, B, C });
		}
		int32 NumTris() const { return Tris[0].Num() + Tris[1].Num() + Tris[2].Num(); }
	};

	struct FGrowth
	{
		const FProfile& P;
		FBuilder& B;
		FRandomStream R;
		/** Where the plant may reach (the original's bounds, a little inside), and the crown's middle (leaf normals). */
		FBox3f Box;
		FVector3f Crown;
		float CrownRadius = 100.f;
		float CardSize = 50.f;
		/** Leaf cards per card length of the finest branches. */
		float LeavesPerCard = 3.5f;
		int32 MaxLevel = 3;
		int32 Cards = 0, MaxCards = 4000;

		FGrowth(const FProfile& InP, FBuilder& InB, int32 Seed) : P(InP), B(InB), R(Seed) {}
		FVector3f Unit() { return FVector3f(R.GetUnitVector()); }

		/** How far from Start along Dir stays inside the box. */
		float Room(const FVector3f& Start, const FVector3f& Dir) const
		{
			float T = FLT_MAX;
			for (int32 a = 0; a < 3; ++a)
			{
				if (FMath::Abs(Dir[a]) < 1e-4f) continue;
				const float Bound = Dir[a] > 0.f ? Box.Max[a] : Box.Min[a];
				T = FMath::Min(T, (Bound - Start[a]) / Dir[a]);
			}
			return FMath::Max(T, 0.f);
		}

		static FVector3f AnyPerpendicular(const FVector3f& D)
		{
			const FVector3f Ref = FMath::Abs(D.Z) < 0.95f ? FVector3f::UpVector : FVector3f::ForwardVector;
			return FVector3f::CrossProduct(D, Ref).GetSafeNormal();
		}

		/** A tapering tube along the points (radii per point), bark tiling round and along it. */
		void Tube(int32 Slot, const TArray<FVector3f>& Pts, const TArray<float>& Rad, int32 Sides)
		{
			if (Pts.Num() < 2) return;
			const float Around = FMath::Max(1.f, FMath::RoundToFloat(2.f * PI * Rad[0] / 60.f));
			const float TileLength = 2.f * PI * FMath::Max(Rad[0], 1.f) / Around;
			TArray<FVertexInstanceID> Prev, Ring;
			FVector3f Side = AnyPerpendicular((Pts[1] - Pts[0]).GetSafeNormal());
			float Along = 0.f;
			for (int32 i = 0; i < Pts.Num(); ++i)
			{
				const FVector3f Dir = (i + 1 < Pts.Num() ? Pts[i + 1] - Pts[i] : Pts[i] - Pts[i - 1]).GetSafeNormal();
				// Carried along (parallel transport), so the tube doesn't twist.
				Side = (Side - Dir * FVector3f::DotProduct(Side, Dir)).GetSafeNormal();
				if (Side.IsNearlyZero()) Side = AnyPerpendicular(Dir);
				const FVector3f Other = FVector3f::CrossProduct(Dir, Side);
				if (i > 0) Along += FVector3f::Dist(Pts[i], Pts[i - 1]);
				Ring.Reset();
				for (int32 s = 0; s <= Sides; ++s)
				{
					const float A = 2.f * PI * s / Sides;
					const FVector3f N = Side * FMath::Cos(A) + Other * FMath::Sin(A);
					const FVector3f T = (Other * FMath::Cos(A) - Side * FMath::Sin(A));
					Ring.Add(B.Vertex(Pts[i] + N * Rad[i], N, T, FVector2f(Around * s / Sides, Along / TileLength), false));
				}
				if (i > 0)
				{
					for (int32 s = 0; s < Sides; ++s)
					{
						const float A = 2.f * PI * (s + 0.5f) / Sides;
						const FVector3f Out = Side * FMath::Cos(A) + Other * FMath::Sin(A);
						B.Tri(Slot, Prev[s], Prev[s + 1], Ring[s + 1], Out);
						B.Tri(Slot, Prev[s], Ring[s + 1], Ring[s], Out);
					}
				}
				Prev = Ring;
			}
		}

		/** A leaf card at At: facing about outwards, lit as part of the crown's round. */
		void Card(const FVector3f& At, float Size)
		{
			if (Cards >= MaxCards) return;
			++Cards;
			const FVector3f Outward = (At - Crown).GetSafeNormal();
			FVector3f Facing = (Outward + Unit() * 0.9f).GetSafeNormal();
			if (Facing.IsNearlyZero()) Facing = FVector3f::UpVector;
			const FVector3f U = AnyPerpendicular(Facing).RotateAngleAxis(R.FRandRange(0.f, 360.f), Facing);
			const FVector3f V = FVector3f::CrossProduct(Facing, U);
			// Normals bent out from the crown's centre (and up a little): the crown shades as one mass, not card by card.
			const FVector3f N = (Outward + FVector3f(0, 0, 0.35f)).GetSafeNormal();
			const float H = Size * 0.5f;
			const FVertexInstanceID A = B.Vertex(At - U * H - V * H, N, U, FVector2f(0, 1), true);
			const FVertexInstanceID Bv = B.Vertex(At + U * H - V * H, N, U, FVector2f(1, 1), true);
			const FVertexInstanceID C = B.Vertex(At + U * H + V * H, N, U, FVector2f(1, 0), true);
			const FVertexInstanceID D = B.Vertex(At - U * H + V * H, N, U, FVector2f(0, 0), true);
			B.Tri(SlotLeaves, A, Bv, C, Facing);
			B.Tri(SlotLeaves, A, C, D, Facing);
		}

		struct FLevel
		{
			int32 MinChildren, MaxChildren;
			float ChildStart;    // children from this far along (0-1)
			float PitchMin, PitchMax; // from the parent's direction, degrees
			float LengthRatio;
			float Gnarl;         // random bend per segment
			float Tropism;       // pull up (+) or down (-) per segment
		};
		FLevel Levels[4];

		void Branch(int32 Slot, const FVector3f& Start, const FVector3f& InDir, float Length, float Radius, int32 Level)
		{
			const FLevel& L = Levels[Level];
			const int32 Segs = Level == 0 ? 10 : Level == 1 ? 7 : Level == 2 ? 5 : 3;
			TArray<FVector3f> Pts;
			TArray<float> Rad;
			TArray<FVector3f> Dirs;
			FVector3f Pos = Start, Dir = InDir.GetSafeNormal();
			const float Step = Length / Segs;
			const float TipRadius = FMath::Max(Radius * 0.25f, 0.3f);
			for (int32 i = 0; i <= Segs; ++i)
			{
				Pts.Add(Pos);
				Rad.Add(FMath::Lerp(Radius, TipRadius, float(i) / Segs));
				Dirs.Add(Dir);
				if (i == Segs) break;
				Dir = (Dir + Unit() * L.Gnarl + FVector3f(0, 0, L.Tropism)).GetSafeNormal();
				// Kept inside the space the original filled: turned back in rather than poking out.
				const FVector3f Next = Pos + Dir * Step;
				if (!Box.IsInsideOrOn(Next) && Level > 0)
				{
					const FVector3f Inward = (FVector3f(Crown.X, Crown.Y, Next.Z) - Next).GetSafeNormal();
					Dir = (Dir + Inward * 1.2f).GetSafeNormal();
				}
				Pos += Dir * Step;
				if (Level == 0 && Pos.Z > Box.Max.Z) break;
			}
			const int32 Sides = Radius > 12.f ? 10 : Radius > 4.f ? 7 : Radius > 1.2f ? 5 : 3;
			Tube(Slot, Pts, Rad, Sides);

			const bool bLeaves = P.Form != EForm::Dead && P.Form != EForm::DeadBush;
			if (bLeaves && Level >= FMath::Max(1, MaxLevel - 1))
			{
				// Leaves along the outer part of the finest branches.
				const float Density = P.Density * CVarGrownLeaves.GetValueOnGameThread() * (Level == MaxLevel || P.Form == EForm::Conifer ? 1.f : 0.6f);
				const int32 Count = FMath::Max(1, FMath::RoundToInt(Length / CardSize * LeavesPerCard * Density));
				for (int32 k = 0; k < Count; ++k)
				{
					const float t = FMath::Lerp(P.Form == EForm::Conifer ? 0.15f : 0.35f, 1.f, R.FRand());
					const float f = t * (Pts.Num() - 1);
					const int32 i = FMath::Min(FMath::FloorToInt(f), Pts.Num() - 2);
					const FVector3f At = FMath::Lerp(Pts[i], Pts[i + 1], f - i) + Unit() * CardSize * 0.25f;
					Card(At, CardSize * R.FRandRange(0.75f, 1.25f));
				}
			}
			if (Level >= MaxLevel) return;
			const FLevel& Child = Levels[Level + 1];
			const int32 Count = R.RandRange(L.MinChildren, L.MaxChildren);
			const float Phase = R.FRandRange(0.f, 360.f);
			for (int32 k = 0; k < Count; ++k)
			{
				const float t = FMath::Lerp(L.ChildStart, 0.97f, (k + R.FRandRange(0.2f, 0.8f)) / Count);
				const float f = t * (Pts.Num() - 1);
				const int32 i = FMath::Min(FMath::FloorToInt(f), Pts.Num() - 2);
				const FVector3f At = FMath::Lerp(Pts[i], Pts[i + 1], f - i);
				const FVector3f PDir = Dirs[i];
				const float Pitch = R.FRandRange(Child.PitchMin, Child.PitchMax);
				const FVector3f Perp = AnyPerpendicular(PDir).RotateAngleAxis(Phase + 137.5f * k + R.FRandRange(-15.f, 15.f), PDir);
				const FVector3f D = (PDir * FMath::Cos(FMath::DegreesToRadians(Pitch)) + Perp * FMath::Sin(FMath::DegreesToRadians(Pitch))).GetSafeNormal();
				float Len = Length * Child.LengthRatio * FMath::Lerp(1.f, 0.45f, t) * R.FRandRange(0.75f, 1.15f);
				if (P.Form == EForm::Conifer && Level == 0)
				{
					// A spruce's cone (whorls long low down, short at the top); a pine's round crown up high.
					const float Shape = P.bPine ? FMath::Sin(PI * FMath::Clamp((t - L.ChildStart) / (1.f - L.ChildStart), 0.f, 1.f) * 0.9f + 0.1f * PI)
						: FMath::Pow(1.f - t, 0.9f);
					Len = CrownRadius * Shape * R.FRandRange(0.8f, 1.1f) + CardSize * 0.3f;
				}
				if (P.Form == EForm::Dead && R.FRand() < 0.35f) Len *= R.FRandRange(0.3f, 0.6f); // snapped off
				Len = FMath::Min(Len, FMath::Max(Room(At, D) * 1.1f, Len * 0.35f));
				const float ChildRadius = FMath::Max(Rad[i] * FMath::Lerp(0.7f, 0.45f, t) * FMath::Sqrt(Len / FMath::Max(Length, 1.f)) * 1.4f, 0.35f);
				if (Len < 4.f) continue;
				Branch(SlotBark, At, D, Len, FMath::Min(ChildRadius, Rad[i] * 0.8f), Level + 1);
			}
		}

		void Grow(const FBox3f& Bounds)
		{
			const FVector3f Size = Bounds.GetSize();
			const float H = Size.Z;
			const float W = 0.5f * (Size.X + Size.Y);
			// A little inside the original's space; the cards stick out by about half their size.
			Box = Bounds.ExpandBy(FVector3f(-0.06f * W, -0.06f * W, -0.03f * H));
			Box.Min.Z = Bounds.Min.Z;
			CrownRadius = 0.5f * FMath::Min(Size.X, Size.Y) * 0.94f;
			const FVector3f Base(0.f, 0.f, Bounds.Min.Z);
			const bool bBush = P.Form == EForm::Bush || P.Form == EForm::DeadBush;
			switch (P.Form)
			{
			case EForm::Conifer:
				CardSize = FMath::Clamp(H * 0.06f, 40.f, 200.f);
				LeavesPerCard = 5.f;
				Levels[0] = { 14, 40, P.bPine ? 0.55f : 0.1f, 0, 0, 1.f, 0.03f, 0.05f };
				Levels[1] = { 5, 8, 0.15f, P.bPine ? 55.f : 78.f, P.bPine ? 85.f : 100.f, 0.f, 0.08f, P.bPine ? 0.02f : -0.06f };
				Levels[2] = { 0, 0, 1.f, 40.f, 60.f, 0.4f, 0.12f, 0.f };
				MaxLevel = 2;
				Levels[0].MinChildren = FMath::Clamp(int32(H * (P.bPine ? 0.45f : 1.f) / 40.f), 10, 48);
				Levels[0].MaxChildren = Levels[0].MinChildren + 6;
				Crown = FVector3f(Bounds.GetCenter().X, Bounds.GetCenter().Y, Bounds.Min.Z + H * (P.bPine ? 0.78f : 0.45f));
				break;
			case EForm::Broadleaf:
				CardSize = FMath::Clamp(H * 0.07f, 30.f, 160.f);
				LeavesPerCard = 4.f;
				Levels[0] = { 6, 9, 0.38f, 0, 0, 1.f, 0.06f, 0.04f };
				Levels[1] = { 4, 6, 0.15f, 35.f, 65.f, 0.62f, 0.14f, 0.07f };
				Levels[2] = { 3, 5, 0.2f, 30.f, 55.f, 0.45f, 0.18f, 0.06f };
				Levels[3] = { 0, 0, 1.f, 30.f, 50.f, 0.42f, 0.22f, 0.04f };
				MaxLevel = H > 500.f ? 3 : 2;
				Crown = FVector3f(Bounds.GetCenter().X, Bounds.GetCenter().Y, Bounds.Min.Z + H * 0.68f);
				break;
			case EForm::Dead:
				CardSize = 0.f;
				Levels[0] = { 3, 6, 0.3f, 0, 0, 1.f, 0.09f, 0.02f };
				Levels[1] = { 2, 5, 0.2f, 25.f, 55.f, 0.55f, 0.22f, 0.05f };
				Levels[2] = { 2, 4, 0.25f, 25.f, 55.f, 0.45f, 0.3f, 0.03f };
				Levels[3] = { 0, 0, 1.f, 25.f, 50.f, 0.4f, 0.35f, 0.f };
				MaxLevel = H > 700.f ? 3 : 2;
				Crown = FVector3f(Bounds.GetCenter().X, Bounds.GetCenter().Y, Bounds.Min.Z + H * 0.7f);
				break;
			default: // bushes
				CardSize = FMath::Clamp(H * 0.24f, 18.f, 75.f);
				Levels[0] = { 3, 5, 0.25f, 0, 0, 1.f, 0.2f, 0.06f };
				Levels[1] = { 2, 4, 0.25f, 25.f, 55.f, 0.5f, 0.25f, 0.04f };
				Levels[2] = { 0, 0, 1.f, 25.f, 50.f, 0.45f, 0.3f, 0.f };
				MaxLevel = 2;
				Crown = FVector3f(Bounds.GetCenter().X, Bounds.GetCenter().Y, Bounds.Min.Z + H * 0.45f);
				break;
			}
			if (bBush)
			{
				// Stems from the ground, splaying out to fill the bush's space.
				const int32 Stems = FMath::Clamp(int32(W / 45.f), 5, 16);
				for (int32 k = 0; k < Stems; ++k)
				{
					const float A = 2.f * PI * (k + R.FRand()) / Stems;
					const FVector3f Out(FMath::Cos(A), FMath::Sin(A), 0.f);
					const FVector3f From = FVector3f(Crown.X, Crown.Y, Bounds.Min.Z) + Out * W * 0.12f * R.FRand();
					const float Pitch = R.FRandRange(15.f, 55.f);
					const FVector3f D = (FVector3f::UpVector * FMath::Cos(FMath::DegreesToRadians(Pitch)) + Out * FMath::Sin(FMath::DegreesToRadians(Pitch))).GetSafeNormal();
					const float Len = FMath::Min(Room(From, D), H * 1.15f) * R.FRandRange(0.8f, 1.f);
					Branch(SlotBark, From, D, Len, FMath::Clamp(H * 0.012f, 0.8f, 4.f), 0);
				}
				return;
			}
			const float Radius = FMath::Clamp(H * (P.Form == EForm::Conifer ? 0.014f : P.Form == EForm::Dead ? 0.016f : 0.018f), 2.5f, 70.f);
			const FVector3f Lean = (FVector3f::UpVector + Unit() * (P.Form == EForm::Dead ? 0.08f : 0.04f)).GetSafeNormal();
			Branch(SlotTrunk, Base - FVector3f(0, 0, 20.f), Lean, H * (P.Form == EForm::Conifer ? 0.98f : 0.9f) + 20.f, Radius, 0);
		}
	};
}

int32 UCEAssetCache::GetGrownPlantsMode()
{
	return CVarGrown.GetValueOnAnyThread();
}

bool UCEAssetCache::IsGrowable(uint32 BaseType, const FString& MeshPath)
{
	FProfile P;
	return Classify(BaseType, MeshPath.ToLower(), P);
}

namespace
{
	/**
	 * A bush that keeps the game's model: one it made solid (a hedge, a shrub wall: a species or grown bush in its place
	 * left it solid where nothing was seen, or let it be walked through), or one a plant grown round its foot wouldn't
	 * cover (long, or off its pivot).
	 */
	bool KeepsOwnBush(const UStaticMesh& Original, const FString& MeshPath)
	{
		const FBox Bounds = Original.GetBounds().GetBox();
		const FVector Size = Bounds.GetSize();
		if (UCEAssetCache::HasSimpleCollision(&Original) || UCEAssetCache::HasCollision(&Original))
		{
			if (CVarFoliageLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Foliage: %s kept as the game's (solid)"), *MeshPath);
			return true;
		}
		const double Wide = FMath::Max(Size.X, Size.Y), Narrow = FMath::Max(1.0, FMath::Min(Size.X, Size.Y));
		const double Off = FVector2D(Bounds.GetCenter().X, Bounds.GetCenter().Y).Size();
		const bool bKeep = Wide > 1.6 * Narrow || Off > 0.25 * Wide;
		if (bKeep && CVarFoliageLog.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Foliage: %s kept as the game's (%.0f x %.0f, %.0f off its pivot)"), *MeshPath, Size.X, Size.Y, Off);
		}
		return bKeep;
	}
}

UStaticMesh* UCEAssetCache::GetGrownPlant(uint32 BaseType, const FString& MeshPath, UStaticMesh* Original, uint32 Seed)
{
	FProfile P;
	if (!Original || !Classify(BaseType, MeshPath.ToLower(), P)) return nullptr;
	const int32 NumVariants = FMath::Clamp(CVarGrownVariants.GetValueOnGameThread(), 1, 8);
	const int32 Variant = int32(Seed % uint32(NumVariants));
	TArray<TObjectPtr<UStaticMesh>>& Grown = GrownPlants.FindOrAdd(MeshPath).Meshes;
	if (Grown.Num() < NumVariants) Grown.SetNum(NumVariants);
	if (Grown[Variant]) return Grown[Variant];

	const FBox Bounds = Original->GetBounds().GetBox();
	const FVector Size = Bounds.GetSize();
	// Lying down (wider than tall) or too small to be worth it.
	if (Size.Z < 40.0 || ((P.Form != EForm::Bush && P.Form != EForm::DeadBush) && Size.Z < 0.6 * FMath::Max(Size.X, Size.Y))) return nullptr;
	if ((P.Form == EForm::Bush || P.Form == EForm::DeadBush) && KeepsOwnBush(*Original, MeshPath)) return nullptr;

	FBuilder B;
	B.MinZ = float(Bounds.Min.Z);
	B.Height = float(Size.Z);
	// Sway as the game's plants of this height (see PrepareGroup): reach rising with the square of the height.
	const float H = B.Height;
	B.Reach = H * FMath::Clamp(0.25f * FMath::Pow(100.f / H, 0.6f), 0.02f, 0.25f);
	if (P.Form == EForm::Dead || P.Form == EForm::DeadBush)
	{
		static IConsoleVariable* Dead = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Wind.DeadTrees"));
		B.Reach *= Dead ? Dead->GetFloat() : 0.3f;
	}
	static IConsoleVariable* FlutterVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Wind.Flutter"));
	B.Flutter = FlutterVar ? FlutterVar->GetFloat() : 2.5f;

	const uint32 PathHash = GetTypeHash(MeshPath);
	FGrowth Growth(P, B, int32(HashCombine(PathHash, uint32(Variant) * 7919u + 17u)));
	Growth.Grow(FBox3f(Bounds));
	if (B.NumTris() == 0) return nullptr;

	// Materials: the original's bark where it has some (its first opaque surface), else painted bark; painted leaves.
	UMaterialInterface* Bark = nullptr;
	for (const FStaticMaterial& M : Original->GetStaticMaterials())
	{
		const UMaterialInstance* Mi = Cast<UMaterialInstance>(M.MaterialInterface);
		if (!Mi) continue;
		const UMaterialInterface* Parent = Mi->Parent;
		if (Parent == GetBaseMaterial(EVariant::OpaqueWind) || Parent == GetBaseMaterial(EVariant::Opaque)
			|| Parent == GetBaseMaterial(EVariant::OpaqueTwoSidedWind) || Parent == GetBaseMaterial(EVariant::OpaqueTwoSided))
		{
			Bark = M.MaterialInterface;
			break;
		}
	}
	if (!Bark)
	{
		if (!GrownBark)
		{
			FPaintCanvas Canvas(64);
			PaintBark(Canvas, 1234);
			UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GetBaseMaterial(EVariant::OpaqueWind), this);
			Mid->SetTextureParameterValue(TEXT("Diffuse"), MakeTexture(this, Canvas, false));
			Mid->SetVectorParameterValue(TEXT("UVTransform"), FLinearColor(0, 0, 1, 1));
			Mid->SetVectorParameterValue(TEXT("Emissive"), FLinearColor(0, 0, 0, 1));
			GrownBark = Mid;
		}
		Bark = GrownBark;
	}
	UMaterialInterface* Leaves = nullptr;
	if (B.Tris[SlotLeaves].Num())
	{
		const FString Key = FString::Printf(TEXT("%d|%s|%s|%s"), int32(P.Leaf), *P.Colors[0].ToHex(), *P.Colors[1].ToHex(), *P.Colors[2].ToHex());
		TObjectPtr<UMaterialInterface>& Found = GrownLeaves.FindOrAdd(Key);
		if (!Found)
		{
			FPaintCanvas Canvas(256);
			PaintLeaves(Canvas, P, int32(GetTypeHash(Key)));
			UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GetBaseMaterial(EVariant::MaskedTwoSidedWind), this);
			Mid->SetTextureParameterValue(TEXT("Diffuse"), MakeTexture(this, Canvas, true));
			Mid->SetVectorParameterValue(TEXT("UVTransform"), FLinearColor(0, 0, 1, 1));
			Mid->SetVectorParameterValue(TEXT("UVScroll"), FLinearColor(0, 0, 0, 0));
			Mid->SetVectorParameterValue(TEXT("UVClamp"), FLinearColor(0, 0, 0, 0));
			Mid->SetVectorParameterValue(TEXT("Emissive"), FLinearColor(0, 0, 0, 1));
			Mid->SetScalarParameterValue(TEXT("AlphaThreshold"), 0.5f);
			Found = Mid;
		}
		Leaves = Found;
	}

	// The sections in use, in slot order.
	UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
	TArray<bool> SlotCollides;
	static const FName SlotNames[SlotCount] = { TEXT("Trunk"), TEXT("Bark"), TEXT("Leaves") };
	for (int32 Slot = 0; Slot < SlotCount; ++Slot)
	{
		if (B.Tris[Slot].IsEmpty()) continue;
		const FPolygonGroupID Group = B.Description.CreatePolygonGroup();
		B.Attributes.GetPolygonGroupMaterialSlotNames()[Group] = SlotNames[Slot];
		for (const FBuilder::FTri& T : B.Tris[Slot]) B.Description.CreateTriangle(Group, { T.A, T.B, T.C });
		Mesh->GetStaticMaterials().Add(FStaticMaterial(Slot == SlotLeaves ? Leaves : Bark, SlotNames[Slot]));
		// Only a tree's trunk is solid (as the game's: you walk through bushes and under branches).
		SlotCollides.Add(Slot == SlotTrunk);
	}
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	Params.bBuildSimpleCollision = false;
	UCEAssetCache::InitUVDensities(*Mesh);
	if (!Mesh->BuildFromMeshDescriptions({ &B.Description }, Params)) return nullptr;
	FCEAssetLoadStats Stats;
	if (SlotCollides.Contains(true)) BuildCollision(*Mesh, SlotCollides, Stats, false);
	WindMeshes.Add(Mesh);
	Grown[Variant] = Mesh;
	UE_LOG(LogCEWorld, Log, TEXT("Grown plant %s (%d of %d): form %d, %.0f cm tall, %d triangles, %d leaf cards"), *MeshPath, Variant + 1, NumVariants,
		int32(P.Form), H, B.NumTris(), Growth.Cards);
	return Mesh;
}

// Nanite foliage species ------------------------------------------------------------------------------------------------

namespace
{
	/** A plant species' kind (EForm) by its asset's name and folder; -1 for parts of plants and plants that aren't trees or bushes. */
	int32 SpeciesKind(const FString& AssetName, const FString& PackagePath)
	{
		const FString N = AssetName.ToLower(), P = PackagePath.ToLower();
		// Parts (twigs, leaves, branches the plants are assembled from), previews, and the ground plants.
		if (N.StartsWith(TEXT("sk_")) || N.StartsWith(TEXT("skm_")) || P.Contains(TEXT("/instances")) || HasAny(N, { TEXT("twig"), TEXT("leaf_0"),
			TEXT("tip_cluster"), TEXT("branch"), TEXT("mannequin"), TEXT("viewport"), TEXT("_lod"), TEXT("debug") })) return -1;
		if (HasAny(N, { TEXT("dead"), TEXT("snag"), TEXT("burnt"), TEXT("bare") })) return int32(EForm::Dead);
		// Shrubs (a low berry bush is one, though Megaplants call it a plant).
		if (HasAny(N, { TEXT("shrub"), TEXT("bush"), TEXT("bilberry"), TEXT("heather"), TEXT("lingonberry"), TEXT("huckleberry"), TEXT("blueberry"),
			TEXT("hazel"), TEXT("hedge"), TEXT("sapling") })) return int32(EForm::Bush);
		if (HasAny(N, { TEXT("fern"), TEXT("nettle"), TEXT("anemone"), TEXT("balsam"), TEXT("bamboo"), TEXT("tropical"), TEXT("grass"), TEXT("plant_"),
			TEXT("flower"), TEXT("bracken"), TEXT("weed") })) return -1;
		if (HasAny(N, { TEXT("pine"), TEXT("spruce"), TEXT("conifer"), TEXT("fir"), TEXT("juniper"), TEXT("cypress"), TEXT("cedar"), TEXT("larch"),
			TEXT("hemlock") })) return int32(EForm::Conifer);
		return int32(EForm::Broadleaf);
	}

	/** Where plant species are looked for: Megaplants (wherever Fab put them), the Procedural Vegetation Editor's plants, our own. */
	bool IsSpeciesFolder(const FString& PackagePath)
	{
		const FString P = PackagePath.ToLower();
		return HasAny(P, { TEXT("megaplant"), TEXT("/proceduralvegetationeditor/"), TEXT("/ceplants"), TEXT("/pve") });
	}
}

USkeletalMesh* UCEAssetCache::GetFoliageSpecies(uint32 BaseType, const FString& MeshPath, UStaticMesh* Original, uint32 Seed, FTransform& OutFit,
	UMaterialInterface*& OutLeaves, bool& bOutLeafy)
{
	OutLeaves = nullptr;
	bOutLeafy = false;
	if (!CVarNaniteFoliage.GetValueOnGameThread() || !Original) return nullptr;
	FProfile P;
	if (!Classify(BaseType, MeshPath.ToLower(), P)) return nullptr;
	if (!bFoliageScanned)
	{
		bFoliageScanned = true;
		TArray<FAssetData> Assets;
		IAssetRegistry::GetChecked().GetAssetsByClass(USkeletalMesh::StaticClass()->GetClassPathName(), Assets, true);
		for (const FAssetData& Asset : Assets)
		{
			const FString Path = Asset.PackagePath.ToString();
			if (!IsSpeciesFolder(Path)) continue;
			const int32 Kind = SpeciesKind(Asset.AssetName.ToString(), Path);
			if (Kind < 0) continue;
			FoliageSpecies[Kind].Add(Asset.GetSoftObjectPath());
			UE_LOG(LogCEWorld, Log, TEXT("Foliage species: %s (%s)"), *Asset.GetSoftObjectPath().ToString(),
				Kind == int32(EForm::Dead) ? TEXT("dead tree") : Kind == int32(EForm::Bush) ? TEXT("bush") : Kind == int32(EForm::Conifer) ? TEXT("conifer") : TEXT("broadleaf"));
		}
		// Where Megaplants have a kind, the Procedural Vegetation Editor's sample plants step aside.
		for (TArray<FSoftObjectPath>& List : FoliageSpecies)
		{
			const bool bAnyMegaplant = List.ContainsByPredicate([](const FSoftObjectPath& P) { return P.ToString().Contains(TEXT("megaplant")); });
			if (bAnyMegaplant) List.RemoveAll([](const FSoftObjectPath& P) { return !P.ToString().Contains(TEXT("megaplant")); });
		}
		for (TArray<FSoftObjectPath>& List : FoliageSpecies) List.Sort([](const FSoftObjectPath& A, const FSoftObjectPath& B) { return A.ToString() < B.ToString(); });
		// All loaded now (the first cell with plants, behind the loading screen), not one by one as cells stream in. In
		// the editor a loaded mesh is still fetched from the derived data cache (built once by -run=CEWarmFoliage):
		// waited for here, quick when it's there.
		const double Start = FPlatformTime::Seconds();
		TArray<UObject*> Loaded;
		for (TArray<FSoftObjectPath>& List : FoliageSpecies)
		{
			for (const FSoftObjectPath& Path : List)
			{
				if (USkeletalMesh* Mesh = Cast<USkeletalMesh>(Path.TryLoad()))
				{
					LoadedFoliage.Add(Path.ToString(), Mesh);
					Loaded.Add(Mesh);
				}
			}
		}
#if WITH_EDITOR
		FAssetCompilingManager::Get().FinishCompilationForObjects(Loaded);
#endif
		UE_LOG(LogCEWorld, Log, TEXT("Foliage: %d species loaded in %.1f s"), Loaded.Num(), FPlatformTime::Seconds() - Start);
	}
	// The kind's species; narrowed to the likeliest where there's a choice: the game's maples (most of its trees, and
	// saplings) are maples, which turn with the season and poor health; other broadleaves the rest. Brambles and dead
	// shrubs are berry bushes and heather (which brown with poor health); holly, privet and hedges stay evergreen.
	const FString Name = FPaths::GetBaseFilename(MeshPath).ToLower();
	TArray<FSoftObjectPath> Choices = FoliageSpecies[P.Form == EForm::DeadBush ? int32(EForm::Bush) : int32(P.Form)];
	if (P.Form == EForm::DeadBush && Choices.Num() == 0) Choices = FoliageSpecies[int32(EForm::Dead)];
	auto Prefer = [&Choices](TFunctionRef<bool(const FString&)> Test)
	{
		TArray<FSoftObjectPath> Matching = Choices.FilterByPredicate([&Test](const FSoftObjectPath& S) { return Test(S.GetAssetName().ToLower()); });
		if (Matching.Num()) Choices = MoveTemp(Matching);
	};
	if (P.Form == EForm::Broadleaf)
	{
		const bool bMaple = Name.Contains(TEXT("maple")) || Name.Contains(TEXT("sapling"));
		Prefer([bMaple](const FString& N) { return N.Contains(TEXT("maple")) == bMaple; });
	}
	else if (P.Form == EForm::Bush || P.Form == EForm::DeadBush)
	{
		const bool bEvergreen = HasAny(Name, { TEXT("holly"), TEXT("privet"), TEXT("hedge"), TEXT("boxwood"), TEXT("juniper") });
		Prefer([bEvergreen](const FString& N) { return bEvergreen ? HasAny(N, { TEXT("huckleberry"), TEXT("oak") }) : HasAny(N, { TEXT("bilberry"), TEXT("heather"), TEXT("lingonberry") }); });
	}
	if (Choices.Num() == 0) return nullptr;
	// What loses its leaves in a bare world (winter): broadleaves and bushes; conifers keep their needles, dead trees
	// have nothing to lose.
	bOutLeafy = P.Form == EForm::Broadleaf || P.Form == EForm::Bush || (P.Form == EForm::DeadBush && FoliageSpecies[int32(EForm::Bush)].Num() > 0);
	// The game's pines are pines and its spruces and cedars spruces, where there are both.
	if (P.Form == EForm::Conifer)
	{
		TArray<FSoftObjectPath> Matching = Choices.FilterByPredicate([&P](const FSoftObjectPath& S)
		{
			const FString N = S.GetAssetName().ToLower();
			return P.bPine ? N.Contains(TEXT("pine")) : (N.Contains(TEXT("spruce")) || N.Contains(TEXT("fir")) || N.Contains(TEXT("cedar")));
		});
		if (Matching.Num()) Choices = MoveTemp(Matching);
	}

	const FBox Bounds = Original->GetBounds().GetBox();
	const FVector Size = Bounds.GetSize();
	// As GetGrownPlant: not lying down, not tiny.
	if (Size.Z < 40.0 || ((P.Form != EForm::Bush && P.Form != EForm::DeadBush) && Size.Z < 0.6 * FMath::Max(Size.X, Size.Y))) return nullptr;
	if ((P.Form == EForm::Bush || P.Form == EForm::DeadBush) && KeepsOwnBush(*Original, MeshPath)) return nullptr;

	// Every machine picks the same (the reference's hash), so nothing is sent.
	FRandomStream Random(int32(Seed ^ 0x5eed5eedu));
	const FSoftObjectPath& Pick = Choices[Random.RandRange(0, Choices.Num() - 1)];
	TObjectPtr<USkeletalMesh>& Mesh = LoadedFoliage.FindOrAdd(Pick.ToString());
	if (!Mesh)
	{
		Mesh = Cast<USkeletalMesh>(Pick.TryLoad());
		if (!Mesh) return nullptr;
#if WITH_EDITOR
		if (Mesh->IsCompiling())
		{
			// Not built yet (run -run=CEWarmFoliage): the game's own plants until it is, rather than waiting on it.
			UE_LOG(LogCEWorld, Warning, TEXT("Foliage species %s is still being built; run the CEWarmFoliage commandlet"), *Pick.ToString());
		}
#endif
#if WITH_EDITOR
		UE_LOG(LogCEWorld, Log, TEXT("Foliage species loaded: %s (%s)"), *Pick.ToString(), Mesh->IsNaniteEnabled() ? TEXT("Nanite") : TEXT("not Nanite"));
#else
		UE_LOG(LogCEWorld, Log, TEXT("Foliage species loaded: %s"), *Pick.ToString());
#endif
	}
#if WITH_EDITOR
	if (Mesh->IsCompiling()) return nullptr;
#endif
	const FBox Species = Mesh->GetImportedBounds().GetBox();
	if (!Species.IsValid || Species.GetSize().Z < 1.0) return nullptr;
	// As tall as the game's (a little varied), standing at its foot: the species' pivot is its trunk's base.
	const double Scale = FMath::Clamp(Size.Z / Species.GetSize().Z * Random.FRandRange(0.9f, 1.1f), 0.15, 6.0);
	const double Sink = 8.0 + 0.02 * Size.Z;
	OutFit = FTransform(FRotator(0.0, Random.FRandRange(0.f, 360.f), 0.0), FVector(0.0, 0.0, Bounds.Min.Z - Species.Min.Z * Scale - Sink), FVector(Scale));
	if (CVarFoliageLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Foliage: %s -> %s, scale %.2f"), *MeshPath, *Pick.GetAssetName(), Scale);
	}
	return Mesh;
}

UTransformProviderData* UCEAssetCache::GetFoliageWind()
{
	if (!bFoliageWindTried)
	{
		bFoliageWindTried = true;
		// The Dynamic Wind plugin's, found by name (it's optional: without it foliage stands still).
		if (UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/DynamicWind.DynamicWindData")))
		{
			FoliageWind = NewObject<UTransformProviderData>(this, Class, NAME_None, RF_Transient);
		}
		else
		{
			UE_LOG(LogCEWorld, Log, TEXT("Foliage: the Dynamic Wind plugin isn't enabled; foliage species won't sway"));
		}
	}
	return FoliageWind;
}

void UCEAssetCache::UpdateFoliageWind(UWorld* World, const FVector& Center, const FVector2D& Direction, float Strength)
{
	UClass* Class = World ? FindObject<UClass>(nullptr, TEXT("/Script/DynamicWind.DynamicWindSubsystem")) : nullptr;
	if (!World || !Class || !Class->IsChildOf(UWorldSubsystem::StaticClass())) return;
	UWorldSubsystem* Subsystem = World->GetSubsystemBase(TSubclassOf<UWorldSubsystem>(Class));
	UFunction* Function = Subsystem ? Subsystem->FindFunction(TEXT("UpdateWindParameters")) : nullptr;
	FStructProperty* Param = Function ? CastField<FStructProperty>(Function->FindPropertyByName(TEXT("Parameters"))) : nullptr;
	if (!Param) return;
	// Called by reflection (the plugin is optional); the parameters start as the plugin's defaults.
	uint8* Buffer = static_cast<uint8*>(FMemory_Alloca_Aligned(Function->ParmsSize, Function->GetMinAlignment()));
	FMemory::Memzero(Buffer, Function->ParmsSize);
	for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It) It->InitializeValue_InContainer(Buffer);
	void* Parameters = Param->ContainerPtrToValuePtr<void>(Buffer);
	auto SetVector = [&](const TCHAR* Name, const FVector& V)
	{
		if (FStructProperty* P = CastField<FStructProperty>(Param->Struct->FindPropertyByName(Name)); P && P->Struct == TBaseStructure<FVector>::Get())
			*P->ContainerPtrToValuePtr<FVector>(Parameters) = V;
	};
	auto SetFloat = [&](const TCHAR* Name, float V)
	{
		if (FFloatProperty* P = CastField<FFloatProperty>(Param->Struct->FindPropertyByName(Name))) *P->ContainerPtrToValuePtr<float>(Parameters) = V;
	};
	SetVector(TEXT("SimulationCenter"), Center);
	SetVector(TEXT("WindDirection"), FVector(Direction.X, Direction.Y, 0.0));
	// Game wind 1 ~ a brisk 15 m/s (the plugin's default); never quite still.
	SetFloat(TEXT("WindSpeed"), 15.f * FMath::Max(Strength, 0.05f));
	SetFloat(TEXT("WindAmplitude"), FMath::Clamp(0.15f + Strength, 0.15f, 1.6f));
	Subsystem->ProcessEvent(Function, Buffer);
	for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It) It->DestroyValue_InContainer(Buffer);
}

void UCEAssetCache::UpdateFoliageLook(UWorld* World, float Wetness)
{
	if (!World) return;
	UMaterialParameterCollection* Collection = LoadObject<UMaterialParameterCollection>(nullptr,
		TEXT("/ProceduralVegetationEditor/SampleAssets/Materials/MaterialFunctions/MPC_GlobalFoliageActor.MPC_GlobalFoliageActor"), nullptr, LOAD_NoWarn | LOAD_Quiet);
	UMaterialParameterCollectionInstance* Instance = Collection ? World->GetParameterCollectionInstance(Collection) : nullptr;
	if (CVarFoliageLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Foliage look: collection %s, instance %s, season %.2f, health %.2f, wet %.2f"), Collection ? TEXT("found") : TEXT("missing"),
			Instance ? TEXT("ok") : TEXT("none"), CVarFoliageSeason.GetValueOnGameThread(), CVarFoliageHealth.GetValueOnGameThread(), Wetness);
	}
	if (!Instance) return;
	Instance->SetScalarParameterValue(TEXT("Season Strength"), CVarFoliageSeason.GetValueOnGameThread());
	Instance->SetScalarParameterValue(TEXT("Health"), CVarFoliageHealth.GetValueOnGameThread());
	Instance->SetScalarParameterValue(TEXT("Global Wetness"), FMath::Clamp(Wetness, 0.f, 1.f));
}

UMaterialInterface* UCEAssetCache::GetHiddenLeaves()
{
	if (!HiddenLeaves)
	{
		HiddenLeaves = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_FoliageHidden.M_CE_FoliageHidden"));
		if (!HiddenLeaves) UE_LOG(LogCEWorld, Warning, TEXT("M_CE_FoliageHidden missing - run Scripts\\CreateMaterials.ps1 (foliage species won't go bare)"));
	}
	return HiddenLeaves;
}

bool UCEAssetCache::IsFoliageLeafSlot(const UMaterialInterface* Material)
{
	if (!Material) return false;
	const FString N = Material->GetName().ToLower();
	return !N.Contains(TEXT("bark")) && HasAny(N, { TEXT("foliage"), TEXT("leaf"), TEXT("leaves"), TEXT("needle"), TEXT("flower"), TEXT("blossom") });
}

UMaterialInterface* UCEAssetCache::GetCharredBark()
{
	if (!CharredBark)
	{
		CharredBark = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_FoliageCharred.M_CE_FoliageCharred"));
		if (!CharredBark) UE_LOG(LogCEWorld, Warning, TEXT("M_CE_FoliageCharred missing - run Scripts\\CreateMaterials.ps1 (burnt foliage species keep their bark)"));
	}
	return CharredBark;
}
