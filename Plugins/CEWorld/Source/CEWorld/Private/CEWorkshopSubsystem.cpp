// SPDX-License-Identifier: MIT
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CELocalLightFog.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEItemEdit.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Components/BoxComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "HAL/IConsoleManager.h"
#include "Components/PointLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Components/StaticMeshComponent.h"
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
		TWeakObjectPtr<UCEWorkshopSubsystem> Weak(this);
		Scripts->ApplyObjectImpulse = [Weak](const FFormKey& Reference, const FVector3f& Direction, float Magnitude)
		{
			return Weak.IsValid() && Weak->PushItem(Reference, Direction, Magnitude);
		};
	}
}

void UCEWorkshopSubsystem::Deinitialize()
{
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnWorkshopRestored.Remove(RestoredHandle);
	Super::Deinitialize();
}

void UCEWorkshopSubsystem::Tick(float DeltaSeconds)
{
	for (TPair<FFormKey, FDoor>& Pair : Doors)
	{
		FDoor& D = Pair.Value;
		if (!D.bPlaying || !D.Pose) continue;
		if (D.bScripted)
		{
			TickScripted(Pair.Key, D, DeltaSeconds);
			continue;
		}
		D.Time += D.bReverse ? -DeltaSeconds : DeltaSeconds;
		const bool bDone = D.bReverse ? D.Time <= D.Pose->StartTime : D.Time >= D.Pose->StopTime;
		if (bDone)
		{
			D.bPlaying = false;
			// Open holds Open's last frame; shut is the rest pose.
			D.Pose = D.bOpen ? D.Pose : nullptr;
			D.Time = D.Pose ? D.Pose->StopTime : 0.f;
		}
		PoseDoor(Pair.Key, D);
	}
	if (DirtyWires.Num())
	{
		const TArray<FFormKey> Wires = DirtyWires.Array();
		DirtyWires.Reset();
		for (const FFormKey& W : Wires) if (const FCEWorkshopItem* Item = Items.Find(W)) DrawWire(*Item);
	}
	if (bPowerDirty) UpdatePower();
	TickMachines(DeltaSeconds);
}

const CEWorkshop::FCatalog* UCEWorkshopSubsystem::GetCatalog()
{
	// (Scripts edited records since it was made - a recipe's cost, a component's scrap item: made again. Whoever asks
	// next gets the new one; a pointer already handed out stays good until then.)
	const int32 Edits = CEWorld::GetRecordEditRevision();
	if (Catalog && CatalogEdits == Edits) return Catalog.Get();
	if (Catalog) UE_LOG(LogCEWorld, Log, TEXT("Workshop: scripts edited records; menu made again"));
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Data) return nullptr;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	// A client's scripts don't run: the records, plus what the host's scripts added.
	const bool bClient = GetWorld()->GetNetMode() == NM_Client;
	CatalogLists.Reset();
	auto ListContents = [&](const FFormKey& List)
	{
		CatalogLists.Add(List);
		// The scripts' list now, and anything they added to it before: mods add their menus while workshop mode is on
		// and take them out when it's left (the menu holds what it was made with, as the game's does).
		TArray<FFormKey> Out = Scripts && !bClient ? Scripts->GetListContents(List) : RecordListContents(List);
		if (const TArray<FFormKey>* Added = ListAdditions.Find(List)) for (const FFormKey& F : *Added) Out.AddUnique(F);
		return Out;
	};
	const TSharedRef<CEWorkshop::FCatalog> Built = CEWorkshop::FCatalog::Build(*Data, ListContents);
	const TSharedRef<const FCERecordEdits> RecordEdits = CEWorld::GetRecordEdits(*Data);
	if (!RecordEdits->IsEmpty())
	{
		const FFormDatabase& Db = Data->GetDatabase();
		CEWorkshop::ApplyRecordEdits(*Built, *RecordEdits,
			[&Db](const FFormKey& Recipe, FFormKey& OutCreated, TArray<FFormKey>& OutCategories)
			{
				FRecordData R;
				FString Error;
				if (!Db.Read(Recipe, R, Error)) return false;
				OutCreated = R.GetFormKey(MakeTag("CNAM"));
				const TConstArrayView<uint8> B = R.Get(MakeTag("FNAM"));
				for (int32 i = 0; i + 4 <= B.Num(); i += 4)
				{
					uint32 Id = 0;
					FMemory::Memcpy(&Id, B.GetData() + i, 4);
					if (Id) OutCategories.Add(R.ResolveFormId(Id));
				}
				return true;
			},
			[&](const FFormKey& Created)
			{
				FRecordData R;
				FString Error;
				if (Db.Read(Created, R, Error) && R.Type == MakeTag("FLST")) return ListContents(Created);
				return TArray<FFormKey>{ Created };
			});
	}
	Catalog = Built;
	CatalogEdits = Edits;
	if (!bClient) MergeListAdditions(ComputeListAdditions());
	return Catalog.Get();
}

void CEWorkshop::ApplyRecordEdits(FCatalog& Catalog, const FCERecordEdits& Edits,
	TFunctionRef<bool(const FFormKey& Recipe, FFormKey& OutCreated, TArray<FFormKey>& OutCategories)> ReadRecipe,
	TFunctionRef<TArray<FFormKey>(const FFormKey& Created)> ScrapBases)
{
	// (Counts under 1 are nothing.)
	auto Counts = [](const FCERecordEdits::FCounts& In)
	{
		TArray<TPair<FFormKey, int32>> Out;
		for (const TPair<FFormKey, int32>& P : In) if (!P.Key.IsNull() && P.Value > 0) Out.Add(P);
		return Out;
	};
	for (const TPair<FFormKey, FFormKey>& P : Edits.ScrapItems)
	{
		if (P.Value.IsNull()) Catalog.ScrapItems.Remove(P.Key);
		else Catalog.ScrapItems.Add(P.Key, P.Value);
	}
	for (const TPair<FFormKey, FCERecordEdits::FCounts>& P : Edits.MiscComponents)
	{
		TArray<TPair<FFormKey, int32>> Parts = Counts(P.Value);
		if (Parts.IsEmpty()) Catalog.ItemComponents.Remove(P.Key);
		else Catalog.ItemComponents.Add(P.Key, MoveTemp(Parts));
	}
	if (Edits.Recipes.IsEmpty()) return;
	TMap<FFormKey, int32> Listed;
	for (int32 i = 0; i < Catalog.Recipes.Num(); ++i) Listed.Add(Catalog.Recipes[i].Recipe, i);
	for (const TPair<FFormKey, FCERecordEdits::FRecipe>& E : Edits.Recipes)
	{
		const FCERecordEdits::FRecipe& Edit = E.Value;
		if (const int32* Index = Listed.Find(E.Key))
		{
			FRecipe& R = Catalog.Recipes[*Index];
			if (Edit.Components.IsSet()) R.Components = Counts(Edit.Components.GetValue());
			if (Edit.Priority.IsSet()) R.Priority = Edit.Priority.GetValue();
			if (Edit.Workbench.IsSet()) R.Workbench = Edit.Workbench.GetValue();
			if (Edit.Created.IsSet() && !Edit.Created.GetValue().IsNull() && Edit.Created.GetValue() != R.Created)
			{
				if (const int32* Was = Catalog.RecipeOfBase.Find(R.Created); Was && *Was == *Index) Catalog.RecipeOfBase.Remove(R.Created);
				R.Created = Edit.Created.GetValue();
				Catalog.RecipeOfBase.FindOrAdd(R.Created, *Index);
			}
			continue;
		}
		if (!Edit.Components.IsSet()) continue;
		FFormKey Created;
		TArray<FFormKey> Categories;
		if (!ReadRecipe(E.Key, Created, Categories)) continue;
		if (Edit.Created.IsSet()) Created = Edit.Created.GetValue();
		if (Created.IsNull()) continue;
		TArray<TPair<FFormKey, int32>> Parts = Counts(Edit.Components.GetValue());
		if (Categories.IsEmpty())
		{
			// A repair cost (no menu category).
			if (Parts.IsEmpty()) Catalog.Repair.Remove(Created);
			else Catalog.Repair.Add(Created, MoveTemp(Parts));
		}
		else if (!Catalog.ScrapKeyword.IsNull() && Categories.Contains(Catalog.ScrapKeyword))
		{
			for (const FFormKey& Base : ScrapBases(Created)) Catalog.Scrap.Add(Base, Parts);
		}
	}
}

TArray<FFormKey> UCEWorkshopSubsystem::RecordListContents(const FFormKey& List) const
{
	TArray<FFormKey> Out;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FString Error;
	if (!Data || !Data->GetDatabase().Read(List, R, Error)) return Out;
	for (int32 i = 0; i < R.Count(MakeTag("LNAM")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("LNAM"), 0, Id, i) && Id) Out.Add(R.ResolveFormId(Id));
	}
	return Out;
}

TMap<FFormKey, TArray<FFormKey>> UCEWorkshopSubsystem::ComputeListAdditions() const
{
	TMap<FFormKey, TArray<FFormKey>> Now;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return Now;
	for (const FFormKey& List : CatalogLists)
	{
		const TArray<FFormKey> Record = RecordListContents(List);
		TArray<FFormKey> Added;
		for (const FFormKey& F : Scripts->GetListContents(List)) if (!Record.Contains(F)) Added.Add(F);
		if (Added.Num()) Now.Add(List, MoveTemp(Added));
	}
	return Now;
}

bool UCEWorkshopSubsystem::MergeListAdditions(const TMap<FFormKey, TArray<FFormKey>>& Now)
{
	bool bMore = false;
	for (const TPair<FFormKey, TArray<FFormKey>>& L : Now)
	{
		TArray<FFormKey>& Into = ListAdditions.FindOrAdd(L.Key);
		for (const FFormKey& F : L.Value) if (!Into.Contains(F)) { Into.Add(F); bMore = true; }
	}
	return bMore;
}

void UCEWorkshopSubsystem::HostRefreshListAdditions()
{
	if (!Catalog || GetWorld()->GetNetMode() == NM_Client) return;
	// Only ever more (see GetCatalog): something new added since the menu was made (a mod's quest ran later) makes it
	// again (it may read more lists; caught next time).
	if (!MergeListAdditions(ComputeListAdditions())) return;
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: scripts added to the menu's lists (%d lists with additions); menu made again"), ListAdditions.Num());
	Catalog.Reset();
	GetCatalog();
}

void UCEWorkshopSubsystem::SetRemoteListAdditions(TMap<FFormKey, TArray<FFormKey>>&& Lists)
{
	ListAdditions = MoveTemp(Lists);
	bRemoteLists = true;
	Catalog.Reset();
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: the host's script additions to %d menu lists"), ListAdditions.Num());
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
		// Every version: an override that doesn't repeat the master's lists keeps them.
		for (const FRecordData& R : Db.ReadAllVersions(Location))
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

FVector UCEWorkshopSubsystem::OriginOf(const FFormKey& Workbench)
{
	const CEWorkshop::FWorkshop* W = Workbench.IsNull() ? nullptr : GetWorkshop(Workbench);
	return W ? W->Origin : FVector::ZeroVector;
}

FVector UCEWorkshopSubsystem::OriginOf(const FCEWorkshopItem& Item)
{
	if (!Item.Workbench.IsNull() || Item.Space.IsNull()) return OriginOf(Item.Workbench);
	const UGameInstance* Game = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
	const UCEWorldSubsystem* Places = Game ? Game->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	return Places ? Places->GetCellOrigin(Item.Space) : FVector::ZeroVector;
}

FTransform UCEWorkshopSubsystem::ItemTransform(const FCEWorkshopItem& Item)
{
	FTransform At = CEWorld::ToUnrealTransform(Item.Placement);
	At.AddToTranslation(OriginOf(Item));
	return At;
}

FVector UCEWorkshopSubsystem::ItemPosition(const FCEWorkshopItem& Item)
{
	return CEWorld::ToUnrealPosition(Item.Placement.Position) + OriginOf(Item);
}

CEWorkshop::FWorkshop* UCEWorkshopSubsystem::ReadBench(FBench& Bench)
{
	CEWorkshop::FWorkshop* W = ReadBenchOnce(Bench);
	if (W && Bench.bPortable)
	{
		// Where scripts have it now; no build area of its own (the fallback round it).
		UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
		FPlacement At;
		if (Scripts && Data && Scripts->FindReference(Bench.Workbench, At))
		{
			W->Location = CEWorld::ToUnrealPosition(At.Position);
			const FFormKey Cell = Scripts->CurrentCellOf(Bench.Workbench);
			if (!Cell.IsNull())
			{
				W->Cell = Cell;
				W->World = Data->GetDatabase().GetCellWorld(Cell);
				W->bInterior = W->World.IsNull();
			}
			W->Area.Reset();
			Bench.Location = W->Location;
			Bench.World = W->World;
		}
	}
	if (W)
	{
		// (The slot the place has now: the host may hold it in another for friends.)
		const UGameInstance* Game = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
		const UCEWorldSubsystem* Places = Game ? Game->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		W->Origin = Places ? Places->GetCellOrigin(W->bInterior ? W->Cell : W->World) : FVector::ZeroVector;
	}
	return W;
}

CEWorkshop::FWorkshop* UCEWorkshopSubsystem::ReadBenchOnce(FBench& Bench)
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
	const CEWorkshop::FWorkshop* Found = nullptr;
	ForEachBench([&](FBench& Bench)
	{
		if (Found || FVector::Dist2D(Bench.Location, Point - CEWorld::AreaOrigin(CEWorld::AreaSlotAt(Point))) > 30000.0) return;
		CEWorkshop::FWorkshop* W = ReadBench(Bench);
		// Interiors share coordinates: only the one whose cell is loaded.
		if (!W || (W->bInterior && !LoadedCells.Contains(W->Cell))) return;
		if (W->Contains(Point)) Found = W;
	});
	return Found;
}

