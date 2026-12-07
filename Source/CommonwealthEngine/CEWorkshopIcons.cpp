// SPDX-License-Identifier: MIT
#include "CEWorkshopIcons.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PreviewScene.h"
#include "Rendering/DrawElements.h"
#include "Styling/SlateBrush.h"

static TAutoConsoleVariable<bool> CVarIcons(TEXT("ce.Workshop.Icons"), true, TEXT("Workshop menu row: pictures of each thing (off: names)."));
static TAutoConsoleVariable<float> CVarIconExposure(TEXT("ce.Workshop.IconExposure"), 1.f, TEXT("Brightness of the workshop menu's pictures."));
static TAutoConsoleVariable<float> CVarIconYaw(TEXT("ce.Workshop.IconYaw"), -35.f, TEXT("Workshop pictures: the camera's turn round the object (degrees from its front)."));
static TAutoConsoleVariable<float> CVarIconPitch(TEXT("ce.Workshop.IconPitch"), 25.f, TEXT("Workshop pictures: how far the camera looks down on the object (degrees)."));

FCEWorkshopIcons::FCEWorkshopIcons(UGameInstance* GameInstance)
{
	// A world of its own: nothing of the game's sky, fog or weather, and no other objects.
	Scene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(false)
		.SetTransactional(false).SetEditor(false).SetOwningGameInstance(GameInstance));
	Capture = NewObject<USceneCaptureComponent2D>(GetTransientPackage());
	// HDR colour with what's covered in alpha (the menu shows the strip behind the object), not the final image.
	Capture->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
	Capture->bCaptureEveryFrame = false;
	Capture->bCaptureOnMovement = false;
	Capture->FOVAngle = 22.f;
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
	// Studio light: a key from above front-left, a softer fill from the right, a rim from behind.
	auto AddLight = [this](const FRotator& Direction, float Lux)
	{
		UDirectionalLightComponent* Light = NewObject<UDirectionalLightComponent>(GetTransientPackage());
		Light->SetIntensity(Lux);
		Light->SetCastShadows(false);
		Light->SetLightingChannels(true, false, false);
		Scene->AddComponent(Light, FTransform(Direction));
	};
	AddLight(FRotator(-45.0, 35.0, 0.0), 3.2f);
	AddLight(FRotator(-20.0, -120.0, 0.0), 1.4f);
	AddLight(FRotator(-30.0, 180.0, 0.0), 1.0f);
	IconMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_WorkshopIcon.M_CE_WorkshopIcon"));
	if (!IconMaterial) UE_LOG(LogCommonwealth, Warning, TEXT("Workshop icons: M_CE_WorkshopIcon is missing (run Scripts/CreateMaterials.ps1)"));
}

FCEWorkshopIcons::~FCEWorkshopIcons()
{
	Scene.Reset();
}

const FSlateBrush* FCEWorkshopIcons::Get(const FFormKey& Base)
{
	if (Base.IsNull() || !CVarIcons.GetValueOnGameThread()) return nullptr;
	FIcon& Icon = Icons.FindOrAdd(Base);
	if (Icon.bDone) return Icon.bEmpty ? nullptr : Icon.Brush.Get();
	// Asked for again: to the front (what's on screen now goes before what was scrolled past).
	Wanted.Remove(Base);
	Wanted.Insert(Base, 0);
	return nullptr;
}

bool FCEWorkshopIcons::IsEmpty(const FFormKey& Base) const
{
	const FIcon* Icon = Icons.Find(Base);
	return Icon && Icon->bDone && Icon->bEmpty;
}

void FCEWorkshopIcons::Tick(UCEWorkshopSubsystem& Workshops, int32 Budget)
{
	while (Budget-- > 0 && Wanted.Num())
	{
		const FFormKey Base = Wanted[0];
		Wanted.RemoveAt(0);
		FIcon& Icon = Icons.FindOrAdd(Base);
		if (Icon.bDone) continue;
		Icon.bEmpty = !Render(Workshops, Base, Icon);
		Icon.bDone = true;
		++Rendered;
	}
}

