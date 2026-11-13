// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * Scripts attached to a record (VMAD): which Papyrus scripts, with what property values, plus the fragments of
 * quests, dialogue, scenes, packages, perks and terminals. Layout from xEdit's FO4 definitions.
 */
struct CEDATA_API FScriptPropertyValue
{
	enum class EType : uint8
	{
		None = 0, Object = 1, String = 2, Int = 3, Float = 4, Bool = 5, Variable = 6, Struct = 7,
		ObjectArray = 11, StringArray = 12, IntArray = 13, FloatArray = 14, BoolArray = 15, VariableArray = 16, StructArray = 17
	};
	EType Type = EType::None;
	/** Object: a form, or a quest alias (Alias >= 0, Form = the quest). */
	FFormKey Form;
	int16 Alias = -1;
	FString String;
	int32 Int = 0;
	float Float = 0.f;
	bool Bool = false;
	/** Arrays: elements (each of the element type); struct arrays: Struct per element in Elements. */
	TArray<FScriptPropertyValue> Elements;
	/** Struct: its members. */
	TArray<struct FScriptProperty> Members;

	static bool IsArray(EType T) { return uint8(T) >= 11; }
};

struct CEDATA_API FScriptProperty
{
	FString Name;
	/** 1 = edited, 3 = removed (a removed property keeps the script's default). */
	uint8 Flags = 0;
	FScriptPropertyValue Value;
};

struct CEDATA_API FScriptAttachment
{
	FString ScriptName;
	/** 0 local, 1 inherited, 2 removed, 3 inherited and removed. */
	uint8 Flags = 0;
	TArray<FScriptProperty> Properties;
	bool IsRemoved() const { return (Flags & 2) != 0; }
};

/** A fragment: a function on the record's fragment script run at some point (stage, begin/end, perk entry...). */
struct CEDATA_API FScriptFragment
{
	/** Quest: stage and log entry index. Info/scene/package: 0 begin, 1 end, 2 change. Perk: entry index. Scene phase:
	 * Index = phase, Stage = 0 start, 1 completion. Terminal: menu item index. */
	int32 Stage = 0;
	int32 Index = 0;
	FString ScriptName;
	FString Function;
};

struct CEDATA_API FScriptData
{
	TArray<FScriptAttachment> Scripts;
	/** The fragment script (quests, dialogue, scenes...), with its properties; empty name if none. */
	FScriptAttachment FragmentScript;
	TArray<FScriptFragment> Fragments;
	TArray<FScriptFragment> PhaseFragments;
	/** Quest aliases' scripts, by alias id. */
	TMap<int32, TArray<FScriptAttachment>> AliasScripts;

	bool IsEmpty() const { return Scripts.IsEmpty() && FragmentScript.ScriptName.IsEmpty() && AliasScripts.IsEmpty(); }
};

namespace CEData
{
	/** Decodes a record's VMAD (true with empty Out if it has none); false if it's malformed. */
	CEDATA_API bool DecodeScripts(const FRecordData& Record, FScriptData& Out, FString* OutError = nullptr);
}
