// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEUI/As3Player.h"
#include "CEUI/SwfInstance.h"
#include "CEUI/SwfMovie.h"
#include "CEUI/SwfRaster.h"
#include "Misc/AutomationTest.h"

namespace SwfTests
{
	/** Writes SWF bit fields (most significant bit first) and bytes. */
	struct FBits
	{
		TArray<uint8> Bytes;
		int32 Bit = 0;

		void U(uint32 Value, int32 Count)
		{
			for (int32 i = Count - 1; i >= 0; --i)
			{
				if (Bit == 0) Bytes.Add(0);
				if ((Value >> i) & 1) Bytes.Last() |= uint8(0x80 >> Bit);
				Bit = (Bit + 1) & 7;
			}
		}
		void S(int32 Value, int32 Count) { U(uint32(Value) & ((1u << Count) - 1), Count); }
		void Align() { Bit = 0; }
		void U8(uint8 V) { Align(); Bytes.Add(V); }
		void U16(uint16 V) { U8(uint8(V)); U8(uint8(V >> 8)); }
		void U32(uint32 V) { U16(uint16(V)); U16(uint16(V >> 16)); }
		void Str(const char* Text) { Align(); while (*Text) Bytes.Add(uint8(*Text++)); Bytes.Add(0); }
		void Append(const TArray<uint8>& More) { Align(); Bytes.Append(More); }
		/** Twips; 16 signed bits is plenty for these tests. */
		void Rect(int32 X0, int32 X1, int32 Y0, int32 Y1) { Align(); U(16, 5); S(X0, 16); S(X1, 16); S(Y0, 16); S(Y1, 16); Align(); }
		void Translate(int32 TX, int32 TY) { Align(); U(0, 1); U(0, 1); U(16, 5); S(TX, 16); S(TY, 16); Align(); }
	};

	void Tag(FBits& Out, uint16 Code, const TArray<uint8>& Body)
	{
		Out.Align();
		if (Body.Num() < 63)
		{
			Out.U16(uint16((Code << 6) | Body.Num()));
		}
		else
		{
			Out.U16(uint16((Code << 6) | 0x3f));
			Out.U32(Body.Num());
		}
		Out.Append(Body);
	}

	/** A 20 px square (400 twips) filled with Color, as DefineShape. */
	TArray<uint8> Square(uint16 Id, FColor Color)
	{
		FBits B;
		B.U16(Id);
		B.Rect(0, 400, 0, 400);
		B.U8(1);               // one fill style
		B.U8(0x00);            // solid
		B.U8(Color.R); B.U8(Color.G); B.U8(Color.B);
		B.U8(0);               // no line styles
		B.U(1, 4); B.U(0, 4);  // fill bits, line bits
		// Move to (0,0) with fill 1.
		B.U(0, 1); B.U(0, 1); B.U(0, 1); B.U(1, 1); B.U(0, 1); B.U(1, 1);
		B.U(1, 5); B.S(0, 1); B.S(0, 1);
		B.U(1, 1);
		// Four straight edges (general lines, 11-bit deltas).
		const int32 Edges[4][2] = { { 400, 0 }, { 0, 400 }, { -400, 0 }, { 0, -400 } };
		for (const auto& E : Edges)
		{
			B.U(1, 1); B.U(1, 1); B.U(9, 4); B.U(1, 1);
			B.S(E[0], 11); B.S(E[1], 11);
		}
		B.U(0, 6); // end
		B.Align();
		return B.Bytes;
	}

	TArray<uint8> Place(uint16 Depth, uint16 Character, int32 TX, int32 TY, const char* Name = nullptr, bool bMove = false)
	{
		FBits B;
		B.U8(uint8((Name ? 0x20 : 0) | 0x04 | (Character ? 0x02 : 0) | (bMove ? 0x01 : 0)));
		B.U16(Depth);
		if (Character) B.U16(Character);
		B.Translate(TX, TY);
		if (Name) B.Str(Name);
		return B.Bytes;
	}

	TArray<uint8> Label(const char* Name) { FBits B; B.Str(Name); return B.Bytes; }

