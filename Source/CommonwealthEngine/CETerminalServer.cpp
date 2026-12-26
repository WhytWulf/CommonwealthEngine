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
#include "CEWorld/CEWorkshopSubsystem.h"
#include "TimerManager.h"
#include "Containers/Ticker.h"

namespace
{
	/** Lines a built terminal adds to its top page: one per machine on its power grid with a control panel of its own. */
	constexpr int32 ReachedLineBase = 0x40000000;
	TArray<TPair<FFormKey, FFormKey>> ReachedPanels(UWorld* World, const FFormKey& Terminal)
	{
		TArray<TPair<FFormKey, FFormKey>> Out;
		UCEWorkshopSubsystem* W = World ? World->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
		if (!W) return Out;
		for (const FFormKey& Thing : W->TerminalReaches(Terminal, FFormKey()))
		{
			const FCEWorkshopItem* Item = W->GetItems().Find(Thing);
			const FFormKey Panel = Item ? W->NativeTerminalOf(Item->Base) : FFormKey();
			if (!Panel.IsNull()) Out.Emplace(Thing, Panel);
		}
		return Out;
	}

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
	if (Scripts) Scripts->ApplyTerminalEdits(Terminal, Info);
	auto Holds = [&](const TArray<FCondition>& Conditions) { return !Scripts || Scripts->TerminalConditionsHold(Conditions, Reference); };
	// Text scripts filled in (AddTextReplacementData: a builder's recipe and its parts; globals), then what's left out.
	auto Text = [&](int32 Field, int32 Kind = -1, int32 Key = 0)
	{
		const FString Read = Field == INDEX_NONE ? FString() : Data->GetFieldText(Record, Field);
		const FString Raw = Scripts && Kind >= 0 ? Scripts->TerminalText(Terminal, Kind, Key, Read) : Read;
		const FString Expanded = Scripts ? Scripts->ExpandQuestText(FFormKey(), Raw) : Raw;
		if (Raw.Contains(TEXT("<"))) UE_LOG(LogCommonwealth, Verbose, TEXT("Terminal %s text: '%s' -> '%s'"), *Terminal.ToString(), *Raw, *Expanded);
		return CleanTerminalText(Expanded);
	};
	Out = FCETerminalPage();
	Out.Reference = FCEFormRef(Reference);
	Out.Root = FCEFormRef(Root);
	Out.Terminal = FCEFormRef(Terminal);
	Out.Header = Text(Info.HeaderField, 0);
	TArray<FString> Bodies;
	for (int32 b = 0; b < Info.Bodies.Num(); ++b)
	{
		const FTerminalInfo::FBody& Body = Info.Bodies[b];
		if (!Holds(Body.Conditions)) continue;
		const FString BodyText = Text(Body.TextField, 1, b);
		if (!BodyText.IsEmpty()) Bodies.Add(BodyText);
	}
	Out.Body = FString::Join(Bodies, TEXT("\n\n"));
	for (const FTerminalInfo::FItem& Item : Info.Items)
	{
		if (!Holds(Item.Conditions)) continue;
		Out.Items.Add(Text(Item.TextField, 2, Item.Id));
		Out.ItemIds.Add(Item.Id);
	}
	// A terminal built on the same grid as machines with panels of their own (Contraptions builders): their panels too.
	if (Terminal == Root)
	{
		const TArray<TPair<FFormKey, FFormKey>> Panels = ReachedPanels(GetWorld(), Reference);
		for (int32 i = 0; i < Panels.Num(); ++i)
		{
			const UCEWorkshopSubsystem* W = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
			const FCEWorkshopItem* Machine = W ? W->GetItems().Find(Panels[i].Key) : nullptr;
			const FString Name = Machine ? Data->GetDisplayName(Machine->Base) : FString();
			Out.Items.Add(TEXT("> ") + (Name.IsEmpty() ? Panels[i].Key.ToString() : Name));
			Out.ItemIds.Add(ReachedLineBase + i);
		}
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
	// A machine's own panel, reached from this terminal (its scripts get this terminal as the one used).
	if (ItemId >= ReachedLineBase && Terminal == Root)
	{
		const TArray<TPair<FFormKey, FFormKey>> Panels = ReachedPanels(GetWorld(), Reference);
		const int32 Index = ItemId - ReachedLineBase;
		if (Panels.IsValidIndex(Index) && BuildTerminalPage(Reference, Root, Panels[Index].Value, Page)) Page.Nav = FCETerminalPage::Push;
		UE_LOG(LogCommonwealth, Log, TEXT("Terminal %s: panel of %s (%s)"), *Terminal.ToString(),
			Panels.IsValidIndex(Index) ? *Panels[Index].Key.ToString() : TEXT("-"), Panels.IsValidIndex(Index) ? *Panels[Index].Value.ToString() : TEXT("-"));
		PC->ClientTerminalPage(Page);
		return;
	}
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	FRecordData Record;
	FTerminalInfo Info;
	if (!Data || !Data->GetDatabase().Read(Terminal, Record, Error) || !CEData::DecodeTerminal(Record, Info)) return;
	if (const UCEScriptSubsystem* S = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) S->ApplyTerminalEdits(Terminal, Info);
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
		{
			const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			const FString Read = Item->ShowField == INDEX_NONE ? FString() : Data->GetFieldText(Record, Item->ShowField);
			const FString Raw = Scripts ? Scripts->TerminalText(Terminal, 3, ItemId, Read) : Read;
			Page.Text = CleanTerminalText(Scripts ? Scripts->ExpandQuestText(FFormKey(), Raw) : Raw);
		}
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
	TWeakObjectPtr<ACEGameMode> Me = this;
	// (A ticker, not a world timer: a terminal pauses the game, and world timers wait out the pause.)
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Me, Who, Reference, Root, Shown, Text](float)
	{
		FCETerminalPage Later;
		if (!Me.IsValid() || !Who.IsValid() || !Me->BuildTerminalPage(Reference, Root, Shown, Later)) return false;
		Later.Nav = FCETerminalPage::Refresh; // the player is on it already (or moved on: then it's dropped)
		Later.Text = Text;
		Who->ClientTerminalPage(Later);
		return false;
	}), 0.25f);
}
