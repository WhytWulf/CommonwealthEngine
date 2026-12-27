// SPDX-License-Identifier: MIT
// Settlements, the host's side: building, moving, storing and scrapping in a workshop, checked and paid for here,
// then made real in the workshop model (UCEWorkshopSubsystem), which saves it and replicates it to every player.
#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CEWorkshopMode.h"
#include "CommonwealthEngine.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "EngineUtils.h"

static TAutoConsoleVariable<bool> CVarWorkshopFree(TEXT("ce.Workshop.Free"), false, TEXT("Settlement building costs nothing."));
static TAutoConsoleVariable<int32> CVarWorkshopMaxItems(TEXT("ce.Workshop.MaxItems"), 0,
	TEXT("Most things one settlement may have built (0: no limit - instanced drawing keeps big bases cheap)."));

namespace
{
	UCEWorkshopSubsystem* WorkshopOf(const UObject* Context) { return Context && Context->GetWorld() ? Context->GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr; }

	bool HasPlaceEverywhere(UWorld* World)
	{
		const UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
		return Data && Data->HasF4sePlugin(TEXT("place.dll"));
	}

	FPlacement PlacementFor(const FVector& Location, float Yaw)
	{
		FPlacement P;
		P.Position = CEWorld::ToGamePosition(Location);
		P.Rotation = FVector3f(0.f, 0.f, CEWorkshop::HeadingFromYaw(Yaw));
		return P;
	}

	/** A world reference's base and where it is, from whichever cell has it. */
	bool FindWorldReference(UWorld* World, const FFormKey& Reference, FFormKey& OutBase, FTransform& OutAt)
	{
		for (TActorIterator<ACECellActor> It(World); It; ++It)
		{
			if (It->FindReference(Reference, OutAt, &OutBase)) return true;
		}
		return false;
	}

	/** What scrapping gives, as the items the workbench holds: components become their one-unit scrap items. */
	void Yield(const CEWorkshop::FCatalog& Catalog, TMap<FFormKey, int32>& Stock, TConstArrayView<TPair<FFormKey, int32>> Parts)
	{
		for (const TPair<FFormKey, int32>& P : Parts)
		{
			const FFormKey* Unit = Catalog.ScrapItems.Find(P.Key);
			Stock.FindOrAdd(Unit ? *Unit : P.Key) += P.Value;
		}
	}
}

const CEWorkshop::FWorkshop* ACEPlayerController::WorkshopFor(APawn* Who, const FFormKey& Workbench, double Slack)
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(Who);
	const CEWorkshop::FWorkshop* W = Ws && !Workbench.IsNull() ? Ws->GetWorkshop(Workbench) : nullptr;
	// In its build area, or close to its workbench (some workbenches stand at the area's edge).
	if (!W || !Who || (!W->Contains(Who->GetActorLocation()) && FVector::Dist(Who->GetActorLocation(), W->WorldLocation()) > Slack)) return nullptr;
	return W;
}

void ACEPlayerController::ServerWorkshopHere_Implementation()
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	const CEWorkshop::FWorkshop* W = Ws && GetPawn() ? Ws->FindWorkshopAt(GetPawn()->GetActorLocation()) : nullptr;
	if (!W)
	{
		ClientNotification(TEXT("Not in a settlement"));
		return;
	}
	ClientEnterWorkshop(FCEFormRef(W->Workbench));
	ServerWorkshopStockFor(W->Workbench);
}

void ACEPlayerController::ServerWorkshopTransfer_Implementation(FCEFormRef Workbench)
{
	const FFormKey Bench = Workbench.ToKey();
	const CEWorkshop::FWorkshop* W = WorkshopFor(GetPawn(), Bench);
	FFormKey Base;
	FTransform At;
	if (!W || !FindWorldReference(GetWorld(), Bench, Base, At)) return;
	// The workbench's own inventory (what building takes from and scrapping fills), as any container's.
	OpenContainer(Bench, Base, At.GetLocation());
	if (OpenedBox == Bench)
	{
		bOpenedWorkbench = true;
		SendContainer(); // (again, now offering Store All Junk)
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Workshop: %s transfers with %s"), *GetName(), *Bench.ToString());
}

void ACEPlayerController::ServerWorkshopStockFor(const FFormKey& Workbench)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	TArray<FCEInventoryItem> Stock;
	for (const TPair<FFormKey, int32>& S : Scripts->ReferenceContents(Workbench)) if (S.Value > 0) Stock.Add({ FCEFormRef(S.Key), S.Value });
	// People and happiness: the scripts' (WorkshopParent keeps them on the workbench).
	using R = CEWorkshop::FRatings;
	ClientWorkshopStock(FCEFormRef(Workbench), Stock, Scripts->GetActorValue(Workbench, R::Value(CEWorkshop::RatingIds::Population)), Scripts->GetActorValue(Workbench, R::Value(CEWorkshop::RatingIds::Happiness)));
	TArray<FCEFormRef> Broken;
	for (const FFormKey& Ref : Scripts->GetWorkshopDestroyed(Workbench)) Broken.Add(FCEFormRef(Ref));
	ClientWorkshopRepairable(FCEFormRef(Workbench), Broken);
}

