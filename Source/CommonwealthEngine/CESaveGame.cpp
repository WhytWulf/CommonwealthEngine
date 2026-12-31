// SPDX-License-Identifier: MIT
#include "CESaveGame.h"
#include "CEWorld/CECoordinates.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEGameData.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"

namespace
{
	constexpr uint32 Magic = 0x47534543; // "CESG"
	constexpr uint32 Version = 14;
	const TCHAR* Extension = TEXT(".cesave");

	/** A USTRUCT by its properties (tagged: fields added later read as their defaults), names as text. */
	template <typename T>
	void SerializeStruct(FArchive& Ar, T& Value)
	{
		FObjectAndNameAsStringProxyArchive Proxy(Ar, false);
		T::StaticStruct()->SerializeItem(Proxy, &Value, nullptr);
	}

	void SerializeHeader(FArchive& Ar, FCESaveHeader& H)
	{
		int64 Ticks = H.SavedAt.GetTicks();
		Ar << H.PlayerName << H.Location << Ticks << H.GameHour << H.Plugins << H.bAutosave;
		if (Ar.IsLoading()) H.SavedAt = FDateTime(Ticks);
	}
}

void FCESavedCharacter::Serialize(FArchive& Ar, uint32 FileVersion)
{
	Ar << Name << Reference << Location << Rotation << bHasAppearance;
	if (bHasAppearance) SerializeStruct(Ar, Appearance);
	int32 Num = Inventory.Num();
	Ar << Num;
	if (Ar.IsLoading()) Inventory.SetNum(FMath::Clamp(Num, 0, 100000));
	for (FCEInventoryItem& Item : Inventory) SerializeStruct(Ar, Item);
	Ar << Weapon << bWeaponDrawn << Health << HealthMax;
	if (FileVersion >= 2)
	{
		Ar << Special;
		SerializeStruct(Ar, Progression);
	}
	if (FileVersion >= 3) Ar << bPipboyHidden;
	if (FileVersion >= 8)
	{
		int32 Named = ItemNames.Num();
		Ar << Named;
		if (Ar.IsLoading()) ItemNames.SetNum(FMath::Clamp(Named, 0, 100000));
		for (FCEGivenName& N : ItemNames) SerializeStruct(Ar, N);
	}
	if (FileVersion >= 9) Ar << OutfitPieces;
	if (FileVersion >= 10) Ar << ReadNotes << MarkedNotes;
	if (FileVersion >= 11)
	{
		int32 Modded = CraftedMods.Num();
		Ar << Modded;
		if (Ar.IsLoading()) CraftedMods.SetNum(FMath::Clamp(Modded, 0, 100000));
		for (FCEItemMods& M : CraftedMods) SerializeStruct(Ar, M);
	}
	if (FileVersion >= 13) Ar << Favorites;
}

FString FCESaveHeader::Describe() const
{
	return Slot.StartsWith(TEXT("Quicksave")) ? TEXT("Quicksave") : bAutosave ? TEXT("Autosave") : Slot;
}

