// SPDX-License-Identifier: MIT
#include "CEFrontEnd.h"
#include "HAL/IConsoleManager.h"
#include "CECharacter.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	TAutoConsoleVariable<bool> CVarCharGenBody(TEXT("ce.CharGen.Body"), false, TEXT("Character creation opens on the whole body rather than the face."));
	const FLinearColor Ink(0.86f, 0.93f, 0.80f);
	const FLinearColor Dim(0.45f, 0.52f, 0.42f);

	FSlateFontInfo Font(int32 Size, const char* Style = "Regular") { return FCoreStyle::GetDefaultFontStyle(Style, Size); }

	TSharedRef<SWidget> Label(const FString& Text, int32 Size = 14, const FLinearColor& Color = Ink)
	{
		return SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(Size)).ColorAndOpacity(Color);
	}

	/** A menu button: text, what it does, and (optionally) when it can be used and why not. */
	TSharedRef<SWidget> MenuButton(const FString& Text, TFunction<void()> OnClick, TFunction<bool()> Enabled = nullptr, const FString& Why = FString())
	{
		return SNew(SBox).WidthOverride(320.f).Padding(0.f, 4.f)
			[
				SNew(SButton)
				.HAlign(HAlign_Center)
				.ContentPadding(FMargin(16.f, 8.f))
				.IsEnabled_Lambda([Enabled] { return !Enabled || Enabled(); })
				.ToolTipText(FText::FromString(Why))
				.OnClicked_Lambda([OnClick] { if (OnClick) OnClick(); return FReply::Handled(); })
				[
					SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(18))
				]
			];
	}

	TSharedRef<SWidget> SmallButton(const FString& Text, TFunction<void()> OnClick)
	{
		return SNew(SButton)
			.ContentPadding(FMargin(8.f, 2.f))
			.OnClicked_Lambda([OnClick] { OnClick(); return FReply::Handled(); })
			[
				SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(12))
			];
	}

	/** One line of character creation: a name, back and forward, and the current choice ("< Hair: Bob (3/40) >"). */
	TSharedRef<SWidget> ChoiceRow(const FString& Name, TFunction<int32()> Count, TFunction<int32()> Current, TFunction<FString(int32)> NameOf,
		TFunction<void(int32)> Choose)
	{
		auto Step = [Count, Current, Choose](int32 By)
		{
			const int32 N = Count();
			if (N <= 0) return;
			const int32 At = FMath::Max(Current(), 0);
			Choose(((At + By) % N + N) % N);
		};
		auto Value = [Count, Current, NameOf]
		{
			const int32 N = Count();
			const int32 At = Current();
			if (At < 0 || At >= N) return FText::FromString(N > 0 ? TEXT("(custom)") : TEXT("(none offered)"));
			return FText::FromString(FString::Printf(TEXT("%s   %d / %d"), *NameOf(At), At + 1, N));
		};
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(110.f)[Label(Name, 13, Dim)]
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.f)[SmallButton(TEXT("<<"), [Step] { Step(-10); })]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.f)[SmallButton(TEXT("<"), [Step] { Step(-1); })]
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(6.f, 0.f)
			[
				SNew(STextBlock).Text_Lambda(Value).Font(Font(13)).ColorAndOpacity(Ink).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.f)[SmallButton(TEXT(">"), [Step] { Step(1); })]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.f)[SmallButton(TEXT(">>"), [Step] { Step(10); })];
	}

	const TCHAR* PartLabel(uint8 Type)
	{
		switch (Type)
		{
		case 1: return TEXT("Face");
		case 2: return TEXT("Eyes");
		case 3: return TEXT("Hair");
		case 4: return TEXT("Facial hair");
		case 5: return TEXT("Scar");
		case 6: return TEXT("Eyebrows");
		default: return TEXT("Other");
		}
	}
}

