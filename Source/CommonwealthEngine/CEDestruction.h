// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEWorld/CECellActor.h"
#include "CEGameState.h"
#include "CEDestruction.generated.h"

class ACECharacter;
struct FDestructionInfo;
class UPrimitiveComponent;
class UProceduralMeshComponent;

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

	/**
	 * Breakable props (Settings > Game world > Breakable props): any placed prop without destruction data whose going
	 * leaves no hole into nothing (furniture, set dressing, clutter: not architecture, landscape, doors, scripted things;
	 * ce.Destructo.*). Health from its size; half of it knocks a piece off where it was hit, all of it breaks it into
	 * pieces that fall. The server keeps the damage; ACEGameState::BrokenProps tells everyone. Not saved: a prop is whole
	 * again once no player has its cell loaded. False if it isn't breakable.
	 */
	bool DamageProp(const FFormKey& Reference, float Amount, const FVector& At, const FVector& Direction);

	// ---- every machine
	/** Draws a reference as its stage has it: Model (empty: its own), hidden, or restored. */
	void ShowStage(const FFormKey& Reference, const FString& Model, bool bHidden, bool bRestore);
	/** Server: every damaged object's look (late joiners get them through the game state). */
	void GetShownStages(TArray<TTuple<FFormKey, FString, bool>>& Out) const
	{
		for (const TPair<FFormKey, FShown>& S : Shown) Out.Add({ S.Key, S.Value.Model, S.Value.bHidden });
	}
	/** Clients: the server's damaged objects; looks changed are drawn, ones no longer on the list restored. */
	void ApplyShownStages(const TArray<TTuple<FFormKey, FString, bool>>& Stages)
	{
		TSet<FFormKey> Listed;
		for (const TTuple<FFormKey, FString, bool>& S : Stages)
		{
			Listed.Add(S.Get<0>());
			const FShown* Was = Shown.Find(S.Get<0>());
			if (!Was || Was->Model != S.Get<1>() || Was->bHidden != S.Get<2>()) ShowStage(S.Get<0>(), S.Get<1>(), S.Get<2>(), false);
		}
		TArray<FFormKey> Gone;
		for (const TPair<FFormKey, FShown>& S : Shown) if (!Listed.Contains(S.Key)) Gone.Add(S.Key);
		for (const FFormKey& K : Gone) ShowStage(K, FString(), false, true);
	}
	/** Draws the broken props as the list has them (new breaks, props whole again). */
	void ApplyProps(const TArray<FCEBrokenProp>& Props);
	/** The stage a prop is drawn at here (0: whole, or not drawn yet). */
	uint8 GetShownPropStage(const FFormKey& Reference) const
	{
		const FPropLook* Look = PropLooks.Find(Reference);
		return Look && Look->bShown ? Look->Stage : 0;
	}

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

	// Breakable props.
	bool IsPropBreakable(const ACECellActor::FPlacedObject& Object);
	float PropHealth(const ACECellActor::FPlacedObject& Object) const;
	const TArray<ACECellActor::FPlacedObject>& PropsOf(ACECellActor& Cell);
	void TickProps(double Now);
	TMap<FFormKey, bool> PropEligible;
	TMap<TWeakObjectPtr<ACECellActor>, TArray<ACECellActor::FPlacedObject>> PropsByCell;
	/** Server: damage taken by props not yet whole again. */
	TMap<FFormKey, float> PropDamage;
	struct FPropLook
	{
		uint8 Stage = 0;
		bool bShown = false;
		TWeakObjectPtr<ACECellActor> Cell;
		TArray<TWeakObjectPtr<UProceduralMeshComponent>> Pieces;
		/** When the falling pieces stop being simulated (they stay where they lie). */
		double SettleAt = 0.0;
		/** This stage's falling pieces (in the order every machine makes them), and whether they lie where the host's do. */
		TArray<TWeakObjectPtr<UProceduralMeshComponent>> Falling;
		bool bRested = false;
		/** When it was shown (the host settles its pieces early once they're all still). */
		double ShownAt = 0.0;
	};
	/** Puts this stage's falling pieces where the host's came to rest; false if they don't match. */
	bool ApplyPropRest(const FCEBrokenProp& Prop, FPropLook& Look);
public:
	/** Tests: whether a broken prop's falling pieces here lie where the host's came to rest (within Tolerance cm). */
	bool ArePropPiecesAtHostRest(const FFormKey& Reference, float Tolerance = 1.f) const;
private:
	TMap<FFormKey, FPropLook> PropLooks;
	TMap<FFormKey, int32> PropIndex;
	TArray<FCEBrokenProp> PropList;
	bool ShowProp(const FCEBrokenProp& Prop, FPropLook& Look);
	void ClearPropLook(const FFormKey& Reference, FPropLook& Look, bool bRestore);
	double NextPropCheck = 0.0;
};
