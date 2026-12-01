// SPDX-License-Identifier: MIT
#pragma once

#include "CEUI/As3.h"
#include "CEUI/SwfMovie.h"

/** The VM's insides: ABC files as loaded (AVM2 Overview, chapter 4) and what the interpreter and builtins share. */
namespace CEUI::As3
{
	/** A multiname resolved against the VM: namespaces as VM namespace ids, names as atoms. */
	struct FAbcMultiname
	{
		enum EKind : uint8 { QName, RTQName, RTQNameL, Multiname, MultinameL, TypeName };
		EKind Kind = QName;
		bool bAttribute = false;
		int32 Name = INDEX_NONE;           // atom; INDEX_NONE when given at run time (or "*")
		TArray<int32, TInlineAllocator<2>> NsSet; // one entry for a QName
		int32 TypeBase = 0;                // TypeName: the generic (multiname index)
		TArray<int32> TypeParams;          // TypeName: parameters (multiname indices)
		bool NeedsRuntimeName() const { return Kind == RTQNameL || Kind == MultinameL; }
		bool NeedsRuntimeNs() const { return Kind == RTQName || Kind == RTQNameL; }
	};

	struct FAbcTrait
	{
		enum EKind : uint8 { Slot = 0, Method = 1, Getter = 2, Setter = 3, Class = 4, Function = 5, Const = 6 };
		int32 Name = 0;      // multiname index (a QName)
		EKind Kind = Slot;
		uint8 Attributes = 0; // 1 final, 2 override, 4 metadata
		int32 SlotId = 0;
		int32 TypeName = 0;
		int32 ValueIndex = 0;
		uint8 ValueKind = 0;
		int32 ClassIndex = 0;
		int32 MethodIndex = 0;
	};

	struct FAbcMethod
	{
		enum EFlags : uint8 { NeedArguments = 0x01, NeedActivation = 0x02, NeedRest = 0x04, HasOptional = 0x08, SetDxns = 0x40, HasParamNames = 0x80 };
		TArray<int32> ParamTypes;  // multiname indices (0 = any)
		int32 ReturnType = 0;
		FString Name;
		uint8 Flags = 0;
		struct FDefault { int32 Index = 0; uint8 Kind = 0; };
		TArray<FDefault> Optional;
		int32 Body = INDEX_NONE;
	};

	struct FAbcException
	{
		int32 From = 0, To = 0, Target = 0;
		int32 Type = 0;    // multiname (0: any)
		int32 VarName = 0;
	};

	struct FAbcBody
	{
		int32 Method = 0;
		int32 MaxStack = 0, LocalCount = 0, InitScopeDepth = 0, MaxScopeDepth = 0;
		TArray<uint8> Code;
		TArray<FAbcException> Exceptions;
		TArray<FAbcTrait> Traits; // an activation's
		FTraits* ActivationTraits = nullptr;
	};

	struct FAbcInstance
	{
		int32 Name = 0, Super = 0;
		uint8 Flags = 0; // 1 sealed, 2 final, 4 interface, 8 protected ns
		int32 ProtectedNs = INDEX_NONE; // VM namespace
		TArray<int32> Interfaces;       // multinames
		int32 Init = 0;
		TArray<FAbcTrait> Traits;
	};

	struct FAbcClassInfo
	{
		int32 Init = 0;
		TArray<FAbcTrait> Traits;
	};

	struct FAbcScript
	{
		int32 Init = 0;
		TArray<FAbcTrait> Traits;
		FObject* Global = nullptr;
		enum EState : uint8 { NotRun, Running, Done } State = NotRun;
	};

	struct FAbcFile
	{
		FString Source;
		TArray<int32> Ints;
		TArray<uint32> UInts;
		TArray<double> Doubles;
		TArray<FString> Strings;
		TArray<int32> StringAtoms;     // atom of each string (lazily -1)
		TArray<int32> Namespaces;      // VM namespace ids (0: any)
		TArray<TArray<int32>> NsSets;
		TArray<FAbcMultiname> Multinames;
		TArray<FAbcMethod> Methods;
		TArray<FAbcInstance> Instances;
		TArray<FAbcClassInfo> Classes;
		TArray<FAbcScript> Scripts;
		TArray<FAbcBody> Bodies;
		TArray<FClass*> ClassObjects; // made by newclass
	};

