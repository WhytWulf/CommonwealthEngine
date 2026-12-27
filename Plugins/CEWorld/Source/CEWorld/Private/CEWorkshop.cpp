// SPDX-License-Identifier: MIT
#include "CEWorld/CEWorkshop.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"

using CEData::MakeTag;

namespace
{

	TArray<FFormKey> FormIds(const FRecordData& R, uint32 Tag)
	{
		TArray<FFormKey> Out;
		const TConstArrayView<uint8> B = R.Get(Tag);
		for (int32 i = 0; i + 4 <= B.Num(); i += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, B.GetData() + i, 4);
			if (Id) Out.Add(R.ResolveFormId(Id));
		}
		return Out;
	}

	/** (form id, count) pairs: FVPA (uint32 + uint32), MCQP (uint32 + uint32). */
	TArray<TPair<FFormKey, int32>> Pairs(const FRecordData& R, uint32 Tag)
	{
		TArray<TPair<FFormKey, int32>> Out;
		const TConstArrayView<uint8> B = R.Get(Tag);
		for (int32 i = 0; i + 8 <= B.Num(); i += 8)
		{
			uint32 Id, Count;
			FMemory::Memcpy(&Id, B.GetData() + i, 4);
			FMemory::Memcpy(&Count, B.GetData() + i + 4, 4);
			if (Id && Count) Out.Emplace(R.ResolveFormId(Id), int32(Count));
		}
		return Out;
	}

	FFormKey Keyword(const FFormDatabase& Db, const TCHAR* EditorId) { return Db.FindByEditorId(MakeTag("KYWD"), EditorId); }
}

bool CEWorkshop::FMenuNode::IsEmpty() const
{
	if (Recipes.Num()) return false;
	for (const FMenuNode& C : Children) if (!C.IsEmpty()) return false;
	return true;
}

bool CEWorkshop::FBuildBox::Contains(const FVector& Point, double Margin) const
{
	const FVector Local = Transform.InverseTransformPositionNoScale(Point);
	return FMath::Abs(Local.X) <= Extent.X + Margin && FMath::Abs(Local.Y) <= Extent.Y + Margin && FMath::Abs(Local.Z) <= Extent.Z + Margin;
}

bool CEWorkshop::FWorkshop::ContainsLocal(const FVector& Point) const
{
	if (Area.IsEmpty()) return FVector::Dist2D(Point, Location) <= FallbackRadius;
	for (const FBuildBox& B : Area) if (B.Contains(Point)) return true;
	return false;
}

