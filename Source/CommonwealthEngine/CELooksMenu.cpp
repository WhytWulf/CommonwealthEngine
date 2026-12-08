// SPDX-License-Identifier: MIT
// Character creation as the game shows it: Interface/LooksMenu.swf (LooksMenu's movie where that mod is loaded, else
// the game's own) run by the ActionScript player, its calls answered from the appearance being edited (Working):
// - BGSCodeObj, the game's side: the face regions (FacialBoneRegions, from the race's facial bone regions file and the
//   race's morph groups and sliders), what each list holds (GetFeatureData: hair, beard, eyes, colours, a region's
//   types, the extras), sculpting, the body triangle, the character presets, undo points, closing.
// - root.f4se.plugins.F4EE, LooksMenu's: body sliders, overlays, skin overrides, LooksMenu presets, clothes on and off.
// The menu's keys are the game's user events (ProcessUserEvent: Done, Accept, Cancel, the letters); arrows and Enter
// reach its lists as keys. What the movie draws and how it moves between its modes is its own.
#include "CEFrontEnd.h"
#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEData/LooksMenuPresets.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
#include "CEUI/SwfMovie.h"
#include "CEWorld/CECharGen.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEAssetCache.h"
#include "Misc/Paths.h"
#include "Components/SkeletalMeshComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Kismet/GameplayStatics.h"
#include "DrawDebugHelpers.h"
#include "Materials/MaterialInstanceDynamic.h"

using namespace CEUI::As3;

static TAutoConsoleVariable<bool> CVarCharGenPickDebug(TEXT("ce.CharGen.PickDebug"), false, TEXT("Character creation: draws the face bones the mouse picks regions by, and logs a few."));
static TAutoConsoleVariable<float> CVarCharGenHighlightRadius(TEXT("ce.CharGen.HighlightRadius"), 2.6f,
	TEXT("Character creation: how far (cm) the lit face region spreads around each of its bones (0: not lit)."));
static TAutoConsoleVariable<float> CVarCharGenHighlightStrength(TEXT("ce.CharGen.HighlightStrength"), 0.3f,
	TEXT("Character creation: how strongly the lit face region shows (0-1; taken when the menu next lights one)."));
static TAutoConsoleVariable<float> CVarCharGenPanelScale(TEXT("ce.CharGen.PanelScale"), 1.15f,
	TEXT("Character creation: the size of the menu's list panel (1: as the movie has it; bigger leaves the long slider names room)."));
static TAutoConsoleVariable<float> CVarCharGenSliderNameRoom(TEXT("ce.CharGen.SliderNameRoom"), 40.f,
	TEXT("Character creation: how much further right the list's sliders start (movie units), so their names have room (0: as the movie has it)."));
static TAutoConsoleVariable<FString> CVarCharGenCursor(TEXT("ce.CharGen.Cursor"), TEXT(""),
	TEXT("Character creation's cursor at \"x,y\" (0-1 across and down the menu) instead of the mouse; \"x,y,1\" with the left button held (tests)."));

namespace
{
	const TCHAR* LooksMenuName = TEXT("LooksMenu");
	constexpr double NoIndex = 4294967295.0;
	/** The movie's list kinds (AST_*). */
	enum : int32 { AstHair = 0, AstHairColor = 1, AstBeard = 2, AstEyes = 3, AstExtras = 4, AstColor = 5, AstMorphs = 6 };
	/** Its modes (eMode). */
	enum : int32 { ModeStart = 0, ModeFace = 1, ModeBody = 2, ModeSculpt = 3, ModeHair = 4, ModeFeature = 5, ModeCategory = 6, ModePreset = 7,
		ModePresetName = 8, ModeBodyAdvanced = 9, ModeOverlay = 10, ModeOverlaySelect = 11, ModeOverlayTransform = 12, ModeSkin = 13, ModeCustomColor = 14 };
	/** The body triangle (WeightTriangleHitArea_mc, as fractions of its 200 px): thin bottom left, muscular at the top,
	 *  large bottom right. */
	const FVector2D TriangleThin(0.0, 0.866), TriangleMuscular(0.5, 0.0), TriangleLarge(1.0, 0.866);
	/** Slider axes take the stick directions the region's own bones leave free, up and down first. */
	const int32 SliderMappings[] = { 1, 0, 2, 3, 6 };
	constexpr int32 SliderAxisBase = 100;

	FValue Arg(TArrayView<const FValue> Args, int32 i) { return Args.IsValidIndex(i) ? Args[i] : FValue::Undefined(); }
	uint32 ArgUint(FVm& Vm, TArrayView<const FValue> Args, int32 i) { return uint32(int64(Vm.ToNumber(Arg(Args, i)))); }

	FValue Colour(FVm& Vm, const FLinearColor& C)
	{
		FObject* O = Vm.NewObject();
		Vm.Set(FValue::Object(O), TEXT("red"), FValue::Number(C.R));
		Vm.Set(FValue::Object(O), TEXT("green"), FValue::Number(C.G));
		Vm.Set(FValue::Object(O), TEXT("blue"), FValue::Number(C.B));
		Vm.Set(FValue::Object(O), TEXT("alpha"), FValue::Number(C.A));
		return FValue::Object(O);
	}

	FLinearColor ColourOf(FVm& Vm, const FValue& V)
	{
		return FLinearColor(float(Vm.ToNumber(Vm.Get(V, TEXT("red")))), float(Vm.ToNumber(Vm.Get(V, TEXT("green")))),
			float(Vm.ToNumber(Vm.Get(V, TEXT("blue")))), float(Vm.ToNumber(Vm.Get(V, TEXT("alpha")))));
	}

	FArray* AsArray(const FValue& V)
	{
		FObject* O = V.AsObject();
		return O && O->Kind == EKind::Array ? static_cast<FArray*>(O) : nullptr;
	}

	FValue Row(FVm& Vm, const FString& Text, bool bApplied)
	{
		FObject* O = Vm.NewObject();
		Vm.Set(FValue::Object(O), TEXT("text"), FValue::String(Text));
		Vm.Set(FValue::Object(O), TEXT("applied"), FValue::Bool(bApplied));
		return FValue::Object(O);
	}

	/** The colour a tint has on: its own, or its template's. */
	FLinearColor TintColour(const FCECharGenTintOption& Option, const FCETint* Tint)
	{
		if (Tint && Tint->Template < 0) return FLinearColor(Tint->Color);
		const int16 Template = Tint ? Tint->Template : -1;
		const FCECharGenTintColor* C = Option.Colors.FindByPredicate([Template](const FCECharGenTintColor& X) { return X.Template == Template; });
		return C ? C->Color : Option.Colors.Num() ? Option.Colors[0].Color : FLinearColor::White;
	}

	FMoviePlayer* LooksPlayer(ACEPlayerController* PC)
	{
		FCECustomMenus* Menus = PC ? PC->GetCustomMenus() : nullptr;
		return Menus ? Menus->GetPlayer(LooksMenuName) : nullptr;
	}

	FValue LooksMenuOf(FMoviePlayer& P)
	{
		return P.GetVm().Get(P.GetRoot(), TEXT("LooksMenu_mc"));
	}
}

int32 FCEFrontEnd::LooksMode() const
{
	FMoviePlayer* P = LooksPlayer(Owner.Get());
	if (!P) return ModeStart;
	FVm& Vm = P->GetVm();
	const int32 Mode = Vm.ToInt(Vm.Get(LooksMenuOf(*P), TEXT("menuMode")));
	if (Vm.HasError()) Vm.TakeError();
	return Mode;
}

void FCEFrontEnd::LooksOptionsChanged()
{
	// What's offered follows race and sex.
	bOptionsValid = false;
	bLooksFaceRestTried = false;
	UpdateOptions();
	LooksExtras.Reset();
	TSet<int32> Regions;
	for (const FCECharGenSculptRegion& R : Options.SculptRegions) if (R.TintGroup != INDEX_NONE) Regions.Add(R.TintGroup);
	for (int32 g = 1; g < Options.TintGroups.Num(); ++g) if (!Regions.Contains(g)) LooksExtras.Add(g);
}

