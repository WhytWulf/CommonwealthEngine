// SPDX-License-Identifier: MIT
// Bartering: Actor.ShowBarterMenu trades with a vendor from its vendor faction's chest (FACT VENC). The server works
// out what the vendor sells and buys (VEND list, VENV flags) and the prices (barter GMSTs, Charisma, the Mod Buy /
// Sell Prices perk entry points), and makes the trade; the client shows the game's own Interface/BarterMenu.swf run
// by the ActionScript player, feeding its lists as the game does (entryList, barterCount) and answering its
// BGSCodeObj calls (transferItem, getItemValue, sendXButton to accept, sendYButton to reset, exitMenu).
#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEInterface.h"
#include "CommonwealthEngine.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/PerkRecords.h"
#include "CEData/RecordData.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/GameInstance.h"
#include "EngineUtils.h"
#include "TimerManager.h"

using namespace CEUI::As3;

namespace
{
	const TCHAR* BarterMenuName = TEXT("BarterMenu");
	/** Bottle caps (Caps001). */
	const FFormKey BarterCaps(FName(TEXT("Fallout4.esm")), 0x00000F);
	/** Charisma (the S.P.E.C.I.A.L. values start at 0x2C2). */
	const FFormKey CharismaValue(FName(TEXT("Fallout4.esm")), 0x2C2 + 3);

	FCEBarterItem BarterItem(const FCEFormRef& Item, int32 Count, int32 Price)
	{
		FCEBarterItem Out;
		Out.Item = Item;
		Out.Count = Count;
		Out.Price = Price;
		return Out;
	}

	/** The menu itself (a BarterMenu, which is a ContainerMenu): FilterHolder_mc.Menu_mc on the movie's root. */
	FValue MenuOf(FMoviePlayer& Player)
	{
		FVm& Vm = Player.GetVm();
		return Vm.Get(Vm.Get(Player.GetPath(TEXT("root1")), TEXT("FilterHolder_mc")), TEXT("Menu_mc"));
	}

	TSharedPtr<const FCEGameData> BarterData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** A vendor faction's trading rules. */
	struct FVendor
	{
		FFormKey Chest;
		/** VEND: a form list of keywords (or items); what's in it is what the vendor deals in, or (bNotInList) doesn't. */
		TArray<FFormKey> List;
		bool bHasList = false;
		bool bNotInList = false;
		bool bBuysStolen = false;
		bool bBuysNonStolen = true;
	};

	bool ReadVendor(const FCEGameData& Data, const FFormKey& Faction, FVendor& Out)
	{
		FRecordData R;
		FString Error;
		if (!Data.GetDatabase().Read(Faction, R, Error)) return false;
		Out.Chest = R.GetFormKey(CEData::MakeTag("VENC"));
		// VENV: start hour, end hour (uint16 each), radius (uint32), buys stolen, buy/sell everything not in the
		// list, buys non-stolen (a byte each).
		const TConstArrayView<uint8> V = R.Get(CEData::MakeTag("VENV"));
		if (V.Num() >= 11)
		{
			Out.bBuysStolen = V[8] != 0;
			Out.bNotInList = V[9] != 0;
			Out.bBuysNonStolen = V[10] != 0;
		}
		const FFormKey List = R.GetFormKey(CEData::MakeTag("VEND"));
		FRecordData L;
		if (!List.IsNull() && Data.GetDatabase().Read(List, L, Error))
		{
			Out.bHasList = true;
			for (int32 i = 0; i < L.Count(CEData::MakeTag("LNAM")); ++i)
			{
				const TConstArrayView<uint8> B = L.Get(CEData::MakeTag("LNAM"), i);
				uint32 Id = 0;
				if (B.Num() >= 4) FMemory::Memcpy(&Id, B.GetData(), 4);
				if (Id) Out.List.Add(L.ResolveFormId(Id));
			}
		}
		return !Out.Chest.IsNull();
	}

	/** Whether the vendor deals in an item (sells it to the player or buys it from them). */
	bool Deals(const FVendor& Vendor, const FFormKey& Item, const FItemRecordInfo& Info)
	{
		if (Item == BarterCaps || Info.bNonPlayable || Info.Kind == EItemKind::None || Info.Kind == EItemKind::Key) return false;
		bool bInList = Vendor.List.Contains(Item);
		for (const FFormKey& K : Info.Keywords) bInList = bInList || Vendor.List.Contains(K);
		if (!Vendor.bHasList) return Vendor.bNotInList;
		return Vendor.bNotInList ? !bInList : bInList;
	}

	/** The inventory filter flags the menu's categories use (weapons, apparel, aid, misc...). */
	uint32 FilterFlag(EItemKind Kind)
	{
		switch (Kind)
		{
		case EItemKind::Weapon: return 1u << 1;
		case EItemKind::Apparel: return 1u << 2;
		case EItemKind::Aid: return 1u << 3;
		case EItemKind::Note: case EItemKind::Book: return 1u << 7;
		case EItemKind::Junk: return 1u << 10;
		case EItemKind::Ammo: return 1u << 12;
		default: return 1u << 9;
		}
	}
}

