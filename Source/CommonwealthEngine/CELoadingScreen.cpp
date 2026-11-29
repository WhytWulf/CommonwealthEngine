// SPDX-License-Identifier: MIT
#include "CELoadingScreen.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/GameViewportClient.h"
#include "UnrealClient.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Images/SThrobber.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

static TAutoConsoleVariable<bool> CVarLoadingScreen(TEXT("ce.LoadingScreen"), true, TEXT("Show the loading screen while the game data and the area round the player load."));

FCELoadingScreen::~FCELoadingScreen()
{
	Hide();
}

FString FCELoadingScreen::WhatIsLoading(UWorld* World, const FVector& Location)
{
	UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
	UCEWorldSubsystem* Data = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!Data)
	{
		return FString();
	}
	if (Data->IsLoadHeld())
	{
		return FString(); // the setup screen is asking what to load
	}
	if (!Data->IsGameDataReady())
	{
		const FString Step = Data->GetLoadStatus();
		return Step.IsEmpty() ? TEXT("Loading game data") : Step;
	}
	if (!Data->GetBusy().IsEmpty())
	{
		return Data->GetBusy();
	}
	for (TActorIterator<ACEExteriorActor> It(World); It; ++It)
	{
		const FVector Where = It->GetFocus().Get(Location);
		if (!It->GetFocus() && !It->IsLoadedAround(Where))
		{
			return TEXT("Loading the area nearby"); // play outran streaming (see the grace in Tick)
		}
		if (!It->IsLoadedAround(Where))
		{
			return FString::Printf(TEXT("Loading the area (%d cells in)"), It->NumLoadedCells());
		}
		if (It->GetFocus() && !It->IsLodReady())
		{
			return TEXT("Loading the distance");
		}
		if (It->GetFocus())
		{
			return TEXT("Placing the player");
		}
	}
	return FString();
}

void FCELoadingScreen::Tick(UWorld* World, const FVector& Location, float DeltaSeconds)
{
	if (!CVarLoadingScreen.GetValueOnGameThread() || !World || !World->GetGameViewport())
	{
		Hide();
		return;
	}
	const FString What = WhatIsLoading(World, Location);
	if (!What.IsEmpty())
	{
		// While playing, a short stall (streaming catching up) isn't worth covering the view for; travel and
		// startup show at once.
		const bool bStall = What == TEXT("Loading the area nearby");
		Pending = bStall && bEverReady ? Pending + DeltaSeconds : 1.f;
		if (Pending >= 0.75f || IsVisible())
		{
			if (!IsVisible())
			{
				Since = FPlatformTime::Seconds();
			}
			if (Status != What && !What.StartsWith(TEXT("Loading the area (")))
			{
				UE_LOG(LogCommonwealth, Log, TEXT("Loading screen: %s"), *What);
			}
			// -CEShotLoading=<png>: a screenshot of the loading screen itself (for checking how it looks).
			static FString ShotPath = [] { FString P; FParse::Value(FCommandLine::Get(), TEXT("CEShotLoading="), P); return P; }();
			if (!ShotPath.IsEmpty() && What.StartsWith(TEXT("Loading the area")) && FPlatformTime::Seconds() - Since > 1.0)
			{
				FScreenshotRequest::RequestScreenshot(ShotPath, true, false);
				ShotPath.Reset();
			}
			Status = What;
			Opacity = 1.f;
			Show(World->GetGameViewport());
		}
		return;
	}
	Pending = 0.f;
	bEverReady = true;
	if (IsVisible())
	{
		Opacity = FMath::Max(0.f, Opacity - DeltaSeconds / 0.4f);
		if (Opacity <= 0.f)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Loading screen: done after %.1f s"), FPlatformTime::Seconds() - Since);
			Status.Reset();
			Hide();
		}
	}
}

void FCELoadingScreen::Show(UGameViewportClient* Viewport)
{
	if (Widget)
	{
		return;
	}
	auto Text = [this]() { return FText::FromString(Status); };
	auto Elapsed = [this]() { return FText::FromString(FString::Printf(TEXT("%.0f s"), FPlatformTime::Seconds() - Since)); };
	auto Fade = [this]() { return FLinearColor(1.f, 1.f, 1.f, Opacity); };
	auto Back = [this]() { return FSlateColor(FLinearColor(0.01f, 0.012f, 0.01f, Opacity)); };
	Widget = SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor_Lambda(Back)
		.ColorAndOpacity_Lambda(Fade)
		.Visibility(EVisibility::HitTestInvisible)
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Fill)
		[
			SNew(SOverlay)
			+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 24)
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("COMMONWEALTH ENGINE")))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 28))
						.ColorAndOpacity(FLinearColor(0.55f, 0.85f, 0.45f))
				]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 16)
				[
					SNew(SCircularThrobber).Radius(18.f)
				]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
				[
					SNew(STextBlock).Text_Lambda(Text).Font(FCoreStyle::GetDefaultFontStyle("Regular", 16))
						.ColorAndOpacity(FLinearColor(0.8f, 0.8f, 0.75f))
				]
			]
			+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(24)
			[
				SNew(STextBlock).Text_Lambda(Elapsed).Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
					.ColorAndOpacity(FLinearColor(0.45f, 0.45f, 0.42f))
			]
		];
	Viewport->AddViewportWidgetContent(Widget.ToSharedRef(), 1000);
	Owner = Viewport;
}

void FCELoadingScreen::Hide()
{
	if (Widget && Owner.IsValid())
	{
		Owner->RemoveViewportWidgetContent(Widget.ToSharedRef());
	}
	Widget.Reset();
	Owner.Reset();
	Opacity = 0.f;
}
