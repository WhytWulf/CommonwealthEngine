// SPDX-License-Identifier: MIT
#include "CECustomMenus.h"

#include "CEData/DataVfs.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CESamMenu.h"
#include "CEFrontEnd.h"
#include "CEUI/As3Player.h"
#include "CEUI/SwfView.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CommonwealthEngine.h"
#include "Containers/Ticker.h"
#include "HAL/IConsoleManager.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/SCompoundWidget.h"

using namespace CEUI::As3;
using CEScript::FScriptValue;

namespace
{
	TAutoConsoleVariable<int32> CVarTrace(TEXT("ce.UI.TraceCustomMenus"), 0,
		TEXT("Logs what passes between scripts and mods' custom menus (UI.Get/Set/Invoke, external events, global calls)."));

	// The game's menu flags (F4SE MenuData.menuFlags).
	constexpr int32 FlagPausesGame = 0x01, FlagUsesCursor = 0x04, FlagUsesMenuContext = 0x08, FlagModal = 0x10;

	TSharedPtr<const FCEGameData> DataOf(const ACEPlayerController* PC)
	{
		UGameInstance* Instance = PC ? PC->GetGameInstance() : nullptr;
		UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	UCEScriptSubsystem* ScriptsOf(const ACEPlayerController* PC)
	{
		return PC && PC->GetWorld() && PC->HasAuthority() ? PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	}

	/** Runs on the game thread's next tick (out of the movie's script, as F4SE queues these for Papyrus). */
	void Later(TFunction<void()> Work)
	{
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Work = MoveTemp(Work)](float) { Work(); return false; }));
	}

	FString MoviePath(FString Path)
	{
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		if (!Path.EndsWith(TEXT(".swf"), ESearchCase::IgnoreCase)) Path += TEXT(".swf");
		if (!Path.StartsWith(TEXT("Interface/"), ESearchCase::IgnoreCase)) Path = TEXT("Interface/") + Path;
		return Path;
	}

	// ---------------------------------------------------------------------------------------- values both ways

	FValue ToFlash(FVm& Vm, const FScriptValue& V, const UCEScriptSubsystem* Scripts)
	{
		using EType = FScriptValue::EType;
		switch (V.Type)
		{
		case EType::Int: return FValue::Int(V.Int);
		case EType::Float: return FValue::Number(V.Float);
		case EType::Bool: return FValue::Bool(V.Bool);
		case EType::String: return FValue::String(V.String);
		case EType::Object: return FValue::Int(Scripts ? Scripts->FullFormIdOf(V) : 0);
		case EType::Array:
		{
			// As F4SE gives arrays to menus: structs (and arrays) in them each as {__var__: value}.
			TArray<FValue> Items;
			if (V.Array)
			{
				for (const FScriptValue& I : V.Array->Items)
				{
					const FValue Item = ToFlash(Vm, I, Scripts);
					if (I.Type == EType::Struct || I.Type == EType::Array)
					{
						FObject* Wrapper = Vm.NewObject();
						Vm.Set(FValue::Object(Wrapper), TEXT("__var__"), Item);
						Items.Add(FValue::Object(Wrapper));
					}
					else Items.Add(Item);
				}
			}
			return FValue::Object(Vm.NewArray(Items));
		}
		case EType::Struct:
		{
			// As F4SE gives structs: {__struct__: {__type__: "Script#Struct", __data__: {member: value...}}}.
			FObject* Data = Vm.NewObject();
			FObject* Inner = Vm.NewObject();
			FObject* Outer = Vm.NewObject();
			if (V.Struct && V.Struct->Def)
			{
				for (const TPair<FName, int32>& M : V.Struct->Def->MemberIndex)
				{
					if (V.Struct->Members.IsValidIndex(M.Value)) Vm.Set(FValue::Object(Data), M.Key.ToString(), ToFlash(Vm, V.Struct->Members[M.Value], Scripts));
				}
				Vm.Set(FValue::Object(Inner), TEXT("__type__"), FValue::String(V.Struct->Def->Name.ToString()));
			}
			Vm.Set(FValue::Object(Inner), TEXT("__data__"), FValue::Object(Data));
			Vm.Set(FValue::Object(Outer), TEXT("__struct__"), FValue::Object(Inner));
			return FValue::Object(Outer);
		}
		default: return FValue::Undefined();
		}
	}

	FScriptValue ToScript(FVm& Vm, const FValue& V, UCEScriptSubsystem* Scripts, int32 Depth = 0)
	{
		switch (V.Type)
		{
		case EType::Boolean: return FScriptValue::MakeBool(V.B);
		case EType::Int: return FScriptValue::MakeInt(V.I);
		case EType::Number:
		{
			const double D = V.Num();
			// Whole numbers are what menus send as ids and counts; Papyrus casts them to a Float parameter.
			if (FMath::IsFinite(D) && D == FMath::FloorToDouble(D) && FMath::Abs(D) <= 2147483647.0) return FScriptValue::MakeInt(int32(D));
			// Form ids above 0x7FFFFFFF (light plugins' 0xFE...) come as uints: Papyrus has them as negative Ints.
			if (FMath::IsFinite(D) && D == FMath::FloorToDouble(D) && D > 0.0 && D <= 4294967295.0) return FScriptValue::MakeInt(int32(uint32(D)));
			return FScriptValue::MakeFloat(float(D));
		}
		case EType::String: return FScriptValue::MakeString(V.S);
		case EType::Object:
		{
			FObject* O = V.AsObject();
			if (O && O->Kind == EKind::Array && Depth < 8)
			{
				TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
				A->ElementType = TEXT("Var");
				for (const FValue& I : static_cast<FArray*>(O)->Items) A->Items.Add(ToScript(Vm, I, Scripts, Depth + 1));
				return FScriptValue::MakeArray(A);
			}
			// As F4SE takes them from menus: a form as {__type__, __handleLow__, __handleHigh__} (its id in the low
			// half), a Var as {__var__: value}.
			if (O && Vm.Has(V, TEXT("__handleLow__")) && Vm.Has(V, TEXT("__type__")))
			{
				const uint32 Id = uint32(int64(Vm.ToNumber(Vm.Get(V, TEXT("__handleLow__")))));
				return Scripts ? Scripts->FormValueOfFullId(Id, Vm.ToString(Vm.Get(V, TEXT("__type__")))) : FScriptValue();
			}
			if (O && Depth < 8 && Vm.Has(V, TEXT("__var__"))) return ToScript(Vm, Vm.Get(V, TEXT("__var__")), Scripts, Depth + 1);
			const FString Text = Vm.ToString(V);
			Vm.ReportError(TEXT("menu value"));
			return FScriptValue::MakeString(Text);
		}
		default: return FScriptValue();
		}
	}

	const FValue& ArgOf(TArrayView<const FValue> Args, int32 i) { static const FValue None; return Args.IsValidIndex(i) ? Args[i] : None; }
}