// ------------------------------------------------------------------------------------------------ server

namespace
{
	/**
	 * What the player pays for (bBuying) or gets for one of an item: its value scaled by the barter factor, which goes
	 * from fBarterMax at no Charisma to fBarterMin at 10, then by the perk entry points (Mod Buy Prices / Mod Sell Prices,
	 * tabs: the item and the vendor). Buying never comes under fBarterBuyMax times the value, selling never over
	 * fBarterSellMax times it, and never over the buying price.
	 */
	int32 PriceFor(const ACECharacter& Player, const UCEScriptSubsystem& Scripts, const FFormKey& Vendor, const FFormKey& Item, int32 Value, bool bBuying)
	{
		if (Value <= 0) return 0;
		const float Max = Scripts.GetGameSettingFloat(TEXT("fBarterMax"), 3.5f);
		const float Min = Scripts.GetGameSettingFloat(TEXT("fBarterMin"), 2.0f);
		const float BuyFloor = Scripts.GetGameSettingFloat(TEXT("fBarterBuyMax"), 1.2f);
		const float SellCeiling = Scripts.GetGameSettingFloat(TEXT("fBarterSellMax"), 0.8f);
		const float Charisma = FMath::Clamp(Player.CombatValue(CharismaValue), 0.f, 10.f);
		const float Factor = FMath::Max(Max - (Max - Min) * Charisma / 10.f, 1.f);
		const FFormKey Tabs[] = { Item, Vendor };
		const float BuyMult = Player.ApplyPerks(uint8(EPerkEntryPoint::ModBuyPrices), 1.f, Tabs);
		const float Buy = FMath::Max(float(Value) * Factor * BuyMult, float(Value) * BuyFloor);
		if (bBuying) return FMath::Max(1, FMath::RoundToInt(Buy));
		const float SellMult = Player.ApplyPerks(uint8(EPerkEntryPoint::ModSellPrices), 1.f, Tabs);
		const float Sell = FMath::Min3(float(Value) / Factor * SellMult, float(Value) * SellCeiling, Buy);
		return FMath::Max(0, FMath::RoundToInt(Sell));
	}

	/** The same through a plugin's deal (its price multipliers; selling never pays more than buying costs). */
	int32 DealPrice(const ACECharacter& Player, const UCEScriptSubsystem& Scripts, const FFormKey& Vendor, const FCEBarterDeal* Deal, const FFormKey& Item, int32 Value, bool bBuying)
	{
		const int32 Price = PriceFor(Player, Scripts, Vendor, Item, Value, bBuying);
		if (!Deal) return Price;
		if (bBuying) return FMath::Max(1, FMath::RoundToInt(float(Price) * Deal->BuyMult));
		const int32 Buy = FMath::Max(1, FMath::RoundToInt(float(PriceFor(Player, Scripts, Vendor, Item, Value, true)) * Deal->BuyMult));
		return FMath::Min(Buy, FMath::Max(0, FMath::RoundToInt(float(Price) * Deal->SellMult)));
	}
}

bool ACEPlayerController::StartBarter(const FFormKey& Vendor, const FFormKey& Faction)
{
	const TSharedPtr<const FCEGameData> Data = BarterData(*this);
	FVendor Rules;
	if (!HasAuthority() || !Data || !GetPawn() || !ReadVendor(*Data, Faction, Rules)) return false;
	BarterVendor = Vendor;
	BarterFaction = Faction;
	BarterChest = Rules.Chest;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) BarterDealInUse = Scripts->BarterDealFor(Vendor);
	++BarterSession;
	UE_LOG(LogCommonwealth, Log, TEXT("Barter: %s trades with %s (faction %s, chest %s)"), *GetName(), *Vendor.ToString(), *Faction.ToString(), *Rules.Chest.ToString());
	SendBarter();
	return true;
}

