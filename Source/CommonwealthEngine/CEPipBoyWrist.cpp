// SPDX-License-Identifier: MIT
// The Pip-Boy on the wrist, as the game has it without Baka Fullscreen Pip-Boy (or with its Quick-Boy key): the arm
// comes up through the first-person Pip-Boy subgraph, the view closes in on it, and the menu is drawn into a texture
// shown on the model's screen. The character's side here; the menu's in CEFrontEnd (BuildPipBoy, PipWrist*).
#include "CECharacter.h"
#include "CEFrontEnd.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEData/NifFile.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEUI/SwfView.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Slate/WidgetRenderer.h"
#include "TimerManager.h"
#include "Widgets/Layout/SBox.h"

namespace
{
	TAutoConsoleVariable<int32> CVarPipboyWrist(TEXT("ce.PipBoy.Wrist"), -1,
		TEXT("The Pip-Boy menu on the wrist: -1 as the game (on the wrist unless Baka Fullscreen Pip-Boy says otherwise; its Quick-Boy key swaps), 0 never, 1 always."));
	TAutoConsoleVariable<FString> CVarPipboyScreenShape(TEXT("ce.PipBoy.ScreenShape"), TEXT("Screen:"), TEXT("The first-person Pip-Boy model's shape (name prefix) the menu is drawn on."));
	TAutoConsoleVariable<float> CVarPipboyScreenGlow(TEXT("ce.PipBoy.ScreenGlow"), 3.f, TEXT("How brightly the Pip-Boy's screen glows on the wrist."));
	TAutoConsoleVariable<float> CVarPipboyLowerSeconds(TEXT("ce.PipBoy.LowerSeconds"), 0.6f, TEXT("Seconds the arm takes to lower the Pip-Boy before the usual first-person graph is back."));
}

// ---------------------------------------------------------------- the character's side

void ACECharacter::RaisePipboy(bool bUp)
{
	if (bUp == bPipboyRaised || IsNpc()) return;
	if (bUp)
	{
		if (!bFirstPersonPipboyGraph && !SwapFirstPersonPipboy(true)) return;
		bPipboyRaised = true;
		++PipboyLowerSerial;
		if (FirstPerson) FirstPerson->SendEvent(TEXT("g_pipboyOpen"));
		return;
	}
	bPipboyRaised = false;
	if (FirstPerson) FirstPerson->SendEvent(TEXT("pipboyClose"));
	// Once the arm is down: the usual graph (and the screen's own look) back, unless it came up again meanwhile.
	const uint32 Serial = ++PipboyLowerSerial;
	FTimerHandle Handle;
	GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this, Serial]()
	{
		if (Serial != PipboyLowerSerial || bPipboyRaised) return;
		SwapFirstPersonPipboy(false);
		SetPipboyScreen(nullptr);
	}), FMath::Max(0.05f, CVarPipboyLowerSeconds.GetValueOnGameThread()), false);
}

