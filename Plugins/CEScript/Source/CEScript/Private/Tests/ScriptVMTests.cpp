// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEScript/PexFile.h"
#include "CEScript/ScriptVM.h"
#include "CEScript/ScriptSave.h"
#include "PexTestWriter.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

using namespace CEScript;
using namespace CEScript::Test;
using EOp = EPexOp;

namespace ScriptTests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	/** A VM whose scripts come from in-memory builders (by object name); logs are kept for checks. */
	struct FTestVM
	{
		FScriptVM VM;
		TMap<FName, TArray64<uint8>> Files;
		TArray<FString> Log;
		FTestVM()
		{
			VM.SetLoader([this](FName Name, TArray64<uint8>& Out) { if (const TArray64<uint8>* F = Files.Find(Name)) { Out = *F; return true; } return false; });
			VM.OnLog = [this](const FString& M) { Log.Add(M); };
		}
		void Add(const FPexBuilder& B) { Files.Add(B.File.Objects[0].Name, B.Write()); }
		FScriptValue CallAndWait(const TSharedPtr<FScriptInstance>& Self, FName Function, TArray<FScriptValue> Args = {}, FName Global = NAME_None)
		{
			FScriptValue Result;
			VM.Call(Self, Function, MoveTemp(Args), Global, [&Result](const FScriptValue& R) { Result = R; });
			VM.RunUntilIdle();
			return Result;
		}
		bool HasError() const { return Log.ContainsByPredicate([](const FString& L) { return L.StartsWith(TEXT("error")); }); }
	};

	/** ScriptObject with GotoState/GetState compiled the way the game's are (assigning ::State), and natives declared. */
	void AddScriptObject(FTestVM& T)
	{
		FPexBuilder B;
		FPexObject& O = B.Object(TEXT("ScriptObject"));
		FPexState& S = B.State(O, TEXT(""));
		FPexFunction& Go = B.Function(S, TEXT("GotoState"));
		B.Param(Go, TEXT("asNewState"), TEXT("String"));
		B.Local(Go, TEXT("soldState"), TEXT("String"));
		B.Op(Go, EOp::Assign, { B.Id(TEXT("soldState")), B.Id(TEXT("::State")) });
		B.Op(Go, EOp::CallMethod, { B.Id(TEXT("OnEndState")), B.Id(TEXT("self")), B.Id(TEXT("::nonevar")) }, { B.Id(TEXT("asNewState")) });
		B.Op(Go, EOp::Assign, { B.Id(TEXT("::State")), B.Id(TEXT("asNewState")) });
		B.Op(Go, EOp::CallMethod, { B.Id(TEXT("OnBeginState")), B.Id(TEXT("self")), B.Id(TEXT("::nonevar")) }, { B.Id(TEXT("soldState")) });
		FPexFunction& Get = B.Function(S, TEXT("GetState"), TEXT("String"));
		B.Op(Get, EOp::Return, { B.Id(TEXT("::State")) });
		for (const TCHAR* E : { TEXT("OnBeginState"), TEXT("OnEndState") }) { FPexFunction& F = B.Function(S, E); B.Param(F, TEXT("asState"), TEXT("String")); }
		B.Function(S, TEXT("OnInit"));
		FPexFunction& Timer = B.Function(S, TEXT("StartTimer"), TEXT("None"), FPexFunction::Native);
		B.Param(Timer, TEXT("afInterval"), TEXT("Float")); B.Param(Timer, TEXT("aiTimerID"), TEXT("Int"));
		FPexFunction& OnTimer = B.Function(S, TEXT("OnTimer"));
		B.Param(OnTimer, TEXT("aiTimerID"), TEXT("Int"));
		FPexFunction& Reg = B.Function(S, TEXT("RegisterForCustomEvent"), TEXT("None"), FPexFunction::Native);
		B.Param(Reg, TEXT("akSender"), TEXT("ScriptObject")); B.Param(Reg, TEXT("asEventName"), TEXT("String"));
		FPexFunction& Send = B.Function(S, TEXT("SendCustomEvent"), TEXT("None"), FPexFunction::Native);
		B.Param(Send, TEXT("asEvent"), TEXT("String")); B.Param(Send, TEXT("akArgs"), TEXT("Var[]"));
		FPexFunction& Remote = B.Function(S, TEXT("RegisterForRemoteEvent"), TEXT("Bool"), FPexFunction::Native);
		B.Param(Remote, TEXT("akEventSource"), TEXT("ScriptObject")); B.Param(Remote, TEXT("asEventName"), TEXT("String"));
		T.Add(B);

		FPexBuilder U;
		FPexObject& UO = U.Object(TEXT("Utility"));
		FPexState& US = U.State(UO, TEXT(""));
		FPexFunction& Wait = U.Function(US, TEXT("Wait"), TEXT("None"), FPexFunction::Native | FPexFunction::Global);
		U.Param(Wait, TEXT("afSeconds"), TEXT("Float"));
		T.Add(U);
	}
}
using namespace ScriptTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptArithmeticTest, "CommonwealthEngine.Script.VM.Arithmetic", ScriptTests::Flags)
bool FCEScriptArithmeticTest::RunTest(const FString&)
{
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	// int Function Sum(int n) global: i = 0; total = 0; while i < n; total += i * 2; i += 1; endwhile; return total
	FPexBuilder B;
	FPexObject& O = B.Object(TEXT("MathTest"));
	FPexState& S = B.State(O, TEXT(""));
	FPexFunction& F = B.Function(S, TEXT("Sum"), TEXT("Int"), FPexFunction::Global);
	B.Param(F, TEXT("n"), TEXT("Int"));
	B.Local(F, TEXT("i"), TEXT("Int")); B.Local(F, TEXT("total"), TEXT("Int")); B.Local(F, TEXT("c"), TEXT("Bool")); B.Local(F, TEXT("t"), TEXT("Int"));
	B.Op(F, EOp::CmpLt, { B.Id(TEXT("c")), B.Id(TEXT("i")), B.Id(TEXT("n")) });     // 0
	B.Op(F, EOp::JmpF, { B.Id(TEXT("c")), B.I(5) });                               // 1 -> 6
	B.Op(F, EOp::IMul, { B.Id(TEXT("t")), B.Id(TEXT("i")), B.I(2) });               // 2
	B.Op(F, EOp::IAdd, { B.Id(TEXT("total")), B.Id(TEXT("total")), B.Id(TEXT("t")) }); // 3
	B.Op(F, EOp::IAdd, { B.Id(TEXT("i")), B.Id(TEXT("i")), B.I(1) });               // 4
	B.Op(F, EOp::Jmp, { B.I(-5) });                                                 // 5 -> 0
	B.Op(F, EOp::Return, { B.Id(TEXT("total")) });                                  // 6
	// String Function Describe(float f) global: return "v=" + f as int + (f > 2.5)
	FPexFunction& D = B.Function(S, TEXT("Describe"), TEXT("String"), FPexFunction::Global);
	B.Param(D, TEXT("f"), TEXT("Float"));
	B.Local(D, TEXT("s"), TEXT("String")); B.Local(D, TEXT("n"), TEXT("Int")); B.Local(D, TEXT("b"), TEXT("Bool"));
	B.Op(D, EOp::Cast, { B.Id(TEXT("n")), B.Id(TEXT("f")) });
	B.Op(D, EOp::StrCat, { B.Id(TEXT("s")), B.S(TEXT("v=")), B.Id(TEXT("n")) });
	B.Op(D, EOp::CmpGt, { B.Id(TEXT("b")), B.Id(TEXT("f")), B.F(2.5f) });
	B.Op(D, EOp::StrCat, { B.Id(TEXT("s")), B.Id(TEXT("s")), B.Id(TEXT("b")) });
	B.Op(D, EOp::Return, { B.Id(TEXT("s")) });
	// Int Function DivZero() global: return 7 / 0 (an error; the result is 0 and execution goes on)
	FPexFunction& Z = B.Function(S, TEXT("DivZero"), TEXT("Int"), FPexFunction::Global);
	B.Local(Z, TEXT("r"), TEXT("Int"));
	B.Op(Z, EOp::IDiv, { B.Id(TEXT("r")), B.I(7), B.I(0) });
	B.Op(Z, EOp::IAdd, { B.Id(TEXT("r")), B.Id(TEXT("r")), B.I(1) });
	B.Op(Z, EOp::Return, { B.Id(TEXT("r")) });
	T.Add(B);

	TestEqual(TEXT("Sum(10) = 2 * 45"), T.CallAndWait(nullptr, TEXT("Sum"), { FScriptValue::MakeInt(10) }, TEXT("MathTest")).AsInt(), 90);
	TestEqual(TEXT("float to int truncates, bools print as True"), T.CallAndWait(nullptr, TEXT("Describe"), { FScriptValue::MakeFloat(3.9f) }, TEXT("MathTest")).AsString(), FString(TEXT("v=3True")));
	TestEqual(TEXT("int argument converts to the float parameter"), T.CallAndWait(nullptr, TEXT("Describe"), { FScriptValue::MakeInt(2) }, TEXT("MathTest")).AsString(), FString(TEXT("v=2False")));
	TestEqual(TEXT("divide by zero gives 0 and continues"), T.CallAndWait(nullptr, TEXT("DivZero"), {}, TEXT("MathTest")).AsInt(), 1);
	TestTrue(TEXT("divide by zero is logged as an error"), T.HasError());
	TestEqual(TEXT("no stacks left"), T.VM.NumStacks(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptStatesTest, "CommonwealthEngine.Script.VM.StatesAndProperties", ScriptTests::Flags)
bool FCEScriptStatesTest::RunTest(const FString&)
{
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	// Scriptname Door extends ScriptObject; auto state Closed. Int Property Opened auto.
	// Function Knock() returns "closed" in Closed and "open" in Open; OnBeginState counts Opened.
	FPexBuilder B;
	FPexObject& O = B.Object(TEXT("Door"), TEXT("ScriptObject"), TEXT("Closed"));
	B.Variable(O, TEXT("::Opened_var"), TEXT("Int"), B.I(5));
	B.AutoProperty(O, TEXT("Opened"), TEXT("Int"), TEXT("::Opened_var"));
	{
		FPexFunction& K = B.Function(B.State(O, TEXT("")), TEXT("Knock"), TEXT("String"));
		B.Op(K, EOp::Return, { B.S(TEXT("default")) });
	}
	{
		FPexFunction& K = B.Function(B.State(O, TEXT("Closed")), TEXT("Knock"), TEXT("String"));
		B.Op(K, EOp::CallMethod, { B.Id(TEXT("GotoState")), B.Id(TEXT("self")), B.Id(TEXT("::nonevar")) }, { B.S(TEXT("Open")) });
		B.Op(K, EOp::Return, { B.S(TEXT("closed")) });
	}
	{
		FPexFunction& Begin = B.Function(B.State(O, TEXT("Open")), TEXT("OnBeginState"));
		B.Param(Begin, TEXT("asOldState"), TEXT("String"));
		B.Op(Begin, EOp::IAdd, { B.Id(TEXT("::Opened_var")), B.Id(TEXT("::Opened_var")), B.I(1) });
	}
	T.Add(B);

	TSharedRef<FScriptGameObject> Obj = MakeShared<FScriptGameObject>();
	Obj->NativeClass = TEXT("ScriptObject");
	TSharedPtr<FScriptInstance> Door = T.VM.Attach(Obj, TEXT("Door"));
	if (!TestNotNull(TEXT("attached"), Door.Get())) return false;
	TestEqual(TEXT("starts in its auto state"), Door->State, FName(TEXT("Closed")));
	T.VM.SetPropertyInitial(Door, TEXT("Opened"), FScriptValue::MakeInt(10));
	TestEqual(TEXT("closed state's version"), T.CallAndWait(Door, TEXT("Knock")).AsString(), FString(TEXT("closed")));
	TestEqual(TEXT("now open"), Door->State, FName(TEXT("Open")));
	TestEqual(TEXT("GetState"), T.CallAndWait(Door, TEXT("GetState")).AsString(), FString(TEXT("Open")));
	TestEqual(TEXT("the default version outside the state"), T.CallAndWait(Door, TEXT("Knock")).AsString(), FString(TEXT("default")));
	const FScriptClass::FProperty* P = Door->Class->FindProperty(TEXT("Opened"));
	TestEqual(TEXT("OnBeginState ran in the new state (property 10 + 1)"), P ? Door->Variables[P->AutoVariable].AsInt() : -1, 11);
	TestFalse(TEXT("no errors"), T.HasError());
	return true;
}

/** A child script's code reads its parent's auto-property variable directly (DefaultRefOnTriggerEnter reads DefaultRef's
 *  ::MyQuest_var); the variable is the parent's, set through the child. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptInheritedVariableTest, "CommonwealthEngine.Script.VM.InheritedVariables", ScriptTests::Flags)
bool FCEScriptInheritedVariableTest::RunTest(const FString&)
{
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	FPexBuilder Base;
	{
		FPexObject& O = Base.Object(TEXT("BaseRef"), TEXT("ScriptObject"));
		Base.Variable(O, TEXT("::Stage_var"), TEXT("Int"), Base.I(-1));
		Base.AutoProperty(O, TEXT("Stage"), TEXT("Int"), TEXT("::Stage_var"));
	}
	T.Add(Base);
	FPexBuilder Child;
	{
		FPexObject& O = Child.Object(TEXT("ChildRef"), TEXT("BaseRef"));
		Child.Variable(O, TEXT("::Own_var"), TEXT("Int"), Child.I(100));
		FPexFunction& F = Child.Function(Child.State(O, TEXT("")), TEXT("Sum"), TEXT("Int"));
		Child.Local(F, TEXT("::temp0"), TEXT("Int"));
		Child.Op(F, EOp::IAdd, { Child.Id(TEXT("::temp0")), Child.Id(TEXT("::Own_var")), Child.Id(TEXT("::Stage_var")) });
		Child.Op(F, EOp::Return, { Child.Id(TEXT("::temp0")) });
	}
	T.Add(Child);

	TSharedRef<FScriptGameObject> Obj = MakeShared<FScriptGameObject>();
	Obj->NativeClass = TEXT("ScriptObject");
	TSharedPtr<FScriptInstance> I = T.VM.Attach(Obj, TEXT("ChildRef"));
	if (!TestNotNull(TEXT("attached"), I.Get())) return false;
	TestTrue(TEXT("the parent's property set through the child"), T.VM.SetPropertyInitial(I, TEXT("Stage"), FScriptValue::MakeInt(7)));
	TestEqual(TEXT("child code reads the parent's variable"), T.CallAndWait(I, TEXT("Sum")).AsInt(), 107);
	TestFalse(TEXT("no errors"), T.HasError());
	return true;
}

/** A child that declares no auto state starts in its parent's (DefaultCounterQuestA in DefaultCounterQuest's AllowCounting,
 *  where alone Increment counts): MQ102's bloatfly counters never counted when it started in none. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptInheritedAutoStateTest, "CommonwealthEngine.Script.VM.InheritedAutoState", ScriptTests::Flags)
bool FCEScriptInheritedAutoStateTest::RunTest(const FString&)
{
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	FPexBuilder Base;
	{
		FPexObject& O = Base.Object(TEXT("Counter"), TEXT("ScriptObject"), TEXT("AllowCounting"));
		Base.Variable(O, TEXT("count"), TEXT("Int"), Base.I(0));
		Base.Function(Base.State(O, TEXT("")), TEXT("Increment"));
		FPexFunction& Inc = Base.Function(Base.State(O, TEXT("AllowCounting")), TEXT("Increment"));
		Base.Op(Inc, EOp::IAdd, { Base.Id(TEXT("count")), Base.Id(TEXT("count")), Base.I(1) });
		FPexFunction& Get = Base.Function(Base.State(O, TEXT("")), TEXT("Count"), TEXT("Int"));
		Base.Op(Get, EOp::Return, { Base.Id(TEXT("count")) });
	}
	T.Add(Base);
	FPexBuilder Child;
	Child.Object(TEXT("CounterA"), TEXT("Counter"));
	T.Add(Child);

	TSharedRef<FScriptGameObject> Obj = MakeShared<FScriptGameObject>();
	Obj->NativeClass = TEXT("ScriptObject");
	TSharedPtr<FScriptInstance> I = T.VM.Attach(Obj, TEXT("CounterA"));
	if (!TestNotNull(TEXT("attached"), I.Get())) return false;
	TestEqual(TEXT("starts in the parent's auto state"), I->State, FName(TEXT("AllowCounting")));
	T.CallAndWait(I, TEXT("Increment"));
	T.CallAndWait(I, TEXT("Increment"));
	TestEqual(TEXT("counted in it"), T.CallAndWait(I, TEXT("Count")).AsInt(), 2);
	TestFalse(TEXT("no errors"), T.HasError());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptLatentTest, "CommonwealthEngine.Script.VM.WaitTimersEvents", ScriptTests::Flags)
bool FCEScriptLatentTest::RunTest(const FString&)
{
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	// Scriptname Sleeper extends ScriptObject: Int Step. Function Go(): Step = 1; Utility.Wait(2.0); Step = 2.
	// Event OnTimer(int id): Step = 100 + id. Event ::remote_Sleeper_Ping(Sleeper sender, Var[] args): Step = args.Length * 10
	FPexBuilder B;
	FPexObject& O = B.Object(TEXT("Sleeper"), TEXT("ScriptObject"));
	B.Variable(O, TEXT("Step"), TEXT("Int"));
	FPexState& S = B.State(O, TEXT(""));
	FPexFunction& Go = B.Function(S, TEXT("Go"));
	B.Op(Go, EOp::Assign, { B.Id(TEXT("Step")), B.I(1) });
	B.Op(Go, EOp::CallStatic, { B.Id(TEXT("Utility")), B.Id(TEXT("Wait")), B.Id(TEXT("::nonevar")) }, { B.F(2.f) });
	B.Op(Go, EOp::Assign, { B.Id(TEXT("Step")), B.I(2) });
	FPexFunction& OnTimer = B.Function(S, TEXT("OnTimer"));
	B.Param(OnTimer, TEXT("aiTimerID"), TEXT("Int"));
	B.Op(OnTimer, EOp::IAdd, { B.Id(TEXT("Step")), B.I(100), B.Id(TEXT("aiTimerID")) });
	FPexFunction& Ping = B.Function(S, TEXT("::remote_Sleeper_Ping"));
	B.Param(Ping, TEXT("akSender"), TEXT("Sleeper")); B.Param(Ping, TEXT("akArgs"), TEXT("Var[]"));
	B.Local(Ping, TEXT("n"), TEXT("Int"));
	B.Op(Ping, EOp::ArrayLength, { B.Id(TEXT("n")), B.Id(TEXT("akArgs")) });
	B.Op(Ping, EOp::IMul, { B.Id(TEXT("Step")), B.Id(TEXT("n")), B.I(10) });
	T.Add(B);

	TSharedRef<FScriptGameObject> Obj = MakeShared<FScriptGameObject>();
	Obj->NativeClass = TEXT("ScriptObject");
	TSharedPtr<FScriptInstance> I = T.VM.Attach(Obj, TEXT("Sleeper"));
	if (!TestNotNull(TEXT("attached"), I.Get())) return false;
	const int32 Step = I->Class->VariableIndex.FindChecked(TEXT("Step"));
	T.VM.Call(I, TEXT("Go"));
	T.VM.Tick(10.0);
	TestEqual(TEXT("ran up to the wait"), I->Variables[Step].AsInt(), 1);
	T.VM.Tick(11.0);
	TestEqual(TEXT("still waiting a second later"), I->Variables[Step].AsInt(), 1);
	T.VM.Tick(12.5);
	TestEqual(TEXT("resumed after two seconds"), I->Variables[Step].AsInt(), 2);
	TestEqual(TEXT("stack finished"), T.VM.NumStacks(), 0);

	// A timer started from the host side (as a script would with StartTimer(1.5, 7)).
	T.VM.Call(I, TEXT("StartTimer"), { FScriptValue::MakeFloat(1.5f), FScriptValue::MakeInt(7) });
	T.VM.Tick(13.0);
	TestEqual(TEXT("timer not yet due"), I->Variables[Step].AsInt(), 2);
	T.VM.Tick(14.1);
	T.VM.Tick(14.1);
	TestEqual(TEXT("OnTimer(7) ran"), I->Variables[Step].AsInt(), 107);

	// Custom event: a second object listens to the first's Ping. The compiler names it after its script in both
	// RegisterForCustomEvent and SendCustomEvent ("Sleeper_Ping"); the handler is ::remote_Sleeper_Ping.
	TSharedRef<FScriptGameObject> Other = MakeShared<FScriptGameObject>();
	Other->NativeClass = TEXT("ScriptObject");
	TSharedPtr<FScriptInstance> Listener = T.VM.Attach(Other, TEXT("Sleeper"));
	T.VM.Call(Listener, TEXT("RegisterForCustomEvent"), { FScriptValue::MakeObject(I), FScriptValue::MakeString(TEXT("sleeper_Ping")) });
	TSharedPtr<CEScript::FScriptArray> Args = MakeShared<CEScript::FScriptArray>();
	Args->Items = { FScriptValue::MakeInt(1), FScriptValue::MakeString(TEXT("x")), FScriptValue() };
	T.VM.Call(I, TEXT("SendCustomEvent"), { FScriptValue::MakeString(TEXT("sleeper_Ping")), FScriptValue::MakeArray(Args) });
	T.VM.RunUntilIdle();
	TestEqual(TEXT("listener got the event with its 3 arguments"), Listener->Variables[Step].AsInt(), 30);
	TestEqual(TEXT("the sender didn't"), I->Variables[Step].AsInt(), 107);
	TestFalse(TEXT("no errors"), T.HasError());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptActingContextTest, "CommonwealthEngine.Script.VM.ActingPlayer", ScriptTests::Flags)
bool FCEScriptActingContextTest::RunTest(const FString&)
{
	// Multiplayer: a script another player sets going runs for them. Its PlayerRef reads as that player (so
	// "akActivator == PlayerRef" holds for them), and a timer it starts goes off for them too.
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	// Scriptname Greeter extends ScriptObject: ScriptObject Player; Int Hits; ScriptObject Last, Later.
	// Event OnActivate(ScriptObject akWho): if akWho == Player; Hits += 1; endif; Last = Player; StartTimer(1.0, 1)
	// Event OnTimer(int id): Later = Player
	FPexBuilder B;
	FPexObject& O = B.Object(TEXT("Greeter"), TEXT("ScriptObject"));
	B.Variable(O, TEXT("Player"), TEXT("ScriptObject"));
	B.Variable(O, TEXT("Hits"), TEXT("Int"));
	B.Variable(O, TEXT("Last"), TEXT("ScriptObject"));
	B.Variable(O, TEXT("Later"), TEXT("ScriptObject"));
	FPexState& S = B.State(O, TEXT(""));
	FPexFunction& On = B.Function(S, TEXT("OnActivate"));
	B.Param(On, TEXT("akWho"), TEXT("ScriptObject"));
	B.Local(On, TEXT("c"), TEXT("Bool"));
	B.Op(On, EOp::CmpEq, { B.Id(TEXT("c")), B.Id(TEXT("akWho")), B.Id(TEXT("Player")) }); // 0
	B.Op(On, EOp::JmpF, { B.Id(TEXT("c")), B.I(2) });                                    // 1 -> 3
	B.Op(On, EOp::IAdd, { B.Id(TEXT("Hits")), B.Id(TEXT("Hits")), B.I(1) });             // 2
	B.Op(On, EOp::Assign, { B.Id(TEXT("Last")), B.Id(TEXT("Player")) });                // 3
	B.Op(On, EOp::CallMethod, { B.Id(TEXT("StartTimer")), B.Id(TEXT("self")), B.Id(TEXT("::nonevar")) }, { B.F(1.f), B.I(1) });
	FPexFunction& OnTimer = B.Function(S, TEXT("OnTimer"));
	B.Param(OnTimer, TEXT("aiTimerID"), TEXT("Int"));
	B.Op(OnTimer, EOp::Assign, { B.Id(TEXT("Later")), B.Id(TEXT("Player")) });
	T.Add(B);

	TSharedRef<FScriptGameObject> Host = MakeShared<FScriptGameObject>(), Friend = MakeShared<FScriptGameObject>(), Door = MakeShared<FScriptGameObject>();
	Host->HostId = 1; Friend->HostId = 2; Door->HostId = 3;
	Host->NativeClass = Friend->NativeClass = Door->NativeClass = TEXT("ScriptObject");
	// The friend is context 7; the host's object is what PlayerRef is.
	T.VM.SetContextAlias([Host]() -> TSharedPtr<FScriptGameObject> { return Host; },
		[Friend](uint64 Context) -> TSharedPtr<FScriptGameObject> { return Context == 7 ? Friend.ToSharedPtr() : nullptr; },
		[](const FScriptGameObject& Object) -> uint64 { return Object.HostId == 2 ? 7 : 0; });
	TSharedPtr<FScriptInstance> I = T.VM.Attach(Door, TEXT("Greeter"));
	if (!TestNotNull(TEXT("attached"), I.Get())) return false;
	T.VM.RunUntilIdle();
	const FScriptValue HostValue = FScriptValue::MakeObject(T.VM.InstanceAs(Host, TEXT("ScriptObject")));
	const FScriptValue FriendValue = FScriptValue::MakeObject(T.VM.InstanceAs(Friend, TEXT("ScriptObject")));
	I->Variables[I->Class->VariableIndex.FindChecked(TEXT("Player"))] = HostValue;
	auto OwnerOf = [&](const TCHAR* Var) { const FScriptValue& V = I->Variables[I->Class->VariableIndex.FindChecked(Var)]; return V.Object ? V.Object->Owner.Pin() : nullptr; };
	const int32 Hits = I->Class->VariableIndex.FindChecked(TEXT("Hits"));

	T.VM.Call(I, TEXT("OnActivate"), { HostValue });
	T.VM.RunUntilIdle();
	TestEqual(TEXT("the host activating: they are the player"), I->Variables[Hits].AsInt(), 1);
	TestTrue(TEXT("PlayerRef is the host's for the host"), OwnerOf(TEXT("Last")) == Host.ToSharedPtr());
	TestTrue(TEXT("the host's timer: the host"), OwnerOf(TEXT("Later")) == Host.ToSharedPtr());

	T.VM.Call(I, TEXT("OnActivate"), { FriendValue });
	T.VM.RunUntilIdle();
	TestEqual(TEXT("the friend activating: they are the player too"), I->Variables[Hits].AsInt(), 2);
	TestTrue(TEXT("PlayerRef is the friend's for the friend"), OwnerOf(TEXT("Last")) == Friend.ToSharedPtr());
	TestTrue(TEXT("the friend's timer: the friend"), OwnerOf(TEXT("Later")) == Friend.ToSharedPtr());
	TestTrue(TEXT("stored variables keep the host's PlayerRef"), I->Variables[I->Class->VariableIndex.FindChecked(TEXT("Player"))].Object->Owner.Pin() == Host.ToSharedPtr());
	TestEqual(TEXT("outside scripts: the default context"), T.VM.CurrentContext(), uint64(0));
	TestFalse(TEXT("no errors"), T.HasError());
	if (T.HasError()) for (const FString& L : T.Log) AddInfo(L);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptInitFirstTest, "CommonwealthEngine.Script.VM.CallsWaitForOnInit", ScriptTests::Flags)
bool FCEScriptInitFirstTest::RunTest(const FString&)
{
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	// Scriptname Slow: Int Ready. Event OnInit(): Utility.Wait(1.0); Ready = 7. Int Function GetReady(): return Ready.
	FPexBuilder B;
	FPexObject& O = B.Object(TEXT("Slow"), TEXT("ScriptObject"));
	B.Variable(O, TEXT("Ready"), TEXT("Int"));
	FPexState& S = B.State(O, TEXT(""));
	FPexFunction& Init = B.Function(S, TEXT("OnInit"));
	B.Op(Init, EOp::CallStatic, { B.Id(TEXT("Utility")), B.Id(TEXT("Wait")), B.Id(TEXT("::nonevar")) }, { B.F(1.f) });
	B.Op(Init, EOp::Assign, { B.Id(TEXT("Ready")), B.I(7) });
	FPexFunction& Get = B.Function(S, TEXT("GetReady"), TEXT("Int"));
	B.Op(Get, EOp::Return, { B.Id(TEXT("Ready")) });
	T.Add(B);
	// Scriptname Asker: Int Got. Function Ask(Slow akOther): Got = akOther.GetReady().
	FPexBuilder A;
	FPexObject& AO = A.Object(TEXT("Asker"), TEXT("ScriptObject"));
	A.Variable(AO, TEXT("Got"), TEXT("Int"));
	FPexState& AS = A.State(AO, TEXT(""));
	FPexFunction& Ask = A.Function(AS, TEXT("Ask"));
	A.Param(Ask, TEXT("akOther"), TEXT("Slow"));
	A.Op(Ask, EOp::CallMethod, { A.Id(TEXT("GetReady")), A.Id(TEXT("akOther")), A.Id(TEXT("Got")) });
	T.Add(A);

	TSharedRef<FScriptGameObject> SlowObj = MakeShared<FScriptGameObject>(), AskObj = MakeShared<FScriptGameObject>();
	SlowObj->NativeClass = AskObj->NativeClass = TEXT("ScriptObject");
	TSharedPtr<FScriptInstance> SlowI = T.VM.Attach(SlowObj, TEXT("Slow"));
	TSharedPtr<FScriptInstance> AskI = T.VM.Attach(AskObj, TEXT("Asker"));
	if (!TestNotNull(TEXT("attached"), SlowI.Get()) || !TestNotNull(TEXT("attached"), AskI.Get())) return false;
	const int32 Got = AskI->Class->VariableIndex.FindChecked(TEXT("Got"));
	T.VM.Tick(10.0);
	T.VM.Call(AskI, TEXT("Ask"), { FScriptValue::MakeObject(SlowI) });
	T.VM.Tick(10.5);
	TestEqual(TEXT("the call waits while OnInit hasn't finished"), AskI->Variables[Got].AsInt(), 0);
	T.VM.Tick(11.1);
	T.VM.Tick(11.2);
	T.VM.Tick(11.3);
	TestEqual(TEXT("then sees what OnInit set"), AskI->Variables[Got].AsInt(), 7);
	TestEqual(TEXT("all done"), T.VM.NumStacks(), 0);
	TestFalse(TEXT("no errors"), T.HasError());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptSaveTest, "CommonwealthEngine.Script.VM.SaveAndLoad", ScriptTests::Flags)
bool FCEScriptSaveTest::RunTest(const FString&)
{
	// Scriptname Sleeper extends ScriptObject: Int Step; Int[] Bag; Int[] Same.
	// Function Go(): Step = 1; Utility.Wait(2.0); Step = Step + 1.  Event OnTimer(int id): Step = 100 + id.
	// Event ::remote_Sleeper_Ping(Sleeper sender, Var[] args): Step = args.Length * 10.
	auto Build = [](FTestVM& T)
	{
		AddScriptObject(T);
		T.VM.RegisterCoreNatives();
		FPexBuilder B;
		FPexObject& O = B.Object(TEXT("Sleeper"), TEXT("ScriptObject"), TEXT("Idle"));
		B.Variable(O, TEXT("Step"), TEXT("Int"));
		B.Variable(O, TEXT("Bag"), TEXT("Int[]"));
		B.Variable(O, TEXT("Same"), TEXT("Int[]"));
		B.State(O, TEXT("Idle"));
		B.State(O, TEXT("Busy"));
		FPexState& S = B.State(O, TEXT(""));
		FPexFunction& Go = B.Function(S, TEXT("Go"));
		B.Local(Go, TEXT("t"), TEXT("Int"));
		B.Op(Go, EOp::Assign, { B.Id(TEXT("Step")), B.I(1) });
		B.Op(Go, EOp::CallStatic, { B.Id(TEXT("Utility")), B.Id(TEXT("Wait")), B.Id(TEXT("::nonevar")) }, { B.F(2.f) });
		B.Op(Go, EOp::IAdd, { B.Id(TEXT("t")), B.Id(TEXT("Step")), B.I(1) });
		B.Op(Go, EOp::Assign, { B.Id(TEXT("Step")), B.Id(TEXT("t")) });
		FPexFunction& OnTimer = B.Function(S, TEXT("OnTimer"));
		B.Param(OnTimer, TEXT("aiTimerID"), TEXT("Int"));
		B.Op(OnTimer, EOp::IAdd, { B.Id(TEXT("Step")), B.I(100), B.Id(TEXT("aiTimerID")) });
		FPexFunction& Ping = B.Function(S, TEXT("::remote_Sleeper_Ping"));
		B.Param(Ping, TEXT("akSender"), TEXT("Sleeper")); B.Param(Ping, TEXT("akArgs"), TEXT("Var[]"));
		B.Local(Ping, TEXT("n"), TEXT("Int"));
		B.Op(Ping, EOp::ArrayLength, { B.Id(TEXT("n")), B.Id(TEXT("akArgs")) });
		B.Op(Ping, EOp::IMul, { B.Id(TEXT("Step")), B.Id(TEXT("n")), B.I(10) });
		T.Add(B);
	};

	TArray<uint8> Saved;
	{
		FTestVM T;
		Build(T);
		TSharedRef<FScriptGameObject> A = MakeShared<FScriptGameObject>();
		A->HostId = 11; A->NativeClass = TEXT("ScriptObject");
		TSharedRef<FScriptGameObject> L = MakeShared<FScriptGameObject>();
		L->HostId = 12; L->NativeClass = TEXT("ScriptObject");
		TSharedPtr<FScriptInstance> I = T.VM.Attach(A, TEXT("Sleeper"));
		TSharedPtr<FScriptInstance> Listener = T.VM.Attach(L, TEXT("Sleeper"));
		T.VM.RunUntilIdle();
		I->State = TEXT("Busy");
		TSharedPtr<CEScript::FScriptArray> Bag = MakeShared<CEScript::FScriptArray>();
		Bag->ElementType = TEXT("Int");
		Bag->Items = { FScriptValue::MakeInt(4), FScriptValue::MakeInt(5) };
		I->Variables[I->Class->VariableIndex.FindChecked(TEXT("Bag"))] = FScriptValue::MakeArray(Bag);
		I->Variables[I->Class->VariableIndex.FindChecked(TEXT("Same"))] = FScriptValue::MakeArray(Bag);
		T.VM.Tick(10.0);
		T.VM.Call(I, TEXT("Go"));
		T.VM.Call(Listener, TEXT("StartTimer"), { FScriptValue::MakeFloat(5.f), FScriptValue::MakeInt(7) });
		T.VM.Call(Listener, TEXT("RegisterForCustomEvent"), { FScriptValue::MakeObject(I), FScriptValue::MakeString(TEXT("Ping")) });
		T.VM.Tick(10.0);
		TestEqual(TEXT("waiting in Go"), I->Variables[I->Class->VariableIndex.FindChecked(TEXT("Step"))].AsInt(), 1);

		FScriptSaveWriter W(T.VM);
		W.AddObject(A);
		W.WriteVM();
		W.WriteObject(L);
		Saved = W.Finish();
		TestEqual(TEXT("both objects saved (the listener through the registration)"), W.NumObjects(), 2);
		TestEqual(TEXT("one stack saved"), W.NumStacks(), 1);
	}

	FTestVM T;
	Build(T);
	FScriptSaveReader R(T.VM, Saved);
	TestTrue(TEXT("table read"), R.IsValid());
	R.ReadVM();
	const TSharedPtr<FScriptGameObject> L = R.ReadObject();
	TestTrue(TEXT("variables read"), R.Finish());
	if (!TestEqual(TEXT("two objects"), R.GetObjects().Num(), 2) || !L) return false;
	const TSharedPtr<FScriptGameObject> A = R.GetObjects()[0];
	TestEqual(TEXT("host ids kept"), A->HostId, uint64(11));
	TestEqual(TEXT("the listener read back by reference"), L->HostId, uint64(12));
	const TSharedPtr<FScriptInstance> I = A->Scripts[0];
	const TSharedPtr<FScriptInstance> Listener = L->Scripts[0];
	const int32 Step = I->Class->VariableIndex.FindChecked(TEXT("Step"));
	TestEqual(TEXT("state kept"), I->State, FName(TEXT("Busy")));
	TestEqual(TEXT("variable kept"), I->Variables[Step].AsInt(), 1);
	const FScriptValue& Bag = I->Variables[I->Class->VariableIndex.FindChecked(TEXT("Bag"))];
	const FScriptValue& Same = I->Variables[I->Class->VariableIndex.FindChecked(TEXT("Same"))];
	TestTrue(TEXT("array kept"), Bag.Array.IsValid() && Bag.Array->Items.Num() == 2 && Bag.Array->Items[1].AsInt() == 5);
	TestTrue(TEXT("one array, still shared"), Bag.Array.IsValid() && Bag.Array == Same.Array);
	TestEqual(TEXT("no OnInit ran on load"), T.VM.NumStacks(), 1);

	T.VM.Tick(11.0);
	TestEqual(TEXT("still waiting after a second"), I->Variables[Step].AsInt(), 1);
	T.VM.Tick(12.5);
	TestEqual(TEXT("Go carried on after the wait, with its local"), I->Variables[Step].AsInt(), 2);
	T.VM.Tick(15.5);
	T.VM.Tick(15.5);
	TestEqual(TEXT("the listener's timer fired"), Listener->Variables[Step].AsInt(), 107);
	TSharedPtr<CEScript::FScriptArray> Args = MakeShared<CEScript::FScriptArray>();
	Args->Items = { FScriptValue::MakeInt(1), FScriptValue::MakeInt(2) };
	T.VM.Call(I, TEXT("SendCustomEvent"), { FScriptValue::MakeString(TEXT("Ping")), FScriptValue::MakeArray(Args) });
	T.VM.RunUntilIdle();
	TestEqual(TEXT("the custom event registration survived"), Listener->Variables[Step].AsInt(), 20);
	TestFalse(TEXT("no errors"), T.HasError());

	FTestVM Bad;
	Build(Bad);
	TArray<uint8> Cut(Saved.GetData(), Saved.Num() / 2);
	FScriptSaveReader BadReader(Bad.VM, Cut);
	if (BadReader.IsValid()) { BadReader.ReadVM(); BadReader.ReadObject(); }
	TestFalse(TEXT("a cut-short save is refused"), BadReader.IsValid() && BadReader.Finish());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptArraysTest, "CommonwealthEngine.Script.VM.ArraysAndStructs", ScriptTests::Flags)
bool FCEScriptArraysTest::RunTest(const FString&)
{
	FTestVM T;
	AddScriptObject(T);
	T.VM.RegisterCoreNatives();
	// Struct Item { String Name; Int Count = 1 }. Function Run() global returns a summary string.
	FPexBuilder B;
	FPexObject& O = B.Object(TEXT("Bag"), TEXT("ScriptObject"));
	FPexStruct& St = O.Structs.AddDefaulted_GetRef();
	St.Name = TEXT("Item"); B.Str(TEXT("Item"));
	for (const TPair<const TCHAR*, const TCHAR*>& M : TArray<TPair<const TCHAR*, const TCHAR*>>{ { TEXT("Name"), TEXT("String") }, { TEXT("Count"), TEXT("Int") } })
	{
		FPexVariable& V = St.Members.AddDefaulted_GetRef();
		V.Name = M.Key; V.Type = M.Value; B.Str(M.Key); B.Str(M.Value);
		if (V.Name == TEXT("Count")) V.Default = B.I(1);
	}
	FPexFunction& F = B.Function(B.State(O, TEXT("")), TEXT("Run"), TEXT("String"), FPexFunction::Global);
	B.Local(F, TEXT("a"), TEXT("Int[]")); B.Local(F, TEXT("n"), TEXT("Int")); B.Local(F, TEXT("s"), TEXT("String"));
	B.Local(F, TEXT("items"), TEXT("Bag#Item[]")); B.Local(F, TEXT("it"), TEXT("Bag#Item")); B.Local(F, TEXT("v"), TEXT("Int"));
	B.Op(F, EOp::ArrayCreate, { B.Id(TEXT("a")), B.I(2) });                     // [0, 0]
	B.Op(F, EOp::ArraySetElement, { B.Id(TEXT("a")), B.I(1), B.I(5) });        // [0, 5]
	B.Op(F, EOp::ArrayAdd, { B.Id(TEXT("a")), B.I(9), B.I(2) });               // [0, 5, 9, 9]
	B.Op(F, EOp::ArrayInsert, { B.Id(TEXT("a")), B.I(7), B.I(0) });            // [7, 0, 5, 9, 9]
	B.Op(F, EOp::ArrayRemove, { B.Id(TEXT("a")), B.I(1), B.I(1) });            // [7, 5, 9, 9]
	B.Op(F, EOp::ArrayRemoveLast, { B.Id(TEXT("a")) });                        // [7, 5, 9]
	B.Op(F, EOp::ArrayFindElement, { B.Id(TEXT("a")), B.Id(TEXT("n")), B.I(9), B.I(0) }); // 2
	B.Op(F, EOp::StrCat, { B.Id(TEXT("s")), B.S(TEXT("find9=")), B.Id(TEXT("n")) });
	B.Op(F, EOp::ArrayLength, { B.Id(TEXT("n")), B.Id(TEXT("a")) });
	B.Op(F, EOp::StrCat, { B.Id(TEXT("s")), B.Id(TEXT("s")), B.S(TEXT(" len=")) });
	B.Op(F, EOp::StrCat, { B.Id(TEXT("s")), B.Id(TEXT("s")), B.Id(TEXT("n")) });
	B.Op(F, EOp::ArrayCreate, { B.Id(TEXT("items")), B.I(0) });
	B.Op(F, EOp::StructCreate, { B.Id(TEXT("it")) });
	B.Op(F, EOp::StructSet, { B.Id(TEXT("it")), B.Id(TEXT("Name")), B.S(TEXT("Stimpak")) });
	B.Op(F, EOp::ArrayAdd, { B.Id(TEXT("items")), B.Id(TEXT("it")), B.I(1) });
	B.Op(F, EOp::StructCreate, { B.Id(TEXT("it")) });
	B.Op(F, EOp::StructSet, { B.Id(TEXT("it")), B.Id(TEXT("Name")), B.S(TEXT("RadAway")) });
	B.Op(F, EOp::StructSet, { B.Id(TEXT("it")), B.Id(TEXT("Count")), B.I(4) });
	B.Op(F, EOp::ArrayAdd, { B.Id(TEXT("items")), B.Id(TEXT("it")), B.I(1) });
	B.Op(F, EOp::ArrayFindStruct, { B.Id(TEXT("items")), B.Id(TEXT("n")), B.S(TEXT("Name")), B.S(TEXT("radaway")), B.I(0) }); // 1 (case-insensitive)
	B.Op(F, EOp::ArrayGetElement, { B.Id(TEXT("it")), B.Id(TEXT("items")), B.Id(TEXT("n")) });
	B.Op(F, EOp::StructGet, { B.Id(TEXT("v")), B.Id(TEXT("it")), B.Id(TEXT("Count")) });
	B.Op(F, EOp::StrCat, { B.Id(TEXT("s")), B.Id(TEXT("s")), B.S(TEXT(" count=")) });
	B.Op(F, EOp::StrCat, { B.Id(TEXT("s")), B.Id(TEXT("s")), B.Id(TEXT("v")) });
	B.Op(F, EOp::ArrayGetElement, { B.Id(TEXT("it")), B.Id(TEXT("items")), B.I(0) });
	B.Op(F, EOp::StructGet, { B.Id(TEXT("v")), B.Id(TEXT("it")), B.Id(TEXT("Count")) });
	B.Op(F, EOp::StrCat, { B.Id(TEXT("s")), B.Id(TEXT("s")), B.S(TEXT(" default=")) });
	B.Op(F, EOp::StrCat, { B.Id(TEXT("s")), B.Id(TEXT("s")), B.Id(TEXT("v")) });
	B.Op(F, EOp::Return, { B.Id(TEXT("s")) });
	T.Add(B);

	TestEqual(TEXT("array and struct operations"), T.CallAndWait(nullptr, TEXT("Run"), {}, TEXT("Bag")).AsString(),
		FString(TEXT("find9=2 len=3 count=4 default=1")));
	for (const FString& L : T.Log) AddInfo(L);
	TestFalse(TEXT("no errors"), T.HasError());
	return true;
}

// Real data: the game's own compiled scripts, from TestData/Scripts (git-ignored; copy the game's "scripts" folder there).
namespace ScriptTests
{
	FString RealScriptsDir() { return FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("Scripts")); }
	bool LoadReal(FName Name, TArray64<uint8>& Out)
	{
		FString Path = Name.ToString().Replace(TEXT(":"), TEXT("/")) + TEXT(".pex");
		return FFileHelper::LoadFileToArray(Out, *FPaths::Combine(RealScriptsDir(), Path));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptRealParseTest, "CommonwealthEngine.Script.Real.ParseAll", ScriptTests::Flags)
bool FCEScriptRealParseTest::RunTest(const FString&)
{
	TArray<FString> Files;
	IFileManager::Get().FindFilesRecursive(Files, *RealScriptsDir(), TEXT("*.pex"), true, false);
	if (Files.IsEmpty())
	{
		AddInfo(TEXT("No compiled scripts in TestData/Scripts - real-script tests skipped"));
		return true;
	}
	int32 Failed = 0, Functions = 0, Instructions = 0;
	const double Start = FPlatformTime::Seconds();
	for (const FString& Path : Files)
	{
		TArray<uint8> Data;
		FFileHelper::LoadFileToArray(Data, *Path);
		FPexFile File;
		FString Error;
		if (!ParsePex(Data, File, Error))
		{
			if (++Failed <= 5) AddError(FString::Printf(TEXT("%s: %s"), *Path, *Error));
			continue;
		}
		for (const FPexObject& O : File.Objects) for (const FPexState& S : O.States) for (const FPexFunction& F : S.Functions) { ++Functions; Instructions += F.Code.Num(); }
	}
	AddInfo(FString::Printf(TEXT("%d scripts, %d functions, %d instructions parsed in %.2f s; %d failed"), Files.Num(), Functions, Instructions,
		FPlatformTime::Seconds() - Start, Failed));
	TestEqual(TEXT("every script parses"), Failed, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptRealRunTest, "CommonwealthEngine.Script.Real.Run", ScriptTests::Flags)
bool FCEScriptRealRunTest::RunTest(const FString&)
{
	TArray64<uint8> Probe;
	if (!LoadReal(TEXT("ScriptObject"), Probe))
	{
		AddInfo(TEXT("No compiled scripts in TestData/Scripts - real-script tests skipped"));
		return true;
	}
	FScriptVM VM;
	TArray<FString> Log;
	VM.SetLoader(&LoadReal);
	VM.OnLog = [&Log](const FString& M) { Log.Add(M); };
	VM.RegisterCoreNatives();

	// Math.Max is compiled script code (not native) in the game's Math.pex.
	FScriptValue Max;
	VM.Call(nullptr, TEXT("Max"), { FScriptValue::MakeFloat(3.f), FScriptValue::MakeFloat(8.5f) }, TEXT("Math"), [&Max](const FScriptValue& R) { Max = R; });
	VM.RunUntilIdle();
	TestEqual(TEXT("Math.Max(3, 8.5)"), Max.AsFloat(), 8.5f);

	// DefaultActivateSelf on a trigger: with PlayerOnly, the player entering activates it once and it stops waiting.
	TSharedRef<FScriptGameObject> Player = MakeShared<FScriptGameObject>();
	Player->HostId = 0x14;
	Player->NativeClass = TEXT("Actor");
	TSharedRef<FScriptGameObject> Trigger = MakeShared<FScriptGameObject>();
	Trigger->HostId = 0x1234;
	Trigger->NativeClass = TEXT("ObjectReference");
	TArray<uint64> Activations;
	VM.RegisterNative(TEXT("Game"), TEXT("GetPlayer"), [&VM, Player](FNativeCall& C) { C.Result = FScriptValue::MakeObject(VM.InstanceAs(Player, TEXT("Actor"))); });
	VM.RegisterNative(TEXT("Actor"), TEXT("GetLevel"), [](FNativeCall& C) { C.Result = FScriptValue::MakeInt(1); });
	VM.RegisterNative(TEXT("ObjectReference"), TEXT("Activate"), [&Activations](FNativeCall& C)
	{
		const TSharedPtr<FScriptGameObject> By = C.Args[0].Object ? C.Args[0].Object->Owner.Pin() : nullptr;
		Activations.Add(By ? By->HostId : 0);
		C.Result = FScriptValue::MakeBool(true);
	});
	TSharedPtr<FScriptInstance> Script = VM.Attach(Trigger, TEXT("DefaultActivateSelf"));
	if (!TestNotNull(TEXT("DefaultActivateSelf attached"), Script.Get()))
	{
		for (const FString& L : Log) AddInfo(L);
		return false;
	}
	VM.RunUntilIdle();
	TestEqual(TEXT("auto state"), Script->State, FName(TEXT("Waiting")));
	const TSharedPtr<FScriptInstance> PlayerRef = VM.InstanceAs(Player, TEXT("ObjectReference"));
	VM.SendEvent(Trigger, TEXT("OnTriggerEnter"), { FScriptValue::MakeObject(PlayerRef) });
	VM.RunUntilIdle();
	VM.SendEvent(Trigger, TEXT("OnTriggerEnter"), { FScriptValue::MakeObject(PlayerRef) });
	VM.RunUntilIdle();
	TestEqual(TEXT("activated once"), Activations.Num(), 1);
	TestEqual(TEXT("activated by itself (Activate(self))"), Activations.Num() ? Activations[0] : 0ull, 0x1234ull);
	TestEqual(TEXT("done waiting"), Script->State, FName(TEXT("DoneWaiting")));
	for (const FString& L : Log) AddInfo(L);
	TestFalse(TEXT("no errors"), Log.ContainsByPredicate([](const FString& L) { return L.StartsWith(TEXT("error")); }));
	return true;
}

#endif
