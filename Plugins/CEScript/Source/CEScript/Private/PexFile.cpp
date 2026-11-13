// SPDX-License-Identifier: MIT
#include "CEScript/PexFile.h"

namespace CEScript
{
	namespace
	{
		struct FOpInfo
		{
			const TCHAR* Name;
			uint8 Args;
			bool bVarArgs;
		};
		const FOpInfo Ops[] = {
			{ TEXT("nop"), 0, false }, { TEXT("iadd"), 3, false }, { TEXT("fadd"), 3, false }, { TEXT("isub"), 3, false },
			{ TEXT("fsub"), 3, false }, { TEXT("imul"), 3, false }, { TEXT("fmul"), 3, false }, { TEXT("idiv"), 3, false },
			{ TEXT("fdiv"), 3, false }, { TEXT("imod"), 3, false }, { TEXT("not"), 2, false }, { TEXT("ineg"), 2, false },
			{ TEXT("fneg"), 2, false }, { TEXT("assign"), 2, false }, { TEXT("cast"), 2, false }, { TEXT("cmp_eq"), 3, false },
			{ TEXT("cmp_lt"), 3, false }, { TEXT("cmp_lte"), 3, false }, { TEXT("cmp_gt"), 3, false }, { TEXT("cmp_gte"), 3, false },
			{ TEXT("jmp"), 1, false }, { TEXT("jmpt"), 2, false }, { TEXT("jmpf"), 2, false }, { TEXT("callmethod"), 3, true },
			{ TEXT("callparent"), 2, true }, { TEXT("callstatic"), 3, true }, { TEXT("return"), 1, false }, { TEXT("strcat"), 3, false },
			{ TEXT("propget"), 3, false }, { TEXT("propset"), 3, false }, { TEXT("array_create"), 2, false }, { TEXT("array_length"), 2, false },
			{ TEXT("array_getelement"), 3, false }, { TEXT("array_setelement"), 3, false }, { TEXT("array_findelement"), 4, false },
			{ TEXT("array_rfindelement"), 4, false }, { TEXT("is"), 3, false }, { TEXT("struct_create"), 1, false },
			{ TEXT("struct_get"), 3, false }, { TEXT("struct_set"), 3, false }, { TEXT("array_findstruct"), 5, false },
			{ TEXT("array_rfindstruct"), 5, false }, { TEXT("array_add"), 3, false }, { TEXT("array_insert"), 3, false },
			{ TEXT("array_removelast"), 1, false }, { TEXT("array_remove"), 3, false }, { TEXT("array_clear"), 1, false },
		};
		static_assert(UE_ARRAY_COUNT(Ops) == int32(EPexOp::Num));

		struct FReader
		{
			TConstArrayView<uint8> Data;
			int64 Pos = 0;
			bool bFailed = false;
			FString Error;
			const FPexFile* File = nullptr;

			bool Need(int64 N)
			{
				if (bFailed || Pos + N > Data.Num())
				{
					if (!bFailed) Error = FString::Printf(TEXT("truncated at byte %lld"), Pos);
					bFailed = true;
					return false;
				}
				return true;
			}
			template <typename T> T Read()
			{
				T V{};
				if (Need(sizeof(T)))
				{
					FMemory::Memcpy(&V, Data.GetData() + Pos, sizeof(T));
					Pos += sizeof(T);
				}
				return V;
			}
			uint8 U8() { return Read<uint8>(); }
			uint16 U16() { return Read<uint16>(); }
			uint32 U32() { return Read<uint32>(); }
			FString Str()
			{
				const uint16 Len = U16();
				if (!Need(Len)) return FString();
				// Windows-1252 in practice; Latin-1 is close enough for names and paths.
				FString S;
				S.GetCharArray().SetNumUninitialized(Len + 1);
				for (int32 i = 0; i < Len; ++i) S.GetCharArray()[i] = TCHAR(Data[Pos + i]);
				S.GetCharArray()[Len] = 0;
				Pos += Len;
				return S;
			}
			uint16 Index()
			{
				const uint16 I = U16();
				if (!bFailed && File && !File->Strings.IsValidIndex(I))
				{
					Fail(FString::Printf(TEXT("string index %d out of range at byte %lld"), I, Pos - 2));
				}
				return I;
			}
			FName Name() { const uint16 I = Index(); return bFailed ? NAME_None : File->Names[I]; }
			void Fail(const FString& Why) { if (!bFailed) { Error = Why; bFailed = true; } }

