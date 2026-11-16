// SPDX-License-Identifier: MIT
#include "CEUI/SwfRaster.h"

#include "Algo/Reverse.h"

namespace CEUI
{
	namespace
	{
		/** Signed-area coverage accumulation: each edge adds its winding, spread by the area it covers in each cell. */
		struct FAccumulator
		{
			int32 W = 0, H = 0, Stride = 0;
			TArray<float> Cells;
			int32 MinY = MAX_int32, MaxY = -1;

			void Reset(int32 InW, int32 InH)
			{
				W = InW;
				H = InH;
				Stride = W + 2;
				Cells.SetNumZeroed(Stride * H);
				FMemory::Memzero(Cells.GetData(), Cells.Num() * sizeof(float));
				MinY = MAX_int32;
				MaxY = -1;
			}

			void Line(FVector2f P0, FVector2f P1)
			{
				if (P0.Y == P1.Y || !FMath::IsFinite(P0.X + P0.Y + P1.X + P1.Y)) return;
				float Dir = 1.f;
				if (P0.Y > P1.Y)
				{
					Swap(P0, P1);
					Dir = -1.f;
				}
				const float DxDy = (P1.X - P0.X) / (P1.Y - P0.Y);
				float X = P0.X;
				const int32 Y0 = FMath::Max(0, FMath::FloorToInt(P0.Y));
				if (P0.Y < 0.f) X -= P0.Y * DxDy;
				const int32 YEnd = FMath::Min(H, FMath::CeilToInt(P1.Y));
				if (Y0 < YEnd) { MinY = FMath::Min(MinY, Y0); MaxY = FMath::Max(MaxY, YEnd - 1); }
				const float Wf = float(W);
				for (int32 Y = Y0; Y < YEnd; ++Y)
				{
					float* Row = Cells.GetData() + Y * Stride;
					const float Dy = FMath::Min(float(Y + 1), P1.Y) - FMath::Max(float(Y), P0.Y);
					const float XNext = X + DxDy * Dy;
					const float D = Dy * Dir;
					const float X0 = FMath::Clamp(FMath::Min(X, XNext), 0.f, Wf);
					const float X1 = FMath::Clamp(FMath::Max(X, XNext), 0.f, Wf);
					const float X0Floor = FMath::FloorToFloat(X0);
					const int32 X0i = int32(X0Floor);
					const float X1Ceil = FMath::CeilToFloat(X1);
					const int32 X1i = int32(X1Ceil);
					if (X1i <= X0i + 1)
					{
						const float Mid = 0.5f * (X0 + X1) - X0Floor;
						Row[X0i] += D - D * Mid;
						Row[X0i + 1] += D * Mid;
					}
					else
					{
						const float S = 1.f / (X1 - X0);
						const float X0f = X0 - X0Floor;
						const float A0 = 0.5f * S * (1.f - X0f) * (1.f - X0f);
						const float X1f = X1 - X1Ceil + 1.f;
						const float Am = 0.5f * S * X1f * X1f;
						Row[X0i] += D * A0;
						if (X1i == X0i + 2)
						{
							Row[X0i + 1] += D * (1.f - A0 - Am);
						}
						else
						{
							const float A1 = S * (1.5f - X0f);
							Row[X0i + 1] += D * (A1 - A0);
							for (int32 Xi = X0i + 2; Xi < X1i - 1; ++Xi) Row[Xi] += D * S;
							const float A2 = A1 + float(X1i - X0i - 3) * S;
							Row[X1i - 1] += D * (1.f - A2 - Am);
						}
						Row[X1i] += D * Am;
					}
					X = XNext;
				}
			}

			void Polygon(const TArray<FVector2f>& Points)
			{
				for (int32 i = 0; i < Points.Num(); ++i) Line(Points[i], Points[(i + 1) % Points.Num()]);
			}

			/** Calls Fn(x, y, coverage) for every covered pixel, clearing the cells as it goes. */
			template <typename F>
			void Resolve(F&& Fn)
			{
				for (int32 Y = FMath::Max(0, MinY); Y <= FMath::Min(H - 1, MaxY); ++Y)
				{
					float* Row = Cells.GetData() + Y * Stride;
					float Acc = 0.f;
					for (int32 X = 0; X < W; ++X)
					{
						Acc += Row[X];
						Row[X] = 0.f;
						const float Coverage = FMath::Min(1.f, FMath::Abs(Acc));
						if (Coverage > 1.f / 512.f) Fn(X, Y, Coverage);
					}
					Row[W] = Row[W + 1] = 0.f;
				}
				MinY = MAX_int32;
				MaxY = -1;
			}
		};

