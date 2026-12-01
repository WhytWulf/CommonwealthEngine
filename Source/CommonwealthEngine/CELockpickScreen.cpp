// SPDX-License-Identifier: MIT
// Lockpicking, the player's side: the lock face, the bobby pin and the screwdriver, drawn in Slate; the feel of the
// game's minigame (a hidden sweet spot; the lock turns as far as the pick is close to it, then the pick strains and
// breaks). The server says which lock and checks the result.
#include "CEFrontEnd.h"
#include "CECharacter.h"
#include "CEPlayerController.h"
#include "CELockpickRig.h"
#include "Engine/GameViewportClient.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "CommonwealthEngine.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Fonts/FontMeasure.h"
#include "Styling/CoreStyle.h"
#include "Widgets/SLeafWidget.h"
#include "CEData/FormDatabase.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"

namespace
{
	const TCHAR* LevelName(int32 Level)
	{
		return Level <= 25 ? TEXT("Novice") : Level <= 50 ? TEXT("Advanced") : Level <= 75 ? TEXT("Expert") : TEXT("Master");
	}

	/** A point turned about Centre by Degrees (clockwise on screen). */
	FVector2f Turned(const FVector2f& Centre, const FVector2f& Offset, float Degrees)
	{
		const float R = FMath::DegreesToRadians(Degrees);
		const float C = FMath::Cos(R), S = FMath::Sin(R);
		return Centre + FVector2f(Offset.X * C - Offset.Y * S, Offset.X * S + Offset.Y * C);
	}

