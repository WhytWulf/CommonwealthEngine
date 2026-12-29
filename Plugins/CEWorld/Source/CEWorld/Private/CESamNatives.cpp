// SPDX-License-Identifier: MIT
// The Screen Archer Menu's Papyrus API (SAM.psc's 26 global natives, ScreenArcherMenu.dll), done by the engine when the
// plugin is installed. Worked out from the mod's compiled script (what the natives take and give), its documentation and
// MCM hotkeys; nothing of the plugin itself is used.
//
// - Menu control (ToggleMenu, OpenMenu, Push/Pop..., ShowNotification, LogMenu) goes to the menu through
//   UCEScriptSubsystem::SamMenuCommand; the menu (game module, CESamMenu.cpp) does it.
// - The latent replies a menu's Papyrus function sends (SetValues/SetItems/SetNames) go through SamLatentReply with the
//   menu's RESULT codes; SetSuccess / SetError / SetTitle / SetNotification as the "success" / "error" / "title" /
//   "notify" commands.
// - GetRefr: the console's selected reference, else the player. GetNonActorRefr: the selected one if it isn't an actor.
// - Free camera, pause and alignment are the menu's: "flycam", "flycamroll" (the roll in degrees), "pause", "alignment".

#include "CESamPrivate.h"
#include "CEScriptState.h"
#include "CEScript/ScriptVM.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"

using namespace CEScript;

namespace CESamNativesLocal
{
	TArray<FString> Strings(const FScriptValue& V)
	{
		TArray<FString> Out;
		if (V.Array) for (const FScriptValue& Item : V.Array->Items) Out.Add(Item.AsString());
		return Out;
	}

	TArray<FScriptValue> Values(const FScriptValue& V)
	{
		return V.Array ? V.Array->Items : TArray<FScriptValue>();
	}
}

void FCESamAccess::RegisterNatives(UCEScriptSubsystem& S)
{
	using namespace CESamNativesLocal;
	const TSharedPtr<const FCEGameData> Game = S.GameData();
	FScriptVM* Machine = VM(S);
	if (!Game || !Machine || !Game->HasF4sePlugin(TEXT("ScreenArcherMenu.dll"))) return;
	UE_LOG(LogCEWorld, Log, TEXT("SAM: Screen Archer Menu natives"));
	FScriptVM& V = *Machine;
	const FName Sam(TEXT("SAM"));
	UCEScriptSubsystem* Self = &S;

	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	// A command to the menu (nothing if the game module set no menu).
	auto Command = [Self](const TCHAR* What, const FString& Arg)
	{
		if (Self->SamMenuCommand) Self->SamMenuCommand(What, Arg);
		else UE_LOG(LogCEWorld, Log, TEXT("SAM: %s %s (no menu)"), What, *Arg);
	};
	auto Reply = [Self](int32 Type, const TArray<FString>& Names, const TArray<FScriptValue>& Items)
	{
		if (Self->SamLatentReply) Self->SamLatentReply(Type, Names, Items);
	};

	// ---- The menu
	struct FPlain { const TCHAR* Native; const TCHAR* Command; };
	for (const FPlain& P : { FPlain{ TEXT("ToggleMenu"), TEXT("toggle") }, FPlain{ TEXT("ReregisterMenu"), TEXT("reregister") },
		FPlain{ TEXT("ForceQuit"), TEXT("close") }, FPlain{ TEXT("PopMenu"), TEXT("pop") }, FPlain{ TEXT("SetSuccess"), TEXT("success") },
		FPlain{ TEXT("ToggleFlyCam"), TEXT("flycam") }, FPlain{ TEXT("ToggleGamePause"), TEXT("pause") }, FPlain{ TEXT("ToggleAlignment"), TEXT("alignment") } })
	{
		const TCHAR* What = P.Command;
		V.RegisterNative(Sam, P.Native, [Command, What](FNativeCall&) { Command(What, FString()); });
	}
	for (const FPlain& P : { FPlain{ TEXT("OpenMenu"), TEXT("open") }, FPlain{ TEXT("PushMenu"), TEXT("push") }, FPlain{ TEXT("PopMenuTo"), TEXT("popto") },
		FPlain{ TEXT("ShowNotification"), TEXT("notify") }, FPlain{ TEXT("SetNotification"), TEXT("notify") }, FPlain{ TEXT("SetTitle"), TEXT("title") },
		FPlain{ TEXT("SetError"), TEXT("error") }, FPlain{ TEXT("LogMenu"), TEXT("log") } })
	{
		const TCHAR* What = P.Command;
		V.RegisterNative(Sam, P.Native, [Command, Str, What](FNativeCall& C) { Command(What, Str(C, 0)); });
	}
	V.RegisterNative(Sam, TEXT("ReloadMenus"), [Self, Command](FNativeCall&)
	{
		Reload(*Self);
		Command(TEXT("reload"), FString());
	});

	// ---- Latent replies (the menu's RESULT codes: 5 values, 6 items, 7 names)
	V.RegisterNative(Sam, TEXT("SetValues"), [Reply](FNativeCall& C) { Reply(5, {}, C.Args.Num() ? Values(C.Args[0]) : TArray<FScriptValue>()); });
	V.RegisterNative(Sam, TEXT("SetItems"), [Reply](FNativeCall& C)
	{
		Reply(6, C.Args.Num() ? Strings(C.Args[0]) : TArray<FString>(), C.Args.Num() > 1 ? Values(C.Args[1]) : TArray<FScriptValue>());
	});
	V.RegisterNative(Sam, TEXT("SetNames"), [Reply](FNativeCall& C) { Reply(7, C.Args.Num() ? Strings(C.Args[0]) : TArray<FString>(), {}); });

	// ---- The target
	V.RegisterNative(Sam, TEXT("GetRefr"), [Self](FNativeCall& C) { C.Result = FormValue(*Self, CESam::Target(*Self), TEXT("ObjectReference")); });
	V.RegisterNative(Sam, TEXT("GetNonActorRefr"), [Self](FNativeCall& C)
	{
		const FFormKey Selected = ConsoleSelected(*Self);
		C.Result = !Selected.IsNull() && !IsActor(*Self, Selected) ? FormValue(*Self, Selected, TEXT("ObjectReference")) : FScriptValue();
	});

	// ---- Free camera roll (the menu's camera; kept here so Get answers what Set gave)
	V.RegisterNative(Sam, TEXT("GetFlyCamRoll"), [Self](FNativeCall& C) { C.Result = FScriptValue::MakeFloat(Data(*Self).FlyCamRoll); });
	V.RegisterNative(Sam, TEXT("SetFlyCamRoll"), [Self, Command](FNativeCall& C)
	{
		const float Roll = C.Args.Num() ? C.Args[0].AsFloat() : 0.f;
		Data(*Self).FlyCamRoll = Roll;
		Command(TEXT("flycamroll"), FString::SanitizeFloat(Roll));
	});

	// ---- Paths
	V.RegisterNative(Sam, TEXT("GetFilename"), [Str](FNativeCall& C) { C.Result = FScriptValue::MakeString(CESamDetail::GetFilename(Str(C, 0))); });
	V.RegisterNative(Sam, TEXT("GetRelativePath"), [Str](FNativeCall& C)
	{
		C.Result = FScriptValue::MakeString(CESamDetail::GetRelativePath(Str(C, 0), Str(C, 1), Str(C, 2)));
	});
}
