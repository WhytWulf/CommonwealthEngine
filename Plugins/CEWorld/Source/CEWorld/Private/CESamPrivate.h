// SPDX-License-Identifier: MIT
#pragma once

// The Screen Archer Menu's posing, inside the module: what CESamPosing.cpp and CESamNatives.cpp share, and the pure
// parts the tests reach (edit history, composing a pose, path helpers).

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEScript/ScriptVM.h"
#include "CEWorld/CESamPosing.h"
#include "CEWorld/CESkeletalAdjustments.h"

class UCEScriptSubsystem;
struct FCEScriptState;

namespace CESamDetail
{
	using FNodes = TArray<TPair<FString, FCESafTransform>>;

	/** One undoable change: an adjustment's nodes before and after. */
	struct FHistoryStep
	{
		int32 Handle = 0;
		FNodes Before, After;
	};

	/** An actor's undo / redo steps. Begin / End bracket an edit (a slider drag); Record adds a finished one. */
	struct CEWORLD_API FHistory
	{
		static constexpr int32 MaxSteps = 100;
		TArray<FHistoryStep> Undo, Redo;
		bool bOpen = false;
		int32 OpenHandle = 0;
		FNodes OpenBefore;

		void Begin(const FCESafActor& Actor, int32 Handle);
		/** Closes the open edit: a step if the adjustment changed. False if nothing was open or nothing changed. */
		bool End(const FCESafActor& Actor);
		void Record(int32 Handle, FNodes Before, FNodes After);
		/** Puts the adjustment back as it was before the last step (Revision bumped); false if there's none, or its
		 *  adjustment is gone (the step is dropped). */
		bool StepUndo(FCESafActor& Actor);
		bool StepRedo(FCESafActor& Actor);
		void Clear() { Undo.Reset(); Redo.Reset(); bOpen = false; OpenBefore.Reset(); }
	};

	/** Whether two node lists hold the same offsets (in any order). */
	CEWORLD_API bool SameNodes(const FNodes& A, const FNodes& B);
	/** Every adjustment of the actor's offsets folded into one per node (scales applied; positions and angles added,
	 *  scales multiplied), in first-seen order: what a saved pose holds. */
	CEWORLD_API FNodes ComposedNodes(const FCESafActor& Actor);
	/** Puts a pose on an actor: its "pose" adjustments replaced by one holding Nodes. Returns the new adjustment's index. */
	CEWORLD_API int32 ApplyPose(FCESafActor& Actor, int32 Handle, const FString& Name, const FString& File, FNodes Nodes);
	/** The offset that undoes T (position and angles reversed, scale inverted). */
	CEWORLD_API FCESafTransform Negated(const FCESafTransform& T);

	/** SAM.GetFilename: "Data\...\Sub\Name.json" -> "Name". */
	CEWORLD_API FString GetFilename(const FString& Path);
	/** SAM.GetRelativePath: Path under Root, without Extension: "Sub\Name". Path itself if it isn't under Root. */
	CEWORLD_API FString GetRelativePath(const FString& Root, const FString& Extension, const FString& Path);
	/** A data folder as the VFS spells it: "Data\F4SE\Plugins\SAF\Adjustments\" -> "f4se/plugins/saf/adjustments". */
	CEWORLD_API FString DataFolder(const FString& Folder);
}

/** Private access for the SAM code (a friend of UCEScriptSubsystem). Game thread, host only. */
struct FCESamAccess
{
	static FCEScriptState* State(const UCEScriptSubsystem& S);
	static FFormKey ConsoleSelected(const UCEScriptSubsystem& S);
	static int32 AddAdjustment(UCEScriptSubsystem& S, const FFormKey& Actor, FCESafAdjustment Adjustment);
	static bool IsActor(const UCEScriptSubsystem& S, const FFormKey& Reference);
	static CEScript::FScriptValue FormValue(UCEScriptSubsystem& S, const FFormKey& Form, FName Type);
	static FFormKey FormOf(const UCEScriptSubsystem& S, const TSharedPtr<CEScript::FScriptInstance>& Instance);
	static CEScript::FScriptVM* VM(UCEScriptSubsystem& S);
	/** The SAM natives (CESamNatives.cpp), when ScreenArcherMenu.dll is installed; called from RegisterSafNatives. */
	static void RegisterNatives(UCEScriptSubsystem& S);

	/** What SAM keeps per script subsystem (not saved): the read data files, undo history, the fly camera's roll. */
	struct FSamData
	{
		const void* ForData = nullptr; // the game data the files were read from
		bool bMenusRead = false, bIdlesRead = false;
		TArray<CESam::FMenuFile> MenuFiles;
		struct FRaceIdles { FFormKey Race; FFormKey Reset, APose; FString Behavior, Event; };
		TArray<FRaceIdles> RaceIdles;
		TMap<FFormKey, CESamDetail::FHistory> Histories;
		float FlyCamRoll = 0.f;
	};
	static FSamData& Data(const UCEScriptSubsystem& S);
	/** Forgets the read files (SAM.ReloadMenus, `sm reloadmenus`). */
	static void Reload(const UCEScriptSubsystem& S);
};
