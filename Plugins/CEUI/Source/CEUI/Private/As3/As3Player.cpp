// SPDX-License-Identifier: MIT
#include "CEUI/As3Player.h"
#include "As3DisplayInternal.h"

namespace CEUI::As3
{
	FMoviePlayer::FMoviePlayer(const TSharedPtr<const FSwfMovie>& InMovie, FCallbacks InCallbacks)
		: Movie(InMovie), Callbacks(MoveTemp(InCallbacks))
	{
		Vm = MakeUnique<FVm>();
		Vm->Owner = this;
		Vm->Host.Trace = Callbacks.Trace;
		Vm->Host.Warn = Callbacks.Warn;
		StatePtr = MakeUnique<FState>(*this);
		DefineFlashClasses(*Vm);
	}

	namespace
	{
		void ClearHost(FSwfNode& N)
		{
			N.Host = nullptr;
			for (const TSharedPtr<FSwfNode>& C : N.GetChildren()) ClearHost(*C);
		}
		void MarkTree(FVm& V, const FSwfNode& N)
		{
			if (N.ScriptObject) V.Mark(static_cast<FObject*>(N.ScriptObject));
			for (const TSharedPtr<FSwfNode>& C : N.GetChildren()) MarkTree(V, *C);
		}
		void CollectPlaying(const TSharedPtr<FSwfNode>& N, TArray<TSharedPtr<FSwfNode>>& Out)
		{
			if (!N->IsVisible() && N->GetFrameCount() <= 1) return;
			if (N->GetType() == ESwfCharacter::Sprite && N->IsPlaying() && N->GetFrameCount() > 1) Out.Add(N);
			for (const TSharedPtr<FSwfNode>& C : N->GetChildren()) CollectPlaying(C, Out);
		}
	}

	FMoviePlayer::~FMoviePlayer()
	{
		for (const TSharedPtr<FSwfNode>& N : { StageNode })
		{
			if (N) ClearHost(*N);
		}
		// (Foreign trees outlive the player: what scripts loaded into them stops telling it.)
		if (StatePtr)
		{
			for (FDisplay* F : StatePtr->ForeignRoots) if (F && F->Node) ClearHost(*F->Node);
		}
		Vm.Reset();
		StatePtr.Reset();
	}

	FValue FMoviePlayer::GetRoot() const { return FValue::Object(StatePtr->Root); }
	FValue FMoviePlayer::GetStage() const { return FValue::Object(StatePtr->Stage); }

	bool FMoviePlayer::Start(FString& OutError)
	{
		FState& S = *StatePtr;
		if (!Movie) { OutError = TEXT("no movie"); return false; }
		S.LoadScripts(Movie);
		StageNode = FSwfNode::CreateEmpty(Movie, ESwfCharacter::Sprite);
		StageNode->Host = this;
		S.PendingNode = StageNode;
		S.Stage = static_cast<FDisplay*>(Vm->Construct(S.StageClass));
		S.PendingNode.Reset();
		Vm->ReportError(TEXT("stage"));
		if (!S.Stage) { OutError = TEXT("stage not made"); return false; }
		Vm->Root(S.Stage);

		const TSharedPtr<FSwfNode> RootNode = FSwfNode::Create(Movie, 0);
		if (!RootNode) { OutError = TEXT("movie has no main timeline"); return false; }
		InitNodeTree(*RootNode, this);
		StageNode->InsertChild(RootNode, INDEX_NONE);
		FClass* Doc = nullptr;
		if (!Movie->DocumentClass.IsEmpty())
		{
			Doc = Vm->FindClass(Movie->DocumentClass);
			Vm->ReportError(TEXT("document class"));
			if (!Doc) OutError = FString::Printf(TEXT("document class %s not found"), *Movie->DocumentClass);
		}
		S.PendingNode = RootNode;
		Vm->Construct(Doc ? Doc : S.MovieClip);
		S.PendingNode.Reset();
		if (Vm->HasError())
		{
			const FScriptError E = Vm->TakeError();
			OutError = FString::Printf(TEXT("%s: %s%s"), *Movie->DocumentClass, *E.Message, *E.Stack);
			if (Callbacks.Warn) Callbacks.Warn(OutError);
		}
		S.Root = static_cast<FDisplay*>(RootNode->ScriptObject);
		if (!S.Root) { if (OutError.IsEmpty()) OutError = TEXT("root not made"); return false; }
		Vm->Root(S.Root);
		S.RunFrameScripts();
		return true;
	}

