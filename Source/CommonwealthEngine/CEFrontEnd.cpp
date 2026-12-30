// SPDX-License-Identifier: MIT
#include "CEFrontEnd.h"
#include "CEInterface.h"
#include "CEGameState.h"
#include "CEWorld/CEExteriorActor.h"
#include "CELockpickRig.h"
#include "CEUI/CEMovie.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "CEData/DataVfs.h"
#include "Widgets/Layout/SBox.h"
#include "CEWorld/CEAudio.h"
#include "Engine/Engine.h"
#include "Widgets/SWindow.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Scalability.h"
#include "Kismet/KismetSystemLibrary.h"
#include "GameFramework/PlayerState.h"
#include "GameFramework/GameUserSettings.h"
#include "Engine/NetDriver.h"
#include "GameFramework/GameStateBase.h"
#include "CESettings.h"
#include "CEGraphicsSettings.h"
#include "CEData/LooksMenuPresets.h"
#include "HAL/IConsoleManager.h"
#include "CECharacter.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEModCheck.h"
#include "Async/Async.h"
#include "Widgets/Input/SCheckBox.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Styling/CoreStyle.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "InputCoreTypes.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"
#include "CESaveGame.h"

namespace
{
	TAutoConsoleVariable<bool> CVarMenuTiming(TEXT("ce.UI.MenuTiming"), false, TEXT("Log how long each menu takes to build and show, and the menu-open scripts after it."));
	TAutoConsoleVariable<bool> CVarCharGenBody(TEXT("ce.CharGen.Body"), false, TEXT("Character creation opens on the whole body rather than the face."));
	TAutoConsoleVariable<bool> CVarCharGenMovie(TEXT("ce.CharGen.Movie"), true, TEXT("Character creation shows the game's own menu (Interface/LooksMenu.swf) rather than the engine's list."));
	const FLinearColor Ink(0.86f, 0.93f, 0.80f);
	const FLinearColor Dim(0.45f, 0.52f, 0.42f);

	FSlateFontInfo Font(int32 Size, const char* Style = "Regular") { return FCoreStyle::GetDefaultFontStyle(Style, Size); }

	TSharedRef<SWidget> Label(const FString& Text, int32 Size = 14, const FLinearColor& Color = Ink)
	{
		return SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(Size)).ColorAndOpacity(Color);
	}

	/** An interface sound (a SNDR editor ID: UIMenuOK...), not placed. */
	void PlayUISound(const TCHAR* EditorId)
	{
		if (!GEngine) return;
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (!World || (Context.WorldType != EWorldType::Game && Context.WorldType != EWorldType::PIE)) continue;
			if (UCEAudioSubsystem* Audio = World->GetSubsystem<UCEAudioSubsystem>())
			{
				Audio->PlayEditorId(EditorId);
				return;
			}
		}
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
				.OnHovered_Lambda([] { PlayUISound(TEXT("UIMenuFocus")); })
				.OnClicked_Lambda([OnClick] { PlayUISound(TEXT("UIMenuOK")); if (OnClick) OnClick(); return FReply::Handled(); })
				[
					SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(18))
				]
			];
	}

	TSharedRef<SWidget> SmallButton(const FString& Text, TFunction<void()> OnClick)
	{
		return SNew(SButton)
			.ContentPadding(FMargin(8.f, 2.f))
			.OnClicked_Lambda([OnClick] { PlayUISound(TEXT("UIMenuPrevNext")); OnClick(); return FReply::Handled(); })
			[
				SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(12))
			];
	}

	/** One line of character creation: a name, back and forward, and the current choice ("< Hair: Bob (3/40) >"). */
	TSharedRef<SWidget> ChoiceRow(const FString& Name, TFunction<int32()> Count, TFunction<int32()> Current, TFunction<FString(int32)> NameOf,
		TFunction<void(int32)> Choose, float LabelWidth = 110.f, bool bShowCount = true)
	{
		auto Step = [Count, Current, Choose](int32 By)
		{
			const int32 N = Count();
			if (N <= 0) return;
			const int32 At = FMath::Max(Current(), 0);
			Choose(((At + By) % N + N) % N);
		};
		auto Value = [Count, Current, NameOf, bShowCount]
		{
			const int32 N = Count();
			const int32 At = Current();
			if (At < 0 || At >= N) return FText::FromString(N > 0 ? TEXT("(custom)") : TEXT("(none offered)"));
			return FText::FromString(bShowCount ? FString::Printf(TEXT("%s   %d / %d"), *NameOf(At), At + 1, N) : NameOf(At));
		};
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(LabelWidth)[Label(Name, 13, Dim)]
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

namespace FrontEndMovie
{
	/** Full screen movie that any key (or click) skips. */
	/** Takes the keys while it's up: Handle says whether one was used. */
	class SKeyCatcher : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SKeyCatcher) {}
			SLATE_DEFAULT_SLOT(FArguments, Content)
		SLATE_END_ARGS()
		void Construct(const FArguments& Args, TFunction<bool(const FKey&)> InHandle)
		{
			Handle = MoveTemp(InHandle);
			ChildSlot[Args._Content.Widget];
		}
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			return Handle && Handle(Event.GetKey()) ? FReply::Handled() : FReply::Unhandled();
		}
	private:
		TFunction<bool(const FKey&)> Handle;
	};

	class SMovieSkip : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMovieSkip) {}
			SLATE_DEFAULT_SLOT(FArguments, Content)
			SLATE_EVENT(FSimpleDelegate, OnSkip)
		SLATE_END_ARGS()
		void Construct(const FArguments& Args)
		{
			OnSkip = Args._OnSkip;
			ChildSlot[Args._Content.Widget];
		}
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			const FKey Key = Event.GetKey();
			if (Key == EKeys::Escape || Key == EKeys::SpaceBar || Key == EKeys::Enter || Key == EKeys::E || Key == EKeys::Gamepad_FaceButton_Bottom)
			{
				OnSkip.ExecuteIfBound();
			}
			return FReply::Handled();
		}
		virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent&) override
		{
			OnSkip.ExecuteIfBound();
			return FReply::Handled();
		}
	private:
		FSimpleDelegate OnSkip;
	};
}

FString FCEFrontEnd::VideoPath(const FString& Name) const
{
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data) return FString();
	// Bink 2 only ("KB2"): a mod's Bink 1 video ("BIK") can't play here, so the game's own one does.
	auto IsBink2 = [](const FString& Path)
	{
		TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*Path));
		uint8 Magic[3] = {};
		if (!File || File->TotalSize() < 3) return false;
		File->Serialize(Magic, 3);
		return Magic[0] == 'K' && Magic[1] == 'B' && Magic[2] == '2';
	};
	FDataVfs::FLocation Where;
	if (Data->GetVfs().Locate(FString(TEXT("video/")) + Name.ToLower(), Where) && Where.bLoose && IsBink2(Where.Source)) return Where.Source;
	const FString Stock = FPaths::Combine(Data->GetGameDataDir(), TEXT("Video"), Name);
	if (!Data->GetGameDataDir().IsEmpty() && IsBink2(Stock))
	{
		if (Where.bLoose) UE_LOG(LogCommonwealth, Log, TEXT("Movie %s: %s isn't Bink 2; playing the game's own"), *Name, *Where.Source);
		return Stock;
	}
	return FString();
}

bool FCEFrontEnd::PlayMovie(const FString& Name, TFunction<void()> OnDone)
{
	SkipMovie();
	StopMenuMovie();
	const FString Path = VideoPath(Name);
	TWeakObjectPtr<ACEPlayerController> Who = Owner;
	UCEMovie* Playing = Path.IsEmpty() ? nullptr : UCEMovie::Play(Path, false, [this, Who]
	{
		if (!Who.IsValid()) return;
		UE_LOG(LogCommonwealth, Log, TEXT("Movie: finished"));
		FullMovie.Reset();
		TFunction<void()> Done = MoveTemp(MovieDone);
		MovieDone = nullptr;
		if (Screen == EScreen::Movie) Show(EScreen::None);
		if (Done) Done();
	});
	if (!Playing)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Movie %s: not available"), *Name);
		if (OnDone) OnDone();
		return false;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Movie %s: playing (%s)"), *Name, *Path);
	FullMovie = Playing;
	MovieDone = MoveTemp(OnDone);
	Show(EScreen::Movie);
	return true;
}

void FCEFrontEnd::SkipMovie()
{
	if (UCEMovie* Playing = FullMovie.Get()) Playing->Stop();
	FullMovie.Reset();
}

void FCEFrontEnd::StopMenuMovie()
{
	if (UCEMovie* Playing = MenuMovie.Get()) Playing->Stop();
	MenuMovie.Reset();
	bMenuMovieTried = false;
	if (MenuMusic)
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->Stop(MenuMusic, 1.5f);
		MenuMusic = 0;
	}
}

void FCEFrontEnd::ShowDialogueChoices(int32 Id, const TArray<FString>& Prompts, const TArray<uint8>& Flags)
{
	DialogueId = Id;
	DialoguePrompts = Prompts;
	DialogueFlags = Flags;
	DialogueSelected = 0;
	const bool bList = Flags.Num() == Prompts.Num() && Flags.ContainsByPredicate([](uint8 F) { return (F & 0x4) != 0; });
	if (!bList)
	{
		DialogueFlags.Reset();
		DialoguePrompts.SetNum(4);
	}
	Show(EScreen::Dialogue);
}

void FCEFrontEnd::ChooseDialogue(int32 Choice)
{
	if (DialogueId < 0 || !DialoguePrompts.IsValidIndex(Choice) || DialoguePrompts[Choice].IsEmpty()) return;
	const int32 Id = DialogueId;
	DialogueId = -1;
	if (Screen == EScreen::Dialogue) Show(EScreen::None);
	PlayUISound(TEXT("UIMenuOK"));
	if (Owner.IsValid()) Owner->ServerMessageBoxChosen(Id, Choice);
}

TSharedRef<SWidget> FCEFrontEnd::BuildXdiDialogue()
{
	// XDI's settings (its defaults, the player's changes).
	UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	TMap<FString, FString> Ini;
	if (Scripts) Ini = Scripts->McmSettings(TEXT("XDI"));
	auto Flag = [&Ini](const TCHAR* Key, bool Default) { const FString* V = Ini.Find(FString(Key).ToLower() + TEXT(":dialoguemenu")); return V && !V->IsEmpty() ? FCString::Atoi(**V) != 0 : Default; };
	const bool bWrap = Flag(TEXT("bWrapText"), true), bDim = Flag(TEXT("bDimSpokenOptions"), true), bIcons = Flag(TEXT("bShowIcons"), true);
	const bool bQuestion = Flag(TEXT("bShowQuestionIcon"), true), bNumbers = Flag(TEXT("bShowOptionNumbers"), false), bHotkeys = Flag(TEXT("bEnableOptionHotkeys"), true);
	const bool bBrackets = Flag(TEXT("bShowBrackets"), true), bShade = Flag(TEXT("bShowShadedBackground"), true);
	TSharedRef<SVerticalBox> List = SNew(SVerticalBox);
	for (int32 i = 0; i < DialoguePrompts.Num(); ++i)
	{
		const uint8 F = DialogueFlags.IsValidIndex(i) ? DialogueFlags[i] : 0;
		FString Text = DialoguePrompts[i];
		// Without brackets: a "[Persuade]" or "[STR 6+]" tag in front goes.
		if (!bBrackets) { while (Text.StartsWith(TEXT("[")) && Text.Contains(TEXT("]"))) { Text = Text.Mid(Text.Find(TEXT("]")) + 1).TrimStart(); } }
		if (bNumbers) Text = FString::Printf(TEXT("%d. %s"), i + 1, *Text);
		const bool bSaid = bDim && (F & 0x1);
		// The game's categories, coloured: positive, negative, neutral, question.
		static const FLinearColor CategoryColours[4] = { FLinearColor(0.35f, 0.8f, 0.35f), FLinearColor(0.85f, 0.3f, 0.25f), FLinearColor(0.6f, 0.6f, 0.6f), FLinearColor(0.35f, 0.6f, 0.95f) };
		TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
		if (bIcons) Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
			[SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(CategoryColours[(F >> 4) & 3]).Padding(FMargin(3.f, 7.f))];
		Row->AddSlot().FillWidth(1.f).VAlign(VAlign_Center)
		[
			SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(16)).AutoWrapText(bWrap).OverflowPolicy(bWrap ? ETextOverflowPolicy::Clip : ETextOverflowPolicy::Ellipsis)
			.ColorAndOpacity_Lambda([this, i, bSaid] { return FSlateColor(i == DialogueSelected ? FLinearColor(1.f, 0.85f, 0.4f) : bSaid ? FLinearColor(0.5f, 0.5f, 0.5f) : FLinearColor::White); })
		];
		if (bQuestion && (F & 0x2)) Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 0.f, 0.f, 0.f)
			[SNew(STextBlock).Text(FText::FromString(TEXT("?"))).Font(Font(16, "Bold")).ColorAndOpacity(FLinearColor(0.35f, 0.6f, 0.95f))];
		List->AddSlot().AutoHeight().Padding(2.f)
		[
			SNew(SButton).ButtonColorAndOpacity(FLinearColor::Transparent).ContentPadding(FMargin(10.f, 4.f))
			.OnHovered_Lambda([this, i] { if (DialogueSelected != i) { DialogueSelected = i; PlayUISound(TEXT("UIMenuFocus")); } })
			.OnClicked_Lambda([this, i] { ChooseDialogue(i); return FReply::Handled(); })
			[Row]
		];
	}
	return SNew(FrontEndMovie::SKeyCatcher, [this, bHotkeys](const FKey& Key)
		{
			const int32 Count = DialoguePrompts.Num();
			if (Count == 0) return false;
			if (Key == EKeys::W || Key == EKeys::Up) { DialogueSelected = (DialogueSelected + Count - 1) % Count; PlayUISound(TEXT("UIMenuFocus")); return true; }
			if (Key == EKeys::S || Key == EKeys::Down) { DialogueSelected = (DialogueSelected + 1) % Count; PlayUISound(TEXT("UIMenuFocus")); return true; }
			if (Key == EKeys::E || Key == EKeys::Enter) { ChooseDialogue(DialogueSelected); return true; }
			static const FKey Numbers[9] = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six, EKeys::Seven, EKeys::Eight, EKeys::Nine };
			for (int32 n = 0; n < 9 && bHotkeys; ++n) if (Key == Numbers[n] && n < Count) { ChooseDialogue(n); return true; }
			return false;
		})
		[
			// (Clear of the subtitles below it, which the dialogue menu keeps up.)
			SNew(SBox).HAlign(HAlign_Center).VAlign(VAlign_Bottom).Padding(0.f, 0.f, 0.f, 240.f)
			[
				SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, bShade ? 0.55f : 0.f)).Padding(12.f)
				[
					SNew(SBox).WidthOverride(820.f).MaxDesiredHeight(380.f)
					[
						SNew(SScrollBox) + SScrollBox::Slot()[List]
					]
				]
			]
		];
}

