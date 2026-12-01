// SPDX-License-Identifier: MIT
// The rest of flash.* the interface movies use (geometry, text formats, timers, loading, system, keyboard) and
// Scaleform's extensions, as the ActionScript 3 language reference and Scaleform's documentation describe them.
#include "As3DisplayInternal.h"
#include <cmath>

namespace CEUI::As3
{
	namespace
	{
		struct FGeom
		{
			FClass* Class = nullptr;
			TArray<int32> Slots;
		};
		/** The geometry classes of a VM (kept with it). */
		struct FGeoms { FGeom Point, Rect, Matrix, Color; };
		FGeoms& Geo(FVm& V)
		{
			TSharedPtr<void>& E = V.Extensions.FindOrAdd(3);
			if (!E) E = MakeShared<FGeoms>();
			return *static_cast<FGeoms*>(E.Get());
		}

		/** A class of number fields (x, y...) whose constructor takes them in order. */
		FGeom NumberClass(FVm& Vm, const TCHAR* Package, const TCHAR* Name, std::initializer_list<TPair<const TCHAR*, double>> Fields)
		{
			FGeom G;
			G.Class = Vm.DefineClass(Package, Name, Vm.ObjectClass);
			TArray<FValue> Defaults;
			for (const TPair<const TCHAR*, double>& F : Fields)
			{
				G.Slots.Add(Vm.DefineField(G.Class, F.Key, FValue::Number(F.Value), ESlotType::Number));
				Defaults.Add(FValue::Number(F.Value));
			}
			Vm.SetConstructor(G.Class, [Slots = G.Slots, Defaults](FVm& V, const FValue& This, FArgs Args)
			{
				if (FObject* O = This.AsObject())
				{
					for (int32 i = 0; i < Slots.Num(); ++i) O->Slots[Slots[i]] = Args.IsValidIndex(i) && !Args[i].IsUndefined() ? FValue::Number(V.ToNumber(Args[i])) : Defaults[i];
				}
				return FValue();
			});
			return G;
		}

		void SetN(const FValue& O, const FGeom& G, int32 i, double V)
		{
			if (FObject* Obj = O.AsObject(); Obj && Obj->Slots.IsValidIndex(G.Slots[i])) Obj->Slots[G.Slots[i]] = FValue::Number(V);
		}
		FValue Make(FVm& Vm, const FGeom& G, std::initializer_list<double> Values)
		{
			TArray<FValue, TInlineAllocator<8>> Args;
			for (const double D : Values) Args.Add(FValue::Number(D));
			return FValue::Object(Vm.Construct(G.Class, Args));
		}

		/** The geometry objects' fields by name (for objects of other classes passed where one is expected). */
		double Field(FVm& Vm, const FValue& O, const TCHAR* Name) { return Vm.ToNumber(Vm.Get(O, Name)); }
	}

	FValue NewRectangle(FVm& Vm, const FBox2f& B) { return Make(Vm, Geo(Vm).Rect, { B.Min.X, B.Min.Y, B.Max.X - B.Min.X, B.Max.Y - B.Min.Y }); }
	FValue NewPoint(FVm& Vm, const FVector2f& P) { return Make(Vm, Geo(Vm).Point, { P.X, P.Y }); }
	FValue NewMatrix(FVm& Vm, const FSwfMatrix& M) { return Make(Vm, Geo(Vm).Matrix, { M.A, M.B, M.C, M.D, M.TX, M.TY }); }
	FSwfMatrix MatrixOf(FVm& Vm, const FValue& V)
	{
		FSwfMatrix M;
		if (!V.IsObject()) return M;
		M.A = float(Field(Vm, V, TEXT("a"))); M.B = float(Field(Vm, V, TEXT("b")));
		M.C = float(Field(Vm, V, TEXT("c"))); M.D = float(Field(Vm, V, TEXT("d")));
		M.TX = float(Field(Vm, V, TEXT("tx"))); M.TY = float(Field(Vm, V, TEXT("ty")));
		return M;
	}
	FValue NewColorTransform(FVm& Vm, const FSwfColorTransform& C)
	{
		return Make(Vm, Geo(Vm).Color, { C.Mul.R, C.Mul.G, C.Mul.B, C.Mul.A, C.Add.R * 255.0, C.Add.G * 255.0, C.Add.B * 255.0, C.Add.A * 255.0 });
	}
	FSwfColorTransform ColorTransformOf(FVm& Vm, const FValue& V)
	{
		FSwfColorTransform C;
		if (!V.IsObject()) return C;
		C.Mul = FLinearColor(float(Field(Vm, V, TEXT("redMultiplier"))), float(Field(Vm, V, TEXT("greenMultiplier"))), float(Field(Vm, V, TEXT("blueMultiplier"))), float(Field(Vm, V, TEXT("alphaMultiplier"))));
		C.Add = FLinearColor(float(Field(Vm, V, TEXT("redOffset"))) / 255.f, float(Field(Vm, V, TEXT("greenOffset"))) / 255.f, float(Field(Vm, V, TEXT("blueOffset"))) / 255.f, float(Field(Vm, V, TEXT("alphaOffset"))) / 255.f);
		return C;
	}