	void FMoviePlayer::Tick(float DeltaSeconds)
	{
		FState& S = *StatePtr;
		if (!S.Root) return;
		S.Now += DeltaSeconds;

		// Loads finish (a frame after they were asked for, as they would arrive).
		if (S.Deferred.Num())
		{
			TArray<TFunction<void()>> Work = MoveTemp(S.Deferred);
			TArray<FValue> Keep = MoveTemp(S.DeferredRefs);
			S.Deferred.Reset();
			S.DeferredRefs.Reset();
			for (const TFunction<void()>& F : Work) F();
			S.RunFrameScripts();
			Keep.Reset();
		}

		// Timers.
		if (S.Timers.Num())
		{
			const TArray<FState::FTimerEntry> Due = S.Timers.FilterByPredicate([&](const FState::FTimerEntry& E) { return E.Due <= S.Now; });
			for (const FState::FTimerEntry& E : Due)
			{
				FState::FTimerEntry* Live = S.Timers.FindByPredicate([&](const FState::FTimerEntry& X) { return X.Timer == E.Timer && X.Id == E.Id && X.Due == E.Due; });
				if (!Live) continue;
				if (E.bRepeat) Live->Due = FMath::Max(E.Due + E.Interval, S.Now);
				else S.Timers.RemoveAll([&](const FState::FTimerEntry& X) { return !X.Timer && X.Id == E.Id; });
				if (E.Timer)
				{
					if (const TSharedPtr<void>* Fire = Vm->Extensions.Find(2)) (*static_cast<TFunction<void(FNativeObject*)>*>(Fire->Get()))(E.Timer);
				}
				else
				{
					S.CallSafe(E.Function, FValue::Null(), E.Args, TEXT("timeout"));
				}
			}
			S.RunFrameScripts();
		}

		// Frames.
		FrameClock += DeltaSeconds * FMath::Max(1.f, Movie->FrameRate);
		int32 Frames = 0;
		while (FrameClock >= 1.f && Frames < 3)
		{
			FrameClock -= 1.f;
			++Frames;
			TArray<TSharedPtr<FSwfNode>> Playing;
			CollectPlaying(StageNode, Playing);
			for (const TSharedPtr<FSwfNode>& N : Playing)
			{
				if (N->IsPlaying()) N->GotoFrame((N->GetFrame() + 1) % N->GetFrameCount());
			}
			for (const TCHAR* Type : { TEXT("enterFrame"), TEXT("frameConstructed") })
			{
				const TArray<FDisplay*> Listeners = S.FrameListeners;
				for (FDisplay* D : Listeners)
				{
					if (!HasListeners(D, Type)) continue;
					if (FObject* E = S.NewEvent(S.Event, Type)) S.Dispatch(D, FValue::Object(E));
				}
				if (Type == FString(TEXT("frameConstructed"))) S.RunFrameScripts();
			}
			const TArray<FDisplay*> Listeners = S.FrameListeners;
			for (FDisplay* D : Listeners)
			{
				if (!HasListeners(D, TEXT("exitFrame"))) continue;
				if (FObject* E = S.NewEvent(S.Event, TEXT("exitFrame"))) S.Dispatch(D, FValue::Object(E));
			}
			S.RunFrameScripts();
		}
		if (FrameClock > 1.f) FrameClock = 0.f;

		// stage.invalidate(): "render" to those listening, once, before the frame is drawn.
		if (S.bRenderRequested)
		{
			S.bRenderRequested = false;
			const TArray<FDisplay*> Listeners = S.FrameListeners;
			for (FDisplay* D : Listeners)
			{
				if (!HasListeners(D, TEXT("render"))) continue;
				if (FObject* E = S.NewEvent(S.Event, TEXT("render"))) S.Dispatch(D, FValue::Object(E));
			}
			S.RunFrameScripts();
		}

		if (Vm->AllocatedSinceCollect() > 20000)
		{
			Vm->Collect([this](FVm& V)
			{
				FState& St = *StatePtr;
				V.Mark(St.Stage);
				V.Mark(St.Root);
				if (StageNode) MarkTree(V, *StageNode);
				for (FDisplay* D : St.FrameListeners) V.Mark(D);
				for (FDisplay* D : St.PendingAdded) V.Mark(D);
				for (const FState::FPendingScript& P : St.PendingScripts) V.Mark(P.Object);
				for (const FState::FTimerEntry& E : St.Timers)
				{
					V.Mark(E.Timer);
					V.Mark(E.Function);
					for (const FValue& A : E.Args) V.Mark(A);
				}
				for (const FValue& R : St.DeferredRefs) V.Mark(R);
				for (FDisplay* D : { St.Focus, St.Over, St.Pressed, St.Dragging }) V.Mark(D);
			});
		}
	}

