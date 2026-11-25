// SPDX-License-Identifier: MIT
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"

using CEData::MakeTag;

namespace
{
	TSharedPtr<const FCEGameData> DataOf(const UWorld* World)
	{
		UCEWorldSubsystem* W = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return W && W->IsGameDataReady() ? W->GetGameData(Error) : nullptr;
	}
	UCEAssetCache* CacheOf(const UWorld* World)
	{
		UCEWorldSubsystem* W = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		return W ? W->GetAssetCache() : nullptr;
	}
}

void UCEWorkshopSubsystem::OnWorldBeginPlay(UWorld& World)
{
	Super::OnWorldBeginPlay(World);
	if (World.GetNetMode() == NM_Client) return;
	if (UCEScriptSubsystem* Scripts = World.GetSubsystem<UCEScriptSubsystem>())
	{
		RestoredHandle = Scripts->OnWorkshopRestored.AddUObject(this, &UCEWorkshopSubsystem::SyncFromScripts);
	}
}

void UCEWorkshopSubsystem::Deinitialize()
{
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnWorkshopRestored.Remove(RestoredHandle);
	Super::Deinitialize();
}

void UCEWorkshopSubsystem::Tick(float)
{
}

const CEWorkshop::FCatalog* UCEWorkshopSubsystem::GetCatalog()
{
	if (Catalog) return Catalog.Get();
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Data) return nullptr;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	Catalog = CEWorkshop::FCatalog::Build(*Data, [&](const FFormKey& List)
	{
		if (Scripts) return Scripts->GetListContents(List);
		TArray<FFormKey> Out;
		FRecordData R;
		FString Error;
		if (!Data->GetDatabase().Read(List, R, Error)) return Out;
		for (int32 i = 0; i < R.Count(MakeTag("LNAM")); ++i)
		{
			uint32 Id = 0;
			if (R.Read(MakeTag("LNAM"), 0, Id, i) && Id) Out.Add(R.ResolveFormId(Id));
		}
		return Out;
	});
	return Catalog.Get();
}

void UCEWorkshopSubsystem::FindBenches()
{
	if (bBenchesFound) return;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Data) return;
	bBenchesFound = true;
	const FFormDatabase& Db = Data->GetDatabase();
	// Locations list their special references by type; workshops are their WorkshopRefType one.
	const FFormKey RefType = Db.FindByEditorId(MakeTag("LCRT"), TEXT("WorkshopRefType"));
	TSet<FFormKey> Seen;
	FString Error;
	for (const FFormKey& Location : Db.GetFormsOfType(MakeTag("LCTN")))
	{
		FRecordData R;
		if (!Db.Read(Location, R, Error)) continue;
		for (int32 f = 0; f < R.Count(MakeTag("LCSR")); ++f)
		{
			const TConstArrayView<uint8> B = R.Get(MakeTag("LCSR"), f);
			for (int32 i = 0; i + 16 <= B.Num(); i += 16)
			{
				uint32 Type, Ref, World;
				FMemory::Memcpy(&Type, B.GetData() + i, 4);
				FMemory::Memcpy(&Ref, B.GetData() + i + 4, 4);
				FMemory::Memcpy(&World, B.GetData() + i + 8, 4);
				if (!Type || !Ref || R.ResolveFormId(Type) != RefType) continue;
				const FFormKey Bench = R.ResolveFormId(Ref);
				if (Seen.Contains(Bench)) continue;
				Seen.Add(Bench);
				FRecordData Placed;
				FPlacedReference P;
				if (!Db.Read(Bench, Placed, Error) || !CEData::DecodeReference(Placed, P)) continue;
				Benches.Add({ Bench, World ? R.ResolveFormId(World) : FFormKey(), CEWorld::ToUnrealPosition(P.Placement.Position) });
			}
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %d settlements in the load order"), Benches.Num());
}

CEWorkshop::FWorkshop* UCEWorkshopSubsystem::ReadBench(FBench& Bench)
{
	if (!Bench.bRead)
	{
		Bench.bRead = true;
		const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
		if (!Data || !CEWorkshop::ReadWorkshop(*Data, Bench.Workbench, Bench.Workshop)) Bench.Workshop.Workbench = FFormKey();
		else UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s (%s): %d build area boxes"), *Bench.Workshop.Name, *Bench.Workbench.ToString(), Bench.Workshop.Area.Num());
	}
	return Bench.Workshop.Workbench.IsNull() ? nullptr : &Bench.Workshop;
}

const CEWorkshop::FWorkshop* UCEWorkshopSubsystem::FindWorkshopAt(const FVector& Point)
{
	FindBenches();
	TSet<FFormKey> LoadedCells;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) LoadedCells.Add(It->GetCell());
	for (FBench& Bench : Benches)
	{
		if (FVector::Dist2D(Bench.Location, Point) > 30000.0) continue;
		CEWorkshop::FWorkshop* W = ReadBench(Bench);
		// Interiors share coordinates: only the one whose cell is loaded.
		if (!W || (W->bInterior && !LoadedCells.Contains(W->Cell))) continue;
		if (W->Contains(Point)) return W;
	}
	return nullptr;
}