	void DefineOtherFlashClasses(FVm& Vm, FMoviePlayer::FState& S)
	{
		// ---------------------------------------------------------------- Point
		Geo(Vm).Point = NumberClass(Vm, TEXT("flash.geom"), TEXT("Point"), { {TEXT("x"), 0}, {TEXT("y"), 0} });
		S.Point = Geo(Vm).Point.Class;
		FClass* Pt = Geo(Vm).Point.Class;
		auto PX = [](FVm& V, const FValue& P) { return Field(V, P, TEXT("x")); };
		auto PY = [](FVm& V, const FValue& P) { return Field(V, P, TEXT("y")); };
		Vm.DefineGetter(Pt, TEXT("length"), [PX, PY](FVm& V, const FValue& This, FArgs) { return FValue::Number(FMath::Sqrt(PX(V, This) * PX(V, This) + PY(V, This) * PY(V, This))); });
		Vm.DefineMethod(Pt, TEXT("add"), [PX, PY](FVm& V, const FValue& This, FArgs A) { return Make(V, Geo(V).Point, { PX(V, This) + PX(V, Arg(A, 0)), PY(V, This) + PY(V, Arg(A, 0)) }); });
		Vm.DefineMethod(Pt, TEXT("subtract"), [PX, PY](FVm& V, const FValue& This, FArgs A) { return Make(V, Geo(V).Point, { PX(V, This) - PX(V, Arg(A, 0)), PY(V, This) - PY(V, Arg(A, 0)) }); });
		Vm.DefineMethod(Pt, TEXT("clone"), [PX, PY](FVm& V, const FValue& This, FArgs) { return Make(V, Geo(V).Point, { PX(V, This), PY(V, This) }); });
		Vm.DefineMethod(Pt, TEXT("equals"), [PX, PY](FVm& V, const FValue& This, FArgs A) { return FValue::Bool(PX(V, This) == PX(V, Arg(A, 0)) && PY(V, This) == PY(V, Arg(A, 0))); });
		Vm.DefineMethod(Pt, TEXT("offset"), [PX, PY](FVm& V, const FValue& This, FArgs A)
		{
			SetN(This, Geo(V).Point, 0, PX(V, This) + V.ToNumber(Arg(A, 0)));
			SetN(This, Geo(V).Point, 1, PY(V, This) + V.ToNumber(Arg(A, 1)));
			return FValue();
		});
		Vm.DefineMethod(Pt, TEXT("setTo"), [](FVm& V, const FValue& This, FArgs A) { SetN(This, Geo(V).Point, 0, V.ToNumber(Arg(A, 0))); SetN(This, Geo(V).Point, 1, V.ToNumber(Arg(A, 1))); return FValue(); });
		Vm.DefineMethod(Pt, TEXT("copyFrom"), [PX, PY](FVm& V, const FValue& This, FArgs A) { SetN(This, Geo(V).Point, 0, PX(V, Arg(A, 0))); SetN(This, Geo(V).Point, 1, PY(V, Arg(A, 0))); return FValue(); });
		Vm.DefineMethod(Pt, TEXT("normalize"), [PX, PY](FVm& V, const FValue& This, FArgs A)
		{
			const double X = PX(V, This), Y = PY(V, This), L = FMath::Sqrt(X * X + Y * Y), T = V.ToNumber(Arg(A, 0));
			if (L > 0) { SetN(This, Geo(V).Point, 0, X / L * T); SetN(This, Geo(V).Point, 1, Y / L * T); }
			return FValue();
		});
		Vm.DefineMethod(Pt, TEXT("toString"), [PX, PY](FVm& V, const FValue& This, FArgs)
		{
			return FValue::String(FString::Printf(TEXT("(x=%s, y=%s)"), *FVm::NumberToString(PX(V, This)), *FVm::NumberToString(PY(V, This))));
		});
		Vm.DefineStaticMethod(Pt, TEXT("distance"), [PX, PY](FVm& V, const FValue&, FArgs A)
		{
			const double DX = PX(V, Arg(A, 0)) - PX(V, Arg(A, 1)), DY = PY(V, Arg(A, 0)) - PY(V, Arg(A, 1));
			return FValue::Number(FMath::Sqrt(DX * DX + DY * DY));
		});
		Vm.DefineStaticMethod(Pt, TEXT("interpolate"), [PX, PY](FVm& V, const FValue&, FArgs A)
		{
			const double F = V.ToNumber(Arg(A, 2));
			return Make(V, Geo(V).Point, { PX(V, Arg(A, 1)) + (PX(V, Arg(A, 0)) - PX(V, Arg(A, 1))) * F, PY(V, Arg(A, 1)) + (PY(V, Arg(A, 0)) - PY(V, Arg(A, 1))) * F });
		});
		Vm.DefineStaticMethod(Pt, TEXT("polar"), [](FVm& V, const FValue&, FArgs A)
		{
			const double L = V.ToNumber(Arg(A, 0)), R = V.ToNumber(Arg(A, 1));
			return Make(V, Geo(V).Point, { L * std::cos(R), L * std::sin(R) });
		});

		// ---------------------------------------------------------------- Rectangle
		Geo(Vm).Rect = NumberClass(Vm, TEXT("flash.geom"), TEXT("Rectangle"), { {TEXT("x"), 0}, {TEXT("y"), 0}, {TEXT("width"), 0}, {TEXT("height"), 0} });
		S.Rectangle = Geo(Vm).Rect.Class;
		FClass* Rc = Geo(Vm).Rect.Class;
		auto RX = [](FVm& V, const FValue& R) { return Field(V, R, TEXT("x")); };
		auto RY = [](FVm& V, const FValue& R) { return Field(V, R, TEXT("y")); };
		auto RW = [](FVm& V, const FValue& R) { return Field(V, R, TEXT("width")); };
		auto RH = [](FVm& V, const FValue& R) { return Field(V, R, TEXT("height")); };
		Vm.DefineProperty(Rc, TEXT("left"), [RX](FVm& V, const FValue& T, FArgs) { return FValue::Number(RX(V, T)); },
			[RX, RW](FVm& V, const FValue& T, FArgs A) { const double L = V.ToNumber(Arg(A, 0)); SetN(T, Geo(V).Rect, 2, RW(V, T) + RX(V, T) - L); SetN(T, Geo(V).Rect, 0, L); return FValue(); });
		Vm.DefineProperty(Rc, TEXT("top"), [RY](FVm& V, const FValue& T, FArgs) { return FValue::Number(RY(V, T)); },
			[RY, RH](FVm& V, const FValue& T, FArgs A) { const double L = V.ToNumber(Arg(A, 0)); SetN(T, Geo(V).Rect, 3, RH(V, T) + RY(V, T) - L); SetN(T, Geo(V).Rect, 1, L); return FValue(); });
		Vm.DefineProperty(Rc, TEXT("right"), [RX, RW](FVm& V, const FValue& T, FArgs) { return FValue::Number(RX(V, T) + RW(V, T)); },
			[RX](FVm& V, const FValue& T, FArgs A) { SetN(T, Geo(V).Rect, 2, V.ToNumber(Arg(A, 0)) - RX(V, T)); return FValue(); });
		Vm.DefineProperty(Rc, TEXT("bottom"), [RY, RH](FVm& V, const FValue& T, FArgs) { return FValue::Number(RY(V, T) + RH(V, T)); },
			[RY](FVm& V, const FValue& T, FArgs A) { SetN(T, Geo(V).Rect, 3, V.ToNumber(Arg(A, 0)) - RY(V, T)); return FValue(); });
		Vm.DefineGetter(Rc, TEXT("topLeft"), [RX, RY](FVm& V, const FValue& T, FArgs) { return Make(V, Geo(V).Point, { RX(V, T), RY(V, T) }); });
		Vm.DefineGetter(Rc, TEXT("bottomRight"), [RX, RY, RW, RH](FVm& V, const FValue& T, FArgs) { return Make(V, Geo(V).Point, { RX(V, T) + RW(V, T), RY(V, T) + RH(V, T) }); });
		Vm.DefineGetter(Rc, TEXT("size"), [RW, RH](FVm& V, const FValue& T, FArgs) { return Make(V, Geo(V).Point, { RW(V, T), RH(V, T) }); });
		auto Box = [RX, RY, RW, RH](FVm& V, const FValue& T) { return FBox2d(FVector2d(RX(V, T), RY(V, T)), FVector2d(RX(V, T) + RW(V, T), RY(V, T) + RH(V, T))); };
		auto FromBox = [](FVm& V, const FBox2d& B) { return Make(V, Geo(V).Rect, { B.Min.X, B.Min.Y, B.Max.X - B.Min.X, B.Max.Y - B.Min.Y }); };
		Vm.DefineMethod(Rc, TEXT("clone"), [Box, FromBox](FVm& V, const FValue& T, FArgs) { return FromBox(V, Box(V, T)); });
		Vm.DefineMethod(Rc, TEXT("contains"), [Box](FVm& V, const FValue& T, FArgs A)
		{
			const FBox2d B = Box(V, T);
			const double X = V.ToNumber(Arg(A, 0)), Y = V.ToNumber(Arg(A, 1));
			return FValue::Bool(X >= B.Min.X && X < B.Max.X && Y >= B.Min.Y && Y < B.Max.Y);
		});
		Vm.DefineMethod(Rc, TEXT("containsPoint"), [Box](FVm& V, const FValue& T, FArgs A)
		{
			const FBox2d B = Box(V, T);
			const double X = Field(V, Arg(A, 0), TEXT("x")), Y = Field(V, Arg(A, 0), TEXT("y"));
			return FValue::Bool(X >= B.Min.X && X < B.Max.X && Y >= B.Min.Y && Y < B.Max.Y);
		});
		Vm.DefineMethod(Rc, TEXT("containsRect"), [Box](FVm& V, const FValue& T, FArgs A) { const FBox2d X = Box(V, T), Y = Box(V, Arg(A, 0)); return FValue::Bool(X.IsInsideOrOn(Y.Min) && X.IsInsideOrOn(Y.Max)); });
		Vm.DefineMethod(Rc, TEXT("intersects"), [Box](FVm& V, const FValue& T, FArgs A)
		{
			const FBox2d X = Box(V, T), Y = Box(V, Arg(A, 0));
			return FValue::Bool(X.Min.X < Y.Max.X && Y.Min.X < X.Max.X && X.Min.Y < Y.Max.Y && Y.Min.Y < X.Max.Y);
		});
		Vm.DefineMethod(Rc, TEXT("intersection"), [Box, FromBox](FVm& V, const FValue& T, FArgs A)
		{
			const FBox2d X = Box(V, T), Y = Box(V, Arg(A, 0));
			const FBox2d I(FVector2d(FMath::Max(X.Min.X, Y.Min.X), FMath::Max(X.Min.Y, Y.Min.Y)), FVector2d(FMath::Min(X.Max.X, Y.Max.X), FMath::Min(X.Max.Y, Y.Max.Y)));
			return I.Max.X > I.Min.X && I.Max.Y > I.Min.Y ? FromBox(V, I) : Make(V, Geo(V).Rect, { 0, 0, 0, 0 });
		});
		Vm.DefineMethod(Rc, TEXT("union"), [Box, FromBox](FVm& V, const FValue& T, FArgs A) { FBox2d X = Box(V, T); X += Box(V, Arg(A, 0)); return FromBox(V, X); });
		Vm.DefineMethod(Rc, TEXT("isEmpty"), [RW, RH](FVm& V, const FValue& T, FArgs) { return FValue::Bool(RW(V, T) <= 0 || RH(V, T) <= 0); });
		Vm.DefineMethod(Rc, TEXT("setEmpty"), [](FVm& V, const FValue& T, FArgs) { for (int32 i = 0; i < 4; ++i) SetN(T, Geo(V).Rect, i, 0); return FValue(); });
		Vm.DefineMethod(Rc, TEXT("setTo"), [](FVm& V, const FValue& T, FArgs A) { for (int32 i = 0; i < 4; ++i) SetN(T, Geo(V).Rect, i, V.ToNumber(Arg(A, i))); return FValue(); });
		Vm.DefineMethod(Rc, TEXT("copyFrom"), [RX, RY, RW, RH](FVm& V, const FValue& T, FArgs A)
		{
			SetN(T, Geo(V).Rect, 0, RX(V, Arg(A, 0))); SetN(T, Geo(V).Rect, 1, RY(V, Arg(A, 0))); SetN(T, Geo(V).Rect, 2, RW(V, Arg(A, 0))); SetN(T, Geo(V).Rect, 3, RH(V, Arg(A, 0)));
			return FValue();
		});
		Vm.DefineMethod(Rc, TEXT("offset"), [RX, RY](FVm& V, const FValue& T, FArgs A) { SetN(T, Geo(V).Rect, 0, RX(V, T) + V.ToNumber(Arg(A, 0))); SetN(T, Geo(V).Rect, 1, RY(V, T) + V.ToNumber(Arg(A, 1))); return FValue(); });
		Vm.DefineMethod(Rc, TEXT("inflate"), [RX, RY, RW, RH](FVm& V, const FValue& T, FArgs A)
		{
			const double DX = V.ToNumber(Arg(A, 0)), DY = V.ToNumber(Arg(A, 1));
			SetN(T, Geo(V).Rect, 0, RX(V, T) - DX); SetN(T, Geo(V).Rect, 1, RY(V, T) - DY); SetN(T, Geo(V).Rect, 2, RW(V, T) + 2 * DX); SetN(T, Geo(V).Rect, 3, RH(V, T) + 2 * DY);
			return FValue();
		});
		Vm.DefineMethod(Rc, TEXT("equals"), [Box](FVm& V, const FValue& T, FArgs A) { return FValue::Bool(Box(V, T) == Box(V, Arg(A, 0))); });
		Vm.DefineMethod(Rc, TEXT("toString"), [RX, RY, RW, RH](FVm& V, const FValue& T, FArgs)
		{
			return FValue::String(FString::Printf(TEXT("(x=%s, y=%s, w=%s, h=%s)"), *FVm::NumberToString(RX(V, T)), *FVm::NumberToString(RY(V, T)), *FVm::NumberToString(RW(V, T)), *FVm::NumberToString(RH(V, T))));
		});

		// ---------------------------------------------------------------- Matrix
		Geo(Vm).Matrix = NumberClass(Vm, TEXT("flash.geom"), TEXT("Matrix"), { {TEXT("a"), 1}, {TEXT("b"), 0}, {TEXT("c"), 0}, {TEXT("d"), 1}, {TEXT("tx"), 0}, {TEXT("ty"), 0} });
		S.Matrix = Geo(Vm).Matrix.Class;
		FClass* Mx = Geo(Vm).Matrix.Class;
		auto Store = [](FVm& V, const FValue& T, const FSwfMatrix& M)
		{
			SetN(T, Geo(V).Matrix, 0, M.A); SetN(T, Geo(V).Matrix, 1, M.B); SetN(T, Geo(V).Matrix, 2, M.C); SetN(T, Geo(V).Matrix, 3, M.D); SetN(T, Geo(V).Matrix, 4, M.TX); SetN(T, Geo(V).Matrix, 5, M.TY);
		};
		Vm.DefineMethod(Mx, TEXT("identity"), [Store](FVm& V, const FValue& T, FArgs) { Store(V, T, FSwfMatrix()); return FValue(); });
		Vm.DefineMethod(Mx, TEXT("clone"), [](FVm& V, const FValue& T, FArgs) { return NewMatrix(V, MatrixOf(V, T)); });
		Vm.DefineMethod(Mx, TEXT("invert"), [Store](FVm& V, const FValue& T, FArgs) { Store(V, T, MatrixOf(V, T).Inverse()); return FValue(); });
		Vm.DefineMethod(Mx, TEXT("concat"), [Store](FVm& V, const FValue& T, FArgs A) { Store(V, T, MatrixOf(V, Arg(A, 0)) * MatrixOf(V, T)); return FValue(); });
		Vm.DefineMethod(Mx, TEXT("translate"), [Store](FVm& V, const FValue& T, FArgs A)
		{
			Store(V, T, FSwfMatrix::Translation(float(V.ToNumber(Arg(A, 0))), float(V.ToNumber(Arg(A, 1)))) * MatrixOf(V, T));
			return FValue();
		});
		Vm.DefineMethod(Mx, TEXT("scale"), [Store](FVm& V, const FValue& T, FArgs A)
		{
			Store(V, T, FSwfMatrix::Scale(float(V.ToNumber(Arg(A, 0))), float(V.ToNumber(Arg(A, 1)))) * MatrixOf(V, T));
			return FValue();
		});
		auto Rotation = [](double R) { FSwfMatrix M; M.A = float(std::cos(R)); M.B = float(std::sin(R)); M.C = -M.B; M.D = M.A; return M; };
		Vm.DefineMethod(Mx, TEXT("rotate"), [Store, Rotation](FVm& V, const FValue& T, FArgs A) { Store(V, T, Rotation(V.ToNumber(Arg(A, 0))) * MatrixOf(V, T)); return FValue(); });
		auto Box2 = [Rotation](double SX, double SY, double R, double TX, double TY)
		{
			FSwfMatrix M = Rotation(R);
			M.A *= float(SX); M.B *= float(SX); M.C *= float(SY); M.D *= float(SY);
			M.TX = float(TX); M.TY = float(TY);
			return M;
		};
		Vm.DefineMethod(Mx, TEXT("createBox"), [Store, Box2](FVm& V, const FValue& T, FArgs A)
		{
			Store(V, T, Box2(V.ToNumber(Arg(A, 0)), V.ToNumber(Arg(A, 1)), V.ToNumber(Arg(A, 2)), V.ToNumber(Arg(A, 3)), V.ToNumber(Arg(A, 4))));
			return FValue();
		});
		Vm.DefineMethod(Mx, TEXT("createGradientBox"), [Store, Box2](FVm& V, const FValue& T, FArgs A)
		{
			const double W = V.ToNumber(Arg(A, 0)), H = V.ToNumber(Arg(A, 1)), X = V.ToNumber(Arg(A, 3)), Y = V.ToNumber(Arg(A, 4));
			Store(V, T, Box2(W / 1638.4, H / 1638.4, V.ToNumber(Arg(A, 2)), X + W / 2, Y + H / 2));
			return FValue();
		});
		Vm.DefineMethod(Mx, TEXT("transformPoint"), [](FVm& V, const FValue& T, FArgs A)
		{
			return NewPoint(V, MatrixOf(V, T).Transform(FVector2f(float(Field(V, Arg(A, 0), TEXT("x"))), float(Field(V, Arg(A, 0), TEXT("y"))))));
		});
		Vm.DefineMethod(Mx, TEXT("deltaTransformPoint"), [](FVm& V, const FValue& T, FArgs A)
		{
			return NewPoint(V, MatrixOf(V, T).TransformVector(FVector2f(float(Field(V, Arg(A, 0), TEXT("x"))), float(Field(V, Arg(A, 0), TEXT("y"))))));
		});
		Vm.DefineMethod(Mx, TEXT("setTo"), [](FVm& V, const FValue& T, FArgs A) { for (int32 i = 0; i < 6; ++i) SetN(T, Geo(V).Matrix, i, V.ToNumber(Arg(A, i))); return FValue(); });
		Vm.DefineMethod(Mx, TEXT("copyFrom"), [Store](FVm& V, const FValue& T, FArgs A) { Store(V, T, MatrixOf(V, Arg(A, 0))); return FValue(); });
		Vm.DefineMethod(Mx, TEXT("toString"), [](FVm& V, const FValue& T, FArgs)
		{
			const FSwfMatrix M = MatrixOf(V, T);
			return FValue::String(FString::Printf(TEXT("(a=%g, b=%g, c=%g, d=%g, tx=%g, ty=%g)"), M.A, M.B, M.C, M.D, M.TX, M.TY));
		});

		// ---------------------------------------------------------------- ColorTransform
		Geo(Vm).Color = NumberClass(Vm, TEXT("flash.geom"), TEXT("ColorTransform"), { {TEXT("redMultiplier"), 1}, {TEXT("greenMultiplier"), 1}, {TEXT("blueMultiplier"), 1},
			{TEXT("alphaMultiplier"), 1}, {TEXT("redOffset"), 0}, {TEXT("greenOffset"), 0}, {TEXT("blueOffset"), 0}, {TEXT("alphaOffset"), 0} });
		S.ColorTransform = Geo(Vm).Color.Class;
		Vm.DefineProperty(Geo(Vm).Color.Class, TEXT("color"), [](FVm& V, const FValue& T, FArgs)
		{
			const uint32 R = uint32(Field(V, T, TEXT("redOffset"))) & 0xFF, G = uint32(Field(V, T, TEXT("greenOffset"))) & 0xFF, B = uint32(Field(V, T, TEXT("blueOffset"))) & 0xFF;
			return FValue::Number(double((R << 16) | (G << 8) | B));
		}, [](FVm& V, const FValue& T, FArgs A)
		{
			const uint32 C = V.ToUInt(Arg(A, 0));
			for (int32 i = 0; i < 3; ++i) SetN(T, Geo(V).Color, i, 0);
			SetN(T, Geo(V).Color, 4, (C >> 16) & 0xFF); SetN(T, Geo(V).Color, 5, (C >> 8) & 0xFF); SetN(T, Geo(V).Color, 6, C & 0xFF);
			return FValue();
		});
		Vm.DefineMethod(Geo(Vm).Color.Class, TEXT("concat"), [](FVm& V, const FValue& T, FArgs A)
		{
			const FSwfColorTransform R = ColorTransformOf(V, T) * ColorTransformOf(V, Arg(A, 0));
			const double Vals[8] = { R.Mul.R, R.Mul.G, R.Mul.B, R.Mul.A, R.Add.R * 255.0, R.Add.G * 255.0, R.Add.B * 255.0, R.Add.A * 255.0 };
			for (int32 i = 0; i < 8; ++i) SetN(T, Geo(V).Color, i, Vals[i]);
			return FValue();
		});

		// ---------------------------------------------------------------- Transform (live view of a display object)
		S.Transform = Vm.DefineClass(TEXT("flash.geom"), TEXT("Transform"), Vm.ObjectClass, [](FVm& V, FClass* C) -> FObject* { return V.New<FNativeObject>(C); });
		auto Owner = [](const FValue& T) -> FDisplay*
		{
			FObject* O = T.AsObject();
			if (!O || O->Kind != EKind::Native) return nullptr;
			FNativeObject* N = static_cast<FNativeObject*>(O);
			FDisplay* D = N->Refs.Num() ? AsDisplay(N->Refs[0]) : nullptr;
			return D && D->Node ? D : nullptr;
		};
		Vm.DefineProperty(S.Transform, TEXT("matrix"), [Owner](FVm& V, const FValue& T, FArgs) { FDisplay* D = Owner(T); return D ? NewMatrix(V, D->Node->GetMatrix()) : FValue::Null(); },
			[Owner](FVm& V, const FValue& T, FArgs A) { if (FDisplay* D = Owner(T); D && Arg(A, 0).IsObject()) D->Node->SetMatrix(MatrixOf(V, Arg(A, 0))); return FValue(); });
		Vm.DefineProperty(S.Transform, TEXT("colorTransform"), [Owner](FVm& V, const FValue& T, FArgs) { FDisplay* D = Owner(T); return D ? NewColorTransform(V, D->Node->GetColorTransform()) : FValue::Null(); },
			[Owner](FVm& V, const FValue& T, FArgs A) { if (FDisplay* D = Owner(T); D && Arg(A, 0).IsObject()) D->Node->SetColorTransform(ColorTransformOf(V, Arg(A, 0))); return FValue(); });
		Vm.DefineGetter(S.Transform, TEXT("concatenatedMatrix"), [Owner](FVm& V, const FValue& T, FArgs) { FDisplay* D = Owner(T); return D ? NewMatrix(V, D->Node->GetConcatenatedMatrix()) : FValue::Null(); });
		Vm.DefineGetter(S.Transform, TEXT("concatenatedColorTransform"), [Owner](FVm& V, const FValue& T, FArgs)
		{
			FDisplay* D = Owner(T);
			if (!D) return FValue::Null();
			FSwfColorTransform C;
			for (const FSwfNode* N = D->Node.Get(); N; N = N->GetParent()) C = N->GetColorTransform() * C;
			return NewColorTransform(V, C);
		});
		Vm.DefineGetter(S.Transform, TEXT("pixelBounds"), [Owner](FVm& V, const FValue& T, FArgs)
		{
			FDisplay* D = Owner(T);
			const FBox2f B = D ? D->Node->GetLocalBounds() : FBox2f(ForceInit);
			return NewRectangle(V, B.bIsValid ? D->Node->GetConcatenatedMatrix().TransformBox(B) : FBox2f(FVector2f::ZeroVector, FVector2f::ZeroVector));
		});
		for (const TCHAR* Name : { TEXT("matrix3D"), TEXT("perspectiveProjection") })
		{
			const int32 Atom = Vm.Atom(Name);
			Vm.DefineProperty(S.Transform, Name, [Atom](FVm&, const FValue& T, FArgs) { FObject* O = T.AsObject(); const FValue* V = O ? O->FindDynamic(Atom) : nullptr; return V ? *V : FValue::Null(); },
				[Atom](FVm&, const FValue& T, FArgs A) { if (FObject* O = T.AsObject()) O->SetDynamic(Atom, Arg(A, 0)); return FValue(); });
		}

		// ---------------------------------------------------------------- 3D (kept, not drawn in 3D)
		FGeom V3 = NumberClass(Vm, TEXT("flash.geom"), TEXT("Vector3D"), { {TEXT("x"), 0}, {TEXT("y"), 0}, {TEXT("z"), 0}, {TEXT("w"), 0} });
		Vm.DefineGetter(V3.Class, TEXT("length"), [](FVm& V, const FValue& T, FArgs) { const double X = Field(V, T, TEXT("x")), Y = Field(V, T, TEXT("y")), Z = Field(V, T, TEXT("z")); return FValue::Number(FMath::Sqrt(X * X + Y * Y + Z * Z)); });
		Vm.DefineMethod(V3.Class, TEXT("clone"), [V3](FVm& V, const FValue& T, FArgs) { return Make(V, V3, { Field(V, T, TEXT("x")), Field(V, T, TEXT("y")), Field(V, T, TEXT("z")), Field(V, T, TEXT("w")) }); });
		Vm.DefineMethod(V3.Class, TEXT("add"), [V3](FVm& V, const FValue& T, FArgs A) { return Make(V, V3, { Field(V, T, TEXT("x")) + Field(V, Arg(A, 0), TEXT("x")), Field(V, T, TEXT("y")) + Field(V, Arg(A, 0), TEXT("y")), Field(V, T, TEXT("z")) + Field(V, Arg(A, 0), TEXT("z")) }); });
		Vm.DefineMethod(V3.Class, TEXT("subtract"), [V3](FVm& V, const FValue& T, FArgs A) { return Make(V, V3, { Field(V, T, TEXT("x")) - Field(V, Arg(A, 0), TEXT("x")), Field(V, T, TEXT("y")) - Field(V, Arg(A, 0), TEXT("y")), Field(V, T, TEXT("z")) - Field(V, Arg(A, 0), TEXT("z")) }); });
		FClass* M3 = Vm.DefineClass(TEXT("flash.geom"), TEXT("Matrix3D"), Vm.ObjectClass, nullptr, true);
		const int32 Raw = Vm.DefineField(M3, TEXT("rawData"), FValue::Null());
		auto Identity16 = [](FVm& V)
		{
			FArray* A = V.New<FArray>(V.VectorFor(V.NumberClass));
			A->bVector = true;
			A->ElementType = ESlotType::Number;
			for (int32 i = 0; i < 16; ++i) A->Items.Add(FValue::Number(i % 5 == 0 ? 1.0 : 0.0));
			return A;
		};
		Vm.SetConstructor(M3, [Raw, Identity16](FVm& V, const FValue& This, FArgs A)
		{
			if (FObject* O = This.AsObject()) O->Slots[Raw] = Arg(A, 0).IsObject() ? Arg(A, 0) : FValue::Object(Identity16(V));
			return FValue();
		});
		auto RawOf = [Raw](const FValue& T) -> FArray*
		{
			FObject* O = T.AsObject();
			FObject* R = O && O->Slots.IsValidIndex(Raw) ? O->Slots[Raw].AsObject() : nullptr;
			return R && R->Kind == EKind::Array && static_cast<FArray*>(R)->Items.Num() >= 16 ? static_cast<FArray*>(R) : nullptr;
		};
		auto Mul = [RawOf](FVm& V, const FValue& T, const double B[16], bool bPrepend)
		{
			FArray* R = RawOf(T);
			if (!R) return;
			double Am[16], Out[16];
			for (int32 i = 0; i < 16; ++i) Am[i] = V.ToNumber(R->Items[i]);
			// Column-major (rawData): append = B * A, prepend = A * B.
			const double* X = bPrepend ? Am : B;
			const double* Y = bPrepend ? B : Am;
			for (int32 c = 0; c < 4; ++c) for (int32 r = 0; r < 4; ++r)
			{
				double Sum = 0;
				for (int32 k = 0; k < 4; ++k) Sum += X[k * 4 + r] * Y[c * 4 + k];
				Out[c * 4 + r] = Sum;
			}
			for (int32 i = 0; i < 16; ++i) R->Items[i] = FValue::Number(Out[i]);
		};
		auto Translation = [](double X, double Y, double Z, double M[16]) { for (int32 i = 0; i < 16; ++i) M[i] = i % 5 == 0 ? 1 : 0; M[12] = X; M[13] = Y; M[14] = Z; };
		auto ScaleM = [](double X, double Y, double Z, double M[16]) { for (int32 i = 0; i < 16; ++i) M[i] = 0; M[0] = X; M[5] = Y; M[10] = Z; M[15] = 1; };
		auto RotationM = [](FVm& V, double Deg, const FValue& Axis, double M[16])
		{
			double X = Field(V, Axis, TEXT("x")), Y = Field(V, Axis, TEXT("y")), Z = Field(V, Axis, TEXT("z"));
			const double L = FMath::Sqrt(X * X + Y * Y + Z * Z);
			if (L > 0) { X /= L; Y /= L; Z /= L; }
			const double R = FMath::DegreesToRadians(Deg), C = std::cos(R), Sn = std::sin(R), T = 1 - C;
			const double Rows[3][3] = { { T * X * X + C, T * X * Y - Sn * Z, T * X * Z + Sn * Y }, { T * X * Y + Sn * Z, T * Y * Y + C, T * Y * Z - Sn * X }, { T * X * Z - Sn * Y, T * Y * Z + Sn * X, T * Z * Z + C } };
			for (int32 i = 0; i < 16; ++i) M[i] = 0;
			for (int32 r = 0; r < 3; ++r) for (int32 c = 0; c < 3; ++c) M[c * 4 + r] = Rows[r][c];
			M[15] = 1;
		};
		for (const bool bPrepend : { false, true })
		{
			const FString P = bPrepend ? TEXT("prepend") : TEXT("append");
			Vm.DefineMethod(M3, P + TEXT("Translation"), [Mul, Translation, bPrepend](FVm& V, const FValue& T, FArgs A) { double M[16]; Translation(V.ToNumber(Arg(A, 0)), V.ToNumber(Arg(A, 1)), V.ToNumber(Arg(A, 2)), M); Mul(V, T, M, bPrepend); return FValue(); });
			Vm.DefineMethod(M3, P + TEXT("Scale"), [Mul, ScaleM, bPrepend](FVm& V, const FValue& T, FArgs A) { double M[16]; ScaleM(V.ToNumber(Arg(A, 0)), V.ToNumber(Arg(A, 1)), V.ToNumber(Arg(A, 2)), M); Mul(V, T, M, bPrepend); return FValue(); });
			Vm.DefineMethod(M3, P + TEXT("Rotation"), [Mul, RotationM, bPrepend](FVm& V, const FValue& T, FArgs A) { double M[16]; RotationM(V, V.ToNumber(Arg(A, 0)), Arg(A, 1), M); Mul(V, T, M, bPrepend); return FValue(); });
			Vm.DefineMethod(M3, P, [Mul, RawOf, bPrepend](FVm& V, const FValue& T, FArgs A)
			{
				if (FArray* B = RawOf(Arg(A, 0))) { double M[16]; for (int32 i = 0; i < 16; ++i) M[i] = V.ToNumber(B->Items[i]); Mul(V, T, M, bPrepend); }
				return FValue();
			});
		}
		Vm.DefineMethod(M3, TEXT("identity"), [Raw, Identity16](FVm& V, const FValue& T, FArgs) { if (FObject* O = T.AsObject()) O->Slots[Raw] = FValue::Object(Identity16(V)); return FValue(); });
		Vm.DefineMethod(M3, TEXT("clone"), [RawOf, M3](FVm& V, const FValue& T, FArgs)
		{
			FObject* C = V.Construct(M3);
			FArray* From = RawOf(T);
			FArray* To = RawOf(FValue::Object(C));
			if (From && To) To->Items = From->Items;
			return FValue::Object(C);
		});
		auto TransformV = [RawOf, V3](FVm& V, const FValue& T, const FValue& P, bool bTranslate)
		{
			FArray* R = RawOf(T);
			const double In[4] = { Field(V, P, TEXT("x")), Field(V, P, TEXT("y")), Field(V, P, TEXT("z")), bTranslate ? 1.0 : 0.0 };
			double Out[4] = { In[0], In[1], In[2], In[3] };
			if (R) for (int32 r = 0; r < 4; ++r) { Out[r] = 0; for (int32 c = 0; c < 4; ++c) Out[r] += V.ToNumber(R->Items[c * 4 + r]) * In[c]; }
			return Make(V, V3, { Out[0], Out[1], Out[2], Out[3] });
		};
		Vm.DefineMethod(M3, TEXT("transformVector"), [TransformV](FVm& V, const FValue& T, FArgs A) { return TransformV(V, T, Arg(A, 0), true); });
		Vm.DefineMethod(M3, TEXT("deltaTransformVector"), [TransformV](FVm& V, const FValue& T, FArgs A) { return TransformV(V, T, Arg(A, 0), false); });
		Vm.DefineProperty(M3, TEXT("position"), [RawOf, V3](FVm& V, const FValue& T, FArgs)
		{
			FArray* R = RawOf(T);
			return R ? Make(V, V3, { V.ToNumber(R->Items[12]), V.ToNumber(R->Items[13]), V.ToNumber(R->Items[14]) }) : Make(V, V3, { 0, 0, 0 });
		}, [RawOf](FVm& V, const FValue& T, FArgs A)
		{
			if (FArray* R = RawOf(T))
			{
				R->Items[12] = FValue::Number(Field(V, Arg(A, 0), TEXT("x")));
				R->Items[13] = FValue::Number(Field(V, Arg(A, 0), TEXT("y")));
				R->Items[14] = FValue::Number(Field(V, Arg(A, 0), TEXT("z")));
			}
			return FValue();
		});
		FClass* Persp = Vm.DefineClass(TEXT("flash.geom"), TEXT("PerspectiveProjection"), Vm.ObjectClass, nullptr, true);
		Vm.DefineField(Persp, TEXT("fieldOfView"), FValue::Number(55.0), ESlotType::Number);
		Vm.DefineField(Persp, TEXT("focalLength"), FValue::Number(500.0), ESlotType::Number);
		Vm.DefineField(Persp, TEXT("projectionCenter"), FValue::Null());
		Vm.DefineMethod(Persp, TEXT("toMatrix3D"), [M3](FVm& V, const FValue&, FArgs) { return FValue::Object(V.Construct(M3)); });
		FClass* Utils3D = Vm.DefineClass(TEXT("flash.geom"), TEXT("Utils3D"), Vm.ObjectClass);
		Vm.DefineStaticMethod(Utils3D, TEXT("projectVector"), [TransformV](FVm& V, const FValue&, FArgs A) { return TransformV(V, Arg(A, 0), Arg(A, 1), true); });

		// ---------------------------------------------------------------- TextFormat, TextLineMetrics
		S.TextFormat = Vm.DefineClass(TEXT("flash.text"), TEXT("TextFormat"), Vm.ObjectClass);
		const TCHAR* FormatFields[] = { TEXT("font"), TEXT("size"), TEXT("color"), TEXT("bold"), TEXT("italic"), TEXT("underline"), TEXT("url"), TEXT("target"),
			TEXT("align"), TEXT("leftMargin"), TEXT("rightMargin"), TEXT("indent"), TEXT("leading") };
		TArray<int32> FormatSlots;
		for (const TCHAR* F : FormatFields) FormatSlots.Add(Vm.DefineField(S.TextFormat, F, FValue::Null()));
		for (const TCHAR* F : { TEXT("blockIndent"), TEXT("bullet"), TEXT("kerning"), TEXT("letterSpacing"), TEXT("tabStops"), TEXT("display") }) Vm.DefineField(S.TextFormat, F, FValue::Null());
		Vm.SetConstructor(S.TextFormat, [FormatSlots](FVm&, const FValue& This, FArgs A)
		{
			if (FObject* O = This.AsObject()) for (int32 i = 0; i < FormatSlots.Num() && i < A.Num(); ++i) O->Slots[FormatSlots[i]] = A[i].IsUndefined() ? FValue::Null() : A[i];
			return FValue();
		});
		NumberClass(Vm, TEXT("flash.text"), TEXT("TextLineMetrics"), { {TEXT("x"), 0}, {TEXT("width"), 0}, {TEXT("height"), 0}, {TEXT("ascent"), 0}, {TEXT("descent"), 0}, {TEXT("leading"), 0} });
		FClass* Font = Vm.DefineClass(TEXT("flash.text"), TEXT("Font"), Vm.ObjectClass);
		Vm.DefineStaticMethod(Font, TEXT("enumerateFonts"), [](FVm& V, const FValue&, FArgs) { return FValue::Object(V.NewArray()); });
		Vm.DefineStaticMethod(Font, TEXT("registerFont"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineClass(TEXT("flash.text"), TEXT("StyleSheet"), Vm.EventDispatcherClass, nullptr, true);

		// ---------------------------------------------------------------- Timer, setTimeout / setInterval
		static const int32 TimerTagValue = 0;
		const void* TimerTag = &TimerTagValue;
		struct FTimerState { double Delay = 1000; int32 RepeatCount = 0; int32 CurrentCount = 0; bool bRunning = false; };
		S.Timer = Vm.DefineClass(TEXT("flash.utils"), TEXT("Timer"), Vm.EventDispatcherClass, [TimerTag](FVm& V, FClass* C) -> FObject*
		{
			FNativeObject* N = V.New<FNativeObject>(C);
			N->State = MakeShared<FTimerState>();
			N->StateTag = TimerTag;
			return N;
		});
		auto TimerOf = [TimerTag](const FValue& T) { return NativeState<FTimerState>(T, TimerTag); };
		Vm.SetConstructor(S.Timer, [TimerOf](FVm& V, const FValue& This, FArgs A)
		{
			if (FTimerState* T = TimerOf(This))
			{
				T->Delay = V.ToNumber(Arg(A, 0));
				T->RepeatCount = A.Num() > 1 ? V.ToInt(A[1]) : 0;
				if (T->Delay < 0 || !FMath::IsFinite(T->Delay)) V.ThrowError(TEXT("RangeError"), TEXT("Error #2066: The Timer delay specified is out of range."), 2066);
			}
			return FValue();
		});
		auto Schedule = [&S](FNativeObject* N, double Delay)
		{
			S.Timers.RemoveAll([N](const FMoviePlayer::FState::FTimerEntry& E) { return E.Timer == N; });
			FMoviePlayer::FState::FTimerEntry E;
			E.Timer = N;
			E.Interval = FMath::Max(Delay, 16.0) / 1000.0;
			E.Due = S.Now + E.Interval;
			E.bRepeat = true;
			S.Timers.Add(MoveTemp(E));
		};
		Vm.DefineMethod(S.Timer, TEXT("start"), [TimerOf, Schedule](FVm&, const FValue& This, FArgs)
		{
			FTimerState* T = TimerOf(This);
			if (T && !T->bRunning) { T->bRunning = true; Schedule(static_cast<FNativeObject*>(This.O), T->Delay); }
			return FValue();
		});
		auto StopTimer = [&S, TimerOf](const FValue& This)
		{
			if (FTimerState* T = TimerOf(This)) T->bRunning = false;
			FObject* O = This.AsObject();
			S.Timers.RemoveAll([O](const FMoviePlayer::FState::FTimerEntry& E) { return E.Timer == O; });
		};
		Vm.DefineMethod(S.Timer, TEXT("stop"), [StopTimer](FVm&, const FValue& This, FArgs) { StopTimer(This); return FValue(); });
		Vm.DefineMethod(S.Timer, TEXT("reset"), [StopTimer, TimerOf](FVm&, const FValue& This, FArgs) { StopTimer(This); if (FTimerState* T = TimerOf(This)) T->CurrentCount = 0; return FValue(); });
		Vm.DefineGetter(S.Timer, TEXT("running"), [TimerOf](FVm&, const FValue& This, FArgs) { FTimerState* T = TimerOf(This); return FValue::Bool(T && T->bRunning); });
		Vm.DefineGetter(S.Timer, TEXT("currentCount"), [TimerOf](FVm&, const FValue& This, FArgs) { FTimerState* T = TimerOf(This); return FValue::Int(T ? T->CurrentCount : 0); });
		Vm.DefineProperty(S.Timer, TEXT("delay"), [TimerOf](FVm&, const FValue& This, FArgs) { FTimerState* T = TimerOf(This); return FValue::Number(T ? T->Delay : 0); },
			[TimerOf, Schedule](FVm& V, const FValue& This, FArgs A)
			{
				if (FTimerState* T = TimerOf(This)) { T->Delay = V.ToNumber(Arg(A, 0)); if (T->bRunning) Schedule(static_cast<FNativeObject*>(This.O), T->Delay); }
				return FValue();
			});
		Vm.DefineProperty(S.Timer, TEXT("repeatCount"), [TimerOf](FVm&, const FValue& This, FArgs) { FTimerState* T = TimerOf(This); return FValue::Int(T ? T->RepeatCount : 0); },
			[TimerOf](FVm& V, const FValue& This, FArgs A) { if (FTimerState* T = TimerOf(This)) T->RepeatCount = V.ToInt(Arg(A, 0)); return FValue(); });
		// The player fires them (FMoviePlayer::Tick): the timer's own state is told through this.
		S.Player.GetVm().Extensions.Add(2, MakeShared<TFunction<void(FNativeObject*)>>([&S, TimerOf](FNativeObject* N)
		{
			FTimerState* T = TimerOf(FValue::Object(N));
			if (!T) return;
			++T->CurrentCount;
			const bool bDone = T->RepeatCount > 0 && T->CurrentCount >= T->RepeatCount;
			if (bDone)
			{
				T->bRunning = false;
				S.Timers.RemoveAll([N](const FMoviePlayer::FState::FTimerEntry& E) { return E.Timer == N; });
			}
			if (FObject* E = S.NewEvent(S.TimerEvent, TEXT("timer"))) S.Dispatch(N, FValue::Object(E));
			if (bDone) if (FObject* E = S.NewEvent(S.TimerEvent, TEXT("timerComplete"))) S.Dispatch(N, FValue::Object(E));
		}));
		auto AddCall = [&S](FVm& V, FArgs A, bool bRepeat)
		{
			FMoviePlayer::FState::FTimerEntry E;
			E.Function = Arg(A, 0);
			E.Interval = FMath::Max(V.ToNumber(Arg(A, 1)), bRepeat ? 16.0 : 0.0) / 1000.0;
			E.Due = S.Now + E.Interval;
			E.bRepeat = bRepeat;
			E.Id = S.NextTimerId++;
			for (int32 i = 2; i < A.Num(); ++i) E.Args.Add(A[i]);
			S.Timers.Add(MoveTemp(E));
			return FValue::Int(S.NextTimerId - 1);
		};
		Vm.DefineFunction(TEXT("flash.utils"), TEXT("setTimeout"), [AddCall](FVm& V, const FValue&, FArgs A) { return AddCall(V, A, false); });
		Vm.DefineFunction(TEXT("flash.utils"), TEXT("setInterval"), [AddCall](FVm& V, const FValue&, FArgs A) { return AddCall(V, A, true); });
		auto Clear = [&S](FVm& V, const FValue&, FArgs A)
		{
			const int32 Id = V.ToInt(Arg(A, 0));
			S.Timers.RemoveAll([Id](const FMoviePlayer::FState::FTimerEntry& E) { return !E.Timer && E.Id == Id; });
			return FValue();
		};
		Vm.DefineFunction(TEXT("flash.utils"), TEXT("clearTimeout"), Clear);
		Vm.DefineFunction(TEXT("flash.utils"), TEXT("clearInterval"), Clear);
		FClass* ByteArray = Vm.DefineClass(TEXT("flash.utils"), TEXT("ByteArray"), Vm.ObjectClass, nullptr, true);
		Vm.DefineField(ByteArray, TEXT("length"), FValue::Int(0), ESlotType::UInt);
		Vm.DefineField(ByteArray, TEXT("position"), FValue::Int(0), ESlotType::UInt);
		Vm.DefineClass(TEXT("flash.utils"), TEXT("Proxy"), Vm.ObjectClass, nullptr, true);
		Vm.DefineClass(TEXT("flash.utils"), TEXT("IDataInput"), nullptr)->bInterface = true;
		Vm.DefineClass(TEXT("flash.utils"), TEXT("IDataOutput"), nullptr)->bInterface = true;

		// ---------------------------------------------------------------- URLRequest, URLLoader
		FClass* Request = Vm.DefineClass(TEXT("flash.net"), TEXT("URLRequest"), Vm.ObjectClass);
		const int32 UrlSlot = Vm.DefineField(Request, TEXT("url"), FValue::Null());
		Vm.DefineField(Request, TEXT("method"), FValue::String(TEXT("GET")));
		Vm.DefineField(Request, TEXT("data"), FValue::Null());
		Vm.DefineField(Request, TEXT("contentType"), FValue::Null());
		Vm.DefineField(Request, TEXT("requestHeaders"), FValue::Null());
		Vm.SetConstructor(Request, [UrlSlot](FVm& V, const FValue& This, FArgs A)
		{
			if (FObject* O = This.AsObject(); O && !Arg(A, 0).IsNullish()) O->Slots[UrlSlot] = FValue::String(V.ToString(A[0]));
			return FValue();
		});
		Vm.DefineClass(TEXT("flash.net"), TEXT("URLVariables"), Vm.ObjectClass, nullptr, true);
		FClass* Format = Vm.DefineClass(TEXT("flash.net"), TEXT("URLLoaderDataFormat"), Vm.ObjectClass);
		Vm.DefineStaticConst(Format, TEXT("BINARY"), FValue::String(TEXT("binary")));
		Vm.DefineStaticConst(Format, TEXT("TEXT"), FValue::String(TEXT("text")));
		Vm.DefineStaticConst(Format, TEXT("VARIABLES"), FValue::String(TEXT("variables")));
		FClass* Method = Vm.DefineClass(TEXT("flash.net"), TEXT("URLRequestMethod"), Vm.ObjectClass);
		Vm.DefineStaticConst(Method, TEXT("GET"), FValue::String(TEXT("GET")));
		Vm.DefineStaticConst(Method, TEXT("POST"), FValue::String(TEXT("POST")));
		FClass* Loader = Vm.DefineClass(TEXT("flash.net"), TEXT("URLLoader"), Vm.EventDispatcherClass, [](FVm& V, FClass* C) -> FObject* { return V.New<FNativeObject>(C); }, true);
		const int32 DataSlot = Vm.DefineField(Loader, TEXT("data"), FValue());
		Vm.DefineField(Loader, TEXT("dataFormat"), FValue::String(TEXT("text")));
		const int32 LoadedSlot = Vm.DefineField(Loader, TEXT("bytesLoaded"), FValue::Int(0), ESlotType::UInt);
		const int32 TotalSlot = Vm.DefineField(Loader, TEXT("bytesTotal"), FValue::Int(0), ESlotType::UInt);
		auto Load = [&S, DataSlot, LoadedSlot, TotalSlot](FVm& V, const FValue& This, FArgs A)
		{
			const FValue Req = Arg(A, 0);
			if (Req.IsNullish()) return FValue();
			const FString Url = Req.IsString() ? Req.S : V.ToString(V.Get(Req, TEXT("url")));
			S.DeferredRefs.Add(This);
			S.Deferred.Add([&S, This, Url, DataSlot, LoadedSlot, TotalSlot]()
			{
				FVm& Vm = S.Vm();
				FObject* O = This.AsObject();
				if (!O) return;
				FString Path = Url;
				Path.ReplaceInline(TEXT("\\"), TEXT("/"));
				if (Path.StartsWith(TEXT("file:///"))) Path.RightChopInline(8);
				TArray<uint8> Bytes;
				bool bFound = false;
				if (S.Callbacks().ReadFile)
				{
					// Relative to the movie (Interface/...), then as given.
					const FString Base = FPaths::GetPath(S.Player.GetMovie()->Path);
					FString Rel = Path;
					while (Rel.StartsWith(TEXT("./"))) Rel.RightChopInline(2);
					FString Joined = Base.IsEmpty() ? Rel : Base / Rel;
					FPaths::CollapseRelativeDirectories(Joined);
					bFound = S.Callbacks().ReadFile(Joined, Bytes) || S.Callbacks().ReadFile(Rel, Bytes);
				}
				if (!bFound)
				{
					if (FObject* E = S.NewEvent(S.IOErrorEvent, TEXT("ioError")))
					{
						Vm.Set(FValue::Object(E), TEXT("text"), FValue::String(FString::Printf(TEXT("Error #2032: Stream Error. URL: %s"), *Url)));
						S.Dispatch(O, FValue::Object(E));
					}
					return;
				}
				// Text (UTF-8, byte order mark dropped).
				int32 Skip = Bytes.Num() >= 3 && Bytes[0] == 0xEF && Bytes[1] == 0xBB && Bytes[2] == 0xBF ? 3 : 0;
				FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + Skip), Bytes.Num() - Skip);
				O->Slots[DataSlot] = FValue::String(FString(Text.Length(), Text.Get()));
				O->Slots[LoadedSlot] = FValue::Int(Bytes.Num());
				O->Slots[TotalSlot] = FValue::Int(Bytes.Num());
				S.DispatchSimple(O, TEXT("open"));
				S.DispatchSimple(O, TEXT("complete"));
			});
			return FValue();
		};
		Vm.SetConstructor(Loader, [Load](FVm& V, const FValue& This, FArgs A) { if (!Arg(A, 0).IsNullish()) Load(V, This, A); return FValue(); });
		Vm.DefineMethod(Loader, TEXT("load"), Load);
		Vm.DefineMethod(Loader, TEXT("close"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		FClass* SharedObject = Vm.DefineClass(TEXT("flash.net"), TEXT("SharedObject"), Vm.EventDispatcherClass, nullptr, true);
		Vm.DefineStaticMethod(SharedObject, TEXT("getLocal"), [SharedObject](FVm& V, const FValue&, FArgs)
		{
			FObject* O = V.Construct(SharedObject);
			if (O) V.Set(FValue::Object(O), TEXT("data"), FValue::Object(V.NewObject()));
			return FValue::Object(O);
		});
		Vm.DefineMethod(SharedObject, TEXT("flush"), [](FVm&, const FValue&, FArgs) { return FValue::String(TEXT("flushed")); });
		Vm.DefineMethod(SharedObject, TEXT("clear"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineFunction(TEXT("flash.net"), TEXT("navigateToURL"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineFunction(TEXT("flash.net"), TEXT("sendToURL"), [](FVm&, const FValue&, FArgs) { return FValue(); });

		// ---------------------------------------------------------------- flash.system
		FClass* Domain = Vm.DefineClass(TEXT("flash.system"), TEXT("ApplicationDomain"), Vm.ObjectClass);
		Vm.DefineStaticProperty(Domain, TEXT("currentDomain"), [Domain](FVm& V, const FValue&, FArgs) { return FValue::Object(V.Construct(Domain)); });
		Vm.DefineMethod(Domain, TEXT("getDefinition"), [](FVm& V, const FValue&, FArgs A)
		{
			FValue Out;
			const FString Name = V.ToString(Arg(A, 0));
			if (!V.FindGlobal(Name, Out)) V.ThrowError(TEXT("ReferenceError"), FString::Printf(TEXT("Error #1065: Variable %s is not defined."), *Name), 1065);
			return Out;
		});
		Vm.DefineMethod(Domain, TEXT("hasDefinition"), [](FVm& V, const FValue&, FArgs A)
		{
			FValue Out;
			const bool bHas = V.FindGlobal(V.ToString(Arg(A, 0)), Out);
			V.TakeError();
			return FValue::Bool(bHas);
		});
		Vm.DefineGetter(Domain, TEXT("parentDomain"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		FClass* Context = Vm.DefineClass(TEXT("flash.system"), TEXT("LoaderContext"), Vm.ObjectClass, nullptr, true);
		(void)Context;
		FClass* Caps = Vm.DefineClass(TEXT("flash.system"), TEXT("Capabilities"), Vm.ObjectClass);
		for (const TPair<const TCHAR*, FValue>& P : TArray<TPair<const TCHAR*, FValue>>{
			{ TEXT("version"), FValue::String(TEXT("WIN 10,1,0,0")) }, { TEXT("os"), FValue::String(TEXT("Windows")) }, { TEXT("playerType"), FValue::String(TEXT("StandAlone")) },
			{ TEXT("language"), FValue::String(TEXT("en")) }, { TEXT("manufacturer"), FValue::String(TEXT("Scaleform")) }, { TEXT("isDebugger"), FValue::Bool(false) },
			{ TEXT("hasIME"), FValue::Bool(true) }, { TEXT("screenResolutionX"), FValue::Int(1920) }, { TEXT("screenResolutionY"), FValue::Int(1080) },
			{ TEXT("screenDPI"), FValue::Int(96) }, { TEXT("pixelAspectRatio"), FValue::Int(1) }, { TEXT("cpuArchitecture"), FValue::String(TEXT("x86")) },
			{ TEXT("supports64BitProcesses"), FValue::Bool(true) }, { TEXT("touchscreenType"), FValue::String(TEXT("none")) } })
		{
			Vm.DefineStaticConst(Caps, P.Key, P.Value);
		}
		FClass* Ime = Vm.DefineClass(TEXT("flash.system"), TEXT("IME"), Vm.EventDispatcherClass);
		Vm.DefineStaticProperty(Ime, TEXT("enabled"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticProperty(Ime, TEXT("conversionMode"), [](FVm&, const FValue&, FArgs) { return FValue::String(TEXT("ALPHANUMERIC_HALF")); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(Ime, TEXT("setCompositionString"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(Ime, TEXT("doConversion"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		FClass* ImeMode = Vm.DefineClass(TEXT("flash.system"), TEXT("IMEConversionMode"), Vm.ObjectClass);
		for (const TCHAR* Mode : { TEXT("ALPHANUMERIC_FULL"), TEXT("ALPHANUMERIC_HALF"), TEXT("CHINESE"), TEXT("JAPANESE_HIRAGANA"), TEXT("JAPANESE_KATAKANA_FULL"),
			TEXT("JAPANESE_KATAKANA_HALF"), TEXT("KOREAN"), TEXT("UNKNOWN") })
		{
			Vm.DefineStaticConst(ImeMode, Mode, FValue::String(Mode));
		}
		FClass* System = Vm.DefineClass(TEXT("flash.system"), TEXT("System"), Vm.ObjectClass);
		Vm.DefineStaticProperty(System, TEXT("totalMemory"), [](FVm& V, const FValue&, FArgs) { return FValue::Int(V.NumObjects() * 64); });
		Vm.DefineStaticProperty(System, TEXT("useCodePage"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(System, TEXT("gc"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(System, TEXT("setClipboard"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		FClass* Security = Vm.DefineClass(TEXT("flash.system"), TEXT("Security"), Vm.ObjectClass);
		Vm.DefineStaticMethod(Security, TEXT("allowDomain"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(Security, TEXT("allowInsecureDomain"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineFunction(TEXT("flash.system"), TEXT("fscommand"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		FClass* External = Vm.DefineClass(TEXT("flash.external"), TEXT("ExternalInterface"), Vm.ObjectClass);
		Vm.DefineStaticConst(External, TEXT("available"), FValue::Bool(false));
		Vm.DefineStaticMethod(External, TEXT("call"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		Vm.DefineStaticMethod(External, TEXT("addCallback"), [](FVm&, const FValue&, FArgs) { return FValue(); });

		// ---------------------------------------------------------------- flash.ui
		FClass* Keyboard = Vm.DefineClass(TEXT("flash.ui"), TEXT("Keyboard"), Vm.ObjectClass);
		for (int32 C = 'A'; C <= 'Z'; ++C) Vm.DefineStaticConst(Keyboard, FString::Chr(TCHAR(C)), FValue::Int(C));
		for (int32 D = 0; D <= 9; ++D)
		{
			Vm.DefineStaticConst(Keyboard, FString::Printf(TEXT("NUMBER_%d"), D), FValue::Int('0' + D));
			Vm.DefineStaticConst(Keyboard, FString::Printf(TEXT("NUMPAD_%d"), D), FValue::Int(96 + D));
		}
		for (int32 F = 1; F <= 15; ++F) Vm.DefineStaticConst(Keyboard, FString::Printf(TEXT("F%d"), F), FValue::Int(111 + F));
		for (const TPair<const TCHAR*, int32>& K : TArray<TPair<const TCHAR*, int32>>{ {TEXT("BACKSPACE"), 8}, {TEXT("TAB"), 9}, {TEXT("ENTER"), 13},
			{TEXT("COMMAND"), 15}, {TEXT("SHIFT"), 16}, {TEXT("CONTROL"), 17}, {TEXT("ALTERNATE"), 18}, {TEXT("CAPS_LOCK"), 20}, {TEXT("NUMPAD"), 21},
			{TEXT("ESCAPE"), 27}, {TEXT("SPACE"), 32}, {TEXT("PAGE_UP"), 33}, {TEXT("PAGE_DOWN"), 34}, {TEXT("END"), 35}, {TEXT("HOME"), 36},
			{TEXT("LEFT"), 37}, {TEXT("UP"), 38}, {TEXT("RIGHT"), 39}, {TEXT("DOWN"), 40}, {TEXT("INSERT"), 45}, {TEXT("DELETE"), 46},
			{TEXT("NUMPAD_MULTIPLY"), 106}, {TEXT("NUMPAD_ADD"), 107}, {TEXT("NUMPAD_ENTER"), 108}, {TEXT("NUMPAD_SUBTRACT"), 109},
			{TEXT("NUMPAD_DECIMAL"), 110}, {TEXT("NUMPAD_DIVIDE"), 111}, {TEXT("SEMICOLON"), 186}, {TEXT("EQUAL"), 187}, {TEXT("COMMA"), 188},
			{TEXT("MINUS"), 189}, {TEXT("PERIOD"), 190}, {TEXT("SLASH"), 191}, {TEXT("BACKQUOTE"), 192}, {TEXT("LEFTBRACKET"), 219},
			{TEXT("BACKSLASH"), 220}, {TEXT("RIGHTBRACKET"), 221}, {TEXT("QUOTE"), 222} })
		{
			Vm.DefineStaticConst(Keyboard, K.Key, FValue::Int(K.Value));
		}
		Vm.DefineStaticProperty(Keyboard, TEXT("capsLock"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });
		Vm.DefineStaticProperty(Keyboard, TEXT("numLock"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });
		Vm.DefineStaticMethod(Keyboard, TEXT("isAccessible"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });
		FClass* KeyLocation = Vm.DefineClass(TEXT("flash.ui"), TEXT("KeyLocation"), Vm.ObjectClass);
		Vm.DefineStaticConst(KeyLocation, TEXT("STANDARD"), FValue::Int(0));
		Vm.DefineStaticConst(KeyLocation, TEXT("LEFT"), FValue::Int(1));
		Vm.DefineStaticConst(KeyLocation, TEXT("RIGHT"), FValue::Int(2));
		Vm.DefineStaticConst(KeyLocation, TEXT("NUM_PAD"), FValue::Int(3));
		FClass* Mouse = Vm.DefineClass(TEXT("flash.ui"), TEXT("Mouse"), Vm.ObjectClass);
		Vm.DefineStaticMethod(Mouse, TEXT("hide"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(Mouse, TEXT("show"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticProperty(Mouse, TEXT("cursor"), [](FVm&, const FValue&, FArgs) { return FValue::String(TEXT("auto")); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		FClass* Multitouch = Vm.DefineClass(TEXT("flash.ui"), TEXT("Multitouch"), Vm.ObjectClass);
		Vm.DefineStaticProperty(Multitouch, TEXT("inputMode"), [](FVm&, const FValue&, FArgs) { return FValue::String(TEXT("none")); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineClass(TEXT("flash.ui"), TEXT("ContextMenu"), Vm.EventDispatcherClass, nullptr, true);

		// ---------------------------------------------------------------- flash.filters (kept; shadows and glows the timeline set are drawn)
		for (const TCHAR* Name : { TEXT("BitmapFilter"), TEXT("DropShadowFilter"), TEXT("GlowFilter"), TEXT("BlurFilter"), TEXT("BevelFilter"),
			TEXT("ColorMatrixFilter"), TEXT("GradientGlowFilter"), TEXT("GradientBevelFilter"), TEXT("ConvolutionFilter") })
		{
			FClass* F = Vm.DefineClass(TEXT("flash.filters"), Name, Vm.ObjectClass, nullptr, true);
			Vm.DefineMethod(F, TEXT("clone"), [](FVm& V, const FValue& This, FArgs)
			{
				FObject* O = This.AsObject();
				FObject* C = O && O->Class ? V.Construct(O->Class) : nullptr;
				if (C && O) { C->Slots = O->Slots; C->Dynamic = O->Dynamic; C->DynamicIndex = O->DynamicIndex; }
				return FValue::Object(C);
			});
		}
		FClass* Quality = Vm.DefineClass(TEXT("flash.filters"), TEXT("BitmapFilterQuality"), Vm.ObjectClass);
		Vm.DefineStaticConst(Quality, TEXT("LOW"), FValue::Int(1));
		Vm.DefineStaticConst(Quality, TEXT("MEDIUM"), FValue::Int(2));
		Vm.DefineStaticConst(Quality, TEXT("HIGH"), FValue::Int(3));
		FClass* FilterType = Vm.DefineClass(TEXT("flash.filters"), TEXT("BitmapFilterType"), Vm.ObjectClass);
		Vm.DefineStaticConst(FilterType, TEXT("FULL"), FValue::String(TEXT("full")));
		Vm.DefineStaticConst(FilterType, TEXT("INNER"), FValue::String(TEXT("inner")));
		Vm.DefineStaticConst(FilterType, TEXT("OUTER"), FValue::String(TEXT("outer")));

		// ---------------------------------------------------------------- flash.media (silent)
		FClass* SoundTransform = Vm.DefineClass(TEXT("flash.media"), TEXT("SoundTransform"), Vm.ObjectClass, nullptr, true);
		Vm.DefineField(SoundTransform, TEXT("volume"), FValue::Number(1.0), ESlotType::Number);
		Vm.DefineField(SoundTransform, TEXT("pan"), FValue::Number(0.0), ESlotType::Number);
		FClass* Sound = Vm.DefineClass(TEXT("flash.media"), TEXT("Sound"), Vm.EventDispatcherClass, nullptr, true);
		Vm.DefineMethod(Sound, TEXT("play"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		Vm.DefineMethod(Sound, TEXT("load"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineClass(TEXT("flash.media"), TEXT("SoundChannel"), Vm.EventDispatcherClass, nullptr, true);
		FClass* Mixer = Vm.DefineClass(TEXT("flash.media"), TEXT("SoundMixer"), Vm.ObjectClass);
		Vm.DefineStaticMethod(Mixer, TEXT("stopAll"), [](FVm&, const FValue&, FArgs) { return FValue(); });

		// ---------------------------------------------------------------- scaleform.gfx
		FClass* Ext = Vm.DefineClass(TEXT("scaleform.gfx"), TEXT("Extensions"), Vm.ObjectClass);
		for (const TCHAR* Name : { TEXT("enabled"), TEXT("noInvisibleAdvance") })
		{
			const int32 Atom = Vm.Atom(Name);
			Vm.DefineStaticProperty(Ext, Name, [Atom, Ext](FVm&, const FValue&, FArgs) { const FValue* V = Ext->FindDynamic(Atom); return V ? *V : FValue::Bool(false); },
				[Atom, Ext](FVm&, const FValue&, FArgs A) { Ext->SetDynamic(Atom, FValue::Bool(FVm::ToBoolean(Arg(A, 0)))); return FValue(); });
		}
		Vm.DefineStaticConst(Ext, TEXT("isScaleform"), FValue::Bool(true));
		Vm.DefineStaticConst(Ext, TEXT("isGFxPlayer"), FValue::Bool(false));
		Vm.DefineStaticConst(Ext, TEXT("EDGEAA_INHERIT"), FValue::Int(0));
		Vm.DefineStaticConst(Ext, TEXT("EDGEAA_ON"), FValue::Int(1));
		Vm.DefineStaticConst(Ext, TEXT("EDGEAA_OFF"), FValue::Int(2));
		Vm.DefineStaticConst(Ext, TEXT("EDGEAA_DISABLE"), FValue::Int(3));
		Vm.DefineStaticProperty(Ext, TEXT("visibleRect"), [](FVm& V, const FValue&, FArgs) { return NewRectangle(V, FBox2f(FVector2f::ZeroVector, FVector2f(1920.f, 1080.f))); });
		Vm.DefineStaticMethod(Ext, TEXT("getTopMostEntity"), [&S](FVm&, const FValue&, FArgs A) { return FValue::Object(S.HitTest(S.Player.GetMousePosition())); });
		Vm.DefineStaticMethod(Ext, TEXT("getMouseTopMostEntity"), [&S](FVm&, const FValue&, FArgs) { return FValue::Object(S.HitTest(S.Player.GetMousePosition())); });
		for (const TCHAR* Name : { TEXT("setEdgeAAMode"), TEXT("setIMEEnabled"), TEXT("setMouseCursorType") })
		{
			Vm.DefineStaticMethod(Ext, Name, [](FVm&, const FValue&, FArgs) { return FValue(); });
		}
		Vm.DefineStaticMethod(Ext, TEXT("getEdgeAAMode"), [](FVm&, const FValue&, FArgs) { return FValue::Int(0); });
		FClass* TextEx = Vm.DefineClass(TEXT("scaleform.gfx"), TEXT("TextFieldEx"), S.InteractiveObject ? Vm.ObjectClass : Vm.ObjectClass);
		Vm.DefineStaticMethod(TextEx, TEXT("setTextAutoSize"), [&S](FVm& V, const FValue&, FArgs A)
		{
			if (FDisplay* D = AsDisplay(Arg(A, 0)); D && D->Node && D->Node->IsText())
			{
				const FString Mode = V.ToString(Arg(A, 1));
				D->Node->SetAutoSize(Mode != TEXT("none"));
			}
			return FValue();
		});
		Vm.DefineStaticMethod(TextEx, TEXT("appendHtml"), [](FVm& V, const FValue&, FArgs A)
		{
			if (FDisplay* D = AsDisplay(Arg(A, 0)); D && D->Node) D->Node->SetText(D->Node->GetText() + V.ToString(Arg(A, 1)), true);
			return FValue();
		});
		for (const TCHAR* Name : { TEXT("setVerticalAlign"), TEXT("setVerticalAutoSize"), TEXT("setNoTranslate"), TEXT("setIMEEnabled"), TEXT("setImageSubstitutions"),
			TEXT("updateImageSubstitution"), TEXT("setSelectionTextColor"), TEXT("setInactiveSelectionTextColor") })
		{
			Vm.DefineStaticMethod(TextEx, Name, [](FVm&, const FValue&, FArgs) { return FValue(); });
		}
		Vm.DefineStaticMethod(TextEx, TEXT("getNoTranslate"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });
		Vm.DefineStaticMethod(TextEx, TEXT("getTextAutoSize"), [](FVm&, const FValue&, FArgs) { return FValue::String(TEXT("none")); });
		Vm.DefineStaticMethod(TextEx, TEXT("getVerticalAlign"), [](FVm&, const FValue&, FArgs) { return FValue::String(TEXT("none")); });
		for (const TPair<const TCHAR*, const TCHAR*>& P : TArray<TPair<const TCHAR*, const TCHAR*>>{ {TEXT("VALIGN_NONE"), TEXT("none")}, {TEXT("VALIGN_TOP"), TEXT("top")},
			{TEXT("VALIGN_CENTER"), TEXT("center")}, {TEXT("VALIGN_BOTTOM"), TEXT("bottom")}, {TEXT("TEXTAUTOSZ_NONE"), TEXT("none")}, {TEXT("TEXTAUTOSZ_SHRINK"), TEXT("shrink")},
			{TEXT("TEXTAUTOSZ_FIT"), TEXT("fit")} })
		{
			Vm.DefineStaticConst(TextEx, P.Key, FValue::String(P.Value));
		}
		FClass* DisplayEx = Vm.DefineClass(TEXT("scaleform.gfx"), TEXT("DisplayObjectEx"), Vm.ObjectClass);
		for (const TCHAR* Name : { TEXT("disableBatching"), TEXT("setRendererString"), TEXT("setRendererFloat"), TEXT("setRendererMatrix") })
		{
			Vm.DefineStaticMethod(DisplayEx, Name, [](FVm&, const FValue&, FArgs) { return FValue(); });
		}
		Vm.DefineStaticMethod(DisplayEx, TEXT("isBatchingDisabled"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });
		FClass* InteractiveEx = Vm.DefineClass(TEXT("scaleform.gfx"), TEXT("InteractiveObjectEx"), DisplayEx);
		Vm.DefineStaticMethod(InteractiveEx, TEXT("setHitTestDisable"), [](FVm&, const FValue&, FArgs A)
		{
			if (FDisplay* D = AsDisplay(Arg(A, 0))) D->bMouseEnabled = !FVm::ToBoolean(Arg(A, 1));
			return FValue();
		});
		Vm.DefineStaticMethod(InteractiveEx, TEXT("getHitTestDisable"), [](FVm&, const FValue&, FArgs A) { FDisplay* D = AsDisplay(Arg(A, 0)); return FValue::Bool(D && !D->bMouseEnabled); });
		for (const TCHAR* Name : { TEXT("setTopmostLevel"), TEXT("setFocusGroupMask") })
		{
			Vm.DefineStaticMethod(InteractiveEx, Name, [](FVm&, const FValue&, FArgs) { return FValue(); });
		}
		Vm.DefineStaticMethod(InteractiveEx, TEXT("getTopmostLevel"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });
		FClass* FocusManager = Vm.DefineClass(TEXT("scaleform.gfx"), TEXT("FocusManager"), Vm.ObjectClass);
		Vm.DefineStaticProperty(FocusManager, TEXT("alwaysEnableArrowKeys"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticProperty(FocusManager, TEXT("disableFocusKeys"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(FocusManager, TEXT("getFocus"), [&S](FVm&, const FValue&, FArgs) { return FValue::Object(S.Focus); });
		Vm.DefineStaticMethod(FocusManager, TEXT("setFocus"), [&S](FVm& V, const FValue&, FArgs A) { V.Set(FValue::Object(S.Stage), TEXT("focus"), Arg(A, 0)); return FValue(); });
		Vm.DefineStaticMethod(FocusManager, TEXT("moveFocus"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		Vm.DefineStaticMethod(FocusManager, TEXT("findFocus"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		Vm.DefineStaticMethod(FocusManager, TEXT("setModalClip"), [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticMethod(FocusManager, TEXT("getModalClip"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		Vm.DefineStaticProperty(FocusManager, TEXT("numFocusGroups"), [](FVm&, const FValue&, FArgs) { return FValue::Int(1); });
		FClass* GamePad = Vm.DefineClass(TEXT("scaleform.gfx"), TEXT("GamePad"), Vm.ObjectClass);
		for (const TPair<const TCHAR*, int32>& K : TArray<TPair<const TCHAR*, int32>>{ {TEXT("PAD_NONE"), 0}, {TEXT("PAD_BACK"), 0x8008}, {TEXT("PAD_START"), 0x8009},
			{TEXT("PAD_A"), 0x800A}, {TEXT("PAD_B"), 0x800B}, {TEXT("PAD_X"), 0x800C}, {TEXT("PAD_Y"), 0x800D}, {TEXT("PAD_R1"), 0x800E}, {TEXT("PAD_L1"), 0x800F},
			{TEXT("PAD_R2"), 0x8010}, {TEXT("PAD_L2"), 0x8011}, {TEXT("PAD_UP"), 0x8012}, {TEXT("PAD_DOWN"), 0x8013}, {TEXT("PAD_RIGHT"), 0x8014}, {TEXT("PAD_LEFT"), 0x8015} })
		{
			Vm.DefineStaticConst(GamePad, K.Key, FValue::Int(K.Value));
		}
		Vm.DefineStaticMethod(GamePad, TEXT("supportsAnalogEvents"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(false); });

		// ---------------------------------------------------------------- XML (not yet parsed: objects that read empty)
		FClass* Xml = Vm.DefineClass(TEXT(""), TEXT("XML"), Vm.ObjectClass, nullptr, true);
		const int32 XmlText = Vm.DefineField(Xml, TEXT("$text"), FValue::String(FString()), ESlotType::String);
		Vm.SetConstructor(Xml, [XmlText](FVm& V, const FValue& This, FArgs A) { if (FObject* O = This.AsObject()) O->Slots[XmlText] = FValue::String(V.ToString(Arg(A, 0))); return FValue(); });
		Vm.DefineMethod(Xml, TEXT("toString"), [XmlText](FVm&, const FValue& This, FArgs) { FObject* O = This.AsObject(); return O ? O->Slots[XmlText] : FValue::String(FString()); });
		Vm.DefineMethod(Xml, TEXT("toXMLString"), [XmlText](FVm&, const FValue& This, FArgs) { FObject* O = This.AsObject(); return O ? O->Slots[XmlText] : FValue::String(FString()); });
		for (const TCHAR* Name : { TEXT("children"), TEXT("elements"), TEXT("attributes"), TEXT("child"), TEXT("attribute"), TEXT("descendants") })
		{
			Vm.DefineMethod(Xml, Name, [](FVm& V, const FValue&, FArgs) { return FValue::Object(V.NewArray()); });
		}
		Vm.DefineMethod(Xml, TEXT("length"), [](FVm&, const FValue&, FArgs) { return FValue::Int(1); });
		Vm.DefineMethod(Xml, TEXT("name"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		Vm.DefineMethod(Xml, TEXT("localName"), [](FVm&, const FValue&, FArgs) { return FValue::Null(); });
		Vm.DefineStaticProperty(Xml, TEXT("ignoreWhitespace"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(true); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticProperty(Xml, TEXT("ignoreComments"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(true); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		Vm.DefineStaticProperty(Xml, TEXT("prettyPrinting"), [](FVm&, const FValue&, FArgs) { return FValue::Bool(true); }, [](FVm&, const FValue&, FArgs) { return FValue(); });
		FClass* XmlList = Vm.DefineClass(TEXT(""), TEXT("XMLList"), Vm.ObjectClass, nullptr, true);
		Vm.DefineMethod(XmlList, TEXT("length"), [](FVm&, const FValue&, FArgs) { return FValue::Int(0); });
		Vm.DefineMethod(XmlList, TEXT("toString"), [](FVm&, const FValue&, FArgs) { return FValue::String(FString()); });
		Vm.DefineClass(TEXT("flash.xml"), TEXT("XMLDocument"), Vm.ObjectClass, nullptr, true);
	}

	void DefineFlashClasses(FVm& Vm)
	{
		FMoviePlayer::FState& S = StateOf(Vm);
		DefineEventClasses(Vm, S);
		DefineDisplayClasses(Vm, S);
		DefineOtherFlashClasses(Vm, S);
	}
}
