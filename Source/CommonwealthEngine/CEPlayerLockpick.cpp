// SPDX-License-Identifier: MIT
// Locks, the server's side: keys, whether the player may pick a lock, bobby pins used up, unlocking.
#include "CEPlayerController.h"
#include "CELockpickRig.h"
#include "EngineUtils.h"
#include "ImageUtils.h"
#include "Misc/Paths.h"
#include "Engine/TextureRenderTarget2D.h"
#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEData/PerkRecords.h"
#include "CEData/CombatRecords.h"
#include "CECrime.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<int32> CVarLockpickPerks(TEXT("ce.Lockpick.RequirePerks"), 1,
		TEXT("Advanced, Expert and Master locks need the Locksmith perk's ranks 1, 2 and 3, as in the game (0: any lock can be picked)."));

	TSharedPtr<const FCEGameData> LockData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World ? World->GetGameData(Error) : nullptr;
	}

	/** A game setting's text, or the English fallback. */
	FString Setting(const UCEScriptSubsystem* Scripts, const TCHAR* Name, const TCHAR* Fallback)
	{
		const FString Text = Scripts ? Scripts->GetGameSettingString(Name) : FString();
		return Text.IsEmpty() ? FString(Fallback) : Text;
	}

	FFormKey BobbyPin(const FCEGameData& Data) { return Data.GetDatabase().FindByEditorId(CEData::MakeTag("MISC"), TEXT("BobbyPin")); }
}

bool ACEPlayerController::CanPick(int32 Level, FString& OutWhyNot) const
{
	// The lock's difficulty (Novice 0, Advanced 1, Expert 2, Master 3) against the player's gate (Set Player Gate
	// Lockpick: 0 without perks; Locksmith's ranks set 1, 2, 3).
	const int32 Difficulty = Level <= 25 ? 0 : Level <= 50 ? 1 : Level <= 75 ? 2 : 3;
	if (Difficulty == 0 || CVarLockpickPerks.GetValueOnGameThread() == 0) return true;
	const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const FFormKey Tabs[] = { FFormKey() };
	const float Gate = Body ? Body->ApplyPerks(uint8(EPerkEntryPoint::SetPlayerGateLockpick), 0.f, Tabs) : 0.f;
	if (Difficulty <= FMath::RoundToInt(Gate)) return true;
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	OutWhyNot = Setting(Scripts, TEXT("sLockpickInsufficientPerks"), TEXT("You need a higher rank of the Locksmith perk to pick this lock."));
	return false;
}

bool ACEPlayerController::TryLocked(const FFormKey& Reference)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = LockData(*this);
	if (!Scripts || !Body || !Data) return false;
	const UCEScriptSubsystem::FLock Lock = Scripts->GetLock(Reference);
	if (!Lock.bLocked) return true;
	// Its key, carried: unlocked, and used.
	if (!Lock.Key.IsNull() && CEWorld::InventoryCount(Body->GetInventory(), Lock.Key) > 0)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Lock %s: opened with the key %s"), *Reference.ToString(), *Lock.Key.ToString());
		Scripts->SetLocked(Reference, false);
		return true;
	}
	FString WhyNot;
	if (Lock.Level > 100)
	{
		// Barred, chained, a terminal's, or a key's only.
		WhyNot = Lock.Level == 253 ? Setting(Scripts, TEXT("sAutoLockPickTerminal"), TEXT("This lock is controlled by a terminal."))
			: Lock.Level == 255 ? Setting(Scripts, TEXT("sAutoLockPickNoKey"), TEXT("This lock requires a key."))
			: Setting(Scripts, TEXT("sAutoLockPickInaccessible"), TEXT("This lock is inaccessible."));
		// "Only %s can unlock.": the key's name, where the lock has one.
		if (WhyNot.Contains(TEXT("%s"))) WhyNot = WhyNot.Replace(TEXT("%s"), Lock.Key.IsNull() ? TEXT("a key") : *Data->GetDisplayName(Lock.Key));
	}
	else if (CanPick(Lock.Level, WhyNot))
	{
		if (CEWorld::InventoryCount(Body->GetInventory(), BobbyPin(*Data)) <= 0)
		{
			WhyNot = Setting(Scripts, TEXT("sOutOfLockpicks"), TEXT("You have no bobby pins."));
		}
		else
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Lock %s: picking (level %d)"), *Reference.ToString(), Lock.Level);
			PickingLock = Reference;
			// Perks: a wider sweet spot (Mod Lockpick Sweet Spot, as a scale), pins that don't break.
			const FFormKey Tabs[] = { Reference };
			const float Sweet = Body->ApplyPerks(uint8(EPerkEntryPoint::ModLockpickSweetSpot), 1.f, Tabs);
			const bool bUnbreakable = Body->ApplyPerks(uint8(EPerkEntryPoint::SetLockpicksUnbreakable), 0.f, Tabs) != 0.f;
			ClientStartLockpick(FCEFormRef(Reference), Lock.Level, Sweet, bUnbreakable);
			return false;
		}
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Lock %s (level %d): %s"), *Reference.ToString(), Lock.Level, *WhyNot);
	ClientNotification(WhyNot);
	return false;
}

