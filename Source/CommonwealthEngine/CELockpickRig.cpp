// SPDX-License-Identifier: MIT
#include "CELockpickRig.h"
#include "CommonwealthEngine.h"
#include "Components/PointLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/IConsoleManager.h"
#include "PreviewScene.h"
#include "UObject/Package.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<float> CVarLockDistance(TEXT("ce.Lockpick.CameraDistance"), 80.f, TEXT("Lockpicking: the camera's distance from the lock (cm)."));
	TAutoConsoleVariable<float> CVarLockFov(TEXT("ce.Lockpick.Fov"), 40.f, TEXT("Lockpicking: the camera's horizontal field of view (degrees)."));
	TAutoConsoleVariable<float> CVarLockExposure(TEXT("ce.Lockpick.Exposure"), -1.5f, TEXT("Lockpicking: exposure bias of the lock's picture (EV)."));
	TAutoConsoleVariable<float> CVarLockLight(TEXT("ce.Lockpick.Light"), 40.f, TEXT("Lockpicking: the key light's intensity (candelas; the fill is a third)."));
	TAutoConsoleVariable<float> CVarLockRaise(TEXT("ce.Lockpick.CameraRaise"), 0.f, TEXT("Lockpicking: the camera above the keyhole (cm), still looking straight in."));

	const TCHAR* LockModel = TEXT("meshes/interface/lockpicking/lockpicklock01.nif");
	const TCHAR* PickModel = TEXT("meshes/interface/lockpicking/lockpick01.nif");
}

ACELockpickRig::ACELockpickRig()
{
	PrimaryActorTick.bCanEverTick = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	bReplicates = false;
}

bool ACELockpickRig::BuildPiece(UCEAssetCache& Cache, const FString& Path, FPiece& Out)
{
	FCEAssetLoadStats Stats;
	Cache.LoadMeshes({ Path }, Stats);
	Out.Model = Cache.FindAnimated(Path);
	if (!Out.Model)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Lockpicking: no model %s"), *Path);
		return false;
	}
	for (int32 p = 0; p < Out.Model->Parts.Num(); ++p)
	{
		UStaticMesh* Mesh = Out.Model->PartMeshes.IsValidIndex(p) ? Out.Model->PartMeshes[p] : nullptr;
		UStaticMeshComponent* Component = nullptr;
		if (Mesh)
		{
			Component = NewObject<UStaticMeshComponent>(GetTransientPackage());
			Component->SetMobility(EComponentMobility::Movable);
			Component->SetStaticMesh(Mesh);
			Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Scene->AddComponent(Component, FTransform::Identity);
			Owned.Add(Component);
		}
		Out.Parts.Add(Component);
	}
	return true;
}

bool ACELockpickRig::Build(int32 Width, int32 Height)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Cache) return false;
	// A world of its own: the lock, its lights and the camera, nothing of the game's (fog, sky, the cell's look).
	Scene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(false)
		.SetTransactional(false).SetEditor(false).SetOwningGameInstance(GetGameInstance()));

	Target = NewObject<UTextureRenderTarget2D>(this);
	Target->ClearColor = FLinearColor::Black;
	Target->InitCustomFormat(FMath::Max(Width, 64), FMath::Max(Height, 64), PF_B8G8R8A8, false);
	Capture = NewObject<USceneCaptureComponent2D>(GetTransientPackage());
	Capture->TextureTarget = Target;
	Capture->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
	Capture->bCaptureEveryFrame = false;
	Capture->bCaptureOnMovement = false;
	Capture->bAlwaysPersistRenderingState = true;
	Capture->ShowFlags.SetMotionBlur(false);
	Capture->ShowFlags.SetDepthOfField(false);
	Capture->ShowFlags.SetEyeAdaptation(false);
	Capture->PostProcessSettings.bOverride_AutoExposureMethod = true;
	Capture->PostProcessSettings.AutoExposureMethod = EAutoExposureMethod::AEM_Manual;
	Capture->PostProcessSettings.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	Capture->PostProcessSettings.AutoExposureApplyPhysicalCameraExposure = false;
	Capture->PostProcessSettings.bOverride_AutoExposureBias = true;
	Capture->PostProcessSettings.bOverride_BloomIntensity = true;
	Capture->PostProcessSettings.BloomIntensity = 0.2f;
	Capture->PostProcessBlendWeight = 1.f;
	Scene->AddComponent(Capture, FTransform::Identity);

	if (!BuildPiece(*Cache, LockModel, Lock) || !BuildPiece(*Cache, PickModel, Pick)) return false;

	// The keyhole: the cylinder's middle, at the start of its turn.
	const FNifSequence* Rotate = Lock.Model->FindSequence(TEXT("Rotate"));
	const int32 Cylinder = Lock.Model->Parts.IndexOfByPredicate([](const FNifPart& P) { return P.Node.Equals(TEXT("lock"), ESearchCase::IgnoreCase); });
	if (Cylinder != INDEX_NONE) Keyhole = CEWorld::ToUnrealPosition(Lock.Model->PartToMesh(Cylinder, Rotate, 0.f).Translation);

	// A key light from the upper left, a fill from the right, as the game's two Omni nodes light it.
	auto AddLight = [this](const FVector& Offset)
	{
		UPointLightComponent* Light = NewObject<UPointLightComponent>(GetTransientPackage());
		Light->SetIntensityUnits(ELightUnits::Candelas);
		Light->SetAttenuationRadius(400.f);
		Light->SetCastShadows(true);
		Scene->AddComponent(Light, FTransform(Keyhole + Offset));
		Lights.Add(Light);
	};
	AddLight(FVector(-35.0, 55.0, 40.0));
	AddLight(FVector(45.0, 45.0, -15.0));
	UE_LOG(LogCommonwealth, Log, TEXT("Lockpicking rig: lock %d parts, pick %d parts, keyhole %s"), Lock.Parts.Num(), Pick.Parts.Num(), *Keyhole.ToString());
	return true;
}