const CEWorkshop::FWorkshop* UCEWorkshopSubsystem::NearestOutdoorWorkshop(const FVector& Point)
{
	FindBenches();
	const FVector Local = Point - CEWorld::AreaOrigin(CEWorld::AreaSlotAt(Point));
	const CEWorkshop::FWorkshop* Best = nullptr;
	double BestDistance = 30000.0;
	ForEachBench([&](FBench& Bench)
	{
		const double D = FVector::Dist2D(Bench.Location, Local);
		if (D > BestDistance) return;
		const CEWorkshop::FWorkshop* W = ReadBench(Bench);
		if (!W || W->bInterior) return;
		Best = W;
		BestDistance = D;
	});
	return Best;
}

const CEWorkshop::FWorkshop* UCEWorkshopSubsystem::GetWorkshop(const FFormKey& Workbench)
{
	FindBenches();
	for (FBench& Bench : Benches) if (Bench.Workbench == Workbench) return ReadBench(Bench);
	for (TUniquePtr<FBench>& Bench : PortableBenches) if (Bench->Workbench == Workbench) return ReadBench(*Bench);
	// One no location lists (a portable one a script opens): a workshop if its base is one.
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R, BaseRecord;
	FString Error;
	FPlacedReference P;
	if (!Data || !Data->GetDatabase().Read(Workbench, R, Error) || !CEData::DecodeReference(R, P) || !Data->GetDatabase().Read(P.Base, BaseRecord, Error)) return nullptr;
	const FFormKey WorkshopKeyword = Data->GetDatabase().FindByEditorId(MakeTag("KYWD"), TEXT("WorkshopKeyword"));
	const TConstArrayView<uint8> K = BaseRecord.Get(MakeTag("KWDA"));
	bool bWorkshop = false;
	for (int32 o = 0; o + 4 <= K.Num() && !bWorkshop; o += 4)
	{
		uint32 Id;
		FMemory::Memcpy(&Id, K.GetData() + o, 4);
		bWorkshop = BaseRecord.ResolveFormId(Id) == WorkshopKeyword;
	}
	if (!bWorkshop) return nullptr;
	FBench& Bench = *PortableBenches.Add_GetRef(MakeUnique<FBench>());
	Bench.Workbench = Workbench;
	Bench.bPortable = true;
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s is a portable workbench"), *Workbench.ToString());
	return ReadBench(Bench);
}

FString UCEWorkshopSubsystem::DescribeHit(const FHitResult& Hit)
{
	const UPrimitiveComponent* Component = Hit.GetComponent();
	if (!Component) return FString();
	FFormKey Found;
	bool bGlow = false;
	for (const TMap<FFormKey, TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>>* Map : { &Drawn, &GlowDrawn })
	{
		for (const auto& Pair : *Map)
		{
			for (const auto& Instance : Pair.Value)
			{
				if (Instance.Key.Get() == Component && (Hit.Item == INDEX_NONE || Instance.Value == Hit.Item)) { Found = Pair.Key; break; }
			}
			if (!Found.IsNull()) break;
		}
		if (!Found.IsNull()) { bGlow = Map == &GlowDrawn; break; }
	}
	const FCEWorkshopItem* Item = Found.IsNull() ? nullptr : Items.Find(Found);
	if (!Item) return FString();
	FString Name;
	if (const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld()))
	{
		FRecordData R;
		FBaseObject B;
		FString Error;
		if (Data->GetDatabase().Read(Item->Base, R, Error) && CEData::DecodeBaseObject(R, B)) Name = B.EditorId;
	}
	TArray<FString> Models;
	for (const FPart& Part : PartsOf(Item->Base)) Models.AddUnique(Part.Path);
	const UStaticMeshComponent* Mesh = Cast<UStaticMeshComponent>(Component);
	return FString::Printf(TEXT("%s %s (base %s '%s'%s), models %s; hit %s%s"), Item->Workbench.IsNull() ? TEXT("script-placed") : TEXT("built"),
		*Item->Reference.ToString(), *Item->Base.ToString(), *Name, Item->Workbench.IsNull() ? TEXT("") : *FString::Printf(TEXT(", workbench %s"), *Item->Workbench.ToString()),
		*FString::Join(Models, TEXT(", ")), Mesh && Mesh->GetStaticMesh() ? *Mesh->GetStaticMesh()->GetName() : *Component->GetName(), bGlow ? TEXT(" (its glow)") : TEXT(""));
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
	// A weapon: its parts as its default mods assemble it, laid on its side.
	if (TypeOf(Base) == MakeTag("WEAP"))
	{
		TArray<FCEWeaponPart> Weapon;
		if (CEWorld::AssembleWeapon(*Data, Base, Weapon, Error))
		{
			TArray<FString> Paths;
			for (const FCEWeaponPart& Part : Weapon) Paths.AddUnique(Part.Model);
			FCEAssetLoadStats Stats;
			Cache->LoadMeshes(Paths, Stats);
			const FTransform OnSide(FRotator(0.0, 0.0, 90.0), FVector(0.0, 0.0, 4.0));
			for (const FCEWeaponPart& Part : Weapon)
			{
				if (UStaticMesh* Mesh = Cache->FindMesh(Part.Model))
				{
					Parts.Add({ Mesh, CEWorld::ToUnrealTransform(Part.Transform.Rotation, Part.Transform.Translation, Part.Transform.Scale) * OnSide, Part.Model });
				}
			}
		}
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
	const bool bWhole = Wanted.Num() && (Cache->FindMesh(Wanted[0].Key) || Cache->FindAnimated(Wanted[0].Key));
	TArray<TPair<int32, FTransform>>& AddOns = AddOnCache.FindOrAdd(Base);
	AddOns.Reset();
	TArray<FGlowPart>& Glows = GlowCache.FindOrAdd(Base);
	Glows.Reset();
	for (const auto& W : bWhole || FromParts.IsEmpty() ? Wanted : FromParts)
	{
		// Its states' glow (a bulb's halo): drawn only while it's lit.
		if (const FCESwitchedGlow* Glow = Cache->FindSwitchedGlow(W.Key); Glow && Glow->Mesh) Glows.Add({ Glow->Mesh.Get(), W.Value, Glow->IsLitIn(TEXT("On")) });
		if (UStaticMesh* Mesh = Cache->FindMesh(W.Key)) Parts.Add({ Mesh, W.Value, W.Key });
		if (const TArray<FNifMesh::FAddOnNode>* Nodes = Cache->FindAddOnNodes(W.Key))
		{
			const FCEAnimatedModel* Moving = Cache->FindAnimated(W.Key);
			for (const FNifMesh::FAddOnNode& N : *Nodes)
			{
				FTransform Local = CEWorld::ToUnrealTransform(N.Transform.Rotation, N.Transform.Translation, N.Transform.Scale);
				if (N.Part != INDEX_NONE && Moving && Moving->Parts.IsValidIndex(N.Part))
				{
					const FNifTransform Rest = Moving->PartToMesh(N.Part, nullptr, 0.f);
					Local = Local * CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale);
				}
				AddOns.Emplace(N.Index, Local * W.Value);
			}
		}
		// Moving parts (a generator's flywheel, a fan's blades), as they rest.
		if (const FCEAnimatedModel* Model = Cache->FindAnimated(W.Key))
		{
			for (int32 p = 0; p < Model->PartMeshes.Num(); ++p)
			{
				if (!Model->PartMeshes[p] || (Model->HiddenParts.IsValidIndex(p) && Model->HiddenParts[p])) continue;
				const FNifTransform Rest = Model->PartToMesh(p, nullptr, 0.f);
				Parts.Add({ Model->PartMeshes[p], CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale) * W.Value, W.Key, p, W.Value });
			}
			// Skinned bodies (drawers, lids), as they rest.
			if (UStaticMesh* Rest = Model->Skinned.Num() ? Cache->BuildRestMesh(W.Key) : nullptr) Parts.Add({ Rest, W.Value, W.Key });
		}
	}
	if (Parts.IsEmpty())
	{
		const FCEAnimatedModel* Model = Wanted.Num() ? Cache->FindAnimated(Wanted[0].Key) : nullptr;
		UE_LOG(LogCEWorld, Log, TEXT("Workshop: nothing to draw for %s (%s): mesh %d, animated %d (%d parts, %d meshes, %d skinned), %d collection parts"),
			*Base.ToString(), *Object.Model, Wanted.Num() && Cache->FindMesh(Wanted[0].Key) ? 1 : 0, Model ? 1 : 0, Model ? Model->Parts.Num() : 0,
			Model ? Model->PartMeshes.Num() : 0, Model ? Model->Skinned.Num() : 0, FromParts.Num());
	}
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
	bPowerDirty = true;
	// Wires are drawn between their ends (next tick: both ends may only just be arriving); those on this redrawn too.
	if (Item.IsWire()) { DirtyWires.Add(Item.Reference); return; }
	for (const FFormKey& W : WiresOn(Item.Reference)) DirtyWires.Add(W);
	// Actors (turrets) are characters, which the game mode places like any other actor.
	if (IsActorBase(Item.Base)) return;
	// Simulating: its body is how it's drawn (physics, not the placement, moves it).
	if (InMotion.Contains(Item.Reference)) return;
	if (TriggersOf(Item.Base).Num()) TriggerItems.Add(Item.Reference);
	UWorld* World = GetWorld();
	if (!World) return;
	if (!EnsureHolder()) return;
	const FTransform At = ItemTransform(Item);
	TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>& Mine = Drawn.FindOrAdd(Item.Reference);
	for (const FPart& Part : PartsOf(Item.Base))
	{
		UInstancedStaticMeshComponent* Batch = BatchFor(Part.Mesh, Item.Base, Item.Reference, false);
		if (!Batch) continue;
		const FPrimitiveInstanceId Id = Batch->AddInstanceById(Part.Local * At, /*bWorldSpace*/ true);
		Mine.Emplace(Batch, Id.Id);
	}
	// Drawn again (moved, or arrived): an open door stays open; drawn for the first time (a loaded game): as it was left.
	if (const FDoor* Door = Doors.Find(Item.Reference); Door && (Door->bOpen || Door->bPlaying || Door->bScripted)) PoseDoor(Item.Reference, *Door);
	else if (const UCEScriptSubsystem* Remote = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		!Door && Remote && Remote->HostAnimations.Contains(Item.Reference))
	{
		// A client: what the host's scripts play on it, from as far in as it is there.
		const UCEScriptSubsystem::FHostAnimation& A = Remote->HostAnimations[Item.Reference];
		const double Now = Remote->HostClock ? Remote->HostClock() : 0.0;
		PlayAnimation(Item.Reference, A.Sequence, float(FMath::Max(Now - A.Start, 0.0)) + KINDA_SMALL_NUMBER);
	}
	else if (!Door)
	{
		const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		if (const TOptional<bool> Saved = Scripts && Scripts->SavedDoorState ? Scripts->SavedDoorState(Item.Reference) : TOptional<bool>(); Saved.Get(false))
		{
			SetDoorOpen(Item.Reference, true, false);
		}
		else if (UCEScriptSubsystem* Graphs = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
		{
			// As a cell's: a model with its own behaviour graph shows what the graph's start state plays (a fan turning).
			UCEAssetCache* Cache = CacheOf(GetWorld());
			for (const FPart& P : PartsOf(Item.Base))
			{
				const FCEAnimatedModel* Model = P.Moving != INDEX_NONE && Cache ? Cache->FindAnimated(P.Path) : nullptr;
				if (!Model) continue;
				// (Nothing driving it: its ambient loop, if it has one, as cells' things.)
				const FNifSequence* Idle = Model->BehaviorGraph.IsEmpty() ? Model->FindSequence(TEXT("SpecialIdle")) : nullptr;
				if (Idle && Idle->Cycle == 0)
				{
					PlayAnimation(Item.Reference, Idle->Name);
					break;
				}
				if (Model->BehaviorGraph.IsEmpty()) continue;
				const FString Start = Graphs->InitialObjectGraphSequence(Model->BehaviorGraph);
				if (!Start.IsEmpty() && Model->FindSequence(Start))
				{
					PlayAnimation(Item.Reference, Start);
					break;
				}
			}
		}
	}
}

namespace
{
	bool CVarMaterialSwapsOn()
	{
		static IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Render.MaterialSwaps"));
		return !V || V->GetBool();
	}
}

