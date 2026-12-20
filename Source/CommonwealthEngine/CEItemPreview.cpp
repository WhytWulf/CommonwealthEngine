// SPDX-License-Identifier: MIT
// The weapon and armour workbenches' item in 3D (the game shows it turning before the camera while the menu is up):
// the chosen item as its mods make it, with the mod being looked at fitted, local to this player.
#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/PointLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<bool> CVarItemPreview(TEXT("ce.UI.BenchItemPreview"), true, TEXT("Workbenches show the item being modified in 3D before the camera."));
}

void ACEPlayerController::ClearItemPreview()
{
	if (AActor* A = ItemPreview.Get()) A->Destroy();
	ItemPreview.Reset();
	PreviewItem = FFormKey();
	PreviewMods.Reset();
}

void ACEPlayerController::TickItemPreview(float DeltaSeconds)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const bool bWanted = CVarItemPreview.GetValueOnGameThread() && IsLocalController() && ShownModBench != 0 && !IsCraftMenu()
		&& Me && ModMenuItems.IsValidIndex(ModMenuItem);
	if (Me) Me->SetHideFirstPersonForMenu(bWanted && ItemPreview.IsValid());
	if (!bWanted)
	{
		if (ItemPreview.IsValid() || !PreviewItem.IsNull()) ClearItemPreview();
		return;
	}
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Cache || !Data) return;
	// The item as it is, and the mod looked at in its place (as the game previews it before it's built).
	const FFormKey Item = ModMenuItems[ModMenuItem];
	TArray<FFormKey> Mods = Me->CraftedModsOf(Item);
	if (ModMenuSlot != INDEX_NONE && ModMenuOptions.IsValidIndex(ModMenuMod)) Mods.Add(ModMenuOptions[ModMenuMod]);
	if (Item != PreviewItem || Mods != PreviewMods || !ItemPreview.IsValid())
	{
		const bool bNewItem = Item != PreviewItem;
		if (AActor* Old = ItemPreview.Get()) Old->Destroy();
		ItemPreview.Reset();
		PreviewItem = Item;
		PreviewMods = Mods;
		if (bNewItem) { PreviewYaw = 0.f; PreviewZoom = 1.f; }
		// Its parts: a weapon put together from its mods; anything else its world model.
		TArray<FCEWeaponPart> Parts;
		FItemRecordInfo Info;
		if (!CEWorld::ReadItem(*Data, Item, Info)) return;
		if (Info.Kind == EItemKind::Weapon) CEWorld::AssembleWeapon(*Data, Item, Parts, Error, Mods);
		if (Parts.IsEmpty() && !Info.Model.IsEmpty())
		{
			FCEWeaponPart Whole;
			Whole.Model = Info.Model;
			Parts.Add(Whole);
		}
		if (Parts.IsEmpty()) return;
		TArray<FString> Paths;
		for (const FCEWeaponPart& P : Parts) Paths.AddUnique(P.Model);
		FCEAssetLoadStats Stats;
		Cache->LoadMeshes(Paths, Stats);
		FActorSpawnParameters Spawn;
		Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Spawn.ObjectFlags |= RF_Transient;
		AActor* A = GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Spawn);
		if (!A) return;
		USceneComponent* Root = NewObject<USceneComponent>(A, TEXT("PreviewRoot"));
		A->SetRootComponent(Root);
		Root->RegisterComponent();
		// The parts under a pivot, centred on their middle once placed.
		USceneComponent* Pivot = NewObject<USceneComponent>(A, TEXT("PreviewPivot"));
		Pivot->SetupAttachment(Root);
		Pivot->RegisterComponent();
		FBox Bounds(ForceInit);
		const TMap<FString, FString> Swaps = CEWorld::ReadMaterialSwaps(*Data, CEWorld::MaterialSwapsOf(*Data, Item, Mods)); // (a colour mod looked at)
		for (const FCEWeaponPart& P : Parts)
		{
			UStaticMesh* Mesh = Cache->FindMesh(P.Model);
			if (!Mesh) continue;
			UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(A);
			C->SetStaticMesh(Mesh);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->SetCastShadow(false);
			C->SetupAttachment(Pivot);
			C->SetRelativeTransform(CEWorld::ToUnrealTransform(P.Transform.Rotation, P.Transform.Translation, P.Transform.Scale));
			C->RegisterComponent();
			Cache->ApplyMaterialSwaps(*C, Swaps);
			Bounds += Mesh->GetBoundingBox().TransformBy(C->GetRelativeTransform());
		}
		if (!Bounds.IsValid) { A->Destroy(); return; }
		// About 38 cm across whatever it is, its middle on the pivot.
		const float Size = FMath::Max(1.f, float(Bounds.GetSize().GetMax()));
		PreviewScale = 38.f / Size;
		Pivot->SetRelativeScale3D(FVector(PreviewScale));
		Pivot->SetRelativeLocation(-Bounds.GetCenter() * PreviewScale);
		// A light of its own beside the camera (benches are often in the dark).
		UPointLightComponent* Light = NewObject<UPointLightComponent>(A);
		Light->SetupAttachment(Root);
		Light->SetRelativeLocation(FVector(-40.0, 30.0, 25.0));
		Light->SetIntensityUnits(ELightUnits::Candelas);
		Light->SetIntensity(6.f);
		Light->SetAttenuationRadius(200.f);
		Light->SetCastShadows(false);
		Light->RegisterComponent();
		ItemPreview = A;
		UE_LOG(LogCommonwealth, Log, TEXT("Workbench preview: %s, %d parts, %d mods, %.0f cm scaled x%.2f"), *Item.ToString(), Parts.Num(), Mods.Num(), Size, PreviewScale);
	}
	AActor* A = ItemPreview.Get();
	if (!A || !PlayerCameraManager) return;
	// Before the camera, above the menu's lists (they fill the lower middle), slowly turning (zoomed by the menu's zoom).
	PreviewYaw = FMath::UnwindDegrees(PreviewYaw + 20.f * DeltaSeconds);
	const FVector Eye = PlayerCameraManager->GetCameraLocation();
	const FRotator View = PlayerCameraManager->GetCameraRotation();
	const FRotationMatrix M(View);
	const FVector At = Eye + M.GetUnitAxis(EAxis::X) * (85.0 * PreviewZoom) + M.GetUnitAxis(EAxis::Z) * (16.0 * PreviewZoom);
	A->SetActorLocationAndRotation(At, FRotator(0.0, View.Yaw + 90.0 + PreviewYaw, 0.0));
}
