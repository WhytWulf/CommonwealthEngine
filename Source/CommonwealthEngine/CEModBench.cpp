// SPDX-License-Identifier: MIT
// Weapon and armour workbenches (FURN WBDT 2 / 7): the game's Interface/ExamineMenu.swf run by the ActionScript player
// as the game runs it - its lists (InventoryListObject: what the player carries for this bench; ModSlotListObject:
// the chosen item's slots; ModListObject: what fits the chosen slot; RequirementsListObject: what the chosen mod
// takes) filled and refreshed (entryList, RefreshList), and its BGSCodeObj calls answered (SwitchBaseItem,
// FillModPartArray, SwitchMod, UpdateRequirements, CheckRequirements, StartBuildConfirm / ConfirmBuild, HideMenu).
// The server makes the mod: it checks the recipe's conditions (perks), takes the components from the player and their
// settlement's workbench (junk broken down, as building does) or uses up a loose mod, gives back the loose mod of what
// came off, and fits it (ACECharacter::CraftedMods, by kind of item; replicated and saved).
#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEInterface.h"
#include "CommonwealthEngine.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEModCrafting.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshop.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/GameInstance.h"
#include "TimerManager.h"

using namespace CEUI::As3;

namespace
{
	const TCHAR* ExamineMenuName = TEXT("ExamineMenu");
	/** How far from the workbench its menu stays usable (cm). */
	constexpr double ModBenchReach = 600.0;
	/** HasPerk (a recipe's perk requirement). */
	constexpr uint16 HasPerkFunction = 448;

	TSharedPtr<const FCEGameData> ModBenchData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** The menu: the ExamineMenu on the movie's root (BaseInstance). */
	FValue ExamineMenuOf(FMoviePlayer& Player)
	{
		FVm& Vm = Player.GetVm();
		const FValue Root = Player.GetPath(TEXT("root1"));
		const FValue Base = Vm.Get(Root, TEXT("BaseInstance"));
		return Base.IsObject() ? Base : Root;
	}

	/** What the player carries, as a stock (item -> count). */
	TMap<FFormKey, int32> CarriedStock(const ACECharacter& Who)
	{
		TMap<FFormKey, int32> Out;
		for (const FCEInventoryItem& I : Who.GetInventory()) if (I.Count > 0) Out.FindOrAdd(I.Item.ToKey()) += I.Count;
		return Out;
	}

	/** A recipe's perk requirements, by name ("Gun Nut 2"). */
	FString PerksNeeded(const FCEGameData& Data, const CEModCrafting::FRecipe& Recipe)
	{
		TArray<FString> Out;
		for (const FCondition& C : Recipe.Conditions)
		{
			if (C.Function != HasPerkFunction || C.Param1Form.IsNull()) continue;
			FString Name = Data.GetDisplayName(C.Param1Form);
			Out.AddUnique(Name.IsEmpty() ? C.Param1Form.ToString() : Name);
		}
		return FString::Join(Out, TEXT(", "));
	}
}

// ------------------------------------------------------------------------------------------------ server

bool ACEPlayerController::StartModBench(const FFormKey& Reference, const FFormKey& Base, const FVector& Where)
{
	if (!HasAuthority()) return false;
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	const CEModCrafting::EBench Bench = Data ? CEModCrafting::BenchType(*Data, Base) : CEModCrafting::EBench::None;
	if (Bench == CEModCrafting::EBench::None) return false;
	// Using a bench is sitting in it, for scripts: OnSit now, OnGetUp when the menu closes (ECO packs its Universal
	// Workbench up on OnGetUp). One still open is left first.
	UCEScriptSubsystem* const SitScripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const ACECharacter* const Sitter = Cast<ACECharacter>(GetPawn());
	if (SitScripts && Sitter && ModBenchSession != 0 && !ModBenchReference.IsNull()) SitScripts->NotifyFurniture(Sitter->GetScriptReference(), ModBenchReference, false);
	static int32 Sessions = 0;
	ModBenchSession = ++Sessions;
	ModBenchReference = Reference;
	if (SitScripts && Sitter && !Reference.IsNull()) SitScripts->NotifyFurniture(Sitter->GetScriptReference(), Reference, true);
	ModBenchWhere = Where;
	ModBenchType = uint8(Bench);
	ModBenchBase = Base;
	// Its settlement's components, when it stands in one.
	ModBenchWorkbench = FFormKey();
	if (UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
	{
		if (const CEWorkshop::FWorkshop* W = Ws->FindWorkshopAt(Where)) ModBenchWorkbench = W->Workbench;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Workbench: %s uses %s (%s bench, settlement workbench %s)"), *GetName(), *Reference.ToString(),
		Bench == CEModCrafting::EBench::Weapons ? TEXT("weapons") : Bench == CEModCrafting::EBench::Armor ? TEXT("armour") : TEXT("crafting"), *ModBenchWorkbench.ToString());
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnMenuOpenClose(ExamineMenuName, true);
	if (CEModCrafting::IsCraftingBench(Bench)) SendCraftBench();
	else SendModBench();
	return true;
}

void ACEPlayerController::SendModBench()
{
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Data || !Scripts || !Me || ModBenchSession == 0) return;
	TArray<FCEInventoryItem> Stock;
	if (!ModBenchWorkbench.IsNull())
	{
		for (const TPair<FFormKey, int32>& S : Scripts->ReferenceContents(ModBenchWorkbench)) if (S.Value > 0) Stock.Add({ FCEFormRef(S.Key), S.Value });
	}
	// What the player can't make yet, of what fits what they carry (the conditions are the server's to judge).
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const TMap<FFormKey, int32> Carried = CarriedStock(*Me);
	TArray<FCEFormRef> Locked;
	TArray<FString> Needs;
	TSet<FFormKey> Seen;
	for (const TPair<FFormKey, int32>& Item : Carried)
	{
		if (!CEModCrafting::IsForBench(*Data, Item.Key, CEModCrafting::EBench(ModBenchType))) continue;
		Scripts->SetConditionItemKeywords(CEModCrafting::ItemKeywords(*Data, *Catalog, Item.Key, Me->CraftedModsOf(Item.Key)));
		for (const CEModCrafting::FSlot& Slot : CEModCrafting::SlotsOf(*Data, *Catalog, Item.Key, Me->CraftedModsOf(Item.Key), [&Carried](const FFormKey& L) { return Carried.Contains(L); }))
		{
			for (const FFormKey& Mod : Slot.Options)
			{
				if (Seen.Contains(Mod)) continue;
				Seen.Add(Mod);
				const TArray<CEModCrafting::FRecipe>* Recipes = Catalog->Recipes.Find(Mod);
				if (!Recipes) continue;
				bool bAny = false;
				for (const CEModCrafting::FRecipe& R : *Recipes) if (R.Conditions.IsEmpty() || Scripts->PlayerConditionsHold(R.Conditions)) { bAny = true; break; }
				if (bAny) continue;
				Locked.Add(FCEFormRef(Mod));
				Needs.Add(PerksNeeded(*Data, (*Recipes)[0]));
			}
		}
	}
	Scripts->SetConditionItemKeywords({});
	ClientShowModBench(ModBenchSession, ModBenchType, Stock, Locked, Needs, !ModBenchWorkbench.IsNull());
}