TSharedRef<SWidget> FCEFrontEnd::BuildDialogue()
{
	if (!DialogueFlags.IsEmpty()) return BuildXdiDialogue();
	// As the game lays them out: question up, negative left, neutral right, positive down.
	auto Choice = [this](int32 Index, const TCHAR* Key) -> TSharedRef<SWidget>
	{
		const FString Prompt = DialoguePrompts.IsValidIndex(Index) ? DialoguePrompts[Index] : FString();
		if (Prompt.IsEmpty()) return SNew(SBox).WidthOverride(260.f).HeightOverride(36.f);
		return SNew(SBox).WidthOverride(260.f)
			[
				SNew(SButton)
				.HAlign(HAlign_Center)
				.ContentPadding(FMargin(10.f, 6.f))
				.OnHovered_Lambda([] { PlayUISound(TEXT("UIMenuFocus")); })
				.OnClicked_Lambda([this, Index] { ChooseDialogue(Index); return FReply::Handled(); })
				[
					SNew(STextBlock).Text(FText::FromString(FString::Printf(TEXT("%s  %s"), Key, *Prompt))).Font(Font(16)).AutoWrapText(true).Justification(ETextJustify::Center)
				]
			];
	};
	return SNew(FrontEndMovie::SKeyCatcher, [this](const FKey& Key)
		{
			int32 Pick = -1;
			if (Key == EKeys::W || Key == EKeys::Up || Key == EKeys::One) Pick = 3;
			else if (Key == EKeys::A || Key == EKeys::Left || Key == EKeys::Two) Pick = 1;
			else if (Key == EKeys::D || Key == EKeys::Right || Key == EKeys::Three) Pick = 2;
			else if (Key == EKeys::S || Key == EKeys::Down || Key == EKeys::Four || Key == EKeys::E || Key == EKeys::Enter) Pick = 0;
			if (Pick < 0) return false;
			ChooseDialogue(Pick);
			return true;
		})
		[
			// (Clear of the subtitles below, which the dialogue menu keeps up.)
			SNew(SBox).HAlign(HAlign_Center).VAlign(VAlign_Bottom).Padding(0.f, 0.f, 0.f, 300.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(4.f)[Choice(3, TEXT("[W]"))]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 60.f, 0.f)[Choice(1, TEXT("[A]"))]
					+ SHorizontalBox::Slot().AutoWidth().Padding(60.f, 0.f, 4.f, 0.f)[Choice(2, TEXT("[D]"))]
				]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(4.f)[Choice(0, TEXT("[S]"))]
			]
		];
}

TSharedRef<SWidget> FCEFrontEnd::BuildMovie()
{
	UCEMovie* Playing = FullMovie.Get();
	return SNew(FrontEndMovie::SMovieSkip)
		.OnSkip_Lambda([this] { SkipMovie(); })
		[
			Playing ? Playing->MakeWidget() : SNullWidget::NullWidget
		];
}

/** The mod check running in the background for the setup screen (shared with its thread). */
struct FCEFrontEnd::FSetupCheck
{
	FCEGameData::FSource Source;
	TAtomic<bool> Cancel{ false };
	TAtomic<int32> Done{ 0 };
	TAtomic<int32> Total{ 0 };
	TAtomic<bool> bFinished{ false };
	FCEModCheck Result;
};

FCEFrontEnd::~FCEFrontEnd()
{
	if (SetupCheck) SetupCheck->Cancel = true;
	SkipMovie();
	StopMenuMovie();
	if (Widget && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(Widget.ToSharedRef());
	if (BoxWidget && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(BoxWidget.ToSharedRef());
	Widget.Reset();
	BoxWidget.Reset();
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
	// (A message box alone, as the workshop's scrap question over play, takes the input as a screen does: without it the
	// cursor showed but clicks went on to play, firing the weapon in hand.)
	const TSharedPtr<SWidget> Focus = Widget ? Widget : (IsMessageBoxOpen() ? BoxWidget : nullptr);
	if (bMenu && Focus)
	{
		FInputModeUIOnly Mode;
		if (Focus->SupportsKeyboardFocus()) Mode.SetWidgetToFocus(Focus);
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

FString FCEFrontEnd::GameMenuName(EScreen S)
{
	switch (S)
	{
	case EScreen::PipBoy: return TEXT("PipboyMenu");
	case EScreen::Container: return TEXT("ContainerMenu");
	case EScreen::Lockpick: return TEXT("LockpickingMenu");
	case EScreen::Terminal: return TEXT("TerminalMenu");
	// (Mod settings are in the pause menu, as MCM is: going between them is still the one menu.)
	case EScreen::Pause: case EScreen::ModSettings: return TEXT("PauseMenu");
	case EScreen::Load: return TEXT("LoadingMenu");
	case EScreen::Perks: return TEXT("LevelUpMenu"); // (the perk chart: Interface/LevelUpMenu.swf)
	case EScreen::Dialogue: return TEXT("DialogueMenu");
	default: return FString();
	}
}

void FCEFrontEnd::Show(EScreen NewScreen)
{
	if (!Owner.IsValid()) return;
	UGameViewportClient* View = Owner->GetWorld() ? Owner->GetWorld()->GetGameViewport() : nullptr;
	// A full-screen video hides the world: don't spend the GPU drawing it (it slowed the intro to a few frames a second).
	if (View) View->bDisableWorldRendering = NewScreen == EScreen::Movie;
	if (Widget && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(Widget.ToSharedRef());
	Widget.Reset();
	Rows.Reset();
	const EScreen Was = Screen;
	Screen = NewScreen;
	if (ACECharacter* Body = GetBody(); Body && Was == EScreen::CharGen && NewScreen != EScreen::CharGen)
	{
		Body->SetPortrait(false);
		Body->SetPortraitView(FVector2D::ZeroVector, 1.f);
	}
	if (Was == EScreen::CharGen && NewScreen != EScreen::CharGen) bCharGenNewGame = false;
	if (Was == EScreen::CharGen && bLooksMovie) CloseLooksMovie();
	// A menu a script opened is done with: the script hears it closed (the race menu at Vault 111's lift asks again).
	if (!ScriptMenu.IsEmpty() && Was == ScriptMenuScreen && NewScreen != ScriptMenuScreen)
	{
		const FString Menu = MoveTemp(ScriptMenu);
		ScriptMenu.Reset();
		Owner->ServerMenuClosed(Menu);
		// The boxes the script showed meanwhile (Start Me Up's next question) come up now.
		if (!IsMessageBoxOpen() && !QueuedBoxes.IsEmpty()) ShowNextMessageBox();
	}
	// The game's menus scripts listen for (Pip-Boy, containers...): opened and closed.
	if (Was != NewScreen && Owner.IsValid())
	{
		const FString Closed = GameMenuName(Was), Opened = GameMenuName(NewScreen);
		if (Closed != Opened)
		{
			if (!Closed.IsEmpty()) Owner->ServerMenuClosed(Closed);
			if (!Opened.IsEmpty()) Owner->ServerMenuOpened(Opened);
		}
	}
	if (Was == EScreen::Terminal && NewScreen != EScreen::Terminal) TerminalPages.Reset();
	// Leaving the lock (Tab, Esc, or out of pins): the server stops expecting a result; its sounds stop.
	if (Was == EScreen::Lockpick && NewScreen != EScreen::Lockpick)
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get()))
		{
			if (Lock.StrainSound) Audio->Stop(Lock.StrainSound, 0.1f);
			if (Lock.TurnSound) Audio->Stop(Lock.TurnSound, 0.1f);
		}
		if (!Lock.Reference.IsNull()) Owner->ServerLockpickResult(FCEFormRef(Lock.Reference), false, true);
		if (AActor* Rig = Lock.Rig.Get()) Rig->Destroy();
		Lock = FLockpick();
	}
	// The container menu closed here (Tab, Esc): the server stops sending what's in it.
	if (Was == EScreen::Perks && NewScreen != EScreen::Perks)
	{
		PerkRoot.Reset();
		PerkView.Reset();
	}
	if (Was == EScreen::Container && NewScreen != EScreen::Container)
	{
		if (LootId != 0 && Owner.IsValid()) Owner->ServerCloseContainer();
		LootId = 0;
		LootRoot.Reset();
		LootView.Reset();
	}
	// The Pip-Boy on the wrist goes down with the menu.
	if (Was == EScreen::PipBoy && NewScreen != EScreen::PipBoy) PipWristEnd();
	// The Pip-Boy coming up and going down (and its hum while it's up); the pause menu's chime.
	if (Was != NewScreen)
	{
		UCEAudioSubsystem* Audio = Owner->GetWorld() ? Owner->GetWorld()->GetSubsystem<UCEAudioSubsystem>() : nullptr;
		if (Audio && NewScreen == EScreen::PipBoy)
		{
			Audio->PlayEditorId(TEXT("UIPipBoyAccessUp"));
			PipHum = Audio->PlayEditorId(TEXT("UIPipBoyHumLP"));
		}
		else if (Audio && Was == EScreen::PipBoy)
		{
			Audio->PlayEditorId(TEXT("UIPipBoyAccessDown"));
			if (PipHum) Audio->Stop(PipHum, 0.3f);
			PipHum = 0;
		}
		if (Audio && NewScreen == EScreen::Pause) Audio->PlayEditorId(TEXT("UIMenuPauseEnter"));
	}
	if (NewScreen != EScreen::MainMenu && NewScreen != EScreen::Settings && NewScreen != EScreen::Multiplayer && NewScreen != EScreen::Load && NewScreen != EScreen::NewGame) StopMenuMovie();
	if (NewScreen == EScreen::None || !View)
	{
		Screen = EScreen::None;
		SetInputForMenu(IsMessageBoxOpen());
		return;
	}
	const double BuildStart = FPlatformTime::Seconds();
	switch (NewScreen)
	{
	case EScreen::MainMenu: Widget = BuildMainMenu(); break;
	case EScreen::Pause: Widget = BuildPause(); break;
	case EScreen::CharGen: Widget = BuildCharGen(); break;
	case EScreen::Multiplayer: Widget = BuildMultiplayer(); break;
	case EScreen::Settings: Widget = BuildSettings(); break;
	case EScreen::NewGame: Widget = BuildNewGame(); break;
	case EScreen::PipBoy: Widget = BuildPipBoy(); break;
	case EScreen::Terminal: Widget = BuildTerminal(); break;
	case EScreen::ModSettings: Widget = BuildModSettings(); break;
	case EScreen::Load: Widget = BuildLoad(); break;
	case EScreen::Movie: Widget = BuildMovie(); break;
	case EScreen::Dialogue: Widget = BuildDialogue(); break;
	case EScreen::Special: Widget = BuildSpecial(); break;
	case EScreen::Container: Widget = BuildContainer(); break;
	case EScreen::Lockpick: Widget = BuildLockpick(); break;
	case EScreen::Perks: Widget = BuildPerkChart(); break;
	case EScreen::Setup: Widget = BuildSetup(); break;
	default: break;
	}
	Viewport = View;
	View->AddViewportWidgetContent(Widget.ToSharedRef(), 20);
	SetInputForMenu(true);
	if (CVarMenuTiming.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Menu timing: screen %d built in %.1f ms"), int32(NewScreen), (FPlatformTime::Seconds() - BuildStart) * 1000.0);
	static const TCHAR* Names[] = { TEXT("none"), TEXT("main menu"), TEXT("character creation"), TEXT("pause menu"), TEXT("multiplayer"), TEXT("settings"), TEXT("pip-boy"), TEXT("terminal"), TEXT("mod settings"), TEXT("load"), TEXT("movie"), TEXT("dialogue"), TEXT("special"), TEXT("container"), TEXT("lockpick"), TEXT("perks"), TEXT("setup") };
	UE_LOG(LogCommonwealth, Log, TEXT("Front end: %s"), Names[uint8(NewScreen)]);
}

void FCEFrontEnd::Tick(float DeltaSeconds)
{
	if (Screen == EScreen::PipBoy)
	{
		PipItemTick(DeltaSeconds);
		PipWristDraw(DeltaSeconds);
		if (PipTab == EPipTab::Radio) PipRadioWave(DeltaSeconds);
	}
	if (Screen == EScreen::Setup) TickSetup();
	// MCM.RefreshMenu from a script: the open mod page built again.
	if (Screen == EScreen::ModSettings && McmMods.IsValidIndex(McmMod) && Owner.IsValid() && Owner->GetNetMode() != NM_Client)
	{
		const UCEScriptSubsystem* Scripts = Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		if (Scripts && Scripts->GetMcmRefreshCount() != McmRefreshSeen)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Mod settings: %s's page built again (MCM.RefreshMenu)"), *McmMods[McmMod].ModName);
			Show(EScreen::ModSettings);
		}
	}
	// The main menu's moving backdrop, once the data (and so the video's file) is known.
	if (Screen == EScreen::MainMenu && !bMenuMovieTried && GetData())
	{
		bMenuMovieTried = true;
		// Random Main Menu (RandomMainMenu.dll): one of the game's loop and the mods' MainMenuLoop_<name>.bk2 at
		// random, with its own mus_maintheme_<name>.xwm if there is one (the game's theme if not).
		FString Video = TEXT("MainMenuLoop.bk2"), Theme = TEXT("music/special/mus_maintheme.xwm");
		if (GetData()->HasF4sePlugin(TEXT("RandomMainMenu.dll")))
		{
			TArray<FString> Names = { FString() };
			for (const FString& Found : GetData()->GetVfs().FindPaths(TEXT("video/mainmenuloop_"), TEXT(".bk2")))
			{
				Names.Add(FPaths::GetBaseFilename(Found).Mid(13)); // after "mainmenuloop_"
			}
			const FString& Name = Names[FMath::RandRange(0, Names.Num() - 1)];
			if (!Name.IsEmpty())
			{
				Video = FString::Printf(TEXT("MainMenuLoop_%s.bk2"), *Name);
				const FString Paired = FString::Printf(TEXT("music/special/mus_maintheme_%s.xwm"), *Name.ToLower());
				FDataVfs::FLocation Where;
				if (GetData()->GetVfs().Locate(Paired, Where)) Theme = Paired;
			}
			UE_LOG(LogCommonwealth, Log, TEXT("Random Main Menu: %s of %d, %s"), *Video, Names.Num(), *Theme);
		}
		const FString Path = VideoPath(Video);
		if (UCEMovie* Loop = Path.IsEmpty() ? nullptr : UCEMovie::Play(Path, true))
		{
			MenuMovie = Loop;
			if (MenuBackdrop) MenuBackdrop->SetContent(Loop->MakeWidget());
		}
		UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get());
		if (Audio && !MenuMusic)
		{
			MenuMusic = Audio->PlayFile(Theme, true, nullptr, 1.f, 0.f, 0.f, nullptr, TEXT("Music"));
			UE_LOG(LogCommonwealth, Log, TEXT("Main menu music: %s%s"), *Theme, MenuMusic ? TEXT("") : TEXT(" (not found)"));
		}
	}
	if (Screen == EScreen::Lockpick)
	{
		TickLockpick(DeltaSeconds);
		return;
	}
	if (Screen == EScreen::PipBoy)
	{
		// The inventory replicates whenever the server changes it: show what's there now.
		if (const ACECharacter* Body = GetBody(); Body && Body->GetPipRevision() != PipRevision) RefreshPipBoy();
		return;
	}
	if (Screen == EScreen::Perks)
	{
		// Perks taken and points spent come back from the server.
		if (const ACECharacter* Body = GetBody(); Body && Body->GetProgressionRevision() != PerkRevision) RefreshPerkChart();
		return;
	}
	if (Screen == EScreen::Container)
	{
		// The player's side follows their inventory as it replicates (the container's comes with each change).
		if (const ACECharacter* Body = GetBody(); Body && Body->GetInventoryRevision() != LootRevision) RefreshContainer();
		return;
	}
	if (Screen != EScreen::CharGen) return;
	if (bLooksMovie) TickLooksMovie(DeltaSeconds);
	// (Done in the menu closes it: no portrait view after that.)
	if (Screen != EScreen::CharGen) return;
	ACECharacter* Body = GetBody();
	if (!Body) return;
	if (Turning != 0.f) Yaw = FMath::UnwindDegrees(Yaw + Turning * 90.f * DeltaSeconds);
	Body->SetPortrait(true, bFace, Yaw);
	Body->SetPortraitView(CharGenPan, CharGenZoom);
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
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.012f, 0.016f, 0.012f, 1.f))
		.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
		[
			SNew(SOverlay)
			+ SOverlay::Slot()
			[
				SAssignNew(MenuBackdrop, SBox)
				[
					MenuMovie.IsValid() ? MenuMovie->MakeWidget() : SNullWidget::NullWidget
				]
			]
			+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Center).Padding(120.f, 0.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("COMMONWEALTH"))).Font(Font(44, "Bold")).ColorAndOpacity(Ink)
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 40.f)[Label(TEXT("ENGINE"), 18, Dim)]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Continue"), [this, Who] { if (Who.IsValid()) { Hide(); Who->load(FString()); } },
					[Ready] { return Ready() && !CESave::List().IsEmpty(); }, TEXT("No saved games yet (or the game data is still loading)"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("New"), [this] { bNewGameHosts = false; BackTo = EScreen::MainMenu; Show(EScreen::NewGame); }, Ready, TEXT("Waiting for the game data to load"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Load"), [this] { BackTo = EScreen::MainMenu; Show(EScreen::Load); },
					[Ready] { return Ready() && !CESave::List().IsEmpty(); }, TEXT("No saved games yet (or the game data is still loading)"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Multiplayer"), [this] { BackTo = EScreen::MainMenu; Show(EScreen::Multiplayer); }, Ready, TEXT("Waiting for the game data to load"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Settings"), [this] { BackTo = EScreen::MainMenu; Show(EScreen::Settings); })]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Quit"), [Who] { if (Who.IsValid()) Who->ConsoleCommand(TEXT("quit")); })]
			]
			+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Bottom).Padding(120.f, 0.f, 0.f, 40.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					// A game that couldn't be joined (or was left by its host) comes back here: say why.
					SNew(STextBlock).Text_Lambda([] { return FText::FromString(FCESettings::LastNetworkError()); }).Font(Font(12)).ColorAndOpacity(FLinearColor(0.9f, 0.5f, 0.35f))
				]
				+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text_Lambda(Status).Font(Font(12)).ColorAndOpacity(Dim)]
			]
		];
}

