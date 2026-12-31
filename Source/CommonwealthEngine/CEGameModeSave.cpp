// SPDX-License-Identifier: MIT
// Saved games: ACEGameMode's side (what the world is like now; loading one into a fresh world).
#include "CEGameMode.h"
#include "CECharacter.h"
#include "CEGameState.h"
#include "CEPlayerController.h"
#include "CESaveGame.h"
#include "CESettings.h"
#include "CommonwealthEngine.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CESim/SimServer.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"

FString ACEGameMode::PlayerNameOf(const APlayerController* Controller) const
{
	if (!Controller) return FString();
	if (Controller->IsLocalController())
	{
		const FString& Chosen = FCESettings::Get().PlayerName;
		return Chosen.IsEmpty() ? FString(TEXT("Host")) : Chosen;
	}
	for (const TPair<TWeakObjectPtr<ACEPlayerController>, uint32>& Pair : Connections)
	{
		if (Pair.Key.Get() == Controller && Server) return Server->GetPlayerName(Server->GetPlayerId(Pair.Value));
	}
	return FString();
}

FString ACEGameMode::NextSaveSlot()
{
	int32 Highest = 0;
	for (const FCESaveHeader& H : CESave::List())
	{
		FString Number;
		if (H.Slot.Split(TEXT("Save "), nullptr, &Number) && Number.IsNumeric()) Highest = FMath::Max(Highest, FCString::Atoi(*Number));
	}
	return FString::Printf(TEXT("Save %04d"), Highest + 1);
}

