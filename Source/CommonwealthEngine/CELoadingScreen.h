// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

class SWidget;
class UGameViewportClient;
class UWorld;

/**
 * The loading screen: covers the view with a status line and a spinner while the game data loads, while the cells
 * round the player stream in after starting or travelling, and while a load door is being used. Local to each player
 * (it reads what this machine has loaded). Fades out once the area is ready.
 */
class FCELoadingScreen
{
public:
	~FCELoadingScreen();
	/** Shows, updates or hides the screen for the world's state; Location is the player's (Unreal space). */
	void Tick(UWorld* World, const FVector& Location, float DeltaSeconds);
	bool IsVisible() const { return Opacity > 0.f; }

	/** What is still loading, or empty if nothing (exposed for tests and logging). */
	static FString WhatIsLoading(UWorld* World, const FVector& Location);

private:
	void Show(UGameViewportClient* Viewport);
	void Hide();

	TSharedPtr<SWidget> Widget;
	TWeakObjectPtr<UGameViewportClient> Owner;
	FString Status;
	float Opacity = 0.f;
	double Since = 0.0;
	/** Grace before showing: brief streaming hiccups don't flash the screen up once playing. */
	float Pending = 0.f;
	bool bEverReady = false;
};
