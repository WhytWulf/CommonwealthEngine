// SPDX-License-Identifier: MIT
#include "CEUI/SwfInstance.h"

namespace CEUI
{
	TSharedPtr<FSwfNode> FSwfNode::Create(const TSharedPtr<const FSwfMovie>& InMovie, uint16 InCharacter)
	{
		if (!InMovie)
		{
			return nullptr;
		}
		TSharedPtr<FSwfNode> Node = MakeShared<FSwfNode>();
		Node->Movie = InMovie;
		Node->Character = InCharacter;
		if (InCharacter == 0)
		{
			Node->Type = ESwfCharacter::Sprite;
		}
		else if (const FSwfCharacter* C = InMovie->Find(InCharacter))
		{
			Node->Type = C->Type;
			Node->Index = C->Index;
		}
		else
		{
			return nullptr;
		}
		if (Node->Type == ESwfCharacter::EditText)
		{
			const FSwfEditText& Def = InMovie->EditTexts[Node->Index];
			Node->Text = Def.InitialText;
			Node->bHtml = Def.bHtml;
		}
		if (Node->Type == ESwfCharacter::Sprite)
		{
			Node->Rebuild(0);
		}
		return Node;
	}

	FSwfNode::~FSwfNode()
	{
		for (const TSharedPtr<FSwfNode>& C : Children)
		{
			if (C && C->Parent == this) C->Parent = nullptr;
		}
	}

	TSharedPtr<FSwfNode> FSwfNode::GetChildRef(const FSwfNode* Child) const
	{
		for (const TSharedPtr<FSwfNode>& C : Children) if (C.Get() == Child) return C;
		return nullptr;
	}

	TSharedPtr<FSwfNode> FSwfNode::CreateEmpty(const TSharedPtr<const FSwfMovie>& InMovie, ESwfCharacter InType)
	{
		if (!InMovie) return nullptr;
		TSharedPtr<FSwfNode> Node = MakeShared<FSwfNode>();
		Node->Movie = InMovie;
		Node->Character = 0xFFFF;
		Node->Type = InType;
		if (InType == ESwfCharacter::EditText)
		{
			Node->OwnText = MakeShared<FSwfEditText>();
			Node->OwnText->Bounds = FBox2f(FVector2f(0.f, 0.f), FVector2f(100.f, 100.f));
			Node->OwnText->Height = 12.f;
			Node->OwnText->Color = FLinearColor::Black;
			Node->OwnText->FontClass = TEXT("$MAIN_Font");
		}
		return Node;
	}

	const FSwfEditText* FSwfNode::GetEditText() const
	{
		if (OwnText) return OwnText.Get();
		return Type == ESwfCharacter::EditText && Movie->EditTexts.IsValidIndex(Index) ? &Movie->EditTexts[Index] : nullptr;
	}

	FSwfEditText& FSwfNode::EditTextForWrite()
	{
		if (!OwnText)
		{
			OwnText = MakeShared<FSwfEditText>();
			if (Type == ESwfCharacter::EditText && Movie->EditTexts.IsValidIndex(Index)) *OwnText = Movie->EditTexts[Index];
		}
		return *OwnText;
	}

	void FSwfNode::Detach(FSwfNode* Child)
	{
		if (!Child) return;
		if (!Child->bAdded) Removed.Add((uint32(Child->TimelineDepth) << 16) | uint32(Child->PlacedFrame & 0xFFFF));
		Children.RemoveAll([Child](const TSharedPtr<FSwfNode>& C) { return C.Get() == Child; });
		if (Child->Parent == this) Child->Parent = nullptr;
	}

	FSwfNode* FSwfNode::InsertChild(const TSharedPtr<FSwfNode>& Child, int32 At)
	{
		if (!Child) return nullptr;
		if (At == INDEX_NONE || At >= Children.Num())
		{
			int32 Top = 0;
			for (const TSharedPtr<FSwfNode>& C : Children) Top = FMath::Max(Top, C->Depth + 1);
			Child->Depth = Top;
			Children.Add(Child);
		}
		else
		{
			At = FMath::Max(0, At);
			Child->Depth = Children[At]->Depth;
			for (int32 i = At; i < Children.Num(); ++i) ++Children[i]->Depth;
			Children.Insert(Child, At);
		}
		Child->bAdded = true;
		Child->Parent = this;
		if (!Child->Host) Child->Host = Host;
		return Child.Get();
	}