void FCEFrontEnd::ShowLocalMessageBox(const FString& Text, const TArray<FString>& Buttons, TFunction<void(int32)> OnChosen)
{
	const int32 Id = NextLocalBox--;
	LocalBoxes.Add(Id, MoveTemp(OnChosen));
	ShowMessageBox(Id, FString(), Text, Buttons);
}

void FCEFrontEnd::ShowMessageBox(int32 Id, const FString& Title, const FString& Text, const TArray<FString>& Buttons)
{
	UE_LOG(LogCommonwealth, Log, TEXT("Message box %d: %s [%s]"), Id, *Text.Replace(TEXT("\n"), TEXT(" ")), *FString::Join(Buttons, TEXT(" | ")));
	QueuedBoxes.Add({ Id, Title, Text, Buttons.Num() ? Buttons : TArray<FString>{ TEXT("OK") } });
	if (!IsMessageBoxOpen()) ShowNextMessageBox();
}

void FCEFrontEnd::ShowNextMessageBox()
{
	if (BoxWidget && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(BoxWidget.ToSharedRef());
	BoxWidget.Reset();
	MessageBoxId = INDEX_NONE;
	UGameViewportClient* View = Owner.IsValid() && Owner->GetWorld() ? Owner->GetWorld()->GetGameViewport() : nullptr;
	// A menu a script opened (SPECIAL, the looks menu) is up: its message boxes wait until it closes, as in the game,
	// instead of covering it and taking its input.
	if (QueuedBoxes.IsEmpty() || !View || !ScriptMenu.IsEmpty())
	{
		SetInputForMenu(Screen != EScreen::None);
		return;
	}
	FQueuedBox Next = QueuedBoxes[0];
	QueuedBoxes.RemoveAt(0);
	MessageBoxId = Next.Id;
	MessageBoxTitle = MoveTemp(Next.Title);
	// The game's box shows its text as Flash HTML (mods format with <font size>, <b>): the markup isn't printed.
	MessageBoxText = Next.Text.Contains(TEXT("</")) || Next.Text.Contains(TEXT("<br"), ESearchCase::IgnoreCase)
		? CEInterface::PlainFromHtml(MoveTemp(Next.Text)).TrimStartAndEnd() : MoveTemp(Next.Text);
	MessageBoxButtons = MoveTemp(Next.Buttons);
	BoxWidget = BuildMessageBox();
	Viewport = View;
	View->AddViewportWidgetContent(BoxWidget.ToSharedRef(), 40);
	SetInputForMenu(true);
}

bool FCEFrontEnd::ChooseMessageBoxButton(int32 Index)
{
	if (!IsMessageBoxOpen() || !MessageBoxButtons.IsValidIndex(Index) || !Owner.IsValid()) return false;
	const int32 Id = MessageBoxId;
	ShowNextMessageBox();
	if (TFunction<void(int32)> Local; LocalBoxes.RemoveAndCopyValue(Id, Local)) { if (Local) Local(Index); }
	else Owner->ServerMessageBoxChosen(Id, Index);
	return true;
}

bool FCEFrontEnd::OpenScriptMenu(const FString& Menu)
{
	if (Menu.Equals(TEXT("SPECIALMenu"), ESearchCase::IgnoreCase))
	{
		// From what the player has (1 each to start), and the name they go by.
		const ACECharacter* Body = GetBody();
		SpecialValues.Init(1, 7);
		if (Body && Body->GetSpecial().Num() == 7) for (int32 i = 0; i < 7; ++i) SpecialValues[i] = Body->GetSpecial()[i];
		SpecialName = FCESettings::Get().PlayerName;
		Show(EScreen::Special);
		ScriptMenu = Menu;
		ScriptMenuScreen = EScreen::Special;
		return true;
	}
	// The perk chart (the game's LevelUpMenu.swf; LevelUpMenuEx's hotkey opens it without the Pip-Boy).
	if (Menu.Equals(TEXT("LevelUpMenu"), ESearchCase::IgnoreCase))
	{
		OpenPerkChart();
		return true;
	}
	// ("LooksMenu:Creation": character creation proper, the prologue's mirror, with the sex switch.)
	FString Name = Menu, Mode;
	Menu.Split(TEXT(":"), &Name, &Mode);
	if (!Name.Equals(TEXT("LooksMenu"), ESearchCase::IgnoreCase)) return false;
	if (Mode.Equals(TEXT("Creation"), ESearchCase::IgnoreCase)) bCharGenNewGame = true;
	Show(EScreen::CharGen);
	ScriptMenu = Name;
	ScriptMenuScreen = EScreen::CharGen;
	return true;
}

TSharedRef<SWidget> FCEFrontEnd::BuildMessageBox()
{
	TSharedRef<SVerticalBox> List = SNew(SVerticalBox);
	for (int32 i = 0; i < MessageBoxButtons.Num(); ++i)
	{
		// Long answers (Start Me Up's "What is the last thing you remember?") wrap instead of being cut off.
		List->AddSlot().AutoHeight().HAlign(HAlign_Fill).Padding(0.f, 3.f)
		[
			SNew(SBox).MinDesiredWidth(280.f).MaxDesiredWidth(560.f)
			[
				SNew(SButton)
				.HAlign(HAlign_Center)
				.ContentPadding(FMargin(14.f, 6.f))
				.OnHovered_Lambda([] { PlayUISound(TEXT("UIMenuFocus")); })
				.OnClicked_Lambda([this, i] { PlayUISound(TEXT("UIMenuOK")); ChooseMessageBoxButton(i); return FReply::Handled(); })
				[
					SNew(STextBlock).Text(FText::FromString(MessageBoxButtons[i])).Font(Font(16)).AutoWrapText(true).Justification(ETextJustify::Center)
				]
			]
		];
	}
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.35f))
		.HAlign(HAlign_Center).VAlign(VAlign_Center)
		[
			SNew(SBorder)
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.012f, 0.02f, 0.012f, 0.92f))
			.Padding(32.f, 24.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 0.f, 0.f, 16.f)
				[
					SNew(SBox).MaxDesiredWidth(560.f)
					[
						SNew(STextBlock).Text(FText::FromString(MessageBoxText)).Font(Font(16)).ColorAndOpacity(Ink).AutoWrapText(true).Justification(ETextJustify::Center)
					]
				]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)[List]
			]
		];
}

TSharedRef<SWidget> FCEFrontEnd::BuildLoad()
{
	TWeakObjectPtr<ACEPlayerController> Who = Owner;
	TSharedRef<SVerticalBox> List = SNew(SVerticalBox);
	const TArray<FCESaveHeader> Saves = CESave::List();
	for (const FCESaveHeader& Save : Saves)
	{
		const int32 Hour = int32(FMath::Fmod(Save.GameHour, 24.f));
		const int32 Minute = int32(FMath::Fmod(Save.GameHour, 1.f) * 60.f);
		const FString Line = FString::Printf(TEXT("%s  -  %s  -  %s  -  %s, %02d:%02d  -  %s"), *Save.Describe(), *Save.PlayerName, *Save.Location,
			*FString::Printf(TEXT("day %d"), int32(Save.GameHour / 24.f) + 1), Hour, Minute, *Save.SavedAt.ToString(TEXT("%Y-%m-%d %H:%M")));
		const FString Slot = Save.Slot;
		List->AddSlot().AutoHeight().Padding(0.f, 2.f)
		[
			SNew(SButton)
			.ContentPadding(FMargin(12.f, 6.f))
			.OnClicked_Lambda([this, Who, Slot] { if (Who.IsValid()) { Hide(); Who->load(Slot); } return FReply::Handled(); })
			[
				SNew(STextBlock).Text(FText::FromString(Line)).Font(Font(14))
			]
		];
	}
	if (Saves.IsEmpty()) List->AddSlot().AutoHeight()[Label(TEXT("No saved games yet."), 14, Dim)];
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.85f))
		.HAlign(HAlign_Center).VAlign(VAlign_Center)
		[
			SNew(SBox).WidthOverride(900.f).HeightOverride(560.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 0.f, 0.f, 16.f)[Label(TEXT("LOAD"), 28)]
				+ SVerticalBox::Slot().FillHeight(1.f)[SNew(SScrollBox) + SScrollBox::Slot()[List]]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 12.f, 0.f, 0.f)[MenuButton(TEXT("Back"), [this] { Back(); })]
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
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Save"), [this, Who] { if (Who.IsValid()) { Hide(); Who->save(FString()); } },
					[Who] { return Who.IsValid() && Who->GetNetMode() != NM_Client; }, TEXT("Only the host saves"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Load"), [this] { BackTo = EScreen::Pause; Show(EScreen::Load); },
					[Who] { return Who.IsValid() && Who->GetNetMode() != NM_Client && !CESave::List().IsEmpty(); }, TEXT("Only the host loads (and there must be a save)"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Edit character"), [this] { Show(EScreen::CharGen); })]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Open to others"), [this] { OpenToOthers(); },
					[Who] { return Who.IsValid() && Who->GetNetMode() == NM_Standalone; }, TEXT("Already open to others, or joined someone else's game"))]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Settings"), [this] { BackTo = EScreen::Pause; Show(EScreen::Settings); })]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Mod settings"), [this] { McmMod = INDEX_NONE; Show(EScreen::ModSettings); })]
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

