// SPDX-License-Identifier: MIT
#include "CEMapMarkers.h"
#include "CECharacter.h"
#include "CEGameMode.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEData/FormDatabase.h"
#include "CEData/QuestRecords.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<bool> CVarDiscover(TEXT("ce.Map.Discover"), true, TEXT("Map markers are found by going near them (and shown from further off)."));
	TAutoConsoleVariable<bool> CVarShowAll(TEXT("ce.Map.ShowAll"), false, TEXT("Debug: every map marker of the worldspace on the Pip-Boy map, found or not."));

	FCriticalSection MarkersLock;
	TMap<FFormKey, TUniquePtr<TArray<FCEMapMarker>>> MarkersByWorld;

	TSharedPtr<const FCEGameData> GameDataOf(const UObject& Object)
	{
		UCEWorldSubsystem* World = Object.GetWorld() && Object.GetWorld()->GetGameInstance() ? Object.GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World ? World->GetGameData(Error) : nullptr;
	}

	/** Where a reference is now, in a worldspace, as game units: a character where it stands, else where it's placed;
	 *  in an interior, the outside door that leads in (as the game points a marker at the way in). */
	bool WhereInWorld(UWorld* World, const FCEGameData& Data, UCEScriptSubsystem& Scripts, const FFormKey& Reference, const FFormKey& WorldSpace, FVector& Out)
	{
		const FFormDatabase& Database = Data.GetDatabase();
		FFormKey Cell = Database.GetReferenceCell(Reference);
		for (TActorIterator<ACECharacter> It(World); It; ++It)
		{
			if (It->GetScriptReference() != Reference && It->GetActorReference() != Reference) continue;
			Out = FVector(CEWorld::ToGamePosition(It->GetActorLocation()));
			// A character out here (spawned or walked out) is where it is.
			return true;
		}
		FPlacement At;
		if (!Scripts.FindReference(Reference, At)) return false;
		if (Cell.IsNull() || Database.GetCellWorld(Cell) == WorldSpace)
		{
			Out = FVector(At.Position);
			return true;
		}
		if (!Database.GetCellWorld(Cell).IsNull()) return false; // another worldspace
		// Inside: a load door of that cell that comes out in this worldspace.
		for (const FFormKey& Ref : Database.GetCellReferences(Cell))
		{
			FRecordData R;
			FString Error;
			FPlacedReference Door;
			if (!Database.Read(Ref, R, Error) || !R.Count(CEData::MakeTag("XTEL")) || !CEData::DecodeReference(R, Door) || !Door.bHasTeleport) continue;
			const FFormKey OutsideCell = Database.GetReferenceCell(Door.TeleportDoor);
			if (OutsideCell.IsNull() || Database.GetCellWorld(OutsideCell) != WorldSpace) continue;
			Out = FVector(Door.TeleportPlacement.Position);
			return true;
		}
		return false;
	}
}

const TArray<FCEMapMarker>& CEMapMarkers::ForWorld(const FCEGameData& Data, const FFormKey& World)
{
	FScopeLock Lock(&MarkersLock);
	if (const TUniquePtr<TArray<FCEMapMarker>>* Found = MarkersByWorld.Find(World)) return **Found;
	TArray<FCEMapMarker>& Out = *MarkersByWorld.Add(World, MakeUnique<TArray<FCEMapMarker>>());
	const double Start = FPlatformTime::Seconds();
	const FFormDatabase& Database = Data.GetDatabase();
	using CEData::MakeTag;
	const FFormKey Cell = Database.GetWorldPersistentCell(World);
	int32 Read = 0;
	for (const FFormKey& Ref : Cell.IsNull() ? TConstArrayView<FFormKey>() : Database.GetCellReferences(Cell))
	{
		FRecordData R;
		FString Error;
		++Read;
		if (!Database.Read(Ref, R, Error) || R.Type != MakeTag("REFR") || !R.Count(MakeTag("XMRK"))) continue;
		FCEMapMarker& M = Out.AddDefaulted_GetRef();
		M.Reference = Ref;
		FVector3f P = FVector3f::ZeroVector;
		R.Read(MakeTag("DATA"), 0, P.X);
		R.Read(MakeTag("DATA"), 4, P.Y);
		R.Read(MakeTag("DATA"), 8, P.Z);
		M.Position = FVector(P);
		R.Read(MakeTag("FNAM"), 0, M.Flags);
		R.Read(MakeTag("TNAM"), 0, M.Type);
		R.Read(MakeTag("XRDS"), 0, M.Radius);
		M.Name = Data.GetText(R, MakeTag("FULL"));
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Map: %d markers in %s (%d persistent references read, %.0f ms)"), Out.Num(), *World.ToString(), Read,
		(FPlatformTime::Seconds() - Start) * 1000.0);
	return Out;
}