bool FCESaveGame::Write(FString& OutError) const
{
	TArray<uint8> Bytes;
	FMemoryWriter Ar(Bytes);
	uint32 M = Magic, V = Version;
	Ar << M << V;
	FCESaveHeader H = Header;
	SerializeHeader(Ar, H);
	// The body.
	bool bOutside = bExterior;
	FFormKey Where = Place, Sky = Weather;
	float H2 = Hour, Scale = TimeScale;
	Ar << bOutside << Where << H2 << Scale << Sky;
	for (const TArray<FCESavedCharacter>* List : { &Players, &Npcs })
	{
		int32 Num = List->Num();
		Ar << Num;
		for (FCESavedCharacter C : *List) C.Serialize(Ar, Version);
	}
	TArray<uint8> ScriptBytes = Scripts;
	Ar << ScriptBytes;
	uint8 World = WorldWeather.Get(0);
	Ar << World;
	int32 NumZones = ZoneLevels.Num();
	Ar << NumZones;
	for (FCESavedZone Z : ZoneLevels) Ar << Z.Zone << Z.Level << Z.LastHour;
	TArray<FFormKey> Sent = Reinforcements;
	Ar << Sent;
	int32 NumDoors = Doors.Num();
	Ar << NumDoors;
	for (TPair<FFormKey, bool> D : Doors) Ar << D.Key << D.Value;
	FCEGameModifiers Rules = Modifiers.Get(FCEGameModifiers());
	Ar << Rules.LevelsFrom << Rules.bZoneLevelsFollow << Rules.bBreakableProps << Rules.bPartyScaling << Rules.bCreatureAmbush;
	int32 NumAnimations = Animations.Num();
	Ar << NumAnimations;
	for (FCESavedAnimation A : Animations) Ar << A.Reference << A.Sequence << A.Elapsed;

	const FString Path = CESave::PathOf(Header.Slot);
	// Written beside, then moved over the old one: a crash mid-save leaves the last good save.
	const FString Temp = Path + TEXT(".tmp");
	if (!FFileHelper::SaveArrayToFile(Bytes, *Temp) || !IFileManager::Get().Move(*Path, *Temp, true, true))
	{
		OutError = FString::Printf(TEXT("couldn't write %s"), *Path);
		return false;
	}
	CESave::Forget();
	return true;
}

bool FCESaveGame::Read(const FString& Slot, bool bHeaderOnly, FString& OutError)
{
	TArray<uint8> Bytes;
	const FString Path = CESave::PathOf(Slot);
	if (bHeaderOnly)
	{
		// The header is near the front: no need to read a whole save to list it.
		TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*Path));
		if (!File) { OutError = TEXT("no such save"); return false; }
		Bytes.SetNumUninitialized(int32(FMath::Min<int64>(File->TotalSize(), 64 * 1024)));
		File->Serialize(Bytes.GetData(), Bytes.Num());
	}
	else if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		OutError = TEXT("no such save");
		return false;
	}
	FMemoryReader Ar(Bytes);
	uint32 M = 0, V = 0;
	Ar << M << V;
	if (M != Magic) { OutError = TEXT("not a saved game"); return false; }
	if (V < 1 || V > Version) { OutError = FString::Printf(TEXT("saved by another version (%u; this one reads %u)"), V, Version); return false; }
	SerializeHeader(Ar, Header);
	Header.Slot = Slot;
	if (bHeaderOnly) return !Ar.IsError() || Header.PlayerName.Len() > 0;
	Ar << bExterior << Place << Hour << TimeScale << Weather;
	for (TArray<FCESavedCharacter>* List : { &Players, &Npcs })
	{
		int32 Num = 0;
		Ar << Num;
		if (Num < 0 || Num > 100000) { OutError = TEXT("damaged save"); return false; }
		List->SetNum(Num);
		for (FCESavedCharacter& C : *List) C.Serialize(Ar, V);
	}
	Ar << Scripts;
	if (V >= 4)
	{
		uint8 World = 0;
		Ar << World;
		WorldWeather = World;
	}
	if (V >= 5)
	{
		int32 NumZones = 0;
		Ar << NumZones;
		if (NumZones < 0 || NumZones > 1000000) { OutError = TEXT("damaged save"); return false; }
		ZoneLevels.SetNum(NumZones);
		for (FCESavedZone& Z : ZoneLevels) Ar << Z.Zone << Z.Level << Z.LastHour;
	}
	if (V >= 6)
	{
		Ar << Reinforcements;
		if (Reinforcements.Num() > 100000) { OutError = TEXT("damaged save"); return false; }
	}
	if (V >= 7)
	{
		int32 NumDoors = 0;
		Ar << NumDoors;
		if (NumDoors < 0 || NumDoors > 1000000) { OutError = TEXT("damaged save"); return false; }
		Doors.SetNum(NumDoors);
		for (TPair<FFormKey, bool>& D : Doors) Ar << D.Key << D.Value;
	}
	if (V >= 12)
	{
		FCEGameModifiers Rules;
		Rules.WorldWeather = WorldWeather.Get(0);
		Ar << Rules.LevelsFrom << Rules.bZoneLevelsFollow << Rules.bBreakableProps << Rules.bPartyScaling << Rules.bCreatureAmbush;
		Modifiers = Rules;
	}
	if (V >= 14)
	{
		int32 NumAnimations = 0;
		Ar << NumAnimations;
		if (NumAnimations < 0 || NumAnimations > 1000000) { OutError = TEXT("damaged save"); return false; }
		Animations.SetNum(NumAnimations);
		for (FCESavedAnimation& A : Animations) Ar << A.Reference << A.Sequence << A.Elapsed;
	}
	if (Ar.IsError()) { OutError = TEXT("damaged save (cut short)"); return false; }
	return true;
}

