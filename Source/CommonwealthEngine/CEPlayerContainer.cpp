// SPDX-License-Identifier: MIT
// Searching corpses, the server's side: what the player has open, what's in it, taking and storing.
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEPlayerController.h"
#include "CECustomMenus.h"
#include "CEWorld/CEAudio.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "CECharacter.h"
#include "CECrime.h"
#include "CEData/CombatRecords.h"
#include "CEGameState.h"
#include "Camera/PlayerCameraManager.h"
#include "CommonwealthEngine.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "PhysicsEngine/BodyInstance.h"
#include "Engine/SkeletalMesh.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEShotEffects.h"
#include "Materials/MaterialInstance.h"
#include "Engine/Texture2D.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "CEData/ItemRecords.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CECoordinates.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	/** How far from the body a search stays open (cm): a little past the activation reach. */
	constexpr double SearchRange = 400.0;

	TSharedPtr<const FCEGameData> ContainerData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
}

bool ACEPlayerController::CanSearch(const ACECharacter& Container, bool bLiving) const
{
	const APawn* Me = GetPawn();
	// The living only through their trade (Actor.OpenInventory).
	if (!Me || &Container == Me || (!Container.IsDead() && !bLiving)) return false;
	// Where the body lies (a ragdoll leaves its actor where it stood).
	const FVector Body = Container.GetMesh() && Container.GetMesh()->GetSkeletalMeshAsset() ? Container.GetMesh()->Bounds.Origin : Container.GetActorLocation();
	return FVector::Dist(Body, Me->GetActorLocation()) <= SearchRange;
}

bool ACEPlayerController::InSearchRange() const
{
	if (OpenedId == 0) return false;
	if (!OpenedBox.IsNull())
	{
		const APawn* Me = GetPawn();
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		return Me && !(Scripts && Scripts->IsDisabled(OpenedBox)) && (bOpenedRemote || FVector::Dist(OpenedBoxAt, Me->GetActorLocation()) <= SearchRange);
	}
	const ACECharacter* Body = OpenedBody.Get();
	return Body && CanSearch(*Body, bOpenedLiving);
}

bool ACEPlayerController::ShowsOutfitOf(const ACECharacter& Body) const
{
	// The game lists a body's outfit (what it was dressed in) once it's dead; while it lives its trade hides it, unless
	// Show All Armors and Outfits (ShowAllArmorsAndOutfits.dll) is installed.
	if (Body.IsDead()) return true;
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	return Data && Data->HasF4sePlugin(TEXT("ShowAllArmorsAndOutfits.dll"));
}

TArray<FFormKey> ACEPlayerController::OutfitPiecesOf(const ACECharacter& Body) const
{
	// Its outfit's pieces it's wearing (ones that can't be taken, not playable, stay hidden either way).
	TArray<FFormKey> Pieces;
	for (const FFormKey& Piece : Body.OutfitPieces) if (Body.IsEquipped(Piece)) Pieces.AddUnique(Piece);
	return Pieces;
}

FFormKey ACEPlayerController::OpenedReference() const
{
	if (!OpenedBox.IsNull()) return OpenedBox;
	const ACECharacter* Body = OpenedBody.Get();
	return Body ? Body->GetScriptReference() : FFormKey();
}

TArray<FCEInventoryItem> ACEPlayerController::OpenedItems() const
{
	if (!OpenedBox.IsNull())
	{
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		return Scripts ? Scripts->GetReferenceItems(OpenedBox) : TArray<FCEInventoryItem>();
	}
	const ACECharacter* Body = OpenedBody.Get();
	if (!Body) return TArray<FCEInventoryItem>();
	TArray<FCEInventoryItem> Items = Body->GetInventory();
	// Pickpocketing: what they wear or hold isn't to be had.
	if (bOpenedPickpocket) Items.RemoveAll([Body](const FCEInventoryItem& I) { return Body->IsEquipped(I.Item.ToKey()); });
	if (!ShowsOutfitOf(*Body))
	{
		const TArray<FFormKey> Pieces = OutfitPiecesOf(*Body);
		Items.RemoveAll([&Pieces](const FCEInventoryItem& I) { return Pieces.Contains(I.Item.ToKey()); });
	}
	return Items;
}

