// SPDX-License-Identifier: MIT
#include "CEUI/SwfView.h"

#include "CEUI/SwfRaster.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "Rendering/DrawElements.h"
#include "Styling/SlateBrush.h"
#include "TextureResource.h"

namespace CEUI
{
	namespace
	{
		/** This frame's rasterizing (ce.UI.MenuTiming logs a paint that spent long on it). */
		double MakeSeconds = 0.0, RasterSeconds = 0.0;
		int32 MakeCount = 0;

		/** The largest texture a shape is made at (a full-screen piece at 2560 x 1440 fits; bigger is drawn stretched). */
		constexpr int32 MaxTexture = 2048;

		/** Eighth-octave steps (sixteenth for glyphs) so nearby scales share a texture. */
		float Quantize(float Scale, float Steps, int32& OutIndex)
		{
			Scale = FMath::Clamp(Scale, 1.f / 256.f, 256.f);
			OutIndex = FMath::RoundToInt(FMath::Log2(Scale) * Steps);
			return FMath::Exp2(OutIndex / Steps);
		}

		/** sRGB-space colour (as the movies author it) to what Slate expects (linear), alpha as is. */
		FLinearColor ToSlate(const FLinearColor& C)
		{
			FLinearColor L = FLinearColor::FromSRGBColor(FColor(uint8(FMath::Clamp(C.R, 0.f, 1.f) * 255.f + 0.5f),
				uint8(FMath::Clamp(C.G, 0.f, 1.f) * 255.f + 0.5f), uint8(FMath::Clamp(C.B, 0.f, 1.f) * 255.f + 0.5f)));
			L.A = FMath::Clamp(C.A, 0.f, 1.f);
			return L;
		}
	}

	const FSwfTextureCache::FEntry* FSwfTextureCache::Make(uint64 Hash, const FSwfMovie* Movie, const FSwfShape& Shape, const FSwfMatrix& Raster, bool bGlyph)
	{
		if (FEntry* Found = Entries.Find(Hash))
		{
			Found->LastFrame = FrameCounter;
			return Found;
		}
		if (Empty.Contains(Hash))
		{
			return nullptr;
		}
		const double MakeStart = FPlatformTime::Seconds();
		ON_SCOPE_EXIT { MakeSeconds += FPlatformTime::Seconds() - MakeStart; ++MakeCount; };
		FSwfImage Image;
		const bool bRasterized = RasterizeShape(Shape, Raster, Movie, Image, bGlyph, MaxTexture);
		RasterSeconds += FPlatformTime::Seconds() - MakeStart;
		if (const double Took = FPlatformTime::Seconds() - MakeStart; Took > 0.02)
		{
			static const IConsoleVariable* Timing = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.UI.MenuTiming"));
			if (Timing && Timing->GetBool())
			{
				int32 Edges = 0;
				for (const FSwfPath& Path : Shape.Paths) Edges += Path.Edges.Num();
				UE_LOG(LogCEUI, Log, TEXT("Menu timing: %s %dx%d took %.1f ms to rasterize (%d paths, %d edges, %d fills, %d lines)"),
					bGlyph ? TEXT("glyph") : TEXT("shape"), Image.Width, Image.Height, Took * 1000.0, Shape.Paths.Num(), Edges, Shape.Fills.Num(), Shape.Lines.Num());
			}
		}
		if (!bRasterized)
		{
			Empty.Add(Hash);
			return nullptr;
		}
		return AddEntry(Hash, Image, Raster);
	}

	const FSwfTextureCache::FEntry* FSwfTextureCache::AddEntry(uint64 Hash, const FSwfImage& Image, const FSwfMatrix& Raster)
	{
		UTexture2D* Texture = UTexture2D::CreateTransient(Image.Width, Image.Height, PF_B8G8R8A8, NAME_None);
		if (!Texture)
		{
			Empty.Add(Hash);
			return nullptr;
		}
		Texture->SRGB = true;
		Texture->Filter = TF_Bilinear;
		Texture->AddressX = Texture->AddressY = TA_Clamp;
		Texture->LODGroup = TEXTUREGROUP_UI;
		Texture->NeverStream = true;
		{
			FTexture2DMipMap& Mip = Texture->GetPlatformData()->Mips[0];
			void* Data = Mip.BulkData.Lock(LOCK_READ_WRITE);
			FMemory::Memcpy(Data, Image.Pixels.GetData(), Image.Pixels.Num() * sizeof(FColor));
			Mip.BulkData.Unlock();
		}
		Texture->UpdateResource();
		FEntry& E = Entries.Add(Hash);
		E.Texture = Texture;
		E.Brush = MakeShared<FSlateBrush>();
		E.Brush->SetResourceObject(Texture);
		E.Brush->ImageSize = FVector2D(Image.Width, Image.Height);
		E.Brush->DrawAs = ESlateBrushDrawType::Image;
		E.Scale = FVector2f(Raster.A, Raster.D);
		E.Origin = Image.Origin;
		E.Size = FVector2f(float(Image.Width), float(Image.Height));
		E.LastFrame = FrameCounter;
		return &E;
	}