	void FSwfNode::SetChildIndex(FSwfNode* Child, int32 At)
	{
		const int32 From = Children.IndexOfByPredicate([Child](const TSharedPtr<FSwfNode>& C) { return C.Get() == Child; });
		if (From == INDEX_NONE) return;
		TSharedPtr<FSwfNode> Keep = Children[From];
		Children.RemoveAt(From);
		At = FMath::Clamp(At, 0, Children.Num());
		Children.Insert(Keep, At);
		// Depths follow the new order (kept increasing).
		int32 D = Children.Num() ? Children[0]->Depth : 0;
		for (int32 i = 0; i < Children.Num(); ++i)
		{
			if (i > 0 && Children[i]->Depth <= D) Children[i]->Depth = D + 1;
			else if (i == At && i > 0) Children[i]->Depth = FMath::Max(Children[i - 1]->Depth + 1, Children[i]->Depth);
			D = Children[i]->Depth;
		}
		if (At == 0 && Children.Num() > 1 && Children[0]->Depth >= Children[1]->Depth) Children[0]->Depth = Children[1]->Depth - 1;
	}

	TSharedPtr<FSwfNode> FSwfNode::CreateClass(const TSharedPtr<const FSwfMovie>& InMovie, const FString& ClassName)
	{
		const uint16 Id = InMovie ? InMovie->FindClass(ClassName) : 0;
		return Id != 0 ? Create(InMovie, Id) : nullptr;
	}

	FSwfNode* FSwfNode::GetChild(FStringView ChildName)
	{
		for (const TSharedPtr<FSwfNode>& Child : Children)
		{
			if (FStringView(Child->Name).Equals(ChildName, ESearchCase::CaseSensitive))
			{
				return Child.Get();
			}
		}
		return nullptr;
	}

	FSwfNode* FSwfNode::Find(FStringView Path)
	{
		FSwfNode* Node = this;
		while (Node && Path.Len() > 0)
		{
			int32 Dot;
			if (!Path.FindChar('.', Dot)) Dot = Path.Len();
			Node = Node->GetChild(Path.Left(Dot));
			Path.RightChopInline(FMath::Min(Path.Len(), Dot + 1));
		}
		return Node;
	}

	FSwfNode* FSwfNode::AddChild(const TSharedPtr<FSwfNode>& Child, const FString& InName, int32 InDepth)
	{
		if (!Child) return nullptr;
		if (InDepth == INDEX_NONE)
		{
			InDepth = 0x10000;
			for (const TSharedPtr<FSwfNode>& C : Children) InDepth = FMath::Max(InDepth, C->Depth + 1);
		}
		Child->Name = InName;
		Child->Depth = InDepth;
		Child->bAdded = true;
		Child->Parent = this;
		if (!Child->Host) Child->Host = Host;
		int32 At = 0;
		while (At < Children.Num() && Children[At]->Depth <= InDepth) ++At;
		Children.Insert(Child, At);
		return Child.Get();
	}

	void FSwfNode::RemoveChild(const FSwfNode* Child)
	{
		Children.RemoveAll([Child](const TSharedPtr<FSwfNode>& C) { return C.Get() == Child; });
	}

	void FSwfNode::RemoveAddedChildren()
	{
		Children.RemoveAll([](const TSharedPtr<FSwfNode>& C) { return C->bAdded; });
	}

	int32 FSwfNode::GetFrameCount() const
	{
		const FSwfTimeline* Timeline = Type == ESwfCharacter::Sprite ? Movie->FindTimeline(Character) : nullptr;
		return Timeline ? Timeline->FrameCount : 1;
	}

	int32 FSwfNode::FindLabel(const FString& Label) const
	{
		const FSwfTimeline* Timeline = Type == ESwfCharacter::Sprite ? Movie->FindTimeline(Character) : nullptr;
		return Timeline ? Timeline->FindLabel(Label) : INDEX_NONE;
	}

	void FSwfNode::GotoFrame(int32 InFrame)
	{
		InFrame = FMath::Clamp(InFrame, 0, GetFrameCount() - 1);
		if (InFrame != Frame)
		{
			Rebuild(InFrame);
		}
	}

	bool FSwfNode::GotoLabel(const FString& Label)
	{
		const int32 At = FindLabel(Label);
		if (At == INDEX_NONE) return false;
		GotoFrame(At);
		return true;
	}

	void FSwfNode::SetScale(float X, float Y)
	{
		const float SX = Matrix.ScaleX(), SY = Matrix.ScaleY();
		if (SX > 1e-6f) { Matrix.A *= X / SX; Matrix.B *= X / SX; }
		else { Matrix.A = X; Matrix.B = 0.f; }
		if (SY > 1e-6f) { Matrix.C *= Y / SY; Matrix.D *= Y / SY; }
		else { Matrix.C = 0.f; Matrix.D = Y; }
		bMatrixLocked = true;
	}

