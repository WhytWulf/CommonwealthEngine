// SPDX-License-Identifier: MIT
// FO4 Photo Mode (f4pm.dll): its Interface/PhotoMenu.swf over a free camera. The movie's BGSCodeObj (filled here,
// then its onCodeObjCreate) answers GetCameraData {fov, viewRoll (radians)}, GetDOFParams {strength, distance,
// range, useTarget}, GetFXData {brightness, saturation, contrast, tintAlpha/Red/Green/Blue}, GetCharacterData
// {playerShown}, GetTimeData {gamePaused, globalTimeMult}, and takes their setters, SetMenuVisibility,
// ToggleMenus, TakeScreenshot, ResetPlayerPosRot and PlaySound. Written from the movie and the mod's ini/MCM files.
//
// The camera flies with WASD (Shift faster) where the mouse looks; the menu has the arrows, Q/E (pages), F (hide
// the menu), Space (photo), R (reset the option), Esc (leave). Freezing time, slowing it and moving the player are
// for a game of one (others share the clock and see the player).

#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Camera/CameraTypes.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/World.h"
#include "GameFramework/GameModeBase.h"
#include "HAL/FileManager.h"
#include "Kismet/GameplayStatics.h"
#include "UnrealClient.h"

using namespace CEUI::As3;

namespace
{
	const FString PhotoMenuName(TEXT("PhotoMenu"));
	constexpr double GameUnitCm = 100.0 / 70.0;

	TSharedPtr<const FCEGameData> PhotoData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** Alone in the game: time and the player's place are ours to change. */
	bool Alone(const ACEPlayerController& PC)
	{
		if (!PC.HasAuthority()) return false;
		AGameModeBase* Mode = PC.GetWorld()->GetAuthGameMode();
		return !Mode || Mode->GetNumPlayers() <= 1;
	}
}

