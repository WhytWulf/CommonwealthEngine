// SPDX-License-Identifier: MIT
// The mod settings menu's side of the scripts (MCM): reading and setting controls' values, running their actions,
// and the events MCM sends mods. The menu itself is the game module's (CEModSettingsScreen.cpp).
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEGameData.h"
#include "CEData/McmConfig.h"
#include "CEScript/ScriptVM.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

using namespace CEScript;

namespace
{
	/** "Plugin.esp|800" (MCM's form references). */
	FFormKey ParseMcmForm(const FString& Text)
	{
		FString Plugin, Id;
		if (!Text.Split(TEXT("|"), &Plugin, &Id)) return FFormKey();
		Id.TrimStartAndEndInline();
		if (Id.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Id.RightChopInline(2);
		return FFormKey(FName(*Plugin.TrimStartAndEnd()), FParse::HexNumber(*Id) & 0xFFFFFF);
	}

	/** "name:section" as MCM writes ids, lower case as the settings are keyed. */
	FString SettingKey(const FString& Id) { return Id.ToLower(); }

	FString FormatValue(const FScriptValue& V, const FString& SourceType)
	{
		if (SourceType.EndsWith(TEXT("Bool"))) return V.AsBool() ? TEXT("1") : TEXT("0");
		if (SourceType.EndsWith(TEXT("Int"))) return FString::FromInt(V.AsInt());
		return FString::SanitizeFloat(V.AsFloat());
	}
}

FString UCEScriptSubsystem::McmGetValue(const FString& ModName, const FMcmControl& Control)
{
	const FString& Type = Control.SourceType;
	if (Type.StartsWith(TEXT("ModSetting")))
	{
		const FString* Value = McmSettings(ModName).Find(SettingKey(Control.Id));
		return Value ? *Value : FString();
	}
	if (Type == TEXT("GlobalValue"))
	{
		const FFormKey Global = ParseMcmForm(Control.SourceForm);
		if (Global.IsNull()) return FString();
		const float V = GlobalValue(Global);
		return FMath::IsNearlyEqual(V, FMath::RoundToFloat(V)) ? FString::FromInt(FMath::RoundToInt(V)) : FString::SanitizeFloat(V);
	}
	if (Type.StartsWith(TEXT("PropertyValue")) && EnsureVM())
	{
		const FFormKey Form = ParseMcmForm(Control.SourceForm);
		if (Form.IsNull()) return FString();
		const FName Property(*Control.PropertyName);
		for (const TSharedPtr<FScriptInstance>& Script : GetObject(Form)->Scripts)
		{
			if (!Script || !Script->Class || (!Control.ScriptName.IsEmpty() && !Script->Class->IsA(FName(*Control.ScriptName)))) continue;
			const FScriptClass::FProperty* P = Script->Class->FindProperty(Property);
			if (P && P->AutoVariable != INDEX_NONE && Script->Variables.IsValidIndex(P->AutoVariable)) return FormatValue(Script->Variables[P->AutoVariable], Type);
			if (P)
			{
				static TSet<FString> Logged;
				const FString What = Control.SourceForm + TEXT(".") + Control.PropertyName;
				if (!Logged.Contains(What))
				{
					Logged.Add(What);
					UE_LOG(LogCEWorld, Warning, TEXT("MCM %s: property %s of %s has no variable to read (auto variable %d, getter %d)"),
						*ModName, *Control.PropertyName, *Script->Class->Name.ToString(), P->AutoVariable, P->Getter ? 1 : 0);
				}
			}
		}
	}
	return FString();
}

FString UCEScriptSubsystem::McmGetText(const FMcmControl& Control)
{
	if (!Control.HasScriptText()) return Control.Text;
	if (!EnsureVM()) return FString();
	const FFormKey Form = ParseMcmForm(Control.TextForm);
	if (Form.IsNull()) return FString();
	const FName Property(*Control.TextProperty);
	for (const TSharedPtr<FScriptInstance>& Script : GetObject(Form)->Scripts)
	{
		if (!Script || !Script->Class || (!Control.TextScript.IsEmpty() && !Script->Class->IsA(FName(*Control.TextScript)))) continue;
		const FScriptClass::FProperty* P = Script->Class->FindProperty(Property);
		if (P && P->AutoVariable != INDEX_NONE && Script->Variables.IsValidIndex(P->AutoVariable)) return Script->Variables[P->AutoVariable].AsString();
	}
	return FString();
}

void UCEScriptSubsystem::McmStoreSettings(const FString& ModName, const TArray<TPair<FString, FString>>& Values)
{
	TMap<FString, FString>& Settings = McmSettings(ModName);
	TMap<FString, FString>& Changed = State->McmChanged.FindOrAdd(ModName.ToLower());
	for (const TPair<FString, FString>& Pair : Values)
	{
		Settings.Add(SettingKey(Pair.Key), Pair.Value);
		Changed.Add(Pair.Key, Pair.Value); // (keys compare without case; the file keeps the mod's spelling)
	}
	// Saved/MCM/Settings/<mod>.ini, by section as MCM's own files are.
	// (Queued script work, the action and the event included, runs on the scripts' own tick.)
	TMap<FString, TArray<FString>> Sections;
	for (const TPair<FString, FString>& Pair : Changed)
	{
		FString Name, Section;
		if (!Pair.Key.Split(TEXT(":"), &Name, &Section)) { Name = Pair.Key; Section = TEXT("main"); }
		Sections.FindOrAdd(Section).Add(Name + TEXT("=") + Pair.Value);
	}
	FString Text;
	for (const TPair<FString, TArray<FString>>& Section : Sections) Text += TEXT("[") + Section.Key + TEXT("]\n") + FString::Join(Section.Value, TEXT("\n")) + TEXT("\n");
	FFileHelper::SaveStringToFile(Text, *FPaths::Combine(FCEGameData::SavedDir(), TEXT("MCM"), TEXT("Settings"), ModName + TEXT(".ini")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

void UCEScriptSubsystem::McmSetValue(const FString& ModName, const FMcmControl& Control, const FString& Value)
{
	const FString& Type = Control.SourceType;
	if (Type.StartsWith(TEXT("ModSetting")))
	{
		McmStoreSettings(ModName, { TPair<FString, FString>(Control.Id, Value) });
	}
	else if (Type == TEXT("GlobalValue"))
	{
		const FFormKey Global = ParseMcmForm(Control.SourceForm);
		if (!Global.IsNull()) State->Globals.Add(Global, FCString::Atof(*Value));
	}
	else if (Type.StartsWith(TEXT("PropertyValue")) && EnsureVM())
	{
		const FFormKey Form = ParseMcmForm(Control.SourceForm);
		const FName Property(*Control.PropertyName);
		const FScriptValue V = Type.EndsWith(TEXT("Bool")) ? FScriptValue::MakeBool(FCString::Atoi(*Value) != 0 || Value.Equals(TEXT("true"), ESearchCase::IgnoreCase))
			: Type.EndsWith(TEXT("Int")) ? FScriptValue::MakeInt(FCString::Atoi(*Value)) : FScriptValue::MakeFloat(FCString::Atof(*Value));
		bool bSet = false;
		if (!Form.IsNull())
		{
			for (const TSharedPtr<FScriptInstance>& Script : GetObject(Form)->Scripts)
			{
				if (!Script || !Script->Class || (!Control.ScriptName.IsEmpty() && !Script->Class->IsA(FName(*Control.ScriptName)))) continue;
				if (Script->Class->FindProperty(Property) && VM->SetPropertyInitial(Script, Property, V)) { bSet = true; break; }
			}
		}
		if (!bSet) UE_LOG(LogCEWorld, Warning, TEXT("MCM %s: no property %s on %s"), *ModName, *Control.PropertyName, *Control.SourceForm);
	}
	UE_LOG(LogCEWorld, Log, TEXT("MCM %s: %s (%s) = %s"), *ModName, *Control.Text, Control.Id.IsEmpty() ? *Control.PropertyName : *Control.Id, *Value);
	if (Control.bHasAction) McmRunAction(Control, Value);
	if (Type.StartsWith(TEXT("ModSetting")))
	{
		SendExternalEvent(TEXT("OnMCMSettingChange|") + ModName, { FScriptValue::MakeString(ModName), FScriptValue::MakeString(Control.Id) });
	}
}

void UCEScriptSubsystem::McmRunAction(const FMcmControl& Control, const FString& Value)
{
	if (Control.bHasAction) McmRunActionOf(Control.Action, Value, Control.Id);
}

void UCEScriptSubsystem::McmRunActionOf(const FMcmAction& A, const FString& Value, const FString& Context)
{
	if (!EnsureVM()) return;
	if (A.Type == TEXT("RunConsoleCommand"))
	{
		if (RunConsoleCommand && !A.Command.IsEmpty()) RunConsoleCommand(A.Command);
		else UE_LOG(LogCEWorld, Warning, TEXT("MCM: console command not run (%s)"), *A.Command);
		return;
	}
	if (A.Type == TEXT("SendEvent"))
	{
		// The form's scripts hear OnControlDown(id) now (OnControlUp(id, held) when the key comes up: McmHotkeyKey).
		const FFormKey Form = ParseMcmForm(A.Form);
		if (!Form.IsNull()) VM->SendEvent(GetObject(Form), TEXT("OnControlDown"), { FScriptValue::MakeString(Context) });
		return;
	}
	const bool bGlobal = A.Type == TEXT("CallGlobalFunction");
	if (!bGlobal && A.Type != TEXT("CallFunction"))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("MCM: action type %s not supported"), *A.Type);
		return;
	}
	const FName Function(*A.Function);
	// The instance (or class) whose function it is.
	TSharedPtr<FScriptInstance> Self;
	const FScriptFunction* F = nullptr;
	if (bGlobal)
	{
		const FScriptClass* Class = VM->GetClass(FName(*A.Script));
		F = Class ? Class->FindFunction(Function, NAME_None) : nullptr;
	}
	else
	{
		const FFormKey Form = ParseMcmForm(A.Form);
		if (!Form.IsNull())
		{
			const TSharedRef<FScriptGameObject> Object = GetObject(Form);
			for (const TSharedPtr<FScriptInstance>& Script : Object->Scripts)
			{
				if (!Script || !Script->Class || (!A.Script.IsEmpty() && !Script->Class->IsA(FName(*A.Script)))) continue;
				if (const FScriptFunction* Found = Script->Class->FindFunction(Function, Script->State)) { Self = Script; F = Found; break; }
			}
		}
	}
	if (!F)
	{
		UE_LOG(LogCEWorld, Warning, TEXT("MCM: no function %s on %s"), *A.Function, bGlobal ? *A.Script : *A.Form);
		return;
	}
	// Arguments: typed by their {i}/{f}/{b}/{s} prefix, else by the function's parameters.
	const TArray<TPair<TCHAR, FString>> Params = CEData::McmActionParams(A.Params, Value);
	TArray<FScriptValue> Args;
	for (int32 i = 0; i < Params.Num(); ++i)
	{
		TCHAR T = Params[i].Key;
		const FString& Text = Params[i].Value;
		if (T == 0 && F->Pex && F->Pex->Params.IsValidIndex(i))
		{
			const FString PT = F->Pex->Params[i].Type.ToString();
			T = PT.Equals(TEXT("Int"), ESearchCase::IgnoreCase) ? 'i' : PT.Equals(TEXT("Float"), ESearchCase::IgnoreCase) ? 'f'
				: PT.Equals(TEXT("Bool"), ESearchCase::IgnoreCase) ? 'b' : 's';
		}
		switch (T)
		{
		case 'i': Args.Add(FScriptValue::MakeInt(FCString::Atoi(*Text))); break;
		case 'f': Args.Add(FScriptValue::MakeFloat(FCString::Atof(*Text))); break;
		case 'b': Args.Add(FScriptValue::MakeBool(FCString::Atoi(*Text) != 0 || Text.Equals(TEXT("true"), ESearchCase::IgnoreCase))); break;
		default: Args.Add(FScriptValue::MakeString(Text)); break;
		}
	}
	VM->Call(Self, Function, MoveTemp(Args), bGlobal ? FName(*A.Script) : NAME_None);
}

void UCEScriptSubsystem::McmMenuEvent(const FString& ModName, bool bOpen)
{
	SendExternalEvent((bOpen ? TEXT("OnMCMMenuOpen|") : TEXT("OnMCMMenuClose|")) + ModName, { FScriptValue::MakeString(ModName) });
}

void UCEScriptSubsystem::SendExternalEvent(const FString& Event, const TArray<FScriptValue>& Args)
{
	if (!EnsureVM()) return;
	const FString Key = Event.ToLower();
	State->ExternalListeners.RemoveAll([](const FCEScriptState::FExternalListener& L) { return !L.Listener.IsValid(); });
	for (const FCEScriptState::FExternalListener& L : State->ExternalListeners)
	{
		if (L.Event == Key) VM->Call(L.Listener.Pin(), L.Callback, Args);
	}
}

// ---------------------------------------------------------------- hotkeys
namespace
{
	FString HotkeyKey(const FString& Mod, const FString& Id) { return (Mod + TEXT("|") + Id).ToLower(); }
	FString SavedKeybindsPath() { return FPaths::Combine(FCEGameData::SavedDir(), TEXT("MCM"), TEXT("Settings"), TEXT("Keybinds.json")); }
}

void UCEScriptSubsystem::McmLoadHotkeys()
{
	if (bMcmHotkeysLoaded) return;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return;
	bMcmHotkeysLoaded = true;
	auto ReadText = [&](const FString& Path, FString& Out)
	{
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data->GetVfs().ReadFile(Path, Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	};
	// What each mod's hotkeys do.
	for (const FString& Path : Data->GetVfs().FindPaths(TEXT("mcm/config/"), TEXT("/keybinds.json")))
	{
		FString Text, Mod, Error;
		TArray<FMcmKeybind> Keys;
		if (!ReadText(Path, Text) || !CEData::ReadMcmKeybinds(Text, Mod, Keys, Error))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("MCM: %s unreadable: %s"), *Path, *Error);
			continue;
		}
		if (Mod.IsEmpty()) Mod = FPaths::GetCleanFilename(FPaths::GetPath(Path)); // (the folder is the mod's name)
		for (FMcmKeybind& K : Keys) McmHotkeyActions.Add(HotkeyKey(Mod, K.Id), MoveTemp(K));
	}
	// The keys bound: ours once saved, else the modlist's.
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *SavedKeybindsPath())) ReadText(TEXT("mcm/settings/keybinds.json"), Text);
	if (!Text.IsEmpty()) CEData::ReadMcmKeyBindings(Text, McmBindings);
	int32 Usable = 0;
	for (const FMcmKeyBinding& B : McmBindings) Usable += McmHotkeyActions.Contains(HotkeyKey(B.ModName, B.Id)) ? 1 : 0;
	UE_LOG(LogCEWorld, Log, TEXT("MCM: %d hotkeys from mods, %d bound (%d to installed mods)"), McmHotkeyActions.Num(), McmBindings.Num(), Usable);
}