namespace CEFrontEndCharGen
{
	/**
	 * Looks Menu Temp Scroll's bar beside a scroll box: its thumb as long as the share of the list in view, but never
	 * shorter than the mod's minimum (Slate's own bar adds its minimum on top instead). Drag it, or click the track.
	 */
	class STempScrollBar : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(STempScrollBar) : _Style(nullptr), _Width(8.f), _MinHeight(16.f) {}
			SLATE_ARGUMENT(const FScrollBarStyle*, Style)
			SLATE_ARGUMENT(float, Width)
			SLATE_ARGUMENT(float, MinHeight)
		SLATE_END_ARGS()
		void Construct(const FArguments& Args, const TSharedRef<SScrollBox>& InBox)
		{
			Box = InBox;
			Style = Args._Style;
			Width = Args._Width;
			MinHeight = Args._MinHeight;
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(Width, 0.0); }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Out, int32 Layer, const FWidgetStyle& InStyle, bool bParentEnabled) const override
		{
			float Top, Height;
			if (!Thumb(Geometry, Top, Height) || !Style) return Layer;
			const FSlateBrush& Brush = bDragging ? Style->DraggedThumbImage : bHoverThumb ? Style->HoveredThumbImage : Style->NormalThumbImage;
			FSlateDrawElement::MakeBox(Out, Layer, Geometry.ToPaintGeometry(FVector2f(Geometry.GetLocalSize().X, Height), FSlateLayoutTransform(FVector2f(0.f, Top))),
				&Brush, ShouldBeEnabled(bParentEnabled) ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect, InStyle.GetColorAndOpacityTint() * Brush.GetTint(InStyle));
			return Layer + 1;
		}
		virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			float Top, Height;
			if (Event.GetEffectingButton() != EKeys::LeftMouseButton || !Thumb(Geometry, Top, Height)) return FReply::Unhandled();
			const float Y = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition()).Y;
			// On the thumb: held where it was taken; on the track: the thumb's middle jumps there.
			Grab = (Y >= Top && Y <= Top + Height) ? Y - Top : Height * 0.5f;
			bDragging = true;
			ScrollTo(Geometry, Y);
			return FReply::Handled().CaptureMouse(SharedThis(this));
		}
		virtual FReply OnMouseButtonUp(const FGeometry&, const FPointerEvent& Event) override
		{
			if (!bDragging || Event.GetEffectingButton() != EKeys::LeftMouseButton) return FReply::Unhandled();
			bDragging = false;
			return FReply::Handled().ReleaseMouseCapture();
		}
		virtual FReply OnMouseMove(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			const float Y = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition()).Y;
			float Top, Height;
			bHoverThumb = Thumb(Geometry, Top, Height) && Y >= Top && Y <= Top + Height;
			if (!bDragging) return FReply::Unhandled();
			ScrollTo(Geometry, Y);
			return FReply::Handled();
		}
		virtual void OnMouseLeave(const FPointerEvent&) override { bHoverThumb = false; }
		virtual FReply OnMouseWheel(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			const TSharedPtr<SScrollBox> B = Box.Pin();
			if (!B) return FReply::Unhandled();
			B->SetScrollOffset(FMath::Clamp(B->GetScrollOffset() - Event.GetWheelDelta() * 48.f, 0.f, B->GetScrollOffsetOfEnd()));
			return FReply::Handled();
		}
	private:
		/** Where the thumb is (local), false with nothing to scroll. */
		bool Thumb(const FGeometry& Geometry, float& OutTop, float& OutHeight) const
		{
			const TSharedPtr<SScrollBox> B = Box.Pin();
			const float Track = Geometry.GetLocalSize().Y;
			if (!B || Track <= 0.f) return false;
			const float Fraction = FMath::Clamp(B->GetViewFraction(), 0.f, 1.f);
			OutHeight = FMath::Min(Track, FMath::Max(MinHeight, Fraction * Track));
			const float End = B->GetScrollOffsetOfEnd();
			const float At = End > 0.f ? FMath::Clamp(B->GetScrollOffset() / End, 0.f, 1.f) : 0.f;
			OutTop = At * (Track - OutHeight);
			return true;
		}
		void ScrollTo(const FGeometry& Geometry, float Y)
		{
			const TSharedPtr<SScrollBox> B = Box.Pin();
			float Top, Height;
			if (!B || !Thumb(Geometry, Top, Height)) return;
			const float Room = Geometry.GetLocalSize().Y - Height;
			const float At = Room > 0.f ? FMath::Clamp((Y - Grab) / Room, 0.f, 1.f) : 0.f;
			B->SetScrollOffset(At * B->GetScrollOffsetOfEnd());
		}
		TWeakPtr<SScrollBox> Box;
		const FScrollBarStyle* Style = nullptr;
		float Width = 20.f, MinHeight = 20.f, Grab = 0.f;
		bool bDragging = false, bHoverThumb = false;
	};

	/** The screen behind character creation's panel: mouse drags and the wheel over it (Looksmenu Player Rotation). */
	class SCharGenDragArea : public SCompoundWidget
	{
	public:
		using FOnDrag = TFunction<void(const FKey&, const FVector2D&, const FModifierKeysState&)>;
		using FOnWheel = TFunction<void(float, const FModifierKeysState&)>;
		using FOnKey = TFunction<bool(const FKey&, const FModifierKeysState&)>;
		SLATE_BEGIN_ARGS(SCharGenDragArea) {}
		SLATE_END_ARGS()
		void Construct(const FArguments&, FOnDrag InDrag, FOnWheel InWheel, FOnKey InKey)
		{
			OnDrag = MoveTemp(InDrag);
			OnWheel = MoveTemp(InWheel);
			OnKey = MoveTemp(InKey);
			SetVisibility(EVisibility::Visible);
		}
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
		{
			Held = Event.GetEffectingButton();
			return FReply::Handled().CaptureMouse(SharedThis(this)).SetUserFocus(SharedThis(this), EFocusCause::Mouse);
		}
		virtual FReply OnMouseButtonUp(const FGeometry&, const FPointerEvent& Event) override
		{
			if (Event.GetEffectingButton() == Held) Held = FKey();
			return HasMouseCapture() && !Held.IsValid() ? FReply::Handled().ReleaseMouseCapture() : FReply::Handled();
		}
		virtual FReply OnMouseMove(const FGeometry&, const FPointerEvent& Event) override
		{
			if (!HasMouseCapture() || !Held.IsValid()) return FReply::Unhandled();
			if (OnDrag) OnDrag(Held, Event.GetCursorDelta(), Event.GetModifierKeys());
			return FReply::Handled();
		}
		virtual FReply OnMouseWheel(const FGeometry&, const FPointerEvent& Event) override
		{
			if (OnWheel) OnWheel(Event.GetWheelDelta(), Event.GetModifierKeys());
			return FReply::Handled();
		}
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			return OnKey && OnKey(Event.GetKey(), Event.GetModifierKeys()) ? FReply::Handled() : FReply::Unhandled();
		}
	private:
		FOnDrag OnDrag;
		FOnWheel OnWheel;
		FOnKey OnKey;
		FKey Held;
	};

	bool Holding(int32 Hold, const FModifierKeysState& Mods)
	{
		return Hold == 0 || (Hold == 1 && Mods.IsShiftDown()) || (Hold == 2 && Mods.IsControlDown()) || (Hold == 3 && Mods.IsAltDown());
	}

	/** The mod's mouse numbers, as its description has the defaults (0 rotates with the right button, 1 moves with the left). */
	FKey MouseButtonOf(int32 Code)
	{
		switch (Code)
		{
		case 0: return EKeys::RightMouseButton;
		case 1: return EKeys::LeftMouseButton;
		case 2: return EKeys::MiddleMouseButton;
		default: return FKey();
		}
	}

	/** "00FFFFFF" / "FFFFFF": a colour (a zero alpha byte meaning none given). */
	FLinearColor HexColour(const FString& Text, const FLinearColor& Default)
	{
		FString Hex = Text.TrimStartAndEnd();
		Hex.RemoveFromStart(TEXT("0x"));
		Hex.RemoveFromStart(TEXT("#"));
		if (Hex.IsEmpty() || Hex.Len() > 8) return Default;
		const uint32 V = uint32(FCString::Strtoui64(*Hex, nullptr, 16));
		const uint8 A = Hex.Len() > 6 ? uint8(V >> 24) : 0;
		return FLinearColor(FColor(uint8(V >> 16), uint8(V >> 8), uint8(V), A ? A : 255));
	}
}

FCEFrontEnd::FCharGenDrag FCEFrontEnd::CharGenDrag() const
{
	FCharGenDrag Drag;
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data || !Data->HasF4sePlugin(TEXT("LooksmenuPlayerRotation.dll"))) return Drag;
	const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("LooksmenuPlayerRotation.ini"));
	auto Num = [&Ini](const TCHAR* Key, float Default)
	{
		const FString* V = Ini.Find(FString(Key).ToLower());
		return V && !V->IsEmpty() ? (V->TrimStartAndEnd().Equals(TEXT("true"), ESearchCase::IgnoreCase) ? 1.f : FCString::Atof(**V)) : Default;
	};
	if (Num(TEXT("patches.bDisabledInNewGame"), 1.f) != 0.f && bCharGenNewGame) return Drag;
	Drag.bOn = true;
	Drag.Sensitivity = FMath::Clamp(Num(TEXT("main.fSensitivity"), 0.1f), 0.01f, 2.f);
	Drag.Rotate = CEFrontEndCharGen::MouseButtonOf(int32(Num(TEXT("keys.iKeyRotate"), 0.f)));
	Drag.LeftRight = CEFrontEndCharGen::MouseButtonOf(int32(Num(TEXT("keys.iKeyLeftRight"), 1.f)));
	Drag.UpDown = CEFrontEndCharGen::MouseButtonOf(int32(Num(TEXT("keys.iKeyUpDown"), 1.f)));
	// Keys are Windows key codes; the hold key is one of shift, control or alt (left, right or either).
	const int32 Hold = int32(Num(TEXT("keys.iKeyActivate"), 160.f));
	Drag.Hold = (Hold == 16 || Hold == 160 || Hold == 161) ? 1 : (Hold == 17 || Hold == 162 || Hold == 163) ? 2 : (Hold == 18 || Hold == 164 || Hold == 165) ? 3 : 0;
	const int32 Reset = int32(Num(TEXT("keys.iKeyReposCharacter"), 8.f));
	Drag.Reset = Reset == 8 ? EKeys::BackSpace : FInputKeyManager::Get().GetKeyFromCodes(uint32(Reset), 0);
	// (The game's wheel codes: 2048 up, 2304 down.)
	Drag.bWheelZoom = int32(Num(TEXT("keys.iKeyZoomIn"), 2048.f)) >= 2048 || int32(Num(TEXT("keys.iKeyZoomOut"), 2304.f)) >= 2048;
	return Drag;
}

void FCEFrontEnd::CharGenDragBy(const FKey& Button, const FVector2D& Delta, bool bHolding)
{
	const FCharGenDrag Drag = CharGenDrag();
	if (!Drag.bOn || !bHolding || Screen != EScreen::CharGen) return;
	const float Scale = Drag.Sensitivity * 10.f;
	if (Button == Drag.Rotate) Yaw = FMath::UnwindDegrees(Yaw - Delta.X * Scale * 0.5f);
	if (Button == Drag.LeftRight) CharGenPan.X = FMath::Clamp(CharGenPan.X + Delta.X * Scale * 0.25f * CharGenZoom, -150.0, 150.0);
	if (Button == Drag.UpDown) CharGenPan.Y = FMath::Clamp(CharGenPan.Y - Delta.Y * Scale * 0.25f * CharGenZoom, -120.0, 120.0);
}

void FCEFrontEnd::CharGenWheel(float Wheel, bool bHolding)
{
	const FCharGenDrag Drag = CharGenDrag();
	if (!Drag.bOn || !Drag.bWheelZoom || !bHolding || Wheel == 0.f || Screen != EScreen::CharGen) return;
	CharGenZoom = FMath::Clamp(CharGenZoom * (Wheel > 0.f ? 0.9f : 1.f / 0.9f), 0.3f, 2.5f);
}

bool FCEFrontEnd::CharGenKey(const FKey& Key, bool bShift)
{
	// (Putting the character back is the key alone, as the mod has it.)
	const FCharGenDrag Drag = CharGenDrag();
	if (!Drag.bOn || Key != Drag.Reset || bShift || Screen != EScreen::CharGen) return false;
	CharGenPan = FVector2D::ZeroVector;
	CharGenZoom = 1.f;
	Yaw = 0.f;
	return true;
}

void FCEFrontEnd::LoadCharGenScrollStyle()
{
	bCharGenScrollStyled = false;
	const TSharedPtr<const FCEGameData> Data = GetData();
	UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Data || !Scripts || !Data->HasF4sePlugin(TEXT("LooksMenuTempScroll.dll"))) return;
	// Looks Menu Temp Scroll: its MCM settings (its defaults, the player's changes).
	const TMap<FString, FString>& Ini = Scripts->McmSettings(TEXT("LooksMenuTempScroll"));
	auto Text = [&Ini](const TCHAR* Key) { const FString* V = Ini.Find(FString(Key).ToLower() + TEXT(":main")); return V ? *V : FString(); };
	auto Num = [&Text](const TCHAR* Key, float Default) { const FString V = Text(Key); return V.IsEmpty() ? Default : FCString::Atof(*V); };
	const FLinearColor Bar = CEFrontEndCharGen::HexColour(Text(TEXT("sScrollColor")), FLinearColor::White);
	FLinearColor Edge = CEFrontEndCharGen::HexColour(Text(TEXT("sBorderColor")), FLinearColor::Black);
	Edge.A = FMath::Clamp(Num(TEXT("fBorderOpacity"), 0.5f), 0.f, 1.f);
	const float Border = FMath::Clamp(Num(TEXT("fBorderThickness"), 5.f), 0.f, 10.f);
	CharGenScrollWidth = FMath::Clamp(Num(TEXT("fScrollWidth"), 20.f), 2.f, 60.f);
	CharGenScrollMinHeight = FMath::Clamp(Num(TEXT("fScrollMinHeight"), 20.f), 2.f, 400.f);
	// Its position: how far in from the list's edge (negative: the other way, as far as the panel allows).
	const float X = FMath::Clamp(Num(TEXT("fOffsetX"), 20.f), -100.f, 100.f), Y = FMath::Clamp(Num(TEXT("fOffsetY"), 20.f), -100.f, 100.f);
	CharGenScrollPadding = FMargin(FMath::Max(0.f, X) * 0.5f, FMath::Max(0.f, Y) * 0.5f, FMath::Max(0.f, -X) * 0.5f, FMath::Max(0.f, -Y) * 0.5f);
	// (Made once and changed in place: a list built before still points at it.)
	if (!CharGenScrollStyle) CharGenScrollStyle = MakeUnique<FScrollBarStyle>();
	*CharGenScrollStyle = FAppStyle::Get().GetWidgetStyle<FScrollBarStyle>("ScrollBar");
	bCharGenScrollStyled = true;
	const FSlateRoundedBoxBrush Thumb(Bar.CopyWithNewOpacity(0.8f), 2.f, Edge, Border * 0.5f);
	const FSlateRoundedBoxBrush Hovered(Bar, 2.f, Edge, Border * 0.5f);
	CharGenScrollStyle->SetThickness(CharGenScrollWidth).SetNormalThumbImage(Thumb).SetHoveredThumbImage(Hovered).SetDraggedThumbImage(Hovered);
	UE_LOG(LogCommonwealth, Log, TEXT("Looks Menu Temp Scroll: bar %.0f wide (at least %.0f long), colour %s, border %.0f"), CharGenScrollWidth, CharGenScrollMinHeight, *Bar.ToFColor(true).ToHex(), Border);
}

