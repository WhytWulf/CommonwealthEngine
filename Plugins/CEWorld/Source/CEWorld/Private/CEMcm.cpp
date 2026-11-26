// SPDX-License-Identifier: MIT
// The mod settings menu's side of the scripts (MCM): reading and setting controls' values, running their actions,
// and the events MCM sends mods. The menu itself is the game module's (CEModSettingsScreen.cpp).
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEWorldLog.h"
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
	FFileHelper::SaveStringToFile(Text, *FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("MCM"), TEXT("Settings"), ModName + TEXT(".ini")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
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
	if (!Control.bHasAction || !EnsureVM()) return;
	const FMcmAction& A = Control.Action;
	if (A.Type == TEXT("RunConsoleCommand"))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("MCM: console command actions aren't run (%s)"), *A.Command);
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
