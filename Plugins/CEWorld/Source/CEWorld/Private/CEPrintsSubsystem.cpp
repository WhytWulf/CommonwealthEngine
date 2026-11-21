// SPDX-License-Identifier: MIT
#include "CEWorld/CEPrintsSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/Canvas.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "Kismet/KismetMaterialLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialParameterCollection.h"

static TAutoConsoleVariable<bool> CVarPrints(TEXT("ce.Prints"), true, TEXT("Prints in snow and wet ground (feet, things that land or are dragged, shots)."));
static TAutoConsoleVariable<float> CVarPrintSeconds(TEXT("ce.Prints.Seconds"), 8.f, TEXT("How long a print lasts (seconds until it's mostly gone)."));
static TAutoConsoleVariable<int32> CVarPrintLog(TEXT("ce.Prints.Log"), 0, TEXT("1: log each print pressed."));

namespace
{
	/** Bodies to watch, from every world (each world's subsystem takes its own). */
	TArray<TWeakObjectPtr<UPrimitiveComponent>> GTracked;
	constexpr int32 MapSize = 2048;
	constexpr int32 MaxPerFrame = 96;
	/** The fade is drawn in steps this long (a tiny per-frame share would be lost to the map's precision). */
	constexpr double FadeStep = 0.1;
}

void UCEPrintsSubsystem::Add(const UObject* WorldContext, const FCEPrint& Print)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	if (!World || World->GetNetMode() == NM_DedicatedServer || !CVarPrints.GetValueOnGameThread()) return;
	if (UCEPrintsSubsystem* Self = World->GetSubsystem<UCEPrintsSubsystem>())
	{
		if (Self->Pending.Num() < MaxPerFrame * 4) Self->Pending.Add(Print);
	}
}

void UCEPrintsSubsystem::TrackBody(UPrimitiveComponent* Body)
{
	if (Body) GTracked.Add(Body);
}

void UCEPrintsSubsystem::Deinitialize()
{
	GTracked.RemoveAll([this](const TWeakObjectPtr<UPrimitiveComponent>& C) { return !C.IsValid() || C->GetWorld() == GetWorld(); });
	Super::Deinitialize();
}

bool UCEPrintsSubsystem::Prepare()
{
	if (bReady || bFailed) return bReady;
	Target = LoadObject<UTextureRenderTarget2D>(nullptr, TEXT("/CEWorld/Materials/RT_CE_Prints.RT_CE_Prints"));
	UMaterialInterface* StampMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_PrintStamp.M_CE_PrintStamp"));
	UMaterialInterface* FadeMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_PrintFade.M_CE_PrintFade"));
	if (!Target || !StampMaterial || !FadeMaterial)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Prints: RT_CE_Prints / M_CE_PrintStamp / M_CE_PrintFade missing (run Scripts/CreateMaterials.ps1)"));
		bFailed = true;
		return false;
	}
	Fade = UMaterialInstanceDynamic::Create(FadeMaterial, this);
	Stamps.Add(UMaterialInstanceDynamic::Create(StampMaterial, this));
	UKismetRenderingLibrary::ClearRenderTarget2D(this, Target, FLinearColor::Black);
	bReady = true;
	return true;
}

void UCEPrintsSubsystem::Tick(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_DedicatedServer) return;
	static TWeakObjectPtr<UMaterialParameterCollection> Collection;
	if (!Collection.IsValid()) Collection = LoadObject<UMaterialParameterCollection>(nullptr, TEXT("/CEWorld/Materials/MPC_CE_Weather.MPC_CE_Weather"));
	const APlayerController* PC = World->GetFirstPlayerController();
	if (!CVarPrints.GetValueOnGameThread() || !PC || !PC->PlayerCameraManager || !Prepare())
	{
		if (Collection.IsValid()) UKismetMaterialLibrary::SetVectorParameterValue(World, Collection.Get(), TEXT("Prints"), FLinearColor(0, 0, 0, 0));
		Pending.Reset();
		return;
	}
	const FVector Camera = PC->PlayerCameraManager->GetCameraLocation();
	const FVector2D NewCentre(Camera.X, Camera.Y);
	// A jump (a door, fast travel): what's in the map belongs to somewhere else.
	if (!bCentred || FVector2D::Distance(NewCentre, Centre) > Span * 0.3) UKismetRenderingLibrary::ClearRenderTarget2D(this, Target, FLinearColor::Black);
	Centre = NewCentre;
	bCentred = true;
	if (Collection.IsValid()) UKismetMaterialLibrary::SetVectorParameterValue(World, Collection.Get(), TEXT("Prints"), FLinearColor(Centre.X, Centre.Y, Span, 1.f));
	WatchBodies(DeltaSeconds, Camera);
	Draw(World->GetTimeSeconds());
}

