// SPDX-License-Identifier: MIT
#include "CEHazards.h"
#include "CECharacter.h"
#include "CEGameState.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEScriptSubsystem.h"

static TAutoConsoleVariable<bool> CVarHazards(TEXT("ce.Hazards"), true, TEXT("Placed hazards (radiation, lingering fire) cast their spells on those in reach."));
static TAutoConsoleVariable<int32> CVarHazardLog(TEXT("ce.Hazards.Log"), 0, TEXT("Log hazard hits (1) and each check (2)."));

UCEHazardSystem* UCEHazardSystem::Get(const UObject* WorldContext)
{
	const UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UCEHazardSystem>() : nullptr;
}

TStatId UCEHazardSystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UCEHazardSystem, STATGROUP_Tickables);
}

const FHazardInfo* UCEHazardSystem::Info(const FFormKey& Base)
{
	if (const TOptional<FHazardInfo>* Known = Infos.Find(Base)) return Known->GetPtrOrNull();
	TOptional<FHazardInfo>& Slot = Infos.Add(Base);
	UCEWorldSubsystem* WorldData = GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = WorldData && WorldData->IsGameDataReady() ? WorldData->GetGameData(Error) : nullptr;
	FRecordData Record;
	FHazardInfo Hazard;
	if (Data && Data->GetDatabase().Read(Base, Record, Error) && CEData::DecodeHazard(Record, Hazard)) Slot = Hazard;
	return Slot.GetPtrOrNull();
}

float UCEHazardSystem::Strength(const FHazardInfo& Hazard, float Scale, double Distance)
{
	const double Radius = FHazardInfo::FeetToCm(Hazard.Radius) * FMath::Max(Scale, 0.01f);
	if (Radius <= 0.0 || Distance > Radius) return 0.f;
	if (!(Hazard.Flags & FHazardInfo::Tapers)) return 1.f;
	// Full within the taper's own radius, then down to nothing at the edge (by the weight, along the curve).
	const double Full = FMath::Clamp(FHazardInfo::FeetToCm(Hazard.TaperFullRadius) * Scale, 0.0, Radius * 0.99);
	if (Distance <= Full) return 1.f;
	const double Out = (Distance - Full) / (Radius - Full);
	return float(FMath::Clamp(1.0 - FMath::Clamp(double(Hazard.TaperWeight), 0.0, 1.0) * FMath::Pow(Out, FMath::Max(double(Hazard.TaperCurve), 0.01)), 0.0, 1.0));
}

void UCEHazardSystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client || !CVarHazards.GetValueOnGameThread()) return;
	const double Now = World->GetTimeSeconds();
	if (Now < NextScan) return;
	NextScan = Now + 0.1;
	UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	TArray<ACECharacter*> Bodies;
	for (TActorIterator<ACECharacter> It(World); It; ++It)
	{
		if (!It->IsDead()) Bodies.Add(*It);
	}
	if (Bodies.IsEmpty()) return;
	const int32 Log = CVarHazardLog.GetValueOnGameThread();
	for (TActorIterator<ACECellActor> Cell(World); Cell; ++Cell)
	{
		for (const ACECellActor::FCellHazard& H : Cell->GetHazards())
		{
			const FHazardInfo* Hazard = Info(H.Base);
			if (!Hazard || Hazard->Spell.IsNull() || Hazard->Radius <= 0.f) continue;
			const double Reach = FHazardInfo::FeetToCm(Hazard->Radius) * FMath::Max(H.Scale, 0.01f);
			bool bChecked = false, bDisabled = false;
			for (ACECharacter* Body : Bodies)
			{
				if ((Hazard->Flags & FHazardInfo::PlayerOnly) && Body->IsNpc()) continue;
				// Measured to the nearest point of the body (its capsule).
				const UCapsuleComponent* Capsule = Body->GetCapsuleComponent();
				const double Half = Capsule->GetScaledCapsuleHalfHeight() - Capsule->GetScaledCapsuleRadius();
				const FVector Middle = Body->GetActorLocation();
				const FVector Nearest = FMath::ClosestPointOnSegment(H.Location, Middle - FVector(0, 0, Half), Middle + FVector(0, 0, Half));
				const double Distance = FMath::Max(0.0, FVector::Dist(H.Location, Nearest) - Capsule->GetScaledCapsuleRadius());
				if (Distance > Reach) continue;
				// (Disabled hazards, a script's to switch: asked once per pass, and only when someone's in reach.)
				if (!bChecked) { bChecked = true; bDisabled = Scripts->IsDisabled(H.Reference); }
				if (bDisabled) break;
				const TPair<FFormKey, TWeakObjectPtr<ACECharacter>> Key(H.Reference, Body);
				if (const double* Next = NextHit.Find(Key); Next && Now < *Next) continue;
				const float Scale = Strength(*Hazard, H.Scale, Distance);
				NextHit.Add(Key, Now + FMath::Max(double(Hazard->TargetInterval), 0.1));
				if (Scale <= 0.01f) continue;
				const int32 Applied = Scripts->CastSpell(Hazard->Spell, H.Reference, Body->GetScriptReference(), Scale);
				if (Log) UE_LOG(LogCEWorld, Log, TEXT("Hazards: %s (%s) on %s at %.0f of %.0f cm: strength %.2f, %d effects"),
					*H.Reference.ToString(), *Hazard->EditorId, *Body->GetScriptReference().ToString(), Distance, Reach, Scale, Applied);
			}
		}
	}
	// Pairs for bodies gone or long out of reach.
	if (Now >= NextPrune)
	{
		NextPrune = Now + 10.0;
		for (auto It = NextHit.CreateIterator(); It; ++It)
		{
			if (!It->Key.Value.IsValid() || Now - It->Value > 30.0) It.RemoveCurrent();
		}
	}
}

bool CEWaterUse::DrinkableAlong(const UWorld* World, const FVector& Start, const FVector& Direction, double Reach, const AActor* Ignore, FDrinkable& Out)
{
	if (!World) return false;
	bool bFound = false;
	Out = FDrinkable();
	Out.Distance = Reach;
	for (TActorIterator<ACECellActor> Cell(World); Cell; ++Cell)
	{
		double Along = 0.0;
		const FWaterType* Type = nullptr;
		FFormKey Base;
		if (Cell->WaterAlong(Start, Direction, Out.Distance, Along, Type, &Base) && Type && !Type->ConsumeSpell.IsNull())
		{
			Out.Distance = Along;
			Out.ConsumeSpell = Type->ConsumeSpell;
			Out.Base = Base;
			bFound = true;
		}
	}
	if (!bFound) return false;
	// Nothing solid before it (water shapes don't collide).
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEDrinkable), false, Ignore);
	return !World->LineTraceSingleByChannel(Hit, Start, Start + Direction * Out.Distance, ECC_Visibility, Params);
}

void CEWaterUse::Drink(ACECharacter& Who, const FDrinkable& Water)
{
	UWorld* World = Who.GetWorld();
	UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts || Water.ConsumeSpell.IsNull()) return;
	const int32 Applied = Scripts->CastSpell(Water.ConsumeSpell, Who.GetScriptReference(), Who.GetScriptReference());
	UE_LOG(LogCEWorld, Log, TEXT("Drink: %s drinks (%s, %d effects)"), *Who.GetScriptReference().ToString(), *Water.ConsumeSpell.ToString(), Applied);
	// The sound: NPCHumanDrinkSwimming (our pick by its name; what the game plays for water isn't known here).
	if (ACEGameState* State = World->GetGameState<ACEGameState>())
	{
		const FVector At = Who.GetActorLocation();
		State->PlaySoundForAll(FFormKey(FName(TEXT("Fallout4.esm")), 0x22B69F), &At, &Who);
	}
}