// ------------------------------------------------------------------------------------------------ the menu's widget

struct FCECustomMenus::FMenu
{
	FString Name;
	int32 Flags = 0;
	int32 Depth = 6;
	TUniquePtr<FMoviePlayer> Player;
	TSharedPtr<CEUI::SSwfView> View;
	TSharedPtr<SWidget> Widget;
	TFunction<bool(const FKey&)> KeyHook;
	TFunction<bool(const FCECustomMenus::FRawInput&)> RawHook;
	TFunction<void()> OnClose;
	bool TakesInput() const { return (Flags & (FlagUsesCursor | FlagUsesMenuContext | FlagModal)) != 0; }
};

namespace
{
	FCECustomMenus::FRawInput RawKey(const FKeyEvent& Event, bool bDown)
	{
		FCECustomMenus::FRawInput In;
		In.Key = Event.GetKey();
		In.KeyCode = Event.GetKeyCode() ? Event.GetKeyCode() : FCECustomMenus::KeyCodeOf(Event.GetKey());
		In.CharCode = Event.GetCharacter();
		In.bDown = bDown;
		In.bRepeat = Event.IsRepeat();
		In.bShift = Event.IsShiftDown();
		In.bCtrl = Event.IsControlDown();
		In.bAlt = Event.IsAltDown();
		return In;
	}
	FCECustomMenus::FRawInput RawButton(const FPointerEvent& Event, bool bDown)
	{
		FCECustomMenus::FRawInput In;
		In.Key = Event.GetEffectingButton();
		In.bDown = bDown;
		In.bShift = Event.IsShiftDown();
		In.bCtrl = Event.IsControlDown();
		In.bAlt = Event.IsAltDown();
		return In;
	}

	/** The movie's view, passing the mouse and keys to its player and ticking it. */
	class SCECustomMenu : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SCECustomMenu) {}
			SLATE_ARGUMENT(TSharedPtr<CEUI::SSwfView>, View)
		SLATE_END_ARGS()

		TWeakPtr<FCECustomMenus::FMenu> Menu;
		TFunction<void()> OnUnheardEscape;

		void Construct(const FArguments& InArgs)
		{
			View = InArgs._View;
			ChildSlot[View.ToSharedRef()];
		}

		virtual void Tick(const FGeometry& Geometry, const double Time, const float Delta) override
		{
			SCompoundWidget::Tick(Geometry, Time, Delta);
			if (FMoviePlayer* P = Player()) P->Tick(FMath::Min(Delta, 0.25f));
		}
		virtual bool SupportsKeyboardFocus() const override { return true; }

		virtual FReply OnMouseMove(const FGeometry&, const FPointerEvent& Event) override
		{
			FMoviePlayer* P = Player();
			if (!P) return FReply::Unhandled();
			P->MouseMove(View->AbsoluteToStage(Event.GetScreenSpacePosition()));
			return FReply::Handled();
		}
		virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			FMoviePlayer* P = Player();
			if (!P) return FReply::Unhandled();
			if (Raw(RawButton(Event, true))) return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
			if (Event.GetEffectingButton() == EKeys::LeftMouseButton)
			{
				P->MouseMove(View->AbsoluteToStage(Event.GetScreenSpacePosition()));
				// (The menu's host may take the click: LooksMenu's on the face, outside the movie.)
				if (const TSharedPtr<FCECustomMenus::FMenu> M = Menu.Pin(); M && M->KeyHook && M->KeyHook(EKeys::LeftMouseButton))
				{
					return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
				}
				P->MouseButton(true);
			}
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
		}
		virtual FReply OnMouseButtonUp(const FGeometry&, const FPointerEvent& Event) override
		{
			FMoviePlayer* P = Player();
			if (!P) return FReply::Unhandled();
			if (Raw(RawButton(Event, false))) return FReply::Handled();
			if (Event.GetEffectingButton() == EKeys::LeftMouseButton) P->MouseButton(false);
			else if (Event.GetEffectingButton() == EKeys::RightMouseButton)
			{
				// Flash has no right click of its own: mods' plugins call the menu's handler for it (Fast AddItem Menu,
				// Ultimate Outfit Menu).
				P->MouseMove(View->AbsoluteToStage(Event.GetScreenSpacePosition()));
				FVm& Vm = P->GetVm();
				const FValue Root = P->GetPath(TEXT("root1"));
				for (const TCHAR* Handler : { TEXT("requestRightClickProcess"), TEXT("requestFileAndItemCheck") })
				{
					if (Root.IsObject() && Vm.Has(Root, Handler)) { Vm.CallMethod(Root, Handler, {}); Vm.ReportError(TEXT("right click")); break; }
				}
			}
			return FReply::Handled();
		}
		virtual FReply OnMouseWheel(const FGeometry&, const FPointerEvent& Event) override
		{
			FMoviePlayer* P = Player();
			if (!P) return FReply::Unhandled();
			if (const TSharedPtr<FCECustomMenus::FMenu> M = Menu.Pin();
				M && M->KeyHook && Event.GetWheelDelta() != 0.f && M->KeyHook(Event.GetWheelDelta() > 0.f ? EKeys::MouseScrollUp : EKeys::MouseScrollDown))
			{
				return FReply::Handled();
			}
			P->MouseWheel(Event.GetWheelDelta());
			return FReply::Handled();
		}
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			FMoviePlayer* P = Player();
			if (!P) return FReply::Unhandled();
			if (Raw(RawKey(Event, true))) return FReply::Handled();
			if (const TSharedPtr<FCECustomMenus::FMenu> M = Menu.Pin(); M && M->KeyHook && !Event.IsRepeat() && M->KeyHook(Event.GetKey())) return FReply::Handled();
			const bool bHeard = P->KeyDown(Event.GetKeyCode(), Event.GetCharacter(), Event.IsShiftDown(), Event.IsControlDown(), Event.IsAltDown());
			if (!bHeard && Event.GetKey() == EKeys::Escape && !Event.IsRepeat() && OnUnheardEscape) OnUnheardEscape();
			return FReply::Handled();
		}
		virtual FReply OnKeyUp(const FGeometry&, const FKeyEvent& Event) override
		{
			FMoviePlayer* P = Player();
			if (!P) return FReply::Unhandled();
			if (Raw(RawKey(Event, false))) return FReply::Handled();
			P->KeyUp(Event.GetKeyCode(), Event.GetCharacter(), Event.IsShiftDown(), Event.IsControlDown(), Event.IsAltDown());
			return FReply::Handled();
		}
		virtual FReply OnKeyChar(const FGeometry&, const FCharacterEvent& Event) override
		{
			FMoviePlayer* P = Player();
			if (!P) return FReply::Unhandled();
			FCECustomMenus::FRawInput In;
			In.CharCode = uint32(Event.GetCharacter());
			In.bChar = true;
			In.bShift = Event.IsShiftDown();
			In.bCtrl = Event.IsControlDown();
			In.bAlt = Event.IsAltDown();
			if (Raw(In)) return FReply::Handled();
			P->TextInput(FString::Chr(Event.GetCharacter()));
			return FReply::Handled();
		}

	private:
		/** The menu's raw input hook had it (true: the movie doesn't get it). */
		bool Raw(const FCECustomMenus::FRawInput& In) const
		{
			const TSharedPtr<FCECustomMenus::FMenu> M = Menu.Pin();
			if (!M || !M->RawHook) return false;
			// (The hook may close the menu: it's kept alive here until it returns.)
			const TFunction<bool(const FCECustomMenus::FRawInput&)> Hook = M->RawHook;
			return Hook(In);
		}
		FMoviePlayer* Player() const
		{
			const TSharedPtr<FCECustomMenus::FMenu> M = Menu.Pin();
			return M ? M->Player.Get() : nullptr;
		}
		TSharedPtr<CEUI::SSwfView> View;
	};
}