	void FSwfNode::Tick(float DeltaSeconds)
	{
		if (bPlaying && Type == ESwfCharacter::Sprite)
		{
			const int32 Count = GetFrameCount();
			Clock += DeltaSeconds * Movie->FrameRate;
			int32 Target = Frame;
			while (Clock >= 1.f && bPlaying)
			{
				Clock -= 1.f;
				if (Target == StopAt) { bPlaying = false; break; }
				Target = Count > 1 ? (Target + 1) % Count : Target;
				if (Target == StopAt) { bPlaying = false; }
			}
			if (Target != Frame) Rebuild(Target);
		}
		else
		{
			Clock = 0.f;
		}
		for (int32 i = 0; i < Children.Num(); ++i)
		{
			Children[i]->Tick(DeltaSeconds);
		}
	}

	void FSwfNode::Rebuild(int32 TargetFrame)
	{
		const FSwfTimeline* Timeline = Movie->FindTimeline(Character);
		Frame = TargetFrame;
		if (!Timeline)
		{
			return;
		}
		// The display list at the target frame: what's at each depth, merged from frame 0 on.
		struct FState
		{
			FSwfPlace Place;
			int32 PlacedFrame = 0;
		};
		TSortedMap<uint16, FState> State;
		const TArray<TSharedPtr<FSwfNode>> Before = Children;
		for (int32 F = 0; F <= TargetFrame && F < Timeline->Frames.Num(); ++F)
		{
			for (const FSwfPlace& P : Timeline->Frames[F])
			{
				if (P.bRemove)
				{
					State.Remove(P.Depth);
					continue;
				}
				FState* S = State.Find(P.Depth);
				if (!P.bMove || !S)
				{
					if (!P.bHasCharacter) continue;
					FState New;
					New.Place = P;
					New.PlacedFrame = F;
					State.Add(P.Depth, MoveTemp(New));
					continue;
				}
				FSwfPlace& Q = S->Place;
				if (P.bHasCharacter && P.Character != Q.Character) { Q.Character = P.Character; S->PlacedFrame = F; }
				if (P.bHasMatrix) Q.Matrix = P.Matrix;
				if (P.bHasColor) Q.Color = P.Color;
				if (P.bHasRatio) Q.Ratio = P.Ratio;
				if (P.bHasName) Q.Name = P.Name;
				if (P.bHasClip) Q.ClipDepth = P.ClipDepth;
				if (P.bHasVisible) Q.bVisible = P.bVisible;
				if (P.bHasFilters) Q.Filters = P.Filters;
				if (P.bHasBlend) Q.Blend = P.Blend;
			}
		}
		TArray<TSharedPtr<FSwfNode>> Next;
		Next.Reserve(State.Num() + Children.Num());
		for (const TPair<uint16, FState>& Pair : State)
		{
			const FSwfPlace& P = Pair.Value.Place;
			if (Removed.Contains((uint32(Pair.Key) << 16) | uint32(Pair.Value.PlacedFrame & 0xFFFF))) continue;
			TSharedPtr<FSwfNode> Node;
			for (const TSharedPtr<FSwfNode>& C : Children)
			{
				if (!C->bAdded && C->TimelineDepth == Pair.Key && C->PlacedFrame == Pair.Value.PlacedFrame && C->Character == P.Character)
				{
					Node = C;
					break;
				}
			}
			if (!Node)
			{
				Node = Create(Movie, P.Character);
				if (!Node) continue;
				Node->Host = Host;
				Node->Depth = Pair.Key;
				Node->TimelineDepth = Pair.Key;
				Node->PlacedFrame = Pair.Value.PlacedFrame;
				Node->Name = P.Name;
			}
			Node->Parent = this;
			Node->ClipDepth = P.ClipDepth;
			Node->Filters = P.Filters;
			Node->Blend = P.Blend;
			Node->TimelineMatrix = P.Matrix;
			if (!Node->bMatrixLocked) Node->Matrix = P.Matrix;
			if (!Node->bColorLocked) Node->Color = P.Color;
			if (!Node->bVisibleLocked) Node->bVisible = P.bVisible;
			Next.Add(Node);
		}
		for (const TSharedPtr<FSwfNode>& C : Children)
		{
			if (C->bAdded) Next.Add(C);
		}
		Next.StableSort([](const TSharedPtr<FSwfNode>& A, const TSharedPtr<FSwfNode>& B) { return A->Depth < B->Depth; });
		Children = MoveTemp(Next);
		if (Host)
		{
			// (Kept alive while the host runs scripts that may change the list.)
			for (const TSharedPtr<FSwfNode>& Old : Before)
			{
				if (!Old->bAdded && !Children.Contains(Old)) Host->OnRemoved(*this, *Old);
			}
			const TArray<TSharedPtr<FSwfNode>> Now = Children;
			for (const TSharedPtr<FSwfNode>& C : Now)
			{
				if (!Before.Contains(C)) Host->OnPlaced(*this, *C);
			}
			Host->OnFrame(*this);
		}
	}

