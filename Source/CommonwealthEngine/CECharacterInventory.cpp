// SPDX-License-Identifier: MIT
// The character's inventory, equipping, and the weapon in its hand.
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEGameState.h"
#include "CEPlayerController.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Components/CapsuleComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "CEWorld/CEWorkshop.h"
#include "CEWorld/CEWorkshopSubsystem.h"

namespace
{
	TAutoConsoleVariable<bool> CVarDrawAnimsLog(TEXT("ce.Anim.DrawHolsterLog"), false, TEXT("Log holstering's graph checks."));
	TAutoConsoleVariable<bool> CVarDrawAnims(TEXT("ce.Anim.DrawHolster"), true, TEXT("Characters play their weapon's draw and holster clips (else the stance just changes)."));
	TAutoConsoleVariable<bool> CVarDrawWeapon(TEXT("ce.Weapon.Draw"), true, TEXT("Show the equipped weapon in the hand while it's drawn."));

	TSharedPtr<const FCEGameData> GameDataOf(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
}

void ACECharacter::AddItem(const FFormKey& Item, int32 Count)
{
	if (!HasAuthority() || Item.IsNull() || Count <= 0) return;
	// A leveled item list (a start's "plenty of gear" kit, a reward list) is rolled here, at this character's level:
	// what it gives goes in, not the list itself.
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	const FFormDatabase::FLocation* Where = Data ? Data->GetDatabase().Find(Item) : nullptr;
	if (Where && Where->Type == CEData::MakeTag("LVLI"))
	{
		const uint32 Seed = HashCombine(GetTypeHash(Item), uint32(FPlatformTime::Cycles()));
		const TArray<FCEInventoryItem> Rolled = CEWorld::RollInventoryEntry(*Data, Item, Count, Seed, GetActorLevel());
		for (const FCEInventoryItem& R : Rolled) CEWorld::AddToInventory(Inventory, R.Item.ToKey(), R.Count);
		UE_LOG(LogCEWorld, Log, TEXT("%s: leveled list %s gives %d kinds of item"), *GetScriptReference().ToString(), *Item.ToString(), Rolled.Num());
		++InventoryRevision;
		return;
	}
	CEWorld::AddToInventory(Inventory, Item, Count);
	++InventoryRevision;
}

const FFormKey& ACECharacter::PipboyItem()
{
	// The game's Pip-Boy: an armour, but worn by the engine (ShowPipboy), not drawn as apparel.
	static const FFormKey Pipboy = CEData::ParseFormKey(TEXT("Fallout4.esm:021B3B"));
	return Pipboy;
}

int32 ACECharacter::RemoveItem(const FFormKey& Item, int32 Count)
{
	if (!HasAuthority()) return 0;
	const int32 Taken = CEWorld::RemoveFromInventory(Inventory, Item, Count);
	if (Taken && CEWorld::InventoryCount(Inventory, Item) == 0)
	{
		UnequipItem(Item);
		OutfitPieces.Remove(Item);
	}
	++InventoryRevision;
	return Taken;
}

bool ACECharacter::IsEquipped(const FFormKey& Item) const
{
	if (!Item.IsNull() && Item == PipboyItem()) return HasPipboy();
	return !Item.IsNull() && (EquippedWeapon.ToKey() == Item || Appearance.Worn.Contains(FCEFormRef(Item)));
}

bool ACECharacter::EquipItem(const FFormKey& Item, FString* OutError)
{
	auto Fail = [OutError](const FString& Why) { if (OutError) *OutError = Why; return false; };
	if (!HasAuthority()) return Fail(TEXT("not the server"));
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	if (!Data) return Fail(TEXT("no game data"));
	if (CEWorld::InventoryCount(Inventory, Item) <= 0) return Fail(FString::Printf(TEXT("%s isn't carried"), *Item.ToString()));
	// Equipping the Pip-Boy (a start mod handing it over) straps it on the arm.
	if (Item == PipboyItem())
	{
		if (IsNpc()) return Fail(TEXT("only players wear the Pip-Boy"));
		SetPipboyHidden(false);
		return true;
	}
	FItemRecordInfo Info;
	if (!CEWorld::ReadItem(*Data, Item, Info)) return Fail(FString::Printf(TEXT("%s isn't an item"), *Item.ToString()));
	if (Info.Kind == EItemKind::Weapon) CEWorld::ApplyWeaponMods(*Data, Info, Item == GetEquippedWeapon() ? GetAttachedWeaponMods() : TArray<FFormKey>());
	if (Info.Kind == EItemKind::Weapon && Item == GetEquippedWeapon()) ApplyWeaponEdit(Item, Info);
	// Food, drink, chems: used up, their effects on whoever took them.
	if (Info.Kind == EItemKind::Aid)
	{
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		if (!Scripts) return Fail(TEXT("no scripts"));
		RemoveItem(Item, 1);
		const int32 Effects = Scripts->CastSpell(Item, GetScriptReference(), GetScriptReference());
		// As in the game, taking one is an equip to scripts: OnItemEquipped on the taker (mods watch the player for it).
		Scripts->EquipHeldReference(GetScriptReference(), Item, true);
		if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Info.PickUpSound.IsNull()) State->PlaySoundForAll(Info.PickUpSound, nullptr, this);
		UE_LOG(LogCEWorld, Log, TEXT("%s uses %s (%d effects)"), *GetScriptReference().ToString(), *Info.EditorId, Effects);
		return true;
	}
	// Non-playable items (never in the Pip-Boy) are still worn when scripts, outfits or AI put them on: the spouse's
	// bundled baby in the prologue (MQ101 stage 270), skins. Players asking (ServerEquipItem) are refused them.
	if (!Info.IsEquippable()) return Fail(FString::Printf(TEXT("%s can't be equipped"), *Item.ToString()));
	if (Info.Kind == EItemKind::Weapon)
	{
		const FFormKey Was = EquippedWeapon.ToKey();
		EquippedWeapon = FCEFormRef(Item);
		bWeaponDrawn = true;
		bWeaponDirty = true;
		++InventoryRevision;
		if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Info.EquipSound.IsNull()) State->PlaySoundForAll(Info.EquipSound, nullptr, this);
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
		{
			if (!Was.IsNull() && Was != Item) Scripts->EquipHeldReference(GetScriptReference(), Was, false);
			if (Was != Item) Scripts->EquipHeldReference(GetScriptReference(), Item, true);
		}
		return true;
	}
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Info.PickUpSound.IsNull()) State->PlaySoundForAll(Info.PickUpSound, nullptr, this);
	FCEAppearance Next = Appearance;
	TMap<FFormKey, uint32> Slots;
	CEWorld::WearApparel(Next.Worn, Item, [&](const FFormKey& Worn) -> uint32
	{
		if (const uint32* Found = Slots.Find(Worn)) return *Found;
		FItemRecordInfo WornInfo;
		const uint32 S = CEWorld::ReadItem(*Data, Worn, WornInfo) ? WornInfo.Slots : 0;
		Slots.Add(Worn, S);
		return S;
	});
	// Scripts hear what went on and what came off to make room (OnItemEquipped / OnItemUnequipped, the item's own).
	const TArray<FCEFormRef> WasWorn = Appearance.Worn;
	SetAppearance(Next);
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		for (const FCEFormRef& Off : WasWorn) if (!Next.Worn.Contains(Off)) Scripts->EquipHeldReference(GetScriptReference(), Off.ToKey(), false);
		if (!WasWorn.Contains(FCEFormRef(Item)) && Next.Worn.Contains(FCEFormRef(Item))) Scripts->EquipHeldReference(GetScriptReference(), Item, true);
	}
	return true;
}