void ACEPlayerController::PhotoMode()
{
	if (Photo.bOn) { ClosePhotoMode(); return; }
	const TSharedPtr<const FCEGameData> Data = PhotoData(*this);
	if (!Data || !Data->HasF4sePlugin(TEXT("f4pm.dll"))) { UE_LOG(LogCommonwealth, Log, TEXT("PhotoMode: FO4 Photo Mode (f4pm.dll) isn't installed")); return; }
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body || !CustomMenus || (FrontEnd && FrontEnd->GetScreen() != FCEFrontEnd::EScreen::None)) return;
	if (!CustomMenus->Open(PhotoMenuName, PhotoMenuName, 0, 6)) return;
	FMoviePlayer* P = CustomMenus->GetPlayer(PhotoMenuName);
	if (!P) { CustomMenus->Close(PhotoMenuName); return; }

	Photo = FPhotoModeState();
	Photo.bOn = true;
	if (PlayerCameraManager)
	{
		Photo.Location = PlayerCameraManager->GetCameraLocation();
		Photo.Rotation = PlayerCameraManager->GetCameraRotation();
		Photo.Fov = Photo.DefaultFov = PlayerCameraManager->GetFOVAngle();
	}
	Photo.Rotation = Photo.Rotation.GetNormalized(); // (pitch -20, not 340)
	Photo.Rotation.Roll = 0.0;
	Photo.PlayerStart = Body->GetActorTransform();
	// Time stops as the camera comes out (when it's ours to stop); the controller and camera go on while it's stopped.
	SetTickableWhenPaused(true);
	bShouldPerformFullTickWhenPaused = true; // (the camera too)
	if (PlayerCameraManager) PlayerCameraManager->SetTickableWhenPaused(true);
	if (Alone(*this))
	{
		Photo.bPaused = true;
		UGameplayStatics::SetGamePaused(this, true);
	}

	FVm& Vm = P->GetVm();
	// The PhotoMenu instance is the main timeline's Menu_mc.
	FValue Menu = P->GetPath(TEXT("root1.Menu_mc"));
	if (!Menu.IsObject()) Menu = P->GetPath(TEXT("root1"));
	FValue Code = Vm.Get(Menu, TEXT("BGSCodeObj"));
	if (!Code.IsObject())
	{
		Code = FValue::Object(Vm.NewObject());
		Vm.Set(Menu, TEXT("BGSCodeObj"), Code);
	}
	const TWeakObjectPtr<ACEPlayerController> Weak(this);
	auto Method = [&Vm, &Code](const TCHAR* Name, FNative Native) { Vm.Set(Code, Name, FValue::Object(Vm.NewNative(Name, MoveTemp(Native)))); };
	auto Num = [](FVm& V, TArrayView<const FValue> Args, int32 i, double Default) { return Args.Num() > i ? V.ToNumber(Args[i]) : Default; };
	auto Setter = [&Method, Weak, Num](const TCHAR* Name, TFunction<void(ACEPlayerController&, double)> Apply)
	{
		Method(Name, [Weak, Num, Apply = MoveTemp(Apply)](FVm& V, const FValue&, TArrayView<const FValue> Args)
		{
			if (ACEPlayerController* PC = Weak.Get()) Apply(*PC, Num(V, Args, 0, 0.0));
			return FValue::Undefined();
		});
	};
	auto Getter = [&Method, Weak](const TCHAR* Name, TFunction<void(FVm&, const FValue&, const FPhotoModeState&)> Fill)
	{
		Method(Name, [Weak, Fill = MoveTemp(Fill)](FVm& V, const FValue&, TArrayView<const FValue>)
		{
			const FValue Out = FValue::Object(V.NewObject());
			if (const ACEPlayerController* PC = Weak.Get()) Fill(V, Out, PC->Photo);
			return Out;
		});
	};
	Getter(TEXT("GetCameraData"), [](FVm& V, const FValue& O, const FPhotoModeState& S)
	{
		V.Set(O, TEXT("fov"), FValue::Number(S.Fov));
		V.Set(O, TEXT("viewRoll"), FValue::Number(S.Roll));
	});
	Getter(TEXT("GetDOFParams"), [](FVm& V, const FValue& O, const FPhotoModeState& S)
	{
		V.Set(O, TEXT("strength"), FValue::Number(S.DofStrength));
		V.Set(O, TEXT("distance"), FValue::Number(S.DofDistance));
		V.Set(O, TEXT("range"), FValue::Number(S.DofRange));
		V.Set(O, TEXT("useTarget"), FValue::Number(S.bDofTarget ? 1 : 0));
	});
	Getter(TEXT("GetFXData"), [](FVm& V, const FValue& O, const FPhotoModeState& S)
	{
		V.Set(O, TEXT("brightness"), FValue::Number(S.Brightness));
		V.Set(O, TEXT("saturation"), FValue::Number(S.Saturation));
		V.Set(O, TEXT("contrast"), FValue::Number(S.Contrast));
		V.Set(O, TEXT("tintAlpha"), FValue::Number(S.TintAlpha));
		V.Set(O, TEXT("tintRed"), FValue::Number(S.TintRed));
		V.Set(O, TEXT("tintGreen"), FValue::Number(S.TintGreen));
		V.Set(O, TEXT("tintBlue"), FValue::Number(S.TintBlue));
	});
	Getter(TEXT("GetCharacterData"), [](FVm& V, const FValue& O, const FPhotoModeState& S)
	{
		V.Set(O, TEXT("playerShown"), FValue::Bool(S.bShowPlayer));
	});
	Getter(TEXT("GetTimeData"), [](FVm& V, const FValue& O, const FPhotoModeState& S)
	{
		V.Set(O, TEXT("gamePaused"), FValue::Number(S.bPaused ? 1 : 0));
		V.Set(O, TEXT("globalTimeMult"), FValue::Number(S.TimeMult));
	});
	Setter(TEXT("SetFOV"), [](ACEPlayerController& PC, double V) { PC.Photo.Fov = float(FMath::Clamp(V, 1.0, 140.0)); });
	Setter(TEXT("SetViewRoll"), [](ACEPlayerController& PC, double V) { PC.Photo.Roll = float(V); });
	// (The movie passes the switch through Function.apply with a lone Boolean: no argument may arrive; then it flips.)
	Method(TEXT("SetDOFEnabled"), [Weak](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (ACEPlayerController* PC = Weak.Get()) PC->Photo.bDof = Args.Num() ? FVm::ToBoolean(Args[0]) : !PC->Photo.bDof;
		return FValue::Undefined();
	});
	Setter(TEXT("SetDOFStrength"), [](ACEPlayerController& PC, double V) { PC.Photo.bDof = true; PC.Photo.DofStrength = float(FMath::Clamp(V, 0.0, 1.0)); });
	Setter(TEXT("SetDOFDistance"), [](ACEPlayerController& PC, double V) { PC.Photo.DofDistance = float(FMath::Max(V, 0.0)); });
	Setter(TEXT("SetDOFRange"), [](ACEPlayerController& PC, double V) { PC.Photo.DofRange = float(FMath::Max(V, 0.0)); });
	Setter(TEXT("SetDOFUseTarget"), [](ACEPlayerController& PC, double V) { PC.Photo.bDofTarget = V != 0.0; });
	Setter(TEXT("SetBrightness"), [](ACEPlayerController& PC, double V) { PC.Photo.Brightness = float(V); });
	Setter(TEXT("SetSaturation"), [](ACEPlayerController& PC, double V) { PC.Photo.Saturation = float(V); });
	Setter(TEXT("SetContrast"), [](ACEPlayerController& PC, double V) { PC.Photo.Contrast = float(V); });
	Method(TEXT("SetTintParams"), [Weak, Num](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		// alpha[, red[, green[, blue]]] (the menu sends as many as the option it changed).
		if (ACEPlayerController* PC = Weak.Get())
		{
			FPhotoModeState& S = PC->Photo;
			S.TintAlpha = float(Num(V, Args, 0, S.TintAlpha));
			S.TintRed = float(Num(V, Args, 1, S.TintRed));
			S.TintGreen = float(Num(V, Args, 2, S.TintGreen));
			S.TintBlue = float(Num(V, Args, 3, S.TintBlue));
		}
		return FValue::Undefined();
	});
	Setter(TEXT("SetGamePaused"), [](ACEPlayerController& PC, double V)
	{
		if (!Alone(PC)) return;
		PC.Photo.bPaused = V != 0.0;
		UGameplayStatics::SetGamePaused(&PC, PC.Photo.bPaused);
	});
	Setter(TEXT("SetGlobalTimeMult"), [](ACEPlayerController& PC, double V)
	{
		if (!Alone(PC)) return;
		PC.Photo.TimeMult = float(FMath::Clamp(V, 0.0, 1.0));
		UGameplayStatics::SetGlobalTimeDilation(&PC, FMath::Max(PC.Photo.TimeMult, 0.0001f));
	});
	Setter(TEXT("SetShowPlayer"), [](ACEPlayerController& PC, double V) { PC.Photo.bShowPlayer = V != 0.0; PC.ApplyPhotoPlayer(); });
	Setter(TEXT("SetPlayerRotation"), [](ACEPlayerController& PC, double V) { PC.Photo.PlayerYaw = float(V); PC.ApplyPhotoPlayer(); });
	Setter(TEXT("SetPlayerLeftRight"), [](ACEPlayerController& PC, double V) { PC.Photo.PosX = float(V); PC.ApplyPhotoPlayer(); });
	Setter(TEXT("SetPlayerNearFar"), [](ACEPlayerController& PC, double V) { PC.Photo.PosY = float(V); PC.ApplyPhotoPlayer(); });
	Setter(TEXT("SetPlayerElevation"), [](ACEPlayerController& PC, double V) { PC.Photo.PosZ = float(V); PC.ApplyPhotoPlayer(); });
	Method(TEXT("ResetPlayerPosRot"), [Weak](FVm&, const FValue&, TArrayView<const FValue>)
	{
		if (ACEPlayerController* PC = Weak.Get()) { PC->Photo.PlayerYaw = PC->Photo.PosX = PC->Photo.PosY = PC->Photo.PosZ = 0.f; PC->ApplyPhotoPlayer(); }
		return FValue::Undefined();
	});
	Method(TEXT("SetMenuVisibility"), [Weak](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (ACEPlayerController* PC = Weak.Get()) PC->SetPhotoMenuVisible(Args.Num() ? FVm::ToBoolean(Args[0]) : true);
		return FValue::Undefined();
	});
	Method(TEXT("ToggleMenus"), [Weak](FVm&, const FValue&, TArrayView<const FValue>)
	{
		if (ACEPlayerController* PC = Weak.Get()) PC->SetPhotoMenuVisible(PC->Photo.bMenuHidden);
		return FValue::Undefined();
	});
	Method(TEXT("TakeScreenshot"), [](FVm&, const FValue&, TArrayView<const FValue>)
	{
		// The mod's sScreenShotBaseName (Photos\Photo), numbered, under this setup's saved files; the menu is hidden.
		const FString Dir = FPaths::Combine(FCEGameData::SavedDir(), TEXT("Photos"));
		IFileManager::Get().MakeDirectory(*Dir, true);
		FScreenshotRequest::RequestScreenshot(FPaths::Combine(Dir, TEXT("Photo.png")), false, true);
		UE_LOG(LogCommonwealth, Log, TEXT("PhotoMode: photo taken (%s)"), *Dir);
		return FValue::Undefined();
	});
	Method(TEXT("PlaySound"), [Weak](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (UCEAudioSubsystem* Audio = Weak.IsValid() && Args.Num() ? UCEAudioSubsystem::Get(Weak.Get()) : nullptr) Audio->PlayEditorId(V.ToString(Args[0]));
		return FValue::Undefined();
	});
	if (!Vm.Get(Menu, TEXT("onCodeObjCreate")).IsObject()) UE_LOG(LogCommonwealth, Warning, TEXT("PhotoMode: the menu has no onCodeObjCreate (%s)"), *Vm.ToString(Menu));
	Vm.CallMethod(Menu, TEXT("onCodeObjCreate"), {}, true);
	// The keyboard's labels (Q/E on the tabs, F/G/Space/R/Esc on the bar).
	Vm.CallMethod(Menu, TEXT("SetPlatform"), { FValue::Number(0), FValue::Bool(false) }, true);
	Vm.ReportError(TEXT("photo mode"));
	CustomMenus->SetOnClose(PhotoMenuName, [Weak]()
	{
		if (ACEPlayerController* PC = Weak.Get(); PC && PC->Photo.bOn) PC->ClosePhotoMode();
	});
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnMenuOpenClose(PhotoMenuName, true);
	UE_LOG(LogCommonwealth, Log, TEXT("PhotoMode: on (time %s), camera at %s facing %s"), Photo.bPaused ? TEXT("frozen") : TEXT("running"), *Photo.Location.ToCompactString(), *Photo.Rotation.ToCompactString());
}