FFormKey UCEWorkshopSubsystem::ModelSwapOf(const FFormKey& Base)
{
	if (const FFormKey* Found = ModelSwaps.Find(Base)) return *Found;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Data) return FFormKey();
	FRecordData R;
	FString Error;
	const FFormKey Swap = Data->GetDatabase().Read(Base, R, Error) ? R.GetFormKey(MakeTag("MODS")) : FFormKey();
	ModelSwaps.Add(Base, Swap);
	return Swap;
}

UInstancedStaticMeshComponent* UCEWorkshopSubsystem::BatchFor(UStaticMesh* Mesh, const FFormKey& Base, const FFormKey& Reference, bool bGlow)
{
	if (!Mesh || !Holder) return nullptr;
	const FItemLook* Look = ItemLooks.Find(Reference);
	const FFormKey ModelSwap = CVarMaterialSwapsOn() ? ModelSwapOf(Base) : FFormKey();
	const FFormKey ScriptSwap = Look ? Look->Swap : FFormKey();
	UMaterialInterface* Overlay = Look && !bGlow ? Look->Overlay.Get() : nullptr;
	// Built water (an activator with a water type: Oasis' ponds): its water slots get that water, as placed water's do.
	const FFormKey WaterType = bGlow ? FFormKey() : WaterTypeOf(Base);
	auto Make = [&](bool bShadows)
	{
		UInstancedStaticMeshComponent* Batch = NewObject<UInstancedStaticMeshComponent>(Holder);
		Batch->SetMobility(EComponentMobility::Movable);
		Batch->SetStaticMesh(Mesh);
		if (!bGlow && (UCEAssetCache::HasCollision(Mesh) || UCEAssetCache::HasSimpleCollision(Mesh))) Batch->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		else Batch->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		if (!bShadows) Batch->SetCastShadow(false);
		Batch->SetupAttachment(Holder->GetRootComponent());
		Batch->RegisterComponent();
		return Batch;
	};
	if (ModelSwap.IsNull() && ScriptSwap.IsNull() && !Overlay && WaterType.IsNull())
	{
		TObjectPtr<UInstancedStaticMeshComponent>& Batch = Batches.FindOrAdd(Mesh);
		if (!Batch) Batch = Make(!bGlow);
		return Batch;
	}
	const uint32 SwapKey = HashCombine(GetTypeHash(ModelSwap), GetTypeHash(ScriptSwap));
	const uint32 Key = HashCombine(HashCombine(HashCombine(GetTypeHash(Mesh), SwapKey), HashCombine(GetTypeHash(Overlay), uint32(bGlow))), GetTypeHash(WaterType));
	if (UInstancedStaticMeshComponent* Found = LookBatches.FindRef(Key).Get()) return Found;
	UInstancedStaticMeshComponent* Batch = Make(!bGlow);
	if (!WaterType.IsNull()) ApplyWater(*Batch, WaterType);
	if (!SwapSets.Contains(SwapKey))
	{
		const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
		TArray<FFormKey> Swaps;
		if (!ModelSwap.IsNull()) Swaps.Add(ModelSwap);
		if (!ScriptSwap.IsNull()) Swaps.AddUnique(ScriptSwap);
		SwapSets.Add(SwapKey, Data ? CEWorld::ReadMaterialSwaps(*Data, Swaps) : TMap<FString, FString>());
	}
	if (UCEAssetCache* Cache = CacheOf(GetWorld()); Cache && SwapSets[SwapKey].Num()) Cache->ApplyMaterialSwaps(*Batch, SwapSets[SwapKey]);
	if (Overlay) Batch->SetOverlayMaterial(Overlay);
	LookBatches.Add(Key, Batch);
	LookBatchList.Add(Batch);
	LookBatchLooks.Add(Batch, { ScriptSwap, Overlay });
	return Batch;
}

FFormKey UCEWorkshopSubsystem::WaterTypeOf(const FFormKey& Base)
{
	if (const FFormKey* Found = WaterTypes.Find(Base)) return *Found;
	FFormKey Type;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FString Error;
	if (Data && Data->GetDatabase().Read(Base, R, Error) && R.Type == MakeTag("ACTI")) Type = R.GetFormKey(MakeTag("WNAM"));
	return WaterTypes.Add(Base, Type);
}

void UCEWorkshopSubsystem::ApplyWater(UInstancedStaticMeshComponent& Batch, const FFormKey& WaterType)
{
	UCEAssetCache* Cache = CacheOf(GetWorld());
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	UStaticMesh* Mesh = Batch.GetStaticMesh();
	FRecordData R;
	FString Error;
	FWaterType Type;
	if (!Cache || !Data || !Mesh || !Data->GetDatabase().Read(WaterType, R, Error) || !CEData::DecodeWaterType(R, Type)) return;
	if (!Type.NoiseTextures[0].IsEmpty())
	{
		FCEAssetLoadStats Stats;
		Cache->LoadTextures({}, { Type.NoiseTextures[0] }, Stats);
	}
	int32 Slots = 0;
	const TArray<FStaticMaterial>& Materials = Mesh->GetStaticMaterials();
	for (int32 Slot = 0; Slot < Materials.Num(); ++Slot)
	{
		if (!UCEAssetCache::IsWaterSlot(Materials[Slot].MaterialSlotName)) continue;
		Batch.SetMaterial(Slot, Cache->GetWaterMaterial(Type, false, true));
		++Slots;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: built water %s on %d slots of %s"), *Type.EditorId, Slots, *Mesh->GetName());
}

void UCEWorkshopSubsystem::SetItemLook(const FFormKey& Reference, const FFormKey& Swap, UMaterialInterface* Overlay)
{
	const FItemLook* Was = ItemLooks.Find(Reference);
	if (Swap.IsNull() && !Overlay)
	{
		if (!Was) return;
		ItemLooks.Remove(Reference);
	}
	else
	{
		if (Was && Was->Swap == Swap && Was->Overlay.Get() == Overlay) return;
		ItemLooks.Add(Reference, { Swap, Overlay });
	}
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s drawn with swap %s, %s"), *Reference.ToString(), *Swap.ToString(), Overlay ? TEXT("a shader overlay") : TEXT("no overlay"));
	// (Glow and lights come back with the power pass a redraw starts.)
	if (const FCEWorkshopItem* Item = Items.Find(Reference); Item && Drawn.Contains(Reference)) Draw(*Item);
}

bool UCEWorkshopSubsystem::GetDrawnLook(const FFormKey& Reference, FFormKey& OutSwap, bool& bOutOverlay, bool& bOutSwapped) const
{
	const TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>* Mine = Drawn.Find(Reference);
	const UInstancedStaticMeshComponent* C = Mine && Mine->Num() ? (*Mine)[0].Key.Get() : nullptr;
	if (!C) return false;
	const TPair<FFormKey, TWeakObjectPtr<UMaterialInterface>>* L = LookBatchLooks.Find(C);
	OutSwap = L ? L->Key : FFormKey();
	bOutOverlay = C->GetOverlayMaterial() != nullptr;
	bOutSwapped = false;
	const UStaticMesh* Mesh = C->GetStaticMesh();
	for (int32 i = 0; Mesh && i < C->GetNumMaterials(); ++i) bOutSwapped |= C->GetMaterial(i) != Mesh->GetMaterial(i);
	return true;
}

void UCEWorkshopSubsystem::Undraw(const FFormKey& Reference)
{
	if (TWeakObjectPtr<UStaticMeshComponent> Wire; WireComponents.RemoveAndCopyValue(Reference, Wire) && Wire.IsValid()) Wire->DestroyComponent();
	if (TArray<TWeakObjectPtr<ULocalLightComponent>> Lit; LitLights.RemoveAndCopyValue(Reference, Lit))
	{
		for (const TWeakObjectPtr<ULocalLightComponent>& L : Lit) if (L.IsValid()) L->DestroyComponent();
	}
	bPowerDirty = true;
	if (TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>> Glow; GlowDrawn.RemoveAndCopyValue(Reference, Glow))
	{
		for (const auto& D : Glow) if (UInstancedStaticMeshComponent* C = D.Key.Get()) C->RemoveInstanceById(FPrimitiveInstanceId{ D.Value });
	}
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
	StopMoving(Reference, false);
	TriggerItems.Remove(Reference);
	Items.Remove(Reference);
	Doors.Remove(Reference);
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

FFormKey UCEWorkshopSubsystem::PickBuiltBase(const FFormKey& Created) const
{
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FFormKey Pick = Created;
	for (int32 Depth = 0; Data && Depth < 8; ++Depth)
	{
		FRecordData R;
		FString Error;
		if (!Data->GetDatabase().Read(Pick, R, Error) || R.Type != MakeTag("FLST")) break;
		TArray<FFormKey> Entries = Scripts ? Scripts->GetListContents(Pick) : RecordListContents(Pick);
		if (const TArray<FFormKey>* Added = ListAdditions.Find(Pick)) for (const FFormKey& F : *Added) Entries.AddUnique(F);
		Entries.RemoveAll([](const FFormKey& F) { return F.IsNull(); });
		if (Entries.IsEmpty()) break;
		Pick = Entries[FMath::RandRange(0, Entries.Num() - 1)];
	}
	return Pick;
}

FFormKey UCEWorkshopSubsystem::HostBuild(const FFormKey& Created, const FPlacement& Placement, const FFormKey& Workbench)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return FFormKey();
	const FFormKey Base = PickBuiltBase(Created);
	const FFormKey Ref = Scripts->WorkshopPlace(Base, Placement, Workbench);
	if (Ref.IsNull()) return Ref;
	const FCEWorkshopItem Item{ Ref, Base, Workbench, Placement };
	SetItem(Item);
	OnItemChanged.Broadcast(Item, false);
	return Ref;
}

FFormKey UCEWorkshopSubsystem::HostDrop(const FFormKey& Base, int32 Count, const FPlacement& Placement)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return FFormKey();
	const FFormKey Ref = Scripts->PlaceDroppedItem(Base, Count, Placement);
	if (Ref.IsNull()) return Ref;
	const FCEWorkshopItem Item{ Ref, Base, FFormKey(), Placement };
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
	// Wires on it go with it.
	if (const FCEWorkshopItem* Item = Items.Find(Reference); Item && !Item->IsWire()) for (const FFormKey& W : WiresOn(Reference)) HostRemove(W);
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

void UCEWorkshopSubsystem::HostTake(const FFormKey& Reference)
{
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->TakeItemReference(Reference);
	if (const FCEWorkshopItem* Item = Items.Find(Reference))
	{
		const FCEWorkshopItem Copy = *Item;
		RemoveItem(Reference);
		ScriptPlaced.Remove(Reference);
		OnItemChanged.Broadcast(Copy, true);
	}
}

void UCEWorkshopSubsystem::HostSyncScriptPlaced(TConstArrayView<FCEWorkshopItem> Wanted)
{
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Data) return;
	auto IsMarkerBase = [&](const FFormKey& Base)
	{
		if (const bool* Known = MarkerBases.Find(Base)) return *Known;
		FRecordData R;
		FBaseObject Object;
		FString Error;
		// (Critters - crows, fish, insects - fly and swim by their own scripts and graphs: not drawn frozen.)
		// (A light with no model is still its light: AAF Turn The Light On's lamp lights are model-less LIGHs.)
		const bool bRead = Data->GetDatabase().Read(Base, R, Error) && CEData::DecodeBaseObject(R, Object);
		const bool bBareLight = bRead && Object.bIsLight && Object.Light.Radius > 0;
		const bool bMarker = !bRead || (CEData::IsMarker(Object) && !bBareLight)
			|| (Object.Model.IsEmpty() && Object.Parts.IsEmpty() && !bBareLight) || CEData::MeshDataPath(Object.Model).StartsWith(TEXT("meshes/critters/"));
		MarkerBases.Add(Base, bMarker);
		return bMarker;
	};
	TSet<FFormKey> Now;
	for (const FCEWorkshopItem& W : Wanted)
	{
		const FCEWorkshopItem* Have = Items.Find(W.Reference);
		if (Have && !ScriptPlaced.Contains(W.Reference)) continue; // built or dropped: the workshop's own
		if (IsMarkerBase(W.Base)) continue;
		Now.Add(W.Reference);
		if (Have && Have->Base == W.Base && Have->Placement.Position.Equals(W.Placement.Position, 0.5f) && Have->Placement.Rotation.Equals(W.Placement.Rotation, 1e-3f)) continue;
		FCEWorkshopItem Item = W;
		Item.Workbench = FFormKey();
		SetItem(Item);
		ScriptPlaced.Add(W.Reference);
		OnItemChanged.Broadcast(Item, false);
		FString Name;
		if (const TSharedPtr<const FCEGameData> NameData = DataOf(GetWorld()))
		{
			FRecordData R;
			FBaseObject B;
			FString Error;
			if (NameData->GetDatabase().Read(W.Base, R, Error) && CEData::DecodeBaseObject(R, B)) Name = B.EditorId;
		}
		UE_LOG(LogCEWorld, Log, TEXT("Workshop: drawing %s (%s '%s', %d lights, %d glows) a script placed at %s"), *W.Reference.ToString(), *W.Base.ToString(), *Name,
			LightsOf(W.Base).Num(), GlowsOf(W.Base).Num(), *FVector(W.Placement.Position).ToCompactString());
	}
	for (const FFormKey& Ref : ScriptPlaced.Array())
	{
		if (Now.Contains(Ref)) continue;
		ScriptPlaced.Remove(Ref);
		if (const FCEWorkshopItem* Item = Items.Find(Ref))
		{
			const FCEWorkshopItem Copy = *Item;
			RemoveItem(Ref);
			OnItemChanged.Broadcast(Copy, true);
		}
	}
}

