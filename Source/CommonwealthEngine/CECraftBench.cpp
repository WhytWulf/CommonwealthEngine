// SPDX-License-Identifier: MIT
// Chemistry stations and cooking (FURN WBDT 5 "alchemy", and 1 "create object"): recipes (COBJ) whose workbench
// keyword (BNAM) the furniture has, made from components as the game makes them. The menu is the game's
// Interface/ExamineMenu.swf in its cooking mode, run by the same driver as the weapon and armour benches
// (CEModBench.cpp): the categories (the recipes' FNAM keywords) in its slot list, a category's recipes in its mod list,
// what the chosen one takes in its requirements list; StartBuildConfirm / ConfirmBuild make it.
// The server judges the recipe's conditions (survival-only recipes hidden, perk-gated ones shown with the perk they
// need), takes the components from the settlement's workbench and the player (junk broken down, as building does)
// and gives what the recipe makes.
#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CommonwealthEngine.h"
#include "CEData/Conditions.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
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

namespace CECraftBench
{
	const TCHAR* MenuName = TEXT("ExamineMenu");
	/** How far from the bench its menu stays usable (cm). */
	constexpr double Reach = 600.0;
	/** HasPerk. */
	constexpr uint16 HasPerkFunction = 448;

	TSharedPtr<const FCEGameData> GameData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	FValue MenuOf(FMoviePlayer& Player)
	{
		FVm& Vm = Player.GetVm();
		const FValue Root = Player.GetPath(TEXT("root1"));
		const FValue Base = Vm.Get(Root, TEXT("BaseInstance"));
		return Base.IsObject() ? Base : Root;
	}

	FString NameOf(const FCEGameData& Data, const FFormKey& Form)
	{
		FString Name = Data.GetDisplayName(Form);
		if (!Name.IsEmpty()) return Name;
		FRecordData R;
		FString Error;
		if (Data.GetDatabase().Read(Form, R, Error)) Name = R.GetString(CEData::MakeTag("EDID"));
		return Name.IsEmpty() ? Form.ToString() : Name;
	}

	/** A category keyword's name: its own, else its editor ID less the usual prefixes ("RecipeFilterChems" -> "Chems"). */
	FString CategoryName(const FCEGameData& Data, const FFormKey& Keyword)
	{
		if (Keyword.IsNull()) return TEXT("Other");
		FString Name = Data.GetDisplayName(Keyword);
		if (!Name.IsEmpty()) return Name;
		FRecordData R;
		FString Error;
		if (Data.GetDatabase().Read(Keyword, R, Error)) Name = R.GetString(CEData::MakeTag("EDID"));
		for (const TCHAR* Prefix : { TEXT("RecipeFilter"), TEXT("Recipe"), TEXT("Filter"), TEXT("Cooking"), TEXT("Chem") })
		{
			const int32 At = Name.Find(Prefix);
			if (At != INDEX_NONE && Name.Len() > At + FCString::Strlen(Prefix)) Name = Name.Mid(At + FCString::Strlen(Prefix));
		}
		Name.ReplaceInline(TEXT("_"), TEXT(" "));
		return Name.IsEmpty() ? Keyword.ToString() : Name;
	}

	/** The perks a recipe's conditions ask for, by name. */
	FString PerksNeeded(const FCEGameData& Data, TConstArrayView<FCondition> Conditions)
	{
		TArray<FString> Out;
		for (const FCondition& C : Conditions)
		{
			if (C.Function == HasPerkFunction && !C.Param1Form.IsNull()) Out.AddUnique(NameOf(Data, C.Param1Form));
		}
		return FString::Join(Out, TEXT(", "));
	}

	TMap<FFormKey, int32> Carried(const ACECharacter& Who)
	{
		TMap<FFormKey, int32> Out;
		for (const FCEInventoryItem& I : Who.GetInventory()) if (I.Count > 0) Out.FindOrAdd(I.Item.ToKey()) += I.Count;
		return Out;
	}

	/** How many of a component the stock holds (junk counted by what it breaks down to). */
	int32 Have(const UWorld* World, const TMap<FFormKey, int32>& Stock, const FFormKey& Component)
	{
		UCEWorkshopSubsystem* Ws = World ? World->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
		const CEWorkshop::FCatalog* Junk = Ws ? Ws->GetCatalog() : nullptr;
		return Junk ? CEWorkshop::CountComponent(*Junk, Stock, Component) : Stock.FindRef(Component);
	}
}

