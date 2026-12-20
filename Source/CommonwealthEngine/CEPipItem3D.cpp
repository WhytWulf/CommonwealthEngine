// SPDX-License-Identifier: MIT
#include "CEPipItem3D.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWeaponModel.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PreviewScene.h"
#include "Rendering/DrawElements.h"
#include "Styling/SlateBrush.h"

static TAutoConsoleVariable<float> CVarPipItemExposure(TEXT("ce.PipBoy.ItemExposure"), 1.2f, TEXT("Brightness of the Pip-Boy INV page's 3D item."));
static TAutoConsoleVariable<float> CVarPipItemSway(TEXT("ce.PipBoy.ItemSway"), 25.f, TEXT("How far (degrees) the Pip-Boy's 3D item turns back and forth."));

FCEPipItem3D::FCEPipItem3D(UGameInstance* GameInstance)
{
	Scene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(false)
		.SetTransactional(false).SetEditor(false).SetOwningGameInstance(GameInstance));
	Capture = NewObject<USceneCaptureComponent2D>(GetTransientPackage());
	// HDR colour with what's covered in alpha (see M_CE_WorkshopIcon), not the final image.
	Capture->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
	Capture->bCaptureEveryFrame = false;
	Capture->bCaptureOnMovement = false;
	Capture->FOVAngle = 20.f;
	Capture->ShowFlags.SetFog(false);
	Capture->ShowFlags.SetAtmosphere(false);
	Capture->ShowFlags.SetMotionBlur(false);
	Capture->ShowFlags.SetDepthOfField(false);
	Capture->ShowFlags.SetEyeAdaptation(false);
	Capture->ShowFlags.SetBloom(false);
	Capture->PostProcessSettings.bOverride_AutoExposureMethod = true;
	Capture->PostProcessSettings.AutoExposureMethod = EAutoExposureMethod::AEM_Manual;
	Capture->PostProcessSettings.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	Capture->PostProcessSettings.AutoExposureApplyPhysicalCameraExposure = false;
	Capture->PostProcessSettings.bOverride_AutoExposureBias = true;
	Capture->PostProcessSettings.AutoExposureBias = 0.f;
	Capture->PostProcessBlendWeight = 1.f;
	Scene->AddComponent(Capture, FTransform::Identity);
	auto AddLight = [this](const FRotator& Direction, float Lux)
	{
		UDirectionalLightComponent* Light = NewObject<UDirectionalLightComponent>(GetTransientPackage());
		Light->SetIntensity(Lux);
		Light->SetCastShadows(false);
		Scene->AddComponent(Light, FTransform(Direction));
	};
	AddLight(FRotator(-45.0, 35.0, 0.0), 3.2f);
	AddLight(FRotator(-20.0, -120.0, 0.0), 1.6f);
	AddLight(FRotator(-30.0, 180.0, 0.0), 1.2f);
	Target = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
	Target->RenderTargetFormat = RTF_RGBA16f;
	Target->ClearColor = FLinearColor(0.f, 0.f, 0.f, 1.f);
	Target->InitAutoFormat(Size, Size);
	Target->UpdateResourceImmediate(true);
	Capture->TextureTarget = Target;
	if (UMaterialInterface* Icon = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_WorkshopIcon.M_CE_WorkshopIcon")))
	{
		Material = UMaterialInstanceDynamic::Create(Icon, GetTransientPackage());
		Material->SetTextureParameterValue(TEXT("Icon"), Target);
		Brush = MakeShared<FSlateBrush>();
		Brush->SetResourceObject(Material);
		Brush->ImageSize = FVector2D(Size, Size);
		Brush->DrawAs = ESlateBrushDrawType::Image;
	}
	else
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Pip-Boy item: M_CE_WorkshopIcon is missing (run Scripts/CreateMaterials.ps1)"));
	}
}

FCEPipItem3D::~FCEPipItem3D()
{
	Clear();
	Scene.Reset();
}

void FCEPipItem3D::Clear()
{
	for (UStaticMeshComponent* M : Shown)
	{
		if (M && Scene) Scene->RemoveComponent(M);
	}
	Shown.Reset();
	bHasItem = false;
	Bounds = FBox(ForceInit);
}

void FCEPipItem3D::SetMono(bool bMono)
{
	if (Material) Material->SetScalarParameterValue(TEXT("Mono"), bMono ? 1.f : 0.f);
}

const FSlateBrush* FCEPipItem3D::GetBrush() const
{
	return bHasItem ? Brush.Get() : nullptr;
}

