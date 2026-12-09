// SPDX-License-Identifier: MIT
// Papyrus Script Runner, from its published script declarations and its own Flash menu (the DLL is never used). The
// mod's work is in Interface/PapyrusScriptRunner.swf: the global PapyrusScriptRunner.OnGameStart registers and opens
// that menu, which reads F4SE/Plugins/PapyrusScriptRunner/Scripts/*.json and calls the functions they name through
// f4se.CallGlobalFunctionNoWait / CallFunctionNoWait (both the custom menu host's); OnGameLoad has it run the ones
// meant for every load. The DLL calls those two: here OnGameStart with the first game this session (new or loaded),
// OnGameLoad after every save loaded, alongside the Papyrus Common Library's runner, and only with its DLL in the
// load order (FCEGameData::HasF4sePlugin). The rest: console helpers, editor ids, binding a script to a form.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;

namespace
{
	/** The first game this session has had its OnGameStart (the process's, as the DLL's would be). */
	bool GScriptRunnerBegun = false;
	const TCHAR* const RunnerClass = TEXT("PapyrusScriptRunner");
}

void UCEScriptSubsystem::RunScriptRunnerStartup(bool bFromSave)
{
	ConsoleSelected = FFormKey();
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !Data->HasF4sePlugin(TEXT("PapyrusScriptRunner.dll")) || !VM) return;
	const FScriptClass* Class = VM->GetClass(RunnerClass);
	if (!Class) return;
	TArray<const TCHAR*> Events;
	if (!GScriptRunnerBegun) Events.Add(TEXT("OnGameStart"));
	if (bFromSave) Events.Add(TEXT("OnGameLoad"));
	GScriptRunnerBegun = true;
	for (const TCHAR* Event : Events)
	{
		if (!Class->FindFunction(Event, NAME_None)) continue;
		UE_LOG(LogCEWorld, Log, TEXT("Papyrus Script Runner: %s"), Event);
		VM->Call(nullptr, Event, {}, RunnerClass);
	}
}