FString CEMapMarkers::ClassFor(uint16 Type)
{
	// TNAM's order (xEdit's FO4 map marker types; checked against Sanctuary, Vault 111, Red Rocket, Concord, Abernathy).
	static const TCHAR* const Names[] = {
		TEXT("Cave"), TEXT("City"), TEXT("DiamondCity"), TEXT("Encampment"), TEXT("Factory"), TEXT("Monument"), TEXT("Metro"),
		TEXT("MilitaryBase"), TEXT("Landmark"), TEXT("Office"), TEXT("TownRuins"), TEXT("UrbanRuins"), TEXT("SancHills"), TEXT("Settlement"),
		TEXT("Sewer"), TEXT("Vault"), TEXT("Airfield"), TEXT("BunkerHill"), TEXT("Camper"), TEXT("Car"), TEXT("Church"), TEXT("CountryClub"),
		TEXT("CustomHouse"), TEXT("DriveIn"), TEXT("ElevatedHighway"), TEXT("FaneuilHall"), TEXT("Farm"), TEXT("FillingStation"), TEXT("Forested"),
		TEXT("Goodneighbor"), TEXT("Graveyard"), TEXT("Hospital"), TEXT("IndustrialDome"), TEXT("IndustrialStacks"), TEXT("Institute"),
		TEXT("IrishPride"), TEXT("Junkyard"), TEXT("Observatory"), TEXT("Pier"), TEXT("PondLake"), TEXT("Quarry"), TEXT("RadioactiveArea"),
		TEXT("RadioTower"), TEXT("Salem"), TEXT("School"), TEXT("Shipwreck"), TEXT("Submarine"), TEXT("SwanPond"), TEXT("SynthHead"), TEXT("Town"),
		TEXT("BoS"), TEXT("Brownstone"), TEXT("Bunker"), TEXT("Castle"), TEXT("Skyscraper"), TEXT("Libertalia"), TEXT("LowRise"), TEXT("Minutemen"),
		TEXT("PoliceStation"), TEXT("Prydwen"), TEXT("RailroadFaction"), TEXT("Railroad"), TEXT("Satellite"), TEXT("Sentinel"), TEXT("USSConstitution"),
		TEXT("Mechanist"), TEXT("RaiderSettlement"), TEXT("VassalSettlement"), TEXT("PotentialVassalSettlement"),
	};
	return Type < UE_ARRAY_COUNT(Names) ? FString(Names[Type]) + TEXT("Marker") : FString(TEXT("POIMarker"));
}

void ACEGameMode::TickMapMarkers()
{
	// Each second: markers near a player are found ("Discovered", the sound, experience), those in sight range shown.
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now < NextMarkerCheck || !Exterior || !CVarDiscover.GetValueOnGameThread()) return;
	NextMarkerCheck = Now + 1.0;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	if (!Scripts || !Data) return;
	const TArray<FCEMapMarker>& Markers = CEMapMarkers::ForWorld(*Data, Exterior->GetWorldSpace());
	const float Reveal = Scripts->GetGameSettingFloat(TEXT("iMapMarkerRevealDistance"), 1000.f);
	const float Experience = Scripts->GetGameSettingFloat(TEXT("iXPRewardDiscoverMapMarker"), 0.f);
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
		ACECharacter* Body = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
		if (!Body) continue;
		const FVector At(CEWorld::ToGamePosition(Body->GetActorLocation()));
		for (const FCEMapMarker& M : Markers)
		{
			const double Distance = FVector::Dist2D(At, M.Position);
			const float Find = M.Radius > 0.f ? M.Radius : 1000.f;
			if (Distance <= Find && !Scripts->IsMapMarkerDiscovered(M.Reference))
			{
				Scripts->RevealMapMarker(M.Reference, true);
				UE_LOG(LogCommonwealth, Log, TEXT("Map: %s discovers %s (%s)"), *PC->GetName(), *M.Name, *M.Reference.ToString());
				for (FConstPlayerControllerIterator All = GetWorld()->GetPlayerControllerIterator(); All; ++All)
				{
					if (ACEPlayerController* Each = Cast<ACEPlayerController>(All->Get())) Each->ClientLocationDiscovered(M.Name);
				}
				if (Experience > 0.f) Body->AwardXP(Experience);
			}
			else if (Distance <= Reveal && !Scripts->IsMapMarkerShown(M.Reference))
			{
				Scripts->RevealMapMarker(M.Reference, false);
			}
		}
	}
}