// ------------------------------------------------------------------------------------------------ menus

FCECustomMenus::FCECustomMenus(ACEPlayerController* InOwner) : Owner(InOwner)
{
	// The Screen Archer Menu (CESamMenu.cpp) opens through these menus: its `sm` command and SAM's natives find them.
	CESamMenu::Attach(InOwner);
}

FCECustomMenus::~FCECustomMenus()
{
	CloseAll();
	CESamMenu::Detach(Owner.Get());
}

FValue FCECustomMenus::ScriptToFlash(FVm& Vm, const FScriptValue& Value, const UCEScriptSubsystem* Scripts)
{
	return ToFlash(Vm, Value, Scripts);
}

FScriptValue FCECustomMenus::FlashToScript(FVm& Vm, const FValue& Value, UCEScriptSubsystem* Scripts)
{
	return ToScript(Vm, Value, Scripts);
}

FCECustomMenus::FMenu* FCECustomMenus::Find(const FString& Name) const
{
	for (const TSharedPtr<FMenu>& M : Menus) if (M->Name.Equals(Name, ESearchCase::IgnoreCase)) return M.Get();
	return nullptr;
}

bool FCECustomMenus::IsOpen(const FString& Name) const { return Find(Name) != nullptr; }

bool FCECustomMenus::TakesInput() const
{
	for (const TSharedPtr<FMenu>& M : Menus) if (M->TakesInput()) return true;
	return false;
}

void FCECustomMenus::DebugClick(const FString& Name, float X, float Y, int32 Mode)
{
	FMenu* M = Find(Name);
	if (!M) return;
	FMoviePlayer& P = *M->Player;
	UE_LOG(LogCommonwealth, Log, TEXT("custommenuclick: %.0f %.0f hits %s"), X, Y, *P.DescribeHit(FVector2f(X, Y)));
	if (Mode == 2) return;
	P.MouseMove(FVector2f(X, Y));
	const bool bRight = Mode == 1;
	if (bRight)
	{
		FVm& Vm = P.GetVm();
		const FValue Root = P.GetPath(TEXT("root1"));
		for (const TCHAR* Handler : { TEXT("requestRightClickProcess"), TEXT("requestFileAndItemCheck") })
		{
			if (Root.IsObject() && Vm.Has(Root, Handler)) { Vm.CallMethod(Root, Handler, {}); Vm.ReportError(TEXT("right click")); break; }
		}
	}
	else
	{
		P.MouseButton(true);
		P.MouseButton(false);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("custommenuclick: %s %.0f %.0f%s"), *Name, X, Y, bRight ? TEXT(" (right)") : TEXT(""));
}

void FCECustomMenus::DebugGet(const FString& Name, const FString& Path)
{
	FMenu* M = Find(Name);
	if (!M) return;
	FMoviePlayer& P = *M->Player;
	UE_LOG(LogCommonwealth, Log, TEXT("custommenuget: %s %s = %s"), *Name, *Path, *P.GetVm().ToString(P.GetPath(Path)));
}

void FCECustomMenus::DebugKey(const FString& Name, int32 KeyCode)
{
	FMenu* M = Find(Name);
	if (!M) return;
	const bool bHeard = M->Player->KeyDown(KeyCode, 0, false, false, false);
	M->Player->KeyUp(KeyCode, 0, false, false, false);
	UE_LOG(LogCommonwealth, Log, TEXT("custommenukey: %s %d %s"), *Name, KeyCode, bHeard ? TEXT("heard") : TEXT("not heard"));
}