void ACELockpickRig::EndPlay(const EEndPlayReason::Type Reason)
{
	Scene.Reset();
	Super::EndPlay(Reason);
}

void ACELockpickRig::PosePiece(const FPiece& Piece, const FNifSequence* Sequence, float Time, const FTransform& World)
{
	for (int32 p = 0; p < Piece.Parts.Num(); ++p)
	{
		if (!Piece.Parts[p]) continue;
		FNifTransform Part = Piece.Model->PartToMesh(p, Sequence, Time);
		if (Part.Rotation.ContainsNaN() || Part.Translation.ContainsNaN() || Part.Rotation.SizeSquared() < 0.25f) Part = Piece.Model->PartToMesh(p, nullptr, 0.f);
		Part.Rotation.Normalize();
		Piece.Parts[p]->SetWorldTransform(CEWorld::ToUnrealTransform(Part.Rotation, Part.Translation, Part.Scale) * World);
	}
}

void ACELockpickRig::Pose(float Since, float PickSince, float PickDegrees, float Turn, float Strain, float Broken)
{
	if (!Lock.Model || !Pick.Model || !Capture) return;
	const FTransform Rig = FTransform::Identity;
	auto Length = [](const FNifSequence* S) { return S ? FMath::Max(0.f, S->StopTime - S->StartTime) : 0.f; };
	// The lock: its intro (frame, cylinder and screwdriver come into place), then turned as far as the player has it.
	const FNifSequence* LockIntro = Lock.Model->FindSequence(TEXT("Intro"));
	const FNifSequence* Rotate = Lock.Model->FindSequence(TEXT("Rotate"));
	if (LockIntro && Since < Length(LockIntro)) PosePiece(Lock, LockIntro, LockIntro->StartTime + Since, Rig);
	else PosePiece(Lock, Rotate, Rotate ? Rotate->StartTime + FMath::Clamp(Turn, 0.f, 1.f) * Length(Rotate) : 0.f, Rig);

	// The pin: in through its intro, shaking while it strains, its broken pose after it snaps; turned about the keyhole
	// to where the player holds it, and with the cylinder as that turns.
	const FNifSequence* PickIntro = Pick.Model->FindSequence(TEXT("Intro"));
	const FNifSequence* Damage = Pick.Model->FindSequence(TEXT("PickDamage"));
	const FNifSequence* Break = Pick.Model->FindSequence(TEXT("PickBreak"));
	const FNifSequence* Sequence = PickIntro;
	float Time = PickIntro ? PickIntro->StopTime : 0.f;
	if (Broken >= 0.f && Break) { Sequence = Break; Time = Break->StartTime + FMath::Min(Broken, Length(Break)); }
	else if (PickIntro && PickSince < Length(PickIntro)) Time = PickIntro->StartTime + PickSince;
	else if (Strain > 0.f && Damage) { Sequence = Damage; Time = Damage->StartTime + FMath::Fmod(Since, FMath::Max(Length(Damage), 0.01f)); }
	const FQuat Around(FVector::YAxisVector, FMath::DegreesToRadians(PickDegrees + 90.f * FMath::Clamp(Turn, 0.f, 1.f)));
	const FTransform PickWorld = FTransform(-Keyhole) * FTransform(Around) * FTransform(Keyhole) * Rig;
	PosePiece(Pick, Sequence, Time, PickWorld);

	// The camera in front of the keyhole, looking straight in.
	const float Distance = CVarLockDistance.GetValueOnGameThread();
	Capture->SetRelativeLocationAndRotation(Keyhole + FVector(0.0, Distance, CVarLockRaise.GetValueOnGameThread()), FRotator(0.0, -90.0, 0.0));
	Capture->FOVAngle = CVarLockFov.GetValueOnGameThread();
	Capture->PostProcessSettings.AutoExposureBias = CVarLockExposure.GetValueOnGameThread();
	const float Light = CVarLockLight.GetValueOnGameThread();
	if (Lights.Num() > 0) Lights[0]->SetIntensity(Light);
	if (Lights.Num() > 1) Lights[1]->SetIntensity(Light / 3.f);
	Capture->CaptureScene();
}
