// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEScript/PexFile.h"

/**
 * The Papyrus virtual machine: runs compiled scripts (PEX) on cooperative stacks.
 *
 * Model (ours, following the language's documented behaviour):
 * - A game object (a form or placed reference, identified by the host) can have several scripts attached; each is an
 *   instance with its own variables and current state. Objects without a script of a type are given a bare instance
 *   of the native class when a script needs one (Game.GetPlayer() returns an Actor whether or not scripts are attached).
 * - Every call runs on a stack. Stacks run one at a time, each up to a slice of instructions, so a script can't freeze
 *   the game; latent natives (Utility.Wait) suspend their stack until the host resumes it.
 * - Native functions come from a registry keyed by (class, function); the world layer registers the game's natives.
 */
namespace CEScript
{
	class FScriptVM;
	struct FScriptClass;
	struct FScriptInstance;
	struct FScriptGameObject;
	struct FScriptArray;
	struct FScriptStruct;
	struct FScriptStructDef;

	/** A Papyrus value. Objects, arrays and structs are references (copies share them), as in Papyrus. */
	struct CESCRIPT_API FScriptValue
	{
		enum class EType : uint8 { None, Int, Float, Bool, String, Object, Array, Struct };
		EType Type = EType::None;
		int32 Int = 0;
		float Float = 0.f;
		bool Bool = false;
		FString String;
		TSharedPtr<FScriptInstance> Object;
		TSharedPtr<FScriptArray> Array;
		TSharedPtr<FScriptStruct> Struct;

		static FScriptValue MakeInt(int32 V) { FScriptValue R; R.Type = EType::Int; R.Int = V; return R; }
		static FScriptValue MakeFloat(float V) { FScriptValue R; R.Type = EType::Float; R.Float = V; return R; }
		static FScriptValue MakeBool(bool V) { FScriptValue R; R.Type = EType::Bool; R.Bool = V; return R; }
		static FScriptValue MakeString(FString V) { FScriptValue R; R.Type = EType::String; R.String = MoveTemp(V); return R; }
		static FScriptValue MakeObject(TSharedPtr<FScriptInstance> V) { FScriptValue R; if (V) { R.Type = EType::Object; R.Object = MoveTemp(V); } return R; }
		static FScriptValue MakeArray(TSharedPtr<FScriptArray> V) { FScriptValue R; if (V) { R.Type = EType::Array; R.Array = MoveTemp(V); } return R; }

		bool IsNone() const { return Type == EType::None; }
		/** Papyrus conversions (cast rules). */
		bool AsBool() const;
		int32 AsInt() const;
		float AsFloat() const;
		FString AsString() const;
	};

	struct CESCRIPT_API FScriptArray
	{
		/** Element type name (Int, Float, ObjectReference, MyScript#MyStruct, Var...). */
		FName ElementType;
		TArray<FScriptValue> Items;
	};

	struct FScriptStructDef
	{
		FName Name; // Script#Struct
		const FScriptClass* Owner = nullptr;
		const FPexStruct* Pex = nullptr;
		TMap<FName, int32> MemberIndex;
	};

	struct CESCRIPT_API FScriptStruct
	{
		const FScriptStructDef* Def = nullptr;
		TArray<FScriptValue> Members;
	};

	/** A game object scripts can be attached to. The host decides what HostId means (a reference, a base form...). */
	struct CESCRIPT_API FScriptGameObject : public TSharedFromThis<FScriptGameObject>
	{
		uint64 HostId = 0;
		/** The native class the object is (Actor, ObjectReference, Quest, Form...). */
		FName NativeClass;
		TArray<TSharedPtr<FScriptInstance>> Scripts;
	};

	/** A script (or bare native class) attached to a game object. */
	struct CESCRIPT_API FScriptInstance : public TSharedFromThis<FScriptInstance>
	{
		const FScriptClass* Class = nullptr;
		TWeakPtr<FScriptGameObject> Owner;
		/** Variables of the whole class chain, each class's from its VariableBase. */
		TArray<FScriptValue> Variables;
		FName State;
		/** The stack running its OnInit (0 once done): until then other scripts' calls and property access wait, as in Papyrus. */
		uint64 InitStack = 0;
	};

