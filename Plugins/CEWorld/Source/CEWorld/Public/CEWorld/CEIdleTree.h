// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/ActorRecords.h"

class FFormDatabase;

/**
 * The game's idle trees: each action (AACT: ActionIdle, ActionInteractionEnter...) and each parent idle has its idles
 * as children, in the order their previous-sibling links give. Performing an action picks the first child whose
 * conditions hold, going down into parents. Mods add animations by adding idles to these trees.
 */
class CEWORLD_API FCEIdleTree
{
public:
	/** Every IDLE in the data. */
	void Build(const FFormDatabase& Database);
	/** For building by hand (tests): add idles, then Finish to order the siblings. */
	void Add(const FFormKey& Key, const FIdleInfo& Idle);
	void Finish();

	struct FPick
	{
		FFormKey Idle;
		const FIdleInfo* Info = nullptr;
		/** The graph event to send: the idle's own, else its nearest parent's. */
		FString Event;
	};
	/**
	 * The idle an action (or parent idle) Root leads to: its children in order, the first that Passes (its conditions)
	 * wins; a parent (or an idle with children but no event) is gone into, and passed over if nothing under it passes.
	 */
	bool Pick(const FFormKey& Root, TFunctionRef<bool(const FIdleInfo&)> Passes, FPick& Out) const;

	const FIdleInfo* Find(const FFormKey& Idle) const { return Idles.Find(Idle); }
	const TArray<FFormKey>* GetChildren(const FFormKey& Parent) const { return Children.Find(Parent); }
	int32 Num() const { return Idles.Num(); }

private:
	bool PickUnder(const FFormKey& Root, TFunctionRef<bool(const FIdleInfo&)> Passes, const FString& Inherited, int32 Depth, FPick& Out) const;
	TMap<FFormKey, FIdleInfo> Idles;
	TMap<FFormKey, TArray<FFormKey>> Children;
};