void ACEPlayerController::SendBarter()
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = BarterData(*this);
	FVendor Rules;
	if (!Me || !Scripts || !Data || BarterChest.IsNull() || !ReadVendor(*Data, BarterFaction, Rules)) return;
	TArray<FCEBarterItem> Stock, Sell;
	int32 VendorCaps = 0;
	for (const FCEInventoryItem& Entry : Scripts->GetReferenceItems(BarterChest))
	{
		const FFormKey Key = Entry.Item.ToKey();
		if (Entry.Count <= 0) continue;
		if (Key == BarterCaps) { VendorCaps += Entry.Count; continue; }
		FItemRecordInfo Info;
		if (!CEWorld::ReadItem(*Data, Key, Info) || Info.bNonPlayable) continue;
		Stock.Add(BarterItem(Entry.Item, Entry.Count, DealPrice(*Me, *Scripts, BarterVendor, BarterDealInUse.Get(), Key, Info.Value, true)));
	}
	for (const FCEInventoryItem& Entry : Me->GetInventory())
	{
		const FFormKey Key = Entry.Item.ToKey();
		FItemRecordInfo Info;
		if (Entry.Count <= 0 || (BarterDealInUse && BarterDealInUse->bNoSelling) || !CEWorld::ReadItem(*Data, Key, Info) || !Deals(Rules, Key, Info)) continue;
		Sell.Add(BarterItem(Entry.Item, Entry.Count, DealPrice(*Me, *Scripts, BarterVendor, BarterDealInUse.Get(), Key, Info.Value, false)));
	}
	// Its name: its base's (a placed reference's own name would be its editor id).
	FString Name = BarterDealInUse ? BarterDealInUse->Name : FString();
	if (Name.IsEmpty())
	{
		FRecordData R;
		FString Error;
		if (Data->GetDatabase().Read(BarterVendor, R, Error)) Name = Data->GetDisplayName(R.GetFormKey(CEData::MakeTag("NAME")));
		if (Name.IsEmpty()) Name = Data->GetDisplayName(BarterVendor);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Barter: %s sells %d kinds of things, buys %d of the player's, has %d caps"), *Name, Stock.Num(), Sell.Num(), VendorCaps);
	ClientShowBarter(BarterSession, Name, Stock, Sell, VendorCaps);
}

void ACEPlayerController::ServerBarterTrade_Implementation(int32 Session, const TArray<FCEBarterItem>& Buy, const TArray<FCEBarterItem>& Sell)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = BarterData(*this);
	FVendor Rules;
	if (!Me || !Scripts || !Data || Session != BarterSession || BarterChest.IsNull() || !ReadVendor(*Data, BarterFaction, Rules)) return;
	// Everything checked first (the vendor has it, the player has it and the vendor buys it), priced again here.
	const TArray<FCEInventoryItem> ChestItems = Scripts->GetReferenceItems(BarterChest);
	auto ChestCount = [&ChestItems](const FFormKey& Item) { return CEWorld::InventoryCount(ChestItems, Item); };
	int64 Delta = 0; // caps to the player
	int64 Earned = 0;
	for (const FCEBarterItem& B : Buy)
	{
		FItemRecordInfo Info;
		const FFormKey Key = B.Item.ToKey();
		if (B.Count <= 0 || Key == BarterCaps || ChestCount(Key) < B.Count || !CEWorld::ReadItem(*Data, Key, Info)) return;
		Delta -= int64(DealPrice(*Me, *Scripts, BarterVendor, BarterDealInUse.Get(), Key, Info.Value, true)) * B.Count;
	}
	for (const FCEBarterItem& S : Sell)
	{
		FItemRecordInfo Info;
		const FFormKey Key = S.Item.ToKey();
		if (S.Count <= 0 || (BarterDealInUse && BarterDealInUse->bNoSelling) || CEWorld::InventoryCount(Me->GetInventory(), Key) < S.Count || !CEWorld::ReadItem(*Data, Key, Info) || !Deals(Rules, Key, Info)) return;
		const int64 Got = int64(DealPrice(*Me, *Scripts, BarterVendor, BarterDealInUse.Get(), Key, Info.Value, false)) * S.Count;
		Delta += Got;
		Earned += Got;
	}
	const int32 PlayerCaps = CEWorld::InventoryCount(Me->GetInventory(), BarterCaps);
	const int32 VendorCaps = ChestCount(BarterCaps);
	if ((Delta > 0 && VendorCaps < Delta) || (Delta < 0 && PlayerCaps < -Delta))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Barter: %s's trade refused (%lld caps; player %d, vendor %d)"), *GetName(), Delta, PlayerCaps, VendorCaps);
		SendBarter();
		return;
	}
	for (const FCEBarterItem& S : Sell)
	{
		const FFormKey Key = S.Item.ToKey();
		const int32 Moved = Me->RemoveItem(Key, S.Count);
		if (Moved > 0) Scripts->ChangeReferenceItem(BarterChest, Key, Moved);
	}
	for (const FCEBarterItem& B : Buy)
	{
		const FFormKey Key = B.Item.ToKey();
		// (ChangeReferenceItem answers how many moved, either way.)
		const int32 Moved = Scripts->ChangeReferenceItem(BarterChest, Key, -B.Count);
		if (Moved <= 0) continue;
		// (A deal may deliver it elsewhere: a shop terminal's paid-items box.)
		if (BarterDealInUse && !BarterDealInUse->DeliverTo.IsNull()) Scripts->ChangeReferenceItem(BarterDealInUse->DeliverTo, Key, Moved);
		else { Me->AddItem(Key, Moved); NoteAcquired(Key); }
	}
	if (Delta > 0)
	{
		Scripts->ChangeReferenceItem(BarterChest, BarterCaps, -int32(Delta));
		Me->AddItem(BarterCaps, int32(Delta));
	}
	else if (Delta < 0)
	{
		Me->RemoveItem(BarterCaps, int32(-Delta));
		Scripts->ChangeReferenceItem(BarterChest, BarterCaps, int32(-Delta));
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Barter: %s bought %d and sold %d kinds of things, %+lld caps"), *GetName(), Buy.Num(), Sell.Num(), Delta);
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->PlayEditorId(Delta >= 0 ? TEXT("UIBarterSell") : TEXT("UIBarterBuy"));
	if (BarterDealInUse && BarterDealInUse->OnTrade) BarterDealInUse->OnTrade(Earned - Delta, Earned);
	for (const auto& Told : Scripts->OnBarterTraded) if (Told.Value) Told.Value(BarterVendor, BarterFaction);
	SendBarter();
}

