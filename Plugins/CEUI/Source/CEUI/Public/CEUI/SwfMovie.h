// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

CEUI_API DECLARE_LOG_CATEGORY_EXTERN(LogCEUI, Log, All);

/**
 * Interface movies: the SWF files the game's menus are drawn from (Interface/*.swf in the user's data), read from the
 * published SWF file format: the character dictionary (shapes, sprites, text fields, fonts, bitmaps) and timelines.
 * Coordinates are converted from twips to pixels (1/20). The movies' ActionScript isn't run: menus are driven from
 * C++ through the named instances (CEUI/SwfInstance.h).
 */
namespace CEUI
{
	/** A 2D affine transform: x' = A x + C y + TX, y' = B x + D y + TY (SWF's ScaleX, RotateSkew0, RotateSkew1, ScaleY). */
	struct CEUI_API FSwfMatrix
	{
		float A = 1.f, B = 0.f, C = 0.f, D = 1.f, TX = 0.f, TY = 0.f;

		FVector2f Transform(const FVector2f& P) const { return FVector2f(A * P.X + C * P.Y + TX, B * P.X + D * P.Y + TY); }
		FVector2f TransformVector(const FVector2f& P) const { return FVector2f(A * P.X + C * P.Y, B * P.X + D * P.Y); }
		/** This after Child: (this * Child)(p) = this(Child(p)). */
		FSwfMatrix operator*(const FSwfMatrix& Child) const
		{
			FSwfMatrix R;
			R.A = A * Child.A + C * Child.B;
			R.B = B * Child.A + D * Child.B;
			R.C = A * Child.C + C * Child.D;
			R.D = B * Child.C + D * Child.D;
			R.TX = A * Child.TX + C * Child.TY + TX;
			R.TY = B * Child.TX + D * Child.TY + TY;
			return R;
		}
		FSwfMatrix Inverse() const;
		float Determinant() const { return A * D - B * C; }
		/** Lengths of the transformed unit axes. */
		float ScaleX() const { return FMath::Sqrt(A * A + B * B); }
		float ScaleY() const { return FMath::Sqrt(C * C + D * D); }
		static FSwfMatrix Translation(float X, float Y) { FSwfMatrix M; M.TX = X; M.TY = Y; return M; }
		static FSwfMatrix Scale(float X, float Y) { FSwfMatrix M; M.A = X; M.D = Y; return M; }
		FBox2f TransformBox(const FBox2f& Box) const;
	};

	/** c' = c * Mul + Add, channels 0..1 (Add is SWF's -255..255 over 255). */
	struct CEUI_API FSwfColorTransform
	{
		FLinearColor Mul = FLinearColor::White;
		FLinearColor Add = FLinearColor(0.f, 0.f, 0.f, 0.f);

		/** This after Child. */
		FSwfColorTransform operator*(const FSwfColorTransform& Child) const
		{
			FSwfColorTransform R;
			R.Mul = Child.Mul * Mul;
			R.Add = Child.Add * Mul + Add;
			return R;
		}
		FLinearColor Apply(const FLinearColor& Color) const
		{
			const FLinearColor C = Color * Mul + Add;
			return FLinearColor(FMath::Clamp(C.R, 0.f, 1.f), FMath::Clamp(C.G, 0.f, 1.f), FMath::Clamp(C.B, 0.f, 1.f), FMath::Clamp(C.A, 0.f, 1.f));
		}
		bool IsIdentity() const { return Mul == FLinearColor::White && Add == FLinearColor(0.f, 0.f, 0.f, 0.f); }
	};

	enum class ESwfFill : uint8 { Solid, Linear, Radial, Focal, Bitmap };

	struct FSwfGradientStop
	{
		float Ratio = 0.f; // 0..1
		FLinearColor Color; // straight alpha, 0..1 in the file's (sRGB) space
	};

	struct FSwfFill
	{
		ESwfFill Type = ESwfFill::Solid;
		FLinearColor Color = FLinearColor::White;
		/** Gradients: the gradient square (-819.2..819.2 px) to shape space; bitmaps: bitmap pixels (x20) to shape space. */
		FSwfMatrix Matrix;
		TArray<FSwfGradientStop> Stops;
		float Focal = 0.f;
		uint16 Bitmap = 0;
		bool bRepeat = true;
		bool bSmooth = true;
	};

