// SPDX-License-Identifier: MIT
#pragma once

#include "CEUI/SwfMovie.h"

struct FSlateBrush;

namespace CEUI
{
	/**
	 * A live display object: a sprite (with children from its timeline at its current frame), a shape or a text.
	 * Menus are driven from C++ the way their scripts would: by instance name (Find("RightMeters_mc.AmmoCount_mc")),
	 * moving to frames or labels, setting texts, positions, scales, alpha and visibility, and adding linkage-class
	 * symbols (list entries) as children. Sprites don't play unless told to (Play / PlayTo), since their stop() calls
	 * live in scripts that aren't run.
	 */
	class CEUI_API FSwfNode : public TSharedFromThis<FSwfNode>
	{
	public:
		/**
		 * A script runtime (CEUI/As3.h) told what the timelines do: a child placed or dropped (it binds objects to them),
		 * a sprite on a new frame (its frame script). Children inherit their parent's host.
		 */
		struct IHost
		{
			virtual ~IHost() = default;
			virtual void OnPlaced(FSwfNode& Parent, FSwfNode& Child) {}
			virtual void OnRemoved(FSwfNode& Parent, FSwfNode& Child) {}
			virtual void OnFrame(FSwfNode& Node) {}
		};
		IHost* Host = nullptr;
		~FSwfNode();
		/** The node a parent kept for a child, for a script holding the child alone. */
		TSharedPtr<FSwfNode> GetChildRef(const FSwfNode* Child) const;
		/** The script object for this node (the runtime's; opaque here). */
		void* ScriptObject = nullptr;
		/** An empty node of a kind, made by a script (new Sprite(), new TextField(), new Shape()). */
		static TSharedPtr<FSwfNode> CreateEmpty(const TSharedPtr<const FSwfMovie>& Movie, ESwfCharacter Type);
		/** What a script drew (its Graphics), under its children. */
		TSharedPtr<FSwfShape> Drawn;
		/** A text field's definition: the movie's, or its own once a script made or changed it. */
		const FSwfEditText* GetEditText() const;
		FSwfEditText& EditTextForWrite();
		/** A mask a script set (the node's drawn only inside the mask's area; the mask isn't drawn). */
		TWeakPtr<FSwfNode> Mask;
		bool bIsMask = false;
		/** Takes a child out of the list (a timeline child a script removed stays out until its timeline places it anew). */
		void Detach(FSwfNode* Child);
		/** Moves a child to an index in the list (the drawing order). */
		void SetChildIndex(FSwfNode* Child, int32 Index);
		/** Adds a child at an index of the list (INDEX_NONE: on top). */
		FSwfNode* InsertChild(const TSharedPtr<FSwfNode>& Child, int32 Index);
		void SetName(const FString& InName) { Name = InName; }
		bool IsTimelineChild() const { return !bAdded; }
		/** A display object for a character of a movie (0: the movie's main timeline). */
		static TSharedPtr<FSwfNode> Create(const TSharedPtr<const FSwfMovie>& Movie, uint16 Character);
		/** A linkage-class symbol of a movie ("InvListEntry"), or null. */
		static TSharedPtr<FSwfNode> CreateClass(const TSharedPtr<const FSwfMovie>& Movie, const FString& ClassName);
		/**
		 * A picture from outside the movie (a texture the game loads into a holder clip, such as the world map), drawn
		 * over (0,0)-(Size). The brush's resource must be kept alive by the caller.
		 */
		static TSharedPtr<FSwfNode> CreateImage(const TSharedPtr<const FSwfMovie>& Movie, const TSharedPtr<FSlateBrush>& Brush, const FVector2f& Size);
		const FSlateBrush* GetImage() const { return Image.Get(); }
		FVector2f GetImageSize() const { return ImageSize; }

		// Tree.
		FSwfNode* Find(FStringView Path);
		FSwfNode* GetChild(FStringView Name);
		const TArray<TSharedPtr<FSwfNode>>& GetChildren() const { return Children; }
		FSwfNode* GetParent() const { return Parent; }
		/** Adds a child (made by Create / CreateClass) at a depth, above the timeline's (kept across frames). */
		FSwfNode* AddChild(const TSharedPtr<FSwfNode>& Child, const FString& InName, int32 InDepth = INDEX_NONE);
		void RemoveChild(const FSwfNode* Child);
		/** Removes children added with AddChild. */
		void RemoveAddedChildren();

		// Timeline.
		int32 GetFrame() const { return Frame; }
		int32 GetFrameCount() const;
		void GotoFrame(int32 InFrame);
		/** Returns false when the label isn't in this sprite's timeline. */
		bool GotoLabel(const FString& Label);
		int32 FindLabel(const FString& Label) const;
		void Play() { bPlaying = true; StopAt = INDEX_NONE; }
		/** Plays forward until a frame (then stops there). */
		void PlayTo(int32 InFrame) { bPlaying = true; StopAt = InFrame; }
		void Stop() { bPlaying = false; }
		bool IsPlaying() const { return bPlaying; }
		/** Advances playing sprites (this and below) at the movie's frame rate. */
		void Tick(float DeltaSeconds);