void UCEWorkshopSubsystem::SyncFromScripts()
{
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return;
	TArray<FFormKey> Built;
	Items.GenerateKeyArray(Built);
	for (const FFormKey& Ref : Built) RemoveItem(Ref);
	// A loaded game: what's near loads again (OnLoad), and its power is as it was saved (no power events).
	Loaded3D.Reset();
	bQuietPower = true;
	ScriptPlaced.Reset();
	for (const FFormKey& Ref : Scrapped.Array()) SetScrapped(Ref, false);
	for (const UCEScriptSubsystem::FWorkshopPlaced& P : Scripts->GetWorkshopPlaced()) SetItem({ P.Reference, P.Base, P.Workbench, P.Placement, P.WireFrom, P.WireTo });
	for (const FFormKey& Ref : Scripts->GetWorkshopRemoved()) SetScrapped(Ref, true);
	Catalog.Reset();
	if (!bRemoteLists) ListAdditions.Reset(); // another game: its scripts' lists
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
			if (Values.IsEmpty() || Counted.Contains(I.Reference) || !W->ContainsLocal(CEWorld::ToUnrealPosition(I.Placement.Position))) continue;
			Counted.Add(I.Reference);
			Out.AddObject(Values);
		}
	}
	if (!Extra.IsNull()) Out.AddObject(RatingValuesOf(Extra));
	return Out;
}

// ---------------------------------------------------------------- power

FFormKey UCEWorkshopSubsystem::WireBase()
{
	return FFormKey(FName(TEXT("Fallout4.esm")), CEWorkshop::PowerIds::Wire);
}

const UCEWorkshopSubsystem::FPowerTraits& UCEWorkshopSubsystem::PowerTraitsOf(const FFormKey& Base)
{
	if (const FPowerTraits* Found = PowerCache.Find(Base)) return *Found;
	FPowerTraits T;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FString Error;
	if (Data && Data->GetDatabase().Read(Base, R, Error))
	{
		auto Engine = [](const FFormKey& K, uint32 Id) { return K.LocalId == Id && K.Plugin == FName(TEXT("Fallout4.esm")); };
		const TConstArrayView<uint8> Props = R.Get(MakeTag("PRPS"));
		for (int32 o = 0; o + 8 <= Props.Num(); o += 8)
		{
			uint32 Id;
			float V;
			FMemory::Memcpy(&Id, Props.GetData() + o, 4);
			FMemory::Memcpy(&V, Props.GetData() + o + 4, 4);
			const FFormKey Value = Id ? R.ResolveFormId(Id) : FFormKey();
			if (Engine(Value, CEWorkshop::PowerIds::Generated)) T.Generated = V;
			else if (Engine(Value, CEWorkshop::PowerIds::Required)) T.Required = V;
			else if (Engine(Value, CEWorkshop::PowerIds::Radiation)) T.Radius = V * CEWorld::UnitsToCm;
		}
		const TConstArrayView<uint8> Kw = R.Get(MakeTag("KWDA"));
		for (int32 o = 0; o + 4 <= Kw.Num(); o += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, Kw.GetData() + o, 4);
			const FFormKey K = R.ResolveFormId(Id);
			T.bNeedsPower |= Engine(K, CEWorkshop::PowerIds::CanBePowered);
			T.bTakesWires |= Engine(K, CEWorkshop::PowerIds::PowerConnection);
		}
		// Generators and connectors take wires whatever their keywords say.
		T.bTakesWires |= T.Generated > 0.f || T.Radius > 0.f;
	}
	return PowerCache.Add(Base, T);
}

TArray<FFormKey> UCEWorkshopSubsystem::WiresOn(const FFormKey& Reference) const
{
	TArray<FFormKey> Out;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Items)
	{
		if (Pair.Value.IsWire() && (Pair.Value.WireFrom == Reference || Pair.Value.WireTo == Reference)) Out.Add(Pair.Key);
	}
	return Out;
}

FVector UCEWorkshopSubsystem::WireAttachPoint(const FFormKey& Reference)
{
	const FCEWorkshopItem* Item = Items.Find(Reference);
	if (!Item) return FVector::ZeroVector;
	const FTransform At = ItemTransform(*Item);
	for (const FSnapPoint& P : SnapPointsOf(Item->Base))
	{
		if (P.Name.Equals(TEXT("P-WS-Snap"), ESearchCase::IgnoreCase)) return (P.Local * At).GetLocation();
	}
	FBox Box(ForceInit);
	for (const FPart& P : PartsOf(Item->Base)) Box += P.Mesh->GetBounds().GetBox().TransformBy(P.Local);
	return Box.IsValid ? At.TransformPosition(FVector(Box.GetCenter().X, Box.GetCenter().Y, Box.Max.Z)) : At.GetLocation();
}

bool UCEWorkshopSubsystem::WireCurve(const FFormKey& Wire, TArray<FVector>& OutPoints, int32 Segments) const
{
	OutPoints.Reset();
	const FCEWorkshopItem* Item = Items.Find(Wire);
	if (!Item || !Item->IsWire() || !Items.Contains(Item->WireFrom) || !Items.Contains(Item->WireTo)) return false;
	// As DrawWire hangs it: a parabola Slack x span x ce.Splines.Sag below the straight line at its middle.
	UCEWorkshopSubsystem* Self = const_cast<UCEWorkshopSubsystem*>(this);
	const FVector A = Self->WireAttachPoint(Item->WireFrom), B = Self->WireAttachPoint(Item->WireTo);
	static IConsoleVariable* SagScale = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Splines.Sag"));
	const double Sag = 0.04 * FVector::Dist(A, B) * (SagScale ? SagScale->GetFloat() : 1.f);
	Segments = FMath::Max(Segments, 1);
	for (int32 i = 0; i <= Segments; ++i)
	{
		const double T = double(i) / Segments;
		OutPoints.Add(FMath::Lerp(A, B, T) - FVector(0, 0, 4.0 * Sag * T * (1.0 - T)));
	}
	return true;
}

FFormKey UCEWorkshopSubsystem::WireAlong(const FVector& Start, const FVector& Direction, const FFormKey& Workbench, double& Nearest, double Tolerance) const
{
	FFormKey Best;
	TArray<FVector> Points;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Items)
	{
		if (!Pair.Value.IsWire() || Pair.Value.Workbench != Workbench || !WireCurve(Pair.Key, Points)) continue;
		for (int32 i = 0; i + 1 < Points.Num(); ++i)
		{
			// Closest approach of the view ray to this piece of the wire.
			FVector OnRay, OnWire;
			FMath::SegmentDistToSegmentSafe(Start, Start + Direction * Nearest, Points[i], Points[i + 1], OnRay, OnWire);
			const double Along = FVector::Dist(Start, OnRay);
			if (Along >= Nearest || FVector::Dist(OnRay, OnWire) > Tolerance + Along * 0.01) continue;
			Nearest = Along;
			Best = Pair.Key;
		}
	}
	return Best;
}

void UCEWorkshopSubsystem::DrawWire(const FCEWorkshopItem& Wire)
{
	if (TWeakObjectPtr<UStaticMeshComponent> Old; WireComponents.RemoveAndCopyValue(Wire.Reference, Old) && Old.IsValid()) Old->DestroyComponent();
	if (!Items.Contains(Wire.WireFrom) || !Items.Contains(Wire.WireTo) || !Holder && !GetWorld()) return;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	UCEAssetCache* Cache = CacheOf(GetWorld());
	if (!Data || !Cache) return;
	if (!EnsureHolder()) return;
	FCellRenderList::FSpline Spline;
	Spline.Reference = Wire.Reference;
	Spline.Base = Wire.Base;
	Spline.Start = FVector3f(CEWorld::ToGamePosition(WireAttachPoint(Wire.WireFrom)));
	Spline.End = FVector3f(CEWorld::ToGamePosition(WireAttachPoint(Wire.WireTo)));
	// A little slack, as the game hangs its wires.
	Spline.Slack = 0.04f;
	Spline.Thickness = 1.2f;
	FRecordData R;
	FString Error;
	FBaseObject Base;
	if (Data->GetDatabase().Read(Wire.Base, R, Error) && CEData::DecodeBaseObject(R, Base) && Base.bIsSpline)
	{
		Spline.Type = Base.Spline;
		FRecordData Set;
		if (!Base.Spline.TextureSet.IsNull() && Data->GetDatabase().Read(Base.Spline.TextureSet, Set, Error))
		{
			Spline.Diffuse = CEData::TextureDataPath(Set.GetString(MakeTag("TX00")));
			Spline.Normal = CEData::TextureDataPath(Set.GetString(MakeTag("TX01")));
		}
	}
	FCEAssetLoadStats Stats;
	UStaticMesh* Mesh = ACECellActor::BuildSplineMesh(Holder, { Spline }, *Cache, Stats);
	if (!Mesh) return;
	UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(Holder);
	C->SetMobility(EComponentMobility::Movable);
	C->SetStaticMesh(Mesh);
	C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	C->SetupAttachment(Holder->GetRootComponent());
	C->SetRelativeLocation(OriginOf(Wire.Workbench)); // (the spline is measured in the place: laid out in its slot)
	C->RegisterComponent();
	WireComponents.Add(Wire.Reference, C);
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: wire %s drawn, %.0f cm (%s)"), *Wire.Reference.ToString(), FVector::Dist(CEWorld::ToUnrealPosition(Spline.Start), CEWorld::ToUnrealPosition(Spline.End)),
		Spline.Diffuse.IsEmpty() ? TEXT("no texture") : *Spline.Diffuse);
}

void UCEWorkshopSubsystem::UpdatePower()
{
	bPowerDirty = false;
	TArray<CEWorkshop::FPowerNode> Nodes;
	TArray<CEWorkshop::FPowerWire> Wires;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Items)
	{
		if (Pair.Value.IsWire()) { Wires.Add({ Pair.Value.WireFrom, Pair.Value.WireTo }); continue; }
		const FPowerTraits& T = PowerTraitsOf(Pair.Value.Base);
		if (!T.Matters()) continue;
		Nodes.Add({ Pair.Key, CEWorld::ToUnrealPosition(Pair.Value.Placement.Position), T.Generated, T.Required, T.Radius, T.bNeedsPower });
	}
	TSet<FFormKey> Now = CEWorkshop::ComputePower(Nodes, Wires);
	const TSet<FFormKey> Lost = Powered.Difference(Now), Gained = Now.Difference(Powered);
	Powered = MoveTemp(Now);
	// Lights: on while powered, or always if the thing needs no power (a lamp on its own oil).
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Items)
	{
		if (Pair.Value.IsWire() || !Drawn.Contains(Pair.Key)) continue;
		const bool bLit = !PowerTraitsOf(Pair.Value.Base).bNeedsPower || Powered.Contains(Pair.Key);
		if (!LightsOf(Pair.Value.Base).IsEmpty()) SetLit(Pair.Value, bLit);
		if (!GlowsOf(Pair.Value.Base).IsEmpty()) SetGlow(Pair.Value, bLit);
	}
	for (const FFormKey& R : Lost) OnPowerChanged.Broadcast(R, false);
	for (const FFormKey& R : Gained) OnPowerChanged.Broadcast(R, true);
	// Their scripts hear it (a belt starts running, a machine its timer) - not on the first count after a game is
	// loaded, which only finds what was already so.
	if (UCEScriptSubsystem* Scripts = GetWorld() && GetWorld()->GetNetMode() != NM_Client ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr; Scripts && !bQuietPower)
	{
		for (const FFormKey& R : Lost) if (Items.Contains(R)) Scripts->NotifyPower(R, false);
		for (const FFormKey& R : Gained) Scripts->NotifyPower(R, true);
	}
	bQuietPower = false;
	if (Lost.Num() || Gained.Num()) UE_LOG(LogCEWorld, Log, TEXT("Workshop power: %d powered (%d on, %d off)"), Powered.Num(), Gained.Num(), Lost.Num());
}

TMap<FFormKey, int32> UCEWorkshopSubsystem::PowerGridsAt(const FFormKey& Workbench)
{
	TArray<CEWorkshop::FPowerNode> Nodes;
	TArray<CEWorkshop::FPowerWire> Wires;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Items)
	{
		if (Pair.Value.Workbench != Workbench) continue;
		if (Pair.Value.IsWire()) { Wires.Add({ Pair.Value.WireFrom, Pair.Value.WireTo }); continue; }
		const FPowerTraits& T = PowerTraitsOf(Pair.Value.Base);
		if (!T.Matters()) continue;
		Nodes.Add({ Pair.Key, CEWorld::ToUnrealPosition(Pair.Value.Placement.Position), T.Generated, T.Required, T.Radius, T.bNeedsPower });
	}
	const TArray<int32> Grid = CEWorkshop::PowerGrids(Nodes, Wires);
	TMap<FFormKey, int32> Out;
	for (int32 i = 0; i < Nodes.Num(); ++i) Out.Add(Nodes[i].Reference, Grid[i]);
	return Out;
}