		void Flatten(const FSwfEdge& E, const FSwfMatrix& M, TArray<FVector2f>& Out, bool bReverse)
		{
			const FVector2f A = M.Transform(bReverse ? E.To : E.From);
			const FVector2f B = M.Transform(E.Control);
			const FVector2f C = M.Transform(bReverse ? E.From : E.To);
			if (Out.Num() == 0) Out.Add(A);
			if (!E.bCurve)
			{
				Out.Add(C);
				return;
			}
			const float Dd = (A - 2.f * B + C).Size();
			const int32 N = FMath::Clamp(FMath::CeilToInt(FMath::Sqrt(Dd / 1.6f)), 1, 64);
			for (int32 i = 1; i <= N; ++i)
			{
				const float T = float(i) / N, U = 1.f - T;
				Out.Add(U * U * A + 2.f * U * T * B + T * T * C);
			}
		}

		/** Premultiplied float canvas. */
		struct FCanvas
		{
			int32 W = 0, H = 0;
			TArray<FLinearColor> Pixels;
			void Over(int32 X, int32 Y, const FLinearColor& Straight, float Coverage)
			{
				const float A = Straight.A * Coverage;
				if (A <= 0.f) return;
				FLinearColor& D = Pixels[Y * W + X];
				const float Keep = 1.f - A;
				D.R = Straight.R * A + D.R * Keep;
				D.G = Straight.G * A + D.G * Keep;
				D.B = Straight.B * A + D.B * Keep;
				D.A = A + D.A * Keep;
			}
		};

		FLinearColor GradientAt(const FSwfFill& Fill, float T)
		{
			if (Fill.Stops.Num() == 0) return FLinearColor::Transparent;
			T = FMath::Clamp(T, 0.f, 1.f);
			if (T <= Fill.Stops[0].Ratio) return Fill.Stops[0].Color;
			for (int32 i = 1; i < Fill.Stops.Num(); ++i)
			{
				const FSwfGradientStop& S0 = Fill.Stops[i - 1];
				const FSwfGradientStop& S1 = Fill.Stops[i];
				if (T <= S1.Ratio)
				{
					const float Span = FMath::Max(1e-6f, S1.Ratio - S0.Ratio);
					return FMath::Lerp(S0.Color, S1.Color, (T - S0.Ratio) / Span);
				}
			}
			return Fill.Stops.Last().Color;
		}

		/** A fill's colour at a shape-space point. */
		struct FFillSampler
		{
			const FSwfFill& Fill;
			const FSwfBitmap* Bitmap = nullptr;
			FSwfMatrix ToFill;

			FFillSampler(const FSwfFill& InFill, const FSwfMovie* Movie) : Fill(InFill)
			{
				if (Fill.Type == ESwfFill::Bitmap)
				{
					const FSwfCharacter* C = Movie ? Movie->Find(Fill.Bitmap) : nullptr;
					Bitmap = C && C->Type == ESwfCharacter::Bitmap ? &Movie->Bitmaps[C->Index] : nullptr;
					FSwfMatrix M = Fill.Matrix;
					M.A *= 1.f / 20.f; M.B *= 1.f / 20.f; M.C *= 1.f / 20.f; M.D *= 1.f / 20.f;
					ToFill = M.Inverse();
				}
				else if (Fill.Type != ESwfFill::Solid)
				{
					ToFill = Fill.Matrix.Inverse();
				}
			}
			bool IsSolid() const { return Fill.Type == ESwfFill::Solid || (Fill.Type == ESwfFill::Bitmap && !Bitmap); }
			FLinearColor Solid() const { return Fill.Type == ESwfFill::Solid ? Fill.Color : FLinearColor(1.f, 0.f, 1.f, 0.5f); }

			FLinearColor At(const FVector2f& ShapePoint) const
			{
				const FVector2f G = ToFill.Transform(ShapePoint);
				switch (Fill.Type)
				{
				case ESwfFill::Linear: return GradientAt(Fill, (G.X + 819.2f) / 1638.4f);
				case ESwfFill::Radial:
				case ESwfFill::Focal: return GradientAt(Fill, G.Size() / 819.2f);
				case ESwfFill::Bitmap:
				{
					if (!Bitmap || Bitmap->Width <= 0 || Bitmap->Height <= 0) return Solid();
					int32 X = FMath::FloorToInt(G.X), Y = FMath::FloorToInt(G.Y);
					if (Fill.bRepeat)
					{
						X = ((X % Bitmap->Width) + Bitmap->Width) % Bitmap->Width;
						Y = ((Y % Bitmap->Height) + Bitmap->Height) % Bitmap->Height;
					}
					else
					{
						X = FMath::Clamp(X, 0, Bitmap->Width - 1);
						Y = FMath::Clamp(Y, 0, Bitmap->Height - 1);
					}
					const FColor P = Bitmap->Pixels[Y * Bitmap->Width + X];
					return FLinearColor(P.R / 255.f, P.G / 255.f, P.B / 255.f, P.A / 255.f);
				}
				default: return Fill.Color;
				}
			}
		};