FCEFrontEnd::~FCEFrontEnd()
{
	if (Widget && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(Widget.ToSharedRef());
	Widget.Reset();
}

ACECharacter* FCEFrontEnd::GetBody() const
{
	return Owner.IsValid() ? Cast<ACECharacter>(Owner->GetPawn()) : nullptr;
}

TSharedPtr<const FCEGameData> FCEFrontEnd::GetData() const
{
	UGameInstance* Instance = Owner.IsValid() ? Owner->GetGameInstance() : nullptr;
	UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
}

void FCEFrontEnd::SetInputForMenu(bool bMenu)
{
	if (!Owner.IsValid()) return;
	Owner->SetShowMouseCursor(bMenu);
	Owner->SetIgnoreMoveInput(bMenu);
	Owner->SetIgnoreLookInput(bMenu);
	if (bMenu && Widget)
	{
		FInputModeUIOnly Mode;
		Mode.SetWidgetToFocus(Widget);
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Owner->SetInputMode(Mode);
	}
	else
	{
		Owner->SetInputMode(FInputModeGameOnly());
	}
	// SetIgnore* count up and down: keep them balanced by resetting when leaving the menus.
	if (!bMenu)
	{
		Owner->ResetIgnoreMoveInput();
		Owner->ResetIgnoreLookInput();
	}
}

void FCEFrontEnd::Show(EScreen NewScreen)
{
	if (!Owner.IsValid()) return;
	UGameViewportClient* View = Owner->GetWorld() ? Owner->GetWorld()->GetGameViewport() : nullptr;
	if (Widget && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(Widget.ToSharedRef());
	Widget.Reset();
	Rows.Reset();
	const EScreen Was = Screen;
	Screen = NewScreen;
	if (ACECharacter* Body = GetBody(); Body && Was == EScreen::CharGen && NewScreen != EScreen::CharGen) Body->SetPortrait(false);
	if (NewScreen == EScreen::None || !View)
	{
		Screen = EScreen::None;
		SetInputForMenu(false);
		return;
	}
	switch (NewScreen)
	{
	case EScreen::MainMenu: Widget = BuildMainMenu(); break;
	case EScreen::Pause: Widget = BuildPause(); break;
	case EScreen::CharGen: Widget = BuildCharGen(); break;
	default: break;
	}
	Viewport = View;
	View->AddViewportWidgetContent(Widget.ToSharedRef(), 20);
	SetInputForMenu(true);
	UE_LOG(LogCommonwealth, Log, TEXT("Front end: %s"), NewScreen == EScreen::MainMenu ? TEXT("main menu") : NewScreen == EScreen::Pause ? TEXT("pause menu") : TEXT("character creation"));
}

void FCEFrontEnd::Tick(float DeltaSeconds)
{
	if (Screen != EScreen::CharGen) return;
	ACECharacter* Body = GetBody();
	if (!Body) return;
	if (Turning != 0.f) Yaw = FMath::UnwindDegrees(Yaw + Turning * 90.f * DeltaSeconds);
	Body->SetPortrait(true, bFace, Yaw);
}

TSharedRef<SWidget> FCEFrontEnd::BuildMainMenu()
{
	TWeakObjectPtr<ACEPlayerController> Who = Owner;
	auto Ready = [this] { return GetData().IsValid(); };
	auto Status = [Who]
	{
		UGameInstance* Instance = Who.IsValid() ? Who->GetGameInstance() : nullptr;
		UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		if (!World) return FText();
		if (!World->IsGameDataReady())
		{
			const FString Step = World->GetLoadStatus();
			return FText::FromString(Step.IsEmpty() ? TEXT("Loading game data...") : Step);
		}
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World->GetGameData(Error);
		return FText::FromString(Data ? FString::Printf(TEXT("%d plugins loaded"), Data->GetLoadOrder().Num()) : Error);
	};
	const FString Soon = TEXT("Not available yet");
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.012f, 0.016f, 0.012f, 1.f))
		.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
		[
			SNew(SOverlay)
			+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Center).Padding(120.f, 0.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("COMMONWEALTH"))).Font(Font(44, "Bold")).ColorAndOpacity(Ink)
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 40.f)[Label(TEXT("ENGINE"), 18, Dim)]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Continue"), nullptr, [] { return false; }, TEXT("No saved games yet"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("New"), [Who] { if (Who.IsValid()) Who->NewGame(); }, Ready, TEXT("Waiting for the game data to load"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Load"), nullptr, [] { return false; }, TEXT("No saved games yet"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Multiplayer"), nullptr, [] { return false; }, Soon)]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Settings"), nullptr, [] { return false; }, Soon)]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Quit"), [Who] { if (Who.IsValid()) Who->ConsoleCommand(TEXT("quit")); })]
			]
			+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Bottom).Padding(120.f, 0.f, 0.f, 40.f)
			[
				SNew(STextBlock).Text_Lambda(Status).Font(Font(12)).ColorAndOpacity(Dim)
			]
		];
}

