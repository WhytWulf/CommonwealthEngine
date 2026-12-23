// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/Packages.h"

/**
 * Runs an AI package's procedure tree (its template's, as the data has it): which procedure an actor should be doing
 * now. Sequences run their children in turn, selectors the first whose conditions hold, simultaneous / stacked
 * branches their main child (head tracking alongside isn't a separate activity; nor is guarding an area while another
 * child runs: GetBackground). A child whose conditions fail is passed over. The actor reports when a procedure finishes (arrived, sat down for good...); some never do (sandbox).
 */
class CEWORLD_API FCEPackageRunner
{
public:
	using FConditionCheck = TFunctionRef<bool(TConstArrayView<FCondition>)>;

	/** Starts (or restarts) the package, moving to its first procedure. */
	void Start(const FPackageInfo& Package, FConditionCheck Check);
	void Reset() { Package = nullptr; Stack.Reset(); Current = INDEX_NONE; Background = INDEX_NONE; }
	/** The procedure to do now (a branch of the package's Tree), INDEX_NONE once the package is complete. */
	int32 GetCurrent() const { return Current; }
	const FPackageBranch* GetCurrentProcedure() const;
	/** A Guard / GuardArea procedure running alongside the current one (a simultaneous branch's other child: Codsworth's
	 *  ForceGreetPatrolGuardArea guards the area while it walks up and greets), INDEX_NONE if none. */
	int32 GetBackground() const { return Background; }
	/** The child the outermost stacked branch now runs (tree index), INDEX_NONE if none is running. Stacked branches
	 *  are looked at again as things change (the player comes near): GetStackedChoice of a fresh start tells. */
	int32 GetStackedChoice() const;
	/** What each stacked branch on the way down runs, outermost first (FollowPlayer's stacked branch inside a stacked
	 *  branch: sandboxing while the player loiters, following once they move on). */
	TArray<int32> GetStackedChoices() const;
	bool HasStacked() const;
	const FPackageInfo* GetPackage() const { return Package; }
	bool IsComplete() const { return Package && Current == INDEX_NONE; }
	/** The current procedure finished: on to the next one the tree gives. */
	void Complete(FConditionCheck Check);

private:
	const FPackageInfo* Package = nullptr;
	/** Children of each branch (tree indices), built from the depth-first layout and the branch counts. */
	TArray<TArray<int32>> Children;
	struct FFrame { int32 Node; int32 NextChild; bool bRanAny = false; int32 Deferred = INDEX_NONE; int32 Chosen = INDEX_NONE; };
	TArray<FFrame> Stack;
	int32 Current = INDEX_NONE;
	int32 Background = INDEX_NONE;
	/** The simultaneous branch Background belongs to (it ends when that branch does). */
	int32 BackgroundOwner = INDEX_NONE;

	int32 BuildChildren(int32 Node);
	/** Descends from the top of the stack to the next procedure to run; INDEX_NONE if the tree is done. */
	void Descend(FConditionCheck Check);
	bool IsMainProcedure(int32 Node) const;
	bool IsGuardProcedure(int32 Node) const;
};