	/** Reads an ABC block, resolving its names against the VM. */
	bool ParseAbc(FVm& Vm, TConstArrayView<uint8> Bytes, FAbcFile& Out, FString& OutError);

	/** A name as looked up at run time. */
	struct FRuntimeName
	{
		int32 Name = INDEX_NONE;                 // atom (INDEX_NONE: use Key)
		TArray<int32, TInlineAllocator<2>> NsSet;
		bool bAttribute = false;
		/** A run-time name's value (array indices, dictionary keys). */
		FValue Key;
		bool bHasKey = false;
		/** An array index when the key is one. */
		bool IsIndex(uint32& Out) const;
	};

	/** A Dictionary: keys by identity (objects) or value. */
	class FDictionary : public FObject
	{
	public:
		FDictionary() : FObject(EKind::Dictionary) {}
		TArray<TPair<FValue, FValue>> Entries; // removed ones have an undefined key and bRemoved
		TArray<bool> Removed;
		TMap<FString, int32> ByString;   // primitives by "type:text" (case-sensitive text inside)
		TMap<FObject*, int32> ByObject;
		bool bWeakKeys = false;
		static FString PrimitiveKey(FVm& Vm, const FValue& Key);
		FValue* Find(FVm& Vm, const FValue& Key);
		void Set(FVm& Vm, const FValue& Key, const FValue& Value);
		bool Remove(FVm& Vm, const FValue& Key);
		virtual void MarkChildren(FVm& Vm) override;
	};

	/** Activations and catch scopes: objects with their own traits. */
	class FActivation : public FObject
	{
	public:
		FActivation() : FObject(EKind::Activation) {}
	};

	/** An E4X node (As3Xml.cpp): elements, text, attributes, comments, processing instructions. */
	struct FXmlNode
	{
		enum class EKind : uint8 { Element, Text, Attribute, Comment, Instruction };
		EKind Kind = EKind::Element;
		FString Name, Uri, Value;
		TArray<TSharedPtr<FXmlNode>> Attributes, Children;
		TWeakPtr<FXmlNode> Parent;
	};
	using FXmlRef = TSharedPtr<FXmlNode>;

	/** An XML object: one node. */
	class FXml : public FObject
	{
	public:
		FXml() : FObject(EKind::Xml) {}
		FXmlRef Node;
	};

	/** An XMLList: nodes, and where a missing one would go when assigned (x.missing = v). */
	class FXmlList : public FObject
	{
	public:
		FXmlList() : FObject(EKind::XmlList) {}
		TArray<FXmlRef> Items;
		TWeakPtr<FXmlNode> TargetParent;
		FString TargetName;
		bool bTargetAttribute = false;
	};

	/** E4X behind property access (As3Xml.cpp). */
	namespace Xml
	{
		inline bool Is(const FObject* O) { return O && (O->Kind == EKind::Xml || O->Kind == EKind::XmlList); }
		bool HasChild(FVm& Vm, FObject* Obj, const FRuntimeName& Name);
		FValue Get(FVm& Vm, FObject* Obj, const FRuntimeName& Name);
		void Set(FVm& Vm, FObject* Obj, const FRuntimeName& Name, const FValue& Value);
		bool Has(FVm& Vm, FObject* Obj, const FRuntimeName& Name);
		bool Delete(FVm& Vm, FObject* Obj, const FRuntimeName& Name);
		FValue Descendants(FVm& Vm, FObject* Obj, const FRuntimeName& Name);
		FString ToString(FVm& Vm, FObject* Obj);
		FString ToXmlString(FVm& Vm, FObject* Obj);
		FString Escape(const FString& Text, bool bAttribute);
		bool SameNode(FObject* A, FObject* B);
		bool Equals(FVm& Vm, FObject* A, FObject* B);
		int32 Count(FObject* Obj);
		FValue ItemAt(FVm& Vm, FObject* Obj, int32 Index);
		void Define(FVm& Vm);
	}