	// ------------------------------------------------------------------------------------------------ input

	namespace
	{
		FObject* MouseEvent(FMoviePlayer::FState& S, const TCHAR* Type, FDisplay* Target, FDisplay* Related, bool bBubbles, const FVector2f& Stage, bool bDown, int32 Delta = 0)
		{
			FObject* E = S.NewEvent(S.MouseEvent, Type, bBubbles);
			if (!E) return nullptr;
			FVm& V = S.Vm();
			const FValue EV = FValue::Object(E);
			const FVector2f Local = Target && Target->Node ? Target->Node->GetConcatenatedMatrix().Inverse().Transform(Stage) : Stage;
			V.Set(EV, TEXT("localX"), FValue::Number(Local.X));
			V.Set(EV, TEXT("localY"), FValue::Number(Local.Y));
			V.Set(EV, TEXT("stageX"), FValue::Number(Stage.X));
			V.Set(EV, TEXT("stageY"), FValue::Number(Stage.Y));
			V.Set(EV, TEXT("buttonDown"), FValue::Bool(bDown));
			V.Set(EV, TEXT("relatedObject"), FValue::Object(Related));
			V.Set(EV, TEXT("delta"), FValue::Int(Delta));
			return E;
		}

		bool IsAncestor(const FDisplay* A, const FDisplay* Of)
		{
			if (!A || !Of || !A->Node || !Of->Node) return false;
			for (const FSwfNode* P = Of->Node.Get(); P; P = P->GetParent()) if (P == A->Node.Get()) return true;
			return false;
		}

		/** Clips in button mode follow the mouse through their _up / _over / _down frames. */
		void ButtonState(FDisplay* D, const TCHAR* Label)
		{
			for (FDisplay* X = D; X && X->Node; X = X->Node->GetParent() ? static_cast<FDisplay*>(X->Node->GetParent()->ScriptObject) : nullptr)
			{
				if (X->bButtonMode && X->Node->FindLabel(Label) != INDEX_NONE) { X->Node->GotoLabel(Label); return; }
			}
		}
	}