FString CESave::Directory()
{
	return FCEGameData::SavedDir() / TEXT("SaveGames") / TEXT("Commonwealth");
}

FString CESave::PathOf(const FString& Slot)
{
	return Directory() / Slot + Extension;
}

FString CESave::CleanSlot(const FString& Name)
{
	FString Out;
	for (const TCHAR C : Name.TrimStartAndEnd()) if (FChar::IsAlnum(C) || C == ' ' || C == '-' || C == '_') Out.AppendChar(C);
	return Out.Left(60).TrimEnd();
}

namespace
{
	/** The menus ask often (each frame, to enable buttons): the list is kept a couple of seconds, and dropped on a save. */
	TArray<FCESaveHeader> CachedList;
	double CachedAt = -1000.0;
}

void CESave::Forget()
{
	CachedAt = -1000.0;
}

TArray<FCESaveHeader> CESave::List()
{
	if (FPlatformTime::Seconds() - CachedAt < 2.0) return CachedList;
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(Directory() / (FString(TEXT("*")) + Extension)), true, false);
	TArray<FCESaveHeader> Out;
	for (const FString& File : Files)
	{
		FCESaveGame Save;
		FString Error;
		if (Save.Read(FPaths::GetBaseFilename(File), true, Error)) Out.Add(Save.Header);
	}
	Out.Sort([](const FCESaveHeader& A, const FCESaveHeader& B) { return A.SavedAt > B.SavedAt; });
	CachedList = Out;
	CachedAt = FPlatformTime::Seconds();
	return Out;
}

// ------------------------------------------------------------------------------------------------- characters

#include "CECharacter.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEGameData.h"
#include "Components/CapsuleComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"

void ACECharacter::SaveTo(FCESavedCharacter& Out) const
{
	Out.Reference = GetActorReference();
	// (Measured in its own place: in multiplayer the host may be in an area slot other than the first; loads use slot 0.)
	const FVector Feet = GetFeetToKeep();
	Out.Location = Feet - CEWorld::AreaOrigin(CEWorld::AreaSlotAt(Feet));
	const AController* Who = GetController();
	Out.Rotation = Who && Who->IsPlayerController() ? Who->GetControlRotation() : GetActorRotation();
	// NPCs' looks come from their records; players' are their own.
	Out.bHasAppearance = !IsNpc();
	if (Out.bHasAppearance) Out.Appearance = Appearance;
	Out.Inventory = Inventory;
	Out.OutfitPieces = OutfitPieces;
	Out.Weapon = EquippedWeapon.ToKey();
	Out.bWeaponDrawn = bWeaponDrawn;
	Out.Health = Health;
	Out.HealthMax = HealthMax;
	if (!IsNpc())
	{
		Out.Special = Special;
		Out.Progression = Progression;
		Out.bPipboyHidden = bPipboyHidden;
		Out.ItemNames = ItemNames;
		Out.CraftedMods = CraftedMods;
		for (const FCEFormRef& N : ReadNotes) Out.ReadNotes.Add(N.ToKey());
		for (const FCEFormRef& N : MarkedNotes) Out.MarkedNotes.Add(N.ToKey());
		for (const FCEFormRef& N : Favorites) Out.Favorites.Add(N.ToKey());
	}
}