void ACEPlayerController::ServerEndBarter_Implementation(int32 Session)
{
	if (Session != BarterSession || BarterChest.IsNull()) return;
	BarterVendor = BarterFaction = BarterChest = FFormKey();
	const TSharedPtr<FCEBarterDeal> Deal = MoveTemp(BarterDealInUse);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (Scripts) Scripts->OnMenuOpenClose(BarterMenuName, false);
	if (Deal)
	{
		if (Scripts && Scripts->BarterDeal == Deal) Scripts->BarterDeal.Reset();
		if (Deal->OnClose) Deal->OnClose();
	}
}

void ACEPlayerController::barter(const FString& Reference)
{
	if (!HasAuthority()) return;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = BarterData(*this);
	FFormKey Key = CEData::ParseFormKey(Reference);
	if (Key.IsNull() && Data) Key = Data->GetDatabase().FindByEditorId(CEData::MakeTag("ACHR"), Reference);
	const FFormKey Faction = Scripts ? Scripts->GetVendorFaction(Key) : FFormKey();
	if (Faction.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("barter: %s isn't in a vendor faction"), *Reference); return; }
	if (StartBarter(Key, Faction)) Scripts->OnMenuOpenClose(BarterMenuName, true);
}

// ------------------------------------------------------------------------------------------------ client: the menu

void ACEPlayerController::ClientShowBarter_Implementation(int32 Session, const FString& VendorName, const TArray<FCEBarterItem>& VendorItems, const TArray<FCEBarterItem>& SellPrices, int32 VendorCaps)
{
	if (Session == 0) { CloseBarterMenu(false); return; }
	const bool bNew = Session != ShownBarterSession;
	ShownBarterSession = Session;
	BarterVendorName = VendorName;
	BarterStock = VendorItems;
	BarterSellPrices.Reset();
	for (const FCEBarterItem& S : SellPrices) BarterSellPrices.Add(S.Item.ToKey(), S.Price);
	BarterVendorCaps = VendorCaps;
	// A new trade, or the last one made: nothing offered.
	BarterBuying.Reset();
	BarterSelling.Reset();
	if (bNew || !CustomMenus || !CustomMenus->IsOpen(BarterMenuName)) OpenBarterMenu();
	else RefreshBarterMenu();
}

