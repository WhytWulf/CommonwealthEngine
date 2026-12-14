// SPDX-License-Identifier: MIT
// Floating Subtitles (po3_FloatingSubtitlesF4.dll): what people say that isn't said to the player shows over their
// heads, by its FloatingSubtitles.esp globals (the MCM's): speaker name, size, head offset, faded when out of sight,
// opacity, line length. Dual subtitles (a second language) aren't done: only the game's own language is loaded.

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEPlayerController.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Kismet/GameplayStatics.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Widgets/SLeafWidget.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<int32> CVarFloatingSubtitles(TEXT("ce.UI.FloatingSubtitles"), -1,
		TEXT("Overheard lines over their speakers' heads: -1 when Floating Subtitles is installed, 0 never, 1 always."));

	FFormKey Setting(uint32 Id) { return FFormKey(FName(TEXT("FloatingSubtitles.esp")), Id); }

	/** Its settings as they are now (the globals, their defaults without the plugin). */
	struct FFloatingSettings
	{
		bool bSpeakerName = true;
		float Size = 27.f;
		float HeadOffset = 15.f;
		bool bLineOfSight = true;
		float ObscuredOpacity = 0.35f;
		int32 MaxCharacters = 80;
		float Opacity = 1.f;
	};

	FFloatingSettings ReadSettings(const UWorld* World)
	{
		FFloatingSettings S;
		const UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
		FRecordData R;
		FString Error;
		if (!Data || !Data->GetDatabase().Read(Setting(0x800), R, Error)) return S;
		auto G = [Scripts](uint32 Id, float) { return Scripts->GlobalValue(Setting(Id)); };
		S.bSpeakerName = G(0x800, 1.f) != 0.f;
		S.Size = FMath::Max(1.f, G(0x801, 27.f));
		S.HeadOffset = G(0x803, 15.f);
		S.bLineOfSight = G(0x804, 1.f) != 0.f;
		S.ObscuredOpacity = FMath::Clamp(G(0x805, 0.35f), 0.f, 1.f);
		S.MaxCharacters = FMath::Max(1, FMath::RoundToInt(G(0x807, 80.f)));
		S.Opacity = FMath::Clamp(G(0x808, 1.f), 0.1f, 1.f);
		return S;
	}

	/** Text split into lines of at most Max characters, at spaces where it can. */
	TArray<FString> Wrap(const FString& Text, int32 Max)
	{
		TArray<FString> Lines;
		TArray<FString> Words;
		Text.ParseIntoArrayWS(Words);
		FString Line;
		for (const FString& W : Words)
		{
			if (!Line.IsEmpty() && Line.Len() + 1 + W.Len() > Max)
			{
				Lines.Add(Line);
				Line.Reset();
			}
			Line += Line.IsEmpty() ? W : TEXT(" ") + W;
		}
		if (!Line.IsEmpty()) Lines.Add(Line);
		return Lines;
	}
}