void UCEScriptSubsystem::RegisterScriptRunnerNatives()
{
	using SV = FScriptValue;
	FScriptVM& V = *VM;
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	const FName Runner(RunnerClass);

	// The menu's own object (f4se.plugins.PapyrusScriptRunner): bindFormByID(id) readies a form id to go to Papyrus as
	// {__type__, __handleLow__}; every form here can, so there's nothing to do.
	if (const TSharedPtr<const FCEGameData> Data = GameData(); Data && Data->HasF4sePlugin(TEXT("PapyrusScriptRunner.dll")))
	{
		FMenuPlugin Plugin;
		Plugin.Methods = { TEXT("bindFormByID") };
		Plugin.Call = [](const FString&, const TArray<SV>&) { return SV(); };
		MenuPlugins.Add(RunnerClass, MoveTemp(Plugin));
	}

	V.RegisterNative(Runner, TEXT("GetVersion"), [](FNativeCall& C) { C.Result = SV::MakeFloat(1.4f); });
	// The menu it registers (ui.RegisterCustomMenu name, and its movie under Interface/).
	V.RegisterNative(Runner, TEXT("GetMenuName"), [](FNativeCall& C) { C.Result = SV::MakeString(RunnerClass); });
	V.RegisterNative(Runner, TEXT("GetMenuPath"), [](FNativeCall& C) { C.Result = SV::MakeString(RunnerClass); });

	// ---------------------------------------------------------------- the console
	for (const TCHAR* Print : { TEXT("PrintToConsole"), TEXT("PrintLineToConsole") })
	{
		V.RegisterNative(Runner, Print, [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Log, TEXT("Papyrus console: %s"), *Str(C, 0)); });
	}
	// The console's history isn't kept for scripts.
	V.RegisterNative(Runner, TEXT("GetConsoleHistory"), [](FNativeCall& C) { C.Result = SV::MakeString(FString()); });
	V.RegisterNative(Runner, TEXT("SetConsoleHistory"), [](FNativeCall&) {});
	V.RegisterNative(Runner, TEXT("ClearConsole"), [](FNativeCall&) {});
	// ExecuteConsoleCommand(command, target, silent): a target goes first ("id.command").
	V.RegisterNative(Runner, TEXT("ExecuteConsoleCommand"), [this, Str](FNativeCall& C)
	{
		const FFormKey On = ArgForm(C, 1);
		const FString Prefix = On.IsNull() ? FString() : FString::Printf(TEXT("%08X."), uint32(FullFormIdOf(FormValue(On, TEXT("ObjectReference")))));
		if (RunConsoleCommand && !Str(C, 0).IsEmpty()) RunConsoleCommand(Prefix + Str(C, 0));
	});
	// The console's selected reference: what a script picked, else what's under the crosshair.
	V.RegisterNative(Runner, TEXT("GetSelectedConsoleRef"), [this](FNativeCall& C)
	{
		const FFormKey Ref = ConsoleSelectedReference();
		C.Result = Ref.IsNull() ? SV() : FormValue(Ref, TEXT("ObjectReference"));
	});
	V.RegisterNative(Runner, TEXT("SetSelectedConsoleRef"), [this](FNativeCall& C) { ConsoleSelected = ArgForm(C, 0); });
	V.RegisterNative(Runner, TEXT("GetSelectableConsoleRefs"), [this](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("ObjectReference");
		if (const FFormKey Ref = ConsoleSelectedReference(); !Ref.IsNull()) A->Items.Add(FormValue(Ref, TEXT("ObjectReference")));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(TEXT("Game"), TEXT("GetCurrentConsoleRef"), [this](FNativeCall& C)
	{
		const FFormKey Ref = ConsoleSelectedReference();
		C.Result = Ref.IsNull() ? SV() : FormValue(Ref, TEXT("ObjectReference"));
	});

	// ---------------------------------------------------------------- forms
	V.RegisterNative(Runner, TEXT("GetFormEditorID"), [this](FNativeCall& C)
	{
		FRecordData R;
		C.Result = SV::MakeString(ReadRecord(ArgForm(C, 0), R) ? R.GetString(CEData::MakeTag("EDID")) : FString());
	});
	// GetFormByEditorID(id): the form of any kind with that editor id (the kinds scripts name, commonest first).
	V.RegisterNative(Runner, TEXT("GetFormByEditorID"), [this, Str](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString Id = Str(C, 0);
		if (!Data || Id.IsEmpty()) return;
		static const char* const Kinds[] = { "QUST", "GLOB", "KYWD", "FLST", "FACT", "NPC_", "SPEL", "MGEF", "PERK", "WEAP", "ARMO", "AMMO", "ALCH", "MISC",
			"BOOK", "KEYM", "NOTE", "CMPO", "OMOD", "COBJ", "LVLI", "LVLN", "MESG", "ACTI", "CONT", "DOOR", "FURN", "STAT", "SCOL", "MSTT", "LIGH", "TERM",
			"FLOR", "IDLM", "AVIF", "RACE", "CELL", "WRLD", "LCTN", "LCRT", "SNDR", "SOUN", "MUSC", "IMAD", "WTHR", "OTFT", "ENCH", "HDPT", "EXPL", "PROJ",
			"HAZD", "TXST", "EQUP", "ARMA", "SCEN", "DIAL", "PACK", "VTYP", "CLAS", "IDLE", "SMQN", "LGTM", "INNR", "KSSM", "AORU", "SCCO" };
		for (const char* Kind : Kinds)
		{
			const uint32 Type = uint32(uint8(Kind[0])) | uint32(uint8(Kind[1])) << 8 | uint32(uint8(Kind[2])) << 16 | uint32(uint8(Kind[3])) << 24;
			const FFormKey Form = Type == CEData::MakeTag("CELL") ? Data->GetDatabase().FindCellByEditorId(Id)
				: Type == CEData::MakeTag("WRLD") ? Data->GetDatabase().FindWorldByEditorId(Id)
				: Data->GetDatabase().FindByEditorId(Type, Id);
			if (!Form.IsNull()) { C.Result = FormValue(Form, TEXT("Form")); return; }
		}
	});
	// IsPapyrusScriptBound(form, script) / BindPapyrusScript(form, script): a script on the form, attaching it if
	// asked (for this session: a runner's config binds again every game).
	V.RegisterNative(Runner, TEXT("IsPapyrusScriptBound"), [this, Str](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		C.Result = SV::MakeBool(!Form.IsNull() && VM->InstanceAs(GetObject(Form), FName(*Str(C, 1))).IsValid());
	});
	V.RegisterNative(Runner, TEXT("BindPapyrusScript"), [this, Str](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		const FName Script(*Str(C, 1));
		C.Result = SV::MakeBool(false);
		if (Form.IsNull() || Script.IsNone() || !VM->GetClass(Script)) return;
		const TSharedRef<FScriptGameObject> Obj = GetObject(Form);
		if (VM->InstanceAs(Obj, Script).IsValid()) { C.Result = SV::MakeBool(true); return; }
		const TSharedPtr<FScriptInstance> Made = VM->Attach(Obj, Script);
		if (Made) UE_LOG(LogCEWorld, Log, TEXT("Papyrus Script Runner: bound %s to %s"), *Script.ToString(), *Form.ToString());
		C.Result = SV::MakeBool(Made.IsValid());
	});
}

FFormKey UCEScriptSubsystem::ConsoleSelectedReference() const
{
	if (!ConsoleSelected.IsNull()) return ConsoleSelected;
	return CrosshairReference ? CrosshairReference() : FFormKey();
}