TSharedRef<SWidget> FCEFrontEnd::BuildCharGen()
{
	if (ACECharacter* Body = GetBody()) Working = Body->GetAppearance();
	bFace = !CVarCharGenBody.GetValueOnGameThread();
	bOptionsValid = false;
	PresetIndex = -1;
	UpdateOptions();
	CharGenPan = FVector2D::ZeroVector;
	CharGenZoom = 1.f;
	// The game's own menu when its movie runs; else the list.
	if (CVarCharGenMovie.GetValueOnGameThread() && OpenLooksMovie()) return SNew(SBox);
	Rows = SNew(SVerticalBox);
	RefreshCharGenRows();
	auto Toggle = [this](bool bWantFace) { bFace = bWantFace; };
	CharGenPan = FVector2D::ZeroVector;
	CharGenZoom = 1.f;
	LoadCharGenScrollStyle();
	// Looks Menu Temp Scroll: the list's bar drawn its way (its own bar, beside the list); else Slate's.
	TSharedRef<SWidget> RowScroll = SNullWidget::NullWidget;
	if (bCharGenScrollStyled)
	{
		TSharedRef<SScrollBox> Box = SNew(SScrollBox).ScrollBarVisibility(EVisibility::Collapsed) + SScrollBox::Slot()[Rows.ToSharedRef()];
		TSharedRef<SWidget> Bar = SNew(CEFrontEndCharGen::STempScrollBar, Box).Style(CharGenScrollStyle.Get()).Width(CharGenScrollWidth).MinHeight(CharGenScrollMinHeight);
		RowScroll = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f)[Box]
			+ SHorizontalBox::Slot().AutoWidth().Padding(CharGenScrollPadding)[Bar];
	}
	else RowScroll = SNew(SScrollBox) + SScrollBox::Slot()[Rows.ToSharedRef()];
	// Looksmenu Player Rotation: the screen beside the panel takes the drags.
	const FCharGenDrag Drag = CharGenDrag();
	TSharedRef<SWidget> Behind = SNullWidget::NullWidget;
	if (Drag.bOn)
	{
		Behind = SNew(CEFrontEndCharGen::SCharGenDragArea,
			[this, Drag](const FKey& Button, const FVector2D& Delta, const FModifierKeysState& Mods) { CharGenDragBy(Button, Delta, CEFrontEndCharGen::Holding(Drag.Hold, Mods)); },
			[this, Drag](float Wheel, const FModifierKeysState& Mods) { CharGenWheel(Wheel, CEFrontEndCharGen::Holding(Drag.Hold, Mods)); },
			[this](const FKey& Key, const FModifierKeysState& Mods) { return CharGenKey(Key, Mods.IsShiftDown()); });
	}
	return SNew(SOverlay)
		+ SOverlay::Slot().HAlign(HAlign_Fill).VAlign(VAlign_Fill)[Behind]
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
					+ SVerticalBox::Slot().FillHeight(1.f)[RowScroll]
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
	// LooksMenu presets (whole looks that preset mods share).
	if (Options.LooksPresets.Num())
	{
		AddRow(ChoiceRow(TEXT("LooksMenu preset"), [this] { return Options.LooksPresets.Num(); }, [this] { return LooksPresetIndex; },
			[this](int32 i) { return Options.LooksPresets[i].Key; },
			[this](int32 i)
			{
				const TSharedPtr<const FCEGameData> Data = GetData();
				if (!Data || !Options.LooksPresets.IsValidIndex(i)) return;
				Working = CEWorld::ApplyLooksPreset(*Data, Working, Data->GetLooksPresets()[Options.LooksPresets[i].Value]);
				LooksPresetIndex = i;
				PresetIndex = -1;
				Apply();
				RefreshCharGenRows();
			}));
	}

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
	// Body sliders (LooksMenu): pick one, then its value. Clothes built for them follow the body.
	if (Options.BodySliders.Num())
	{
		BodySliderIndex = FMath::Clamp(BodySliderIndex, 0, Options.BodySliders.Num() - 1);
		AddRow(ChoiceRow(TEXT("Body slider"), [this] { return Options.BodySliders.Num(); }, [this] { return BodySliderIndex; },
			[this](int32 i)
			{
				const FCECharGenBodySlider& S = Options.BodySliders[i];
				const float V = Working.GetBodyMorph(S.Morph);
				return FMath::IsNearlyZero(V) ? S.Name : FString::Printf(TEXT("%s (%+.2f)"), *S.Name, V);
			},
			[this](int32 i) { BodySliderIndex = i; RefreshCharGenRows(); }));
		const FCECharGenBodySlider S = Options.BodySliders[BodySliderIndex];
		const int32 Steps = FMath::Max(1, FMath::RoundToInt((S.Maximum - S.Minimum) / S.Step));
		AddRow(ChoiceRow(TEXT("  Value"), [Steps] { return Steps + 1; },
			[this, S, Steps] { return FMath::Clamp(FMath::RoundToInt((Working.GetBodyMorph(S.Morph) - S.Minimum) / S.Step), 0, Steps); },
			[S](int32 i) { return FString::Printf(TEXT("%+.2f"), S.Minimum + i * S.Step); },
			[this, S](int32 i) { Working.SetBodyMorph(S.Morph, S.Minimum + i * S.Step); Apply(); }));
	}
	// Clothes off to see the skin (body tattoos), and back on.
	AddRow(ChoiceRow(TEXT("Clothes"), [] { return 2; }, [this] { return Working.Worn.Num() || TakenOff.IsEmpty() ? 1 : 0; },
		[](int32 i) { return FString(i ? TEXT("On") : TEXT("Off")); },
		[this](int32 i)
		{
			if (i == 0 && Working.Worn.Num()) { TakenOff = Working.Worn; Working.Worn.Reset(); Apply(); }
			else if (i == 1 && TakenOff.Num()) { Working.Worn = MoveTemp(TakenOff); TakenOff.Reset(); Apply(); }
		}));
	// Skin overrides (LooksMenu skin.json: other body skin, head rear and face textures), or the race's own.
	if (Options.Skins.Num())
	{
		AddRow(ChoiceRow(TEXT("Skin"), [this] { return Options.Skins.Num() + 1; },
			[this] { return Options.Skins.IndexOfByPredicate([this](const TPair<FString, FString>& S) { return S.Key == Working.Skin; }) + 1; },
			[this](int32 i) { return i == 0 ? FString(TEXT("Race default")) : Options.Skins[i - 1].Value; },
			[this](int32 i) { Working.Skin = i == 0 ? FString() : Options.Skins[i - 1].Key; Apply(); }));
	}
	// Skin overlays (tattoos from LooksMenu overlay mods): pick one, wear it or not.
	if (Options.Overlays.Num())
	{
		OverlayIndex = FMath::Clamp(OverlayIndex, 0, Options.Overlays.Num() - 1);
		AddRow(ChoiceRow(TEXT("Tattoo"), [this] { return Options.Overlays.Num(); }, [this] { return OverlayIndex; },
			[this](int32 i) { return Working.FindOverlay(Options.Overlays[i].Key) ? Options.Overlays[i].Name + TEXT("  (on)") : Options.Overlays[i].Name; },
			[this](int32 i) { OverlayIndex = i; }));
		AddRow(ChoiceRow(TEXT("  Wear"), [] { return 2; },
			[this] { return Options.Overlays.IsValidIndex(OverlayIndex) && Working.FindOverlay(Options.Overlays[OverlayIndex].Key) ? 1 : 0; },
			[](int32 i) { return FString(i ? TEXT("On") : TEXT("Off")); },
			[this](int32 i)
			{
				if (!Options.Overlays.IsValidIndex(OverlayIndex)) return;
				CEWorld::SetOverlay(Working, Options.Overlays[OverlayIndex].Key, i == 1);
				Apply();
			}));
		// The worn tattoo's look: tint colour, opacity, place, size and layer (higher draws over lower).
		auto Edit = [this](TFunctionRef<void(FCEOverlay&)> Change)
		{
			FCEOverlay* O = Options.Overlays.IsValidIndex(OverlayIndex) ? Working.FindOverlay(Options.Overlays[OverlayIndex].Key) : nullptr;
			if (!O) return;
			Change(*O);
			Apply();
		};
		auto Get = [this]() -> FCEOverlay
		{
			const FCEOverlay* O = Options.Overlays.IsValidIndex(OverlayIndex) ? Working.FindOverlay(Options.Overlays[OverlayIndex].Key) : nullptr;
			return O ? *O : FCEOverlay();
		};
		struct FNamedColor { const TCHAR* Name; FLinearColor Color; };
		static const FNamedColor Colors[] = {
			{ TEXT("Own"), FLinearColor(1, 1, 1, 1) }, { TEXT("Black"), FLinearColor(0.02f, 0.02f, 0.02f) }, { TEXT("Grey"), FLinearColor(0.4f, 0.4f, 0.4f) },
			{ TEXT("Red"), FLinearColor(0.8f, 0.05f, 0.05f) }, { TEXT("Orange"), FLinearColor(0.9f, 0.4f, 0.05f) }, { TEXT("Yellow"), FLinearColor(0.9f, 0.8f, 0.1f) },
			{ TEXT("Green"), FLinearColor(0.1f, 0.6f, 0.15f) }, { TEXT("Blue"), FLinearColor(0.1f, 0.25f, 0.85f) }, { TEXT("Purple"), FLinearColor(0.5f, 0.1f, 0.7f) },
			{ TEXT("Pink"), FLinearColor(0.95f, 0.4f, 0.65f) }, { TEXT("Brown"), FLinearColor(0.35f, 0.2f, 0.1f) } };
		AddRow(ChoiceRow(TEXT("  Colour"), [] { return int32(UE_ARRAY_COUNT(Colors)); },
			[Get]
			{
				const FCEOverlay O = Get();
				for (int32 i = 1; i < int32(UE_ARRAY_COUNT(Colors)); ++i) if (O.Tint.A > 0.f && FLinearColor(O.Tint.R, O.Tint.G, O.Tint.B).Equals(Colors[i].Color, 0.01f)) return i;
				return 0;
			},
			[](int32 i) { return FString(Colors[i].Name); },
			[Edit, Get](int32 i)
			{
				const float Alpha = Get().Tint.A > 0.f ? Get().Tint.A : 1.f;
				Edit([&](FCEOverlay& O) { O.Tint = FLinearColor(Colors[i].Color.R, Colors[i].Color.G, Colors[i].Color.B, Alpha); });
			}));
		AddRow(ChoiceRow(TEXT("  Opacity"), [] { return 11; },
			[Get] { const FCEOverlay O = Get(); return O.Tint.A > 0.f ? FMath::Clamp(FMath::RoundToInt(O.Tint.A * 10.f), 0, 10) : 10; },
			[](int32 i) { return FString::Printf(TEXT("%d%%"), i * 10); },
			[Edit](int32 i)
			{
				Edit([&](FCEOverlay& O)
				{
					if (O.Tint.A <= 0.f) O.Tint = FLinearColor::White;
					O.Tint.A = FMath::Max(i / 10.f, 0.01f);
				});
			}));
		for (int32 Axis = 0; Axis < 2; ++Axis)
		{
			AddRow(ChoiceRow(Axis ? TEXT("  Move up/down") : TEXT("  Move across"), [] { return 41; },
				[Get, Axis] { return FMath::Clamp(FMath::RoundToInt(Get().Offset[Axis] * 100.f) + 20, 0, 40); },
				[](int32 i) { return FString::Printf(TEXT("%+.2f"), (i - 20) / 100.f); },
				[Edit, Axis](int32 i) { Edit([&](FCEOverlay& O) { O.Offset[Axis] = (i - 20) / 100.f; }); }));
		}
		AddRow(ChoiceRow(TEXT("  Size"), [] { return 36; },
			[Get] { return FMath::Clamp(FMath::RoundToInt(Get().Scale.X * 20.f) - 5, 0, 35); },
			[](int32 i) { return FString::Printf(TEXT("%.2fx"), (i + 5) / 20.f); },
			[Edit](int32 i) { Edit([&](FCEOverlay& O) { O.Scale = FVector2f((i + 5) / 20.f); }); }));
		AddRow(ChoiceRow(TEXT("  Layer"), [] { return 11; }, [Get] { return FMath::Clamp(Get().Priority, 0, 10); },
			[](int32 i) { return FString::FromInt(i); },
			[Edit](int32 i) { Edit([&](FCEOverlay& O) { O.Priority = i; }); }));
	}
}

namespace
{
	/** A labelled text field bound to a string (written back as it's typed). */
	TSharedRef<SWidget> TextRow(const FString& Name, TFunction<FString()> Get, TFunction<void(const FString&)> Set, const FString& Hint = FString())
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(150.f)[Label(Name, 13, Dim)]]
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(2.f)
			[
				SNew(SEditableTextBox)
				.Text_Lambda([Get] { return FText::FromString(Get()); })
				.HintText(FText::FromString(Hint))
				.Font(Font(13))
				.OnTextChanged_Lambda([Set](const FText& Text) { Set(Text.ToString()); })
			];
	}

	/** A small explanatory line under a setting (wraps). */
	TSharedRef<SWidget> Hint(const FString& Text)
	{
		return SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(11)).ColorAndOpacity(Dim).AutoWrapText(true);
	}

	TSharedRef<SWidget> Heading(const FString& Text)
	{
		return SNew(SBox).Padding(0.f, 14.f, 0.f, 4.f)[Label(Text, 15, Ink)];
	}

	/** The panel the menus' sub-screens sit in: a title, rows, and a back button. */
	TSharedRef<SWidget> Panel(const FString& Title, TSharedRef<SWidget> Body, TFunction<void()> OnBack)
	{
		return SNew(SBorder)
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.012f, 0.016f, 0.012f, 0.94f))
			.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
			[
				SNew(SOverlay)
				+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Fill).Padding(120.f, 80.f, 0.f, 60.f)
				[
					SNew(SBox).WidthOverride(620.f)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 12.f)[SNew(STextBlock).Text(FText::FromString(Title)).Font(Font(32, "Bold")).ColorAndOpacity(Ink)]
						+ SVerticalBox::Slot().FillHeight(1.f)[SNew(SScrollBox) + SScrollBox::Slot()[Body]]
						+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 16.f, 0.f, 0.f)[MenuButton(TEXT("Back"), OnBack)]
					]
				]
			];
	}

	/** The index of the value nearest Value in Values. */
	template <typename T>
	int32 Nearest(const TArray<T>& Values, T Value)
	{
		int32 Best = 0;
		for (int32 i = 1; i < Values.Num(); ++i) if (FMath::Abs(double(Values[i]) - double(Value)) < FMath::Abs(double(Values[Best]) - double(Value))) Best = i;
		return Best;
	}
}