	struct FVm::FImpl
	{
		FVm& Vm;
		explicit FImpl(FVm& InVm) : Vm(InVm) {}
		~FImpl();

		TArray<TUniquePtr<FAbcFile>> Files;
		TArray<TUniquePtr<FTraits>> AllTraits;
		FTraits* NewTraits(FTraits* Base = nullptr);

		/** Where each global name is defined: a script's global object (initialized on first use) or a builtin. */
		struct FGlobalRef { int32 Ns = 0; FAbcFile* File = nullptr; int32 Script = INDEX_NONE; };
		TMap<int32, TArray<FGlobalRef, TInlineAllocator<1>>> GlobalNames;
		/** The builtins' global object (classes and functions defined natively). */
		FObject* BuiltinGlobal = nullptr;
		/** Each script's global object, to look names up in (and the builtins'). */
		FObject* FindGlobalObject(int32 Name, TConstArrayView<int32> NsSet, bool bInit = true);
		bool EnsureScript(FAbcFile& File, int32 Script);

		TMap<FClass*, FClass*> Vectors;

		// Interpreter.
		FValue Invoke(FFunction* Function, const FValue& This, TArrayView<const FValue> Args, FClass* NewTarget = nullptr);
		FValue Interpret(FFunction* Function, const FValue& This, TArrayView<const FValue> Args);
		FClass* NewClass(FAbcFile& File, int32 Index, FClass* Base, const TArray<FValue>& Scope);
		void ApplyTraits(FAbcFile& File, const TArray<FAbcTrait>& Traits, FTraits& Into, const TArray<FValue>& Scope, FClass* Declaring, bool bStatic, FObject* SlotsOf);
		FValue DefaultValue(FAbcFile& File, uint8 Kind, int32 Index);
		ESlotType TypeOfName(FAbcFile& File, int32 Multiname);
		FClass* ResolveType(FAbcFile& File, int32 Multiname);
		FRuntimeName StaticName(FAbcFile& File, int32 Multiname);

		// Properties.
		FValue GetProperty(const FValue& Object, const FRuntimeName& Name);
		void SetProperty(const FValue& Object, const FRuntimeName& Name, const FValue& Value, bool bInit = false);
		bool HasProperty(const FValue& Object, const FRuntimeName& Name);
		bool DeleteProperty(const FValue& Object, const FRuntimeName& Name);
		FValue CallProperty(const FValue& Object, const FRuntimeName& Name, TArrayView<const FValue> Args, bool bLex = false);
		FValue ConstructProperty(const FValue& Object, const FRuntimeName& Name, TArrayView<const FValue> Args);
		FValue CallValue(const FValue& Fn, const FValue& This, TArrayView<const FValue> Args, const FRuntimeName& Name);
		/** Names not found on an object (the display list answers a child's instance name). */
		TFunction<bool(FVm& Vm, FObject* Object, int32 Name, FValue& Out)> MissingProperty;
		/** The traits a value's properties are looked up in (its class's instance traits for primitives). */
		FTraits* TraitsOf(const FValue& Object, FObject*& OutObject);
		const FBinding* FindBinding(FTraits* Traits, const FRuntimeName& Name);
		FValue ReadBinding(const FValue& Object, FObject* Holder, const FBinding& Binding);
		bool WriteBinding(const FValue& Object, FObject* Holder, const FBinding& Binding, const FValue& Value, bool bInit);
		int32 NameAtom(const FRuntimeName& Name);

		// Enumeration (for..in, for each).
		int32 NextIndex(const FValue& Object, int32 Index);
		FValue NameAt(const FValue& Object, int32 Index);
		FValue ValueAt(const FValue& Object, int32 Index);

		// Builtins (As3Builtins.cpp).
		void DefineBuiltins();
		FValue ArrayJoin(FArray* Array, const FString& Separator);
		FObject* NewError(const TCHAR* ClassName, const FString& Message, int32 Id = 0);

		/** The call stack (for error stacks and logs). */
		TArray<FFunction*> CallStack;
		int64 Instructions = 0;
		int64 InstructionBudget = 0;
	};

	/** The display list and flash.* packages (As3Flash.cpp). */
	CEUI_API void DefineFlashClasses(FVm& Vm);
}
