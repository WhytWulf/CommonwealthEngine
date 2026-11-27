// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEWorld/CECellActor.h"
#include "CEDestruction.generated.h"

class ACECharacter;
struct FDestructionInfo;

/**
 * Breakable placed objects, by their bases' destruction data (DEST): cars, gas canisters, the game's oil and gas traps,
 * anything a mod gives it. The server keeps each one's damage and stage (saved with the scripts' state). Shots, blows,
 * blasts and fire wear it down; each stage it reaches may set off its explosion, change its model (a car's hulk),
 * disable it (blown apart), mark it destroyed, and start it hurting itself (burning down to the blast). Scripts hear
 * OnDestructionStageChanged and can DamageObject / ClearDestruction. Every machine draws the stage's model.
 */
UCLASS()
class COMMONWEALTHENGINE_API UCEDestructionSystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	static UCEDestructionSystem* Get(const UObject* WorldContext);

	// ---- server
	/** Damage to a placed object (bExternal: from outside; false: its own burning). False if it isn't breakable. */
	bool Damage(const FFormKey& Reference, float Amount, ACECharacter* Source, bool bExternal = true);
	/** A shot or blow that struck the world: the object it struck, if it's breakable. */
	bool DamageAt(const FHitResult& Hit, float Amount, ACECharacter* Source);
	/** A blast: full damage within Inner cm, none past Outer (nothing solid in the way). */
	void DamageInRadius(const FVector& At, float Inner, float Outer, float Amount, ACECharacter* Source);
	/** Back to whole (ClearDestruction). */
	void Clear(const FFormKey& Reference);
	/** Whether the base has destruction data. */
	bool IsBreakable(const FFormKey& Base);

	// ---- every machine
	/** Draws a reference as its stage has it: Model (empty: its own), hidden, or restored. */
	void ShowStage(const FFormKey& Reference, const FString& Model, bool bHidden, bool bRestore);

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;

private:
	TMap<FFormKey, TSharedPtr<FDestructionInfo>> Bases;
	const FDestructionInfo* InfoOf(const FFormKey& Base);
	bool Find(const FFormKey& Reference, ACECellActor*& OutCell, ACECellActor::FPlacedObject& OutPlaced) const;
	/** The model and hiding a stage leaves (the last model of the stages up to it; hidden if any disabled it). */
	void LookOf(const FDestructionInfo& Info, int32 Stage, FString& OutModel, bool& bOutHidden) const;
	void Broadcast(const FFormKey& Reference, const FString& Model, bool bHidden, bool bRestore);

	/** Objects hurting themselves (a stage's self damage): health a second, and whom it's blamed on. */
	struct FSelfDamage { float PerSecond = 0.f; TWeakObjectPtr<ACECharacter> Source; };
	TMap<FFormKey, FSelfDamage> SelfDamage;
	double NextSelfTick = 0.0;
	/** Breakable objects per loaded cell (for blasts and fires), found once. */
	TMap<TWeakObjectPtr<ACECellActor>, TArray<ACECellActor::FPlacedObject>> Breakables;
	const TArray<ACECellActor::FPlacedObject>& BreakablesOf(ACECellActor& Cell);
	/** Cells whose damaged objects have been drawn as they are; and, on clients, the stages the server sent. */
	TSet<TWeakObjectPtr<ACECellActor>> Drawn;
	struct FShown { FString Model; bool bHidden = false; };
	TMap<FFormKey, FShown> Shown;
	double NextDrawCheck = 0.0;
};
