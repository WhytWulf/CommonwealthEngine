// SPDX-License-Identifier: MIT
#include "CEWorld/CEWildfire.h"
#include "CEWorld/CELocalLightFog.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEWorldLog.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "Components/PointLightComponent.h"
#include "Misc/Crc.h"

static TAutoConsoleVariable<bool> CVarFire(TEXT("ce.Fire"), true, TEXT("Fires and embers in fire weather."));
static TAutoConsoleVariable<float> CVarFireOverride(TEXT("ce.Fire.Override"), -1.f, TEXT("Fixed fire amount 0..1 (-1 = from the weather)."));
static TAutoConsoleVariable<FString> CVarFireWeathers(TEXT("ce.Fire.Weathers"), TEXT("firestorm,wildfire,inferno"),
	TEXT("Weathers (editor ID contains one of these, comma separated) that set things alight."));
static TAutoConsoleVariable<FString> CVarFireModels(TEXT("ce.Fire.Models"),
	TEXT("treeblasted,treemapleblasted,blastedforestburnt,blastedforestdestroyed,leafpile,deadshrub,branchpile,treefallen,treelog,treestump,")
	TEXT("bramble,creosote,deadtree,-fungal,-lod"),
	TEXT("Model file names (containing one of these, comma separated; '-' excludes) that can catch fire."));
static TAutoConsoleVariable<float> CVarFireChance(TEXT("ce.Fire.Chance"), 0.35f, TEXT("Share of those burning at full fire weather."));
static TAutoConsoleVariable<float> CVarFireHours(TEXT("ce.Fire.Hours"), 2.f, TEXT("Game hours an object burns before it may go out (or catch again)."));
static TAutoConsoleVariable<float> CVarFireRadius(TEXT("ce.Fire.Radius"), 9000.f, TEXT("Fires within this distance (cm) of the viewer."));
static TAutoConsoleVariable<int32> CVarFireMax(TEXT("ce.Fire.Max"), 40, TEXT("Most burning objects (nearest first)."));
static TAutoConsoleVariable<int32> CVarFireLights(TEXT("ce.Fire.Lights"), 8, TEXT("Most fire lights (nearest fires)."));
static TAutoConsoleVariable<float> CVarFireLight(TEXT("ce.Fire.LightCandela"), 80.f, TEXT("A fire's light (candela, before its size)."));
static TAutoConsoleVariable<bool> CVarFireEmbers(TEXT("ce.Fire.Embers"), true, TEXT("Embers blowing through the air in fire weather."));

namespace
{
	const TCHAR* const FireSystemPath = TEXT("/CEWorld/Effects/NS_CE_Fire.NS_CE_Fire");
	const TCHAR* const EmberSystemPath = TEXT("/CEWorld/Effects/NS_CE_Embers.NS_CE_Embers");
	/** The ember volume's size (NS_CE_Embers' spawn box). */
	constexpr double EmberCell = 5000.0;

	/** The same on every machine (unlike FName hashes): from the plugin's name and the local ID. */
	uint32 StableHash(const FFormKey& Key, uint32 Salt)
	{
		uint32 H = FCrc::StrCrc32(*Key.Plugin.ToString().ToLower());
		H = HashCombine(H, Key.LocalId);
		H = HashCombine(H, Salt);
		H ^= H >> 16; H *= 0x7feb352du; H ^= H >> 15; H *= 0x846ca68bu; H ^= H >> 16;
		return H;
	}
	float Unit(uint32 H) { return float(H & 0xFFFFFF) / float(0x1000000); }

	bool MatchesAny(const FString& Text, const FString& List)
	{
		TArray<FString> Words;
		List.ParseIntoArray(Words, TEXT(","));
		for (FString& Word : Words)
		{
			Word.TrimStartAndEndInline();
			if (!Word.IsEmpty() && Text.Contains(Word, ESearchCase::IgnoreCase)) return true;
		}
		return false;
	}
}

bool UCEWildfireComponent::IsFireWeather(const FString& EditorId)
{
	return MatchesAny(EditorId, CVarFireWeathers.GetValueOnGameThread());
}

bool UCEWildfireComponent::ShouldBurn(const FFormKey& Reference, double GameHours, float Amount)
{
	if (Amount <= 0.f || Reference.IsNull()) return false;
	// Each object keeps its own stretches (offset per object), so fires come and go one by one, not all at once.
	const double Hours = FMath::Max(0.25, double(CVarFireHours.GetValueOnGameThread()));
	const int64 Epoch = FMath::FloorToInt64(GameHours / Hours + Unit(StableHash(Reference, 0x5EED)));
	return Unit(StableHash(Reference, uint32(Epoch))) < Amount * CVarFireChance.GetValueOnGameThread();
}