void FCECustomMenus::DebugText(const FString& Name, const FString& Text)
{
	FMenu* M = Find(Name);
	if (!M) return;
	for (const TCHAR C : Text) M->Player->TextInput(FString::Chr(C));
	UE_LOG(LogCommonwealth, Log, TEXT("custommenutext: %s '%s'"), *Name, *Text);
}

bool FCECustomMenus::Open(const FString& Name, const FString& Path, int32 MenuFlags, int32 Depth)
{
	ACEPlayerController* PC = Owner.Get();
	if (!PC || IsOpen(Name)) return IsOpen(Name);
	const TSharedPtr<CEUI::FSwfLibrary> Library = CEInterface::GetLibrary(PC->GetGameInstance());
	const FString File = MoviePath(Path);
	const TSharedPtr<const CEUI::FSwfMovie> Movie = Library ? Library->Load(File) : nullptr;
	UGameViewportClient* Viewport = PC->GetWorld() ? PC->GetWorld()->GetGameViewport() : nullptr;
	if (!Movie || !Viewport)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Custom menu %s: no movie %s"), *Name, *File);
		return false;
	}

	const TSharedPtr<FMenu> Menu = MakeShared<FMenu>();
	Menu->Name = Name;
	Menu->Flags = MenuFlags;
	Menu->Depth = Depth;
	const TWeakPtr<FMenu> WeakMenu = Menu;
	const TWeakPtr<const FCEGameData> WeakData = DataOf(PC);
	const TWeakPtr<CEUI::FSwfLibrary> WeakLibrary = Library;

	FMoviePlayer::FCallbacks Callbacks;
	Callbacks.ReadFile = [WeakData](const FString& FilePath, TArray<uint8>& Out)
	{
		const TSharedPtr<const FCEGameData> Data = WeakData.Pin();
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data || !Data->GetVfs().ReadFile(FilePath, Bytes, Error) || Bytes.Num() > MAX_int32) return false;
		Out = TArray<uint8>(Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	Callbacks.LoadMovie = [WeakLibrary](const FString& MovieFile) -> TSharedPtr<const CEUI::FSwfMovie>
	{
		const TSharedPtr<CEUI::FSwfLibrary> L = WeakLibrary.Pin();
		return L ? L->Load(MovieFile) : nullptr;
	};
	Callbacks.MeasureText = [WeakMenu](const CEUI::FSwfNode& Text)
	{
		const TSharedPtr<FMenu> M = WeakMenu.Pin();
		return M && M->View ? FVector2f(M->View->MeasureText(Text), M->View->MeasureTextBottom(Text)) : FVector2f::ZeroVector;
	};
	Callbacks.Translate = [WeakLibrary](const FString& Text)
	{
		const TSharedPtr<CEUI::FSwfLibrary> L = WeakLibrary.Pin();
		return L ? L->Translate(Text) : Text;
	};
	Callbacks.Trace = [Name](const FString& Text) { UE_LOG(LogCommonwealth, Log, TEXT("Flash %s: %s"), *Name, *Text); };
	Callbacks.Warn = [Name](const FString& Text) { UE_LOG(LogCommonwealth, Warning, TEXT("Flash %s: %s"), *Name, *Text); };

	Menu->Player = MakeUnique<FMoviePlayer>(Movie, MoveTemp(Callbacks));
	FString Error;
	if (!Menu->Player->Start(Error))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Custom menu %s (%s) didn't start: %s"), *Name, *File, *Error);
		return false;
	}
	if (!Error.IsEmpty()) UE_LOG(LogCommonwealth, Warning, TEXT("Custom menu %s: %s"), *Name, *Error);

	Menu->View = SNew(CEUI::SSwfView).Library(Library).Root(Menu->Player->GetStageNode()).TickRoot(false);
	TSharedRef<SCECustomMenu> Widget = SNew(SCECustomMenu).View(Menu->View);
	Widget->Menu = Menu;
	const TWeakObjectPtr<ACEPlayerController> WeakPC = PC;
	Widget->OnUnheardEscape = [WeakPC, Name]()
	{
		// After the key's handling (closing removes the widget hearing it).
		Later([WeakPC, Name]()
		{
			if (WeakPC.IsValid() && WeakPC->GetCustomMenus() && WeakPC->GetCustomMenus()->Close(Name)) WeakPC->ServerMenuClosed(Name);
		});
	};
	Widget->SetVisibility(Menu->TakesInput() ? EVisibility::Visible : EVisibility::HitTestInvisible);
	Menu->Widget = Widget;
	Menus.Add(Menu);
	MakeCodeObject(*Menu);

	Viewport->AddViewportWidgetContent(Widget, 10 + FMath::Clamp(Depth, 0, 9));
	UpdateInput();
	UE_LOG(LogCommonwealth, Log, TEXT("Custom menu %s open (%s, flags 0x%x%s)"), *Name, *File, MenuFlags, (MenuFlags & FlagPausesGame) ? TEXT(", would pause") : TEXT(""));
	return true;
}

bool FCECustomMenus::Close(const FString& Name)
{
	const int32 Index = Menus.IndexOfByPredicate([&](const TSharedPtr<FMenu>& M) { return M->Name.Equals(Name, ESearchCase::IgnoreCase); });
	if (Index == INDEX_NONE) return false;
	TSharedPtr<FMenu> Menu = Menus[Index];
	Menus.RemoveAt(Index);
	if (TFunction<void()> OnClose = MoveTemp(Menu->OnClose)) OnClose();
	ACEPlayerController* PC = Owner.Get();
	UGameViewportClient* Viewport = PC && PC->GetWorld() ? PC->GetWorld()->GetGameViewport() : nullptr;
	if (Viewport && Menu->Widget) Viewport->RemoveViewportWidgetContent(Menu->Widget.ToSharedRef());
	// The player may be running the script that closed it (UI.CloseMenu from an event it sent): let it go next tick.
	Later([Menu]() mutable { Menu.Reset(); });
	UpdateInput();
	UE_LOG(LogCommonwealth, Log, TEXT("Custom menu %s closed"), *Name);
	return true;
}

