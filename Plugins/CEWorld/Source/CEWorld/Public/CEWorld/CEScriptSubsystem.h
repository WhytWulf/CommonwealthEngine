// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "CEData/FormKey.h"
#include "CEScript/ScriptVM.h" // TUniquePtr<FScriptVM> needs the full type where UHT generates code
#include "CEScriptSubsystem.generated.h"

struct FScriptPropertyValue;
class ACECellActor;

/**
 * Runs the game's Papyrus scripts in the world (server side): attaches the scripts placed references and their base
 * objects carry (VMAD) as their cells load, with the property values set in the plugins, and sends them the game's
 * events (OnInit, OnLoad, OnUnload, OnActivate). Script objects outlive their cells, as in the game: a reference keeps
 * its scripts' variables and state when its cell unloads and loads again.
 */
UCLASS()
class CEWORLD_API UCEScriptSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()
public:
	UCEScriptSubsystem();
	virtual ~UCEScriptSubsystem() override;

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(UCEScriptSubsystem, STATGROUP_Tickables); }
	virtual bool DoesSupportWorldType(const EWorldType::Type Type) const override { return Type == EWorldType::Game || Type == EWorldType::PIE; }

	/** A cell finished loading / is unloading: binds its references' scripts and sends OnLoad / OnUnload. */
	void OnCellLoaded(ACECellActor* Cell);
	void OnCellUnloaded(ACECellActor* Cell);

	/** Whether a reference has scripts attached (so activating it means something even without moving parts). */
	bool HasScripts(const FFormKey& Reference) const;
	/** BlockActivation: the reference's default activation (doors opening, travel) is skipped; OnActivate still runs. */
	bool IsActivationBlocked(const FFormKey& Reference) const { return Blocked.Contains(Reference); }
	/** Activated by someone (the player's reference): sends OnActivate(akActionRef). */
	void OnActivated(const FFormKey& Reference, const FFormKey& ActivatedBy);

	/** A reference's animation passed a text key / finished a sequence (from the cell's animated objects). */
	void OnAnimationEvent(const FFormKey& Reference, const FString& Event);
	void OnAnimationFinished(const FFormKey& Reference, const FString& Sequence);

	/** Plays a named animation on a reference, wherever its cell is; false if it has no such sequence. */
	bool PlayAnimationOn(const FFormKey& Reference, const FString& Name);

	/** The player's reference (PlayerRef). */
	static FFormKey PlayerReference();
	/** For tests and the console: runs scripts until idle. */
	void Flush();
	CEScript::FScriptVM* GetVM() const { return VM.Get(); }

private:
	bool EnsureVM();
	TSharedRef<CEScript::FScriptGameObject> GetObject(const FFormKey& Form);
	FName NativeClassOf(const FFormKey& Form) const;
	CEScript::FScriptValue ToValue(const FScriptPropertyValue& V, FName Type);
	void BindReference(const FFormKey& Reference);
	void RegisterGameNatives();
	ACECellActor* FindCellActor(const FFormKey& Reference) const;
	/** The default activation of a reference (doors open and close); false if it has none here. */
	bool DefaultActivate(const FFormKey& Reference);
	FFormKey FormOf(const TSharedPtr<CEScript::FScriptInstance>& Instance) const;

	TUniquePtr<CEScript::FScriptVM> VM;
	TMap<FFormKey, TSharedPtr<CEScript::FScriptGameObject>> Objects;
	TMap<uint64, FFormKey> ObjectForms;
	/** References already bound (scripts attached once; reloading the cell sends OnLoad again). */
	TSet<FFormKey> Bound;
	TMap<TObjectKey<ACECellActor>, TArray<FFormKey>> CellScripted;
	TSet<FFormKey> Blocked;
	TSet<FFormKey> Disabled;
	/** RegisterForAnimationEvent: (source, event in lower case) -> scripts to send OnAnimationEvent to. */
	TMap<TPair<FFormKey, FString>, TArray<TWeakPtr<CEScript::FScriptInstance>>> AnimationListeners;
	/** PlayAnimationAndWait: resumed by the event, or when the sequence ends without it. */
	struct FAnimationWait { FFormKey Reference; FString Event; uint64 StackId = 0; };
	TArray<FAnimationWait> AnimationWaits;
	TMap<TPair<FFormKey, FName>, CEScript::FScriptValue> AnimationVariables;

	double Clock = 0.0;
};