TSharedRef<SWidget> FCEFrontEnd::BuildPause()
{
	TWeakObjectPtr<ACEPlayerController> Who = Owner;
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.6f))
		.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
		[
			SNew(SOverlay)
			+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 0.f, 0.f, 24.f)[Label(TEXT("PAUSED"), 28)]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Resume"), [this] { Hide(); })]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Edit character"), [this] { Show(EScreen::CharGen); })]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Settings"), nullptr, [] { return false; }, TEXT("Not available yet"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Quit"), [Who] { if (Who.IsValid()) Who->ConsoleCommand(TEXT("quit")); })]
			]
		];
}

void FCEFrontEnd::UpdateOptions()
{
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data) return;
	if (bOptionsValid && OptionsRace == Working.Race.ToKey() && bOptionsFemale == Working.bFemale) return;
	const double Start = FPlatformTime::Seconds();
	Options = CEWorld::CharGenOptions(*Data, Working.Race.ToKey(), Working.bFemale);
	OptionsRace = Working.Race.ToKey();
	bOptionsFemale = Working.bFemale;
	bOptionsValid = true;
	UE_LOG(LogCommonwealth, Log, TEXT("Character creation: %s %s: %d races, %d presets, %d hairstyles, %d hair colours (%.0f ms)"),
		*Working.Race.ToKey().ToString(), Working.bFemale ? TEXT("female") : TEXT("male"), Options.Races.Num(), Options.Presets.Num(),
		Options.HeadParts[3].Num(), Options.HairColors.Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
}

void FCEFrontEnd::Apply()
{
	if (ACECharacter* Body = GetBody()) Body->ServerSetAppearance(Working);
}

void FCEFrontEnd::ApplyPreset(int32 Index)
{
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data || !Options.Presets.IsValidIndex(Index)) return;
	Working = CEWorld::ApplyPreset(*Data, Working, Options.Presets[Index].Form);
	PresetIndex = Index;
	Apply();
}

TSharedRef<SWidget> FCEFrontEnd::BuildCharGen()
{
	if (ACECharacter* Body = GetBody()) Working = Body->GetAppearance();
	bFace = !CVarCharGenBody.GetValueOnGameThread();
	bOptionsValid = false;
	PresetIndex = -1;
	UpdateOptions();
	Rows = SNew(SVerticalBox);
	RefreshCharGenRows();
	auto Toggle = [this](bool bWantFace) { bFace = bWantFace; };
	return SNew(SOverlay)
		+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Fill).Padding(24.f)
		[
			SNew(SBorder)
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.01f, 0.014f, 0.01f, 0.82f))
			.Padding(18.f)
			[
				SNew(SBox).WidthOverride(520.f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 12.f)[Label(TEXT("CHARACTER"), 24)]
					+ SVerticalBox::Slot().FillHeight(1.f)
					[
						SNew(SScrollBox) + SScrollBox::Slot()[Rows.ToSharedRef()]
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 12.f, 0.f, 0.f)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().Padding(2.f)[SmallButton(TEXT("Face"), [Toggle] { Toggle(true); })]
						+ SHorizontalBox::Slot().AutoWidth().Padding(2.f)[SmallButton(TEXT("Body"), [Toggle] { Toggle(false); })]
						+ SHorizontalBox::Slot().AutoWidth().Padding(12.f, 2.f, 2.f, 2.f)[SmallButton(TEXT("Turn left"), [this] { Yaw = FMath::UnwindDegrees(Yaw - 30.f); })]
						+ SHorizontalBox::Slot().AutoWidth().Padding(2.f)[SmallButton(TEXT("Turn right"), [this] { Yaw = FMath::UnwindDegrees(Yaw + 30.f); })]
						+ SHorizontalBox::Slot().FillWidth(1.f)
						+ SHorizontalBox::Slot().AutoWidth()
						[
							SNew(SButton).ContentPadding(FMargin(18.f, 6.f)).OnClicked_Lambda([this] { Hide(); return FReply::Handled(); })
							[
								SNew(STextBlock).Text(FText::FromString(TEXT("Done"))).Font(Font(16, "Bold"))
							]
						]
					]
				]
			]
		];
}