	class SLockpickView : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SLockpickView) {}
		SLATE_END_ARGS()

		const FCEFrontEnd::FLockpick* State = nullptr;
		/** The 3D lock's picture (the rig's capture). */
		FSlateBrush Picture;
		TFunction<bool(const FKey&, bool)> OnKey;
		TFunction<void(float)> OnAim;

		void Construct(const FArguments&) {}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(800.0, 600.0); }
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			return OnKey && OnKey(Event.GetKey(), true) ? FReply::Handled() : FReply::Unhandled();
		}
		virtual FReply OnKeyUp(const FGeometry&, const FKeyEvent& Event) override
		{
			return OnKey && OnKey(Event.GetKey(), false) ? FReply::Handled() : FReply::Unhandled();
		}
		virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
		{
			if (OnKey) OnKey(Event.GetEffectingButton(), true);
			return FReply::Handled().SetUserFocus(SharedThis(this));
		}
		virtual FReply OnMouseButtonUp(const FGeometry&, const FPointerEvent& Event) override
		{
			if (OnKey) OnKey(Event.GetEffectingButton(), false);
			return FReply::Handled();
		}
		virtual FReply OnMouseMove(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			// The pick points at the mouse (from the keyhole).
			const FVector2f Local = FVector2f(Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition()));
			const FVector2f Centre = FVector2f(Geometry.GetLocalSize()) * 0.5f;
			const FVector2f Arm = Local - Centre;
			if (OnAim && Arm.SizeSquared() > 25.f) OnAim(FMath::Clamp(FMath::RadiansToDegrees(FMath::Atan2(Arm.X, -Arm.Y)), -90.f, 90.f));
			return FReply::Handled();
		}

		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Out, int32 Layer,
			const FWidgetStyle&, bool) const override
		{
			if (!State) return Layer;
			const FVector2f Size = FVector2f(Geometry.GetLocalSize());
			const FVector2f Centre = Size * 0.5f;
			const float R = FMath::Min(Size.X, Size.Y) * 0.30f;
			auto Box = [&](const FVector2f& At, const FVector2f& Extent, const FSlateBrush& Brush, const FLinearColor& Tint, int32 L)
			{
				FSlateDrawElement::MakeBox(Out, L, Geometry.ToPaintGeometry(FVector2D(Extent), FSlateLayoutTransform(FVector2D(At))), &Brush, ESlateDrawEffect::None, Tint);
			};
			// One white circle brush, tinted per disc (the draw list keeps the brush's address until it's rendered).
			static const FSlateRoundedBoxBrush Round(FLinearColor::White);
			auto Disc = [&](float Radius, const FLinearColor& Color, int32 L)
			{
				Box(Centre - FVector2f(Radius), FVector2f(Radius * 2.f), Round, Color, L);
			};
			auto Line = [&](TArray<FVector2f> Points, const FLinearColor& Color, float Thickness, int32 L)
			{
				FSlateDrawElement::MakeLines(Out, L, Geometry.ToPaintGeometry(), Points, ESlateDrawEffect::None, Color, true, Thickness);
			};
			const FSlateBrush* White = FCoreStyle::Get().GetBrush("WhiteBrush");
			if (State->Rig.IsValid() && Picture.GetResourceObject())
			{
				// The game's lock, drawn by its rig.
				Box(FVector2f::ZeroVector, Size, Picture, FLinearColor::White, Layer);
				return PaintText(Geometry, Out, Layer + 1, Size);
			}
			Box(FVector2f::ZeroVector, Size, *White, FLinearColor(0.f, 0.f, 0.f, 0.72f), Layer);

			// The lock: a brass ring, the steel cylinder that turns, its pins round the rim, the keyhole.
			Disc(R * 1.08f, FLinearColor(0.10f, 0.08f, 0.05f), Layer + 1);
			Disc(R, FLinearColor(0.42f, 0.31f, 0.13f), Layer + 2);
			Disc(R * 0.66f, FLinearColor(0.20f, 0.20f, 0.21f), Layer + 3);
			Disc(R * 0.58f, FLinearColor(0.30f, 0.30f, 0.31f), Layer + 4);
			const float Turn = State->Turn;
			for (int32 i = 0; i < 12; ++i)
			{
				const float A = i * 30.f;
				Line({ Turned(Centre, FVector2f(0.f, -R * 0.52f), A + Turn), Turned(Centre, FVector2f(0.f, -R * 0.58f), A + Turn) },
					FLinearColor(0.12f, 0.12f, 0.12f), 2.f, Layer + 5);
			}
			// Keyhole: a round top and a slot below, turning with the cylinder.
			TArray<FVector2f> Hole;
			for (int32 i = 0; i <= 16; ++i)
			{
				const float A = FMath::DegreesToRadians(i * 22.5f);
				Hole.Add(Turned(Centre, FVector2f(FMath::Cos(A), FMath::Sin(A)) * R * 0.07f + FVector2f(0.f, -R * 0.05f), Turn));
			}
			Line(Hole, FLinearColor(0.02f, 0.02f, 0.02f), 5.f, Layer + 6);
			Line({ Turned(Centre, FVector2f(0.f, R * 0.0f), Turn), Turned(Centre, FVector2f(0.f, R * 0.22f), Turn) }, FLinearColor(0.02f, 0.02f, 0.02f), 9.f, Layer + 6);

			// The screwdriver: in the slot, out to the lower right; it turns the lock.
			const FVector2f Tip = Turned(Centre, FVector2f(0.f, R * 0.12f), Turn);
			const FVector2f Shaft = Turned(Centre, FVector2f(R * 0.55f, R * 1.15f), Turn);
			const FVector2f Handle = Turned(Centre, FVector2f(R * 0.78f, R * 1.55f), Turn);
			Line({ Tip, Shaft }, FLinearColor(0.55f, 0.56f, 0.58f), 7.f, Layer + 7);
			Line({ Shaft, Handle }, FLinearColor(0.75f, 0.55f, 0.08f), 18.f, Layer + 7);

			// The bobby pin: from the keyhole out to the edge, where the mouse put it; shaking as it strains.
			const float Shake = State->Strain > 0.f ? FMath::FRandRange(-1.f, 1.f) * 2.5f * State->Strain : 0.f;
			const float Pick = State->Pick + Shake;
			const FVector2f In = Turned(Centre, FVector2f(0.f, -R * 0.05f), Pick);
			const FVector2f Out_ = Turned(Centre, FVector2f(0.f, -R * 1.45f), Pick);
			const FVector2f Bend = Turned(Centre, FVector2f(R * 0.12f, -R * 1.62f), Pick);
			const FLinearColor PinColor = FMath::Lerp(FLinearColor(0.80f, 0.80f, 0.82f), FLinearColor(0.95f, 0.35f, 0.25f), 1.f - State->Health);
			Line({ In, Out_, Bend }, PinColor, 3.5f, Layer + 8);

			return PaintText(Geometry, Out, Layer + 9, Size);
		}

		int32 PaintText(const FGeometry& Geometry, FSlateWindowElementList& Out, int32 Layer, const FVector2f& Size) const
		{
			// What lock, how many pins, the keys.
			const FSlateFontInfo Title = FCoreStyle::GetDefaultFontStyle("Bold", 22);
			const FSlateFontInfo Small = FCoreStyle::GetDefaultFontStyle("Regular", 14);
			auto Text = [&](const FString& S, const FSlateFontInfo& Font, float Y, const FLinearColor& Color)
			{
				const FVector2f Measured = FVector2f(FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->Measure(S, Font));
				FSlateDrawElement::MakeText(Out, Layer, Geometry.ToPaintGeometry(FVector2D(Measured), FSlateLayoutTransform(FVector2D((Size.X - Measured.X) * 0.5f, Y))),
					S, Font, ESlateDrawEffect::None, Color);
			};
			Text(FString::Printf(TEXT("LOCK LEVEL: %s"), *State->LevelName).ToUpper(), Title, Size.Y * 0.06f, FLinearColor(0.95f, 0.95f, 0.95f));
			Text(FString::Printf(TEXT("BOBBY PINS: %d"), State->Pins), Small, Size.Y * 0.06f + 36.f, FLinearColor(0.8f, 0.8f, 0.8f));
			Text(TEXT("Mouse: move the pick    A / D or left button (hold): turn the lock    Tab: exit"), Small, Size.Y * 0.06f + 62.f, FLinearColor(0.75f, 0.75f, 0.75f));
			return Layer + 1;
		}
	};
}