void ACECharacter::UnequipItem(const FFormKey& Item)
{
	if (!HasAuthority() || Item.IsNull()) return;
	if (Item == PipboyItem())
	{
		if (!IsNpc()) SetPipboyHidden(true);
		return;
	}
	bool bOff = false;
	if (EquippedWeapon.ToKey() == Item)
	{
		const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
		FItemRecordInfo Info;
		if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && Data && CEWorld::ReadItem(*Data, Item, Info)
			&& (ApplyEquippedWeaponMods(*Data, Info), !Info.UnequipSound.IsNull()))
		{
			State->PlaySoundForAll(Info.UnequipSound, nullptr, this);
		}
		EquippedWeapon = FCEFormRef();
		bWeaponDrawn = false;
		bWeaponDirty = true;
		++InventoryRevision;
		bOff = true;
	}
	if (Appearance.Worn.Contains(FCEFormRef(Item)))
	{
		FCEAppearance Next = Appearance;
		Next.Worn.Remove(FCEFormRef(Item));
		SetAppearance(Next);
		bOff = true;
	}
	if (UCEScriptSubsystem* Scripts = bOff ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->EquipHeldReference(GetScriptReference(), Item, false);
}

void ACECharacter::SetWeaponDrawn(bool bDrawn)
{
	if (!HasAuthority() || bWeaponDrawn == bDrawn) return;
	bWeaponDrawn = bDrawn;
	bWeaponDirty = true;
}

