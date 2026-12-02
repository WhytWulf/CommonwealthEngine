// SPDX-License-Identifier: MIT
#include "CELeveling.h"
#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CEGameState.h"
#include "CESettings.h"
#include "CEData/ActorRecords.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "EngineUtils.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<int32> CVarLevelOverride(TEXT("ce.Level.Override"), 0, TEXT("Above 0: the players' level the world scales to, whatever theirs (testing)."));

	float Gmst(const UWorld* World, const TCHAR* Name, float Default)
	{
		const UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		return Scripts ? Scripts->GetGameSettingFloat(Name, Default) : Default;
	}

	FFormKey ReadZone(const FCEGameData& Data, const FFormKey& Form)
	{
		FRecordData R;
		FString Error;
		uint32 Id = 0;
		if (Form.IsNull() || !Data.GetDatabase().Read(Form, R, Error) || !R.Read(CEData::MakeTag("XEZN"), 0, Id) || !Id) return FFormKey();
		return R.ResolveFormId(Id);
	}
}

int32 FCELeveling::PlayersLevel(const UWorld* World)
{
	if (const int32 Forced = CVarLevelOverride.GetValueOnGameThread(); Forced > 0) return Forced;
	int32 Host = 0, Highest = 1, Sum = 0, Count = 0;
	for (TActorIterator<ACECharacter> It(const_cast<UWorld*>(World)); It; ++It)
	{
		if (It->IsNpc()) continue;
		const int32 Level = FMath::Max(1, It->GetProgression().Level);
		// The host's: the one its own machine controls.
		if (It->IsLocallyControlled() && !Host) Host = Level;
		Highest = FMath::Max(Highest, Level);
		Sum += Level;
		++Count;
	}
	switch (FCEGameModifiers::Of(World).LevelsFrom)
	{
	case 1: return Highest;
	case 2: return Count ? FMath::Max(1, FMath::RoundToInt(float(Sum) / Count)) : 1;
	default: return Host ? Host : Highest; // (a dedicated server has no host player: the highest)
	}
}

FFormKey FCELeveling::ZoneOf(const FCEGameData& Data, const FFormKey& Reference, const FFormKey& Cell)
{
	const FFormKey Own = ReadZone(Data, Reference);
	return Own.IsNull() ? ReadZone(Data, Cell) : Own;
}

int32 FCELeveling::ZoneLevel(const FCEGameData& Data, const FFormKey& Zone, const UWorld* World)
{
	const int32 Players = PlayersLevel(World);
	FEncounterZoneInfo Info;
	FRecordData R;
	FString Error;
	if (Zone.IsNull() || !Data.GetDatabase().Read(Zone, R, Error) || !CEData::DecodeEncounterZone(R, Info)) return Players;
	const ACEGameState* State = World ? World->GetGameState<ACEGameState>() : nullptr;
	const float Hour = State ? State->GetGameHour() : 0.f;
	const float ResetHours = Gmst(World, TEXT("iHoursToRespawnCell"), 168.f);
	FZone* Have = Zones.Find(Zone);
	// A new visit to a zone that follows the players (an hour since it was last used), or one left long enough to reset.
	const bool bFollow = FCEGameModifiers::Of(World).bZoneLevelsFollow;
	if (Have && (bFollow ? Hour - Have->LastHour > 1.f : !Info.NeverResets() && Hour - Have->LastHour > ResetHours)) Have = nullptr;
	if (!Have)
	{
		int32 Level = Players;
		if (Info.MinLevel > 0 && Level < Info.MinLevel && !Info.MatchesPlayerBelowMin()) Level = Info.MinLevel;
		if (Info.MaxLevel > 0) Level = FMath::Min(Level, Info.MaxLevel);
		Have = &Zones.Add(Zone, { FMath::Max(1, Level), Hour });
		UE_LOG(LogCommonwealth, Log, TEXT("Leveling: zone %s %s at level %d (players %d, range %d-%d)"), *R.GetString(CEData::MakeTag("EDID")),
			bFollow ? TEXT("follows the players") : TEXT("locked"), Have->Level, Players, Info.MinLevel, Info.MaxLevel);
	}
	Have->LastHour = Hour;
	return Have->Level;
}

int32 FCELeveling::ListLevel(const FCEGameData& Data, const FFormKey& Reference, int32 ZoneLevel, const UWorld* World)
{
	FRecordData R;
	FString Error;
	int32 Modifier = -1;
	if (!Reference.IsNull() && Data.GetDatabase().Read(Reference, R, Error)) R.Read(CEData::MakeTag("XLCM"), 0, Modifier);
	static const TCHAR* Names[] = { TEXT("fLeveledActorMultEasy"), TEXT("fLeveledActorMultMedium"), TEXT("fLeveledActorMultHard"), TEXT("fLeveledActorMultVeryHard") };
	static const float Defaults[] = { 0.4f, 0.7f, 1.f, 1.25f };
	const float Mult = Modifier >= 0 && Modifier < 4 ? Gmst(World, Names[Modifier], Defaults[Modifier]) : 1.f;
	return FMath::Max(1, FMath::RoundToInt(ZoneLevel * Mult));
}

int32 FCELeveling::ActorLevel(const FCEGameData& Data, const FFormKey& Base, uint32 Seed, int32 ListLevel, int32 ZoneLevel)
{
	FRecordData R;
	FString Error;
	// ACBS: flags, XP offset, level (a thousandth multiple of the player's when flag 0x80), calc min, calc max.
	if (!Data.GetDatabase().Read(CEWorld::ResolveNpc(Data, Base, 0x2 /* stats */, Seed, ListLevel), R, Error)) return 1;
	const uint32 Acbs = CEData::MakeTag("ACBS");
	uint32 Flags = 0;
	int16 Level = 1, Min = 0, Max = 0;
	R.Read(Acbs, 0, Flags);
	R.Read(Acbs, 6, Level);
	R.Read(Acbs, 8, Min);
	R.Read(Acbs, 10, Max);
	if (!(Flags & 0x80)) return FMath::Max<int32>(1, Level);
	int32 Out = FMath::RoundToInt(ZoneLevel * Level / 1000.f);
	Out = FMath::Max<int32>(Out, FMath::Max<int16>(1, Min));
	if (Max > 0) Out = FMath::Min<int32>(Out, Max);
	return FMath::Max(1, Out);
}
