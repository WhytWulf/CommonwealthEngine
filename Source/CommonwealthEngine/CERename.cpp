// SPDX-License-Identifier: MIT
// Rename Anything (rename_anything.dll): items the player carries renamed from the Pip-Boy, anything in the world with
// the console's setname. Following the mod's description: names have no length limit, formatting tags only if its
// ini's bAllowHTML says so, an empty name gives the original back, base names are never changed.

#include "CEPlayerController.h"
#include "CECharacter.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CECellActor.h"
#include "CEData/RenderRecords.h"
#include "CEGameState.h"
#include "CEInterface.h"
#include "CommonwealthEngine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TSharedPtr<const FCEGameData> RenameDataOf(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** A name as the mod allows it: trimmed, tags kept only with bAllowHTML=1 (the game took them out in 1.3). */
	FString CleanName(const FCEGameData& Data, FString Name)
	{
		Name.TrimStartAndEndInline();
		const TMap<FString, FString> Ini = Data.ReadF4sePluginIni(TEXT("rename_anything.ini"));
		const FString* Html = Ini.Find(TEXT("renameanything.ballowhtml"));
		if (!Html || FCString::Atoi(**Html) == 0) Name = CEInterface::WithoutTags(Name);
		return Name;
	}
}

bool ACEPlayerController::CanRenameAnything() const
{
	const TSharedPtr<const FCEGameData> Data = RenameDataOf(*this);
	return Data && Data->HasF4sePlugin(TEXT("rename_anything.dll"));
}

FString ACECharacter::ItemNameOf(const FFormKey& Item) const
{
	for (const FCEGivenName& N : ItemNames) if (N.Form.ToKey() == Item) return N.Name;
	return FString();
}

FString ACECharacter::DisplayNameOf(const FFormKey& Item) const
{
	const FString Given = ItemNameOf(Item);
	if (!Given.IsEmpty()) return Given;
	const TSharedPtr<const FCEGameData> Data = RenameDataOf(*this);
	return Data ? CEWorld::InstanceName(*Data, Item, ItemModsOf(Item)) : FString();
}

void ACECharacter::ServerRenameItem_Implementation(const FCEFormRef& Item, const FString& Name)
{
	const TSharedPtr<const FCEGameData> Data = RenameDataOf(*this);
	if (!Data || !Data->HasF4sePlugin(TEXT("rename_anything.dll"))) return;
	const FFormKey Key = Item.ToKey();
	if (CEWorld::InventoryCount(Inventory, Key) <= 0) return;
	// Names for things no longer carried go (the name was the carried things').
	ItemNames.RemoveAll([this, &Key](const FCEGivenName& N) { return N.Form.ToKey() == Key || CEWorld::InventoryCount(Inventory, N.Form.ToKey()) <= 0; });
	const FString Clean = CleanName(*Data, Name);
	if (!Clean.IsEmpty()) ItemNames.Add({ Item, Clean });
	UE_LOG(LogCommonwealth, Log, TEXT("Rename: %s %s"), *Key.ToString(), Clean.IsEmpty() ? TEXT("has its own name back") : *FString::Printf(TEXT("is now \"%s\""), *Clean));
}