void UCEPrintsSubsystem::WatchBodies(float DeltaSeconds, const FVector& Camera)
{
	UWorld* World = GetWorld();
	for (int32 i = GTracked.Num() - 1; i >= 0; --i)
	{
		UPrimitiveComponent* C = GTracked[i].Get();
		if (!C) { GTracked.RemoveAtSwap(i); continue; }
		if (C->GetWorld() != World) continue;
		Bodies.Add(C, FBody{ C->Bounds.Origin, 0.0, FVector(1e12) });
		GTracked.RemoveAtSwap(i);
	}
	if (DeltaSeconds <= 0.f) return;
	const double Reach = Span * 0.4;
	int32 Checked = 0;
	for (auto It = Bodies.CreateIterator(); It; ++It)
	{
		UPrimitiveComponent* C = It.Key().Get();
		if (!C || !C->IsRegistered()) { It.RemoveCurrent(); continue; }
		FBody& B = It.Value();
		const FVector At = C->Bounds.Origin;
		const FVector Moved = At - B.Last;
		B.Last = At;
		if (!C->IsSimulatingPhysics() || !C->IsAnyRigidBodyAwake() || FVector::Dist2D(At, Camera) > Reach || ++Checked > 64)
		{
			B.FallSpeed = 0.0;
			continue;
		}
		const double Fall = -Moved.Z / DeltaSeconds;
		const bool bLanded = B.FallSpeed > 150.0 && Fall < B.FallSpeed * 0.4;
		B.FallSpeed = FMath::Max(Fall, 0.0);
		// Rolling or dragged along the ground: a mark every so often along the way; landing: one, harder.
		const double Along = FVector::Dist2D(At, B.LastMark);
		const FVector Extent = C->Bounds.BoxExtent;
		const double Spacing = FMath::Clamp(FMath::Min(Extent.X, Extent.Y), 4.0, 30.0);
		if (!bLanded && Along < Spacing) continue;
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPrintGround), false, C->GetOwner());
		const FVector Bottom = At - FVector(0, 0, Extent.Z);
		if (!World->LineTraceSingleByChannel(Hit, At, Bottom - FVector(0, 0, 8.0), ECC_WorldStatic, Params) || Hit.ImpactNormal.Z < 0.5) continue;
		B.LastMark = At;
		FCEPrint P;
		P.Shape = ECEPrintShape::Oval;
		P.Location = Hit.ImpactPoint;
		P.Length = float(FMath::Clamp(2.0 * FMath::Max(Extent.X, Extent.Y) * 0.8, 4.0, 400.0));
		P.Width = float(FMath::Clamp(2.0 * FMath::Min(Extent.X, Extent.Y) * 0.8, 4.0, 400.0));
		P.Yaw = Extent.X >= Extent.Y ? 0.f : 90.f; // the box is world-aligned: its long side
		P.Depth = bLanded ? 0.9f : 0.45f;
		P.Strength = bLanded ? 1.f : 0.6f;
		Pending.Add(P);
	}
}

void UCEPrintsSubsystem::Draw(double Now)
{
	UWorld* World = GetWorld();
	const double Seconds = FMath::Max(CVarPrintSeconds.GetValueOnGameThread(), 0.5f);
	// Faded to a tenth after Seconds.
	const double Tau = Seconds / FMath::Loge(10.0);
	const bool bFade = Now >= FadeDue;
	if (!bFade && Pending.IsEmpty()) return;
	UCanvas* Canvas = nullptr;
	FVector2D Size;
	FDrawToRenderTargetContext Context;
	UKismetRenderingLibrary::BeginDrawCanvasToRenderTarget(this, Target, Canvas, Size, Context);
	if (!Canvas)
	{
		Pending.Reset();
		return;
	}
	if (bFade)
	{
		const double Step = FadeDue > 0.0 ? FMath::Min(Now - FadeDue + FadeStep, 1.0) : FadeStep;
		FadeDue = Now + FadeStep;
		Fade->SetScalarParameterValue(TEXT("Amount"), float(1.0 - FMath::Exp(-Step / Tau)));
		Canvas->K2_DrawMaterial(Fade, FVector2D::ZeroVector, Size, FVector2D::ZeroVector, FVector2D::UnitVector);
	}
	const double PerCm = Size.X / Span;
	const double Reach = Span * 0.42;
	int32 Drawn = 0;
	for (const FCEPrint& P : Pending)
	{
		if (Drawn >= MaxPerFrame) break;
		if (FMath::Abs(P.Location.X - Centre.X) > Reach || FMath::Abs(P.Location.Y - Centre.Y) > Reach) continue;
		if (Stamps.Num() <= Drawn) Stamps.Add(UMaterialInstanceDynamic::Create(Stamps[0]->Parent, this));
		UMaterialInstanceDynamic* M = Stamps[Drawn++];
		M->SetScalarParameterValue(TEXT("Shape"), float(uint8(P.Shape)));
		M->SetScalarParameterValue(TEXT("Depth"), P.Depth);
		M->SetScalarParameterValue(TEXT("Strength"), P.Strength);
		// Where in the (repeating) map: u along X, v along Y; the stamp's top (V = 0, the print's front) points to -Y
		// unturned, so it's turned by the yaw plus a quarter.
		const FVector2D Texel(FMath::Fmod(FMath::Fmod(P.Location.X, Span) + Span, Span) * PerCm, FMath::Fmod(FMath::Fmod(P.Location.Y, Span) + Span, Span) * PerCm);
		const FVector2D Box(FMath::Max(P.Width * PerCm, 2.0), FMath::Max(P.Length * PerCm, 2.0));
		const double Half = Box.GetMax() * 0.75;
		// Across the map's edge: drawn again on the other side, where the repeat shows it.
		for (int32 dx = -1; dx <= 1; ++dx)
		{
			for (int32 dy = -1; dy <= 1; ++dy)
			{
				const FVector2D At = Texel + FVector2D(dx, dy) * Size;
				if (At.X + Half < 0.0 || At.X - Half > Size.X || At.Y + Half < 0.0 || At.Y - Half > Size.Y) continue;
				Canvas->K2_DrawMaterial(M, At - Box * 0.5, Box, FVector2D::ZeroVector, FVector2D::UnitVector, P.Yaw + 90.f, FVector2D(0.5, 0.5));
			}
		}
		if (CVarPrintLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Prints: %d at %s, %.0f x %.0f cm, yaw %.0f, depth %.2f"), int32(P.Shape), *P.Location.ToCompactString(), P.Length, P.Width, P.Yaw, P.Depth);
	}
	Pending.Reset();
	UKismetRenderingLibrary::EndDrawCanvasToRenderTarget(this, Context);
}