void ACEPlayerController::OpenBarterMenu()
{
	if (!CustomMenus) return;
	if (!CustomMenus->IsOpen(BarterMenuName) && !CustomMenus->Open(BarterMenuName, BarterMenuName, 0x04 | 0x08, 6))
	{
		ServerEndBarter(ShownBarterSession);
		return;
	}
	FMoviePlayer* P = CustomMenus->GetPlayer(BarterMenuName);
	if (!P) return;
	FVm& Vm = P->GetVm();
	const FValue Root = MenuOf(*P);
	FValue Code = Vm.Get(Root, TEXT("BGSCodeObj"));
	if (!Code.IsObject())
	{
		Code = FValue::Object(Vm.NewObject());
		Vm.Set(Root, TEXT("BGSCodeObj"), Code);
	}
	const TWeakObjectPtr<ACEPlayerController> Weak(this);
	auto Method = [&Vm, &Code](const TCHAR* Name, FNative Native) { Vm.Set(Code, Name, FValue::Object(Vm.NewNative(Name, MoveTemp(Native)))); };
	auto Arg = [](TArrayView<const FValue> Args, int32 i) { return Args.IsValidIndex(i) ? Args[i] : FValue::Undefined(); };
	// (What the menu asks for while the script runs is done after it: the lists are rebuilt from outside the script.)
	auto Soon = [Weak](TFunction<void(ACEPlayerController&)> Work)
	{
		if (!Weak.IsValid()) return;
		Weak->GetWorld()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(Weak.Get(), [Weak, Work = MoveTemp(Work)]() { if (Weak.IsValid()) Work(*Weak); }));
	};
	Method(TEXT("transferItem"), [Soon, Arg](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		const int32 Index = V.ToInt(Arg(Args, 0)), Count = V.ToInt(Arg(Args, 1));
		const bool bFromVendor = V.ToBoolean(Arg(Args, 2));
		Soon([Index, Count, bFromVendor](ACEPlayerController& PC) { PC.BarterTransfer(Index, Count, bFromVendor); });
		return FValue::Undefined();
	});
	Method(TEXT("getItemValue"), [Weak, Arg](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (!Weak.IsValid()) return FValue::Number(0);
		const int32 Index = V.ToInt(Arg(Args, 0));
		const bool bFromVendor = V.ToBoolean(Arg(Args, 1));
		const TArray<FFormKey>& Rows = bFromVendor ? Weak->BarterVendorRows : Weak->BarterPlayerRows;
		if (!Rows.IsValidIndex(Index)) return FValue::Number(0);
		// From the vendor's list it's bought, unless it's the player's own thing going back.
		const FFormKey Item = Rows[Index];
		const bool bBuying = bFromVendor ? !Weak->BarterSelling.Contains(Item) : Weak->BarterBuying.Contains(Item);
		return FValue::Number(Weak->BarterPrice(Item, bBuying));
	});
	Method(TEXT("sendXButton"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.BarterAccept(); }); return FValue::Undefined(); });
	Method(TEXT("sendYButton"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.BarterReset(); }); return FValue::Undefined(); });
	Method(TEXT("exitMenu"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.CloseBarterMenu(true); }); return FValue::Undefined(); });
	Method(TEXT("PlaySound"), [Weak, Arg](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (UCEAudioSubsystem* Audio = Weak.IsValid() ? UCEAudioSubsystem::Get(Weak.Get()) : nullptr) Audio->PlayEditorId(V.ToString(Arg(Args, 0)));
		return FValue::Undefined();
	});
	// The lists are made during the intro: filled again once it's over.
	Method(TEXT("onIntroAnimComplete"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.RefreshBarterMenu(); }); return FValue::Undefined(); });
	for (const TCHAR* Quiet : { TEXT("show3D"), TEXT("inspectItem"), TEXT("sortItems"), TEXT("updateSortButtonLabel"),
		TEXT("updateItemPickpocketInfo"), TEXT("takeAllItems"), TEXT("confirmInvest"), TEXT("toggleSelectedItemEquipped") })
	{
		Method(Quiet, [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Undefined(); });
	}
	for (const TCHAR* No : { TEXT("getSelectedItemEquippable"), TEXT("getSelectedItemEquipped") })
	{
		Method(No, [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(false); });
	}
	// Keys the game handles itself (the hint bar only shows them): accept, reset, the lists, leaving.
	CustomMenus->SetKeyHook(BarterMenuName, [Weak](const FKey& Key)
	{
		ACEPlayerController* PC = Weak.Get();
		FMoviePlayer* Player = PC && PC->CustomMenus ? PC->CustomMenus->GetPlayer(BarterMenuName) : nullptr;
		if (!Player) return false;
		if (Key == EKeys::Tab || Key == EKeys::Escape) { PC->CloseBarterMenu(true); return true; }
		if (Key == EKeys::R) { PC->BarterAccept(); return true; }
		if (Key == EKeys::T) { PC->BarterReset(); return true; }
		if (Key == EKeys::E) { Player->KeyDown(13, 13, false, false, false); Player->KeyUp(13, 13, false, false, false); return true; }
		if (Key == EKeys::A || Key == EKeys::Left || Key == EKeys::D || Key == EKeys::Right)
		{
			FVm& V = Player->GetVm();
			const FValue Event = FValue::String(Key == EKeys::A || Key == EKeys::Left ? TEXT("LTrigger") : TEXT("RTrigger"));
			const FValue Args[] = { Event, FValue::Bool(false) };
			V.CallMethod(MenuOf(*Player), TEXT("ProcessUserEvent"), Args, true);
			V.ReportError(TEXT("barter keys"));
			return true;
		}
		return false;
	});
	CustomMenus->SetOnClose(BarterMenuName, [Weak]()
	{
		if (!Weak.IsValid() || Weak->ShownBarterSession == 0) return;
		Weak->ServerEndBarter(Weak->ShownBarterSession);
		Weak->ShownBarterSession = 0;
	});
	RefreshBarterMenu();
}

int32 ACEPlayerController::BarterPrice(const FFormKey& Item, bool bBuying) const
{
	if (bBuying)
	{
		const FCEBarterItem* S = BarterStock.FindByPredicate([&Item](const FCEBarterItem& B) { return B.Item.ToKey() == Item; });
		return S ? S->Price : 0;
	}
	const int32* Price = BarterSellPrices.Find(Item);
	return Price ? *Price : 0;
}

int32 ACEPlayerController::BarterDelta() const
{
	int32 Delta = 0;
	for (const TPair<FFormKey, int32>& S : BarterSelling) Delta += BarterPrice(S.Key, false) * S.Value;
	for (const TPair<FFormKey, int32>& B : BarterBuying) Delta -= BarterPrice(B.Key, true) * B.Value;
	return Delta;
}

