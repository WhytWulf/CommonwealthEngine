// SPDX-License-Identifier: MIT
// Sleeping and waiting: the game's own Interface/SleepWaitMenu.swf (or a mod's), opened from a seat (T) or a bed, or
// anywhere through Baka Wait Anywhere's hotkey; the clock passes an hour at a time while the menu counts it down.
// The movie's BGSCodeObj calls: Accept, Cancel; the menu's own: SetSleeping, SetWaiting, SetCurrentTime, hours.

#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEGameState.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "Engine/World.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/GameModeBase.h"
#include "TimerManager.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"

using namespace CEUI::As3;

namespace
{
	const FString SleepWaitMenuName(TEXT("SleepWaitMenu"));
	/** Real seconds each game hour takes to pass on screen. */
	constexpr float SecondsPerRestHour = 0.2f;

	/** The SleepWaitMenu instance: the movie's root, or the first child of it that is one. */
	FValue SleepWaitOf(FMoviePlayer& Player)
	{
		FVm& Vm = Player.GetVm();
		const FValue Root = Player.GetPath(TEXT("root1"));
		if (Vm.Get(Root, TEXT("SetSleeping")).IsObject()) return Root;
		for (const TCHAR* Child : { TEXT("Menu_mc"), TEXT("SleepWaitMenu_mc"), TEXT("main") })
		{
			const FValue Inner = Vm.Get(Root, Child);
			if (Inner.IsObject() && Vm.Get(Inner, TEXT("SetSleeping")).IsObject()) return Inner;
		}
		return Root;
	}

	/** The time as the menu shows (and FallUI's parses) it: "10.23.287 8:15 AM", the game's start being 23 Oct 2287. */
	FString RestClockText(double GameHours)
	{
		const FDateTime Date = FDateTime(2287, 10, 23) + FTimespan::FromHours(FMath::Max(GameHours, 0.0));
		const int32 Hour = Date.GetHour();
		return FString::Printf(TEXT("%02d.%02d.%03d %d:%02d %s"), Date.GetMonth(), Date.GetDay(), Date.GetYear() - 2000,
			Hour % 12 == 0 ? 12 : Hour % 12, Date.GetMinute(), Hour < 12 ? TEXT("AM") : TEXT("PM"));
	}
}

void ACECharacter::WaitPressed()
{
	if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetController())) PC->WaitPressed();
}

bool ACECharacter::IsInBed() const
{
	if (!IsSeatedInFurniture()) return false;
	for (const FString& Keyword : FurnitureKeywords)
	{
		if (Keyword.Contains(TEXT("Bed")) || Keyword.Contains(TEXT("Sleep"))) return true;
	}
	return false;
}

FString ACEPlayerController::RestBlockedReason(bool bSleep, bool bAnywhere) const
{
	const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Body || !Scripts) return TEXT("-");
	auto Says = [Scripts, bSleep](const TCHAR* Wait, const TCHAR* Sleep)
	{
		const FString Text = Scripts->GetGameSettingString(bSleep ? Sleep : Wait);
		return Text.IsEmpty() ? FString(bSleep ? Sleep : Wait) : Text;
	};
	// Baka Wait Anywhere's MCM: each "allow anyway" switch a global (BakaWaitAnywhere.esm 802..806).
	auto Allowed = [Scripts, bAnywhere](uint32 Id) { return bAnywhere && Scripts->GlobalValue(FFormKey(FName(TEXT("BakaWaitAnywhere.esm")), Id)) != 0.f; };
	const double Now = GetWorld()->GetTimeSeconds();
	// (Others in the game share its clock: no hours passing for one of them.)
	if (AGameModeBase* Mode = GetWorld()->GetAuthGameMode(); Mode && Mode->GetNumPlayers() > 1) return TEXT("Waiting and sleeping are for single-player games.");
	// (Seated, the body isn't walking: a chair or bed is no fall.)
	if (!Body->IsSeatedInFurniture() && !Body->GetCharacterMovement()->IsMovingOnGround() && !Allowed(0x802)) return Says(TEXT("sNoWaitInAir"), TEXT("sNoSleepInAir"));
	if (Body->IsPlayerInCombat() && !Allowed(0x803)) return Says(TEXT("sNoWaitHostileActorsNear"), TEXT("sNoSleepHostileActorsNear"));
	if (Now - Body->LastDamagedTime < 3.0 && !Allowed(0x805)) return Says(TEXT("sNoWaitTakingHealthDamage"), TEXT("sNoSleepTakingHealthDamage"));
	if (Now - Body->LastIrradiatedTime < 3.0 && !Allowed(0x806)) return Says(TEXT("sNoWaitTakingRadDamage"), TEXT("sNoSleepTakingRadDamage"));
	return FString();
}