int64 ACEPlayerController::OpenedRevision() const
{
	if (!OpenedBox.IsNull())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		return Scripts ? int64(Scripts->GetReferenceItemsRevision(OpenedBox)) : 0;
	}
	const ACECharacter* Body = OpenedBody.Get();
	return Body ? int64(Body->GetInventoryRevision()) : -2;
}

int32 ACEPlayerController::MoveOpened(const FFormKey& Item, int32 Count, bool bTake)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Me || Count <= 0) return 0;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Body = OpenedBody.Get();
	int32 Moved = 0;
	if (!OpenedBox.IsNull())
	{
		if (!Scripts) return 0;
		if (bTake)
		{
			Moved = Scripts->ChangeReferenceItem(OpenedBox, Item, -Count);
			if (Moved > 0) { Me->AddItem(Item, Moved); NoteAcquired(Item); }
			// Someone else's: stolen (a crime if someone who cares sees it).
			CECrime::FOwnership Own;
			const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
			FItemRecordInfo Info;
			if (Moved > 0 && Data && CECrime::IsStealing(GetWorld(), *Data, OpenedBox, &Own))
			{
				Me->NoteStolen(Item, Own.Owner, Moved);
				if (!Me->CommitCrime(ECrimeType::Steal, Own.Owner, nullptr, CEWorld::ReadItem(*Data, Item, Info) ? Info.Value * Moved : 0)) Me->RewardTheft(Item, Moved, false);
			}
		}
		else
		{
			Moved = Me->RemoveItem(Item, Count);
			if (Moved > 0) Scripts->ChangeReferenceItem(OpenedBox, Item, Moved);
		}
	}
	else if (Body)
	{
		// (A living actor's hidden outfit can't be taken through its trade.)
		if (bTake && !ShowsOutfitOf(*Body) && OutfitPiecesOf(*Body).Contains(Item)) return 0;
		ACECharacter* From = bTake ? Body : Me;
		ACECharacter* To = bTake ? Me : Body;
		Moved = From->RemoveItem(Item, Count);
		if (Moved > 0) To->AddItem(Item, Moved);
		if (Moved > 0 && bTake) NoteAcquired(Item);
	}
	// The container's scripts hear about it (OnItemRemoved / OnItemAdded, with the player as the other side).
	const FFormKey Container = OpenedReference();
	if (Moved > 0 && Scripts && !Container.IsNull())
	{
		Scripts->NotifyItemMoved(Container, Item, Moved, bTake, MyScriptReference());
	}
	return Moved;
}

void ACEPlayerController::OpenContainer(ACECharacter* Container, bool bLiving)
{
	if (!HasAuthority() || !Container || !CanSearch(*Container, bLiving)) return;
	ReleaseOpened();
	OpenedBody = Container;
	bOpenedLiving = bLiving;
	OpenedBox = OpenedBoxBase = FFormKey();
	static int32 Openings = 0;
	OpenedId = ++Openings;
	SentContainerRevision = -1;
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s opens %s%s (%d kinds, %d outfit pieces worn)"), *GetName(), *Container->GetScriptReference().ToString(), bLiving ? TEXT(" alive") : TEXT(""), OpenedItems().Num(), OutfitPiecesOf(*Container).Num());
	SendContainer();
}