			FPexValue Value()
			{
				FPexValue V;
				const uint8 Tag = U8();
				switch (Tag)
				{
				case 0: break;
				case 1: V.Type = EPexValueType::Identifier; V.StringIndex = Index(); break;
				case 2: V.Type = EPexValueType::String; V.StringIndex = Index(); break;
				case 3: V.Type = EPexValueType::Int; V.Int = Read<int32>(); break;
				case 4: V.Type = EPexValueType::Float; V.Float = Read<float>(); break;
				case 5: V.Type = EPexValueType::Bool; V.Bool = U8() != 0; break;
				default: Fail(FString::Printf(TEXT("bad value type %d at byte %lld"), Tag, Pos - 1));
				}
				return V;
			}
			void TypedNames(TArray<FPexTypedName>& Out)
			{
				const uint16 N = U16();
				for (uint16 i = 0; i < N && !bFailed; ++i)
				{
					FPexTypedName& T = Out.AddDefaulted_GetRef();
					T.Name = Name();
					T.Type = Name();
				}
			}
			void Function(FPexFunction& F)
			{
				F.ReturnType = Name();
				Index(); // doc string
				F.UserFlags = U32();
				F.Flags = U8();
				TypedNames(F.Params);
				TypedNames(F.Locals);
				const uint16 N = U16();
				F.Code.Reserve(N);
				for (uint16 i = 0; i < N && !bFailed; ++i)
				{
					FPexInstruction& I = F.Code.AddDefaulted_GetRef();
					const uint8 Op = U8();
					if (Op >= uint8(EPexOp::Num))
					{
						Fail(FString::Printf(TEXT("bad opcode %d at byte %lld"), Op, Pos - 1));
						return;
					}
					I.Op = EPexOp(Op);
					const FOpInfo& Info = Ops[Op];
					for (int32 a = 0; a < Info.Args; ++a) I.Args.Add(Value());
					I.FirstVarArg = Info.Args;
					if (Info.bVarArgs)
					{
						const FPexValue Count = Value();
						if (Count.Type != EPexValueType::Int || Count.Int < 0 || Count.Int > 255)
						{
							Fail(FString::Printf(TEXT("bad argument count at byte %lld"), Pos));
							return;
						}
						for (int32 a = 0; a < Count.Int; ++a) I.Args.Add(Value());
					}
				}
			}
			void Variable(FPexVariable& V, bool bStructMember)
			{
				V.Name = Name();
				V.Type = Name();
				V.UserFlags = U32();
				V.Default = Value();
				V.bConst = U8() != 0;
				if (bStructMember) Index(); // doc string
			}
		};
	}

	int32 PexOpArgs(EPexOp Op) { return Op < EPexOp::Num ? Ops[int32(Op)].Args : 0; }
	bool PexOpHasVarArgs(EPexOp Op) { return Op < EPexOp::Num && Ops[int32(Op)].bVarArgs; }
	const TCHAR* PexOpName(EPexOp Op) { return Op < EPexOp::Num ? Ops[int32(Op)].Name : TEXT("?"); }

	const FString& FPexFile::String(const FPexValue& V) const
	{
		static const FString Empty;
		return Strings.IsValidIndex(V.StringIndex) ? Strings[V.StringIndex] : Empty;
	}