bool ACEPlayerController::PayWorkshopCost(const FFormKey& Workbench, TConstArrayView<TPair<FFormKey, int32>> Cost)
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const CEWorkshop::FCatalog* Catalog = Ws ? Ws->GetCatalog() : nullptr;
	if (!Scripts || !Catalog) return false;
	if (CVarWorkshopFree.GetValueOnGameThread() || ACECharacter::IsGodMode() || Cost.IsEmpty()) return true;
	TMap<FFormKey, int32>& Bench = Scripts->ReferenceContents(Workbench);
	ACECharacter* Builder = Cast<ACECharacter>(GetPawn());
	TMap<FFormKey, int32> Stock = Bench;
	if (Builder) for (const FCEInventoryItem& I : Builder->GetInventory()) Stock.FindOrAdd(I.Item.ToKey()) += I.Count;
	const TMap<FFormKey, int32> Before = Stock;
	if (!CEWorkshop::Pay(*Catalog, Stock, Cost)) return false;
	for (const TPair<FFormKey, int32>& Was : Before)
	{
		int32 Used = Was.Value - Stock.FindRef(Was.Key);
		if (Used <= 0) continue;
		int32& InBench = Bench.FindOrAdd(Was.Key);
		const int32 FromBench = FMath::Min(InBench, Used);
		InBench -= FromBench;
		if (InBench <= 0) Bench.Remove(Was.Key);
		Used -= FromBench;
		if (Used > 0 && Builder) Builder->RemoveItem(Was.Key, Used);
	}
	// Junk broken down: what wasn't needed goes to the workbench.
	for (const TPair<FFormKey, int32>& Now : Stock) if (Now.Value > Before.FindRef(Now.Key)) Bench.FindOrAdd(Now.Key) += Now.Value - Before.FindRef(Now.Key);
	return true;
}

void ACEPlayerController::ServerWorkshopRepair_Implementation(FCEFormRef Reference, FCEFormRef Workbench)
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const CEWorkshop::FWorkshop* W = WorkshopFor(GetPawn(), Workbench.ToKey());
	const CEWorkshop::FCatalog* Catalog = Ws ? Ws->GetCatalog() : nullptr;
	const FFormKey Ref = Reference.ToKey();
	if (!W || !Catalog || !Scripts || !Scripts->GetWorkshopDestroyed(W->Workbench).Contains(Ref)) { ClientNotification(TEXT("That can't be repaired")); return; }
	if (!PayWorkshopCost(W->Workbench, Catalog->RepairCost(Scripts->ReferenceBase(Ref)))) { ClientNotification(TEXT("Not enough components")); return; }
	Scripts->WorkshopRepair(Ref, W->Workbench);
	ServerWorkshopStockFor(W->Workbench);
}

void ACEPlayerController::ClientWorkshopRepairable_Implementation(FCEFormRef Workbench, const TArray<FCEFormRef>& Broken)
{
	if (!Workshop) return;
	TSet<FFormKey> Set;
	for (const FCEFormRef& B : Broken) Set.Add(B.ToKey());
	Workshop->SetRepairable(Workbench.ToKey(), MoveTemp(Set));
}