void FCEFrontEnd::HostGame()
{
	FCESettings& Settings = FCESettings::Get();
	Settings.Save();
	FCESettings::LastNetworkError().Reset();
	if (!Owner.IsValid()) return;
	// A fresh world that listens for others; CENewGame starts the new game (character creation) once it's up.
	FURL::UrlConfig.DefaultPort = Settings.HostPort;
	UE_LOG(LogCommonwealth, Log, TEXT("Front end: hosting a new game on port %d"), Settings.HostPort);
	Owner->ClientTravel(TEXT("/Engine/Maps/Entry?listen?CENewGame"), TRAVEL_Absolute);
}

void FCEFrontEnd::OpenToOthers()
{
	FCESettings& Settings = FCESettings::Get();
	UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
	if (!World || World->GetNetMode() != NM_Standalone) return;
	FURL Url;
	Url.Port = Settings.HostPort;
	const bool bOk = World->Listen(Url);
	FCESettings::LastNetworkError() = bOk ? FString() : FString::Printf(TEXT("Couldn't listen on port %d"), Settings.HostPort);
	UE_LOG(LogCommonwealth, Log, TEXT("Front end: open to others on port %d: %s"), Settings.HostPort, bOk ? TEXT("listening") : TEXT("failed"));
	Hide();
}

void FCEFrontEnd::JoinGame()
{
	FCESettings& Settings = FCESettings::Get();
	Settings.JoinAddress.TrimStartAndEndInline();
	if (Settings.JoinAddress.IsEmpty() || !Owner.IsValid()) return;
	Settings.Save();
	FCESettings::LastNetworkError().Reset();
	UE_LOG(LogCommonwealth, Log, TEXT("Front end: joining %s"), *Settings.JoinAddress);
	Owner->ClientTravel(Settings.JoinAddress, TRAVEL_Absolute);
}