	/** A function ready to run: the PEX function plus its pre-resolved operands. */
	struct FScriptFunction
	{
		struct FOperand
		{
			enum class EKind : uint8 { Literal, Local, Variable, Self, NoneVar, Name, State };
			EKind Kind = EKind::Literal;
			int32 Index = 0;
			FName Name;
			FScriptValue Value;
		};
		const FPexFunction* Pex = nullptr;
		const FScriptClass* Class = nullptr;
		FName State;
		/** Locals: parameters first, then the function's locals. */
		TArray<FName> LocalTypes;
		TArray<TArray<FOperand>> Operands;
		bool IsNative() const { return Pex->IsNative(); }
		/** Natives: the implementation, looked up once (again only if natives were registered since). */
		mutable TSharedPtr<TFunction<void(struct FNativeCall&)>> Native;
		mutable uint32 NativeGeneration = 0;
		bool IsGlobal() const { return Pex->IsGlobal(); }
	};

	struct CESCRIPT_API FScriptClass
	{
		FScriptClass() = default;
		FScriptClass(const FScriptClass&) = delete;
		FScriptClass& operator=(const FScriptClass&) = delete;
		FName Name;
		const FScriptClass* Parent = nullptr;
		TSharedPtr<FPexFile> File;
		/** The state an instance starts in: its own auto state, else the nearest parent's (a script that declares none
		 *  inherits its parent's, as DefaultCounterQuestA does DefaultCounterQuest's AllowCounting). */
		FName InitialState() const;
		const FPexObject* Pex = nullptr;
		/** First variable of this class in an instance's variables; the chain's total after it. */
		int32 VariableBase = 0;
		int32 NumVariables = 0;
		TMap<FName, int32> VariableIndex; // absolute
		TMap<FName, FName> VariableType;
		struct FProperty { const FPexProperty* Pex = nullptr; TUniquePtr<FScriptFunction> Getter, Setter; int32 AutoVariable = INDEX_NONE; };
		TMap<FName, FProperty> Properties;
		/** state -> function name -> function. The None state holds the defaults. */
		TMap<FName, TMap<FName, TUniquePtr<FScriptFunction>>> Functions;
		TMap<FName, TUniquePtr<FScriptStructDef>> Structs;

		bool IsA(FName ClassName) const;
		/** A function as called on an instance in State: the state's version, else the default, else the parent's. */
		const FScriptFunction* FindFunction(FName Function, FName State) const;
		const FProperty* FindProperty(FName Property) const;
	};

	/** What a native call sees and returns. */
	struct CESCRIPT_API FNativeCall
	{
		FScriptVM& VM;
		/** The object the method was called on (None for global functions). */
		TSharedPtr<FScriptInstance> Self;
		TArrayView<FScriptValue> Args;
		FScriptValue Result;
		/** Set to suspend the calling stack: wake after this many seconds (0 = next tick). */
		TOptional<double> WaitSeconds;
		/** Or after this many game hours. */
		TOptional<double> WaitGameHours;
		/** Set to suspend until the host calls FScriptVM::Resume with this stack id. */
		bool bPending = false;
		uint64 StackId = 0;
		FNativeCall(FScriptVM& InVM) : VM(InVM) {}
	};
	using FNativeFunction = TFunction<void(FNativeCall&)>;

	class CESCRIPT_API FScriptVM
	{
	public:
		FScriptVM(const FScriptVM&) = delete;
		FScriptVM& operator=(const FScriptVM&) = delete;
		/** Reads a compiled script by name (namespaced names use ':'); false if there is none. */
		using FLoader = TFunction<bool(FName ScriptName, TArray64<uint8>& OutData)>;

		FScriptVM();
		~FScriptVM();

		void SetLoader(FLoader InLoader) { Loader = MoveTemp(InLoader); }
		/** Called for script errors and Debug.Trace (as Papyrus logs them). */
		TFunction<void(const FString&)> OnLog;