void FCECustomMenus::CloseAll()
{
	while (Menus.Num()) Close(Menus.Last()->Name);
}

void FCECustomMenus::UpdateInput()
{
	ACEPlayerController* PC = Owner.Get();
	if (!PC) return;
	TSharedPtr<FMenu> Top;
	for (const TSharedPtr<FMenu>& M : Menus) if (M->TakesInput() && (!Top || M->Depth >= Top->Depth)) Top = M;
	const FCEFrontEnd* FrontEnd = PC->GetFrontEnd();
	const bool bFrontEnd = FrontEnd && FrontEnd->GetScreen() != FCEFrontEnd::EScreen::None;
	if (Top)
	{
		if (!bHadInput)
		{
			PC->SetIgnoreMoveInput(true);
			PC->SetIgnoreLookInput(true);
		}
		bHadInput = true;
		PC->SetShowMouseCursor((Top->Flags & FlagUsesCursor) != 0);
		FInputModeUIOnly Mode;
		Mode.SetWidgetToFocus(Top->Widget);
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		PC->SetInputMode(Mode);
	}
	else if (bHadInput)
	{
		bHadInput = false;
		if (bFrontEnd) return;
		PC->SetShowMouseCursor(false);
		PC->SetInputMode(FInputModeGameOnly());
		PC->ResetIgnoreMoveInput();
		PC->ResetIgnoreLookInput();
	}
}

// ------------------------------------------------------------------------------------------------ F4SE's code object