void UCEWildfireComponent::Update(const FVector& Camera, float Amount, const FVector2D& Wind, float WindStrength, double GameHours,
	const TMap<FIntPoint, TObjectPtr<ACECellActor>>& Cells, float DeltaSeconds)
{
	Time += DeltaSeconds;
	const float Override = CVarFireOverride.GetValueOnGameThread();
	if (Override >= 0.f) Amount = Override;
	const bool bOn = CVarFire.GetValueOnGameThread() && Amount > 0.01f;
	if (bOn && !FireSystem && !bLoadFailed)
	{
		FireSystem = LoadObject<UNiagaraSystem>(nullptr, FireSystemPath);
		EmberSystem = LoadObject<UNiagaraSystem>(nullptr, EmberSystemPath);
		bLoadFailed = !FireSystem || !EmberSystem;
		if (bLoadFailed)
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Wildfire: effects missing (%s, %s); run Scripts/CreateEffects.ps1"), FireSystemPath, EmberSystemPath);
		}
	}
	if (!Wind.IsNearlyZero())
	{
		WindRotation = FRotator(0.f, FMath::RadiansToDegrees(FMath::Atan2(Wind.Y, Wind.X)), 0.f);
	}

	// What burns: rechecked every second (and when the viewer has moved a way).
	if (Time >= NextScan || FVector::DistSquared2D(Camera, LastScan) > FMath::Square(1500.0))
	{
		NextScan = Time + 1.0;
		LastScan = Camera;
		struct FCandidate { FFormKey Reference; FBox Box; double DistSq; ACECellActor* Cell; };
		TArray<FCandidate> Want;
		if (bOn && !bLoadFailed)
		{
			const FString Models = CVarFireModels.GetValueOnGameThread().ToLower();
			const double RadiusSq = FMath::Square(double(CVarFireRadius.GetValueOnGameThread()));
			for (const TPair<FIntPoint, TObjectPtr<ACECellActor>>& Cell : Cells)
			{
				if (!Cell.Value) continue;
				for (const ACECellActor::FFlammable& Thing : Cell.Value->GetFlammables(Models))
				{
					const double DistSq = FVector::DistSquared2D(Thing.Box.GetCenter(), Camera);
					if (DistSq <= RadiusSq && ShouldBurn(Thing.Reference, GameHours, Amount))
					{
						Want.Add({ Thing.Reference, Thing.Box, DistSq, Cell.Value.Get() });
					}
				}
			}
			Want.Sort([](const FCandidate& A, const FCandidate& B) { return A.DistSq < B.DistSq; });
			Want.SetNum(FMath::Min(Want.Num(), FMath::Max(0, CVarFireMax.GetValueOnGameThread())));
		}
		const int32 Before = Burning.Num();
		for (int32 i = Burning.Num() - 1; i >= 0; --i)
		{
			if (!Want.ContainsByPredicate([&](const FCandidate& C) { return C.Reference == Burning[i].Reference; }))
			{
				Extinguish(Burning[i]);
				Burning.RemoveAt(i);
			}
		}
		for (const FCandidate& C : Want)
		{
			if (!Burning.ContainsByPredicate([&](const FCEBurning& B) { return B.Reference == C.Reference; }))
			{
				Ignite(C.Reference, C.Box, C.Cell);
			}
		}
		// Lights for the nearest fires only.
		Burning.Sort([&](const FCEBurning& A, const FCEBurning& B) { return FVector::DistSquared(A.LightAt, Camera) < FVector::DistSquared(B.LightAt, Camera); });
		const int32 MaxLights = CVarFireLights.GetValueOnGameThread();
		for (int32 i = 0; i < Burning.Num(); ++i)
		{
			if (Burning[i].Light) Burning[i].Light->SetVisibility(i < MaxLights);
		}
		if (Burning.Num() != Before)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Wildfire: %d burning (fire weather %.2f)"), Burning.Num(), Amount);
		}
	}

	// Fires lean with the wind (their particles push toward local +X); lights flicker.
	const float Candela = CVarFireLight.GetValueOnGameThread();
	for (FCEBurning& Item : Burning)
	{
		for (UNiagaraComponent* Fire : Item.Fires)
		{
			if (Fire && !Fire->GetComponentRotation().Equals(WindRotation, 10.f)) Fire->SetWorldRotation(WindRotation);
		}
		if (Item.Light && Item.Light->IsVisible())
		{
			const float Flicker = 0.72f + 0.18f * FMath::PerlinNoise1D(Time * 5.f + Item.Phase) + 0.1f * FMath::PerlinNoise1D(Time * 13.f + Item.Phase * 2.f);
			Item.Light->SetIntensity(Candela * Item.Size * Flicker * (0.6f + 0.4f * FMath::Clamp(Amount, 0.f, 1.f)));
		}
	}
	UpdateEmbers(Camera, bOn && !bLoadFailed && CVarFireEmbers.GetValueOnGameThread());
}