// ------------------------------------------------------------------------------------------------ server

void ACEPlayerController::SendCraftBench()
{
	const TSharedPtr<const FCEGameData> Data = CECraftBench::GameData(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Data || !Scripts || ModBenchSession == 0) return;
	TArray<FCEInventoryItem> Stock;
	if (!ModBenchWorkbench.IsNull())
	{
		for (const TPair<FFormKey, int32>& S : Scripts->ReferenceContents(ModBenchWorkbench)) if (S.Value > 0) Stock.Add({ FCEFormRef(S.Key), S.Value });
	}
	// The recipes the player may see: those whose conditions hold, and those held back only by a perk (shown, with it).
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	TArray<FCEFormRef> Recipes;
	TArray<FString> Needs;
	int32 Hidden = 0;
	TMap<FString, int32> HiddenBy;
	for (const CEModCrafting::FRecipe* R : CEModCrafting::RecipesAt(*Data, *Catalog, ModBenchBase))
	{
		FString Need;
		if (!R->Conditions.IsEmpty() && !Scripts->PlayerConditionsHold(R->Conditions))
		{
			TArray<FCondition> Rest;
			for (const FCondition& C : R->Conditions) if (C.Function != CECraftBench::HasPerkFunction) Rest.Add(C);
			Need = CECraftBench::PerksNeeded(*Data, R->Conditions);
			if (Need.IsEmpty() || (!Rest.IsEmpty() && !Scripts->PlayerConditionsHold(Rest)))
			{
				++Hidden;
				for (const FCondition& C : R->Conditions) HiddenBy.FindOrAdd(FString::Printf(TEXT("%d(%s)=%g"), C.Function, *C.Param1Form.ToString(), C.Value))++;
				continue;
			}
		}
		Recipes.Add(FCEFormRef(R->Recipe));
		Needs.Add(Need);
	}
	HiddenBy.ValueSort([](int32 A, int32 B) { return A > B; });
	TArray<FString> Why;
	for (const TPair<FString, int32>& H : HiddenBy) { Why.Add(FString::Printf(TEXT("%s x%d"), *H.Key, H.Value)); if (Why.Num() >= 8) break; }
	UE_LOG(LogCommonwealth, Log, TEXT("Crafting bench %s: %d recipes shown, %d not for this player (conditions %s)"), *ModBenchBase.ToString(), Recipes.Num(), Hidden, *FString::Join(Why, TEXT(", ")));
	ClientShowCraftBench(ModBenchSession, ModBenchType, Stock, Recipes, Needs);
}

void ACEPlayerController::ServerCraftRecipe_Implementation(int32 Session, FCEFormRef RecipeRef, int32 Times)
{
	const TSharedPtr<const FCEGameData> Data = CECraftBench::GameData(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Data || !Scripts || !Me || Session != ModBenchSession || Session == 0 || !CEModCrafting::IsCraftingBench(CEModCrafting::EBench(ModBenchType))) return;
	if (!ModBenchReference.IsNull() && FVector::Dist(Me->GetActorLocation(), ModBenchWhere) > CECraftBench::Reach) { ClientNotification(TEXT("Too far from the workbench")); return; }
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const FFormKey Key = RecipeRef.ToKey();
	const CEModCrafting::FRecipe* Recipe = nullptr;
	for (const CEModCrafting::FRecipe* R : CEModCrafting::RecipesAt(*Data, *Catalog, ModBenchBase)) if (R->Recipe == Key) { Recipe = R; break; }
	if (!Recipe) { ClientNotification(TEXT("That isn't made here")); return; }
	if (!Recipe->Conditions.IsEmpty() && !Scripts->PlayerConditionsHold(Recipe->Conditions)) { ClientNotification(TEXT("You don't meet the requirements")); return; }
	int32 Made = 0;
	for (int32 i = 0; i < FMath::Clamp(Times, 1, 100); ++i)
	{
		if (!PayBenchComponents(*Me, Recipe->Components)) break;
		Me->AddItem(Recipe->Mod, Recipe->Count);
		++Made;
	}
	const FString Name = CECraftBench::NameOf(*Data, Recipe->Mod);
	if (Made == 0) { ClientNotification(TEXT("Not enough components")); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("Crafting: %s made %s (%s) x%d with %s"), *GetName(), *Name, *Recipe->Mod.ToString(), Made * Recipe->Count, *Recipe->Recipe.ToString());
	ClientNotification(Made * Recipe->Count > 1 ? FString::Printf(TEXT("%s (%d) made"), *Name, Made * Recipe->Count) : FString::Printf(TEXT("%s made"), *Name));
	SendCraftBench();
}