int32 FCEFrontEnd::LockpickPins() const
{
	const ACECharacter* Body = Owner.IsValid() ? Cast<ACECharacter>(Owner->GetPawn()) : nullptr;
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Body || !Data) return 0;
	return CEWorld::InventoryCount(Body->GetInventory(), Data->GetDatabase().FindByEditorId(CEData::MakeTag("MISC"), TEXT("BobbyPin")));
}

void FCEFrontEnd::ShowLockpick(const FCEFormRef& Reference, int32 Level, float SweetSpotScale, bool bUnbreakable)
{
	Lock = FLockpick();
	Lock.Reference = Reference.ToKey();
	Lock.Level = Level;
	// The sweet spot: anywhere across the top; narrower, with less give round it, the harder the lock.
	Lock.SweetSpot = FMath::FRandRange(-85.f, 85.f);
	Lock.Width = Level <= 25 ? 30.f : Level <= 50 ? 20.f : Level <= 75 ? 12.f : 6.f;
	Lock.Give = Level <= 25 ? 40.f : Level <= 50 ? 30.f : Level <= 75 ? 22.f : 15.f;
	// Perks widen it (Mod Lockpick Sweet Spot), or keep the pins whole.
	Lock.Width = FMath::Clamp(Lock.Width * FMath::Max(SweetSpotScale, 0.1f), 2.f, 120.f);
	Lock.bUnbreakable = bUnbreakable;
	Lock.Pins = LockpickPins();
	const UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr) Lock.bRememberAngle = Data->HasF4sePlugin(TEXT("RememberPickAngleUpdated.dll"));
	Lock.LevelName = Scripts ? Scripts->GetLockLevelName(Level) : FString(LevelName(Level));
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(TEXT("UILockpickingEnter"));
	// The game's 3D lock, at the view's size (the flat drawing if its models can't be had).
	UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
	FVector2D ViewSize(1280.0, 720.0);
	if (World && World->GetGameViewport()) World->GetGameViewport()->GetViewportSize(ViewSize);
	if (ACELockpickRig* Rig = World ? World->SpawnActor<ACELockpickRig>() : nullptr)
	{
		if (Rig->Build(int32(ViewSize.X), int32(ViewSize.Y))) Lock.Rig = Rig;
		else Rig->Destroy();
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Lockpick %s: level %d (%s), %d pins"), *Lock.Reference.ToString(), Level, *Lock.LevelName, Lock.Pins);
	Show(EScreen::Lockpick);
}

