// SPDX-License-Identifier: MIT
// Power armour for players: activating a frame steps into it (its pieces and frame armour worn, the body built on the
// frame's race: CEWorld::BodyRaceOf), holding Activate steps out (the frame left standing with its pieces). The script
// side (UCEScriptSubsystem::SwitchPowerArmor) is the one NPCs' SwitchToPowerArmor uses, so it's saved the same way.

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CEPlayerController.h"
#include "EngineUtils.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<float> CVarExitHold(TEXT("ce.PowerArmor.ExitHold"), 0.6f, TEXT("Seconds Activate is held to step out of power armour."));

	TSharedPtr<const FCEGameData> ArmorData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
}

bool ACEPlayerController::EnterPowerArmor(const FFormKey& Reference, const FFormKey& Base)
{
	const TSharedPtr<const FCEGameData> Data = ArmorData(*this);
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!HasAuthority() || !Me || !Data || Reference.IsNull() || !CEWorld::IsPowerArmorFurniture(*Data, Base)) return false;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || Me->IsDead()) return true;
	if (Me->IsInPowerArmor()) return true; // already in one
	// The game keeps the weapon away while climbing in; here it's put away so the new graph starts holstered.
	if (Me->IsWeaponDrawn()) Me->SetWeaponDrawn(false);
	Scripts->SwitchPowerArmor(Me->GetScriptReference(), Reference);
	UE_LOG(LogCommonwealth, Log, TEXT("Power armor: %s entered %s (%s)"), *GetName(), *Reference.ToString(), *Base.ToString());
	return true;
}

void ACEPlayerController::ServerExitPowerArmor_Implementation()
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Me || !Scripts) return;
	const FFormKey Frame = Scripts->PowerArmorOf(Me->GetScriptReference());
	if (Frame.IsNull()) return;
	// The frame stands where they stood; they step back out of it.
	FPlacement At;
	At.Position = CEWorld::ToGamePosition(Me->GetActorLocation() - FVector(0, 0, Me->GetSimpleCollisionHalfHeight()));
	At.Rotation = FVector3f(0.f, 0.f, FMath::DegreesToRadians(-(Me->GetActorRotation().Yaw + 90.0)));
	Scripts->SwitchPowerArmor(Me->GetScriptReference(), FFormKey());
	Scripts->SetReferencePlacement(Frame, At);
	const FVector Back = Me->GetActorLocation() - Me->GetActorForwardVector() * 90.0;
	Me->TeleportTo(Back, Me->GetActorRotation(), false, true);
	UE_LOG(LogCommonwealth, Log, TEXT("Power armor: %s left %s"), *GetName(), *Frame.ToString());
}

void ACEPlayerController::powerarmor(int32 bIn, float Range)
{
	if (!bIn) { ServerExitPowerArmor(); return; }
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ArmorData(*this);
	if (!Me || !Data) return;
	FFormKey Best, BestBase;
	double BestDistance = Range;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const ACECellActor::FUsable& U : It->FindUsables(Me->GetActorLocation(), Range))
		{
			if (U.BaseType != CEData::MakeTag("FURN") || !CEWorld::IsPowerArmorFurniture(*Data, U.Base)) continue;
			const double D = FVector::Dist(U.Transform.GetLocation(), Me->GetActorLocation());
			if (D < BestDistance) { BestDistance = D; Best = U.Reference; BestBase = U.Base; }
		}
	}
	if (Best.IsNull())
	{
		// None placed near: a T-45 frame made here (as placeatme; scripts' reference, its contents rolled from the base).
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		BestBase = Data->GetDatabase().FindByEditorId(CEData::MakeTag("FURN"), TEXT("PowerArmorFurnitureT45"));
		if (Scripts && !BestBase.IsNull()) Best = Scripts->PlaceNewReference(BestBase, UCEScriptSubsystem::PlayerReference());
	}
	UE_LOG(LogCommonwealth, Log, TEXT("powerarmor: %s (%s) at %.0f cm"), *Best.ToString(), *BestBase.ToString(), BestDistance);
	if (!Best.IsNull()) EnterPowerArmor(Best, BestBase);
}
