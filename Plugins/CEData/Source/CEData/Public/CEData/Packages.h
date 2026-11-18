// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/Conditions.h"

struct FRecordData;
class FFormDatabase;

/** Where a package happens (PLDT): a reference, a cell, near where the actor was placed, ... within Radius. */
struct CEDATA_API FPackageLocation
{
	enum EType : int32 { Reference = 0, Cell = 1, NearPackageStart = 2, NearEditorLocation = 3, ObjectId = 4, ObjectType = 5,
		NearLinkedReference = 6, AtPackageLocation = 7, RefAlias = 8, LocationAlias = 9, Target = 10, TargetLocation = 11, NearSelf = 12,
		EditorLocationCell = 13, RefCollectionAlias = 14, None = -1 };
	int32 Type = None;
	/** For the form types (reference, cell, object; the link's keyword for a linked reference). */
	FFormKey Form;
	/** The raw value (object type, alias index). */
	uint32 Value = 0;
	/** Game units. */
	int32 Radius = 0;
};

/** What a package acts on (PTDA): a specific reference, any object of a base or type, a linked reference, self... */
struct CEDATA_API FPackageTarget
{
	enum EType : int32 { Reference = 0, ObjectId = 1, ObjectType = 2, LinkedReference = 3, RefAlias = 4, InterruptData = 5, Self = 6, Keyword = 7, None = -1 };
	int32 Type = None;
	FFormKey Form;
	uint32 Value = 0;
	/** Count or distance. */
	int32 Count = 0;
};

/** One of a package's data inputs (ANAM type, then its value): the template's procedures read them by Index. */
struct CEDATA_API FPackageInput
{
	int32 Index = -1;
	/** "Location", "TargetSelector", "Bool", "Float", "Int", "SingleRef", "Topic", ... */
	FString Type;
	/** Bool, Int and Float values (Bool as 0/1). */
	float Number = 0.f;
	int32 Integer = 0;
	FPackageLocation Location;
	FPackageTarget Target;
	FFormKey Topic;
};

/** A node of a package's procedure tree: a Sequence / Selector / Simultaneous branch, or a Procedure (Travel, Sandbox, Sit...). */
struct CEDATA_API FPackageBranch
{
	/** "Sequence", "Selector", "Simultaneous", "Stacked", "Procedure", ... */
	FString Type;
	TArray<FCondition> Conditions;
	/** For branches: how many of the following entries (each with its own subtree) are its children; flags 0x1 repeat when complete. */
	int32 ChildCount = 0;
	uint32 BranchFlags = 0;
	/** For procedures: its name ("Travel", "Sandbox", "Sit", "Sleep", "UseIdleMarker", "Wait", "Follow", ...) and the inputs it reads. */
	FString Procedure;
	uint32 ProcedureFlags = 0;
	TArray<int32> Inputs;
	bool IsProcedure() const { return !Procedure.IsEmpty(); }
};

/** An AI package (PACK): when it applies (schedule, conditions) and what it does (a procedure tree, often its template's, fed its inputs). */
struct CEDATA_API FPackageInfo
{
	FFormKey Form;
	FString EditorId;
	uint32 Flags = 0;
	/** 18 package, 19 package template. */
	uint8 Type = 18;
	/** 0 walk, 1 jog, 2 run, 3 fast walk. */
	uint8 Speed = 0;
	uint16 InterruptFlags = 0;
	/** Schedule (PSDT): -1 for any. Day of week 0 Sunday..6, 7 weekdays, 8 weekends, 9 MWF, 10 TT. */
	int8 Month = -1, DayOfWeek = -1, Date = 0, Hour = -1, Minute = -1;
	int32 DurationMinutes = 0;
	TArray<FCondition> Conditions;
	FFormKey Template;
	/** Inputs by index; a package based on a template holds values for the template's public inputs. */
	TArray<FPackageInput> Inputs;
	/** Input names (template's UNAM/BNAM), by index. */
	TMap<int32, FString> InputNames;
	/** Procedure tree, depth first. */
	TArray<FPackageBranch> Tree;
	FFormKey OnBeginIdle, OnEndIdle, OnChangeIdle;
	/** QNAM: the quest whose aliases its locations and targets name. */
	FFormKey OwnerQuest;

	const FPackageInput* FindInput(int32 Index) const { return Inputs.FindByPredicate([Index](const FPackageInput& I) { return I.Index == Index; }); }
	/** The input a template named so ("Location", "Allow Sitting", ...), ignoring case and spaces. */
	const FPackageInput* FindInput(const FString& Name) const;
	/** Whether the schedule covers this time (hour 0-24 of the day, day of week 0 Sunday, day of month, month 0-11). */
	bool IsScheduled(float GameHour, int32 DayOfWeek = -1, int32 DayOfMonth = -1, int32 MonthOfYear = -1) const;
};

namespace CEData
{
	/** One PACK as stored (its own inputs and tree; see ResolvePackage for the template's). False if not a PACK. */
	CEDATA_API bool DecodePackage(const FRecordData& Record, FPackageInfo& Out);
	/** A package with its template's tree and input names, its own input values over the template's defaults. */
	CEDATA_API bool ResolvePackage(const FFormDatabase& Database, const FFormKey& Package, FPackageInfo& Out, FString* OutError = nullptr);
}