void ACECharacter::RestoreFrom(const FCESavedCharacter& In)
{
	if (!HasAuthority()) return;
	GetCharacterMovement()->StopMovementImmediately();
	if (In.bKeepPlace)
	{
		const FVector Feet = In.Location + CEWorld::AreaOrigin(CEWorld::AreaSlotAt(GetActorLocation())); // (in the place it's spawned in)
		if (bDead) RestoreDeadAt(Feet);
		else PlaceFeetAt(Feet);
		SetActorRotation(FRotator(0.0, In.Rotation.Yaw, 0.0));
	}
	if (APlayerController* Player = Cast<APlayerController>(GetController()))
	{
		Player->SetControlRotation(In.Rotation);
		Player->ClientSetRotation(In.Rotation);
	}
	if (In.bHasAppearance) SetAppearance(In.Appearance);
	if (!IsNpc() && In.Progression.bSeeded)
	{
		if (In.Special.Num() == 7) Special = In.Special;
		SetProgression(In.Progression);
	}
	if (!IsNpc()) SetPipboyHidden(In.bPipboyHidden);
	Inventory = In.Inventory;
	if (!IsNpc())
	{
		ItemNames = In.ItemNames;
		RestoreCraftedMods(In.CraftedMods);
		ReadNotes.Reset();
		MarkedNotes.Reset();
		for (const FFormKey& N : In.ReadNotes) ReadNotes.Add(FCEFormRef(N));
		for (const FFormKey& N : In.MarkedNotes) MarkedNotes.Add(FCEFormRef(N));
		Favorites.Reset();
		for (const FFormKey& N : In.Favorites) Favorites.Add(FCEFormRef(N));
	}
	OutfitPieces = In.OutfitPieces;
	// Built into its body (a robot's arms' weapons): there whatever the save says (saves before parts carried them).
	if (IsNpc())
	{
		UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		if (const TSharedPtr<const FCEGameData> Data = WorldData && WorldData->IsGameDataReady() ? WorldData->GetGameData(Error) : nullptr)
		{
			for (const FCEInventoryItem& Part : CEWorld::BuiltInItems(*Data, ActorBase.ToKey(), GetTypeHash(ActorReference.ToKey())))
			{
				if (CEWorld::InventoryCount(Inventory, Part.Item.ToKey()) == 0) CEWorld::AddToInventory(Inventory, Part.Item.ToKey(), Part.Count);
			}
		}
	}
	bInventorySeeded = true;
	++InventoryRevision;
	// NPCs' looks come from their records: what they no longer carry (taken off a corpse) isn't worn.
	if (!In.bHasAppearance && IsNpc())
	{
		FCEAppearance Next = Appearance;
		const int32 Removed = Next.Worn.RemoveAll([this](const FCEFormRef& Worn) { return CEWorld::InventoryCount(Inventory, Worn.ToKey()) == 0; });
		if (Removed) SetAppearance(Next);
	}
	EquippedWeapon = FCEFormRef(In.Weapon);
	bWeaponDrawn = In.bWeaponDrawn && !In.Weapon.IsNull();
	bWeaponDirty = true;
	// Health over what the combat setup works out (the scripts' values came back with the save already).
	if (!CombatSetup) LoadCombat();
	bRadsSynced = false;
	if (In.HealthMax > 0.f && !bDead)
	{
		HealthMax = In.HealthMax;
		Health = FMath::Clamp(In.Health, 1.f, HealthMax);
	}
}