void ACEPlayerController::craftbench(int32 bCooking)
{
	if (!HasAuthority() || !GetPawn()) return;
	const TSharedPtr<const FCEGameData> Data = CECraftBench::GameData(*this);
	if (!Data) return;
	const FFormDatabase& Db = Data->GetDatabase();
	const FFormKey Wanted = Db.FindByEditorId(CEData::MakeTag("KYWD"), bCooking ? TEXT("WorkbenchCooking") : TEXT("WorkbenchChemlab"));
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	for (const FFormKey& Form : Db.GetFormsOfType(CEData::MakeTag("FURN")))
	{
		if (CEModCrafting::BenchType(*Data, Form) != CEModCrafting::EBench::Alchemy) continue;
		for (const CEModCrafting::FRecipe* R : CEModCrafting::RecipesAt(*Data, *Catalog, Form))
		{
			if (R->Workbench != Wanted) continue;
			StartModBench(FFormKey(), Form, GetPawn()->GetActorLocation());
			return;
		}
	}
	UE_LOG(LogCommonwealth, Warning, TEXT("craftbench: no such bench in the data"));
}

// ------------------------------------------------------------------------------------------------ client: the menu

bool ACEPlayerController::IsCraftMenu() const
{
	return ShownModBench != 0 && CEModCrafting::IsCraftingBench(CEModCrafting::EBench(ShownModBenchType));
}

void ACEPlayerController::ClientShowCraftBench_Implementation(int32 Session, uint8 Bench, const TArray<FCEInventoryItem>& Stock, const TArray<FCEFormRef>& Recipes, const TArray<FString>& Needs)
{
	if (Session == 0) { CloseModMenu(false); return; }
	const bool bNew = Session != ShownModBench;
	ShownModBench = Session;
	ShownModBenchType = Bench;
	ModBenchStock.Reset();
	for (const FCEInventoryItem& S : Stock) ModBenchStock.FindOrAdd(S.Item.ToKey()) += S.Count;
	CraftRecipes.Reset();
	for (int32 i = 0; i < Recipes.Num(); ++i) CraftRecipes.Add(Recipes[i].ToKey(), Needs.IsValidIndex(i) ? Needs[i] : FString());
	if (bNew || !CustomMenus || !CustomMenus->IsOpen(CECraftBench::MenuName))
	{
		ModMenuItem = ModMenuSlot = ModMenuMod = INDEX_NONE;
		ModMenuItems.Reset();
		CraftCategories.Reset();
		ModMenuInventoryMode = std::numeric_limits<double>::quiet_NaN();
		OpenModMenu();
	}
	else
	{
		// (After making something: what's left to make it with - a moment later, the inventory having arrived.)
		const TWeakObjectPtr<ACEPlayerController> Weak(this);
		GetWorld()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [Weak]() { if (Weak.IsValid()) Weak->RefreshCraftMenu(false); }));
	}
}