void ACEPlayerController::ServerWorkshopBuild_Implementation(FCEFormRef Recipe, FCEFormRef Workbench, FVector Location, float Yaw)
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const CEWorkshop::FWorkshop* W = WorkshopFor(GetPawn(), Workbench.ToKey());
	const CEWorkshop::FCatalog* Catalog = Ws ? Ws->GetCatalog() : nullptr;
	if (!W || !Catalog || !Scripts) { ClientNotification(TEXT("You can't build here")); return; }
	if (!W->Contains(Location)) { ClientNotification(TEXT("Outside the settlement's build area")); return; }
	const CEWorkshop::FRecipe* R = Catalog->Recipes.FindByPredicate([&](const CEWorkshop::FRecipe& X) { return X.Recipe == Recipe.ToKey(); });
	if (!R || !Catalog->IsForWorkshop(*R, W->bInterior)) { ClientNotification(TEXT("That can't be built here")); return; }
	if (!Scripts->PlayerConditionsHold(R->Conditions))
	{
		ClientNotification(TEXT("You don't meet the requirements"));
		return;
	}
	if (const int32 Max = CVarWorkshopMaxItems.GetValueOnGameThread(); Max > 0)
	{
		int32 Here = 0;
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems()) Here += I.Value.Workbench == W->Workbench ? 1 : 0;
		if (Here >= Max) { ClientNotification(TEXT("This settlement can't hold any more")); return; }
	}
	// Paid from the workbench first, then what the builder carries (junk broken down as needed).
	if (!PayWorkshopCost(W->Workbench, R->Components)) { ClientNotification(TEXT("Not enough components")); return; }
	const FFormKey Built = Ws->HostBuild(R->Created, PlacementFor(Location, Yaw), W->Workbench);
	UE_LOG(LogCommonwealth, Log, TEXT("Workshop: %s built %s (%s) at %s"), *GetName(), *R->Name, *Built.ToString(), *Location.ToCompactString());
	ServerWorkshopStockFor(W->Workbench);
}

void ACEPlayerController::ServerWorkshopMove_Implementation(FCEFormRef Reference, FCEFormRef Workbench, FVector Location, float Yaw, bool bAnywhere)
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	// Out of the build area only with Place Everywhere's timeout frozen (and its DLL here, not just the client's word).
	const bool bOutside = bAnywhere && HasPlaceEverywhere(GetWorld());
	const CEWorkshop::FWorkshop* W = WorkshopFor(GetPawn(), Workbench.ToKey(), bOutside ? 20000.0 : 1500.0);
	const FCEWorkshopItem* Item = Ws ? Ws->GetItems().Find(Reference.ToKey()) : nullptr;
	if (!W || !Item || Item->Workbench != W->Workbench || (!bOutside && !W->Contains(Location))) { ClientNotification(TEXT("You can't move that there")); return; }
	// Turned about its height; any tilt and size it was given (Place Everywhere) kept.
	FPlacement P = PlacementFor(Location, Yaw);
	P.Rotation.X = Item->Placement.Rotation.X;
	P.Rotation.Y = Item->Placement.Rotation.Y;
	P.Scale = Item->Placement.Scale;
	Ws->HostMove(Reference.ToKey(), P);
}

void ACEPlayerController::ServerWorkshopAdjust_Implementation(FCEFormRef Reference, FCEFormRef Workbench, FVector GamePosition, FVector GameRotation, float Scale, bool bAnywhere)
{
	// Place Everywhere's numpad: only where its DLL is installed.
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	if (!HasPlaceEverywhere(GetWorld()) || !Ws) return;
	const CEWorkshop::FWorkshop* W = WorkshopFor(GetPawn(), Workbench.ToKey(), bAnywhere ? 20000.0 : 1500.0);
	const FCEWorkshopItem* Item = Ws->GetItems().Find(Reference.ToKey());
	FPlacement P;
	P.Position = FVector3f(GamePosition);
	P.Rotation = FVector3f(GameRotation);
	P.Scale = FMath::Clamp(Scale, 0.01f, 100.f);
	if (!W || !Item || Item->IsWire() || Item->Workbench != W->Workbench || (!bAnywhere && !W->ContainsLocal(CEWorld::ToUnrealPosition(P.Position))))
	{
		ClientNotification(TEXT("You can't move that there"));
		return;
	}
	Ws->HostMove(Reference.ToKey(), P);
}

void ACEPlayerController::ServerWorkshopWire_Implementation(FCEFormRef From, FCEFormRef To, FCEFormRef Workbench)
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	const CEWorkshop::FWorkshop* W = WorkshopFor(GetPawn(), Workbench.ToKey());
	if (!Ws || !W) return;
	// The game's wires cost nothing to run.
	const FFormKey Wire = Ws->HostWire(From.ToKey(), To.ToKey(), W->Workbench);
	if (Wire.IsNull()) { ClientNotification(TEXT("Those can't be wired together")); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("Workshop: %s wired %s to %s (%s)"), *GetName(), *From.ToKey().ToString(), *To.ToKey().ToString(), *Wire.ToString());
}