TSharedRef<CEWorkshop::FCatalog> CEWorkshop::FCatalog::Build(const FCEGameData& Data, TFunctionRef<TArray<FFormKey>(const FFormKey& List)> ListContents)
{
	TSharedRef<FCatalog> C = MakeShared<FCatalog>();
	const FFormDatabase& Db = Data.GetDatabase();
	C->ScrapKeyword = Keyword(Db, TEXT("WorkshopRecipeFilterScrap"));
	C->InteriorOnlyKeyword = Keyword(Db, TEXT("WorkshopWorkbenchTypeInteriorOnly"));
	C->SettlementKeyword = Keyword(Db, TEXT("WorkshopWorkbenchTypeSettlement"));
	FString Error;

	// Components and junk.
	for (const FFormKey& Form : Db.GetFormsOfType(MakeTag("CMPO")))
	{
		FRecordData R;
		if (Db.Read(Form, R, Error) && !R.GetFormKey(MakeTag("MNAM")).IsNull()) C->ScrapItems.Add(Form, R.GetFormKey(MakeTag("MNAM")));
	}
	for (const FFormKey& Form : Db.GetFormsOfType(MakeTag("MISC")))
	{
		FRecordData R;
		if (!Db.Read(Form, R, Error) || !R.Has(MakeTag("MCQP"))) continue;
		TArray<TPair<FFormKey, int32>> Parts = Pairs(R, MakeTag("MCQP"));
		if (Parts.Num()) C->ItemComponents.Add(Form, MoveTemp(Parts));
	}

	// Workbench types: the keywords workbenches (WorkshopKeyword bases) carry, a mod's own among them.
	TSet<FFormKey> BenchKeywords;
	{
		const FFormKey WorkshopKeyword = Keyword(Db, TEXT("WorkshopKeyword"));
		for (const uint32 Type : { MakeTag("CONT"), MakeTag("FURN") })
		for (const FFormKey& Form : Db.GetFormsOfType(Type))
		{
			FRecordData R;
			if (WorkshopKeyword.IsNull() || !Db.Read(Form, R, Error)) continue;
			const TArray<FFormKey> Keywords = FormIds(R, MakeTag("KWDA"));
			if (!Keywords.Contains(WorkshopKeyword)) continue;
			for (const FFormKey& K : Keywords)
			{
				// (Not crafting stations' types, WorkbenchCooking...: their recipes aren't built.)
				FRecordData KR;
				if (!BenchKeywords.Contains(K) && Db.Read(K, KR, Error) && !KR.GetString(MakeTag("EDID")).StartsWith(TEXT("Workbench"))) BenchKeywords.Add(K);
			}
		}
	}
	// Recipes: workshop ones (a WorkshopWorkbenchType* bench, one a workbench carries, or none), and scrap recipes.
	TMap<FFormKey, bool> WorkshopBench;
	auto IsWorkshopBench = [&](const FFormKey& Bench)
	{
		if (Bench.IsNull()) return true;
		if (BenchKeywords.Contains(Bench)) return true;
		if (const bool* Known = WorkshopBench.Find(Bench)) return *Known;
		FRecordData R;
		const bool bYes = Db.Read(Bench, R, Error) && R.GetString(MakeTag("EDID")).StartsWith(TEXT("WorkshopWorkbenchType"));
		WorkshopBench.Add(Bench, bYes);
		return bYes;
	};
	TMap<FFormKey, TArray<int32>> ByCategory;
	for (const FFormKey& Form : Db.GetFormsOfType(MakeTag("COBJ")))
	{
		FRecordData R;
		if (!Db.Read(Form, R, Error)) continue;
		FRecipe Recipe;
		Recipe.Recipe = Form;
		Recipe.Created = R.GetFormKey(MakeTag("CNAM"));
		Recipe.Workbench = R.GetFormKey(MakeTag("BNAM"));
		Recipe.Categories = FormIds(R, MakeTag("FNAM"));
		if (Recipe.Created.IsNull() || !IsWorkshopBench(Recipe.Workbench)) continue;
		if (!Recipe.Workbench.IsNull() && BenchKeywords.Contains(Recipe.Workbench)) C->WorkbenchTypes.Add(Recipe.Workbench);
		Recipe.Components = Pairs(R, MakeTag("FVPA"));
		// In no menu: what putting it back takes, when it's broken (destroyed) in a settlement.
		if (Recipe.Categories.IsEmpty())
		{
			if (Recipe.Components.Num()) C->Repair.FindOrAdd(Recipe.Created, Recipe.Components);
			continue;
		}
		uint16 Priority = 0;
		R.Read(MakeTag("INTV"), 2, Priority);
		Recipe.Priority = Priority;
		if (Recipe.Categories.Contains(C->ScrapKeyword))
		{
			// What it scraps: a base, or a form list of bases.
			FRecordData Target;
			TArray<FFormKey> Bases;
			if (Db.Read(Recipe.Created, Target, Error) && Target.Type == MakeTag("FLST")) Bases = ListContents(Recipe.Created);
			else Bases.Add(Recipe.Created);
			for (const FFormKey& B : Bases) C->Scrap.Add(B, Recipe.Components);
			continue;
		}
		CEData::DecodeConditions(R, Recipe.Conditions);
		// (Names, not editor IDs: GetDisplayName falls back to those.)
		auto FullName = [&](const FFormKey& F) { FRecordData N; return Db.Read(F, N, Error) ? Data.GetText(N, MakeTag("FULL")) : FString(); };
		Recipe.Name = FullName(Recipe.Created);
		// A form list with no name of its own (Oasis' trees, water: one of them is built): its category's name
		// ("Water"), else its first named entry's.
		if (Recipe.Name.IsEmpty())
		{
			FRecordData Target;
			if (Db.Read(Recipe.Created, Target, Error) && Target.Type == MakeTag("FLST"))
			{
				for (const FFormKey& K : Recipe.Categories) if (Recipe.Name = FullName(K); !Recipe.Name.IsEmpty()) break;
				if (Recipe.Name.IsEmpty()) for (const FFormKey& E : ListContents(Recipe.Created)) if (Recipe.Name = FullName(E); !Recipe.Name.IsEmpty()) break;
			}
		}
		if (Recipe.Name.IsEmpty()) Recipe.Name = Data.GetDisplayName(Recipe.Created);
		if (Recipe.Name.IsEmpty()) Recipe.Name = R.GetString(MakeTag("EDID"));
		const int32 Index = C->Recipes.Add(MoveTemp(Recipe));
		C->RecipeOfBase.FindOrAdd(C->Recipes[Index].Created, Index);
		for (const FFormKey& K : C->Recipes[Index].Categories) ByCategory.FindOrAdd(K).Add(Index);
	}
	for (TPair<FFormKey, TArray<int32>>& Pair : ByCategory)
	{
		Pair.Value.Sort([&](int32 A, int32 B)
		{
			const FRecipe& RA = C->Recipes[A];
			const FRecipe& RB = C->Recipes[B];
			return RA.Priority != RB.Priority ? RA.Priority < RB.Priority : RA.Name < RB.Name;
		});
	}

	// The menu.
	TSet<FFormKey> Visiting;
	TFunction<void(FMenuNode&, const FFormKey&, int32)> Fill = [&](FMenuNode& Node, const FFormKey& Form, int32 Depth)
	{
		Node.Form = Form;
		FRecordData R;
		if (!Db.Read(Form, R, Error) || Depth > 8) return;
		if (R.Type == MakeTag("KYWD"))
		{
			Node.Keyword = Form;
			Node.Name = Data.GetText(R, MakeTag("FULL"));
			if (Node.Name.IsEmpty()) Node.Name = R.GetString(MakeTag("EDID"));
			if (const TArray<int32>* Found = ByCategory.Find(Form)) Node.Recipes = *Found;
			return;
		}
		if (R.Type != MakeTag("FLST") || Visiting.Contains(Form)) return;
		Visiting.Add(Form);
		const TArray<FFormKey> Entries = ListContents(Form);
		for (int32 i = 0; i < Entries.Num(); ++i)
		{
			FRecordData E;
			const bool bKeyword = Db.Read(Entries[i], E, Error) && E.Type == MakeTag("KYWD");
			// A sub-menu's first keyword names it and holds its own items (the root's first is a category like any other).
			if (i == 0 && bKeyword && Depth > 0)
			{
				FMenuNode Self;
				Fill(Self, Entries[i], Depth + 1);
				Node.Keyword = Self.Keyword;
				Node.Name = Self.Name;
				Node.Recipes = Self.Recipes;
				continue;
			}
			FMenuNode Child;
			Fill(Child, Entries[i], Depth + 1);
			if (!Child.Form.IsNull()) Node.Children.Add(MoveTemp(Child));
		}
		Visiting.Remove(Form);
	};
	const FFormKey Main = Db.FindByEditorId(MakeTag("FLST"), TEXT("WorkshopMenuMain"));
	if (!Main.IsNull()) Fill(C->Root, Main, 0);
	C->Root.Name = TEXT("Workshop");
	TMap<FName, int32> Untyped;
	for (const FRecipe& R : C->Recipes) if (R.Workbench.IsNull()) ++Untyped.FindOrAdd(R.Recipe.Plugin);
	FString UntypedList;
	for (const TPair<FName, int32>& U : Untyped) UntypedList += FString::Printf(TEXT(" %s %d"), *U.Key.ToString(), U.Value);
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %d recipes in %d categories, %d scrappable bases, menu of %d; workbench types %d; recipes with none:%s"), C->Recipes.Num(), ByCategory.Num(),
		C->Scrap.Num(), C->Root.Children.Num(), C->WorkbenchTypes.Num(), *UntypedList);
	return C;
}