void ACEPlayerController::RefreshCraftMenu(bool bOpening)
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(CECraftBench::MenuName) : nullptr;
	const TSharedPtr<const FCEGameData> Data = CECraftBench::GameData(*this);
	if (!P || !Data) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = CECraftBench::MenuOf(*P);
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);

	// The categories the recipes shown fall in, by name ("Other" last).
	const FFormKey WasCategory = CraftCategories.IsValidIndex(ModMenuSlot) ? CraftCategories[ModMenuSlot] : FFormKey();
	TSet<FFormKey> Seen;
	for (const TPair<FFormKey, FString>& R : CraftRecipes)
	{
		const CEModCrafting::FRecipe* const* Recipe = Catalog->RecipeForms.Find(R.Key);
		if (!Recipe) continue;
		if ((*Recipe)->Categories.IsEmpty()) Seen.Add(FFormKey());
		for (const FFormKey& C : (*Recipe)->Categories) Seen.Add(C);
	}
	CraftCategories = Seen.Array();
	CraftCategories.Sort([&Data](const FFormKey& A, const FFormKey& B)
	{
		if (A.IsNull() != B.IsNull()) return B.IsNull();
		return CECraftBench::CategoryName(*Data, A) < CECraftBench::CategoryName(*Data, B);
	});
	TArray<FValue> Entries;
	for (const FFormKey& C : CraftCategories)
	{
		const FValue E = FValue::Object(Vm.NewObject());
		Vm.Set(E, TEXT("text"), FValue::String(CECraftBench::CategoryName(*Data, C)));
		Vm.Set(E, TEXT("enabled"), FValue::Bool(true));
		Vm.Set(E, TEXT("filterFlag"), FValue::Number(4294967295.0));
		Entries.Add(E);
	}
	int32 Select = CraftCategories.IndexOfByKey(WasCategory);
	if (Select == INDEX_NONE && CraftCategories.Num()) Select = 0;
	const FValue Slots = Vm.Get(Menu, TEXT("ModSlotListObject"));
	Vm.Set(Slots, TEXT("entryList"), FValue::Object(Vm.NewArray(Entries)));
	Vm.Set(Slots, TEXT("selectedIndex"), FValue::Number(Select));
	Vm.CallMethod(Slots, TEXT("RefreshList"), {}, true);
	Vm.ReportError(TEXT("crafting categories"));
	// (The inventory list is left alone: in this mode the categories are shown in its place.)

	CraftMenuFillRecipes(Select);
	if (bOpening)
	{
		// Straight to the categories, as the game opens it (its inventory step is for modifying).
		Vm.CallMethod(Menu, TEXT("InventoryModeToSlotsMode"), {}, true);
		Vm.ReportError(TEXT("crafting to categories"));
		const FValue List = Vm.Get(Vm.Get(Menu, TEXT("InventoryBase_mc")), TEXT("InventoryList_mc"));
		Vm.Set(List, TEXT("selectedIndex"), FValue::Number(Select));
		// (The keys go to the focused list: the game focuses it when its inventory is listed, and there's none here.)
		Vm.Set(Vm.Get(Menu, TEXT("stage")), TEXT("focus"), List);
		Vm.ReportError(TEXT("crafting category selection"));
	}
	Vm.CallMethod(Vm.Get(Menu, TEXT("ModListObject")), TEXT("RefreshList"), {}, true);
	Vm.ReportError(TEXT("crafting recipes refresh"));
	CraftMenuFillRequirements();
	Vm.CallMethod(Menu, TEXT("UpdateButtons"), {}, true);
	Vm.ReportError(TEXT("crafting buttons"));
	if (bOpening)
	{
		// FallUI's workbench refreshes its lists once its config has loaded (a moment after opening), leaving the shown
		// list empty in this mode: while the menu's open, a list left empty is filled again from its object.
		const TWeakObjectPtr<ACEPlayerController> Weak(this);
		GetWorld()->GetTimerManager().SetTimer(CraftListWatch, FTimerDelegate::CreateWeakLambda(this, [Weak]()
		{
			FMoviePlayer* Pl = Weak.IsValid() && Weak->CustomMenus && Weak->IsCraftMenu() ? Weak->CustomMenus->GetPlayer(CECraftBench::MenuName) : nullptr;
			if (!Pl) { if (Weak.IsValid()) Weak->GetWorld()->GetTimerManager().ClearTimer(Weak->CraftListWatch); return; }
			FVm& V = Pl->GetVm();
			const FValue M = CECraftBench::MenuOf(*Pl);
			for (const TCHAR* Name : { TEXT("ModSlotListObject"), TEXT("ModListObject"), TEXT("RequirementsListObject") })
			{
				const FValue Object = V.Get(M, Name);
				const FValue Clip = V.Get(Object, TEXT("list"));
				if (!Clip.IsObject() || V.ToInt(V.Get(V.Get(Object, TEXT("entryList")), TEXT("length"))) <= 0) continue;
				if (V.ToInt(V.Get(V.Get(Clip, TEXT("entryList")), TEXT("length"))) > 0) continue;
				// (Only the lists on show: an inactive object's refresh does nothing.)
				const int32 Selected = V.ToInt(V.Get(Object, TEXT("selectedIndex")));
				V.CallMethod(Object, TEXT("RefreshList"), {}, true);
				if (Selected >= 0) V.Set(Clip, TEXT("selectedIndex"), FValue::Number(Selected));
				V.ReportError(TEXT("crafting list refill"));
			}
		}), 0.2f, true);
	}
	if (CraftRecipes.IsEmpty()) ClientNotification(TEXT("You don't know anything to make here"));
	TArray<FString> Names;
	for (const FFormKey& C : CraftCategories) Names.Add(CECraftBench::CategoryName(*Data, C));
	UE_LOG(LogCommonwealth, Log, TEXT("Crafting menu: %d recipes in %d categories (%s; mode %s)"), CraftRecipes.Num(), CraftCategories.Num(), *FString::Join(Names, TEXT(", ")), *Vm.ToString(Vm.Get(Menu, TEXT("eMode"))));
}

