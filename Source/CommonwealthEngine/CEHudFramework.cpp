// SPDX-License-Identifier: MIT
#include "CEHudFramework.h"

#include "CECustomMenus.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CEData/DataVfs.h"
#include "CEUI/As3Player.h"
#include "CEUI/SwfLibrary.h"
#include "CEUI/SwfView.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CommonwealthEngine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

using namespace CEUI::As3;

namespace
{
	TAutoConsoleVariable<int32> CVarHudFramework(TEXT("ce.Hud.Widgets"), 1,
		TEXT("HUDFramework's widgets (mods' HUD movies) over the HUD: 0 hides them. 2 also logs every message they get."));

	/** A member of an object by its local name in any namespace (HUDFramework's own setup is private to it): a
	 *  method (unbound, to call with the object as this) or a variable's value; undefined if there's none. */
	FValue MemberOf(FVm& Vm, const FValue& Object, const TCHAR* Name)
	{
		FObject* O = Object.AsObject();
		if (!O) return FValue::Undefined();
		const int32 Atom = Vm.Atom(Name);
		for (const FTraits* T = O->Traits; T; T = T->Base)
		{
			const auto* Found = T->Bindings.Find(Atom);
			if (!Found) continue;
			for (const FBinding& B : *Found)
			{
				if (B.Kind == EBind::Method && B.Method) return FValue::Object(B.Method);
				if ((B.Kind == EBind::Slot || B.Kind == EBind::Const) && O->Slots.IsValidIndex(B.Slot)) return O->Slots[B.Slot];
			}
		}
		return FValue::Undefined();
	}
}

FCEHudFramework::FCEHudFramework(ACEPlayerController* InOwner, TFunction<TSharedPtr<CEUI::FSwfNode>()> InHudRoot)
	: Owner(InOwner), HudRoot(MoveTemp(InHudRoot))
{
}

FCEHudFramework::~FCEHudFramework()
{
	if (View && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(View.ToSharedRef());
}

bool FCEHudFramework::IsWidgetMessage(const FString& Text)
{
	// One message or several joined by "^", each "|...|" (as HUDFramework's callback takes them).
	const FString Trimmed = Text.TrimStartAndEnd();
	return Trimmed.Len() >= 3 && Trimmed.StartsWith(TEXT("|")) && Trimmed.EndsWith(TEXT("|")) && Trimmed.Mid(1).Contains(TEXT("|"));
}

bool FCEHudFramework::Start()
{
	if (Player || bFailed) return Player.IsValid();
	ACEPlayerController* PC = Owner.Get();
	UGameInstance* Instance = PC ? PC->GetGameInstance() : nullptr;
	Library = CEInterface::GetLibrary(Instance);
	UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	UGameViewportClient* Client = PC && PC->GetWorld() ? PC->GetWorld()->GetGameViewport() : nullptr;
	if (!Library || !Data || !Client) return false; // not yet
	const TSharedPtr<const CEUI::FSwfMovie> Movie = Library->Load(TEXT("Interface/HUDFramework.swf"));
	if (!Movie)
	{
		bFailed = true;
		UE_LOG(LogCommonwealth, Log, TEXT("HUD widgets: Interface/HUDFramework.swf isn't in the game data; widget messages are dropped"));
		return false;
	}

	const TWeakPtr<const FCEGameData> WeakData = Data;
	const TWeakPtr<CEUI::FSwfLibrary> WeakLibrary = Library;
	FMoviePlayer::FCallbacks Callbacks;
	Callbacks.ReadFile = [WeakData](const FString& Path, TArray<uint8>& Out)
	{
		const TSharedPtr<const FCEGameData> D = WeakData.Pin();
		TArray64<uint8> Bytes;
		FString ReadError;
		if (!D || !D->GetVfs().ReadFile(Path, Bytes, ReadError) || Bytes.Num() > MAX_int32) return false;
		Out = TArray<uint8>(Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	Callbacks.LoadMovie = [WeakLibrary](const FString& Path) -> TSharedPtr<const CEUI::FSwfMovie>
	{
		const TSharedPtr<CEUI::FSwfLibrary> L = WeakLibrary.Pin();
		// Widgets are named as HUDFramework's scripts were given them, under Interface/.
		return L ? L->Load(Path.StartsWith(TEXT("Interface/"), ESearchCase::IgnoreCase) ? Path : TEXT("Interface/") + Path) : nullptr;
	};
	Callbacks.MeasureText = [this](const CEUI::FSwfNode& Text)
	{
		return View ? FVector2f(View->MeasureText(Text), View->MeasureTextBottom(Text)) : FVector2f::ZeroVector;
	};
	Callbacks.Translate = [WeakLibrary](const FString& Text)
	{
		const TSharedPtr<CEUI::FSwfLibrary> L = WeakLibrary.Pin();
		return L ? L->Translate(Text) : Text;
	};
	Callbacks.Trace = [](const FString& Text) { UE_LOG(LogCommonwealth, Log, TEXT("HUD widgets: %s"), *Text); };
	Callbacks.Warn = [](const FString& Text) { UE_LOG(LogCommonwealth, Warning, TEXT("HUD widgets: %s"), *Text); };

	Player = MakeShared<FMoviePlayer>(Movie, MoveTemp(Callbacks));
	if (!Player->Start(Error))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("HUD widgets: HUDFramework.swf didn't start: %s"), *Error);
		Player.Reset();
		bFailed = true;
		return false;
	}
	// What HUDFramework does once it finds itself inside HUDMenu (makeChanges): it takes its own messages, and its
	// widgets' container goes on the HUD (here the stage itself, laid out as the HUD's).
	FVm& Vm = Player->GetVm();
	const FValue Root = Player->GetRoot();
	if (!Root.IsObject() || MemberOf(Vm, Root, TEXT("callback")).IsUndefined())
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("HUD widgets: HUDFramework.swf's root isn't HUDFramework (no callback)"));
		Player.Reset();
		bFailed = true;
		return false;
	}
	const FValue Subscribe[2] = { Root, FValue::String(TEXT("HUDFramework")) };
	Vm.Call(MemberOf(Vm, Root, TEXT("subscribe")), Root, Subscribe);
	Vm.ReportError(TEXT("HUDFramework subscribe"));
	const FValue Container = MemberOf(Vm, Root, TEXT("widgetContainer"));
	Vm.CallMethod(Root, TEXT("addChild"), MakeArrayView(&Container, 1));
	Vm.ReportError(TEXT("HUDFramework widget container"));

	View = SNew(CEUI::SSwfView).Library(Library).Root(Player->GetStageNode()).TickRoot(false).StageSize(FVector2f(1280.f, 720.f));
	View->SetTint(CEInterface::GetHudColor());
	View->SetVisibility(EVisibility::Collapsed);
	Client->AddViewportWidgetContent(View.ToSharedRef(), 6);
	Viewport = Client;
	UE_LOG(LogCommonwealth, Log, TEXT("HUD widgets: HUDFramework started"));
	AttachHud();
	return true;
}