void ACEPlayerController::OpenContainer(const FFormKey& Reference, const FFormKey& Base, const FVector& Location, bool bRemote)
{
	if (!HasAuthority() || Reference.IsNull()) return;
	if (OpenedBox != Reference) ReleaseOpened();
	OpenedBody.Reset();
	OpenedBox = Reference;
	OpenedBoxBase = Base;
	OpenedBoxAt = Location;
	bOpenedRemote = bRemote;
	static int32 Openings = 1000000;
	OpenedId = ++Openings;
	SentContainerRevision = -1;
	if (!InSearchRange())
	{
		CloseOpenedContainer(TEXT("out of reach"));
		return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s opens container %s (%d kinds)"), *GetName(), *Reference.ToString(), OpenedItems().Num());
	SendContainer();
}

void ACEPlayerController::CloseOpenedContainer(const TCHAR* Why)
{
	if (OpenedId == 0) return;
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s closes %s (%s)"), *GetName(), *OpenedReference().ToString(), Why);
	ReleaseOpened();
	ClientShowContainer(0, FString(), {}, {}, false, {}, false);
}

void ACEPlayerController::SendContainer()
{
	if (OpenedId == 0) return;
	const double Start = FPlatformTime::Seconds();
	ON_SCOPE_EXIT
	{
		static const IConsoleVariable* Timing = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.UI.MenuTiming"));
		if (Timing && Timing->GetBool()) UE_LOG(LogCommonwealth, Log, TEXT("Menu timing: container contents sent in %.1f ms"), (FPlatformTime::Seconds() - Start) * 1000.0);
	};
	SentContainerRevision = OpenedRevision();
	const TArray<FCEInventoryItem> Items = OpenedItems();
	TArray<FCEFormRef> Equipped;
	const ACECharacter* Body = OpenedBody.Get();
	if (Body)
	{
		for (const FCEInventoryItem& Entry : Items) if (Body->IsEquipped(Entry.Item.ToKey())) Equipped.Add(Entry.Item);
	}
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	FString Name;
	if (Data) Name = Body ? Body->GetDisplayName(*Data) : Data->GetDisplayName(OpenedBoxBase);
	if (const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Body)
	{
		const FString Given = State->GivenNameOf(OpenedBox, OpenedBoxBase);
		if (!Given.IsEmpty()) Name = Given;
	}
	if (Name.IsEmpty()) Name = TEXT("$CONTAINER");
	// A companion's: what they carry of what they can, by their name (the game's companion transfer shows it).
	if (Body && !Body->IsDead() && !bOpenedPickpocket && Body->IsPlayerCompanion())
	{
		Name += FString::Printf(TEXT("  %.0f/%.0f"), Body->GetCarriedWeight(), Body->GetCarryCapacity());
	}
	// Someone else's: the menu says Steal (in red) rather than Take.
	const bool bOwned = bOpenedPickpocket || (!Body && Data && CECrime::IsStealing(GetWorld(), *Data, OpenedBox));
	// Pickpocketing: each thing's chance (all of its stack), beside it.
	TArray<int32> Chances;
	if (bOpenedPickpocket) for (const FCEInventoryItem& Entry : Items) Chances.Add(PickpocketChance(Entry.Item.ToKey(), Entry.Count));
	ClientShowContainer(OpenedId, Name, Items, Equipped, bOwned, Chances, bOpenedWorkbench);
}

void ACEPlayerController::TickContainer()
{
	if (OpenedId == 0) return;
	if (OpenedBox.IsNull() && !OpenedBody.IsValid())
	{
		// Gone (its cell unloaded): the menu closes.
		CloseOpenedContainer(TEXT("gone"));
		return;
	}
	if (!InSearchRange())
	{
		CloseOpenedContainer(TEXT("walked away"));
		return;
	}
	// Someone else took something (or a script changed it): the open menu follows.
	if (OpenedRevision() != SentContainerRevision) SendContainer();
}

void ACEPlayerController::ServerTransferItem_Implementation(FCEFormRef Item, int32 Count, bool bTake)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	if (!Me || !Data || !InSearchRange() || Item.ToKey().IsNull()) return;
	const FFormKey Key = Item.ToKey();
	FItemRecordInfo Info;
	if (!CEWorld::ReadItem(*Data, Key, Info) || Info.bNonPlayable) return;
	if (bOpenedPickpocket && !RollPickpocket(Key, FMath::Clamp(Count, 1, 1000000), bTake)) return;
	ACECharacter* Mark = bOpenedPickpocket ? OpenedBody.Get() : nullptr;
	const int32 Moved = MoveOpened(Key, FMath::Clamp(Count, 1, 1000000), bTake);
	if (Moved <= 0) return;
	if (Mark && bTake)
	{
		Me->NoteStolen(Key, Mark->GetActorBase(), Moved);
		Me->RewardTheft(Key, Moved, true);
	}
	Me->PlayItemSound(Key, bTake);
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s %s %d %s"), *GetName(), bTake ? TEXT("takes") : TEXT("stores"), Moved, *Key.ToString());
	SendContainer();
}