TSharedRef<SWidget> FCEFrontEnd::BuildMultiplayer()
{
	TWeakObjectPtr<ACEPlayerController> Who = Owner;
	FCESettings& Settings = FCESettings::Get();
	auto Status = [Who]
	{
		UWorld* World = Who.IsValid() ? Who->GetWorld() : nullptr;
		if (!World) return FText();
		const int32 Players = World->GetGameState() ? World->GetGameState()->PlayerArray.Num() : 0;
		switch (World->GetNetMode())
		{
		case NM_ListenServer: return FText::FromString(FString::Printf(TEXT("Hosting on port %d: %d player%s"), World->URL.Port, Players, Players == 1 ? TEXT("") : TEXT("s")));
		case NM_Client: return FText::FromString(FString::Printf(TEXT("Joined %s"), *World->URL.Host));
		default: return FText::FromString(TEXT("Playing alone"));
		}
	};
	auto Port = [&Settings] { return FString::FromInt(Settings.HostPort); };
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[Heading(TEXT("You"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)[TextRow(TEXT("Name"), [&Settings] { return Settings.PlayerName; }, [&Settings](const FString& T) { Settings.PlayerName = T.Left(32); }, TEXT("Shown to the others"))]
		+ SVerticalBox::Slot().AutoHeight()[Heading(TEXT("Host"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)[TextRow(TEXT("Port"), Port,
			[&Settings](const FString& T) { if (T.IsNumeric()) Settings.HostPort = FMath::Clamp(FCString::Atoi(*T), 1, 65535); }, TEXT("7777"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)[Hint(TEXT("Others join you at your address and this port (forward it on your router to play over the internet)."))]
		+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Host a new game"), [this] { bNewGameHosts = true; NewGameBackTo = BackTo; BackTo = EScreen::Multiplayer; Show(EScreen::NewGame); },
			[Who] { return Who.IsValid() && Who->GetNetMode() != NM_Client; }, TEXT("Leave the game you joined first"))]
		+ SVerticalBox::Slot().AutoHeight()[Heading(TEXT("Join"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)[TextRow(TEXT("Address"), [&Settings] { return Settings.JoinAddress; },
			[&Settings](const FString& T) { Settings.JoinAddress = T; }, TEXT("host:port"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)[Hint(TEXT("Everyone needs the same shared mods; the host's game checks them as you join."))]
		+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Join"), [this] { JoinGame(); }, [&Settings] { return !Settings.JoinAddress.TrimStartAndEnd().IsEmpty(); }, TEXT("Enter an address"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 14.f, 0.f, 0.f)[SNew(STextBlock).Text_Lambda(Status).Font(Font(12)).ColorAndOpacity(Dim)]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(STextBlock).Text_Lambda([] { return FText::FromString(FCESettings::LastNetworkError()); }).Font(Font(12)).ColorAndOpacity(FLinearColor(0.9f, 0.5f, 0.35f))
		];
	return Panel(TEXT("MULTIPLAYER"), Body, [this] { Back(); });
}

TSharedRef<SWidget> FCEFrontEnd::BuildNewGame()
{
	TWeakObjectPtr<ACEPlayerController> Who = Owner;
	FCEGameModifiers& Rules = FCESettings::Get().NewGame;
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);
	constexpr float Width = 170.f;
	auto Row = [&Body](TSharedRef<SWidget> Widget) { Body->AddSlot().AutoHeight().Padding(0.f, 2.f)[Widget]; };
	auto OnOff = [&](const TCHAR* Name, bool FCEGameModifiers::* Field, const TCHAR* On, const TCHAR* Off)
	{
		Row(ChoiceRow(Name, [] { return 2; }, [&Rules, Field] { return Rules.*Field ? 1 : 0; },
			[On, Off](int32 i) { return FString(i ? On : Off); }, [&Rules, Field](int32 i) { Rules.*Field = i != 0; }, Width, false));
	};

	Body->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 6.f)[Hint(bNewGameHosts
		? TEXT("How this game plays, for everyone who joins. It keeps these for good: they're saved with it.")
		: TEXT("How this game plays. It keeps these for good: they're saved with it."))];

	Body->AddSlot().AutoHeight()[Heading(TEXT("Weather"))];
	Row(ChoiceRow(TEXT("World weather"), [] { return int32(ECEWorldWeather::Num); }, [&Rules] { return int32(Rules.WorldWeather); },
		[](int32 i) { return FString(WorldWeatherName(ECEWorldWeather(i))); },
		[&Rules](int32 i) { Rules.WorldWeather = uint8(i); }, Width, false));
	Body->AddSlot().AutoHeight().Padding(0.f, 2.f)[Hint(TEXT("Climate: the game's own weathers. Winter Wonderland: snow that drifts and builds up. Fog Gloom: thick fog, short sight. "
		"Rain and Storms: rain and thunderstorms. Sand Storms: dust storms and drifting sand. The story's own weathers still come when a quest calls for them."))];

	Body->AddSlot().AutoHeight()[Heading(TEXT("Enemies"))];
	Row(ChoiceRow(TEXT("Enemy levels from"), [] { return 3; }, [&Rules] { return int32(Rules.LevelsFrom); },
		[](int32 i) { return FString(i == 0 ? TEXT("The host's level") : i == 1 ? TEXT("The highest player's level") : TEXT("The players' average level")); },
		[&Rules](int32 i) { Rules.LevelsFrom = uint8(i); }, Width, false));
	OnOff(TEXT("Zone levels"), &FCEGameModifiers::bZoneLevelsFollow, TEXT("Follow the players each visit"), TEXT("Set on the first visit (original)"));
	OnOff(TEXT("Enemies and party size"), &FCEGameModifiers::bPartyScaling, TEXT("Scale: tougher, reinforced and better coordinated with more players"), TEXT("Off: the same for any party"));
	OnOff(TEXT("Creature ambushes"), &FCEGameModifiers::bCreatureAmbush, TEXT("On: creatures stalk as a shimmer; high Perception spots them"), TEXT("Off: they charge on sight"));

	Body->AddSlot().AutoHeight()[Heading(TEXT("World"))];
	OnOff(TEXT("Breakable props"), &FCEGameModifiers::bBreakableProps, TEXT("On: furniture and clutter break apart (whole again once everyone leaves)"), TEXT("Off: only what the game breaks"));

	Body->AddSlot().AutoHeight().Padding(0.f, 14.f, 0.f, 0.f)[MenuButton(bNewGameHosts ? TEXT("Host") : TEXT("Start"), [this, Who]
	{
		FCESettings::Get().Save();
		UE_LOG(LogCommonwealth, Log, TEXT("Front end: new game (%s): %s"), bNewGameHosts ? TEXT("hosting") : TEXT("single player"), *FCESettings::Get().NewGame.Describe());
		if (bNewGameHosts) HostGame();
		else if (Who.IsValid()) Who->NewGame();
	}, [this, Who] { return GetData().IsValid() && (!bNewGameHosts || (Who.IsValid() && Who->GetNetMode() != NM_Client)); }, TEXT("Waiting for the game data to load"))];
	return Panel(TEXT("NEW GAME"), Body, [this] { Back(); });
}

TSharedRef<SWidget> FCEFrontEnd::BuildSettings()
{
	TWeakObjectPtr<ACEPlayerController> Who = Owner;
	FCESettings& Settings = FCESettings::Get();
	UGameUserSettings* Video = GEngine ? GEngine->GetGameUserSettings() : nullptr;
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);
	constexpr float Width = 170.f;
	auto Row = [&Body](TSharedRef<SWidget> Widget) { Body->AddSlot().AutoHeight().Padding(0.f, 2.f)[Widget]; };
	auto ApplyVideo = [Video] { if (Video) { Video->ApplySettings(false); } };

	if (Video)
	{
		Body->AddSlot().AutoHeight()[Heading(TEXT("Display"))];
		static const TCHAR* Modes[] = { TEXT("Fullscreen"), TEXT("Borderless window"), TEXT("Window") };
		// The window's actual mode (a -windowed start overrides the saved one).
		auto CurrentMode = [Video]
		{
			const TSharedPtr<SWindow> Window = GEngine && GEngine->GameViewport ? GEngine->GameViewport->GetWindow() : nullptr;
			return Window ? int32(Window->GetWindowMode()) : int32(Video->GetFullscreenMode());
		};
		Row(ChoiceRow(TEXT("Window mode"), [] { return 3; }, CurrentMode,
			[](int32 i) { return FString(Modes[i]); },
			[Video, ApplyVideo](int32 i) { Video->SetFullscreenMode(EWindowMode::ConvertIntToWindowMode(i)); ApplyVideo(); }, Width, false));
		TArray<FIntPoint> Sizes;
		UKismetSystemLibrary::GetSupportedFullscreenResolutions(Sizes);
		if (Sizes.IsEmpty()) Sizes = { { 1280, 720 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
		Sizes.AddUnique(Video->GetScreenResolution());
		Sizes.Sort([](const FIntPoint& A, const FIntPoint& B) { return A.X != B.X ? A.X < B.X : A.Y < B.Y; });
		Row(ChoiceRow(TEXT("Resolution"), [Sizes] { return Sizes.Num(); },
			[Sizes, Video] { return Sizes.IndexOfByKey(Video->GetScreenResolution()); },
			[Sizes](int32 i) { return FString::Printf(TEXT("%d x %d"), Sizes[i].X, Sizes[i].Y); },
			[Sizes, Video, ApplyVideo](int32 i) { Video->SetScreenResolution(Sizes[i]); ApplyVideo(); }, Width, false));
		Row(ChoiceRow(TEXT("Vertical sync"), [] { return 2; }, [Video] { return Video->IsVSyncEnabled() ? 1 : 0; },
			[](int32 i) { return FString(i ? TEXT("On") : TEXT("Off")); },
			[Video, ApplyVideo](int32 i) { Video->SetVSyncEnabled(i == 1); ApplyVideo(); }, Width, false));
		static const TArray<float> Limits = { 0.f, 30.f, 60.f, 90.f, 120.f, 144.f, 165.f, 240.f };
		Row(ChoiceRow(TEXT("Frame rate limit"), [] { return Limits.Num(); }, [Video] { return Nearest(Limits, Video->GetFrameRateLimit()); },
			[](int32 i) { return i == 0 ? FString(TEXT("Unlimited")) : FString::Printf(TEXT("%.0f"), Limits[i]); },
			[Video, ApplyVideo](int32 i) { Video->SetFrameRateLimit(Limits[i]); ApplyVideo(); }, Width, false));

		Body->AddSlot().AutoHeight()[Heading(TEXT("Graphics"))];
		static const TCHAR* Levels[] = { TEXT("Low"), TEXT("Medium"), TEXT("High"), TEXT("Epic"), TEXT("Cinematic") };
		Row(ChoiceRow(TEXT("Quality"), [] { return 5; }, [Video] { return Video->GetOverallScalabilityLevel(); },
			[](int32 i) { return FString(Levels[i]); },
			[Video, ApplyVideo](int32 i) { Video->SetOverallScalabilityLevel(i); ApplyVideo(); }, Width, false));
		// Shadows on their own (Quality sets them too): the virtual shadow map's page pool is the big video memory cost
		// (Epic 4096 pages, 512 MB; High 2048, 256 MB) and Epic also sharpens the sun's shadows a level and a half.
		// Low and Medium also turn off volumetric fog (Unreal's scalability groups), which the weather's light shafts use.
		// What it frees goes to textures (the streaming pool adapts to what's left).
		Row(ChoiceRow(TEXT("Shadows"), [] { return 5; }, [Video] { return FMath::Clamp(Video->GetShadowQuality(), 0, 4); },
			[](int32 i)
			{
				static const TCHAR* Names[] = { TEXT("Low (64 MB; no fog light shafts)"), TEXT("Medium (64 MB; no fog light shafts)"), TEXT("High (256 MB)"),
					TEXT("Epic: sharper sun shadows (512 MB)"), TEXT("Cinematic (1 GB)") };
				return FString(Names[i]);
			},
			[Video, ApplyVideo](int32 i) { Video->SetShadowQuality(i); ApplyVideo(); }, Width, false));
		// The world's lighting and its ray tracing (CEGraphicsSettings.cpp sets the console variables; loaded cells re-light).
		auto ApplyGraphics = [&Settings, Who] { Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); };
		Row(ChoiceRow(TEXT("Lighting"), [] { return 3; }, [&Settings] { return int32(Settings.Lighting); },
			[](int32 i) { return FString(i == 0 ? TEXT("Game-style: ambient and shading (fastest)") : i == 1 ? TEXT("Screen-space bounce light") : TEXT("Lumen GI: ray-traced bounce light (costly)")); },
			[&Settings, ApplyGraphics](int32 i) { Settings.Lighting = uint8(i); ApplyGraphics(); }, Width, false));
		Row(ChoiceRow(TEXT("Reflections"), [] { return 2; }, [&Settings] { return Settings.bRayTracedReflections ? 1 : 0; },
			[](int32 i) { return FString(i ? TEXT("Ray-traced, with Lumen GI (may hang some GPUs)") : TEXT("Screen-space")); },
			[&Settings, ApplyGraphics](int32 i) { Settings.bRayTracedReflections = i == 1; ApplyGraphics(); }, Width, false));
		Row(ChoiceRow(TEXT("MegaLights"), [] { return 2; }, [&Settings] { return Settings.bMegaLights ? 1 : 0; },
			[](int32 i) { return FString(i ? TEXT("On: ray-traced shadows from every light (RTX)") : TEXT("Off")); },
			[&Settings, ApplyGraphics](int32 i) { Settings.bMegaLights = i == 1; ApplyGraphics(); }, Width, false));

		// Anti-aliasing and upscaling; NVIDIA's DLSS only where its plugin says this GPU runs it.
		const bool bDlss = CEGraphics::IsDlssAvailable();
		const int32 Methods = bDlss ? CEGraphics::AA_Num : CEGraphics::AA_DLSS;
		Row(ChoiceRow(TEXT("Anti-aliasing"), [Methods] { return Methods; },
			[&Settings, Methods] { return Settings.AntiAliasing < Methods ? int32(Settings.AntiAliasing) : 0; },
			[](int32 i)
			{
				static const TCHAR* Names[] = { TEXT("TSR: Unreal's temporal upscaler"), TEXT("TAA: temporal, softer"), TEXT("FXAA: cheapest, jaggier"), TEXT("Off"), TEXT("NVIDIA DLSS (DLAA at 100%)") };
				return FString(Names[i]);
			},
			[&Settings, ApplyGraphics](int32 i) { Settings.AntiAliasing = uint8(i); ApplyGraphics(); }, Width, false));
		if (!bDlss)
		{
			Row(Label(CEGraphics::IsDlssPluginLoaded() ? TEXT("DLSS: not supported by this GPU or driver") : TEXT("DLSS: NVIDIA plugin not installed"), 12, Dim));
		}
		// Render resolution: the upscaler's input (DLSS's quality modes are these percentages).
		static const TArray<float> Scales = { 33.f, 50.f, 58.f, 67.f, 75.f, 85.f, 100.f };
		Row(ChoiceRow(TEXT("Resolution scale"), [] { return Scales.Num(); },
			[Video] { float Normal = 1.f, Current = 1.f, Min = 0.f, Max = 1.f; Video->GetResolutionScaleInformationEx(Normal, Current, Min, Max); return Nearest(Scales, Current); },
			[](int32 i)
			{
				static const TCHAR* ScaleModes[] = { TEXT("ultra performance"), TEXT("performance"), TEXT("balanced"), TEXT("quality"), nullptr, nullptr, TEXT("native") };
				return ScaleModes[i] ? FString::Printf(TEXT("%.0f%% (%s)"), Scales[i], ScaleModes[i]) : FString::Printf(TEXT("%.0f%%"), Scales[i]);
			},
			[Video, ApplyVideo](int32 i) { Video->SetResolutionScaleValueEx(Scales[i]); ApplyVideo(); }, Width, false));
		if (bDlss)
		{
			Row(ChoiceRow(TEXT("DLSS model"), [] { return CEGraphics::NumDlssPresets(); }, [&Settings] { return int32(Settings.DlssPreset); },
				[](int32 i) { return CEGraphics::DlssPresetName(i); },
				[&Settings, ApplyGraphics](int32 i) { Settings.DlssPreset = uint8(i); ApplyGraphics(); }, Width, false));
		}
		if (CEGraphics::IsFrameGenAvailable())
		{
			// Generated frames need vertical sync off (Reflex paces them instead).
			Row(ChoiceRow(TEXT("Frame generation"), [] { return 4; }, [&Settings] { return int32(Settings.FrameGeneration); },
				[](int32 i) { return i == 0 ? FString(TEXT("Off")) : FString::Printf(TEXT("DLSS %dx (vertical sync off)"), i + 1); },
				[&Settings, ApplyGraphics, Video, ApplyVideo](int32 i)
				{
					Settings.FrameGeneration = uint8(i);
					if (i > 0 && Video->IsVSyncEnabled()) { Video->SetVSyncEnabled(false); ApplyVideo(); }
					ApplyGraphics();
				}, Width, false));
		}
		if (CEGraphics::IsReflexAvailable())
		{
			Row(ChoiceRow(TEXT("NVIDIA Reflex"), [] { return 3; }, [&Settings] { return int32(Settings.Reflex); },
				[](int32 i) { return FString(i == 0 ? TEXT("Off") : i == 1 ? TEXT("On: lower latency") : TEXT("On + boost")); },
				[&Settings, ApplyGraphics](int32 i) { Settings.Reflex = uint8(i); ApplyGraphics(); }, Width, false));
		}
		Row(ChoiceRow(TEXT("Textures"), [] { return 4; }, [&Settings] { return int32(Settings.TextureQuality); },
			[](int32 i)
			{
				static const TCHAR* Names[] = { TEXT("Low: at most 1K, softer (least memory)"), TEXT("Medium: at most 2K, one mip softer"), TEXT("High: at most 2K"), TEXT("Ultra: up to 4K (more memory; next area)") };
				return FString(Names[i]);
			},
			[&Settings, ApplyGraphics](int32 i) { Settings.TextureQuality = uint8(i); ApplyGraphics(); }, Width, false));
		Row(ChoiceRow(TEXT("Show frame rate"), [] { return 3; }, [&Settings] { return int32(Settings.ShowFps); },
			[](int32 i) { return FString(i == 0 ? TEXT("Off") : i == 1 ? TEXT("Frames per second") : TEXT("Frames per second and frame times")); },
			[&Settings, ApplyGraphics](int32 i) { Settings.ShowFps = uint8(i); ApplyGraphics(); }, Width, false));
	}

	// Trees and bushes grown in Unreal (each player's own view; cells loaded after the change).
	Row(ChoiceRow(TEXT("Unreal-grown trees"), [] { return 3; }, [&Settings] { return int32(Settings.GrownPlants); },
		[](int32 i) { return FString(i == 0 ? TEXT("Off: the game's trees and bushes") : i == 1 ? TEXT("Around Sanctuary") : TEXT("Everywhere")); },
		[&Settings, Who](int32 i) { Settings.GrownPlants = uint8(i); Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));
	// The sky: the game's dome, or Unreal's atmosphere (and clouds) following the weather records.
	Row(ChoiceRow(TEXT("Sky"), [] { return 3; }, [&Settings] { return int32(Settings.Sky); },
		[](int32 i) { return FString(i == 0 ? TEXT("The game's sky") : i == 1 ? TEXT("Unreal sky, the weather's clouds") : TEXT("Unreal sky and volumetric clouds (costly)")); },
		[&Settings, Who](int32 i) { Settings.Sky = uint8(i); Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));

	Body->AddSlot().AutoHeight()[Heading(TEXT("Start up"))];
	// What to play at start (next time): ask on the setup screen, or go straight to the mod list or the game alone.
	Row(ChoiceRow(TEXT("At start"), [] { return 3; }, [&Settings] { return int32(Settings.StartWith); },
		[](int32 i) { return FString(i == 0 ? TEXT("Ask: mod list or the game alone") : i == 1 ? TEXT("The mod list") : TEXT("Fallout 4 alone (no mods)")); },
		[&Settings](int32 i) { Settings.StartWith = uint8(i); }, Width, false));

	// The HUD's and menus' colour (the HUD changes at once; the Pip-Boy and other menus as they next open).
	Body->AddSlot().AutoHeight()[Heading(TEXT("Interface"))];
	Row(ChoiceRow(TEXT("HUD and Pip-Boy colour"), [] { return 5; }, [&Settings] { return int32(Settings.InterfaceColour); },
		[](int32 i)
		{
			static const TCHAR* Names[] = { TEXT("Fallout green (the game's default)"), TEXT("The game's settings (Fallout4Prefs.ini, mods)"), TEXT("Amber"), TEXT("Blue"), TEXT("White") };
			return FString(Names[i]);
		},
		[&Settings](int32 i) { Settings.InterfaceColour = uint8(i); }, Width, false));
	Row(ChoiceRow(TEXT("HUD outline"), [] { return 3; }, [&Settings] { return int32(Settings.HudShadow); },
		[](int32 i) { return FString(i == 0 ? TEXT("Off") : i == 1 ? TEXT("Soft: a dark edge behind the HUD") : TEXT("Strong: for snow and bright skies")); },
		[&Settings](int32 i) { Settings.HudShadow = uint8(i); }, Width, false));
	// The Pip-Boy light: the era's filament bulb, or what the light records (and flashlight mods) set.
	Row(ChoiceRow(TEXT("Pip-Boy light"), [] { return 2; }, [&Settings] { return int32(Settings.PipboyLightStyle); },
		[](int32 i) { return FString(i == 0 ? TEXT("Bulb: warm, wider, an old torch's beam") : TEXT("As the game and mods set it")); },
		[&Settings, Who](int32 i) { Settings.PipboyLightStyle = uint8(i); Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));

	Body->AddSlot().AutoHeight()[Heading(TEXT("View and controls"))];
	Row(ChoiceRow(TEXT("Field of view"), [] { return 16; }, [&Settings] { return Settings.FieldOfView <= 0.f ? 0 : FMath::Clamp(FMath::RoundToInt((Settings.FieldOfView - 60.f) / 5.f), 0, 14) + 1; },
		[](int32 i) { return i == 0 ? FString(TEXT("The game's (Fallout4.ini)")) : FString::Printf(TEXT("%d°"), 60 + (i - 1) * 5); },
		[&Settings](int32 i) { Settings.FieldOfView = i == 0 ? 0.f : 60.f + (i - 1) * 5.f; }, Width, false));
	Row(ChoiceRow(TEXT("Mouse sensitivity"), [] { return 30; }, [&Settings] { return FMath::Clamp(FMath::RoundToInt(Settings.MouseSensitivity * 10.f) - 1, 0, 29); },
		[](int32 i) { return FString::Printf(TEXT("%.1f"), (i + 1) / 10.f); },
		[&Settings](int32 i) { Settings.MouseSensitivity = (i + 1) / 10.f; }, Width, false));
	Row(ChoiceRow(TEXT("Invert look"), [] { return 2; }, [&Settings] { return Settings.bInvertY ? 1 : 0; },
		[](int32 i) { return FString(i ? TEXT("On") : TEXT("Off")); },
		[&Settings](int32 i) { Settings.bInvertY = i == 1; }, Width, false));

	Body->AddSlot().AutoHeight()[Heading(TEXT("Sound"))];
	Row(ChoiceRow(TEXT("Volume"), [] { return 11; }, [&Settings] { return FMath::RoundToInt(Settings.MasterVolume * 10.f); },
		[](int32 i) { return FString::Printf(TEXT("%d%%"), i * 10); },
		[&Settings, Who](int32 i) { Settings.MasterVolume = i / 10.f; Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));
	auto VolumeRow = [&](const TCHAR* Name, float FCESettings::* Field)
	{
		Row(ChoiceRow(Name, [] { return 11; }, [&Settings, Field] { return FMath::RoundToInt(Settings.*Field * 10.f); },
			[](int32 i) { return FString::Printf(TEXT("%d%%"), i * 10); },
			[&Settings, Who, Field](int32 i) { Settings.*Field = i / 10.f; Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));
	};
	VolumeRow(TEXT("Music"), &FCESettings::MusicVolume);
	VolumeRow(TEXT("Voices"), &FCESettings::VoiceVolume);
	VolumeRow(TEXT("Effects"), &FCESettings::EffectsVolume);
	// The game's audio effects: rooms' reverb, and the filters and distortion of radios, intercoms and helmets.
	Row(ChoiceRow(TEXT("Reverb"), [] { return 2; }, [&Settings] { return Settings.bReverb ? 1 : 0; },
		[](int32 i) { return FString(i ? TEXT("On: rooms echo as the game's acoustic spaces say") : TEXT("Off")); },
		[&Settings, Who](int32 i) { Settings.bReverb = i == 1; Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));
	Row(ChoiceRow(TEXT("Sound effects"), [] { return 2; }, [&Settings] { return Settings.bSoundEffects ? 1 : 0; },
		[](int32 i) { return FString(i ? TEXT("On: radio, intercom, helmet and muffled sounds") : TEXT("Off: every sound plays clean")); },
		[&Settings, Who](int32 i) { Settings.bSoundEffects = i == 1; Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));
	Row(ChoiceRow(TEXT("Region sounds"), [] { return 2; }, [&Settings] { return Settings.bRegionSounds ? 1 : 0; },
		[](int32 i) { return FString(i ? TEXT("On: birds, gusts, crickets, cave creaks by place and weather") : TEXT("Off")); },
		[&Settings, Who](int32 i) { Settings.bRegionSounds = i == 1; Settings.Apply(Who.IsValid() ? Who->GetWorld() : nullptr); }, Width, false));

	return Panel(TEXT("SETTINGS"), Body, [this] { Back(); });
}

void FCEFrontEnd::Back()
{
	FCESettings::Get().Save();
	if (Screen == EScreen::Settings && GEngine && GEngine->GetGameUserSettings()) GEngine->GetGameUserSettings()->SaveSettings();
	const EScreen From = Screen;
	Show(BackTo);
	// Hosting's New Game went back to the Multiplayer screen, which goes back where it came from.
	if (From == EScreen::NewGame && bNewGameHosts) BackTo = NewGameBackTo;
}

TSharedRef<SWidget> FCEFrontEnd::BuildSpecial()
{
	constexpr int32 Total = 28;
	const TCHAR* Names[] = { TEXT("Strength"), TEXT("Perception"), TEXT("Endurance"), TEXT("Charisma"), TEXT("Intelligence"), TEXT("Agility"), TEXT("Luck") };
	if (SpecialValues.Num() != 7) SpecialValues.Init(1, 7);
	auto Left = [this] { int32 Sum = 0; for (int32 V : SpecialValues) Sum += V; return Total - Sum; };
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)[TextRow(TEXT("Name"), [this] { return SpecialName; }, [this](const FString& T) { SpecialName = T.Left(32); }, TEXT("Your name"))]
		+ SVerticalBox::Slot().AutoHeight()[Heading(TEXT("S.P.E.C.I.A.L."))];
	for (int32 i = 0; i < 7; ++i)
	{
		auto Step = [this, i, Left](int32 Delta)
		{
			const int32 To = SpecialValues[i] + Delta;
			if (To < 1 || To > 10 || (Delta > 0 && Left() <= 0)) return;
			SpecialValues[i] = To;
			PlayUISound(TEXT("UIMenuFocus"));
		};
		auto Small = [](const TCHAR* Text, TFunction<void()> OnClick, TFunction<bool()> Enabled)
		{
			return SNew(SBox).WidthOverride(40.f)
			[
				SNew(SButton).HAlign(HAlign_Center).IsEnabled_Lambda([Enabled] { return Enabled(); })
				.OnClicked_Lambda([OnClick] { OnClick(); return FReply::Handled(); })
				[SNew(STextBlock).Text(FText::FromString(Text)).Font(Font(15, "Bold"))]
			];
		};
		Body->AddSlot().AutoHeight().Padding(0.f, 3.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(200.f)[Label(Names[i], 16, Ink)]]
			+ SHorizontalBox::Slot().AutoWidth()[Small(TEXT("-"), [Step] { Step(-1); }, [this, i] { return SpecialValues[i] > 1; })]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(50.f).HAlign(HAlign_Center)
				[SNew(STextBlock).Text_Lambda([this, i] { return FText::AsNumber(SpecialValues[i]); }).Font(Font(18, "Bold")).ColorAndOpacity(Ink)]
			]
			+ SHorizontalBox::Slot().AutoWidth()[Small(TEXT("+"), [Step] { Step(1); }, [this, i, Left] { return SpecialValues[i] < 10 && Left() > 0; })]
		];
	}
	Body->AddSlot().AutoHeight().Padding(0.f, 12.f, 0.f, 0.f)
	[
		SNew(STextBlock).Text_Lambda([Left] { const int32 N = Left(); return FText::FromString(N ? FString::Printf(TEXT("Points left: %d"), N) : FString(TEXT("All points spent"))); }).Font(Font(14)).ColorAndOpacity(Dim)
	];
	Body->AddSlot().AutoHeight().Padding(0.f, 16.f, 0.f, 0.f)
	[
		MenuButton(TEXT("Done"), [this]
		{
			TArray<uint8> Values;
			for (int32 V : SpecialValues) Values.Add(uint8(V));
			const FString Name = SpecialName.TrimStartAndEnd();
			if (!Name.IsEmpty())
			{
				FCESettings::Get().PlayerName = Name;
				FCESettings::Get().Save();
			}
			if (Owner.IsValid()) Owner->ServerSetSpecial(Name, Values);
			Hide();
		}, [Left, this] { return Left() == 0 && !SpecialName.TrimStartAndEnd().IsEmpty(); }, TEXT("Spend every point and enter a name"))
	];
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.012f, 0.016f, 0.012f, 0.94f))
		.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
		[
			SNew(SOverlay)
			+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Fill).Padding(120.f, 80.f, 0.f, 60.f)
			[
				SNew(SBox).WidthOverride(620.f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 12.f)[SNew(STextBlock).Text(FText::FromString(TEXT("YOU'RE S.P.E.C.I.A.L."))).Font(Font(32, "Bold")).ColorAndOpacity(Ink)]
					+ SVerticalBox::Slot().FillHeight(1.f)[SNew(SScrollBox) + SScrollBox::Slot()[Body]]
				]
			]
		];
}

namespace
{
	FLinearColor SetupStatusColor(FCEModCheck::EStatus Status)
	{
		switch (Status)
		{
		case FCEModCheck::EStatus::Ok: return Ink;
		case FCEModCheck::EStatus::BuiltIn: return FLinearColor(0.55f, 0.8f, 0.95f);
		case FCEModCheck::EStatus::NotNeeded: return Dim;
		case FCEModCheck::EStatus::Partial: return FLinearColor(0.95f, 0.78f, 0.35f);
		case FCEModCheck::EStatus::Unsupported: return FLinearColor(0.95f, 0.5f, 0.3f);
		default: return FLinearColor(1.f, 0.3f, 0.28f);
		}
	}
}

void FCEFrontEnd::PlaySetup(bool bBaseGame, bool bRemember)
{
	UGameInstance* Instance = Owner.IsValid() ? Owner->GetGameInstance() : nullptr;
	UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!World || World->HasBegunLoad()) return;
	if (SetupCheck) SetupCheck->Cancel = true;
	const FCEGameData::FSource Mods = SetupCheck ? SetupCheck->Source : FCEGameData::FSource::FromCommandLineOrTestData();
	const FCEGameData::FSource Chosen = bBaseGame ? Mods.BaseGame() : Mods;
	if (!Chosen.IsSet()) return;
	FCEGameData::FSource::Choose(Chosen);
	if (bRemember)
	{
		FCESettings& Settings = FCESettings::Get();
		Settings.StartWith = bBaseGame ? 2 : 1;
		Settings.Save();
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Setup: playing %s%s"), bBaseGame ? TEXT("the game alone from ") : TEXT("the mod list "),
		*(bBaseGame ? Chosen.GameDir : Chosen.Mo2Instance.IsEmpty() ? Chosen.GameDir : Chosen.Mo2Instance + TEXT(" ") + Chosen.Mo2Profile));
	World->HoldLoad(false);
	World->BeginLoadGameData();
	Show(EScreen::MainMenu);
}

TSharedRef<SWidget> FCEFrontEnd::BuildSetup()
{
	if (!SetupCheck)
	{
		// Check the mod list while the player looks (seconds; the full load waits for the choice).
		SetupCheck = MakeShared<FSetupCheck>();
		SetupCheck->Source = FCEGameData::FSource::FromCommandLineOrTestData();
		TSharedPtr<FSetupCheck> Check = SetupCheck;
		Async(EAsyncExecution::Thread, [Check]
		{
			Check->Result = FCEModCheck::Run(Check->Source, [Check](int32 Done, int32 Total) { Check->Done = Done; Check->Total = Total; }, &Check->Cancel);
			Check->bFinished = true;
		});
	}
	bSetupListFilled = false;
	TSharedPtr<FSetupCheck> Check = SetupCheck;
	const bool bHasMods = !Check->Source.Mo2Instance.IsEmpty();
	const FString GameDir = Check->Source.BaseGame().GameDir;

	auto Summary = [Check]
	{
		if (!Check->bFinished)
		{
			return FText::FromString(Check->Total ? FString::Printf(TEXT("Checking mods: %d of %d"), int32(Check->Done), int32(Check->Total)) : FString(TEXT("Reading the mod list...")));
		}
		const FCEModCheck& R = Check->Result;
		if (!R.Error.IsEmpty()) return FText::FromString(R.Error);
		using S = FCEModCheck::EStatus;
		FString Text = FString::Printf(TEXT("%d mods, %d plugins:  %d work,  %d built in,  %d not needed,  %d partly work,  %d not supported,  %d problems"),
			R.Mods.Num(), R.ActivePlugins, R.Count(S::Ok), R.Count(S::BuiltIn), R.Count(S::NotNeeded), R.Count(S::Partial), R.Count(S::Unsupported), R.Count(S::Problem));
		if (R.LoadOrderProblems.Num()) Text += FString::Printf(TEXT("\n%d load order problems: %s"), R.LoadOrderProblems.Num(), *FString::Join(R.LoadOrderProblems, TEXT("; ")));
		if (!R.bNativesKnown) Text += TEXT("\nScript functions are checked once a game has been started with this build.");
		return FText::FromString(Text);
	};
	auto Choice = [this](bool bBase, const FString& Title, TFunction<FText()> Sub)
	{
		return SNew(SBox).WidthOverride(420.f).Padding(0.f, 6.f)
			[
				SNew(SButton)
				.ContentPadding(FMargin(16.f, 10.f))
				.ButtonColorAndOpacity_Lambda([this, bBase] { return bSetupBaseGame == bBase ? FLinearColor(0.45f, 0.65f, 0.4f) : FLinearColor(0.25f, 0.28f, 0.24f); })
				.OnHovered_Lambda([] { PlayUISound(TEXT("UIMenuFocus")); })
				.OnClicked_Lambda([this, bBase] { PlayUISound(TEXT("UIMenuPrevNext")); bSetupBaseGame = bBase; return FReply::Handled(); })
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(FText::FromString(Title)).Font(Font(18))]
					+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text_Lambda([Sub] { return Sub(); }).Font(Font(11)).AutoWrapText(true)]
				]
			];
	};
	if (!bHasMods) bSetupBaseGame = false;
	SAssignNew(SetupList, SVerticalBox);
	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.012f, 0.016f, 0.012f, 1.f))
		.Padding(60.f, 40.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 40.f, 0.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)[SNew(STextBlock).Text(FText::FromString(TEXT("COMMONWEALTH"))).Font(Font(44, "Bold")).ColorAndOpacity(Ink)]
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 30.f)[Label(TEXT("WHAT TO PLAY"), 18, Dim)]
				+ SVerticalBox::Slot().AutoHeight()
				[
					Choice(false, bHasMods ? TEXT("The mod list") : TEXT("Fallout 4"), [Check, bHasMods]
					{
						if (!bHasMods) return FText::FromString(TEXT("The game as installed"));
						return FText::FromString(Check->bFinished && Check->Result.Error.IsEmpty() ? Check->Result.SetupName
							: FPaths::GetCleanFilename(Check->Source.Mo2Instance) + (Check->Source.Mo2Profile.IsEmpty() ? FString() : TEXT(", profile ") + Check->Source.Mo2Profile));
					})
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SBox).Visibility(bHasMods && !GameDir.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed)
					[
						Choice(true, TEXT("Fallout 4 alone"), [] { return FText::FromString(TEXT("The base game, its add-ons and Creation Club content, no mods (its own saves)")); })
					]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 14.f, 0.f, 10.f)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this] { return bSetupRemember ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bSetupRemember = State == ECheckBoxState::Checked; })
					[
						Label(TEXT("Don't ask again (Settings > Game world > At start changes it)"), 12, Dim)
					]
				]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Play"), [this] { PlaySetup(bSetupBaseGame, bSetupRemember); })]
				+ SVerticalBox::Slot().AutoHeight()[MenuButton(TEXT("Quit"), [this] { if (Owner.IsValid()) Owner->ConsoleCommand(TEXT("quit")); })]
			]
			+ SHorizontalBox::Slot().FillWidth(1.f)
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				[
					SNew(SVerticalBox)
					.Visibility_Lambda([this, bHasMods] { return bHasMods && !bSetupBaseGame ? EVisibility::Visible : EVisibility::Collapsed; })
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[Label(TEXT("HOW EACH MOD WORKS HERE"), 16, Dim)]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[SNew(STextBlock).Text_Lambda(Summary).Font(Font(12)).ColorAndOpacity(Ink).AutoWrapText(true)]
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left).Padding(0.f, 0.f, 0.f, 8.f)
					[
						SNew(SButton)
						.ContentPadding(FMargin(8.f, 2.f))
						.OnClicked_Lambda([this] { bSetupAllMods = !bSetupAllMods; FillSetupList(); return FReply::Handled(); })
						[
							SNew(STextBlock).Text_Lambda([this] { return FText::FromString(bSetupAllMods ? TEXT("Show only mods that don't fully work") : TEXT("Show every mod")); }).Font(Font(12))
						]
					]
					+ SVerticalBox::Slot().FillHeight(1.f)[SNew(SScrollBox) + SScrollBox::Slot()[SetupList.ToSharedRef()]]
				]
				+ SOverlay::Slot().VAlign(VAlign_Top)
				[
					SNew(SVerticalBox)
					.Visibility_Lambda([this, bHasMods] { return bHasMods && !bSetupBaseGame ? EVisibility::Collapsed : EVisibility::Visible; })
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[Label(TEXT("FALLOUT 4 ALONE"), 16, Dim)]
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(STextBlock).Font(Font(12)).ColorAndOpacity(Ink).AutoWrapText(true)
						.Text(FText::FromString(FString::Printf(TEXT("Plays the game in %s with only what the game itself loads: Fallout4.esm, the official add-ons and the Creation Club content it lists. No mod's plugins, archives or loose files. Its saves and settings are kept apart from the mod list's."), *GameDir)))
					]
				]
			]
		];
}