void ACECharacter::ServerEquipItem_Implementation(FCEFormRef Item, bool bEquip)
{
	if (bEquip)
	{
		// A player asking: not a non-playable item (a power armour frame is one, but worn while in one).
		const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
		FItemRecordInfo Info;
		if (Data && CEWorld::ReadItem(*Data, Item.ToKey(), Info) && Info.bNonPlayable && !CEWorld::IsPowerArmorFrame(*Data, Item.ToKey()))
		{
			UE_LOG(LogCEWorld, Log, TEXT("Equip refused: %s can't be equipped"), *Item.ToKey().ToString());
			return;
		}
		FString Error;
		if (!EquipItem(Item.ToKey(), &Error)) UE_LOG(LogCEWorld, Log, TEXT("Equip refused: %s"), *Error);
	}
	else
	{
		UnequipItem(Item.ToKey());
	}
	// (Scripts hear it from EquipItem / UnequipItem.)
}

void ACECharacter::ServerSetWeaponDrawn_Implementation(bool bDrawn)
{
	SetWeaponDrawn(bDrawn);
}

void ACECharacter::ServerDropItem_Implementation(FCEFormRef Item, int32 Count)
{
	// Out of the inventory and onto the ground in front (the Pip-Boy, quest items the game won't let go of, stay).
	const FFormKey Form = Item.ToKey();
	if (Form.IsNull() || Form == PipboyItem()) return;
	// Keys and a running quest's items stay, as in the game; Drop Quest Items and Keys (DropQuestItemsAndKeys.dll)
	// lets them go.
	if (const TSharedPtr<const FCEGameData> Data = GameDataOf(*this); Data && !Data->HasF4sePlugin(TEXT("DropQuestItemsAndKeys.dll")))
	{
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		FItemRecordInfo Info;
		const bool bKey = CEWorld::ReadItem(*Data, Form, Info) && Info.Kind == EItemKind::Key;
		if (bKey || (Scripts && Scripts->IsQuestItemCarried(GetScriptReference(), Form)))
		{
			const FString Text = Scripts ? Scripts->GetGameSettingString(bKey ? TEXT("sNoKeyDropWarning") : TEXT("sDropQuestItemWarning")) : FString();
			UE_LOG(LogCommonwealth, Log, TEXT("Drop: %s kept (%s)"), *Form.ToString(), bKey ? TEXT("a key") : TEXT("a quest item"));
			if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetController()))
			{
				PC->ClientNotification(Text.IsEmpty() || Text == TEXT("?") ? (bKey ? TEXT("You cannot drop keys.") : TEXT("You cannot drop quest items.")) : Text);
			}
			return;
		}
	}
	// What's carried as itself (a reference a script put in the pack) goes down as itself.
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		while (Count > 0 && Scripts->DropHeldReference(GetScriptReference(), Form)) --Count;
		if (Count <= 0) return;
	}
	const int32 Taken = RemoveItem(Form, FMath::Clamp(Count, 1, 1000000));
	UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
	if (Taken <= 0 || !Ws) return;
	// (A little to one side or the other each time, so things dropped together don't lie inside each other.)
	const FVector Ahead = GetActorLocation() + GetActorForwardVector() * FMath::FRandRange(55.0, 85.0) + GetActorRightVector() * FMath::FRandRange(-30.0, 30.0);
	FVector Ground = Ahead - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEDropItem), false, this);
	if (GetWorld()->LineTraceSingleByChannel(Hit, Ahead + FVector(0.0, 0.0, 50.0), Ahead - FVector(0.0, 0.0, 400.0), ECC_Visibility, Params)) Ground = Hit.ImpactPoint;
	FPlacement At;
	At.Position = CEWorld::ToGamePosition(Ground + FVector(0.0, 0.0, 2.0));
	At.Rotation = FVector3f(0.f, 0.f, CEWorkshop::HeadingFromYaw(GetActorRotation().Yaw));
	Ws->HostDrop(Form, Taken, At);
	PlayItemSound(Form, false);
}

void ACECharacter::ToggleWeapon()
{
	if (IsLocallyControlled() && FurnitureState == EFurnitureState::None) ServerSetWeaponDrawn(!bWeaponDrawn);
}

void ACECharacter::CarryWorn()
{
	if (!HasAuthority()) return;
	for (const FCEFormRef& Worn : Appearance.Worn)
	{
		if (CEWorld::InventoryCount(Inventory, Worn.ToKey()) == 0)
		{
			CEWorld::AddToInventory(Inventory, Worn.ToKey(), 1);
			// Dressed in it, not given it: its outfit (the game keeps those out of a living actor's trade).
			OutfitPieces.AddUnique(Worn.ToKey());
		}
	}
}