void ACEPlayerController::RefreshBarterMenu()
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(BarterMenuName) : nullptr;
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = BarterData(*this);
	if (!P || !Me || !Data) return;
	FVm& Vm = P->GetVm();
	const FValue Root = MenuOf(*P);

	// Each side's rows by name: what it has, and what's coming over to it (barterCount below 0 shows as incoming).
	struct FRow { FFormKey Item; FString Name; int32 Count = 0; int32 Barter = 0; bool bEquipped = false; FItemRecordInfo Info; };
	auto Name = [&Data](const FFormKey& Key) { FString N = Data->GetDisplayName(Key); return N.IsEmpty() ? Key.ToString() : N; };
	TArray<FRow> PlayerRows, VendorRows;
	for (const FCEInventoryItem& Entry : Me->GetInventory())
	{
		const FFormKey Key = Entry.Item.ToKey();
		if (Entry.Count <= 0 || !BarterSellPrices.Contains(Key)) continue;
		FRow& R = PlayerRows.AddDefaulted_GetRef();
		R.Item = Key;
		R.Count = Entry.Count;
		R.bEquipped = Me->IsEquipped(Key);
	}
	for (const FCEBarterItem& S : BarterStock)
	{
		FRow& R = VendorRows.AddDefaulted_GetRef();
		R.Item = S.Item.ToKey();
		R.Count = S.Count;
	}
	auto Offer = [](TArray<FRow>& Rows, const TMap<FFormKey, int32>& Going, const TMap<FFormKey, int32>& Coming)
	{
		for (const TPair<FFormKey, int32>& G : Going) if (FRow* R = Rows.FindByPredicate([&G](const FRow& X) { return X.Item == G.Key; })) R->Barter += G.Value;
		for (const TPair<FFormKey, int32>& C : Coming)
		{
			FRow* R = Rows.FindByPredicate([&C](const FRow& X) { return X.Item == C.Key; });
			if (!R) { R = &Rows.AddDefaulted_GetRef(); R->Item = C.Key; }
			R->Barter -= C.Value;
		}
	};
	Offer(PlayerRows, BarterSelling, BarterBuying);
	Offer(VendorRows, BarterBuying, BarterSelling);
	for (TArray<FRow>* Rows : { &PlayerRows, &VendorRows })
	{
		for (FRow& R : *Rows) { R.Name = Name(R.Item); CEWorld::ReadItem(*Data, R.Item, R.Info); }
		Rows->Sort([](const FRow& A, const FRow& B) { return A.Name < B.Name; });
	}

	auto Entries = [&](const TArray<FRow>& Rows, bool bVendor, TArray<FFormKey>& Order)
	{
		Order.Reset();
		TArray<FValue> Items;
		for (const FRow& R : Rows)
		{
			Order.Add(R.Item);
			const FValue E = FValue::Object(Vm.NewObject());
			Vm.Set(E, TEXT("text"), FValue::String(R.Name));
			Vm.Set(E, TEXT("count"), FValue::Number(R.Count));
			Vm.Set(E, TEXT("barterCount"), FValue::Number(R.Barter));
			Vm.Set(E, TEXT("equipState"), FValue::Number(R.bEquipped ? 1 : 0));
			Vm.Set(E, TEXT("filterFlag"), FValue::Number(double(FilterFlag(R.Info.Kind))));
			Vm.Set(E, TEXT("favorite"), FValue::Bool(false));
			Vm.Set(E, TEXT("taggedForSearch"), FValue::Bool(false));
			// The star: a legendary mod on it (the player's mods on theirs; the vendor's stock as it comes).
			Vm.Set(E, TEXT("isLegendary"), FValue::Bool(CEInterface::IsLegendary(Data, R.Item, bVendor ? TArray<FFormKey>() : Me->ItemModsOf(R.Item))));
			Vm.Set(E, TEXT("inContainer"), FValue::Bool(bVendor));
			Vm.Set(E, TEXT("bestInClass"), FValue::Bool(false));
			Vm.Set(E, TEXT("handle"), FValue::Number(Order.Num()));
			const FValue Stack[] = { FValue::Number(0) };
			Vm.Set(E, TEXT("stackArray"), FValue::Object(Vm.NewArray(Stack)));
			// The item card: its numbers and (as the game does here) the price it trades at.
			TArray<FValue> Card;
			auto CardRow = [&Vm, &Card](const TCHAR* Label, double Value)
			{
				const FValue C = FValue::Object(Vm.NewObject());
				Vm.Set(C, TEXT("text"), FValue::String(Label));
				Vm.Set(C, TEXT("value"), FValue::Number(Value));
				Vm.Set(C, TEXT("difference"), FValue::Number(0));
				Card.Add(C);
			};
			if (R.Info.Kind == EItemKind::Weapon) CardRow(TEXT("$dmg"), R.Info.Damage);
			if (R.Info.Kind == EItemKind::Apparel) CardRow(TEXT("$dr"), R.Info.ArmorRating);
			CardRow(TEXT("$wt"), FMath::RoundToDouble(R.Info.Weight * 10.0) / 10.0);
			const bool bBuying = bVendor ? !BarterSelling.Contains(R.Item) : BarterBuying.Contains(R.Item);
			CardRow(TEXT("$val"), BarterPrice(R.Item, bBuying));
			Vm.Set(E, TEXT("ItemCardInfoList"), FValue::Object(Vm.NewArray(Card)));
			Items.Add(E);
		}
		return FValue::Object(Vm.NewArray(Items));
	};
	const FValue PlayerList = Vm.Get(Vm.Get(Root, TEXT("PlayerInventory_mc")), TEXT("PlayerList_mc"));
	const FValue VendorList = Vm.Get(Root, TEXT("ContainerList_mc"));
	Vm.Set(PlayerList, TEXT("entryList"), Entries(PlayerRows, false, BarterPlayerRows));
	Vm.Set(VendorList, TEXT("entryList"), Entries(VendorRows, true, BarterVendorRows));
	Vm.ReportError(TEXT("barter lists"));

	const int32 Delta = BarterDelta();
	const int32 PlayerCaps = CEWorld::InventoryCount(Me->GetInventory(), BarterCaps);
	const float Weight = Me->GetCarriedWeight();
	auto Call = [&Vm, &Root](const TCHAR* Function, TArrayView<const FValue> Args)
	{
		Vm.CallMethod(Root, Function, Args, true);
		Vm.ReportError(Function);
	};
	const FValue Info[] = { FValue::String(BarterVendorName), FValue::Number(0) };
	Call(TEXT("SetContainerInfo"), Info);
	const FValue PlayerSide[] = { FValue::Bool(false), FValue::Number(FMath::RoundToInt(Weight)), FValue::Number(FMath::RoundToInt(Me->GetCarryCapacity())), FValue::Number(PlayerCaps), FValue::Number(Delta) };
	Call(TEXT("UpdateEncumbranceAndCaps"), PlayerSide);
	const FValue VendorSide[] = { FValue::Bool(true), FValue::Number(0), FValue::Number(0), FValue::Number(BarterVendorCaps), FValue::Number(-Delta) };
	Call(TEXT("UpdateEncumbranceAndCaps"), VendorSide);
	const bool bOffered = BarterBuying.Num() || BarterSelling.Num();
	const FValue Transfer[] = { FValue::Number(Delta), FValue::Number(BarterVendorCaps), FValue::Number(PlayerCaps), FValue::Bool(bOffered) };
	Call(TEXT("UpdateTransferCaps"), Transfer);
	// (ContainerMenu.InvalidateLists isn't public: the lists are redrawn themselves, then the hints and item card.)
	for (const FValue& List : { PlayerList, VendorList })
	{
		Vm.CallMethod(List, TEXT("InvalidateData"), {});
		Vm.ReportError(TEXT("barter list redraw"));
	}
	Call(TEXT("UpdateButtonHints"), {});
	// The headers: whose list is whose (the menu's own UpdateHeaderText doesn't reach them here).
	Vm.Set(Vm.Get(Vm.Get(Root, TEXT("ContainerInventory_mc")), TEXT("ContainerListHeader")), TEXT("headerText"), FValue::String(BarterVendorName.ToUpper()));
	Vm.Set(Vm.Get(Vm.Get(Root, TEXT("PlayerInventory_mc")), TEXT("PlayerListHeader")), TEXT("headerText"), FValue::String(TEXT("$INVENTORYMine")));
	Vm.ReportError(TEXT("barter headers"));
	UE_LOG(LogCommonwealth, Verbose, TEXT("Barter menu: headers '%s' / '%s'"),
		*Vm.ToString(Vm.Get(Vm.Get(Vm.Get(Vm.Get(Root, TEXT("ContainerInventory_mc")), TEXT("ContainerListHeader")), TEXT("textField")), TEXT("text"))),
		*Vm.ToString(Vm.Get(Vm.Get(Vm.Get(Vm.Get(Root, TEXT("PlayerInventory_mc")), TEXT("PlayerListHeader")), TEXT("textField")), TEXT("text"))));
	{
		// (ce.Debug: what the lists hold and show.)
		auto Describe = [&Vm](const FValue& List)
		{
			const FValue Entries = Vm.Get(List, TEXT("entryList"));
			const FValue First = Vm.Get(Entries, TEXT("0"));
			const FValue Zero[] = { FValue::Number(0) };
			const FValue Clip = Vm.CallMethod(List, TEXT("GetClipByIndex"), Zero, true);
			const FString ClipText = Vm.ToString(Vm.Get(Vm.Get(Clip, TEXT("textField")), TEXT("text")));
			return FString::Printf(TEXT("row 0 shows '%s', %s entries, shown %s, first %s (count %s barter %s), filter %s"), *ClipText, *Vm.ToString(Vm.Get(Entries, TEXT("length"))),
				*Vm.ToString(Vm.Get(List, TEXT("numListItems"))), *Vm.ToString(Vm.Get(First, TEXT("text"))), *Vm.ToString(Vm.Get(First, TEXT("count"))),
				*Vm.ToString(Vm.Get(First, TEXT("barterCount"))), *Vm.ToString(Vm.Get(Vm.Get(List, TEXT("filterer")), TEXT("itemFilter"))));
		};
		UE_LOG(LogCommonwealth, Verbose, TEXT("Barter menu: player list %s; vendor list %s"), *Describe(PlayerList), *Describe(VendorList));
		Vm.ReportError(TEXT("barter lists"));
	}
}