TArray<TPair<FFormKey, int32>> CEWorkshop::FCatalog::RepairCost(const FFormKey& Base) const
{
	if (const TArray<TPair<FFormKey, int32>>* Cost = Repair.Find(Base)) return *Cost;
	if (const int32* Recipe = RecipeOfBase.Find(Base)) return Recipes[*Recipe].Components;
	return {};
}

TArray<TPair<FFormKey, int32>> CEWorkshop::FCatalog::ScrapYield(const FFormKey& Base) const
{
	if (const TArray<TPair<FFormKey, int32>>* Found = Scrap.Find(Base)) return *Found;
	if (const int32* Recipe = RecipeOfBase.Find(Base)) return Recipes[*Recipe].Components;
	return {};
}

bool CEWorkshop::FCatalog::IsForWorkshop(const FRecipe& Recipe, bool bInterior) const
{
	return bInterior || Recipe.Workbench.IsNull() || Recipe.Workbench != InteriorOnlyKeyword;
}

bool CEWorkshop::FCatalog::IsForWorkshop(const FRecipe& Recipe, const FWorkshop* Workshop) const
{
	if (!Workshop) return IsForWorkshop(Recipe, false);
	const bool bTyped = Workshop->Keywords.ContainsByPredicate([this](const FFormKey& K) { return WorkbenchTypes.Contains(K); });
	if (!bTyped) return IsForWorkshop(Recipe, Workshop->bInterior);
	// One naming no type (every vanilla build recipe names one; a few mods' don't): taken as a settlement's, so only
	// workbenches that build settlement things have it (our reading, not the game's documented rule).
	if (Recipe.Workbench.IsNull()) return SettlementKeyword.IsNull() || Workshop->Keywords.Contains(SettlementKeyword);
	return Workshop->Keywords.Contains(Recipe.Workbench) || (Recipe.Workbench == InteriorOnlyKeyword && Workshop->bInterior);
}

