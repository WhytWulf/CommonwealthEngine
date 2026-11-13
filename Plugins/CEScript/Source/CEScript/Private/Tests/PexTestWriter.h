// SPDX-License-Identifier: MIT
#pragma once

#include "CEScript/PexFile.h"

/** Builds compiled scripts in memory for tests: an FPexFile assembled by hand, written out as a .pex file. */
namespace CEScript::Test
{
	struct FPexBuilder
	{
		FPexFile File;
		TMap<FString, uint16> Index;

		FPexBuilder() { File.MajorVersion = 3; File.MinorVersion = 9; File.GameId = 2; Str(TEXT("")); }

		uint16 Str(const FString& S)
		{
			if (const uint16* Found = Index.Find(S)) return *Found;
			const uint16 I = uint16(File.Strings.Add(S));
			File.Names.Add(FName(*S));
			Index.Add(S, I);
			return I;
		}
		FPexValue Id(const FString& Name) { FPexValue V; V.Type = EPexValueType::Identifier; V.StringIndex = Str(Name); return V; }
		FPexValue S(const FString& Text) { FPexValue V; V.Type = EPexValueType::String; V.StringIndex = Str(Text); return V; }
		static FPexValue I(int32 X) { FPexValue V; V.Type = EPexValueType::Int; V.Int = X; return V; }
		static FPexValue F(float X) { FPexValue V; V.Type = EPexValueType::Float; V.Float = X; return V; }
		static FPexValue B(bool X) { FPexValue V; V.Type = EPexValueType::Bool; V.Bool = X; return V; }
		static FPexValue None() { return FPexValue(); }

		FPexObject& Object(const FString& Name, const FString& Parent = FString(), const FString& AutoState = FString())
		{
			Str(Name); Str(Parent); Str(AutoState);
			FPexObject& O = File.Objects.AddDefaulted_GetRef();
			O.Name = FName(*Name);
			O.Parent = Parent.IsEmpty() ? NAME_None : FName(*Parent);
			O.AutoState = AutoState.IsEmpty() ? NAME_None : FName(*AutoState);
			return O;
		}
		FPexState& State(FPexObject& O, const FString& Name)
		{
			Str(Name);
			const FName N = Name.IsEmpty() ? NAME_None : FName(*Name);
			for (FPexState& S : O.States) if (S.Name == N) return S;
			FPexState& S = O.States.AddDefaulted_GetRef();
			S.Name = N;
			return S;
		}
		FPexFunction& Function(FPexState& State, const FString& Name, const FString& Return = TEXT("None"), uint8 Flags = 0)
		{
			FPexFunction& F = State.Functions.AddDefaulted_GetRef();
			F.Name = FName(*Name); Str(Name);
			F.ReturnType = FName(*Return); Str(Return);
			F.Flags = Flags;
			return F;
		}
		void Param(FPexFunction& F, const FString& Name, const FString& Type) { Str(Name); Str(Type); F.Params.Add({ FName(*Name), FName(*Type) }); }
		void Local(FPexFunction& F, const FString& Name, const FString& Type) { Str(Name); Str(Type); F.Locals.Add({ FName(*Name), FName(*Type) }); }
		void Variable(FPexObject& O, const FString& Name, const FString& Type, FPexValue Default = FPexValue())
		{
			Str(Name); Str(Type);
			FPexVariable& V = O.Variables.AddDefaulted_GetRef();
			V.Name = FName(*Name); V.Type = FName(*Type); V.Default = Default;
		}
		void AutoProperty(FPexObject& O, const FString& Name, const FString& Type, const FString& Var)
		{
			Str(Name); Str(Type); Str(Var);
			FPexProperty& P = O.Properties.AddDefaulted_GetRef();
			P.Name = FName(*Name); P.Type = FName(*Type); P.Flags = FPexProperty::Read | FPexProperty::Write | FPexProperty::Auto; P.AutoVar = FName(*Var);
		}
		/** One instruction: fixed arguments, then (calls) the call's arguments. */
		static void Op(FPexFunction& F, EPexOp Op, TArray<FPexValue> Args, TArray<FPexValue> CallArgs = {})
		{
			FPexInstruction& I = F.Code.AddDefaulted_GetRef();
			I.Op = Op;
			I.Args = MoveTemp(Args);
			I.FirstVarArg = uint8(I.Args.Num());
			I.Args.Append(CallArgs);
		}