/** Lines said over heads: each painted where its speaker's head is on screen. */
class SCEFloatingSubtitles : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SCEFloatingSubtitles) {}
	SLATE_END_ARGS()

	void Construct(const FArguments&, ACEPlayerController* InOwner) { Owner = InOwner; }

	struct FLine
	{
		TWeakObjectPtr<AActor> Speaker;
		FString Name, Text;
		double Until = 0.0;
	};
	TArray<FLine> Lines;

	void Add(AActor* Speaker, const FString& Name, const FString& Text, float Seconds)
	{
		Lines.RemoveAll([Speaker](const FLine& L) { return L.Speaker.Get() == Speaker || !L.Speaker.IsValid(); });
		Lines.Add({ Speaker, Name, Text, FPlatformTime::Seconds() + FMath::Max(1.5f, Seconds) });
	}
	void Remove(AActor* Speaker) { Lines.RemoveAll([Speaker](const FLine& L) { return L.Speaker.Get() == Speaker; }); }

	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D::ZeroVector; }

	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Out, int32 Layer,
		const FWidgetStyle&, bool) const override
	{
		ACEPlayerController* PC = Owner.Get();
		const double Now = FPlatformTime::Seconds();
		const_cast<SCEFloatingSubtitles*>(this)->Lines.RemoveAll([Now](const FLine& L) { return L.Until < Now || !L.Speaker.IsValid(); });
		if (!PC || Lines.IsEmpty() || !PC->GetWorld()) return Layer;
		// Not over menus.
		if (PC->GetCustomMenus() && PC->GetCustomMenus()->TakesInput()) return Layer;
		const FFloatingSettings S = ReadSettings(PC->GetWorld());
		FVector CameraAt;
		FRotator CameraRot;
		PC->GetPlayerViewPoint(CameraAt, CameraRot);
		// The game's sizes are for a 1080-line screen.
		const float Scale = Geometry.GetLocalSize().Y / 1080.f;
		const FSlateFontInfo Font = FCoreStyle::GetDefaultFontStyle("Bold", FMath::Max(6, FMath::RoundToInt(S.Size * 0.75f * Scale)));
		const FSlateFontInfo NameFont = FCoreStyle::GetDefaultFontStyle("Bold", FMath::Max(5, FMath::RoundToInt(S.Size * 0.6f * Scale)));
		const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const float DpiScale = Geometry.Scale > 0.f ? Geometry.Scale : 1.f;
		for (const FLine& L : Lines)
		{
			AActor* Who = L.Speaker.Get();
			// Over the head (its head bone, else the top of it), the offset in game units above.
			FVector Head = Who->GetActorLocation() + FVector(0, 0, Who->GetSimpleCollisionHalfHeight());
			if (const ACECharacter* Body = Cast<ACECharacter>(Who); Body && Body->GetMesh())
			{
				const int32 Bone = Body->GetMesh()->GetBoneIndex(TEXT("Head"));
				if (Bone != INDEX_NONE) Head = Body->GetMesh()->GetBoneLocation(TEXT("Head")) + FVector(0, 0, 12);
			}
			Head.Z += S.HeadOffset * 1.428f;
			if (FVector::DotProduct(Head - CameraAt, CameraRot.Vector()) <= 0.0) continue;
			FVector2D Screen;
			if (!UGameplayStatics::ProjectWorldToScreen(PC, Head, Screen, true)) continue;
			// (Viewport pixels to this widget's units.)
			Screen /= DpiScale;
			float Alpha = S.Opacity;
			const float Left = float(L.Until - Now);
			if (Left < 0.4f) Alpha *= FMath::Max(0.f, Left / 0.4f);
			if (S.bLineOfSight)
			{
				FHitResult Hit;
				FCollisionQueryParams Params(SCENE_QUERY_STAT(FloatingSubtitle), false, Who);
				if (PC->GetPawn()) Params.AddIgnoredActor(PC->GetPawn());
				if (PC->GetWorld()->LineTraceSingleByChannel(Hit, CameraAt, Head, ECC_Visibility, Params)) Alpha *= S.ObscuredOpacity;
			}
			if (Alpha <= 0.01f) continue;
			TArray<TPair<FString, const FSlateFontInfo*>> Rows;
			if (S.bSpeakerName && !L.Name.IsEmpty()) Rows.Emplace(L.Name, &NameFont);
			for (const FString& T : Wrap(L.Text, S.MaxCharacters)) Rows.Emplace(T, &Font);
			// Bottom line at the head point, the rest stacked above.
			float Y = float(Screen.Y);
			for (int32 i = Rows.Num() - 1; i >= 0; --i)
			{
				const FVector2f Size = FVector2f(Measure->Measure(Rows[i].Key, *Rows[i].Value));
				Y -= Size.Y;
				const FVector2D At(Screen.X - Size.X * 0.5f, Y);
				const bool bName = Rows[i].Value == &NameFont;
				const FLinearColor Color = bName ? FLinearColor(0.75f, 0.95f, 0.75f, Alpha) : FLinearColor(1.f, 1.f, 1.f, Alpha);
				// A dark edge so it reads on any background.
				FSlateDrawElement::MakeText(Out, Layer, Geometry.ToPaintGeometry(FVector2D(Size), FSlateLayoutTransform(At + FVector2D(1.5, 1.5))), Rows[i].Key, *Rows[i].Value,
					ESlateDrawEffect::None, FLinearColor(0.f, 0.f, 0.f, Alpha * 0.8f));
				FSlateDrawElement::MakeText(Out, Layer + 1, Geometry.ToPaintGeometry(FVector2D(Size), FSlateLayoutTransform(At)), Rows[i].Key, *Rows[i].Value,
					ESlateDrawEffect::None, Color);
			}
		}
		return Layer + 2;
	}

private:
	TWeakObjectPtr<ACEPlayerController> Owner;
};

bool ACEPlayerController::ShowFloatingSubtitle(AActor* Speaker, const FString& Name, const FString& Text, float Seconds)
{
	if (!Speaker || Text.IsEmpty() || !IsLocalController()) return false;
	const int32 Mode = CVarFloatingSubtitles.GetValueOnGameThread();
	if (Mode == 0) return false;
	if (Mode < 0)
	{
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
		if (!Data || !Data->HasF4sePlugin(TEXT("po3_FloatingSubtitlesF4.dll"))) return false;
	}
	UGameViewportClient* Client = GetWorld()->GetGameViewport();
	if (!Client) return false;
	if (!FloatingSubtitles)
	{
		FloatingSubtitles = SNew(SCEFloatingSubtitles, this);
		FloatingSubtitles->SetVisibility(EVisibility::HitTestInvisible);
		// Under the HUD's own layer (5): it's in the world, the HUD over it.
		Client->AddViewportWidgetContent(FloatingSubtitles.ToSharedRef(), 4);
	}
	if (Text.TrimStartAndEnd().IsEmpty()) return true; // nothing to read (breathing, a grunt): nothing shown
	FloatingSubtitles->Add(Speaker, Name, Text, Seconds);
	UE_LOG(LogCommonwealth, Log, TEXT("Floating subtitle: %s%s%s"), *Name, Name.IsEmpty() ? TEXT("") : TEXT(": "), *Text);
	return true;
}

void ACEPlayerController::HideFloatingSubtitle(AActor* Speaker)
{
	if (FloatingSubtitles) FloatingSubtitles->Remove(Speaker);
}