bool FCEFrontEnd::OpenLooksMovie()
{
	ACEPlayerController* PC = Owner.Get();
	FCECustomMenus* Menus = PC ? PC->GetCustomMenus() : nullptr;
	if (!Menus || !GetData()) return false;
	if (!Menus->IsOpen(LooksMenuName) && !Menus->Open(LooksMenuName, LooksMenuName, 0x04 | 0x08, 5)) return false;
	FMoviePlayer* P = Menus->GetPlayer(LooksMenuName);
	if (!P || !LooksMenuOf(*P).IsObject())
	{
		Menus->Close(LooksMenuName);
		return false;
	}
	bLooksMovie = true;
	bLooksClosing = false;
	bLooksFaceRestTried = false;
	LooksHover = INDEX_NONE;
	LooksLitId = MAX_uint32;
	bLooksDragging = false;
	LooksUndo = Working;
	LooksTempGroup = LooksTempOption = INDEX_NONE;
	LooksTempWas.Reset();
	LooksOptionsChanged();
	FVm& Vm = P->GetVm();
	const FValue Menu = LooksMenuOf(*P);
	FValue Code = Vm.Get(Menu, TEXT("BGSCodeObj"));
	if (!Code.IsObject())
	{
		Code = FValue::Object(Vm.NewObject());
		Vm.Set(Menu, TEXT("BGSCodeObj"), Code);
	}
	auto Method = [&Vm](const FValue& On, const TCHAR* Name, FNative Native) { Vm.Set(On, Name, FValue::Object(Vm.NewNative(Name, MoveTemp(Native)))); };
	const TWeakObjectPtr<ACEPlayerController> Weak = Owner;
	// (The front end lives as long as its controller; calls come only while the movie, which it owns too, runs.)
	FCEFrontEnd* Self = this;
	auto Live = [Weak, Self]() -> FCEFrontEnd* { return Weak.IsValid() && Self->bLooksMovie ? Self : nullptr; };
	auto Changed = [](FCEFrontEnd& F) { F.bLooksDirty = true; };
	auto Region = [](FCEFrontEnd& F, uint32 Id) { return F.Options.SculptRegions.FindByPredicate([Id](const FCECharGenSculptRegion& R) { return R.Id == Id; }); };
	auto Extra = [](FCEFrontEnd& F, int32 Group, int32 Option) -> const FCECharGenTintOption*
	{
		if (!F.LooksExtras.IsValidIndex(Group) || !F.Options.TintGroups.IsValidIndex(F.LooksExtras[Group])) return nullptr;
		const FCECharGenTintGroup& G = F.Options.TintGroups[F.LooksExtras[Group]];
		return G.Options.IsValidIndex(Option) ? &G.Options[Option] : nullptr;
	};
	auto SkinOption = [](FCEFrontEnd& F) -> const FCECharGenTintOption*
	{
		return F.Options.TintGroups.Num() && F.Options.TintGroups[0].Options.Num() ? &F.Options.TintGroups[0].Options[0] : nullptr;
	};

	// Lists: filled into the movie's own array, the index to select back (None for none).
	Method(Code, TEXT("GetFeatureData"), [Live, Region, Extra, SkinOption](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		FArray* List = AsArray(Arg(Args, 0));
		if (!F || !List) return FValue::Number(NoIndex);
		const int32 Feature = V.ToInt(Arg(Args, 1));
		const uint32 Id = ArgUint(V, Args, 2);
		F->LooksFeature = Feature;
		F->LooksFeatureId = Id;
		List->Items.Reset();
		int32 Selected = INDEX_NONE;
		auto Parts = [&](uint8 Type, bool bNone)
		{
			if (bNone) List->Items.Add(Row(V, TEXT("$None"), true));
			for (int32 i = 0; i < F->Options.HeadParts[Type].Num(); ++i)
			{
				const bool bOn = F->Working.HeadParts.ContainsByPredicate([&](const FCEFormRef& P) { return P.ToKey() == F->Options.HeadParts[Type][i].Form; });
				if (bOn) { Selected = i + (bNone ? 1 : 0); if (bNone) V.Set(List->Items[0], TEXT("applied"), FValue::Bool(false)); }
				List->Items.Add(Row(V, F->Options.HeadParts[Type][i].Name, bOn));
			}
			if (bNone && Selected == INDEX_NONE) Selected = 0;
		};
		switch (Feature)
		{
		case AstHair: Parts(3, false); break;
		case AstBeard: Parts(4, true); break;
		case AstEyes: Parts(2, false); break;
		case AstHairColor:
			for (int32 i = 0; i < F->Options.HairColors.Num(); ++i)
			{
				const bool bOn = F->Options.HairColors[i].Form == F->Working.HairColor.ToKey();
				if (bOn) Selected = i;
				List->Items.Add(Row(V, F->Options.HairColors[i].Name, bOn));
			}
			break;
		case AstColor:
		{
			// A region with a tint group of its own (the brows) lists that group's options; any other, the skin tones.
			const FCECharGenSculptRegion* R = Region(*F, Id);
			if (R && F->Options.TintGroups.IsValidIndex(R->TintGroup))
			{
				const FCECharGenTintGroup& G = F->Options.TintGroups[R->TintGroup];
				for (int32 i = 0; i < G.Options.Num(); ++i)
				{
					const bool bOn = F->Working.FindTint(G.Options[i].Index) != nullptr;
					if (bOn && Selected == INDEX_NONE) Selected = i;
					List->Items.Add(Row(V, G.Options[i].Name, bOn));
				}
			}
			else if (const FCECharGenTintOption* Skin = SkinOption(*F))
			{
				const FCETint* T = F->Working.FindTint(Skin->Index);
				for (int32 i = 0; i < Skin->Colors.Num(); ++i)
				{
					const bool bOn = T && T->Template == Skin->Colors[i].Template;
					if (bOn) Selected = i;
					List->Items.Add(Row(V, Skin->Colors[i].Name, bOn));
				}
			}
			break;
		}
		case AstMorphs:
			if (const FCECharGenSculptRegion* R = Region(*F, Id); R && F->Options.FaceGroups.IsValidIndex(R->FaceGroup))
			{
				const FCECharGenFaceGroup& G = F->Options.FaceGroups[R->FaceGroup];
				Selected = CEWorld::GetFacePreset(G, F->Working);
				for (int32 i = 0; i < G.Names.Num(); ++i) List->Items.Add(Row(V, G.Names[i], i == Selected));
			}
			break;
		case AstExtras:
			if (Id == MAX_uint32)
			{
				// The categories.
				for (const int32 g : F->LooksExtras)
				{
					const FCECharGenTintGroup& G = F->Options.TintGroups[g];
					const bool bAny = G.Options.ContainsByPredicate([F](const FCECharGenTintOption& O) { return F->Working.FindTint(O.Index) != nullptr; });
					List->Items.Add(Row(V, G.Name, bAny));
				}
				Selected = List->Items.Num() ? 0 : INDEX_NONE;
			}
			else if (F->LooksExtras.IsValidIndex(int32(Id)))
			{
				const FCECharGenTintGroup& G = F->Options.TintGroups[F->LooksExtras[Id]];
				for (const FCECharGenTintOption& O : G.Options) List->Items.Add(Row(V, O.Name, F->Working.FindTint(O.Index) != nullptr));
				Selected = List->Items.Num() ? 0 : INDEX_NONE;
			}
			break;
		default: break;
		}
		return FValue::Number(Selected == INDEX_NONE ? NoIndex : double(Selected));
	});
	Method(Code, TEXT("ChangeHairStyle"), [Live, Changed](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const TSharedPtr<const FCEGameData> D = F ? F->GetData() : nullptr;
		const int32 i = V.ToInt(Arg(Args, 0));
		if (D && F->Options.HeadParts[3].IsValidIndex(i)) { CEWorld::SetHeadPart(*D, F->Working, 3, F->Options.HeadParts[3][i].Form); Changed(*F); }
		return FValue::Undefined();
	});
	Method(Code, TEXT("ChangeBeard"), [Live, Changed](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const TSharedPtr<const FCEGameData> D = F ? F->GetData() : nullptr;
		const int32 i = V.ToInt(Arg(Args, 0)) - 1;
		if (D) { CEWorld::SetHeadPart(*D, F->Working, 4, F->Options.HeadParts[4].IsValidIndex(i) ? F->Options.HeadParts[4][i].Form : FFormKey()); Changed(*F); }
		return FValue::Undefined();
	});
	Method(Code, TEXT("ChangeHairColor"), [Live, Changed](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const int32 i = V.ToInt(Arg(Args, 0));
		if (F && F->Options.HairColors.IsValidIndex(i)) { F->Working.HairColor = FCEFormRef(F->Options.HairColors[i].Form); Changed(*F); }
		return FValue::Undefined();
	});
	// Eye colour (the eyes are a head part), a region's tint (brows), or the skin tone.
	Method(Code, TEXT("ChangeColor"), [Live, Changed, Region, SkinOption](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const TSharedPtr<const FCEGameData> D = F ? F->GetData() : nullptr;
		if (!D) return FValue::Undefined();
		const int32 i = V.ToInt(Arg(Args, 0));
		if (F->LooksFeature == AstEyes)
		{
			if (F->Options.HeadParts[2].IsValidIndex(i)) CEWorld::SetHeadPart(*D, F->Working, 2, F->Options.HeadParts[2][i].Form);
		}
		else if (const FCECharGenSculptRegion* R = Region(*F, F->LooksFeatureId); R && F->Options.TintGroups.IsValidIndex(R->TintGroup))
		{
			// One of the group's at a time, in the colour the last one had.
			const FCECharGenTintGroup& G = F->Options.TintGroups[R->TintGroup];
			int16 Template = -1;
			for (const FCECharGenTintOption& O : G.Options)
			{
				if (const FCETint* T = F->Working.FindTint(O.Index)) Template = T->Template;
				CEWorld::SetTint(O, F->Working, 0.f);
			}
			if (G.Options.IsValidIndex(i))
			{
				const FCECharGenTintOption& O = G.Options[i];
				CEWorld::SetTint(O, F->Working, O.Default, O.Colors.ContainsByPredicate([Template](const FCECharGenTintColor& C) { return C.Template == Template; }) ? Template : int16(-1));
			}
		}
		else if (const FCECharGenTintOption* Skin = SkinOption(*F); Skin && Skin->Colors.IsValidIndex(i))
		{
			CEWorld::SetTint(*Skin, F->Working, 1.f, Skin->Colors[i].Template);
		}
		Changed(*F);
		return FValue::Undefined();
	});
	Method(Code, TEXT("ChangePreset"), [Live, Changed, Region](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenSculptRegion* R = F ? Region(*F, ArgUint(V, Args, 0)) : nullptr;
		if (!R || !F->Options.FaceGroups.IsValidIndex(R->FaceGroup)) return FValue::Undefined();
		const int32 i = V.ToInt(Arg(Args, 1));
		const FCECharGenFaceGroup& G = F->Options.FaceGroups[R->FaceGroup];
		CEWorld::SetFacePreset(G, F->Working, G.Keys.IsValidIndex(i) ? i : INDEX_NONE);
		F->PresetIndex = -1;
		Changed(*F);
		F->LooksSyncRegions(false);
		return FValue::Undefined();
	});
	Method(Code, TEXT("ChangePresetIntensity"), [Live, Changed, Region](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenSculptRegion* R = F ? Region(*F, F->LooksRegion) : nullptr;
		if (!R || !F->Options.FaceGroups.IsValidIndex(R->FaceGroup)) return FValue::Undefined();
		const FCECharGenFaceGroup& G = F->Options.FaceGroups[R->FaceGroup];
		const int32 At = CEWorld::GetFacePreset(G, F->Working);
		if (G.Keys.IsValidIndex(At)) { F->Working.SetMorph(G.Keys[At], FMath::Clamp(float(V.ToNumber(Arg(Args, 0))), 0.01f, 1.f)); Changed(*F); F->LooksSyncRegions(false); }
		return FValue::Undefined();
	});
	// Sculpting: a region's bones (axes 0-6: move xyz, turn xyz, size), or one of its morph sliders.
	Method(Code, TEXT("ChangeBoneRegionAxis"), [Live, Changed](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		if (!F) return FValue::Undefined();
		FCEFaceRegion R = F->Working.GetFaceRegion(ArgUint(V, Args, 0));
		const int32 Axis = V.ToInt(Arg(Args, 1));
		const float Value = FMath::Clamp(float(V.ToNumber(Arg(Args, 2))), -1.f, 1.f);
		if (Axis < 3) R.Position[Axis] = Value; else if (Axis < 6) R.Rotation[Axis - 3] = Value; else R.Scale = Value;
		F->Working.SetFaceRegion(R);
		F->PresetIndex = -1;
		Changed(*F);
		return FValue::Undefined();
	});
	Method(Code, TEXT("ChangeBoneRegionMorphSlider"), [Live, Changed, Region](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenSculptRegion* R = F ? Region(*F, ArgUint(V, Args, 0)) : nullptr;
		const int32 Slider = V.ToInt(Arg(Args, 1)) - SliderAxisBase;
		if (R && R->Sliders.IsValidIndex(Slider))
		{
			F->Working.SetMorph(R->Sliders[Slider], FMath::Clamp(float(V.ToNumber(Arg(Args, 2))), -1.f, 1.f));
			F->PresetIndex = -1;
			Changed(*F);
		}
		return FValue::Undefined();
	});
	// The body: a point in the thin / muscular / large triangle.
	Method(Code, TEXT("WeightPointChange"), [Live, Changed](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		if (!F) return FValue::Undefined();
		const FVector2D P(V.ToNumber(Arg(Args, 0)), V.ToNumber(Arg(Args, 1)));
		const FVector2D A = TriangleThin, B = TriangleMuscular, C = TriangleLarge;
		const double Den = (B.Y - C.Y) * (A.X - C.X) + (C.X - B.X) * (A.Y - C.Y);
		double Thin = ((B.Y - C.Y) * (P.X - C.X) + (C.X - B.X) * (P.Y - C.Y)) / Den;
		double Muscular = ((C.Y - A.Y) * (P.X - C.X) + (A.X - C.X) * (P.Y - C.Y)) / Den;
		double Large = 1.0 - Thin - Muscular;
		Thin = FMath::Max(Thin, 0.0); Muscular = FMath::Max(Muscular, 0.0); Large = FMath::Max(Large, 0.0);
		const double Sum = FMath::Max(Thin + Muscular + Large, 1e-6);
		F->Working.Weights = FVector3f(float(Thin / Sum), float(Muscular / Sum), float(Large / Sum));
		Changed(*F);
		F->LooksSetWeightPoint();
		return FValue::Undefined();
	});
	// The race's character presets ("FACE 01"...).
	Method(Code, TEXT("GetLastCharacterPreset"), [Live](FVm&, const FValue&, TArrayView<const FValue>) { FCEFrontEnd* F = Live(); return FValue::Number(F ? FMath::Max(F->PresetIndex, 0) : 0); });
	Method(Code, TEXT("ChangeCharacterPreset"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const int32 Count = F ? F->Options.Presets.Num() : 0;
		if (!Count) return FValue::Undefined();
		const int32 Step = V.ToBoolean(Arg(Args, 0)) ? -1 : 1;
		F->ApplyPreset(((FMath::Max(F->PresetIndex, 0) + Step) % Count + Count) % Count);
		F->LooksSyncRegions(false);
		F->LooksSetWeightPoint();
		return FValue::Undefined();
	});
	Method(Code, TEXT("ChangeSex"), [Live](FVm& V, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		if (!F) return FValue::Undefined();
		F->Working.bFemale = !F->Working.bFemale;
		F->LooksOptionsChanged();
		if (F->Options.Presets.Num()) F->ApplyPreset(0); else F->Apply();
		F->LooksSyncRegions(true);
		F->LooksSetWeightPoint();
		if (FMoviePlayer* P = LooksPlayer(F->Owner.Get()))
		{
			const FValue M = LooksMenuOf(*P);
			V.Set(M, TEXT("isFemale"), FValue::Bool(F->Working.bFemale));
			V.Set(M, TEXT("characterPresetCount"), FValue::Number(F->Options.Presets.Num()));
		}
		return FValue::Undefined();
	});
	// Undo points: what Cancel goes back to.
	Method(Code, TEXT("CreateUndoPoint"), [Live](FVm&, const FValue&, TArrayView<const FValue>) { if (FCEFrontEnd* F = Live()) F->LooksUndo = F->Working; return FValue::Undefined(); });
	Method(Code, TEXT("UndoLastAction"), [Live](FVm&, const FValue&, TArrayView<const FValue>)
	{
		if (FCEFrontEnd* F = Live()) { F->Working = F->LooksUndo; F->bLooksDirty = true; F->LooksSyncRegions(false); F->LooksSetWeightPoint(); }
		return FValue::Undefined();
	});
	Method(Code, TEXT("StartBodyEdit"), [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(true); });
	Method(Code, TEXT("EndBodyEdit"), [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(true); });
	// Done: the menu closes (the next frame, the movie having set itself up for it).
	Method(Code, TEXT("ConfirmAndCloseMenu"), [Live](FVm&, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		if (F) F->bLooksClosing = true;
		return FValue::Bool(F != nullptr);
	});
	// Extras: the face's other tint groups (makeup, dirt, scars, freckles, face tattoos), several options at once.
	Method(Code, TEXT("GetExtraGroupName"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const int32 g = V.ToInt(Arg(Args, 0));
		return FValue::String(F && F->LooksExtras.IsValidIndex(g) ? F->Options.TintGroups[F->LooksExtras[g]].Name : FString());
	});
	Method(Code, TEXT("GetDetailIntensity"), [Live, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* O = F ? Extra(*F, V.ToInt(Arg(Args, 0)), V.ToInt(Arg(Args, 1))) : nullptr;
		const FCETint* T = O ? F->Working.FindTint(O->Index) : nullptr;
		return FValue::Number(T ? T->Value : 0.0);
	});
	Method(Code, TEXT("SetDetailIntensity"), [Live, Changed, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const int32 g = V.ToInt(Arg(Args, 0)), i = V.ToInt(Arg(Args, 1));
		const FCECharGenTintOption* O = F ? Extra(*F, g, i) : nullptr;
		if (!O) return FValue::Undefined();
		const bool bTemporary = Args.Num() > 3 && V.ToBoolean(Args[3]);
		if (bTemporary && (F->LooksTempGroup != g || F->LooksTempOption != i))
		{
			// Shown for a moment: remember how it was (put back by ClearTemporaryDetail unless set for good).
			F->LooksTempGroup = g;
			F->LooksTempOption = i;
			const FCETint* Was = F->Working.FindTint(O->Index);
			F->LooksTempWas = Was ? TOptional<FCETint>(*Was) : TOptional<FCETint>();
		}
		else if (!bTemporary && F->LooksTempGroup == g && F->LooksTempOption == i) { F->LooksTempGroup = F->LooksTempOption = INDEX_NONE; F->LooksTempWas.Reset(); }
		CEWorld::SetTint(*O, F->Working, FMath::Clamp(float(V.ToNumber(Arg(Args, 2))), 0.f, 1.f));
		Changed(*F);
		return FValue::Undefined();
	});
	Method(Code, TEXT("ClearTemporaryDetail"), [Live, Changed, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		if (!F || F->LooksTempGroup == INDEX_NONE) return FValue::Undefined();
		if (const FCECharGenTintOption* O = Extra(*F, F->LooksTempGroup, F->LooksTempOption))
		{
			if (F->LooksTempWas.IsSet()) F->Working.SetTint(*F->LooksTempWas); else CEWorld::SetTint(*O, F->Working, 0.f);
			Changed(*F);
		}
		F->LooksTempGroup = F->LooksTempOption = INDEX_NONE;
		F->LooksTempWas.Reset();
		return FValue::Undefined();
	});
	Method(Code, TEXT("GetDetailColorCount"), [Live, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* O = F ? Extra(*F, V.ToInt(Arg(Args, 0)), V.ToInt(Arg(Args, 1))) : nullptr;
		return FValue::Number(O ? O->Colors.Num() : 0);
	});
	Method(Code, TEXT("GetDetailColor"), [Live, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* O = F ? Extra(*F, V.ToInt(Arg(Args, 0)), V.ToInt(Arg(Args, 1))) : nullptr;
		const FCETint* T = O ? F->Working.FindTint(O->Index) : nullptr;
		const int32 At = T ? O->Colors.IndexOfByPredicate([T](const FCECharGenTintColor& C) { return C.Template == T->Template; }) : 0;
		return FValue::Number(FMath::Max(At, 0));
	});
	Method(Code, TEXT("SetDetailColor"), [Live, Changed, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* O = F ? Extra(*F, V.ToInt(Arg(Args, 0)), V.ToInt(Arg(Args, 1))) : nullptr;
		const int32 c = V.ToInt(Arg(Args, 2));
		if (!O || !O->Colors.IsValidIndex(c)) return FValue::Undefined();
		const FCETint* T = F->Working.FindTint(O->Index);
		CEWorld::SetTint(*O, F->Working, T ? T->Value : O->Default, O->Colors[c].Template);
		Changed(*F);
		return FValue::Undefined();
	});
	Method(Code, TEXT("ClearDetails"), [Live, Changed](FVm&, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		if (!F) return FValue::Undefined();
		for (const int32 g : F->LooksExtras) for (const FCECharGenTintOption& O : F->Options.TintGroups[g].Options) CEWorld::SetTint(O, F->Working, 0.f);
		Changed(*F);
		return FValue::Undefined();
	});
	Method(Code, TEXT("GetHasDetailsApplied"), [Live](FVm&, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		bool bAny = false;
		if (F) for (const int32 g : F->LooksExtras) for (const FCECharGenTintOption& O : F->Options.TintGroups[g].Options) bAny |= F->Working.FindTint(O.Index) != nullptr;
		return FValue::Bool(bAny);
	});
	// What the game does on the character itself (highlights, the hair mark, banter, the controller's bumpers): nothing
	// here yet.
	for (const TCHAR* Quiet : { TEXT("HighlightBoneRegion"), TEXT("ClearBoneRegionTint"), TEXT("ClearPickData"), TEXT("SetHairHighlight"),
		TEXT("SetSculptMode"), TEXT("SetFeatureMode"), TEXT("SetBumpersRepeat"), TEXT("NotifyForWittyBanter"), TEXT("CreateSavePoint") })
	{
		Method(Code, Quiet, [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Undefined(); });
	}

	// LooksMenu's own calls (root.f4se.plugins.F4EE).
	FValue Root = P->GetRoot();
	FValue F4se = Vm.Get(Root, TEXT("f4se"));
	if (Vm.HasError()) Vm.TakeError();
	if (!F4se.IsObject()) { F4se = FValue::Object(Vm.NewObject()); Vm.Set(Root, TEXT("f4se"), F4se); }
	FValue Plugins = Vm.Get(F4se, TEXT("plugins"));
	if (Vm.HasError()) Vm.TakeError();
	if (!Plugins.IsObject()) { Plugins = FValue::Object(Vm.NewObject()); Vm.Set(F4se, TEXT("plugins"), Plugins); }
	const FValue F4ee = FValue::Object(Vm.NewObject());
	Vm.Set(Plugins, TEXT("F4EE"), F4ee);
	Method(F4ee, TEXT("SetCurrentBoneRegionID"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args) { if (FCEFrontEnd* F = Live()) { F->LooksRegion = ArgUint(V, Args, 0); F->LooksFeatureId = F->LooksRegion; } return FValue::Undefined(); });
	Method(F4ee, TEXT("GetSkinColor"), [Live, SkinOption](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* Skin = F ? SkinOption(*F) : nullptr;
		if (!Skin) return Colour(V, FLinearColor::White);
		const FCETint* T = F->Working.FindTint(Skin->Index);
		const int32 i = V.ToInt(Arg(Args, 0));
		// The tone as it is (an explicit colour, if set), else the listed one asked for.
		if (T && T->Template < 0) return Colour(V, FLinearColor(T->Color));
		return Colour(V, Skin->Colors.IsValidIndex(i) ? Skin->Colors[i].Color : TintColour(*Skin, T));
	});
	Method(F4ee, TEXT("SetSkinColor"), [Live, Changed, SkinOption](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* Skin = F ? SkinOption(*F) : nullptr;
		if (!Skin) return FValue::Undefined();
		FCETint T;
		T.Index = Skin->Index;
		T.Value = 1.f;
		T.Template = -1;
		T.Color = ColourOf(V, Arg(Args, 0)).ToFColor(false);
		F->Working.SetTint(T);
		Changed(*F);
		return FValue::Undefined();
	});
	Method(F4ee, TEXT("GetExtraColor"), [Live, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* O = F ? Extra(*F, V.ToInt(Arg(Args, 0)), V.ToInt(Arg(Args, 1))) : nullptr;
		return Colour(V, O ? TintColour(*O, F->Working.FindTint(O->Index)) : FLinearColor::White);
	});
	Method(F4ee, TEXT("SetExtraColor"), [Live, Changed, Extra](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const FCECharGenTintOption* O = F ? Extra(*F, V.ToInt(Arg(Args, 0)), V.ToInt(Arg(Args, 1))) : nullptr;
		if (!O) return FValue::Undefined();
		const FCETint* Was = F->Working.FindTint(O->Index);
		FCETint T;
		T.Index = O->Index;
		T.Value = Was ? Was->Value : O->Default;
		T.Template = -1;
		T.Color = ColourOf(V, Arg(Args, 2)).ToFColor(false);
		F->Working.SetTint(T);
		Changed(*F);
		return FValue::Undefined();
	});
	// Body sliders: one row each, as LooksMenu's sliders.json offer them.
	Method(F4ee, TEXT("GetBodySliders"), [Live](FVm& V, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		TArray<FValue> Rows;
		if (F)
		{
			for (const FCECharGenBodySlider& S : F->Options.BodySliders)
			{
				FObject* O = V.NewObject();
				V.Set(FValue::Object(O), TEXT("name"), FValue::String(S.Name));
				V.Set(FValue::Object(O), TEXT("morph"), FValue::String(S.Morph));
				V.Set(FValue::Object(O), TEXT("minimum"), FValue::Number(S.Minimum));
				V.Set(FValue::Object(O), TEXT("maximum"), FValue::Number(S.Maximum));
				V.Set(FValue::Object(O), TEXT("value"), FValue::Number(F->Working.GetBodyMorph(S.Morph)));
				V.Set(FValue::Object(O), TEXT("interval"), FValue::Number(S.Step));
				Rows.Add(FValue::Object(O));
			}
		}
		return FValue::Object(V.NewArray(Rows));
	});
	Method(F4ee, TEXT("SetBodyMorph"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		if (FCEFrontEnd* F = Live()) { F->Working.SetBodyMorph(V.ToString(Arg(Args, 0)), float(V.ToNumber(Arg(Args, 1)))); F->bLooksDirty = true; }
		return FValue::Undefined();
	});
	// Clothes off (to see the body) and back on.
	Method(F4ee, TEXT("GetEquippedItems"), [Live](FVm& V, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		TArray<FValue> Items;
		if (F) for (int32 i = 0; i < F->Working.Worn.Num(); ++i) Items.Add(FValue::Int(i));
		return FValue::Object(V.NewArray(Items));
	});
	Method(F4ee, TEXT("UnequipItems"), [Live](FVm&, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		if (F && F->Working.Worn.Num()) { F->TakenOff = F->Working.Worn; F->Working.Worn.Reset(); F->bLooksDirty = true; }
		return FValue::Undefined();
	});
	Method(F4ee, TEXT("EquipItems"), [Live](FVm&, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		if (F && F->TakenOff.Num()) { F->Working.Worn = MoveTemp(F->TakenOff); F->TakenOff.Reset(); F->bLooksDirty = true; }
		return FValue::Undefined();
	});
	// Skin overrides.
	Method(F4ee, TEXT("GetSkinOverride"), [Live](FVm&, const FValue&, TArrayView<const FValue>) { FCEFrontEnd* F = Live(); return FValue::String(F ? F->Working.Skin : FString()); });
	Method(F4ee, TEXT("GetSkinOverrides"), [Live](FVm& V, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		TArray<FValue> Rows;
		if (F)
		{
			for (const TPair<FString, FString>& S : F->Options.Skins)
			{
				FObject* O = V.NewObject();
				V.Set(FValue::Object(O), TEXT("id"), FValue::String(S.Key));
				V.Set(FValue::Object(O), TEXT("name"), FValue::String(S.Value));
				Rows.Add(FValue::Object(O));
			}
		}
		return FValue::Object(V.NewArray(Rows));
	});
	Method(F4ee, TEXT("SetSkinOverride"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args) { if (FCEFrontEnd* F = Live()) { F->Working.Skin = V.ToString(Arg(Args, 0)); F->bLooksDirty = true; } return FValue::Undefined(); });
	// Overlays (tattoos and the like): worn ones by uid, the ones on offer as templates.
	Method(F4ee, TEXT("GetOverlays"), [Live](FVm& V, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		TArray<FValue> Rows;
		if (F)
		{
			for (const FCEOverlay& Ov : F->Working.Overlays)
			{
				const FCECharGenOverlay* Offer = F->Options.Overlays.FindByPredicate([&](const FCECharGenOverlay& X) { return X.Key == Ov.Key; });
				FObject* O = V.NewObject();
				const FValue Ob = FValue::Object(O);
				V.Set(Ob, TEXT("id"), FValue::String(Ov.Key));
				V.Set(Ob, TEXT("uid"), FValue::Number(Ov.Uid));
				V.Set(Ob, TEXT("priority"), FValue::Int(Ov.Priority));
				V.Set(Ob, TEXT("name"), FValue::String(Offer ? Offer->Name : Ov.Key));
				V.Set(Ob, TEXT("red"), FValue::Number(Ov.Tint.R));
				V.Set(Ob, TEXT("green"), FValue::Number(Ov.Tint.G));
				V.Set(Ob, TEXT("blue"), FValue::Number(Ov.Tint.B));
				V.Set(Ob, TEXT("alpha"), FValue::Number(Ov.Tint.A));
				V.Set(Ob, TEXT("offsetU"), FValue::Number(Ov.Offset.X));
				V.Set(Ob, TEXT("offsetV"), FValue::Number(Ov.Offset.Y));
				V.Set(Ob, TEXT("scaleU"), FValue::Number(Ov.Scale.X));
				V.Set(Ob, TEXT("scaleV"), FValue::Number(Ov.Scale.Y));
				Rows.Add(Ob);
			}
		}
		return FValue::Object(V.NewArray(Rows));
	});
	Method(F4ee, TEXT("GetOverlayTemplates"), [Live](FVm& V, const FValue&, TArrayView<const FValue>)
	{
		FCEFrontEnd* F = Live();
		TArray<FValue> Rows;
		if (F)
		{
			for (const FCECharGenOverlay& Offer : F->Options.Overlays)
			{
				FObject* O = V.NewObject();
				V.Set(FValue::Object(O), TEXT("id"), FValue::String(Offer.Key));
				V.Set(FValue::Object(O), TEXT("name"), FValue::String(Offer.Name));
				V.Set(FValue::Object(O), TEXT("transformable"), FValue::Bool(true));
				V.Set(FValue::Object(O), TEXT("tintable"), FValue::Bool(true));
				Rows.Add(FValue::Object(O));
			}
		}
		return FValue::Object(V.NewArray(Rows));
	});
	Method(F4ee, TEXT("CreateOverlay"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		if (!F) return FValue::Number(0);
		FCEOverlay O;
		O.Priority = V.ToInt(Arg(Args, 0));
		O.Key = V.ToString(Arg(Args, 1));
		const int32 Uid = F->Working.AddOverlay(O);
		F->bLooksDirty = true;
		return FValue::Number(Uid);
	});
	Method(F4ee, TEXT("SetOverlayData"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		FCEOverlay* O = F ? F->Working.FindOverlayByUid(V.ToInt(Arg(Args, 0))) : nullptr;
		const FValue Data = Arg(Args, 1);
		if (!O || !Data.IsObject()) return FValue::Undefined();
		// Only what it gives.
		auto Num = [&V, &Data](const TCHAR* Key, float& Into) { if (V.Has(Data, Key)) Into = float(V.ToNumber(V.Get(Data, Key))); };
		if (V.Has(Data, TEXT("template"))) O->Key = V.ToString(V.Get(Data, TEXT("template")));
		Num(TEXT("offsetU"), O->Offset.X); Num(TEXT("offsetV"), O->Offset.Y);
		Num(TEXT("scaleU"), O->Scale.X); Num(TEXT("scaleV"), O->Scale.Y);
		Num(TEXT("red"), O->Tint.R); Num(TEXT("green"), O->Tint.G); Num(TEXT("blue"), O->Tint.B); Num(TEXT("alpha"), O->Tint.A);
		F->bLooksDirty = true;
		return FValue::Undefined();
	});
	Method(F4ee, TEXT("DeleteOverlay"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const int32 Uid = V.ToInt(Arg(Args, 0));
		if (F) { F->Working.Overlays.RemoveAll([Uid](const FCEOverlay& O) { return O.Uid == Uid; }); F->bLooksDirty = true; }
		return FValue::Undefined();
	});
	Method(F4ee, TEXT("ReorderOverlay"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		if (FCEOverlay* O = F ? F->Working.FindOverlayByUid(V.ToInt(Arg(Args, 0))) : nullptr) { O->Priority = V.ToInt(Arg(Args, 1)); F->bLooksDirty = true; }
		return FValue::Undefined();
	});
	// LooksMenu presets: listed as its folder of .json files; loading applies one.
	Method(F4ee, TEXT("GetExternalFiles"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		TArray<FValue> Rows;
		const FString Dir = V.ToString(Arg(Args, 0));
		if (F)
		{
			for (const TPair<FString, int32>& Preset : F->Options.LooksPresets)
			{
				FObject* O = V.NewObject();
				V.Set(FValue::Object(O), TEXT("name"), FValue::String(Preset.Key + TEXT(".json")));
				V.Set(FValue::Object(O), TEXT("path"), FValue::String(Dir + Preset.Key + TEXT(".json")));
				V.Set(FValue::Object(O), TEXT("directory"), FValue::Bool(false));
				Rows.Add(FValue::Object(O));
			}
		}
		return FValue::Object(V.NewArray(Rows));
	});
	Method(F4ee, TEXT("LoadPreset"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const TSharedPtr<const FCEGameData> D = F ? F->GetData() : nullptr;
		if (!D) return FValue::Undefined();
		const FString Name = FPaths::GetBaseFilename(V.ToString(Arg(Args, 0)));
		const TPair<FString, int32>* Found = F->Options.LooksPresets.FindByPredicate([&](const TPair<FString, int32>& P) { return P.Key.Equals(Name, ESearchCase::IgnoreCase); });
		if (!Found) return FValue::Undefined();
		F->Working = CEWorld::ApplyLooksPreset(*D, F->Working, D->GetLooksPresets()[Found->Value]);
		F->LooksPresetIndex = int32(Found - F->Options.LooksPresets.GetData());
		F->PresetIndex = -1;
		F->bLooksDirty = true;
		// (The movie doesn't read the face again after a load.)
		F->LooksSyncRegions(false);
		F->LooksSetWeightPoint();
		return FValue::Undefined();
	});
	// Saving: the character as it is now, as a preset file in this setup's Saved folder (the name typed is the file's;
	// the movie lists the folder again after).
	Method(F4ee, TEXT("SavePreset"), [Live](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FCEFrontEnd* F = Live();
		const TSharedPtr<const FCEGameData> D = F ? F->GetData() : nullptr;
		if (!D) return FValue::Bool(false);
		const FString Name = FPaths::GetBaseFilename(V.ToString(Arg(Args, 0)));
		FString Error;
		const int32 Index = D->SaveLooksPreset(CEWorld::MakeLooksPreset(F->Working, Name), Error);
		if (Index == INDEX_NONE)
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("LooksMenu: couldn't save preset '%s': %s"), *Name, *Error);
			return FValue::Bool(false);
		}
		const FString Saved = D->GetLooksPresets()[Index].Name;
		TArray<TPair<FString, int32>>& List = F->Options.LooksPresets;
		if (!List.ContainsByPredicate([&](const TPair<FString, int32>& P) { return P.Value == Index; }))
		{
			List.Emplace(Saved, Index);
			List.Sort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B) { return A.Key < B.Key; });
		}
		F->LooksPresetIndex = List.IndexOfByPredicate([&](const TPair<FString, int32>& P) { return P.Value == Index; });
		return FValue::Bool(true);
	});
	// What it sends once a change has settled: the character as it is now goes to the server.
	for (const TCHAR* Update : { TEXT("UpdateBodyMorphs"), TEXT("UpdateOverlays"), TEXT("UpdateSkinOverride") })
	{
		Method(F4ee, Update, [Live](FVm&, const FValue&, TArrayView<const FValue>) { if (FCEFrontEnd* F = Live()) F->bLooksDirty = true; return FValue::Undefined(); });
	}
	// (Copying LooksMenu's data between the creation menu's two bodies, typed text: this engine edits the one.)
	for (const TCHAR* Quiet : { TEXT("CloneSkinOverride"), TEXT("CloneBodyMorphs"), TEXT("CloneOverlays"), TEXT("AllowTextInput") })
	{
		Method(F4ee, Quiet, [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Undefined(); });
	}
	Vm.ReportError(TEXT("LooksMenu code objects"));

	// Set up as the game does: platform, the face, who, how far it goes (new character: sex too), the body, ready.
	Vm.CallMethod(Menu, TEXT("SetPlatform"), { FValue::Int(0), FValue::Bool(false) }, true);
	LooksSyncRegions(true);
	Vm.Set(Menu, TEXT("currentActor"), FValue::Int(0));
	Vm.Set(Menu, TEXT("isFemale"), FValue::Bool(Working.bFemale));
	Vm.Set(Menu, TEXT("characterPresetCount"), FValue::Number(Options.Presets.Num()));
	Vm.Set(Menu, TEXT("editMode"), FValue::Int(bCharGenNewGame ? 0 : 3));
	Vm.Set(Menu, TEXT("menuMode"), FValue::Int(ModeStart));
	LooksSetWeightPoint();
	// The list panel a little bigger (its right edge and middle where they were): body slider names (BodyTalk's
	// "28BTChubbyArm") are shrunk into the 70 units the movie leaves them beside a slider.
	if (const float Scale = FMath::Clamp(CVarCharGenPanelScale.GetValueOnGameThread(), 0.5f, 2.f); Scale != 1.f)
	{
		const FValue Panel = Vm.Get(Menu, TEXT("FeaturePanel_mc"));
		if (Panel.IsObject())
		{
			const double X = Vm.ToNumber(Vm.Get(Panel, TEXT("x"))), Y = Vm.ToNumber(Vm.Get(Panel, TEXT("y")));
			const double W = Vm.ToNumber(Vm.Get(Panel, TEXT("width"))), H = Vm.ToNumber(Vm.Get(Panel, TEXT("height")));
			const double SX = Vm.ToNumber(Vm.Get(Panel, TEXT("scaleX"))), SY = Vm.ToNumber(Vm.Get(Panel, TEXT("scaleY")));
			Vm.Set(Panel, TEXT("scaleX"), FValue::Number(SX * Scale));
			Vm.Set(Panel, TEXT("scaleY"), FValue::Number(SY * Scale));
			Vm.Set(Panel, TEXT("x"), FValue::Number(X - W * (Scale - 1.f)));
			Vm.Set(Panel, TEXT("y"), FValue::Number(Y - H * (Scale - 1.f) * 0.5));
			UE_LOG(LogCommonwealth, Log, TEXT("LooksMenu: list panel x%.2f (%.0f x %.0f at %.0f, %.0f)"), Scale, W, H, X, Y);
		}
		Vm.ReportError(TEXT("LooksMenu panel scale"));
	}
	Vm.Set(Menu, TEXT("loading"), FValue::Bool(false));
	Vm.ReportError(TEXT("LooksMenu set up"));
	FValue EventClass;
	if (Vm.FindGlobal(TEXT("flash.events::Event"), EventClass))
	{
		const FValue EventArgs[] = { FValue::String(TEXT("F4EE::Initialized")) };
		const FValue Event = Vm.Construct(EventClass, EventArgs);
		const FValue DispatchArgs[] = { Event };
		Vm.CallMethod(Root, TEXT("dispatchEvent"), DispatchArgs, true);
		Vm.ReportError(TEXT("LooksMenu F4EE::Initialized"));
	}
	Menus->SetKeyHook(LooksMenuName, [Live](const FKey& Key) { FCEFrontEnd* F = Live(); return F && F->LooksKey(Key); });
	Menus->SetOnClose(LooksMenuName, [Live]()
	{
		// Closed some other way: the screen goes too.
		if (FCEFrontEnd* F = Live()) { F->bLooksMovie = false; if (F->GetScreen() == EScreen::CharGen) F->Hide(); }
	});
	UE_LOG(LogCommonwealth, Log, TEXT("LooksMenu: the game's character creation menu (%d face regions, %d body sliders, %d overlays, %d skins, %d presets)"),
		Options.SculptRegions.Num(), Options.BodySliders.Num(), Options.Overlays.Num(), Options.Skins.Num(), Options.LooksPresets.Num());
	return true;
}