void FCECustomMenus::MakeCodeObject(FMenu& Menu)
{
	FMoviePlayer& Player = *Menu.Player;
	FVm& Vm = Player.GetVm();
	const TWeakObjectPtr<ACEPlayerController> WeakPC = Owner;
	const FString MenuName = Menu.Name;
	FObject* Code = Vm.NewObject();
	Vm.Root(Code);
	const FValue CodeValue = FValue::Object(Code);
	auto Method = [&Vm, &CodeValue](const TCHAR* Name, FNative Native) { Vm.Set(CodeValue, Name, FValue::Object(Vm.NewNative(Name, MoveTemp(Native)))); };

	// SendExternalEvent(name, ...): Papyrus scripts registered for it (RegisterForExternalEvent) hear it.
	Method(TEXT("SendExternalEvent"), [WeakPC](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		const FString Event = V.ToString(ArgOf(Args, 0));
		TArray<FScriptValue> Values;
		for (int32 i = 1; i < Args.Num(); ++i) Values.Add(ToScript(V, Args[i], ScriptsOf(WeakPC.Get())));
		if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Custom menu -> SendExternalEvent %s (%d args)"), *Event, Values.Num());
		Later([WeakPC, Event, Values = MoveTemp(Values)]()
		{
			if (UCEScriptSubsystem* Scripts = ScriptsOf(WeakPC.Get())) Scripts->SendExternalEvent(Event, Values);
		});
		return FValue::Undefined();
	});
	// CallGlobalFunctionNoWait(script, function, ...).
	Method(TEXT("CallGlobalFunctionNoWait"), [WeakPC](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		const FString Script = V.ToString(ArgOf(Args, 0)), Function = V.ToString(ArgOf(Args, 1));
		TArray<FScriptValue> Values;
		for (int32 i = 2; i < Args.Num(); ++i) Values.Add(ToScript(V, Args[i], ScriptsOf(WeakPC.Get())));
		if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Custom menu -> CallGlobalFunctionNoWait %s.%s (%d args)"), *Script, *Function, Values.Num());
		Later([WeakPC, Script, Function, Values = MoveTemp(Values)]() mutable
		{
			if (UCEScriptSubsystem* Scripts = ScriptsOf(WeakPC.Get())) Scripts->CallGlobalFunction(Script, Function, MoveTemp(Values));
		});
		return FValue::Bool(true);
	});
	// CallFunctionNoWait(form, script, function, args...): a function of a form's script. The form as menus have it
	// (its form id, or an object carrying one: formID / formId / __formID__), the arguments either listed or in one array.
	Method(TEXT("CallFunctionNoWait"), [WeakPC, MenuName](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		const FValue& Form = ArgOf(Args, 0);
		double Id = 0.0;
		if (FObject* O = Form.AsObject())
		{
			for (const TCHAR* Key : { TEXT("formID"), TEXT("formId"), TEXT("__formID__"), TEXT("FormID") })
			{
				const FValue F = V.Get(Form, Key);
				if (!F.IsNullish()) { Id = V.ToNumber(F); break; }
			}
		}
		else Id = V.ToNumber(Form);
		const FString Script = V.ToString(ArgOf(Args, 1)), Function = V.ToString(ArgOf(Args, 2));
		TArray<FScriptValue> Values;
		FObject* Listed = ArgOf(Args, 3).AsObject();
		if (Args.Num() == 4 && Listed && Listed->Kind == EKind::Array)
		{
			for (const FValue& I : static_cast<FArray*>(Listed)->Items) Values.Add(ToScript(V, I, ScriptsOf(WeakPC.Get())));
		}
		else for (int32 i = 3; i < Args.Num(); ++i) Values.Add(ToScript(V, Args[i], ScriptsOf(WeakPC.Get())));
		if (!FMath::IsFinite(Id) || Id == 0.0 || Function.IsEmpty())
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("Flash %s: CallFunctionNoWait without a form or function"), *MenuName);
			return FValue::Bool(false);
		}
		const uint32 FormId = Id < 0.0 ? uint32(int32(Id)) : uint32(Id);
		if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Custom menu -> CallFunctionNoWait %08X %s.%s (%d args)"), FormId, *Script, *Function, Values.Num());
		Later([WeakPC, FormId, Script, Function, Values = MoveTemp(Values)]() mutable
		{
			if (UCEScriptSubsystem* Scripts = ScriptsOf(WeakPC.Get())) Scripts->CallFormFunction(FormId, Script, Function, MoveTemp(Values));
		});
		return FValue::Bool(true);
	});
	Method(TEXT("AllowTextInput"), [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(true); });
	Method(TEXT("MountImage"), [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(true); });
	Method(TEXT("UnmountImage"), [](FVm&, const FValue&, TArrayView<const FValue>) { return FValue::Bool(true); });
	// GetDirectoryListing(path, match = "*", recursive = false): the files (loose or archived) under a Data folder.
	Method(TEXT("GetDirectoryListing"), [WeakPC](FVm& V, const FValue&, TArrayView<const FValue> Args)
	{
		FString Dir = V.ToString(ArgOf(Args, 0)).Replace(TEXT("\\"), TEXT("/"));
		if (Dir.StartsWith(TEXT("Data/"), ESearchCase::IgnoreCase)) Dir.RightChopInline(5);
		if (!Dir.IsEmpty() && !Dir.EndsWith(TEXT("/"))) Dir += TEXT("/");
		FString Match = Args.Num() > 1 && !ArgOf(Args, 1).IsNullish() ? V.ToString(ArgOf(Args, 1)) : TEXT("*");
		const bool bRecursive = Args.Num() > 2 && FVm::ToBoolean(ArgOf(Args, 2));
		FString Suffix = Match;
		if (Suffix.StartsWith(TEXT("*"))) Suffix.RightChopInline(1);
		TArray<FValue> Items;
		TSet<FString> Folders;
		const TSharedPtr<const FCEGameData> Data = DataOf(WeakPC.Get());
		if (Data)
		{
			for (const FString& Found : Data->GetVfs().FindPaths(Dir.ToLower(), Suffix.ToLower()))
			{
				FString Rest = Found.Mid(Dir.Len());
				int32 Slash;
				const bool bDeeper = Rest.FindChar('/', Slash);
				if (bDeeper && !bRecursive)
				{
					const FString Folder = Rest.Left(Slash);
					bool bSeen = false;
					Folders.Add(Folder, &bSeen);
					if (bSeen) continue;
					FObject* O = V.NewObject();
					V.Set(FValue::Object(O), TEXT("name"), FValue::String(Folder));
					V.Set(FValue::Object(O), TEXT("nativePath"), FValue::String(TEXT("Data/") + Dir + Folder));
					V.Set(FValue::Object(O), TEXT("directory"), FValue::Bool(true));
					Items.Add(FValue::Object(O));
					continue;
				}
				FObject* O = V.NewObject();
				int32 LastSlash;
				const FString FileName = Rest.FindLastChar('/', LastSlash) ? Rest.Mid(LastSlash + 1) : Rest;
				V.Set(FValue::Object(O), TEXT("name"), FValue::String(FileName));
				V.Set(FValue::Object(O), TEXT("nativePath"), FValue::String(TEXT("Data/") + Found));
				V.Set(FValue::Object(O), TEXT("directory"), FValue::Bool(false));
				V.Set(FValue::Object(O), TEXT("lastModified"), FValue::Number(0));
				V.Set(FValue::Object(O), TEXT("creationTime"), FValue::Number(0));
				Items.Add(FValue::Object(O));
			}
		}
		return FValue::Object(V.NewArray(Items));
	});
	// The F4SE version menus check for (0.6.23: the one for the game version load orders are built on).
	FObject* Version = Vm.NewObject();
	Vm.Set(FValue::Object(Version), TEXT("major"), FValue::Int(0));
	Vm.Set(FValue::Object(Version), TEXT("minor"), FValue::Int(6));
	Vm.Set(FValue::Object(Version), TEXT("beta"), FValue::Int(23));
	Vm.Set(FValue::Object(Version), TEXT("releaseIdx"), FValue::Int(0));
	Vm.Set(CodeValue, TEXT("version"), FValue::Object(Version));
	// Plugins' own objects (a DLL's functions): those the engine does (UCEScriptSubsystem::MenuPlugins); for the others
	// menus see none and take their path without it.
	FObject* Plugins = Vm.NewObject();
	if (UCEScriptSubsystem* Scripts = ScriptsOf(WeakPC.Get()))
	{
		for (const TPair<FString, UCEScriptSubsystem::FMenuPlugin>& P : Scripts->MenuPlugins)
		{
			FObject* Object = Vm.NewObject();
			const FString PluginName = P.Key;
			for (const FString& M : P.Value.Methods)
			{
				Vm.Set(FValue::Object(Object), M, FValue::Object(Vm.NewNative(*M, [WeakPC, PluginName, M](FVm& V, const FValue&, TArrayView<const FValue> Args)
				{
					UCEScriptSubsystem* S = ScriptsOf(WeakPC.Get());
					const UCEScriptSubsystem::FMenuPlugin* Found = S ? S->MenuPlugins.Find(PluginName) : nullptr;
					if (!Found || !Found->Call) return FValue::Undefined();
					TArray<FScriptValue> Values;
					for (const FValue& A : Args) Values.Add(ToScript(V, A, ScriptsOf(WeakPC.Get())));
					if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Custom menu -> %s.%s (%d args)"), *PluginName, *M, Values.Num());
					const FScriptValue R = Found->Call(M, Values);
					// Answers as objects: key, value pairs ("__object__"), or a list's items ({label: text}, "__labels__").
					if (R.Type == FScriptValue::EType::Array && R.Array && R.Array->ElementType == TEXT("__object__"))
					{
						FObject* O = V.NewObject();
						for (int32 i = 0; i + 1 < R.Array->Items.Num(); i += 2) V.Set(FValue::Object(O), R.Array->Items[i].AsString(), ToFlash(V, R.Array->Items[i + 1], S));
						return FValue::Object(O);
					}
					if (R.Type == FScriptValue::EType::Array && R.Array && R.Array->ElementType == TEXT("__labels__"))
					{
						TArray<FValue> Items;
						for (const FScriptValue& I : R.Array->Items)
						{
							FObject* O = V.NewObject();
							V.Set(FValue::Object(O), TEXT("label"), FValue::String(I.AsString()));
							Items.Add(FValue::Object(O));
						}
						return FValue::Object(V.NewArray(Items));
					}
					return ToFlash(V, R, S);
				})));
			}
			Vm.Set(FValue::Object(Plugins), PluginName, FValue::Object(Object));
		}
	}
	Vm.Set(CodeValue, TEXT("plugins"), FValue::Object(Plugins));
	Vm.ReportError(TEXT("f4se object"));

	// root.f4se (on dynamic roots), then root.onF4SEObjCreated(code) as F4SE calls it.
	const FValue Root = Player.GetRoot();
	Vm.Set(Root, TEXT("f4se"), CodeValue);
	if (Vm.HasError()) Vm.TakeError();
	const FValue Created = Vm.Get(Root, TEXT("onF4SEObjCreated"));
	if (Vm.HasError()) Vm.TakeError();
	if (Created.IsObject())
	{
		const FValue Arg[] = { CodeValue };
		Player.CallScript(Created, Root, Arg, TEXT("onF4SEObjCreated"));
	}
}