FFormKey UCEWorkshopSubsystem::NativeTerminalOf(const FFormKey& Base)
{
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FString Error;
	return Data && Data->GetDatabase().Read(Base, R, Error) ? R.GetFormKey(MakeTag("NTRM")) : FFormKey();
}

FFormKey UCEWorkshopSubsystem::TerminalLinkedFrom(const FFormKey& Thing, const FFormKey& Keyword)
{
	const FCEWorkshopItem* Me = Items.Find(Thing);
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Me || !Data || Keyword.IsNull()) return FFormKey();
	const TMap<FFormKey, int32> Grids = PowerGridsAt(Me->Workbench);
	const int32* Mine = Grids.Find(Thing);
	if (!Mine) return FFormKey();
	FRecordData R;
	FString Error;
	for (const TPair<FFormKey, int32>& G : Grids)
	{
		const FCEWorkshopItem* Other = G.Value == *Mine && G.Key != Thing ? Items.Find(G.Key) : nullptr;
		if (Other && Data->GetDatabase().Read(Other->Base, R, Error) && R.Type == MakeTag("TERM") && TerminalReaches(G.Key, Keyword).Contains(Thing)) return G.Key;
	}
	return FFormKey();
}

TArray<FFormKey> UCEWorkshopSubsystem::TerminalReaches(const FFormKey& Terminal, const FFormKey& Keyword)
{
	TArray<FFormKey> Out;
	const FCEWorkshopItem* Me = Items.Find(Terminal);
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Me || !Data) return Out;
	FRecordData R;
	FString Error;
	if (!Data->GetDatabase().Read(Me->Base, R, Error) || R.Type != MakeTag("TERM")) return Out;
	const TMap<FFormKey, int32> Grids = PowerGridsAt(Me->Workbench);
	const int32* Mine = Grids.Find(Terminal);
	if (!Mine) return Out;
	for (const TPair<FFormKey, int32>& G : Grids)
	{
		const FCEWorkshopItem* Other = G.Value == *Mine && G.Key != Terminal ? Items.Find(G.Key) : nullptr;
		FRecordData B;
		if (!Other || !Data->GetDatabase().Read(Other->Base, B, Error)) continue;
		bool bReaches = false;
		if (Keyword.IsNull()) bReaches = !B.GetFormKey(MakeTag("NTRM")).IsNull();
		else
		{
			const TConstArrayView<uint8> K = B.Get(MakeTag("KWDA"));
			for (int32 i = 0; i + 4 <= K.Num() && !bReaches; i += 4)
			{
				uint32 Id = 0;
				FMemory::Memcpy(&Id, K.GetData() + i, 4);
				bReaches = Id && B.ResolveFormId(Id) == Keyword;
			}
		}
		if (bReaches) Out.Add(G.Key);
	}
	// (A fixed order: the terminal's lines stay put between pages.)
	Out.Sort([](const FFormKey& A, const FFormKey& B) { return A.ToString() < B.ToString(); });
	return Out;
}

bool UCEWorkshopSubsystem::HostScrapOrStore(const FFormKey& Reference, const FFormKey& Workbench, bool bStore)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const CEWorkshop::FCatalog* Recipes = GetCatalog();
	if (!Scripts || !Recipes || Reference.IsNull()) return false;
	FFormKey Base, Bench = Workbench;
	if (const FCEWorkshopItem* Item = Items.Find(Reference))
	{
		if (!Workbench.IsNull() && Item->Workbench != Workbench) return false;
		Base = Item->Base;
		Bench = Item->Workbench;
		// Wires cost nothing and give nothing back.
		if (Item->IsWire()) Base = FFormKey();
	}
	else
	{
		Base = Scripts->ReferenceBase(Reference);
		if (IsScrapped(Reference) || Base.IsNull() || !Recipes->CanScrap(Base)) return false;
	}
	if (!Bench.IsNull() && !Base.IsNull())
	{
		if (bStore) Scripts->ChangeReferenceItem(Bench, Base, 1);
		else
		{
			TMap<FFormKey, int32>& Stock = Scripts->ReferenceContents(Bench);
			for (const TPair<FFormKey, int32>& P : Recipes->ScrapYield(Base))
			{
				const FFormKey* Unit = Recipes->ScrapItems.Find(P.Key);
				Stock.FindOrAdd(Unit ? *Unit : P.Key) += P.Value;
			}
		}
	}
	HostRemove(Reference);
	return true;
}

FFormKey UCEWorkshopSubsystem::HostWire(const FFormKey& From, const FFormKey& To, const FFormKey& Workbench)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FCEWorkshopItem* A = Items.Find(From);
	const FCEWorkshopItem* B = Items.Find(To);
	if (!Scripts || From == To || !A || !B || A->IsWire() || B->IsWire() || A->Workbench != Workbench || B->Workbench != Workbench) return FFormKey();
	if (!PowerTraitsOf(A->Base).bTakesWires || !PowerTraitsOf(B->Base).bTakesWires) return FFormKey();
	for (const FFormKey& W : WiresOn(From))
	{
		const FCEWorkshopItem& Existing = Items[W];
		if (Existing.WireFrom == To || Existing.WireTo == To) return FFormKey();
	}
	FPlacement Middle;
	Middle.Position = (A->Placement.Position + B->Placement.Position) * 0.5f;
	const FFormKey Ref = Scripts->WorkshopPlaceWire(WireBase(), Middle, Workbench, From, To);
	if (Ref.IsNull()) return Ref;
	const FCEWorkshopItem Item{ Ref, WireBase(), Workbench, Middle, From, To };
	SetItem(Item);
	OnItemChanged.Broadcast(Item, false);
	return Ref;
}

FBox UCEWorkshopSubsystem::LocalBoundsOf(const FFormKey& Base)
{
	if (const FBox* Found = BoundsCache.Find(Base)) return *Found;
	// Solid parts only: a construction light's lamp head carries its beam, an additive cone over 4 m long, and the
	// box round that caught the aim meant for whatever stood near the light (a generator: no wire could be started).
	auto Solid = [](const UStaticMesh& Mesh)
	{
		for (const FStaticMaterial& M : Mesh.GetStaticMaterials())
		{
			const EBlendMode Blend = M.MaterialInterface ? M.MaterialInterface->GetBlendMode() : BLEND_Opaque;
			if (Blend == BLEND_Opaque || Blend == BLEND_Masked) return true;
		}
		return false;
	};
	FBox Box(ForceInit), All(ForceInit);
	for (const FPart& P : PartsOf(Base))
	{
		if (!P.Mesh) continue;
		const FBox Part = P.Mesh->GetBounds().GetBox().TransformBy(P.Local);
		All += Part;
		if (Solid(*P.Mesh)) Box += Part;
	}
	return BoundsCache.Add(Base, Box.IsValid ? Box : All);
}

AActor* UCEWorkshopSubsystem::EnsureHolder()
{
	if (Holder) return Holder;
	UWorld* World = GetWorld();
	if (!World) return nullptr;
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
	return Holder;
}

const TArray<UCEWorkshopSubsystem::FAddOnLight>& UCEWorkshopSubsystem::LightsOf(const FFormKey& Base)
{
	if (const TArray<FAddOnLight>* Found = LightCache.Find(Base)) return *Found;
	static const TArray<FAddOnLight> None;
	PartsOf(Base);
	const TArray<TPair<int32, FTransform>>* AddOns = AddOnCache.Find(Base);
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Data) return None;
	TArray<FAddOnLight>& Lights = LightCache.Add(Base);
	const FFormDatabase& Db = Data->GetDatabase();
	FString Error;
	// A light itself (a hanging bulb is a LIGH with a model): its light where the model hangs it (P-AttachLight), else
	// at its origin.
	{
		FRecordData R;
		FBaseObject Self;
		if (Db.Read(Base, R, Error) && CEData::DecodeBaseObject(R, Self) && Self.bIsLight && Self.Light.Radius > 0)
		{
			FTransform Local = FTransform::Identity;
			UCEAssetCache* Cache = CacheOf(GetWorld());
			const TArray<FNifConnectPoint>* Points = Cache && !Self.Model.IsEmpty() ? Cache->FindConnectPoints(CEData::MeshDataPath(Self.Model)) : nullptr;
			for (const FNifConnectPoint& P : Points ? *Points : TArray<FNifConnectPoint>())
			{
				if (P.Name.Equals(TEXT("P-AttachLight"), ESearchCase::IgnoreCase)) { Local = CEWorld::ToUnrealTransform(P.Transform.Rotation, P.Transform.Translation, 1.f); break; }
			}
			Lights.Add({ Local, Self.Light });
		}
	}
	if (!AddOns || AddOns->IsEmpty()) return Lights;
	BuildAddOnIndex();
	for (const TPair<int32, FTransform>& A : *AddOns)
	{
		const FFormKey* LightForm = AddOnLightIndex.Find(A.Key);
		FRecordData R;
		FBaseObject Light;
		if (!LightForm || !Db.Read(*LightForm, R, Error) || !CEData::DecodeBaseObject(R, Light) || !Light.bIsLight || Light.Light.Radius == 0) continue;
		Lights.Add({ A.Value, Light.Light });
	}
	return Lights;
}

void UCEWorkshopSubsystem::BuildAddOnIndex()
{
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (bAddOnIndexBuilt || !Data) return;
	bAddOnIndexBuilt = true;
	const FFormDatabase& Db = Data->GetDatabase();
	FString Error;
	for (const FFormKey& Form : Db.GetFormsOfType(MakeTag("ADDN")))
	{
		FRecordData R;
		int32 Index = 0;
		uint32 Light = 0;
		if (!Db.Read(Form, R, Error) || !R.Read(MakeTag("DATA"), 0, Index) || !R.Read(MakeTag("LNAM"), 0, Light) || !Light) continue;
		AddOnLightIndex.Add(Index, R.ResolveFormId(Light));
	}
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %d add-ons with lights"), AddOnLightIndex.Num());
}

bool UCEWorkshopSubsystem::LightOfAddOn(int32 Index, FLightInfo& Out)
{
	BuildAddOnIndex();
	const FFormKey* LightForm = AddOnLightIndex.Find(Index);
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FBaseObject Light;
	FString Error;
	if (!LightForm || !Data || !Data->GetDatabase().Read(*LightForm, R, Error) || !CEData::DecodeBaseObject(R, Light) || !Light.bIsLight || Light.Light.Radius == 0) return false;
	Out = Light.Light;
	return true;
}

