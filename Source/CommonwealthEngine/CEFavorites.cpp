// SPDX-License-Identifier: MIT
// Favourites: twelve slots of things carried (weapons, apparel, aid), marked from the Pip-Boy (F; or a number key on
// the item), used by the quick keys 1-9, 0, -, = in play, and shown by the game's own Interface/FavoritesMenu.swf
// on F (its favInfoArray: text, count, ammoText, ammoCount, FavIconType; its BGSCodeObj calls: useQuickkey,
// closeMenu, PlaySound). ToggleEquip (ToggleEquip.dll): a quick key on what's already worn or drawn takes it off.

#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/Console.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "TimerManager.h"

using namespace CEUI::As3;

namespace
{
	const FString FavoritesMenuName(TEXT("FavoritesMenu"));

	/** The quick keys in slot order (as the menu labels them: 1-9, 0, -, =). */
	const FKey& QuickKeyOf(int32 Slot)
	{
		static const FKey Keys[ACECharacter::FavoriteSlots] = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six,
			EKeys::Seven, EKeys::Eight, EKeys::Nine, EKeys::Zero, EKeys::Hyphen, EKeys::Equals };
		return Keys[FMath::Clamp(Slot, 0, ACECharacter::FavoriteSlots - 1)];
	}

	int32 SlotOfKey(const FKey& Key)
	{
		for (int32 i = 0; i < ACECharacter::FavoriteSlots; ++i) if (QuickKeyOf(i) == Key) return i;
		return INDEX_NONE;
	}

	TSharedPtr<const FCEGameData> FavoritesData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	int32 CarriedCount(const ACECharacter& Body, const FFormKey& Item)
	{
		int32 Count = 0;
		for (const FCEInventoryItem& I : Body.GetInventory()) if (I.Item.ToKey() == Item) Count += I.Count;
		return Count;
	}

	/** What can be a favourite: weapons (grenades and mines too), apparel, aid. */
	bool CanBeFavorite(const FItemRecordInfo& Info)
	{
		return !Info.bNonPlayable && (Info.Kind == EItemKind::Weapon || Info.Kind == EItemKind::Apparel || Info.Kind == EItemKind::Aid);
	}

	/**
	 * The HotkeyIcons frame (FavIconType) for an item; 1 is an empty slot. Read off the movie's frames (favmenu <base>
	 * shows twelve at a time): weapons 2-36 (2 pistol, 5 rifle, 7 automatic rifle, 8 shotgun, 10 sniper, 12 two-handed,
	 * 14 fist, 15 blade, 24 heavy, 30 grenade, 33 mine), apparel 37 hat, 43 armour, 44 arm, 47 clothing; aid 39 Nuka,
	 * 50 kit, 52 food, 53 drink, 54 chem, 55 stimpak, 57 alcohol; 59 "?".
	 */
	int32 FavIconOf(const FCEGameData& Data, const FItemRecordInfo& Info)
	{
		auto Has = [&](const TCHAR* Keyword)
		{
			const FFormKey K = Data.GetDatabase().FindByEditorId(CEData::MakeTag("KYWD"), Keyword);
			return !K.IsNull() && Info.Keywords.Contains(K);
		};
		switch (Info.Kind)
		{
		case EItemKind::Weapon:
			switch (Info.Animation)
			{
			case EWeaponAnimation::Grenade: return 30;
			case EWeaponAnimation::Mine: return 33;
			case EWeaponAnimation::HandToHand: return 14;
			case EWeaponAnimation::OneHandSword: case EWeaponAnimation::OneHandDagger: case EWeaponAnimation::OneHandAxe: case EWeaponAnimation::OneHandMace: return 15;
			case EWeaponAnimation::TwoHandSword: case EWeaponAnimation::TwoHandAxe: return 12;
			default: break;
			}
			if (Has(TEXT("WeaponTypeHeavyGun")) || Has(TEXT("WeaponTypeMinigun")) || Has(TEXT("WeaponTypeFatman")) || Has(TEXT("WeaponTypeMissileLauncher"))) return 24;
			if (Has(TEXT("WeaponTypeShotgun"))) return 8;
			if (Has(TEXT("WeaponTypeSniper"))) return 10;
			if (Has(TEXT("WeaponTypePistol"))) return 2;
			return Info.IsAutomatic() || Has(TEXT("WeaponTypeAutomatic")) ? 7 : 5;
		case EItemKind::Apparel:
			// Biped slots: 30 hair top / 46 headband: hats; 41 armour torso, 42-43 armour arms, 44-45 legs.
			if (Info.Slots & ((1u << 0) | (1u << 16))) return 37;
			if (Info.Slots & ((1u << 12) | (1u << 13))) return 44;
			if (Info.Slots & ((1u << 11) | (1u << 14) | (1u << 15))) return 43;
			return 47;
		case EItemKind::Aid:
			if (Has(TEXT("ObjectTypeStimpak"))) return 55;
			if (Has(TEXT("ObjectTypeNukaCola"))) return 39;
			if (Has(TEXT("ObjectTypeAlcohol"))) return 57;
			if (Has(TEXT("ObjectTypeChem"))) return 54;
			if (Has(TEXT("ObjectTypeWater")) || Has(TEXT("ObjectTypeDrink"))) return 53;
			if (Has(TEXT("ObjectTypeFood"))) return 52;
			return 50;
		default: return 59;
		}
	}

	/** The FavoritesMenu instance: the movie's root, or the first child of it that has the cross. */
	FValue FavoritesOf(FMoviePlayer& Player)
	{
		FVm& Vm = Player.GetVm();
		const FValue Root = Player.GetPath(TEXT("root1"));
		if (Vm.Get(Root, TEXT("Cross_mc")).IsObject()) return Root;
		for (const TCHAR* Child : { TEXT("Menu_mc"), TEXT("FavoritesMenu_mc"), TEXT("main") })
		{
			const FValue Inner = Vm.Get(Root, Child);
			if (Inner.IsObject() && Vm.Get(Inner, TEXT("Cross_mc")).IsObject()) return Inner;
		}
		return Root;
	}
}