bool ACECharacter::HasPipboyScreen()
{
	if (bPipboyScreenSearched) return PipboyScreenPart.IsValid() && PipboyScreenSlot != INDEX_NONE;
	bPipboyScreenSearched = true;
	PipboyScreenPart.Reset();
	PipboyScreenSlot = INDEX_NONE;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data || PipboyFirstModel.IsEmpty()) return false;
	// The menu goes on the glass (Screen:0; the Stealth Boy's layer over it is put away until one's used). Its slot is
	// S<shape index>.
	TArray64<uint8> Bytes;
	FNifMesh Nif;
	if (!Data->GetVfs().ReadFile(PipboyFirstModel, Bytes, Error) || !CEData::ReadNif(Bytes, Nif, Error)) return false;
	int32 Shape = INDEX_NONE;
	for (int32 s = 0; s < Nif.Shapes.Num() && Shape == INDEX_NONE; ++s)
	{
		if (Nif.Shapes[s].Name.StartsWith(CVarPipboyScreenShape.GetValueOnGameThread())) Shape = s;
	}
	if (Shape == INDEX_NONE)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy: %s has no screen to show the menu on"), *PipboyFirstModel);
		return false;
	}
	const FName Slot(*FString::Printf(TEXT("S%d"), Shape));
	// The Stealth Boy's layer just behind the glass: drawn as an effect it lays its black stand-in over the menu, so
	// it's made plain (and so hidden behind the glass) while the menu's up.
	TArray<FName> Covers;
	for (int32 s = 0; s < Nif.Shapes.Num(); ++s)
	{
		if (s != Shape && Nif.Shapes[s].Shader.MaterialPath.Contains(TEXT("pipboyscreeneffectshader"))) Covers.Add(FName(*FString::Printf(TEXT("S%d"), s)));
	}
	for (int32 i = 0; i < PipboyParts.Num(); ++i)
	{
		UStaticMeshComponent* Part = Cast<UStaticMeshComponent>(PipboyParts[i]);
		if (!Part || !PipboyFirst.IsValidIndex(i) || !PipboyFirst[i]) continue;
		const int32 Index = Part->GetMaterialIndex(Slot);
		if (Index == INDEX_NONE) continue;
		PipboyScreenPart = Part;
		PipboyScreenSlot = Index;
		PipboyScreenCovers.Reset();
		for (const FName& Cover : Covers)
		{
			if (const int32 At = Part->GetMaterialIndex(Cover); At != INDEX_NONE) PipboyScreenCovers.Add(At, nullptr);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy: screen is %s's slot %s (%s)"), *PipboyFirstModel, *Slot.ToString(), *Nif.Shapes[Shape].Name);
		return true;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy: %s's screen (shape %d) isn't among the drawn pieces"), *PipboyFirstModel, Shape);
	return false;
}

void ACECharacter::SetPipboyScreen(UTexture* Texture)
{
	UStaticMeshComponent* Part = PipboyScreenPart.Get();
	if (!Part || PipboyScreenSlot == INDEX_NONE)
	{
		if (!Texture || !HasPipboyScreen()) return;
		Part = PipboyScreenPart.Get();
	}
	if (!Texture)
	{
		if (PipboyScreenOriginal) Part->SetMaterial(PipboyScreenSlot, PipboyScreenOriginal);
		PipboyScreenOriginal = nullptr;
		for (TPair<int32, TObjectPtr<UMaterialInterface>>& Cover : PipboyScreenCovers)
		{
			if (Cover.Value) Part->SetMaterial(Cover.Key, Cover.Value);
			Cover.Value = nullptr;
		}
		return;
	}
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Cache) return;
	if (!PipboyScreenMaterial)
	{
		// The menu glowing, opaque, over the glass: its colours as the light it gives. Two-sided as the effect layer
		// it replaces (its faces point into the Pip-Boy).
		PipboyScreenMaterial = UMaterialInstanceDynamic::Create(Cache->GetOpaqueBaseMaterial(true), this);
	}
	PipboyScreenMaterial->SetTextureParameterValue(TEXT("Diffuse"), Texture);
	PipboyScreenMaterial->SetTextureParameterValue(TEXT("Glow"), Texture);
	const float Glow = FMath::Max(0.f, CVarPipboyScreenGlow.GetValueOnGameThread());
	PipboyScreenMaterial->SetVectorParameterValue(TEXT("Emissive"), FLinearColor(Glow, Glow, Glow, 1.f));
	if (Part->GetMaterial(PipboyScreenSlot) != PipboyScreenMaterial)
	{
		PipboyScreenOriginal = Part->GetMaterial(PipboyScreenSlot);
		Part->SetMaterial(PipboyScreenSlot, PipboyScreenMaterial);
	}
	for (TPair<int32, TObjectPtr<UMaterialInterface>>& Cover : PipboyScreenCovers)
	{
		if (Part->GetMaterial(Cover.Key) == PipboyScreenMaterial) continue;
		Cover.Value = Part->GetMaterial(Cover.Key);
		Part->SetMaterial(Cover.Key, PipboyScreenMaterial);
	}
}

// ---------------------------------------------------------------- the menu's side

bool FCEFrontEnd::PipWristWanted() const
{
	ACECharacter* Body = GetBody();
	if (!Body || !Body->HasPipboy() || Body->IsInPowerArmor()) return false;
	const int32 Mode = CVarPipboyWrist.GetValueOnGameThread();
	if (Mode == 0) return false;
	// (A model with no screen - a mod hiding the Pip-Boy - leaves nothing to look at: full screen then.)
	if (!Body->HasPipboyScreen()) return false;
	if (Mode == 1) return true;
	// The game's: on the wrist; Baka Fullscreen Pip-Boy's: full screen; its Quick-Boy key swaps either.
	return PipLook().bBaka == (bQuickBoy && QuickBoyEnabled());
}