TArray<FString> ACECharacter::WeaponKeywords()
{
	TArray<FString> Out;
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	FItemRecordInfo Info;
	if (!Data || !CEWorld::ReadItem(*Data, EquippedWeapon.ToKey(), Info)) return Out;
	TArray<FFormKey> Keywords = Info.Keywords;
	CEWorld::AttachMods(*Data, Info.DefaultMods, GetAttachedWeaponMods());
	// And what its default mods add or take away (property 31, Keywords): the grip, the receiver ("AnimsGripPistol",
	// "AnimsFP10mm"), which the stance subgraphs, first person's especially, are picked by.
	CEWorld::ForEachWeaponMod(*Data, Info, [&Keywords](const FObjectModInfo& Mod)
	{
		for (const FObjectModInfo::FProperty& P : Mod.Properties)
		{
			if (P.Property != 31 || P.Form.IsNull()) continue;
			if (P.Function == 1) Keywords.Remove(P.Form);
			else Keywords.AddUnique(P.Form);
		}
	});
	for (const FFormKey& Keyword : Keywords)
	{
		const FString& Id = EditorIdOf(Keyword);
		if (!Id.IsEmpty()) Out.Add(Id);
	}
	return Out;
}

TArray<FFormKey> ACECharacter::GetAttachedWeaponMods() const
{
	// What workbenches fitted first, then the console's (attachmod), then scripts' (each over the one before).
	TArray<FFormKey> Out = CraftedModsOf(EquippedWeapon.ToKey());
	if (!WeaponModsFor.ToKey().IsNull() && WeaponModsFor.ToKey() == EquippedWeapon.ToKey())
	{
		for (const FCEFormRef& Mod : WeaponMods) Out.Add(Mod.ToKey());
	}
	// And what scripts fitted to it (a legendary's).
	for (const FFormKey& Mod : ScriptModsOf(EquippedWeapon.ToKey())) Out.AddUnique(Mod);
	return Out;
}

TArray<FFormKey> ACECharacter::ScriptModsOf(const FFormKey& Item) const
{
	if (Item.IsNull()) return {};
	if (HasAuthority())
	{
		const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		return Scripts ? Scripts->GetItemMods(ScriptLookReference(), Item) : TArray<FFormKey>();
	}
	TArray<FFormKey> Out;
	for (const FCEItemMods& Set : ScriptItemMods)
	{
		if (Set.Item.ToKey() != Item) continue;
		for (const FCEFormRef& Mod : Set.Mods) Out.Add(Mod.ToKey());
		break;
	}
	return Out;
}

void ACECharacter::SyncScriptItemMods()
{
	// (Scripts run on the host only: clients draw from this copy.)
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const uint32 Revision = (Scripts ? Scripts->GetItemModsRevision() : 0) * 2654435761u + uint32(InventoryRevision);
	if (!Scripts || Revision == ScriptItemModsRevision) return;
	ScriptItemModsRevision = Revision;
	TArray<FCEItemMods> Sets;
	if (const TMap<FFormKey, TArray<FFormKey>>* Held = Scripts->GetHeldItemMods(ScriptLookReference()))
	{
		for (const TPair<FFormKey, TArray<FFormKey>>& Pair : *Held)
		{
			if (Pair.Value.IsEmpty()) continue;
			FCEItemMods& Set = Sets.AddDefaulted_GetRef();
			Set.Item = FCEFormRef(Pair.Key);
			for (const FFormKey& Mod : Pair.Value) Set.Mods.Add(FCEFormRef(Mod));
		}
		Sets.Sort([](const FCEItemMods& A, const FCEItemMods& B) { return GetTypeHash(A.Item.ToKey()) < GetTypeHash(B.Item.ToKey()); });
	}
	auto Same = [](const TArray<FCEItemMods>& A, const TArray<FCEItemMods>& B)
	{
		if (A.Num() != B.Num()) return false;
		for (int32 i = 0; i < A.Num(); ++i)
		{
			if (A[i].Item.ToKey() != B[i].Item.ToKey() || A[i].Mods.Num() != B[i].Mods.Num()) return false;
			for (int32 j = 0; j < A[i].Mods.Num(); ++j) if (A[i].Mods[j].ToKey() != B[i].Mods[j].ToKey()) return false;
		}
		return true;
	};
	if (Same(Sets, ScriptItemMods)) return;
	ScriptItemMods = MoveTemp(Sets);
	bWeaponDirty = true;
	++InventoryRevision;
	ScriptItemModsRevision = (Scripts->GetItemModsRevision()) * 2654435761u + uint32(InventoryRevision);
}

TArray<FFormKey> ACECharacter::ItemModsOf(const FFormKey& Item) const
{
	if (!Item.IsNull() && Item == EquippedWeapon.ToKey()) return GetAttachedWeaponMods();
	TArray<FFormKey> Out = CraftedModsOf(Item);
	for (const FFormKey& Mod : ScriptModsOf(Item)) Out.AddUnique(Mod);
	return Out;
}

