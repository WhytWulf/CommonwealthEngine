// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/Conditions.h"
#include "CEData/FormKey.h"

class FCEGameData;
struct FRecordData;

/**
 * Settlement building, as the data has it: what can be built (constructible objects, COBJ, sorted into the workshop
 * menu by their category keywords), what can be scrapped (scrap recipes: COBJ in WorkshopRecipeFilterScrap whose
 * created object is a base or a list of bases), and each workshop's build area (the box primitives linked to the
 * workbench with WorkshopLinkedPrimitive).
 *
 * The menu is the form list WorkshopMenuMain: a keyword in it is a category; a form list in it is a sub-menu named by
 * its first keyword (whose recipes it shows itself), the rest its entries. Mods add categories and items by editing
 * those lists and adding COBJs in their plugins, or with FormList.AddForm from scripts (Settlement Menu Manager and the
 * like) - so the catalog takes the lists' contents from the caller, script additions included.
 */
namespace CEWorkshop
{
	/** Something built: from its recipe. */
	struct FRecipe
	{
		FFormKey Recipe;
		/** What it builds (a base object; a leveled list or form list picks one). */
		FFormKey Created;
		/** Category keywords (FNAM) and the workbench type (BNAM: WorkshopWorkbenchTypeExterior...). */
		TArray<FFormKey> Categories;
		FFormKey Workbench;
		/** Components (CMPO, or items) and how many of each (FVPA). */
		TArray<TPair<FFormKey, int32>> Components;
		/** Conditions on the player (perks such as Local Leader, quest progress); none: always. */
		TArray<FCondition> Conditions;
		int32 Priority = 0;
		FString Name;
	};

	/** A menu entry: a category (a keyword) or a sub-menu (a form list), with the recipes it shows. */
	struct CEWORLD_API FMenuNode
	{
		FFormKey Form;
		FFormKey Keyword;
		FString Name;
		TArray<FMenuNode> Children;
		/** Indices into FCatalog::Recipes, by priority then name. */
		TArray<int32> Recipes;
		bool IsEmpty() const;
	};

	/** One box of a build area, in Unreal space (cm): where it is and its half-size along its own axes. */
	struct CEWORLD_API FBuildBox
	{
		FTransform Transform;
		FVector Extent = FVector::ZeroVector;
		bool Contains(const FVector& Point, double Margin = 0.0) const;
	};

	/** A workshop: its workbench and build area. */
	struct CEWORLD_API FWorkshop
	{
		FFormKey Workbench;
		FFormKey Cell;
		FString Name;
		/** Where the workbench is (cm). */
		FVector Location = FVector::ZeroVector;
		TArray<FBuildBox> Area;
		bool bInterior = false;
		/** Inside the build area (a workshop without primitives: within Radius of the workbench). */
		bool Contains(const FVector& Point) const;
		static constexpr double FallbackRadius = 6000.0;
	};

	class CEWORLD_API FCatalog
	{
	public:
		/**
		 * Reads the recipes and the menu. ListContents: a form list's entries as the game has them now (record plus
		 * script additions); Data's records otherwise.
		 */
		static TSharedRef<FCatalog> Build(const FCEGameData& Data, TFunctionRef<TArray<FFormKey>(const FFormKey& List)> ListContents);

		FMenuNode Root;
		TArray<FRecipe> Recipes;
		/** Base -> what scrapping it gives back (from scrap recipes; bases that are built give their recipe's cost). */
		TMap<FFormKey, TArray<TPair<FFormKey, int32>>> Scrap;
		/** Component (CMPO) -> its scrap item (MNAM: the one-unit item scrapping gives). */
		TMap<FFormKey, FFormKey> ScrapItems;
		/** Item (junk, MISC) -> its components (MCQP). */
		TMap<FFormKey, TArray<TPair<FFormKey, int32>>> ItemComponents;
		/** Created base -> its recipe (the first). */
		TMap<FFormKey, int32> RecipeOfBase;

		/** Whether a base in a settlement can be scrapped (a scrap recipe names it, or it's something workshops build). */
		bool CanScrap(const FFormKey& Base) const { return Scrap.Contains(Base) || RecipeOfBase.Contains(Base); }
		/** What scrapping (or storing) a base gives back. */
		TArray<TPair<FFormKey, int32>> ScrapYield(const FFormKey& Base) const;
		/** Whether a recipe is for this workshop (its workbench type: interior-only ones only indoors). */
		bool IsForWorkshop(const FRecipe& Recipe, bool bInterior) const;
		/** A menu node by its path of child indices (empty: the root); null past the end. */
		const FMenuNode* NodeAt(TConstArrayView<int32> Path) const;

		/** Editor ids of keywords this reads (resolved from Fallout4.esm). */
		FFormKey ScrapKeyword, InteriorOnlyKeyword;
	};

	/**
	 * Paying for something: takes Cost out of Stock (item -> count). A component is paid with its own scrap items
	 * first, then by breaking junk down (each item's components; what's left over goes back into Stock as scrap
	 * items). Returns false (Stock untouched) if there isn't enough.
	 */
	CEWORLD_API bool Pay(const FCatalog& Catalog, TMap<FFormKey, int32>& Stock, TConstArrayView<TPair<FFormKey, int32>> Cost);
	/** How many of a component Stock holds, junk included. */
	CEWORLD_API int32 CountComponent(const FCatalog& Catalog, const TMap<FFormKey, int32>& Stock, const FFormKey& Component);

	/** Whether a base form's keywords (KWDA) include Keyword. */
	CEWORLD_API bool BaseHasKeyword(const FCEGameData& Data, const FFormKey& Base, const FFormKey& Keyword);
	/**
	 * A workbench's workshop: its build area from the box primitives linked to it (WorkshopLinkedPrimitive), searched
	 * in its cell and the cells around it (exteriors). False if Workbench isn't a placed reference.
	 */
	CEWORLD_API bool ReadWorkshop(const FCEGameData& Data, const FFormKey& Workbench, FWorkshop& Out);

	/** Game heading (radians, a reference's Z rotation) for an Unreal yaw (degrees) of a placed object, and back. */
	CEWORLD_API float HeadingFromYaw(double Yaw);
	CEWORLD_API double YawFromHeading(float Heading);
}