// ------------------------------------------------------------------------------------------------ Papyrus UI.*

FMoviePlayer* FCECustomMenus::ScriptPlayer(const FString& Name) const
{
	if (const FMenu* M = Find(Name)) return M->Player.Get();
	// The HUD's (HUDFramework's player shows it as HUDMenu): kept alive by the HUD while this call runs.
	if (!Name.Equals(TEXT("HUDMenu"), ESearchCase::IgnoreCase)) return nullptr;
	// Only for the host's own player: a script acting for a friend would change the host's HUD, and friends' HUDs
	// aren't reached from the host's scripts yet (a gap for netcode: UI.* would need to go to that player's client).
	if (const UCEScriptSubsystem* Scripts = ScriptsOf(Owner.Get()); Scripts && UCEScriptSubsystem::PlayerIdOf(Scripts->ActingPlayer()) != 0)
	{
		static bool bLogged = false;
		if (!bLogged)
		{
			bLogged = true;
			UE_LOG(LogCommonwealth, Log, TEXT("UI.* on HUDMenu for a friend's script: skipped (only the host's own HUD is reached)"));
		}
		return nullptr;
	}
	return HudScripts.Pin().Get();
}

TOptional<FScriptValue> FCECustomMenus::Get(const FString& MenuName, const FString& Path)
{
	FMoviePlayer* P = ScriptPlayer(MenuName);
	if (!P) return {};
	const FValue V = P->GetPath(Path);
	if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("UI.Get %s %s = %s"), *MenuName, *Path, *P->GetVm().ToString(V));
	return ToScript(P->GetVm(), V, ScriptsOf(Owner.Get()));
}

bool FCECustomMenus::Set(const FString& MenuName, const FString& Path, const FScriptValue& Value)
{
	FMoviePlayer* P = ScriptPlayer(MenuName);
	if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("UI.Set %s %s = %s%s"), *MenuName, *Path, *Value.AsString(), P ? TEXT("") : TEXT(" (not open)"));
	return P && P->SetPath(Path, ToFlash(P->GetVm(), Value, ScriptsOf(Owner.Get())));
}

bool FCECustomMenus::Load(const FString& MenuName, const FString& Source, const FString& Asset, TFunction<void(bool, const FString&)> Done)
{
	FMoviePlayer* P = ScriptPlayer(MenuName);
	if (!P) return false;
	FVm& Vm = P->GetVm();
	const FValue Target = P->GetPath(Source);
	FClass* LoaderClass = Vm.FindClass(TEXT("flash.display.Loader"));
	FClass* RequestClass = Vm.FindClass(TEXT("flash.net.URLRequest"));
	if (!Target.IsObject() || !LoaderClass || !RequestClass || !Vm.Has(Target, TEXT("addChild"))) return false;
	static int32 Loads = 0;
	const FString Name = FString::Printf(TEXT("f4seLoad%d"), ++Loads);
	FObject* Loader = Vm.Construct(LoaderClass);
	if (!Loader) { Vm.ReportError(TEXT("UI.Load")); return false; }
	const FValue L = FValue::Object(Loader);
	Vm.Set(L, TEXT("name"), FValue::String(Name));
	Vm.CallMethod(Target, TEXT("addChild"), { L });
	// The loaded movie, by its loader's name under the target (".content" is what was loaded).
	const FString Dest = Source + TEXT(".") + Name + TEXT(".content");
	TSharedRef<TFunction<void(bool, const FString&)>> Once = MakeShared<TFunction<void(bool, const FString&)>>(MoveTemp(Done));
	auto Listener = [&Vm, Once, Dest](bool bOk)
	{
		return FValue::Object(Vm.NewNative(bOk ? TEXT("onLoaded") : TEXT("onLoadFailed"), [Once, Dest, bOk](FVm&, const FValue&, TArrayView<const FValue>)
		{
			if (*Once) { TFunction<void(bool, const FString&)> F = MoveTemp(*Once); *Once = nullptr; F(bOk, bOk ? Dest : FString()); }
			return FValue();
		}));
	};
	const FValue Info = Vm.Get(L, TEXT("contentLoaderInfo"));
	Vm.CallMethod(Info, TEXT("addEventListener"), { FValue::String(TEXT("complete")), Listener(true) });
	Vm.CallMethod(Info, TEXT("addEventListener"), { FValue::String(TEXT("ioError")), Listener(false) });
	FObject* Request = Vm.Construct(RequestClass, { FValue::String(Asset) });
	Vm.CallMethod(L, TEXT("load"), { FValue::Object(Request) });
	Vm.ReportError(TEXT("UI.Load"));
	if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("UI.Load %s into %s.%s"), *Asset, *MenuName, *Source);
	return true;
}

