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
		/** The worldspace (null indoors). */
		FFormKey World;
		/** Where the workbench is (cm), and the build area: measured in the place itself (as if in area slot 0). */
		FVector Location = FVector::ZeroVector;
		TArray<FBuildBox> Area;
		bool bInterior = false;
		/** The workbench's keywords (its base's): the workbench types it builds (WorkshopWorkbenchTypeExterior...). */
		TArray<FFormKey> Keywords;
		/** Where the place is laid out now (its area slot, CEWorld::AreaOrigin): kept current by the workshop subsystem. */
		FVector Origin = FVector::ZeroVector;
		/** Whether a point in Unreal space is inside the build area (a workshop without primitives: within Radius of
		 *  the workbench). */
		bool Contains(const FVector& Point) const { return ContainsLocal(Point - Origin); }
		/** The same for a point measured in the place itself (CEWorld::ToUnrealPosition of a placement). */
		bool ContainsLocal(const FVector& Point) const;
		FVector WorldLocation() const { return Location + Origin; }
		static constexpr double FallbackRadius = 6000.0;
	};

	/**
	 * A settlement's ratings, as the workshop bar shows them. Objects give theirs through their base's actor values
	 * (PRPS): the engine's own Food, Water, Safety, Beds, PowerGenerated and PowerRequired (Fallout4.esm 331, 332, 333,
	 * 334, 32E, 330). People and happiness are the scripts' (WorkshopParent keeps them on the workbench).
	 */
	struct CEWORLD_API FRatings
	{
		float People = 0.f, Food = 0.f, Water = 0.f, Safety = 0.f, Beds = 0.f, PowerGenerated = 0.f, PowerRequired = 0.f, Happiness = 0.f;
		/** Adds what one object gives (its base's actor values). */
		void AddObject(TConstArrayView<TPair<FFormKey, float>> Values);
		/** Whether any of Values is a rating (worth remembering the base for). */
		static bool IsRating(const FFormKey& Value);
		static FFormKey Value(uint32 Id) { return FFormKey(FName(TEXT("Fallout4.esm")), Id); }
	};
	/** The rating actor values' ids in Fallout4.esm (see FRatings). */
	namespace RatingIds
	{
		constexpr uint32 PowerGenerated = 0x32E, PowerRequired = 0x330, Food = 0x331, Water = 0x332, Safety = 0x333, Beds = 0x334;
		constexpr uint32 Population = 0x12723E, Happiness = 0x129157;
	}

	/** Something built that takes part in power (see ComputePower). */
	struct FPowerNode
	{
		FFormKey Reference;
		/** Unreal space (cm). */
		FVector Location = FVector::ZeroVector;
		/** Power made (generators) and drawn (what needs it). */
		float Generated = 0.f, Required = 0.f;
		/** Powers what needs power and has no wire within this (cm): conduits, wall and ceiling connectors. */
		float Radius = 0.f;
		/** Needs power to work (keyword CanBePowered). */
		bool bNeedsPower = false;
	};
	struct FPowerWire { FFormKey A, B; };
	/**
	 * What has power: grids are what wires join (and what a connector reaches without wires, within its radius); a
	 * grid's generators power its consumers in a fixed order (by reference) while there's enough left for each. A
	 * grid with power gives it to its connectors and generators too.
	 */
	CEWORLD_API TSet<FFormKey> ComputePower(TConstArrayView<FPowerNode> Nodes, TConstArrayView<FPowerWire> Wires);
	/** The grids ComputePower works on: each node's grid, numbered from 0 in the order of the nodes. */
	CEWORLD_API TArray<int32> PowerGrids(TConstArrayView<FPowerNode> Nodes, TConstArrayView<FPowerWire> Wires);
	namespace PowerIds
	{
		/** Actor values (Fallout4.esm): power made, radiated (radius, game units), drawn; keywords. */
		constexpr uint32 Generated = 0x32E, Radiation = 0x32F, Required = 0x330;
		constexpr uint32 CanBePowered = 0x03037E, GeneratesPower = 0x030380, PowerConnection = 0x054BA4;
		/** The workshop's wire (WorkshopSplineObject: BlackWireSpline01). */
		constexpr uint32 Wire = 0x01D971;
	}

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
		/** Item (junk, MISC) -> its components (CVPA: component, count; e.g. a copper shipment is 50 c_Copper). */
		TMap<FFormKey, TArray<TPair<FFormKey, int32>>> ItemComponents;
		/** Created base -> its recipe (the first). */
		TMap<FFormKey, int32> RecipeOfBase;
		/**
		 * Base -> what repairing it takes: recipes in no menu category for it (a workshop's broken things put back:
		 * Rebuild Settlements' ruins), else what building it takes.
		 */
		TMap<FFormKey, TArray<TPair<FFormKey, int32>>> Repair;
		TArray<TPair<FFormKey, int32>> RepairCost(const FFormKey& Base) const;

		/** Whether a base in a settlement can be scrapped (a scrap recipe names it, or it's something workshops build). */
		bool CanScrap(const FFormKey& Base) const { return Scrap.Contains(Base) || RecipeOfBase.Contains(Base); }
		/** What scrapping (or storing) a base gives back. */
		TArray<TPair<FFormKey, int32>> ScrapYield(const FFormKey& Base) const;
		/** Whether a recipe is for this workshop (its workbench type: interior-only ones only indoors). */
		bool IsForWorkshop(const FRecipe& Recipe, bool bInterior) const;
		/** The same for a workshop: a recipe's workbench type must be one the workbench has (Conquest's campsite builds
		 *  only camping things; settlements none of them), if it has any workbench type keyword at all. */
		bool IsForWorkshop(const FRecipe& Recipe, const FWorkshop* Workshop) const;
		/** Keywords recipes name as their workbench type that some workbench carries (not crafting stations'). */
		TSet<FFormKey> WorkbenchTypes;
		/** A menu node by its path of child indices (empty: the root); null past the end. */
		const FMenuNode* NodeAt(TConstArrayView<int32> Path) const;

		/** Editor ids of keywords this reads (resolved from Fallout4.esm). */
		FFormKey ScrapKeyword, InteriorOnlyKeyword, SettlementKeyword;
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
