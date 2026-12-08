// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEScript/PexFile.h"

namespace CEScript
{
	/**
	 * Which native functions a set of scripts declares and how much the rest of the scripts call each one, so the
	 * natives that matter for a load order can be found (and whether each has an implementation yet). Natives are the
	 * vanilla game's, F4SE's (its scripts add native declarations to the game's classes and its own) and those of
	 * F4SE plugins (MCM, LL_FourPlay...). Calls on objects are attributed through the receiver's declared type and its
	 * parents, as the compiler resolved them.
	 */
	struct CESCRIPT_API FScriptNativeSurvey
	{
		struct FNative
		{
			FName Class;
			FName Function;
			bool bGlobal = false;
			bool bImplemented = false;
			/** Call instructions that reach it, and how many scripts contain them. */
			int32 Calls = 0;
			int32 Callers = 0;
			/** The first few scripts calling it (for natives not implemented yet). */
			TArray<FName> CallerNames;
		};
		TArray<FNative> Natives;
		int32 Scripts = 0;
		/** Call instructions in all scripts, and those reaching a native / an implemented native. */
		int32 TotalCalls = 0;
		int32 NativeCalls = 0;
		int32 ImplementedCalls = 0;

		/** Surveys parsed scripts; IsImplemented(Class, Function). Natives sorted by calls, most first. */
		static FScriptNativeSurvey Build(TConstArrayView<const FPexFile*> Files, TFunctionRef<bool(FName, FName)> IsImplemented);
		/** A text report: totals, then one line per native. */
		FString Report(int32 MaxLines = MAX_int32) const;
	};
}