	const FSwfTextureCache::FEntry* FSwfTextureCache::GetShape(const TSharedPtr<const FSwfMovie>& Movie, const FSwfShape& Shape, const FSwfMatrix& ToPixels)
	{
		const float Big = FMath::Max(FMath::Max(FMath::Abs(ToPixels.A), FMath::Abs(ToPixels.D)), FMath::Max(FMath::Abs(ToPixels.B), FMath::Abs(ToPixels.C)));
		const bool bAxisAligned = FMath::Abs(ToPixels.B) <= Big * 1e-3f && FMath::Abs(ToPixels.C) <= Big * 1e-3f;
		float SX, SY;
		if (bAxisAligned && Shape.Lines.Num() > 0)
		{
			// Strokes are drawn at their own width for each axis, as they'd be scaled.
			SX = FMath::Abs(ToPixels.A);
			SY = FMath::Abs(ToPixels.D);
		}
		else
		{
			// Fills stretch with the drawing transform; one scale, the larger, keeps them sharp.
			SX = SY = bAxisAligned ? FMath::Max(FMath::Abs(ToPixels.A), FMath::Abs(ToPixels.D)) : FMath::Sqrt(FMath::Abs(ToPixels.Determinant()));
		}
		// Keep huge stretches (full-screen backgrounds) within a texture.
		const FVector2f Extent = Shape.Bounds.bIsValid ? Shape.Bounds.GetSize() : FVector2f(1.f, 1.f);
		SX = FMath::Min(SX, float(MaxTexture - 8) / FMath::Max(1.f, Extent.X));
		SY = FMath::Min(SY, float(MaxTexture - 8) / FMath::Max(1.f, Extent.Y));
		int32 IX, IY;
		const float QX = Quantize(SX, 8.f, IX), QY = Quantize(SY, 8.f, IY);
		const uint64 ShapeKey = uint64(HashCombine(PointerHash(&Shape), Shape.Generation));
		const uint64 Hash = (ShapeKey << 20) ^ (uint64(IX & 0x3FF) << 10) ^ uint64(IY & 0x3FF);
		const FSwfMatrix Raster = FSwfMatrix::Scale(QX, QY);
		auto Remember = [&](const FEntry* E) -> const FEntry* { if (E) LastForShape.Add(ShapeKey, Hash); return E; };
		if (FEntry* Found = Entries.Find(Hash))
		{
			Found->LastFrame = FrameCounter;
			return Remember(Found);
		}
		if (Empty.Contains(Hash)) return nullptr;
		if (FPending* P = Pending.Find(Hash))
		{
			if (P->Task.IsCompleted())
			{
				const TSharedPtr<FSwfImage> Image = P->Task.GetResult();
				const FSwfMatrix Made = P->Raster;
				Pending.Remove(Hash);
				if (!Image.IsValid()) { Empty.Add(Hash); return nullptr; }
				return Remember(AddEntry(Hash, *Image, Made));
			}
		}
		else
		{
			// Small ones (most of a menu, every glyph) are quick: made now. Big ones (backgrounds, frames, the HUD's
			// full-screen pieces) took a quarter to two seconds each on the game thread, and came back every time the
			// view changed scale or the shape had been let go: those are made on a worker.
			const FBox2f Px = Shape.Bounds.bIsValid ? Raster.TransformBox(Shape.Bounds) : FBox2f(ForceInit);
			const double Area = Px.bIsValid ? double(FMath::Min(Px.GetSize().X, float(MaxTexture))) * FMath::Min(Px.GetSize().Y, float(MaxTexture)) : 0.0;
			if (Area <= 64.0 * 64.0 || !Movie.IsValid()) return Remember(Make(Hash, Movie.Get(), Shape, Raster, false));
			if (Pending.Num() < 4)
			{
				const TSharedRef<const FSwfShape> Copy = MakeShared<FSwfShape>(Shape);
				const TSharedPtr<const FSwfMovie> Keep = Movie;
				FPending& New = Pending.Add(Hash);
				New.Raster = Raster;
				New.ShapeKey = ShapeKey;
				New.Task = UE::Tasks::Launch(TEXT("SwfRasterizeShape"), [Copy, Keep, Raster]() -> TSharedPtr<FSwfImage>
				{
					TSharedPtr<FSwfImage> Image = MakeShared<FSwfImage>();
					if (!RasterizeShape(*Copy, Raster, Keep.Get(), *Image, false, MaxTexture)) return nullptr;
					return Image;
				});
			}
		}
		// Meanwhile: the shape as last drawn (another scale), else nothing yet.
		if (const uint64* Last = LastForShape.Find(ShapeKey))
		{
			if (FEntry* Stand = Entries.Find(*Last))
			{
				Stand->LastFrame = FrameCounter;
				return Stand;
			}
		}
		return nullptr;
	}

	const FSwfTextureCache::FEntry* FSwfTextureCache::GetGlyph(const FSwfFont& Font, int32 Glyph, float PixelEm)
	{
		if (!Font.Glyphs.IsValidIndex(Glyph))
		{
			return nullptr;
		}
		// Text far bigger than any screen's (a field scaled up for a tween or a title, or one drawn mostly off the stage)
		// isn't worth more than this many pixels to the em: it's drawn stretched from that. Its letters were made at
		// 2048 x 2048 a piece, 60 ms each, on the game thread.
		PixelEm = FMath::Min(PixelEm, 256.f);
		int32 I;
		const float S = Quantize(PixelEm / Font.EmSize, 16.f, I);
		const uint64 Hash = (uint64(PointerHash(&Font)) << 32) ^ (uint64(Glyph) << 12) ^ uint64(I & 0xFFF) ^ (1ull << 63);
		return Make(Hash, nullptr, Font.Glyphs[Glyph], FSwfMatrix::Scale(S, S), true);
	}