void ACEPlayerController::ServerCraftMod_Implementation(int32 Session, FCEFormRef ItemRef, FCEFormRef ModRef)
{
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Data || !Scripts || !Me || Session != ModBenchSession || Session == 0) return;
	if (!ModBenchReference.IsNull() && FVector::Dist(Me->GetActorLocation(), ModBenchWhere) > ModBenchReach) { ClientNotification(TEXT("Too far from the workbench")); return; }
	const FFormKey Item = ItemRef.ToKey(), Mod = ModRef.ToKey();
	if (CEWorld::InventoryCount(Me->GetInventory(), Item) <= 0 || !CEModCrafting::IsForBench(*Data, Item, CEModCrafting::EBench(ModBenchType))) return;
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const CEModCrafting::FMod* M = Catalog->FindMod(Mod);
	if (!M) return;
	TMap<FFormKey, int32> Carried = CarriedStock(*Me);
	const TArray<FFormKey> Chosen = Me->CraftedModsOf(Item);
	const CEModCrafting::FSlot* Slot = nullptr;
	const TArray<CEModCrafting::FSlot> Slots = CEModCrafting::SlotsOf(*Data, *Catalog, Item, Chosen, [&Carried](const FFormKey& L) { return Carried.Contains(L); });
	for (const CEModCrafting::FSlot& S : Slots) if (S.Options.Contains(Mod)) { Slot = &S; break; }
	if (!Slot) { ClientNotification(TEXT("That doesn't fit")); return; }
	if (Slot->Current == Mod) return;

	// Its loose mod if the player has one, else a recipe they can make.
	if (!M->Info.LooseMod.IsNull() && Carried.FindRef(M->Info.LooseMod) > 0)
	{
		Me->RemoveItem(M->Info.LooseMod, 1);
	}
	else
	{
		const CEModCrafting::FRecipe* Recipe = nullptr;
		if (const TArray<CEModCrafting::FRecipe>* Recipes = Catalog->Recipes.Find(Mod))
		{
			Scripts->SetConditionItemKeywords(CEModCrafting::ItemKeywords(*Data, *Catalog, Item, Chosen));
			for (const CEModCrafting::FRecipe& R : *Recipes) if (R.Conditions.IsEmpty() || Scripts->PlayerConditionsHold(R.Conditions)) { Recipe = &R; break; }
			Scripts->SetConditionItemKeywords({});
		}
		if (!Recipe) { ClientNotification(TEXT("You don't meet the requirements")); return; }
		if (Recipe->Components.Num() && !PayBenchComponents(*Me, Recipe->Components)) { ClientNotification(TEXT("Not enough components")); return; }
	}
	// What came off comes back as its loose mod.
	if (const CEModCrafting::FMod* Old = Catalog->FindMod(Slot->Current); Old && !Old->Info.LooseMod.IsNull()) Me->AddItem(Old->Info.LooseMod, 1);
	Me->SetCraftedMods(Item, CEModCrafting::WithMod(*Data, Chosen, Mod));
	UE_LOG(LogCommonwealth, Log, TEXT("Workbench: %s fits %s (%s) to %s in place of %s"), *GetName(), *M->Name, *Mod.ToString(), *Item.ToString(), *Slot->Current.ToString());
	SendModBench();
}

bool ACEPlayerController::PayBenchComponents(ACECharacter& Me, const TArray<TPair<FFormKey, int32>>& Components)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return false;
	if (Components.IsEmpty() || ACECharacter::IsGodMode()) return true; // tgm: crafting is free
	const TMap<FFormKey, int32> Carried = CarriedStock(Me);
	// From the settlement's workbench first, then what the player carries (junk broken down as needed).
	TMap<FFormKey, int32> Empty;
	TMap<FFormKey, int32>& Bench = ModBenchWorkbench.IsNull() ? Empty : Scripts->ReferenceContents(ModBenchWorkbench);
	TMap<FFormKey, int32> Stock = Bench;
	for (const TPair<FFormKey, int32>& C : Carried) Stock.FindOrAdd(C.Key) += C.Value;
	const TMap<FFormKey, int32> Before = Stock;
	UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
	const CEWorkshop::FCatalog* Junk = Ws ? Ws->GetCatalog() : nullptr;
	bool bPaid = false;
	if (Junk) bPaid = CEWorkshop::Pay(*Junk, Stock, Components);
	else
	{
		bPaid = true;
		for (const TPair<FFormKey, int32>& C : Components) bPaid &= Stock.FindRef(C.Key) >= C.Value;
		if (bPaid) for (const TPair<FFormKey, int32>& C : Components) Stock.FindOrAdd(C.Key) -= C.Value;
	}
	if (!bPaid) return false;
	for (const TPair<FFormKey, int32>& Was : Before)
	{
		int32 Used = Was.Value - Stock.FindRef(Was.Key);
		if (Used <= 0) continue;
		int32& InBench = Bench.FindOrAdd(Was.Key);
		const int32 FromBench = FMath::Min(InBench, Used);
		InBench -= FromBench;
		if (InBench <= 0) Bench.Remove(Was.Key);
		Used -= FromBench;
		if (Used > 0) Me.RemoveItem(Was.Key, Used);
	}
	// Junk broken down: what wasn't needed goes to the workbench (or back to the player, with none).
	for (const TPair<FFormKey, int32>& Now : Stock)
	{
		const int32 Extra = Now.Value - Before.FindRef(Now.Key);
		if (Extra <= 0) continue;
		if (ModBenchWorkbench.IsNull()) Me.AddItem(Now.Key, Extra);
		else Bench.FindOrAdd(Now.Key) += Extra;
	}
	return true;
}

void ACEPlayerController::ServerStoreAllJunk_Implementation(int32 Session)
{
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Data || !Scripts || !Me || Session != ModBenchSession || Session == 0 || ModBenchWorkbench.IsNull()) return;
	if (!ModBenchReference.IsNull() && FVector::Dist(Me->GetActorLocation(), ModBenchWhere) > ModBenchReach) { ClientNotification(TEXT("Too far from the workbench")); return; }
	// Every piece of junk the player carries goes into the settlement's workbench.
	TMap<FFormKey, int32>& Bench = Scripts->ReferenceContents(ModBenchWorkbench);
	int32 Stored = 0;
	for (const TPair<FFormKey, int32>& C : CarriedStock(*Me))
	{
		FItemRecordInfo Info;
		if (!CEWorld::ReadItem(*Data, C.Key, Info) || Info.Kind != EItemKind::Junk) continue;
		const int32 Removed = Me->RemoveItem(C.Key, C.Value);
		if (Removed <= 0) continue;
		Bench.FindOrAdd(C.Key) += Removed;
		Stored += Removed;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Workbench: %s stored %d junk in %s"), *GetName(), Stored, *ModBenchWorkbench.ToString());
	if (Stored > 0) ClientNotification(FString::Printf(TEXT("%d junk stored in the workshop"), Stored));
	SendModBench();
}