void FCEFrontEnd::CloseLooksMovie()
{
	if (!bLooksMovie) return;
	LooksShowHighlight(INDEX_NONE);
	bLooksMovie = false;
	if (bLooksDirty) { Apply(); bLooksDirty = false; }
	if (FCECustomMenus* Menus = Owner.IsValid() ? Owner->GetCustomMenus() : nullptr) Menus->Close(LooksMenuName);
}

void FCEFrontEnd::LooksSyncRegions(bool bRebuild)
{
	FMoviePlayer* P = LooksPlayer(Owner.Get());
	if (!P) return;
	FVm& Vm = P->GetVm();
	const FValue Menu = LooksMenuOf(*P);
	FArray* Actors = AsArray(Vm.Get(Menu, TEXT("FacialBoneRegions")));
	if (!Actors) return;
	FArray* List = Actors->Items.Num() ? AsArray(Actors->Items[0]) : nullptr;
	bRebuild |= !List || List->Items.Num() != Options.SculptRegions.Num();
	if (bRebuild)
	{
		List = Vm.NewArray();
		Actors->Items.SetNum(1);
		Actors->Items[0] = FValue::Object(List);
	}
	for (int32 r = 0; r < Options.SculptRegions.Num(); ++r)
	{
		const FCECharGenSculptRegion& R = Options.SculptRegions[r];
		const FValue O = bRebuild ? FValue::Object(Vm.NewObject()) : List->Items[r];
		const FCEFaceRegion Now = Working.GetFaceRegion(R.Id);
		const FCECharGenFaceGroup* Group = Options.FaceGroups.IsValidIndex(R.FaceGroup) ? &Options.FaceGroups[R.FaceGroup] : nullptr;
		const int32 Preset = Group ? CEWorld::GetFacePreset(*Group, Working) : INDEX_NONE;
		Vm.Set(O, TEXT("presetIndex"), FValue::Number(Preset == INDEX_NONE ? NoIndex : double(Preset)));
		Vm.Set(O, TEXT("presetIntensity"), FValue::Number(Group && Preset != INDEX_NONE ? Working.GetMorph(Group->Keys[Preset]) : 1.0));
		if (bRebuild)
		{
			Vm.Set(O, TEXT("regionID"), FValue::Number(R.Id));
			Vm.Set(O, TEXT("name"), FValue::String(R.Name));
			Vm.Set(O, TEXT("headPart"), FValue::Int(R.HeadPart));
			Vm.Set(O, TEXT("associatedPresetGroup"), Group ? FValue::String(Group->Name) : FValue::Null());
			Vm.Set(O, TEXT("presetCount"), FValue::Number(Group ? Group->Keys.Num() : 0));
			Vm.Set(O, TEXT("presetsSupportIntensity"), FValue::Bool(Group != nullptr));
			Vm.Set(O, TEXT("isSlider"), FValue::Bool(R.Sliders.Num() > 0));
			Vm.Set(O, TEXT("banterFlavor"), FValue::Int(0));
			List->Items.Add(O);
		}
		// Its axes: the bones' (stick and keys as the game maps them: move X Y Z, turn X, size), then its sliders on what's left.
		TArray<FValue> Axes;
		TSet<int32> Used;
		for (int32 a = 0; a < 7; ++a)
		{
			if (!R.bAxis[a]) continue;
			const FValue A = FValue::Object(Vm.NewObject());
			Vm.Set(A, TEXT("buttonMapping"), FValue::Int(a));
			Vm.Set(A, TEXT("axisIndex"), FValue::Int(a));
			Vm.Set(A, TEXT("isScalingAxis"), FValue::Bool(true));
			Vm.Set(A, TEXT("axisScalingValue"), FValue::Number(a < 3 ? Now.Position[a] : a < 6 ? Now.Rotation[a - 3] : Now.Scale));
			Vm.Set(A, TEXT("isSlider"), FValue::Bool(false));
			Vm.Set(A, TEXT("axisSliderValue"), FValue::Number(0));
			Used.Add(a);
			Axes.Add(A);
		}
		for (int32 s = 0; s < R.Sliders.Num(); ++s)
		{
			int32 Mapping = INDEX_NONE;
			for (const int32 M : SliderMappings) if (!Used.Contains(M)) { Mapping = M; break; }
			if (Mapping == INDEX_NONE) break;
			Used.Add(Mapping);
			const FValue A = FValue::Object(Vm.NewObject());
			Vm.Set(A, TEXT("buttonMapping"), FValue::Int(Mapping));
			Vm.Set(A, TEXT("axisIndex"), FValue::Int(SliderAxisBase + s));
			Vm.Set(A, TEXT("isScalingAxis"), FValue::Bool(false));
			Vm.Set(A, TEXT("axisScalingValue"), FValue::Number(0));
			Vm.Set(A, TEXT("isSlider"), FValue::Bool(true));
			Vm.Set(A, TEXT("axisSliderValue"), FValue::Number(Working.GetMorph(R.Sliders[s])));
			Axes.Add(A);
		}
		Vm.Set(O, TEXT("axisArray"), FValue::Object(Vm.NewArray(Axes)));
	}
	Vm.ReportError(TEXT("LooksMenu face regions"));
}