void ACEPlayerController::CraftMenuFillRecipes(int32 CategoryIndex)
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(CECraftBench::MenuName) : nullptr;
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = CECraftBench::GameData(*this);
	if (!P || !Me || !Data) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = CECraftBench::MenuOf(*P);
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const FFormKey WasRecipe = ModMenuOptions.IsValidIndex(ModMenuMod) ? ModMenuOptions[ModMenuMod] : FFormKey();
	if (CategoryIndex != ModMenuSlot) ModMenuMod = INDEX_NONE;
	ModMenuSlot = CraftCategories.IsValidIndex(CategoryIndex) ? CategoryIndex : INDEX_NONE;
	ModMenuOptions.Reset();
	if (ModMenuSlot != INDEX_NONE)
	{
		const FFormKey Category = CraftCategories[ModMenuSlot];
		TArray<TPair<FString, FFormKey>> Named;
		for (const TPair<FFormKey, FString>& R : CraftRecipes)
		{
			const CEModCrafting::FRecipe* const* Recipe = Catalog->RecipeForms.Find(R.Key);
			if (!Recipe) continue;
			const bool bIn = Category.IsNull() ? (*Recipe)->Categories.IsEmpty() : (*Recipe)->Categories.Contains(Category);
			if (bIn) Named.Emplace(CECraftBench::NameOf(*Data, (*Recipe)->Mod), R.Key);
		}
		Named.Sort([](const TPair<FString, FFormKey>& A, const TPair<FString, FFormKey>& B) { return A.Key < B.Key; });
		for (const TPair<FString, FFormKey>& N : Named) ModMenuOptions.Add(N.Value);
	}
	const TMap<FFormKey, int32> Have = CECraftBench::Carried(*Me);
	TArray<FValue> Entries;
	for (int32 i = 0; i < ModMenuOptions.Num(); ++i)
	{
		const CEModCrafting::FRecipe& R = *Catalog->RecipeForms[ModMenuOptions[i]];
		const int32 Saved = ModMenuMod;
		ModMenuMod = i;
		const bool bCan = CraftMenuCanBuild();
		ModMenuMod = Saved;
		const FString Name = CECraftBench::NameOf(*Data, R.Mod);
		const FValue E = FValue::Object(Vm.NewObject());
		Vm.Set(E, TEXT("text"), FValue::String(R.Count > 1 ? FString::Printf(TEXT("%s (%d)"), *Name, R.Count) : Name));
		Vm.Set(E, TEXT("description"), FValue::String(FString()));
		Vm.Set(E, TEXT("currentMod"), FValue::Bool(false));
		Vm.Set(E, TEXT("equipState"), FValue::Number(0));
		Vm.Set(E, TEXT("hasLooseMod"), FValue::Bool(false));
		Vm.Set(E, TEXT("hasRequired"), FValue::Bool(bCan));
		Vm.Set(E, TEXT("enabled"), FValue::Bool(true));
		Vm.Set(E, TEXT("count"), FValue::Number(Have.FindRef(R.Mod)));
		Vm.Set(E, TEXT("filterFlag"), FValue::Number(4294967295.0));
		Vm.Set(E, TEXT("taggedForSearch"), FValue::Bool(false));
		Vm.Set(E, TEXT("modTaggedForSearch"), FValue::Bool(false));
		Vm.Set(E, TEXT("validUnshownMod"), FValue::Bool(false));
		Entries.Add(E);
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
	else Vm.Set(ModObject, TEXT("entryList"), FValue::Object(Vm.NewArray(Entries)));
	if (ModMenuMod == INDEX_NONE || !ModMenuOptions.IsValidIndex(ModMenuMod))
	{
		ModMenuMod = ModMenuOptions.IndexOfByKey(WasRecipe);
		if (ModMenuMod == INDEX_NONE && ModMenuOptions.Num()) ModMenuMod = 0;
	}
	Vm.Set(ModObject, TEXT("selectedIndex"), FValue::Number(ModMenuMod));
	Vm.ReportError(TEXT("crafting recipes"));
}