bool FCEFrontEnd::QuickBoyEnabled() const
{
	const TSharedPtr<const FCEGameData> Data = GetData();
	UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Data || !Scripts || !Data->HasF4sePlugin(TEXT("BakaFullscreenPipboy.dll"))) return false;
	const FString* On = Scripts->McmSettings(TEXT("BakaFullscreenPipboy")).Find(TEXT("bquickboykey:pipboy"));
	return On && FCString::Atoi(**On) != 0;
}

FKey FCEFrontEnd::QuickBoyKey() const
{
	UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts || !QuickBoyEnabled()) return FKey();
	// MCM keeps hotkeys as "code;modifiers" (Windows virtual-key codes).
	for (const TPair<FString, FString>& Bound : Scripts->McmHotkeys(TEXT("BakaFullscreenPipboy")))
	{
		if (!Bound.Key.Contains(TEXT("ToggleQuickBoy"))) continue;
		FString Code, Mods;
		if (!Bound.Value.Split(TEXT(";"), &Code, &Mods)) Code = Bound.Value;
		const int32 Vk = FCString::Atoi(*Code);
		if (Vk > 0) return FInputKeyManager::Get().GetKeyFromCodes(uint32(Vk), 0);
	}
	return FKey();
}

void FCEFrontEnd::ToggleQuickBoy()
{
	if (!QuickBoyEnabled()) return;
	bQuickBoy = !bQuickBoy;
	UE_LOG(LogCommonwealth, Log, TEXT("Quick-Boy: %s"), bQuickBoy ? TEXT("swapped") : TEXT("as set"));
	// Up now: shown the other way at once.
	if (Screen == EScreen::PipBoy) Show(EScreen::PipBoy);
}

void FCEFrontEnd::PipWristBegin(const TSharedRef<SWidget>& Menu)
{
	ACECharacter* Body = GetBody();
	if (!Body) return;
	// The game's target size (Fallout4.ini [Pipboy] uPipboyTargetWidth/Height), drawn at half for speed.
	const TSharedPtr<const FCEGameData> Data = GetData();
	const float Width = Data ? Data->GetGameIniFloat(TEXT("pipboy.upipboytargetwidth"), 1752.f) : 1752.f;
	const float Height = Data ? Data->GetGameIniFloat(TEXT("pipboy.upipboytargetheight"), 1400.f) : 1400.f;
	PipWristSize = FVector2D(FMath::Clamp(Width * 0.5f, 256.f, 2048.f), FMath::Clamp(Height * 0.5f, 256.f, 2048.f));
	if (!PipRenderer) PipRenderer = MakeShared<FWidgetRenderer>(true, true);
	if (!PipTarget || PipTarget->SizeX != int32(PipWristSize.X) || PipTarget->SizeY != int32(PipWristSize.Y))
	{
		PipTarget.Reset(FWidgetRenderer::CreateTargetFor(PipWristSize, TF_Bilinear, true));
		if (PipTarget) PipTarget->ClearColor = FLinearColor::Black;
	}
	PipWristWidget = SNew(SBox).WidthOverride(PipWristSize.X).HeightOverride(PipWristSize.Y)[Menu];
	bPipWristShown = true;
	Body->RaisePipboy(true);
	PipWristDraw(0.f);
	if (PipTarget) Body->SetPipboyScreen(PipTarget.Get());
	UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: on the wrist (%.0fx%.0f)"), PipWristSize.X, PipWristSize.Y);
}

void FCEFrontEnd::PipWristEnd()
{
	if (!bPipWristShown) return;
	bPipWristShown = false;
	PipWristWidget.Reset();
	if (ACECharacter* Body = GetBody()) Body->RaisePipboy(false);
}

void FCEFrontEnd::PipWristDraw(float DeltaSeconds)
{
	if (!bPipWristShown || !PipRenderer || !PipTarget || !PipWristWidget) return;
	PipRenderer->DrawWidget(PipTarget.Get(), PipWristWidget.ToSharedRef(), PipWristSize, DeltaSeconds);
}

void FCEFrontEnd::DumpPipWrist(const FString& Path) const
{
	if (!PipTarget) { UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: no wrist screen to dump")); return; }
	FImage Image;
	if (FImageUtils::GetRenderTargetImage(PipTarget.Get(), Image) && FImageUtils::SaveImageByExtension(*Path, Image))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: wrist screen written to %s"), *Path);
	}
}