const CEWorkshop::FWorkshop* UCEWorkshopSubsystem::GetWorkshop(const FFormKey& Workbench)
{
	FindBenches();
	for (FBench& Bench : Benches) if (Bench.Workbench == Workbench) return ReadBench(Bench);
	return nullptr;
}

const TArray<UCEWorkshopSubsystem::FPart>& UCEWorkshopSubsystem::PartsOf(const FFormKey& Base)
{
	if (const TArray<FPart>* Found = PartsCache.Find(Base)) return *Found;
	TArray<FPart>& Parts = PartsCache.Add(Base);
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	UCEAssetCache* Cache = CacheOf(GetWorld());
	if (!Data || !Cache) { PartsCache.Remove(Base); static TArray<FPart> None; return None; }
	const FFormDatabase& Db = Data->GetDatabase();
	FString Error;
	if (IsActorBase(Base))
	{
		// An actor (a turret): its look's models as its bones pose them (the character itself is the game mode's).
		FCEActorLook Look;
		if (!CEWorld::ResolveLook(*Data, CEWorld::AppearanceOf(*Data, Base), Look, Error)) return Parts;
		TArray<FString> Paths = Look.Body;
		Paths.Append(Look.Head);
		FCEAssetLoadStats Stats;
		Cache->LoadActorModels(Paths, Stats);
		for (const FString& Path : Paths)
		{
			if (UStaticMesh* Mesh = Cache->BuildPosedMesh(Path)) Parts.Add({ Mesh, FTransform::Identity, FString() });
		}
		if (Parts.IsEmpty()) UE_LOG(LogCEWorld, Log, TEXT("Workshop: actor %s has no model to show (%d paths)"), *Base.ToString(), Paths.Num());
		return Parts;
	}
	auto Decode = [&](const FFormKey& Form, FBaseObject& Out)
	{
		FRecordData R;
		if (!Db.Read(Form, R, Error)) return false;
		// A form list (some recipes build one of several): its first entry.
		if (R.Type == MakeTag("FLST"))
		{
			uint32 Id = 0;
			if (!R.Read(MakeTag("LNAM"), 0, Id) || !Id || !Db.Read(R.ResolveFormId(Id), R, Error)) return false;
		}
		return CEData::DecodeBaseObject(R, Out);
	};
	FBaseObject Object;
	if (!Decode(Base, Object)) return Parts;
	TArray<TPair<FString, FTransform>> Wanted;
	if (!Object.Model.IsEmpty()) Wanted.Emplace(CEData::MeshDataPath(Object.Model), FTransform::Identity);
	TArray<TPair<FString, FTransform>> FromParts;
	for (const FStaticCollectionPart& Part : Object.Parts)
	{
		FBaseObject PartObject;
		if (!Decode(Part.Base, PartObject) || PartObject.Model.IsEmpty()) continue;
		for (const FPlacement& P : Part.Placements) FromParts.Emplace(CEData::MeshDataPath(PartObject.Model), CEWorld::ToUnrealTransform(P));
	}
	TArray<FString> Paths;
	for (const auto& W : Wanted) Paths.AddUnique(W.Key);
	for (const auto& W : FromParts) Paths.AddUnique(W.Key);
	FCEAssetLoadStats Stats;
	if (Paths.Num()) Cache->LoadMeshes(Paths, Stats);
	// A static collection drawn whole if its combined mesh is there, else part by part.
	const bool bWhole = Wanted.Num() && Cache->FindMesh(Wanted[0].Key);
	for (const auto& W : bWhole || FromParts.IsEmpty() ? Wanted : FromParts)
	{
		if (UStaticMesh* Mesh = Cache->FindMesh(W.Key)) Parts.Add({ Mesh, W.Value, W.Key });
	}
	if (Parts.IsEmpty()) UE_LOG(LogCEWorld, Log, TEXT("Workshop: nothing to draw for %s (%s)"), *Base.ToString(), *Object.Model);
	return Parts;
}