bool ACEPlayerController::CraftMenuCanBuild() const
{
	const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = CECraftBench::GameData(*this);
	if (!Me || !Data || !ModMenuOptions.IsValidIndex(ModMenuMod)) return false;
	const FFormKey Key = ModMenuOptions[ModMenuMod];
	const FString* Needs = CraftRecipes.Find(Key);
	if (!Needs || !Needs->IsEmpty()) return false;
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const CEModCrafting::FRecipe* const* Recipe = Catalog->RecipeForms.Find(Key);
	if (!Recipe) return false;
	TMap<FFormKey, int32> Stock = ModBenchStock;
	for (const FCEInventoryItem& I : Me->GetInventory()) Stock.FindOrAdd(I.Item.ToKey()) += I.Count;
	for (const TPair<FFormKey, int32>& C : (*Recipe)->Components)
	{
		if (CECraftBench::Have(GetWorld(), Stock, C.Key) < C.Value) return false;
	}
	return true;
}

void ACEPlayerController::CraftMenuFillRequirements()
{
	FMoviePlayer* P = CustomMenus ? CustomMenus->GetPlayer(CECraftBench::MenuName) : nullptr;
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = CECraftBench::GameData(*this);
	if (!P || !Me || !Data) return;
	FVm& Vm = P->GetVm();
	TArray<FValue> Entries;
	auto Row = [&Vm, &Entries](const FString& Name, int32 Required, int32 Have, bool bPerk)
	{
		const FValue E = FValue::Object(Vm.NewObject());
		Vm.Set(E, TEXT("text"), FValue::String(Name));
		Vm.Set(E, TEXT("name"), FValue::String(Name));
		Vm.Set(E, TEXT("requiredCount"), FValue::Number(Required));
		Vm.Set(E, TEXT("count"), FValue::Number(Have));
		Vm.Set(E, TEXT("accountedFor"), FValue::Bool(Have >= Required));
		Vm.Set(E, TEXT("isPerk"), FValue::Bool(bPerk));
		Vm.Set(E, TEXT("hasPerk"), FValue::Bool(false));
		Vm.Set(E, TEXT("filterFlag"), FValue::Number(4294967295.0));
		Entries.Add(E);
	};
	const TSharedRef<const CEModCrafting::FCatalog> Catalog = CEModCrafting::GetCatalog(*Data);
	const FFormKey Key = ModMenuOptions.IsValidIndex(ModMenuMod) ? ModMenuOptions[ModMenuMod] : FFormKey();
	if (const CEModCrafting::FRecipe* const* Recipe = Catalog->RecipeForms.Find(Key))
	{
		TMap<FFormKey, int32> Stock = ModBenchStock;
		for (const FCEInventoryItem& I : Me->GetInventory()) Stock.FindOrAdd(I.Item.ToKey()) += I.Count;
		for (const TPair<FFormKey, int32>& C : (*Recipe)->Components)
		{
			Row(CECraftBench::NameOf(*Data, C.Key), C.Value, CECraftBench::Have(GetWorld(), Stock, C.Key), false);
		}
		if (const FString* Needs = CraftRecipes.Find(Key); Needs && !Needs->IsEmpty()) Row(*Needs, 1, 0, true);
	}
	if (Entries.IsEmpty()) Row(TEXT("$None"), 0, 0, false);
	const FValue Object = Vm.Get(CECraftBench::MenuOf(*P), TEXT("RequirementsListObject"));
	Vm.Set(Object, TEXT("entryList"), FValue::Object(Vm.NewArray(Entries)));
	Vm.CallMethod(Object, TEXT("RefreshList"), {}, true);
	Vm.ReportError(TEXT("crafting requirements"));
}

void ACEPlayerController::CraftMenuBuild()
{
	if (!ModMenuOptions.IsValidIndex(ModMenuMod) || ShownModBench == 0) return;
	if (!CraftMenuCanBuild()) { ClientNotification(TEXT("You can't make that yet")); return; }
	ServerCraftRecipe(ShownModBench, FCEFormRef(ModMenuOptions[ModMenuMod]), 1);
}
