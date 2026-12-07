// SPDX-License-Identifier: MIT
// Terminals, the player's side: the green screen, its lines, and moving through its pages (the server builds them).
#include "CEFrontEnd.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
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
	const FLinearColor Phosphor(0.10f, 0.95f, 0.32f);
	const FLinearColor PhosphorDim(0.05f, 0.50f, 0.17f);
	const FLinearColor ScreenColor(0.004f, 0.018f, 0.008f, 0.97f);

	FSlateFontInfo MonoFont(int32 Size) { return FCoreStyle::GetDefaultFontStyle("Mono", Size); }

	/** Keys for the terminal screen. */
	class STerminalInput : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(STerminalInput) {}
			SLATE_DEFAULT_SLOT(FArguments, Content)
		SLATE_END_ARGS()

		TFunction<bool(const FKeyEvent&)> OnKey;

		void Construct(const FArguments& InArgs) { ChildSlot[InArgs._Content.Widget]; }
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override { return OnKey && OnKey(Event) ? FReply::Handled() : FReply::Unhandled(); }
	};
}

void FCEFrontEnd::ShowTerminalPage(const FCETerminalPage& InPage)
{
	// A submenu without a header of its own keeps the one above it.
	FCETerminalPage Page = InPage;
	if (Page.Header.IsEmpty() && TerminalPages.Num())
	{
		const int32 Above = Page.Nav == FCETerminalPage::Push ? TerminalPages.Num() - 1 : TerminalPages.Num() - 2;
		if (TerminalPages.IsValidIndex(Above)) Page.Header = TerminalPages[Above].Header;
		else if (Page.Nav != FCETerminalPage::Open && Page.Nav != FCETerminalPage::ToTop) Page.Header = TerminalPages.Last().Header;
	}
	const int32 KeepRow = TerminalRow;
	if (Page.Nav == FCETerminalPage::Refresh)
	{
		if (Screen != EScreen::Terminal || TerminalPages.IsEmpty() || TerminalPages.Last().Terminal != Page.Terminal
			|| TerminalPages.Last().Text != Page.Text) return;
		TerminalPages.Last() = Page;
		TerminalRow = FMath::Clamp(KeepRow, 0, FMath::Max(0, Page.Items.Num() - 1));
		Show(EScreen::Terminal);
		return;
	}
	switch (Page.Nav)
	{
	case FCETerminalPage::Push: TerminalPages.Add(Page); TerminalRow = 0; break;
	case FCETerminalPage::Replace:
		if (TerminalPages.IsEmpty()) TerminalPages.Add(Page);
		else TerminalPages.Last() = Page;
		TerminalRow = FMath::Clamp(KeepRow, 0, FMath::Max(0, Page.Items.Num() - 1));
		break;
	default: TerminalPages.Reset(); TerminalPages.Add(Page); TerminalRow = 0; break;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Terminal page %s: \"%s\" | %s | lines: %s%s"), *Page.Terminal.ToKey().ToString(), *Page.Header,
		*Page.Body.Left(200).Replace(TEXT("\n"), TEXT(" ")), *FString::Join(Page.Items, TEXT(" / ")),
		Page.Text.IsEmpty() ? TEXT("") : *(TEXT(" | text: ") + Page.Text.Left(200).Replace(TEXT("\n"), TEXT(" "))));
	Show(EScreen::Terminal);
}

bool FCEFrontEnd::TerminalPick(int32 Row)
{
	if (Screen != EScreen::Terminal || TerminalPages.IsEmpty() || !Owner.IsValid()) return false;
	const FCETerminalPage& Page = TerminalPages.Last();
	if (!Page.Text.IsEmpty() || !Page.ItemIds.IsValidIndex(Row)) return false;
	TerminalRow = Row;
	Owner->ServerTerminalChoose(Page.Reference, Page.Root, Page.Terminal, Page.ItemIds[Row]);
	return true;
}

void FCEFrontEnd::TerminalBack()
{
	if (Screen != EScreen::Terminal || TerminalPages.IsEmpty()) return;
	if (!TerminalPages.Last().Text.IsEmpty())
	{
		// Off the text, back to its menu.
		TerminalPages.Last().Text.Reset();
		Show(EScreen::Terminal);
		return;
	}
	TerminalPages.Pop();
	if (TerminalPages.IsEmpty() || !Owner.IsValid())
	{
		Hide();
		return;
	}
	// The page before, as it is now (picking may have changed what shows).
	const FCETerminalPage& Page = TerminalPages.Last();
	TerminalRow = 0;
	Owner->ServerTerminalChoose(Page.Reference, Page.Root, Page.Terminal, -1);
}

