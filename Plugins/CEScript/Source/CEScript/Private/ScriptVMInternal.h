// SPDX-License-Identifier: MIT
#pragma once

#include "CEScript/ScriptVM.h"

/** The VM's stacks, shared by the interpreter (ScriptVM.cpp) and saving (ScriptVMSave.cpp). */
namespace CEScript
{
	struct FScriptVM::FFrame
	{
		const FScriptFunction* F = nullptr;
		TSharedPtr<FScriptInstance> Self;
		TArray<FScriptValue> Locals;
		int32 PC = 0;
		/** The instruction being run (PC moves on before a call is made): errors and stacks name its line. -1: PC's. */
		int32 InstrPC = -1;
		/** The source line of the instruction this frame is on (for a caller, its call). */
		int32 Line() const
		{
			const int32 At = InstrPC >= 0 ? InstrPC : PC;
			return F && F->Pex && F->Pex->Lines.IsValidIndex(At) ? F->Pex->Lines[At] : -1;
		}
		/** While this frame calls another: where the result goes. */
		const FScriptFunction::FOperand* Dest = nullptr;
	};

	struct FScriptVM::FStack
	{
		enum class EStatus : uint8 { Ready, Waiting, Pending, Done };
		uint64 Id = 0;
		TArray<FFrame> Frames;
		EStatus Status = EStatus::Ready;
		double WakeAt = 0.0;
		bool bWakeOnGameTime = false;
		/** For a pending native: where its result goes when resumed. */
		const FScriptFunction::FOperand* PendingDest = nullptr;
		TFunction<void(const FScriptValue&)> OnDone;
		/** Others waiting for it to finish (WhenStackDone). */
		TArray<TFunction<void()>> DoneWaiters;
		/** When it began waiting for another script's OnInit (-1 not waiting): it gives up after a while (two inits waiting on each other). */
		double InitWaitSince = -1.0;
		/** Who it runs for (CurrentContext). */
		uint64 Context = 0;
	};
}