	void FSwfTextureCache::EndFrame()
	{
		++FrameCounter;
		// Finished rasters are taken in every frame, asked for again or not: a shape that changed scale while one was
		// made (a tween) no longer asks for it, and left waiting it held one of the few worker slots for good; once
		// they were all held, no new big shape was ever drawn (the HUD's activate prompt).
		for (auto It = Pending.CreateIterator(); It; ++It)
		{
			if (!It.Value().Task.IsCompleted()) continue;
			const TSharedPtr<FSwfImage> Image = It.Value().Task.GetResult();
			if (Image.IsValid())
			{
				if (AddEntry(It.Key(), *Image, It.Value().Raster)) LastForShape.Add(It.Value().ShapeKey, It.Key());
			}
			else Empty.Add(It.Key());
			It.RemoveCurrent();
		}
		if ((FrameCounter & 127) != 0) return;
		for (auto It = Entries.CreateIterator(); It; ++It)
		{
			// (About a minute unseen: HUD pieces that come and go, the hit marker, a notification, stay made.)
			if (FrameCounter - It.Value().LastFrame > 3600) It.RemoveCurrent();
		}
	}

	void FSwfTextureCache::AddReferencedObjects(FReferenceCollector& Collector)
	{
		for (TPair<uint64, FEntry>& Pair : Entries)
		{
			Collector.AddReferencedObject(Pair.Value.Texture);
		}
	}

	struct SSwfView::FPaintContext
	{
		const FGeometry& Geometry;
		FSlateWindowElementList& Out;
		int32 Layer;
		float PixelScale;
		FSwfMatrix ToLocal;
		bool bShadow = false;
		FVector2f ShadowOffset = FVector2f::ZeroVector;
		FLinearColor ShadowColor = FLinearColor::Black;
		bool bInMask = false;
	};

	void SSwfView::Construct(const FArguments& InArgs)
	{
		Library = InArgs._Library;
		Root = InArgs._Root;
		bTickRoot = InArgs._TickRoot;
		StageSizeOverride = InArgs._StageSize;
		Cache = MakeShared<FSwfTextureCache>();
		SetCanTick(true);
	}

	FVector2D SSwfView::ComputeDesiredSize(float) const
	{
		return FVector2D(GetStage());
	}

	FVector2f SSwfView::GetStage() const
	{
		if (StageSizeOverride.X > 0.f && StageSizeOverride.Y > 0.f) return StageSizeOverride;
		return Root ? Root->GetMovie().StageSize : FVector2f(1280.f, 720.f);
	}