void ACEPlayerController::ServerWorkshopRemove_Implementation(FCEFormRef Reference, FCEFormRef Workbench)
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const CEWorkshop::FWorkshop* W = WorkshopFor(GetPawn(), Workbench.ToKey());
	const CEWorkshop::FCatalog* Catalog = Ws ? Ws->GetCatalog() : nullptr;
	if (!W || !Catalog || !Scripts) return;
	const FFormKey Ref = Reference.ToKey();
	TArray<TPair<FFormKey, int32>> Parts;
	if (const FCEWorkshopItem* Item = Ws->GetItems().Find(Ref))
	{
		if (Item->Workbench != W->Workbench) return;
		Parts = Catalog->ScrapYield(Item->Base);
	}
	else
	{
		FFormKey Base;
		FTransform At;
		if (Ws->IsScrapped(Ref) || !FindWorldReference(GetWorld(), Ref, Base, At) || !W->Contains(At.GetLocation()) || !Catalog->CanScrap(Base))
		{
			ClientNotification(TEXT("That can't be scrapped"));
			return;
		}
		Parts = Catalog->ScrapYield(Base);
	}
	Yield(*Catalog, Scripts->ReferenceContents(W->Workbench), Parts);
	Ws->HostRemove(Ref);
	ServerWorkshopStockFor(W->Workbench);
}

void ACEPlayerController::ClientEnterWorkshop_Implementation(FCEFormRef Workbench)
{
	if (!Workshop) Workshop = MakeUnique<FCEWorkshopMode>(this);
	Workshop->Enter(Workbench.ToKey());
}

void ACEPlayerController::ClientWorkshopStock_Implementation(FCEFormRef Workbench, const TArray<FCEInventoryItem>& Stock, float People, float Happiness)
{
	if (Workshop) Workshop->SetStock(Workbench.ToKey(), Stock, People, Happiness);
}