FString ACEGameMode::SaveGame(const FString& InSlot, bool bAutosave)
{
	const FString Slot = CESave::CleanSlot(InSlot.IsEmpty() ? NextSaveSlot() : InSlot);
	if (Slot.IsEmpty()) return TEXT("Not saved: that name has nothing usable in it.");
	if (!PendingLoadSlot.IsEmpty() || !PendingStartCell.IsEmpty() || PendingTravel || PendingArrival || StartCenter || (!CellActor && !Exterior))
	{
		return TEXT("Can't save now (loading or travelling).");
	}
	UCEWorldSubsystem* WorldData = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr;
	if (!Data) return FString::Printf(TEXT("Can't save: %s"), *Error);

	const double Start = FPlatformTime::Seconds();
	FCESaveGame Save;
	Save.Header.Slot = Slot;
	Save.Header.bAutosave = bAutosave;
	Save.Header.SavedAt = FDateTime::Now();
	Save.bExterior = Exterior != nullptr;
	Save.Place = Exterior ? Exterior->GetWorldSpace() : CellActor->GetCell();
	Save.Header.Location = Data->GetDisplayName(Save.Place);
	for (const FLoadOrder::FEntry& Plugin : Data->GetLoadOrder().GetEntries()) Save.Header.Plugins.Add(Plugin.Name.ToString());
	if (const ACEGameState* State = GetGameState<ACEGameState>())
	{
		State->SaveSky(Save.Hour, Save.TimeScale, Save.Weather);
		State->SaveDoors(Save.Doors);
		State->SaveAnimations(Save.Animations);
		Save.WorldWeather = State->GetWorldWeather();
		Save.Modifiers = State->GetModifiers();
	}
	for (const TPair<FFormKey, FCELeveling::FZone>& Z : Leveling.Zones) Save.ZoneLevels.Add({ Z.Key, Z.Value.Level, Z.Value.LastHour });
	Save.Reinforcements = Reinforcements;
	Save.Header.GameHour = Save.Hour;

	// The players, the host first.
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		const ACECharacter* Body = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
		if (!Body) continue;
		FCESavedCharacter C;
		Body->SaveTo(C);
		C.Name = PlayerNameOf(PC);
		if (PC->IsLocalController())
		{
			Save.Header.PlayerName = C.Name;
			Save.Players.Insert(MoveTemp(C), 0);
		}
		else
		{
			Save.Players.Add(MoveTemp(C));
		}
	}
	if (Save.Players.IsEmpty()) return TEXT("Can't save: nobody is in the game.");
	TickFollowing(); // (someone dismissed a moment ago)
	TSet<FFormKey> LoadedCells;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) LoadedCells.Add(It->GetCell());
	auto SaveAt = [](FCESavedCharacter& C, const FPlacement& At)
	{
		C.Location = CEWorld::ToUnrealPosition(At.Position);
		C.Rotation = FRotator(0.0, CEWorld::ToUnrealYaw(At.Rotation.Z), 0.0);
	};
	TSet<FFormKey> Spawned;
	for (const TPair<FFormKey, TWeakObjectPtr<ACECharacter>>& Pair : PlacedCharacters)
	{
		if (const ACECharacter* Npc = Pair.Value.Get())
		{
			FCESavedCharacter& C = Save.Npcs.AddDefaulted_GetRef();
			Npc->SaveTo(C);
			Spawned.Add(Pair.Key);
			// Everyone just left the place it's in, and it hasn't been let go of yet: where it will be.
			FPlacement Next;
			if (Scripts && !Npc->IsDead() && !Scripts->IsPlayerTeammate(Pair.Key) && IsStranded(Pair.Key, *Npc, LoadedCells) && Scripts->GetMovedPlacement(Pair.Key, Next)) SaveAt(C, Next);
		}
	}
	// Those met before whose cells aren't loaded now.
	for (const TPair<FFormKey, FCESavedCharacter>& Pair : RememberedNpcs)
	{
		if (Spawned.Contains(Pair.Key)) continue;
		FCESavedCharacter& C = Save.Npcs.Add_GetRef(Pair.Value);
		// Moved by a script since, or going back to where one put it: there, not where it was.
		FPlacement At;
		const TOptional<FVector3f> Moved = Scripts && Scripts->GetMovedPlacement(Pair.Key, At) ? TOptional<FVector3f>(At.Position) : TOptional<FVector3f>();
		if (Scripts && (!CEPlacedActors::IsSamePlace(C.MovedWas, Moved) || (!C.bKeepPlace && Moved.IsSet())) && Scripts->GetReferencePlacement(Pair.Key, At))
		{
			SaveAt(C, At);
		}
	}
	FString ScriptSummary;
	if (Scripts) Save.Scripts = Scripts->SaveState(&ScriptSummary);

	IFileManager::Get().MakeDirectory(*CESave::Directory(), true);
	if (!Save.Write(Error)) return FString::Printf(TEXT("Not saved: %s"), *Error);
	UE_LOG(LogCommonwealth, Log, TEXT("Saved '%s' at %s: %d players, %d characters; scripts: %s (%.0f ms)"), *Slot, *Save.Header.Location, Save.Players.Num(),
		Save.Npcs.Num(), *ScriptSummary, (FPlatformTime::Seconds() - Start) * 1000.0);
	return bAutosave ? FString() : FString::Printf(TEXT("Game saved (%s)."), *Save.Header.Describe());
}

FString ACEGameMode::LoadGame(const FString& InSlot)
{
	const FString Slot = CESave::CleanSlot(InSlot);
	FCESaveGame Header;
	FString Error;
	if (Slot.IsEmpty() || !Header.Read(Slot, true, Error)) return FString::Printf(TEXT("Can't load '%s': %s"), *InSlot, Error.IsEmpty() ? TEXT("no such save") : *Error);
	UE_LOG(LogCommonwealth, Log, TEXT("Loading '%s' (%s, %s)"), *Slot, *Header.Header.Location, *Header.Header.SavedAt.ToString());
	// A fresh world: everything from before (characters, scripts, cells) goes. Others connected come along.
	const FString Url = FString::Printf(TEXT("/Engine/Maps/Entry?%sCELoad=%s"), GetNetMode() == NM_ListenServer ? TEXT("listen?") : TEXT(""),
		*Slot.Replace(TEXT(" "), TEXT("+")));
	if (GetNetMode() == NM_ListenServer) GetWorld()->ServerTravel(Url, true);
	else if (APlayerController* First = GetWorld()->GetFirstPlayerController()) First->ClientTravel(Url, TRAVEL_Absolute);
	return FString::Printf(TEXT("Loading %s..."), *Header.Header.Describe());
}