	/**
	 * A movie: a red square (shape 1) in a two-frame sprite (2, "BoxClass") labelled "first" and "second" (moved 10 px
	 * right on the second), placed on the stage as box_mc at (100, 50).
	 */
	TArray<uint8> TestMovie()
	{
		FBits Body;
		Tag(Body, 2, Square(1, FColor(255, 0, 0)));
		{
			FBits Sprite;
			Sprite.U16(2);
			Sprite.U16(2);
			Tag(Sprite, 26, Place(1, 1, 0, 0));
			Tag(Sprite, 43, Label("first"));
			Tag(Sprite, 1, {});
			Tag(Sprite, 26, Place(1, 0, 200, 0, nullptr, true));
			Tag(Sprite, 43, Label("second"));
			Tag(Sprite, 1, {});
			Tag(Sprite, 0, {});
			Tag(Body, 39, Sprite.Bytes);
		}
		{
			FBits Classes;
			Classes.U16(1);
			Classes.U16(2);
			Classes.Str("BoxClass");
			Tag(Body, 76, Classes.Bytes);
		}
		Tag(Body, 26, Place(1, 2, 2000, 1000, "box_mc"));
		Tag(Body, 1, {});
		Tag(Body, 0, {});

		FBits Header;
		Header.Rect(0, 640 * 20, 0, 480 * 20);
		Header.U16(24 << 8);
		Header.U16(1);
		FBits Out;
		Out.U8('F'); Out.U8('W'); Out.U8('S'); Out.U8(10);
		Out.U32(8 + Header.Bytes.Num() + Body.Bytes.Num());
		Out.Append(Header.Bytes);
		Out.Append(Body.Bytes);
		return Out.Bytes;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwfMovieTest, "CommonwealthEngine.UI.Swf.Movie",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwfMovieTest::RunTest(const FString&)
{
	using namespace CEUI;
	FString Error;
	const TSharedPtr<FSwfMovie> Movie = FSwfMovie::Parse(SwfTests::TestMovie(), Error);
	if (!TestTrue(FString::Printf(TEXT("parses (%s)"), *Error), Movie.IsValid())) return false;
	TestEqual(TEXT("stage width"), Movie->StageSize.X, 640.f);
	TestEqual(TEXT("stage height"), Movie->StageSize.Y, 480.f);
	TestEqual(TEXT("one shape"), Movie->Shapes.Num(), 1);
	TestEqual(TEXT("linkage class"), Movie->FindClass(TEXT("BoxClass")), uint16(2));
	const FSwfTimeline* Sprite = Movie->FindTimeline(2);
	if (TestNotNull(TEXT("sprite timeline"), Sprite))
	{
		TestEqual(TEXT("label first"), Sprite->FindLabel(TEXT("first")), 0);
		TestEqual(TEXT("label second"), Sprite->FindLabel(TEXT("second")), 1);
	}

	const TSharedPtr<FSwfNode> Root = FSwfNode::Create(Movie, 0);
	FSwfNode* Box = Root ? Root->Find(TEXT("box_mc")) : nullptr;
	if (!TestNotNull(TEXT("box_mc on the stage"), Box)) return false;
	TestEqual(TEXT("box_mc x"), Box->GetPosition().X, 100.f);
	TestEqual(TEXT("box_mc y"), Box->GetPosition().Y, 50.f);
	const FBox2f Bounds = Box->GetLocalBounds();
	TestTrue(TEXT("box bounds 20 px"), Bounds.Min.Equals(FVector2f(0.f, 0.f), 0.01f) && Bounds.Max.Equals(FVector2f(20.f, 20.f), 0.01f));
	TestEqual(TEXT("sprites wait (their stop() isn't run)"), Box->GetFrame(), 0);
	TestTrue(TEXT("goto label"), Box->GotoLabel(TEXT("second")));
	TestEqual(TEXT("at the label's frame"), Box->GetFrame(), 1);
	if (TestEqual(TEXT("one child"), Box->GetChildren().Num(), 1))
	{
		TestEqual(TEXT("moved by the second frame"), Box->GetChildren()[0]->GetPosition().X, 10.f);
	}
	TestTrue(TEXT("back to the first label"), Box->GotoLabel(TEXT("first")));
	TestEqual(TEXT("back where it was"), Box->GetChildren()[0]->GetPosition().X, 0.f);
	TestFalse(TEXT("missing label"), Box->GotoLabel(TEXT("third")));

	// Script-style changes stick across frames; added children stay above the timeline's.
	Box->SetPosition(FVector2f(5.f, 6.f));
	Box->GotoLabel(TEXT("second"));
	TestEqual(TEXT("moved by script stays"), Box->GetPosition(), FVector2f(5.f, 6.f));
	FSwfNode* Added = Box->AddChild(FSwfNode::CreateClass(Movie, TEXT("BoxClass")), TEXT("Extra"));
	TestNotNull(TEXT("class instance"), Added);
	Box->GotoLabel(TEXT("first"));
	TestNotNull(TEXT("added child kept"), Box->GetChild(TEXT("Extra")));
	TestNotNull(TEXT("dotted path"), Root->Find(TEXT("box_mc.Extra")));
	Box->RemoveAddedChildren();
	TestNull(TEXT("removed"), Box->GetChild(TEXT("Extra")));
	TestNull(TEXT("unknown class"), FSwfNode::CreateClass(Movie, TEXT("Nope")).Get());

	TArray<uint8> Broken = SwfTests::TestMovie();
	Broken.SetNum(20);
	TestFalse(TEXT("truncated movie rejected"), FSwfMovie::Parse(Broken, Error).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwfRasterTest, "CommonwealthEngine.UI.Swf.Raster",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwfRasterTest::RunTest(const FString&)
{
	using namespace CEUI;
	FString Error;
	const TSharedPtr<FSwfMovie> Movie = FSwfMovie::Parse(SwfTests::TestMovie(), Error);
	if (!TestTrue(TEXT("parses"), Movie.IsValid() && Movie->Shapes.Num() == 1)) return false;
	FSwfImage Image;
	if (!TestTrue(TEXT("rasterizes"), RasterizeShape(Movie->Shapes[0], FSwfMatrix(), Movie.Get(), Image))) return false;
	TestTrue(TEXT("about 20 px"), Image.Width >= 20 && Image.Width <= 22 && Image.Height >= 20 && Image.Height <= 22);
	auto At = [&](float X, float Y) -> FColor
	{
		const int32 PX = FMath::FloorToInt(X - Image.Origin.X), PY = FMath::FloorToInt(Y - Image.Origin.Y);
		return PX >= 0 && PY >= 0 && PX < Image.Width && PY < Image.Height ? Image.Pixels[PY * Image.Width + PX] : FColor(0, 0, 0, 0);
	};
	const FColor Inside = At(10.5f, 10.5f);
	TestTrue(TEXT("filled red inside"), Inside.R == 255 && Inside.G == 0 && Inside.A == 255);
	TestTrue(TEXT("solid at the corner pixel"), At(0.5f, 0.5f).A == 255);
	TestTrue(TEXT("empty outside"), At(21.5f, 10.5f).A == 0);

	// Doubled: twice the pixels.
	FSwfImage Big;
	RasterizeShape(Movie->Shapes[0], FSwfMatrix::Scale(2.f, 2.f), Movie.Get(), Big);
	TestTrue(TEXT("scaled 2x"), Big.Width >= 40 && Big.Width <= 42);
	// Glyph mode draws white.
	FSwfImage Glyph;
	RasterizeShape(Movie->Shapes[0], FSwfMatrix(), Movie.Get(), Glyph, true);
	const int32 Mid = (Glyph.Height / 2) * Glyph.Width + Glyph.Width / 2;
	TestTrue(TEXT("glyphs white"), Glyph.Pixels.IsValidIndex(Mid) && Glyph.Pixels[Mid] == FColor(255, 255, 255, 255));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwfHtmlTest, "CommonwealthEngine.UI.Swf.HtmlText",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwfHtmlTest::RunTest(const FString&)
{
	using namespace CEUI;
	TArray<FSwfTextRun> Runs;
	ParseHtmlText(TEXT("<p align=\"center\"><font face=\"$MAIN_Font\" size=\"20\" color=\"#FF0000\">Hi <b>there</b> &amp; you</font></p>"), Runs);
	FString All;
	for (const FSwfTextRun& Run : Runs) All += Run.Text;
	TestEqual(TEXT("text without tags, entities decoded"), All.TrimEnd(), FString(TEXT("Hi there & you")));
	if (!TestTrue(TEXT("several runs"), Runs.Num() >= 3)) return false;
	TestEqual(TEXT("size"), Runs[0].Size, 20.f);
	TestEqual(TEXT("face"), Runs[0].Face, FString(TEXT("$MAIN_Font")));
	TestTrue(TEXT("colour"), Runs[0].Color.IsSet() && Runs[0].Color->R > 0.99f && Runs[0].Color->G < 0.01f);
	TestEqual(TEXT("centred"), int32(Runs[0].Align), 2);
	TestFalse(TEXT("first run regular"), Runs[0].bBold);
	const FSwfTextRun* Bold = Runs.FindByPredicate([](const FSwfTextRun& R) { return R.Text.Contains(TEXT("there")); });
	TestTrue(TEXT("bold run"), Bold && Bold->bBold);
	return true;
}

/**
 * A tree drawn by its owner shown to a player's scripts (the native HUD as HUDMenu, for HUD widgets): the stage's first
 * child to them, of its class by name, its clips by name; what scripts change is on the owner's nodes, which stay put.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEAs3ForeignTreeTest, "CommonwealthEngine.UI.As3.ForeignTree",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEAs3ForeignTreeTest::RunTest(const FString&)
{
	using namespace CEUI;
	using namespace CEUI::As3;
	FString Error;
	const TSharedPtr<FSwfMovie> Movie = FSwfMovie::Parse(SwfTests::TestMovie(), Error);
	if (!TestTrue(FString::Printf(TEXT("parses (%s)"), *Error), Movie.IsValid())) return false;
	const TSharedPtr<FSwfNode> Hud = FSwfNode::Create(Movie, 0);
	FSwfNode* HudBox = Hud ? Hud->Find(TEXT("box_mc")) : nullptr;
	if (!TestNotNull(TEXT("owner's tree"), HudBox)) return false;
	{
		FMoviePlayer Player(Movie, FMoviePlayer::FCallbacks());
		if (!TestTrue(FString::Printf(TEXT("player starts (%s)"), *Error), Player.Start(Error))) return false;
		FVm& Vm = Player.GetVm();
		const FValue Menu = Player.ShowForeignTree(Hud, TEXT("HUDMenu"));
		if (!TestTrue(TEXT("shown"), Menu.IsObject())) return false;
		TestTrue(TEXT("shown once"), Player.ShowForeignTree(Hud, TEXT("HUDMenu")).AsObject() == Menu.AsObject());
		const FValue Stage = Player.GetStage();
		TestEqual(TEXT("the stage's children: it and the movie's root"), Vm.ToInt(Vm.Get(Stage, TEXT("numChildren"))), 2);
		const FValue Zero[] = { FValue::Int(0) };
		const FValue First = Vm.CallMethod(Stage, TEXT("getChildAt"), Zero);
		TestTrue(TEXT("stage.getChildAt(0) is it"), First.AsObject() == Menu.AsObject());
		const FValue One[] = { FValue::Int(1) };
		TestTrue(TEXT("then the movie's root"), Vm.CallMethod(Stage, TEXT("getChildAt"), One).AsObject() == Player.GetRoot().AsObject());
		FClass* Class = Vm.ClassOf(First);
		TestEqual(TEXT("its class's name"), Class ? Class->QualifiedName() : FString(), FString(TEXT("HUDMenu")));
		TestTrue(TEXT("its parent is the stage"), Vm.Get(Menu, TEXT("parent")).AsObject() == Stage.AsObject());

		// Its clip by instance name; a script moving it moves the owner's node.
		const FValue Box = Vm.Get(Menu, TEXT("box_mc"));
		if (TestTrue(TEXT("clip by name"), Box.IsObject()))
		{
			Vm.Set(Box, TEXT("y"), FValue::Number(77.0));
			TestEqual(TEXT("node moved"), HudBox->GetPosition().Y, 77.f);
			TestTrue(TEXT("on the stage to scripts"), Vm.Get(Box, TEXT("stage")).AsObject() == Stage.AsObject());
			TestTrue(TEXT("its root is the tree's"), Vm.Get(Box, TEXT("root")).AsObject() == Menu.AsObject());
		}
		// UI paths from it (Papyrus UI.* on HUDMenu).
		Player.SetPathRoot(Menu);
		TestTrue(TEXT("UI.Set through it"), Player.SetPath(TEXT("root.box_mc.x"), FValue::Number(12.0)));
		TestEqual(TEXT("UI.Set moved the node"), HudBox->GetPosition().X, 12.f);
		TestEqual(TEXT("UI.Get through it"), Vm.ToNumber(Player.GetPath(TEXT("root1.box_mc.x"))), 12.0);
		// A clip the owner adds later is bound by the refresh.
		HudBox->AddChild(FSwfNode::CreateClass(Movie, TEXT("BoxClass")), TEXT("Late_mc"));
		Player.RefreshForeignTrees();
		TestTrue(TEXT("later clip bound"), Player.GetPath(TEXT("root.box_mc.Late_mc")).IsObject());
		TestNull(TEXT("the owner's tree isn't moved"), Hud->GetParent());
		if (Vm.HasError()) Vm.TakeError();
	}
	TestNull(TEXT("player gone: its objects off the owner's nodes"), HudBox->ScriptObject);
	TestNull(TEXT("and off the top"), Hud->ScriptObject);
	return true;
}

/**
 * startDrag(lockCenter, bounds) keeps the dragged object's x/y inside the bounds (a slider thumb rides its track: SAM's
 * sliders pass a height-0 rectangle at the thumb's y). Without them the thumb followed the mouse anywhere.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEAs3DragBoundsTest, "CommonwealthEngine.UI.As3.DragBounds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEAs3DragBoundsTest::RunTest(const FString&)
{
	using namespace CEUI;
	using namespace CEUI::As3;
	FString Error;
	const TSharedPtr<FSwfMovie> Movie = FSwfMovie::Parse(SwfTests::TestMovie(), Error);
	if (!TestTrue(FString::Printf(TEXT("parses (%s)"), *Error), Movie.IsValid())) return false;
	FMoviePlayer Player(Movie, FMoviePlayer::FCallbacks());
	if (!TestTrue(FString::Printf(TEXT("player starts (%s)"), *Error), Player.Start(Error))) return false;
	FVm& Vm = Player.GetVm();
	const FValue Box = Player.GetPath(TEXT("root1.box_mc"));
	if (!TestTrue(TEXT("box_mc"), Box.IsObject())) return false;
	FClass* Rect = Vm.FindClass(TEXT("flash.geom.Rectangle"));
	if (!TestNotNull(TEXT("Rectangle"), Rect)) return false;
	// Bounds x 100..150 at y 50 (height 0): the box starts at (100, 50).
	const FValue RectArgs[] = { FValue::Number(100.0), FValue::Number(50.0), FValue::Number(50.0), FValue::Number(0.0) };
	const FValue Bounds = FValue::Object(Vm.Construct(Rect, RectArgs));
	Player.MouseMove(FVector2f(110.f, 60.f));
	const FValue DragArgs[] = { FValue::Bool(false), Bounds };
	Vm.CallMethod(Box, TEXT("startDrag"), DragArgs);
	Player.MouseMove(FVector2f(130.f, 200.f));
	TestEqual(TEXT("follows the mouse along x"), Vm.ToNumber(Vm.Get(Box, TEXT("x"))), 120.0);
	TestEqual(TEXT("y held by the height-0 bounds"), Vm.ToNumber(Vm.Get(Box, TEXT("y"))), 50.0);
	Player.MouseMove(FVector2f(900.f, -300.f));
	TestEqual(TEXT("x stops at the bounds' right"), Vm.ToNumber(Vm.Get(Box, TEXT("x"))), 150.0);
	TestEqual(TEXT("y still held"), Vm.ToNumber(Vm.Get(Box, TEXT("y"))), 50.0);
	Player.MouseMove(FVector2f(-500.f, 60.f));
	TestEqual(TEXT("x stops at the bounds' left"), Vm.ToNumber(Vm.Get(Box, TEXT("x"))), 100.0);
	Vm.CallMethod(Box, TEXT("stopDrag"), TArrayView<const FValue>());
	// Without bounds: anywhere.
	const FValue Free[] = { FValue::Bool(false) };
	Vm.CallMethod(Box, TEXT("startDrag"), Free);
	Player.MouseMove(FVector2f(-490.f, 160.f));
	TestEqual(TEXT("unbounded x"), Vm.ToNumber(Vm.Get(Box, TEXT("x"))), 110.0);
	TestEqual(TEXT("unbounded y"), Vm.ToNumber(Vm.Get(Box, TEXT("y"))), 150.0);
	Vm.CallMethod(Box, TEXT("stopDrag"), TArrayView<const FValue>());
	if (Vm.HasError()) AddError(Vm.TakeError().Message);
	return true;
}

#endif