void ACEPlayerController::ServerRequestMapPins_Implementation()
{
	TArray<FCEMapPin> Pins;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = GameDataOf(*this);
	const ACEExteriorActor* Exterior = nullptr;
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It && !Exterior; ++It) Exterior = *It;
	if (Scripts && Data && Exterior)
	{
		const FFormKey World = Exterior->GetWorldSpace();
		const bool bAll = CVarShowAll.GetValueOnGameThread();
		for (const FCEMapMarker& M : CEMapMarkers::ForWorld(*Data, World))
		{
			const bool bFound = Scripts->IsMapMarkerDiscovered(M.Reference);
			// Shown: found, seen, put on the map by a script, or marked visible from the start.
			if (!bAll && !bFound && !Scripts->IsMapMarkerShown(M.Reference) && !(M.Flags & 0x1)) continue;
			FCEMapPin& Pin = Pins.AddDefaulted_GetRef();
			Pin.X = float(M.Position.X);
			Pin.Y = float(M.Position.Y);
			Pin.Class = CEMapMarkers::ClassFor(M.Type);
			Pin.Name = M.Name;
			Pin.State = bFound ? 1 : 0;
		}
		// Quest targets: where the shown, unfinished objectives point (the way in, for one inside).
		if (FCEQuests* Quests = Scripts->GetQuests())
		{
			for (const TTuple<FFormKey, int32, uint8>& Shown : Quests->GetShownObjectives())
			{
				if (Shown.Get<2>() & (uint8(FCEQuests::EObjective::Completed) | uint8(FCEQuests::EObjective::Failed))) continue;
				for (const FFormKey& Target : Scripts->GetObjectiveTargets(Shown.Get<0>(), Shown.Get<1>()))
				{
					FVector Where;
					if (!WhereInWorld(GetWorld(), *Data, *Scripts, Target, World, Where)) continue;
					FCEMapPin& Pin = Pins.AddDefaulted_GetRef();
					Pin.X = float(Where.X);
					Pin.Y = float(Where.Y);
					Pin.Class = TEXT("QuestMarker");
					Pin.Name = Data->GetDisplayName(Shown.Get<0>());
					Pin.State = 2;
				}
			}
		}
	}
	ClientMapPins(Pins);
}

void ACEPlayerController::ClientMapPins_Implementation(const TArray<FCEMapPin>& Pins)
{
	MapPins = Pins;
	if (FrontEnd) FrontEnd->OnMapPins();
}

void ACEPlayerController::ClientLocationDiscovered_Implementation(const FString& Name)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FString Said = Scripts ? Scripts->GetGameSettingString(TEXT("sDiscoveredText")) : FString();
	if (Said.IsEmpty()) Said = TEXT("Discovered");
	const FString Text = Said.Contains(TEXT("%s")) ? Said.Replace(TEXT("%s"), *Name) : FString::Printf(TEXT("%s: %s"), *Said.TrimChar(TEXT(':')), *Name);
	UE_LOG(LogCommonwealth, Log, TEXT("Notification: %s"), *Text);
	if (Hud) Hud->PushMessage(Text);
	if (UCEAudioSubsystem* Audio = GetWorld()->GetSubsystem<UCEAudioSubsystem>()) Audio->PlayEditorId(TEXT("UIDiscoverLocation"));
}