void UCEWorkshopSubsystem::SetGlow(const FCEWorkshopItem& Item, bool bLit)
{
	if (!bLit)
	{
		if (TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>> Glow; GlowDrawn.RemoveAndCopyValue(Item.Reference, Glow))
		{
			for (const auto& D : Glow) if (UInstancedStaticMeshComponent* C = D.Key.Get()) C->RemoveInstanceById(FPrimitiveInstanceId{ D.Value });
		}
		return;
	}
	if (GlowDrawn.Contains(Item.Reference) || !EnsureHolder()) return;
	const FTransform At = ItemTransform(Item);
	TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>& Mine = GlowDrawn.Add(Item.Reference);
	for (const FGlowPart& G : GlowsOf(Item.Base))
	{
		UStaticMesh* Mesh = G.Mesh.Get();
		if (!Mesh || !G.bLitWhenOn) continue;
		UInstancedStaticMeshComponent* Batch = BatchFor(Mesh, Item.Base, Item.Reference, true);
		if (!Batch) continue;
		Mine.Emplace(Batch, Batch->AddInstanceById(G.Local * At, true).Id);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s glows (%d glow meshes)"), *Item.Reference.ToString(), Mine.Num());
}

void UCEWorkshopSubsystem::SetLit(const FCEWorkshopItem& Item, bool bLit)
{
	if (!bLit)
	{
		if (TArray<TWeakObjectPtr<ULocalLightComponent>> Lit; LitLights.RemoveAndCopyValue(Item.Reference, Lit))
		{
			for (const TWeakObjectPtr<ULocalLightComponent>& L : Lit) if (L.IsValid()) L->DestroyComponent();
			UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s dark"), *Item.Reference.ToString());
		}
		return;
	}
	if (LitLights.Contains(Item.Reference) || !EnsureHolder()) return;
	static IConsoleVariable* Intensity = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.LightIntensity"));
	const FTransform At = ItemTransform(Item);
	TArray<TWeakObjectPtr<ULocalLightComponent>>& Lit = LitLights.Add(Item.Reference);
	for (const FAddOnLight& L : LightsOf(Item.Base))
	{
		// LIGH DATA flags (as the cell's lights read them): shadowed/unshadowed spot; shadowed spot, hemi, omni; negative.
		constexpr uint32 Spot = 0x400 | 0x4000, Shadow = 0x400 | 0x800 | 0x1000, Negative = 0x4;
		if (L.Light.Flags & Negative) continue;
		const bool bSpot = (L.Light.Flags & Spot) != 0;
		ULocalLightComponent* Light = nullptr;
		FTransform World = L.Local * At;
		if (bSpot)
		{
			USpotLightComponent* S = NewObject<USpotLightComponent>(Holder);
			S->SetOuterConeAngle(FMath::Clamp(L.Light.FieldOfView * 0.5f, 1.f, 89.f));
			S->SetInnerConeAngle(FMath::Clamp(L.Light.FieldOfView * 0.35f, 0.f, 89.f));
			// Spots on a model's node shine along the node's +X (Gamebryo lights' direction), not a reference's forward.
			World.SetRotation(World.GetRotation().GetAxisX().ToOrientationQuat());
			Light = S;
		}
		else Light = NewObject<UPointLightComponent>(Holder);
		UPointLightComponent* Point = CastChecked<UPointLightComponent>(Light);
		Point->bUseInverseSquaredFalloff = false;
		Point->LightFalloffExponent = FMath::Max(0.1f, L.Light.FalloffExponent);
		Light->SetMobility(EComponentMobility::Movable);
		Light->SetAttenuationRadius(float(L.Light.Radius * CEWorld::UnitsToCm));
		Light->SetLightColor(FLinearColor(FColor(L.Light.Color.R, L.Light.Color.G, L.Light.Color.B)));
		Light->SetIntensity(FMath::Max(0.f, L.Light.Fade) * (Intensity ? Intensity->GetFloat() : 1.f));
		Light->SetCastShadows((L.Light.Flags & Shadow) != 0);
		World.SetScale3D(FVector::OneVector);
		Light->SetupAttachment(Holder->GetRootComponent());
		Light->SetWorldTransform(World);
		Light->SetVolumetricScatteringIntensity(CEWorld::LocalLightFogScatter());
		Light->RegisterComponent();
		Lit.Add(Light);
		UE_LOG(LogCEWorld, Verbose, TEXT("Workshop light: %s at %s facing %s, radius %u, fov %.0f, fade %.2f, flags %X"), bSpot ? TEXT("spot") : TEXT("omni"),
			*World.GetLocation().ToString(), *World.GetRotation().Vector().ToString(), L.Light.Radius, L.Light.FieldOfView, L.Light.Fade, L.Light.Flags);
	}
	TArray<FString> Models;
	for (const FPart& Part : PartsOf(Item.Base)) Models.AddUnique(Part.Path);
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s lit (%d lights; base %s, models %s)"), *Item.Reference.ToString(), Lit.Num(), *Item.Base.ToString(), *FString::Join(Models, TEXT(", ")));
}

uint32 UCEWorkshopSubsystem::TypeOf(const FFormKey& Base)
{
	if (const uint32* Found = TypeCache.Find(Base)) return *Found;
	uint32 Type = 0;
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	FRecordData R;
	FString Error;
	if (Data && Data->GetDatabase().Read(Base, R, Error))
	{
		uint32 Id = 0;
		if (R.Type == MakeTag("FLST") && R.Read(MakeTag("LNAM"), 0, Id) && Id && Data->GetDatabase().Read(R.ResolveFormId(Id), R, Error)) Type = R.Type;
		else if (R.Type != MakeTag("FLST")) Type = R.Type;
	}
	return TypeCache.Add(Base, Type);
}

const FCEAnimatedModel* UCEWorkshopSubsystem::DoorModel(const FFormKey& Base)
{
	if (TypeOf(Base) != MakeTag("DOOR")) return nullptr;
	UCEAssetCache* Cache = CacheOf(GetWorld());
	if (!Cache) return nullptr;
	for (const FPart& P : PartsOf(Base))
	{
		if (P.Moving == INDEX_NONE) continue;
		const FCEAnimatedModel* Model = Cache->FindAnimated(P.Path);
		if (Model && Model->FindSequence(TEXT("Open"))) return Model;
	}
	return nullptr;
}

TOptional<bool> UCEWorkshopSubsystem::IsDoorOpen(const FFormKey& Reference) const
{
	if (const FDoor* D = Doors.Find(Reference)) return D->bOpen;
	const FCEWorkshopItem* Item = Items.Find(Reference);
	return Item && const_cast<UCEWorkshopSubsystem*>(this)->DoorModel(Item->Base) ? TOptional<bool>(false) : TOptional<bool>();
}

bool UCEWorkshopSubsystem::SetDoorOpen(const FFormKey& Reference, bool bOpen, bool bAnimate)
{
	const FCEWorkshopItem* Item = Items.Find(Reference);
	const FCEAnimatedModel* Model = Item ? DoorModel(Item->Base) : nullptr;
	if (!Model) return false;
	FDoor& D = Doors.FindOrAdd(Reference);
	if (D.bScripted) { D.bScripted = false; D.bOpen = !bOpen; }
	if (D.bOpen == bOpen) return true;
	const FNifSequence* Open = Model->FindSequence(TEXT("Open"));
	const FNifSequence* Close = Model->FindSequence(TEXT("Close"));
	// As the game's doors (and ACECellActor::ToggleAnimated): Open forward; Close, or Open backwards; turning back
	// mid-swing carries on from where it is.
	const float Elapsed = D.Pose ? (D.bReverse ? D.Pose->StopTime - D.Time : D.Time - D.Pose->StartTime) : 0.f;
	const bool bWasPlaying = D.bPlaying;
	D.bOpen = bOpen;
	D.bPlaying = bAnimate;
	D.bReverse = false;
	if (bOpen) { D.Pose = Open; D.Time = bWasPlaying ? FMath::Max(Open->StartTime, Open->StopTime - Elapsed) : Open->StartTime; }
	else if (Close) { D.Pose = Close; D.Time = bWasPlaying ? FMath::Max(Close->StartTime, Close->StopTime - Elapsed) : Close->StartTime; }
	else { D.Pose = Open; D.bReverse = true; D.Time = bWasPlaying ? FMath::Min(Open->StopTime, Open->StartTime + Elapsed) : Open->StopTime; }
	if (!bAnimate)
	{
		D.Pose = bOpen ? Open : nullptr;
		D.Time = bOpen ? Open->StopTime : 0.f;
	}
	PoseDoor(Reference, D);
	// Its sounds (DOOR SNAM / ANAM), where it stands.
	if (bAnimate)
	{
		const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
		FRecordData R;
		FBaseObject Door;
		FString Error;
		if (Data && Data->GetDatabase().Read(Item->Base, R, Error) && CEData::DecodeBaseObject(R, Door))
		{
			const FFormKey Sound = bOpen ? Door.OpenSound : Door.CloseSound;
			if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this); Audio && !Sound.IsNull()) Audio->Play(Sound, ItemPosition(*Item));
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: door %s %s"), *Reference.ToString(), bOpen ? TEXT("opens") : TEXT("shuts"));
	return true;
}

bool UCEWorkshopSubsystem::HasAnimated(const FFormKey& Reference)
{
	const FCEWorkshopItem* Item = Items.Find(Reference);
	if (!Item || !Drawn.Contains(Reference)) return false;
	for (const FPart& P : PartsOf(Item->Base)) if (P.Moving != INDEX_NONE) return true;
	return false;
}

bool UCEWorkshopSubsystem::PlayAnimation(const FFormKey& Reference, const FString& Name, float Skip)
{
	const FCEWorkshopItem* Item = Items.Find(Reference);
	UCEAssetCache* Cache = CacheOf(GetWorld());
	if (!Item || !Cache || !Drawn.Contains(Reference)) return false;
	const FNifSequence* Sequence = nullptr;
	for (const FPart& P : PartsOf(Item->Base))
	{
		const FCEAnimatedModel* Model = P.Moving != INDEX_NONE ? Cache->FindAnimated(P.Path) : nullptr;
		if (Model && (Sequence = Model->FindSequence(Name)) != nullptr) break;
	}
	if (!Sequence) return false;
	FDoor& D = Doors.FindOrAdd(Reference);
	D.Pose = Sequence;
	D.Time = Sequence->StartTime;
	D.bPlaying = true;
	D.bReverse = false;
	D.bScripted = true;
	if (Name.Equals(TEXT("Open"), ESearchCase::IgnoreCase)) D.bOpen = true;
	if (Name.Equals(TEXT("Close"), ESearchCase::IgnoreCase)) D.bOpen = false;
	if (Skip > 0.f)
	{
		// Partway through already (a client catching up): looping ones round again, one-shots done hold their end.
		const float Length = Sequence->StopTime - Sequence->StartTime;
		if (Sequence->Cycle == 0 && Length > 0.f) D.Time = Sequence->StartTime + FMath::Fmod(Skip, Length);
		else if (Skip >= Length) { D.Time = Sequence->StopTime; D.bPlaying = false; }
		else D.Time = Sequence->StartTime + Skip;
	}
	PoseDoor(Reference, D);
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s plays %s (%.1f s%s)"), *Reference.ToString(), *Sequence->Name, Sequence->StopTime - Sequence->StartTime,
		Sequence->Cycle == 0 ? TEXT(", looping") : TEXT(""));
	if (GetWorld()->GetNetMode() != NM_Client)
	{
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnObjectAnimation.Broadcast(Reference, Name);
	}
	return true;
}

void UCEWorkshopSubsystem::TickScripted(const FFormKey& Reference, FDoor& D, float DeltaSeconds)
{
	const FNifSequence& Sequence = *D.Pose;
	const float Before = D.Time;
	D.Time += DeltaSeconds;
	UCEScriptSubsystem* Scripts = GetWorld()->GetNetMode() != NM_Client ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	// Text keys passed are animation events (as a cell's things: unless its own behaviour graph raises them).
	if (Scripts && !Scripts->HasObjectGraph(Reference))
	{
		for (const TPair<float, FString>& Key : Sequence.TextKeys)
		{
			if (Key.Key > Before && Key.Key <= D.Time) Scripts->OnAnimationEvent(Reference, Key.Value);
		}
	}
	if (D.Time >= Sequence.StopTime)
	{
		if (Sequence.Cycle == 0 && Sequence.StopTime > Sequence.StartTime) D.Time = Sequence.StartTime + FMath::Fmod(D.Time - Sequence.StartTime, Sequence.StopTime - Sequence.StartTime);
		else
		{
			D.Time = Sequence.StopTime;
			D.bPlaying = false;
			if (Scripts) Scripts->OnAnimationFinished(Reference, Sequence.Name);
		}
	}
	PoseDoor(Reference, D);
}

void UCEWorkshopSubsystem::PoseDoor(const FFormKey& Reference, const FDoor& Door)
{
	const FCEWorkshopItem* Item = Items.Find(Reference);
	const TArray<TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, int32>>* Mine = Drawn.Find(Reference);
	UCEAssetCache* Cache = CacheOf(GetWorld());
	if (!Item || !Mine || !Cache) return;
	const TArray<FPart>& Parts = PartsOf(Item->Base);
	const FTransform At = ItemTransform(*Item);
	// Drawn's instances are the parts in order.
	for (int32 i = 0; i < Parts.Num() && i < Mine->Num(); ++i)
	{
		if (Parts[i].Moving == INDEX_NONE) continue;
		const FCEAnimatedModel* Model = Cache->FindAnimated(Parts[i].Path);
		UInstancedStaticMeshComponent* Batch = (*Mine)[i].Key.Get();
		if (!Model || !Batch) continue;
		// (A sequence of another of its models: this one rests.)
		const bool bOwn = Door.Pose && Model->Sequences.Num() && Door.Pose >= Model->Sequences.GetData() && Door.Pose < Model->Sequences.GetData() + Model->Sequences.Num();
		const FNifTransform T = Model->PartToMesh(Parts[i].Moving, bOwn ? Door.Pose : nullptr, Door.Time);
		// Shown or hidden as the sequence keys it (NiVisController), it or a node above it: a worklight's beam only
		// while it's on. Unkeyed: as the file starts it.
		bool bHidden = false;
		for (int32 Up = Parts[i].Moving, Guard = 0; !bHidden && Model->Parts.IsValidIndex(Up) && Guard < 64; Up = Model->Parts[Up].Parent, ++Guard)
		{
			const FNifTrack* Track = bOwn ? Door.Pose->Tracks.FindByPredicate([Up](const FNifTrack& K) { return K.Part == Up && !K.Visible.IsEmpty(); }) : nullptr;
			bHidden = Track ? !Track->SampleVisible(Door.Time) : Model->Parts[Up].bStartsHidden;
		}
		FTransform Placed = CEWorld::ToUnrealTransform(T.Rotation, T.Translation, T.Scale) * Parts[i].MeshLocal * At;
		if (bHidden) Placed.SetScale3D(FVector(1e-4));
		Batch->UpdateInstanceTransformById(FPrimitiveInstanceId{ (*Mine)[i].Value }, Placed, /*bWorldSpace*/ true, /*bTeleport*/ true);
	}
}

