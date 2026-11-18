// SPDX-License-Identifier: MIT
#include "CEUI/CEMovie.h"
#include "BinkMediaPlayer.h"
#include "BinkMediaTexture.h"
#include "Brushes/SlateImageBrush.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Styling/CoreStyle.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "HAL/PlatformTime.h"

DEFINE_LOG_CATEGORY_STATIC(LogCEMovie, Log, All);

UCEMovie* UCEMovie::Play(const FString& FilePath, bool bInLoop, TFunction<void()> InOnEnd)
{
	if (FilePath.IsEmpty() || !IFileManager::Get().FileExists(*FilePath))
	{
		UE_LOG(LogCEMovie, Warning, TEXT("Movie: no file %s"), *FilePath);
		return nullptr;
	}
	UCEMovie* Movie = NewObject<UCEMovie>();
	Movie->AddToRoot();
	Movie->bLoop = bInLoop;
	Movie->OnEnd = MoveTemp(InOnEnd);
	UBinkMediaPlayer* Player = NewObject<UBinkMediaPlayer>(Movie);
	Player->BinkDrawStyle = BMASM_Bink_DS_RenderToTexture;
	Player->BinkBufferMode = BMASM_Bink_Stream;
	Player->BinkSoundTrack = BMASM_Bink_Sound_Simple;
	Player->StartImmediately = false;
	Player->Looping = bInLoop;
	Player->InitializePlayer();
	if (!Player->OpenUrl(FPaths::ConvertRelativePathToFull(FilePath)))
	{
		UE_LOG(LogCEMovie, Warning, TEXT("Movie: Bink can't open %s"), *FilePath);
		Movie->RemoveFromRoot();
		return nullptr;
	}
	Player->SetLooping(bInLoop);
	UBinkMediaTexture* Texture = NewObject<UBinkMediaTexture>(Movie);
	Texture->SetMediaPlayer(Player);
	Texture->UpdateResource();
	Movie->Player = Player;
	Movie->Texture = Texture;
	const FIntPoint Size = Player->GetDimensions();
	Movie->Brush = MakeShared<FSlateImageBrush>(Texture, FVector2D(FMath::Max(Size.X, 16), FMath::Max(Size.Y, 9)));
	Player->Play();
	Movie->StartedAt = FPlatformTime::Seconds();
	Movie->TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(Movie, &UCEMovie::Tick));
	UE_LOG(LogCEMovie, Log, TEXT("Movie: %s, %dx%d, %.1f s%s"), *FPaths::GetCleanFilename(FilePath), Size.X, Size.Y, Movie->GetDuration(), bInLoop ? TEXT(", looping") : TEXT(""));
	return Movie;
}

TSharedRef<SWidget> UCEMovie::MakeWidget()
{
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor::Black)
		.Padding(0.f)
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Fill)
		[
			SNew(SScaleBox)
			.Stretch(EStretch::ScaleToFit)
			[
				SNew(SImage).Image(Brush.Get())
			]
		];
}

bool UCEMovie::Tick(float)
{
	if (bFinished || !Player) return false;
	// The end of a non-looping one: Bink stops at its last frame (time stops advancing at the duration).
	const double Time = GetTime(), Duration = GetDuration();
	const bool bAtEnd = Duration > 0.0 && Time >= Duration - 0.05;
	const bool bStalled = Player->IsStopped() && FPlatformTime::Seconds() - StartedAt > 1.0;
	LastTime = Time;
	++Frames;
	const double Wall = FPlatformTime::Seconds() - StartedAt;
	// Bink moves on at most a frame per engine frame: when the game runs slowly (shaders compiling, a heavy load),
	// the video would play in slow motion. Keep it on the wall clock by jumping ahead when it falls behind.
	if (Duration > 1.0 && !Player->IsPaused() && !Player->IsGotoing() && Wall - LastSeekAt > 1.0)
	{
		const double Expected = bLoop ? FMath::Fmod(Wall, Duration) : FMath::Min(Wall, Duration - 0.1);
		double Behind = Expected - Time;
		if (bLoop && Behind < -Duration * 0.5) Behind += Duration;
		if (Behind > 0.4)
		{
			LastSeekAt = Wall;
			// A little ahead: the jump decodes a few frames per engine frame.
			const double Target = FMath::Min(Expected + 0.25, Duration - 0.1);
			Player->Seek(FTimespan::FromSeconds(Target));
			++Seeks;
		}
	}
	if (Wall >= NextPaceLog)
	{
		NextPaceLog = Wall + 10.0;
		UE_LOG(LogCEMovie, Log, TEXT("Movie: %.1f s of video in %.1f s, %.1f fps, %d catch-ups"), Time, Wall, Frames / FMath::Max(Wall, 0.001), Seeks);
	}
	if (!bLoop && (bAtEnd || bStalled)) Finish();
	return !bFinished;
}

void UCEMovie::Stop()
{
	Finish();
}

void UCEMovie::Finish()
{
	if (bFinished) return;
	bFinished = true;
	if (TickHandle.IsValid()) FTSTicker::RemoveTicker(TickHandle);
	TickHandle.Reset();
	if (Player) Player->CloseUrl();
	if (Texture) Texture->Clear();
	TFunction<void()> Done = MoveTemp(OnEnd);
	OnEnd = nullptr;
	RemoveFromRoot();
	if (Done) Done();
}

bool UCEMovie::IsPlaying() const
{
	return !bFinished && Player && Player->IsPlaying();
}

double UCEMovie::GetTime() const
{
	return Player ? Player->GetTime().GetTotalSeconds() : 0.0;
}

double UCEMovie::GetDuration() const
{
	return Player ? Player->GetDuration().GetTotalSeconds() : 0.0;
}

void UCEMovie::SetVolume(float Volume)
{
	if (Player) Player->SetVolume(Volume);
}

void UCEMovie::BeginDestroy()
{
	if (TickHandle.IsValid()) FTSTicker::RemoveTicker(TickHandle);
	TickHandle.Reset();
	Super::BeginDestroy();
}