		void RegisterNative(FName Class, FName Function, FNativeFunction Native);
		bool HasNative(FName Class, FName Function) const;
		/** A registered native (null if none), for natives that do what another one does. */
		TSharedPtr<FNativeFunction> FindNative(FName Class, FName Function) const;
		/** Every registered native as "class.function", lower case, sorted. */
		TArray<FString> ImplementedNativeNames() const;
		/** The native functions a class declares (its own, not its parents') that have nothing registered. */
		TArray<FName> UnimplementedNatives(FName Class);
		/**
		 * Acting contexts (multiplayer): which player a stack runs for (the host decides what a context means; 0 = the
		 * default one). A stack takes the context of the stack that started it, else the ambient one the host set, else
		 * the context of a player among the event's arguments (ContextOf). While a stack runs in a context, reading the
		 * context-aliased object (the player reference) gives that context's object instead (ContextObject): so
		 * Game.GetPlayer(), PlayerRef properties and "akActivator == PlayerRef" all mean the player who set it going.
		 */
		uint64 CurrentContext() const;
		/** Sets the context stacks started outside scripts get (returns the previous one, to restore). */
		uint64 SetAmbientContext(uint64 Context) { const uint64 Was = AmbientContext; AmbientContext = Context; return Was; }
		struct FScopedContext
		{
			FScriptVM& VM; uint64 Was;
			FScopedContext(FScriptVM& InVM, uint64 Context) : VM(InVM), Was(InVM.SetAmbientContext(Context)) {}
			~FScopedContext() { VM.SetAmbientContext(Was); }
		};
		void SetContextAlias(TFunction<TSharedPtr<FScriptGameObject>()> Alias, TFunction<TSharedPtr<FScriptGameObject>(uint64 Context)> InContextObject,
			TFunction<uint64(const FScriptGameObject& Object)> InContextOf)
		{
			ContextAlias = MoveTemp(Alias);
			ContextObject = MoveTemp(InContextObject);
			ContextOf = MoveTemp(InContextOf);
		}
		/** Natives scripts called that have no implementation ("Class.Function") and how many calls each got (they
		 * return their type's default; each is logged once). */
		const TMap<FName, int32>& GetMissingNatives() const { return MissingNatives; }
		/** Problems by the script whose code started the stack, for stacks no object started (global functions), for audits. */
		struct FClassIssues
		{
			int32 Errors = 0;
			TArray<FString> Samples;
			TSet<FName> MissingNatives;
			/** Each distinct error and how often: "Script.Function: message" (the function it happened in). The first
			 *  64; the rest count under "(more)". For telling known ones apart (the mod audit). */
			TMap<FString, int32> Kinds;
			/** The scripts whose stacks they started in (by-owner issues: the audit's fallback when the owner has no form). */
			TSet<FName> Classes;
		};
		const TMap<FName, FClassIssues>& GetIssuesByClass() const { return IssuesByClass; }
		/** Problems by the host object whose script started the stack (HostId). */
		const TMap<uint64, FClassIssues>& GetIssuesByOwner() const { return IssuesByOwner; }
		/** Scripts asked for that no file provides. */
		const TSet<FName>& GetMissingScripts() const { return Missing; }
		int32 NumNatives() const;
		/** The core natives (ScriptObject, Debug, Utility, Math): no game state involved. */
		void RegisterCoreNatives();

		/** A class by name, loaded and linked with its parents on first use; null (logged) if missing or broken. */
		const FScriptClass* GetClass(FName Name);

		/** Attaches a script to an object (its variables at their defaults, in its auto state); OnInit is queued. */
		TSharedPtr<FScriptInstance> Attach(const TSharedRef<FScriptGameObject>& Object, FName ScriptName);
		/** The object's instance of a type: an attached script that is one, else a bare native instance if the object's
		 * native class is one; null if the object can't be that type. */
		TSharedPtr<FScriptInstance> CastTo(const TSharedPtr<FScriptInstance>& From, FName Type);
		TSharedPtr<FScriptInstance> InstanceAs(const TSharedRef<FScriptGameObject>& Object, FName Type);

		/** Sets a property (as the editor's VMAD values do: auto properties set their variable, without the setter). */
		bool SetPropertyInitial(const TSharedPtr<FScriptInstance>& Instance, FName Property, FScriptValue Value);

		/** Queues an event on every script of an object that handles it. Returns how many handle it. */
		int32 SendEvent(const TSharedRef<FScriptGameObject>& Object, FName Event, TArray<FScriptValue> Args = {});
		/** Queues a call on one instance (method) or a global function (Self null, Class given). Returns the stack id. */
		uint64 Call(const TSharedPtr<FScriptInstance>& Self, FName Function, TArray<FScriptValue> Args = {}, FName GlobalClass = NAME_None,
			TFunction<void(const FScriptValue&)> OnDone = nullptr);

