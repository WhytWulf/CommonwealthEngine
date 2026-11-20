// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * Condition functions this engine evaluates, by the game's function index (CTDA). Others evaluate as 0 (see
 * CEData::EvaluateConditions). Indices from public community documentation (xEdit definitions).
 */
enum class EConditionFunction : uint16
{
	GetValue = 14,
	GetDead = 46,
	GetSleeping = 49,
	GetIsRace = 69,
	GetIsID = 72,
	GetRandomPercent = 77,
	IsWeaponMagicOut = 101,
	GetSitting = 159,
	IsSwimming = 185,
	IsSneaking = 286,
	IsInCombat = 289,
	HasLinkedRef = 362,
	IsFurnitureEntryType = 439,
	GetGraphVariableFloat = 447,
	HasKeyword = 560,
	IsFurnitureExitType = 637,
	GetGraphVariableInt = 675,
	WornHasKeyword = 682,
	MovementIdleMatches = 744,
	CurrentFurnitureHasKeyword = 766,
};

/** One condition (CTDA, with its CIS1 / CIS2 string parameters): Function(Param1, Param2) compared with Value. */
struct CEDATA_API FCondition
{
	enum class ECompare : uint8 { Equal, NotEqual, Greater, GreaterOrEqual, Less, LessOrEqual };
	ECompare Compare = ECompare::Equal;
	/** 0x1 OR with the next, 0x2 use aliases, 0x4 Value is a global (Global), 0x8 use pack data, 0x10 swap subject and target. */
	uint8 Flags = 0;
	float Value = 0.f;
	FFormKey Global;
	uint16 Function = 0;
	/** Parameters as stored, and as forms (meaningful only for functions that take forms). */
	uint32 Param1 = 0, Param2 = 0;
	FFormKey Param1Form, Param2Form;
	/** String parameters (graph variable names and the like). */
	FString StringParam1, StringParam2;
	/** 0 subject, 1 target, 2 reference (Reference), 3 combat target, 4 linked reference, 5 quest alias... */
	uint32 RunOn = 0;
	FFormKey Reference;
	int32 Param3 = -1;

	bool IsOr() const { return (Flags & 0x1) != 0; }
	bool UsesGlobal() const { return (Flags & 0x4) != 0; }
	bool Is(EConditionFunction F) const { return Function == uint16(F); }
	/** Value compared as this condition says. */
	bool Test(float FunctionValue, float Against) const;
};

namespace CEData
{
	/** A record's conditions (CTDA each, followed by its optional CIS1 / CIS2), in order. */
	CEDATA_API void DecodeConditions(const FRecordData& Record, TArray<FCondition>& Out);
	/** The conditions among fields [FirstField, EndField) only (records with several condition lists: packages, quests). */
	CEDATA_API void DecodeConditions(const FRecordData& Record, int32 FirstField, int32 EndField, TArray<FCondition>& Out);

	/**
	 * Whether conditions hold, as the game combines them: OR binds tighter than AND (A or B, and C). Value gives a
	 * function's value for a condition (0 for functions the caller doesn't know); Global a global's value. Empty: true.
	 */
	CEDATA_API bool EvaluateConditions(TConstArrayView<FCondition> Conditions, TFunctionRef<float(const FCondition&)> Value,
		TFunctionRef<float(const FFormKey&)> Global);
}
