// SPDX-License-Identifier: MIT
#pragma once

#include "As3Internal.h"
#include "CEUI/As3Player.h"

/** The display list and the flash.* classes over it, shared by As3Display.cpp and As3FlashClasses.cpp. */
namespace CEUI::As3
{
	using FArgs = TArrayView<const FValue>;
	inline const FValue& Arg(FArgs Args, int32 i) { static const FValue None; return Args.IsValidIndex(i) ? Args[i] : None; }

	/** A display object: an FSwfNode with its script side (listeners, frame scripts, what its classes keep). */
	class FDisplay : public FDispatcher
	{
	public:
		FDisplay() : FDispatcher(EKind::Display) {}
		virtual ~FDisplay() override;
		TSharedPtr<FSwfNode> Node;
		TMap<int32, FValue> FrameScripts;
		bool bOnStage = false;
		bool bMouseEnabled = true, bMouseChildren = true, bButtonMode = false, bUseHandCursor = true;
		bool bTabEnabled = false, bTabChildren = true, bEnabled = true, bDoubleClick = false;
		int32 TabIndex = -1;
		FValue Graphics, HitArea, LoaderInfo, DefaultTextFormat, Filters, ScrollRect, MaskObject, Content, ContentLoaderInfo;
		// Text fields.
		bool bInput = false, bSelectable = true, bBorder = false, bBackground = false, bEmbedFonts = false, bCondenseWhite = false;
		FString Restrict, AutoSize = TEXT("none");
		int32 MaxChars = 0, Caret = 0;
		uint32 BorderColor = 0, BackgroundColor = 0xFFFFFF;
		// What has no effect here but reads back.
		double Z = 0, RotationX = 0, RotationY = 0, ScaleZ = 1;
		FString BlendMode = TEXT("normal");
		bool bCacheAsBitmap = false;
		virtual void MarkChildren(FVm& Vm) override;
	};

	/** What the player keeps for its scripts. */
	struct FMoviePlayer::FState
	{
		FMoviePlayer& Player;
		explicit FState(FMoviePlayer& InPlayer) : Player(InPlayer) {}
		FDisplay* Stage = nullptr;
		FDisplay* Root = nullptr;
		// Classes.
		FClass* DisplayObject = nullptr;
		FClass* InteractiveObject = nullptr;
		FClass* Container = nullptr;
		FClass* Sprite = nullptr;
		FClass* MovieClip = nullptr;
		FClass* Shape = nullptr;
		FClass* TextField = nullptr;
		FClass* StaticText = nullptr;
		FClass* SimpleButton = nullptr;
		FClass* StageClass = nullptr;
		FClass* Bitmap = nullptr;
		FClass* Loader = nullptr;
		FClass* LoaderInfoClass = nullptr;
		FClass* Graphics = nullptr;
		FClass* Event = nullptr;
		FClass* MouseEvent = nullptr;
		FClass* KeyboardEvent = nullptr;
		FClass* FocusEvent = nullptr;
		FClass* TimerEvent = nullptr;
		FClass* TextEvent = nullptr;
		FClass* IOErrorEvent = nullptr;
		FClass* ProgressEvent = nullptr;
		FClass* Rectangle = nullptr;
		FClass* Point = nullptr;
		FClass* Matrix = nullptr;
		FClass* ColorTransform = nullptr;
		FClass* Transform = nullptr;
		FClass* TextFormat = nullptr;
		FClass* FrameLabel = nullptr;
		FClass* Timer = nullptr;
		// Event fields (slot indices; the same in every event class).
		int32 EvType = 0, EvBubbles = 0, EvCancelable = 0, EvTarget = 0, EvCurrentTarget = 0, EvPhase = 0, EvFlags = 0;

