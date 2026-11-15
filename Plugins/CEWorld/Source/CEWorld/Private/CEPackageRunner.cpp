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

void FCEPackageRunner::Start(const FPackageInfo& InPackage, FConditionCheck Check)
{
	Package = &InPackage;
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
				Stack.Pop();
				continue;
			}
		}
		const int32 Child = Kids[Top.NextChild];
		++Top.NextChild;
		const FPackageBranch& C = Package->Tree[Child];
		if (!bSequence && !IsMainProcedure(Child)) continue;
		if (!Check(C.Conditions)) continue;
		if (!bSequence) Top.NextChild = -1; // the one child it runs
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