bool UCEWorkshopSubsystem::IsActorBase(const FFormKey& Base)
{
	if (const bool* Found = ActorBases.Find(Base)) return *Found;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FString Error;
	const bool bActor = Data && Data->GetDatabase().Read(Base, R, Error) && (R.Type == MakeTag("NPC_") || R.Type == MakeTag("LVLN"));
	if (Data) ActorBases.Add(Base, bActor);
	return bActor;
}

void UCEWorkshopSubsystem::Draw(const FCEWorkshopItem& Item)
{
	Undraw(Item.Reference);
	// Actors (turrets) are characters, which the game mode places like any other actor.
	if (IsActorBase(Item.Base)) return;
	UWorld* World = GetWorld();
	if (!World) return;
	if (!Holder)
	{
		FActorSpawnParameters Params;
		Params.Name = TEXT("CEWorkshopItems");
		Params.ObjectFlags |= RF_Transient;
		Holder = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
		USceneComponent* Root = NewObject<USceneComponent>(Holder);
		// Movable, as the batches are: what's built changes while it's drawn (instances added to a registered static
		// batch weren't drawn at all).
		Root->SetMobility(EComponentMobility::Movable);
		Holder->SetRootComponent(Root);
		Root->RegisterComponent();
	}
	const FTransform At = CEWorld::ToUnrealTransform(Item.Placement);
	TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>& Mine = Drawn.FindOrAdd(Item.Reference);
	for (const FPart& Part : PartsOf(Item.Base))
	{
		TObjectPtr<UInstancedStaticMeshComponent>& Batch = Batches.FindOrAdd(Part.Mesh);
		if (!Batch)
		{
			Batch = NewObject<UInstancedStaticMeshComponent>(Holder);
			Batch->SetMobility(EComponentMobility::Movable);
			Batch->SetStaticMesh(Part.Mesh);
			if (UCEAssetCache::HasCollision(Part.Mesh) || UCEAssetCache::HasSimpleCollision(Part.Mesh)) Batch->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			else Batch->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Batch->SetupAttachment(Holder->GetRootComponent());
			Batch->RegisterComponent();
		}
		const FPrimitiveInstanceId Id = Batch->AddInstanceById(Part.Local * At, /*bWorldSpace*/ true);
		Mine.Emplace(Batch.Get(), Id.Id);
	}
}

void UCEWorkshopSubsystem::Undraw(const FFormKey& Reference)
{
	TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>> Mine;
	if (!Drawn.RemoveAndCopyValue(Reference, Mine)) return;
	for (const auto& D : Mine)
	{
		if (UInstancedStaticMeshComponent* C = D.Key.Get()) C->RemoveInstanceById(FPrimitiveInstanceId{ D.Value });
	}
}

void UCEWorkshopSubsystem::SetItem(const FCEWorkshopItem& Item)
{
	Items.Add(Item.Reference, Item);
	Draw(Item);
}

void UCEWorkshopSubsystem::RemoveItem(const FFormKey& Reference)
{
	Items.Remove(Reference);
	Undraw(Reference);
}

void UCEWorkshopSubsystem::ShowInCells(const FFormKey& Reference, bool bShown)
{
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) It->ShowReferences({ { Reference, bShown } });
}