void ACEPlayerController::ServerTakeAll_Implementation()
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	if (!Me || !Data || !InSearchRange() || bOpenedPickpocket) return; // (pickpocketing: one thing at a time)
	int32 Kinds = 0;
	for (const FCEInventoryItem& Entry : OpenedItems())
	{
		const FFormKey Key = Entry.Item.ToKey();
		FItemRecordInfo Info;
		if (!CEWorld::ReadItem(*Data, Key, Info) || Info.bNonPlayable) continue;
		if (MoveOpened(Key, Entry.Count, true) <= 0) continue;
		if (Kinds++ == 0) Me->PlayItemSound(Key, true);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s takes all (%d kinds) from %s"), *GetName(), Kinds, *OpenedReference().ToString());
	SendContainer();
}

void ACEPlayerController::ServerStoreAllJunkInOpened_Implementation()
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	if (!Me || !Data || !bOpenedWorkbench || !InSearchRange()) return;
	TMap<FFormKey, int32> Junk;
	for (const FCEInventoryItem& Entry : Me->GetInventory())
	{
		FItemRecordInfo Info;
		if (Entry.Count > 0 && CEWorld::ReadItem(*Data, Entry.Item.ToKey(), Info) && Info.Kind == EItemKind::Junk && !Me->IsEquipped(Entry.Item.ToKey())) Junk.FindOrAdd(Entry.Item.ToKey()) += Entry.Count;
	}
	int32 Stored = 0;
	for (const TPair<FFormKey, int32>& J : Junk)
	{
		const int32 Moved = MoveOpened(J.Key, J.Value, false);
		if (Moved > 0 && Stored == 0) Me->PlayItemSound(J.Key, false);
		Stored += FMath::Max(0, Moved);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s stores all junk (%d) in %s"), *GetName(), Stored, *OpenedReference().ToString());
	SendContainer();
}

void ACEPlayerController::ServerCloseContainer_Implementation()
{
	ReleaseOpened();
}

void ACEPlayerController::ReleaseOpened()
{
	const FFormKey Box = OpenedBox;
	OpenedId = 0;
	OpenedBody.Reset();
	bOpenedLiving = false;
	bOpenedPickpocket = false;
	bOpenedWorkbench = false;
	OpenedBox = OpenedBoxBase = FFormKey();
	if (Box.IsNull()) return;
	// Its lid shuts, unless someone else is still in it.
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		const ACEPlayerController* Other = Cast<ACEPlayerController>(It->Get());
		if (Other && Other != this && Other->OpenedBox == Box) return;
	}
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		const TOptional<bool> Open = It->IsDoorOpen(Box);
		if (!Open.IsSet()) continue;
		if (*Open && It->SetDoorOpen(Box, false, true))
		{
			if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>()) State->SetDoor(Box, false);
		}
		break;
	}
}

void ACEPlayerController::ClientShowContainer_Implementation(int32 Id, const FString& Name, const TArray<FCEInventoryItem>& Items, const TArray<FCEFormRef>& Equipped, bool bOwned, const TArray<int32>& Chances, bool bWorkbench)
{
	if (FrontEnd) FrontEnd->ShowContainer(Id, Name, Items, Equipped, bOwned, Chances, bWorkbench);
}

void ACEPlayerController::search(const FString& Reference)
{
	if (!HasAuthority()) return;
	const FFormKey Key = CEData::ParseFormKey(Reference);
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (It->GetActorReference() != Key) continue;
		if (!CanSearch(**It)) UE_LOG(LogCommonwealth, Warning, TEXT("search: %s isn't dead or is too far"), *Reference);
		OpenContainer(*It);
		return;
	}
	// A placed container: where its reference is.
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	FPlacement At;
	FRecordData Record;
	FString Error;
	if (Scripts && Data && Scripts->FindReference(Key, At) && Data->GetDatabase().Read(Key, Record, Error))
	{
		OpenContainer(Key, Record.GetFormKey(CEData::MakeTag("NAME")), Scripts->ToUnrealAt(Key, At.Position));
		return;
	}
	UE_LOG(LogCommonwealth, Warning, TEXT("search: no actor or container %s"), *Reference);
}