// ---------------------------------------------------------------- The character's slots

int32 ACECharacter::FavoriteSlotOf(const FFormKey& Item) const
{
	if (Item.IsNull()) return INDEX_NONE;
	for (int32 i = 0; i < Favorites.Num() && i < FavoriteSlots; ++i) if (Favorites[i].ToKey() == Item) return i;
	return INDEX_NONE;
}

FFormKey ACECharacter::FavoriteAt(int32 Slot) const
{
	return Favorites.IsValidIndex(Slot) ? Favorites[Slot].ToKey() : FFormKey();
}

int32 ACECharacter::FreeFavoriteSlot() const
{
	for (int32 i = 0; i < FavoriteSlots; ++i) if (FavoriteAt(i).IsNull()) return i;
	return INDEX_NONE;
}

void ACECharacter::ServerSetFavorite_Implementation(int32 Slot, const FCEFormRef& Item)
{
	if (Slot < 0 || Slot >= FavoriteSlots) return;
	Favorites.SetNum(FavoriteSlots);
	const FFormKey Key = Item.ToKey();
	if (!Key.IsNull())
	{
		for (FCEFormRef& F : Favorites) if (F.ToKey() == Key) F = FCEFormRef();
	}
	Favorites[Slot] = Item;
	UE_LOG(LogCommonwealth, Log, TEXT("Favorites: slot %d %s"), Slot + 1, Key.IsNull() ? TEXT("cleared") : *Key.ToString());
}

// ---------------------------------------------------------------- Keys and use

bool ACEPlayerController::CanToggleEquip() const
{
	const TSharedPtr<const FCEGameData> Data = FavoritesData(*this);
	return Data && Data->HasF4sePlugin(TEXT("ToggleEquip.dll"));
}

bool ACEPlayerController::FavoritesKey(const FKey& Key)
{
	const bool bF = Key == EKeys::F;
	const int32 Slot = SlotOfKey(Key);
	if (!bF && Slot == INDEX_NONE) return false;
	// Only in play: not over the menus, the console, or the workshop.
	if (CustomMenus && CustomMenus->TakesInput()) return false;
	if (FrontEnd && FrontEnd->GetScreen() != FCEFrontEnd::EScreen::None) return false;
	const UConsole* Console = GEngine && GEngine->GameViewport ? GEngine->GameViewport->ViewportConsole.Get() : nullptr;
	if (Console && Console->ConsoleActive()) return false;
	if (Workshop && Workshop->IsActive()) return false;
	if (!Cast<ACECharacter>(GetPawn())) return false;
	if (bF) OpenFavoritesMenu();
	else UseQuickkey(Slot);
	return true;
}

void ACEPlayerController::UseQuickkey(int32 Slot)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const FFormKey Item = Body ? Body->FavoriteAt(Slot) : FFormKey();
	if (Item.IsNull()) return;
	if (CarriedCount(*Body, Item) <= 0)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Favorites: quick key %d: %s isn't carried"), Slot + 1, *Item.ToString());
		return;
	}
	const TSharedPtr<const FCEGameData> Data = FavoritesData(*this);
	FItemRecordInfo Info;
	if (!Data || !CEWorld::ReadItem(*Data, Item, Info) || !CanBeFavorite(Info)) return;
	// Aid is used up; the rest put on or drawn (ToggleEquip: taken off if it already is).
	const bool bWorn = Info.Kind != EItemKind::Aid && Body->IsEquipped(Item);
	if (bWorn && !CanToggleEquip()) return;
	Body->ServerEquipItem(FCEFormRef(Item), !bWorn);
	UE_LOG(LogCommonwealth, Log, TEXT("Favorites: quick key %d: %s %s"), Slot + 1, bWorn ? TEXT("takes off") : Info.Kind == EItemKind::Aid ? TEXT("uses") : TEXT("equips"), *Item.ToString());
	if (CustomMenus && CustomMenus->IsOpen(FavoritesMenuName))
	{
		// (The equip comes back from the server: the menu catches up next tick too.)
		RefreshFavoritesMenu();
	}
}