void ACEPlayerController::WaitPressed()
{
	const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	// The game's own rule: waiting is for a seat (and sleeping for a bed). With Baka Wait Anywhere (its DLL and its
	// switch on) the wait key works standing too, as its hook makes the game's.
	if (Body && Body->IsSeatedInFurniture()) { OpenSleepWaitMenu(Body->IsInBed(), false); return; }
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	if (Data && Data->HasF4sePlugin(TEXT("BakaWaitAnywhere.dll"))) WaitAnywhere();
	else UE_LOG(LogCommonwealth, Log, TEXT("Wait: only while seated (no Baka Wait Anywhere)"));
}

void ACEPlayerController::WaitAnywhere()
{
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || Scripts->GlobalValue(FFormKey(FName(TEXT("BakaWaitAnywhere.esm")), 0x801)) == 0.f) return; // switched off
	const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	OpenSleepWaitMenu(Body && Body->IsInBed(), true);
}

void ACEPlayerController::OpenSleepWaitMenu(bool bSleep, bool bAnywhere)
{
	if (!CustomMenus || CustomMenus->IsOpen(SleepWaitMenuName) || RestHoursLeft > 0) return;
	const FString Blocked = RestBlockedReason(bSleep, bAnywhere);
	if (!Blocked.IsEmpty())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Wait: not now (%s)"), *Blocked);
		ClientNotification(Blocked);
		return;
	}
	if (!CustomMenus->Open(SleepWaitMenuName, SleepWaitMenuName, 0x04 | 0x08, 6)) return;
	FMoviePlayer* P = CustomMenus->GetPlayer(SleepWaitMenuName);
	if (!P) return;
	bRestSleeping = bSleep;
	FVm& Vm = P->GetVm();
	const FValue Menu = SleepWaitOf(*P);
	FValue Code = Vm.Get(Menu, TEXT("BGSCodeObj"));
	if (!Code.IsObject())
	{
		Code = FValue::Object(Vm.NewObject());
		Vm.Set(Menu, TEXT("BGSCodeObj"), Code);
	}
	const TWeakObjectPtr<ACEPlayerController> Weak(this);
	auto Soon = [Weak](TFunction<void(ACEPlayerController&)> Work)
	{
		if (!Weak.IsValid()) return;
		Weak->GetWorld()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(Weak.Get(), [Weak, Work = MoveTemp(Work)]() { if (Weak.IsValid()) Work(*Weak); }));
	};
	auto Method = [&Vm, &Code](const TCHAR* Name, FNative Native) { Vm.Set(Code, Name, FValue::Object(Vm.NewNative(Name, MoveTemp(Native)))); };
	Method(TEXT("Accept"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.SleepWaitAccept(-1); }); return FValue::Undefined(); });
	Method(TEXT("Cancel"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.CloseSleepWaitMenu(); }); return FValue::Undefined(); });
	Method(TEXT("PlaySound"), [Weak](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (UCEAudioSubsystem* Audio = Weak.IsValid() && Args.Num() ? UCEAudioSubsystem::Get(Weak.Get()) : nullptr) Audio->PlayEditorId(V.ToString(Args[0]));
		return FValue::Undefined();
	});
	{
		const FValue Args[] = { FValue::Bool(bSleep) };
		Vm.CallMethod(Menu, TEXT("SetSleeping"), Args, true);
	}
	// The keyboard's platform: the menu builds its button hints (Wait E, Cancel Tab) from it; without it the hint
	// bar stays empty and the menu shows no way to start waiting.
	{
		const FValue Args[] = { FValue::Number(0), FValue::Bool(false) };
		Vm.CallMethod(Menu, TEXT("SetPlatform"), Args, true);
	}
	RefreshSleepWaitClock();
	Vm.ReportError(TEXT("sleep/wait menu"));
	// Kept current while it's up (clock and texts): a menu that lays itself out once its settings file is read
	// (FallUI's) places its button hints and target time on its next text refresh; refreshed only at opening, before
	// that, its hint bars stayed above the top of the screen.
	GetWorldTimerManager().SetTimer(SleepWaitClockTimer, FTimerDelegate::CreateWeakLambda(this, [this]()
	{
		if (!CustomMenus || !CustomMenus->IsOpen(SleepWaitMenuName)) { GetWorldTimerManager().ClearTimer(SleepWaitClockTimer); return; }
		if (RestHoursLeft > 0) return;
		RefreshSleepWaitClock();
		if (FMoviePlayer* Open = CustomMenus->GetPlayer(SleepWaitMenuName))
		{
			Open->GetVm().CallMethod(SleepWaitOf(*Open), TEXT("RefreshText"), {}, true);
			Open->GetVm().ReportError(TEXT("sleep/wait refresh"));
		}
	}), 1.f, true, 0.1f);
	CustomMenus->SetKeyHook(SleepWaitMenuName, [Weak](const FKey& Key)
	{
		ACEPlayerController* PC = Weak.Get();
		FMoviePlayer* Player = PC && PC->CustomMenus ? PC->CustomMenus->GetPlayer(SleepWaitMenuName) : nullptr;
		if (!Player) return false;
		if (Key == EKeys::Tab || Key == EKeys::Escape) { if (PC->RestHoursLeft > 0) PC->StopRest(true); else PC->CloseSleepWaitMenu(); return true; }
		if (PC->RestHoursLeft > 0) return true;
		if (Key == EKeys::E || Key == EKeys::Enter) { PC->SleepWaitAccept(-1); return true; }
		if (Key == EKeys::A || Key == EKeys::Left || Key == EKeys::D || Key == EKeys::Right)
		{
			FVm& V = Player->GetVm();
			const FValue Args[] = { FValue::Number(Key == EKeys::A || Key == EKeys::Left ? -1 : 1) };
			V.CallMethod(SleepWaitOf(*Player), TEXT("ModifyHours"), Args, true);
			V.ReportError(TEXT("sleep/wait keys"));
			return true;
		}
		return false;
	});
	CustomMenus->SetOnClose(SleepWaitMenuName, [Weak]()
	{
		if (Weak.IsValid() && Weak->RestHoursLeft > 0) Weak->StopRest(true);
		if (UCEScriptSubsystem* Scripts = Weak.IsValid() ? Weak->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnMenuOpenClose(SleepWaitMenuName, false);
	});
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnMenuOpenClose(SleepWaitMenuName, true);
	UE_LOG(LogCommonwealth, Log, TEXT("Wait: the %s menu (%s)"), bSleep ? TEXT("sleep") : TEXT("wait"), bAnywhere ? TEXT("anywhere") : TEXT("seated"));
}