void UCEScriptSubsystem::McmSaveHotkeys()
{
	FFileHelper::SaveStringToFile(CEData::WriteMcmKeyBindings(McmBindings), *SavedKeybindsPath(), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

void UCEScriptSubsystem::McmSetHotkey(const FString& ModName, const FString& Id, int32 KeyCode, int32 Modifiers)
{
	McmLoadHotkeys();
	McmBindings.RemoveAll([&](const FMcmKeyBinding& B)
	{
		// Its old key, and (as MCM does) whatever else had the new one.
		return (B.ModName.Equals(ModName, ESearchCase::IgnoreCase) && B.Id.Equals(Id, ESearchCase::IgnoreCase))
			|| (KeyCode > 0 && B.KeyCode == KeyCode && B.Modifiers == Modifiers);
	});
	if (KeyCode > 0) McmBindings.Add({ ModName, Id, KeyCode, Modifiers });
	McmSaveHotkeys();
	UE_LOG(LogCEWorld, Log, TEXT("MCM %s: hotkey %s = %d;%d"), *ModName, *Id, KeyCode, Modifiers);
}

TMap<FString, FString> UCEScriptSubsystem::McmHotkeys(const FString& ModName)
{
	McmLoadHotkeys();
	TMap<FString, FString> Out;
	for (const FMcmKeyBinding& B : McmBindings)
	{
		if (B.ModName.Equals(ModName, ESearchCase::IgnoreCase)) Out.Add(B.Id, FString::Printf(TEXT("%d;%d"), B.KeyCode, B.Modifiers));
	}
	return Out;
}

void UCEScriptSubsystem::McmHotkeyKey(int32 Code, bool bDown, float Held)
{
	McmLoadHotkeys();
	if (!bDown)
	{
		FString Id;
		if (McmHeld.RemoveAndCopyValue(Code, Id))
		{
			FString Mod, Name;
			Id.Split(TEXT("|"), &Mod, &Name);
			if (const FMcmKeybind* K = McmHotkeyActions.Find(Id))
			{
				const FFormKey Form = ParseMcmForm(K->Action.Form);
				if (!Form.IsNull()) VM->SendEvent(GetObject(Form), TEXT("OnControlUp"), { FScriptValue::MakeString(K->Id), FScriptValue::MakeFloat(Held) });
			}
		}
		return;
	}
	if (McmBindings.IsEmpty()) return;
	// The modifiers held (a modifier key itself is just a key).
	auto Down = [this](int32 A, int32 B) { return KeysDown.Contains(A) || KeysDown.Contains(B); };
	const bool bModifierKey = Code >= 0xA0 && Code <= 0xA5;
	const int32 Modifiers = bModifierKey ? 0 : (Down(0xA0, 0xA1) ? 1 : 0) | (Down(0xA2, 0xA3) ? 2 : 0) | (Down(0xA4, 0xA5) ? 4 : 0);
	for (const FMcmKeyBinding& B : TArray<FMcmKeyBinding>(McmBindings))
	{
		if (B.KeyCode != Code || B.Modifiers != Modifiers) continue;
		const FString Key = HotkeyKey(B.ModName, B.Id);
		const FMcmKeybind* K = McmHotkeyActions.Find(Key);
		if (!K) continue; // (a mod the list doesn't have)
		UE_LOG(LogCEWorld, Log, TEXT("MCM %s: hotkey %s (%s)"), *B.ModName, *B.Id, *K->Action.Type);
		if (K->Action.Type == TEXT("SendEvent")) McmHeld.Add(Code, Key);
		McmRunActionOf(K->Action, FString(), K->Id);
	}
}