TArray<FFormKey> ACECharacter::CraftedModsOf(const FFormKey& Item) const
{
	TArray<FFormKey> Out;
	if (Item.IsNull()) return Out;
	for (const FCEItemMods& Set : CraftedMods)
	{
		if (Set.Item.ToKey() != Item) continue;
		for (const FCEFormRef& Mod : Set.Mods) Out.Add(Mod.ToKey());
		break;
	}
	return Out;
}

void ACECharacter::SetCraftedMods(const FFormKey& Item, TConstArrayView<FFormKey> Mods)
{
	if (!HasAuthority() || Item.IsNull()) return;
	// (Kinds of item no longer carried lose theirs.)
	CraftedMods.RemoveAll([this, &Item](const FCEItemMods& Set) { return Set.Item.ToKey() == Item || CEWorld::InventoryCount(Inventory, Set.Item.ToKey()) <= 0; });
	if (Mods.Num())
	{
		FCEItemMods& Set = CraftedMods.AddDefaulted_GetRef();
		Set.Item = FCEFormRef(Item);
		for (const FFormKey& Mod : Mods) Set.Mods.Add(FCEFormRef(Mod));
	}
	bWeaponDirty = true;
	++InventoryRevision;
}

const CEWorld::FCEEquipmentEffects& ACECharacter::GetEquipmentEffects() const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	uint64 Key = (uint64(uint32(InventoryRevision)) << 32) ^ (HasAuthority() && Scripts ? Scripts->GetItemModsRevision() : 0) ^ (uint64(GetTypeHash(EquippedWeapon.ToKey())) << 7)
		^ uint64(GetTypeHash(Appearance.Worn.Num())) ^ (uint64(uint32(PowerArmorConditionRevision)) << 48);
	// (And the workbench's mods on its weapon, and what it wears.)
	for (const FCEFormRef& Mod : WeaponMods) Key = Key * 1099511628211ull + GetTypeHash(Mod.ToKey());
	for (const FCEItemMods& Set : CraftedMods) for (const FCEFormRef& Mod : Set.Mods) Key = Key * 1099511628211ull + GetTypeHash(Mod.ToKey()) + GetTypeHash(Set.Item.ToKey());
	for (const FCEItemMods& Set : ScriptItemMods) for (const FCEFormRef& Mod : Set.Mods) Key = Key * 1099511628211ull + GetTypeHash(Mod.ToKey()) + GetTypeHash(Set.Item.ToKey());
	for (const FCEFormRef& Worn : Appearance.Worn) Key = Key * 1099511628211ull + GetTypeHash(Worn.ToKey());
	// (And scripts' edits to the weapon.)
	Key = Key * 1099511628211ull + GetTypeHash(WeaponEdit.Weapon.ToKey());
	for (const uint8 B : WeaponEdit.Edit) Key = Key * 1099511628211ull + B;
	// (And their edits to what it wears, on the host; and base forms' edits.)
	Key = Key * 1099511628211ull + uint32(Scripts ? Scripts->GetWeaponEditRevision() : 0) + (uint64(uint32(CEWorld::GetBaseItemEditRevision())) << 20);
	if (EquipmentCache && EquipmentCacheKey == Key) return *EquipmentCache;
	EquipmentCache = MakeShared<CEWorld::FCEEquipmentEffects>();
	EquipmentCacheKey = Key;
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	if (!Data) { EquipmentCacheKey = 0; return *EquipmentCache; }
	FItemRecordInfo Info;
	if (!EquippedWeapon.ToKey().IsNull() && CEWorld::ReadItem(*Data, EquippedWeapon.ToKey(), Info))
	{
		ApplyEquippedWeaponMods(*Data, Info);
		CEWorld::AddEquipmentEffects(*Data, Info, *EquipmentCache);
		static IConsoleVariable* CombatLogVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.Log"));
		if (CombatLogVar && CombatLogVar->GetBool())
		{
			FString Ench;
			for (const FFormKey& E : Info.Enchantments) Ench += E.ToString() + TEXT(" ");
			UE_LOG(LogCommonwealth, Log, TEXT("Equipment %s: %s with enchantments [%s]: %d perks, %d values, %d keywords"), *GetScriptReference().ToString(), *Info.EditorId,
				*Ench, EquipmentCache->Perks.Num(), EquipmentCache->Values.Num(), EquipmentCache->Keywords.Num());
		}
	}
	for (const FCEFormRef& Worn : Appearance.Worn)
	{
		FItemRecordInfo Apparel;
		if (!CEWorld::ReadItem(*Data, Worn.ToKey(), Apparel) || Apparel.Kind != EItemKind::Apparel) continue;
		if (IsPowerArmorPieceBroken(Worn.ToKey())) continue; // a broken power armour piece protects nothing
		CEWorld::ApplyArmorMods(*Data, Apparel, ItemModsOf(Worn.ToKey()));
		if (const FCEItemEdit* Edit = Scripts ? Scripts->FindWeaponEdit(GetScriptReference(), Worn.ToKey()) : nullptr) Edit->ApplyTo(Apparel);
		CEWorld::AddEquipmentEffects(*Data, Apparel, *EquipmentCache);
	}
	return *EquipmentCache;
}