void ACEPlayerController::RefreshSleepWaitClock()
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(SleepWaitMenuName) : nullptr;
	const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
	if (!P || !State) return;
	FVm& Vm = P->GetVm();
	const FValue Args[] = { FValue::String(RestClockText(State->GetGameHour())) };
	Vm.CallMethod(SleepWaitOf(*P), TEXT("SetCurrentTime"), Args, true);
	Vm.ReportError(TEXT("sleep/wait clock"));
}

void ACEPlayerController::SleepWaitAccept(int32 Hours)
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(SleepWaitMenuName) : nullptr;
	if (!P || RestHoursLeft > 0) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = SleepWaitOf(*P);
	if (Hours < 0) Hours = Vm.ToInt(Vm.Get(Menu, TEXT("hours")));
	Hours = FMath::Clamp(Hours, 1, 24 * 7);
	const FValue Args[] = { FValue::Bool(true) };
	Vm.CallMethod(Menu, TEXT("SetWaiting"), Args, true);
	Vm.ReportError(TEXT("sleep/wait accept"));
	RestHoursLeft = Hours;
	RestHoursDone = 0;
	ServerRest(Hours, bRestSleeping, true);
	const ACEGameState* Clock = GetWorld()->GetGameState<ACEGameState>();
	UE_LOG(LogCommonwealth, Log, TEXT("Wait: %s %d hours from %s"), bRestSleeping ? TEXT("sleeping") : TEXT("waiting"), Hours, Clock ? *RestClockText(Clock->GetGameHour()) : TEXT("?"));
	GetWorldTimerManager().SetTimer(RestTimer, FTimerDelegate::CreateWeakLambda(this, [this]() { TickRest(); }), SecondsPerRestHour, true);
}