		/** Runs queued and woken stacks for up to MaxInstructions; Time is the game clock in seconds (for waits). */
		int32 Tick(double Time, int32 MaxInstructions = 100000);
		/** Resumes a stack a native left pending, with the native's result. */
		void Resume(uint64 StackId, FScriptValue Result);
		/** Calls Done once a stack has finished (at once if it has, or there's no such stack). */
		void WhenStackDone(uint64 StackId, TFunction<void()> Done);
		/** While set, Attach adds the stacks it starts for OnInit here (a host making an object can wait for them, as
		 *  PlaceAtMe does in the game). */
		void CollectInits(TArray<uint64>* Into) { InitCollector = Into; }
		/** While set, every stack started is added here (returns the previous collector, to restore). */
		TArray<uint64>* CollectStarted(TArray<uint64>* Into) { TArray<uint64>* Was = StartCollector; StartCollector = Into; return Was; }
		/** Runs until nothing is runnable (tests); waits are skipped by advancing the clock. */
		void RunUntilIdle(int32 MaxInstructions = 10000000);
		/** Runs what is ready now, without moving the clock (waits stay waiting): for live play. */
		void RunReady(int32 MaxInstructions = 200000);

		int32 NumStacks() const { return Stacks.Num(); }
		double GetTime() const { return Now; }
		/** The game clock in hours since the game began (game-time timers and waits); the host sets it each tick. */
		void SetGameHours(double Hours) { GameHours = Hours; }
		double GetGameHours() const { return GameHours; }

		/**
		 * Delivers an event to its remote listeners (RegisterForRemoteEvent): they get "::remote_<Class>_<Event>"(sender,
		 * args...) where Class is a class of the sender's. SendEvent does this too.
		 */
		int32 SendRemoteEvent(const TSharedRef<FScriptGameObject>& Object, FName Event, const TArray<FScriptValue>& Args);
		/** Whether Listener is registered for Source's Event (RegisterForRemoteEvent). */
		bool IsRegisteredForRemote(const TSharedPtr<FScriptInstance>& Listener, const TSharedPtr<FScriptGameObject>& Source, FName Event) const;
		void Log(const FString& Message);
		/** Logs every call whose "Class.Function" contains one of these "+"-separated texts (case-insensitive), with its arguments and, for
		 *  natives, the result; empty: none. For following a quest's scripts. */
		void SetTraceFilter(const FString& Filter) { TraceFilter = Filter; }
		/** Logs every instruction of functions whose name contains this (debugging). */
		void SetOpTraceFilter(const FString& Filter) { OpTraceFilter = Filter; }
		FString Describe(const FScriptValue& Value) const;
		/** The script function running now ("Class.Function() line n"), empty outside scripts (logging who did what). */
		FString RunningFunction() const;
		/** A new struct ("Script#Struct") with its members at their defaults, for natives to return; None if there's
		 * no such struct. */
		FScriptValue NewStruct(FName Type);
		/** A value converted to a declared type (as assignments do). */
		FScriptValue ConvertTo(const FScriptValue& V, FName Type) { return CastValue(V, Type); }
		/** A struct value's member by name (null if it isn't a struct or has no such member). */
		static FScriptValue* StructMember(const FScriptValue& Struct, FName Member);

		/**
		 * Profiling (ce.Scripts.Profile): while on, the time each script function and each native takes itself (self time:
		 * a script function's time leaves out the natives and other functions it calls; a native's leaves out scripts it
		 * runs) and how many calls each got. Off, it costs a branch per instruction and per native call.
		 */
		struct FProfileEntry
		{
			/** "Class.Function" (a script function in a state: "Class.Function (State)"). */
			FString Name;
			double Ms = 0.0;
			int64 Calls = 0;
		};
		/** Starts (counts from zero) or stops profiling. */
		void SetProfiling(bool bOn);
		bool IsProfiling() const { return bProfiling; }
		/** What was measured since profiling started or was last taken, most time first; counting starts again from zero.
		 *  OutInstructions: the instructions run in that time. */
		void TakeProfile(TArray<FProfileEntry>& OutScripts, TArray<FProfileEntry>& OutNatives, int64& OutInstructions);