void UCEWildfireComponent::Ignite(const FFormKey& Reference, const FBox& Box, ACECellActor* Cell)
{
	// A Megaplants (foliage species) tree drawn there burns to a charred snag.
	if (Cell) Cell->SetFoliageCharred(Reference);
	FCEBurning& Item = Burning.AddDefaulted_GetRef();
	Item.Reference = Reference;
	FRandomStream Random(int32(StableHash(Reference, 0xF14E)));
	const FVector Center = Box.GetCenter(), Extent = Box.GetExtent();
	const double Height = Extent.Z * 2.0, Width = FMath::Max(Extent.X, Extent.Y) * 2.0;
	// Standing trunks burn up their height; stumps, logs, piles and brush on top.
	const bool bUpright = Height > 250.0 && Height > Width * 0.8;
	const int32 Count = bUpright ? FMath::Clamp(FMath::RoundToInt(Height / 400.0), 1, 3) : (Width > 450.0 ? 2 : 1);
	const float Scale = bUpright ? FMath::Clamp(float(Height / 700.0), 0.6f, 1.4f) : FMath::Clamp(float(Width / 220.0), 0.5f, 1.4f);
	const FVector Long = Extent.X >= Extent.Y ? FVector(Extent.X, 0, 0) : FVector(0, Extent.Y, 0);
	for (int32 k = 0; k < Count; ++k)
	{
		FVector At;
		if (bUpright)
		{
			At = FVector(Center.X + (Random.FRand() - 0.5) * Extent.X * 0.5, Center.Y + (Random.FRand() - 0.5) * Extent.Y * 0.5,
				Box.Min.Z + Height * (0.3 + 0.6 * (k + Random.FRand()) / Count));
		}
		else
		{
			const double Along = Count == 1 ? (Random.FRand() - 0.5) * 0.4 : (k == 0 ? -0.5 : 0.5);
			At = Center + Long * Along;
			At.Z = Box.Max.Z - FMath::Min(Height * 0.3, 40.0);
		}
		UNiagaraComponent* Fire = NewObject<UNiagaraComponent>(GetOwner());
		Fire->SetAsset(FireSystem);
		Fire->SetAutoDestroy(false);
		Fire->SetWorldLocationAndRotation(At, WindRotation);
		Fire->SetWorldScale3D(FVector(Scale * (0.85f + 0.3f * Random.FRand())));
		Fire->RegisterComponent();
		Fire->Activate(true);
		Item.Fires.Add(Fire);
	}
	Item.Size = Scale * FMath::Sqrt(float(Count));
	Item.Phase = Random.FRand() * 100.f;
	Item.LightAt = FVector(Center.X, Center.Y, Box.Min.Z + FMath::Min(Height * 0.5, 150.0));
	UPointLightComponent* Light = NewObject<UPointLightComponent>(GetOwner());
	Light->SetIntensityUnits(ELightUnits::Candelas);
	Light->SetLightColor(FLinearColor(1.f, 0.42f, 0.12f));
	Light->SetAttenuationRadius(700.f * Item.Size);
	Light->SetSourceRadius(30.f);
	Light->SetCastShadows(false);
	Light->SetIntensity(0.f);
	Light->SetWorldLocation(Item.LightAt);
	Light->SetVolumetricScatteringIntensity(CEWorld::LocalLightFogScatter());
	Light->RegisterComponent();
	Item.Light = Light;
}

void UCEWildfireComponent::Extinguish(FCEBurning& Item)
{
	// The flames stop and what's in the air finishes (then the component goes).
	for (UNiagaraComponent* Fire : Item.Fires)
	{
		if (!Fire) continue;
		Fire->SetAutoDestroy(true);
		Fire->Deactivate();
	}
	Item.Fires.Reset();
	if (Item.Light)
	{
		Item.Light->DestroyComponent();
		Item.Light = nullptr;
	}
}

void UCEWildfireComponent::UpdateEmbers(const FVector& Camera, bool bOn)
{
	const FIntPoint Here(FMath::FloorToInt32(Camera.X / EmberCell), FMath::FloorToInt32(Camera.Y / EmberCell));
	for (auto It = Embers.CreateIterator(); It; ++It)
	{
		const FIntPoint Delta = It.Key() - Here;
		if (!bOn || FMath::Abs(Delta.X) > 1 || FMath::Abs(Delta.Y) > 1 || !It.Value())
		{
			if (UNiagaraComponent* Old = It.Value())
			{
				Old->SetAutoDestroy(true);
				Old->Deactivate();
			}
			It.RemoveCurrent();
		}
		else if (!It.Value()->GetComponentRotation().Equals(WindRotation, 10.f))
		{
			It.Value()->SetWorldRotation(WindRotation);
		}
	}
	if (!bOn || !EmberSystem) return;
	for (int32 dy = -1; dy <= 1; ++dy)
	{
		for (int32 dx = -1; dx <= 1; ++dx)
		{
			const FIntPoint Cell = Here + FIntPoint(dx, dy);
			if (Embers.Contains(Cell)) continue;
			UNiagaraComponent* Volume = NewObject<UNiagaraComponent>(GetOwner());
			Volume->SetAsset(EmberSystem);
			Volume->SetAutoDestroy(false);
			Volume->SetWorldLocationAndRotation(FVector((Cell.X + 0.5) * EmberCell, (Cell.Y + 0.5) * EmberCell, Camera.Z + 300.0), WindRotation);
			Volume->RegisterComponent();
			Volume->Activate(true);
			Embers.Add(Cell, Volume);
		}
	}
}