	FSwfMatrix FSwfNode::GetConcatenatedMatrix() const
	{
		FSwfMatrix M = Matrix;
		for (const FSwfNode* P = Parent; P; P = P->Parent)
		{
			M = P->Matrix * M;
		}
		return M;
	}

	void FSwfNode::Describe(TArray<FString>& OutLines, int32 MaxDepth, int32 Indent) const
	{
		static const TCHAR* Kinds[] = { TEXT("?"), TEXT("shape"), TEXT("sprite"), TEXT("text"), TEXT("static text"), TEXT("font"), TEXT("bitmap"), TEXT("button") };
		FString Line = FString::ChrN(Indent * 2, ' ') + FString::Printf(TEXT("%s [%s %d] %s a%.2f @(%.0f,%.0f) s(%.2f,%.2f)"),
			Name.IsEmpty() ? TEXT("-") : *Name, Kinds[uint8(Type)], Character, bVisible ? TEXT("shown") : TEXT("HIDDEN"), Color.Mul.A,
			Matrix.TX, Matrix.TY, Matrix.ScaleX(), Matrix.ScaleY());
		if (Type == ESwfCharacter::Sprite && GetFrameCount() > 1) Line += FString::Printf(TEXT(" frame %d/%d%s"), Frame, GetFrameCount(), bPlaying ? TEXT(" playing") : TEXT(""));
		if (Type == ESwfCharacter::EditText) Line += FString::Printf(TEXT(" \"%s\"%s"), *Text.Left(60), TextColor.IsSet() ? *FString::Printf(TEXT(" colour %s"), *TextColor->ToString()) : TEXT(""));
		if (ClipDepth) Line += FString::Printf(TEXT(" mask to %d"), ClipDepth);
		if (!Color.IsIdentity()) Line += FString::Printf(TEXT(" cx mul %s add %s"), *Color.Mul.ToString(), *Color.Add.ToString());
		OutLines.Add(Line);
		if (Indent >= MaxDepth) return;
		for (const TSharedPtr<FSwfNode>& Child : Children) Child->Describe(OutLines, MaxDepth, Indent + 1);
	}

	TSharedPtr<FSwfNode> FSwfNode::CreateImage(const TSharedPtr<const FSwfMovie>& InMovie, const TSharedPtr<FSlateBrush>& Brush, const FVector2f& Size)
	{
		if (!InMovie || !Brush) return nullptr;
		TSharedPtr<FSwfNode> Node = MakeShared<FSwfNode>();
		Node->Movie = InMovie;
		Node->Type = ESwfCharacter::None;
		Node->Image = Brush;
		Node->ImageSize = Size;
		return Node;
	}

	FBox2f FSwfNode::GetLocalBounds(bool bAll) const
	{
		FBox2f Box(ForceInit);
		if (Image) return FBox2f(FVector2f::ZeroVector, ImageSize);
		if (Drawn && Drawn->Bounds.bIsValid) Box += Drawn->Bounds;
		switch (Type)
		{
		case ESwfCharacter::Shape: if (Movie->Shapes.IsValidIndex(Index)) Box += Movie->Shapes[Index].Bounds; return Box;
		case ESwfCharacter::EditText: { const FSwfEditText* T = GetEditText(); return T ? T->Bounds : Box; }
		case ESwfCharacter::StaticText: return Movie->StaticTexts[Index].Matrix.TransformBox(Movie->StaticTexts[Index].Bounds);
		case ESwfCharacter::Sprite:
			for (const TSharedPtr<FSwfNode>& C : Children)
			{
				if ((!C->bVisible && !bAll) || C->ClipDepth > 0 || C->bIsMask) continue;
				const FBox2f Child = C->GetLocalBounds(bAll);
				if (Child.bIsValid) Box += C->Matrix.TransformBox(Child);
			}
			return Box;
		default:
			return Box;
		}
	}
}