		void AddCircle(TArray<TArray<FVector2f>>& Polys, const FVector2f& C, float R)
		{
			const int32 N = FMath::Clamp(FMath::CeilToInt(R * 2.5f), 6, 32);
			TArray<FVector2f>& P = Polys.AddDefaulted_GetRef();
			for (int32 i = 0; i < N; ++i)
			{
				const float A = 2.f * PI * i / N;
				P.Add(C + FVector2f(FMath::Cos(A), FMath::Sin(A)) * R);
			}
		}

		float SignedArea(const TArray<FVector2f>& P)
		{
			float A = 0.f;
			for (int32 i = 0; i < P.Num(); ++i)
			{
				const FVector2f& U = P[i];
				const FVector2f& V = P[(i + 1) % P.Num()];
				A += U.X * V.Y - V.X * U.Y;
			}
			return 0.5f * A;
		}
	}

	bool RasterizeShape(const FSwfShape& Shape, const FSwfMatrix& Transform, const FSwfMovie* Movie, FSwfImage& Out, bool bGlyph, int32 MaxSize)
	{
		FBox2f Bounds = Shape.Bounds;
		if (!Bounds.bIsValid)
		{
			return false;
		}
		const float StrokeScale = FMath::Sqrt(FMath::Abs(Transform.Determinant()));
		float MaxStroke = 0.f;
		for (const FSwfLine& L : Shape.Lines) MaxStroke = FMath::Max(MaxStroke, L.bScaleStroke ? L.Width * StrokeScale : L.Width);
		const FBox2f Px = Transform.TransformBox(Bounds);
		const float Pad = 1.f + MaxStroke * 0.5f;
		const int32 X0 = FMath::FloorToInt(Px.Min.X - Pad), Y0 = FMath::FloorToInt(Px.Min.Y - Pad);
		const int32 X1 = FMath::CeilToInt(Px.Max.X + Pad), Y1 = FMath::CeilToInt(Px.Max.Y + Pad);
		const int32 W = FMath::Clamp(X1 - X0, 1, MaxSize), H = FMath::Clamp(Y1 - Y0, 1, MaxSize);
		if (X1 - X0 <= 0 || Y1 - Y0 <= 0)
		{
			return false;
		}
		Out.Width = W;
		Out.Height = H;
		Out.Origin = FVector2f(float(X0), float(Y0));
		const FSwfMatrix ToPixels = FSwfMatrix::Translation(-float(X0), -float(Y0)) * Transform;
		const FSwfMatrix ToShape = ToPixels.Inverse();

		FCanvas Canvas;
		Canvas.W = W;
		Canvas.H = H;
		Canvas.Pixels.SetNumZeroed(W * H);
		FAccumulator Acc;
		Acc.Reset(W, H);
		TArray<FVector2f> Points;

		// Fills: each style's region is bounded by the edges with it on their right (fill1, as drawn) or on their left
		// (fill0, reversed); together they wind once around it.
		const int32 FillCount = bGlyph ? 1 : Shape.Fills.Num();
		for (int32 F = 0; F < FillCount; ++F)
		{
			bool bAny = false;
			for (const FSwfPath& Path : Shape.Paths)
			{
				const bool bRight = Path.Fill1 == F, bLeft = Path.Fill0 == F;
				if (bRight == bLeft) continue;
				for (const FSwfEdge& E : Path.Edges)
				{
					Points.Reset();
					Flatten(E, ToPixels, Points, bLeft);
					for (int32 i = 1; i < Points.Num(); ++i) Acc.Line(Points[i - 1], Points[i]);
					bAny = true;
				}
			}
			if (!bAny) continue;
			if (bGlyph)
			{
				Acc.Resolve([&](int32 X, int32 Y, float Cov) { Canvas.Over(X, Y, FLinearColor::White, Cov); });
				continue;
			}
			const FFillSampler Sampler(Shape.Fills[F], Movie);
			if (Sampler.IsSolid())
			{
				const FLinearColor C = Sampler.Solid();
				Acc.Resolve([&](int32 X, int32 Y, float Cov) { Canvas.Over(X, Y, C, Cov); });
			}
			else
			{
				Acc.Resolve([&](int32 X, int32 Y, float Cov) { Canvas.Over(X, Y, Sampler.At(ToShape.Transform(FVector2f(X + 0.5f, Y + 0.5f))), Cov); });
			}
		}

		// Strokes: each segment as a quad plus round joins and caps, all wound the same way so overlaps add up.
		if (!bGlyph)
		{
			for (int32 L = 0; L < Shape.Lines.Num(); ++L)
			{
				const FSwfLine& Line = Shape.Lines[L];
				const float Width = FMath::Max(1.f, Line.bScaleStroke ? Line.Width * StrokeScale : Line.Width);
				const float Half = Width * 0.5f;
				TArray<TArray<FVector2f>> Polys;
				for (const FSwfPath& Path : Shape.Paths)
				{
					if (Path.Line != L) continue;
					Points.Reset();
					auto Emit = [&](bool bLast)
					{
						for (int32 i = 1; i < Points.Num(); ++i)
						{
							const FVector2f A = Points[i - 1], B = Points[i];
							const FVector2f D = B - A;
							const float Len = D.Size();
							if (Len < 1e-4f) continue;
							const FVector2f N = FVector2f(-D.Y, D.X) / Len * Half;
							TArray<FVector2f>& Q = Polys.AddDefaulted_GetRef();
							Q = { A + N, B + N, B - N, A - N };
						}
						if (Half > 0.75f && Line.Join == 0)
						{
							for (int32 i = 1; i + 1 < Points.Num(); ++i)
							{
								const FVector2f D0 = (Points[i] - Points[i - 1]).GetSafeNormal(), D1 = (Points[i + 1] - Points[i]).GetSafeNormal();
								if ((D0 | D1) < 0.995f) AddCircle(Polys, Points[i], Half);
							}
						}
						if (Half > 0.75f && Points.Num() >= 2)
						{
							const bool bClosed = Points[0].Equals(Points.Last(), 0.05f);
							if (bClosed || Line.StartCap == 0) AddCircle(Polys, Points[0], Half);
							if (!bClosed && Line.EndCap == 0) AddCircle(Polys, Points.Last(), Half);
						}
						Points.Reset();
						(void)bLast;
					};
					FVector2f Last(FLT_MAX, FLT_MAX);
					for (const FSwfEdge& E : Path.Edges)
					{
						if (Points.Num() > 0 && !E.From.Equals(Last, 0.01f)) Emit(false);
						Flatten(E, ToPixels, Points, false);
						Last = E.To;
					}
					Emit(true);
				}
				if (Polys.Num() == 0) continue;
				for (TArray<FVector2f>& P : Polys)
				{
					if (SignedArea(P) < 0.f) Algo::Reverse(P);
					Acc.Polygon(P);
				}
				if (Line.bHasFill && Line.Fill.Type != ESwfFill::Solid)
				{
					const FFillSampler Sampler(Line.Fill, Movie);
					Acc.Resolve([&](int32 X, int32 Y, float Cov) { Canvas.Over(X, Y, Sampler.At(ToShape.Transform(FVector2f(X + 0.5f, Y + 0.5f))), Cov); });
				}
				else
				{
					const FLinearColor C = Line.Color;
					Acc.Resolve([&](int32 X, int32 Y, float Cov) { Canvas.Over(X, Y, C, Cov); });
				}
			}
		}

		Out.Pixels.SetNumUninitialized(W * H);
		bool bAnyPixel = false;
		for (int32 i = 0; i < W * H; ++i)
		{
			const FLinearColor& P = Canvas.Pixels[i];
			if (P.A <= 0.f)
			{
				Out.Pixels[i] = FColor(255, 255, 255, 0);
				continue;
			}
			bAnyPixel = true;
			const float Inv = 1.f / P.A;
			Out.Pixels[i] = FColor(uint8(FMath::Clamp(P.R * Inv, 0.f, 1.f) * 255.f + 0.5f), uint8(FMath::Clamp(P.G * Inv, 0.f, 1.f) * 255.f + 0.5f),
				uint8(FMath::Clamp(P.B * Inv, 0.f, 1.f) * 255.f + 0.5f), uint8(FMath::Clamp(P.A, 0.f, 1.f) * 255.f + 0.5f));
		}
		return bAnyPixel;
	}
}