FFormKey ACEPlayerController::LookedAtReference(FFormKey* OutBase) const
{
	FVector Eyes;
	FRotator Look;
	GetPlayerViewPoint(Eyes, Look);
	constexpr float Reach = 2000.f;
	FHitResult Hit;
	FCollisionQueryParams Params(TEXT("CELookedAt"), true, GetPawn());
	const bool bHit = GetWorld()->LineTraceSingleByChannel(Hit, Eyes, Eyes + Look.Vector() * Reach, ECC_Visibility, Params);
	// Characters first (their capsules answer the Pawn channel, not Visibility), unless a wall's nearer.
	FHitResult PawnHit;
	if (GetWorld()->LineTraceSingleByChannel(PawnHit, Eyes, Eyes + Look.Vector() * Reach, ECC_Pawn, Params) && Cast<ACECharacter>(PawnHit.GetActor())
		&& (!bHit || PawnHit.Distance <= Hit.Distance + 1.f))
	{
		Hit = PawnHit;
	}
	if (bHit || Cast<ACECharacter>(Hit.GetActor()))
	{
		if (const ACECharacter* Who = Cast<ACECharacter>(Hit.GetActor()))
		{
			if (OutBase) *OutBase = Who->GetActorBase();
			return Who->GetScriptReference();
		}
	}
	if (UCEWorkshopSubsystem* Workshops = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
	{
		FHitResult Built;
		const FFormKey Item = Workshops->ItemAlong(Eyes, Look.Vector(), bHit ? float(Hit.Distance) + 1.f : Reach, &Built);
		if (!Item.IsNull())
		{
			if (const FCEWorkshopItem* Placed = Workshops->GetItems().Find(Item); Placed && OutBase) *OutBase = Placed->Base;
			return Item;
		}
	}
	if (const ACECellActor* Cell = bHit ? Cast<ACECellActor>(Hit.GetActor()) : nullptr)
	{
		const FFormKey Reference = Cell->ReferenceAt(Hit);
		FTransform Unused;
		FFormKey Base;
		if (!Reference.IsNull() && Cell->FindReference(Reference, Unused, &Base) && OutBase) *OutBase = Base;
		return Reference;
	}
	return FFormKey();
}

bool ACEPlayerController::ProcessConsoleExec(const TCHAR* Cmd, FOutputDevice& Ar, UObject* Executor)
{
	const TCHAR* Rest = Cmd;
	if (FParse::Command(&Rest, TEXT("setname")))
	{
		// The rest of the line is the name, quotes or not.
		FString Name(Rest);
		Name.TrimStartAndEndInline();
		if (Name.Len() >= 2 && Name.StartsWith(TEXT("\"")) && Name.EndsWith(TEXT("\""))) Name = Name.Mid(1, Name.Len() - 2);
		renameref(Name);
		return true;
	}
	if (FParse::Command(&Rest, TEXT("cgf")))
	{
		// A script's global function, as the game's console has it: cgf "Script.Function" args... (host only).
		UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		const FString Message = !HasAuthority() || !Scripts ? FString(TEXT("Only the host runs scripts.")) : Scripts->RunConsoleFunction(FString(Rest).TrimStartAndEnd());
		ClientNotification(Message);
		UE_LOG(LogCommonwealth, Log, TEXT("cgf: %s"), *Message);
		return true;
	}
	return Super::ProcessConsoleExec(Cmd, Ar, Executor);
}

void ACEPlayerController::renameref(const FString& Name)
{
	FFormKey Base;
	const FFormKey Reference = LookedAtReference(&Base);
	setnameof(Reference.ToString(), Name);
}

void ACEPlayerController::setnameof(const FString& Reference, const FString& Name)
{
	if (!HasAuthority()) return;
	if (!CanRenameAnything()) { UE_LOG(LogCommonwealth, Warning, TEXT("setname: Rename Anything (rename_anything.dll) isn't installed")); return; }
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = RenameDataOf(*this);
	const FFormKey Key = CEData::ParseFormKey(Reference);
	if (!Scripts || !Data || Key.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("setname: nothing there to rename")); return; }
	const FString Clean = CleanName(*Data, Name);
	Scripts->SetGivenName(Key, Clean);
	FString Shown = Clean;
	if (Shown.IsEmpty())
	{
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It) if (It->GetScriptReference() == Key) { Shown = It->GetDisplayName(*Data, false); break; }
	}
	if (Shown.IsEmpty()) Shown = Data->GetDisplayName(Scripts->ReferenceBase(Key));
	UE_LOG(LogCommonwealth, Log, TEXT("setname: %s is %s"), *Key.ToString(), *Shown);
	ClientNotification(Clean.IsEmpty() ? FString::Printf(TEXT("Original name restored: %s"), *Shown) : FString::Printf(TEXT("Renamed to %s"), *Clean));
}

void ACEPlayerController::renameitem(const FString& Item, const FString& Name)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->ServerRenameItem(FCEFormRef(CEData::ParseFormKey(Item)), Name);
}