void UCEWorkshopSubsystem::SetScrapped(const FFormKey& Reference, bool bScrapped)
{
	if (bScrapped == Scrapped.Contains(Reference)) return;
	if (bScrapped) Scrapped.Add(Reference);
	else Scrapped.Remove(Reference);
	ShowInCells(Reference, !bScrapped);
}

bool UCEWorkshopSubsystem::IsScrappedIn(const UWorld* World, const FFormKey& Reference)
{
	const UCEWorkshopSubsystem* Self = World ? World->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
	return Self && Self->IsScrapped(Reference);
}

FFormKey UCEWorkshopSubsystem::ItemAt(const FHitResult& Hit) const
{
	const UInstancedStaticMeshComponent* C = Cast<UInstancedStaticMeshComponent>(Hit.GetComponent());
	if (!C || !Holder || C->GetOwner() != Holder) return FFormKey();
	for (const auto& Pair : Drawn)
	{
		for (const auto& D : Pair.Value)
		{
			if (D.Key.Get() == C && C->GetInstanceIndexForId(FPrimitiveInstanceId{ D.Value }) == Hit.Item) return Pair.Key;
		}
	}
	return FFormKey();
}

FFormKey UCEWorkshopSubsystem::HostBuild(const FFormKey& Base, const FPlacement& Placement, const FFormKey& Workbench)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return FFormKey();
	const FFormKey Ref = Scripts->WorkshopPlace(Base, Placement, Workbench);
	if (Ref.IsNull()) return Ref;
	const FCEWorkshopItem Item{ Ref, Base, Workbench, Placement };
	SetItem(Item);
	OnItemChanged.Broadcast(Item, false);
	return Ref;
}

void UCEWorkshopSubsystem::HostMove(const FFormKey& Reference, const FPlacement& Placement)
{
	FCEWorkshopItem* Item = Items.Find(Reference);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Item || !Scripts) return;
	Scripts->WorkshopMove(Reference, Placement);
	Item->Placement = Placement;
	const FCEWorkshopItem Copy = *Item;
	Draw(Copy);
	OnItemChanged.Broadcast(Copy, false);
}

void UCEWorkshopSubsystem::HostRemove(const FFormKey& Reference)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	Scripts->WorkshopRemove(Reference);
	if (const FCEWorkshopItem* Item = Items.Find(Reference))
	{
		const FCEWorkshopItem Copy = *Item;
		RemoveItem(Reference);
		OnItemChanged.Broadcast(Copy, true);
		return;
	}
	SetScrapped(Reference, true);
	OnScrappedChanged.Broadcast(Reference, true);
}

void UCEWorkshopSubsystem::SyncFromScripts()
{
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return;
	TArray<FFormKey> Built;
	Items.GenerateKeyArray(Built);
	for (const FFormKey& Ref : Built) RemoveItem(Ref);
	for (const FFormKey& Ref : Scrapped.Array()) SetScrapped(Ref, false);
	for (const UCEScriptSubsystem::FWorkshopPlaced& P : Scripts->GetWorkshopPlaced()) SetItem({ P.Reference, P.Base, P.Workbench, P.Placement });
	for (const FFormKey& Ref : Scripts->GetWorkshopRemoved()) SetScrapped(Ref, true);
	Catalog.Reset();
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %d built, %d scrapped (from the save)"), Items.Num(), Scrapped.Num());
	OnReset.Broadcast();
}

void UCEWorkshopSubsystem::DescribeDrawing(TArray<FString>& Lines) const
{
	Lines.Add(FString::Printf(TEXT("holder %s, %d batches, %d drawn items"), Holder ? *Holder->GetName() : TEXT("none"), Batches.Num(), Drawn.Num()));
	for (const auto& B : Batches)
	{
		const UInstancedStaticMeshComponent* C = B.Value;
		if (!C) { Lines.Add(TEXT("  (gone)")); continue; }
		Lines.Add(FString::Printf(TEXT("  %s: %d instances, registered %d, render state %d, visible %d hidden %d, bounds %s, world %s, material %s"),
			*GetNameSafe(B.Key), C->GetInstanceCount(), C->IsRegistered(), C->IsRenderStateCreated(), C->IsVisible(), C->bHiddenInGame,
			*C->Bounds.GetBox().ToString(), C->GetWorld() ? *C->GetWorld()->GetName() : TEXT("none"), *GetNameSafe(C->GetMaterial(0))));
	}
}

