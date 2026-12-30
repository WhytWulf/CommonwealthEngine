// SPDX-License-Identifier: MIT
// flash.events and flash.display over FSwfNode, as the ActionScript 3 language reference describes them.
#include "As3DisplayInternal.h"
#include <cmath>

namespace CEUI::As3
{
	// ============================================================================================================ objects

	FDisplay::~FDisplay()
	{
		if (Node && Node->ScriptObject == this) Node->ScriptObject = nullptr;
	}

	namespace
	{
		void MarkNodeChildren(FVm& Vm, const FSwfNode& N)
		{
			for (const TSharedPtr<FSwfNode>& C : N.GetChildren())
			{
				if (C->ScriptObject) Vm.Mark(static_cast<FObject*>(C->ScriptObject));
				else MarkNodeChildren(Vm, *C);
			}
		}

		bool Is(const FClass* C, const FClass* K)
		{
			for (const FClass* X = C; X; X = X->Super) if (X == K) return true;
			return false;
		}

		/** Gives a new subtree its host, and plays its multi-frame sprites (timelines play unless a script stops them). */
		void InitTree(FSwfNode& N, FSwfNode::IHost* Host)
		{
			N.Host = Host;
			if (N.GetType() == ESwfCharacter::Sprite && N.GetFrameCount() > 1) N.Play();
			for (const TSharedPtr<FSwfNode>& C : N.GetChildren()) InitTree(*C, Host);
		}

		void SetHostTree(FSwfNode& N, FSwfNode::IHost* Host)
		{
			if (N.Host == Host) return;
			N.Host = Host;
			for (const TSharedPtr<FSwfNode>& C : N.GetChildren()) SetHostTree(*C, Host);
		}

		bool IsFrameEvent(const FString& Type)
		{
			return Type == TEXT("enterFrame") || Type == TEXT("exitFrame") || Type == TEXT("frameConstructed") || Type == TEXT("render");
		}
	}

	void FDisplay::MarkChildren(FVm& Vm)
	{
		FDispatcher::MarkChildren(Vm);
		for (const TPair<int32, FValue>& P : FrameScripts) Vm.Mark(P.Value);
		for (const FValue* V : { &Graphics, &HitArea, &LoaderInfo, &DefaultTextFormat, &Filters, &ScrollRect, &MaskObject, &Content, &ContentLoaderInfo })
		{
			Vm.Mark(*V);
		}
		if (Node)
		{
			MarkNodeChildren(Vm, *Node);
			for (FSwfNode* P = Node->GetParent(); P; P = P->GetParent())
			{
				if (P->ScriptObject) { Vm.Mark(static_cast<FObject*>(P->ScriptObject)); break; }
			}
		}
	}

	const FMoviePlayer::FCallbacks& FMoviePlayer::FState::Callbacks() const { return Player.Callbacks; }

	FValue FMoviePlayer::FState::CallSafe(const FValue& Function, const FValue& This, TArrayView<const FValue> Args, const TCHAR* Context)
	{
		if (Function.IsNullish()) return FValue();
		const FValue R = Vm().Call(Function, This, Args);
		Vm().ReportError(Context);
		return R;
	}

	bool FMoviePlayer::FState::IsOnStage(const FSwfNode* Node) const
	{
		const FSwfNode* StageN = Player.StageNode.Get();
		for (const FSwfNode* P = Node; P; P = P->GetParent()) if (P == StageN) return true;
		// (A foreign tree is on the stage as far as the scripts can tell: it's a child of it to them.)
		return ForeignRootOf(Node) != nullptr;
	}

	FDisplay* FMoviePlayer::FState::ForeignRootOf(const FSwfNode* Node) const
	{
		if (ForeignRoots.IsEmpty() || !Node) return nullptr;
		const FSwfNode* Top = Node;
		while (Top->GetParent()) Top = Top->GetParent();
		for (FDisplay* F : ForeignRoots) if (F && F->Node.Get() == Top) return F;
		return nullptr;
	}

	FDisplay* FMoviePlayer::FState::MakeDisplay(FClass* C)
	{
		TSharedPtr<FSwfNode> Node = MoveTemp(PendingNode);
		PendingNode.Reset();
		const bool bExisting = Node.IsValid();
		if (!Node)
		{
			const FString Name = C->QualifiedName().Replace(TEXT("::"), TEXT("."));
			for (const FClass* K = C; K && !Node; K = K->Super)
			{
				// (a script class extending a linked symbol's class makes that symbol)
				const FString KName = K->QualifiedName().Replace(TEXT("::"), TEXT("."));
				if (const TPair<TSharedPtr<const FSwfMovie>, uint16>* Sym = SymbolByClass.Find(KName))
				{
					Node = FSwfNode::Create(Sym->Key, Sym->Value);
				}
				if (K->bNative) break;
			}
			if (!Node)
			{
				const ESwfCharacter Type = Is(C, TextField) ? ESwfCharacter::EditText : Is(C, Container) ? ESwfCharacter::Sprite : ESwfCharacter::None;
				Node = FSwfNode::CreateEmpty(Player.GetMovie(), Type);
			}
			InitTree(*Node, &Player);
		}
		FDisplay* D = new FDisplay();
		D->Node = Node;
		Node->ScriptObject = D;
		Vm().Adopt(D, C);
		// A symbol whose class is a Sprite (not a MovieClip) has no timeline to play: it shows its first frame only
		// (the stock components keep their skins on a second frame that's never seen).
		if (Node->GetFrameCount() > 1 && !Is(C, MovieClip)) { Node->GotoFrame(0); Node->Stop(); }
		if (Node->IsText())
		{
			if (const FSwfEditText* T = Node->GetEditText())
			{
				D->bInput = !T->bReadOnly && bExisting;
				D->bSelectable = !T->bNoSelect;
				D->bBorder = T->bBorder;
			}
		}
		BindChildren(D);
		return D;
	}

	FClass* FMoviePlayer::FState::ClassForNode(const FSwfNode& N)
	{
		if (&N == Player.StageNode.Get()) return StageClass;
		if (const TMap<uint16, FString>* M = SymbolClasses.Find(&N.GetMovie()))
		{
			if (const FString* Name = M->Find(N.GetCharacter()))
			{
				if (FClass* C = Vm().FindClass(*Name)) return C;
				Vm().ReportError(TEXT("symbol class"));
			}
		}
		switch (N.GetType())
		{
		case ESwfCharacter::Sprite:
		{
			const FSwfTimeline* Timeline = N.GetMovie().FindTimeline(N.GetCharacter());
			return Timeline && Timeline->bButton ? SimpleButton : MovieClip;
		}
		case ESwfCharacter::Button: return SimpleButton;
		case ESwfCharacter::EditText: return TextField;
		case ESwfCharacter::StaticText: return StaticText;
		case ESwfCharacter::Shape: return Shape;
		default: return N.GetImage() ? Bitmap : Shape;
		}
	}

	FDisplay* FMoviePlayer::FState::ObjectFor(FSwfNode* N)
	{
		if (!N) return nullptr;
		if (N->ScriptObject) return static_cast<FDisplay*>(N->ScriptObject);
		FClass* C = ClassForNode(*N);
		if (!C) return nullptr;
		PendingNode = N->AsShared();
		Vm().Construct(C);
		PendingNode.Reset();
		Vm().ReportError(*FString::Printf(TEXT("constructing %s"), *C->Name));
		return static_cast<FDisplay*>(N->ScriptObject);
	}

	namespace
	{
		bool HasSymbolClass(FMoviePlayer::FState& S, const FSwfNode& N)
		{
			const TMap<uint16, FString>* M = S.SymbolClasses.Find(&N.GetMovie());
			return M && M->Contains(N.GetCharacter());
		}

		void BindNode(FMoviePlayer::FState& S, FSwfNode* N, FDisplay* Obj, TArray<FDisplay*>& Made);

		void BindChild(FMoviePlayer::FState& S, FDisplay* ParentObj, FSwfNode* K, TArray<FDisplay*>& Made)
		{
			FDisplay* KO = static_cast<FDisplay*>(K->ScriptObject);
			if (!KO && (!K->GetName().IsEmpty() || HasSymbolClass(S, *K)))
			{
				KO = S.ObjectFor(K);
				if (KO) Made.Add(KO);
			}
			if (KO)
			{
				if (ParentObj && !K->GetName().IsEmpty())
				{
					S.Vm().Set(FValue::Object(ParentObj), K->GetName(), FValue::Object(KO));
					S.Vm().ReportError(TEXT("instance name"));
				}
			}
			else
			{
				BindNode(S, K, nullptr, Made);
			}
		}

		void BindNode(FMoviePlayer::FState& S, FSwfNode* N, FDisplay* Obj, TArray<FDisplay*>& Made)
		{
			const TArray<TSharedPtr<FSwfNode>> Kids = N->GetChildren();
			for (const TSharedPtr<FSwfNode>& K : Kids) BindChild(S, Obj, K.Get(), Made);
		}

		// Objects made for timeline children on the stage, told ADDED_TO_STAGE once their parents are made.
	}

	void InitNodeTree(FSwfNode& Node, FSwfNode::IHost* Host) { InitTree(Node, Host); }

	void BindPlaced(FMoviePlayer::FState& S, FSwfNode& Parent, FSwfNode& Child)
	{
		InitTree(Child, &S.Player);
		TArray<FDisplay*> Made;
		BindChild(S, static_cast<FDisplay*>(Parent.ScriptObject), &Child, Made);
		for (FDisplay* M : Made) if (S.IsOnStage(M->Node.Get())) S.PendingAdded.Add(M);
	}

	void FMoviePlayer::FState::BindChildren(FDisplay* Parent)
	{
		if (!Parent || !Parent->Node) return;
		TArray<FDisplay*> Made;
		BindNode(*this, Parent->Node.Get(), Parent, Made);
		for (FDisplay* M : Made) if (IsOnStage(M->Node.Get())) PendingAdded.Add(M);
	}

	void FMoviePlayer::FState::LoadScripts(const TSharedPtr<const FSwfMovie>& M)
	{
		if (!M || LoadedScripts.Contains(M.Get())) return;
		LoadedScripts.Add(M.Get());
		KeptMovies.Add(M);
		TMap<uint16, FString>& Map = SymbolClasses.FindOrAdd(M.Get());
		for (const TPair<FString, uint16>& P : M->Classes)
		{
			if (P.Key.StartsWith(TEXT("$"))) continue;
			if (!Map.Contains(P.Value)) Map.Add(P.Value, P.Key);
			SymbolByClass.Add(P.Key, TPair<TSharedPtr<const FSwfMovie>, uint16>(M, P.Value));
		}
		for (const FSwfMovie::FAbcBlock& B : M->Abc)
		{
			FString Error;
			if (!Vm().LoadAbc(B.Bytes, M->Path + TEXT(":") + B.Name, Error) && Callbacks().Warn)
			{
				Callbacks().Warn(FString::Printf(TEXT("%s: scripts not loaded: %s"), *M->Path, *Error));
			}
		}
		// Symbols whose classes the scripts don't define are plain clips.
		for (auto It = Map.CreateIterator(); It; ++It)
		{
			FValue V;
			if (!Vm().FindGlobal(It.Value(), V)) It.RemoveCurrent();
			Vm().ReportError(TEXT("symbol class"));
		}
	}

	// ============================================================================================================ events

	FObject* FMoviePlayer::FState::NewEvent(FClass* C, const FString& Type, bool bBubbles, bool bCancelable)
	{
		const FValue Args[3] = { FValue::String(Type), FValue::Bool(bBubbles), FValue::Bool(bCancelable) };
		FObject* E = Vm().Construct(C, Args);
		Vm().ReportError(TEXT("event"));
		return E;
	}

	namespace
	{
		enum EEventFlags : int32 { StopPropagation = 1, StopImmediate = 2, DefaultPrevented = 4 };

		bool Listens(FObject* O, const FString& Type)
		{
			if (!O || (O->Kind != EKind::Dispatcher && O->Kind != EKind::Display && O->Kind != EKind::Native)) return false;
			const TArray<FDispatcher::FListener>* L = static_cast<FDispatcher*>(O)->Listeners.Find(Type);
			return L && L->Num() > 0;
		}
	}

	bool FMoviePlayer::FState::Dispatch(FObject* Target, const FValue& EventIn)
	{
		FVm& V = Vm();
		FObject* E = EventIn.AsObject();
		if (!Target || !E || !E->Slots.IsValidIndex(EvFlags)) return true;
		if (!E->Slots[EvTarget].IsNullish())
		{
			// (an event already sent goes again as its clone)
			const FValue C = V.CallMethod(EventIn, TEXT("clone"), {}, true);
			V.ReportError(TEXT("Event.clone"));
			if (FObject* CO = C.AsObject(); CO && CO->Slots.IsValidIndex(EvFlags)) E = CO;
		}
		const FValue EventV = FValue::Object(E);
		E->Slots[EvTarget] = FValue::Object(Target);
		E->Slots[EvFlags] = FValue::Int(0);
		const FString Type = V.ToString(E->Slots[EvType]);
		const bool bBubbles = FVm::ToBoolean(E->Slots[EvBubbles]);

		TArray<FObject*, TInlineAllocator<16>> Chain;
		if (Target->Kind == EKind::Display)
		{
			if (const TSharedPtr<FSwfNode>& N = static_cast<FDisplay*>(Target)->Node)
			{
				for (FSwfNode* P = N->GetParent(); P; P = P->GetParent())
				{
					if (FDisplay* A = ObjectFor(P)) Chain.Add(A);
				}
			}
		}
		auto Flags = [&]() { return V.ToInt(E->Slots[EvFlags]); };
		auto Visit = [&](FObject* Cur, int32 Phase, bool bCapture)
		{
			if (!Listens(Cur, Type)) return;
			const TArray<FDispatcher::FListener> Copy = *static_cast<FDispatcher*>(Cur)->Listeners.Find(Type);
			E->Slots[EvCurrentTarget] = FValue::Object(Cur);
			E->Slots[EvPhase] = FValue::Int(Phase);
			for (const FDispatcher::FListener& L : Copy)
			{
				if (L.bCapture != bCapture) continue;
				// (removed by an earlier listener of this dispatch: not called)
				const TArray<FDispatcher::FListener>* Now = static_cast<FDispatcher*>(Cur)->Listeners.Find(Type);
				if (!Now || !Now->ContainsByPredicate([&](const FDispatcher::FListener& X) { return X.bCapture == L.bCapture && V.StrictEquals(X.Function, L.Function); })) continue;
				++ListenersCalled;
				const FValue Args[1] = { EventV };
				CallSafe(L.Function, FValue::Null(), Args, *FString::Printf(TEXT("%s listener"), *Type));
				if (Flags() & StopImmediate) break;
			}
		};
		for (int32 i = Chain.Num() - 1; i >= 0 && !(Flags() & (StopPropagation | StopImmediate)); --i) Visit(Chain[i], 1, true);
		if (!(Flags() & (StopPropagation | StopImmediate))) Visit(Target, 2, false);
		if (bBubbles)
		{
			for (int32 i = 0; i < Chain.Num() && !(Flags() & (StopPropagation | StopImmediate)); ++i) Visit(Chain[i], 3, false);
		}
		E->Slots[EvCurrentTarget] = FValue::Null();
		E->Slots[EvPhase] = FValue::Int(0);
		return !(Flags() & DefaultPrevented);
	}

	bool HasListeners(FObject* Object, const FString& Type) { return Listens(Object, Type); }

	void FMoviePlayer::FState::DispatchSimple(FObject* Target, const TCHAR* Type, bool bBubbles)
	{
		if (!Target) return;
		bool bAny = Listens(Target, Type);
		if (!bAny && Target->Kind == EKind::Display)
		{
			// Capture listeners above it (or bubbling ones) would hear it too.
			for (FSwfNode* P = static_cast<FDisplay*>(Target)->Node ? static_cast<FDisplay*>(Target)->Node->GetParent() : nullptr; P && !bAny; P = P->GetParent())
			{
				bAny = P->ScriptObject && Listens(static_cast<FObject*>(P->ScriptObject), Type);
			}
		}
		if (!bAny) return;
		if (FObject* E = NewEvent(Event, Type, bBubbles)) Dispatch(Target, FValue::Object(E));
	}

	void FMoviePlayer::FState::StageChange(FSwfNode* N, bool bAdded)
	{
		if (!N) return;
		TSharedPtr<FSwfNode> Keep = N->AsShared();
		if (N->ScriptObject) DispatchSimple(static_cast<FObject*>(N->ScriptObject), bAdded ? TEXT("addedToStage") : TEXT("removedFromStage"));
		const TArray<TSharedPtr<FSwfNode>> Kids = N->GetChildren();
		for (const TSharedPtr<FSwfNode>& K : Kids) StageChange(K.Get(), bAdded);
	}

	void FMoviePlayer::FState::Added(FDisplay* Child)
	{
		DispatchSimple(Child, TEXT("added"), true);
		if (Child->Node && IsOnStage(Child->Node.Get())) StageChange(Child->Node.Get(), true);
	}

	void FMoviePlayer::FState::Removing(FDisplay* Child)
	{
		DispatchSimple(Child, TEXT("removed"), true);
		if (Child->Node && IsOnStage(Child->Node.Get())) StageChange(Child->Node.Get(), false);
		if (Focus && Child->Node)
		{
			for (FSwfNode* P = Focus->Node.Get(); P; P = P->GetParent()) if (P == Child->Node.Get()) { Focus = nullptr; break; }
		}
	}