void ACEPlayerController::ServerEndModBench_Implementation(int32 Session)
{
	if (Session != ModBenchSession || Session == 0) return;
	ModBenchSession = 0;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		Scripts->OnMenuOpenClose(ExamineMenuName, false);
		if (const ACECharacter* Me = Cast<ACECharacter>(GetPawn()); Me && !ModBenchReference.IsNull()) Scripts->NotifyFurniture(Me->GetScriptReference(), ModBenchReference, false);
	}
}

void ACEPlayerController::modbench(int32 bArmor)
{
	if (!HasAuthority() || !GetPawn()) return;
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	if (!Data) return;
	// Any furniture of that type will do for its type.
	const uint32 Furn = CEData::MakeTag("FURN");
	for (const FFormKey& Form : Data->GetDatabase().GetFormsOfType(Furn))
	{
		if (CEModCrafting::BenchType(*Data, Form) == (bArmor ? CEModCrafting::EBench::Armor : CEModCrafting::EBench::Weapons))
		{
			StartModBench(FFormKey(), Form, GetPawn()->GetActorLocation());
			return;
		}
	}
	UE_LOG(LogCommonwealth, Warning, TEXT("modbench: no such workbench in the data"));
}

// ------------------------------------------------------------------------------------------------ client: the menu

void ACEPlayerController::ClientShowModBench_Implementation(int32 Session, uint8 Bench, const TArray<FCEInventoryItem>& Stock, const TArray<FCEFormRef>& Locked, const TArray<FString>& LockedNeeds, bool bCanStoreJunk)
{
	bModBenchCanStoreJunk = bCanStoreJunk;
	if (Session == 0) { CloseModMenu(false); return; }
	const bool bNew = Session != ShownModBench;
	ShownModBench = Session;
	ShownModBenchType = Bench;
	ModBenchStock.Reset();
	for (const FCEInventoryItem& S : Stock) ModBenchStock.FindOrAdd(S.Item.ToKey()) += S.Count;
	ModBenchLocked.Reset();
	for (int32 i = 0; i < Locked.Num(); ++i) ModBenchLocked.Add(Locked[i].ToKey(), LockedNeeds.IsValidIndex(i) ? LockedNeeds[i] : FString());
	if (bNew || !CustomMenus || !CustomMenus->IsOpen(ExamineMenuName))
	{
		ModMenuItem = ModMenuSlot = ModMenuMod = INDEX_NONE;
		ModMenuInventoryMode = std::numeric_limits<double>::quiet_NaN();
		OpenModMenu();
	}
	else
	{
		// (After a build: what the item has now, and what's left to build with - a moment later, the character's
		// replicated mods and inventory having arrived.)
		const TWeakObjectPtr<ACEPlayerController> Weak(this);
		GetWorld()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [Weak]() { if (Weak.IsValid()) Weak->RefreshModMenu(); }));
	}
}