bool FCEWorkshopIcons::Render(UCEWorkshopSubsystem& Workshops, const FFormKey& Base, FIcon& Icon)
{
	const TArray<UCEWorkshopSubsystem::FPart>& Parts = Workshops.PartsOf(Base);
	if (Parts.IsEmpty() || !IconMaterial || !Capture) return false;
	TArray<UStaticMeshComponent*> Shown;
	FBox Bounds(ForceInit);
	for (const UCEWorkshopSubsystem::FPart& Part : Parts)
	{
		if (!Part.Mesh) continue;
		UStaticMeshComponent* Mesh = NewObject<UStaticMeshComponent>(GetTransientPackage());
		Mesh->SetStaticMesh(Part.Mesh);
		Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Mesh->SetCastShadow(false);
		Mesh->SetForcedLodModel(1);
		Scene->AddComponent(Mesh, Part.Local);
		Shown.Add(Mesh);
		Bounds += Part.Mesh->GetBounds().GetBox().TransformBy(Part.Local);
	}
	if (!Bounds.IsValid || Shown.IsEmpty())
	{
		for (UStaticMeshComponent* M : Shown) Scene->RemoveComponent(M);
		return false;
	}
	// Three-quarter on from the front (game objects face their +Y, Unreal -Y) and a little above, the whole object in
	// frame whatever its size: the distance that fits its bounding sphere in the narrower field of view.
	const FVector Centre = Bounds.GetCenter();
	const double Radius = FMath::Max(Bounds.GetExtent().Size(), 1.0);
	const FRotator Look(-CVarIconPitch.GetValueOnGameThread(), 90.0 + CVarIconYaw.GetValueOnGameThread(), 0.0);
	const double HalfFov = FMath::DegreesToRadians(Capture->FOVAngle * 0.5) * double(Height) / double(Width);
	const double Distance = Radius / FMath::Sin(HalfFov) * 1.02;
	const FVector Eye = Centre - Look.Vector() * Distance;
	Capture->SetWorldLocationAndRotation(Eye, Look);
	Capture->MaxViewDistanceOverride = float(Distance + Radius * 2.0);

	if (!Icon.Target)
	{
		Icon.Target = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
		Icon.Target->RenderTargetFormat = RTF_RGBA16f;
		Icon.Target->ClearColor = FLinearColor(0.f, 0.f, 0.f, 1.f);
		Icon.Target->InitAutoFormat(Width, Height);
		Icon.Target->UpdateResourceImmediate(true);
		Icon.Material = UMaterialInstanceDynamic::Create(IconMaterial, GetTransientPackage());
		Icon.Material->SetTextureParameterValue(TEXT("Icon"), Icon.Target);
		Icon.Brush = MakeShared<FSlateBrush>();
		Icon.Brush->SetResourceObject(Icon.Material);
		Icon.Brush->ImageSize = FVector2D(Width, Height);
		Icon.Brush->DrawAs = ESlateBrushDrawType::Image;
	}
	Icon.Material->SetScalarParameterValue(TEXT("Exposure"), CVarIconExposure.GetValueOnGameThread());
	Capture->TextureTarget = Icon.Target;
	Capture->CaptureScene();
	for (UStaticMeshComponent* M : Shown) Scene->RemoveComponent(M);
	return true;
}

void FCEWorkshopIcons::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(Capture);
	Collector.AddReferencedObject(IconMaterial);
	for (TPair<FFormKey, FIcon>& I : Icons)
	{
		Collector.AddReferencedObject(I.Value.Target);
		Collector.AddReferencedObject(I.Value.Material);
	}
}

int32 SCEWorkshopRow::OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Out,
	int32 LayerId, const FWidgetStyle& Style, bool) const
{
	const FVector2f Size = FVector2f(Geometry.GetLocalSize());
	// As SSwfView lays the stage: whole, as large as fits, centred.
	const float Scale = FMath::Min(Size.Y / FMath::Max(1.f, StageSize.Y), Size.X / FMath::Max(1.f, StageSize.X));
	const FVector2f Offset((Size.X - StageSize.X * Scale) * 0.5f, (Size.Y - StageSize.Y * Scale) * 0.5f);
	for (const FPicture& P : Pictures)
	{
		if (!P.Brush) continue;
		const FVector2f At = Offset + P.Stage.Min * Scale;
		const FVector2f Extent = P.Stage.GetSize() * Scale;
		FSlateDrawElement::MakeBox(Out, LayerId, Geometry.ToPaintGeometry(FVector2D(Extent), FSlateLayoutTransform(FVector2D(At))), P.Brush,
			ESlateDrawEffect::None, FLinearColor(1.f, 1.f, 1.f, P.Alpha * Style.GetColorAndOpacityTint().A));
	}
	return LayerId + 1;
}