TSharedRef<SWidget> FCEFrontEnd::BuildLockpick()
{
	TSharedRef<SLockpickView> View = SNew(SLockpickView);
	View->State = &Lock;
	if (ACELockpickRig* Rig = Lock.Rig.Get())
	{
		View->Picture.SetResourceObject(Rig->GetTarget());
		View->Picture.ImageSize = FVector2D(Rig->GetTarget()->SizeX, Rig->GetTarget()->SizeY);
		View->Picture.DrawAs = ESlateBrushDrawType::Image;
	}
	View->OnKey = [this](const FKey& Key, bool bDown) { return LockpickKey(Key, bDown); };
	View->OnAim = [this](float Angle) { LockpickAim(Angle); };
	return View;
}

bool FCEFrontEnd::LockpickKey(const FKey& Key, bool bDown)
{
	if (bDown && (Key == EKeys::Tab || Key == EKeys::Escape))
	{
		Hide();
		return true;
	}
	if (Key == EKeys::A || Key == EKeys::D || Key == EKeys::W || Key == EKeys::S || Key == EKeys::Left || Key == EKeys::Right
		|| Key == EKeys::SpaceBar || Key == EKeys::LeftMouseButton)
	{
		if (bDown) Lock.Held.Add(Key);
		else Lock.Held.Remove(Key);
		return true;
	}
	return false;
}

void FCEFrontEnd::LockpickAim(float Angle)
{
	if (Lock.bTurning || Lock.Turn > 0.f || Lock.bTestAim) return;
	if (FMath::Abs(Angle - Lock.Pick) >= 6.f)
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(TEXT("UILockpickingPickMovement"));
	}
	Lock.Pick = Angle;
}

void FCEFrontEnd::TestPick(float Angle, float Seconds)
{
	if (Screen != EScreen::Lockpick) return;
	// 999: right on the sweet spot.
	Lock.Pick = Angle >= 900.f ? Lock.SweetSpot : FMath::Clamp(Angle, -90.f, 90.f);
	Lock.TestTurn = Seconds;
	Lock.bTestAim = true;
	UE_LOG(LogCommonwealth, Log, TEXT("Lockpick test: pick at %.0f (sweet spot %.0f, width %.0f), turning %.1f s"), Lock.Pick, Lock.SweetSpot, Lock.Width, Seconds);
}

