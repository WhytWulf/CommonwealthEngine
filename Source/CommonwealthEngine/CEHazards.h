// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEData/ItemRecords.h"
#include "CEHazards.generated.h"

class ACECharacter;

/**
 * Placed hazards (CEHazards.cpp): radiation round glowing barrels, craters and spills, lingering fires (PHZD references
 * of HAZD forms, listed by their cells). The server casts a hazard's spell on everyone within its radius (the
 * reference's scale grows it; radii are in feet), again each target interval, weaker towards the edge where the
 * hazard tapers; player-only hazards spare everyone else. A hazard a script disabled does nothing.
 */
UCLASS()
class COMMONWEALTHENGINE_API UCEHazardSystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	static UCEHazardSystem* Get(const UObject* WorldContext);
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	/** Strength (0..1) of a hazard at Distance cm from its middle (0 outside it). */
	static float Strength(const FHazardInfo& Hazard, float Scale, double Distance);
private:
	const FHazardInfo* Info(const FFormKey& Base);
	TMap<FFormKey, TOptional<FHazardInfo>> Infos;
	/** When each (hazard, character) pair is next hit. */
	TMap<TPair<FFormKey, TWeakObjectPtr<ACECharacter>>, double> NextHit;
	double NextScan = 0.0;
	double NextPrune = 0.0;
};

/** Water to drink (CEHazards.cpp): what the player looks at, and drinking it. */
namespace CEWaterUse
{
	struct FDrinkable
	{
		double Distance = 0.0;
		/** The water type's drinking spell (WATR XNAM). */
		FFormKey ConsumeSpell;
		/** The water activator it is, when placed water (its ATTX names drinking it). */
		FFormKey Base;
	};
	/** The first water along the ray within Reach cm, if nothing solid comes first; only water one can drink. */
	COMMONWEALTHENGINE_API bool DrinkableAlong(const UWorld* World, const FVector& Start, const FVector& Direction, double Reach, const AActor* Ignore, FDrinkable& Out);
	/** Server: Who drinks (the water's spell on them, the sound of it). */
	COMMONWEALTHENGINE_API void Drink(ACECharacter& Who, const FDrinkable& Water);
}