void ACEPlayerController::enableref(const FString& Reference, int32 bOn)
{
	const FFormKey Key = CEData::ParseFormKey(Reference);
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>(); Scripts && HasAuthority() && !Key.IsNull()) Scripts->SetEnabled(Key, bOn != 0);
}

void ACEPlayerController::fadein()
{
	if (PlayerCameraManager) PlayerCameraManager->StopCameraFade();
}

void ACEPlayerController::containers(float Radius)
{
	const APawn* Me = GetPawn();
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	if (!Me || !Data) return;
	TArray<TPair<double, FString>> Found;
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const FCellRenderList::FItem& Item : It->GetPlacedItems())
		{
			if ((Item.BaseType != CEData::MakeTag("CONT") && Item.BaseType != CEData::MakeTag("DOOR")) || Item.bHasLocal) continue;
			const double Distance = FVector::Dist(It->PlacedPosition(Item.Placement.Position), Me->GetActorLocation());
			if (Distance > Radius) continue;
			const UCEScriptSubsystem::FLock Lock = Scripts ? Scripts->GetLock(Item.Reference) : UCEScriptSubsystem::FLock();
			if (Item.BaseType == CEData::MakeTag("DOOR") && !Lock.bLocked) continue;
			Found.Emplace(Distance, FString::Printf(TEXT("%s %s base %s '%s' %.0f cm%s"), Item.BaseType == CEData::MakeTag("DOOR") ? TEXT("door") : TEXT("container"),
				*Item.Reference.ToString(), *Item.Base.ToString(), *Data->GetDisplayName(Item.Base), Distance,
				Lock.bLocked ? *FString::Printf(TEXT(" LOCKED level %d key %s"), Lock.Level, *Lock.Key.ToString()) : TEXT("")));
		}
	}
	Found.Sort([](const TPair<double, FString>& A, const TPair<double, FString>& B) { return A.Key < B.Key; });
	for (const TPair<double, FString>& F : Found) UE_LOG(LogCommonwealth, Log, TEXT("containers: %s"), *F.Value);
	UE_LOG(LogCommonwealth, Log, TEXT("containers: %d within %.0f cm"), Found.Num(), Radius);
}

void ACEPlayerController::dropitem(const FString& Item, int32 Count)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	const FFormKey Form = CEData::ParseFormKey(Item);
	if (Form.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("dropitem: no item %s"), *Item); return; }
	Body->ServerDropItem(FCEFormRef(Form), Count);
}

void ACEPlayerController::lookatref(const FString& Reference, float Up)
{
	// ("last:<base>": the newest reference scripts made of that base.)
	const UCEScriptSubsystem* Made = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Key = Reference.StartsWith(TEXT("last:")) && Made ? Made->LatestCreatedOf(CEData::ParseFormKey(Reference.RightChop(5))) : CEData::ParseFormKey(Reference);
	FTransform At;
	bool bFound = false;
	for (TActorIterator<ACECellActor> It(GetWorld()); It && !bFound; ++It) bFound = It->FindReference(Key, At);
	// Built or dropped things ("dropped": the last thing dropped).
	if (UCEWorkshopSubsystem* Ws = !bFound ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr)
	{
		const FCEWorkshopItem* Item = nullptr;
		if (Reference.Equals(TEXT("dropped"), ESearchCase::IgnoreCase))
		{
			const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			for (const auto& Pair : Ws->GetItems()) if (Scripts && Scripts->GetDroppedCount(Pair.Key) > 0) Item = &Pair.Value;
			UE_LOG(LogCommonwealth, Log, TEXT("lookatref: dropped %s"), Item ? *Item->Reference.ToString() : TEXT("none"));
		}
		else Item = Ws->GetItems().Find(Key);
		if (Item) { At = CEWorld::ToUnrealTransform(Item->Placement); bFound = true; }
	}
	if (!bFound) { UE_LOG(LogCommonwealth, Warning, TEXT("lookatref: no %s"), *Reference); return; }
	FVector From;
	FRotator Unused;
	GetPlayerViewPoint(From, Unused);
	SetControlRotation((At.GetLocation() + FVector(0.0, 0.0, Up) - From).Rotation());
}

