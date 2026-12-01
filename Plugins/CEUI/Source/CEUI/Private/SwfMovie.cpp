// SPDX-License-Identifier: MIT
#include "CEUI/SwfMovie.h"

#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/Compression.h"
#include "Modules/ModuleManager.h"

namespace CEUI
{
	FSwfMatrix FSwfMatrix::Inverse() const
	{
		const float Det = Determinant();
		if (FMath::Abs(Det) < 1e-12f)
		{
			return FSwfMatrix::Translation(-TX, -TY);
		}
		const float Inv = 1.f / Det;
		FSwfMatrix R;
		R.A = D * Inv;
		R.B = -B * Inv;
		R.C = -C * Inv;
		R.D = A * Inv;
		R.TX = -(R.A * TX + R.C * TY);
		R.TY = -(R.B * TX + R.D * TY);
		return R;
	}

	FBox2f FSwfMatrix::TransformBox(const FBox2f& Box) const
	{
		FBox2f Out(ForceInit);
		if (!Box.bIsValid) return Out;
		Out += Transform(Box.Min);
		Out += Transform(Box.Max);
		Out += Transform(FVector2f(Box.Min.X, Box.Max.Y));
		Out += Transform(FVector2f(Box.Max.X, Box.Min.Y));
		return Out;
	}

	namespace
	{
		constexpr float Twips = 1.f / 20.f;

		/** Little-endian bytes and SWF's big-endian bit fields over one tag (or the whole file). */
		struct FReader
		{
			TConstArrayView<uint8> Data;
			int64 Pos = 0;
			int64 End = 0;
			uint8 BitByte = 0;
			int32 BitsLeft = 0;
			bool bError = false;

			FReader(TConstArrayView<uint8> InData, int64 InPos, int64 InEnd) : Data(InData), Pos(InPos), End(InEnd) {}