void ACEPlayerController::ClosePhotoMode()
{
	if (!Photo.bOn) return;
	Photo.bOn = false;
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn()))
	{
		Body->SetActorHiddenInGame(false);
		if (Alone(*this)) Body->SetActorTransform(Photo.PlayerStart, false, nullptr, ETeleportType::TeleportPhysics);
	}
	if (Alone(*this))
	{
		UGameplayStatics::SetGlobalTimeDilation(this, 1.f);
		UGameplayStatics::SetGamePaused(this, false);
	}
	SetTickableWhenPaused(false);
	bShouldPerformFullTickWhenPaused = false;
	if (PlayerCameraManager) PlayerCameraManager->SetTickableWhenPaused(false);
	if (CustomMenus && CustomMenus->IsOpen(PhotoMenuName)) CustomMenus->Close(PhotoMenuName);
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnMenuOpenClose(PhotoMenuName, false);
	UE_LOG(LogCommonwealth, Log, TEXT("PhotoMode: off"));
}

void ACEPlayerController::SetPhotoMenuVisible(bool bVisible)
{
	Photo.bMenuHidden = !bVisible;
	if (FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(PhotoMenuName) : nullptr)
	{
		P->GetVm().Set(P->GetPath(TEXT("root1.Menu_mc")), TEXT("visible"), FValue::Bool(bVisible));
	}
}