void FCEFrontEnd::LooksSetWeightPoint()
{
	FMoviePlayer* P = LooksPlayer(Owner.Get());
	if (!P) return;
	const float Sum = FMath::Max(Working.Weights.X + Working.Weights.Y + Working.Weights.Z, 1e-4f);
	const FVector2D At = TriangleThin * (Working.Weights.X / Sum) + TriangleMuscular * (Working.Weights.Y / Sum) + TriangleLarge * (Working.Weights.Z / Sum);
	FVm& Vm = P->GetVm();
	Vm.CallMethod(LooksMenuOf(*P), TEXT("SetWeightPoint"), { FValue::Number(At.X), FValue::Number(At.Y) }, true);
	Vm.ReportError(TEXT("LooksMenu SetWeightPoint"));
}

bool FCEFrontEnd::LooksKey(const FKey& Key)
{
	FMoviePlayer* P = LooksPlayer(Owner.Get());
	if (!P) return false;
	const int32 Mode = LooksMode();
	// Naming a preset: the text field has the keys (the movie hears Enter and Escape itself).
	if (Mode == ModePresetName) return false;
	FVm& Vm = P->GetVm();
	const FValue Menu = LooksMenuOf(*P);
	auto Event = [&](const TCHAR* Name)
	{
		// As the game sends them: down, then up (which is when the movie acts).
		for (const bool bDown : { true, false })
		{
			Vm.CallMethod(Menu, TEXT("ProcessUserEvent"), { FValue::String(Name), FValue::Bool(bDown) }, true);
			// (Its preset-naming mode has no table of its own: what it throws there means nothing.)
			if (Vm.HasError()) Vm.TakeError();
		}
	};
	// The mouse on the face (not the panel): a click in the face picks the region under it to sculpt (as Accept);
	// in sculpting, a drag moves it (TickLooksMovie) and the wheel slides it in and out.
	if (Key == EKeys::LeftMouseButton)
	{
		if (!bLooksCursorOnFace) return false;
		if (Mode == ModeFace && LooksHover != INDEX_NONE) { Event(TEXT("Accept")); return true; }
		if (Mode == ModeSculpt) { bLooksDragging = true; LooksDragFrom = LooksCursor; return true; }
		return false;
	}
	if (Key == EKeys::MouseScrollUp || Key == EKeys::MouseScrollDown)
	{
		if (Mode != ModeSculpt) return false;
		Vm.CallMethod(Menu, TEXT("SculptModeMouseWheel"), { FValue::Number(Key == EKeys::MouseScrollUp ? 1.0 : -1.0) }, true);
		if (Vm.HasError()) Vm.ReportError(TEXT("LooksMenu wheel"));
		return true;
	}
	const bool bSliders = Mode == ModeBodyAdvanced || Mode == ModeOverlay || Mode == ModeOverlayTransform || Mode == ModeCustomColor;
	// Enter is Done, and confirms a list's pick (the list hears the key); Escape and Tab back out (the menu never closes
	// on them: Done does that).
	if (Key == EKeys::Enter) { Event(TEXT("Done")); return false; }
	if (Key == EKeys::Escape || Key == EKeys::Tab) { Event(TEXT("Cancel")); return true; }
	if (Key == EKeys::E)
	{
		// In a list of choices, E picks as Enter does.
		if (Mode == ModeFeature || Mode == ModeCategory) { P->KeyDown(13, 13, false, false, false); P->KeyUp(13, 13, false, false, false); }
		else Event(TEXT("Accept"));
		return true;
	}
	// The arrows: up and down move along a list; left and right move a slider (the movie hears those keys itself).
	if (Key == EKeys::Up || Key == EKeys::Down) return false;
	if (Key == EKeys::Left || Key == EKeys::Right)
	{
		if (bSliders) return false;
		Event(Key == EKeys::Left ? TEXT("Left") : TEXT("Right"));
		return true;
	}
	struct FName2 { FKey Key; const TCHAR* Event; };
	static const FName2 Named[] = {
		{ EKeys::A, TEXT("KeyLeft") }, { EKeys::D, TEXT("KeyRight") }, { EKeys::W, TEXT("KeyUp") }, { EKeys::S, TEXT("KeyDown") },
		{ EKeys::F, TEXT("F") }, { EKeys::B, TEXT("B") }, { EKeys::X, TEXT("X") }, { EKeys::R, TEXT("R") }, { EKeys::T, TEXT("T") },
		{ EKeys::C, TEXT("C") }, { EKeys::Q, TEXT("Q") }, { EKeys::SpaceBar, TEXT("Space") },
	};
	for (const FName2& N : Named)
	{
		if (Key == N.Key) { Event(N.Event); return true; }
	}
	return false;
}