void ACEPlayerController::ClientStartLockpick_Implementation(FCEFormRef Reference, int32 Level, float SweetSpotScale, bool bUnbreakable)
{
	if (FrontEnd) FrontEnd->ShowLockpick(Reference, Level, SweetSpotScale, bUnbreakable);
}

void ACEPlayerController::ServerLockpickResult_Implementation(FCEFormRef Reference, bool bOpened, bool bQuit)
{
	const FFormKey Key = Reference.ToKey();
	if (Key.IsNull() || Key != PickingLock) return;
	if (bQuit)
	{
		PickingLock = FFormKey();
		return;
	}
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = LockData(*this);
	if (!Scripts || !Body || !Data) return;
	const FFormKey Pin = BobbyPin(*Data);
	const UCEScriptSubsystem::FLock Lock = Scripts->GetLock(Key);
	FString WhyNot;
	// A picked lock still needs a pin in hand and the skill (the client only draws the lock).
	if (CEWorld::InventoryCount(Body->GetInventory(), Pin) <= 0 || !Lock.bLocked || Lock.Level > 100 || !CanPick(Lock.Level, WhyNot))
	{
		PickingLock = FFormKey();
		return;
	}
	if (bOpened)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Lock %s: picked"), *Key.ToString());
		PickingLock = FFormKey();
		Scripts->SetLocked(Key, false);
		// Experience by difficulty (fLockpickXPRewardEasy .. VeryHard: 5, 10, 15, 20).
		const TCHAR* Reward = Lock.Level <= 25 ? TEXT("fLockpickXPRewardEasy") : Lock.Level <= 50 ? TEXT("fLockpickXPRewardAverage")
			: Lock.Level <= 75 ? TEXT("fLockpickXPRewardHard") : TEXT("fLockpickXPRewardVeryHard");
		const float Default = Lock.Level <= 25 ? 5.f : Lock.Level <= 50 ? 10.f : Lock.Level <= 75 ? 15.f : 20.f;
		Body->AwardXP(Scripts->GetGameSettingFloat(Reward, Default));
		// Someone else's lock: trespass, if they (or theirs) see it (perks: Mod Lockpicking Crime Chance).
		CECrime::FOwnership Own;
		const FFormKey CrimeTabs[] = { Key };
		if (CECrime::IsStealing(GetWorld(), *Data, Key, &Own)
			&& FMath::FRand() < Body->ApplyPerks(uint8(EPerkEntryPoint::ModLockpickingCrimeChance), 1.f, CrimeTabs))
		{
			Body->CommitCrime(ECrimeType::Trespass, Own.Owner, nullptr, 0);
		}
		return;
	}
	// Perks: pins that never break (Locksmith's last rank).
	const FFormKey Tabs[] = { Key };
	if (Body->ApplyPerks(uint8(EPerkEntryPoint::SetLockpicksUnbreakable), 0.f, Tabs) != 0.f) return;
	Body->RemoveItem(Pin, 1);
	UE_LOG(LogCommonwealth, Log, TEXT("Lock %s: a bobby pin broke (%d left)"), *Key.ToString(), CEWorld::InventoryCount(Body->GetInventory(), Pin));
}

void ACEPlayerController::lockref(const FString& Reference, int32 bLock, int32 Level)
{
	const FFormKey Key = CEData::ParseFormKey(Reference);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || !HasAuthority() || Key.IsNull()) return;
	if (Level >= 0) Scripts->SetLockLevel(Key, Level);
	Scripts->SetLocked(Key, bLock != 0);
	const UCEScriptSubsystem::FLock Lock = Scripts->GetLock(Key);
	UE_LOG(LogCommonwealth, Log, TEXT("lockref %s: %s, level %d (%s), key %s"), *Key.ToString(), Lock.bLocked ? TEXT("locked") : TEXT("unlocked"), Lock.Level,
		*Scripts->GetLockLevelName(Lock.Level), *Lock.Key.ToString());
}

void ACEPlayerController::picklock(float Angle, float Seconds)
{
	if (FrontEnd) FrontEnd->TestPick(Angle, Seconds);
}

void ACEPlayerController::lockshot()
{
	for (TActorIterator<ACELockpickRig> It(GetWorld()); It; ++It)
	{
		if (UTextureRenderTarget2D* Target = It->GetTarget())
		{
			const FString Path = FPaths::ProjectSavedDir() / TEXT("LockpickCapture.png");
			FImage Image;
			if (FImageUtils::GetRenderTargetImage(Target, Image) && FImageUtils::SaveImageByExtension(*Path, Image))
			{
				UE_LOG(LogCommonwealth, Log, TEXT("lockshot: %s"), *Path);
			}
			return;
		}
	}
	UE_LOG(LogCommonwealth, Log, TEXT("lockshot: no lock open"));
}