void ACECharacter::AttachWeaponMod(const FFormKey& Mod)
{
	if (!HasAuthority()) return;
	if (WeaponModsFor.ToKey() != EquippedWeapon.ToKey()) WeaponMods.Reset();
	WeaponModsFor = EquippedWeapon;
	if (Mod.IsNull()) WeaponMods.Reset();
	else WeaponMods.AddUnique(FCEFormRef(Mod));
	bWeaponDirty = true;
	++InventoryRevision;
}

void ACECharacter::ServerAttachWeaponMod_Implementation(FCEFormRef Mod)
{
	AttachWeaponMod(Mod.ToKey());
}

void ACECharacter::UpdateWeapon()
{
	if (!bWeaponDirty || !HasBody()) return;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	if (!Cache || !Data) return;
	bWeaponDirty = false;
	const FFormKey Weapon = EquippedWeapon.ToKey();
	const TArray<FFormKey> Attached = GetAttachedWeaponMods();
	// Fitted mods can change the stance (a stock makes a pistol a rifle): the behaviour is set up again.
	const bool bModsChanged = Weapon == BuiltWeapon && Attached != BuiltWeaponMods;
	if (Weapon != BuiltWeapon || Attached != BuiltWeaponMods)
	{
		for (UStaticMeshComponent* Part : WeaponParts) if (Part) Part->DestroyComponent();
		WeaponParts.Reset();
		WeaponLightNodes.Reset();
		bLightDirty = true;
		BuiltWeapon = Weapon;
		BuiltWeaponMods = Attached;
		// How its sights zoom (the first person's view and scope parts follow it).
		{
			FItemRecordInfo Info;
			const bool bRead = !Weapon.IsNull() && CEWorld::ReadItem(*Data, Weapon, Info);
			if (bRead) CEWorld::ApplyWeaponMods(*Data, Info, Attached);
			DrawnZoom = bRead ? Info.Zoom : FWeaponZoom();
			DrawnSightedSeconds = bRead ? Info.SightedTransitionSeconds : 0.25f;
			bDrawnBoltAction = bRead && Info.IsBoltAction();
		}
		TArray<FCEWeaponPart> Parts;
		FString Error;
		// Its mods' material swaps (a gun's paint or skin).
		const TMap<FString, FString> WeaponSwaps = Weapon.IsNull() ? TMap<FString, FString>() : CEWorld::ReadMaterialSwaps(*Data, CEWorld::MaterialSwapsOf(*Data, Weapon, Attached));
		if (!Weapon.IsNull() && CEWorld::AssembleWeapon(*Data, Weapon, Parts, Error, Attached))
		{
			TArray<FString> Paths;
			for (const FCEWeaponPart& Part : Parts) Paths.AddUnique(Part.Model);
			FCEAssetLoadStats Stats;
			Cache->LoadMeshes(Paths, Stats);
			// The game puts a weapon's root on the hand's WEAPON node.
			const FName Socket = GetMesh()->DoesSocketExist(TEXT("WEAPON")) ? FName(TEXT("WEAPON")) : FName(TEXT("RArm_Hand"));
			for (const FCEWeaponPart& Part : Parts)
			{
				const FTransform PartAt = CEWorld::ToUnrealTransform(Part.Transform.Rotation, Part.Transform.Translation, Part.Transform.Scale);
				// Its lights' add-on nodes (flashlight attachments), for the Pip-Boy light.
				if (const TArray<FNifMesh::FAddOnNode>* Nodes = Cache->FindAddOnNodes(Part.Model))
				{
					for (const FNifMesh::FAddOnNode& N : *Nodes)
					{
						WeaponLightNodes.Emplace(N.Index, CEWorld::ToUnrealTransform(N.Transform.Rotation, N.Transform.Translation, N.Transform.Scale) * PartAt);
					}
				}
				UStaticMesh* PartMesh = Cache->FindMesh(Part.Model);
				if (!PartMesh) continue;
				UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(this);
				Component->SetStaticMesh(PartMesh);
				Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				Component->SetupAttachment(GetMesh(), Socket);
				Component->SetRelativeTransform(CEWorld::ToUnrealTransform(Part.Transform.Rotation, Part.Transform.Translation, Part.Transform.Scale));
				Component->RegisterComponent();
				Cache->ApplyMaterialSwaps(*Component, WeaponSwaps);
				WeaponParts.Add(Component);
			}
			UE_LOG(LogCEWorld, Log, TEXT("Weapon %s on %s: %d parts (%d drawn) on %s"), *Weapon.ToString(), *GetName(), Parts.Num(), WeaponParts.Num(), *Socket.ToString());
		}
		else if (!Weapon.IsNull())
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Weapon %s: %s"), *Weapon.ToString(), *Error);
		}
		// The first-person copy, on the first-person hand (none without a weapon).
		BuildFirstPersonWeapon(WeaponParts.Num() ? Parts : TArray<FCEWeaponPart>(), *Cache, *Data);
		if (WeaponSwaps.Num())
		{
			for (UStaticMeshComponent* Part : FirstPersonWeaponParts) if (Part) Cache->ApplyMaterialSwaps(*Part, WeaponSwaps);
			for (UStaticMeshComponent* Part : FirstPersonScopeComponents) if (Part) Cache->ApplyMaterialSwaps(*Part, WeaponSwaps);
			UE_LOG(LogCEWorld, Log, TEXT("Weapon %s on %s: %d material swaps"), *Weapon.ToString(), *GetName(), WeaponSwaps.Num());
		}
		for (UStaticMeshComponent* Part : WeaponParts)
		{
			if (!Part) continue;
			Part->bCastHiddenShadow = true;
			Part->SetOwnerNoSee(bFirstPersonShown);
		}
	}
	const double Now = GetWorld()->GetTimeSeconds();
	// Holstering: as the game does it, the drawn graph plays the weapon's unequip clip (unEquip; first person's and the
	// body's) and the stance changes once it's put away (its weaponSheathe), or at once if neither graph takes it.
	static const FName UnEquip(TEXT("unEquip"));
	if (!bWeaponDrawn && bBehaviorDrawn && Weapon == BehaviorWeapon && !bModsChanged && Behavior && !bHolstering && !bHolsterDone && CVarDrawAnims.GetValueOnGameThread())
	{
		const bool bBody = Behavior->WouldAnswer(UnEquip), bFirst = FirstPerson.IsValid() && FirstPerson->WouldAnswer(UnEquip);
		if (CVarDrawAnimsLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Holster %s: unEquip body %d first person %d"), *GetName(), int32(bBody), int32(bFirst));
		if (bBody || bFirst)
		{
			Behavior->SendEvent(UnEquip);
			bHolstering = true;
			HolsterStartedAt = Now;
			HolsterUntil = Now + 2.2;
			HolsterSheathedAt = -1.0;
		}
	}
	if (bHolstering && !bHolsterDone && !bWeaponDrawn)
	{
		bWeaponDirty = true; // looked at each frame until it's put away
		const bool bVisible = HolsterSheathedAt < 0.0 && CVarDrawWeapon.GetValueOnGameThread();
		for (UStaticMeshComponent* Part : WeaponParts) if (Part) { Part->SetVisibility(bVisible); Part->SetCastHiddenShadow(bVisible); }
		for (UStaticMeshComponent* Part : FirstPersonWeaponParts) if (Part) Part->SetVisibility(bVisible);
		return;
	}
	bHolstering = bHolsterDone = false;
	bool bShow = bWeaponDrawn && CVarDrawWeapon.GetValueOnGameThread();
	// Drawing: hidden until the hand reaches it (the draw clip's weaponDraw), or a moment if the clip has none.
	if (bDrawPending && bWeaponDrawn)
	{
		if (Now < DrawShowAt) { bShow = false; bWeaponDirty = true; }
		else bDrawPending = false;
	}
	// (Hidden, a part still casts its shadow: bCastHiddenShadow, for the owner's own view of their drawn weapon. Put
	// away, it mustn't: the pistol stayed in the shadow's hand.)
	for (UStaticMeshComponent* Part : WeaponParts) if (Part) { Part->SetVisibility(bShow); Part->SetCastHiddenShadow(bShow); }
	for (UStaticMeshComponent* Part : FirstPersonWeaponParts) if (Part) Part->SetVisibility(bShow);
	for (int32 i = 0; i < FirstPersonScopeComponents.Num(); ++i)
	{
		if (UStaticMeshComponent* Part = FirstPersonScopeComponents[i]) Part->SetVisibility(bShow && !FirstPersonScopeParts[i].bHidden);
	}
	// The behaviour graph follows: the weapon's subgraph while drawn, the movement type while holstered.
	if (Weapon != BehaviorWeapon || bWeaponDrawn != bBehaviorDrawn || bModsChanged)
	{
		const bool bDrawing = bWeaponDrawn && !bBehaviorDrawn && Behavior.IsValid();
		BuildBehavior();
		if (CVarDrawAnimsLog.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Stance %s: drawn %d weapon %s relaxed fists %d graph %d (local %d, authority %d)"), *GetName(), int32(bWeaponDrawn),
				*Weapon.ToString(), int32(bRelaxedFists), int32(Behavior.IsValid()), int32(IsLocallyControlled()), int32(HasAuthority()));
		}
		// Drawn from holstered: the weapon graph's equip clip (the hand takes it from the holster).
		static const FName WeapEquip(TEXT("weapEquip"));
		if (bDrawing && Behavior && CVarDrawAnims.GetValueOnGameThread() && Behavior->WouldAnswer(WeapEquip))
		{
			Behavior->SendEvent(WeapEquip);
			bDrawPending = true;
			DrawShowAt = Now + 0.6;
			bWeaponDirty = true;
			for (UStaticMeshComponent* Part : WeaponParts) if (Part) { Part->SetVisibility(false); Part->SetCastHiddenShadow(false); }
			for (UStaticMeshComponent* Part : FirstPersonWeaponParts) if (Part) Part->SetVisibility(false);
		}
	}
}

