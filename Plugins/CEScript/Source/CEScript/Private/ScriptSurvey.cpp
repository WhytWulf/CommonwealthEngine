// SPDX-License-Identifier: MIT
#include "CEScript/ScriptSurvey.h"

namespace CEScript
{
	FScriptNativeSurvey FScriptNativeSurvey::Build(TConstArrayView<const FPexFile*> Files, TFunctionRef<bool(FName, FName)> IsImplemented)
	{
		FScriptNativeSurvey Out;
		// Every class, and per class each function by name (any state: natives live in the empty state).
		struct FClassInfo { const FPexObject* Object = nullptr; TMap<FName, const FPexFunction*> Functions; };
		TMap<FName, FClassInfo> Classes;
		for (const FPexFile* File : Files)
		{
			if (!File) continue;
			++Out.Scripts;
			for (const FPexObject& Object : File->Objects)
			{
				FClassInfo& Info = Classes.FindOrAdd(Object.Name);
				Info.Object = &Object;
				for (const FPexState& State : Object.States)
				{
					for (const FPexFunction& F : State.Functions) Info.Functions.FindOrAdd(F.Name, &F);
				}
			}
		}
		// Natives by (class, function) -> row.
		TMap<TPair<FName, FName>, int32> Rows;
		for (const TPair<FName, FClassInfo>& C : Classes)
		{
			for (const TPair<FName, const FPexFunction*>& F : C.Value.Functions)
			{
				if (!F.Value->IsNative()) continue;
				Rows.Add({ C.Key, F.Key }, Out.Natives.Num());
				FNative& N = Out.Natives.AddDefaulted_GetRef();
				N.Class = C.Key;
				N.Function = F.Key;
				N.bGlobal = F.Value->IsGlobal();
				N.bImplemented = IsImplemented(C.Key, F.Key);
			}
		}
		// The class in Type's chain that declares Function (as the compiler bound the call).
		auto Resolve = [&](FName Type, FName Function) -> int32
		{
			for (int32 Depth = 0; !Type.IsNone() && Depth < 32; ++Depth)
			{
				const FClassInfo* Info = Classes.Find(Type);
				if (!Info) return INDEX_NONE;
				if (const FPexFunction* const* F = Info->Functions.Find(Function))
				{
					const int32* Row = (*F)->IsNative() ? Rows.Find({ Type, Function }) : nullptr;
					return Row ? *Row : INDEX_NONE;
				}
				Type = Info->Object->Parent;
			}
			return INDEX_NONE;
		};

		TArray<int32> LastCaller;
		LastCaller.Init(-1, Out.Natives.Num());
		int32 ScriptIndex = 0;
		static const FName SelfName(TEXT("self"));
		for (const FPexFile* File : Files)
		{
			if (!File) continue;
			++ScriptIndex;
			for (const FPexObject& Object : File->Objects)
			{
				TMap<FName, FName> Members;
				for (const FPexVariable& V : Object.Variables) Members.Add(V.Name, V.Type);
				auto Survey = [&](const FPexFunction& F)
				{
					TMap<FName, FName> Locals = Members;
					for (const FPexTypedName& P : F.Params) Locals.Add(P.Name, P.Type);
					for (const FPexTypedName& L : F.Locals) Locals.Add(L.Name, L.Type);
					for (const FPexInstruction& I : F.Code)
					{
						int32 Row = INDEX_NONE;
						if (I.Op == EPexOp::CallMethod && I.Args.Num() >= 2)
						{
							const FName Receiver = File->Name(I.Args[1]);
							const FName* Type = Receiver == SelfName ? &Object.Name : Locals.Find(Receiver);
							if (Type) Row = Resolve(*Type, File->Name(I.Args[0]));
						}
						else if (I.Op == EPexOp::CallStatic && I.Args.Num() >= 2)
						{
							Row = Resolve(File->Name(I.Args[0]), File->Name(I.Args[1]));
						}
						else if (I.Op == EPexOp::CallParent && I.Args.Num() >= 1)
						{
							Row = Resolve(Object.Parent, File->Name(I.Args[0]));
						}
						else
						{
							continue;
						}
						++Out.TotalCalls;
						if (Row == INDEX_NONE) continue;
						FNative& N = Out.Natives[Row];
						++N.Calls;
						++Out.NativeCalls;
						Out.ImplementedCalls += N.bImplemented ? 1 : 0;
						if (LastCaller[Row] != ScriptIndex)
						{
							LastCaller[Row] = ScriptIndex;
							++N.Callers;
							if (!N.bImplemented && N.CallerNames.Num() < 4) N.CallerNames.Add(Object.Name);
						}
					}
				};
				for (const FPexState& State : Object.States)
				{
					for (const FPexFunction& F : State.Functions) if (!F.IsNative()) Survey(F);
				}
				for (const FPexProperty& P : Object.Properties)
				{
					if (P.Getter) Survey(*P.Getter);
					if (P.Setter) Survey(*P.Setter);
				}
			}
		}
		Out.Natives.Sort([](const FNative& A, const FNative& B)
		{
			return A.Calls != B.Calls ? A.Calls > B.Calls : A.Class.LexicalLess(B.Class) || (A.Class == B.Class && A.Function.LexicalLess(B.Function));
		});
		return Out;
	}

	FString FScriptNativeSurvey::Report(int32 MaxLines) const
	{
		int32 Implemented = 0, Called = 0, CalledImplemented = 0;
		for (const FNative& N : Natives)
		{
			Implemented += N.bImplemented ? 1 : 0;
			Called += N.Calls > 0 ? 1 : 0;
			CalledImplemented += N.Calls > 0 && N.bImplemented ? 1 : 0;
		}
		FString Out = FString::Printf(TEXT("%d scripts, %d native functions declared (%d implemented); %d are called (%d implemented).\n")
			TEXT("%d call instructions, %d to natives, %d of those (%.1f%%) to implemented natives.\n\n")
			TEXT("   calls  scripts  done  native\n"),
			Scripts, Natives.Num(), Implemented, Called, CalledImplemented, TotalCalls, NativeCalls, ImplementedCalls,
			NativeCalls ? 100.0 * ImplementedCalls / NativeCalls : 100.0);
		int32 Lines = 0;
		for (const FNative& N : Natives)
		{
			if (Lines++ >= MaxLines) break;
			Out += FString::Printf(TEXT("%8d %8d  %s   %s.%s%s\n"), N.Calls, N.Callers, N.bImplemented ? TEXT("yes") : TEXT(" - "),
				*N.Class.ToString(), *N.Function.ToString(), N.bGlobal ? TEXT(" (global)") : TEXT(""));
			if (N.CallerNames.Num())
			{
				TArray<FString> Names;
				for (const FName& C : N.CallerNames) Names.Add(C.ToString());
				Out += FString::Printf(TEXT("                         called by %s%s\n"), *FString::Join(Names, TEXT(", ")), N.Callers > Names.Num() ? TEXT(", ...") : TEXT(""));
			}
		}
		return Out;
	}
}