	void FMoviePlayer::FState::QueueFrameScript(FDisplay* Object)
	{
		if (!Object || !Object->Node) return;
		const int32 Frame = Object->Node->GetFrame();
		if (!Object->FrameScripts.Contains(Frame)) return;
		for (const FPendingScript& P : PendingScripts) if (P.Object == Object && P.Frame == Frame) return;
		PendingScripts.Add({ Object, Frame });
	}

	void FMoviePlayer::FState::RunFrameScripts()
	{
		static int32 Nesting = 0;
		if (Nesting > 8) return;
		++Nesting;
		for (int32 Guard = 0; Guard < 4096; ++Guard)
		{
			TArray<FDisplay*>& Added = PendingAdded;
			if (Added.Num())
			{
				const TArray<FDisplay*> Batch = MoveTemp(Added);
				Added.Reset();
				for (FDisplay* D : Batch)
				{
					DispatchSimple(D, TEXT("added"), true);
					DispatchSimple(D, TEXT("addedToStage"));
				}
				continue;
			}
			if (!PendingScripts.Num()) break;
			const FPendingScript P = PendingScripts[0];
			PendingScripts.RemoveAt(0);
			if (!P.Object->Node || P.Object->Node->GetFrame() != P.Frame) continue;
			if (const FValue* Fn = P.Object->FrameScripts.Find(P.Frame))
			{
				CallSafe(*Fn, FValue::Object(P.Object), {}, *FString::Printf(TEXT("frame %d script"), P.Frame + 1));
			}
		}
		--Nesting;
	}

	void FMoviePlayer::FState::UpdateFrameListener(FDisplay* Object)
	{
		if (!Object) return;
		bool bAny = false;
		for (const TCHAR* T : { TEXT("enterFrame"), TEXT("exitFrame"), TEXT("frameConstructed"), TEXT("render") }) bAny |= Listens(Object, T);
		if (bAny) FrameListeners.AddUnique(Object);
		else FrameListeners.Remove(Object);
	}

	// ============================================================================================================ hit testing

	namespace
	{
		bool IsInteractiveType(const FSwfNode& N)
		{
			return N.GetType() == ESwfCharacter::Sprite || N.GetType() == ESwfCharacter::EditText || N.GetType() == ESwfCharacter::Button;
		}

		/** Whether a shape's own geometry is under a point (shape space): inside one of its fills (crossings counted per
		 *  fill style, as edges bound the styles either side of them) or on one of its strokes. Flash tests shapes by
		 *  what they draw, so an outline doesn't catch clicks meant for what's inside it. */
		bool ShapeContains(const FSwfShape& Shape, const FVector2f& P)
		{
			if (!Shape.Bounds.bIsValid || !Shape.Bounds.ExpandBy(8.f).IsInsideOrOn(P)) return false;
			if (Shape.Paths.IsEmpty()) return Shape.Bounds.IsInsideOrOn(P);
			TMap<int32, int32> Parity;
			bool bStroke = false;
			for (const FSwfPath& Path : Shape.Paths)
			{
				const bool bFill = Path.Fill0 != INDEX_NONE || Path.Fill1 != INDEX_NONE;
				const float Half = Shape.Lines.IsValidIndex(Path.Line) ? FMath::Max(Shape.Lines[Path.Line].Width * 0.5f, 1.f) : -1.f;
				auto Segment = [&](const FVector2f& A, const FVector2f& B)
				{
					if (bFill && (A.Y > P.Y) != (B.Y > P.Y))
					{
						const float X = A.X + (P.Y - A.Y) * (B.X - A.X) / (B.Y - A.Y);
						if (X > P.X)
						{
							if (Path.Fill0 != INDEX_NONE) Parity.FindOrAdd(Path.Fill0) ^= 1;
							if (Path.Fill1 != INDEX_NONE) Parity.FindOrAdd(Path.Fill1) ^= 1;
						}
					}
					if (Half >= 0.f && !bStroke)
					{
						const FVector2f AB = B - A;
						const float T = AB.SizeSquared() > 0.f ? FMath::Clamp(FVector2f::DotProduct(P - A, AB) / AB.SizeSquared(), 0.f, 1.f) : 0.f;
						bStroke = FVector2f::Distance(P, A + AB * T) <= Half;
					}
				};
				for (const FSwfEdge& E : Path.Edges)
				{
					if (!E.bCurve) { Segment(E.From, E.To); continue; }
					FVector2f Prev = E.From;
					for (int32 i = 1; i <= 8; ++i)
					{
						const float T = i / 8.f;
						const FVector2f Q = (1 - T) * (1 - T) * E.From + 2 * (1 - T) * T * E.Control + T * T * E.To;
						Segment(Prev, Q);
						Prev = Q;
					}
				}
			}
			if (bStroke) return true;
			for (const TPair<int32, int32>& F : Parity) if (F.Value) return true;
			return false;
		}

		/** The topmost leaf under a point (stage space), and the nodes down to it. */
		bool HitPath(const FSwfNode& N, const FSwfMatrix& ParentM, const FVector2f& P, TArray<const FSwfNode*>& Path)
		{
			if (!N.IsVisible() || N.bIsMask || N.GetClipDepth() > 0) return false;
			const FDisplay* O = static_cast<const FDisplay*>(N.ScriptObject);
			if (O && !O->bMouseEnabled && !O->bMouseChildren) return false;
			const FSwfMatrix M = ParentM * N.GetMatrix();
			if (const TSharedPtr<FSwfNode> Mask = N.Mask.Pin())
			{
				const FBox2f B = Mask->GetLocalBounds(true);
				if (!B.bIsValid || !B.IsInsideOrOn(Mask->GetConcatenatedMatrix().Inverse().Transform(P))) return false;
			}
			const FVector2f Local = M.Inverse().Transform(P);
			Path.Add(&N);
			const TArray<TSharedPtr<FSwfNode>>& Kids = N.GetChildren();
			for (int32 i = Kids.Num() - 1; i >= 0; --i)
			{
				if (HitPath(*Kids[i], M, P, Path)) return true;
			}
			// Itself: what it draws (shape, text, picture, drawing); not if it's mouseEnabled = false (a button's label
			// text: the mouse goes through to what's under it).
			if (O && !O->bMouseEnabled)
			{
				Path.Pop();
				return false;
			}
			bool bHit = false;
			if (N.Drawn && ShapeContains(*N.Drawn, Local)) bHit = true;
			switch (N.GetType())
			{
			case ESwfCharacter::Shape:
			{
				const TArray<FSwfShape>& Shapes = N.GetMovie().Shapes;
				bHit |= Shapes.IsValidIndex(N.GetCharacterIndex()) && ShapeContains(Shapes[N.GetCharacterIndex()], Local);
				break;
			}
			case ESwfCharacter::EditText: case ESwfCharacter::StaticText:
			{
				const FBox2f B = N.GetLocalBounds(true);
				bHit |= B.bIsValid && B.IsInsideOrOn(Local);
				break;
			}
			case ESwfCharacter::None:
				bHit |= N.GetImage() && FBox2f(FVector2f::ZeroVector, N.GetImageSize()).IsInsideOrOn(Local);
				break;
			default: break;
			}
			if (bHit) return true;
			Path.Pop();
			return false;
		}
	}

	FString FMoviePlayer::FState::DescribeHitPath(const FVector2f& StagePoint)
	{
		TArray<const FSwfNode*> Path;
		if (!Player.StageNode || !HitPath(*Player.StageNode, FSwfMatrix(), StagePoint, Path)) return TEXT("nothing");
		FString Out;
		for (const FSwfNode* N : Path)
		{
			const FDisplay* O = static_cast<const FDisplay*>(N->ScriptObject);
			Out += FString::Printf(TEXT(" / %d:%s#%d%s"), int32(N->GetType()), *N->GetName(), N->GetCharacterIndex(), O && !O->bMouseEnabled ? TEXT("(no mouse)") : TEXT(""));
		}
		return Out;
	}

	FDisplay* FMoviePlayer::FState::HitTest(const FVector2f& StagePoint)
	{
		TArray<const FSwfNode*> Path;
		if (!Player.StageNode || !HitPath(*Player.StageNode, FSwfMatrix(), StagePoint, Path)) return nullptr;
		// A container that keeps the mouse from its children is the target for all of them.
		int32 End = Path.Num() - 1;
		for (int32 i = 0; i < Path.Num(); ++i)
		{
			const FDisplay* O = static_cast<const FDisplay*>(Path[i]->ScriptObject);
			if (O && !O->bMouseChildren) { End = i; break; }
		}
		for (int32 i = End; i > 0; --i)
		{
			if (!IsInteractiveType(*Path[i])) continue;
			FDisplay* O = ObjectFor(const_cast<FSwfNode*>(Path[i]));
			if (O && O->bMouseEnabled) return O;
		}
		return nullptr;
	}

	// ============================================================================================================ classes

	namespace
	{
		using FDisplayGet = TFunction<FValue(FVm&, FDisplay&)>;
		using FDisplaySet = TFunction<void(FVm&, FDisplay&, const FValue&)>;
		using FDisplayCall = TFunction<FValue(FVm&, FDisplay&, FArgs)>;

		void Prop(FVm& Vm, FClass* C, const TCHAR* Name, FDisplayGet Get, FDisplaySet Set = nullptr)
		{
			FNative G = [Get = MoveTemp(Get)](FVm& V, const FValue& This, FArgs) -> FValue
			{
				FDisplay* D = AsDisplay(This);
				return D && D->Node ? Get(V, *D) : FValue();
			};
			FNative S = nullptr;
			if (Set)
			{
				S = [Set = MoveTemp(Set)](FVm& V, const FValue& This, FArgs Args) -> FValue
				{
					if (FDisplay* D = AsDisplay(This); D && D->Node) Set(V, *D, Arg(Args, 0));
					return FValue();
				};
			}
			if (S) Vm.DefineProperty(C, Name, MoveTemp(G), MoveTemp(S));
			else Vm.DefineGetter(C, Name, MoveTemp(G));
		}

		void Method(FVm& Vm, FClass* C, const TCHAR* Name, FDisplayCall Fn)
		{
			Vm.DefineMethod(C, Name, [Fn = MoveTemp(Fn)](FVm& V, const FValue& This, FArgs Args) -> FValue
			{
				FDisplay* D = AsDisplay(This);
				return D && D->Node ? Fn(V, *D, Args) : FValue();
			});
		}

		/** A flag kept on the object. */
		void BoolProp(FVm& Vm, FClass* C, const TCHAR* Name, bool FDisplay::* Member)
		{
			Prop(Vm, C, Name, [Member](FVm&, FDisplay& D) { return FValue::Bool(D.*Member); },
				[Member](FVm&, FDisplay& D, const FValue& V) { D.*Member = FVm::ToBoolean(V); });
		}
		void ValueProp(FVm& Vm, FClass* C, const TCHAR* Name, FValue FDisplay::* Member)
		{
			Prop(Vm, C, Name, [Member](FVm&, FDisplay& D) { return D.*Member; }, [Member](FVm&, FDisplay& D, const FValue& V) { D.*Member = V; });
		}

		float RotationOf(const FSwfMatrix& M) { return FMath::RadiansToDegrees(std::atan2(M.B, M.A)); }
		void SetRotationScale(FSwfNode& N, float Degrees, float SX, float SY)
		{
			FSwfMatrix M = N.GetMatrix();
			const float R = FMath::DegreesToRadians(Degrees);
			const float C = std::cos(R), S = std::sin(R);
			// (a mirrored axis stays mirrored)
			const float SignX = M.A * C + M.B * S < 0.f && FMath::Abs(Degrees - RotationOf(M)) < 1e-3f ? -1.f : 1.f;
			M.A = SX * C * SignX; M.B = SX * S * SignX;
			M.C = -SY * S; M.D = SY * C;
			N.SetMatrix(M);
		}

		FString StripHtml(const FString& In)
		{
			FString Out;
			bool bTag = false;
			for (int32 i = 0; i < In.Len(); ++i)
			{
				const TCHAR C = In[i];
				if (C == '<')
				{
					// <br> and </p> are line breaks
					const FString Tag = In.Mid(i, 5).ToLower();
					if (Tag.StartsWith(TEXT("<br")) || Tag.StartsWith(TEXT("</p>"))) Out += TEXT("\r");
					bTag = true;
					continue;
				}
				if (C == '>' && bTag) { bTag = false; continue; }
				if (!bTag) Out += C;
			}
			Out.ReplaceInline(TEXT("&lt;"), TEXT("<"));
			Out.ReplaceInline(TEXT("&gt;"), TEXT(">"));
			Out.ReplaceInline(TEXT("&quot;"), TEXT("\""));
			Out.ReplaceInline(TEXT("&apos;"), TEXT("'"));
			Out.ReplaceInline(TEXT("&nbsp;"), TEXT(" "));
			Out.ReplaceInline(TEXT("&amp;"), TEXT("&"));
			if (Out.EndsWith(TEXT("\r"))) Out.LeftChopInline(1);
			return Out;
		}

		FVector2f MeasureText(FMoviePlayer::FState& S, const FDisplay& D)
		{
			return S.Callbacks().MeasureText ? S.Callbacks().MeasureText(*D.Node) : FVector2f::ZeroVector;
		}

		/** A field that sizes itself to its text (autoSize): its box follows. */
		void ApplyAutoSize(FMoviePlayer::FState& S, FDisplay& D)
		{
			if (D.AutoSize == TEXT("none") || !D.Node->IsText()) return;
			const FVector2f Measured = MeasureText(S, D);
			const FVector2f Size = Measured + FVector2f(4.f, 4.f);
			FSwfEditText& T = D.Node->EditTextForWrite();
			if (!T.Bounds.bIsValid) T.Bounds = FBox2f(FVector2f::ZeroVector, FVector2f::ZeroVector);
			// (No text yet: the width it was given stays, as the field sizes itself to text it gets later; a field
			// given a width, then autoSize, then wordWrap and its text, keeps that width.)
			if (!T.bWordWrap && Measured.X > 0.f)
			{
				if (D.AutoSize == TEXT("right")) T.Bounds.Min.X = T.Bounds.Max.X - Size.X;
				else if (D.AutoSize == TEXT("center"))
				{
					const float Mid = (T.Bounds.Min.X + T.Bounds.Max.X) * 0.5f;
					T.Bounds.Min.X = Mid - Size.X * 0.5f;
					T.Bounds.Max.X = Mid + Size.X * 0.5f;
				}
				else T.Bounds.Max.X = T.Bounds.Min.X + Size.X;
			}
			T.Bounds.Max.Y = T.Bounds.Min.Y + Size.Y;
		}

		/** Applies a TextFormat's set fields to a field (to all of its text: ranges aren't kept). */
		void ApplyFormat(FVm& Vm, FDisplay& D, const FValue& Format)
		{
			if (!Format.IsObject() || !D.Node->IsText()) return;
			FSwfEditText& T = D.Node->EditTextForWrite();
			const FValue Color = Vm.Get(Format, TEXT("color"));
			if (!Color.IsNullish())
			{
				T.Color = ColorOf(Vm.ToUInt(Color));
				D.Node->SetTextColor(T.Color);
			}
			const FValue Size = Vm.Get(Format, TEXT("size"));
			if (!Size.IsNullish()) T.Height = float(Vm.ToNumber(Size));
			const FValue Font = Vm.Get(Format, TEXT("font"));
			if (!Font.IsNullish()) { T.FontClass = Vm.ToString(Font); T.Font = 0; }
			const FValue Align = Vm.Get(Format, TEXT("align"));
			if (!Align.IsNullish())
			{
				const FString A = Vm.ToString(Align);
				T.Align = A == TEXT("right") || A == TEXT("end") ? 1 : A == TEXT("center") ? 2 : A == TEXT("justify") ? 3 : 0;
			}
			const FValue Leading = Vm.Get(Format, TEXT("leading"));
			if (!Leading.IsNullish()) T.Leading = float(Vm.ToNumber(Leading));
			const FValue Left = Vm.Get(Format, TEXT("leftMargin"));
			if (!Left.IsNullish()) T.LeftMargin = float(Vm.ToNumber(Left));
			const FValue Right = Vm.Get(Format, TEXT("rightMargin"));
			if (!Right.IsNullish()) T.RightMargin = float(Vm.ToNumber(Right));
			const FValue Indent = Vm.Get(Format, TEXT("indent"));
			if (!Indent.IsNullish()) T.Indent = float(Vm.ToNumber(Indent));
		}

		FValue FormatOf(FVm& Vm, FMoviePlayer::FState& S, const FDisplay& D)
		{
			FObject* F = Vm.Construct(S.TextFormat);
			const FSwfEditText* T = D.Node->GetEditText();
			if (!F || !T) return FValue::Object(F);
			const FValue V = FValue::Object(F);
			Vm.Set(V, TEXT("font"), FValue::String(T->FontClass.IsEmpty() ? FString(TEXT("$MAIN_Font")) : T->FontClass));
			Vm.Set(V, TEXT("size"), FValue::Number(T->Height));
			Vm.Set(V, TEXT("color"), FValue::Number(double(RgbOf(D.Node->GetTextColor().Get(T->Color)))));
			static const TCHAR* Aligns[] = { TEXT("left"), TEXT("right"), TEXT("center"), TEXT("justify") };
			Vm.Set(V, TEXT("align"), FValue::String(Aligns[FMath::Min<int32>(T->Align, 3)]));
			Vm.Set(V, TEXT("leading"), FValue::Number(T->Leading));
			Vm.Set(V, TEXT("leftMargin"), FValue::Number(T->LeftMargin));
			Vm.Set(V, TEXT("rightMargin"), FValue::Number(T->RightMargin));
			Vm.Set(V, TEXT("indent"), FValue::Number(T->Indent));
			Vm.Set(V, TEXT("bold"), FValue::Bool(false));
			Vm.Set(V, TEXT("italic"), FValue::Bool(false));
			Vm.Set(V, TEXT("underline"), FValue::Bool(false));
			return V;
		}