	struct FSwfLine
	{
		float Width = 0.f; // px; 0 = hairline
		FLinearColor Color = FLinearColor::White;
		bool bHasFill = false;
		FSwfFill Fill;
		/** Whether the stroke scales with the transform (no NoHScale / NoVScale flags). */
		bool bScaleStroke = true;
		uint8 StartCap = 0, EndCap = 0, Join = 0; // 0 round, 1 none/bevel, 2 square/miter
	};

	struct FSwfEdge
	{
		FVector2f From, Control, To;
		bool bCurve = false;
	};

	/** A run of connected edges sharing styles (indices into the shape's Fills and Lines; INDEX_NONE for none). */
	struct FSwfPath
	{
		int32 Fill0 = INDEX_NONE;
		int32 Fill1 = INDEX_NONE;
		int32 Line = INDEX_NONE;
		TArray<FSwfEdge> Edges;
	};

	struct FSwfShape
	{
		FBox2f Bounds = FBox2f(ForceInit);
		/** Shapes drawn by scripts: a new number each time (the texture cache tells versions apart by it). */
		uint32 Generation = 0;
		TArray<FSwfFill> Fills;
		TArray<FSwfLine> Lines;
		TArray<FSwfPath> Paths;
	};

	struct FSwfFont
	{
		FString Name;
		bool bBold = false;
		bool bItalic = false;
		/** Glyph units per em after the twips conversion (DefineFont3: 1024; older fonts 51.2). */
		float EmSize = 1024.f;
		float Ascent = 0.f, Descent = 0.f, Leading = 0.f; // glyph units
		TArray<FSwfShape> Glyphs; // fill style 0 is the glyph
		TArray<uint16> Codes;
		TArray<float> Advances; // glyph units
		TMap<uint32, float> Kerning; // (left << 16 | right) code pair -> glyph units
		TMap<uint16, int32> GlyphOfCode;
		bool bHasLayout = false;

		int32 FindGlyph(TCHAR Code) const { const int32* G = GlyphOfCode.Find(uint16(Code)); return G ? *G : INDEX_NONE; }
	};

	struct FSwfEditText
	{
		FBox2f Bounds = FBox2f(ForceInit);
		uint16 Font = 0;
		FString FontClass;
		float Height = 12.f; // px
		FLinearColor Color = FLinearColor::White;
		int32 MaxLength = 0;
		uint8 Align = 0; // 0 left, 1 right, 2 center, 3 justify
		float LeftMargin = 0.f, RightMargin = 0.f, Indent = 0.f, Leading = 0.f;
		FString Variable;
		FString InitialText;
		bool bWordWrap = false, bMultiline = false, bHtml = false, bPassword = false, bReadOnly = false;
		bool bAutoSize = false, bNoSelect = false, bBorder = false, bUseOutlines = false;
	};

	/** A static text (DefineText): runs of glyphs placed by the authoring tool. */
	struct FSwfStaticText
	{
		FBox2f Bounds = FBox2f(ForceInit);
		FSwfMatrix Matrix;
		struct FRun
		{
			uint16 Font = 0;
			FLinearColor Color = FLinearColor::White;
			float Height = 12.f;
			FVector2f Origin = FVector2f::ZeroVector;
			TArray<int32> Glyphs;
			TArray<float> Advances; // px
		};
		TArray<FRun> Runs;
	};

	struct FSwfBitmap
	{
		int32 Width = 0;
		int32 Height = 0;
		TArray<FColor> Pixels; // straight alpha
	};

	struct FSwfFilter
	{
		enum EType : uint8 { DropShadow = 0, Blur = 1, Glow = 2, Bevel = 3, GradientGlow = 4, Convolution = 5, ColorMatrix = 6, GradientBevel = 7 };
		uint8 Type = 0;
		FLinearColor Color = FLinearColor::Black;
		float BlurX = 0.f, BlurY = 0.f, Angle = 0.f, Distance = 0.f, Strength = 1.f;
		bool bInner = false, bKnockout = false;
	};