void ACEPlayerController::OpenModMenu()
{
	if (!CustomMenus) return;
	if (!CustomMenus->IsOpen(ExamineMenuName) && !CustomMenus->Open(ExamineMenuName, ExamineMenuName, 0x04 | 0x08, 6))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Workbench: the ExamineMenu movie wouldn't open"));
		ServerEndModBench(ShownModBench);
		ShownModBench = 0;
		return;
	}
	FMoviePlayer* P = CustomMenus->GetPlayer(ExamineMenuName);
	if (!P) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = ExamineMenuOf(*P);
	FValue Code = Vm.Get(Menu, TEXT("BGSCodeObj"));
	if (!Code.IsObject())
	{
		Code = FValue::Object(Vm.NewObject());
		Vm.Set(Menu, TEXT("BGSCodeObj"), Code);
	}
	const TWeakObjectPtr<ACEPlayerController> Weak(this);
	auto Method = [&Vm, &Code](const TCHAR* Name, FNative Native) { Vm.Set(Code, Name, FValue::Object(Vm.NewNative(Name, MoveTemp(Native)))); };
	auto Arg = [](TArrayView<const FValue> Args, int32 i) { return Args.IsValidIndex(i) ? Args[i] : FValue::Undefined(); };
	auto Soon = [Weak](TFunction<void(ACEPlayerController&)> Work)
	{
		if (!Weak.IsValid()) return;
		Weak->GetWorld()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(Weak.Get(), [Weak, Work = MoveTemp(Work)]() { if (Weak.IsValid()) Work(*Weak); }));
	};
	// The list objects are the menu's own (it hands them over here; they're read off it when needed).
	Method(TEXT("RegisterComponents"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.RefreshModMenu(); }); return FValue::Undefined(); });
	Method(TEXT("SwitchBaseItem"), [Weak](FVm& V, const FValue&, TArrayView<const FValue>)
	{
		if (!Weak.IsValid()) return FValue::Undefined();
		FMoviePlayer* Pl = Weak->CustomMenus ? Weak->CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
		if (!Pl) return FValue::Undefined();
		const FValue M = ExamineMenuOf(*Pl);
		int32 Index = V.ToInt(V.Get(V.Get(M, TEXT("InventoryListObject")), TEXT("selectedIndex")));
		if (Index < 0) Index = V.ToInt(V.Get(V.Get(V.Get(M, TEXT("InventoryBase_mc")), TEXT("InventoryList_mc")), TEXT("selectedIndex")));
		// (Now: the menu looks at the slots straight after.)
		if (!Weak->IsCraftMenu()) Weak->ModMenuSelectItem(Index);
		return FValue::Undefined();
	});
	Method(TEXT("FillModPartArray"), [Weak, Arg](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (!Weak.IsValid()) return FValue::Undefined();
		FMoviePlayer* Pl = Weak->CustomMenus ? Weak->CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
		if (!Pl) return FValue::Undefined();
		const FValue M = ExamineMenuOf(*Pl);
		const int32 Slot = V.ToInt(V.Get(V.Get(M, TEXT("ModSlotListObject")), TEXT("selectedIndex")));
		if (Weak->IsCraftMenu()) Weak->CraftMenuFillRecipes(Slot);
		else Weak->ModMenuFillMods(Slot);
		return FValue::Undefined();
	});
	Method(TEXT("SwitchMod"), [Weak, Arg](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (Weak.IsValid()) Weak->ModMenuMod = V.ToInt(Arg(Args, 0));
		return FValue::Undefined();
	});
	Method(TEXT("UpdateRequirements"), [Weak](FVm&, const FValue&, TArrayView<const FValue>)
	{
		if (Weak.IsValid()) { if (Weak->IsCraftMenu()) Weak->CraftMenuFillRequirements(); else Weak->ModMenuFillRequirements(); }
		return FValue::Undefined();
	});
	Method(TEXT("CheckRequirements"), [Weak](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(Weak.IsValid() && (Weak->IsCraftMenu() ? Weak->CraftMenuCanBuild() : Weak->ModMenuCanBuild())); });
	for (const TCHAR* Build : { TEXT("StartBuildConfirm"), TEXT("ConfirmBuild") })
	{
		Method(Build, [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { if (PC.IsCraftMenu()) PC.CraftMenuBuild(); else PC.ModMenuBuild(); }); return FValue::Undefined(); });
	}
	// Store All Junk (the menu's alternate button, R).
	Method(TEXT("OnAlternateButton"), [Weak](FVm&, const FValue&, TArrayView<const FValue>)
	{
		if (Weak.IsValid() && Weak->bModBenchCanStoreJunk && !Weak->IsCraftMenu()) Weak->ServerStoreAllJunk(Weak->ShownModBench);
		return FValue::Undefined();
	});
	Method(TEXT("HideMenu"), [Soon](FVm&, const FValue&, TArrayView<const FValue>) { Soon([](ACEPlayerController& PC) { PC.CloseModMenu(true); }); return FValue::Undefined(); });
	Method(TEXT("PlaySound"), [Weak, Arg](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (UCEAudioSubsystem* Audio = Weak.IsValid() ? UCEAudioSubsystem::Get(Weak.Get()) : nullptr) Audio->PlayEditorId(V.ToString(Arg(Args, 0)));
		return FValue::Undefined();
	});
	// Backing out of a mod: (nothing was previewed to undo) the menu's queued step back, which the game runs when done.
	Method(TEXT("RevertChanges"), [Soon](FVm&, const FValue&, TArrayView<const FValue>)
	{
		Soon([](ACEPlayerController& PC)
		{
			FMoviePlayer* Pl = PC.CustomMenus ? PC.CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
			if (!Pl) return;
			Pl->GetVm().CallMethod(ExamineMenuOf(*Pl), TEXT("ExecuteQueuedActions"), {}, true);
			Pl->GetVm().ReportError(TEXT("workbench ExecuteQueuedActions"));
			PC.ModMenuEnsureSelection();
		});
		return FValue::Undefined();
	});
	// The 3D item's zoom (CEItemPreview.cpp).
	Method(TEXT("ZoomIn"), [Weak](FVm&, const FValue&, TArrayView<const FValue>) { if (Weak.IsValid()) Weak->PreviewZoom = FMath::Max(0.5f, Weak->PreviewZoom * 0.85f); return FValue::Undefined(); });
	Method(TEXT("ZoomOut"), [Weak](FVm&, const FValue&, TArrayView<const FValue>) { if (Weak.IsValid()) Weak->PreviewZoom = FMath::Min(1.6f, Weak->PreviewZoom / 0.85f); return FValue::Undefined(); });
	for (const TCHAR* Quiet : { TEXT("ShowItem"), TEXT("RemoveHighlight"), TEXT("SendTutorialEvent"),
		TEXT("StartRotate"), TEXT("EndRotate"), TEXT("SetName"), TEXT("ScrapItem"), TEXT("ToggleItemEquipped"), TEXT("OnBuildFailed"),
		TEXT("StartItemSelection"), TEXT("RepairSelectedItem"), TEXT("SetItemSelectValuesForComponents"), TEXT("ItemSelect"), TEXT("onAcceptPress"), TEXT("onCancelPress") })
	{
		Method(Quiet, [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Undefined(); });
	}
	for (const TCHAR* No : { TEXT("ToggleFavoriteMod"), TEXT("ShouldShowTagForSearchButton"), TEXT("IsSelectedItemEquipped"), TEXT("CanRepairSelectedItem") })
	{
		Method(No, [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(false); });
	}
	// The game's keys: E modifies and builds, Tab (Cancel) backs out, W / S move along the list.
	CustomMenus->SetKeyHook(ExamineMenuName, [Weak](const FKey& Key)
	{
		ACEPlayerController* PC = Weak.Get();
		FMoviePlayer* Player = PC && PC->CustomMenus ? PC->CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
		if (!Player) return false;
		// (E presses the chosen row, as Enter: the menu's onItemPressed modifies, picks a slot, builds.)
		if (Key == EKeys::E || Key == EKeys::Enter)
		{
			// (Recipes: the list's press doesn't reach the menu in its cooking mode - its button, as a click does.)
			Player->KeyDown(13, 13, false, false, false);
			Player->KeyUp(13, 13, false, false, false);
			PC->ModMenuEnsureSelection();
			return true;
		}
		// (W / S move along the list as the arrows do.)
		if (Key == EKeys::W || Key == EKeys::S)
		{
			const int32 Code = Key == EKeys::S ? 40 : 38;
			Player->KeyDown(Code, Code, false, false, false);
			Player->KeyUp(Code, Code, false, false, false);
			return true;
		}
		if (Key == EKeys::R)
		{
			if (PC->bModBenchCanStoreJunk && !PC->IsCraftMenu()) PC->ServerStoreAllJunk(PC->ShownModBench);
			return true;
		}
		const TCHAR* Event = Key == EKeys::Tab || Key == EKeys::Escape ? TEXT("Cancel") : nullptr;
		if (!Event) return Key == EKeys::A || Key == EKeys::D; // (rotating the item: there's none shown)
		FVm& V = Player->GetVm();
		const FValue Args[] = { FValue::String(Event), FValue::Bool(false) };
		V.CallMethod(ExamineMenuOf(*Player), TEXT("ProcessUserEvent"), Args, true);
		V.ReportError(TEXT("workbench keys"));
		PC->ModMenuEnsureSelection();
		return true;
	});
	CustomMenus->SetOnClose(ExamineMenuName, [Weak]()
	{
		if (!Weak.IsValid() || Weak->ShownModBench == 0) return;
		Weak->ServerEndModBench(Weak->ShownModBench);
		Weak->ShownModBench = 0;
	});
	// Keyboard and mouse (PlatformChangeEvent.PLATFORM_PC_KB_MOUSE): its button hints show PC keys, not a pad's.
	{
		const FValue Args[] = { FValue::Int(0), FValue::Bool(false) };
		Vm.CallMethod(Menu, TEXT("SetPlatform"), Args, true);
		Vm.ReportError(TEXT("workbench SetPlatform"));
	}
	// In a settlement the game offers Store All Junk on the alternate button.
	if (!IsCraftMenu())
	{
		const TSharedPtr<const FCEGameData> D = ModBenchData(*this);
		Vm.Set(Menu, TEXT("alternateButtonText"), FValue::String(D ? D->Translate(TEXT("$StoreAllJunk")) : FString(TEXT("STORE ALL JUNK"))));
		Vm.Set(Menu, TEXT("alternateTextEnabled"), FValue::Bool(bModBenchCanStoreJunk));
		// (No scrapping here - that's workshop mode's; R is Store All Junk.)
		Vm.Set(Menu, TEXT("showScrapButton"), FValue::Bool(false));
	}
	// The menu registers its lists itself (vanilla: when the game asks it to).
	Vm.CallMethod(Menu, TEXT("RegisterComponents"), {}, true);
	Vm.ReportError(TEXT("workbench RegisterComponents"));
	// Each list's filter (the game's to set: nothing shows through a filter of 0).
	for (const TCHAR* ListName : { TEXT("InventoryListObject"), TEXT("ModSlotListObject"), TEXT("ComponentsListObject"), TEXT("ModListObject"),
		TEXT("MiscItemListObject"), TEXT("RequirementsListObject"), TEXT("CurrentModsListObject") })
	{
		const FValue Filter = FValue::Object(Vm.NewObject());
		Vm.Set(Filter, TEXT("itemFilter"), FValue::Number(4294967295.0));
		Vm.Set(Filter, TEXT("onlyCraftable"), FValue::Bool(false));
		Vm.Set(Vm.Get(Menu, ListName), TEXT("filterer"), Filter);
		Vm.ReportError(ListName);
	}
	if (IsCraftMenu())
	{
		// Recipes by category: the menu's cooking mode (the game's chemistry station and cooking alike).
		Vm.CallMethod(Menu, TEXT("CookingMode"), {}, true);
		Vm.ReportError(TEXT("crafting CookingMode"));
		RefreshCraftMenu(true);
		return;
	}
	RefreshModMenu();
}