void FCEFrontEnd::TickLockpick(float DeltaSeconds)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get());
	Lock.Since += DeltaSeconds;
	Lock.PickSince += DeltaSeconds;
	ON_SCOPE_EXIT
	{
		if (ACELockpickRig* Rig = Lock.Rig.Get()) Rig->Pose(Lock.Since, Lock.PickSince, Lock.Pick, Lock.Turn / 90.f, Lock.Strain, Lock.Broken);
	};
	if (Lock.Broken >= 0.f)
	{
		// The broken pin falls away; then a new one goes in.
		Lock.Broken += DeltaSeconds;
		Lock.Turn = FMath::Max(0.f, Lock.Turn - 300.f * DeltaSeconds);
		if (Lock.Broken < 0.9f) return;
		Lock.Broken = -1.f;
		Lock.PickSince = 0.f;
		if (Lock.Pins <= 0)
		{
			if (Owner.IsValid()) Owner->ClientNotification(TEXT("You have no bobby pins left."));
			Hide();
			return;
		}
	}
	// Nothing turns while the lock and pin come into place.
	const bool bSettling = Lock.Rig.IsValid() && (Lock.Since < 1.35f || Lock.PickSince < 1.0f);
	Lock.TestTurn = bSettling ? Lock.TestTurn : FMath::Max(0.f, Lock.TestTurn - DeltaSeconds);
	const bool bTurning = !bSettling && (Lock.Held.Num() > 0 || Lock.TestTurn > 0.f);
	if (bTurning && !Lock.bTurning && Audio) Lock.TurnSound = Audio->PlayEditorId(TEXT("UILockpickingCylinderTurn"));
	Lock.bTurning = bTurning;
	// How far the lock gives: all the way within the sweet spot, less and less across the give round it.
	const float Off = FMath::Max(0.f, FMath::Abs(Lock.Pick - Lock.SweetSpot) - Lock.Width * 0.5f);
	const float Allowed = 90.f * FMath::Clamp(1.f - Off / Lock.Give, 0.f, 1.f);
	float Strain = 0.f;
	if (bTurning)
	{
		Lock.Turn = FMath::Min(Lock.Turn + 150.f * DeltaSeconds, FMath::Max(Allowed, 2.f));
		if (Lock.Turn >= 89.f)
		{
			// Open.
			UE_LOG(LogCommonwealth, Log, TEXT("Lockpick %s: unlocked"), *Lock.Reference.ToString());
			if (Audio) Audio->PlayEditorId(TEXT("UILockpickingUnlock"));
			if (Owner.IsValid()) Owner->ServerLockpickResult(FCEFormRef(Lock.Reference), true, false);
			Lock.Reference = FFormKey();
			Hide();
			return;
		}
		if (Lock.Turn >= FMath::Max(Allowed, 2.f) - 0.01f)
		{
			// Stuck: the pick takes the strain until it snaps (sooner on harder locks).
			Strain = 1.f;
			const float Seconds = Lock.Level <= 25 ? 1.6f : Lock.Level <= 50 ? 1.3f : Lock.Level <= 75 ? 1.0f : 0.8f;
			if (!Lock.bUnbreakable) Lock.Health -= DeltaSeconds / Seconds;
			if (Lock.Health <= 0.f)
			{
				UE_LOG(LogCommonwealth, Log, TEXT("Lockpick %s: the pin broke (pick %.0f, sweet spot %.0f)"), *Lock.Reference.ToString(), Lock.Pick, Lock.SweetSpot);
				if (Audio) Audio->PlayEditorId(TEXT("UILockpickingPickBreak"));
				if (Owner.IsValid()) Owner->ServerLockpickResult(FCEFormRef(Lock.Reference), false, false);
				Lock.Pins = FMath::Max(0, Lock.Pins - 1);
				Lock.Health = 1.f;
				if (!Lock.bRememberAngle) Lock.Pick = 0.f;
				Lock.Held.Reset();
				Lock.TestTurn = 0.f;
				Lock.Strain = 0.f;
				Lock.Broken = 0.f;
				if (Audio && Lock.StrainSound) { Audio->Stop(Lock.StrainSound, 0.1f); Lock.StrainSound = 0; }
				return;
			}
		}
	}
	else
	{
		// Let go: the lock springs back.
		Lock.Turn = FMath::Max(0.f, Lock.Turn - 300.f * DeltaSeconds);
	}
	if (Audio && Strain > 0.f && !Lock.StrainSound) Lock.StrainSound = Audio->PlayEditorId(TEXT("UILockpickingPickTensionLPM"));
	if (Audio && Strain <= 0.f && Lock.StrainSound)
	{
		Audio->Stop(Lock.StrainSound, 0.1f);
		Lock.StrainSound = 0;
	}
	Lock.Strain = Strain;
}