		TArray64<uint8> Write() const
		{
			TArray64<uint8> Out;
			auto Raw = [&](const void* P, int32 N) { Out.Append(static_cast<const uint8*>(P), N); };
			auto U8 = [&](uint8 V) { Raw(&V, 1); };
			auto U16 = [&](uint16 V) { Raw(&V, 2); };
			auto U32 = [&](uint32 V) { Raw(&V, 4); };
			auto Str = [&](const FString& S) { U16(uint16(S.Len())); for (TCHAR C : S) U8(uint8(C)); };
			auto Name = [&](FName N) { const FString S = N.IsNone() ? FString() : N.ToString(); U16(Index.FindChecked(S)); };
			auto Value = [&](const FPexValue& V)
			{
				U8(uint8(V.Type));
				switch (V.Type)
				{
				case EPexValueType::Identifier: case EPexValueType::String: U16(V.StringIndex); break;
				case EPexValueType::Int: U32(uint32(V.Int)); break;
				case EPexValueType::Float: Raw(&V.Float, 4); break;
				case EPexValueType::Bool: U8(V.Bool ? 1 : 0); break;
				default: break;
				}
			};
			auto Function = [&](const FPexFunction& F)
			{
				Name(F.ReturnType); U16(0); U32(F.UserFlags); U8(F.Flags);
				U16(uint16(F.Params.Num())); for (const FPexTypedName& T : F.Params) { Name(T.Name); Name(T.Type); }
				U16(uint16(F.Locals.Num())); for (const FPexTypedName& T : F.Locals) { Name(T.Name); Name(T.Type); }
				U16(uint16(F.Code.Num()));
				for (const FPexInstruction& I : F.Code)
				{
					U8(uint8(I.Op));
					for (int32 a = 0; a < I.FirstVarArg; ++a) Value(I.Args[a]);
					if (PexOpHasVarArgs(I.Op))
					{
						Value(FPexBuilder::I(I.Args.Num() - I.FirstVarArg));
						for (int32 a = I.FirstVarArg; a < I.Args.Num(); ++a) Value(I.Args[a]);
					}
				}
			};
			U32(0xFA57C0DE); U8(File.MajorVersion); U8(File.MinorVersion); U16(File.GameId);
			const uint64 Time = 0; Raw(&Time, 8);
			Str(TEXT("test.psc")); Str(TEXT("test")); Str(TEXT("test"));
			U16(uint16(File.Strings.Num())); for (const FString& S : File.Strings) Str(S);
			U8(0); // no debug info
			U16(0); // user flags
			U16(uint16(File.Objects.Num()));
			for (const FPexObject& O : File.Objects)
			{
				Name(O.Name); U32(0); Name(O.Parent); U16(0); U8(O.bConst ? 1 : 0); U32(O.UserFlags); Name(O.AutoState);
				U16(uint16(O.Structs.Num()));
				for (const FPexStruct& S : O.Structs)
				{
					Name(S.Name); U16(uint16(S.Members.Num()));
					for (const FPexVariable& M : S.Members) { Name(M.Name); Name(M.Type); U32(M.UserFlags); Value(M.Default); U8(M.bConst); U16(0); }
				}
				U16(uint16(O.Variables.Num()));
				for (const FPexVariable& V : O.Variables) { Name(V.Name); Name(V.Type); U32(V.UserFlags); Value(V.Default); U8(V.bConst); }
				U16(uint16(O.Properties.Num()));
				for (const FPexProperty& P : O.Properties)
				{
					Name(P.Name); Name(P.Type); U16(0); U32(P.UserFlags); U8(P.Flags);
					if (P.Flags & FPexProperty::Auto) Name(P.AutoVar);
					else { if (P.Getter) Function(*P.Getter); if (P.Setter) Function(*P.Setter); }
				}
				U16(uint16(O.States.Num()));
				for (const FPexState& S : O.States)
				{
					Name(S.Name); U16(uint16(S.Functions.Num()));
					for (const FPexFunction& F : S.Functions) { Name(F.Name); Function(F); }
				}
			}
			return Out;
		}
	};
}