		/** The node a class allocator wraps instead of making one (set while the timeline's objects are made). */
		TSharedPtr<FSwfNode> PendingNode;
		/** Symbol classes of the movies (character -> class name) by movie. */
		TMap<const FSwfMovie*, TMap<uint16, FString>> SymbolClasses;
		/** And back: a class name ("pkg.Name") to its symbol. */
		TMap<FString, TPair<TSharedPtr<const FSwfMovie>, uint16>> SymbolByClass;
		/** Listeners called by dispatches (to tell the host whether a key was heard). */
		int32 ListenersCalled = 0;
		TArray<FDisplay*> PendingAdded;
		/** Calls a script function, logging what it throws. */
		FValue CallSafe(const FValue& Function, const FValue& This, TArrayView<const FValue> Args, const TCHAR* Context);
		bool IsOnStage(const FSwfNode* Node) const;
		/** Trees drawn by others shown to the scripts as the stage's first children (ShowForeignTree), and where UI
		 *  paths start instead of the root (SetPathRoot). */
		TArray<FDisplay*> ForeignRoots;
		TMap<FString, FClass*> ForeignClasses;
		FDisplay* PathRoot = nullptr;
		/** The foreign tree's object a node is in (null: it isn't in one). */
		FDisplay* ForeignRootOf(const FSwfNode* Node) const;
		FDisplay* MakeDisplay(FClass* Class);
		/** Movies whose scripts are loaded. */
		TSet<const FSwfMovie*> LoadedScripts;
		TArray<TSharedPtr<const FSwfMovie>> KeptMovies;

		/** Objects with frame listeners (enterFrame...), kept alive and told every frame. */
		TArray<FDisplay*> FrameListeners;
		/** stage.invalidate() was called: "render" goes to its listeners before the movie is next drawn (the stock
		 *  components draw themselves then). */
		bool bRenderRequested = false;
		struct FPendingScript { FDisplay* Object; int32 Frame; };
		TArray<FPendingScript> PendingScripts;
		/** Timers and setTimeout/setInterval calls. */
		struct FTimerEntry { FNativeObject* Timer = nullptr; FValue Function; TArray<FValue> Args; double Due = 0; double Interval = 0; int32 Id = 0; bool bRepeat = false; };
		TArray<FTimerEntry> Timers;
		int32 NextTimerId = 1;
		/** What finishes loading next frame (URLLoader, Loader). */
		TArray<TFunction<void()>> Deferred;
		TArray<FValue> DeferredRefs;
		// Input.
		FDisplay* Focus = nullptr;
		FDisplay* Over = nullptr;
		FDisplay* Pressed = nullptr;
		bool bMouseDown = false;
		FDisplay* Dragging = nullptr;
		FVector2f DragOffset = FVector2f::ZeroVector;
		/** startDrag's bounds (parent coordinates: where the dragged object's x/y may go), if it gave any. */
		bool bDragBounded = false;
		FVector2f DragMin = FVector2f::ZeroVector;
		FVector2f DragMax = FVector2f::ZeroVector;
		/** Where a dragged object goes for the mouse at Local (its parent's coordinates): kept within the bounds. */
		FVector2f DragPosition(const FVector2f& Local) const
		{
			const FVector2f P = Local - DragOffset;
			return bDragBounded ? FVector2f(FMath::Clamp(P.X, DragMin.X, DragMax.X), FMath::Clamp(P.Y, DragMin.Y, DragMax.Y)) : P;
		}
		double Now = 0;

		// Objects of nodes.
		FDisplay* ObjectFor(FSwfNode* Node);
		FDisplay* ObjectFor(const TSharedPtr<FSwfNode>& Node) { return ObjectFor(Node.Get()); }
		/** Makes the objects a new subtree needs now (class instances, named children) and binds names to slots. */
		void BindChildren(FDisplay* Parent);
		FClass* ClassForNode(const FSwfNode& Node);
		void LoadScripts(const TSharedPtr<const FSwfMovie>& Movie);

