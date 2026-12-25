// SPDX-License-Identifier: MIT
#include "CEScript/ScriptVM.h"

// Natives that need no game state: ScriptObject (timers, events, properties by name), Debug (logging), Utility
// (waits, random numbers, clocks) and Math. Behaviour follows the functions' documented descriptions.
namespace CEScript
{
	struct FCoreNatives
	{
		static void Register(FScriptVM& VM)
		{
			using V = FScriptValue;
			const FName SO(TEXT("ScriptObject")), Dbg(TEXT("Debug")), Util(TEXT("Utility")), M(TEXT("Math"));
			auto Owner = [](const FNativeCall& C) { return C.Self ? C.Self->Owner.Pin() : nullptr; };

			// ---------------------------------------------------------------- ScriptObject: timers
			VM.RegisterNative(SO, TEXT("StartTimer"), [&VM](FNativeCall& C)
			{
				const int32 Id = C.Args.Num() > 1 ? C.Args[1].AsInt() : 0;
				VM.Timers.RemoveAll([&](const FScriptVM::FTimer& T) { return T.Instance == C.Self && T.Id == Id && !T.bGameTime; });
				VM.Timers.Add({ C.Self, Id, VM.Now + FMath::Max(0.f, C.Args[0].AsFloat()), false, VM.CurrentContext() });
			});
			VM.RegisterNative(SO, TEXT("StartTimerGameTime"), [&VM](FNativeCall& C)
			{
				const int32 Id = C.Args.Num() > 1 ? C.Args[1].AsInt() : 0;
				VM.Timers.RemoveAll([&](const FScriptVM::FTimer& T) { return T.Instance == C.Self && T.Id == Id && T.bGameTime; });
				VM.Timers.Add({ C.Self, Id, VM.GameHours + FMath::Max(0.f, C.Args[0].AsFloat()), true, VM.CurrentContext() });
			});
			auto Cancel = [&VM](bool bGameTime)
			{
				return [&VM, bGameTime](FNativeCall& C)
				{
					const int32 Id = C.Args.Num() ? C.Args[0].AsInt() : 0;
					VM.Timers.RemoveAll([&](const FScriptVM::FTimer& T) { return T.Instance == C.Self && T.Id == Id && T.bGameTime == bGameTime; });
				};
			};
			VM.RegisterNative(SO, TEXT("CancelTimer"), Cancel(false));
			VM.RegisterNative(SO, TEXT("CancelTimerGameTime"), Cancel(true));

			// ---------------------------------------------------------------- ScriptObject: remote and custom events
			VM.RegisterNative(SO, TEXT("RegisterForRemoteEvent"), [&VM](FNativeCall& C)
			{
				const V& Source = C.Args[0];
				const TSharedPtr<FScriptGameObject> Obj = Source.Object ? Source.Object->Owner.Pin() : nullptr;
				if (!Obj || !C.Self) { C.Result = V::MakeBool(false); return; }
				const FName Event(*C.Args[1].AsString());
				const bool bAlready = VM.RemoteEvents.ContainsByPredicate([&](const FScriptVM::FRegistration& R)
					{ return R.Source == Obj && R.Event == Event && R.Listener == C.Self; });
				if (!bAlready) VM.RemoteEvents.Add({ Obj, Event, C.Self });
				C.Result = V::MakeBool(true);
			});
			VM.RegisterNative(SO, TEXT("UnregisterForRemoteEvent"), [&VM](FNativeCall& C)
			{
				const TSharedPtr<FScriptGameObject> Obj = C.Args[0].Object ? C.Args[0].Object->Owner.Pin() : nullptr;
				const FName Event(*C.Args[1].AsString());
				VM.RemoteEvents.RemoveAll([&](const FScriptVM::FRegistration& R) { return R.Source == Obj && R.Event == Event && R.Listener == C.Self; });
			});
			VM.RegisterNative(SO, TEXT("UnregisterForAllRemoteEvents"), [&VM](FNativeCall& C)
			{
				VM.RemoteEvents.RemoveAll([&](const FScriptVM::FRegistration& R) { return R.Listener == C.Self; });
			});
			VM.RegisterNative(SO, TEXT("RegisterForCustomEvent"), [&VM](FNativeCall& C)
			{
				const TSharedPtr<FScriptGameObject> Obj = C.Args[0].Object ? C.Args[0].Object->Owner.Pin() : nullptr;
				if (!Obj || !C.Self) return;
				const FName Event(*C.Args[1].AsString());
				if (!VM.CustomEvents.ContainsByPredicate([&](const FScriptVM::FRegistration& R) { return R.Source == Obj && R.Event == Event && R.Listener == C.Self; }))
				{
					VM.CustomEvents.Add({ Obj, Event, C.Self });
				}
			});
			VM.RegisterNative(SO, TEXT("UnregisterForCustomEvent"), [&VM](FNativeCall& C)
			{
				const TSharedPtr<FScriptGameObject> Obj = C.Args[0].Object ? C.Args[0].Object->Owner.Pin() : nullptr;
				const FName Event(*C.Args[1].AsString());
				VM.CustomEvents.RemoveAll([&](const FScriptVM::FRegistration& R) { return R.Source == Obj && R.Event == Event && R.Listener == C.Self; });
			});
			VM.RegisterNative(SO, TEXT("UnregisterForAllCustomEvents"), [&VM](FNativeCall& C)
			{
				VM.CustomEvents.RemoveAll([&](const FScriptVM::FRegistration& R) { return R.Listener == C.Self; });
			});
			VM.RegisterNative(SO, TEXT("UnregisterForAllEvents"), [&VM](FNativeCall& C)
			{
				VM.CustomEvents.RemoveAll([&](const FScriptVM::FRegistration& R) { return R.Listener == C.Self; });
				VM.RemoteEvents.RemoveAll([&](const FScriptVM::FRegistration& R) { return R.Listener == C.Self; });
			});
			VM.RegisterNative(SO, TEXT("SendCustomEvent"), [&VM, Owner](FNativeCall& C)
			{
				const TSharedPtr<FScriptGameObject> Obj = Owner(C);
				if (!Obj) return;
				const FName Event(*C.Args[0].AsString());
				// Listeners get (sender, Var[] args); a None args array arrives as an empty one.
				V Args = C.Args.Num() > 1 && C.Args[1].Array ? C.Args[1] : V::MakeArray(MakeShared<FScriptArray>());
				VM.CustomEvents.RemoveAll([](const FScriptVM::FRegistration& R) { return !R.Source.IsValid() || !R.Listener.IsValid(); });
				const TArray<FScriptVM::FRegistration> Regs = VM.CustomEvents;
				for (const FScriptVM::FRegistration& R : Regs)
				{
					if (R.Event == Event && R.Source.Pin() == Obj)
					{
						VM.DeliverRemote(R.Listener.Pin(), Obj.ToSharedRef(), Event, { Args }, C.Self);
					}
				}
			});

			// ---------------------------------------------------------------- ScriptObject: by name
			VM.RegisterNative(SO, TEXT("CastAs"), [&VM](FNativeCall& C)
			{
				C.Result = V::MakeObject(VM.CastTo(C.Self, FName(*C.Args[0].AsString())));
			});
			VM.RegisterNative(SO, TEXT("GetPropertyValue"), [](FNativeCall& C)
			{
				const FScriptClass::FProperty* P = C.Self ? C.Self->Class->FindProperty(FName(*C.Args[0].AsString())) : nullptr;
				if (P && P->AutoVariable != INDEX_NONE) C.Result = C.Self->Variables[P->AutoVariable];
				else C.VM.Log(FString::Printf(TEXT("warning: GetPropertyValue(%s): only auto properties are read by name"), *C.Args[0].AsString()));
			});
			auto SetProperty = [&VM](FNativeCall& C)
			{
				if (!VM.SetPropertyInitial(C.Self, FName(*C.Args[0].AsString()), C.Args[1]))
				{
					VM.Log(FString::Printf(TEXT("error: SetPropertyValue: no property %s"), *C.Args[0].AsString()));
				}
			};
			VM.RegisterNative(SO, TEXT("SetPropertyValue"), SetProperty);
			VM.RegisterNative(SO, TEXT("SetPropertyValueNoWait"), SetProperty);
			auto CallNoWait = [&VM](FNativeCall& C)
			{
				TArray<V> Args = C.Args.Num() > 1 && C.Args[1].Array ? C.Args[1].Array->Items : TArray<V>();
				VM.Call(C.Self, FName(*C.Args[0].AsString()), MoveTemp(Args));
			};
			VM.RegisterNative(SO, TEXT("CallFunctionNoWait"), CallNoWait);
			// CallFunction waits for the result: run the call on its own stack and resume this one when it returns.
			VM.RegisterNative(SO, TEXT("CallFunction"), [&VM](FNativeCall& C)
			{
				TArray<V> Args = C.Args.Num() > 1 && C.Args[1].Array ? C.Args[1].Array->Items : TArray<V>();
				const uint64 Waiting = C.StackId;
				const uint64 Started = VM.Call(C.Self, FName(*C.Args[0].AsString()), MoveTemp(Args), NAME_None,
					[&VM, Waiting](const V& Result) { VM.Resume(Waiting, Result); });
				C.bPending = Started != 0;
			});
			VM.RegisterNative(SO, TEXT("IsBoundGameObjectAvailable"), [Owner](FNativeCall& C) { C.Result = V::MakeBool(Owner(C).IsValid()); });

			// ---------------------------------------------------------------- Utility
			VM.RegisterNative(Util, TEXT("Wait"), [](FNativeCall& C) { C.WaitSeconds = FMath::Max(0.f, C.Args[0].AsFloat()); });
			VM.RegisterNative(Util, TEXT("WaitMenuMode"), [](FNativeCall& C) { C.WaitSeconds = FMath::Max(0.f, C.Args[0].AsFloat()); });
			VM.RegisterNative(Util, TEXT("WaitGameTime"), [](FNativeCall& C) { C.WaitGameHours = FMath::Max(0.f, C.Args[0].AsFloat()); });
			VM.RegisterNative(Util, TEXT("RandomInt"), [](FNativeCall& C)
			{
				const int32 A = C.Args.Num() > 0 ? C.Args[0].AsInt() : 0, B = C.Args.Num() > 1 ? C.Args[1].AsInt() : 100;
				C.Result = V::MakeInt(FMath::RandRange(FMath::Min(A, B), FMath::Max(A, B)));
			});
			VM.RegisterNative(Util, TEXT("RandomFloat"), [](FNativeCall& C)
			{
				const float A = C.Args.Num() > 0 ? C.Args[0].AsFloat() : 0.f, B = C.Args.Num() > 1 ? C.Args[1].AsFloat() : 1.f;
				C.Result = V::MakeFloat(FMath::FRandRange(FMath::Min(A, B), FMath::Max(A, B)));
			});
			VM.RegisterNative(Util, TEXT("GetCurrentRealTime"), [&VM](FNativeCall& C) { C.Result = V::MakeFloat(float(VM.Now)); });
			// Game time in days (fractions are the hour of the day).
			VM.RegisterNative(Util, TEXT("GetCurrentGameTime"), [&VM](FNativeCall& C) { C.Result = V::MakeFloat(float(VM.GameHours / 24.0)); });
			VM.RegisterNative(Util, TEXT("IsInMenuMode"), [](FNativeCall& C) { C.Result = V::MakeBool(false); });
			VM.RegisterNative(Util, TEXT("GetCurrentStackID"), [](FNativeCall& C) { C.Result = V::MakeInt(int32(C.StackId)); });
			VM.RegisterNative(Util, TEXT("GameTimeToString"), [](FNativeCall& C)
			{
				const double Days = C.Args[0].AsFloat();
				const int32 Day = int32(Days);
				const double Hours = (Days - Day) * 24.0;
				C.Result = V::MakeString(FString::Printf(TEXT("Day %d, %02d:%02d"), Day, int32(Hours), int32(FMath::Frac(Hours) * 60.0)));
			});
			VM.RegisterNative(Util, TEXT("CallGlobalFunctionNoWait"), [&VM](FNativeCall& C)
			{
				TArray<V> Args = C.Args.Num() > 2 && C.Args[2].Array ? C.Args[2].Array->Items : TArray<V>();
				VM.Call(nullptr, FName(*C.Args[1].AsString()), MoveTemp(Args), FName(*C.Args[0].AsString()));
			});
			VM.RegisterNative(Util, TEXT("CallGlobalFunction"), [&VM](FNativeCall& C)
			{
				TArray<V> Args = C.Args.Num() > 2 && C.Args[2].Array ? C.Args[2].Array->Items : TArray<V>();
				const uint64 Waiting = C.StackId;
				const uint64 Started = VM.Call(nullptr, FName(*C.Args[1].AsString()), MoveTemp(Args), FName(*C.Args[0].AsString()),
					[&VM, Waiting](const V& Result) { VM.Resume(Waiting, Result); });
				C.bPending = Started != 0;
			});
			for (const TCHAR* Name : { TEXT("SetINIFloat"), TEXT("SetINIInt"), TEXT("SetINIBool"), TEXT("SetINIString") })
			{
				VM.RegisterNative(Util, Name, [](FNativeCall&) {}); // kept by the world module where it runs (CEExtraNatives)
			}

			// ---------------------------------------------------------------- Debug
			auto Trace = [&VM](FNativeCall& C) { VM.Log(C.Args.Num() ? C.Args[0].AsString() : FString()); };
			VM.RegisterNative(Dbg, TEXT("Trace"), Trace);
			VM.RegisterNative(Dbg, TEXT("TraceStack"), Trace);
			VM.RegisterNative(Dbg, TEXT("TraceFunction"), Trace);
			VM.RegisterNative(Dbg, TEXT("TraceUser"), [&VM](FNativeCall& C)
			{
				VM.Log(FString::Printf(TEXT("[%s] %s"), *C.Args[0].AsString(), *C.Args[1].AsString()));
				C.Result = V::MakeBool(true);
			});
			VM.RegisterNative(Dbg, TEXT("OpenUserLog"), [](FNativeCall& C) { C.Result = V::MakeBool(true); });
			VM.RegisterNative(Dbg, TEXT("CloseUserLog"), [](FNativeCall&) {});
			// Shown in the HUD once there is one; logged meanwhile.
			VM.RegisterNative(Dbg, TEXT("Notification"), [&VM](FNativeCall& C) { VM.Log(TEXT("notification: ") + C.Args[0].AsString()); });
			VM.RegisterNative(Dbg, TEXT("MessageBox"), [&VM](FNativeCall& C) { VM.Log(TEXT("message box: ") + C.Args[0].AsString()); });
			VM.RegisterNative(Dbg, TEXT("GetPlatformName"), [](FNativeCall& C) { C.Result = V::MakeString(TEXT("PC")); });
			VM.RegisterNative(Dbg, TEXT("GetVersionNumber"), [](FNativeCall& C) { C.Result = V::MakeString(TEXT("CommonwealthEngine")); });
			VM.RegisterNative(Dbg, TEXT("GetConfigName"), [](FNativeCall& C) { C.Result = V::MakeString(TEXT("Release")); });
			for (const TCHAR* Name : { TEXT("StartScriptProfiling"), TEXT("StopScriptProfiling"), TEXT("StartStackProfiling"), TEXT("StopStackProfiling"),
				TEXT("StartStackRootProfiling"), TEXT("StopStackRootProfiling"), TEXT("DumpEventRegistrations"), TEXT("DumpAliasData") })
			{
				VM.RegisterNative(Dbg, Name, [](FNativeCall&) {});
			}

			// ---------------------------------------------------------------- Math (angles in degrees)
			auto F1 = [&VM, M](const TCHAR* Name, TFunction<float(float)> Fn)
			{
				VM.RegisterNative(M, Name, [Fn](FNativeCall& C) { C.Result = V::MakeFloat(Fn(C.Args[0].AsFloat())); });
			};
			F1(TEXT("abs"), [](float X) { return FMath::Abs(X); });
			F1(TEXT("sqrt"), [](float X) { return FMath::Sqrt(FMath::Max(0.f, X)); });
			F1(TEXT("sin"), [](float X) { return FMath::Sin(FMath::DegreesToRadians(X)); });
			F1(TEXT("cos"), [](float X) { return FMath::Cos(FMath::DegreesToRadians(X)); });
			F1(TEXT("tan"), [](float X) { return FMath::Tan(FMath::DegreesToRadians(X)); });
			F1(TEXT("asin"), [](float X) { return FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(X, -1.f, 1.f))); });
			F1(TEXT("acos"), [](float X) { return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(X, -1.f, 1.f))); });
			F1(TEXT("atan"), [](float X) { return FMath::RadiansToDegrees(FMath::Atan(X)); });
			F1(TEXT("DegreesToRadians"), [](float X) { return FMath::DegreesToRadians(X); });
			F1(TEXT("RadiansToDegrees"), [](float X) { return FMath::RadiansToDegrees(X); });
			VM.RegisterNative(M, TEXT("pow"), [](FNativeCall& C) { C.Result = V::MakeFloat(FMath::Pow(C.Args[0].AsFloat(), C.Args[1].AsFloat())); });
			VM.RegisterNative(M, TEXT("Floor"), [](FNativeCall& C) { C.Result = V::MakeInt(FMath::FloorToInt(C.Args[0].AsFloat())); });
			VM.RegisterNative(M, TEXT("Ceiling"), [](FNativeCall& C) { C.Result = V::MakeInt(FMath::CeilToInt(C.Args[0].AsFloat())); });
		}
	};

	void FScriptVM::RegisterCoreNatives()
	{
		FCoreNatives::Register(*this);
	}
}
