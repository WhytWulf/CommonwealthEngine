// SPDX-License-Identifier: MIT
#pragma once

#include "CEUI/As3.h"
#include "CEUI/SwfInstance.h"

namespace CEUI::As3
{
	class FDisplay;

	/**
	 * A movie running with its scripts (a mod's custom menu): its ABC loaded into a VM, its main timeline's class made
	 * the root, on a stage. The host ticks it, gives it input (stage coordinates, Flash key codes) and draws the stage
	 * node (SSwfView). Its frames run at the movie's frame rate: enterFrame, playheads, frame scripts, exitFrame.
	 */
	/**
	 * Typing at the end of a text field's text (where the caret is): an HTML field's text ends before its closing
	 * tags ("<p align="center">Name</p>"), so its markup and format stay. Insert is added (escaped), or with
	 * bBackspace the last character taken off.
	 */
	CEUI_API FString EditFieldEnd(const FString& Text, bool bHtml, const FString& Insert, bool bBackspace);
	/** A field's text length, markup aside (an entity is one character). */
	CEUI_API int32 FieldTextLength(const FString& Text, bool bHtml);

	class CEUI_API FMoviePlayer : public FSwfNode::IHost
	{
	public:
		struct FCallbacks
		{
			/** A data file ("Interface/WheelMenu/config.xml"), for URLLoader. */
			TFunction<bool(const FString& Path, TArray<uint8>& OutBytes)> ReadFile;
			/** Another movie ("Interface/Icons.swf"), for Loader. */
			TFunction<TSharedPtr<const FSwfMovie>(const FString& Path)> LoadMovie;
			/** A picture ("Interface/x.dds", "img://..."), for Loader: a node drawing it, or null. */
			TFunction<TSharedPtr<FSwfNode>(const FString& Path, const TSharedPtr<const FSwfMovie>& Owner)> LoadImage;
			/** How big a text field's text is laid out (its own space). */
			TFunction<FVector2f(const FSwfNode& Text)> MeasureText;
			/** "$KEY" text to its translation (Scaleform translates text as scripts set it, so they read it back translated). */
			TFunction<FString(const FString& Text)> Translate;
			TFunction<void(const FString&)> Trace;
			TFunction<void(const FString&)> Warn;
		};

		FMoviePlayer(const TSharedPtr<const FSwfMovie>& InMovie, FCallbacks InCallbacks);
		virtual ~FMoviePlayer() override;

		/** Loads the scripts and makes the root (and its first frame). False with a reason when it can't run. */
		bool Start(FString& OutError);
		FVm& GetVm() { return *Vm; }
		const TSharedPtr<const FSwfMovie>& GetMovie() const { return Movie; }
		/** What the view draws: the stage (the root and whatever scripts add to the stage). */
		TSharedPtr<FSwfNode> GetStageNode() const { return StageNode; }
		FValue GetRoot() const;
		FValue GetStage() const;

		/** Runs the movie's frames due, its timers and loaders, and collects now and then. */
		void Tick(float DeltaSeconds);

		// Input.
		void MouseMove(const FVector2f& StagePosition);
		void MouseButton(bool bDown);
		void MouseWheel(float Delta);
		/** Key codes as Flash's (Windows virtual-key codes); char: the character typed (0 none). True when a script heard it. */
		bool KeyDown(uint32 KeyCode, uint32 CharCode, bool bShift, bool bCtrl, bool bAlt);
		bool KeyUp(uint32 KeyCode, uint32 CharCode, bool bShift, bool bCtrl, bool bAlt);
		/** Text typed into the focused input field. */
		void TextInput(const FString& Text);
		FVector2f GetMousePosition() const { return Mouse; }
		/** Debug: what the mouse would hit at a stage point, from the stage down ("Class name > ..."). */
		FString DescribeHit(const FVector2f& StagePosition);

		/** A value by path from the root ("root.Menu_mc.Title_tf.text", "Menu_mc.List"); Papyrus UI.Get. */
		FValue GetPath(const FString& Path);
		bool SetPath(const FString& Path, const FValue& Value);
		/** Calls a function by path ("root.Menu_mc.Refresh"); Papyrus UI.Invoke. */
		FValue InvokePath(const FString& Path, TArrayView<const FValue> Args);
		/** Runs a script call as the host (errors logged, frame scripts that became due run after). */
		FValue CallScript(const FValue& Function, const FValue& This, TArrayView<const FValue> Args, const TCHAR* Context);

		/**
		 * A display tree drawn by its owner (the native HUD's HUDMenu movie), shown to this movie's scripts as the
		 * stage's first child (stage.getChildAt(0), where a widget inside the game's HUD finds HUDMenu), an instance of
		 * ClassName (a dynamic MovieClip class, made here unless the scripts have a display class by that name). It isn't
		 * moved or drawn here: scripts read and change its clips (positions, visibility, alpha, frames; movies loaded into
		 * them) and its owner draws them. Its named clips are bound as a timeline's are. Node must be a tree's top that no
		 * player has objects for. Returns its object (undefined if it couldn't be made).
		 */
		FValue ShowForeignTree(const TSharedPtr<FSwfNode>& Node, const FString& ClassName);
		/** Binds the named clips the foreign trees' owners placed since (and clips that replaced earlier ones). */
		void RefreshForeignTrees();
		/** The script object of one of this player's nodes or a foreign tree's (made now if it has none). */
		FValue ObjectForNode(FSwfNode* Node);
		/** Where UI paths (GetPath, SetPath, InvokePath: "root.A.B") start: this object instead of the root (null: the
		 *  root again). */
		void SetPathRoot(const FValue& Object);

		// FSwfNode::IHost
		virtual void OnPlaced(FSwfNode& Parent, FSwfNode& Child) override;
		virtual void OnRemoved(FSwfNode& Parent, FSwfNode& Child) override;
		virtual void OnFrame(FSwfNode& Node) override;

		// For the display classes (As3Display.cpp).
		struct FState;
		FState& State() { return *StatePtr; }

	private:
		TSharedPtr<const FSwfMovie> Movie;
		FCallbacks Callbacks;
		TUniquePtr<FVm> Vm;
		TSharedPtr<FSwfNode> StageNode;
		TUniquePtr<FState> StatePtr;
		FVector2f Mouse = FVector2f::ZeroVector;
		float FrameClock = 0.f;
		friend struct FStateAccess;
	};
}