TOptional<FScriptValue> FCECustomMenus::Invoke(const FString& MenuName, const FString& Path, const TArray<FScriptValue>& Args)
{
	FMoviePlayer* P = ScriptPlayer(MenuName);
	if (CVarTrace.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("UI.Invoke %s %s (%d args)%s"), *MenuName, *Path, Args.Num(), P ? TEXT("") : TEXT(" (not open)"));
	if (!P) return {};
	FVm& Vm = P->GetVm();
	const UCEScriptSubsystem* Scripts = ScriptsOf(Owner.Get());
	TArray<FValue> Values;
	for (const FScriptValue& A : Args) Values.Add(ToFlash(Vm, A, Scripts));
	return ToScript(Vm, P->InvokePath(Path, Values), ScriptsOf(Owner.Get()));
}

FMoviePlayer* FCECustomMenus::GetPlayer(const FString& Name) const
{
	const FMenu* M = Find(Name);
	return M ? M->Player.Get() : nullptr;
}

void FCECustomMenus::SetKeyHook(const FString& Name, TFunction<bool(const FKey&)> Hook)
{
	if (FMenu* M = Find(Name)) M->KeyHook = MoveTemp(Hook);
}

void FCECustomMenus::SetRawInputHook(const FString& Name, TFunction<bool(const FRawInput&)> Hook)
{
	if (FMenu* M = Find(Name)) M->RawHook = MoveTemp(Hook);
}

uint32 FCECustomMenus::KeyCodeOf(const FKey& Key)
{
	const uint32* KeyCode = nullptr;
	const uint32* CharCode = nullptr;
	FInputKeyManager::Get().GetCodesFromKey(Key, KeyCode, CharCode);
	if (KeyCode && *KeyCode) return *KeyCode;
	// (Windows virtual-key codes, as Flash has them.)
	static const TPair<FKey, uint32> Known[] = {
		{ EKeys::BackSpace, 8 }, { EKeys::Tab, 9 }, { EKeys::Enter, 13 }, { EKeys::Escape, 27 }, { EKeys::SpaceBar, 32 },
		{ EKeys::PageUp, 33 }, { EKeys::PageDown, 34 }, { EKeys::End, 35 }, { EKeys::Home, 36 },
		{ EKeys::Left, 37 }, { EKeys::Up, 38 }, { EKeys::Right, 39 }, { EKeys::Down, 40 }, { EKeys::Delete, 46 },
		{ EKeys::LeftShift, 16 }, { EKeys::RightShift, 16 }, { EKeys::LeftControl, 17 }, { EKeys::RightControl, 17 },
		{ EKeys::LeftAlt, 18 }, { EKeys::RightAlt, 18 } };
	for (const TPair<FKey, uint32>& K : Known) if (K.Key == Key) return K.Value;
	const FString Name = Key.GetFName().ToString();
	if (Name.Len() == 1 && FChar::IsAlnum(Name[0])) return uint32(FChar::ToUpper(Name[0]));
	static const TCHAR* Digits[] = { TEXT("Zero"), TEXT("One"), TEXT("Two"), TEXT("Three"), TEXT("Four"), TEXT("Five"), TEXT("Six"), TEXT("Seven"), TEXT("Eight"), TEXT("Nine") };
	for (int32 i = 0; i < 10; ++i) if (Name == Digits[i]) return uint32('0' + i);
	if (Name.Len() >= 2 && Name[0] == 'F' && FChar::IsDigit(Name[1]))
	{
		const int32 F = FCString::Atoi(*Name.Mid(1));
		if (F >= 1 && F <= 12) return uint32(111 + F); // VK_F1 is 112
	}
	return 0;
}

bool FCECustomMenus::InputKey(const FKey& Key, bool bDown, bool bRepeat)
{
	TSharedPtr<FMenu> Top;
	for (const TSharedPtr<FMenu>& M : Menus) if (M->TakesInput() && (!Top || M->Depth >= Top->Depth)) Top = M;
	if (!Top || !Top->Player) return false;
	if (Key.IsMouseButton()) return true; // (the widget has the mouse)
	FRawInput In;
	In.Key = Key;
	In.KeyCode = KeyCodeOf(Key);
	In.bDown = bDown;
	In.bRepeat = bRepeat;
	if (Top->RawHook)
	{
		const TFunction<bool(const FRawInput&)> Hook = Top->RawHook; // (it may close the menu)
		if (Hook(In)) return true;
	}
	if (bDown && !bRepeat && Top->KeyHook && Top->KeyHook(Key)) return true;
	if (!In.KeyCode) return true;
	if (!bDown)
	{
		Top->Player->KeyUp(In.KeyCode, 0, false, false, false);
		return true;
	}
	const bool bHeard = Top->Player->KeyDown(In.KeyCode, 0, false, false, false);
	if (!bHeard && Key == EKeys::Escape && !bRepeat)
	{
		const FString Name = Top->Name;
		const TWeakObjectPtr<ACEPlayerController> WeakPC = Owner;
		Later([WeakPC, Name]()
		{
			if (WeakPC.IsValid() && WeakPC->GetCustomMenus() && WeakPC->GetCustomMenus()->Close(Name)) WeakPC->ServerMenuClosed(Name);
		});
	}
	return true;
}

bool FCECustomMenus::PressKey(const FKey& Key)
{
	for (int32 i = Menus.Num() - 1; i >= 0; --i)
	{
		if (!Menus[i]->KeyHook) continue;
		if (Menus[i]->KeyHook(Key)) return true;
		// Not the hook's: the movie hears it, as from the keyboard.
		FMoviePlayer* P = GetPlayer(Menus[i]->Name);
		const uint32* KeyCode = nullptr;
		const uint32* CharCode = nullptr;
		FInputKeyManager::Get().GetCodesFromKey(Key, KeyCode, CharCode);
		if (!P || !KeyCode) return false;
		const bool bHeard = P->KeyDown(*KeyCode, CharCode ? *CharCode : 0, false, false, false);
		P->KeyUp(*KeyCode, CharCode ? *CharCode : 0, false, false, false);
		return bHeard;
	}
	return false;
}

void FCECustomMenus::SetOnClose(const FString& Name, TFunction<void()> OnClose)
{
	if (FMenu* M = Find(Name)) M->OnClose = MoveTemp(OnClose);
}
