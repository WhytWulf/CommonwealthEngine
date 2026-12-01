// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * ActionScript 3: a virtual machine for the bytecode (ABC) in interface movies, written from Adobe's published "AVM2
 * Overview" and the ActionScript 3 language reference. It runs mods' own menus (custom menus, F4SE's
 * UI.RegisterCustomMenu), whose behaviour lives in their scripts. The game's own menus stay driven from C++.
 *
 * Values are AS3's (undefined, null, Boolean, int, Number, String, objects). Objects are collected by marking from the
 * VM's roots between script runs (never while a script is on the stack). Names are namespace-qualified as in AVM2, with
 * one leniency: a name not found in the namespaces asked for falls back to a non-private binding of the same local name
 * (builtins are registered once under the public namespace, not again under AS3's).
 */
namespace CEUI::As3
{
	class FVm;
	class FObject;
	class FClass;
	class FFunction;
	struct FTraits;
	struct FAbcFile;

	enum class EType : uint8 { Undefined, Null, Boolean, Int, Number, String, Object };

	/** FString map keys compared case-sensitively (AS3 names are; FString's default isn't). */
	template <typename ValueType>
	struct TCaseSensitiveKeyFuncs : BaseKeyFuncs<TPair<FString, ValueType>, FString, false>
	{
		static const FString& GetSetKey(const TPair<FString, ValueType>& Element) { return Element.Key; }
		static bool Matches(const FString& A, const FString& B) { return A.Equals(B, ESearchCase::CaseSensitive); }
		static uint32 GetKeyHash(const FString& Key) { return FCrc::StrCrc32(*Key); }
	};
	template <typename ValueType>
	using TCaseMap = TMap<FString, ValueType, FDefaultSetAllocator, TCaseSensitiveKeyFuncs<ValueType>>;

	struct CEUI_API FValue
	{
		EType Type = EType::Undefined;
		union
		{
			bool B;
			int32 I;
			double D;
			FObject* O;
		};
		FString S;

		FValue() : D(0.0) {}
		static FValue Undefined() { return FValue(); }
		static FValue Null() { FValue V; V.Type = EType::Null; return V; }
		static FValue Bool(bool In) { FValue V; V.Type = EType::Boolean; V.B = In; return V; }
		static FValue Int(int32 In) { FValue V; V.Type = EType::Int; V.I = In; return V; }
		/** Integral values in int range are kept as ints (AS3 treats them alike). */
		static FValue Number(double In);
		static FValue String(FString In) { FValue V; V.Type = EType::String; V.S = MoveTemp(In); return V; }
		static FValue Object(FObject* In) { FValue V; if (In) { V.Type = EType::Object; V.O = In; } else V.Type = EType::Null; return V; }

		bool IsUndefined() const { return Type == EType::Undefined; }
		bool IsNull() const { return Type == EType::Null; }
		bool IsNullish() const { return Type == EType::Undefined || Type == EType::Null; }
		bool IsNumber() const { return Type == EType::Int || Type == EType::Number; }
		bool IsString() const { return Type == EType::String; }
		bool IsObject() const { return Type == EType::Object; }
		bool IsBool() const { return Type == EType::Boolean; }
		FObject* AsObject() const { return Type == EType::Object ? O : nullptr; }
		/** For numbers only. */
		double Num() const { return Type == EType::Int ? double(I) : D; }
	};

	/** Native code: (vm, this, arguments) -> result. Throws with FVm::Throw*, then returns anything. */
	using FNative = TFunction<FValue(FVm& Vm, const FValue& This, TArrayView<const FValue> Args)>;

	enum class EKind : uint8
	{
		Plain, Array, Function, Class, Dictionary, Namespace, Dispatcher, Display, Error, Date, RegExp, Native, Activation, Xml, XmlList
	};

	/** Namespace kinds (as resolved: Namespace and PackageNamespace are one kind). */
	enum class ENs : uint8 { Public, Internal, Protected, StaticProtected, Explicit, Private };

	/** How a name is bound in a class or object's traits. */
	enum class EBind : uint8 { Slot, Const, Method, Accessor };

	struct FBinding
	{
		int32 Ns = 0;
		EBind Kind = EBind::Slot;
		int32 Slot = INDEX_NONE;
		FFunction* Method = nullptr;   // a method (unbound)
		FFunction* Getter = nullptr;
		FFunction* Setter = nullptr;
	};

	/** Primitive slot types, for defaults and the conversions AS3 applies when one is written. */
	enum class ESlotType : uint8 { Any, Object, Int, UInt, Number, Boolean, String };

	struct CEUI_API FTraits
	{
		FTraits* Base = nullptr;
		/** Local name (atom) to its bindings (one per namespace). */
		TMap<int32, TArray<FBinding, TInlineAllocator<1>>> Bindings;
		TArray<FValue> SlotDefaults;
		TArray<ESlotType> SlotTypes;
		int32 NumSlots() const { return SlotDefaults.Num(); }

		/** The binding for a name in one of the namespaces (or, failing those, a non-private one of that name). */
		const FBinding* Find(const FVm& Vm, int32 Name, TConstArrayView<int32> NsSet, bool bLenient = true) const;
		FBinding* FindExact(int32 Name, int32 Ns);
		FBinding& Add(int32 Name, int32 Ns);
	};

	class CEUI_API FObject
	{
	public:
		explicit FObject(EKind InKind = EKind::Plain) : Kind(InKind) {}
		virtual ~FObject() = default;

		EKind Kind;
		bool bMarked = false;
		FClass* Class = nullptr;
		FTraits* Traits = nullptr;
		TArray<FValue> Slots;
		/** For instances whose class is dynamic (and plain objects): properties added at run time, in order. */
		TArray<TPair<int32, FValue>> Dynamic;
		TMap<int32, int32> DynamicIndex;

		FValue* FindDynamic(int32 Name);
		void SetDynamic(int32 Name, const FValue& Value);
		bool DeleteDynamic(int32 Name);
		/** Marks what this object holds (the collector calls it). */
		virtual void MarkChildren(FVm& Vm);
	};

	class CEUI_API FArray : public FObject
	{
	public:
		FArray() : FObject(EKind::Array) {}
		TArray<FValue> Items;
		/** Vector.<T>: its element type's conversion; fixed length. */
		bool bVector = false;
		ESlotType ElementType = ESlotType::Any;
		virtual void MarkChildren(FVm& Vm) override;
	};

	/** A method or function: ABC code (with the scope it closed over) or native, maybe bound to a receiver. */
	class CEUI_API FFunction : public FObject
	{
	public:
		FFunction() : FObject(EKind::Function) {}
		FAbcFile* Abc = nullptr;
		int32 Method = INDEX_NONE;
		FNative Native;
		TArray<FValue> Scope;
		FClass* Declaring = nullptr; // its class, for super
		bool bBound = false;
		FValue BoundThis;
		FFunction* Unbound = nullptr; // a method closure's method
		FString Name;
		bool bIsMethod = false;      // a class's method (bound when read)
		virtual void MarkChildren(FVm& Vm) override;
	};

	using FAllocator = TFunction<FObject*(FVm& Vm, FClass* Class)>;

	class CEUI_API FClass : public FObject
	{
	public:
		FClass() : FObject(EKind::Class) {}
		FString Name;      // local name
		FString Package;   // "flash.display", "" for top level
		int32 NameAtom = INDEX_NONE;
		int32 NameNs = 0;
		FClass* Super = nullptr;
		FTraits* Instance = nullptr;
		FObject* Prototype = nullptr;
		FFunction* Init = nullptr;    // the instance initializer (constructor)
		FFunction* Call = nullptr;    // called as a function (String(x), int(x)...); default: coerce
		FAllocator Allocate;          // native instance kinds (inherited)
		TArray<FClass*> Interfaces;   // implemented (or extended, for interfaces), direct
		int32 ProtectedNs = INDEX_NONE;
		bool bInterface = false;
		bool bDynamic = true;
		bool bNative = false;
		ESlotType Primitive = ESlotType::Object;
		TArray<FValue> Scope;         // for its methods
		/** A Vector.<T> class: the element type. */
		FClass* VectorOf = nullptr;

		FString QualifiedName() const { return Package.IsEmpty() ? Name : Package + TEXT("::") + Name; }
		bool IsSubclassOf(const FClass* Other) const;
		bool Implements(const FClass* Interface) const;
		virtual void MarkChildren(FVm& Vm) override;
	};

	/** An EventDispatcher's listeners (display objects, timers and loaders are dispatchers). */
	class CEUI_API FDispatcher : public FObject
	{
	public:
		explicit FDispatcher(EKind InKind = EKind::Dispatcher) : FObject(InKind) {}
		struct FListener { FValue Function; bool bCapture = false; int32 Priority = 0; };
		TCaseMap<TArray<FListener>> Listeners;
		virtual void MarkChildren(FVm& Vm) override;
	};

	/** An object of a native class with C++ state (geometry, text formats, timers...). */
	class CEUI_API FNativeObject : public FDispatcher
	{
	public:
		FNativeObject() : FDispatcher(EKind::Native) {}
		/** What its class keeps (opaque to the VM; owned), and which kind of state it is (its class's tag). */
		TSharedPtr<void> State;
		const void* StateTag = nullptr;
		/** Objects the state refers to (kept alive). */
		TArray<FValue> Refs;
		virtual void MarkChildren(FVm& Vm) override;
	};

	/** A script's error: its value, and where it was thrown (for logs). */
	struct FScriptError
	{
		FValue Value;
		FString Message;
		FString Stack;
	};

	/** What the VM tells its host. */
	struct FVmHost
	{
		TFunction<void(const FString&)> Trace;
		TFunction<void(const FString&)> Warn;
	};

	class CEUI_API FVm
	{
	public:
		FVm();
		~FVm();
		FVm(const FVm&) = delete;
		FVm& operator=(const FVm&) = delete;

		FVmHost Host;
		/** Who runs this VM (a movie player), for its natives. */
		void* Owner = nullptr;

		// ---------------------------------------------------------------- names
		int32 Atom(FStringView Text);
		const FString& AtomText(int32 Atom) const { return Atoms[Atom]; }
		int32 Namespace(ENs Kind, const FString& Uri);
		/** A namespace of its own (a private one). */
		int32 UniqueNamespace(ENs Kind, const FString& Uri);
		ENs NamespaceKind(int32 Ns) const { return NamespaceInfo[Ns].Kind; }
		const FString& NamespaceUri(int32 Ns) const { return NamespaceInfo[Ns].Uri; }
		int32 PublicNs = 0;
		int32 As3Ns = 0;

		// ---------------------------------------------------------------- loading and running
		/** Loads an ABC block (a DoABC tag's bytes); its scripts run when what they define is first used. */
		bool LoadAbc(TConstArrayView<uint8> Bytes, const FString& Source, FString& OutError);
		/** A class by its qualified name ("flash.display.MovieClip", "MyMenu", "pkg::Name"), initializing its script. */
		FClass* FindClass(const FString& QualifiedName);
		/** A global (class, function or variable) by qualified name. */
		bool FindGlobal(const FString& QualifiedName, FValue& Out);

		FValue Call(const FValue& Function, const FValue& This, TArrayView<const FValue> Args);
		FValue Construct(const FValue& Class, TArrayView<const FValue> Args);
		FObject* Construct(FClass* Class, TArrayView<const FValue> Args = {});

		// ---------------------------------------------------------------- properties (by public name)
		FValue Get(const FValue& Object, const FString& Name);
		void Set(const FValue& Object, const FString& Name, const FValue& Value);
		/** Calls a method by public name; returns undefined (no error) when it isn't there and bOptional. */
		FValue CallMethod(const FValue& Object, const FString& Name, TArrayView<const FValue> Args, bool bOptional = false);
		bool Has(const FValue& Object, const FString& Name);

		// ---------------------------------------------------------------- errors
		bool HasError() const { return bError; }
		/** Takes the pending error (clears it). */
		FScriptError TakeError();
		/** Logs and clears a pending error (what scripts do at the top of an event: the host carries on). */
		bool ReportError(const TCHAR* Context);
		/** (Debugging) the script functions running now, innermost first. */
		FString DescribeCallStack() const;
		void Throw(const FValue& Value);
		void ThrowError(const TCHAR* ClassName, const FString& Message, int32 Id = 0);

		// ---------------------------------------------------------------- conversions
		FString ToString(const FValue& V);
		double ToNumber(const FValue& V);
		int32 ToInt(const FValue& V);
		uint32 ToUInt(const FValue& V);
		static bool ToBoolean(const FValue& V);
		FValue ToPrimitive(const FValue& V, bool bPreferString = false);
		static FString NumberToString(double D, int32 Radix = 10);
		FString TypeOf(const FValue& V) const;
		bool StrictEquals(const FValue& A, const FValue& B) const;
		bool LooseEquals(const FValue& A, const FValue& B);
		bool IsType(const FValue& V, const FClass* Type);
		FValue Coerce(const FValue& V, ESlotType Type);
		FClass* ClassOf(const FValue& V);

		// ---------------------------------------------------------------- objects
		template <typename T = FObject, typename... A> T* New(FClass* Class, A&&... Args)
		{
			T* Obj = new T(Forward<A>(Args)...);
			Adopt(Obj, Class);
			return Obj;
		}
		/** Registers an object made with new (C++ subclasses) and gives it its class's slots. */
		void Adopt(FObject* Obj, FClass* Class);
		FObject* NewObject();
		FArray* NewArray(TArrayView<const FValue> Items = {});
		FFunction* NewNative(const FString& Name, FNative Native);
		/** A method bound to a receiver (what reading a method gives). */
		FFunction* Bind(FFunction* Method, const FValue& This);

		// ---------------------------------------------------------------- native classes
		/** Defines a class in a package ("" top level). Allocator: how instances are made (null: inherited). */
		FClass* DefineClass(const FString& Package, const FString& Name, FClass* Super, FAllocator Allocator = nullptr, bool bDynamic = false);
		void DefineMethod(FClass* Class, const FString& Name, FNative Native);
		void DefineGetter(FClass* Class, const FString& Name, FNative Native);
		void DefineSetter(FClass* Class, const FString& Name, FNative Native);
		void DefineProperty(FClass* Class, const FString& Name, FNative Getter, FNative Setter);
		/** A field (public instance slot) with a default and type; returns its slot index. */
		int32 DefineField(FClass* Class, const FString& Name, const FValue& Default, ESlotType Type = ESlotType::Any);
		void DefineStaticMethod(FClass* Class, const FString& Name, FNative Native);
		void DefineStaticConst(FClass* Class, const FString& Name, const FValue& Value);
		void DefineStaticProperty(FClass* Class, const FString& Name, FNative Getter, FNative Setter = nullptr);
		void SetConstructor(FClass* Class, FNative Native);
		/** A global function in a package ("" top level). */
		void DefineFunction(const FString& Package, const FString& Name, FNative Native);
		void DefineGlobal(const FString& Package, const FString& Name, const FValue& Value);
		/** A field's slot index in a class (INDEX_NONE when it has none by that name). */
		int32 FieldSlot(FClass* Class, const FString& Name);

		// Builtin classes.
		FClass* ObjectClass = nullptr;
		FClass* FunctionClass = nullptr;
		FClass* ClassClass = nullptr;
		FClass* ArrayClass = nullptr;
		FClass* StringClass = nullptr;
		FClass* NumberClass = nullptr;
		FClass* IntClass = nullptr;
		FClass* UIntClass = nullptr;
		FClass* BooleanClass = nullptr;
		FClass* ErrorClass = nullptr;
		FClass* NamespaceClass = nullptr;
		FClass* VectorClass = nullptr;
		FClass* VectorObjectClass = nullptr;
		FClass* DictionaryClass = nullptr;
		FClass* DateClass = nullptr;
		FClass* RegExpClass = nullptr;
		FClass* EventDispatcherClass = nullptr;
		/** Vector.<T> for an element class. */
		FClass* VectorFor(FClass* Element);

		// ---------------------------------------------------------------- collection
		/** Kept alive by the host (removed with Unroot). */
		void Root(FObject* Obj) { if (Obj) ++Rooted.FindOrAdd(Obj); }
		void Unroot(FObject* Obj);
		void Mark(FObject* Obj);
		void Mark(const FValue& V) { if (V.Type == EType::Object) Mark(V.O); }
		/** Frees what nothing reaches (only between script runs). Extra marking from the host first. */
		void Collect(TFunction<void(FVm&)> MarkHost = nullptr);
		int32 NumObjects() const { return Objects.Num(); }
		int32 AllocatedSinceCollect() const { return Allocated; }
		bool IsRunning() const { return Depth > 0; }

		/** Milliseconds since the VM started (getTimer). */
		int32 GetTimer() const;

		/** Per-kind extensions (flash.* packages register theirs here: 0 display). */
		TMap<int32, TSharedPtr<void>> Extensions;

		// Implementation (the interpreter and builtins).
		struct FImpl;
		FImpl& Impl() { return *ImplPtr; }

	private:
		friend struct FImpl;
		friend struct FTraits;
		struct FNsInfo { ENs Kind; FString Uri; };
		TArray<FString> Atoms;
		TCaseMap<int32> AtomIndex;
		TArray<FNsInfo> NamespaceInfo;
		TCaseMap<int32> NamespaceIndex;
		TArray<FObject*> Objects;
		TMap<FObject*, int32> Rooted;
		int32 Allocated = 0;
		bool bError = false;
		FScriptError Error;
		int32 Depth = 0;
		double StartTime = 0.0;
		TUniquePtr<FImpl> ImplPtr;
	};
}
