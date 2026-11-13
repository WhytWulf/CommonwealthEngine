// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

/**
 * Compiled Papyrus scripts (.pex), Fallout 4 flavour: little-endian, magic 0xFA57C0DE, version 3.9, game 2.
 * Layout from public descriptions of the format (Champollion's reader) and checked against every vanilla script.
 * Identifiers are FNames (Papyrus names are case-insensitive, as FName comparison is); string literals keep their case.
 */
namespace CEScript
{
	enum class EPexValueType : uint8 { None = 0, Identifier = 1, String = 2, Int = 3, Float = 4, Bool = 5 };

	/** An instruction argument or a default value. */
	struct CESCRIPT_API FPexValue
	{
		EPexValueType Type = EPexValueType::None;
		/** Identifier or string: the string table index. */
		uint16 StringIndex = 0;
		int32 Int = 0;
		float Float = 0.f;
		bool Bool = false;
	};

	enum class EPexOp : uint8
	{
		Nop, IAdd, FAdd, ISub, FSub, IMul, FMul, IDiv, FDiv, IMod, Not, INeg, FNeg, Assign, Cast,
		CmpEq, CmpLt, CmpLte, CmpGt, CmpGte, Jmp, JmpT, JmpF, CallMethod, CallParent, CallStatic, Return, StrCat,
		PropGet, PropSet, ArrayCreate, ArrayLength, ArrayGetElement, ArraySetElement, ArrayFindElement, ArrayRFindElement,
		Is, StructCreate, StructGet, StructSet, ArrayFindStruct, ArrayRFindStruct, ArrayAdd, ArrayInsert, ArrayRemoveLast,
		ArrayRemove, ArrayClear,
		Num
	};
	/** Fixed argument count of an opcode; calls add a count and that many arguments after. */
	CESCRIPT_API int32 PexOpArgs(EPexOp Op);
	CESCRIPT_API bool PexOpHasVarArgs(EPexOp Op);
	CESCRIPT_API const TCHAR* PexOpName(EPexOp Op);

	struct FPexInstruction
	{
		EPexOp Op = EPexOp::Nop;
		/** Fixed arguments, then (calls) the call's arguments from FirstVarArg. */
		TArray<FPexValue> Args;
		uint8 FirstVarArg = 0;
	};

	struct FPexTypedName
	{
		FName Name;
		FName Type;
	};

	struct CESCRIPT_API FPexFunction
	{
		enum EFlags : uint8 { Global = 0x1, Native = 0x2 };
		FName Name;
		FName ReturnType;
		uint32 UserFlags = 0;
		uint8 Flags = 0;
		TArray<FPexTypedName> Params;
		TArray<FPexTypedName> Locals;
		TArray<FPexInstruction> Code;
		/** Source line per instruction (debug info), when the file has it. */
		TArray<uint16> Lines;
		bool IsGlobal() const { return (Flags & Global) != 0; }
		bool IsNative() const { return (Flags & Native) != 0; }
	};

	struct FPexVariable
	{
		FName Name;
		FName Type;
		uint32 UserFlags = 0;
		FPexValue Default;
		bool bConst = false;
	};

	struct FPexProperty
	{
		enum EFlags : uint8 { Read = 0x1, Write = 0x2, Auto = 0x4 };
		FName Name;
		FName Type;
		uint32 UserFlags = 0;
		uint8 Flags = 0;
		/** Auto properties: the variable holding the value. */
		FName AutoVar;
		TOptional<FPexFunction> Getter;
		TOptional<FPexFunction> Setter;
	};

	struct FPexStruct
	{
		FName Name;
		TArray<FPexVariable> Members;
	};

	struct FPexState
	{
		/** None (the empty state) holds the functions every state has unless a state overrides them. */
		FName Name;
		TArray<FPexFunction> Functions;
	};

	struct FPexObject
	{
		FName Name;
		FName Parent;
		bool bConst = false;
		uint32 UserFlags = 0;
		FName AutoState;
		TArray<FPexStruct> Structs;
		TArray<FPexVariable> Variables;
		TArray<FPexProperty> Properties;
		TArray<FPexState> States;
	};

	struct CESCRIPT_API FPexFile
	{
		uint8 MajorVersion = 0;
		uint8 MinorVersion = 0;
		uint16 GameId = 0;
		FString SourceFile;
		TArray<FString> Strings;
		/** The string table as names (identifiers). */
		TArray<FName> Names;
		/** user flag name -> bit index */
		TMap<FName, uint8> UserFlags;
		TArray<FPexObject> Objects;

		FName Name(const FPexValue& V) const { return Names.IsValidIndex(V.StringIndex) ? Names[V.StringIndex] : NAME_None; }
		const FString& String(const FPexValue& V) const;
	};

	/** Parses a whole file; false (with a reason) if it's malformed or not a Fallout 4 script. */
	CESCRIPT_API bool ParsePex(TConstArrayView<uint8> Data, FPexFile& Out, FString& OutError);
}