void ACEGameMode::BeginLoadedGame(const FString& Slot)
{
	FCESaveGame Save;
	FString Error;
	auto Fail = [this](const FString& Why)
	{
		UE_LOG(LogCommonwealth, Error, TEXT("Load failed: %s"), *Why);
		FCESettings::LastNetworkError() = FString::Printf(TEXT("Couldn't load the save: %s"), *Why);
		// Back to the main menu, which says why.
		if (APlayerController* First = GetWorld()->GetFirstPlayerController()) First->ClientTravel(TEXT("/Engine/Maps/Entry"), TRAVEL_Absolute);
	};
	if (!Save.Read(Slot, false, Error)) { Fail(Error); return; }
	const double Start = FPlatformTime::Seconds();
	UCEWorldSubsystem* WorldData = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr;
	if (!Data) { Fail(Error); return; }
	// Mods added or taken away since: said, not refused (the forms that are gone come back as nothing).
	{
		TSet<FString> Now, Then(Save.Header.Plugins);
		for (const FLoadOrder::FEntry& Plugin : Data->GetLoadOrder().GetEntries()) Now.Add(Plugin.Name.ToString());
		const TSet<FString> Missing = Then.Difference(Now), Added = Now.Difference(Then);
		if (Missing.Num() || Added.Num())
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("Load: the load order changed since the save: %d plugins missing (%s), %d added (%s)"), Missing.Num(),
				*FString::Join(Missing.Array(), TEXT(", ")).Left(400), Added.Num(), *FString::Join(Added.Array(), TEXT(", ")).Left(400));
		}
	}
	// The scripts first: cells binding their references find them as they were (and the start-game quests don't start again).
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>(); Scripts && Save.Scripts.Num())
	{
		if (!Scripts->LoadState(Save.Scripts, Error)) { Fail(FString::Printf(TEXT("scripts: %s"), *Error)); return; }
		// The Pip-Boy radio as it was (off in saves from before it was kept).
		bool bRadioOn = false;
		float Frequency = 0.f;
		const bool bSaved = Scripts->GetPlayerRadioSaved(bRadioOn, Frequency);
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) Audio->SetPlayerRadio(bSaved && bRadioOn, Frequency);
	}
	if (ACEGameState* State = GetGameState<ACEGameState>())
	{
		State->RestoreSky(Save.Hour, Save.TimeScale, Save.Weather);
		State->RestoreDoors(Save.Doors);
		State->RestoreAnimations(Save.Animations);
		if (Save.WorldWeather.IsSet()) State->SetWorldWeather(*Save.WorldWeather);
		if (Save.Modifiers.IsSet()) State->SetModifiers(*Save.Modifiers);
	}
	Leveling.Zones.Reset();
	for (const FCESavedZone& Z : Save.ZoneLevels) Leveling.Zones.Add(Z.Zone, { Z.Level, Z.LastHour });
	Reinforcements = Save.Reinforcements;

	const FCESavedCharacter& Host = Save.Players[0];
	if (Save.bExterior)
	{
		if (!SwitchToExterior(Save.Place, Host.Location, Error, false)) { Fail(Error); return; }
		// The players wait (held) until the area round them is in.
		PendingArrival = FPendingArrival{ Host.Location, Host.Rotation, false, Save.Header.Location, FPlatformTime::Seconds() };
	}
	else
	{
		if (!SwitchToCell(Save.Place, Error)) { Fail(Error); return; }
		PlacePlayers(Host.Location, Host.Rotation, false, false);
	}
	LoadedPlayers.Reset();
	for (int32 i = 1; i < Save.Players.Num(); ++i) LoadedPlayers.Add(Save.Players[i].Name, Save.Players[i]);
	LoadedHostName = Host.Name;
	LoadedPlayers.Add(TEXT("\x01host"), Host);
	RememberedNpcs.Reset();
	Following.Reset();
	Waiting.Reset();
	Returning.Reset();
	MadeHere.Reset();
	MovedCount = -1;
	{
		// Those who were about are where they were; the living whose ground had unloaded go back to their places (the file
		// doesn't say which: cells stay loaded a square past the radius round each player).
		const IConsoleVariable* Radius = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Exterior.Radius"));
		const int32 Reach = (Radius ? Radius->GetInt() : 2) + 1;
		TArray<FIntPoint> Squares;
		for (const FCESavedCharacter& Player : Save.Players) Squares.AddUnique(CEPlacedActors::GridOf(CEWorld::ToGamePosition(Player.Location)));
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		for (const FCESavedCharacter& Npc : Save.Npcs)
		{
			if (Npc.Reference.IsNull()) continue;
			FCESavedCharacter& Memory = RememberedNpcs.Add(Npc.Reference, Npc);
			FPlacement Moved;
			if (Scripts && Scripts->GetMovedPlacement(Npc.Reference, Moved)) Memory.MovedWas = Moved.Position;
			const FIntPoint Square = CEPlacedActors::GridOf(CEWorld::ToGamePosition(Npc.Location));
			// (Where its record or a script has it: characters only change place by a script's MoveTo.)
			const FFormKey Cell = Scripts ? Scripts->CurrentCellOf(Npc.Reference) : Data->GetDatabase().GetReferenceCell(Npc.Reference);
			const bool bSamePlace = !Cell.IsNull() && (Save.bExterior ? Data->GetDatabase().GetCellWorld(Cell) : Cell) == Save.Place;
			const bool bNear = CEPlacedActors::IsNearSaved(bSamePlace, Save.bExterior, Squares, Square, Reach);
			const bool bDead = (Scripts && Scripts->IsActorDead(Npc.Reference)) || (Npc.HealthMax > 0.f && Npc.Health <= 0.f);
			const bool bTeammate = Scripts && Scripts->IsPlayerTeammate(Npc.Reference);
			Memory.bKeepPlace = CEPlacedActors::KeepsSavedPlace(bDead, bNear, bTeammate, Memory.MovedWas.IsSet());
			if (Memory.bKeepPlace && !bDead && !bTeammate) Waiting.Add(Npc.Reference); // (its ground may not load again)
			if (bTeammate) Following.Add(Npc.Reference).Last = Memory.MovedWas; // (what they had before isn't known)
		}
	}
	RestoredPlayers.Reset();
	LoadedAt = FPlatformTime::Seconds();
	UE_LOG(LogCommonwealth, Log, TEXT("Loaded '%s' (%s, saved %s) in %.0f ms: %d players, %d characters"), *Slot, *Save.Header.Location,
		*Save.Header.SavedAt.ToString(), (FPlatformTime::Seconds() - Start) * 1000.0, Save.Players.Num(), Save.Npcs.Num());
}