	private:
		friend struct FCoreNatives;
		friend class FScriptSaveWriter;
		friend class FScriptSaveReader;
		/** A new instance of Class on Owner, its variables unset, in its auto state (no OnInit). */
		TSharedPtr<FScriptInstance> NewInstance(const FScriptClass* Class, const TSharedRef<FScriptGameObject>& Owner);
		struct FFrame;
		struct FStack;
		FLoader Loader;
		TMap<FName, TUniquePtr<FScriptClass>> Classes;
		TSet<FName> Missing;
		TMap<FName, TMap<FName, TSharedPtr<FNativeFunction>>> Natives;
		uint32 NativeGeneration = 1;
		FString TraceFilter;
		FString OpTraceFilter;
		TMap<FName, int32> MissingNatives;
		/** Errors logged so far, by hash of their text and place. */
		TMap<uint32, int32> ErrorCounts;
		TMap<FName, FClassIssues> IssuesByClass;
		TMap<uint64, FClassIssues> IssuesByOwner;
		TArray<TUniquePtr<FStack>> Stacks;
		const FStack* Running = nullptr;
		/** True if S has to wait before calling into Target: Target's OnInit (on another stack) hasn't finished yet. */
		bool WaitForInit(FStack& S, FScriptInstance* Target);
		uint64 NextStackId = 1;
		TArray<uint64>* InitCollector = nullptr;
		TArray<uint64>* StartCollector = nullptr;
		double Now = 0.0;
		double GameHours = 0.0;
		struct FTimer { TWeakPtr<FScriptInstance> Instance; int32 Id = 0; double At = 0.0; bool bGameTime = false; uint64 Context = 0; };
		uint64 AmbientContext = 0;
		TFunction<TSharedPtr<FScriptGameObject>()> ContextAlias;
		TFunction<TSharedPtr<FScriptGameObject>(uint64)> ContextObject;
		TFunction<uint64(const FScriptGameObject&)> ContextOf;
		/** A value read in a context: the aliased object becomes the context's (as the same type). */
		FScriptValue InContext(const FScriptValue& V) const;
		TArray<FTimer> Timers;
		struct FRegistration { TWeakPtr<FScriptGameObject> Source; FName Event; TWeakPtr<FScriptInstance> Listener; };
		TArray<FRegistration> RemoteEvents;
		TArray<FRegistration> CustomEvents;
		void FireTimers();
		bool DeliverRemote(const TSharedPtr<FScriptInstance>& Listener, const TSharedRef<FScriptGameObject>& Source, FName Event, const TArray<FScriptValue>& Args, const TSharedPtr<FScriptInstance>& SenderAs);

		FScriptClass* LoadClass(FName Name, int32 Depth);
		void Prepare(FScriptFunction& F);
		uint64 StartStack(const TSharedPtr<FScriptInstance>& Self, const FScriptFunction& F, TArray<FScriptValue> Args, TFunction<void(const FScriptValue&)> OnDone);
		void PushFrame(FStack& S, const TSharedPtr<FScriptInstance>& Self, const FScriptFunction& F, TArray<FScriptValue>& Args);
		/** Runs a stack until it finishes, suspends or uses up Budget. */
		void Run(FStack& S, int32& Budget);
		bool Invoke(FStack& S, const TSharedPtr<FScriptInstance>& Self, const FScriptFunction* F, const FScriptClass* NativeClass, FName Name, TArray<FScriptValue>& Args);
		void Return(FStack& S, FScriptValue Value);
		FScriptValue Read(FFrame& Fr, const FScriptFunction::FOperand& Op) const;
		void Write(FFrame& Fr, const FScriptFunction::FOperand& Op, FScriptValue Value);
		FName TypeOf(const FFrame& Fr, const FScriptFunction::FOperand& Op) const;
		FScriptValue CastValue(const FScriptValue& V, FName Type);
		bool Equal(const FScriptValue& A, const FScriptValue& B) const;
		FScriptValue Default(FName Type, const FPexValue& V, const FPexFile& File);
		void Error(const FStack& S, const FString& Message);

		struct FProfileCount { uint64 Cycles = 0; int64 Calls = 0; };
		bool bProfiling = false;
		/** Cycles counted to some function or native so far (what an outer one leaves out of its own time). */
		uint64 ProfileAccounted = 0;
		int64 ProfileInstructions = 0;
		/** By the function (classes live as long as the VM, so the pointers stay valid). */
		TMap<const FScriptFunction*, FProfileCount> ScriptProfile;
		TMap<const FScriptFunction*, FProfileCount> NativeProfile;
		/** Runs a native (timed while profiling). */
		void RunNative(const FScriptFunction* F, const FNativeFunction& Native, FNativeCall& Call);
	};
}