void ACEPlayerController::BarterTransfer(int32 Index, int32 Count, bool bFromVendor)
{
	const TArray<FFormKey>& Rows = bFromVendor ? BarterVendorRows : BarterPlayerRows;
	if (!Rows.IsValidIndex(Index) || Count <= 0) return;
	const FFormKey Item = Rows[Index];
	// Off a list: first what came over from the other side goes back, then its own things are offered.
	TMap<FFormKey, int32>& Returning = bFromVendor ? BarterSelling : BarterBuying;
	TMap<FFormKey, int32>& Offering = bFromVendor ? BarterBuying : BarterSelling;
	if (int32* Back = Returning.Find(Item))
	{
		const int32 N = FMath::Min(*Back, Count);
		*Back -= N;
		Count -= N;
		if (*Back <= 0) Returning.Remove(Item);
	}
	if (Count > 0)
	{
		int32 Have = 0;
		if (bFromVendor)
		{
			const FCEBarterItem* S = BarterStock.FindByPredicate([&Item](const FCEBarterItem& B) { return B.Item.ToKey() == Item; });
			Have = S ? S->Count : 0;
		}
		else if (const ACECharacter* Me = Cast<ACECharacter>(GetPawn())) Have = CEWorld::InventoryCount(Me->GetInventory(), Item);
		int32& Offered = Offering.FindOrAdd(Item);
		Offered = FMath::Min(Offered + Count, Have);
		if (Offered <= 0) Offering.Remove(Item);
	}
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->PlayEditorId(TEXT("UIMenuOK"));
	RefreshBarterMenu();
}