void ACEPlayerController::ApplyPhotoPlayer()
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	Body->SetActorHiddenInGame(!Photo.bShowPlayer);
	if (!Alone(*this)) return;
	// Turned and moved from where it stood, in its own frame (game units, as the menu's sliders count them).
	const FTransform& Start = Photo.PlayerStart;
	const FRotator Facing(0.0, Start.Rotator().Yaw, 0.0);
	const FVector Offset = Facing.RotateVector(FVector(Photo.PosY, Photo.PosX, Photo.PosZ) * GameUnitCm);
	Body->SetActorLocationAndRotation(Start.GetLocation() + Offset, FRotator(0.0, Start.Rotator().Yaw + Photo.PlayerYaw, 0.0), false, nullptr, ETeleportType::TeleportPhysics);
}

bool ACEPlayerController::PhotoView(FMinimalViewInfo& Out) const
{
	if (!Photo.bOn) return false;
	const FPhotoModeState& S = Photo;
	Out.Location = S.Location;
	Out.Rotation = FRotator(S.Rotation.Pitch, S.Rotation.Yaw, FMath::RadiansToDegrees(S.Roll));
	Out.FOV = S.Fov;
	FPostProcessSettings& PP = Out.PostProcessSettings;
	Out.PostProcessBlendWeight = 1.f;
	if (S.bDof)
	{
		// Focus at the distance asked (game units), or on the player; stronger is a wider aperture, a longer range a
		// deeper field.
		double Focus = S.DofDistance * GameUnitCm;
		if (S.bDofTarget)
		{
			if (const APawn* Body = GetPawn()) Focus = FVector::Dist(S.Location, Body->GetActorLocation());
		}
		PP.bOverride_DepthOfFieldFocalDistance = true;
		PP.DepthOfFieldFocalDistance = float(FMath::Max(Focus, 10.0));
		PP.bOverride_DepthOfFieldFstop = true;
		PP.DepthOfFieldFstop = FMath::Max(0.7f, FMath::Lerp(16.f, 1.0f, S.DofStrength) * (1.f + S.DofRange / 500.f));
		PP.bOverride_DepthOfFieldSensorWidth = true;
		PP.DepthOfFieldSensorWidth = 36.f;
	}
	const FVector4 Tint(FMath::Lerp(1.f, S.TintRed, S.TintAlpha), FMath::Lerp(1.f, S.TintGreen, S.TintAlpha), FMath::Lerp(1.f, S.TintBlue, S.TintAlpha), 1.f);
	PP.bOverride_ColorGain = true;
	PP.ColorGain = Tint * S.Brightness;
	PP.ColorGain.W = 1.f;
	PP.bOverride_ColorSaturation = true;
	PP.ColorSaturation = FVector4(S.Saturation, S.Saturation, S.Saturation, 1.f);
	PP.bOverride_ColorContrast = true;
	PP.ColorContrast = FVector4(S.Contrast, S.Contrast, S.Contrast, 1.f);
	return true;
}