void ACEPlayerController::menukey(const FString& Key)
{
	if (FrontEnd && FrontEnd->MenuKey(FKey(*Key))) return;
	if (CustomMenus && CustomMenus->PressKey(FKey(*Key))) return;
	UE_LOG(LogCommonwealth, Log, TEXT("menukey: %s not taken"), *Key);
}

void ACEPlayerController::bonetree(const FString& Reference)
{
	const FFormKey Key = CEData::ParseFormKey(Reference);
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (Reference.Equals(TEXT("player"), ESearchCase::IgnoreCase) ? *It != GetPawn() : It->GetActorReference() != Key) continue;
		USkeletalMeshComponent* Body = It->GetMesh();
		const USkeletalMesh* Mesh = Body ? Body->GetSkeletalMeshAsset() : nullptr;
		if (!Mesh) break;
		const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
		TSet<int32> Simulated;
		for (const FBodyInstance* Instance : Body->Bodies) if (Instance) Simulated.Add(Instance->InstanceBoneIndex);
		for (int32 i = 0; i < Ref.GetNum(); ++i)
		{
			int32 Depth = 0;
			for (int32 P = Ref.GetParentIndex(i); P != INDEX_NONE; P = Ref.GetParentIndex(P)) ++Depth;
			// Where the pose has it and where the skeleton's rest pose does (component space, cm).
			FTransform Rest = Ref.GetRefBonePose()[i];
			for (int32 P = Ref.GetParentIndex(i); P != INDEX_NONE; P = Ref.GetParentIndex(P)) Rest = Rest * Ref.GetRefBonePose()[P];
			const TArray<FTransform>& Local = Body->GetBoneSpaceTransforms();
			const FTransform L = Local.IsValidIndex(i) ? Local[i] : FTransform::Identity;
			const FTransform& R = Ref.GetRefBonePose()[i];
			UE_LOG(LogCommonwealth, Log, TEXT("bonetree: %s%s%s posed %s rest %s | local %s %s s%s, rest local %s %s"), *FString::ChrN(Depth * 2, ' '), *Ref.GetBoneName(i).ToString(), Simulated.Contains(i) ? TEXT(" [body]") : TEXT(""),
				*Body->GetBoneTransform(i, FTransform::Identity).GetLocation().ToCompactString(), *Rest.GetLocation().ToCompactString(),
				*L.GetLocation().ToCompactString(), *L.Rotator().ToCompactString(), *L.GetScale3D().ToCompactString(), *R.GetLocation().ToCompactString(), *R.Rotator().ToCompactString());
		}
		TArray<USkeletalMeshComponent*> Parts;
		It->GetComponents(Parts);
		for (const USkeletalMeshComponent* Part : Parts)
		{
			const USkeletalMesh* PartMesh = Part->GetSkeletalMeshAsset();
			UE_LOG(LogCommonwealth, Log, TEXT("bonetree: part %s mesh %s, %d bones, leader %s, simulating %d"), *Part->GetName(), PartMesh ? *PartMesh->GetName() : TEXT("-"),
				PartMesh ? PartMesh->GetRefSkeleton().GetNum() : 0, Part->LeaderPoseComponent.IsValid() ? *Part->LeaderPoseComponent->GetName() : TEXT("-"), int32(Part->IsSimulatingPhysics()));
			for (int32 Slot = 0; Slot < Part->GetNumMaterials(); ++Slot)
			{
				UMaterialInterface* M = Part->GetMaterial(Slot);
				FString Params;
				if (M)
				{
					UTexture* T = nullptr;
					float Smooth = 1.f, Spec = 1.f;
					M->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("SmoothSpec")), T);
					M->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("SmoothScale")), Smooth);
					M->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("SpecularScale")), Spec);
					Params = FString::Printf(TEXT("smoothspec %s smooth x%g spec x%g"), *GetNameSafe(T), Smooth, Spec);
				}
				UE_LOG(LogCommonwealth, Log, TEXT("bonetree:   slot %d %s (base %s) %s"), Slot, *GetNameSafe(M), M ? *GetNameSafe(M->GetBaseMaterial()) : TEXT("-"), *Params);
			}
		}
		return;
	}
	UE_LOG(LogCommonwealth, Warning, TEXT("bonetree: no actor %s"), *Reference);
}