void ACEGameMode::TickLoadedPlayers()
{
	// Not until the place is in (outside: the area round the arrival).
	if (PendingArrival || (!CellActor && !Exterior)) return;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		ACECharacter* Body = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
		if (!Body || RestoredPlayers.Contains(PC)) continue;
		// The host is the save's first player, whatever they're called now; others by the name they join with.
		FCESavedCharacter Saved;
		const FString Name = PC->IsLocalController() ? FString(TEXT("\x01host")) : PlayerNameOf(PC);
		if (Name.IsEmpty()) continue; // not joined yet
		RestoredPlayers.Add(PC);
		if (!LoadedPlayers.RemoveAndCopyValue(Name, Saved))
		{
			// Someone the save doesn't know: they start where the host is (and make a character, as joining does).
			if (const APlayerController* First = GetWorld()->GetFirstPlayerController(); First && First != PC && First->GetPawn())
			{
				Body->PlaceFeetAt(First->GetPawn()->GetActorLocation() + FVector(0.0, 80.0, -Body->GetSimpleCollisionHalfHeight()));
			}
			continue;
		}
		Body->RestoreFrom(Saved);
		if (ACEPlayerController* Player = Cast<ACEPlayerController>(PC)) Player->ClientLoadedCharacter();
		if (PC->IsLocalController())
		{
			if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnPlayerCharacterRestored();
		}
		UE_LOG(LogCommonwealth, Log, TEXT("Load: %s's character is back (%d items, health %.0f/%.0f)"), *(PC->IsLocalController() ? LoadedHostName : Name),
			Saved.Inventory.Num(), Saved.Health, Saved.HealthMax);
	}
	// Players who haven't come back in a while keep their place in the save file only.
	if (FPlatformTime::Seconds() - LoadedAt > 600.0)
	{
		LoadedPlayers.Reset();
		LoadedHostName.Reset();
	}
}