void ACEPlayerController::TickPhotoMode(float DeltaSeconds)
{
	// Real time (the world's may be stopped or slowed).
	const float Dt = FMath::Min(FApp::GetDeltaTime(), 0.1);
	const TSharedPtr<const FCEGameData> Data = PhotoData(*this);
	FString Error;
	float Speed = 3.f; // fFreeCameraTranslationSpeed (the mod's PhotoMode.ini)
	if (Data)
	{
		TArray64<uint8> Bytes;
		static float Cached = -1.f;
		if (Cached < 0.f)
		{
			Cached = 3.f;
			if (Data->GetVfs().ReadFile(TEXT("photomode.ini"), Bytes, Error))
			{
				FString Text;
				FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
				FString Value;
				if (FParse::Value(*Text, TEXT("fFreeCameraTranslationSpeed="), Value)) Cached = FMath::Max(0.1f, FCString::Atof(*Value));
			}
		}
		Speed = Cached;
	}
	const FVector Forward = Photo.Rotation.Vector();
	const FVector Right = FRotationMatrix(FRotator(0.0, Photo.Rotation.Yaw, 0.0)).GetUnitAxis(EAxis::Y);
	FVector Move = FVector::ZeroVector;
	if (Photo.bHeld[0]) Move += Forward;
	if (Photo.bHeld[1]) Move -= Forward;
	if (Photo.bHeld[2]) Move -= Right;
	if (Photo.bHeld[3]) Move += Right;
	if (!Move.IsNearlyZero()) Photo.Location += Move.GetSafeNormal() * (Speed * 100.f * (Photo.bFast ? 3.f : 1.f)) * Dt;
}