int32 FCEFrontEnd::LooksPick(const FVector2f& Cursor, const FVector2f& StageSize, float Reach) const
{
	ACEPlayerController* PC = Owner.Get();
	const ACECharacter* Body = GetBody();
	USkeletalMeshComponent* Mesh = Body ? Body->GetMesh() : nullptr;
	if (!PC || !Mesh || !PC->PlayerCameraManager || !GEngine || !GEngine->GameViewport || StageSize.X <= 0.f || StageSize.Y <= 0.f) return INDEX_NONE;
	if (Mesh->GetBoneIndex(TEXT("Head")) == INDEX_NONE) return INDEX_NONE;
	// The stage on the screen as SSwfView lays it: whole, as large as fits, centred.
	FVector2D ViewSize;
	GEngine->GameViewport->GetViewportSize(ViewSize);
	const FVector2f View(ViewSize);
	const float Scale = FMath::Min(View.X / StageSize.X, View.Y / StageSize.Y);
	if (Scale <= 0.f) return INDEX_NONE;
	const FVector2f At = (View - StageSize * Scale) * 0.5f + Cursor * Scale;
	const FVector Forward = PC->PlayerCameraManager->GetCameraRotation().Vector();
	const FTransform Head = Mesh->GetSocketTransform(TEXT("Head"), RTS_World);
	// Each face bone the regions move, where it shows, if it's on the side of the head facing the camera.
	TMap<FName, float> Distances;
	int32 Behind = 0;
	for (const TPair<FName, FTransform>& Rest : LooksFaceRest)
	{
		const FVector World = LooksFaceBoneAt(*Mesh, Rest.Key, Rest.Value, Head);
		if (FVector::DotProduct((World - Head.GetLocation()).GetSafeNormal(), Forward) > 0.3) { ++Behind; continue; }
		FVector2D Shown;
		if (!UGameplayStatics::ProjectWorldToScreen(PC, World, Shown, true)) continue;
		Distances.Add(Rest.Key, FVector2f::Distance(FVector2f(Shown), At) / Scale);
		if (CVarCharGenPickDebug.GetValueOnGameThread())
		{
			DrawDebugPoint(PC->GetWorld(), World, 6.f, FColor::Green, false, 0.f, SDPG_Foreground);
			static const FName Logged[] = { TEXT("bone_C_Nose"), TEXT("bone_C_MouthTop"), TEXT("bone_C_Chin"), TEXT("bone_L_Eye"), TEXT("bone_C_ForeheadMid") };
			for (const FName& L : Logged) if (Rest.Key == L) UE_LOG(LogCommonwealth, Log, TEXT("LooksMenu pick: %s at %s (cursor %s)"), *L.ToString(), *Shown.ToString(), *At.ToString());
		}
	}
	static bool bTold = false;
	if (Distances.IsEmpty() && !bTold)
	{
		bTold = true;
		UE_LOG(LogCommonwealth, Warning, TEXT("LooksMenu: no face bones to pick (%d known, %d facing away)"), LooksFaceRest.Num(), Behind);
	}
	return CEWorld::PickFaceRegion(Options.SculptRegions, Distances, Reach);
}

