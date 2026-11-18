// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Containers/Ticker.h"
#include "CEMovie.generated.h"

class SWidget;
class UBinkMediaPlayer;
class UBinkMediaTexture;
struct FSlateBrush;

/**
 * A Bink movie (the game's own .bk2: the intro, the main menu's loop) played into a texture and shown as a Slate
 * widget, letterboxed on black. Played from a file on disk (a loose data file).
 */
UCLASS()
class CEUI_API UCEMovie : public UObject
{
	GENERATED_BODY()

public:
	/** Opens and starts a movie; null if Bink can't open it. OnEnd runs once when a non-looping one finishes or is stopped. */
	static UCEMovie* Play(const FString& FilePath, bool bLoop, TFunction<void()> OnEnd = nullptr);

	/** The picture, scaled to fit with its aspect kept, black around it. */
	TSharedRef<SWidget> MakeWidget();
	void Stop();
	bool IsPlaying() const;
	/** Seconds in, and its length. */
	double GetTime() const;
	double GetDuration() const;
	void SetVolume(float Volume);

	virtual void BeginDestroy() override;

private:
	bool Tick(float DeltaSeconds);
	void Finish();

	UPROPERTY()
	TObjectPtr<UBinkMediaPlayer> Player;
	UPROPERTY()
	TObjectPtr<UBinkMediaTexture> Texture;
	TSharedPtr<FSlateBrush> Brush;
	TFunction<void()> OnEnd;
	FTSTicker::FDelegateHandle TickHandle;
	bool bLoop = false;
	bool bFinished = false;
	double LastTime = 0.0;
	double StartedAt = 0.0;
	int32 Frames = 0;
	int32 Seeks = 0;
	double LastSeekAt = 0.0;
	double NextPaceLog = 5.0;
};
