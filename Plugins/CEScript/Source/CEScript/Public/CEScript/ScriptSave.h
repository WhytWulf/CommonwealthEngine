// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEScript/ScriptVM.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/MemoryReader.h"

/**
 * Saving and restoring the scripts' state: every game object scripts know (its host id and native class), each
 * script on it with its state and variables, the running stacks (a script waiting in Utility.Wait carries on from
 * there after a load), timers, event registrations and the VM's clocks.
 *
 * The host writes its own data through the same stream, referring to objects, instances and values with the
 * writer's functions; the reader reads it back in the same order. Layout: [objects table][host data + VM][variables].
 * The table comes first but is written last (variables can refer to objects nothing else does).
 *
 * What can't be saved: a host callback waiting on a stack (OnDone: dropped) and a native the host left pending
 * (a stack waiting on a message box): restored as ready, with None for the native's result.
 */
namespace CEScript
{
	/** A saved instance reference's script index meaning "not in its object's list; its class name follows". */
	constexpr int32 DetachedScript = -2;

	class CESCRIPT_API FScriptSaveWriter
	{
	public:
		explicit FScriptSaveWriter(FScriptVM& InVM);
		/** Host data goes here (between the table and the variables). */
		FArchive& Ar() { return Writer; }
		/** Saves an object (with its scripts) whether or not anything else refers to it. */
		void AddObject(const TSharedPtr<FScriptGameObject>& Object) { ObjectIndex(Object); }
		void WriteObject(const TSharedPtr<FScriptGameObject>& Object);
		void WriteInstance(const TSharedPtr<FScriptInstance>& Instance);
		void WriteValue(const FScriptValue& Value);
		/** The VM's own state: clocks, stacks, timers, registrations. */
		void WriteVM();
		/** The whole save: the table, what was written, the variables. */
		TArray<uint8> Finish();
		int32 NumObjects() const { return Objects.Num(); }
		int32 NumStacks() const { return StacksWritten; }
		int32 NumStacksDropped() const { return StacksDropped; }

	private:
		int32 ObjectIndex(const TSharedPtr<FScriptGameObject>& Object);
		void WriteFunction(const FScriptFunction* F);
		void WriteOperand(const FScriptFunction* F, const FScriptFunction::FOperand* Op);
		FScriptVM& VM;
		TArray<uint8> Bytes;
		FMemoryWriter Writer;
		TArray<TSharedPtr<FScriptGameObject>> Objects;
		TMap<const FScriptGameObject*, int32> ObjectIndices;
		TMap<const void*, int32> Shared;
		int32 StacksWritten = 0, StacksDropped = 0;
	};

	class CESCRIPT_API FScriptSaveReader
	{
	public:
		/** Reads the objects table: every object and its instances made (no OnInit), variables still to come. */
		FScriptSaveReader(FScriptVM& InVM, const TArray<uint8>& InBytes);
		bool IsValid() const { return bValid; }
		const FString& GetError() const { return Error; }
		FArchive& Ar() { return Reader; }
		/** The objects, in table order (the host finds its own by HostId). */
		const TArray<TSharedPtr<FScriptGameObject>>& GetObjects() const { return Objects; }
		TSharedPtr<FScriptGameObject> ReadObject();
		TSharedPtr<FScriptInstance> ReadInstance();
		FScriptValue ReadValue();
		/** Replaces the VM's stacks, timers, registrations and clocks with the saved ones. */
		void ReadVM();
		/** The variables (after the host's data). False if the data ran out or didn't fit. */
		bool Finish();

	private:
		const FScriptFunction* ReadFunction();
		const FScriptFunction::FOperand* ReadOperand(const FScriptFunction* F);
		void Fail(const FString& Why) { if (bValid) { bValid = false; Error = Why; } }
		FScriptVM& VM;
		const TArray<uint8>& Bytes;
		FMemoryReader Reader;
		TArray<TSharedPtr<FScriptGameObject>> Objects;
		/** Detached instances made so far (by object index). */
		TMap<int32, TSharedPtr<FScriptInstance>> Detached;
		TMap<int32, FScriptValue> Shared;
		bool bValid = true;
		FString Error;
	};
}