FVector FCEFrontEnd::LooksFaceBoneAt(const USkeletalMeshComponent& Mesh, const FName& Bone, const FTransform& Rest, const FTransform& Head) const
{
	const FName Live(*(TEXT("skin_") + Bone.ToString()));
	if (Mesh.GetBoneIndex(Live) != INDEX_NONE) return Mesh.GetSocketLocation(Live);
	return (Rest * Head).GetLocation();
}

void FCEFrontEnd::LooksBuildFaceRest()
{
	bLooksFaceRestTried = true;
	LooksFaceRest.Reset();
	const TSharedPtr<const FCEGameData> Data = GetData();
	UCEWorldSubsystem* World = Owner.IsValid() && Owner->GetGameInstance() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Data || !Cache) return;
	FCEActorLook Look;
	FString Error;
	if (!CEWorld::ResolveLook(*Data, Working, Look, Error)) return;
	const FString Skeleton = CEWorld::FaceBonesSkeleton(*Data, Look.Skeleton, Working.bFemale);
	if (Skeleton.IsEmpty()) return;
	FCEAssetLoadStats Stats;
	Cache->LoadActorModels({ Skeleton }, Stats);
	const FCEActorModel* Model = Cache->FindActorModel(Skeleton);
	if (!Model) return;
	auto ToUnreal = [](const FNifTransform& T) { return CEWorld::ToUnrealTransform(T.Rotation, T.Translation, T.Scale); };
	const FNifNode* HeadNode = Model->Nodes.FindByPredicate([](const FNifNode& N) { return N.Name.Equals(TEXT("Head"), ESearchCase::IgnoreCase); });
	if (!HeadNode) return;
	const FTransform Head = ToUnreal(HeadNode->World);
	TSet<FName> Wanted;
	for (const FCECharGenSculptRegion& R : Options.SculptRegions) Wanted.Append(R.Bones);
	// (The skeleton's nodes are "skin_bone_C_Nose" where the regions say "bone_C_Nose".)
	for (const FNifNode& N : Model->Nodes)
	{
		const FName Name(N.Name.StartsWith(TEXT("skin_"), ESearchCase::IgnoreCase) ? *N.Name.RightChop(5) : *N.Name);
		if (Wanted.Contains(Name) && !LooksFaceRest.Contains(Name)) LooksFaceRest.Add(Name, ToUnreal(N.World).GetRelativeTransform(Head));
	}
	UE_LOG(LogCommonwealth, Log, TEXT("LooksMenu: %d of %d face bones placed from %s"), LooksFaceRest.Num(), Wanted.Num(), *Skeleton);
}