const CEWorkshop::FMenuNode* CEWorkshop::FCatalog::NodeAt(TConstArrayView<int32> Path) const
{
	const FMenuNode* Node = &Root;
	for (int32 i : Path)
	{
		if (!Node->Children.IsValidIndex(i)) return nullptr;
		Node = &Node->Children[i];
	}
	return Node;
}

int32 CEWorkshop::CountComponent(const FCatalog& Catalog, const TMap<FFormKey, int32>& Stock, const FFormKey& Component)
{
	int32 N = 0;
	if (const int32* Own = Stock.Find(Component)) N += *Own;
	const FFormKey* Unit = Catalog.ScrapItems.Find(Component);
	for (const TPair<FFormKey, int32>& S : Stock)
	{
		if (S.Value <= 0 || S.Key == Component) continue;
		if (Unit && S.Key == *Unit) { N += S.Value; continue; }
		if (const TArray<TPair<FFormKey, int32>>* Parts = Catalog.ItemComponents.Find(S.Key))
		{
			for (const TPair<FFormKey, int32>& P : *Parts) if (P.Key == Component) N += P.Value * S.Value;
		}
	}
	return N;
}

bool CEWorkshop::Pay(const FCatalog& Catalog, TMap<FFormKey, int32>& Stock, TConstArrayView<TPair<FFormKey, int32>> Cost)
{
	TMap<FFormKey, int32> Work = Stock;
	auto Take = [&Work](const FFormKey& Item, int32 Want)
	{
		int32* Have = Work.Find(Item);
		const int32 N = Have ? FMath::Min(*Have, Want) : 0;
		if (Have && (*Have -= N) <= 0) Work.Remove(Item);
		return N;
	};
	for (const TPair<FFormKey, int32>& Need : Cost)
	{
		int32 Left = Need.Value - Take(Need.Key, Need.Value);
		if (const FFormKey* Unit = Catalog.ScrapItems.Find(Need.Key); Unit && Left > 0) Left -= Take(*Unit, Left);
		// Junk: broken down one at a time; the rest of what it's made of goes back as scrap items.
		while (Left > 0)
		{
			FFormKey Junk;
			const TArray<TPair<FFormKey, int32>>* Parts = nullptr;
			for (const TPair<FFormKey, int32>& S : Work)
			{
				const TArray<TPair<FFormKey, int32>>* P = S.Value > 0 ? Catalog.ItemComponents.Find(S.Key) : nullptr;
				if (P && P->ContainsByPredicate([&](const TPair<FFormKey, int32>& X) { return X.Key == Need.Key; })) { Junk = S.Key; Parts = P; break; }
			}
			if (!Parts) return false;
			Take(Junk, 1);
			for (const TPair<FFormKey, int32>& P : *Parts)
			{
				int32 Got = P.Value;
				if (P.Key == Need.Key) { const int32 Used = FMath::Min(Got, Left); Left -= Used; Got -= Used; }
				if (Got <= 0) continue;
				const FFormKey* Unit = Catalog.ScrapItems.Find(P.Key);
				Work.FindOrAdd(Unit ? *Unit : P.Key) += Got;
			}
		}
	}
	Stock = MoveTemp(Work);
	return true;
}

bool CEWorkshop::BaseHasKeyword(const FCEGameData& Data, const FFormKey& Base, const FFormKey& Keyword)
{
	FRecordData R;
	FString Error;
	return !Keyword.IsNull() && Data.GetDatabase().Read(Base, R, Error) && FormIds(R, MakeTag("KWDA")).Contains(Keyword);
}