const TArray<UCEWorkshopSubsystem::FSnapPoint>& UCEWorkshopSubsystem::SnapPointsOf(const FFormKey& Base)
{
	if (const TArray<FSnapPoint>* Found = SnapCache.Find(Base)) return *Found;
	TArray<FSnapPoint> Points;
	UCEWorldSubsystem* WorldData = GetWorld() && GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = WorldData ? WorldData->GetAssetCache() : nullptr;
	for (const FPart& Part : PartsOf(Base))
	{
		const TArray<FNifConnectPoint>* Found = Cache ? Cache->FindConnectPoints(Part.Path) : nullptr;
		if (!Found) continue;
		for (const FNifConnectPoint& P : *Found)
		{
			Points.Add({ P.Name, CEWorld::ToUnrealTransform(P.Transform.Rotation, P.Transform.Translation, 1.f) * Part.Local });
		}
	}
	return SnapCache.Add(Base, MoveTemp(Points));
}

bool UCEWorkshopSubsystem::SnapPointsJoin(const FString& A, const FString& B)
{
	if (A.StartsWith(TEXT("P-WS-"), ESearchCase::IgnoreCase) || B.StartsWith(TEXT("P-WS-"), ESearchCase::IgnoreCase)) return false;
	const bool bDifA = A.EndsWith(TEXT("-Dif"), ESearchCase::IgnoreCase), bDifB = B.EndsWith(TEXT("-Dif"), ESearchCase::IgnoreCase);
	if (bDifA && bDifB) return false;
	const FString StemA = bDifA ? A.LeftChop(4) : A, StemB = bDifB ? B.LeftChop(4) : B;
	return StemA.Equals(StemB, ESearchCase::IgnoreCase);
}

const TArray<TPair<FFormKey, float>>& UCEWorkshopSubsystem::RatingValuesOf(const FFormKey& Base)
{
	if (const TArray<TPair<FFormKey, float>>* Found = RatingCache.Find(Base)) return *Found;
	TArray<TPair<FFormKey, float>> Values;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FString Error;
	if (Data && Data->GetDatabase().Read(Base, R, Error))
	{
		const TConstArrayView<uint8> B = R.Get(CEData::MakeTag("PRPS"));
		for (int32 o = 0; o + 8 <= B.Num(); o += 8)
		{
			uint32 Id;
			float V;
			FMemory::Memcpy(&Id, B.GetData() + o, 4);
			FMemory::Memcpy(&V, B.GetData() + o + 4, 4);
			const FFormKey Value = Id ? R.ResolveFormId(Id) : FFormKey();
			if (CEWorkshop::FRatings::IsRating(Value)) Values.Emplace(Value, V);
		}
	}
	return RatingCache.Add(Base, MoveTemp(Values));
}

CEWorkshop::FRatings UCEWorkshopSubsystem::RatingsOf(const FFormKey& Workbench, const FFormKey& Extra)
{
	CEWorkshop::FRatings Out;
	const CEWorkshop::FWorkshop* W = GetWorkshop(Workbench);
	if (!W) return Out;
	TSet<FFormKey> Counted;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Items)
	{
		if (Pair.Value.Workbench != Workbench) continue;
		Counted.Add(Pair.Key);
		Out.AddObject(RatingValuesOf(Pair.Value.Base));
	}
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const FCellRenderList::FItem& I : It->GetPlacedItems())
		{
			if (I.bStartsDisabled || Scrapped.Contains(I.Reference)) continue;
			const TArray<TPair<FFormKey, float>>& Values = RatingValuesOf(I.Base);
			if (Values.IsEmpty() || Counted.Contains(I.Reference) || !W->Contains(CEWorld::ToUnrealPosition(I.Placement.Position))) continue;
			Counted.Add(I.Reference);
			Out.AddObject(Values);
		}
	}
	if (!Extra.IsNull()) Out.AddObject(RatingValuesOf(Extra));
	return Out;
}
