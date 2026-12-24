// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Mod Configuration Menu pages (MCM/Config/<mod>/config.json), read as the MCM F4SE plugin describes them: each mod's
 * landing content and pages of controls, where each control's value lives (an ini setting, a global, a script property)
 * and what pressing it does.
 */
struct CEDATA_API FMcmAction
{
	/** CallFunction (on Form's script ScriptName, or any of its scripts), CallGlobalFunction (Script.Function), RunConsoleCommand. */
	FString Type;
	FString Form;
	FString Script;
	FString Function;
	/** As written: "{value}" is the control's value, "{i}", "{f}", "{b}", "{s}" type what follows. */
	TArray<FString> Params;
	FString Command;
};

struct CEDATA_API FMcmControl
{
	/** section, text, spacer, image, switcher, hiddenSwitcher, slider, stepper, dropdown, textinput, button, hotkey, positioner... */
	FString Type;
	FString Id;
	FString Text;
	FString Help;
	bool bHtml = false;
	/** ModSettingBool / Int / Float / String (Id is "setting:Section"), GlobalValue, PropertyValueBool / Int / Float. Empty: no value. */
	FString SourceType;
	/** "Plugin.esp|hex id". */
	FString SourceForm;
	FString PropertyName;
	FString ScriptName;
	float Min = 0.f, Max = 1.f, Step = 1.f;
	/** Stepper and dropdown choices (the value is the index). */
	TArray<FString> Options;
	/** A switcher that shows or hides a group (0: none). */
	int32 GroupControl = 0;
	/** Shown only when these groups' switchers are on: any of them (bAll false) or all. Empty: always. */
	TArray<int32> GroupCondition;
	bool bGroupConditionAll = false;
	bool bHasAction = false;
	FMcmAction Action;
	bool bRefreshMenu = false;
	/** textFromStringProperty: its text is a script's string property (read each time it's shown), not Text. */
	FString TextForm;
	FString TextScript;
	FString TextProperty;

	bool HasValue() const { return !SourceType.IsEmpty(); }
	bool HasScriptText() const { return !TextForm.IsEmpty() && !TextProperty.IsEmpty(); }
};

struct CEDATA_API FMcmPage
{
	/** Empty for the landing content. */
	FString Name;
	TArray<FMcmControl> Controls;
};

struct CEDATA_API FMcmMod
{
	FString ModName;
	FString DisplayName;
	TArray<FString> PluginRequirements;
	/** A translation file of the mod's own (FallUI's "$fallUILanguageFile", "${LANGUAGE_CODE}" for the language), as written. */
	FString LanguageFile;
	/** The landing content (if any) first, then the pages. */
	TArray<FMcmPage> Pages;
};

/** A mod's hotkey (MCM/Config/<mod>/keybinds.json): what pressing it does. SendEvent: the form hears OnControlDown /
 *  OnControlUp with the hotkey's id. */
struct CEDATA_API FMcmKeybind
{
	FString Id;
	FString Desc;
	FMcmAction Action;
};

/** A key bound to a hotkey (MCM/Settings/Keybinds.json): Windows virtual-key code, modifiers 1 Shift, 2 Ctrl, 4 Alt. */
struct CEDATA_API FMcmKeyBinding
{
	FString ModName;
	FString Id;
	int32 KeyCode = 0;
	int32 Modifiers = 0;
};

namespace CEData
{
	/** Reads a mod's keybinds.json. */
	CEDATA_API bool ReadMcmKeybinds(const FString& Json, FString& OutModName, TArray<FMcmKeybind>& Out, FString& OutError);
	/** Reads the bound keys (Keybinds.json); and writes them as MCM does. */
	CEDATA_API bool ReadMcmKeyBindings(const FString& Json, TArray<FMcmKeyBinding>& Out);
	CEDATA_API FString WriteMcmKeyBindings(TConstArrayView<FMcmKeyBinding> Bindings);

	/** Reads a config.json. False (with a reason) if it isn't one. */
	CEDATA_API bool ReadMcmConfig(const FString& Json, FMcmMod& Out, FString& OutError);

	/** Text for showing: HTML tags dropped (<br> and </p> become line breaks), entities decoded, runs of spaces folded. */
	CEDATA_API FString McmPlainText(const FString& Text);

	/** A control's action parameters with "{value}" filled in, each with the type it asks for ('i', 'f', 'b', 's', or 0 for "as the function's"). */
	CEDATA_API TArray<TPair<TCHAR, FString>> McmActionParams(const TArray<FString>& Params, const FString& Value);
}