bool FCEFrontEnd::TerminalKey(const FKeyEvent& Event)
{
	if (TerminalPages.IsEmpty()) return false;
	const FKey Key = Event.GetKey();
	const FCETerminalPage& Page = TerminalPages.Last();
	if (Key == EKeys::Tab || Key == EKeys::Escape || Key == EKeys::BackSpace)
	{
		TerminalBack();
		return true;
	}
	if (!Page.Text.IsEmpty())
	{
		if (Key == EKeys::Enter || Key == EKeys::E || Key == EKeys::SpaceBar) TerminalBack();
		return true;
	}
	if (Key == EKeys::Up || Key == EKeys::W || Key == EKeys::Down || Key == EKeys::S)
	{
		const int32 Delta = Key == EKeys::Up || Key == EKeys::W ? -1 : 1;
		if (Page.Items.Num()) TerminalRow = (TerminalRow + Delta + Page.Items.Num()) % Page.Items.Num();
		return true;
	}
	if (Key == EKeys::Enter || Key == EKeys::E || Key == EKeys::SpaceBar)
	{
		TerminalPick(TerminalRow);
		return true;
	}
	return true; // the terminal has the keyboard while it's open
}

TSharedRef<SWidget> FCEFrontEnd::BuildTerminal()
{
	const FCETerminalPage Page = TerminalPages.Num() ? TerminalPages.Last() : FCETerminalPage();
	TSharedRef<SVerticalBox> Lines = SNew(SVerticalBox);
	if (!Page.Text.IsEmpty())
	{
		Lines->AddSlot().AutoHeight()[SNew(STextBlock).Text(FText::FromString(Page.Text)).Font(MonoFont(15)).ColorAndOpacity(Phosphor).AutoWrapText(true)];
	}
	else
	{
		if (!Page.Body.IsEmpty())
		{
			Lines->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 18.f)
				[SNew(STextBlock).Text(FText::FromString(Page.Body)).Font(MonoFont(15)).ColorAndOpacity(Phosphor).AutoWrapText(true)];
		}
		for (int32 i = 0; i < Page.Items.Num(); ++i)
		{
			// A line: lit up (the screen's colours swapped) when it's the one picked out; the mouse picks out and clicks.
			auto Lit = [this, i] { return TerminalRow == i; };
			Lines->AddSlot().AutoHeight().Padding(0.f, 2.f)
			[
				SNew(SButton)
				.ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
				.ContentPadding(FMargin(6.f, 2.f))
				.OnHovered_Lambda([this, i] { TerminalRow = i; })
				.OnClicked_Lambda([this, i] { TerminalPick(i); return FReply::Handled(); })
				[
					SNew(SBorder)
					.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
					.BorderBackgroundColor_Lambda([Lit] { return Lit() ? FSlateColor(Phosphor) : FSlateColor(FLinearColor::Transparent); })
					.Padding(FMargin(8.f, 2.f))
					[
						SNew(STextBlock)
						.Text(FText::FromString(TEXT("> ") + Page.Items[i]))
						.Font(MonoFont(15))
						.ColorAndOpacity_Lambda([Lit] { return Lit() ? FSlateColor(FLinearColor(0.f, 0.03f, 0.01f)) : FSlateColor(Phosphor); })
					]
				]
			];
		}
	}
	const FString Hints = Page.Text.IsEmpty() ? TEXT("[Enter] Select     [Tab] Back") : TEXT("[Enter] / [Tab] Back");
	TSharedPtr<SBox> TerminalBox;
	TSharedRef<STerminalInput> Input = SNew(STerminalInput)
		[
			SNew(SBorder)
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.6f))
			.HAlign(HAlign_Center).VAlign(VAlign_Center)
			[
				SAssignNew(TerminalBox, SBox).WidthOverride(960.f).HeightOverride(640.f)
				[
					SNew(SBorder)
					.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
					.BorderBackgroundColor(ScreenColor)
					.Padding(FMargin(40.f, 30.f))
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight()
						[SNew(STextBlock).Text(FText::FromString(Page.Header)).Font(MonoFont(16)).ColorAndOpacity(Phosphor).AutoWrapText(true)]
						+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 10.f, 0.f, 14.f)
						[SNew(SBox).HeightOverride(2.f)[SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(PhosphorDim)]]
						+ SVerticalBox::Slot().FillHeight(1.f)[SNew(SScrollBox) + SScrollBox::Slot()[Lines]]
						+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(0.f, 12.f, 0.f, 0.f)
						[SNew(STextBlock).Text(FText::FromString(Hints)).Font(MonoFont(12)).ColorAndOpacity(PhosphorDim)]
					]
				]
			]
		];
	Input->OnKey = [this](const FKeyEvent& Event) { return TerminalKey(Event); };
	// Baka Fullscreen Pip-Boy's terminal placement (counted from its defaults, which centre the game's terminal).
	if (const FPipLook Look = PipLook(); Look.bBaka && (Look.TerminalScale != 1.f || Look.TerminalOffset != FVector2D::ZeroVector))
	{
		TerminalBox->SetRenderTransformPivot(FVector2D(0.5, 0.5));
		TerminalBox->SetRenderTransform(FSlateRenderTransform(FScale2D(Look.TerminalScale), Look.TerminalOffset * PipLookUnit()));
	}
	return Input;
}
