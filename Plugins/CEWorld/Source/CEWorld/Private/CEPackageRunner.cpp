// SPDX-License-Identifier: MIT
#include "CEWorld/CEPackageRunner.h"

int32 FCEPackageRunner::BuildChildren(int32 Node)
{
	// Returns the index after Node's subtree.
	const FPackageBranch& B = Package->Tree[Node];
	int32 Next = Node + 1;
	if (B.IsProcedure()) return Next;
	for (int32 c = 0; c < B.ChildCount && Next < Package->Tree.Num(); ++c)
	{
		Children[Node].Add(Next);
		Next = BuildChildren(Next);
	}
	return Next;
}

const FPackageBranch* FCEPackageRunner::GetCurrentProcedure() const
{
	return Package && Package->Tree.IsValidIndex(Current) ? &Package->Tree[Current] : nullptr;
}

bool FCEPackageRunner::IsMainProcedure(int32 Node) const
{
	const FPackageBranch& B = Package->Tree[Node];
	return !B.IsProcedure() || !(B.Procedure == TEXT("Headtrack") || B.Procedure == TEXT("KeepAnEyeOn"));
}

int32 FCEPackageRunner::GetStackedChoice() const
{
	if (!Package) return INDEX_NONE;
	for (const FFrame& F : Stack)
	{
		if (Package->Tree[F.Node].Type == TEXT("Stacked")) return F.Chosen;
	}
	return INDEX_NONE;
}

TArray<int32> FCEPackageRunner::GetStackedChoices() const
{
	TArray<int32> Out;
	if (!Package) return Out;
	for (const FFrame& F : Stack)
	{
		const FString& Type = Package->Tree[F.Node].Type;
		// (Not past a sequence: a fresh look always starts one again at its first step.)
		if (Type == TEXT("Sequence")) break;
		if (Type == TEXT("Stacked")) Out.Add(F.Chosen);
	}
	return Out;
}

bool FCEPackageRunner::HasStacked() const
{
	return Package && Package->Tree.ContainsByPredicate([](const FPackageBranch& B) { return B.Type == TEXT("Stacked"); });
}

bool FCEPackageRunner::IsGuardProcedure(int32 Node) const
{
	const FPackageBranch& B = Package->Tree[Node];
	return B.IsProcedure() && (B.Procedure == TEXT("GuardArea") || B.Procedure == TEXT("Guard"));
}

void FCEPackageRunner::Start(const FPackageInfo& InPackage, FConditionCheck Check)
{
	Package = &InPackage;
	Background = BackgroundOwner = INDEX_NONE;
	Children.Reset();
	Children.SetNum(Package->Tree.Num());
	Stack.Reset();
	Current = INDEX_NONE;
	if (Package->Tree.IsEmpty()) return;
	BuildChildren(0);
	if (!Check(Package->Tree[0].Conditions)) return;
	if (Package->Tree[0].IsProcedure()) { Current = 0; return; }
	Stack.Add({ 0, 0, false });
	Descend(Check);
}

void FCEPackageRunner::Descend(FConditionCheck Check)
{
	Current = INDEX_NONE;
	while (Stack.Num())
	{
		FFrame& Top = Stack.Last();
		const FPackageBranch& B = Package->Tree[Top.Node];
		const TArray<int32>& Kids = Children[Top.Node];
		const bool bSequence = B.Type == TEXT("Sequence");
		// A simultaneous branch whose only runnable child was a guard held back for a sibling: the guard, then.
		if (!bSequence && Top.NextChild >= Kids.Num() && Top.Deferred != INDEX_NONE)
		{
			const int32 Guard = Top.Deferred;
			Top.Deferred = INDEX_NONE;
			Top.NextChild = -1;
			Top.Chosen = Guard;
			for (FFrame& F : Stack) F.bRanAny = true;
			Current = Guard;
			return;
		}
		// A selector or simultaneous branch is done once one child has run; a sequence once all have.
		if (Top.NextChild >= Kids.Num() || (!bSequence && Top.NextChild < 0))
		{
			if (bSequence && (B.BranchFlags & 0x1) && Top.bRanAny)
			{
				// Repeat when complete (not if nothing in it could run this pass: that would spin).
				Top.NextChild = 0;
				Top.bRanAny = false;
			}
			else
			{
				if (Top.Node == BackgroundOwner) Background = BackgroundOwner = INDEX_NONE;
				Stack.Pop();
				continue;
			}
		}
		const int32 Child = Kids[Top.NextChild];
		++Top.NextChild;
		const FPackageBranch& C = Package->Tree[Child];
		if (!bSequence && !IsMainProcedure(Child)) continue;
		if (!Check(C.Conditions)) continue;
		// Guarding an area alongside something else (walking up to greet): that's what it does, guarding meanwhile.
		if (B.Type == TEXT("Simultaneous") && IsGuardProcedure(Child) && Top.NextChild < Kids.Num())
		{
			if (Top.Deferred == INDEX_NONE) Top.Deferred = Child;
			continue;
		}
		if (!bSequence)
		{
			if (Top.Deferred != INDEX_NONE) { Background = Top.Deferred; BackgroundOwner = Top.Node; }
			Top.NextChild = -1; // the one child it runs
			Top.Chosen = Child;
		}
		if (C.IsProcedure())
		{
			for (FFrame& F : Stack) F.bRanAny = true; // a procedure ran under each of them
			Current = Child;
			return;
		}
		Stack.Add({ Child, 0, false });
	}
}

void FCEPackageRunner::Complete(FConditionCheck Check)
{
	if (!Package || Current == INDEX_NONE) return;
	Descend(Check);
}