bool CEWorkshop::ReadWorkshop(const FCEGameData& Data, const FFormKey& Workbench, FWorkshop& Out)
{
	const FFormDatabase& Db = Data.GetDatabase();
	FRecordData R;
	FString Error;
	FPlacedReference Bench;
	if (!Db.Read(Workbench, R, Error) || !CEData::DecodeReference(R, Bench)) return false;
	Out = FWorkshop();
	Out.Workbench = Workbench;
	Out.Cell = Db.GetReferenceCell(Workbench);
	Out.Location = CEWorld::ToUnrealPosition(Bench.Placement.Position);
	Out.Name = Data.GetDisplayName(Bench.Base);
	{
		FRecordData BaseRecord;
		if (Db.Read(Bench.Base, BaseRecord, Error)) Out.Keywords = FormIds(BaseRecord, MakeTag("KWDA"));
	}
	const FFormKey World = Db.GetCellWorld(Out.Cell);
	Out.World = World;
	Out.bInterior = World.IsNull();
	const FFormKey Linked = Keyword(Db, TEXT("WorkshopLinkedPrimitive"));
	TArray<FFormKey> Cells{ Out.Cell };
	FIntPoint Grid;
	// A persistent workbench sits in the world's persistent cell: its grid cell is where it stands.
	if (!Out.bInterior && !Db.GetCellGrid(Out.Cell, Grid))
	{
		Grid = FIntPoint(FMath::FloorToInt(Bench.Placement.Position.X / 4096.f), FMath::FloorToInt(Bench.Placement.Position.Y / 4096.f));
	}
	if (!Out.bInterior)
	{
		for (int32 dx = -2; dx <= 2; ++dx)
		{
			for (int32 dy = -2; dy <= 2; ++dy)
			{
				const FFormKey Cell = Db.FindExteriorCell(World, Grid + FIntPoint(dx, dy));
				if (!Cell.IsNull() && Cell != Out.Cell) Cells.Add(Cell);
			}
		}
	}
	TSet<FFormKey> Seen;
	auto Consider = [&](const FFormKey& Ref)
	{
		if (Seen.Contains(Ref)) return;
		Seen.Add(Ref);
		FRecordData P;
		if (!Db.Read(Ref, P, Error) || P.Type != MakeTag("REFR")) return;
		bool bLinked = false;
		for (int32 i = 0; i < P.Count(MakeTag("XLKR")) && !bLinked; ++i)
		{
			uint32 Kw = 0, Target = 0;
			P.Read(MakeTag("XLKR"), 0, Kw, i);
			P.Read(MakeTag("XLKR"), 4, Target, i);
			bLinked = Kw && Target && P.ResolveFormId(Kw) == Linked && P.ResolveFormId(Target) == Workbench;
		}
		FPlacedReference Placed;
		if (!bLinked || !CEData::DecodeReference(P, Placed) || Placed.PrimitiveExtents.IsNearlyZero()) return;
		FBuildBox Box;
		Box.Transform = CEWorld::ToUnrealTransform(Placed.Placement);
		Box.Transform.SetScale3D(FVector::OneVector);
		Box.Extent = FVector(Placed.PrimitiveExtents) * CEWorld::UnitsToCm * Placed.Placement.Scale;
		Out.Area.Add(Box);
	};
	for (const FFormKey& Cell : Cells) for (const FFormKey& Ref : Db.GetCellReferences(Cell)) Consider(Ref);
	if (!Out.bInterior)
	{
		for (int32 dx = -2; dx <= 2; ++dx) for (int32 dy = -2; dy <= 2; ++dy) for (const FFormKey& Ref : Db.GetPersistentReferences(World, Grid + FIntPoint(dx, dy))) Consider(Ref);
	}
	return true;
}

float CEWorkshop::HeadingFromYaw(double Yaw)
{
	// Linear: find the sign the conversion gives a Z rotation once.
	static const double Sign = FMath::Sign(CEWorld::ToUnrealRotation(FVector3f(0.f, 0.f, 0.5f)).Rotator().Yaw);
	return float(FMath::DegreesToRadians(Yaw * Sign));
}

double CEWorkshop::YawFromHeading(float Heading)
{
	return CEWorld::ToUnrealRotation(FVector3f(0.f, 0.f, Heading)).Rotator().Yaw;
}