		// Events.
		FObject* NewEvent(FClass* Class, const FString& Type, bool bBubbles = false, bool bCancelable = false);
		/** Dispatches through the display list (capture, target, bubble); false when a listener prevented its default. */
		bool Dispatch(FObject* Target, const FValue& Event);
		void DispatchSimple(FObject* Target, const TCHAR* Type, bool bBubbles = false);
		/** ADDED_TO_STAGE / REMOVED_FROM_STAGE through a subtree (objects that exist). */
		void StageChange(FSwfNode* Node, bool bAdded);
		void Added(FDisplay* Child);
		void Removing(FDisplay* Child);
		void QueueFrameScript(FDisplay* Object);
		void RunFrameScripts();
		void UpdateFrameListener(FDisplay* Object);
		FDisplay* HitTest(const FVector2f& StagePoint);
		/** (Debugging) every node down to the leaf under a point: type, name, character. */
		FString DescribeHitPath(const FVector2f& StagePoint);

		FVm& Vm() { return Player.GetVm(); }
		const FMoviePlayer::FCallbacks& Callbacks() const;
	};

	inline FMoviePlayer::FState& StateOf(FVm& Vm) { return static_cast<FMoviePlayer*>(Vm.Owner)->State(); }
	inline FDisplay* AsDisplay(const FValue& V)
	{
		FObject* O = V.AsObject();
		return O && O->Kind == EKind::Display ? static_cast<FDisplay*>(O) : nullptr;
	}
	inline FDispatcher* AsDispatcher(const FValue& V)
	{
		FObject* O = V.AsObject();
		return O && (O->Kind == EKind::Dispatcher || O->Kind == EKind::Display || O->Kind == EKind::Native) ? static_cast<FDispatcher*>(O) : nullptr;
	}
	template <typename T> T* NativeState(const FValue& V, const void* Tag)
	{
		FObject* O = V.AsObject();
		if (!O || O->Kind != EKind::Native) return nullptr;
		FNativeObject* N = static_cast<FNativeObject*>(O);
		return N->StateTag == Tag ? static_cast<T*>(N->State.Get()) : nullptr;
	}
	/** 0xRRGGBB and alpha 0..1 to a colour (sRGB 0..1). */
	inline FLinearColor ColorOf(uint32 Rgb, double Alpha = 1.0)
	{
		return FLinearColor(((Rgb >> 16) & 0xFF) / 255.f, ((Rgb >> 8) & 0xFF) / 255.f, (Rgb & 0xFF) / 255.f, float(FMath::Clamp(Alpha, 0.0, 1.0)));
	}
	inline uint32 RgbOf(const FLinearColor& C)
	{
		return (uint32(FMath::RoundToInt(FMath::Clamp(C.R, 0.f, 1.f) * 255.f)) << 16) | (uint32(FMath::RoundToInt(FMath::Clamp(C.G, 0.f, 1.f) * 255.f)) << 8) | uint32(FMath::RoundToInt(FMath::Clamp(C.B, 0.f, 1.f) * 255.f));
	}

	// Geometry objects (As3FlashClasses.cpp).
	FValue NewRectangle(FVm& Vm, const FBox2f& Box);
	FValue NewPoint(FVm& Vm, const FVector2f& P);
	FValue NewMatrix(FVm& Vm, const FSwfMatrix& M);
	FSwfMatrix MatrixOf(FVm& Vm, const FValue& V);
	FValue NewColorTransform(FVm& Vm, const FSwfColorTransform& C);
	FSwfColorTransform ColorTransformOf(FVm& Vm, const FValue& V);
	FValue GraphicsFor(FVm& Vm, FMoviePlayer::FState& S, FDisplay& D);
	/** A new subtree joins a player (its host; multi-frame sprites play). */
	void InitNodeTree(FSwfNode& Node, FSwfNode::IHost* Host);
	/** A child a timeline placed: its objects made (named or classed), bound to its parent's names, told they were added. */
	void BindPlaced(FMoviePlayer::FState& S, FSwfNode& Parent, FSwfNode& Child);
	bool HasListeners(FObject* Object, const FString& Type);

	/** The display classes (As3Display.cpp) and the rest of flash.* (As3FlashClasses.cpp). */
	void DefineDisplayClasses(FVm& Vm, FMoviePlayer::FState& State);
	void DefineEventClasses(FVm& Vm, FMoviePlayer::FState& State);
	void DefineOtherFlashClasses(FVm& Vm, FMoviePlayer::FState& State);
}