void FCEHudFramework::AttachHud()
{
	if (!Player || AttachedHud || !HudRoot) return;
	const TSharedPtr<CEUI::FSwfNode> Hud = HudRoot();
	if (!Hud) return;
	// The game's HUDMenu instance, as widgets find it (stage.getChildAt(0), named by its class); UI paths start there.
	const FValue Menu = Player->ShowForeignTree(Hud, TEXT("HUDMenu"));
	if (!Menu.IsObject())
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("HUD widgets: the HUD movie couldn't be shown to them as HUDMenu"));
		HudRoot = nullptr;
		return;
	}
	AttachedHud = Hud;
	Player->SetPathRoot(Menu);
	if (ACEPlayerController* PC = Owner.Get(); PC && PC->GetCustomMenus()) PC->GetCustomMenus()->SetHudScripts(Player);
	UE_LOG(LogCommonwealth, Log, TEXT("HUD widgets: the HUD is their HUDMenu (UI.* on HUDMenu reach it)"));
}

void FCEHudFramework::SetHudNumber(const TCHAR* ClipPath, const TCHAR* Property, double Value)
{
	if (!Player || !AttachedHud) return;
	CEUI::FSwfNode* Clip = AttachedHud->Find(ClipPath);
	if (!Clip) return;
	const FValue Object = Player->ObjectForNode(Clip);
	if (!Object.IsObject()) return;
	FVm& Vm = Player->GetVm();
	Vm.Set(Object, Property, FValue::Number(Value));
	if (Vm.HasError()) Vm.TakeError();
}

bool FCEHudFramework::Message(const FString& Text)
{
	if (!Start())
	{
		if (!bFailed && Pending.Num() < 256) Pending.Add(Text);
		return !bFailed;
	}
	for (const FString& Earlier : TArray<FString>(MoveTemp(Pending))) Deliver(Earlier);
	Deliver(Text);
	return true;
}

void FCEHudFramework::Deliver(const FString& Text)
{
	if (CVarHudFramework.GetValueOnGameThread() >= 2) UE_LOG(LogCommonwealth, Log, TEXT("HUD widgets: message %s"), *Text);
	// SwitchToPA moves widgets round HUDMenu's power armour frame, which isn't here.
	if (Text.Replace(TEXT(" "), TEXT("")).StartsWith(TEXT("|HUDFramework|SwitchToPA|"), ESearchCase::IgnoreCase)) return;
	FVm& Vm = Player->GetVm();
	const FValue Root = Player->GetRoot();
	const FValue Arg = FValue::String(Text);
	Player->CallScript(MemberOf(Vm, Root, TEXT("callback")), Root, MakeArrayView(&Arg, 1), TEXT("HUDFramework message"));
}

void FCEHudFramework::Tick(float DeltaSeconds, bool bShown)
{
	// (Started as soon as it can be, not only by a widget's message: scripts' UI.* on HUDMenu run through it.)
	if ((Pending.Num() || !Player) && Start())
	{
		for (const FString& Earlier : TArray<FString>(MoveTemp(Pending))) Deliver(Earlier);
	}
	if (!Player || !View) return;
	AttachHud();
	// Clips the HUD placed since (a frame change's) are bound for the scripts now and then.
	RefreshIn -= DeltaSeconds;
	if (AttachedHud && RefreshIn <= 0.f)
	{
		RefreshIn = 0.5f;
		Player->RefreshForeignTrees();
	}
	Player->Tick(FMath::Min(DeltaSeconds, 0.25f));
	View->SetTint(CEInterface::GetHudColor());
	View->SetOutline(CEInterface::GetHudShadow());
	View->SetVisibility(bShown && CVarHudFramework.GetValueOnGameThread() != 0 ? EVisibility::HitTestInvisible : EVisibility::Collapsed);
}