bool ACEPlayerController::PhotoModeKey(const FInputKeyEventArgs& Params)
{
	const FKey Key = Params.Key;
	// The mouse looks.
	if (Key == EKeys::MouseX || Key == EKeys::MouseY)
	{
		const float Delta = Params.AmountDepressed * 0.15f;
		if (Key == EKeys::MouseX) Photo.Rotation.Yaw += Delta;
		else Photo.Rotation.Pitch = FMath::Clamp(Photo.Rotation.Pitch + Delta, -89.0, 89.0);
		return true;
	}
	if (Params.Event != IE_Pressed && Params.Event != IE_Released && Params.Event != IE_Repeat) return Key.IsMouseButton() || Key.IsAnalog();
	const bool bDown = Params.Event != IE_Released;
	// The camera's keys.
	const FKey Moves[4] = { EKeys::W, EKeys::S, EKeys::A, EKeys::D };
	for (int32 i = 0; i < 4; ++i) if (Key == Moves[i]) { Photo.bHeld[i] = bDown; return true; }
	if (Key == EKeys::LeftShift || Key == EKeys::RightShift) { Photo.bFast = bDown; return true; }
	// The menu's buttons: its OnButtonEvent(key code, pressed), as the mod's plugin passes them.
	static const TPair<FKey, int32> Buttons[] = { {EKeys::Q, 81}, {EKeys::E, 69}, {EKeys::F, 70}, {EKeys::SpaceBar, 32}, {EKeys::R, 82}, {EKeys::G, 71} };
	for (const TPair<FKey, int32>& B : Buttons)
	{
		if (Key != B.Key) continue;
		if (Params.Event != IE_Repeat) PhotoButton(B.Value, bDown);
		return true;
	}
	// The list's keys, to the movie as the keyboard.
	static const FKey MenuKeys[] = { EKeys::Up, EKeys::Down, EKeys::Left, EKeys::Right, EKeys::Enter };
	for (const FKey& K : MenuKeys)
	{
		if (Key != K) continue;
		if (FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(PhotoMenuName) : nullptr)
		{
			const uint32* KeyCode = nullptr;
			const uint32* CharCode = nullptr;
			FInputKeyManager::Get().GetCodesFromKey(Key, KeyCode, CharCode);
			if (KeyCode)
			{
				if (bDown) P->KeyDown(*KeyCode, CharCode ? *CharCode : 0, false, false, false);
				else P->KeyUp(*KeyCode, CharCode ? *CharCode : 0, false, false, false);
			}
		}
		return true;
	}
	// Nothing else reaches the game while the camera is out (no shooting, walking or menus), but the function keys.
	return !(Key == EKeys::F1 || Key == EKeys::F2 || Key == EKeys::F3 || Key == EKeys::F4 || Key == EKeys::F5 || Key == EKeys::F6 || Key == EKeys::F7
		|| Key == EKeys::F8 || Key == EKeys::F9 || Key == EKeys::F10 || Key == EKeys::F11 || Key == EKeys::F12 || Key == EKeys::Tilde);
}

void ACEPlayerController::PhotoButton(int32 KeyCode, bool bPressed)
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(PhotoMenuName) : nullptr;
	if (!P) return;
	FVm& Vm = P->GetVm();
	Vm.CallMethod(P->GetPath(TEXT("root1.Menu_mc")), TEXT("OnButtonEvent"), { FValue::Number(KeyCode), FValue::Bool(bPressed) }, true);
	Vm.ReportError(TEXT("photo mode button"));
}

void ACEPlayerController::photokey(int32 KeyCode)
{
	if (!Photo.bOn) return;
	PhotoButton(KeyCode, true);
	PhotoButton(KeyCode, false);
}

void ACEPlayerController::photocam(float Forward, float Right, float Up, float Yaw, float Pitch)
{
	if (!Photo.bOn) return;
	const FRotator Flat(0.0, Photo.Rotation.Yaw, 0.0);
	Photo.Location += Flat.RotateVector(FVector(Forward, Right, Up));
	Photo.Rotation.Yaw += Yaw;
	Photo.Rotation.Pitch = FMath::Clamp(Photo.Rotation.Pitch + Pitch, -89.0, 89.0);
	UE_LOG(LogCommonwealth, Log, TEXT("photocam: at %s facing %s"), *Photo.Location.ToCompactString(), *Photo.Rotation.ToCompactString());
}