void ACEPlayerController::workshop(const FString& Command, const FString& Arg)
{
	if (Command.Equals(TEXT("enter"), ESearchCase::IgnoreCase))
	{
		if (Arg.IsEmpty()) { ServerWorkshopHere(); return; }
		const FFormKey Bench = CEData::ParseFormKey(Arg);
		if (HasAuthority() && WorkshopFor(GetPawn(), Bench)) { ClientEnterWorkshop(FCEFormRef(Bench)); ServerWorkshopStockFor(Bench); }
		else UE_LOG(LogCommonwealth, Warning, TEXT("workshop enter: not at %s"), *Arg);
		return;
	}
	if (Command.Equals(TEXT("transfer"), ESearchCase::IgnoreCase))
	{
		// Tests (host): the workbench's Transfer (R at it), from wherever you stand: its inventory, with Store All Junk.
		const FFormKey Bench = CEData::ParseFormKey(Arg);
		FFormKey Base;
		FTransform At;
		if (!HasAuthority() || !FindWorldReference(GetWorld(), Bench, Base, At)) { UE_LOG(LogCommonwealth, Warning, TEXT("workshop transfer: no %s"), *Arg); return; }
		OpenContainer(Bench, Base, At.GetLocation(), true);
		if (OpenedBox == Bench) { bOpenedWorkbench = true; SendContainer(); }
		return;
	}
	if (Command.Equals(TEXT("build"), ESearchCase::IgnoreCase))
	{
		// Tests (host): builds a base (form, or editor id of a placeable kind) for the settlement you're in, 2 m ahead
		// of you (and 1.5 m further for each built before it this way).
		UCEWorkshopSubsystem* Ws = WorkshopOf(this);
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
		const CEWorkshop::FWorkshop* W = Ws && GetPawn() ? Ws->FindWorkshopAt(GetPawn()->GetActorLocation()) : nullptr;
		if (!HasAuthority() || !Data || !W) { UE_LOG(LogCommonwealth, Warning, TEXT("workshop build: not in a settlement")); return; }
		FFormKey Base = CEData::ParseFormKey(Arg);
		for (const uint32 Type : { CEData::MakeTag("ACTI"), CEData::MakeTag("STAT"), CEData::MakeTag("LIGH"), CEData::MakeTag("MSTT"), CEData::MakeTag("FURN"),
			CEData::MakeTag("SCOL"), CEData::MakeTag("CONT") })
		{
			if (!Base.IsNull()) break;
			Base = Data->GetDatabase().FindByEditorId(Type, Arg);
		}
		if (Base.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("workshop build: no %s"), *Arg); return; }
		static int32 Built = 0;
		const FVector Ahead = GetPawn()->GetActorLocation() + GetPawn()->GetActorForwardVector() * (200.0 + 150.0 * (Built++ % 8)) - FVector(0, 0, GetPawn()->GetSimpleCollisionHalfHeight());
		FPlacement P;
		P.Position = CEWorld::ToGamePosition(Ahead);
		const FFormKey Ref = Ws->HostBuild(Base, P, W->Workbench);
		UE_LOG(LogCommonwealth, Log, TEXT("workshop build: %s -> %s for %s"), *Base.ToString(), *Ref.ToString(), *W->Workbench.ToString());
		return;
	}
	if (Command.Equals(TEXT("wirelast"), ESearchCase::IgnoreCase))
	{
		// Tests (host): a wire between the two newest things built or placed.
		UCEWorkshopSubsystem* Ws = WorkshopOf(this);
		if (!Ws || !HasAuthority()) return;
		TArray<const FCEWorkshopItem*> Things;
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems()) if (!I.Value.IsWire()) Things.Add(&I.Value);
		Things.Sort([](const FCEWorkshopItem& A, const FCEWorkshopItem& B) { return A.Reference.LocalId < B.Reference.LocalId; });
		if (Things.Num() < 2) return;
		const FFormKey Wire = Ws->HostWire(Things.Last(1)->Reference, Things.Last()->Reference, Things.Last()->Workbench);
		UE_LOG(LogCommonwealth, Log, TEXT("workshop wirelast: %s - %s: %s"), *Things.Last(1)->Reference.ToString(), *Things.Last()->Reference.ToString(), *Wire.ToString());
		return;
	}
	if (Command.Equals(TEXT("dump"), ESearchCase::IgnoreCase))
	{
		// What this machine has built and scrapped, and how it's drawn (works on clients, in or out of workshop mode).
		UCEWorkshopSubsystem* Ws = WorkshopOf(this);
		if (!Ws) return;
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems())
		{
			UE_LOG(LogCommonwealth, Log, TEXT("workshop dump: built %s (%s) at %s rot %s scale %.2f for %s"), *I.Key.ToString(), *I.Value.Base.ToString(),
				*CEWorld::ToUnrealPosition(I.Value.Placement.Position).ToCompactString(), *FVector(I.Value.Placement.Rotation).ToCompactString(), I.Value.Placement.Scale,
				*I.Value.Workbench.ToString());
		}
		UE_LOG(LogCommonwealth, Log, TEXT("workshop dump: %d built, %d scrapped"), Ws->GetItems().Num(), Ws->NumScrapped());
		if (const CEWorkshop::FCatalog* Menu = Arg.Equals(TEXT("menu"), ESearchCase::IgnoreCase) ? Ws->GetCatalog() : nullptr)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("workshop dump: menu of %d recipes, %d lists with script additions"), Menu->Recipes.Num(), Ws->GetListAdditions().Num());
		}
		TArray<FString> Lines;
		Ws->DescribeDrawing(Lines);
		// What workshop mode's aim tests built things against: their bounds, in their own space.
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems())
		{
			if (I.Value.IsWire()) continue;
			FString Parts;
			for (const UCEWorkshopSubsystem::FPart& P : Ws->PartsOf(I.Value.Base))
				Parts += FString::Printf(TEXT(" [%s at %s size %s]"), *P.Path, *P.Local.GetLocation().ToCompactString(), P.Mesh ? *P.Mesh->GetBounds().GetBox().GetSize().ToCompactString() : TEXT("-"));
			const FBox B = Ws->LocalBoundsOf(I.Value.Base);
			Lines.Add(FString::Printf(TEXT("aim box %s (%s): centre %s size %s; parts%s"), *I.Key.ToString(), *I.Value.Base.ToString(),
				*B.GetCenter().ToCompactString(), *B.GetSize().ToCompactString(), *Parts));
		}
		for (const FString& L : Lines) UE_LOG(LogCommonwealth, Log, TEXT("workshop dump: %s"), *L);
		return;
	}
	if (!Workshop || !Workshop->IsActive()) { UE_LOG(LogCommonwealth, Warning, TEXT("workshop: not in workshop mode")); return; }
	Workshop->Command(Command, Arg);
}