	/** One display list change in a timeline frame (PlaceObject 1-3, RemoveObject 1-2). */
	struct FSwfPlace
	{
		bool bRemove = false;
		bool bMove = false;
		bool bHasCharacter = false, bHasMatrix = false, bHasColor = false, bHasRatio = false, bHasName = false, bHasClip = false;
		bool bHasVisible = false, bHasFilters = false, bHasBlend = false;
		uint16 Depth = 0;
		uint16 Character = 0;
		FSwfMatrix Matrix;
		FSwfColorTransform Color;
		uint16 Ratio = 0;
		FString Name;
		uint16 ClipDepth = 0;
		bool bVisible = true;
		uint8 Blend = 0;
		TArray<FSwfFilter> Filters;
	};

	struct FSwfTimeline
	{
		int32 FrameCount = 1;
		TArray<TArray<FSwfPlace>> Frames;
		TMap<FString, int32> Labels;
		/** A button (DefineButton2) kept as a one-frame timeline of its up state: a SimpleButton to scripts. */
		bool bButton = false;

		int32 FindLabel(const FString& Label) const { const int32* F = Labels.Find(Label); return F ? *F : INDEX_NONE; }
	};

	enum class ESwfCharacter : uint8 { None, Shape, Sprite, EditText, StaticText, Font, Bitmap, Button };

	struct FSwfCharacter
	{
		ESwfCharacter Type = ESwfCharacter::None;
		int32 Index = INDEX_NONE;
	};

	struct FSwfImport
	{
		FString Url;
		FString Name;
	};

	class CEUI_API FSwfMovie
	{
	public:
		/** Reads a whole SWF file (FWS or zlib CWS). */
		static TSharedPtr<FSwfMovie> Parse(TConstArrayView<uint8> Bytes, FString& OutError);

		const FSwfCharacter* Find(uint16 Id) const { return Characters.Find(Id); }
		/** The character a linkage class name (SymbolClass / ExportAssets) names, or 0 when none. */
		uint16 FindClass(const FString& Name) const { const uint16* Id = Classes.Find(Name); return Id ? *Id : 0; }
		const FSwfTimeline* FindTimeline(uint16 Id) const;

		FString Path; // where it was loaded from (set by the library)
		int32 Version = 0;
		FVector2f StageSize = FVector2f(550.f, 400.f);
		float FrameRate = 30.f;
		FLinearColor Background = FLinearColor::Black;
		FSwfTimeline Root;

		TMap<uint16, FSwfCharacter> Characters;
		TArray<FSwfShape> Shapes;
		TArray<FSwfTimeline> Sprites;
		TArray<FSwfEditText> EditTexts;
		TArray<FSwfStaticText> StaticTexts;
		TArray<FSwfFont> Fonts;
		TArray<FSwfBitmap> Bitmaps;
		/** Sprites with a 9-slice grid (sprite space). */
		TMap<uint16, FBox2f> Scale9;
		TMap<FString, uint16> Classes;
		TMap<uint16, FSwfImport> Imports;
		/** Font names (lower case, with " bold" / " italic") to font characters. */
		TMap<FString, uint16> FontNames;

		/** ActionScript 3 bytecode (DoABC blocks, in file order) and the main timeline's class (none: a plain one). */
		struct FAbcBlock { FString Name; TArray<uint8> Bytes; };
		TArray<FAbcBlock> Abc;
		FString DocumentClass;
	};

	/**
	 * Strips Flash's HTML text into runs (font face/size/colour/spacing, bold, alignment per paragraph).
	 */
	struct FSwfTextRun
	{
		FString Text;
		FString Face;
		float Size = 0.f; // px; 0 = the field's
		TOptional<FLinearColor> Color;
		float LetterSpacing = 0.f;
		bool bBold = false;
		/** -1 = the field's alignment. */
		int8 Align = -1;
	};
	CEUI_API void ParseHtmlText(const FString& Html, TArray<FSwfTextRun>& OutRuns);
}
