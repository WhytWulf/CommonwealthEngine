// SPDX-License-Identifier: MIT
#pragma once

#include "CEUI/SwfInstance.h"
#include "CEUI/SwfLibrary.h"
#include "Tasks/Task.h"
#include "UObject/GCObject.h"
#include "Widgets/SLeafWidget.h"

class UTexture2D;
struct FSlateBrush;

namespace CEUI
{
	/**
	 * Rasterized shapes and glyphs as textures, by what was drawn and at what pixel scale (in eighth-octave steps,
	 * so a resized or animated view reuses most of them); textures not drawn for a while are let go.
	 */
	class CEUI_API FSwfTextureCache : public FGCObject
	{
	public:
		struct FEntry
		{
			TObjectPtr<UTexture2D> Texture = nullptr;
			TSharedPtr<FSlateBrush> Brush;
			/** Texture pixels to the shape's space (rasterized scale and origin). */
			FVector2f Scale = FVector2f(1.f, 1.f);
			FVector2f Origin = FVector2f::ZeroVector;
			FVector2f Size = FVector2f::ZeroVector;
			uint64 LastFrame = 0;
		};
		/**
		 * A shape for a linear transform to pixels (null when it draws nothing). Big ones are rasterized off the game
		 * thread: until theirs is ready, the shape at the scale last drawn stands in (or nothing, the first time).
		 */
		const FEntry* GetShape(const TSharedPtr<const FSwfMovie>& Movie, const FSwfShape& Shape, const FSwfMatrix& ToPixels);
		/** A glyph at a pixel em size. */
		const FEntry* GetGlyph(const FSwfFont& Font, int32 Glyph, float PixelEm);
		/** Lets go of what wasn't drawn in the last few hundred frames. */
		void EndFrame();
		int32 Num() const { return Entries.Num(); }

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
		virtual FString GetReferencerName() const override { return TEXT("CEUI::FSwfTextureCache"); }

	private:
		const FEntry* Make(uint64 Hash, const FSwfMovie* Movie, const FSwfShape& Shape, const FSwfMatrix& Raster, bool bGlyph);
		const FEntry* AddEntry(uint64 Hash, const struct FSwfImage& Image, const FSwfMatrix& Raster);

		struct FPending
		{
			UE::Tasks::TTask<TSharedPtr<struct FSwfImage>> Task;
			FSwfMatrix Raster;
			uint64 ShapeKey = 0;
		};
		TMap<uint64, FPending> Pending;
		/** Shape (and generation) -> the entry last drawn for it, to stand in while another scale is being made. */
		TMap<uint64, uint64> LastForShape;
		TMap<uint64, FEntry> Entries;
		TSet<uint64> Empty;
		uint64 FrameCounter = 1;
	};

	/**
	 * Draws a display tree (a menu movie) over its geometry: the stage scaled to fit the height (centred), tinted by
	 * the view colour (the game's HUD / Pip-Boy colour), with masks as clipping and drop shadows / glows as offset
	 * copies. Text fields lay out their (HTML) text with the movie's fonts.
	 */
	class CEUI_API SSwfView : public SLeafWidget
	{
	public:
		// (FVector2f doesn't zero itself: without the default, views made without a StageSize copied whatever was in
		// memory, and when that read as two tiny positive numbers the stage was taken as next to nothing across and
		// every menu drawn far off the screen: the wait menu showed on some openings and not others.)
		SLATE_BEGIN_ARGS(SSwfView) : _TickRoot(true), _StageSize(FVector2f::ZeroVector) {}
			SLATE_ARGUMENT(TSharedPtr<FSwfLibrary>, Library)
			SLATE_ARGUMENT(TSharedPtr<FSwfNode>, Root)
			/** Plays the root's timelines (off when a script player runs the movie). */
			SLATE_ARGUMENT(bool, TickRoot)
			/** The stage's size, if not the root movie's (a movie run inside another's stage, as HUD widgets in the HUD's). */
			SLATE_ARGUMENT(FVector2f, StageSize)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs);
		void SetRoot(const TSharedPtr<FSwfNode>& InRoot) { Root = InRoot; }
		const TSharedPtr<FSwfNode>& GetRoot() const { return Root; }
		/** Multiplies every colour (sRGB 0..1). */
		void SetTint(const FLinearColor& InTint) { Tint = InTint; }
		/** A dark outline behind everything drawn (readable over bright ground): its opacity, 0 for none. */
		void SetOutline(float InAlpha) { OutlineAlpha = FMath::Clamp(InAlpha, 0.f, 1.f); }
		/** How much wider than the stage the view is, in stage units (the stage is fit to the height). */
		float GetExtraWidth() const { return ExtraWidth; }
		/** A point on the screen (absolute) in the root's space. */
		FVector2f AbsoluteToStage(const FVector2D& Absolute) const;
		/** Bounds of a node in the root's space. */
		FBox2f GetStageBounds(const FSwfNode& Node) const;
		/** How the text in a field would be laid out: its width in the field's space (for sizing backgrounds). */
		float MeasureText(const FSwfNode& Node) const;
		/** Where a text field's laid-out text ends, in the field's own space (below its last line; wrapped lines included). */
		float MeasureTextBottom(const FSwfNode& Node) const;

		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
			FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
		virtual FVector2D ComputeDesiredSize(float) const override;

	private:
		struct FPaintContext;
		void PaintNode(FPaintContext& Context, const FSwfNode& Node, const FSwfMatrix& Parent, const FSwfColorTransform& ParentColor) const;
		void PaintShape(FPaintContext& Context, const TSharedPtr<const FSwfMovie>& Movie, const FSwfShape& Shape, const FSwfMatrix& M, const FSwfColorTransform& Cx) const;
		void PaintEditText(FPaintContext& Context, const FSwfNode& Node, const FSwfMatrix& M, const FSwfColorTransform& Cx) const;
		void PaintStaticText(FPaintContext& Context, const FSwfMovie& Movie, const FSwfStaticText& Text, const FSwfMatrix& M, const FSwfColorTransform& Cx) const;
		void PaintGlyph(FPaintContext& Context, const FSwfFont& Font, int32 Glyph, const FSwfMatrix& GlyphToStage, const FLinearColor& Color) const;
		FSwfMatrix StageToLocal(const FVector2f& LocalSize) const;

		/** Lines of laid out glyphs for a text field. */
		struct FGlyphRun { const FSwfFont* Font = nullptr; int32 Glyph = 0; FVector2f Pen; float Size = 0.f; FLinearColor Color; };
		void LayoutText(const FSwfNode& Node, TArray<FGlyphRun>& Out, float* OutWidth = nullptr, float* OutBottom = nullptr) const;

		TSharedPtr<FSwfLibrary> Library;
		bool bTickRoot = true;
		FVector2f StageSizeOverride = FVector2f::ZeroVector;
		FVector2f GetStage() const;
		TSharedPtr<FSwfNode> Root;
		TSharedPtr<FSwfTextureCache> Cache;
		FLinearColor Tint = FLinearColor::White;
		float OutlineAlpha = 0.f;
		mutable FGeometry LastGeometry;
		mutable float ExtraWidth = 0.f;
		/** (ce.UI.PaintLog) this paint's boxes: drawn, without a texture resource, fully transparent. */
		mutable int32 DebugBoxes = 0, DebugNoResource = 0, DebugClear = 0;
	};
}