FFormKey UCEWorkshopSubsystem::ItemAlong(const FVector& Start, const FVector& Direction, double Reach, const FHitResult* Hit)
{
	if (Hit && Hit->bBlockingHit)
	{
		const FFormKey Solid = ItemAt(*Hit);
		if (!Solid.IsNull()) return Solid;
		Reach = FMath::Min(Reach, double(Hit->Distance) + 15.0);
	}
	FFormKey Best;
	double Nearest = Reach;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Items)
	{
		const FCEWorkshopItem& Item = Pair.Value;
		if (Item.IsWire() || IsActorBase(Item.Base)) continue;
		const FTransform At = ItemTransform(Item);
		if (FVector::DistSquared(At.GetLocation(), Start) > FMath::Square(Reach + 500.0)) continue;
		// Only things that are used (a built shack's box mustn't take what's activated inside it).
		const uint32 Type = TypeOf(Item.Base);
		// (Or something dropped, to be picked up: a little bigger, small things being hard to point at.)
		const bool bDropped = Item.Workbench.IsNull();
		if (!bDropped && Type != MakeTag("FURN") && Type != MakeTag("DOOR") && Type != MakeTag("CONT") && Type != MakeTag("ACTI")) continue;
		if (bDropped)
		{
			// Picked up when the view passes near it (its middle, within its size or 25 cm).
			const FBox Box = LocalBoundsOf(Item.Base);
			const FVector Centre = At.TransformPosition(Box.IsValid ? Box.GetCenter() : FVector::ZeroVector);
			const double Radius = FMath::Max(25.0, Box.IsValid ? Box.GetExtent().Size() : 0.0);
			const double Along = FVector::DotProduct(Centre - Start, Direction);
			if (Along < 0.0 || Along > Reach + Radius) continue;
			if (FVector::Dist(Start + Direction * Along, Centre) > Radius || Along >= Nearest + Radius) continue;
			Nearest = FMath::Min(Nearest, Along);
			Best = Item.Reference;
			continue;
		}
		const FBox Local = LocalBoundsOf(Item.Base);
		if (!Local.IsValid) continue;
		const FVector From = At.InverseTransformPosition(Start), To = At.InverseTransformPosition(Start + Direction * Reach);
		if (Local.IsInside(From)) continue;
		FVector HitPoint, HitNormal;
		float Time = 0.f;
		if (!FMath::LineExtentBoxIntersection(Local, From, To, FVector::ZeroVector, HitPoint, HitNormal, Time)) continue;
		if (Time * Reach >= Nearest) continue;
		Nearest = Time * Reach;
		Best = Item.Reference;
	}
	return Best;
}

// ---------------------------------------------------------------- machines: nodes, things in motion, belts, intakes

bool UCEWorkshopSubsystem::NodeOf(const FFormKey& Base, const FString& Node, FTransform& OutLocal)
{
	UCEAssetCache* Cache = CacheOf(GetWorld());
	if (!Cache || Node.IsEmpty()) return false;
	for (const FPart& P : PartsOf(Base))
	{
		FNifTransform N;
		if (P.Path.IsEmpty() || !Cache->FindNode(P.Path, Node, N)) continue;
		// (A moving part's entry says where its model sits; a still one's is the model's own place.)
		const FTransform& ModelAt = P.Moving == INDEX_NONE ? P.Local : P.MeshLocal;
		OutLocal = CEWorld::ToUnrealTransform(N.Rotation, N.Translation, N.Scale) * ModelAt;
		return true;
	}
	return false;
}

float UCEWorkshopSubsystem::MassOf(const FFormKey& Base)
{
	UCEAssetCache* Cache = CacheOf(GetWorld());
	for (const FPart& P : Cache ? PartsOf(Base) : TArray<FPart>())
	{
		if (const FHavokBody* Body = P.Path.IsEmpty() ? nullptr : Cache->FindFreeBody(P.Path); Body && Body->Mass > 0.f) return Body->Mass;
	}
	return 1.f;
}

const TArray<UCEWorkshopSubsystem::FBeltSurface>& UCEWorkshopSubsystem::BeltSurfacesOf(const FFormKey& Base, const FString& Node)
{
	if (const TArray<FBeltSurface>* Found = BeltSurfaceCache.Find(Base)) return *Found;
	TArray<FBeltSurface> Surfaces;
	UCEAssetCache* Cache = CacheOf(GetWorld());
	for (const FPart& P : Cache && !Node.IsEmpty() ? PartsOf(Base) : TArray<FPart>())
	{
		const TArray<UCEAssetCache::FNodeBody>* Bodies = P.Path.IsEmpty() ? nullptr : Cache->FindBodiesUnder(P.Path, Node);
		if (!Bodies) continue;
		const FTransform& ModelAt = P.Moving == INDEX_NONE ? P.Local : P.MeshLocal;
		for (const UCEAssetCache::FNodeBody& T : *Bodies)
		{
			FBox Box(ForceInit);
			Box += CEWorld::ToUnrealPosition(T.Box.Min);
			Box += CEWorld::ToUnrealPosition(T.Box.Max);
			Surfaces.Add({ Box.TransformBy(ModelAt), CEWorld::ToUnrealTransform(T.Frame.Rotation, T.Frame.Translation, T.Frame.Scale) * ModelAt });
		}
		break;
	}
	UE_LOG(LogCEWorld, Verbose, TEXT("Workshop: %s's belt on %s has %d surfaces"), *Base.ToString(), *Node, Surfaces.Num());
	for (const FBeltSurface& S : Surfaces) UE_LOG(LogCEWorld, Verbose, TEXT("Workshop:   surface %s, runs %s"), *S.Box.ToString(), *S.Frame.GetRotation().Rotator().ToCompactString());
	return BeltSurfaceCache.Add(Base, MoveTemp(Surfaces));
}

const TArray<FBox>& UCEWorkshopSubsystem::TriggersOf(const FFormKey& Base)
{
	if (const TArray<FBox>* Found = TriggerCache.Find(Base)) return *Found;
	TArray<FBox> Boxes;
	if (UCEAssetCache* Cache = CacheOf(GetWorld()))
	{
		TSet<FString> Seen;
		for (const FPart& P : PartsOf(Base))
		{
			if (P.Path.IsEmpty() || Seen.Contains(P.Path)) continue;
			Seen.Add(P.Path);
			const TArray<FBox3f>* Triggers = Cache->FindTriggerBoxes(P.Path);
			if (!Triggers) continue;
			const FTransform& ModelAt = P.Moving == INDEX_NONE ? P.Local : P.MeshLocal;
			for (const FBox3f& T : *Triggers)
			{
				FBox Box(ForceInit);
				Box += CEWorld::ToUnrealPosition(T.Min);
				Box += CEWorld::ToUnrealPosition(T.Max);
				Boxes.Add(Box.TransformBy(ModelAt));
			}
		}
	}
	return TriggerCache.Add(Base, MoveTemp(Boxes));
}

FPlacement UCEWorkshopSubsystem::MovingPlacement(const FCEWorkshopItem& Item, const FMovingItem& M) const
{
	FPlacement P = Item.Placement;
	const UBoxComponent* Body = M.Body.Get();
	if (!Body) return P;
	const FTransform At = FTransform(-M.Centre) * Body->GetComponentTransform();
	P.Position = CEWorld::ToGamePosition(At.GetLocation());
	P.Rotation = CEWorld::ToGameRotation(At.GetRotation());
	return P;
}

bool UCEWorkshopSubsystem::StartMoving(const FFormKey& Reference)
{
	if (InMotion.Contains(Reference)) return true;
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client) return false;
	UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>();
	FCEWorkshopItem* Item = Items.Find(Reference);
	if (!Item && Scripts)
	{
		// Made by a script just now (a machine's output), before the world's next look at what scripts placed.
		for (const UCEScriptSubsystem::FCreatedObject& O : Scripts->GetCreatedObjects())
		{
			if (O.Reference != Reference) continue;
			FCEWorkshopItem New{ O.Reference, O.Base, FFormKey(), O.Placement };
			New.Space = O.Space;
			Items.Add(Reference, New);
			ScriptPlaced.Add(Reference);
			Item = Items.Find(Reference);
			break;
		}
	}
	// (Only what scripts placed: built things stay where they were built.)
	if (!Item || !ScriptPlaced.Contains(Reference) || IsActorBase(Item->Base) || Item->IsWire()) return false;
	// Where scripts have it now (moved to a firing node a moment ago).
	if (FPlacement Now; Scripts && Scripts->GetMovedPlacement(Reference, Now)) Item->Placement = Now;
	const FBox Bounds = LocalBoundsOf(Item->Base);
	if (!Bounds.IsValid || !EnsureHolder()) return false;
	FMovingItem M;
	M.Centre = Bounds.GetCenter();
	M.Mass = MassOf(Item->Base);
	UBoxComponent* Box = NewObject<UBoxComponent>(Holder);
	Box->SetMobility(EComponentMobility::Movable);
	Box->SetBoxExtent(Bounds.GetExtent().ComponentMax(FVector(2.0)), false);
	Box->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Box->SetWorldTransform(FTransform(M.Centre) * ItemTransform(*Item));
	Box->SetHiddenInGame(true);
	// (Small and fast: without continuous collision a can fired out of a machine falls through the ground.)
	Box->BodyInstance.bUseCCD = true;
	Box->RegisterComponent();
	Box->SetMassOverrideInKg(NAME_None, FMath::Max(M.Mass, 0.1f), true);
	Box->SetLinearDamping(0.05f);
	Box->SetAngularDamping(0.5f);
	Box->SetSimulatePhysics(true);
	for (const FPart& P : PartsOf(Item->Base))
	{
		if (!P.Mesh) continue;
		UStaticMeshComponent* Shown = NewObject<UStaticMeshComponent>(Holder);
		Shown->SetMobility(EComponentMobility::Movable);
		Shown->SetStaticMesh(P.Mesh);
		Shown->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Shown->SetupAttachment(Box);
		Shown->SetRelativeTransform(P.Local * FTransform(-M.Centre));
		Shown->RegisterComponent();
	}
	M.Body = Box;
	M.Written = Item->Placement;
	Undraw(Reference);
	InMotion.Add(Reference, MoveTemp(M));
	UE_LOG(LogCEWorld, Log, TEXT("Workshop: %s (%s) simulates (%.1f kg)"), *Reference.ToString(), *Item->Base.ToString(), InMotion[Reference].Mass);
	return true;
}

void UCEWorkshopSubsystem::StopMoving(const FFormKey& Reference, bool bRedraw)
{
	FMovingItem M;
	if (!InMotion.RemoveAndCopyValue(Reference, M)) return;
	FCEWorkshopItem* Item = Items.Find(Reference);
	if (bRedraw && Item)
	{
		Item->Placement = MovingPlacement(*Item, M);
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->SetMovedPlacement(Reference, Item->Placement);
	}
	if (UBoxComponent* Body = M.Body.Get())
	{
		TArray<USceneComponent*> Children;
		Body->GetChildrenComponents(false, Children);
		for (USceneComponent* C : Children) C->DestroyComponent();
		Body->DestroyComponent();
	}
	if (bRedraw && Item)
	{
		Draw(*Item);
		OnItemChanged.Broadcast(*Item, false);
	}
}

bool UCEWorkshopSubsystem::PushItem(const FFormKey& Reference, const FVector3f& Direction, float Magnitude)
{
	if (!StartMoving(Reference)) return false;
	FMovingItem& M = InMotion[Reference];
	UBoxComponent* Body = M.Body.Get();
	if (!Body) return false;
	// Havok's impulse is mass times metres a second: the speed it gives is the same whatever this body weighs.
	const FVector Along = FVector(CEWorld::ToUnrealDirection(Direction)).GetSafeNormal();
	Body->AddImpulse(Along * (Magnitude / FMath::Max(M.Mass, 0.1f)) * 100.0, NAME_None, /*bVelChange*/ true);
	M.StillFor = 0.0;
	UE_LOG(LogCEWorld, Verbose, TEXT("Workshop: %s pushed %s x %.2f"), *Reference.ToString(), *Along.ToCompactString(), Magnitude);
	return true;
}