	void SSwfView::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		if (Root && bTickRoot) Root->Tick(InDeltaTime);
		if (Cache) Cache->EndFrame();
	}

	/**
	 * Scaleform's showAll: the whole stage on screen, as large as fits, centred. Usually that's fit to the height (a 16:9
	 * movie on a 16:9 or wider screen); a stage wider than the screen (the ultrawide interface mods' 1720x720 movies on
	 * 16:9) is fit to the width instead, rather than losing its sides.
	 */
	static float FitScale(const FVector2f& Size, const FVector2f& Stage)
	{
		return FMath::Min(Size.Y / FMath::Max(1.f, Stage.Y), Size.X / FMath::Max(1.f, Stage.X));
	}

	FSwfMatrix SSwfView::StageToLocal(const FVector2f& LocalSize) const
	{
		const FVector2f Stage = GetStage();
		const float Scale = FitScale(LocalSize, Stage);
		ExtraWidth = Scale > 0.f ? LocalSize.X / Scale - Stage.X : 0.f;
		return FSwfMatrix::Translation((LocalSize.X - Stage.X * Scale) * 0.5f, (LocalSize.Y - Stage.Y * Scale) * 0.5f) * FSwfMatrix::Scale(Scale, Scale);
	}

	FVector2f SSwfView::AbsoluteToStage(const FVector2D& Absolute) const
	{
		// StageToLocal by hand, backwards: the stage is scaled to the view's height and centred across.
		// The cached (tick / event) geometry is in desktop space, as pointer events are; the paint geometry is in
		// window space (it was off by the window's position on the screen).
		const FGeometry& Geometry = GetCachedGeometry();
		const FVector2f Local = FVector2f(Geometry.AbsoluteToLocal(Absolute));
		const FVector2f Size = FVector2f(Geometry.GetLocalSize());
		const FVector2f Stage = GetStage();
		const float Scale = FitScale(Size, Stage);
		if (Scale <= 0.f) return FVector2f::ZeroVector;
		return FVector2f((Local.X - (Size.X - Stage.X * Scale) * 0.5f) / Scale, (Local.Y - (Size.Y - Stage.Y * Scale) * 0.5f) / Scale);
	}

	FBox2f SSwfView::GetStageBounds(const FSwfNode& Node) const
	{
		return Node.GetConcatenatedMatrix().TransformBox(Node.GetLocalBounds());
	}

	/** A clip zone from its corners: an exact rectangle when it isn't turned (a scissor, not stencil clipping). */
	static FSlateClippingZone SwfClipZone(const FVector2f& TL, const FVector2f& TR, const FVector2f& BL, const FVector2f& BR)
	{
		const float E = 0.05f;
		if (FMath::Abs(TL.Y - TR.Y) < E && FMath::Abs(BL.Y - BR.Y) < E && FMath::Abs(TL.X - BL.X) < E && FMath::Abs(TR.X - BR.X) < E)
		{
			return FSlateClippingZone(FSlateRect(FMath::Min(TL.X, TR.X), FMath::Min(TL.Y, BL.Y), FMath::Max(TL.X, TR.X), FMath::Max(TL.Y, BL.Y)));
		}
		return FSlateClippingZone(TL, TR, BL, BR);
	}

	int32 SSwfView::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
	{
		LastGeometry = AllottedGeometry;
		if (!Root || !Library)
		{
			return LayerId;
		}
		const double PaintStart = FPlatformTime::Seconds();
		MakeSeconds = RasterSeconds = 0.0;
		MakeCount = 0;
		ON_SCOPE_EXIT
		{
			static const IConsoleVariable* Timing = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.UI.MenuTiming"));
			const double Ms = (FPlatformTime::Seconds() - PaintStart) * 1000.0;
			if (Timing && Timing->GetBool() && Ms > 5.0)
			{
				UE_LOG(LogCEUI, Log, TEXT("Menu timing: %s painted in %.1f ms (%d new textures in %.1f ms, rasterizing %.1f ms; %d cached)"),
					*Root->GetName(), Ms, MakeCount, MakeSeconds * 1000.0, RasterSeconds * 1000.0, Cache ? Cache->Num() : 0);
			}
		};
		FPaintContext Context{ AllottedGeometry, OutDrawElements, LayerId, AllottedGeometry.Scale, StageToLocal(FVector2f(AllottedGeometry.GetLocalSize())) };
		static TAutoConsoleVariable<int32> CVarPaintLog(TEXT("ce.UI.PaintLog"), 0, TEXT("Logs each SWF view's paint (layers used, size) about once a second."));
		const int32 FirstLayer = LayerId;
		const int32 ClipDepth0 = OutDrawElements.GetClippingStackDepth();
		DebugBoxes = DebugNoResource = DebugClear = 0;
		ON_SCOPE_EXIT
		{
			static TMap<const SSwfView*, double> LastLog;
			double& Last = LastLog.FindOrAdd(this);
			if (CVarPaintLog.GetValueOnGameThread() && FPlatformTime::Seconds() - Last > 0.5)
			{
				Last = FPlatformTime::Seconds();
				UE_LOG(LogCEUI, Log, TEXT("Paint: %s %p (%d top children) layers %d..%d, %d boxes (%d no texture resource, %d clear), size %s at %s scale %.2f, opacity %.2f, clip depth %d, culling %s; to local [%.3f %.3f %.3f %.3f | %.1f %.1f], stage %s (%s)"), *Root->GetName(), this,
					Root->GetChildren().Num(), FirstLayer, Context.Layer, DebugBoxes, DebugNoResource, DebugClear, *AllottedGeometry.GetLocalSize().ToString(),
					*AllottedGeometry.GetAbsolutePosition().ToString(), AllottedGeometry.Scale, InWidgetStyle.GetColorAndOpacityTint().A, ClipDepth0,
					*MyCullingRect.ToString(), Context.ToLocal.A, Context.ToLocal.B, Context.ToLocal.C, Context.ToLocal.D, Context.ToLocal.TX, Context.ToLocal.TY, *GetStage().ToString(), *Root->GetMovie().Path);
			}
		};
		FSwfColorTransform Base;
		Base.Mul = Tint;
		Base.Mul.A *= InWidgetStyle.GetColorAndOpacityTint().A;
		// The root's own placement applies like any node's.
		const int32 ClipDepth = OutDrawElements.GetClippingStackDepth();
		// The outline: the whole tree in black, a screen pixel or so out each diagonal, under the tree itself (as the
		// node filters' shadows are drawn; images are left out of it).
		if (OutlineAlpha > 0.004f)
		{
			// (Offsets are in local units: a stage unit, 720 to the screen's height, and never under a screen pixel.)
			const float Out = FMath::Max(Context.ToLocal.ScaleX(), 1.f / FMath::Max(0.01f, AllottedGeometry.Scale));
			Context.bShadow = true;
			Context.ShadowColor = FLinearColor(0.f, 0.f, 0.f, OutlineAlpha);
			for (const FVector2f Offset : { FVector2f(-Out, -Out), FVector2f(Out, -Out), FVector2f(-Out, Out), FVector2f(Out, Out) })
			{
				Context.ShadowOffset = Offset;
				PaintNode(Context, *Root, FSwfMatrix(), Base);
			}
			Context.bShadow = false;
			Context.ShadowOffset = FVector2f::ZeroVector;
		}
		PaintNode(Context, *Root, FSwfMatrix(), Base);
		// Clips pushed are popped again: one left behind would clip every widget painted after this one (the HUD's
		// compass masks once cut the workshop menu down to the compass's strip).
		if (OutDrawElements.GetClippingStackDepth() != ClipDepth)
		{
			static int32 Reported = 0;
			if (Reported++ < 5) UE_LOG(LogCEUI, Warning, TEXT("SWF view %s left the clip stack at %d (was %d)"), *Root->GetName(), OutDrawElements.GetClippingStackDepth(), ClipDepth);
			while (OutDrawElements.GetClippingStackDepth() > ClipDepth) OutDrawElements.PopClip();
		}
		return Context.Layer;
	}

	void SSwfView::PaintNode(FPaintContext& Context, const FSwfNode& Node, const FSwfMatrix& Parent, const FSwfColorTransform& ParentColor) const
	{
		if (!Node.IsVisible() || Node.bIsMask)
		{
			return;
		}
		// A script's mask: drawn inside the mask's area (its bounds).
		if (const TSharedPtr<FSwfNode> Mask = Node.Mask.Pin(); Mask && !Context.bInMask)
		{
			const FBox2f Box = Mask->GetLocalBounds(true);
			const FSwfMatrix ToLocal = Context.ToLocal * Mask->GetConcatenatedMatrix();
			auto Abs = [&](float X, float Y) { return FVector2f(Context.Geometry.LocalToAbsolute(FVector2f(ToLocal.Transform(FVector2f(X, Y))))); };
			if (!Box.bIsValid) return;
			Context.Out.PushClip(SwfClipZone(Abs(Box.Min.X, Box.Min.Y), Abs(Box.Max.X, Box.Min.Y), Abs(Box.Min.X, Box.Max.Y), Abs(Box.Max.X, Box.Max.Y)));
			Context.bInMask = true;
			PaintNode(Context, Node, Parent, ParentColor);
			Context.bInMask = false;
			Context.Out.PopClip();
			return;
		}
		const FSwfMatrix M = Parent * Node.GetMatrix();
		const FSwfColorTransform Cx = ParentColor * Node.GetColorTransform();
		if (Cx.Mul.A + Cx.Add.A <= 0.004f)
		{
			return;
		}
		// Drop shadows and outer glows: the node again, behind itself, in the filter's colour.
		if (!Context.bShadow)
		{
			for (const FSwfFilter& F : Node.GetFilters())
			{
				const bool bShadow = F.Type == FSwfFilter::DropShadow, bGlow = F.Type == FSwfFilter::Glow;
				if ((!bShadow && !bGlow) || F.bInner || F.bKnockout || F.Color.A * F.Strength < 0.05f) continue;
				const float ViewScale = Context.ToLocal.ScaleX();
				TArray<FVector2f, TInlineAllocator<4>> Offsets;
				if (bShadow)
				{
					Offsets.Add(FVector2f(FMath::Cos(F.Angle), FMath::Sin(F.Angle)) * F.Distance * ViewScale);
				}
				else
				{
					const float R = FMath::Clamp(FMath::Max(F.BlurX, F.BlurY) * 0.25f, 0.5f, 2.f) * ViewScale;
					Offsets = { FVector2f(-R, -R), FVector2f(R, -R), FVector2f(-R, R), FVector2f(R, R) };
				}
				Context.bShadow = true;
				Context.ShadowColor = F.Color;
				Context.ShadowColor.A = FMath::Clamp(F.Color.A * F.Strength * (bGlow ? 0.45f : 0.8f), 0.f, 1.f);
				for (const FVector2f& Offset : Offsets)
				{
					Context.ShadowOffset = Offset;
					PaintNode(Context, Node, Parent, ParentColor);
				}
				Context.bShadow = false;
				Context.ShadowOffset = FVector2f::ZeroVector;
				break;
			}
		}
		const FSwfMovie& Movie = Node.GetMovie();
		if (Node.Drawn && Node.Drawn->Paths.Num()) PaintShape(Context, Node.GetMovieRef(), *Node.Drawn, M, Cx);
		switch (Node.GetType())
		{
		case ESwfCharacter::Shape:
			PaintShape(Context, Node.GetMovieRef(), Movie.Shapes[Node.GetCharacterIndex()], M, Cx);
			break;
		case ESwfCharacter::EditText:
			PaintEditText(Context, Node, M, Cx);
			break;
		case ESwfCharacter::StaticText:
			PaintStaticText(Context, Movie, Movie.StaticTexts[Node.GetCharacterIndex()], M, Cx);
			break;
		case ESwfCharacter::Sprite:
		{
			int32 ClipEnd = -1;
			for (const TSharedPtr<FSwfNode>& Child : Node.GetChildren())
			{
				if (ClipEnd >= 0 && Child->GetDepth() > ClipEnd)
				{
					Context.Out.PopClip();
					ClipEnd = -1;
				}
				static TAutoConsoleVariable<int32> CVarNoMasks(TEXT("ce.UI.NoMasks"), 0, TEXT("Debug: 1 draws SWF timeline masks' contents unclipped; 2 also logs each mask's clip box once a second."));
				if (Child->GetClipDepth() > 0 && CVarNoMasks.GetValueOnGameThread() == 1) continue;
				if (Child->GetClipDepth() > 0)
				{
					if (ClipEnd >= 0) Context.Out.PopClip();
					// The mask's area (its bounds) clips what's above it, up to its clip depth.
					const FBox2f Box = Child->GetLocalBounds(true);
					const FSwfMatrix ToLocal = Context.ToLocal * M * Child->GetMatrix();
					auto Abs = [&](float X, float Y) { return FVector2f(Context.Geometry.LocalToAbsolute(FVector2f(ToLocal.Transform(FVector2f(X, Y))))); };
					if (CVarNoMasks.GetValueOnGameThread() == 2)
					{
						static double LastMaskLog = 0.0;
						if (FPlatformTime::Seconds() - LastMaskLog > 1.0) { LastMaskLog = FPlatformTime::Seconds(); }
						UE_LOG(LogCEUI, Log, TEXT("Mask %s.%s (depth %d..%d): box %s -> %s .. %s"), *Node.GetName(), *Child->GetName(), Child->GetDepth(), Child->GetClipDepth(), *Box.ToString(),
							*Abs(Box.Min.X, Box.Min.Y).ToString(), *Abs(Box.Max.X, Box.Max.Y).ToString());
					}
					if (Box.bIsValid)
					{
						Context.Out.PushClip(SwfClipZone(Abs(Box.Min.X, Box.Min.Y), Abs(Box.Max.X, Box.Min.Y), Abs(Box.Min.X, Box.Max.Y), Abs(Box.Max.X, Box.Max.Y)));
						ClipEnd = Child->GetClipDepth();
					}
					continue;
				}
				PaintNode(Context, *Child, M, Cx);
			}
			if (ClipEnd >= 0) Context.Out.PopClip();
			break;
		}
		default:
			if (const FSlateBrush* Image = Node.GetImage(); Image && !Context.bShadow)
			{
				const FSwfMatrix Full = Context.ToLocal * M;
				const FSlateRenderTransform Render(FMatrix2x2f(Full.A, Full.B, Full.C, Full.D), FVector2f(Full.TX, Full.TY));
				FSlateDrawElement::MakeBox(Context.Out, ++Context.Layer,
					Context.Geometry.MakeChild(FVector2f(Node.GetImageSize()), FSlateLayoutTransform(), Render, FVector2f::ZeroVector).ToPaintGeometry(),
					Image, ESlateDrawEffect::None, ToSlate(Cx.Apply(FLinearColor::White)));
			}
			break;
		}
	}

	void SSwfView::PaintShape(FPaintContext& Context, const TSharedPtr<const FSwfMovie>& Movie, const FSwfShape& Shape, const FSwfMatrix& M, const FSwfColorTransform& Cx) const
	{
		const FSwfMatrix Full = Context.ToLocal * M;
		const FSwfMatrix Pixels = FSwfMatrix::Scale(Context.PixelScale, Context.PixelScale) * Full;
		const FSwfTextureCache::FEntry* Entry = Cache->GetShape(Movie, Shape, Pixels);
		if (!Entry)
		{
			return;
		}
		// Texture pixels -> shape space -> local.
		const FSwfMatrix Box = Full * FSwfMatrix::Scale(1.f / Entry->Scale.X, 1.f / Entry->Scale.Y) * FSwfMatrix::Translation(Entry->Origin.X, Entry->Origin.Y);
		FLinearColor Color = Cx.Apply(FLinearColor::White);
		FVector2f Offset = FVector2f::ZeroVector;
		if (Context.bShadow)
		{
			Color = FLinearColor(Context.ShadowColor.R, Context.ShadowColor.G, Context.ShadowColor.B, Context.ShadowColor.A * Color.A);
			Offset = Context.ShadowOffset;
		}
		const FSlateRenderTransform Render(FMatrix2x2f(Box.A, Box.B, Box.C, Box.D), FVector2f(Box.TX + Offset.X, Box.TY + Offset.Y));
		++DebugBoxes; if (!Entry->Texture || !Entry->Texture->GetResource()) ++DebugNoResource; if (Color.A <= 0.004f) ++DebugClear;
		FSlateDrawElement::MakeBox(Context.Out, ++Context.Layer,
			Context.Geometry.MakeChild(Entry->Size, FSlateLayoutTransform(), Render, FVector2f::ZeroVector).ToPaintGeometry(),
			Entry->Brush.Get(), ESlateDrawEffect::None, ToSlate(Color));
	}

	void SSwfView::PaintGlyph(FPaintContext& Context, const FSwfFont& Font, int32 Glyph, const FSwfMatrix& GlyphToStage, const FLinearColor& Color) const
	{
		const FSwfMatrix Full = Context.ToLocal * GlyphToStage;
		const float PixelEm = Font.EmSize * FMath::Sqrt(FMath::Abs(Full.Determinant())) * Context.PixelScale;
		const FSwfTextureCache::FEntry* Entry = Cache->GetGlyph(Font, Glyph, PixelEm);
		if (!Entry)
		{
			return;
		}
		// Texture pixels -> glyph units -> local.
		const FSwfMatrix Box = Full * FSwfMatrix::Scale(1.f / Entry->Scale.X, 1.f / Entry->Scale.Y) * FSwfMatrix::Translation(Entry->Origin.X, Entry->Origin.Y);
		FLinearColor C = Color;
		FVector2f Offset = FVector2f::ZeroVector;
		if (Context.bShadow)
		{
			C = FLinearColor(Context.ShadowColor.R, Context.ShadowColor.G, Context.ShadowColor.B, Context.ShadowColor.A * Color.A);
			Offset = Context.ShadowOffset;
		}
		const FSlateRenderTransform Render(FMatrix2x2f(Box.A, Box.B, Box.C, Box.D), FVector2f(Box.TX + Offset.X, Box.TY + Offset.Y));
		++DebugBoxes; if (!Entry->Texture || !Entry->Texture->GetResource()) ++DebugNoResource; if (C.A <= 0.004f) ++DebugClear;
		FSlateDrawElement::MakeBox(Context.Out, ++Context.Layer,
			Context.Geometry.MakeChild(Entry->Size, FSlateLayoutTransform(), Render, FVector2f::ZeroVector).ToPaintGeometry(),
			Entry->Brush.Get(), ESlateDrawEffect::None, ToSlate(C));
	}

	void SSwfView::LayoutText(const FSwfNode& Node, TArray<FGlyphRun>& Out, float* OutWidth, float* OutBottom) const
	{
		const FSwfMovie& Movie = Node.GetMovie();
		const FSwfEditText& Def = *Node.GetEditText();
		TArray<FSwfTextRun> Runs;
		if (Node.IsHtml())
		{
			ParseHtmlText(Node.GetText(), Runs);
		}
		else
		{
			FSwfTextRun& Run = Runs.AddDefaulted_GetRef();
			Run.Text = Node.GetText();
		}
		struct FItem
		{
			const FSwfFont* Font = nullptr;
			int32 Glyph = INDEX_NONE;
			TCHAR Char = 0;
			float Advance = 0.f, Size = 0.f, Ascent = 0.f, Descent = 0.f;
			FLinearColor Color;
			int8 Align = 0;
		};
		TArray<FItem> Items;
		for (FSwfTextRun& Run : Runs)
		{
			FString Text = Run.Text;
			if (Text.TrimStart().StartsWith(TEXT("$"))) Text = Library->Translate(Text);
			const FSwfLibrary::FFontRef Ref = Library->FindFont(Movie, Def.Font, Def.FontClass, Run.Face, Run.bBold);
			if (!Ref) continue;
			const FSwfFont& Font = *Ref.Font;
			const float Size = Run.Size > 0.f ? Run.Size : Def.Height;
			const float Em = Size / Font.EmSize;
			FLinearColor Color = Node.GetTextColor().IsSet() ? Node.GetTextColor().GetValue() : Run.Color.IsSet() ? Run.Color.GetValue() : Def.Color;
			if (!Node.GetTextColor().IsSet() && !Run.Color.IsSet()) Color.A = Def.Color.A;
			const int8 Align = Run.Align >= 0 ? Run.Align : int8(Def.Align);
			for (const TCHAR Ch : Text)
			{
				FItem Item;
				Item.Font = &Font;
				Item.Char = Ch;
				Item.Size = Size;
				Item.Color = Color;
				Item.Align = Align;
				Item.Ascent = (Font.bHasLayout ? Font.Ascent : Font.EmSize * 0.9f) * Em;
				Item.Descent = (Font.bHasLayout ? Font.Descent : Font.EmSize * 0.2f) * Em;
				if (Ch != '\n')
				{
					Item.Glyph = Font.FindGlyph(Ch);
					if (Item.Glyph == INDEX_NONE && FChar::IsLower(Ch)) Item.Glyph = Font.FindGlyph(FChar::ToUpper(Ch));
					const float Advance = Item.Glyph != INDEX_NONE && Font.Advances.IsValidIndex(Item.Glyph) ? Font.Advances[Item.Glyph] * Em
						: Ch == ' ' ? Size * 0.25f : Size * 0.5f;
					Item.Advance = Advance + Run.LetterSpacing;
				}
				Items.Add(Item);
			}
		}
		const float Left = Def.Bounds.Min.X + 2.f + Def.LeftMargin;
		const float Width = FMath::Max(1.f, Def.Bounds.GetSize().X - 4.f - Def.LeftMargin - Def.RightMargin);
		// Shrink to fit (Scaleform's): the widest line wider than the box, everything smaller by as much (and lower by
		// half what it lost in height, to sit in the middle of where it was).
		float ShrinkDrop = 0.f;
		if (Node.IsShrinkToFit() && !Def.bWordWrap && Def.Bounds.bIsValid)
		{
			float Widest = 0.f, Line = 0.f;
			for (const FItem& Item : Items)
			{
				if (Item.Char == '\n') { Widest = FMath::Max(Widest, Line); Line = 0.f; continue; }
				Line += Item.Advance;
			}
			Widest = FMath::Max(Widest, Line);
			if (Widest > Width)
			{
				const float Scale = FMath::Max(Width / Widest, 0.25f);
				float Tallest = 0.f;
				for (const FItem& Item : Items) Tallest = FMath::Max(Tallest, Item.Ascent + Item.Descent);
				ShrinkDrop = Tallest * (1.f - Scale) * 0.5f;
				for (FItem& Item : Items)
				{
					Item.Size *= Scale;
					Item.Advance *= Scale;
					Item.Ascent *= Scale;
					Item.Descent *= Scale;
				}
			}
		}
		// Break into lines: at newlines, and at spaces when word wrapping runs past the width.
		TArray<TPair<int32, int32>> Lines;
		{
			int32 Start = 0, LastSpace = INDEX_NONE;
			float X = 0.f;
			for (int32 i = 0; i < Items.Num(); ++i)
			{
				if (Items[i].Char == '\n')
				{
					Lines.Add({ Start, i });
					Start = i + 1;
					X = 0.f;
					LastSpace = INDEX_NONE;
					continue;
				}
				if (Items[i].Char == ' ') LastSpace = i;
				X += Items[i].Advance;
				if (Def.bWordWrap && X > Width && i > Start)
				{
					const int32 Break = LastSpace != INDEX_NONE ? LastSpace : i;
					Lines.Add({ Start, Break });
					Start = LastSpace != INDEX_NONE ? LastSpace + 1 : i;
					LastSpace = INDEX_NONE;
					X = 0.f;
					for (int32 j = Start; j <= i; ++j) X += Items[j].Advance;
				}
			}
			Lines.Add({ Start, Items.Num() });
		}
		float Y = Def.Bounds.Min.Y + 2.f + ShrinkDrop;
		float MaxWidth = 0.f;
		for (const TPair<int32, int32>& Line : Lines)
		{
			float Ascent = 0.f, Descent = 0.f, LineWidth = 0.f;
			int8 Align = int8(Def.Align);
			for (int32 i = Line.Key; i < Line.Value; ++i)
			{
				Ascent = FMath::Max(Ascent, Items[i].Ascent);
				Descent = FMath::Max(Descent, Items[i].Descent);
				LineWidth += Items[i].Advance;
				Align = Items[i].Align;
			}
			if (Line.Key == Line.Value && Items.IsValidIndex(Line.Key - 1))
			{
				Ascent = Items[Line.Key - 1].Ascent;
				Descent = Items[Line.Key - 1].Descent;
			}
			// Trailing spaces don't count for alignment.
			for (int32 i = Line.Value - 1; i >= Line.Key && Items[i].Char == ' '; --i) LineWidth -= Items[i].Advance;
			MaxWidth = FMath::Max(MaxWidth, LineWidth);
			float X = Left;
			if (Align == 1) X = Left + Width - LineWidth;
			else if (Align == 2) X = Left + (Width - LineWidth) * 0.5f;
			const float Baseline = Y + Ascent;
			for (int32 i = Line.Key; i < Line.Value; ++i)
			{
				if (Items[i].Glyph != INDEX_NONE && Items[i].Char != ' ')
				{
					FGlyphRun& G = Out.AddDefaulted_GetRef();
					G.Font = Items[i].Font;
					G.Glyph = Items[i].Glyph;
					G.Pen = FVector2f(X, Baseline);
					G.Size = Items[i].Size;
					G.Color = Items[i].Color;
				}
				X += Items[i].Advance;
			}
			Y += Ascent + Descent + Def.Leading;
		}
		if (OutWidth) *OutWidth = MaxWidth;
		if (OutBottom) *OutBottom = Y;
	}

	float SSwfView::MeasureText(const FSwfNode& Node) const
	{
		if (!Node.IsText() || !Library) return 0.f;
		TArray<FGlyphRun> Glyphs;
		float Width = 0.f;
		LayoutText(Node, Glyphs, &Width);
		return Width;
	}

	float SSwfView::MeasureTextBottom(const FSwfNode& Node) const
	{
		if (!Node.IsText() || !Library) return 0.f;
		TArray<FGlyphRun> Glyphs;
		float Bottom = 0.f;
		LayoutText(Node, Glyphs, nullptr, &Bottom);
		return Bottom;
	}

	void SSwfView::PaintEditText(FPaintContext& Context, const FSwfNode& Node, const FSwfMatrix& M, const FSwfColorTransform& Cx) const
	{
		TArray<FGlyphRun> Glyphs;
		LayoutText(Node, Glyphs);
		if (Glyphs.Num() == 0) return;
		// Text stays inside its field, as Flash draws it (fields that size themselves grow instead).
		const FSwfEditText& Def = *Node.GetEditText();
		const bool bClip = !Def.bAutoSize && !Node.IsAutoSize() && Def.Bounds.bIsValid;
		if (bClip)
		{
			const FSwfMatrix ToLocal = Context.ToLocal * M;
			const FBox2f& B = Def.Bounds;
			auto Abs = [&](float X, float Y) { return FVector2f(Context.Geometry.LocalToAbsolute(FVector2f(ToLocal.Transform(FVector2f(X, Y))))); };
			Context.Out.PushClip(SwfClipZone(Abs(B.Min.X, B.Min.Y), Abs(B.Max.X, B.Min.Y), Abs(B.Min.X, B.Max.Y), Abs(B.Max.X, B.Max.Y)));
		}
		for (const FGlyphRun& G : Glyphs)
		{
			const float S = G.Size / G.Font->EmSize;
			PaintGlyph(Context, *G.Font, G.Glyph, M * FSwfMatrix::Translation(G.Pen.X, G.Pen.Y) * FSwfMatrix::Scale(S, S), Cx.Apply(G.Color));
		}
		if (bClip) Context.Out.PopClip();
	}

	void SSwfView::PaintStaticText(FPaintContext& Context, const FSwfMovie& Movie, const FSwfStaticText& Text, const FSwfMatrix& M, const FSwfColorTransform& Cx) const
	{
		for (const FSwfStaticText::FRun& Run : Text.Runs)
		{
			const FSwfCharacter* C = Movie.Find(Run.Font);
			const FSwfFont* Font = C && C->Type == ESwfCharacter::Font ? &Movie.Fonts[C->Index] : nullptr;
			if (!Font) continue;
			const float S = Run.Height / Font->EmSize;
			FVector2f Pen = Run.Origin;
			for (int32 i = 0; i < Run.Glyphs.Num(); ++i)
			{
				PaintGlyph(Context, *Font, Run.Glyphs[i], M * Text.Matrix * FSwfMatrix::Translation(Pen.X, Pen.Y) * FSwfMatrix::Scale(S, S), Cx.Apply(Run.Color));
				Pen.X += Run.Advances[i];
			}
		}
	}
}