void ACEPlayerController::impact(const FString& Impact, int32 OnActor)
{
	const FFormKey Key = CEData::ParseFormKey(Impact);
	FVector Eye;
	FRotator View;
	GetPlayerViewPoint(Eye, View);
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEImpactCommand), false, GetPawn());
	if (Key.IsNull() || !GetWorld()->LineTraceSingleByChannel(Hit, Eye, Eye + View.Vector() * 5000.0, ECC_Visibility, Params))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("impact %s: %s"), *Impact, Key.IsNull() ? TEXT("not a form key") : TEXT("nothing in view"));
		return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("impact %s at %s on %s"), *Key.ToString(), *Hit.ImpactPoint.ToCompactString(), *GetNameSafe(Hit.GetActor()));
	UCEShotEffects::Impact(this, Hit.ImpactPoint, OnActor ? -View.Vector() : FVector(Hit.ImpactNormal), Key, OnActor != 0);
}

void ACEPlayerController::mattex(const FString& Reference)
{
	const FFormKey Key = CEData::ParseFormKey(Reference);
	const UCEWorldSubsystem* WorldSystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	const UCEAssetCache* Cache = WorldSystem ? WorldSystem->GetAssetCache() : nullptr;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (Reference.Equals(TEXT("player"), ESearchCase::IgnoreCase) ? *It != GetPawn() : It->GetActorReference() != Key) continue;
		TArray<UMeshComponent*> Parts;
		It->GetComponents(Parts);
		// And what hangs off it from other actors (the first-person arms and weapon, a held weapon's parts).
		TArray<AActor*> Attached;
		It->GetAttachedActors(Attached, true, true);
		for (const AActor* Other : Attached)
		{
			TArray<UMeshComponent*> More;
			Other->GetComponents(More);
			for (UMeshComponent* M : More) Parts.AddUnique(M);
		}
		for (const UMeshComponent* Part : Parts)
		{
			const UObject* Asset = nullptr;
			if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Part)) Asset = Skinned->GetSkinnedAsset();
			else if (const UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(Part)) Asset = Static->GetStaticMesh();
			UE_LOG(LogCommonwealth, Log, TEXT("mattex: part %s (%s) visible %d"), *Part->GetName(), Asset ? *Asset->GetName() : TEXT("-"), int32(Part->IsVisible()));
			for (int32 i = 0; i < Part->GetNumMaterials(); ++i)
			{
				const UMaterialInterface* M = Part->GetMaterial(i);
				UE_LOG(LogCommonwealth, Log, TEXT("mattex:   [%d] %s (base %s)"), i, M ? *M->GetName() : TEXT("-"), M && M->GetMaterial() ? *M->GetMaterial()->GetName() : TEXT("-"));
				for (const UMaterialInstance* Instance = Cast<UMaterialInstance>(M); Instance; Instance = Cast<UMaterialInstance>(Instance->Parent))
				{
					for (const FTextureParameterValue& P : Instance->TextureParameterValues)
					{
						const UTexture2D* T = Cast<UTexture2D>(P.ParameterValue);
						const FTexture* Resource = P.ParameterValue ? P.ParameterValue->GetResource() : nullptr;
						UE_LOG(LogCommonwealth, Log, TEXT("mattex:     %s = %s %dx%d mips %d resident %d resource %d (in %s) %s"), *P.ParameterInfo.Name.ToString(),
							P.ParameterValue ? *P.ParameterValue->GetName() : TEXT("None"), T ? T->GetSizeX() : 0, T ? T->GetSizeY() : 0, T ? T->GetNumMips() : 0,
							T ? T->GetNumResidentMips() : 0, int32(Resource && Resource->TextureRHI.IsValid()), *Instance->GetName(), Cache ? *Cache->TexturePathOf(P.ParameterValue) : TEXT(""));
					}
				}
			}
		}
		return;
	}
	UE_LOG(LogCommonwealth, Warning, TEXT("mattex: no actor %s"), *Reference);
}

