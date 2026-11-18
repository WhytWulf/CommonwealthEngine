// SPDX-License-Identifier: MIT
// Searching corpses, the server's side: what the player has open, what's in it, taking and storing.
#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "PhysicsEngine/BodyInstance.h"
#include "Engine/SkeletalMesh.h"
#include "CEData/ItemRecords.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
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

bool ACEPlayerController::CanSearch(const ACECharacter& Container) const
{
	const APawn* Me = GetPawn();
	if (!Me || &Container == Me || !Container.IsDead()) return false;
	// Where the body lies (a ragdoll leaves its actor where it stood).
	const FVector Body = Container.GetMesh() && Container.GetMesh()->GetSkeletalMeshAsset() ? Container.GetMesh()->Bounds.Origin : Container.GetActorLocation();
	return FVector::Dist(Body, Me->GetActorLocation()) <= SearchRange;
}

void ACEPlayerController::OpenContainer(ACECharacter* Container)
{
	if (!HasAuthority() || !Container || !CanSearch(*Container)) return;
	OpenedContainer = Container;
	SentContainerRevision = -1;
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s opens %s (%d items)"), *GetName(), *Container->GetScriptReference().ToString(), Container->GetInventory().Num());
	SendContainer();
}

void ACEPlayerController::SendContainer()
{
	ACECharacter* Container = OpenedContainer.Get();
	if (!Container) return;
	SentContainerRevision = Container->GetInventoryRevision();
	TArray<FCEFormRef> Equipped;
	for (const FCEInventoryItem& Entry : Container->GetInventory())
	{
		if (Container->IsEquipped(Entry.Item.ToKey())) Equipped.Add(Entry.Item);
	}
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	FString Name = Data ? Data->GetDisplayName(Container->GetActorBase()) : FString();
	if (Name.IsEmpty()) Name = TEXT("$CONTAINER");
	ClientShowContainer(Container, Name, Container->GetInventory(), Equipped);
}

void ACEPlayerController::TickContainer()
{
	ACECharacter* Container = OpenedContainer.Get();
	if (!OpenedContainer.IsValid())
	{
		if (!OpenedContainer.IsExplicitlyNull())
		{
			// Gone (its cell unloaded): the menu closes.
			OpenedContainer.Reset();
			ClientShowContainer(nullptr, FString(), {}, {});
		}
		return;
	}
	if (!CanSearch(*Container))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Search: %s left %s"), *GetName(), *Container->GetScriptReference().ToString());
		OpenedContainer.Reset();
		ClientShowContainer(nullptr, FString(), {}, {});
		return;
	}
	// Someone else took something (or the body was rebuilt): the open menu follows.
	if (Container->GetInventoryRevision() != SentContainerRevision) SendContainer();
}

void ACEPlayerController::ServerTransferItem_Implementation(FCEFormRef Item, int32 Count, bool bTake)
{
	ACECharacter* Container = OpenedContainer.Get();
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	if (!Container || !Me || !Data || !CanSearch(*Container) || Item.ToKey().IsNull()) return;
	const FFormKey Key = Item.ToKey();
	FItemRecordInfo Info;
	if (!CEWorld::ReadItem(*Data, Key, Info) || Info.bNonPlayable) return;
	ACECharacter* From = bTake ? Container : Me;
	ACECharacter* To = bTake ? Me : Container;
	const int32 Moved = From->RemoveItem(Key, FMath::Clamp(Count, 1, 1000000));
	if (Moved <= 0) return;
	To->AddItem(Key, Moved);
	Me->PlayItemSound(Key, bTake);
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s %s %d %s"), *GetName(), bTake ? TEXT("takes") : TEXT("stores"), Moved, *Key.ToString());
	SendContainer();
}

void ACEPlayerController::ServerTakeAll_Implementation()
{
	ACECharacter* Container = OpenedContainer.Get();
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ContainerData(*this);
	if (!Container || !Me || !Data || !CanSearch(*Container)) return;
	int32 Kinds = 0;
	const TArray<FCEInventoryItem> Items = Container->GetInventory();
	for (const FCEInventoryItem& Entry : Items)
	{
		const FFormKey Key = Entry.Item.ToKey();
		FItemRecordInfo Info;
		if (!CEWorld::ReadItem(*Data, Key, Info) || Info.bNonPlayable) continue;
		const int32 Moved = Container->RemoveItem(Key, Entry.Count);
		if (Moved <= 0) continue;
		Me->AddItem(Key, Moved);
		if (Kinds++ == 0) Me->PlayItemSound(Key, true);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Search: %s takes all (%d kinds) from %s"), *GetName(), Kinds, *Container->GetScriptReference().ToString());
	SendContainer();
}

void ACEPlayerController::ServerCloseContainer_Implementation()
{
	OpenedContainer.Reset();
}

void ACEPlayerController::ClientShowContainer_Implementation(ACECharacter* Container, const FString& Name, const TArray<FCEInventoryItem>& Items, const TArray<FCEFormRef>& Equipped)
{
	if (FrontEnd) FrontEnd->ShowContainer(Container, Name, Items, Equipped);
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
	UE_LOG(LogCommonwealth, Warning, TEXT("search: no actor %s"), *Reference);
}

void ACEPlayerController::menukey(const FString& Key)
{
	if (FrontEnd && !FrontEnd->MenuKey(FKey(*Key))) UE_LOG(LogCommonwealth, Log, TEXT("menukey: %s not taken"), *Key);
}

void ACEPlayerController::bonetree(const FString& Reference)
{
	const FFormKey Key = CEData::ParseFormKey(Reference);
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (It->GetActorReference() != Key) continue;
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
			UE_LOG(LogCommonwealth, Log, TEXT("bonetree: %s%s%s"), *FString::ChrN(Depth * 2, ' '), *Ref.GetBoneName(i).ToString(), Simulated.Contains(i) ? TEXT(" [body]") : TEXT(""));
		}
		TArray<USkeletalMeshComponent*> Parts;
		It->GetComponents(Parts);
		for (const USkeletalMeshComponent* Part : Parts)
		{
			const USkeletalMesh* PartMesh = Part->GetSkeletalMeshAsset();
			UE_LOG(LogCommonwealth, Log, TEXT("bonetree: part %s mesh %s, %d bones, leader %s, simulating %d"), *Part->GetName(), PartMesh ? *PartMesh->GetName() : TEXT("-"),
				PartMesh ? PartMesh->GetRefSkeleton().GetNum() : 0, Part->LeaderPoseComponent.IsValid() ? *Part->LeaderPoseComponent->GetName() : TEXT("-"), int32(Part->IsSimulatingPhysics()));
		}
		return;
	}
	UE_LOG(LogCommonwealth, Warning, TEXT("bonetree: no actor %s"), *Reference);
}