void ACEPlayerController::RefreshModMenu()
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	if (!P || !Me || !Data) return;
	if (IsCraftMenu()) { RefreshCraftMenu(false); return; }
	FVm& Vm = P->GetVm();
	const FValue Menu = ExamineMenuOf(*P);
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const TMap<FFormKey, int32> Carried = CarriedStock(*Me);

	// What the player carries for this bench that can take a mod, by name.
	const FFormKey Was = ModMenuItems.IsValidIndex(ModMenuItem) ? ModMenuItems[ModMenuItem] : FFormKey();
	struct FRow { FFormKey Item; FString Name; int32 Count; };
	TArray<FRow> Rows;
	for (const TPair<FFormKey, int32>& C : Carried)
	{
		if (!CEModCrafting::IsForBench(*Data, C.Key, CEModCrafting::EBench(ShownModBenchType))) continue;
		if (CEModCrafting::SlotsOf(*Data, *Catalog, C.Key, Me->CraftedModsOf(C.Key), [&Carried](const FFormKey& L) { return Carried.Contains(L); }).IsEmpty()) continue;
		FString Name = Me->ItemNameOf(C.Key);
		if (Name.IsEmpty()) Name = Data->GetDisplayName(C.Key);
		Rows.Add({ C.Key, Name.IsEmpty() ? C.Key.ToString() : Name, C.Value });
	}
	Rows.Sort([](const FRow& A, const FRow& B) { return A.Name < B.Name; });
	ModMenuItems.Reset();
	TArray<FValue> Entries;
	for (const FRow& R : Rows)
	{
		ModMenuItems.Add(R.Item);
		FItemRecordInfo Info;
		CEWorld::ReadItem(*Data, R.Item, Info);
		const FValue E = FValue::Object(Vm.NewObject());
		Vm.Set(E, TEXT("text"), FValue::String(R.Name));
		Vm.Set(E, TEXT("count"), FValue::Number(R.Count));
		Vm.Set(E, TEXT("equipState"), FValue::Number(Me->IsEquipped(R.Item) ? 1 : 0));
		Vm.Set(E, TEXT("enabled"), FValue::Bool(true));
		Vm.Set(E, TEXT("filterFlag"), FValue::Number(4294967295.0));
		Vm.Set(E, TEXT("favorite"), FValue::Bool(false));
		Vm.Set(E, TEXT("taggedForSearch"), FValue::Bool(false));
		// The star: a legendary mod on the player's item (CEInterface::IsLegendary).
		Vm.Set(E, TEXT("isLegendary"), FValue::Bool(CEInterface::IsLegendary(Data, R.Item, Me->ItemModsOf(R.Item))));
		Vm.Set(E, TEXT("bestInClass"), FValue::Bool(false));
		Vm.Set(E, TEXT("hasLooseMod"), FValue::Bool(false));
		Vm.Set(E, TEXT("hasRequired"), FValue::Bool(true));
		TArray<FValue> Card;
		auto CardRow = [&Vm, &Card](const TCHAR* Label, double Value)
		{
			const FValue C = FValue::Object(Vm.NewObject());
			Vm.Set(C, TEXT("text"), FValue::String(Label));
			Vm.Set(C, TEXT("value"), FValue::Number(Value));
			Vm.Set(C, TEXT("difference"), FValue::Number(0));
			Card.Add(C);
		};
		if (Info.Kind == EItemKind::Weapon) CardRow(TEXT("$dmg"), Info.Damage);
		if (Info.Kind == EItemKind::Apparel) CardRow(TEXT("$dr"), Info.ArmorRating);
		CardRow(TEXT("$wt"), FMath::RoundToDouble(Info.Weight * 10.0) / 10.0);
		CardRow(TEXT("$val"), Info.Value);
		Vm.Set(E, TEXT("ItemCardInfoList"), FValue::Object(Vm.NewArray(Card)));
		Entries.Add(E);
	}
	const FValue InventoryObject = Vm.Get(Menu, TEXT("InventoryListObject"));
	Vm.Set(InventoryObject, TEXT("entryList"), FValue::Object(Vm.NewArray(Entries)));
	int32 Select = ModMenuItems.IndexOfByKey(Was);
	if (Select == INDEX_NONE && ModMenuItems.Num()) Select = 0;
	Vm.Set(InventoryObject, TEXT("selectedIndex"), FValue::Number(Select));
	Vm.CallMethod(InventoryObject, TEXT("RefreshList"), {}, true);
	Vm.ReportError(TEXT("workbench items"));
	const FValue List = Vm.Get(Vm.Get(Menu, TEXT("InventoryBase_mc")), TEXT("InventoryList_mc"));
	const double Mode = Vm.ToNumber(Vm.Get(Menu, TEXT("eMode")));
	// (Its mode constants are private: the one it opens in is the inventory's.)
	if (ModMenuInventoryMode != ModMenuInventoryMode) ModMenuInventoryMode = Mode;
	const double InventoryMode = ModMenuInventoryMode;
	if (Mode == InventoryMode && Select != INDEX_NONE)
	{
		Vm.Set(List, TEXT("selectedIndex"), FValue::Number(Select));
		Vm.ReportError(TEXT("workbench item selection"));
	}
	ModMenuSelectItem(Select);
	// In the middle of choosing a mod (just built one): its list and what the next takes.
	if (Mode != InventoryMode && ModMenuSlot != INDEX_NONE)
	{
		ModMenuFillMods(ModMenuSlot);
		const FValue ModObject = Vm.Get(Menu, TEXT("ModListObject"));
		Vm.CallMethod(ModObject, TEXT("RefreshList"), {}, true);
		Vm.ReportError(TEXT("workbench mods refresh"));
		ModMenuFillRequirements();
		Vm.CallMethod(Menu, TEXT("UpdateButtons"), {}, true);
		Vm.ReportError(TEXT("workbench buttons"));
	}
	if (ModMenuItems.IsEmpty()) ClientNotification(ShownModBenchType == uint8(CEModCrafting::EBench::Armor) ? TEXT("You have nothing to modify here") : TEXT("You have no weapons to modify"));
	UE_LOG(LogCommonwealth, Log, TEXT("Workbench menu: %d items (mode %.0f)"), ModMenuItems.Num(), Mode);
}