namespace
{
	TAutoConsoleVariable<FString> CVarFeaturedSound(TEXT("ce.Hud.FeaturedSound"), TEXT("UILevelUpTextPerkIcon"),
		TEXT("The interface sound (SNDR editor ID) a featured item (perk magazine, bobblehead) plays when taken; empty for none."));
}

void ACEPlayerController::NoteAcquired(const FFormKey& Item)
{
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Data || !Me || Item.IsNull()) return;
	FRecordData R;
	FString Error;
	if (!Data->GetDatabase().Read(Item, R, Error)) return;
	using CEData::MakeTag;
	// A book that teaches a perk (DNAM: flags, then what it teaches): learnt as it's picked up, as the game's magazines.
	if (R.Type == MakeTag("BOOK"))
	{
		uint8 Flags = 0;
		const FFormKey Teaches = R.Read(MakeTag("DNAM"), 0, Flags) && (Flags & 0x10) ? R.GetFormKey(MakeTag("DNAM"), 1) : FFormKey();
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		if (!Teaches.IsNull() && Scripts && Scripts->GetPerkRecord(Teaches) && !Scripts->HasPerk(Me->GetScriptReference(), Teaches))
		{
			Me->ChangePerk(Teaches, true);
			UE_LOG(LogCommonwealth, Log, TEXT("Featured: %s teaches perk %s"), *Item.ToString(), *Teaches.ToString());
		}
	}
	// Its featured-item message (FIMD): the text, the Vault Boy movie (SNAM) and how long it shows (TNAM).
	const FFormKey Message = R.GetFormKey(MakeTag("FIMD"));
	FRecordData M;
	if (Message.IsNull() || !Data->GetDatabase().Read(Message, M, Error)) return;
	FString Text = Data->GetText(M, MakeTag("DESC"));
	if (Text.IsEmpty()) Text = Data->GetDisplayName(Item);
	const FString Swf = M.GetString(MakeTag("SNAM"));
	uint32 Seconds = 0;
	M.Read(MakeTag("TNAM"), 0, Seconds);
	UE_LOG(LogCommonwealth, Log, TEXT("Featured: %s (%s) '%s' %s"), *Item.ToString(), *Message.ToString(), *Text.Left(80), *Swf);
	ClientFeaturedItem(Text, Swf, float(FMath::Max<uint32>(Seconds, 1)));
}

void ACEPlayerController::ClientFeaturedItem_Implementation(const FString& Text, const FString& Swf, float Seconds)
{
	if (Hud) Hud->ShowFeatured(Text, Swf, Seconds);
	const FString Sound = CVarFeaturedSound.GetValueOnGameThread();
	if (!Sound.IsEmpty())
	{
		if (UCEAudioSubsystem* Audio = GetWorld()->GetSubsystem<UCEAudioSubsystem>()) Audio->PlayEditorId(*Sound);
	}
}

void ACEPlayerController::acquire(const FString& Item)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	FFormKey Key = CEData::ParseFormKey(Item);
	if (Key.IsNull() && Data)
	{
		using CEData::MakeTag;
		for (const uint32 Type : { MakeTag("BOOK"), MakeTag("MISC"), MakeTag("WEAP"), MakeTag("ARMO"), MakeTag("ALCH"), MakeTag("AMMO"), MakeTag("NOTE"), MakeTag("KEYM") })
		{
			Key = Data->GetDatabase().FindByEditorId(Type, Item);
			if (!Key.IsNull()) break;
		}
	}
	if (!Me || Key.IsNull() || !HasAuthority()) { UE_LOG(LogCommonwealth, Warning, TEXT("acquire: no item %s"), *Item); return; }
	Me->AddItem(Key, 1);
	NoteAcquired(Key);
}

void ACEPlayerController::ClientVaultBoy_Implementation(const FString& Swf, FCEFormRef Sound)
{
	if (Hud) Hud->ShowFeatured(FString(), Swf, 5.f);
	if (UCEAudioSubsystem* Audio = Sound.ToKey().IsNull() ? nullptr : GetWorld()->GetSubsystem<UCEAudioSubsystem>()) Audio->Play2D(Sound.ToKey());
}