void ACEPlayerController::TickRest()
{
	if (RestHoursLeft <= 0) { GetWorldTimerManager().ClearTimer(RestTimer); return; }
	// Hostiles turning up wake the player (as the game's "interrupted").
	const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (Body && Body->IsPlayerInCombat()) { StopRest(true); return; }
	ServerPassRestHour(bRestSleeping);
	--RestHoursLeft;
	++RestHoursDone;
	RefreshSleepWaitClock();
	if (RestHoursLeft <= 0) StopRest(false);
}

void ACEPlayerController::StopRest(bool bInterrupted)
{
	GetWorldTimerManager().ClearTimer(RestTimer);
	if (RestHoursDone == 0 && RestHoursLeft == 0) return;
	ServerRest(RestHoursDone, bRestSleeping, false, bInterrupted);
	const ACEGameState* Clock = GetWorld()->GetGameState<ACEGameState>();
	UE_LOG(LogCommonwealth, Log, TEXT("Wait: %s for %d hours%s, now %s"), bRestSleeping ? TEXT("slept") : TEXT("waited"), RestHoursDone, bInterrupted ? TEXT(" (interrupted)") : TEXT(""),
		Clock ? *RestClockText(Clock->GetGameHour()) : TEXT("?"));
	const bool bSlept = bRestSleeping && RestHoursDone > 0;
	RestHoursLeft = RestHoursDone = 0;
	// Rested: action points back (an hour at least, as the host counts it: ServerRest).
	if (bSlept)
	{
		if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->ActionPoints = Body->GetActionPointsMax();
	}
	CloseSleepWaitMenu();
}

void ACEPlayerController::CloseSleepWaitMenu()
{
	if (CustomMenus && CustomMenus->IsOpen(SleepWaitMenuName)) CustomMenus->Close(SleepWaitMenuName);
}

void ACEPlayerController::ServerPassRestHour_Implementation(bool bSleep)
{
	// (Never with others in the game: they share the clock.)
	AGameModeBase* Mode = GetWorld()->GetAuthGameMode();
	if (Mode && Mode->GetNumPlayers() > 1) return;
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>()) State->PassHours(1.f);
}

void ACEPlayerController::ServerRest_Implementation(int32 Hours, bool bSleep, bool bStart, bool bInterrupted)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const FFormKey Bed = Body && bSleep ? Body->GetFurnitureReference() : FFormKey();
	if (Scripts) Scripts->NotifyPlayerRest(bStart, bSleep, double(FMath::Max(Hours, 0)), bInterrupted, Bed);
	// A night's sleep heals (as far as radiation lets it).
	if (!bStart && bSleep && Body && Hours > 0)
	{
		Body->Heal(Body->GetHealthCeiling());
		Body->RefillSprint(); // (their machine has given them their action points back)
	}
}

void ACEPlayerController::waitmenu(int32 bSleep)
{
	OpenSleepWaitMenu(bSleep != 0, true);
}

void ACEPlayerController::waitaccept(int32 Hours)
{
	SleepWaitAccept(Hours);
}