	void FMoviePlayer::MouseMove(const FVector2f& StagePosition)
	{
		FState& S = *StatePtr;
		if (!S.Root) return;
		Mouse = StagePosition;
		if (S.Dragging && S.Dragging->Node)
		{
			const FSwfNode* P = S.Dragging->Node->GetParent();
			const FVector2f Local = P ? P->GetConcatenatedMatrix().Inverse().Transform(Mouse) : Mouse;
			S.Dragging->Node->SetPosition(S.DragPosition(Local));
		}
		FDisplay* Hit = S.HitTest(Mouse);
		if (Hit != S.Over)
		{
			FDisplay* Old = S.Over;
			S.Over = Hit;
			if (Old)
			{
				if (FObject* E = MouseEvent(S, TEXT("mouseOut"), Old, Hit, true, Mouse, S.bMouseDown)) S.Dispatch(Old, FValue::Object(E));
				for (FDisplay* X = Old; X && !IsAncestor(X, Hit); X = X->Node && X->Node->GetParent() ? S.ObjectFor(X->Node->GetParent()) : nullptr)
				{
					if (X == S.Stage) break;
					if (FObject* E = MouseEvent(S, TEXT("rollOut"), X, Hit, false, Mouse, S.bMouseDown)) S.Dispatch(X, FValue::Object(E));
				}
				ButtonState(Old, TEXT("_up"));
			}
			if (Hit)
			{
				if (FObject* E = MouseEvent(S, TEXT("mouseOver"), Hit, Old, true, Mouse, S.bMouseDown)) S.Dispatch(Hit, FValue::Object(E));
				TArray<FDisplay*> Chain;
				for (FDisplay* X = Hit; X && !IsAncestor(X, Old); X = X->Node && X->Node->GetParent() ? S.ObjectFor(X->Node->GetParent()) : nullptr)
				{
					if (X == S.Stage) break;
					Chain.Insert(X, 0);
				}
				for (FDisplay* X : Chain) if (FObject* E = MouseEvent(S, TEXT("rollOver"), X, Old, false, Mouse, S.bMouseDown)) S.Dispatch(X, FValue::Object(E));
				ButtonState(Hit, S.bMouseDown && S.Pressed == Hit ? TEXT("_down") : TEXT("_over"));
			}
		}
		FDisplay* Target = Hit ? Hit : S.Stage;
		if (FObject* E = MouseEvent(S, TEXT("mouseMove"), Target, nullptr, true, Mouse, S.bMouseDown)) S.Dispatch(Target, FValue::Object(E));
		S.RunFrameScripts();
	}

	void FMoviePlayer::MouseButton(bool bDown)
	{
		FState& S = *StatePtr;
		if (!S.Root) return;
		S.bMouseDown = bDown;
		FDisplay* Hit = S.HitTest(Mouse);
		FDisplay* Target = Hit ? Hit : S.Stage;
		if (bDown)
		{
			S.Pressed = Hit;
			if (Hit && Hit->Node && Hit->Node->IsText() && Hit->bInput) Vm->Set(FValue::Object(S.Stage), TEXT("focus"), FValue::Object(Hit));
			if (FObject* E = MouseEvent(S, TEXT("mouseDown"), Target, nullptr, true, Mouse, true)) S.Dispatch(Target, FValue::Object(E));
			ButtonState(Hit, TEXT("_down"));
		}
		else
		{
			if (FObject* E = MouseEvent(S, TEXT("mouseUp"), Target, nullptr, true, Mouse, false)) S.Dispatch(Target, FValue::Object(E));
			if (S.Pressed && S.Pressed == Hit)
			{
				if (FObject* E = MouseEvent(S, TEXT("click"), Hit, nullptr, true, Mouse, false)) S.Dispatch(Hit, FValue::Object(E));
			}
			else if (S.Pressed)
			{
				if (FObject* E = MouseEvent(S, TEXT("releaseOutside"), S.Pressed, nullptr, true, Mouse, false)) S.Dispatch(S.Pressed, FValue::Object(E));
			}
			ButtonState(Hit, TEXT("_over"));
			S.Pressed = nullptr;
		}
		S.RunFrameScripts();
	}

	FString FMoviePlayer::DescribeHit(const FVector2f& StagePosition)
	{
		FState& S = *StatePtr;
		FDisplay* Hit = S.Root ? S.HitTest(StagePosition) : nullptr;
		if (!Hit || !Hit->Node) return TEXT("nothing");
		FString Out;
		for (const FSwfNode* N = Hit->Node.Get(); N; N = N->GetParent())
		{
			const FDisplay* D = static_cast<const FDisplay*>(N->ScriptObject);
			const FString Part = FString::Printf(TEXT("%s %s"), D && D->Class ? *D->Class->Name : TEXT("?"), *N->GetName());
			Out = Out.IsEmpty() ? Part : Part + TEXT(" > ") + Out;
		}
		return Out + TEXT("; path") + S.DescribeHitPath(StagePosition);
	}

	void FMoviePlayer::MouseWheel(float Delta)
	{
		FState& S = *StatePtr;
		if (!S.Root) return;
		FDisplay* Target = S.HitTest(Mouse);
		if (!Target) Target = S.Stage;
		if (FObject* E = MouseEvent(S, TEXT("mouseWheel"), Target, nullptr, true, Mouse, S.bMouseDown, FMath::RoundToInt(Delta * 3.f))) S.Dispatch(Target, FValue::Object(E));
		S.RunFrameScripts();
	}