void ACECharacter::UnequipAll()
{
	TArray<FCEFormRef> Worn = Appearance.Worn;
	for (const FCEFormRef& Item : Worn) UnequipItem(Item.ToKey());
	if (!EquippedWeapon.ToKey().IsNull()) UnequipItem(EquippedWeapon.ToKey());
}

void ACECharacter::SetOutfit(const FFormKey& Outfit)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data || Outfit.IsNull()) return;
	const TArray<FFormKey> Items = CEWorld::OutfitItems(*Data, Outfit, GetTypeHash(GetScriptReference()), IsNpc() ? GetActorLevel() : 0);
	TArray<FCEFormRef> Worn = Appearance.Worn;
	for (const FCEFormRef& Item : Worn) UnequipItem(Item.ToKey());
	for (const FFormKey& Item : Items)
	{
		if (!Inventory.ContainsByPredicate([&Item](const FCEInventoryItem& I) { return I.Item.ToKey() == Item; })) AddItem(Item, 1);
		EquipItem(Item);
	}
}

float ACECharacter::GetCarriedWeight() const
{
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	if (!Data) return 0.f;
	float Weight = 0.f;
	for (const FCEInventoryItem& Entry : Inventory)
	{
		const FFormKey Form = Entry.Item.ToKey();
		float* Each = ItemWeights.Find(Form);
		if (!Each)
		{
			FItemRecordInfo Info;
			Each = &ItemWeights.Add(Form, CEWorld::ReadItem(*Data, Form, Info) ? FMath::Max(0.f, Info.Weight) : 0.f);
		}
		Weight += *Each * Entry.Count;
	}
	return Weight;
}