		// Properties.
		void SetVisible(bool bInVisible) { bVisible = bInVisible; bVisibleLocked = true; }
		bool IsVisible() const { return bVisible; }
		void SetAlpha(float Alpha) { Color.Mul.A = Alpha; Color.Add.A = 0.f; bColorLocked = true; }
		float GetAlpha() const { return Color.Mul.A; }
		void SetColorTransform(const FSwfColorTransform& InColor) { Color = InColor; bColorLocked = true; }
		const FSwfColorTransform& GetColorTransform() const { return Color; }
		void SetMatrix(const FSwfMatrix& InMatrix) { Matrix = InMatrix; bMatrixLocked = true; }
		const FSwfMatrix& GetMatrix() const { return Matrix; }
		FVector2f GetPosition() const { return FVector2f(Matrix.TX, Matrix.TY); }
		void SetPosition(const FVector2f& Position) { Matrix.TX = Position.X; Matrix.TY = Position.Y; bMatrixLocked = true; }
		/** Sets the scale keeping rotation (scale of each axis). */
		void SetScale(float X, float Y);
		FVector2f GetScale() const { return FVector2f(Matrix.ScaleX(), Matrix.ScaleY()); }
		/** The placement before any script change (as the timeline set it). */
		const FSwfMatrix& GetTimelineMatrix() const { return TimelineMatrix; }

		// Text fields.
		bool IsText() const { return Type == ESwfCharacter::EditText; }
		void SetText(const FString& InText, bool bInHtml = false) { Text = InText; bHtml = bInHtml; }
		const FString& GetText() const { return Text; }
		bool IsHtml() const { return bHtml; }
		/** Overrides the text colour (sRGB 0..1), or clears the override. */
		void SetTextColor(TOptional<FLinearColor> InColor) { TextColor = InColor; }
		const TOptional<FLinearColor>& GetTextColor() const { return TextColor; }
		/** As a script's autoSize: the field grows to its text instead of cutting it off at its box. */
		void SetAutoSize(bool bInAutoSize) { bAutoSize = bInAutoSize; }
		bool IsAutoSize() const { return bAutoSize; }
		/** Scaleform's TextFieldEx.setTextAutoSize "shrink": text wider than its box is drawn smaller to fit it. */
		void SetShrinkToFit(bool bInShrink) { bShrinkToFit = bInShrink; }
		bool IsShrinkToFit() const { return bShrinkToFit; }

		const FSwfMovie& GetMovie() const { return *Movie; }
		const TSharedPtr<const FSwfMovie>& GetMovieRef() const { return Movie; }
		uint16 GetCharacter() const { return Character; }
		ESwfCharacter GetType() const { return Type; }
		int32 GetCharacterIndex() const { return Index; }
		const FString& GetName() const { return Name; }
		int32 GetDepth() const { return Depth; }
		uint16 GetClipDepth() const { return ClipDepth; }
		const TArray<FSwfFilter>& GetFilters() const { return Filters; }
		uint8 GetBlend() const { return Blend; }

		/** This node to the root's space (through its parents). */
		FSwfMatrix GetConcatenatedMatrix() const;
		/** Bounds in this node's space (shapes, texts and children, ignoring visibility when bAll). */
		FBox2f GetLocalBounds(bool bAll = false) const;
		/** One line per node below (name, kind, visibility, alpha, position, text), for debugging. */
		void Describe(TArray<FString>& OutLines, int32 MaxDepth = 8, int32 Indent = 0) const;

	private:
		void Rebuild(int32 TargetFrame);

		TSharedPtr<const FSwfMovie> Movie;
		uint16 Character = 0;
		ESwfCharacter Type = ESwfCharacter::None;
		int32 Index = INDEX_NONE;
		FString Name;
		int32 Depth = 0;
		int32 TimelineDepth = 0;
		uint16 ClipDepth = 0;
		/** Timeline children scripts removed (depth << 16 | frame placed). */
		TSet<uint32> Removed;
		TSharedPtr<FSwfEditText> OwnText;
		/** The frame it was placed on (to tell a re-placed object from the one before). */
		int32 PlacedFrame = INDEX_NONE;
		bool bAdded = false;

		FSwfMatrix Matrix, TimelineMatrix;
		FSwfColorTransform Color;
		TArray<FSwfFilter> Filters;
		uint8 Blend = 0;
		bool bVisible = true;
		bool bMatrixLocked = false, bColorLocked = false, bVisibleLocked = false;

		FSwfNode* Parent = nullptr;
		TArray<TSharedPtr<FSwfNode>> Children;
		int32 Frame = 0;
		bool bPlaying = false;
		int32 StopAt = INDEX_NONE;
		float Clock = 0.f;

		FString Text;
		bool bHtml = false;
		TOptional<FLinearColor> TextColor;
		bool bAutoSize = false;
		bool bShrinkToFit = false;
		TSharedPtr<FSlateBrush> Image;
		FVector2f ImageSize = FVector2f::ZeroVector;
	};
}