	namespace
	{
		bool Key(FMoviePlayer::FState& S, const TCHAR* Type, uint32 KeyCode, uint32 CharCode, bool bShift, bool bCtrl, bool bAlt)
		{
			FDisplay* Target = S.Focus && S.Focus->Node && S.IsOnStage(S.Focus->Node.Get()) ? S.Focus : S.Stage;
			FObject* E = S.NewEvent(S.KeyboardEvent, Type, true);
			if (!E) return false;
			FVm& V = S.Vm();
			const FValue EV = FValue::Object(E);
			V.Set(EV, TEXT("keyCode"), FValue::Int(int32(KeyCode)));
			V.Set(EV, TEXT("charCode"), FValue::Int(int32(CharCode)));
			V.Set(EV, TEXT("shiftKey"), FValue::Bool(bShift));
			V.Set(EV, TEXT("ctrlKey"), FValue::Bool(bCtrl));
			V.Set(EV, TEXT("controlKey"), FValue::Bool(bCtrl));
			V.Set(EV, TEXT("altKey"), FValue::Bool(bAlt));
			const int32 Before = S.ListenersCalled;
			S.Dispatch(Target, EV);
			S.RunFrameScripts();
			return S.ListenersCalled != Before;
		}

		/** The focused input field, if any. */
		FDisplay* InputField(FMoviePlayer::FState& S)
		{
			FDisplay* F = S.Focus;
			return F && F->Node && F->Node->IsText() && F->bInput && S.IsOnStage(F->Node.Get()) ? F : nullptr;
		}

		void Changed(FMoviePlayer::FState& S, FDisplay* Field)
		{
			S.DispatchSimple(Field, TEXT("change"), true);
		}
	}