void ACEPlayerController::ModMenuSelectItem(int32 Index)
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	if (!P || !Me || !Data) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = ExamineMenuOf(*P);
	if (Index != ModMenuItem) ModMenuSlot = INDEX_NONE;
	ModMenuItem = ModMenuItems.IsValidIndex(Index) ? Index : INDEX_NONE;
	ModMenuSlotPoints.Reset();
	TArray<FValue> SlotEntries, CurrentEntries;
	if (ModMenuItem != INDEX_NONE)
	{
		const FFormKey Item = ModMenuItems[ModMenuItem];
		const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
		const TMap<FFormKey, int32> Carried = CarriedStock(*Me);
		for (const CEModCrafting::FSlot& Slot : CEModCrafting::SlotsOf(*Data, *Catalog, Item, Me->CraftedModsOf(Item), [&Carried](const FFormKey& L) { return Carried.Contains(L); }))
		{
			ModMenuSlotPoints.Add(Slot.Point);
			const FValue S = FValue::Object(Vm.NewObject());
			Vm.Set(S, TEXT("text"), FValue::String(Slot.Name));
			Vm.Set(S, TEXT("enabled"), FValue::Bool(true));
			Vm.Set(S, TEXT("filterFlag"), FValue::Number(4294967295.0));
			SlotEntries.Add(S);
			const CEModCrafting::FMod* Current = Catalog->FindMod(Slot.Current);
			const FValue C = FValue::Object(Vm.NewObject());
			Vm.Set(C, TEXT("text"), FValue::String(Current ? Current->Name : FString(TEXT("$None"))));
			Vm.Set(C, TEXT("filterFlag"), FValue::Number(4294967295.0));
			CurrentEntries.Add(C);
		}
		FString Name = Me->ItemNameOf(Item);
		if (Name.IsEmpty()) Name = Data->GetDisplayName(Item);
		Vm.Set(Menu, TEXT("itemName"), FValue::String(Name));
		Vm.ReportError(TEXT("workbench item name"));
	}
	for (const TPair<const TCHAR*, TArray<FValue>*> L : { TPair<const TCHAR*, TArray<FValue>*>(TEXT("ModSlotListObject"), &SlotEntries), TPair<const TCHAR*, TArray<FValue>*>(TEXT("CurrentModsListObject"), &CurrentEntries) })
	{
		const FValue Object = Vm.Get(Menu, L.Key);
		Vm.Set(Object, TEXT("entryList"), FValue::Object(Vm.NewArray(*L.Value)));
		if (FCString::Strcmp(L.Key, TEXT("ModSlotListObject")) == 0)
		{
			const int32 Slot = ModMenuSlot != INDEX_NONE && ModMenuSlot < SlotEntries.Num() ? ModMenuSlot : 0;
			Vm.Set(Object, TEXT("selectedIndex"), FValue::Number(SlotEntries.Num() ? Slot : -1));
		}
		Vm.CallMethod(Object, TEXT("RefreshList"), {}, true);
		Vm.ReportError(L.Key);
	}
}

void ACEPlayerController::ModMenuFillMods(int32 SlotIndex)
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	if (!P || !Me || !Data || !ModMenuItems.IsValidIndex(ModMenuItem)) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = ExamineMenuOf(*P);
	const FFormKey Item = ModMenuItems[ModMenuItem];
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const TMap<FFormKey, int32> Carried = CarriedStock(*Me);
	const TArray<CEModCrafting::FSlot> Slots = CEModCrafting::SlotsOf(*Data, *Catalog, Item, Me->CraftedModsOf(Item), [&Carried](const FFormKey& L) { return Carried.Contains(L); });
	if (SlotIndex != ModMenuSlot) ModMenuMod = INDEX_NONE;
	ModMenuSlot = Slots.IsValidIndex(SlotIndex) ? SlotIndex : INDEX_NONE;
	ModMenuOptions.Reset();
	TArray<FValue> Entries;
	int32 CurrentIndex = INDEX_NONE;
	if (ModMenuSlot != INDEX_NONE)
	{
		const CEModCrafting::FSlot& Slot = Slots[ModMenuSlot];
		for (const FFormKey& Mod : Slot.Options)
		{
			const CEModCrafting::FMod& M = Catalog->Mods[Mod];
			const bool bCurrent = Mod == Slot.Current;
			const bool bLoose = !M.Info.LooseMod.IsNull() && Carried.FindRef(M.Info.LooseMod) > 0;
			if (bCurrent) CurrentIndex = ModMenuOptions.Num();
			ModMenuOptions.Add(Mod);
			const int32 Saved = ModMenuMod;
			ModMenuMod = ModMenuOptions.Num() - 1;
			const bool bCan = bCurrent || ModMenuCanBuild();
			ModMenuMod = Saved;
			const FValue E = FValue::Object(Vm.NewObject());
			Vm.Set(E, TEXT("text"), FValue::String(M.Name));
			Vm.Set(E, TEXT("description"), FValue::String(M.Description));
			Vm.Set(E, TEXT("currentMod"), FValue::Bool(bCurrent));
			Vm.Set(E, TEXT("equipState"), FValue::Number(bCurrent ? 1 : 0));
			Vm.Set(E, TEXT("hasLooseMod"), FValue::Bool(bLoose));
			Vm.Set(E, TEXT("hasRequired"), FValue::Bool(bCan));
			Vm.Set(E, TEXT("enabled"), FValue::Bool(true));
			Vm.Set(E, TEXT("count"), FValue::Number(bLoose ? Carried.FindRef(M.Info.LooseMod) : 0));
			Vm.Set(E, TEXT("filterFlag"), FValue::Number(4294967295.0));
			Vm.Set(E, TEXT("taggedForSearch"), FValue::Bool(false));
			Vm.Set(E, TEXT("modTaggedForSearch"), FValue::Bool(false));
			Vm.Set(E, TEXT("validUnshownMod"), FValue::Bool(false));
			Entries.Add(E);
		}
	}
	// Into the menu's own array (it reads it straight after), keeping the object.
	const FValue ModObject = Vm.Get(Menu, TEXT("ModListObject"));
	FValue Array = Vm.Get(ModObject, TEXT("entryList"));
	if (Array.IsObject())
	{
		const FValue Cut[] = { FValue::Number(0), Vm.Get(Array, TEXT("length")) };
		Vm.CallMethod(Array, TEXT("splice"), Cut, true);
		for (const FValue& E : Entries) { const FValue One[] = { E }; Vm.CallMethod(Array, TEXT("push"), One, true); }
	}
	else
	{
		Array = FValue::Object(Vm.NewArray(Entries));
		Vm.Set(ModObject, TEXT("entryList"), Array);
	}
	if (ModMenuMod == INDEX_NONE) ModMenuMod = CurrentIndex != INDEX_NONE ? CurrentIndex : (ModMenuOptions.Num() ? 0 : INDEX_NONE);
	Vm.Set(ModObject, TEXT("selectedIndex"), FValue::Number(ModMenuMod));
	Vm.ReportError(TEXT("workbench mods"));
}