void FCEFrontEnd::LooksShowHighlight(int32 Region)
{
	ACECharacter* Body = GetBody();
	if (!Body) return;
	USkeletalMeshComponent* Mesh = Body->GetMesh();
	const float Radius = CVarCharGenHighlightRadius.GetValueOnGameThread();
	if (!Options.SculptRegions.IsValidIndex(Region) || !Mesh || Radius <= 0.f || Mesh->GetBoneIndex(TEXT("Head")) == INDEX_NONE)
	{
		Body->SetHeadHighlight(nullptr);
		return;
	}
	UMaterialInstanceDynamic* Mid = LooksHighlight.Get();
	if (!Mid)
	{
		UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_FaceHighlight.M_CE_FaceHighlight"));
		if (!Base)
		{
			static bool bTold = false;
			if (!bTold) UE_LOG(LogCommonwealth, Warning, TEXT("LooksMenu: M_CE_FaceHighlight is missing (run Scripts/CreateMaterials.ps1 -Only make_face_highlight)"));
			bTold = true;
			return;
		}
		Mid = UMaterialInstanceDynamic::Create(Base, Body);
		Mid->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.75f, 1.f, 0.8f, CVarCharGenHighlightStrength.GetValueOnGameThread()));
		LooksHighlight = Mid;
	}
	// Each of the region's bones where it is on the head now (as picking places them), the glow around it.
	const FTransform Head = Mesh->GetSocketTransform(TEXT("Head"), RTS_World);
	int32 Lit = 0;
	for (const FName& Bone : Options.SculptRegions[Region].Bones)
	{
		const FTransform* Rest = LooksFaceRest.Find(Bone);
		if (!Rest || Lit >= 16) continue;
		const FVector At = LooksFaceBoneAt(*Mesh, Bone, *Rest, Head);
		Mid->SetVectorParameterValue(*FString::Printf(TEXT("P%d"), Lit++), FLinearColor(float(At.X), float(At.Y), float(At.Z), Radius));
	}
	for (int32 i = Lit; i < 16; ++i) Mid->SetVectorParameterValue(*FString::Printf(TEXT("P%d"), i), FLinearColor(0.f, 0.f, 0.f, 0.f));
	Body->SetHeadHighlight(Lit ? Mid : nullptr);
}