	/**
	 * Typing at the end of a field's text (the caret is always there): an HTML field's text ends before its closing
	 * tags ("<p align="center">Name</p>"), so its markup and format stay as they are. Insert is added (escaped),
	 * or with bBackspace the last character taken off.
	 */
	FString EditFieldEnd(const FString& Text, bool bHtml, const FString& Insert, bool bBackspace)
	{
		if (!bHtml)
		{
			FString Out = Text;
			if (bBackspace) { if (Out.Len()) Out.LeftChopInline(1); }
			else Out += Insert;
			return Out;
		}
		// Where the trailing closing tags start.
		int32 End = Text.Len();
		while (End > 0 && Text[End - 1] == TCHAR('>'))
		{
			const int32 Open = Text.Left(End).Find(TEXT("<"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
			if (Open == INDEX_NONE || Open + 1 >= End || Text[Open + 1] != TCHAR('/')) break;
			End = Open;
		}
		FString Head = Text.Left(End);
		const FString Tail = Text.Mid(End);
		if (bBackspace)
		{
			const int32 Amp = Head.Find(TEXT("&"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
			if (Head.EndsWith(TEXT(";")) && Amp != INDEX_NONE && Head.Len() - Amp <= 8) Head.LeftInline(Amp);
			else if (Head.Len() && !Head.EndsWith(TEXT(">"))) Head.LeftChopInline(1);
		}
		else
		{
			Head += Insert.Replace(TEXT("&"), TEXT("&amp;")).Replace(TEXT("<"), TEXT("&lt;")).Replace(TEXT(">"), TEXT("&gt;"));
		}
		return Head + Tail;
	}

	/** A field's text length, markup aside (an entity is one character). */
	int32 FieldTextLength(const FString& Text, bool bHtml)
	{
		if (!bHtml) return Text.Len();
		int32 N = 0;
		bool bTag = false, bEntity = false;
		for (const TCHAR C : Text)
		{
			if (bTag) { bTag = C != TCHAR('>'); continue; }
			if (C == TCHAR('<')) { bTag = true; continue; }
			if (bEntity) { bEntity = C != TCHAR(';'); continue; }
			if (C == TCHAR('&')) bEntity = true;
			++N;
		}
		return N;
	}
	

	bool FMoviePlayer::KeyDown(uint32 KeyCode, uint32 CharCode, bool bShift, bool bCtrl, bool bAlt)
	{
		FState& S = *StatePtr;
		if (!S.Root) return false;
		bool bUsed = false;
		if (FDisplay* F = InputField(S))
		{
			FString Text = F->Node->GetText();
			const bool bHtml = F->Node->IsHtml();
			bool bChange = false;
			if (KeyCode == 8 && Text.Len()) { Text = EditFieldEnd(Text, bHtml, FString(), true); bChange = true; }
			else if (KeyCode == 13 && F->Node->GetEditText() && F->Node->GetEditText()->bMultiline) { Text = EditFieldEnd(Text, bHtml, TEXT("\r"), false); bChange = true; }
			if (bChange)
			{
				F->Node->SetText(Text, bHtml);
				F->Caret = Text.Len();
				Changed(S, F);
			}
			bUsed = KeyCode == 8 || KeyCode == 46 || KeyCode == 37 || KeyCode == 39;
		}
		return Key(S, TEXT("keyDown"), KeyCode, CharCode, bShift, bCtrl, bAlt) || bUsed;
	}

	bool FMoviePlayer::KeyUp(uint32 KeyCode, uint32 CharCode, bool bShift, bool bCtrl, bool bAlt)
	{
		FState& S = *StatePtr;
		if (!S.Root) return false;
		return Key(S, TEXT("keyUp"), KeyCode, CharCode, bShift, bCtrl, bAlt);
	}

	void FMoviePlayer::TextInput(const FString& Text)
	{
		FState& S = *StatePtr;
		FDisplay* F = InputField(S);
		if (!F) return;
		for (const TCHAR C : Text)
		{
			if (C < 32) continue;
			if (F->MaxChars > 0 && FieldTextLength(F->Node->GetText(), F->Node->IsHtml()) >= F->MaxChars) break;
			if (FObject* E = S.NewEvent(S.TextEvent, TEXT("textInput"), true, true))
			{
				Vm->Set(FValue::Object(E), TEXT("text"), FValue::String(FString::Chr(C)));
				if (!S.Dispatch(F, FValue::Object(E))) continue;
			}
			F->Node->SetText(EditFieldEnd(F->Node->GetText(), F->Node->IsHtml(), FString::Chr(C), false), F->Node->IsHtml());
			F->Caret = F->Node->GetText().Len();
			Changed(S, F);
		}
		S.RunFrameScripts();
	}

	// ------------------------------------------------------------------------------------------------ paths (Papyrus UI.*)

	namespace
	{
		/** "root.Menu_mc.List" -> the root and the names after it. */
		TArray<FString> SplitPath(const FString& Path)
		{
			TArray<FString> Parts;
			Path.ParseIntoArray(Parts, TEXT("."));
			if (Parts.Num() && (Parts[0] == TEXT("root") || Parts[0] == TEXT("_root") || Parts[0] == TEXT("root1"))) Parts.RemoveAt(0);
			return Parts;
		}

		FValue Step(FMoviePlayer::FState& S, const FValue& From, const FString& Name)
		{
			FVm& V = S.Vm();
			FValue Next = V.Get(From, Name);
			V.ReportError(TEXT("UI path"));
			if (Next.IsUndefined())
			{
				if (FDisplay* D = AsDisplay(From); D && D->Node)
				{
					if (FSwfNode* C = D->Node->GetChild(Name)) Next = FValue::Object(S.ObjectFor(C));
				}
			}
			return Next;
		}
	}

	FValue FMoviePlayer::GetPath(const FString& Path)
	{
		FState& S = *StatePtr;
		FValue At = FValue::Object(S.PathRoot ? S.PathRoot : S.Root);
		for (const FString& Part : SplitPath(Path))
		{
			if (!At.IsObject()) return FValue();
			At = Step(S, At, Part);
		}
		return At;
	}

	bool FMoviePlayer::SetPath(const FString& Path, const FValue& Value)
	{
		FState& S = *StatePtr;
		TArray<FString> Parts = SplitPath(Path);
		if (!Parts.Num()) return false;
		const FString Last = Parts.Pop();
		FValue At = FValue::Object(S.PathRoot ? S.PathRoot : S.Root);
		for (const FString& Part : Parts)
		{
			if (!At.IsObject()) return false;
			At = Step(S, At, Part);
		}
		if (!At.IsObject()) return false;
		Vm->Set(At, Last, Value);
		const bool bOk = !Vm->ReportError(*FString::Printf(TEXT("UI.Set %s"), *Path));
		S.RunFrameScripts();
		return bOk;
	}

	FValue FMoviePlayer::InvokePath(const FString& Path, TArrayView<const FValue> Args)
	{
		FState& S = *StatePtr;
		TArray<FString> Parts = SplitPath(Path);
		if (!Parts.Num()) return FValue();
		const FString Last = Parts.Pop();
		FValue At = FValue::Object(S.PathRoot ? S.PathRoot : S.Root);
		for (const FString& Part : Parts)
		{
			if (!At.IsObject()) return FValue();
			At = Step(S, At, Part);
		}
		if (!At.IsObject())
		{
			if (Callbacks.Warn) Callbacks.Warn(FString::Printf(TEXT("UI.Invoke %s: no object"), *Path));
			return FValue();
		}
		const FValue Fn = Vm->Get(At, Last);
		Vm->ReportError(TEXT("UI.Invoke"));
		if (!Fn.IsObject())
		{
			if (Callbacks.Warn) Callbacks.Warn(FString::Printf(TEXT("UI.Invoke %s: no function"), *Path));
			return FValue();
		}
		return CallScript(Fn, At, Args, *FString::Printf(TEXT("UI.Invoke %s"), *Path));
	}

	FValue FMoviePlayer::CallScript(const FValue& Function, const FValue& This, TArrayView<const FValue> Args, const TCHAR* Context)
	{
		FState& S = *StatePtr;
		const FValue R = S.CallSafe(Function, This, Args, Context);
		if (!Vm->IsRunning()) S.RunFrameScripts();
		return R;
	}

	// ------------------------------------------------------------------------------------------------ foreign trees

	namespace
	{
		/**
		 * Drops an object's instance-name bindings (a property named as the clip it holds) to clips its owner took out
		 * of its subtree since: the native HUD's messages and objectives come and go, and a binding would keep each.
		 */
		void PruneForeign(FMoviePlayer::FState& S, FDisplay* Obj)
		{
			if (!Obj || !Obj->Node || Obj->Dynamic.IsEmpty()) return;
			TArray<int32, TInlineAllocator<8>> Gone;
			for (const TPair<int32, FValue>& P : Obj->Dynamic)
			{
				FDisplay* D = AsDisplay(P.Value);
				if (!D || !D->Node || D->Node->GetName().IsEmpty() || S.Vm().Atom(D->Node->GetName()) != P.Key) continue;
				bool bInside = false;
				for (const FSwfNode* Up = D->Node->GetParent(); Up && !bInside; Up = Up->GetParent()) bInside = Up == Obj->Node.Get();
				if (!bInside) Gone.Add(P.Key);
			}
			for (const int32 Name : Gone) Obj->DeleteDynamic(Name);
		}

		/** Binds a foreign subtree's named clips to their nearest scripted ancestor (Obj), as a timeline's are. */
		void RefreshForeign(FMoviePlayer::FState& S, FSwfNode& N, FDisplay* Obj, int32 Depth)
		{
			if (Depth > 64) return;
			// (Once per object, where its own node is walked.)
			if (Obj && Obj->Node.Get() == &N) PruneForeign(S, Obj);
			const TArray<TSharedPtr<FSwfNode>> Kids = N.GetChildren();
			for (const TSharedPtr<FSwfNode>& K : Kids)
			{
				if (!K) continue;
				FDisplay* KO = static_cast<FDisplay*>(K->ScriptObject);
				if (!KO && !K->GetName().IsEmpty()) KO = S.ObjectFor(K.Get());
				if (KO)
				{
					if (Obj && !K->GetName().IsEmpty())
					{
						S.Vm().Set(FValue::Object(Obj), K->GetName(), FValue::Object(KO));
						S.Vm().ReportError(TEXT("foreign clip"));
					}
					RefreshForeign(S, *K, KO, Depth + 1);
				}
				else
				{
					RefreshForeign(S, *K, Obj, Depth + 1);
				}
			}
		}

		bool IsDisplayClass(const FClass* C, const FClass* Display)
		{
			for (const FClass* K = C; K; K = K->Super) if (K == Display) return true;
			return false;
		}
	}

	FValue FMoviePlayer::ShowForeignTree(const TSharedPtr<FSwfNode>& Node, const FString& ClassName)
	{
		FState& S = *StatePtr;
		if (!Node || !S.Stage || !S.MovieClip) return FValue::Undefined();
		for (FDisplay* F : S.ForeignRoots) if (F && F->Node == Node) return FValue::Object(F);
		// (Only a tree's top, and only one no player has objects for: a node has one script object.)
		if (Node->GetParent() || Node->ScriptObject || Node == StageNode) return FValue::Undefined();
		FClass* Class = S.MovieClip;
		if (!ClassName.IsEmpty())
		{
			FValue Found;
			FObject* O = Vm->FindGlobal(ClassName, Found) ? Found.AsObject() : nullptr;
			if (O && O->Kind == EKind::Class && IsDisplayClass(static_cast<FClass*>(O), S.MovieClip)) Class = static_cast<FClass*>(O);
			else if (FClass** Made = S.ForeignClasses.Find(ClassName)) Class = *Made;
			else if (!O)
			{
				FString Package, Name = ClassName;
				ClassName.Split(TEXT("."), &Package, &Name, ESearchCase::CaseSensitive, ESearchDir::FromEnd);
				Class = Vm->DefineClass(Package, Name, S.MovieClip, nullptr, true);
				S.ForeignClasses.Add(ClassName, Class);
			}
			Vm->ReportError(TEXT("foreign tree class"));
		}
		S.PendingNode = Node;
		Vm->Construct(Class);
		S.PendingNode.Reset();
		Vm->ReportError(*FString::Printf(TEXT("foreign tree %s"), *ClassName));
		FDisplay* D = static_cast<FDisplay*>(Node->ScriptObject);
		if (!D) return FValue::Undefined();
		Vm->Root(D);
		S.ForeignRoots.Add(D);
		return FValue::Object(D);
	}

	void FMoviePlayer::RefreshForeignTrees()
	{
		FState& S = *StatePtr;
		if (Vm->IsRunning()) return;
		for (FDisplay* F : TArray<FDisplay*>(S.ForeignRoots))
		{
			if (F && F->Node) RefreshForeign(S, *F->Node, F, 0);
		}
	}

	FValue FMoviePlayer::ObjectForNode(FSwfNode* Node)
	{
		FState& S = *StatePtr;
		// (Only nodes this player shows: another player's node has that player's object.)
		if (!Node || !S.IsOnStage(Node)) return FValue::Undefined();
		const FValue Out = FValue::Object(S.ObjectFor(Node));
		Vm->ReportError(TEXT("node object"));
		return Out;
	}

	void FMoviePlayer::SetPathRoot(const FValue& Object)
	{
		FState& S = *StatePtr;
		if (S.PathRoot) Vm->Unroot(S.PathRoot);
		S.PathRoot = AsDisplay(Object);
		if (S.PathRoot) Vm->Root(S.PathRoot);
	}

	// ------------------------------------------------------------------------------------------------ timelines

	void FMoviePlayer::OnPlaced(FSwfNode& Parent, FSwfNode& Child)
	{
		BindPlaced(*StatePtr, Parent, Child);
	}

	void FMoviePlayer::OnRemoved(FSwfNode& Parent, FSwfNode& Child)
	{
		if (FDisplay* D = static_cast<FDisplay*>(Child.ScriptObject))
		{
			FState& S = *StatePtr;
			S.DispatchSimple(D, TEXT("removed"), true);
			if (S.IsOnStage(&Parent)) S.StageChange(&Child, false);
			S.FrameListeners.Remove(D);
		}
	}

	void FMoviePlayer::OnFrame(FSwfNode& Node)
	{
		if (Node.ScriptObject) StatePtr->QueueFrameScript(static_cast<FDisplay*>(Node.ScriptObject));
	}
}