			bool Has(int64 N) const { return Pos + N <= End; }
			void Align() { BitsLeft = 0; }
			uint8 U8() { Align(); if (!Has(1)) { bError = true; return 0; } return Data[Pos++]; }
			uint16 U16() { Align(); if (!Has(2)) { bError = true; Pos = End; return 0; } const uint16 V = uint16(Data[Pos] | (Data[Pos + 1] << 8)); Pos += 2; return V; }
			int16 S16() { return int16(U16()); }
			uint32 U32()
			{
				Align();
				if (!Has(4)) { bError = true; Pos = End; return 0; }
				const uint32 V = uint32(Data[Pos]) | (uint32(Data[Pos + 1]) << 8) | (uint32(Data[Pos + 2]) << 16) | (uint32(Data[Pos + 3]) << 24);
				Pos += 4;
				return V;
			}
			float Fixed16() { return float(int32(U32())) / 65536.f; }
			float Fixed8() { return float(S16()) / 256.f; }
			float Float() { const uint32 V = U32(); float F; FMemory::Memcpy(&F, &V, 4); return F; }
			void Skip(int64 N) { Align(); Pos = FMath::Min(End, Pos + N); }
			uint32 UB(int32 N)
			{
				uint32 V = 0;
				while (N > 0)
				{
					if (BitsLeft == 0)
					{
						if (!Has(1)) { bError = true; return V; }
						BitByte = Data[Pos++];
						BitsLeft = 8;
					}
					const int32 Take = FMath::Min(N, BitsLeft);
					V = (V << Take) | ((BitByte >> (BitsLeft - Take)) & ((1u << Take) - 1));
					BitsLeft -= Take;
					N -= Take;
				}
				return V;
			}
			int32 SB(int32 N)
			{
				if (N <= 0) return 0;
				const uint32 V = UB(N);
				return (V & (1u << (N - 1))) ? int32(V | ~((1u << N) - 1)) : int32(V);
			}
			float FB(int32 N) { return float(SB(N)) / 65536.f; }
			FString String()
			{
				Align();
				const int64 Start = Pos;
				while (Pos < End && Data[Pos] != 0) ++Pos;
				const int64 Len = Pos - Start;
				if (Pos < End) ++Pos;
				if (Len <= 0) return FString();
				const FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Data.GetData() + Start), int32(Len));
				return FString(Conv.Length(), Conv.Get());
			}
			FBox2f Rect()
			{
				Align();
				const int32 N = int32(UB(5));
				const float X0 = SB(N) * Twips, X1 = SB(N) * Twips, Y0 = SB(N) * Twips, Y1 = SB(N) * Twips;
				Align();
				return FBox2f(FVector2f(X0, Y0), FVector2f(X1, Y1));
			}
			FSwfMatrix Matrix()
			{
				Align();
				FSwfMatrix M;
				if (UB(1)) { const int32 N = int32(UB(5)); M.A = FB(N); M.D = FB(N); }
				if (UB(1)) { const int32 N = int32(UB(5)); M.B = FB(N); M.C = FB(N); }
				const int32 N = int32(UB(5));
				M.TX = SB(N) * Twips;
				M.TY = SB(N) * Twips;
				Align();
				return M;
			}
			FSwfColorTransform ColorTransform(bool bAlpha)
			{
				Align();
				FSwfColorTransform Cx;
				const bool bAdd = UB(1) != 0, bMul = UB(1) != 0;
				const int32 N = int32(UB(4));
				if (bMul)
				{
					Cx.Mul.R = SB(N) / 256.f; Cx.Mul.G = SB(N) / 256.f; Cx.Mul.B = SB(N) / 256.f;
					if (bAlpha) Cx.Mul.A = SB(N) / 256.f;
				}
				if (bAdd)
				{
					Cx.Add.R = SB(N) / 255.f; Cx.Add.G = SB(N) / 255.f; Cx.Add.B = SB(N) / 255.f;
					if (bAlpha) Cx.Add.A = SB(N) / 255.f;
				}
				Align();
				return Cx;
			}
			FLinearColor RGB() { const uint8 R = U8(), G = U8(), B = U8(); return FLinearColor(R / 255.f, G / 255.f, B / 255.f, 1.f); }
			FLinearColor RGBA() { const uint8 R = U8(), G = U8(), B = U8(), A = U8(); return FLinearColor(R / 255.f, G / 255.f, B / 255.f, A / 255.f); }
		};

		bool Inflate(TConstArrayView<uint8> In, int64 OutSize, TArray<uint8>& Out)
		{
			if (OutSize <= 0 || OutSize > (256ll << 20)) return false;
			Out.SetNumUninitialized(int32(OutSize));
			return FCompression::UncompressMemory(NAME_Zlib, Out.GetData(), int32(OutSize), In.GetData(), In.Num());
		}

		struct FParser
		{
			FSwfMovie& Movie;
			TConstArrayView<uint8> Data;
			TArray<uint8> JpegTables;

			explicit FParser(FSwfMovie& InMovie, TConstArrayView<uint8> InData) : Movie(InMovie), Data(InData) {}

			void Add(uint16 Id, ESwfCharacter Type, int32 Index) { Movie.Characters.Add(Id, FSwfCharacter{ Type, Index }); }

			bool ReadGradient(FReader& R, int32 ShapeVersion, bool bFocal, FSwfFill& Fill)
			{
				R.Align();
				R.UB(2); // spread
				R.UB(2); // interpolation
				const int32 Count = int32(R.UB(4));
				for (int32 i = 0; i < Count; ++i)
				{
					FSwfGradientStop Stop;
					Stop.Ratio = R.U8() / 255.f;
					Stop.Color = ShapeVersion >= 3 ? R.RGBA() : R.RGB();
					Fill.Stops.Add(Stop);
				}
				if (bFocal) Fill.Focal = R.Fixed8();
				return !R.bError;
			}

			bool ReadFill(FReader& R, int32 ShapeVersion, FSwfFill& Fill)
			{
				const uint8 Type = R.U8();
				if (Type == 0x00)
				{
					Fill.Type = ESwfFill::Solid;
					Fill.Color = ShapeVersion >= 3 ? R.RGBA() : R.RGB();
				}
				else if (Type == 0x10 || Type == 0x12 || Type == 0x13)
				{
					Fill.Type = Type == 0x10 ? ESwfFill::Linear : Type == 0x12 ? ESwfFill::Radial : ESwfFill::Focal;
					Fill.Matrix = R.Matrix();
					// The gradient square is in twips; shape space is pixels, which Matrix() converted translation to, but
					// the scale terms map gradient twips to shape twips, so they hold as they are (twips cancel).
					ReadGradient(R, ShapeVersion, Type == 0x13, Fill);
				}
				else if (Type >= 0x40 && Type <= 0x43)
				{
					Fill.Type = ESwfFill::Bitmap;
					Fill.Bitmap = R.U16();
					Fill.Matrix = R.Matrix();
					Fill.bRepeat = Type == 0x40 || Type == 0x42;
					Fill.bSmooth = Type == 0x40 || Type == 0x41;
				}
				else
				{
					return false;
				}
				return !R.bError;
			}

			bool ReadStyles(FReader& R, int32 ShapeVersion, TArray<FSwfFill>& Fills, TArray<FSwfLine>& Lines)
			{
				int32 FillCount = R.U8();
				if (FillCount == 0xFF && ShapeVersion >= 2) FillCount = R.U16();
				for (int32 i = 0; i < FillCount; ++i)
				{
					if (!ReadFill(R, ShapeVersion, Fills.AddDefaulted_GetRef())) return false;
				}
				int32 LineCount = R.U8();
				if (LineCount == 0xFF) LineCount = R.U16();
				for (int32 i = 0; i < LineCount; ++i)
				{
					FSwfLine& Line = Lines.AddDefaulted_GetRef();
					Line.Width = R.U16() * Twips;
					if (ShapeVersion >= 4)
					{
						Line.StartCap = uint8(R.UB(2));
						Line.Join = uint8(R.UB(2));
						Line.bHasFill = R.UB(1) != 0;
						const bool bNoH = R.UB(1) != 0, bNoV = R.UB(1) != 0;
						Line.bScaleStroke = !bNoH && !bNoV;
						R.UB(1); // pixel hinting
						R.UB(5);
						R.UB(1); // no close
						Line.EndCap = uint8(R.UB(2));
						R.Align();
						if (Line.Join == 2) R.U16(); // miter limit
						if (Line.bHasFill)
						{
							if (!ReadFill(R, ShapeVersion, Line.Fill)) return false;
							Line.Color = Line.Fill.Type == ESwfFill::Solid ? Line.Fill.Color
								: Line.Fill.Stops.Num() > 0 ? Line.Fill.Stops[0].Color : FLinearColor::White;
						}
						else
						{
							Line.Color = R.RGBA();
						}
					}
					else
					{
						Line.Color = ShapeVersion >= 3 ? R.RGBA() : R.RGB();
					}
				}
				return !R.bError;
			}

			/** Shape records (after the style arrays, or a glyph's bare SHAPE). */
			bool ReadRecords(FReader& R, int32 ShapeVersion, FSwfShape& Shape, bool bGlyph)
			{
				R.Align();
				int32 FillBits = int32(R.UB(4));
				int32 LineBits = int32(R.UB(4));
				int32 FillBase = 0, LineBase = 0;
				FVector2f Pen(0.f, 0.f);
				FSwfPath* Path = nullptr;
				int32 Fill0 = INDEX_NONE, Fill1 = INDEX_NONE, Line = INDEX_NONE;
				auto NewPath = [&]()
				{
					Path = &Shape.Paths.AddDefaulted_GetRef();
					Path->Fill0 = Fill0;
					Path->Fill1 = Fill1;
					Path->Line = Line;
				};
				while (!R.bError)
				{
					if (R.UB(1) == 0)
					{
						const bool bNewStyles = R.UB(1) != 0, bLine = R.UB(1) != 0, bFill1 = R.UB(1) != 0, bFill0 = R.UB(1) != 0, bMove = R.UB(1) != 0;
						if (!bNewStyles && !bLine && !bFill1 && !bFill0 && !bMove)
						{
							break; // end of shape
						}
						if (bMove)
						{
							const int32 N = int32(R.UB(5));
							Pen.X = R.SB(N) * Twips;
							Pen.Y = R.SB(N) * Twips;
						}
						auto Style = [&](uint32 V, int32 Base) { return V == 0 ? INDEX_NONE : int32(V) - 1 + Base; };
						if (bFill0) Fill0 = Style(R.UB(FillBits), bGlyph ? 0 : FillBase);
						if (bFill1) Fill1 = Style(R.UB(FillBits), bGlyph ? 0 : FillBase);
						if (bLine) Line = Style(R.UB(LineBits), LineBase);
						if (bNewStyles && !bGlyph)
						{
							FillBase = Shape.Fills.Num();
							LineBase = Shape.Lines.Num();
							if (!ReadStyles(R, ShapeVersion, Shape.Fills, Shape.Lines)) return false;
							R.Align();
							FillBits = int32(R.UB(4));
							LineBits = int32(R.UB(4));
							Fill0 = Fill1 = Line = INDEX_NONE;
						}
						NewPath();
					}
					else
					{
						if (!Path) NewPath();
						FSwfEdge Edge;
						Edge.From = Pen;
						if (R.UB(1)) // straight
						{
							const int32 N = int32(R.UB(4)) + 2;
							if (R.UB(1)) { Pen.X += R.SB(N) * Twips; Pen.Y += R.SB(N) * Twips; }
							else if (R.UB(1)) Pen.Y += R.SB(N) * Twips;
							else Pen.X += R.SB(N) * Twips;
							Edge.To = Edge.Control = Pen;
						}
						else
						{
							const int32 N = int32(R.UB(4)) + 2;
							Pen.X += R.SB(N) * Twips;
							Pen.Y += R.SB(N) * Twips;
							Edge.Control = Pen;
							Pen.X += R.SB(N) * Twips;
							Pen.Y += R.SB(N) * Twips;
							Edge.bCurve = true;
						}
						Edge.To = Pen;
						Path->Edges.Add(Edge);
					}
				}
				Shape.Paths.RemoveAll([](const FSwfPath& P) { return P.Edges.Num() == 0; });
				return !R.bError;
			}

			void DefineShape(FReader& R, int32 Version)
			{
				const uint16 Id = R.U16();
				FSwfShape Shape;
				Shape.Bounds = R.Rect();
				if (Version >= 4)
				{
					R.Rect(); // edge bounds
					R.U8();
				}
				if (ReadStyles(R, Version, Shape.Fills, Shape.Lines) && ReadRecords(R, Version, Shape, false))
				{
					Add(Id, ESwfCharacter::Shape, Movie.Shapes.Num());
					Movie.Shapes.Add(MoveTemp(Shape));
				}
			}

			void DefineFont(FReader& R, int32 Version)
			{
				const int64 TagEnd = R.End;
				const uint16 Id = R.U16();
				const uint8 Flags = R.U8();
				R.U8(); // language
				const int32 NameLen = R.U8();
				FSwfFont Font;
				if (R.Has(NameLen))
				{
					const FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Data.GetData() + R.Pos), NameLen);
					Font.Name = FString(Conv.Length(), Conv.Get());
					Font.Name.TrimCharInline(TEXT('\0'), nullptr);
				}
				R.Skip(NameLen);
				const bool bWideOffsets = (Flags & 0x08) != 0, bWideCodes = (Flags & 0x04) != 0;
				Font.bHasLayout = (Flags & 0x80) != 0;
				Font.bItalic = (Flags & 0x02) != 0;
				Font.bBold = (Flags & 0x01) != 0;
				Font.EmSize = Version >= 3 ? 1024.f : 1024.f * Twips;
				const int32 Count = R.U16();
				const int64 TableStart = R.Pos;
				TArray<int64> Offsets;
				for (int32 i = 0; i <= Count; ++i)
				{
					Offsets.Add(TableStart + (bWideOffsets ? int64(R.U32()) : int64(R.U16())));
				}
				Font.Glyphs.SetNum(Count);
				for (int32 i = 0; i < Count; ++i)
				{
					FReader G(Data, Offsets[i], FMath::Min(i + 1 < Count ? Offsets[i + 1] : Offsets[Count], TagEnd));
					ReadRecords(G, 1, Font.Glyphs[i], true);
					for (const FSwfPath& Path : Font.Glyphs[i].Paths)
					{
						for (const FSwfEdge& E : Path.Edges) { Font.Glyphs[i].Bounds += E.From; Font.Glyphs[i].Bounds += E.To; }
					}
				}
				R.Pos = Offsets[Count];
				R.Align();
				for (int32 i = 0; i < Count; ++i)
				{
					const uint16 Code = bWideCodes ? R.U16() : R.U8();
					Font.Codes.Add(Code);
					Font.GlyphOfCode.Add(Code, i);
				}
				if (Font.bHasLayout)
				{
					// Layout is in the glyph table's units; glyph shapes were read as twips, so these scale alike.
					Font.Ascent = R.U16() * Twips;
					Font.Descent = R.U16() * Twips;
					Font.Leading = R.S16() * Twips;
					for (int32 i = 0; i < Count; ++i) Font.Advances.Add(R.S16() * Twips);
					for (int32 i = 0; i < Count; ++i) R.Rect();
					const int32 Kerns = R.U16();
					for (int32 i = 0; i < Kerns && !R.bError; ++i)
					{
						const uint16 L = bWideCodes ? R.U16() : R.U8();
						const uint16 Rt = bWideCodes ? R.U16() : R.U8();
						Font.Kerning.Add((uint32(L) << 16) | Rt, R.S16() * Twips);
					}
				}
				FString Key = Font.Name.ToLower();
				if (Font.bBold) Key += TEXT(" bold");
				if (Font.bItalic) Key += TEXT(" italic");
				Movie.FontNames.Add(Key, Id);
				Add(Id, ESwfCharacter::Font, Movie.Fonts.Num());
				Movie.Fonts.Add(MoveTemp(Font));
			}

			void DefineEditText(FReader& R)
			{
				const uint16 Id = R.U16();
				FSwfEditText T;
				T.Bounds = R.Rect();
				const uint8 F1 = R.U8(), F2 = R.U8();
				T.bWordWrap = (F1 & 0x40) != 0;
				T.bMultiline = (F1 & 0x20) != 0;
				T.bPassword = (F1 & 0x10) != 0;
				T.bReadOnly = (F1 & 0x08) != 0;
				T.bAutoSize = (F2 & 0x40) != 0;
				T.bNoSelect = (F2 & 0x10) != 0;
				T.bBorder = (F2 & 0x08) != 0;
				T.bHtml = (F2 & 0x02) != 0;
				T.bUseOutlines = (F2 & 0x01) != 0;
				if (F1 & 0x01) T.Font = R.U16();
				if (F2 & 0x80) T.FontClass = R.String();
				if ((F1 & 0x01) || (F2 & 0x80)) T.Height = R.U16() * Twips;
				if (F1 & 0x04) T.Color = R.RGBA();
				if (F1 & 0x02) T.MaxLength = R.U16();
				if (F2 & 0x20)
				{
					T.Align = R.U8();
					T.LeftMargin = R.U16() * Twips;
					T.RightMargin = R.U16() * Twips;
					T.Indent = R.U16() * Twips;
					T.Leading = R.S16() * Twips;
				}
				T.Variable = R.String();
				if (F1 & 0x80) T.InitialText = R.String();
				Add(Id, ESwfCharacter::EditText, Movie.EditTexts.Num());
				Movie.EditTexts.Add(MoveTemp(T));
			}

			void DefineText(FReader& R, int32 Version)
			{
				const uint16 Id = R.U16();
				FSwfStaticText T;
				T.Bounds = R.Rect();
				T.Matrix = R.Matrix();
				const int32 GlyphBits = R.U8(), AdvanceBits = R.U8();
				FSwfStaticText::FRun Current;
				FVector2f Pen(0.f, 0.f);
				while (!R.bError)
				{
					const uint8 Head = R.U8();
					if (Head == 0) break;
					FSwfStaticText::FRun Run = Current;
					Run.Glyphs.Reset();
					Run.Advances.Reset();
					if (Head & 0x08) Run.Font = R.U16();
					if (Head & 0x04) Run.Color = Version >= 2 ? R.RGBA() : R.RGB();
					if (Head & 0x01) Pen.X = R.S16() * Twips;
					if (Head & 0x02) Pen.Y = R.S16() * Twips;
					if (Head & 0x08) Run.Height = R.U16() * Twips;
					const int32 Count = R.U8();
					Run.Origin = Pen;
					for (int32 i = 0; i < Count; ++i)
					{
						Run.Glyphs.Add(int32(R.UB(GlyphBits)));
						const float Advance = R.SB(AdvanceBits) * Twips;
						Run.Advances.Add(Advance);
						Pen.X += Advance;
					}
					R.Align();
					Current = Run;
					T.Runs.Add(MoveTemp(Run));
				}
				Add(Id, ESwfCharacter::StaticText, Movie.StaticTexts.Num());
				Movie.StaticTexts.Add(MoveTemp(T));
			}

			void AddBitmap(uint16 Id, FSwfBitmap&& Bitmap)
			{
				Add(Id, ESwfCharacter::Bitmap, Movie.Bitmaps.Num());
				Movie.Bitmaps.Add(MoveTemp(Bitmap));
			}

			void DefineBitsLossless(FReader& R, int32 Version)
			{
				const uint16 Id = R.U16();
				const uint8 Format = R.U8();
				FSwfBitmap B;
				B.Width = R.U16();
				B.Height = R.U16();
				const int32 TableSize = Format == 3 ? R.U8() + 1 : 0;
				const bool bAlpha = Version >= 2;
				const int64 W = B.Width, H = B.Height;
				int64 Size = 0, Stride = 0;
				if (Format == 3) { Stride = (W + 3) & ~3; Size = TableSize * (bAlpha ? 4 : 3) + Stride * H; }
				else if (Format == 4) { Stride = (W * 2 + 3) & ~3; Size = Stride * H; }
				else if (Format == 5) { Stride = W * 4; Size = Stride * H; }
				TArray<uint8> Raw;
				if (Size <= 0 || !Inflate(TConstArrayView<uint8>(Data.GetData() + R.Pos, int32(R.End - R.Pos)), Size, Raw))
				{
					UE_LOG(LogCEUI, Verbose, TEXT("%s: bitmap %d (format %d) not decoded"), *Movie.Path, Id, Format);
					return;
				}
				B.Pixels.SetNumUninitialized(int32(W * H));
				for (int64 y = 0; y < H; ++y)
				{
					for (int64 x = 0; x < W; ++x)
					{
						FColor& P = B.Pixels[int32(y * W + x)];
						if (Format == 3)
						{
							const int32 I = Raw[int32(TableSize * (bAlpha ? 4 : 3) + y * Stride + x)];
							const uint8* C = Raw.GetData() + I * (bAlpha ? 4 : 3);
							P = I < TableSize ? FColor(C[0], C[1], C[2], bAlpha ? C[3] : 255) : FColor::Transparent;
						}
						else if (Format == 4)
						{
							const uint16 V = uint16((Raw[int32(y * Stride + x * 2)] << 8) | Raw[int32(y * Stride + x * 2 + 1)]);
							P = FColor(uint8(((V >> 10) & 31) * 255 / 31), uint8(((V >> 5) & 31) * 255 / 31), uint8((V & 31) * 255 / 31), 255);
						}
						else
						{
							const uint8* C = Raw.GetData() + y * Stride + x * 4;
							const uint8 A = bAlpha ? C[0] : 255;
							// Lossless2 is premultiplied.
							auto Un = [A](uint8 V) { return A == 0 ? uint8(0) : uint8(FMath::Min(255, V * 255 / A)); };
							P = bAlpha ? FColor(Un(C[1]), Un(C[2]), Un(C[3]), A) : FColor(C[1], C[2], C[3], 255);
						}
					}
				}
				AddBitmap(Id, MoveTemp(B));
			}

			void DefineBitsJpeg(FReader& R, int32 Version)
			{
				const uint16 Id = R.U16();
				int64 ImageSize = R.End - R.Pos;
				if (Version >= 3) ImageSize = R.U32();
				if (Version >= 4) R.U16(); // deblock
				TArray<uint8> Image;
				if (Version == 1 && JpegTables.Num() > 0)
				{
					Image.Append(JpegTables.GetData(), FMath::Max(0, JpegTables.Num() - 2));
					Image.Append(Data.GetData() + R.Pos + 2, int32(FMath::Max<int64>(0, ImageSize - 2)));
				}
				else
				{
					Image.Append(Data.GetData() + R.Pos, int32(FMath::Clamp<int64>(ImageSize, 0, R.End - R.Pos)));
				}
				// Old files can begin with an erroneous end-of-image marker.
				if (Image.Num() >= 4 && Image[0] == 0xFF && Image[1] == 0xD9 && Image[2] == 0xFF && Image[3] == 0xD8) Image.RemoveAt(0, 2);
				IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
				const EImageFormat Format = Module.DetectImageFormat(Image.GetData(), Image.Num());
				TSharedPtr<IImageWrapper> Wrapper = Format != EImageFormat::Invalid ? Module.CreateImageWrapper(Format) : nullptr;
				TArray<uint8> Raw;
				if (!Wrapper || !Wrapper->SetCompressed(Image.GetData(), Image.Num()) || !Wrapper->GetRaw(ERGBFormat::RGBA, 8, Raw))
				{
					return;
				}
				FSwfBitmap B;
				B.Width = int32(Wrapper->GetWidth());
				B.Height = int32(Wrapper->GetHeight());
				B.Pixels.SetNumUninitialized(B.Width * B.Height);
				FMemory::Memcpy(B.Pixels.GetData(), Raw.GetData(), FMath::Min<int64>(Raw.Num(), int64(B.Pixels.Num()) * 4));
				for (FColor& P : B.Pixels) Swap(P.R, P.B); // RGBA bytes into FColor's BGRA layout
				if (Version >= 3 && R.Pos + ImageSize < R.End)
				{
					TArray<uint8> Alpha;
					const int64 AlphaStart = R.Pos + ImageSize + (Version >= 4 ? 0 : 0);
					if (Inflate(TConstArrayView<uint8>(Data.GetData() + AlphaStart, int32(R.End - AlphaStart)), int64(B.Width) * B.Height, Alpha))
					{
						for (int32 i = 0; i < B.Pixels.Num(); ++i) B.Pixels[i].A = Alpha[i];
					}
				}
				AddBitmap(Id, MoveTemp(B));
			}

			void ReadFilters(FReader& R, TArray<FSwfFilter>& Out)
			{
				const int32 Count = R.U8();
				for (int32 i = 0; i < Count && !R.bError; ++i)
				{
					FSwfFilter F;
					F.Type = R.U8();
					switch (F.Type)
					{
					case FSwfFilter::DropShadow:
						F.Color = R.RGBA(); F.BlurX = R.Fixed16(); F.BlurY = R.Fixed16(); F.Angle = R.Fixed16(); F.Distance = R.Fixed16();
						F.Strength = R.Fixed8(); { const uint8 Fl = R.U8(); F.bInner = (Fl & 0x80) != 0; F.bKnockout = (Fl & 0x40) != 0; }
						break;
					case FSwfFilter::Blur:
						F.BlurX = R.Fixed16(); F.BlurY = R.Fixed16(); R.U8();
						break;
					case FSwfFilter::Glow:
						F.Color = R.RGBA(); F.BlurX = R.Fixed16(); F.BlurY = R.Fixed16(); F.Strength = R.Fixed8();
						{ const uint8 Fl = R.U8(); F.bInner = (Fl & 0x80) != 0; F.bKnockout = (Fl & 0x40) != 0; }
						break;
					case FSwfFilter::Bevel:
						F.Color = R.RGBA(); R.RGBA(); F.BlurX = R.Fixed16(); F.BlurY = R.Fixed16(); F.Angle = R.Fixed16(); F.Distance = R.Fixed16();
						F.Strength = R.Fixed8(); R.U8();
						break;
					case FSwfFilter::GradientGlow:
					case FSwfFilter::GradientBevel:
					{
						const int32 N = R.U8();
						for (int32 c = 0; c < N; ++c) { const FLinearColor C = R.RGBA(); if (c == N - 1) F.Color = C; }
						R.Skip(N);
						F.BlurX = R.Fixed16(); F.BlurY = R.Fixed16(); F.Angle = R.Fixed16(); F.Distance = R.Fixed16(); F.Strength = R.Fixed8(); R.U8();
						break;
					}
					case FSwfFilter::Convolution:
					{
						const int32 X = R.U8(), Y = R.U8();
						R.Skip(8 + 4 * X * Y + 4 + 1);
						break;
					}
					case FSwfFilter::ColorMatrix:
						R.Skip(80);
						break;
					default:
						R.bError = true;
						break;
					}
					Out.Add(F);
				}
			}

			void Place(FReader& R, int32 Version, TArray<FSwfPlace>& Frame)
			{
				FSwfPlace P;
				if (Version == 1)
				{
					P.bHasCharacter = true;
					P.Character = R.U16();
					P.Depth = R.U16();
					P.bHasMatrix = true;
					P.Matrix = R.Matrix();
					if (R.Pos < R.End) { P.bHasColor = true; P.Color = R.ColorTransform(false); }
					Frame.Add(MoveTemp(P));
					return;
				}
				const uint8 F1 = R.U8();
				const uint8 F2 = Version >= 3 ? R.U8() : 0;
				P.bMove = (F1 & 0x01) != 0;
				P.bHasCharacter = (F1 & 0x02) != 0;
				P.bHasMatrix = (F1 & 0x04) != 0;
				P.bHasColor = (F1 & 0x08) != 0;
				P.bHasRatio = (F1 & 0x10) != 0;
				P.bHasName = (F1 & 0x20) != 0;
				P.bHasClip = (F1 & 0x40) != 0;
				P.Depth = R.U16();
				if ((F2 & 0x08) || ((F2 & 0x10) && P.bHasCharacter)) R.String(); // class name
				if (P.bHasCharacter) P.Character = R.U16();
				if (P.bHasMatrix) P.Matrix = R.Matrix();
				if (P.bHasColor) P.Color = R.ColorTransform(true);
				if (P.bHasRatio) P.Ratio = R.U16();
				if (P.bHasName) P.Name = R.String();
				if (P.bHasClip) P.ClipDepth = R.U16();
				if (F2 & 0x01) { P.bHasFilters = true; ReadFilters(R, P.Filters); }
				if (F2 & 0x02) { P.bHasBlend = true; P.Blend = R.U8(); }
				if (F2 & 0x04) R.U8(); // cache as bitmap
				if (F2 & 0x20) { P.bHasVisible = true; P.bVisible = R.U8() != 0; }
				Frame.Add(MoveTemp(P));
			}

			/** Control tags of a timeline (the file's root or a sprite's). */
			void ReadTimeline(int64 Pos, int64 End, FSwfTimeline& Timeline, bool bRoot)
			{
				Timeline.Frames.Reset();
				Timeline.Frames.AddDefaulted();
				while (Pos + 2 <= End)
				{
					FReader H(Data, Pos, End);
					const uint16 Head = H.U16();
					const int32 Code = Head >> 6;
					int64 Len = Head & 0x3F;
					if (Len == 0x3F) Len = H.U32();
					const int64 Body = H.Pos;
					const int64 Next = FMath::Min(End, Body + Len);
					FReader R(Data, Body, Next);
					switch (Code)
					{
					case 0: Pos = End; continue;
					case 1: Timeline.Frames.AddDefaulted(); break;
					case 4: Place(R, 1, Timeline.Frames.Last()); break;
					case 26: Place(R, 2, Timeline.Frames.Last()); break;
					case 70: Place(R, 3, Timeline.Frames.Last()); break;
					case 5: case 28:
					{
						FSwfPlace P;
						P.bRemove = true;
						if (Code == 5) R.U16();
						P.Depth = R.U16();
						Timeline.Frames.Last().Add(P);
						break;
					}
					case 43: Timeline.Labels.Add(R.String(), Timeline.Frames.Num() - 1); break;
					default:
						if (bRoot) Definition(Code, R);
						break;
					}
					Pos = Next;
				}
				// Every timeline ends with ShowFrame, leaving an empty frame after it.
				if (Timeline.Frames.Num() > 1 && Timeline.Frames.Last().Num() == 0) Timeline.Frames.Pop();
				Timeline.FrameCount = FMath::Max(1, Timeline.Frames.Num());
			}

			void Definition(int32 Code, FReader& R)
			{
				switch (Code)
				{
				case 2: DefineShape(R, 1); break;
				case 22: DefineShape(R, 2); break;
				case 32: DefineShape(R, 3); break;
				case 83: DefineShape(R, 4); break;
				case 48: DefineFont(R, 2); break;
				case 75: DefineFont(R, 3); break;
				case 37: DefineEditText(R); break;
				case 11: DefineText(R, 1); break;
				case 33: DefineText(R, 2); break;
				case 20: DefineBitsLossless(R, 1); break;
				case 36: DefineBitsLossless(R, 2); break;
				case 8: JpegTables = TArray<uint8>(Data.GetData() + R.Pos, int32(R.End - R.Pos)); break;
				case 6: DefineBitsJpeg(R, 1); break;
				case 21: DefineBitsJpeg(R, 2); break;
				case 35: DefineBitsJpeg(R, 3); break;
				case 90: DefineBitsJpeg(R, 4); break;
				case 9: Movie.Background = R.RGB(); break;
				case 39:
				{
					const uint16 Id = R.U16();
					R.U16(); // frame count (from the frames themselves)
					FSwfTimeline Sprite;
					ReadTimeline(R.Pos, R.End, Sprite, false);
					Add(Id, ESwfCharacter::Sprite, Movie.Sprites.Num());
					Movie.Sprites.Add(MoveTemp(Sprite));
					break;
				}
				case 78:
				{
					const uint16 Id = R.U16();
					Movie.Scale9.Add(Id, R.Rect());
					break;
				}
				case 56: case 76:
				{
					const int32 Count = R.U16();
					for (int32 i = 0; i < Count && !R.bError; ++i)
					{
						const uint16 Id = R.U16();
						const FString Name = R.String();
						if (Id == 0 && Code == 76) Movie.DocumentClass = Name;
						else Movie.Classes.Add(Name, Id);
					}
					break;
				}
				case 72: case 82: // DoABC (82: flags and a name first)
				{
					FSwfMovie::FAbcBlock Block;
					if (Code == 82)
					{
						R.U32();
						Block.Name = R.String();
					}
					Block.Bytes = TArray<uint8>(Data.GetData() + R.Pos, int32(R.End - R.Pos));
					Movie.Abc.Add(MoveTemp(Block));
					break;
				}
				case 57: case 71:
				{
					const FString Url = R.String();
					if (Code == 71) { R.U8(); R.U8(); }
					const int32 Count = R.U16();
					for (int32 i = 0; i < Count && !R.bError; ++i)
					{
						const uint16 Id = R.U16();
						Movie.Imports.Add(Id, FSwfImport{ Url, R.String() });
					}
					break;
				}
				case 34: // DefineButton2: drawn as its up state
				{
					const uint16 Id = R.U16();
					R.U8();
					const uint16 ActionOffset = R.U16();
					(void)ActionOffset;
					FSwfTimeline Button;
					Button.bButton = true;
					Button.Frames.AddDefaulted();
					while (!R.bError)
					{
						const uint8 Flags = R.U8();
						if (Flags == 0) break;
						FSwfPlace P;
						P.bHasCharacter = P.bHasMatrix = P.bHasColor = true;
						P.Character = R.U16();
						P.Depth = R.U16();
						P.Matrix = R.Matrix();
						P.Color = R.ColorTransform(true);
						if (Flags & 0x10) ReadFilters(R, P.Filters);
						if (Flags & 0x20) R.U8();
						if (Flags & 0x01) Button.Frames[0].Add(MoveTemp(P)); // up state
					}
					Add(Id, ESwfCharacter::Sprite, Movie.Sprites.Num());
					Movie.Sprites.Add(MoveTemp(Button));
					break;
				}
				default:
					break;
				}
			}
		};
	}

	const FSwfTimeline* FSwfMovie::FindTimeline(uint16 Id) const
	{
		if (Id == 0) return &Root;
		const FSwfCharacter* C = Find(Id);
		return C && C->Type == ESwfCharacter::Sprite ? &Sprites[C->Index] : nullptr;
	}

	TSharedPtr<FSwfMovie> FSwfMovie::Parse(TConstArrayView<uint8> Bytes, FString& OutError)
	{
		if (Bytes.Num() < 8)
		{
			OutError = TEXT("too short for a SWF header");
			return nullptr;
		}
		const uint8 S0 = Bytes[0], S1 = Bytes[1], S2 = Bytes[2];
		if (!((S0 == 'F' || S0 == 'C' || S0 == 'Z') && S1 == 'W' && S2 == 'S') && !((S0 == 'G' || S0 == 'C') && S1 == 'F' && S2 == 'X'))
		{
			OutError = TEXT("not a SWF file");
			return nullptr;
		}
		TSharedPtr<FSwfMovie> Movie = MakeShared<FSwfMovie>();
		Movie->Version = Bytes[3];
		const uint32 Length = uint32(Bytes[4]) | (uint32(Bytes[5]) << 8) | (uint32(Bytes[6]) << 16) | (uint32(Bytes[7]) << 24);
		TArray<uint8> Body;
		if (S0 == 'C')
		{
			if (!Inflate(TConstArrayView<uint8>(Bytes.GetData() + 8, Bytes.Num() - 8), int64(Length) - 8, Body))
			{
				OutError = TEXT("compressed body didn't inflate");
				return nullptr;
			}
		}
		else if (S0 == 'Z')
		{
			OutError = TEXT("LZMA-compressed SWF isn't supported");
			return nullptr;
		}
		else
		{
			Body = TArray<uint8>(Bytes.GetData() + 8, Bytes.Num() - 8);
		}
		FParser Parser(*Movie, Body);
		FReader R(Body, 0, Body.Num());
		const FBox2f Frame = R.Rect();
		Movie->StageSize = Frame.GetSize();
		const uint16 Rate = R.U16();
		Movie->FrameRate = FMath::Max(1.f, (Rate >> 8) + (Rate & 0xFF) / 256.f);
		R.U16(); // frame count
		if (R.bError)
		{
			OutError = TEXT("truncated header");
			return nullptr;
		}
		Parser.ReadTimeline(R.Pos, Body.Num(), Movie->Root, true);
		return Movie;
	}

	void ParseHtmlText(const FString& Html, TArray<FSwfTextRun>& OutRuns)
	{
		struct FState { FString Face; float Size = 0.f; TOptional<FLinearColor> Color; float Spacing = 0.f; bool bBold = false; };
		TArray<FState> Stack;
		Stack.Add(FState());
		int8 Align = -1;
		FString Pending;
		auto Flush = [&]()
		{
			if (Pending.IsEmpty()) return;
			FSwfTextRun Run;
			Run.Text = MoveTemp(Pending);
			Run.Face = Stack.Last().Face;
			Run.Size = Stack.Last().Size;
			Run.Color = Stack.Last().Color;
			Run.LetterSpacing = Stack.Last().Spacing;
			Run.bBold = Stack.Last().bBold;
			Run.Align = Align;
			OutRuns.Add(MoveTemp(Run));
			Pending.Reset();
		};
		auto Attr = [](const FString& Tag, const TCHAR* Name) -> FString
		{
			const int32 At = Tag.Find(FString(Name) + TEXT("="), ESearchCase::IgnoreCase);
			if (At == INDEX_NONE) return FString();
			int32 i = At + FCString::Strlen(Name) + 1;
			const TCHAR Quote = i < Tag.Len() ? Tag[i] : 0;
			if (Quote == '"' || Quote == '\'')
			{
				const int32 Close = Tag.Find(FString::Chr(Quote), ESearchCase::CaseSensitive, ESearchDir::FromStart, i + 1);
				return Close == INDEX_NONE ? FString() : Tag.Mid(i + 1, Close - i - 1);
			}
			int32 j = i;
			while (j < Tag.Len() && !FChar::IsWhitespace(Tag[j]) && Tag[j] != '>' && Tag[j] != '/') ++j;
			return Tag.Mid(i, j - i);
		};
		for (int32 i = 0; i < Html.Len(); ++i)
		{
			const TCHAR C = Html[i];
			if (C == '<')
			{
				const int32 Close = Html.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i);
				if (Close == INDEX_NONE) { Pending.AppendChar(C); continue; }
				const FString Tag = Html.Mid(i + 1, Close - i - 1).TrimStartAndEnd();
				i = Close;
				FString Name = Tag;
				int32 Space;
				if (Tag.FindChar(' ', Space)) Name = Tag.Left(Space);
				Name.ToLowerInline();
				Name.RemoveFromEnd(TEXT("/"));
				if (Name == TEXT("font"))
				{
					Flush();
					FState S = Stack.Last();
					if (const FString Face = Attr(Tag, TEXT("face")); !Face.IsEmpty()) S.Face = Face;
					if (const FString Size = Attr(Tag, TEXT("size")); !Size.IsEmpty()) S.Size = FCString::Atof(*Size);
					if (const FString Color = Attr(Tag, TEXT("color")); Color.StartsWith(TEXT("#")) && Color.Len() >= 7)
					{
						const FColor Hex = FColor::FromHex(Color.Mid(1, 6));
						S.Color = FLinearColor(Hex.R / 255.f, Hex.G / 255.f, Hex.B / 255.f, 1.f);
					}
					if (const FString Spacing = Attr(Tag, TEXT("letterSpacing")); !Spacing.IsEmpty()) S.Spacing = FCString::Atof(*Spacing);
					Stack.Add(S);
				}
				else if (Name == TEXT("/font") || Name == TEXT("/b"))
				{
					Flush();
					if (Stack.Num() > 1) Stack.Pop();
				}
				else if (Name == TEXT("b"))
				{
					Flush();
					FState S = Stack.Last();
					S.bBold = true;
					Stack.Add(S);
				}
				else if (Name == TEXT("p"))
				{
					Flush();
					const FString A = Attr(Tag, TEXT("align")).ToLower();
					Align = A == TEXT("right") ? 1 : A == TEXT("center") ? 2 : A == TEXT("justify") ? 3 : A == TEXT("left") ? 0 : int8(-1);
				}
				else if (Name == TEXT("/p") || Name == TEXT("br") || Name == TEXT("sbr"))
				{
					// A closing paragraph only breaks if more follows.
					if (Name != TEXT("/p") || Html.Find(TEXT("<"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i) != INDEX_NONE)
					{
						Pending.AppendChar('\n');
					}
				}
				continue;
			}
			if (C == '&')
			{
				const int32 Semi = Html.Find(TEXT(";"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i);
				if (Semi != INDEX_NONE && Semi - i <= 8)
				{
					const FString E = Html.Mid(i + 1, Semi - i - 1).ToLower();
					TCHAR Out = 0;
					if (E == TEXT("amp")) Out = '&';
					else if (E == TEXT("lt")) Out = '<';
					else if (E == TEXT("gt")) Out = '>';
					else if (E == TEXT("quot")) Out = '"';
					else if (E == TEXT("apos")) Out = '\'';
					else if (E == TEXT("nbsp")) Out = ' ';
					else if (E.StartsWith(TEXT("#x"))) Out = TCHAR(FParse::HexNumber(*E.Mid(2)));
					else if (E.StartsWith(TEXT("#"))) Out = TCHAR(FCString::Atoi(*E.Mid(1)));
					if (Out)
					{
						Pending.AppendChar(Out);
						i = Semi;
						continue;
					}
				}
			}
			Pending.AppendChar(C == '\r' ? TCHAR('\n') : C);
		}
		Flush();
	}
}
