// SPDX-License-Identifier: MIT
// Terminals, server side: pages built from the TERM record and its conditions, choices run through the scripts.
#include "CEGameMode.h"
#include "CEPlayerController.h"
#include "CETerminal.h"
#include "CommonwealthEngine.h"
#include "CEData/RecordData.h"
#include "CEData/FormDatabase.h"
#include "CEData/TerminalRecords.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "TimerManager.h"

namespace
{
	/** The game's text markup we don't fill in yet (<Alias=...>, <Token...>): left out rather than shown raw. */
	FString CleanTerminalText(FString Text)
	{
		Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		int32 Open = INDEX_NONE;
		while ((Open = Text.Find(TEXT("<"), ESearchCase::CaseSensitive, ESearchDir::FromStart, FMath::Max(0, Open))) != INDEX_NONE)
		{
			const int32 Close = Text.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Open);
			if (Close == INDEX_NONE) break;
			const FString Tag = Text.Mid(Open + 1, Close - Open - 1);
			if (Tag.StartsWith(TEXT("Alias")) || Tag.StartsWith(TEXT("Token")) || Tag.StartsWith(TEXT("Global")) || Tag.StartsWith(TEXT("Relationship")))
			{
				Text.RemoveAt(Open, Close - Open + 1);
			}
			else
			{
				Open = Close + 1;
			}
		}
		return Text.TrimStartAndEnd();
	}
}

bool ACEGameMode::BuildTerminalPage(const FFormKey& Reference, const FFormKey& Root, const FFormKey& Terminal, FCETerminalPage& Out)
{
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	FRecordData Record;
	FTerminalInfo Info;
	if (!Data || !Data->GetDatabase().Read(Terminal, Record, Error) || !CEData::DecodeTerminal(Record, Info))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Terminal %s: %s"), *Terminal.ToString(), Error.IsEmpty() ? TEXT("not a terminal") : *Error);
		return false;
	}
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	auto Holds = [&](const TArray<FCondition>& Conditions) { return !Scripts || Scripts->TerminalConditionsHold(Conditions, Reference); };
	Out = FCETerminalPage();
	Out.Reference = FCEFormRef(Reference);
	Out.Root = FCEFormRef(Root);
	Out.Terminal = FCEFormRef(Terminal);
	Out.Header = CleanTerminalText(Data->GetFieldText(Record, Info.HeaderField));
	TArray<FString> Bodies;
	for (const FTerminalInfo::FBody& Body : Info.Bodies)
	{
		if (!Holds(Body.Conditions)) continue;
		const FString Text = CleanTerminalText(Data->GetFieldText(Record, Body.TextField));
		if (!Text.IsEmpty()) Bodies.Add(Text);
	}
	Out.Body = FString::Join(Bodies, TEXT("\n\n"));
	for (const FTerminalInfo::FItem& Item : Info.Items)
	{
		if (!Holds(Item.Conditions)) continue;
		Out.Items.Add(CleanTerminalText(Data->GetFieldText(Record, Item.TextField)));
		Out.ItemIds.Add(Item.Id);
	}
	return true;
}

void ACEGameMode::OpenTerminal(ACEPlayerController* PC, const FFormKey& Reference, const FFormKey& Terminal)
{
	FCETerminalPage Page;
	if (!PC || !BuildTerminalPage(Reference, Terminal, Terminal, Page)) return;
	Page.Nav = FCETerminalPage::Open;
	UE_LOG(LogCommonwealth, Log, TEXT("Terminal %s on %s: \"%s\", %d lines"), *Terminal.ToString(), *Reference.ToString(), *Page.Header, Page.Items.Num());
	PC->ClientTerminalPage(Page);
}

void ACEGameMode::TerminalRequest(ACEPlayerController* PC, const FFormKey& Reference, const FFormKey& Root, const FFormKey& Terminal, int32 ItemId)
{
	FCETerminalPage Page;
	if (!PC || !BuildTerminalPage(Reference, Root, Terminal, Page)) return;
	Page.Nav = FCETerminalPage::Replace;
	if (ItemId < 0)
	{
		PC->ClientTerminalPage(Page); // back to it, as it is now
		return;
	}
	// Only a line this player could see.
	if (!Page.ItemIds.Contains(ItemId))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Terminal %s: no line %d to pick"), *Terminal.ToString(), ItemId);
		PC->ClientTerminalPage(Page);
		return;
	}
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	FRecordData Record;
	FTerminalInfo Info;
	if (!Data || !Data->GetDatabase().Read(Terminal, Record, Error) || !CEData::DecodeTerminal(Record, Info)) return;
	const FTerminalInfo::FItem* Item = Info.Items.FindByPredicate([ItemId](const FTerminalInfo::FItem& I) { return I.Id == ItemId; });
	if (!Item) return;
	UE_LOG(LogCommonwealth, Log, TEXT("Terminal %s: line %d (type %d) picked"), *Terminal.ToString(), ItemId, Item->Type);
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnTerminalItem(Terminal, ItemId, Reference);
	switch (FTerminalInfo::EItemType(Item->Type))
	{
	case FTerminalInfo::EItemType::Submenu:
		if (!Item->Submenu.IsNull() && BuildTerminalPage(Reference, Root, Item->Submenu, Page)) Page.Nav = FCETerminalPage::Push;
		else BuildTerminalPage(Reference, Root, Terminal, Page);
		break;
	case FTerminalInfo::EItemType::ReturnToTop:
		BuildTerminalPage(Reference, Root, Root, Page);
		Page.Nav = FCETerminalPage::ToTop;
		break;
	case FTerminalInfo::EItemType::DisplayText:
		// The menu as it is after the script ran, with the text over it.
		BuildTerminalPage(Reference, Root, Terminal, Page);
		Page.Nav = FCETerminalPage::Replace;
		Page.Text = CleanTerminalText(Data->GetFieldText(Record, Item->ShowField));
		break;
	default:
		BuildTerminalPage(Reference, Root, Terminal, Page);
		Page.Nav = FCETerminalPage::Replace;
		break;
	}
	PC->ClientTerminalPage(Page);
	// Built again a moment later: the line's script runs over the next frames, and what shows may change with it.
	const FString Text = Page.Text;
	const FFormKey Shown = Page.Terminal.ToKey();
	TWeakObjectPtr<ACEPlayerController> Who = PC;
	FTimerHandle Timer;
	GetWorldTimerManager().SetTimer(Timer, FTimerDelegate::CreateWeakLambda(this, [this, Who, Reference, Root, Shown, Text]
	{
		FCETerminalPage Later;
		if (!Who.IsValid() || !BuildTerminalPage(Reference, Root, Shown, Later)) return;
		Later.Nav = FCETerminalPage::Refresh; // the player is on it already (or moved on: then it's dropped)
		Later.Text = Text;
		Who->ClientTerminalPage(Later);
	}), 0.25f, false);
}