void ACEPlayerController::BarterAccept()
{
	if (ShownBarterSession == 0 || (BarterBuying.IsEmpty() && BarterSelling.IsEmpty())) return;
	const int32 Delta = BarterDelta();
	const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const int32 PlayerCaps = Me ? CEWorld::InventoryCount(Me->GetInventory(), BarterCaps) : 0;
	if ((Delta > 0 && BarterVendorCaps < Delta) || (Delta < 0 && PlayerCaps < -Delta))
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->PlayEditorId(TEXT("UIMenuCancel"));
		return;
	}
	TArray<FCEBarterItem> Buy, Sell;
	for (const TPair<FFormKey, int32>& B : BarterBuying) Buy.Add(BarterItem(FCEFormRef(B.Key), B.Value, BarterPrice(B.Key, true)));
	for (const TPair<FFormKey, int32>& S : BarterSelling) Sell.Add(BarterItem(FCEFormRef(S.Key), S.Value, BarterPrice(S.Key, false)));
	ServerBarterTrade(ShownBarterSession, Buy, Sell);
}

void ACEPlayerController::BarterReset()
{
	if (BarterBuying.IsEmpty() && BarterSelling.IsEmpty()) return;
	BarterBuying.Reset();
	BarterSelling.Reset();
	RefreshBarterMenu();
}

void ACEPlayerController::CloseBarterMenu(bool bTellServer)
{
	const int32 Session = ShownBarterSession;
	ShownBarterSession = 0;
	BarterBuying.Reset();
	BarterSelling.Reset();
	if (CustomMenus) CustomMenus->Close(BarterMenuName);
	if (bTellServer && Session) ServerEndBarter(Session);
}

void ACEPlayerController::barterkey(const FString& Action, int32 Side, int32 Index, int32 Count)
{
	if (Action.Equals(TEXT("move"), ESearchCase::IgnoreCase)) BarterTransfer(Index, Count, Side == 1);
	else if (Action.Equals(TEXT("accept"), ESearchCase::IgnoreCase)) BarterAccept();
	else if (Action.Equals(TEXT("reset"), ESearchCase::IgnoreCase)) BarterReset();
	else if (Action.Equals(TEXT("close"), ESearchCase::IgnoreCase)) CloseBarterMenu(true);
	UE_LOG(LogCommonwealth, Log, TEXT("barterkey %s: buying %d, selling %d kinds, %+d caps"), *Action, BarterBuying.Num(), BarterSelling.Num(), BarterDelta());
}