void FCEFrontEnd::TickSetup()
{
	if (!bSetupListFilled && SetupCheck && SetupCheck->bFinished) FillSetupList();
}

void FCEFrontEnd::FillSetupList()
{
	if (!SetupList || !SetupCheck || !SetupCheck->bFinished) return;
	bSetupListFilled = true;
	SetupList->ClearChildren();
	using S = FCEModCheck::EStatus;
	int32 Shown = 0;
	for (const FCEModCheck::FMod& Mod : SetupCheck->Result.Mods)
	{
		const bool bFine = Mod.Status == S::Ok || Mod.Status == S::BuiltIn || Mod.Status == S::NotNeeded;
		if (!bSetupAllMods && bFine && !Mod.bAuditIssues) continue;
		++Shown;
		SetupList->AddSlot().AutoHeight().Padding(0.f, 1.f)
		[
			SNew(SHorizontalBox)
			.ToolTipText(FText::FromString(Mod.Name + TEXT("\n") + Mod.Note))
			+ SHorizontalBox::Slot().AutoWidth()[SNew(SBox).WidthOverride(110.f)[Label(FCEModCheck::StatusName(Mod.Status), 12, SetupStatusColor(Mod.Status))]]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(330.f)[SNew(STextBlock).Text(FText::FromString(Mod.Name)).Font(Font(12)).ColorAndOpacity(Ink).OverflowPolicy(ETextOverflowPolicy::Ellipsis)]
			]
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(8.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock).Text(FText::FromString(Mod.Note)).Font(Font(11)).ColorAndOpacity(Dim).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
		];
	}
	if (!Shown) SetupList->AddSlot().AutoHeight()[Label(bSetupAllMods ? TEXT("No mods enabled.") : TEXT("Every mod works here."), 12, Dim)];
}