bool ACEPlayerController::ModMenuCanBuild() const
{
	const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	if (!Me || !Data || !ModMenuOptions.IsValidIndex(ModMenuMod)) return false;
	const FFormKey Mod = ModMenuOptions[ModMenuMod];
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const CEModCrafting::FMod* M = Catalog->FindMod(Mod);
	if (!M) return false;
	if (!M->Info.LooseMod.IsNull() && CEWorld::InventoryCount(Me->GetInventory(), M->Info.LooseMod) > 0) return true;
	const CEModCrafting::FRecipe* Recipe = Catalog->FirstRecipe(Mod);
	if (!Recipe || ModBenchLocked.Contains(Mod)) return false;
	TMap<FFormKey, int32> Stock = ModBenchStock;
	for (const FCEInventoryItem& I : Me->GetInventory()) Stock.FindOrAdd(I.Item.ToKey()) += I.Count;
	UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
	const CEWorkshop::FCatalog* Junk = Ws ? Ws->GetCatalog() : nullptr;
	for (const TPair<FFormKey, int32>& C : Recipe->Components)
	{
		if ((Junk ? CEWorkshop::CountComponent(*Junk, Stock, C.Key) : Stock.FindRef(C.Key)) < C.Value) return false;
	}
	return true;
}

void ACEPlayerController::ModMenuFillRequirements()
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	if (!P || !Me || !Data) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = ExamineMenuOf(*P);
	TArray<FValue> Entries;
	auto Row = [&Vm, &Entries](const FString& Name, int32 Required, int32 Have, bool bPerk, bool bHasPerk)
	{
		const FValue E = FValue::Object(Vm.NewObject());
		Vm.Set(E, TEXT("text"), FValue::String(Name));
		Vm.Set(E, TEXT("name"), FValue::String(Name));
		Vm.Set(E, TEXT("requiredCount"), FValue::Number(Required));
		Vm.Set(E, TEXT("count"), FValue::Number(Have));
		Vm.Set(E, TEXT("accountedFor"), FValue::Bool(Have >= Required));
		Vm.Set(E, TEXT("isPerk"), FValue::Bool(bPerk));
		Vm.Set(E, TEXT("hasPerk"), FValue::Bool(bHasPerk));
		Vm.Set(E, TEXT("filterFlag"), FValue::Number(4294967295.0));
		Entries.Add(E);
	};
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const FFormKey Mod = ModMenuOptions.IsValidIndex(ModMenuMod) ? ModMenuOptions[ModMenuMod] : FFormKey();
	const CEModCrafting::FMod* M = Catalog->FindMod(Mod);
	const CEModCrafting::FRecipe* Recipe = M ? Catalog->FirstRecipe(Mod) : nullptr;
	const int32 Loose = M && !M->Info.LooseMod.IsNull() ? CEWorld::InventoryCount(Me->GetInventory(), M->Info.LooseMod) : 0;
	if (M && Loose > 0)
	{
		Row(Data->GetDisplayName(M->Info.LooseMod), 1, Loose, false, false);
	}
	else if (Recipe)
	{
		TMap<FFormKey, int32> Stock = ModBenchStock;
		for (const FCEInventoryItem& I : Me->GetInventory()) Stock.FindOrAdd(I.Item.ToKey()) += I.Count;
		UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
		const CEWorkshop::FCatalog* Junk = Ws ? Ws->GetCatalog() : nullptr;
		for (const TPair<FFormKey, int32>& C : Recipe->Components)
		{
			FString Name = Data->GetDisplayName(C.Key);
			Row(Name.IsEmpty() ? C.Key.ToString() : Name, C.Value, Junk ? CEWorkshop::CountComponent(*Junk, Stock, C.Key) : Stock.FindRef(C.Key), false, false);
		}
		if (const FString* Needs = ModBenchLocked.Find(Mod); Needs && !Needs->IsEmpty()) Row(*Needs, 1, 0, true, false);
	}
	if (Entries.IsEmpty()) Row(TEXT("$None"), 0, 0, false, false);
	const FValue Object = Vm.Get(Menu, TEXT("RequirementsListObject"));
	Vm.Set(Object, TEXT("entryList"), FValue::Object(Vm.NewArray(Entries)));
	Vm.CallMethod(Object, TEXT("RefreshList"), {}, true);
	Vm.ReportError(TEXT("workbench requirements"));
}

void ACEPlayerController::ModMenuEnsureSelection()
{
	// A list newly shown (the slots, the mods) with nothing chosen: its first row, as the game's keyboard does - a
	// moment later, once the menu's done switching.
	const TWeakObjectPtr<ACEPlayerController> Weak(this);
	GetWorld()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [Weak]()
	{
		FMoviePlayer* P = Weak.IsValid() && Weak->CustomMenus ? Weak->CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
		if (!P) return;
		FVm& Vm = P->GetVm();
		const FValue List = Vm.Get(Vm.Get(ExamineMenuOf(*P), TEXT("InventoryBase_mc")), TEXT("InventoryList_mc"));
		if (Vm.ToInt(Vm.Get(List, TEXT("selectedIndex"))) >= 0 || Vm.ToInt(Vm.Get(Vm.Get(List, TEXT("entryList")), TEXT("length"))) <= 0) return;
		P->KeyDown(40, 40, false, false, false);
		P->KeyUp(40, 40, false, false, false);
		Vm.ReportError(TEXT("workbench selection"));
	}));
}

void ACEPlayerController::ModMenuBuild()
{
	if (!ModMenuItems.IsValidIndex(ModMenuItem) || !ModMenuOptions.IsValidIndex(ModMenuMod) || ShownModBench == 0) return;
	if (!ModMenuCanBuild()) { ClientNotification(TEXT("You can't make that yet")); return; }
	ServerCraftMod(ShownModBench, FCEFormRef(ModMenuItems[ModMenuItem]), FCEFormRef(ModMenuOptions[ModMenuMod]));
}

void ACEPlayerController::CloseModMenu(bool bTellServer)
{
	const int32 Session = ShownModBench;
	ShownModBench = 0;
	if (CustomMenus) CustomMenus->Close(ExamineMenuName);
	if (bTellServer && Session) ServerEndModBench(Session);
}