void CEWorkshop::FRatings::AddObject(TConstArrayView<TPair<FFormKey, float>> Values)
{
	for (const TPair<FFormKey, float>& V : Values)
	{
		if (V.Key.Plugin != FName(TEXT("Fallout4.esm"))) continue;
		switch (V.Key.LocalId)
		{
		case RatingIds::Food: Food += V.Value; break;
		case RatingIds::Water: Water += V.Value; break;
		case RatingIds::Safety: Safety += V.Value; break;
		case RatingIds::Beds: Beds += V.Value; break;
		case RatingIds::PowerGenerated: PowerGenerated += V.Value; break;
		case RatingIds::PowerRequired: PowerRequired += V.Value; break;
		default: break;
		}
	}
}

bool CEWorkshop::FRatings::IsRating(const FFormKey& V)
{
	return V.Plugin == FName(TEXT("Fallout4.esm")) && (V.LocalId == RatingIds::Food || V.LocalId == RatingIds::Water || V.LocalId == RatingIds::Safety || V.LocalId == RatingIds::Beds || V.LocalId == RatingIds::PowerGenerated || V.LocalId == RatingIds::PowerRequired);
}

TArray<int32> CEWorkshop::PowerGrids(TConstArrayView<FPowerNode> Nodes, TConstArrayView<FPowerWire> Wires)
{
	TMap<FFormKey, int32> Index;
	for (int32 i = 0; i < Nodes.Num(); ++i) Index.Add(Nodes[i].Reference, i);
	TArray<int32> Parent;
	for (int32 i = 0; i < Nodes.Num(); ++i) Parent.Add(i);
	auto Find = [&Parent](int32 i) { while (Parent[i] != i) { Parent[i] = Parent[Parent[i]]; i = Parent[i]; } return i; };
	auto Join = [&](int32 a, int32 b) { a = Find(a); b = Find(b); if (a != b) Parent[FMath::Max(a, b)] = FMath::Min(a, b); };
	TSet<int32> Wired;
	for (const FPowerWire& W : Wires)
	{
		const int32* A = Index.Find(W.A);
		const int32* B = Index.Find(W.B);
		if (!A || !B) continue;
		Join(*A, *B);
		Wired.Add(*A);
		Wired.Add(*B);
	}
	// Connectors reach what needs power and isn't wired, within their radius.
	for (int32 r = 0; r < Nodes.Num(); ++r)
	{
		if (Nodes[r].Radius <= 0.f) continue;
		for (int32 c = 0; c < Nodes.Num(); ++c)
		{
			if (c != r && Nodes[c].bNeedsPower && !Wired.Contains(c) && FVector::DistSquared(Nodes[r].Location, Nodes[c].Location) <= FMath::Square(double(Nodes[r].Radius))) Join(r, c);
		}
	}
	TArray<int32> Grid;
	TMap<int32, int32> Numbered;
	for (int32 i = 0; i < Nodes.Num(); ++i)
	{
		const int32 Root = Find(i);
		const int32* N = Numbered.Find(Root);
		Grid.Add(N ? *N : Numbered.Add(Root, Numbered.Num()));
	}
	return Grid;
}

TSet<FFormKey> CEWorkshop::ComputePower(TConstArrayView<FPowerNode> Nodes, TConstArrayView<FPowerWire> Wires)
{
	const TArray<int32> Grid = PowerGrids(Nodes, Wires);
	auto Find = [&Grid](int32 i) { return Grid[i]; };
	TMap<int32, float> Supply, Made;
	for (int32 i = 0; i < Nodes.Num(); ++i) Supply.FindOrAdd(Find(i)) += Nodes[i].Generated;
	Made = Supply;
	TArray<int32> Order;
	for (int32 i = 0; i < Nodes.Num(); ++i) Order.Add(i);
	Order.Sort([&Nodes](int32 A, int32 B)
	{
		if (Nodes[A].Reference.Plugin != Nodes[B].Reference.Plugin) return Nodes[A].Reference.Plugin.LexicalLess(Nodes[B].Reference.Plugin);
		return Nodes[A].Reference.LocalId < Nodes[B].Reference.LocalId;
	});
	TSet<FFormKey> Powered;
	for (int32 i : Order)
	{
		const FPowerNode& N = Nodes[i];
		float& Left = Supply[Find(i)];
		// Something drawing nothing (a connector, a 0-draw light) only needs the grid to make power at all.
		const bool bGridLive = Made[Find(i)] > 0.f;
		if (N.bNeedsPower)
		{
			if (bGridLive && Left >= N.Required) { Left -= N.Required; Powered.Add(N.Reference); }
		}
		else if (bGridLive) Powered.Add(N.Reference);
	}
	return Powered;
}