void FCEFrontEnd::RefreshCharGenRows()
{
	if (!Rows) return;
	Rows->ClearChildren();
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data)
	{
		Rows->AddSlot().AutoHeight()[Label(TEXT("The game data hasn't loaded."))];
		return;
	}
	auto AddRow = [this](TSharedRef<SWidget> Row) { Rows->AddSlot().AutoHeight().Padding(0.f, 3.f)[Row]; };
	auto Changed = [this]
	{
		// What's offered depends on race and sex: start from the first preset and rebuild the list.
		bOptionsValid = false;
		UpdateOptions();
		if (Options.Presets.Num()) ApplyPreset(0); else Apply();
		RefreshCharGenRows();
	};

	AddRow(ChoiceRow(TEXT("Sex"), [] { return 2; }, [this] { return Working.bFemale ? 1 : 0; },
		[](int32 i) { return FString(i ? TEXT("Female") : TEXT("Male")); },
		[this, Changed](int32 i) { if (Working.bFemale != (i == 1)) { Working.bFemale = i == 1; Changed(); } }));
	AddRow(ChoiceRow(TEXT("Race"), [this] { return Options.Races.Num(); },
		[this] { return Options.Races.IndexOfByPredicate([&](const FCECharGenOption& O) { return O.Form == Working.Race.ToKey(); }); },
		[this](int32 i) { return Options.Races[i].Name; },
		[this, Changed](int32 i) { if (Working.Race.ToKey() != Options.Races[i].Form) { Working.Race = FCEFormRef(Options.Races[i].Form); Changed(); } }));
	AddRow(ChoiceRow(TEXT("Preset"), [this] { return Options.Presets.Num(); }, [this] { return PresetIndex; },
		[this](int32 i) { return Options.Presets[i].Name.IsEmpty() ? FString::Printf(TEXT("Preset %d"), i + 1) : Options.Presets[i].Name; },
		[this](int32 i) { ApplyPreset(i); }));

	// Head parts: hair, facial hair, eyes, brows, scars (the optional ones with a "none").
	for (const uint8 Type : { uint8(3), uint8(4), uint8(6), uint8(2), uint8(5) })
	{
		if (Options.HeadParts[Type].IsEmpty()) continue;
		const bool bOptional = Type == 4 || Type == 5;
		const int32 Offset = bOptional ? 1 : 0;
		TWeakPtr<const FCEGameData> WeakData = Data;
		AddRow(ChoiceRow(PartLabel(Type), [this, Type, Offset] { return Options.HeadParts[Type].Num() + Offset; },
			[this, Type, Offset]
			{
				for (const FCEFormRef& Part : Working.HeadParts)
				{
					const int32 At = Options.HeadParts[Type].IndexOfByPredicate([&](const FCECharGenOption& O) { return O.Form == Part.ToKey(); });
					if (At != INDEX_NONE) return At + Offset;
				}
				return Offset ? 0 : -1;
			},
			[this, Type, Offset](int32 i) { return i < Offset ? FString(TEXT("None")) : Options.HeadParts[Type][i - Offset].Name; },
			[this, Type, Offset, WeakData](int32 i)
			{
				const TSharedPtr<const FCEGameData> D = WeakData.Pin();
				if (!D) return;
				CEWorld::SetHeadPart(*D, Working, Type, i < Offset ? FFormKey() : Options.HeadParts[Type][i - Offset].Form);
				PresetIndex = -1;
				Apply();
			}));
	}
	if (Options.HairColors.Num())
	{
		AddRow(ChoiceRow(TEXT("Hair colour"), [this] { return Options.HairColors.Num(); },
			[this] { return Options.HairColors.IndexOfByPredicate([&](const FCECharGenOption& O) { return O.Form == Working.HairColor.ToKey(); }); },
			[this](int32 i) { return Options.HairColors[i].Name; },
			[this](int32 i) { Working.HairColor = FCEFormRef(Options.HairColors[i].Form); Apply(); }));
	}
	// Body shape: a point in the thin / muscular / large triangle (the three are normalised when applied).
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		static const TCHAR* Names[] = { TEXT("Thin"), TEXT("Muscular"), TEXT("Large") };
		AddRow(ChoiceRow(Names[Axis], [] { return 11; },
			[this, Axis]
			{
				const float Sum = FMath::Max(Working.Weights.X + Working.Weights.Y + Working.Weights.Z, 1e-4f);
				return FMath::RoundToInt(Working.Weights[Axis] / Sum * 10.f);
			},
			[](int32 i) { return FString::Printf(TEXT("%d%%"), i * 10); },
			[this, Axis](int32 i)
			{
				// Set this one; the other two share what's left in their current proportion.
				const float Want = i / 10.f;
				const int32 A = (Axis + 1) % 3, B = (Axis + 2) % 3;
				const float Rest = Working.Weights[A] + Working.Weights[B];
				Working.Weights[Axis] = Want;
				Working.Weights[A] = Rest > 1e-4f ? Working.Weights[A] / Rest * (1.f - Want) : (1.f - Want) * 0.5f;
				Working.Weights[B] = Rest > 1e-4f ? Working.Weights[B] / Rest * (1.f - Want) : (1.f - Want) * 0.5f;
				Apply();
			}));
	}
	// Face: a preset per feature group, then the sliders (-1 to 1).
	for (int32 g = 0; g < Options.FaceGroups.Num(); ++g)
	{
		AddRow(ChoiceRow(Options.FaceGroups[g].Name, [this, g] { return Options.FaceGroups.IsValidIndex(g) ? Options.FaceGroups[g].Keys.Num() + 1 : 0; },
			[this, g] { return Options.FaceGroups.IsValidIndex(g) ? CEWorld::GetFacePreset(Options.FaceGroups[g], Working) + 1 : 0; },
			[this, g](int32 i) { return i == 0 ? FString(TEXT("Default")) : Options.FaceGroups[g].Names[i - 1]; },
			[this, g](int32 i)
			{
				if (!Options.FaceGroups.IsValidIndex(g)) return;
				CEWorld::SetFacePreset(Options.FaceGroups[g], Working, i - 1);
				PresetIndex = -1;
				Apply();
			}));
	}
	for (const FCECharGenSlider& Slider : Options.FaceSliders)
	{
		const uint32 Key = Slider.Key;
		AddRow(ChoiceRow(Slider.Name, [] { return 21; },
			[this, Key] { return FMath::Clamp(FMath::RoundToInt(Working.GetMorph(Key) * 10.f) + 10, 0, 20); },
			[](int32 i) { return FString::Printf(TEXT("%+.1f"), (i - 10) / 10.f); },
			[this, Key](int32 i) { Working.SetMorph(Key, (i - 10) / 10.f); PresetIndex = -1; Apply(); }));
	}
	// Sculpt: pick a region, then its settings (only the ones that move something), each -1..1.
	if (Options.SculptRegions.Num())
	{
		SculptIndex = FMath::Clamp(SculptIndex, 0, Options.SculptRegions.Num() - 1);
		AddRow(ChoiceRow(TEXT("Sculpt"), [this] { return Options.SculptRegions.Num(); }, [this] { return SculptIndex; },
			[this](int32 i) { return Options.SculptRegions[i].Name; },
			[this](int32 i) { SculptIndex = i; RefreshCharGenRows(); }));
		const FCECharGenSculptRegion Region = Options.SculptRegions[SculptIndex];
		static const TCHAR* AxisNames[] = { TEXT("  Move X"), TEXT("  Move Y"), TEXT("  Move Z"), TEXT("  Turn X"), TEXT("  Turn Y"), TEXT("  Turn Z"), TEXT("  Size") };
		for (int32 Axis = 0; Axis < 7; ++Axis)
		{
			if (!Region.bAxis[Axis]) continue;
			const uint32 Id = Region.Id;
			auto Get = [this, Id, Axis]
			{
				const FCEFaceRegion R = Working.GetFaceRegion(Id);
				return Axis < 3 ? R.Position[Axis] : Axis < 6 ? R.Rotation[Axis - 3] : R.Scale;
			};
			AddRow(ChoiceRow(AxisNames[Axis], [] { return 21; },
				[Get] { return FMath::Clamp(FMath::RoundToInt(Get() * 10.f) + 10, 0, 20); },
				[](int32 i) { return FString::Printf(TEXT("%+.1f"), (i - 10) / 10.f); },
				[this, Id, Axis](int32 i)
				{
					FCEFaceRegion R = Working.GetFaceRegion(Id);
					const float V = (i - 10) / 10.f;
					if (Axis < 3) R.Position[Axis] = V; else if (Axis < 6) R.Rotation[Axis - 3] = V; else R.Scale = V;
					Working.SetFaceRegion(R);
					PresetIndex = -1;
					Apply();
				}));
		}
	}
	// Tints: pick a group (skin tone, makeup, dirt, scars, face tattoos...), an option in it, then its strength and
	// colour. Several options of a group can be on at once.
	if (Options.TintGroups.Num())
	{
		TintGroupIndex = FMath::Clamp(TintGroupIndex, 0, Options.TintGroups.Num() - 1);
		const FCECharGenTintGroup& Group = Options.TintGroups[TintGroupIndex];
		TintOptionIndex = FMath::Clamp(TintOptionIndex, 0, Group.Options.Num() - 1);
		AddRow(ChoiceRow(TEXT("Tint"), [this] { return Options.TintGroups.Num(); }, [this] { return TintGroupIndex; },
			[this](int32 i) { return Options.TintGroups[i].Name; },
			[this](int32 i)
			{
				TintGroupIndex = i;
				// Start on an option that's set, if any.
				const FCECharGenTintGroup& G = Options.TintGroups[i];
				TintOptionIndex = FMath::Max(0, G.Options.IndexOfByPredicate([&](const FCECharGenTintOption& O) { return Working.FindTint(O.Index) != nullptr; }));
				RefreshCharGenRows();
			}));
		const int32 g = TintGroupIndex;
		auto Option = [this, g]() -> const FCECharGenTintOption* { return Options.TintGroups.IsValidIndex(g) && Options.TintGroups[g].Options.IsValidIndex(TintOptionIndex) ? &Options.TintGroups[g].Options[TintOptionIndex] : nullptr; };
		if (Group.Options.Num() > 1)
		{
			AddRow(ChoiceRow(TEXT("  Option"), [this, g] { return Options.TintGroups.IsValidIndex(g) ? Options.TintGroups[g].Options.Num() : 0; }, [this] { return TintOptionIndex; },
				[this, g](int32 i)
				{
					const FCECharGenTintOption& O = Options.TintGroups[g].Options[i];
					return Working.FindTint(O.Index) ? O.Name + TEXT("  (on)") : O.Name;
				},
				[this](int32 i) { TintOptionIndex = i; RefreshCharGenRows(); }));
		}
		const FCECharGenTintOption* Current = Option();
		if (Current && Current->bOnOff)
		{
			AddRow(ChoiceRow(TEXT("  Wear"), [] { return 2; }, [this, Option] { const FCECharGenTintOption* O = Option(); return O && Working.FindTint(O->Index) ? 1 : 0; },
				[](int32 i) { return FString(i ? TEXT("On") : TEXT("Off")); },
				[this, Option](int32 i) { if (const FCECharGenTintOption* O = Option()) { CEWorld::SetTint(*O, Working, i ? 1.f : 0.f); PresetIndex = -1; Apply(); } }));
		}
		else if (Current)
		{
			AddRow(ChoiceRow(TEXT("  Amount"), [] { return 11; },
				[this, Option] { const FCECharGenTintOption* O = Option(); const FCETint* T = O ? Working.FindTint(O->Index) : nullptr; return T ? FMath::Clamp(FMath::RoundToInt(T->Value * 10.f), 0, 10) : 0; },
				[](int32 i) { return i ? FString::Printf(TEXT("%d%%"), i * 10) : FString(TEXT("None")); },
				[this, Option](int32 i) { if (const FCECharGenTintOption* O = Option()) { CEWorld::SetTint(*O, Working, i / 10.f); PresetIndex = -1; Apply(); } }));
		}
		if (Current && Current->Colors.Num())
		{
			AddRow(ChoiceRow(TEXT("  Colour"), [Option] { const FCECharGenTintOption* O = Option(); return O ? O->Colors.Num() : 0; },
				[this, Option]
				{
					const FCECharGenTintOption* O = Option();
					const FCETint* T = O ? Working.FindTint(O->Index) : nullptr;
					return T ? O->Colors.IndexOfByPredicate([T](const FCECharGenTintColor& C) { return C.Template == T->Template; }) : 0;
				},
				[Option](int32 i) { const FCECharGenTintOption* O = Option(); return O ? O->Colors[i].Name : FString(); },
				[this, Option](int32 i)
				{
					const FCECharGenTintOption* O = Option();
					if (!O) return;
					// Picking a colour turns the option on (at its default strength) if it was off.
					const FCETint* T = Working.FindTint(O->Index);
					CEWorld::SetTint(*O, Working, T ? T->Value : O->Default, O->Colors[i].Template);
					PresetIndex = -1;
					Apply();
				}));
		}
	}
	// Clothes off to see the skin (body tattoos), and back on.
	AddRow(ChoiceRow(TEXT("Clothes"), [] { return 2; }, [this] { return Working.Worn.Num() || TakenOff.IsEmpty() ? 1 : 0; },
		[](int32 i) { return FString(i ? TEXT("On") : TEXT("Off")); },
		[this](int32 i)
		{
			if (i == 0 && Working.Worn.Num()) { TakenOff = Working.Worn; Working.Worn.Reset(); Apply(); }
			else if (i == 1 && TakenOff.Num()) { Working.Worn = MoveTemp(TakenOff); TakenOff.Reset(); Apply(); }
		}));
	// Skin overlays (tattoos from LooksMenu overlay mods): pick one, wear it or not.
	if (Options.Overlays.Num())
	{
		OverlayIndex = FMath::Clamp(OverlayIndex, 0, Options.Overlays.Num() - 1);
		AddRow(ChoiceRow(TEXT("Tattoo"), [this] { return Options.Overlays.Num(); }, [this] { return OverlayIndex; },
			[this](int32 i) { return Working.Overlays.Contains(Options.Overlays[i].Key) ? Options.Overlays[i].Name + TEXT("  (on)") : Options.Overlays[i].Name; },
			[this](int32 i) { OverlayIndex = i; }));
		AddRow(ChoiceRow(TEXT("  Wear"), [] { return 2; },
			[this] { return Options.Overlays.IsValidIndex(OverlayIndex) && Working.Overlays.Contains(Options.Overlays[OverlayIndex].Key) ? 1 : 0; },
			[](int32 i) { return FString(i ? TEXT("On") : TEXT("Off")); },
			[this](int32 i)
			{
				if (!Options.Overlays.IsValidIndex(OverlayIndex)) return;
				CEWorld::SetOverlay(Working, Options.Overlays[OverlayIndex].Key, i == 1);
				Apply();
			}));
	}
}
