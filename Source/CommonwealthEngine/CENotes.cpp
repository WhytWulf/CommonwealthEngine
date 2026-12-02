// SPDX-License-Identifier: MIT
// Notes and holotapes from the Pip-Boy, the server's side: a holotape's scene or terminal, and Unread Notes
// (UnreadNotes.dll) read/marked states, kept per player in the save.

#include "CECharacter.h"
#include "CEGameMode.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "CEData/RecordData.h"
#include "CEData/FormDatabase.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

void ACECharacter::ServerSetNoteState_Implementation(const FCEFormRef& Item, uint8 State)
{
	const FFormKey Key = Item.ToKey();
	if (Key.IsNull()) return;
	ReadNotes.Remove(Item);
	MarkedNotes.Remove(Item);
	if (State == 1) ReadNotes.Add(Item);
	else if (State == 2) MarkedNotes.Add(Item);
}

void ACECharacter::ServerPlayHolotape_Implementation(const FCEFormRef& Item)
{
	const FFormKey Key = Item.ToKey();
	if (CEWorld::InventoryCount(Inventory, Key) <= 0) return;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData R;
	if (!Data || !Data->GetDatabase().Read(Key, R, Error)) return;
	uint8 Type = 0;
	R.Read(CEData::MakeTag("DNAM"), 0, Type);
	const FFormKey Target = R.GetFormKey(CEData::MakeTag("SNAM"));
	UE_LOG(LogCommonwealth, Log, TEXT("Holotape %s: type %d, %s"), *Key.ToString(), Type, *Target.ToString());
	if (Type == 1)
	{
		// A voice tape: its scene plays (the player's the one it's heard by).
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		if (Scripts && !Target.IsNull() && !Scripts->StartScene(Target, 0, true)) UE_LOG(LogCommonwealth, Log, TEXT("Holotape %s: its scene is already playing"), *Key.ToString());
	}
	else if (Type == 3)
	{
		ACEGameMode* Mode = GetWorld()->GetAuthGameMode<ACEGameMode>();
		if (Mode && !Target.IsNull()) Mode->OpenTerminal(Cast<ACEPlayerController>(GetController()), FFormKey(), Target);
	}
}