void ACEPlayerController::modbenchkey(const FString& Action, int32 Index)
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(ExamineMenuName) : nullptr;
	if (Action.Equals(TEXT("item"), ESearchCase::IgnoreCase)) ModMenuSelectItem(Index);
	else if (Action.Equals(TEXT("slot"), ESearchCase::IgnoreCase)) ModMenuFillMods(Index);
	else if (Action.Equals(TEXT("mod"), ESearchCase::IgnoreCase)) { ModMenuMod = Index; ModMenuFillRequirements(); }
	else if (Action.Equals(TEXT("build"), ESearchCase::IgnoreCase)) ModMenuBuild();
	else if (Action.Equals(TEXT("close"), ESearchCase::IgnoreCase)) CloseModMenu(true);
	else if (P && Action.Equals(TEXT("enter"), ESearchCase::IgnoreCase))
	{
		P->KeyDown(13, 13, false, false, false);
		P->KeyUp(13, 13, false, false, false);
		ModMenuEnsureSelection();
	}
	else if (P && (Action.Equals(TEXT("down"), ESearchCase::IgnoreCase) || Action.Equals(TEXT("up"), ESearchCase::IgnoreCase)))
	{
		const int32 Code = Action.Equals(TEXT("down"), ESearchCase::IgnoreCase) ? 40 : 38;
		P->KeyDown(Code, Code, false, false, false);
		P->KeyUp(Code, Code, false, false, false);
	}
	else if (P && !Action.Equals(TEXT("dump"), ESearchCase::IgnoreCase))
	{
		// Anything else: a user event to the menu ("Accept", "Cancel", "Forward", "Back").
		FVm& V = P->GetVm();
		const FValue Args[] = { FValue::String(Action), FValue::Bool(false) };
		V.CallMethod(ExamineMenuOf(*P), TEXT("ProcessUserEvent"), Args, true);
		V.ReportError(TEXT("modbenchkey"));
		ModMenuEnsureSelection();
	}
	const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ModBenchData(*this);
	if (!Data || !Me) return;
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	FString Mode;
	if (P)
	{
		FVm& V = P->GetVm();
		const FValue Menu = ExamineMenuOf(*P);
		const FValue LeftList = V.Get(V.Get(Menu, TEXT("InventoryBase_mc")), TEXT("InventoryList_mc"));
		const FValue Focus = V.Get(V.Get(Menu, TEXT("stage")), TEXT("focus"));
		const FValue SlotsObj = V.Get(Menu, TEXT("ModSlotListObject"));
		const FValue SlotsClip = V.Get(SlotsObj, TEXT("list"));
		Mode = FString::Printf(TEXT("left list %s entries, filter %s, first flag %s; slots obj active %s on %s; "), *V.ToString(V.Get(V.Get(LeftList, TEXT("entryList")), TEXT("length"))),
			*V.ToString(V.Get(V.Get(LeftList, TEXT("filterer")), TEXT("itemFilter"))), *V.ToString(V.Get(V.Get(V.Get(LeftList, TEXT("entryList")), TEXT("0")), TEXT("filterFlag"))),
			*V.ToString(V.Get(SlotsObj, TEXT("_active"))), SlotsClip.IsObject() ? *(V.ToString(V.Get(SlotsClip, TEXT("name"))) + TEXT(" with ") + V.ToString(V.Get(V.Get(SlotsClip, TEXT("entryList")), TEXT("length")))) : TEXT("none"));
		Mode += FString::Printf(TEXT("left list sel %s (slots obj sel %s), focus %s; "), *V.ToString(V.Get(LeftList, TEXT("selectedIndex"))),
			*V.ToString(V.Get(V.Get(Menu, TEXT("ModSlotListObject")), TEXT("selectedIndex"))), Focus.IsObject() ? *V.ToString(V.Get(Focus, TEXT("name"))) : TEXT("none"));
		Mode += FString::Printf(TEXT("mode %s, lists inv %s slots %s mods %s reqs %s"), *V.ToString(V.Get(Menu, TEXT("eMode"))),
			*V.ToString(V.Get(V.Get(V.Get(Menu, TEXT("InventoryListObject")), TEXT("entryList")), TEXT("length"))),
			*V.ToString(V.Get(V.Get(V.Get(Menu, TEXT("ModSlotListObject")), TEXT("entryList")), TEXT("length"))),
			*V.ToString(V.Get(V.Get(V.Get(Menu, TEXT("ModListObject")), TEXT("entryList")), TEXT("length"))),
			*V.ToString(V.Get(V.Get(V.Get(Menu, TEXT("RequirementsListObject")), TEXT("entryList")), TEXT("length"))));
	}
	UE_LOG(LogCommonwealth, Log, TEXT("modbenchkey %s %d: session %d, item %d/%d, slot %d, mod %d/%d, can build %d; %s"), *Action, Index, ShownModBench, ModMenuItem, ModMenuItems.Num(),
		ModMenuSlot, ModMenuMod, ModMenuOptions.Num(), ModMenuCanBuild() ? 1 : 0, *Mode);
	const CEModCrafting::FRecipe* const* Crafted = IsCraftMenu() && ModMenuOptions.IsValidIndex(ModMenuMod) ? Catalog->RecipeForms.Find(ModMenuOptions[ModMenuMod]) : nullptr;
	if (Crafted) UE_LOG(LogCommonwealth, Log, TEXT("  crafting: category %s, recipe makes %s x%d, can build %d"), CraftCategories.IsValidIndex(ModMenuSlot) ? *CraftCategories[ModMenuSlot].ToString() : TEXT("-"),
		*Data->GetDisplayName((*Crafted)->Mod), (*Crafted)->Count, CraftMenuCanBuild() ? 1 : 0);
	if (const CEModCrafting::FRecipe* Recipe = Crafted ? *Crafted : ModMenuOptions.IsValidIndex(ModMenuMod) ? Catalog->FirstRecipe(ModMenuOptions[ModMenuMod]) : nullptr)
	{
		FString Parts;
		for (const TPair<FFormKey, int32>& C : Recipe->Components)
		{
			Parts += FString::Printf(TEXT("%s %s x%d (carried %d, bench %d); "), *Data->GetDisplayName(C.Key), *C.Key.ToString(), C.Value,
				CEWorld::InventoryCount(Me->GetInventory(), C.Key), ModBenchStock.FindRef(C.Key));
		}
		UE_LOG(LogCommonwealth, Log, TEXT("  recipe %s: %s"), *Recipe->Recipe.ToString(), *Parts);
	}
	if (ModMenuItems.IsValidIndex(ModMenuItem))
	{
		const FFormKey Item = ModMenuItems[ModMenuItem];
		const TMap<FFormKey, int32> Carried = CarriedStock(*Me);
		for (const CEModCrafting::FSlot& S : CEModCrafting::SlotsOf(*Data, *Catalog, Item, Me->CraftedModsOf(Item), [&Carried](const FFormKey& L) { return Carried.Contains(L); }))
		{
			FString Options;
			for (const FFormKey& O : S.Options) Options += Catalog->Mods[O].Name + (O == S.Current ? TEXT("*") : TEXT("")) + (ModBenchLocked.Contains(O) ? TEXT("(locked)") : TEXT("")) + TEXT(", ");
			UE_LOG(LogCommonwealth, Log, TEXT("  %s: %s"), *S.Name, *Options);
		}
	}
}
