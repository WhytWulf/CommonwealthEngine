// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/Conditions.h"
#include "CEData/ItemRecords.h"
#include "CEWorld/CEItemEdit.h"

class FCEGameData;

/**
 * Weapon and armour workbenches (FURN WBDT bench type 2 weapons, 7 armour): an item's mod slots and what fits each,
 * from the data as the game does. An item's slots are its attach parent slots (APPR) and those its fitted mods open;
 * a mod (OMOD) fits a slot by its attach point, and an item by its target keywords (MNAM) against the item's own. A
 * mod is made from a recipe (COBJ whose created object it is: components FVPA, conditions such as perks), or fitted
 * from its loose mod (LNAM) if the player carries one.
 */
namespace CEModCrafting
{
	/** The bench types (WBDT): Alchemy is the chemistry station and cooking (by its keywords); CreateObject is a
	 *  scripted bench making things the same way. */
	enum class EBench : uint8 { None = 0, CreateObject = 1, Weapons = 2, Alchemy = 5, Armor = 7 };

	/** Whether a bench makes things from recipes (chemistry, cooking) rather than modifying what's carried. */
	inline bool IsCraftingBench(EBench Bench) { return Bench == EBench::Alchemy || Bench == EBench::CreateObject; }

	struct FRecipe
	{
		FFormKey Recipe;
		FFormKey Mod;
		TArray<TPair<FFormKey, int32>> Components;
		TArray<FCondition> Conditions;
		int32 Priority = 0;
		/** Recipes made at a chemistry station / cooking (not mods): the bench keyword (BNAM), the menu categories
		 *  (FNAM keywords) and how many it makes (INTV). */
		FFormKey Workbench;
		TArray<FFormKey> Categories;
		int32 Count = 1;
	};

	struct FMod
	{
		FFormKey Mod;
		FObjectModInfo Info;
		FString Name;
		FString Description;
	};

	struct CEWORLD_API FCatalog
	{
		/** Every mod with a form type, by form. */
		TMap<FFormKey, FMod> Mods;
		/** Mods by attach point keyword. */
		TMap<FFormKey, TArray<FFormKey>> ByPoint;
		/** The recipes making each mod. */
		TMap<FFormKey, TArray<FRecipe>> Recipes;
		/** Recipes for anything else (chems, food, grenades...), by the workbench keyword they're made at. */
		TMap<FFormKey, TArray<FRecipe>> ByWorkbench;
		/** A recipe by its form (either kind). */
		TMap<FFormKey, const FRecipe*> RecipeForms;
		/** Loose mod item -> the mod. */
		TMap<FFormKey, FFormKey> ModOfLoose;
		const FMod* FindMod(const FFormKey& Mod) const { return Mods.Find(Mod); }
		const FRecipe* FirstRecipe(const FFormKey& Mod) const { const TArray<FRecipe>* R = Recipes.Find(Mod); return R && R->Num() ? &(*R)[0] : nullptr; }
	};

	/** The catalog for Data (built on first use, kept while Data is and scripts' record edits stay as they were). */
	CEWORLD_API TSharedRef<const FCatalog> GetCatalog(const FCEGameData& Data);

	/** A script's edit to a recipe (FCERecordEdits) put into it as read from its record: components (none of a count
	 *  under 1), count (at least 1), priority, and what it makes and where (also laid over the record). */
	CEWORLD_API void ApplyRecipeEdit(const FCERecordEdits::FRecipe& Edit, FRecipe& Recipe);

	/** A furniture base's bench type (None: not a workbench this handles). */
	CEWORLD_API EBench BenchType(const FCEGameData& Data, const FFormKey& Furniture);

	/** The recipes a crafting bench (furniture base) makes: those whose workbench keyword the furniture has. */
	CEWORLD_API TArray<const FRecipe*> RecipesAt(const FCEGameData& Data, const FCatalog& Catalog, const FFormKey& Furniture);

	/** One slot of an item: its attach point, its name, the mod in it now (null: nothing) and what could go there. */
	struct FSlot
	{
		FFormKey Point;
		FString Name;
		FFormKey Current;
		TArray<FFormKey> Options;
	};

	/** The mods on an item: its default mods with Chosen put in their places (by attach point), expanded (includes,
	 *  a collection's first choice). */
	CEWORLD_API TArray<FFormKey> FittedMods(const FCEGameData& Data, const FFormKey& Item, TConstArrayView<FFormKey> Chosen);

	/** An item's slots with what's fitted now (Chosen over its defaults) and what fits each (mods with a recipe, or
	 *  whose loose mod is in Carried). Slots with nothing to choose are left out. */
	CEWORLD_API TArray<FSlot> SlotsOf(const FCEGameData& Data, const FCatalog& Catalog, const FFormKey& Item, TConstArrayView<FFormKey> Chosen,
		TFunctionRef<bool(const FFormKey& Loose)> Carried);

	/** Whether an item's kind belongs at a bench (weapons at the weapons bench, apparel at the armour bench). */
	CEWORLD_API bool IsForBench(const FCEGameData& Data, const FFormKey& Item, EBench Bench);

	/** An item's keywords with its mods fitted (its own KWDA, and keywords its mods add): ModdedItemHasKeyword's. */
	CEWORLD_API TArray<FFormKey> ItemKeywords(const FCEGameData& Data, const FCatalog& Catalog, const FFormKey& Item, TConstArrayView<FFormKey> Chosen);

	/** Chosen with Mod put in (replacing what was at its attach point): what a player's choices become. */
	CEWORLD_API TArray<FFormKey> WithMod(const FCEGameData& Data, TConstArrayView<FFormKey> Chosen, const FFormKey& Mod);
}