// ---------------------------------------------------------------- The menu

void ACEPlayerController::OpenFavoritesMenu()
{
	if (!CustomMenus || CustomMenus->IsOpen(FavoritesMenuName)) return;
	if (!CustomMenus->Open(FavoritesMenuName, FavoritesMenuName, 0x04 | 0x08, 6)) return;
	FMoviePlayer* P = CustomMenus->GetPlayer(FavoritesMenuName);
	if (!P) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = FavoritesOf(*P);
	FValue Code = Vm.Get(Menu, TEXT("BGSCodeObj"));
	if (!Code.IsObject())
	{
		Code = FValue::Object(Vm.NewObject());
		Vm.Set(Menu, TEXT("BGSCodeObj"), Code);
	}
	const TWeakObjectPtr<ACEPlayerController> Weak(this);
	auto Soon = [Weak](TFunction<void(ACEPlayerController&)> Work)
	{
		if (!Weak.IsValid()) return;
		Weak->GetWorld()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(Weak.Get(), [Weak, Work = MoveTemp(Work)]() { if (Weak.IsValid()) Work(*Weak); }));
	};
	auto Method = [&Vm, &Code](const TCHAR* Name, FNative Native) { Vm.Set(Code, Name, FValue::Object(Vm.NewNative(Name, MoveTemp(Native)))); };
	Method(TEXT("useQuickkey"), [Soon](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		const int32 Slot = Args.Num() ? V.ToInt(Args[0]) : -1;
		Soon([Slot](ACEPlayerController& PC) { PC.UseQuickkey(Slot); });
		return FValue::Undefined();
	});
	Method(TEXT("closeMenu"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.CloseFavoritesMenu(); }); return FValue::Undefined(); });
	Method(TEXT("PlaySound"), [Weak](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (UCEAudioSubsystem* Audio = Weak.IsValid() && Args.Num() ? UCEAudioSubsystem::Get(Weak.Get()) : nullptr) Audio->PlayEditorId(V.ToString(Args[0]));
		return FValue::Undefined();
	});
	// The keyboard's platform: the quick key numbers show on the slots.
	{
		const FValue Args[] = { FValue::Number(0), FValue::Bool(false) };
		Vm.CallMethod(Menu, TEXT("SetPlatform"), Args, true);
	}
	RefreshFavoritesMenu();
	Vm.Set(Menu, TEXT("selectedIndex"), FValue::Number(0));
	Vm.ReportError(TEXT("favorites menu"));
	CustomMenus->SetKeyHook(FavoritesMenuName, [Weak](const FKey& Key)
	{
		ACEPlayerController* PC = Weak.Get();
		FMoviePlayer* Player = PC && PC->CustomMenus ? PC->CustomMenus->GetPlayer(FavoritesMenuName) : nullptr;
		if (!Player) return false;
		if (Key == EKeys::F || Key == EKeys::Tab || Key == EKeys::Escape) { PC->CloseFavoritesMenu(); return true; }
		// A quick key: the movie's own event for it (it selects the slot and presses it: useQuickkey).
		if (const int32 Slot = SlotOfKey(Key); Slot != INDEX_NONE)
		{
			FVm& V = Player->GetVm();
			const FValue Args[] = { FValue::String(FString::Printf(TEXT("Quickkey%d"), Slot + 1)), FValue::Bool(false) };
			V.CallMethod(V.Get(FavoritesOf(*Player), TEXT("Cross_mc")), TEXT("ProcessUserEvent"), Args, true);
			V.ReportError(TEXT("favorites quick key"));
			return true;
		}
		// WASD as the arrows, E as Enter (the cross moves and presses on those).
		const FKey Arrow = Key == EKeys::W ? EKeys::Up : Key == EKeys::S ? EKeys::Down : Key == EKeys::A ? EKeys::Left : Key == EKeys::D ? EKeys::Right : Key == EKeys::E ? EKeys::Enter : FKey();
		if (Arrow.IsValid())
		{
			const uint32* KeyCode = nullptr;
			const uint32* CharCode = nullptr;
			FInputKeyManager::Get().GetCodesFromKey(Arrow, KeyCode, CharCode);
			if (KeyCode)
			{
				Player->KeyDown(*KeyCode, 0, false, false, false);
				Player->KeyUp(*KeyCode, 0, false, false, false);
			}
			return true;
		}
		return false;
	});
	CustomMenus->SetOnClose(FavoritesMenuName, [Weak]()
	{
		if (UCEScriptSubsystem* Scripts = Weak.IsValid() ? Weak->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnMenuOpenClose(FavoritesMenuName, false);
	});
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnMenuOpenClose(FavoritesMenuName, true);
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->PlayEditorId(TEXT("UIFavoritesMenuOpen"));
	UE_LOG(LogCommonwealth, Log, TEXT("Favorites: menu open"));
}