float ACECharacter::GetCarryCapacity() const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const float Base = Scripts ? Scripts->GetGameSettingFloat(TEXT("fAVDCarryWeightBase"), 200.f) : 200.f;
	const float Mult = Scripts ? Scripts->GetGameSettingFloat(TEXT("fAVDCarryWeightMult"), 10.f) : 10.f;
	const float Strength = CombatValue(FFormKey(FName(TEXT("Fallout4.esm")), 0x2C2));
	// (CombatValue of CarryWeight itself: what's been added to it, over its base.)
	const FFormKey CarryWeight(FName(TEXT("Fallout4.esm")), 0x2DC);
	const float Added = Scripts ? Scripts->GetActorValue(GetScriptReference(), CarryWeight) - Scripts->GetActorBaseValue(GetScriptReference(), CarryWeight) : 0.f;
	return FMath::Max(0.f, Base + Mult * Strength + Added + GetEquipmentEffects().ValueOf(CarryWeight));
}

void ACECharacter::TickEncumbrance()
{
	NextEncumbranceCheck = GetWorld()->GetTimeSeconds() + 0.5;
	UpdateSpeedMult();
	const bool bOver = !(!IsNpc() && IsGodMode()) && GetCarriedWeight() > GetCarryCapacity();
	if (bOver == bOverEncumbered) return;
	bOverEncumbered = bOver;
	SetGait(bSprintGait || bSprintHeld);
	UE_LOG(LogCommonwealth, Log, TEXT("Carry weight: %.0f / %.0f: %s"), GetCarriedWeight(), GetCarryCapacity(), bOver ? TEXT("over-encumbered") : TEXT("can run again"));
	// Told once, as it happens (the server tells the owner).
	if (bOver && HasAuthority())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FString Text = Scripts ? Scripts->GetGameSettingString(TEXT("sOverEncumbered")) : FString();
		if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetController()))
		{
			PC->ClientNotification(Text.IsEmpty() || Text == TEXT("?") ? TEXT("You are carrying too much to be able to run.") : Text);
		}
	}
}