		// ---------------------------------------------------------------------------------------------- Graphics
		struct FGraphicsState
		{
			TWeakPtr<FSwfNode> Node;
			int32 Fill = INDEX_NONE, Line = INDEX_NONE;
			int32 PathIndex = INDEX_NONE;
			FVector2f Pen = FVector2f::ZeroVector, Start = FVector2f::ZeroVector;
			bool bOpen = false;
		};
		const void* GraphicsTag() { static int32 Tag; return &Tag; }
		uint32 GDrawGeneration = 1;

		FSwfShape* Drawn(FGraphicsState& G)
		{
			const TSharedPtr<FSwfNode> N = G.Node.Pin();
			if (!N) return nullptr;
			if (!N->Drawn) N->Drawn = MakeShared<FSwfShape>();
			N->Drawn->Generation = ++GDrawGeneration;
			return N->Drawn.Get();
		}

		void Grow(FSwfShape& S, const FVector2f& P, float Pad)
		{
			S.Bounds += FBox2f(P - FVector2f(Pad), P + FVector2f(Pad));
		}

		float LinePad(FSwfShape& S, const FGraphicsState& G)
		{
			return S.Lines.IsValidIndex(G.Line) ? S.Lines[G.Line].Width * 0.5f : 0.f;
		}

		/** Ends the subpath: a fill is closed back to where it began. */
		void ClosePath(FGraphicsState& G)
		{
			if (G.bOpen && G.Fill != INDEX_NONE && !G.Pen.Equals(G.Start, 1e-4f))
			{
				if (FSwfShape* S = Drawn(G))
				{
					FSwfPath P;
					P.Fill1 = G.Fill;
					P.Edges.Add({ G.Pen, G.Pen, G.Start, false });
					S->Paths.Add(MoveTemp(P));
				}
			}
			G.bOpen = false;
			G.PathIndex = INDEX_NONE;
			G.Pen = G.Start;
		}

		void Edge(FGraphicsState& G, const FVector2f& Control, const FVector2f& To, bool bCurve)
		{
			FSwfShape* S = Drawn(G);
			if (!S) return;
			if (G.Fill == INDEX_NONE && G.Line == INDEX_NONE) { G.Pen = To; return; }
			if (!G.bOpen) { G.Start = G.Pen; G.bOpen = true; }
			if (G.PathIndex == INDEX_NONE)
			{
				FSwfPath P;
				P.Fill1 = G.Fill;
				P.Line = G.Line;
				G.PathIndex = S->Paths.Add(MoveTemp(P));
			}
			S->Paths[G.PathIndex].Edges.Add({ G.Pen, bCurve ? Control : G.Pen, To, bCurve });
			const float Pad = LinePad(*S, G);
			Grow(*S, G.Pen, Pad);
			Grow(*S, To, Pad);
			if (bCurve) Grow(*S, Control, Pad);
			G.Pen = To;
		}

		void MoveTo(FGraphicsState& G, const FVector2f& P)
		{
			ClosePath(G);
			G.Pen = G.Start = P;
		}

		void Ellipse(FGraphicsState& G, float X, float Y, float W, float H)
		{
			const float RX = W * 0.5f, RY = H * 0.5f, CX = X + RX, CY = Y + RY;
			const float K = 1.f / std::cos(PI / 8.f);
			MoveTo(G, FVector2f(CX + RX, CY));
			for (int32 i = 1; i <= 8; ++i)
			{
				const float A0 = (i - 0.5f) * PI / 4.f, A1 = i * PI / 4.f;
				Edge(G, FVector2f(CX + RX * K * std::cos(A0), CY + RY * K * std::sin(A0)), FVector2f(CX + RX * std::cos(A1), CY + RY * std::sin(A1)), true);
			}
			ClosePath(G);
		}

		void RoundRect(FGraphicsState& G, float X, float Y, float W, float H, float TL, float TR, float BL, float BR)
		{
			auto R = [&](float V) { return FMath::Clamp(V, 0.f, FMath::Min(W, H) * 0.5f); };
			TL = R(TL); TR = R(TR); BL = R(BL); BR = R(BR);
			MoveTo(G, FVector2f(X + TL, Y));
			Edge(G, FVector2f(), FVector2f(X + W - TR, Y), false);
			if (TR > 0) Edge(G, FVector2f(X + W, Y), FVector2f(X + W, Y + TR), true);
			Edge(G, FVector2f(), FVector2f(X + W, Y + H - BR), false);
			if (BR > 0) Edge(G, FVector2f(X + W, Y + H), FVector2f(X + W - BR, Y + H), true);
			Edge(G, FVector2f(), FVector2f(X + BL, Y + H), false);
			if (BL > 0) Edge(G, FVector2f(X, Y + H), FVector2f(X, Y + H - BL), true);
			Edge(G, FVector2f(), FVector2f(X, Y + TL), false);
			if (TL > 0) Edge(G, FVector2f(X, Y), FVector2f(X + TL, Y), true);
			ClosePath(G);
		}
	}

	FValue GraphicsFor(FVm& Vm, FMoviePlayer::FState& S, FDisplay& D)
	{
		if (D.Graphics.IsObject()) return D.Graphics;
		FNativeObject* G = static_cast<FNativeObject*>(Vm.Construct(S.Graphics));
		if (!G) return FValue::Null();
		TSharedPtr<FGraphicsState> State = MakeShared<FGraphicsState>();
		State->Node = D.Node;
		G->State = State;
		G->StateTag = GraphicsTag();
		G->Refs.Add(FValue::Object(&D));
		D.Graphics = FValue::Object(G);
		return D.Graphics;
	}