	bool ParsePex(TConstArrayView<uint8> Data, FPexFile& Out, FString& OutError)
	{
		Out = FPexFile();
		FReader R{ Data };
		R.File = &Out;
		const uint32 Magic = R.U32();
		if (R.bFailed || Magic != 0xFA57C0DE)
		{
			OutError = Magic == 0xDEC057FA ? TEXT("big-endian (Skyrim) script, not Fallout 4") : TEXT("not a compiled Papyrus script");
			return false;
		}
		Out.MajorVersion = R.U8();
		Out.MinorVersion = R.U8();
		Out.GameId = R.U16();
		R.Read<uint64>(); // compile time
		Out.SourceFile = R.Str();
		R.Str(); // user
		R.Str(); // machine
		if (Out.GameId != 2)
		{
			OutError = FString::Printf(TEXT("game id %d is not Fallout 4 (2)"), Out.GameId);
			return false;
		}
		const uint16 NumStrings = R.U16();
		Out.Strings.Reserve(NumStrings);
		for (uint16 i = 0; i < NumStrings && !R.bFailed; ++i) Out.Strings.Add(R.Str());
		Out.Names.Reserve(Out.Strings.Num());
		// Long strings are doc comments or text, never identifiers (FName has a length limit).
		for (const FString& S : Out.Strings) Out.Names.Add(S.Len() < NAME_SIZE ? FName(*S) : NAME_None);

		// Debug info: line numbers per function (kept), property groups and struct orders (editor-only, skipped).
		struct FDebugLines { FName Object, State, Function; uint8 Kind; TArray<uint16> Lines; };
		TArray<FDebugLines> Debug;
		if (R.U8())
		{
			R.Read<uint64>();
			const uint16 NumFunctions = R.U16();
			for (uint16 i = 0; i < NumFunctions && !R.bFailed; ++i)
			{
				FDebugLines& D = Debug.AddDefaulted_GetRef();
				D.Object = R.Name(); D.State = R.Name(); D.Function = R.Name(); D.Kind = R.U8();
				const uint16 N = R.U16();
				for (uint16 l = 0; l < N && !R.bFailed; ++l) D.Lines.Add(R.U16());
			}
			const uint16 NumGroups = R.U16();
			for (uint16 i = 0; i < NumGroups && !R.bFailed; ++i)
			{
				R.Index(); R.Index(); R.Index(); R.U32();
				const uint16 N = R.U16();
				for (uint16 n = 0; n < N && !R.bFailed; ++n) R.Index();
			}
			const uint16 NumOrders = R.U16();
			for (uint16 i = 0; i < NumOrders && !R.bFailed; ++i)
			{
				R.Index(); R.Index();
				const uint16 N = R.U16();
				for (uint16 n = 0; n < N && !R.bFailed; ++n) R.Index();
			}
		}
		const uint16 NumUserFlags = R.U16();
		for (uint16 i = 0; i < NumUserFlags && !R.bFailed; ++i)
		{
			const FName Flag = R.Name();
			Out.UserFlags.Add(Flag, R.U8());
		}
		const uint16 NumObjects = R.U16();
		for (uint16 o = 0; o < NumObjects && !R.bFailed; ++o)
		{
			FPexObject& Obj = Out.Objects.AddDefaulted_GetRef();
			Obj.Name = R.Name();
			R.U32(); // size
			Obj.Parent = R.Name();
			R.Index(); // doc
			Obj.bConst = R.U8() != 0;
			Obj.UserFlags = R.U32();
			Obj.AutoState = R.Name();
			const uint16 NumStructs = R.U16();
			for (uint16 i = 0; i < NumStructs && !R.bFailed; ++i)
			{
				FPexStruct& S = Obj.Structs.AddDefaulted_GetRef();
				S.Name = R.Name();
				const uint16 N = R.U16();
				for (uint16 m = 0; m < N && !R.bFailed; ++m) R.Variable(S.Members.AddDefaulted_GetRef(), true);
			}
			const uint16 NumVariables = R.U16();
			for (uint16 i = 0; i < NumVariables && !R.bFailed; ++i) R.Variable(Obj.Variables.AddDefaulted_GetRef(), false);
			const uint16 NumProperties = R.U16();
			for (uint16 i = 0; i < NumProperties && !R.bFailed; ++i)
			{
				FPexProperty& P = Obj.Properties.AddDefaulted_GetRef();
				P.Name = R.Name();
				P.Type = R.Name();
				R.Index(); // doc
				P.UserFlags = R.U32();
				P.Flags = R.U8();
				if (P.Flags & FPexProperty::Auto)
				{
					P.AutoVar = R.Name();
				}
				else
				{
					if (P.Flags & FPexProperty::Read) { P.Getter.Emplace(); P.Getter->Name = P.Name; R.Function(*P.Getter); }
					if (P.Flags & FPexProperty::Write) { P.Setter.Emplace(); P.Setter->Name = P.Name; R.Function(*P.Setter); }
				}
			}
			const uint16 NumStates = R.U16();
			for (uint16 i = 0; i < NumStates && !R.bFailed; ++i)
			{
				FPexState& S = Obj.States.AddDefaulted_GetRef();
				S.Name = R.Name();
				const uint16 N = R.U16();
				for (uint16 f = 0; f < N && !R.bFailed; ++f)
				{
					FPexFunction& F = S.Functions.AddDefaulted_GetRef();
					F.Name = R.Name();
					R.Function(F);
				}
			}
		}
		if (!R.bFailed && R.Pos != Data.Num())
		{
			R.Fail(FString::Printf(TEXT("%lld bytes left over"), Data.Num() - R.Pos));
		}
		if (R.bFailed)
		{
			OutError = R.Error;
			return false;
		}
		// Line numbers onto their functions (kind 0 = normal function; property getters/setters are kinds 1/2).
		for (FDebugLines& D : Debug)
		{
			for (FPexObject& Obj : Out.Objects)
			{
				if (Obj.Name != D.Object) continue;
				if (D.Kind == 0)
				{
					for (FPexState& S : Obj.States)
					{
						if (S.Name != D.State) continue;
						for (FPexFunction& F : S.Functions)
						{
							if (F.Name == D.Function && F.Lines.IsEmpty() && D.Lines.Num() == F.Code.Num()) F.Lines = MoveTemp(D.Lines);
						}
					}
				}
			}
		}
		return true;
	}
}