void UCEWorkshopSubsystem::ScanCharactersInMachines(UCEScriptSubsystem* Scripts)
{
	UWorld* World = GetWorld();
	struct FWho { FFormKey Ref; FVector At; bool bDown; };
	TArray<FWho> Characters;
	Ragdolls.Reset();
	TArray<FVector> BeltsAt;
	for (const TPair<FFormKey, UCEScriptSubsystem::FConveyorBelt>& B : Scripts->GetConveyorBelts())
	{
		if (const FCEWorkshopItem* Belt = B.Value.bOn ? Items.Find(B.Key) : nullptr) BeltsAt.Add(ItemPosition(*Belt));
	}
	if ((TriggerItems.Num() || BeltsAt.Num()) && Scripts->ReferenceOfActor)
	{
		for (TActorIterator<APawn> It(World); It; ++It)
		{
			const FFormKey Ref = Scripts->ReferenceOfActor(*It);
			if (Ref.IsNull()) continue;
			// Where the body is: a fallen one's ragdoll, not where it stood.
			USkeletalMeshComponent* Mesh = It->FindComponentByClass<USkeletalMeshComponent>();
			const FVector At = Mesh && Mesh->IsRegistered() ? Mesh->Bounds.Origin : It->GetActorLocation();
			Characters.Add({ Ref, At, Scripts->IsActorDead(Ref) || Scripts->IsActorUnconscious(Ref) });
			if (Mesh && Mesh->IsSimulatingPhysics())
			{
				for (const FVector& B : BeltsAt) if (FVector::DistSquared(B, At) < FMath::Square(1000.0))
				{
					Ragdolls.Add(Mesh);
					UE_LOG(LogCEWorld, VeryVerbose, TEXT("Workshop: %s lies near a running belt at %s"), *Ref.ToString(), *At.ToCompactString());
					break;
				}
			}
		}
	}
	TSet<FFormKey> Machines(TriggerItems);
	for (const TPair<FFormKey, TMap<FFormKey, bool>>& P : CharactersInside) Machines.Add(P.Key);
	for (const FFormKey& T : Machines)
	{
		const FCEWorkshopItem* Machine = Items.Find(T);
		TMap<FFormKey, bool>& Inside = CharactersInside.FindOrAdd(T);
		TMap<FFormKey, bool> Now;
		if (Machine && TriggerItems.Contains(T))
		{
			const FTransform MachineAt = ItemTransform(*Machine);
			for (const FWho& W : Characters)
			{
				if (FVector::DistSquared(MachineAt.GetLocation(), W.At) > FMath::Square(1500.0)) continue;
				const FVector Local = MachineAt.InverseTransformPosition(W.At);
				bool bIn = false;
				for (const FBox& Box : TriggersOf(Machine->Base)) bIn |= Box.ExpandBy(20.0).IsInside(Local);
				UE_LOG(LogCEWorld, VeryVerbose, TEXT("Workshop: %s at %s of %s%s%s (trigger %s)"), *W.Ref.ToString(), *Local.ToCompactString(), *T.ToString(), bIn ? TEXT(", in its trigger") : TEXT(""), W.bDown ? TEXT(", down") : TEXT(""),
					TriggersOf(Machine->Base).Num() ? *TriggersOf(Machine->Base)[0].ToString() : TEXT("-"));
				if (bIn) Now.Add(W.Ref, W.bDown);
			}
		}
		for (const TPair<FFormKey, bool>& Was : Inside)
		{
			const bool* Still = Now.Find(Was.Key);
			if (!Still || (*Still && !Was.Value)) Scripts->OnTriggerLeave(T, Was.Key);
		}
		for (const TPair<FFormKey, bool>& Is : Now)
		{
			const bool* Was = Inside.Find(Is.Key);
			if (!Was || (Is.Value && !*Was)) Scripts->OnTriggerEnter(T, Is.Key);
		}
		if (Now.IsEmpty()) CharactersInside.Remove(T);
		else Inside = MoveTemp(Now);
	}
}

void UCEWorkshopSubsystem::TickMachines(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client) return;
	UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const double Now = World->GetTimeSeconds();
	// Built and script-placed things near a player have their 3D loaded: OnLoad (a belt sets itself up, a machine
	// starts looking for its containers), OnUnload when they go.
	if (Now >= NextLoadedCheck)
	{
		NextLoadedCheck = Now + 1.0;
		TArray<FVector> Players;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (const APawn* Pawn = It->Get() ? It->Get()->GetPawn() : nullptr) Players.Add(Pawn->GetActorLocation());
		}
		TSet<FFormKey> Near;
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Items)
		{
			if (I.Value.IsWire() || IsActorBase(I.Value.Base)) continue;
			const FVector P = ItemPosition(I.Value);
			for (const FVector& Player : Players) if (FVector::DistSquared(P, Player) < FMath::Square(15000.0)) { Near.Add(I.Key); break; }
		}
		for (const FFormKey& Ref : Near) if (!Loaded3D.Contains(Ref)) Scripts->NotifyObjectLoaded(Ref, true);
		for (const FFormKey& Ref : Loaded3D) if (!Near.Contains(Ref) && Items.Contains(Ref)) Scripts->NotifyObjectLoaded(Ref, false);
		Loaded3D = MoveTemp(Near);
	}
	const TMap<FFormKey, UCEScriptSubsystem::FConveyorBelt>& Belts = Scripts->GetConveyorBelts();
	if (Now >= NextCharacterScan && (TriggerItems.Num() || CharactersInside.Num() || Belts.Num() || Ragdolls.Num()))
	{
		NextCharacterScan = Now + 0.25;
		ScanCharactersInMachines(Scripts);
	}
	if (InMotion.IsEmpty() && Belts.IsEmpty()) return;
	// Running belts: where their tops are (in the belt's own space) and how fast they go (world).
	// (Each surface runs its own way: Havok's belt speed is in each surface body's own frame - a sorter's straight lane
	// and side lane share one belt node.)
	struct FRunning
	{
		FTransform At; TArray<TPair<FBox, FVector>, TInlineAllocator<4>> Zones;
		const FVector* Carries(const FVector& World) const
		{
			const FVector Local = At.InverseTransformPosition(World);
			for (const TPair<FBox, FVector>& Z : Zones) if (Z.Key.IsInside(Local)) return &Z.Value;
			return nullptr;
		}
	};
	TArray<FRunning> Running;
	for (const TPair<FFormKey, UCEScriptSubsystem::FConveyorBelt>& B : Belts)
	{
		if (!B.Value.bOn || B.Value.Velocity.IsNearlyZero()) continue;
		const FCEWorkshopItem* Belt = Items.Find(B.Key);
		if (!Belt) continue;
		FTransform Node;
		if (!NodeOf(Belt->Base, B.Value.Node, Node)) Node = FTransform::Identity;
		const FBox Bounds = LocalBoundsOf(Belt->Base);
		if (!Bounds.IsValid) continue;
		FRunning& R = Running.AddDefaulted_GetRef();
		R.At = ItemTransform(*Belt);
		// What lies on the belt's surfaces (a sorter's side ramp isn't belt), else on the model's whole top at belt height.
		const FVector Speed = FVector(CEWorld::ToUnrealDirection(B.Value.Velocity)) * 100.0 * (B.Value.bReverse ? -1.0 : 1.0);
		for (const FBeltSurface& S : BeltSurfacesOf(Belt->Base, B.Value.Node))
		{
			R.Zones.Emplace(FBox(FVector(S.Box.Min.X, S.Box.Min.Y, S.Box.Min.Z - 15.0), FVector(S.Box.Max.X, S.Box.Max.Y, S.Box.Max.Z + 60.0)),
				(S.Frame * R.At).TransformVectorNoScale(Speed));
		}
		const double Top = Node.GetLocation().Z;
		// (Havok's speed: metres a second; Contraptions' belts run at 1.)
		if (R.Zones.IsEmpty()) R.Zones.Emplace(FBox(FVector(Bounds.Min.X, Bounds.Min.Y, Top - 15.0), FVector(Bounds.Max.X, Bounds.Max.Y, Top + 60.0)),
			(Node * R.At).TransformVectorNoScale(Speed));
	}
	// Things lying still on a running belt start to move (a dropped part, what a hopper let fall).
	if (Running.Num() && Now >= NextBeltScan)
	{
		NextBeltScan = Now + 0.5;
		for (const FFormKey& Ref : ScriptPlaced.Array())
		{
			const FCEWorkshopItem* Item = InMotion.Contains(Ref) ? nullptr : Items.Find(Ref);
			if (!Item) continue;
			const FVector P = ItemTransform(*Item).TransformPosition(LocalBoundsOf(Item->Base).GetCenter());
			for (const FRunning& R : Running)
			{
				if (R.Carries(P)) { StartMoving(Ref); break; }
			}
		}
	}
	TArray<FFormKey> Settled, Gone;
	for (TPair<FFormKey, FMovingItem>& Pair : InMotion)
	{
		FMovingItem& M = Pair.Value;
		UBoxComponent* Body = M.Body.Get();
		FCEWorkshopItem* Item = Items.Find(Pair.Key);
		if (!Body || !Item || Scripts->IsDisabled(Pair.Key)) { Gone.Add(Pair.Key); continue; }
		// Moved by a script while it flies or rides (disabled, moved to a machine's exit node, enabled, pushed): the body
		// goes there, keeping its speed (the push may come before the move reaches here).
		if (FPlacement Scripted; Scripts->GetMovedPlacement(Pair.Key, Scripted)
			&& (!Scripted.Position.Equals(M.Written.Position, 0.5f) || !Scripted.Rotation.Equals(M.Written.Rotation, 1e-3f)))
		{
			Item->Placement = Scripted;
			M.Written = Scripted;
			Body->SetWorldTransform(FTransform(M.Centre) * ItemTransform(*Item), false, nullptr, ETeleportType::TeleportPhysics);
			M.StillFor = 0.0;
			UE_LOG(LogCEWorld, Verbose, TEXT("Workshop: %s moved by a script while moving, to %s"), *Pair.Key.ToString(), *FVector(Scripted.Position).ToCompactString());
		}
		const FVector At = Body->GetComponentLocation();
		// On a running belt: carried along it.
		M.bOnBelt = false;
		for (const FRunning& R : Running)
		{
			const FVector* Along = R.Carries(At);
			if (!Along) continue;
			const FVector Current = Body->GetPhysicsLinearVelocity();
			FVector Target = *Along;
			if (FMath::Abs(Target.Z) < 1.0) Target.Z = Current.Z;
			// (Set outright each frame, as the belt's surface would carry it: eased in, friction wins and it crawls.)
			Body->SetPhysicsLinearVelocity(Target);
			Body->SetPhysicsAngularVelocityInDegrees(Body->GetPhysicsAngularVelocityInDegrees() * FMath::Max(0.0, 1.0 - DeltaSeconds * 4.0));
			M.bOnBelt = true;
			break;
		}
		// Through machines' intakes (a hopper, a builder's mouth): their scripts hear it come and go.
		for (const FFormKey& T : TriggerItems)
		{
			const FCEWorkshopItem* Machine = Items.Find(T);
			if (!Machine || T == Pair.Key) continue;
			const FTransform MachineAt = ItemTransform(*Machine);
			bool bIn = false;
			if (FVector::DistSquared(MachineAt.GetLocation(), At) < FMath::Square(1500.0))
			{
				const FVector Local = MachineAt.InverseTransformPosition(At);
				for (const FBox& Box : TriggersOf(Machine->Base)) bIn |= Box.ExpandBy(5.0).IsInside(Local);
			}
			if (bIn && !M.Inside.Contains(T)) { M.Inside.Add(T); Scripts->OnTriggerEnter(T, Pair.Key); }
			else if (!bIn && M.Inside.Contains(T)) { M.Inside.Remove(T); Scripts->OnTriggerLeave(T, Pair.Key); }
		}
		// Where it is, for scripts, saves and the other players (a few times a second).
		if (Now >= M.NextWrite)
		{
			M.NextWrite = Now + 0.1;
			Item->Placement = MovingPlacement(*Item, M);
			M.Written = Item->Placement;
			Scripts->SetMovedPlacement(Pair.Key, Item->Placement);
			OnItemChanged.Broadcast(*Item, false);
		}
		const bool bStill = Body->GetPhysicsLinearVelocity().SizeSquared() < 9.0 && Body->GetPhysicsAngularVelocityInDegrees().SizeSquared() < 25.0;
		M.StillFor = !M.bOnBelt && (bStill || !Body->IsAnyRigidBodyAwake()) ? M.StillFor + DeltaSeconds : 0.0;
		if (M.StillFor > 1.5 || At.Z < -1.0e6) Settled.Add(Pair.Key);
	}
	// Fallen bodies on a running belt go along it too (a kill rides into the butcher's mouth).
	for (const TWeakObjectPtr<USkeletalMeshComponent>& Weak : Ragdolls)
	{
		USkeletalMeshComponent* Mesh = Weak.Get();
		if (!Mesh || !Mesh->IsSimulatingPhysics()) continue;
		for (FBodyInstance* Bone : Mesh->Bodies)
		{
			if (!Bone) continue;
			const FVector P = Bone->GetUnrealWorldTransform().GetLocation();
			for (const FRunning& R : Running)
			{
				const FVector* Along = R.Carries(P);
				if (!Along) continue;
				FVector Target = *Along;
				if (FMath::Abs(Target.Z) < 1.0) Target.Z = Bone->GetUnrealWorldVelocity().Z;
				Bone->SetLinearVelocity(Target, false);
				break;
			}
		}
	}
	for (const FFormKey& Ref : Settled) StopMoving(Ref, true);
	// Put away by a script while moving (a hopper took it in): no body, nothing drawn; the next look at what scripts
	// placed draws it again if it comes back.
	for (const FFormKey& Ref : Gone)
	{
		StopMoving(Ref, false);
		if (Items.Contains(Ref) && ScriptPlaced.Contains(Ref))
		{
			const FCEWorkshopItem Copy = Items[Ref];
			RemoveItem(Ref);
			ScriptPlaced.Remove(Ref);
			OnItemChanged.Broadcast(Copy, true);
		}
	}
}