void FCEPipItem3D::Tick(const FCEGameData& Data, UCEAssetCache& Cache, const FFormKey& InItem, const TArray<FFormKey>& InMods, float DeltaSeconds)
{
	if (!Brush || !Capture) return;
	if (InItem != Item || InMods != Mods)
	{
		Clear();
		Item = InItem;
		Mods = InMods;
		Time = 0.f;
		// Its parts: a weapon put together from its mods; anything else its world model.
		TArray<FCEWeaponPart> Parts;
		FItemRecordInfo Info;
		FString Error;
		if (!Item.IsNull() && CEWorld::ReadItem(Data, Item, Info))
		{
			if (Info.Kind == EItemKind::Weapon) CEWorld::AssembleWeapon(Data, Item, Parts, Error, Mods);
			if (Parts.IsEmpty() && !Info.Model.IsEmpty())
			{
				FCEWeaponPart Whole;
				Whole.Model = Info.Model;
				Parts.Add(Whole);
			}
		}
		TArray<FString> Paths;
		for (const FCEWeaponPart& P : Parts) Paths.AddUnique(P.Model);
		FCEAssetLoadStats Stats;
		if (Paths.Num()) Cache.LoadMeshes(Paths, Stats);
		const TMap<FString, FString> Swaps = Parts.Num() ? CEWorld::ReadMaterialSwaps(Data, CEWorld::MaterialSwapsOf(Data, Item, Mods)) : TMap<FString, FString>();
		for (const FCEWeaponPart& P : Parts)
		{
			UStaticMesh* Mesh = Cache.FindMesh(P.Model);
			if (!Mesh) continue;
			UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(GetTransientPackage());
			C->SetStaticMesh(Mesh);
			Cache.ApplyMaterialSwaps(*C, Swaps);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->SetCastShadow(false);
			const FTransform Local = CEWorld::ToUnrealTransform(P.Transform.Rotation, P.Transform.Translation, P.Transform.Scale);
			Scene->AddComponent(C, Local);
			Shown.Add(C);
			Bounds += Mesh->GetBoundingBox().TransformBy(Local);
		}
		bHasItem = Bounds.IsValid && Shown.Num() > 0;
		if (!bHasItem) Clear();
	}
	if (!bHasItem) return;
	// Seen from its side (game models point along +Y, Unreal -Y), a little from above, turning gently back and forth;
	// the whole of it in frame whatever its size.
	Time += DeltaSeconds;
	const FVector Centre = Bounds.GetCenter();
	const double Radius = FMath::Max(Bounds.GetExtent().Size(), 1.0);
	const double Sway = CVarPipItemSway.GetValueOnGameThread() * FMath::Sin(Time * 0.6);
	const FRotator Look(-12.0, 180.0 + Sway, 0.0);
	const double Distance = Radius / FMath::Sin(FMath::DegreesToRadians(Capture->FOVAngle * 0.5)) * 1.02;
	Capture->SetWorldLocationAndRotation(Centre - Look.Vector() * Distance, Look);
	Capture->MaxViewDistanceOverride = float(Distance + Radius * 2.0);
	Material->SetScalarParameterValue(TEXT("Exposure"), CVarPipItemExposure.GetValueOnGameThread());
	Capture->CaptureScene();
}

void FCEPipItem3D::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(Capture);
	Collector.AddReferencedObject(Target);
	Collector.AddReferencedObject(Material);
	Collector.AddReferencedObjects(Shown);
}

int32 SCEPipItem3D::OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& Culling, FSlateWindowElementList& Out,
	int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const
{
	const FSlateBrush* Picture = Brush ? Brush() : nullptr;
	if (!Picture) return LayerId;
	// The frame the numbers are fractions of: the widget, or the stage fit whole and centred.
	const FVector2f Local = FVector2f(Geometry.GetLocalSize());
	FVector2f Origin(0.f, 0.f), Frame = Local;
	if (StageSize.X > 0.f && StageSize.Y > 0.f)
	{
		const float Scale = FMath::Min(Local.Y / StageSize.Y, Local.X / StageSize.X);
		Frame = StageSize * Scale;
		Origin = (Local - Frame) * 0.5f;
	}
	const float Side = Height * Frame.Y;
	const FVector2f Middle = Origin + FVector2f(float(At.X) * Frame.X, float(At.Y) * Frame.Y);
	FSlateDrawElement::MakeBox(Out, LayerId + 1, Geometry.ToPaintGeometry(FVector2f(Side, Side), FSlateLayoutTransform(Middle - FVector2f(Side, Side) * 0.5f)),
		Picture, ESlateDrawEffect::None, Tint * Style.GetColorAndOpacityTint());
	return LayerId + 1;
}