void FCEFrontEnd::LooksFitSliderNames(FVm& Vm, const FValue& Menu)
{
	// The movie gives a slider row's name 70 units (and resets it each time the row is filled); long ones (BodyTalk's,
	// CBBE's) are shrunk to fit. The slider starts Room further right, its right end where it was, the name widened.
	const double Room = FMath::Clamp(CVarCharGenSliderNameRoom.GetValueOnGameThread(), 0.f, 100.f);
	const FValue Panel = Vm.Get(Menu, TEXT("FeaturePanel_mc"));
	const FValue ListClip = Panel.IsObject() ? Vm.Get(Panel, TEXT("List_mc")) : FValue();
	// (BSScrollingList keeps its rows in EntryHolder_mc.)
	const FValue List = ListClip.IsObject() ? Vm.Get(ListClip, TEXT("EntryHolder_mc")) : FValue();
	if (!List.IsObject()) { if (Vm.HasError()) Vm.TakeError(); return; }
	const int32 Count = Vm.ToInt(Vm.Get(List, TEXT("numChildren")));
	for (int32 i = 0; i < Count && !Vm.HasError(); ++i)
	{
		const FValue Entry = Vm.CallMethod(List, TEXT("getChildAt"), { FValue::Int(i) }, true);
		if (!Entry.IsObject()) continue;
		const FValue Slider = Vm.Get(Entry, TEXT("Slider_mc"));
		const FValue Text = Vm.Get(Entry, TEXT("textField"));

		if (!Slider.IsObject() || !Text.IsObject()) continue;
		// Where the movie put the slider, kept on the row the first time.
		// Scaled as a whole through its transform: the slider component's own width and scaleX resize its track alone,
		// leaving its arrows behind.
		const FValue Transform = Vm.Get(Slider, TEXT("transform"));
		const FValue Matrix = Transform.IsObject() ? Vm.Get(Transform, TEXT("matrix")) : FValue();
		if (!Matrix.IsObject()) continue;
		FValue X0 = Vm.Get(Entry, TEXT("ceSliderX")), W0 = Vm.Get(Entry, TEXT("ceSliderW")), A0 = Vm.Get(Entry, TEXT("ceSliderA"));
		if (X0.IsUndefined())
		{
			X0 = Vm.Get(Matrix, TEXT("tx"));
			A0 = Vm.Get(Matrix, TEXT("a"));
			W0 = Vm.Get(Slider, TEXT("width"));
			Vm.Set(Entry, TEXT("ceSliderX"), X0);
			Vm.Set(Entry, TEXT("ceSliderW"), W0);
			Vm.Set(Entry, TEXT("ceSliderA"), A0);
		}
		const double Width0 = Vm.ToNumber(W0);
		if (Width0 - Room <= 20.0) continue;
		const double X = Vm.ToNumber(X0) + Room, A = Vm.ToNumber(A0) * (Width0 - Room) / Width0;
		if (FMath::Abs(Vm.ToNumber(Vm.Get(Matrix, TEXT("tx"))) - X) > 0.01 || FMath::Abs(Vm.ToNumber(Vm.Get(Matrix, TEXT("a"))) - A) > 1e-4)
		{
			Vm.Set(Matrix, TEXT("tx"), FValue::Number(X));
			Vm.Set(Matrix, TEXT("a"), FValue::Number(A));
			Vm.Set(Transform, TEXT("matrix"), Matrix);
		}
		// The name: only on rows showing a slider (the movie's 70 then), up to the slider.
		if (!Vm.ToBoolean(Vm.Get(Slider, TEXT("visible")))) continue;
		const double Width = Vm.ToNumber(Vm.Get(Text, TEXT("width")));
		if (Width >= 69.5 && Width <= 70.5 && Room > 0.0) Vm.Set(Text, TEXT("width"), FValue::Number(70.0 + Room));
	}
	if (Vm.HasError()) Vm.ReportError(TEXT("LooksMenu slider names"));
}

void FCEFrontEnd::TickLooksMovie(float DeltaSeconds)
{
	FMoviePlayer* P = LooksPlayer(Owner.Get());
	if (!P) { bLooksMovie = false; return; }
	if (bLooksClosing)
	{
		bLooksClosing = false;
		Hide();
		return;
	}
	FVm& Vm = P->GetVm();
	const FValue Menu = LooksMenuOf(*P);
	LooksFitSliderNames(Vm, Menu);
	// The cursor follows the mouse (the movie hides it over its panel); ce.CharGen.Cursor puts it somewhere (tests).
	const FVector2f Stage = P->GetMovie()->StageSize;
	const int32 Mode = LooksMode();
	bool bHeld = FSlateApplication::IsInitialized() && FSlateApplication::Get().GetPressedMouseButtons().Contains(EKeys::LeftMouseButton);
	if (Stage.X > 0.f && Stage.Y > 0.f)
	{
		FVector2f M = P->GetMousePosition();
		TArray<FString> Forced;
		CVarCharGenCursor.GetValueOnGameThread().ParseIntoArray(Forced, TEXT(","));
		if (Forced.Num() >= 2)
		{
			M = FVector2f(FCString::Atof(*Forced[0]) * Stage.X, FCString::Atof(*Forced[1]) * Stage.Y);
			bHeld = Forced.Num() >= 3 && FCString::Atoi(*Forced[2]) != 0;
		}
		Vm.CallMethod(Menu, TEXT("SetCursorPosition"), { FValue::Number(M.X / Stage.X), FValue::Number(M.Y / Stage.Y) }, true);
		if (Vm.HasError()) Vm.TakeError();
		LooksCursor = M;
		// On the face: not over the panel (where the list has the mouse) nor the button hints.
		const bool bWasOnFace = bLooksCursorOnFace;
		bLooksCursorOnFace = true;
		for (const TCHAR* Part : { TEXT("FeaturePanel_mc"), TEXT("ButtonHintBar_mc"), TEXT("WeightTriangle_mc") })
		{
			// (The weight triangle is the body's, there but faded out otherwise.)
			if (FCString::Strcmp(Part, TEXT("WeightTriangle_mc")) == 0 && Mode != ModeBody) continue;
			const FValue Clip = Vm.Get(Menu, Part);
			if (!Clip.IsObject() || !Vm.ToBoolean(Vm.Get(Clip, TEXT("visible"))) || Vm.ToNumber(Vm.Get(Clip, TEXT("alpha"))) <= 0.0) continue;
			const FValue Hit = Vm.CallMethod(Clip, TEXT("hitTestPoint"), { FValue::Number(M.X), FValue::Number(M.Y), FValue::Bool(false) }, true);
			if (Vm.HasError()) Vm.TakeError();
			else if (Vm.ToBoolean(Hit)) bLooksCursorOnFace = false;
		}
		if (bWasOnFace != bLooksCursorOnFace) UE_LOG(LogCommonwealth, Verbose, TEXT("LooksMenu: cursor %s"), bLooksCursorOnFace ? TEXT("on the face") : TEXT("over the menu"));
		// Picking: in the face's mode the region under the cursor is the one chosen (the movie keeps the last one when
		// the cursor leaves the face). Not for the barber's chair (hair alone).
		const int32 EditMode = Vm.ToInt(Vm.Get(Menu, TEXT("editMode")));
		if (Vm.HasError()) Vm.TakeError();
		if (Mode == ModeFace && EditMode != 2)
		{
			if (!bLooksFaceRestTried) LooksBuildFaceRest();
			const double Radius = Vm.ToNumber(Vm.Get(Menu, TEXT("cursorRadius")));
			if (Vm.HasError()) Vm.TakeError();
			const float Reach = FMath::Max(40.f, float(Radius) * 3.f);
			const int32 Hover = bLooksCursorOnFace ? LooksPick(M, Stage, Reach) : INDEX_NONE;
			if (Hover != LooksHover)
			{
				LooksHover = Hover;
				UE_LOG(LogCommonwealth, Verbose, TEXT("LooksMenu: pointing at %s"), Options.SculptRegions.IsValidIndex(Hover) ? *Options.SculptRegions[Hover].Name : TEXT("nothing"));
				const double Id = Options.SculptRegions.IsValidIndex(Hover) ? double(Options.SculptRegions[Hover].Id) : double(MAX_uint32);
				Vm.Set(Menu, TEXT("currentBoneRegionID"), FValue::Number(Id));
				if (Vm.HasError()) Vm.ReportError(TEXT("LooksMenu pick"));
			}
		}
		else LooksHover = INDEX_NONE;
		// Lit on the face: the region pointed at, else the one the movie has chosen (picked in its list, or being sculpted).
		uint32 LitId = MAX_uint32;
		if (Mode == ModeFace && EditMode != 2)
		{
			LitId = Options.SculptRegions.IsValidIndex(LooksHover) ? Options.SculptRegions[LooksHover].Id : LooksRegion;
			LooksLitId = LitId;
		}
		else if (Mode == ModeSculpt) LitId = LooksRegion != MAX_uint32 ? LooksRegion : LooksLitId;
		const int32 Lit = LitId == MAX_uint32 ? INDEX_NONE : Options.SculptRegions.IndexOfByPredicate([LitId](const FCECharGenSculptRegion& R) { return R.Id == LitId; });
		if (Lit != INDEX_NONE && !bLooksFaceRestTried) LooksBuildFaceRest();
		LooksShowHighlight(Lit);
	}
	// Sculpting by dragging: the cursor's movement (a fifth of the stage's height across the whole range).
	if (bLooksDragging)
	{
		if (!bHeld || Mode != ModeSculpt) bLooksDragging = false;
		else
		{
			const FVector2f Delta = (LooksCursor - LooksDragFrom) / FMath::Max(1.f, Stage.Y / 36.f);
			LooksDragFrom = LooksCursor;
			if (!Delta.IsNearlyZero())
			{
				Vm.CallMethod(Menu, TEXT("SculptModeLStickMouse"), { FValue::Number(Delta.X), FValue::Number(Delta.Y) }, true);
				if (Vm.HasError()) Vm.ReportError(TEXT("LooksMenu drag"));
			}
		}
	}
	// The view: the face while it's being worked on, else the whole body.
	if (Mode == ModeFace || Mode == ModeSculpt || Mode == ModeHair || Mode == ModeFeature || Mode == ModeCategory || Mode == ModeCustomColor) bFace = true;
	else if (Mode == ModeBody || (Mode >= ModeBodyAdvanced && Mode <= ModeSkin)) bFace = false;
	// Changes go to the server now and then (a drag changes them every frame).
	const double Now = FPlatformTime::Seconds();
	if (bLooksDirty && Now - LooksSentAt > 0.08)
	{
		Apply();
		bLooksDirty = false;
		LooksSentAt = Now;
	}
}