	void DefineEventClasses(FVm& Vm, FMoviePlayer::FState& S)
	{
		// ---------------------------------------------------------------- EventDispatcher
		Vm.EventDispatcherClass = Vm.DefineClass(TEXT("flash.events"), TEXT("EventDispatcher"), Vm.ObjectClass,
			[](FVm& V, FClass* C) -> FObject* { return V.New<FDispatcher>(C); });
		FClass* Ed = Vm.EventDispatcherClass;
		Vm.DefineClass(TEXT("flash.events"), TEXT("IEventDispatcher"), nullptr)->bInterface = true;
		Vm.DefineMethod(Ed, TEXT("addEventListener"), [&S](FVm& V, const FValue& This, FArgs Args)
		{
			FDispatcher* D = AsDispatcher(This);
			if (!D) return FValue();
			const FString Type = V.ToString(Arg(Args, 0));
			const FValue Fn = Arg(Args, 1);
			if (!Fn.IsObject())
			{
				V.ThrowError(TEXT("TypeError"), TEXT("Error #2007: Parameter listener must be non-null."), 2007);
				return FValue();
			}
			FDispatcher::FListener L;
			L.Function = Fn;
			L.bCapture = FVm::ToBoolean(Arg(Args, 2));
			L.Priority = V.ToInt(Arg(Args, 3));
			TArray<FDispatcher::FListener>& List = D->Listeners.FindOrAdd(Type);
			if (List.ContainsByPredicate([&](const FDispatcher::FListener& X) { return X.bCapture == L.bCapture && V.StrictEquals(X.Function, Fn); })) return FValue();
			int32 At = 0;
			while (At < List.Num() && List[At].Priority >= L.Priority) ++At;
			List.Insert(L, At);
			if (D->Kind == EKind::Display && IsFrameEvent(Type)) S.UpdateFrameListener(static_cast<FDisplay*>(D));
			return FValue();
		});
		Vm.DefineMethod(Ed, TEXT("removeEventListener"), [&S](FVm& V, const FValue& This, FArgs Args)
		{
			FDispatcher* D = AsDispatcher(This);
			if (!D) return FValue();
			const FString Type = V.ToString(Arg(Args, 0));
			const bool bCapture = FVm::ToBoolean(Arg(Args, 2));
			if (TArray<FDispatcher::FListener>* List = D->Listeners.Find(Type))
			{
				List->RemoveAll([&](const FDispatcher::FListener& X) { return X.bCapture == bCapture && V.StrictEquals(X.Function, Arg(Args, 1)); });
				if (!List->Num()) D->Listeners.Remove(Type);
			}
			if (D->Kind == EKind::Display && IsFrameEvent(Type)) S.UpdateFrameListener(static_cast<FDisplay*>(D));
			return FValue();
		});
		Vm.DefineMethod(Ed, TEXT("hasEventListener"), [](FVm& V, const FValue& This, FArgs Args)
		{
			return FValue::Bool(Listens(This.AsObject(), V.ToString(Arg(Args, 0))));
		});
		Vm.DefineMethod(Ed, TEXT("willTrigger"), [](FVm& V, const FValue& This, FArgs Args)
		{
			const FString Type = V.ToString(Arg(Args, 0));
			if (Listens(This.AsObject(), Type)) return FValue::Bool(true);
			if (FDisplay* D = AsDisplay(This); D && D->Node)
			{
				for (FSwfNode* P = D->Node->GetParent(); P; P = P->GetParent())
				{
					if (P->ScriptObject && Listens(static_cast<FObject*>(P->ScriptObject), Type)) return FValue::Bool(true);
				}
			}
			return FValue::Bool(false);
		});
		Vm.DefineMethod(Ed, TEXT("dispatchEvent"), [&S](FVm& V, const FValue& This, FArgs Args)
		{
			FObject* T = This.AsObject();
			if (!Arg(Args, 0).IsObject())
			{
				V.ThrowError(TEXT("TypeError"), TEXT("Error #2007: Parameter event must be non-null."), 2007);
				return FValue();
			}
			return FValue::Bool(S.Dispatch(T, Arg(Args, 0)));
		});

		// ---------------------------------------------------------------- Event
		S.Event = Vm.DefineClass(TEXT("flash.events"), TEXT("Event"), Vm.ObjectClass);
		FClass* Ev = S.Event;
		S.EvType = Vm.DefineField(Ev, TEXT("type"), FValue::String(FString()), ESlotType::String);
		S.EvBubbles = Vm.DefineField(Ev, TEXT("bubbles"), FValue::Bool(false), ESlotType::Boolean);
		S.EvCancelable = Vm.DefineField(Ev, TEXT("cancelable"), FValue::Bool(false), ESlotType::Boolean);
		S.EvTarget = Vm.DefineField(Ev, TEXT("target"), FValue::Null());
		S.EvCurrentTarget = Vm.DefineField(Ev, TEXT("currentTarget"), FValue::Null());
		S.EvPhase = Vm.DefineField(Ev, TEXT("eventPhase"), FValue::Int(0), ESlotType::UInt);
		S.EvFlags = Vm.DefineField(Ev, TEXT("$flags"), FValue::Int(0), ESlotType::Int);
		auto EventInit = [&S](FVm& V, const FValue& This, FArgs Args)
		{
			if (FObject* O = This.AsObject(); O && O->Slots.IsValidIndex(S.EvFlags))
			{
				O->Slots[S.EvType] = FValue::String(V.ToString(Arg(Args, 0)));
				O->Slots[S.EvBubbles] = FValue::Bool(FVm::ToBoolean(Arg(Args, 1)));
				O->Slots[S.EvCancelable] = FValue::Bool(FVm::ToBoolean(Arg(Args, 2)));
			}
			return FValue();
		};
		Vm.SetConstructor(Ev, EventInit);
		auto SetFlag = [&S](const FValue& This, int32 Flag)
		{
			if (FObject* O = This.AsObject(); O && O->Slots.IsValidIndex(S.EvFlags))
			{
				const int32 Old = O->Slots[S.EvFlags].Type == EType::Int ? O->Slots[S.EvFlags].I : 0;
				O->Slots[S.EvFlags] = FValue::Int(Old | Flag);
			}
		};
		Vm.DefineMethod(Ev, TEXT("stopPropagation"), [SetFlag](FVm&, const FValue& This, FArgs) { SetFlag(This, StopPropagation); return FValue(); });
		Vm.DefineMethod(Ev, TEXT("stopImmediatePropagation"), [SetFlag](FVm&, const FValue& This, FArgs) { SetFlag(This, StopPropagation | StopImmediate); return FValue(); });
		Vm.DefineMethod(Ev, TEXT("preventDefault"), [SetFlag, &S](FVm& V, const FValue& This, FArgs)
		{
			FObject* O = This.AsObject();
			if (O && O->Slots.IsValidIndex(S.EvCancelable) && FVm::ToBoolean(O->Slots[S.EvCancelable])) SetFlag(This, DefaultPrevented);
			return FValue();
		});
		Vm.DefineMethod(Ev, TEXT("isDefaultPrevented"), [&S](FVm& V, const FValue& This, FArgs)
		{
			FObject* O = This.AsObject();
			return FValue::Bool(O && O->Slots.IsValidIndex(S.EvFlags) && (V.ToInt(O->Slots[S.EvFlags]) & DefaultPrevented));
		});
		Vm.DefineMethod(Ev, TEXT("clone"), [&S](FVm& V, const FValue& This, FArgs)
		{
			FObject* O = This.AsObject();
			if (!O || !O->Class) return FValue::Null();
			const FValue Args[3] = { O->Slots[S.EvType], O->Slots[S.EvBubbles], O->Slots[S.EvCancelable] };
			FObject* C = V.Construct(O->Class, Args);
			if (!C) return FValue::Null();
			if (C->Slots.Num() == O->Slots.Num()) C->Slots = O->Slots;
			C->Slots[S.EvTarget] = FValue::Null();
			C->Slots[S.EvCurrentTarget] = FValue::Null();
			C->Slots[S.EvFlags] = FValue::Int(0);
			return FValue::Object(C);
		});
		Vm.DefineMethod(Ev, TEXT("toString"), [&S](FVm& V, const FValue& This, FArgs)
		{
			FObject* O = This.AsObject();
			if (!O) return FValue::String(TEXT("[Event]"));
			return FValue::String(FString::Printf(TEXT("[%s type=\"%s\" bubbles=%s cancelable=%s eventPhase=%d]"), O->Class ? *O->Class->Name : TEXT("Event"),
				*V.ToString(O->Slots[S.EvType]), *V.ToString(O->Slots[S.EvBubbles]), *V.ToString(O->Slots[S.EvCancelable]), V.ToInt(O->Slots[S.EvPhase])));
		});
		Vm.DefineMethod(Ev, TEXT("formatToString"), [](FVm& V, const FValue& This, FArgs Args)
		{
			FString Out = TEXT("[") + V.ToString(Arg(Args, 0));
			for (int32 i = 1; i < Args.Num(); ++i)
			{
				const FString Name = V.ToString(Args[i]);
				Out += FString::Printf(TEXT(" %s=%s"), *Name, *V.ToString(V.Get(This, Name)));
			}
			return FValue::String(Out + TEXT("]"));
		});
		auto Consts = [&Vm](FClass* C, std::initializer_list<TPair<const TCHAR*, const TCHAR*>> List)
		{
			for (const TPair<const TCHAR*, const TCHAR*>& P : List) Vm.DefineStaticConst(C, P.Key, FValue::String(P.Value));
		};
		Consts(Ev, { {TEXT("ACTIVATE"), TEXT("activate")}, {TEXT("ADDED"), TEXT("added")}, {TEXT("ADDED_TO_STAGE"), TEXT("addedToStage")},
			{TEXT("CANCEL"), TEXT("cancel")}, {TEXT("CHANGE"), TEXT("change")}, {TEXT("CLEAR"), TEXT("clear")}, {TEXT("CLOSE"), TEXT("close")},
			{TEXT("COMPLETE"), TEXT("complete")}, {TEXT("CONNECT"), TEXT("connect")}, {TEXT("COPY"), TEXT("copy")}, {TEXT("CUT"), TEXT("cut")},
			{TEXT("DEACTIVATE"), TEXT("deactivate")}, {TEXT("ENTER_FRAME"), TEXT("enterFrame")}, {TEXT("EXIT_FRAME"), TEXT("exitFrame")},
			{TEXT("FRAME_CONSTRUCTED"), TEXT("frameConstructed")}, {TEXT("FULLSCREEN"), TEXT("fullScreen")}, {TEXT("ID3"), TEXT("id3")},
			{TEXT("INIT"), TEXT("init")}, {TEXT("MOUSE_LEAVE"), TEXT("mouseLeave")}, {TEXT("OPEN"), TEXT("open")}, {TEXT("PASTE"), TEXT("paste")},
			{TEXT("REMOVED"), TEXT("removed")}, {TEXT("REMOVED_FROM_STAGE"), TEXT("removedFromStage")}, {TEXT("RENDER"), TEXT("render")},
			{TEXT("RESIZE"), TEXT("resize")}, {TEXT("SCROLL"), TEXT("scroll")}, {TEXT("SELECT"), TEXT("select")}, {TEXT("SELECT_ALL"), TEXT("selectAll")},
			{TEXT("SOUND_COMPLETE"), TEXT("soundComplete")}, {TEXT("TAB_CHILDREN_CHANGE"), TEXT("tabChildrenChange")},
			{TEXT("TAB_ENABLED_CHANGE"), TEXT("tabEnabledChange")}, {TEXT("TAB_INDEX_CHANGE"), TEXT("tabIndexChange")}, {TEXT("UNLOAD"), TEXT("unload")} });
		Vm.DefineClass(TEXT("flash.events"), TEXT("EventPhase"), Vm.ObjectClass);
		{
			FClass* P = Vm.FindClass(TEXT("flash.events.EventPhase"));
			Vm.DefineStaticConst(P, TEXT("CAPTURING_PHASE"), FValue::Int(1));
			Vm.DefineStaticConst(P, TEXT("AT_TARGET"), FValue::Int(2));
			Vm.DefineStaticConst(P, TEXT("BUBBLING_PHASE"), FValue::Int(3));
		}

		/** A subclass of Event whose constructor takes (type, bubbles, cancelable, then its own fields in order). */
		auto Sub = [&Vm, &S, EventInit](FClass* Super, const TCHAR* Package, const TCHAR* Name, TArray<TPair<const TCHAR*, FValue>> Fields) -> FClass*
		{
			FClass* C = Vm.DefineClass(Package, Name, Super);
			TArray<int32> Slots;
			for (const TPair<const TCHAR*, FValue>& F : Fields) Slots.Add(Vm.DefineField(C, F.Key, F.Value));
			// Fields of the super class (past Event's) come first in the arguments.
			TArray<int32> All;
			for (int32 i = S.Event->Instance->NumSlots(); i < Super->Instance->NumSlots(); ++i) All.Add(i);
			All.Append(Slots);
			Vm.SetConstructor(C, [EventInit, All](FVm& V, const FValue& This, FArgs Args)
			{
				EventInit(V, This, Args);
				FObject* O = This.AsObject();
				if (!O) return FValue();
				for (int32 i = 0; i < All.Num(); ++i)
				{
					if (Args.IsValidIndex(3 + i) && O->Slots.IsValidIndex(All[i])) O->Slots[All[i]] = Args[3 + i];
				}
				return FValue();
			});
			return C;
		};
		const FValue Zero = FValue::Int(0), False = FValue::Bool(false), Null = FValue::Null(), Empty = FValue::String(FString());
		S.MouseEvent = Sub(Ev, TEXT("flash.events"), TEXT("MouseEvent"), { {TEXT("localX"), Zero}, {TEXT("localY"), Zero}, {TEXT("relatedObject"), Null},
			{TEXT("ctrlKey"), False}, {TEXT("altKey"), False}, {TEXT("shiftKey"), False}, {TEXT("buttonDown"), False}, {TEXT("delta"), Zero},
			{TEXT("commandKey"), False}, {TEXT("controlKey"), False}, {TEXT("clickCount"), Zero}, {TEXT("stageX"), Zero}, {TEXT("stageY"), Zero},
			{TEXT("isRelatedObjectInaccessible"), False}, {TEXT("mouseIdx"), Zero}, {TEXT("buttonIdx"), Zero}, {TEXT("nestingIdx"), Zero} });
		Vm.DefineMethod(S.MouseEvent, TEXT("updateAfterEvent"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Consts(S.MouseEvent, { {TEXT("CLICK"), TEXT("click")}, {TEXT("DOUBLE_CLICK"), TEXT("doubleClick")}, {TEXT("MOUSE_DOWN"), TEXT("mouseDown")},
			{TEXT("MOUSE_MOVE"), TEXT("mouseMove")}, {TEXT("MOUSE_OUT"), TEXT("mouseOut")}, {TEXT("MOUSE_OVER"), TEXT("mouseOver")},
			{TEXT("MOUSE_UP"), TEXT("mouseUp")}, {TEXT("MOUSE_WHEEL"), TEXT("mouseWheel")}, {TEXT("ROLL_OUT"), TEXT("rollOut")},
			{TEXT("ROLL_OVER"), TEXT("rollOver")}, {TEXT("RIGHT_CLICK"), TEXT("rightClick")}, {TEXT("RIGHT_MOUSE_DOWN"), TEXT("rightMouseDown")},
			{TEXT("RIGHT_MOUSE_UP"), TEXT("rightMouseUp")}, {TEXT("MIDDLE_CLICK"), TEXT("middleClick")}, {TEXT("MIDDLE_MOUSE_DOWN"), TEXT("middleMouseDown")},
			{TEXT("MIDDLE_MOUSE_UP"), TEXT("middleMouseUp")}, {TEXT("RELEASE_OUTSIDE"), TEXT("releaseOutside")} });
		S.KeyboardEvent = Sub(Ev, TEXT("flash.events"), TEXT("KeyboardEvent"), { {TEXT("charCode"), Zero}, {TEXT("keyCode"), Zero}, {TEXT("keyLocation"), Zero},
			{TEXT("ctrlKey"), False}, {TEXT("altKey"), False}, {TEXT("shiftKey"), False}, {TEXT("commandKey"), False}, {TEXT("controlKey"), False},
			{TEXT("controllerIdx"), Zero} });
		Consts(S.KeyboardEvent, { {TEXT("KEY_DOWN"), TEXT("keyDown")}, {TEXT("KEY_UP"), TEXT("keyUp")} });
		Vm.DefineMethod(S.KeyboardEvent, TEXT("updateAfterEvent"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		S.FocusEvent = Sub(Ev, TEXT("flash.events"), TEXT("FocusEvent"), { {TEXT("relatedObject"), Null}, {TEXT("shiftKey"), False}, {TEXT("keyCode"), Zero},
			{TEXT("direction"), FValue::String(TEXT("none"))}, {TEXT("isRelatedObjectInaccessible"), False}, {TEXT("controllerIdx"), Zero} });
		Consts(S.FocusEvent, { {TEXT("FOCUS_IN"), TEXT("focusIn")}, {TEXT("FOCUS_OUT"), TEXT("focusOut")}, {TEXT("KEY_FOCUS_CHANGE"), TEXT("keyFocusChange")},
			{TEXT("MOUSE_FOCUS_CHANGE"), TEXT("mouseFocusChange")} });
		S.TimerEvent = Sub(Ev, TEXT("flash.events"), TEXT("TimerEvent"), {});
		Consts(S.TimerEvent, { {TEXT("TIMER"), TEXT("timer")}, {TEXT("TIMER_COMPLETE"), TEXT("timerComplete")} });
		Vm.DefineMethod(S.TimerEvent, TEXT("updateAfterEvent"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		S.TextEvent = Sub(Ev, TEXT("flash.events"), TEXT("TextEvent"), { {TEXT("text"), Empty} });
		Consts(S.TextEvent, { {TEXT("LINK"), TEXT("link")}, {TEXT("TEXT_INPUT"), TEXT("textInput")} });
		FClass* ErrorEvent = Sub(S.TextEvent, TEXT("flash.events"), TEXT("ErrorEvent"), { {TEXT("errorID"), Zero} });
		Consts(ErrorEvent, { {TEXT("ERROR"), TEXT("error")} });
		S.IOErrorEvent = Sub(ErrorEvent, TEXT("flash.events"), TEXT("IOErrorEvent"), {});
		Consts(S.IOErrorEvent, { {TEXT("IO_ERROR"), TEXT("ioError")} });
		FClass* SecurityErrorEvent = Sub(ErrorEvent, TEXT("flash.events"), TEXT("SecurityErrorEvent"), {});
		Consts(SecurityErrorEvent, { {TEXT("SECURITY_ERROR"), TEXT("securityError")} });
		S.ProgressEvent = Sub(Ev, TEXT("flash.events"), TEXT("ProgressEvent"), { {TEXT("bytesLoaded"), Zero}, {TEXT("bytesTotal"), Zero} });
		Consts(S.ProgressEvent, { {TEXT("PROGRESS"), TEXT("progress")}, {TEXT("SOCKET_DATA"), TEXT("socketData")} });
		FClass* HttpStatus = Sub(Ev, TEXT("flash.events"), TEXT("HTTPStatusEvent"), { {TEXT("status"), Zero} });
		Consts(HttpStatus, { {TEXT("HTTP_STATUS"), TEXT("httpStatus")}, {TEXT("HTTP_RESPONSE_STATUS"), TEXT("httpResponseStatus")} });
		FClass* DataEvent = Sub(S.TextEvent, TEXT("flash.events"), TEXT("DataEvent"), { {TEXT("data"), Empty} });
		Consts(DataEvent, { {TEXT("DATA"), TEXT("data")}, {TEXT("UPLOAD_COMPLETE_DATA"), TEXT("uploadCompleteData")} });
		// Scaleform's (its extended events carry which controller).
		Sub(S.MouseEvent, TEXT("scaleform.gfx"), TEXT("MouseEventEx"), {});
		Sub(S.FocusEvent, TEXT("scaleform.gfx"), TEXT("FocusEventEx"), {});
		Sub(S.KeyboardEvent, TEXT("scaleform.gfx"), TEXT("KeyboardEventEx"), {});
	}

	void DefineDisplayClasses(FVm& Vm, FMoviePlayer::FState& S)
	{
		auto Alloc = [&S](FVm&, FClass* C) -> FObject* { return S.MakeDisplay(C); };

		// ---------------------------------------------------------------- DisplayObject
		S.DisplayObject = Vm.DefineClass(TEXT("flash.display"), TEXT("DisplayObject"), Vm.EventDispatcherClass, Alloc);
		FClass* Do = S.DisplayObject;
		Vm.DefineClass(TEXT("flash.display"), TEXT("IBitmapDrawable"), nullptr)->bInterface = true;
		Prop(Vm, Do, TEXT("x"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetMatrix().TX); },
			[](FVm& V, FDisplay& D, const FValue& X) { const double N = V.ToNumber(X); if (FMath::IsFinite(N)) D.Node->SetPosition(FVector2f(float(N), D.Node->GetMatrix().TY)); });
		Prop(Vm, Do, TEXT("y"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetMatrix().TY); },
			[](FVm& V, FDisplay& D, const FValue& X) { const double N = V.ToNumber(X); if (FMath::IsFinite(N)) D.Node->SetPosition(FVector2f(D.Node->GetMatrix().TX, float(N))); });
		Prop(Vm, Do, TEXT("scaleX"), [](FVm&, FDisplay& D) { const FSwfMatrix& M = D.Node->GetMatrix(); return FValue::Number(M.A < 0 && M.B == 0 ? -M.ScaleX() : M.ScaleX()); },
			[](FVm& V, FDisplay& D, const FValue& X)
			{
				const double N = V.ToNumber(X);
				if (!FMath::IsFinite(N)) return;
				FSwfMatrix M = D.Node->GetMatrix();
				const float Old = M.ScaleX();
				if (Old > 1e-6f) { const float K = float(N) / Old * (M.A < 0 && M.B == 0 ? -1.f : 1.f); M.A *= K; M.B *= K; }
				else { const float R = FMath::DegreesToRadians(RotationOf(M)); M.A = float(N) * std::cos(R); M.B = float(N) * std::sin(R); }
				D.Node->SetMatrix(M);
			});
		Prop(Vm, Do, TEXT("scaleY"), [](FVm&, FDisplay& D) { const FSwfMatrix& M = D.Node->GetMatrix(); return FValue::Number(M.D < 0 && M.C == 0 ? -M.ScaleY() : M.ScaleY()); },
			[](FVm& V, FDisplay& D, const FValue& X)
			{
				const double N = V.ToNumber(X);
				if (!FMath::IsFinite(N)) return;
				FSwfMatrix M = D.Node->GetMatrix();
				const float Old = M.ScaleY();
				if (Old > 1e-6f) { const float K = float(N) / Old * (M.D < 0 && M.C == 0 ? -1.f : 1.f); M.C *= K; M.D *= K; }
				else { const float R = FMath::DegreesToRadians(RotationOf(M)); M.C = -float(N) * std::sin(R); M.D = float(N) * std::cos(R); }
				D.Node->SetMatrix(M);
			});
		Prop(Vm, Do, TEXT("rotation"), [](FVm&, FDisplay& D) { return FValue::Number(RotationOf(D.Node->GetMatrix())); },
			[](FVm& V, FDisplay& D, const FValue& X)
			{
				double N = V.ToNumber(X);
				if (!FMath::IsFinite(N)) return;
				N = FMath::Fmod(N, 360.0);
				if (N > 180.0) N -= 360.0;
				if (N < -180.0) N += 360.0;
				SetRotationScale(*D.Node, float(N), D.Node->GetMatrix().ScaleX(), D.Node->GetMatrix().ScaleY());
			});
		auto BoundsInParent = [](FDisplay& D) { const FBox2f B = D.Node->GetLocalBounds(); return B.bIsValid ? D.Node->GetMatrix().TransformBox(B) : FBox2f(FVector2f::ZeroVector, FVector2f::ZeroVector); };
		Prop(Vm, Do, TEXT("width"), [BoundsInParent](FVm&, FDisplay& D) { return FValue::Number(BoundsInParent(D).GetSize().X); },
			[](FVm& V, FDisplay& D, const FValue& X)
			{
				const double N = V.ToNumber(X);
				if (!FMath::IsFinite(N) || N < 0) return;
				if (D.Node->IsText())
				{
					FSwfEditText& T = D.Node->EditTextForWrite();
					T.Bounds.Max.X = T.Bounds.Min.X + float(N) / FMath::Max(1e-6f, D.Node->GetMatrix().ScaleX());
					return;
				}
				const FBox2f B = D.Node->GetLocalBounds();
				const float W = B.bIsValid ? B.GetSize().X : 0.f;
				if (W > 1e-6f) D.Node->SetScale(float(N) / W, D.Node->GetMatrix().ScaleY());
			});
		Prop(Vm, Do, TEXT("height"), [BoundsInParent](FVm&, FDisplay& D) { return FValue::Number(BoundsInParent(D).GetSize().Y); },
			[](FVm& V, FDisplay& D, const FValue& X)
			{
				const double N = V.ToNumber(X);
				if (!FMath::IsFinite(N) || N < 0) return;
				if (D.Node->IsText())
				{
					FSwfEditText& T = D.Node->EditTextForWrite();
					T.Bounds.Max.Y = T.Bounds.Min.Y + float(N) / FMath::Max(1e-6f, D.Node->GetMatrix().ScaleY());
					return;
				}
				const FBox2f B = D.Node->GetLocalBounds();
				const float H = B.bIsValid ? B.GetSize().Y : 0.f;
				if (H > 1e-6f) D.Node->SetScale(D.Node->GetMatrix().ScaleX(), float(N) / H);
			});
		Prop(Vm, Do, TEXT("alpha"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetAlpha()); },
			[](FVm& V, FDisplay& D, const FValue& X)
			{
				const double N = V.ToNumber(X);
				FSwfColorTransform C = D.Node->GetColorTransform();
				C.Mul.A = FMath::IsNaN(N) ? 0.f : float(FMath::Clamp(N, 0.0, 1.0));
				D.Node->SetColorTransform(C);
			});
		Prop(Vm, Do, TEXT("visible"), [](FVm&, FDisplay& D) { return FValue::Bool(D.Node->IsVisible()); },
			[](FVm&, FDisplay& D, const FValue& X) { D.Node->SetVisible(FVm::ToBoolean(X)); });
		Prop(Vm, Do, TEXT("name"), [](FVm&, FDisplay& D) { return FValue::String(D.Node->GetName()); },
			[](FVm& V, FDisplay& D, const FValue& X) { D.Node->SetName(V.ToString(X)); });
		Prop(Vm, Do, TEXT("parent"), [&S](FVm&, FDisplay& D)
		{
			// (A foreign tree's top is the stage's child to the scripts.)
			if (!D.Node->GetParent() && S.ForeignRoots.Contains(&D)) return FValue::Object(S.Stage);
			return FValue::Object(S.ObjectFor(D.Node->GetParent()));
		});
		Prop(Vm, Do, TEXT("stage"), [&S](FVm&, FDisplay& D) { return S.IsOnStage(D.Node.Get()) ? FValue::Object(S.Stage) : FValue::Null(); });
		Prop(Vm, Do, TEXT("root"), [&S](FVm&, FDisplay& D)
		{
			// (A foreign tree's clips have its top as their root: HUDMenu for the HUD's.)
			if (FDisplay* Foreign = S.ForeignRootOf(D.Node.Get())) return FValue::Object(Foreign);
			if (S.Root && S.IsOnStage(D.Node.Get())) return FValue::Object(S.Root);
			// (The main timeline's children are made while it is: until it's done, it's the topmost under the stage.)
			const FSwfNode* StageNode = S.Player.GetStageNode().Get();
			FSwfNode* Top = D.Node.Get();
			while (Top->GetParent() && Top->GetParent() != StageNode) Top = Top->GetParent();
			return FValue::Object(S.ObjectFor(Top));
		});
		Prop(Vm, Do, TEXT("mouseX"), [&S](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetConcatenatedMatrix().Inverse().Transform(S.Player.GetMousePosition()).X); });
		Prop(Vm, Do, TEXT("mouseY"), [&S](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetConcatenatedMatrix().Inverse().Transform(S.Player.GetMousePosition()).Y); });
		Prop(Vm, Do, TEXT("mask"), [](FVm&, FDisplay& D) { return D.MaskObject.IsObject() ? D.MaskObject : FValue::Null(); },
			[](FVm&, FDisplay& D, const FValue& X)
			{
				if (FDisplay* Old = AsDisplay(D.MaskObject); Old && Old->Node) Old->Node->bIsMask = false;
				FDisplay* M = AsDisplay(X);
				D.MaskObject = M ? X : FValue::Null();
				D.Node->Mask = M ? M->Node : nullptr;
				if (M && M->Node) M->Node->bIsMask = true;
			});
		ValueProp(Vm, Do, TEXT("filters"), &FDisplay::Filters);
		ValueProp(Vm, Do, TEXT("scrollRect"), &FDisplay::ScrollRect);
		Prop(Vm, Do, TEXT("scale9Grid"), [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, Do, TEXT("opaqueBackground"), [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, Do, TEXT("accessibilityProperties"), [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});
		BoolProp(Vm, Do, TEXT("cacheAsBitmap"), &FDisplay::bCacheAsBitmap);
		Prop(Vm, Do, TEXT("blendMode"), [](FVm&, FDisplay& D) { return FValue::String(D.BlendMode); }, [](FVm& V, FDisplay& D, const FValue& X) { D.BlendMode = V.ToString(X); });
		for (const TPair<const TCHAR*, double FDisplay::*>& P : TArray<TPair<const TCHAR*, double FDisplay::*>>{ {TEXT("z"), &FDisplay::Z}, {TEXT("rotationX"), &FDisplay::RotationX},
			{TEXT("rotationY"), &FDisplay::RotationY}, {TEXT("scaleZ"), &FDisplay::ScaleZ} })
		{
			double FDisplay::* M = P.Value;
			Prop(Vm, Do, P.Key, [M](FVm&, FDisplay& D) { return FValue::Number(D.*M); }, [M](FVm& V, FDisplay& D, const FValue& X) { D.*M = V.ToNumber(X); });
		}
		Prop(Vm, Do, TEXT("rotationZ"), [](FVm&, FDisplay& D) { return FValue::Number(RotationOf(D.Node->GetMatrix())); },
			[](FVm& V, FDisplay& D, const FValue& X) { SetRotationScale(*D.Node, float(V.ToNumber(X)), D.Node->GetMatrix().ScaleX(), D.Node->GetMatrix().ScaleY()); });
		Prop(Vm, Do, TEXT("transform"), [&S](FVm& V, FDisplay& D)
		{
			FObject* T = V.Construct(S.Transform);
			if (FNativeObject* N = T && T->Kind == EKind::Native ? static_cast<FNativeObject*>(T) : nullptr) N->Refs.Add(FValue::Object(&D));
			return FValue::Object(T);
		}, [](FVm& V, FDisplay& D, const FValue& X)
		{
			const FValue M = V.Get(X, TEXT("matrix"));
			if (M.IsObject()) D.Node->SetMatrix(MatrixOf(V, M));
			const FValue C = V.Get(X, TEXT("colorTransform"));
			if (C.IsObject()) D.Node->SetColorTransform(ColorTransformOf(V, C));
		});
		Prop(Vm, Do, TEXT("loaderInfo"), [&S](FVm& V, FDisplay& D)
		{
			if (D.LoaderInfo.IsObject()) return D.LoaderInfo;
			if (&D != S.Root && S.Root) return V.Get(FValue::Object(S.Root), TEXT("loaderInfo"));
			FObject* L = V.Construct(S.LoaderInfoClass);
			if (!L) return FValue::Null();
			const FValue LV = FValue::Object(L);
			const FSwfMovie& M = D.Node->GetMovie();
			V.Set(LV, TEXT("url"), FValue::String(M.Path));
			V.Set(LV, TEXT("content"), FValue::Object(&D));
			V.Set(LV, TEXT("width"), FValue::Number(M.StageSize.X));
			V.Set(LV, TEXT("height"), FValue::Number(M.StageSize.Y));
			V.Set(LV, TEXT("frameRate"), FValue::Number(M.FrameRate));
			V.Set(LV, TEXT("swfVersion"), FValue::Int(M.Version));
			D.LoaderInfo = LV;
			return LV;
		});
		auto BoundsIn = [&S](FDisplay& D, const FValue& Target, bool bAll) -> FBox2f
		{
			FBox2f B = D.Node->GetLocalBounds(bAll);
			if (!B.bIsValid) B = FBox2f(FVector2f::ZeroVector, FVector2f::ZeroVector);
			FSwfMatrix M = D.Node->GetConcatenatedMatrix();
			if (FDisplay* T = AsDisplay(Target); T && T->Node) M = T->Node->GetConcatenatedMatrix().Inverse() * M;
			return M.TransformBox(B);
		};
		Method(Vm, Do, TEXT("getBounds"), [BoundsIn](FVm& V, FDisplay& D, FArgs Args) { return NewRectangle(V, BoundsIn(D, Arg(Args, 0), true)); });
		Method(Vm, Do, TEXT("getRect"), [BoundsIn](FVm& V, FDisplay& D, FArgs Args) { return NewRectangle(V, BoundsIn(D, Arg(Args, 0), true)); });
		auto PointOf = [](FVm& V, const FValue& P) { return FVector2f(float(V.ToNumber(V.Get(P, TEXT("x")))), float(V.ToNumber(V.Get(P, TEXT("y"))))); };
		Method(Vm, Do, TEXT("localToGlobal"), [PointOf](FVm& V, FDisplay& D, FArgs Args) { return NewPoint(V, D.Node->GetConcatenatedMatrix().Transform(PointOf(V, Arg(Args, 0)))); });
		Method(Vm, Do, TEXT("globalToLocal"), [PointOf](FVm& V, FDisplay& D, FArgs Args) { return NewPoint(V, D.Node->GetConcatenatedMatrix().Inverse().Transform(PointOf(V, Arg(Args, 0)))); });
		Method(Vm, Do, TEXT("local3DToGlobal"), [PointOf](FVm& V, FDisplay& D, FArgs Args) { return NewPoint(V, D.Node->GetConcatenatedMatrix().Transform(PointOf(V, Arg(Args, 0)))); });
		Method(Vm, Do, TEXT("hitTestPoint"), [BoundsIn](FVm& V, FDisplay& D, FArgs Args)
		{
			const FVector2f P(float(V.ToNumber(Arg(Args, 0))), float(V.ToNumber(Arg(Args, 1))));
			return FValue::Bool(BoundsIn(D, FValue::Null(), false).IsInsideOrOn(P));
		});
		Method(Vm, Do, TEXT("hitTestObject"), [BoundsIn](FVm& V, FDisplay& D, FArgs Args)
		{
			FDisplay* O = AsDisplay(Arg(Args, 0));
			return FValue::Bool(O && O->Node && BoundsIn(D, FValue::Null(), false).Intersect(BoundsIn(*O, FValue::Null(), false)));
		});

		// ---------------------------------------------------------------- InteractiveObject
		S.InteractiveObject = Vm.DefineClass(TEXT("flash.display"), TEXT("InteractiveObject"), Do);
		FClass* Io = S.InteractiveObject;
		BoolProp(Vm, Io, TEXT("mouseEnabled"), &FDisplay::bMouseEnabled);
		BoolProp(Vm, Io, TEXT("doubleClickEnabled"), &FDisplay::bDoubleClick);
		BoolProp(Vm, Io, TEXT("tabEnabled"), &FDisplay::bTabEnabled);
		Prop(Vm, Io, TEXT("tabIndex"), [](FVm&, FDisplay& D) { return FValue::Int(D.TabIndex); }, [](FVm& V, FDisplay& D, const FValue& X) { D.TabIndex = V.ToInt(X); });
		Prop(Vm, Io, TEXT("focusRect"), [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, Io, TEXT("contextMenu"), [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});

		// ---------------------------------------------------------------- DisplayObjectContainer
		S.Container = Vm.DefineClass(TEXT("flash.display"), TEXT("DisplayObjectContainer"), Io);
		FClass* Dc = S.Container;
		BoolProp(Vm, Dc, TEXT("mouseChildren"), &FDisplay::bMouseChildren);
		BoolProp(Vm, Dc, TEXT("tabChildren"), &FDisplay::bTabChildren);
		Prop(Vm, Dc, TEXT("numChildren"), [&S](FVm&, FDisplay& D)
		{
			return FValue::Int(D.Node->GetChildren().Num() + (&D == S.Stage ? S.ForeignRoots.Num() : 0));
		});
		Prop(Vm, Dc, TEXT("textSnapshot"), [](FVm&, FDisplay&) { return FValue::Null(); });
		auto AddAt = [&S](FVm& V, FDisplay& D, const FValue& ChildV, int32 Index) -> FValue
		{
			FDisplay* K = AsDisplay(ChildV);
			if (!K || !K->Node)
			{
				V.ThrowError(TEXT("TypeError"), TEXT("Error #2007: Parameter child must be non-null."), 2007);
				return FValue();
			}
			for (FSwfNode* P = D.Node.Get(); P; P = P->GetParent())
			{
				if (P == K->Node.Get())
				{
					V.ThrowError(TEXT("ArgumentError"), TEXT("Error #2024: An object cannot be added as a child of itself."), 2024);
					return FValue();
				}
			}
			const TSharedPtr<FSwfNode> KN = K->Node;
			if (FSwfNode* Old = KN->GetParent())
			{
				if (Old == D.Node.Get())
				{
					D.Node->SetChildIndex(KN.Get(), Index < 0 ? D.Node->GetChildren().Num() - 1 : FMath::Min(Index, D.Node->GetChildren().Num() - 1));
					return ChildV;
				}
				S.Removing(K);
				if (FSwfNode* Still = KN->GetParent()) Still->Detach(KN.Get());
			}
			D.Node->InsertChild(KN, Index);
			SetHostTree(*KN, &S.Player);
			S.Added(K);
			return ChildV;
		};
		Method(Vm, Dc, TEXT("addChild"), [AddAt](FVm& V, FDisplay& D, FArgs Args) { return AddAt(V, D, Arg(Args, 0), INDEX_NONE); });
		Method(Vm, Dc, TEXT("addChildAt"), [AddAt](FVm& V, FDisplay& D, FArgs Args)
		{
			const int32 I = V.ToInt(Arg(Args, 1));
			if (I < 0 || I > D.Node->GetChildren().Num())
			{
				V.ThrowError(TEXT("RangeError"), TEXT("Error #2006: The supplied index is out of bounds."), 2006);
				return FValue();
			}
			return AddAt(V, D, Arg(Args, 0), I);
		});
		auto Remove = [&S](FVm& V, FDisplay& D, FDisplay* K) -> FValue
		{
			if (!K || !K->Node || K->Node->GetParent() != D.Node.Get())
			{
				V.ThrowError(TEXT("ArgumentError"), TEXT("Error #2025: The supplied DisplayObject must be a child of the caller."), 2025);
				return FValue();
			}
			const TSharedPtr<FSwfNode> KN = K->Node;
			S.Removing(K);
			if (KN->GetParent() == D.Node.Get()) D.Node->Detach(KN.Get());
			return FValue::Object(K);
		};
		Method(Vm, Dc, TEXT("removeChild"), [Remove](FVm& V, FDisplay& D, FArgs Args) { return Remove(V, D, AsDisplay(Arg(Args, 0))); });
		Method(Vm, Dc, TEXT("removeChildAt"), [Remove, &S](FVm& V, FDisplay& D, FArgs Args)
		{
			const int32 I = V.ToInt(Arg(Args, 0));
			if (!D.Node->GetChildren().IsValidIndex(I))
			{
				V.ThrowError(TEXT("RangeError"), TEXT("Error #2006: The supplied index is out of bounds."), 2006);
				return FValue();
			}
			return Remove(V, D, S.ObjectFor(D.Node->GetChildren()[I].Get()));
		});
		Method(Vm, Dc, TEXT("removeChildren"), [Remove, &S](FVm& V, FDisplay& D, FArgs Args)
		{
			const int32 Begin = FMath::Max(0, V.ToInt(Arg(Args, 0)));
			int32 End = Arg(Args, 1).IsUndefined() ? MAX_int32 : V.ToInt(Arg(Args, 1));
			End = FMath::Min(End, D.Node->GetChildren().Num() - 1);
			for (int32 i = End; i >= Begin && !V.HasError(); --i)
			{
				if (D.Node->GetChildren().IsValidIndex(i)) Remove(V, D, S.ObjectFor(D.Node->GetChildren()[i].Get()));
			}
			return FValue();
		});
		Method(Vm, Dc, TEXT("getChildAt"), [&S](FVm& V, FDisplay& D, FArgs Args)
		{
			int32 I = V.ToInt(Arg(Args, 0));
			// The stage's first children: the foreign trees (a HUD widget's stage.getChildAt(0) is HUDMenu).
			if (&D == S.Stage && S.ForeignRoots.Num())
			{
				if (S.ForeignRoots.IsValidIndex(I)) return FValue::Object(S.ForeignRoots[I]);
				I -= S.ForeignRoots.Num();
			}
			if (!D.Node->GetChildren().IsValidIndex(I))
			{
				V.ThrowError(TEXT("RangeError"), TEXT("Error #2006: The supplied index is out of bounds."), 2006);
				return FValue();
			}
			return FValue::Object(S.ObjectFor(D.Node->GetChildren()[I].Get()));
		});
		Method(Vm, Dc, TEXT("getChildByName"), [&S](FVm& V, FDisplay& D, FArgs Args)
		{
			return FValue::Object(S.ObjectFor(D.Node->GetChild(V.ToString(Arg(Args, 0)))));
		});
		auto IndexOf = [](FDisplay& D, const FValue& Child)
		{
			FDisplay* K = AsDisplay(Child);
			return K ? D.Node->GetChildren().IndexOfByPredicate([K](const TSharedPtr<FSwfNode>& N) { return N == K->Node; }) : INDEX_NONE;
		};
		Method(Vm, Dc, TEXT("getChildIndex"), [IndexOf](FVm& V, FDisplay& D, FArgs Args)
		{
			const int32 I = IndexOf(D, Arg(Args, 0));
			if (I == INDEX_NONE) V.ThrowError(TEXT("ArgumentError"), TEXT("Error #2025: The supplied DisplayObject must be a child of the caller."), 2025);
			return FValue::Int(I);
		});
		Method(Vm, Dc, TEXT("setChildIndex"), [IndexOf](FVm& V, FDisplay& D, FArgs Args)
		{
			const int32 From = IndexOf(D, Arg(Args, 0));
			const int32 To = V.ToInt(Arg(Args, 1));
			if (From == INDEX_NONE) { V.ThrowError(TEXT("ArgumentError"), TEXT("Error #2025: The supplied DisplayObject must be a child of the caller."), 2025); return FValue(); }
			if (!D.Node->GetChildren().IsValidIndex(To)) { V.ThrowError(TEXT("RangeError"), TEXT("Error #2006: The supplied index is out of bounds."), 2006); return FValue(); }
			D.Node->SetChildIndex(AsDisplay(Arg(Args, 0))->Node.Get(), To);
			return FValue();
		});
		auto SwapAt = [](FDisplay& D, int32 A, int32 B)
		{
			if (A == B) return;
			if (A > B) Swap(A, B);
			FSwfNode* NA = D.Node->GetChildren()[A].Get();
			FSwfNode* NB = D.Node->GetChildren()[B].Get();
			D.Node->SetChildIndex(NB, A);
			D.Node->SetChildIndex(NA, B);
		};
		Method(Vm, Dc, TEXT("swapChildren"), [IndexOf, SwapAt](FVm& V, FDisplay& D, FArgs Args)
		{
			const int32 A = IndexOf(D, Arg(Args, 0)), B = IndexOf(D, Arg(Args, 1));
			if (A == INDEX_NONE || B == INDEX_NONE) { V.ThrowError(TEXT("ArgumentError"), TEXT("Error #2025: The supplied DisplayObject must be a child of the caller."), 2025); return FValue(); }
			SwapAt(D, A, B);
			return FValue();
		});
		Method(Vm, Dc, TEXT("swapChildrenAt"), [SwapAt](FVm& V, FDisplay& D, FArgs Args)
		{
			const int32 A = V.ToInt(Arg(Args, 0)), B = V.ToInt(Arg(Args, 1));
			if (!D.Node->GetChildren().IsValidIndex(A) || !D.Node->GetChildren().IsValidIndex(B)) { V.ThrowError(TEXT("RangeError"), TEXT("Error #2006: The supplied index is out of bounds."), 2006); return FValue(); }
			SwapAt(D, A, B);
			return FValue();
		});
		Method(Vm, Dc, TEXT("contains"), [](FVm&, FDisplay& D, FArgs Args)
		{
			FDisplay* K = AsDisplay(Arg(Args, 0));
			for (FSwfNode* P = K && K->Node ? K->Node.Get() : nullptr; P; P = P->GetParent()) if (P == D.Node.Get()) return FValue::Bool(true);
			return FValue::Bool(false);
		});
		Method(Vm, Dc, TEXT("getObjectsUnderPoint"), [](FVm& V, FDisplay&, FArgs) { return FValue::Object(V.NewArray()); });
		Method(Vm, Dc, TEXT("areInaccessibleObjectsUnderPoint"), [](FVm&, FDisplay&, FArgs) { return FValue::Bool(false); });
		Method(Vm, Dc, TEXT("stopAllMovieClips"), [](FVm&, FDisplay& D, FArgs) { D.Node->Stop(); return FValue(); });

		// ---------------------------------------------------------------- Sprite
		S.Sprite = Vm.DefineClass(TEXT("flash.display"), TEXT("Sprite"), Dc);
		FClass* Sp = S.Sprite;
		Prop(Vm, Sp, TEXT("graphics"), [&S](FVm& V, FDisplay& D) { return GraphicsFor(V, S, D); });
		BoolProp(Vm, Sp, TEXT("buttonMode"), &FDisplay::bButtonMode);
		BoolProp(Vm, Sp, TEXT("useHandCursor"), &FDisplay::bUseHandCursor);
		ValueProp(Vm, Sp, TEXT("hitArea"), &FDisplay::HitArea);
		Prop(Vm, Sp, TEXT("dropTarget"), [](FVm&, FDisplay&) { return FValue::Null(); });
		Prop(Vm, Sp, TEXT("soundTransform"), [](FVm& V, FDisplay&) { return FValue::Object(V.NewObject()); }, [](FVm&, FDisplay&, const FValue&) {});
		Method(Vm, Sp, TEXT("startDrag"), [&S](FVm& V, FDisplay& D, FArgs Args)
		{
			S.Dragging = &D;
			const FVector2f Local = D.Node->GetParent() ? D.Node->GetParent()->GetConcatenatedMatrix().Inverse().Transform(S.Player.GetMousePosition()) : S.Player.GetMousePosition();
			S.DragOffset = FVm::ToBoolean(Arg(Args, 0)) ? FVector2f::ZeroVector : Local - D.Node->GetPosition();
			// startDrag(lockCenter, bounds): the object's x/y stay within the rectangle (sliders' thumbs ride their track:
			// a height-0 rectangle keeps y fixed).
			S.bDragBounded = false;
			const FValue Bounds = Arg(Args, 1);
			if (Bounds.IsObject())
			{
				const double X = V.ToNumber(V.Get(Bounds, TEXT("x"))), Y = V.ToNumber(V.Get(Bounds, TEXT("y")));
				const double W = V.ToNumber(V.Get(Bounds, TEXT("width"))), H = V.ToNumber(V.Get(Bounds, TEXT("height")));
				if (FMath::IsFinite(X) && FMath::IsFinite(Y) && FMath::IsFinite(W) && FMath::IsFinite(H))
				{
					S.bDragBounded = true;
					S.DragMin = FVector2f(float(FMath::Min(X, X + W)), float(FMath::Min(Y, Y + H)));
					S.DragMax = FVector2f(float(FMath::Max(X, X + W)), float(FMath::Max(Y, Y + H)));
				}
			}
			return FValue();
		});
		Method(Vm, Sp, TEXT("stopDrag"), [&S](FVm&, FDisplay& D, FArgs) { if (S.Dragging == &D) S.Dragging = nullptr; return FValue(); });

		// ---------------------------------------------------------------- MovieClip
		S.MovieClip = Vm.DefineClass(TEXT("flash.display"), TEXT("MovieClip"), Sp, nullptr, true);
		FClass* Mc = S.MovieClip;
		auto Timeline = [](FDisplay& D) -> const FSwfTimeline* { return D.Node->GetType() == ESwfCharacter::Sprite ? D.Node->GetMovie().FindTimeline(D.Node->GetCharacter()) : nullptr; };
		auto Goto = [&S](FVm& V, FDisplay& D, const FValue& Frame, bool bPlay)
		{
			int32 Target = INDEX_NONE;
			if (Frame.IsString())
			{
				Target = D.Node->FindLabel(Frame.S);
				if (Target == INDEX_NONE && Frame.S.IsNumeric()) Target = FCString::Atoi(*Frame.S) - 1;
				// A label the clip hasn't: Flash throws (#2109), the game's Scaleform carries on where it was. Menus rely on
				// that (CLIK's Slider goes to "default", which LooksMenu's slider has no frame for).
				if (Target == INDEX_NONE) return;
			}
			else Target = V.ToInt(Frame) - 1;
			if (bPlay) D.Node->Play(); else D.Node->Stop();
			D.Node->GotoFrame(FMath::Clamp(Target, 0, D.Node->GetFrameCount() - 1));
			S.RunFrameScripts();
		};
		Method(Vm, Mc, TEXT("gotoAndStop"), [Goto](FVm& V, FDisplay& D, FArgs Args) { Goto(V, D, Arg(Args, 0), false); return FValue(); });
		Method(Vm, Mc, TEXT("gotoAndPlay"), [Goto](FVm& V, FDisplay& D, FArgs Args) { Goto(V, D, Arg(Args, 0), true); return FValue(); });
		Method(Vm, Mc, TEXT("play"), [](FVm&, FDisplay& D, FArgs) { if (D.Node->GetFrameCount() > 1) D.Node->Play(); return FValue(); });
		Method(Vm, Mc, TEXT("stop"), [](FVm&, FDisplay& D, FArgs) { D.Node->Stop(); return FValue(); });
		Method(Vm, Mc, TEXT("nextFrame"), [&S](FVm&, FDisplay& D, FArgs) { D.Node->Stop(); D.Node->GotoFrame(D.Node->GetFrame() + 1); S.RunFrameScripts(); return FValue(); });
		Method(Vm, Mc, TEXT("prevFrame"), [&S](FVm&, FDisplay& D, FArgs) { D.Node->Stop(); D.Node->GotoFrame(D.Node->GetFrame() - 1); S.RunFrameScripts(); return FValue(); });
		Method(Vm, Mc, TEXT("nextScene"), [](FVm&, FDisplay&, FArgs) { return FValue(); });
		Method(Vm, Mc, TEXT("prevScene"), [](FVm&, FDisplay&, FArgs) { return FValue(); });
		Prop(Vm, Mc, TEXT("currentFrame"), [](FVm&, FDisplay& D) { return FValue::Int(D.Node->GetFrame() + 1); });
		Prop(Vm, Mc, TEXT("totalFrames"), [](FVm&, FDisplay& D) { return FValue::Int(D.Node->GetFrameCount()); });
		Prop(Vm, Mc, TEXT("framesLoaded"), [](FVm&, FDisplay& D) { return FValue::Int(D.Node->GetFrameCount()); });
		Prop(Vm, Mc, TEXT("isPlaying"), [](FVm&, FDisplay& D) { return FValue::Bool(D.Node->IsPlaying()); });
		Prop(Vm, Mc, TEXT("currentLabel"), [Timeline](FVm&, FDisplay& D)
		{
			const FSwfTimeline* T = Timeline(D);
			FString Best;
			int32 BestFrame = -1;
			if (T) for (const TPair<FString, int32>& L : T->Labels) if (L.Value <= D.Node->GetFrame() && L.Value > BestFrame) { Best = L.Key; BestFrame = L.Value; }
			return BestFrame >= 0 ? FValue::String(Best) : FValue::Null();
		});
		Prop(Vm, Mc, TEXT("currentFrameLabel"), [Timeline](FVm&, FDisplay& D)
		{
			if (const FSwfTimeline* T = Timeline(D)) for (const TPair<FString, int32>& L : T->Labels) if (L.Value == D.Node->GetFrame()) return FValue::String(L.Key);
			return FValue::Null();
		});
		auto Labels = [Timeline, &S](FVm& V, FDisplay& D)
		{
			FArray* A = V.NewArray();
			if (const FSwfTimeline* T = Timeline(D))
			{
				TArray<TPair<FString, int32>> Sorted = T->Labels.Array();
				Sorted.Sort([](const TPair<FString, int32>& X, const TPair<FString, int32>& Y) { return X.Value < Y.Value; });
				for (const TPair<FString, int32>& L : Sorted)
				{
					const FValue Args[2] = { FValue::String(L.Key), FValue::Int(L.Value + 1) };
					A->Items.Add(FValue::Object(V.Construct(S.FrameLabel, Args)));
				}
			}
			return A;
		};
		Prop(Vm, Mc, TEXT("currentLabels"), [Labels](FVm& V, FDisplay& D) { return FValue::Object(Labels(V, D)); });
		auto Scene = [Labels](FVm& V, FDisplay& D)
		{
			FObject* O = V.NewObject();
			O->SetDynamic(V.Atom(TEXT("name")), FValue::String(TEXT("Scene 1")));
			O->SetDynamic(V.Atom(TEXT("labels")), FValue::Object(Labels(V, D)));
			O->SetDynamic(V.Atom(TEXT("numFrames")), FValue::Int(D.Node->GetFrameCount()));
			return O;
		};
		Prop(Vm, Mc, TEXT("currentScene"), [Scene](FVm& V, FDisplay& D) { return FValue::Object(Scene(V, D)); });
		Prop(Vm, Mc, TEXT("scenes"), [Scene](FVm& V, FDisplay& D) { const FValue One[1] = { FValue::Object(Scene(V, D)) }; return FValue::Object(V.NewArray(One)); });
		BoolProp(Vm, Mc, TEXT("enabled"), &FDisplay::bEnabled);
		Prop(Vm, Mc, TEXT("trackAsMenu"), [](FVm&, FDisplay&) { return FValue::Bool(false); }, [](FVm&, FDisplay&, const FValue&) {});
		Method(Vm, Mc, TEXT("addFrameScript"), [&S](FVm& V, FDisplay& D, FArgs Args)
		{
			for (int32 i = 0; i + 1 < Args.Num(); i += 2)
			{
				const int32 Frame = V.ToInt(Args[i]);
				if (Args[i + 1].IsObject()) D.FrameScripts.Add(Frame, Args[i + 1]);
				else D.FrameScripts.Remove(Frame);
				if (Frame == D.Node->GetFrame()) S.QueueFrameScript(&D);
			}
			return FValue();
		});

		// ---------------------------------------------------------------- Shape, Bitmap, StaticText, SimpleButton, Stage
		S.Shape = Vm.DefineClass(TEXT("flash.display"), TEXT("Shape"), Do);
		Prop(Vm, S.Shape, TEXT("graphics"), [&S](FVm& V, FDisplay& D) { return GraphicsFor(V, S, D); });
		S.Bitmap = Vm.DefineClass(TEXT("flash.display"), TEXT("Bitmap"), Do);
		Prop(Vm, S.Bitmap, TEXT("bitmapData"), [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, S.Bitmap, TEXT("smoothing"), [](FVm&, FDisplay&) { return FValue::Bool(true); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, S.Bitmap, TEXT("pixelSnapping"), [](FVm&, FDisplay&) { return FValue::String(TEXT("auto")); }, [](FVm&, FDisplay&, const FValue&) {});
		S.StaticText = Vm.DefineClass(TEXT("flash.text"), TEXT("StaticText"), Do);
		Prop(Vm, S.StaticText, TEXT("text"), [](FVm&, FDisplay&) { return FValue::String(FString()); });
		S.SimpleButton = Vm.DefineClass(TEXT("flash.display"), TEXT("SimpleButton"), Io);
		BoolProp(Vm, S.SimpleButton, TEXT("enabled"), &FDisplay::bEnabled);
		BoolProp(Vm, S.SimpleButton, TEXT("useHandCursor"), &FDisplay::bUseHandCursor);
		for (const TCHAR* Name : { TEXT("upState"), TEXT("overState"), TEXT("downState"), TEXT("hitTestState") })
		{
			Prop(Vm, S.SimpleButton, Name, [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});
		}
		Prop(Vm, S.SimpleButton, TEXT("trackAsMenu"), [](FVm&, FDisplay&) { return FValue::Bool(false); }, [](FVm&, FDisplay&, const FValue&) {});

		S.StageClass = Vm.DefineClass(TEXT("flash.display"), TEXT("Stage"), Dc);
		FClass* St = S.StageClass;
		Prop(Vm, St, TEXT("stageWidth"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetMovie().StageSize.X); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, St, TEXT("stageHeight"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetMovie().StageSize.Y); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, St, TEXT("frameRate"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetMovie().FrameRate); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, St, TEXT("focus"), [&S](FVm&, FDisplay&) { return FValue::Object(S.Focus); }, [&S](FVm& V, FDisplay&, const FValue& X)
		{
			FDisplay* New = AsDisplay(X);
			if (New == S.Focus) return;
			FDisplay* Old = S.Focus;
			S.Focus = New;
			auto Send = [&](FDisplay* To, const TCHAR* Type, FDisplay* Related)
			{
				if (!To) return;
				if (FObject* E = S.NewEvent(S.FocusEvent, Type, true))
				{
					V.Set(FValue::Object(E), TEXT("relatedObject"), FValue::Object(Related));
					S.Dispatch(To, FValue::Object(E));
				}
			};
			Send(Old, TEXT("focusOut"), New);
			Send(New, TEXT("focusIn"), Old);
		});
		for (const TPair<const TCHAR*, const TCHAR*>& P : TArray<TPair<const TCHAR*, const TCHAR*>>{ {TEXT("scaleMode"), TEXT("noScale")}, {TEXT("align"), TEXT("")},
			{TEXT("quality"), TEXT("high")}, {TEXT("displayState"), TEXT("normal")} })
		{
			const FString Value = P.Value;
			Prop(Vm, St, P.Key, [Value](FVm&, FDisplay&) { return FValue::String(Value); }, [](FVm&, FDisplay&, const FValue&) {});
		}
		Prop(Vm, St, TEXT("stageFocusRect"), [](FVm&, FDisplay&) { return FValue::Bool(false); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, St, TEXT("showDefaultContextMenu"), [](FVm&, FDisplay&) { return FValue::Bool(false); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, St, TEXT("color"), [](FVm&, FDisplay& D) { return FValue::Number(double(RgbOf(D.Node->GetMovie().Background))); }, [](FVm&, FDisplay&, const FValue&) {});
		Prop(Vm, St, TEXT("fullScreenWidth"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetMovie().StageSize.X); });
		Prop(Vm, St, TEXT("fullScreenHeight"), [](FVm&, FDisplay& D) { return FValue::Number(D.Node->GetMovie().StageSize.Y); });
		Method(Vm, St, TEXT("invalidate"), [&S](FVm&, FDisplay&, FArgs) { S.bRenderRequested = true; return FValue(); });
		Method(Vm, St, TEXT("isFocusInaccessible"), [](FVm&, FDisplay&, FArgs) { return FValue::Bool(false); });

		// ---------------------------------------------------------------- TextField
		S.TextField = Vm.DefineClass(TEXT("flash.text"), TEXT("TextField"), Io);
		FClass* Tf = S.TextField;
		auto SetText = [&S](FDisplay& D, const FString& Text, bool bHtml)
		{
			FString T = Text;
			if (!bHtml && S.Callbacks().Translate && T.TrimStart().StartsWith(TEXT("$"))) T = S.Callbacks().Translate(T);
			if (!bHtml) T.ReplaceInline(TEXT("\n"), TEXT("\r"));
			D.Node->SetText(T, bHtml);
			ApplyAutoSize(S, D);
		};
		// (Text a movie placed as "$KEY" reads back translated, as text scripts set does.)
		auto PlainText = [&S](FDisplay& D)
		{
			const FString T = D.Node->IsHtml() ? StripHtml(D.Node->GetText()) : D.Node->GetText();
			return S.Callbacks().Translate && T.TrimStart().StartsWith(TEXT("$")) ? S.Callbacks().Translate(T) : T;
		};
		Prop(Vm, Tf, TEXT("text"), [PlainText](FVm&, FDisplay& D) { return FValue::String(PlainText(D)); },
			[SetText](FVm& V, FDisplay& D, const FValue& X)
			{
				if (X.IsNull()) { V.ThrowError(TEXT("TypeError"), FString::Printf(TEXT("Error #2007: Parameter text must be non-null (%s)."), *D.Node->GetName()), 2007); return; }
				SetText(D, V.ToString(X), false);
			});
		Prop(Vm, Tf, TEXT("htmlText"), [](FVm&, FDisplay& D) { return FValue::String(D.Node->GetText()); },
			[SetText](FVm& V, FDisplay& D, const FValue& X) { SetText(D, X.IsNullish() ? FString() : V.ToString(X), true); });
		Method(Vm, Tf, TEXT("appendText"), [SetText](FVm& V, FDisplay& D, FArgs Args) { SetText(D, D.Node->GetText() + V.ToString(Arg(Args, 0)), D.Node->IsHtml()); return FValue(); });
		Method(Vm, Tf, TEXT("replaceText"), [SetText, PlainText](FVm& V, FDisplay& D, FArgs Args)
		{
			const FString T = PlainText(D);
			const int32 B = FMath::Clamp(V.ToInt(Arg(Args, 0)), 0, T.Len()), E = FMath::Clamp(V.ToInt(Arg(Args, 1)), B, T.Len());
			SetText(D, T.Left(B) + V.ToString(Arg(Args, 2)) + T.Mid(E), false);
			return FValue();
		});
		Method(Vm, Tf, TEXT("replaceSelectedText"), [SetText, PlainText](FVm& V, FDisplay& D, FArgs Args) { SetText(D, PlainText(D) + V.ToString(Arg(Args, 0)), false); return FValue(); });
		Prop(Vm, Tf, TEXT("length"), [PlainText](FVm&, FDisplay& D) { return FValue::Int(PlainText(D).Len()); });
		Prop(Vm, Tf, TEXT("textColor"), [](FVm&, FDisplay& D)
		{
			const FSwfEditText* T = D.Node->GetEditText();
			return FValue::Number(double(RgbOf(D.Node->GetTextColor().Get(T ? T->Color : FLinearColor::Black))));
		}, [](FVm& V, FDisplay& D, const FValue& X) { D.Node->SetTextColor(ColorOf(V.ToUInt(X))); });
		Prop(Vm, Tf, TEXT("textWidth"), [&S](FVm&, FDisplay& D) { return FValue::Number(MeasureText(S, D).X); });
		Prop(Vm, Tf, TEXT("textHeight"), [&S](FVm&, FDisplay& D) { return FValue::Number(MeasureText(S, D).Y); });
		Prop(Vm, Tf, TEXT("autoSize"), [](FVm&, FDisplay& D) { return FValue::String(D.AutoSize); }, [&S](FVm& V, FDisplay& D, const FValue& X)
		{
			D.AutoSize = V.ToString(X).ToLower();
			D.Node->SetAutoSize(D.AutoSize != TEXT("none"));
			ApplyAutoSize(S, D);
		});
		auto TextFlag = [&Vm, Tf](const TCHAR* Name, bool FSwfEditText::* Member, bool bInvert)
		{
			Prop(Vm, Tf, Name, [Member, bInvert](FVm&, FDisplay& D) { const FSwfEditText* T = D.Node->GetEditText(); return FValue::Bool(T && ((T->*Member) != bInvert)); },
				[Member, bInvert](FVm&, FDisplay& D, const FValue& X) { D.Node->EditTextForWrite().*Member = FVm::ToBoolean(X) != bInvert; });
		};
		TextFlag(TEXT("multiline"), &FSwfEditText::bMultiline, false);
		TextFlag(TEXT("wordWrap"), &FSwfEditText::bWordWrap, false);
		TextFlag(TEXT("displayAsPassword"), &FSwfEditText::bPassword, false);
		Prop(Vm, Tf, TEXT("maxChars"), [](FVm&, FDisplay& D) { return FValue::Int(D.MaxChars); }, [](FVm& V, FDisplay& D, const FValue& X) { D.MaxChars = V.ToInt(X); });
		BoolProp(Vm, Tf, TEXT("selectable"), &FDisplay::bSelectable);
		BoolProp(Vm, Tf, TEXT("border"), &FDisplay::bBorder);
		BoolProp(Vm, Tf, TEXT("background"), &FDisplay::bBackground);
		BoolProp(Vm, Tf, TEXT("embedFonts"), &FDisplay::bEmbedFonts);
		BoolProp(Vm, Tf, TEXT("condenseWhite"), &FDisplay::bCondenseWhite);
		Prop(Vm, Tf, TEXT("borderColor"), [](FVm&, FDisplay& D) { return FValue::Number(D.BorderColor); }, [](FVm& V, FDisplay& D, const FValue& X) { D.BorderColor = V.ToUInt(X); });
		Prop(Vm, Tf, TEXT("backgroundColor"), [](FVm&, FDisplay& D) { return FValue::Number(D.BackgroundColor); }, [](FVm& V, FDisplay& D, const FValue& X) { D.BackgroundColor = V.ToUInt(X); });
		Prop(Vm, Tf, TEXT("restrict"), [](FVm&, FDisplay& D) { return D.Restrict.IsEmpty() ? FValue::Null() : FValue::String(D.Restrict); },
			[](FVm& V, FDisplay& D, const FValue& X) { D.Restrict = X.IsNullish() ? FString() : V.ToString(X); });
		Prop(Vm, Tf, TEXT("type"), [](FVm&, FDisplay& D) { return FValue::String(D.bInput ? TEXT("input") : TEXT("dynamic")); },
			[](FVm& V, FDisplay& D, const FValue& X) { D.bInput = V.ToString(X) == TEXT("input"); });
		for (const TCHAR* Name : { TEXT("antiAliasType"), TEXT("gridFitType") })
		{
			Prop(Vm, Tf, Name, [](FVm&, FDisplay&) { return FValue::String(TEXT("advanced")); }, [](FVm&, FDisplay&, const FValue&) {});
		}
		for (const TCHAR* Name : { TEXT("sharpness"), TEXT("thickness") })
		{
			Prop(Vm, Tf, Name, [](FVm&, FDisplay&) { return FValue::Int(0); }, [](FVm&, FDisplay&, const FValue&) {});
		}
		for (const TCHAR* Name : { TEXT("mouseWheelEnabled"), TEXT("alwaysShowSelection"), TEXT("useRichTextClipboard") })
		{
			Prop(Vm, Tf, Name, [](FVm&, FDisplay&) { return FValue::Bool(false); }, [](FVm&, FDisplay&, const FValue&) {});
		}
		Prop(Vm, Tf, TEXT("styleSheet"), [](FVm&, FDisplay&) { return FValue::Null(); }, [](FVm&, FDisplay&, const FValue&) {});
		auto LineHeight = [](FDisplay& D) { const FSwfEditText* T = D.Node->GetEditText(); return FMath::Max(1.f, (T ? T->Height + T->Leading : 12.f) * 1.15f); };
		Prop(Vm, Tf, TEXT("numLines"), [&S, LineHeight](FVm&, FDisplay& D) { return FValue::Int(FMath::Max(1, FMath::RoundToInt(MeasureText(S, D).Y / LineHeight(D)))); });
		for (const TCHAR* Name : { TEXT("scrollV"), TEXT("bottomScrollV"), TEXT("maxScrollV") })
		{
			Prop(Vm, Tf, Name, [](FVm&, FDisplay&) { return FValue::Int(1); }, [](FVm&, FDisplay&, const FValue&) {});
		}
		for (const TCHAR* Name : { TEXT("scrollH"), TEXT("maxScrollH") })
		{
			Prop(Vm, Tf, Name, [](FVm&, FDisplay&) { return FValue::Int(0); }, [](FVm&, FDisplay&, const FValue&) {});
		}
		Prop(Vm, Tf, TEXT("caretIndex"), [](FVm&, FDisplay& D) { return FValue::Int(D.Caret); });
		Prop(Vm, Tf, TEXT("selectionBeginIndex"), [](FVm&, FDisplay& D) { return FValue::Int(D.Caret); });
		Prop(Vm, Tf, TEXT("selectionEndIndex"), [](FVm&, FDisplay& D) { return FValue::Int(D.Caret); });
		Method(Vm, Tf, TEXT("setSelection"), [PlainText](FVm& V, FDisplay& D, FArgs Args) { D.Caret = FMath::Clamp(V.ToInt(Arg(Args, 1)), 0, PlainText(D).Len()); return FValue(); });
		Prop(Vm, Tf, TEXT("defaultTextFormat"), [&S](FVm& V, FDisplay& D) { return FormatOf(V, S, D); },
			[](FVm& V, FDisplay& D, const FValue& X) { D.DefaultTextFormat = X; ApplyFormat(V, D, X); });
		Method(Vm, Tf, TEXT("setTextFormat"), [&S](FVm& V, FDisplay& D, FArgs Args) { ApplyFormat(V, D, Arg(Args, 0)); ApplyAutoSize(S, D); return FValue(); });
		Method(Vm, Tf, TEXT("getTextFormat"), [&S](FVm& V, FDisplay& D, FArgs) { return FormatOf(V, S, D); });
		Method(Vm, Tf, TEXT("getLineMetrics"), [&S, LineHeight](FVm& V, FDisplay& D, FArgs)
		{
			FObject* M = V.NewObject();
			const FVector2f Size = MeasureText(S, D);
			const FSwfEditText* T = D.Node->GetEditText();
			const float H = T ? T->Height : 12.f;
			M->SetDynamic(V.Atom(TEXT("x")), FValue::Number(2));
			M->SetDynamic(V.Atom(TEXT("width")), FValue::Number(Size.X));
			M->SetDynamic(V.Atom(TEXT("height")), FValue::Number(LineHeight(D)));
			M->SetDynamic(V.Atom(TEXT("ascent")), FValue::Number(H * 0.8f));
			M->SetDynamic(V.Atom(TEXT("descent")), FValue::Number(H * 0.2f));
			M->SetDynamic(V.Atom(TEXT("leading")), FValue::Number(T ? T->Leading : 0.f));
			return FValue::Object(M);
		});
		Method(Vm, Tf, TEXT("getLineText"), [PlainText](FVm& V, FDisplay& D, FArgs Args)
		{
			TArray<FString> Lines;
			PlainText(D).ParseIntoArray(Lines, TEXT("\r"), false);
			const int32 I = V.ToInt(Arg(Args, 0));
			return FValue::String(Lines.IsValidIndex(I) ? Lines[I] : FString());
		});
		Method(Vm, Tf, TEXT("getLineLength"), [PlainText](FVm& V, FDisplay& D, FArgs Args)
		{
			TArray<FString> Lines;
			PlainText(D).ParseIntoArray(Lines, TEXT("\r"), false);
			const int32 I = V.ToInt(Arg(Args, 0));
			return FValue::Int(Lines.IsValidIndex(I) ? Lines[I].Len() : 0);
		});
		Method(Vm, Tf, TEXT("getLineOffset"), [](FVm&, FDisplay&, FArgs) { return FValue::Int(0); });
		Method(Vm, Tf, TEXT("getLineIndexOfChar"), [](FVm&, FDisplay&, FArgs) { return FValue::Int(0); });
		Method(Vm, Tf, TEXT("getCharIndexAtPoint"), [](FVm&, FDisplay&, FArgs) { return FValue::Int(-1); });
		Method(Vm, Tf, TEXT("getLineIndexAtPoint"), [](FVm&, FDisplay&, FArgs) { return FValue::Int(-1); });
		Method(Vm, Tf, TEXT("getCharBoundaries"), [](FVm& V, FDisplay&, FArgs) { return NewRectangle(V, FBox2f(FVector2f::ZeroVector, FVector2f::ZeroVector)); });
		Method(Vm, Tf, TEXT("getFirstCharInParagraph"), [](FVm&, FDisplay&, FArgs) { return FValue::Int(0); });
		Method(Vm, Tf, TEXT("getParagraphLength"), [PlainText](FVm&, FDisplay& D, FArgs) { return FValue::Int(PlainText(D).Len()); });

		// ---------------------------------------------------------------- Graphics
		S.Graphics = Vm.DefineClass(TEXT("flash.display"), TEXT("Graphics"), Vm.ObjectClass, [](FVm& V, FClass* C) -> FObject* { return V.New<FNativeObject>(C); });
		FClass* Gr = S.Graphics;
		auto GMethod = [&Vm, Gr](const TCHAR* Name, TFunction<void(FVm&, FGraphicsState&, FArgs)> Fn)
		{
			Vm.DefineMethod(Gr, Name, [Fn = MoveTemp(Fn)](FVm& V, const FValue& This, FArgs Args) -> FValue
			{
				if (FGraphicsState* G = NativeState<FGraphicsState>(This, GraphicsTag())) Fn(V, *G, Args);
				return FValue();
			});
		};
		auto Num = [](FVm& V, FArgs Args, int32 i, float Default = 0.f) { return Args.IsValidIndex(i) && !Args[i].IsUndefined() ? float(V.ToNumber(Args[i])) : Default; };
		GMethod(TEXT("clear"), [](FVm&, FGraphicsState& G, FArgs)
		{
			if (const TSharedPtr<FSwfNode> N = G.Node.Pin()) N->Drawn.Reset();
			G.Fill = G.Line = G.PathIndex = INDEX_NONE;
			G.bOpen = false;
			G.Pen = G.Start = FVector2f::ZeroVector;
		});
		GMethod(TEXT("beginFill"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			ClosePath(G);
			FSwfShape* S = Drawn(G);
			if (!S) return;
			FSwfFill F;
			F.Color = ColorOf(V.ToUInt(Arg(Args, 0)), Num(V, Args, 1, 1.f));
			G.Fill = S->Fills.Add(MoveTemp(F));
		});
		GMethod(TEXT("beginGradientFill"), [](FVm& V, FGraphicsState& G, FArgs Args)
		{
			ClosePath(G);
			FSwfShape* S = Drawn(G);
			if (!S) return;
			FSwfFill F;
			F.Type = V.ToString(Arg(Args, 0)) == TEXT("radial") ? ESwfFill::Radial : ESwfFill::Linear;
			FArray* Colors = Arg(Args, 1).IsObject() && Arg(Args, 1).O->Kind == EKind::Array ? static_cast<FArray*>(Arg(Args, 1).O) : nullptr;
			FArray* Alphas = Arg(Args, 2).IsObject() && Arg(Args, 2).O->Kind == EKind::Array ? static_cast<FArray*>(Arg(Args, 2).O) : nullptr;
			FArray* Ratios = Arg(Args, 3).IsObject() && Arg(Args, 3).O->Kind == EKind::Array ? static_cast<FArray*>(Arg(Args, 3).O) : nullptr;
			const int32 Count = Colors ? Colors->Items.Num() : 0;
			for (int32 i = 0; i < Count; ++i)
			{
				FSwfGradientStop Stop;
				Stop.Color = ColorOf(V.ToUInt(Colors->Items[i]), Alphas && Alphas->Items.IsValidIndex(i) ? V.ToNumber(Alphas->Items[i]) : 1.0);
				Stop.Ratio = Ratios && Ratios->Items.IsValidIndex(i) ? float(V.ToNumber(Ratios->Items[i]) / 255.0) : (Count > 1 ? float(i) / (Count - 1) : 0.f);
				F.Stops.Add(Stop);
			}
			if (Count == 1) F = FSwfFill{ ESwfFill::Solid, F.Stops[0].Color };
			if (Count == 0) F.Type = ESwfFill::Solid;
			if (Arg(Args, 4).IsObject()) F.Matrix = MatrixOf(V, Arg(Args, 4));
			F.Focal = Args.IsValidIndex(7) ? float(V.ToNumber(Args[7])) : 0.f;
			if (F.Focal != 0.f && F.Type == ESwfFill::Radial) F.Type = ESwfFill::Focal;
			G.Fill = S->Fills.Add(MoveTemp(F));
		});
		GMethod(TEXT("beginBitmapFill"), [](FVm&, FGraphicsState& G, FArgs)
		{
			ClosePath(G);
			FSwfShape* S = Drawn(G);
			if (!S) return;
			FSwfFill F;
			F.Color = FLinearColor(0.5f, 0.5f, 0.5f, 1.f);
			G.Fill = S->Fills.Add(MoveTemp(F));
		});
		GMethod(TEXT("endFill"), [](FVm&, FGraphicsState& G, FArgs) { ClosePath(G); G.Fill = INDEX_NONE; });
		GMethod(TEXT("lineStyle"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			G.PathIndex = INDEX_NONE;
			const double W = Arg(Args, 0).IsUndefined() ? NAN : V.ToNumber(Arg(Args, 0));
			if (FMath::IsNaN(W)) { G.Line = INDEX_NONE; return; }
			FSwfShape* S = Drawn(G);
			if (!S) return;
			FSwfLine L;
			L.Width = float(FMath::Clamp(W, 0.0, 255.0));
			L.Color = ColorOf(V.ToUInt(Arg(Args, 1)), Num(V, Args, 2, 1.f));
			const FString Scale = Args.IsValidIndex(4) ? V.ToString(Args[4]) : FString(TEXT("normal"));
			L.bScaleStroke = Scale == TEXT("normal") || Scale.IsEmpty() || Arg(Args, 4).IsNullish();
			const FString Caps = Args.IsValidIndex(5) && !Args[5].IsNullish() ? V.ToString(Args[5]) : FString(TEXT("round"));
			L.StartCap = L.EndCap = Caps == TEXT("none") ? 1 : Caps == TEXT("square") ? 2 : 0;
			const FString Joints = Args.IsValidIndex(6) && !Args[6].IsNullish() ? V.ToString(Args[6]) : FString(TEXT("round"));
			L.Join = Joints == TEXT("bevel") ? 1 : Joints == TEXT("miter") ? 2 : 0;
			G.Line = S->Lines.Add(MoveTemp(L));
		});
		GMethod(TEXT("lineGradientStyle"), [](FVm&, FGraphicsState&, FArgs) {});
		GMethod(TEXT("lineBitmapStyle"), [](FVm&, FGraphicsState&, FArgs) {});
		GMethod(TEXT("moveTo"), [Num](FVm& V, FGraphicsState& G, FArgs Args) { MoveTo(G, FVector2f(Num(V, Args, 0), Num(V, Args, 1))); });
		GMethod(TEXT("lineTo"), [Num](FVm& V, FGraphicsState& G, FArgs Args) { Edge(G, FVector2f(), FVector2f(Num(V, Args, 0), Num(V, Args, 1)), false); });
		GMethod(TEXT("curveTo"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			Edge(G, FVector2f(Num(V, Args, 0), Num(V, Args, 1)), FVector2f(Num(V, Args, 2), Num(V, Args, 3)), true);
		});
		GMethod(TEXT("cubicCurveTo"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			const FVector2f P0 = G.Pen, P1(Num(V, Args, 0), Num(V, Args, 1)), P2(Num(V, Args, 2), Num(V, Args, 3)), P3(Num(V, Args, 4), Num(V, Args, 5));
			for (int32 i = 1; i <= 12; ++i)
			{
				const float T = i / 12.f, U = 1.f - T;
				Edge(G, FVector2f(), P0 * (U * U * U) + P1 * (3.f * U * U * T) + P2 * (3.f * U * T * T) + P3 * (T * T * T), false);
			}
		});
		GMethod(TEXT("drawRect"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			const float X = Num(V, Args, 0), Y = Num(V, Args, 1), W = Num(V, Args, 2), H = Num(V, Args, 3);
			MoveTo(G, FVector2f(X, Y));
			Edge(G, FVector2f(), FVector2f(X + W, Y), false);
			Edge(G, FVector2f(), FVector2f(X + W, Y + H), false);
			Edge(G, FVector2f(), FVector2f(X, Y + H), false);
			Edge(G, FVector2f(), FVector2f(X, Y), false);
			ClosePath(G);
		});
		GMethod(TEXT("drawRoundRect"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			const float EW = Num(V, Args, 4), EH = Args.IsValidIndex(5) && !Args[5].IsNullish() && !FMath::IsNaN(V.ToNumber(Args[5])) ? Num(V, Args, 5) : EW;
			const float R = FMath::Min(EW, EH) * 0.5f;
			RoundRect(G, Num(V, Args, 0), Num(V, Args, 1), Num(V, Args, 2), Num(V, Args, 3), R, R, R, R);
		});
		GMethod(TEXT("drawRoundRectComplex"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			RoundRect(G, Num(V, Args, 0), Num(V, Args, 1), Num(V, Args, 2), Num(V, Args, 3), Num(V, Args, 4), Num(V, Args, 5), Num(V, Args, 6), Num(V, Args, 7));
		});
		GMethod(TEXT("drawCircle"), [Num](FVm& V, FGraphicsState& G, FArgs Args)
		{
			const float R = Num(V, Args, 2);
			Ellipse(G, Num(V, Args, 0) - R, Num(V, Args, 1) - R, R * 2.f, R * 2.f);
		});
		GMethod(TEXT("drawEllipse"), [Num](FVm& V, FGraphicsState& G, FArgs Args) { Ellipse(G, Num(V, Args, 0), Num(V, Args, 1), Num(V, Args, 2), Num(V, Args, 3)); });
		GMethod(TEXT("drawTriangles"), [](FVm& V, FGraphicsState& G, FArgs Args)
		{
			FArray* Verts = Arg(Args, 0).IsObject() && Arg(Args, 0).O->Kind == EKind::Array ? static_cast<FArray*>(Arg(Args, 0).O) : nullptr;
			FArray* Idx = Arg(Args, 1).IsObject() && Arg(Args, 1).O->Kind == EKind::Array ? static_cast<FArray*>(Arg(Args, 1).O) : nullptr;
			if (!Verts) return;
			auto P = [&](int32 i) { return FVector2f(float(V.ToNumber(Verts->Items[2 * i])), float(V.ToNumber(Verts->Items[2 * i + 1]))); };
			const int32 NumVerts = Verts->Items.Num() / 2;
			const int32 Count = Idx ? Idx->Items.Num() / 3 : NumVerts / 3;
			for (int32 t = 0; t < Count; ++t)
			{
				int32 I[3];
				for (int32 k = 0; k < 3; ++k) I[k] = Idx ? V.ToInt(Idx->Items[3 * t + k]) : 3 * t + k;
				if (I[0] >= NumVerts || I[1] >= NumVerts || I[2] >= NumVerts || I[0] < 0 || I[1] < 0 || I[2] < 0) continue;
				MoveTo(G, P(I[0]));
				Edge(G, FVector2f(), P(I[1]), false);
				Edge(G, FVector2f(), P(I[2]), false);
				ClosePath(G);
			}
		});
		GMethod(TEXT("drawPath"), [](FVm& V, FGraphicsState& G, FArgs Args)
		{
			FArray* Cmds = Arg(Args, 0).IsObject() && Arg(Args, 0).O->Kind == EKind::Array ? static_cast<FArray*>(Arg(Args, 0).O) : nullptr;
			FArray* Data = Arg(Args, 1).IsObject() && Arg(Args, 1).O->Kind == EKind::Array ? static_cast<FArray*>(Arg(Args, 1).O) : nullptr;
			if (!Cmds || !Data) return;
			int32 d = 0;
			auto Next = [&]() { const float X = d + 1 < Data->Items.Num() ? float(V.ToNumber(Data->Items[d])) : 0.f; const float Y = d + 1 < Data->Items.Num() ? float(V.ToNumber(Data->Items[d + 1])) : 0.f; d += 2; return FVector2f(X, Y); };
			for (const FValue& C : Cmds->Items)
			{
				switch (V.ToInt(C))
				{
				case 1: MoveTo(G, Next()); break;
				case 2: Edge(G, FVector2f(), Next(), false); break;
				case 3: { const FVector2f Ctl = Next(); Edge(G, Ctl, Next(), true); break; }
				case 4: { Next(); MoveTo(G, Next()); break; }
				case 5: { Next(); Edge(G, FVector2f(), Next(), false); break; }
				case 6: { Next(); Next(); Edge(G, FVector2f(), Next(), false); break; }
				default: break;
				}
			}
		});
		GMethod(TEXT("drawGraphicsData"), [](FVm&, FGraphicsState&, FArgs) {});
		GMethod(TEXT("copyFrom"), [](FVm&, FGraphicsState&, FArgs) {});

		// ---------------------------------------------------------------- LoaderInfo, Loader, FrameLabel
		S.LoaderInfoClass = Vm.DefineClass(TEXT("flash.display"), TEXT("LoaderInfo"), Vm.EventDispatcherClass, nullptr, true);
		Vm.DefineMethod(S.LoaderInfoClass, TEXT("toString"), [](FVm&, const FValue&, FArgs) { return FValue::String(TEXT("[object LoaderInfo]")); });
		S.FrameLabel = Vm.DefineClass(TEXT("flash.display"), TEXT("FrameLabel"), Vm.EventDispatcherClass);
		const int32 LabelName = Vm.DefineField(S.FrameLabel, TEXT("name"), FValue::String(FString()), ESlotType::String);
		const int32 LabelFrame = Vm.DefineField(S.FrameLabel, TEXT("frame"), FValue::Int(0), ESlotType::Int);
		Vm.SetConstructor(S.FrameLabel, [LabelName, LabelFrame](FVm& V, const FValue& This, FArgs Args)
		{
			if (FObject* O = This.AsObject()) { O->Slots[LabelName] = FValue::String(V.ToString(Arg(Args, 0))); O->Slots[LabelFrame] = FValue::Int(V.ToInt(Arg(Args, 1))); }
			return FValue();
		});
		Vm.DefineClass(TEXT("flash.display"), TEXT("Scene"), Vm.ObjectClass, nullptr, true);

		S.Loader = Vm.DefineClass(TEXT("flash.display"), TEXT("Loader"), Dc);
		FClass* Ld = S.Loader;
		auto InfoOf = [&S](FVm& V, FDisplay& D)
		{
			if (!D.ContentLoaderInfo.IsObject())
			{
				FObject* L = V.Construct(S.LoaderInfoClass);
				D.ContentLoaderInfo = FValue::Object(L);
				if (L) V.Set(D.ContentLoaderInfo, TEXT("loader"), FValue::Object(&D));
			}
			return D.ContentLoaderInfo;
		};
		Prop(Vm, Ld, TEXT("contentLoaderInfo"), InfoOf);
		Prop(Vm, Ld, TEXT("content"), [](FVm&, FDisplay& D) { return D.Content.IsObject() ? D.Content : FValue::Null(); });
		Method(Vm, Ld, TEXT("load"), [&S, InfoOf](FVm& V, FDisplay& D, FArgs Args)
		{
			const FValue Request = Arg(Args, 0);
			const FString Url = Request.IsString() ? Request.S : V.ToString(V.Get(Request, TEXT("url")));
			const FValue Info = InfoOf(V, D);
			const FValue Self = FValue::Object(&D);
			S.DeferredRefs.Add(Self);
			S.DeferredRefs.Add(Info);
			S.Deferred.Add([&S, Self, Info, Url]()
			{
				FVm& Vm = S.Vm();
				FDisplay* D = AsDisplay(Self);
				if (!D || !D->Node) return;
				// (relative to the movie, as its own files are)
				FString Path = Url;
				Path.ReplaceInline(TEXT("\\"), TEXT("/"));
				if (Path.StartsWith(TEXT("file:///"))) Path.RightChopInline(8);
				if (!Path.Contains(TEXT("://")) && !Path.StartsWith(TEXT("/")))
				{
					const FString Base = FPaths::GetPath(S.Player.GetMovie()->Path);
					if (!Base.IsEmpty() && !Path.StartsWith(TEXT("Interface/"), ESearchCase::IgnoreCase)) Path = Base / Path;
				}
				TSharedPtr<FSwfNode> Content;
				FDisplay* ContentObj = nullptr;
				if (Path.EndsWith(TEXT(".swf"), ESearchCase::IgnoreCase) && S.Callbacks().LoadMovie)
				{
					if (const TSharedPtr<const FSwfMovie> M = S.Callbacks().LoadMovie(Path))
					{
						S.LoadScripts(M);
						Content = FSwfNode::Create(M, 0);
						if (Content)
						{
							InitTree(*Content, &S.Player);
							FClass* C = M->DocumentClass.IsEmpty() ? nullptr : Vm.FindClass(M->DocumentClass);
							S.PendingNode = Content;
							Vm.Construct(C ? C : S.MovieClip);
							S.PendingNode.Reset();
							Vm.ReportError(TEXT("loaded movie"));
							ContentObj = static_cast<FDisplay*>(Content->ScriptObject);
						}
					}
				}
				else if (S.Callbacks().LoadImage)
				{
					Content = S.Callbacks().LoadImage(Path, S.Player.GetMovie());
					if (Content)
					{
						InitTree(*Content, &S.Player);
						S.PendingNode = Content;
						Vm.Construct(S.Bitmap);
						S.PendingNode.Reset();
						Vm.ReportError(TEXT("loaded image"));
						ContentObj = static_cast<FDisplay*>(Content->ScriptObject);
					}
				}
				if (!ContentObj)
				{
					if (S.Callbacks().Warn) S.Callbacks().Warn(FString::Printf(TEXT("Loader: %s not found"), *Path));
					if (FObject* E = S.NewEvent(S.IOErrorEvent, TEXT("ioError")))
					{
						Vm.Set(FValue::Object(E), TEXT("text"), FValue::String(FString::Printf(TEXT("Error #2035: URL Not Found. URL: %s"), *Url)));
						S.Dispatch(Info.AsObject(), FValue::Object(E));
					}
					return;
				}
				D->Content = FValue::Object(ContentObj);
				Vm.Set(Info, TEXT("content"), D->Content);
				Vm.Set(Info, TEXT("url"), FValue::String(Path));
				const FBox2f B = Content->GetLocalBounds();
				Vm.Set(Info, TEXT("width"), FValue::Number(B.bIsValid ? B.GetSize().X : 0.f));
				Vm.Set(Info, TEXT("height"), FValue::Number(B.bIsValid ? B.GetSize().Y : 0.f));
				Vm.Set(Info, TEXT("bytesLoaded"), FValue::Int(1));
				Vm.Set(Info, TEXT("bytesTotal"), FValue::Int(1));
				ContentObj->LoaderInfo = Info;
				D->Node->InsertChild(Content, INDEX_NONE);
				S.Added(ContentObj);
				S.DispatchSimple(Info.AsObject(), TEXT("init"));
				S.DispatchSimple(Info.AsObject(), TEXT("complete"));
			});
			return FValue();
		});
		Method(Vm, Ld, TEXT("loadBytes"), [](FVm&, FDisplay&, FArgs) { return FValue(); });
		auto Unload = [&S](FVm&, FDisplay& D, FArgs)
		{
			if (FDisplay* C = AsDisplay(D.Content); C && C->Node && C->Node->GetParent() == D.Node.Get())
			{
				S.Removing(C);
				D.Node->Detach(C->Node.Get());
			}
			D.Content = FValue::Null();
			return FValue();
		};
		Method(Vm, Ld, TEXT("unload"), Unload);
		Method(Vm, Ld, TEXT("unloadAndStop"), Unload);
		Method(Vm, Ld, TEXT("close"), [](FVm&, FDisplay&, FArgs) { return FValue(); });

		// Constants classes.
		auto ConstClass = [&Vm](const TCHAR* Package, const TCHAR* Name, std::initializer_list<TPair<const TCHAR*, const TCHAR*>> List)
		{
			FClass* C = Vm.DefineClass(Package, Name, Vm.ObjectClass);
			for (const TPair<const TCHAR*, const TCHAR*>& P : List) Vm.DefineStaticConst(C, P.Key, FValue::String(P.Value));
		};
		ConstClass(TEXT("flash.display"), TEXT("BlendMode"), { {TEXT("ADD"), TEXT("add")}, {TEXT("ALPHA"), TEXT("alpha")}, {TEXT("DARKEN"), TEXT("darken")},
			{TEXT("DIFFERENCE"), TEXT("difference")}, {TEXT("ERASE"), TEXT("erase")}, {TEXT("HARDLIGHT"), TEXT("hardlight")}, {TEXT("INVERT"), TEXT("invert")},
			{TEXT("LAYER"), TEXT("layer")}, {TEXT("LIGHTEN"), TEXT("lighten")}, {TEXT("MULTIPLY"), TEXT("multiply")}, {TEXT("NORMAL"), TEXT("normal")},
			{TEXT("OVERLAY"), TEXT("overlay")}, {TEXT("SCREEN"), TEXT("screen")}, {TEXT("SHADER"), TEXT("shader")}, {TEXT("SUBTRACT"), TEXT("subtract")} });
		ConstClass(TEXT("flash.display"), TEXT("CapsStyle"), { {TEXT("NONE"), TEXT("none")}, {TEXT("ROUND"), TEXT("round")}, {TEXT("SQUARE"), TEXT("square")} });
		ConstClass(TEXT("flash.display"), TEXT("JointStyle"), { {TEXT("BEVEL"), TEXT("bevel")}, {TEXT("MITER"), TEXT("miter")}, {TEXT("ROUND"), TEXT("round")} });
		ConstClass(TEXT("flash.display"), TEXT("LineScaleMode"), { {TEXT("HORIZONTAL"), TEXT("horizontal")}, {TEXT("NONE"), TEXT("none")}, {TEXT("NORMAL"), TEXT("normal")}, {TEXT("VERTICAL"), TEXT("vertical")} });
		ConstClass(TEXT("flash.display"), TEXT("GradientType"), { {TEXT("LINEAR"), TEXT("linear")}, {TEXT("RADIAL"), TEXT("radial")} });
		ConstClass(TEXT("flash.display"), TEXT("SpreadMethod"), { {TEXT("PAD"), TEXT("pad")}, {TEXT("REFLECT"), TEXT("reflect")}, {TEXT("REPEAT"), TEXT("repeat")} });
		ConstClass(TEXT("flash.display"), TEXT("InterpolationMethod"), { {TEXT("LINEAR_RGB"), TEXT("linearRGB")}, {TEXT("RGB"), TEXT("rgb")} });
		ConstClass(TEXT("flash.display"), TEXT("PixelSnapping"), { {TEXT("ALWAYS"), TEXT("always")}, {TEXT("AUTO"), TEXT("auto")}, {TEXT("NEVER"), TEXT("never")} });
		ConstClass(TEXT("flash.display"), TEXT("StageAlign"), { {TEXT("BOTTOM"), TEXT("B")}, {TEXT("BOTTOM_LEFT"), TEXT("BL")}, {TEXT("BOTTOM_RIGHT"), TEXT("BR")},
			{TEXT("LEFT"), TEXT("L")}, {TEXT("RIGHT"), TEXT("R")}, {TEXT("TOP"), TEXT("T")}, {TEXT("TOP_LEFT"), TEXT("TL")}, {TEXT("TOP_RIGHT"), TEXT("TR")} });
		ConstClass(TEXT("flash.display"), TEXT("StageScaleMode"), { {TEXT("EXACT_FIT"), TEXT("exactFit")}, {TEXT("NO_BORDER"), TEXT("noBorder")},
			{TEXT("NO_SCALE"), TEXT("noScale")}, {TEXT("SHOW_ALL"), TEXT("showAll")} });
		ConstClass(TEXT("flash.display"), TEXT("StageQuality"), { {TEXT("BEST"), TEXT("best")}, {TEXT("HIGH"), TEXT("high")}, {TEXT("LOW"), TEXT("low")}, {TEXT("MEDIUM"), TEXT("medium")} });
		ConstClass(TEXT("flash.display"), TEXT("StageDisplayState"), { {TEXT("FULL_SCREEN"), TEXT("fullScreen")}, {TEXT("FULL_SCREEN_INTERACTIVE"), TEXT("fullScreenInteractive")}, {TEXT("NORMAL"), TEXT("normal")} });
		ConstClass(TEXT("flash.text"), TEXT("TextFieldType"), { {TEXT("DYNAMIC"), TEXT("dynamic")}, {TEXT("INPUT"), TEXT("input")} });
		ConstClass(TEXT("flash.text"), TEXT("TextFieldAutoSize"), { {TEXT("CENTER"), TEXT("center")}, {TEXT("LEFT"), TEXT("left")}, {TEXT("NONE"), TEXT("none")}, {TEXT("RIGHT"), TEXT("right")} });
		ConstClass(TEXT("flash.text"), TEXT("TextFormatAlign"), { {TEXT("CENTER"), TEXT("center")}, {TEXT("END"), TEXT("end")}, {TEXT("JUSTIFY"), TEXT("justify")},
			{TEXT("LEFT"), TEXT("left")}, {TEXT("RIGHT"), TEXT("right")}, {TEXT("START"), TEXT("start")} });
		ConstClass(TEXT("flash.text"), TEXT("AntiAliasType"), { {TEXT("ADVANCED"), TEXT("advanced")}, {TEXT("NORMAL"), TEXT("normal")} });
		ConstClass(TEXT("flash.text"), TEXT("GridFitType"), { {TEXT("NONE"), TEXT("none")}, {TEXT("PIXEL"), TEXT("pixel")}, {TEXT("SUBPIXEL"), TEXT("subpixel")} });
		ConstClass(TEXT("flash.text"), TEXT("TextFormatDisplay"), { {TEXT("BLOCK"), TEXT("block")}, {TEXT("INLINE"), TEXT("inline")} });
	}
}