void ACEPlayerController::RefreshFavoritesMenu()
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(FavoritesMenuName) : nullptr;
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = FavoritesData(*this);
	if (!P || !Body || !Data) return;
	FVm& Vm = P->GetVm();
	TArray<FValue> Entries;
	for (int32 i = 0; i < ACECharacter::FavoriteSlots; ++i)
	{
		FValue Entry = FValue::Null();
		const FFormKey Item = Body->FavoriteAt(i);
		FItemRecordInfo Info;
		const int32 Count = Item.IsNull() ? 0 : CarriedCount(*Body, Item);
		if (FavIconTest >= 0)
		{
			Entry = FValue::Object(Vm.NewObject());
			Vm.Set(Entry, TEXT("text"), FValue::String(FString::Printf(TEXT("Icon frame %d"), FavIconTest + i)));
			Vm.Set(Entry, TEXT("FavIconType"), FValue::Number(FavIconTest + i));
		}
		else if (Count > 0 && CEWorld::ReadItem(*Data, Item, Info))
		{
			Entry = FValue::Object(Vm.NewObject());
			const FString Given = Body->ItemNameOf(Item);
			Vm.Set(Entry, TEXT("text"), FValue::String(Given.IsEmpty() ? Data->GetDisplayName(Item) : Given));
			// (A count shows for more than one: aid, grenades; the movie adds " (n)" for any count it's given.)
			if (Count > 1) Vm.Set(Entry, TEXT("count"), FValue::Number(Count));
			Vm.Set(Entry, TEXT("FavIconType"), FValue::Number(FavIconOf(*Data, Info)));
			Vm.Set(Entry, TEXT("equipped"), FValue::Bool(Body->IsEquipped(Item)));
			if (Info.Kind == EItemKind::Weapon && !Info.Ammo.IsNull())
			{
				Vm.Set(Entry, TEXT("ammoText"), FValue::String(Data->GetDisplayName(Info.Ammo)));
				Vm.Set(Entry, TEXT("ammoCount"), FValue::Number(CarriedCount(*Body, Info.Ammo)));
			}
		}
		Entries.Add(Entry);
	}
	Vm.Set(FavoritesOf(*P), TEXT("favInfoArray"), FValue::Object(Vm.NewArray(Entries)));
	Vm.ReportError(TEXT("favorites list"));
}

void ACEPlayerController::CloseFavoritesMenu()
{
	if (CustomMenus && CustomMenus->IsOpen(FavoritesMenuName))
	{
		CustomMenus->Close(FavoritesMenuName);
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->PlayEditorId(TEXT("UIFavoritesMenuClose"));
	}
	FavIconTest = -1;
}

// ---------------------------------------------------------------- Tests

void ACEPlayerController::favorite(const FString& Item, int32 Slot)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = FavoritesData(*this);
	if (!Body || !Data) return;
	FFormKey Key;
	FString Plugin, Id;
	if (Item.Split(TEXT(":"), &Plugin, &Id) && Plugin.Contains(TEXT("."))) Key = FFormKey(FName(*Plugin), FParse::HexNumber(*Id) & 0xFFFFFF);
	for (const uint32 Tag : { CEData::MakeTag("WEAP"), CEData::MakeTag("ARMO"), CEData::MakeTag("ALCH") })
	{
		if (Key.IsNull()) Key = Data->GetDatabase().FindByEditorId(Tag, Item);
	}
	if (Key.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("favorite: no item %s"), *Item); return; }
	if (Slot < 0) Slot = Body->FreeFavoriteSlot();
	if (Slot < 0 || Slot >= ACECharacter::FavoriteSlots) { UE_LOG(LogCommonwealth, Warning, TEXT("favorite: no free slot")); return; }
	Body->ServerSetFavorite(Slot, FCEFormRef(Key));
}

void ACEPlayerController::quickkey(int32 Slot)
{
	UseQuickkey(Slot);
}

void ACEPlayerController::favmenu(int32 IconBase)
{
	CloseFavoritesMenu();
	FavIconTest = IconBase;
	OpenFavoritesMenu();
}
