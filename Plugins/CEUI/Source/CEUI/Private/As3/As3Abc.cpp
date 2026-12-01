// SPDX-License-Identifier: MIT
#include "As3Internal.h"

namespace CEUI::As3
{
	namespace
	{
		struct FAbcReader
		{
			TConstArrayView<uint8> Data;
			int64 Pos = 0;
			bool bError = false;

			uint8 U8()
			{
				if (Pos >= Data.Num()) { bError = true; return 0; }
				return Data[Pos++];
			}
			uint16 U16() { const uint16 A = U8(); return A | (uint16(U8()) << 8); }
			int32 S24()
			{
				const uint32 A = U8(), B = U8(), C = U8();
				int32 V = int32(A | (B << 8) | (C << 16));
				if (V & 0x800000) V |= int32(0xFF000000);
				return V;
			}
			uint32 U32()
			{
				uint32 Result = 0;
				for (int32 Shift = 0; Shift < 35; Shift += 7)
				{
					const uint8 B = U8();
					Result |= uint32(B & 0x7F) << Shift;
					if (!(B & 0x80) || bError) break;
				}
				return Result;
			}
			int32 U30() { return int32(U32() & 0x3FFFFFFF); }
			int32 S32() { return int32(U32()); }
			double D64()
			{
				if (Pos + 8 > Data.Num()) { bError = true; return 0.0; }
				double V;
				FMemory::Memcpy(&V, Data.GetData() + Pos, 8);
				Pos += 8;
				return V;
			}
		};

		void ReadTraits(FAbcReader& R, TArray<FAbcTrait>& Out)
		{
			const int32 Count = R.U30();
			for (int32 i = 0; i < Count && !R.bError; ++i)
			{
				FAbcTrait T;
				T.Name = R.U30();
				const uint8 KindByte = R.U8();
				T.Kind = FAbcTrait::EKind(KindByte & 0x0F);
				T.Attributes = KindByte >> 4;
				switch (T.Kind)
				{
				case FAbcTrait::Slot:
				case FAbcTrait::Const:
					T.SlotId = R.U30();
					T.TypeName = R.U30();
					T.ValueIndex = R.U30();
					if (T.ValueIndex) T.ValueKind = R.U8();
					break;
				case FAbcTrait::Class:
					T.SlotId = R.U30();
					T.ClassIndex = R.U30();
					break;
				case FAbcTrait::Function:
					T.SlotId = R.U30();
					T.MethodIndex = R.U30();
					break;
				default: // method, getter, setter
					R.U30(); // disp id
					T.MethodIndex = R.U30();
					break;
				}
				if (T.Attributes & 0x04)
				{
					const int32 Meta = R.U30();
					for (int32 m = 0; m < Meta; ++m) R.U30();
				}
				Out.Add(T);
			}
		}

		ENs KindOfNamespace(uint8 Kind)
		{
			switch (Kind)
			{
			case 0x08: case 0x16: return ENs::Public;
			case 0x17: return ENs::Internal;
			case 0x18: return ENs::Protected;
			case 0x19: return ENs::Explicit;
			case 0x1A: return ENs::StaticProtected;
			case 0x05: return ENs::Private;
			default: return ENs::Public;
			}
		}
	}

	bool ParseAbc(FVm& Vm, TConstArrayView<uint8> Bytes, FAbcFile& F, FString& OutError)
	{
		FAbcReader R{ Bytes };
		R.U16(); // minor
		R.U16(); // major

		// Constant pool (each count includes the implicit entry 0).
		int32 N = R.U30();
		F.Ints.Add(0);
		for (int32 i = 1; i < N && !R.bError; ++i) F.Ints.Add(R.S32());
		N = R.U30();
		F.UInts.Add(0);
		for (int32 i = 1; i < N && !R.bError; ++i) F.UInts.Add(R.U32());
		N = R.U30();
		F.Doubles.Add(std::numeric_limits<double>::quiet_NaN());
		for (int32 i = 1; i < N && !R.bError; ++i) F.Doubles.Add(R.D64());
		N = R.U30();
		F.Strings.Add(FString());
		for (int32 i = 1; i < N && !R.bError; ++i)
		{
			const int32 Len = R.U30();
			if (R.Pos + Len > Bytes.Num()) { R.bError = true; break; }
			FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + R.Pos), Len);
			F.Strings.Add(FString(Conv.Length(), Conv.Get()));
			R.Pos += Len;
		}
		F.StringAtoms.Init(INDEX_NONE, F.Strings.Num());
		auto StringAtom = [&](int32 Index) -> int32
		{
			if (!F.Strings.IsValidIndex(Index)) return INDEX_NONE;
			if (F.StringAtoms[Index] == INDEX_NONE) F.StringAtoms[Index] = Vm.Atom(F.Strings[Index]);
			return F.StringAtoms[Index];
		};

		N = R.U30();
		F.Namespaces.Add(0);
		for (int32 i = 1; i < N && !R.bError; ++i)
		{
			const uint8 Kind = R.U8();
			const int32 Name = R.U30();
			const FString Uri = F.Strings.IsValidIndex(Name) ? F.Strings[Name] : FString();
			const ENs NsKind = KindOfNamespace(Kind);
			// Private namespaces are each their own; the others are one per kind and URI.
			F.Namespaces.Add(NsKind == ENs::Private ? Vm.UniqueNamespace(ENs::Private, Uri) : Vm.Namespace(NsKind, Uri));
		}
		N = R.U30();
		F.NsSets.AddDefaulted();
		for (int32 i = 1; i < N && !R.bError; ++i)
		{
			const int32 Count = R.U30();
			TArray<int32>& Set = F.NsSets.AddDefaulted_GetRef();
			for (int32 k = 0; k < Count && !R.bError; ++k)
			{
				const int32 Ns = R.U30();
				Set.Add(F.Namespaces.IsValidIndex(Ns) ? F.Namespaces[Ns] : 0);
			}
		}
		N = R.U30();
		F.Multinames.AddDefaulted();
		for (int32 i = 1; i < N && !R.bError; ++i)
		{
			FAbcMultiname M;
			const uint8 Kind = R.U8();
			switch (Kind)
			{
			case 0x07: case 0x0D:
			{
				M.Kind = FAbcMultiname::QName;
				M.bAttribute = Kind == 0x0D;
				const int32 Ns = R.U30();
				const int32 Name = R.U30();
				M.NsSet.Add(F.Namespaces.IsValidIndex(Ns) ? F.Namespaces[Ns] : 0);
				M.Name = Name ? StringAtom(Name) : INDEX_NONE;
				break;
			}
			case 0x0F: case 0x10:
				M.Kind = FAbcMultiname::RTQName;
				M.bAttribute = Kind == 0x10;
				M.Name = StringAtom(R.U30());
				break;
			case 0x11: case 0x12:
				M.Kind = FAbcMultiname::RTQNameL;
				M.bAttribute = Kind == 0x12;
				break;
			case 0x09: case 0x0E:
			{
				M.Kind = FAbcMultiname::Multiname;
				M.bAttribute = Kind == 0x0E;
				const int32 Name = R.U30();
				const int32 Set = R.U30();
				M.Name = Name ? StringAtom(Name) : INDEX_NONE;
				if (F.NsSets.IsValidIndex(Set)) M.NsSet.Append(F.NsSets[Set]);
				break;
			}
			case 0x1B: case 0x1C:
			{
				M.Kind = FAbcMultiname::MultinameL;
				M.bAttribute = Kind == 0x1C;
				const int32 Set = R.U30();
				if (F.NsSets.IsValidIndex(Set)) M.NsSet.Append(F.NsSets[Set]);
				break;
			}
			case 0x1D:
			{
				M.Kind = FAbcMultiname::TypeName;
				M.TypeBase = R.U30();
				const int32 Count = R.U30();
				for (int32 k = 0; k < Count; ++k) M.TypeParams.Add(R.U30());
				break;
			}
			default:
				OutError = FString::Printf(TEXT("unknown multiname kind 0x%02x"), Kind);
				return false;
			}
			F.Multinames.Add(MoveTemp(M));
		}
		// TypeName: its name is the generic's (Vector).
		for (FAbcMultiname& M : F.Multinames)
		{
			if (M.Kind == FAbcMultiname::TypeName && F.Multinames.IsValidIndex(M.TypeBase))
			{
				M.Name = F.Multinames[M.TypeBase].Name;
				M.NsSet = F.Multinames[M.TypeBase].NsSet;
			}
		}

		// Methods.
		N = R.U30();
		for (int32 i = 0; i < N && !R.bError; ++i)
		{
			FAbcMethod& M = F.Methods.AddDefaulted_GetRef();
			const int32 Params = R.U30();
			M.ReturnType = R.U30();
			for (int32 p = 0; p < Params; ++p) M.ParamTypes.Add(R.U30());
			const int32 Name = R.U30();
			M.Name = F.Strings.IsValidIndex(Name) ? F.Strings[Name] : FString();
			M.Flags = R.U8();
			if (M.Flags & FAbcMethod::HasOptional)
			{
				const int32 Count = R.U30();
				for (int32 k = 0; k < Count; ++k)
				{
					FAbcMethod::FDefault D;
					D.Index = R.U30();
					D.Kind = R.U8();
					M.Optional.Add(D);
				}
			}
			if (M.Flags & FAbcMethod::HasParamNames) for (int32 p = 0; p < Params; ++p) R.U30();
		}
		// Metadata (skipped).
		N = R.U30();
		for (int32 i = 0; i < N && !R.bError; ++i)
		{
			R.U30();
			const int32 Items = R.U30();
			for (int32 k = 0; k < Items * 2; ++k) R.U30();
		}
		// Classes.
		N = R.U30();
		for (int32 i = 0; i < N && !R.bError; ++i)
		{
			FAbcInstance& I = F.Instances.AddDefaulted_GetRef();
			I.Name = R.U30();
			I.Super = R.U30();
			I.Flags = R.U8();
			if (I.Flags & 0x08)
			{
				const int32 Ns = R.U30();
				I.ProtectedNs = F.Namespaces.IsValidIndex(Ns) ? F.Namespaces[Ns] : INDEX_NONE;
			}
			const int32 Count = R.U30();
			for (int32 k = 0; k < Count; ++k) I.Interfaces.Add(R.U30());
			I.Init = R.U30();
			ReadTraits(R, I.Traits);
		}
		for (int32 i = 0; i < N && !R.bError; ++i)
		{
			FAbcClassInfo& C = F.Classes.AddDefaulted_GetRef();
			C.Init = R.U30();
			ReadTraits(R, C.Traits);
		}
		F.ClassObjects.Init(nullptr, N);
		// Scripts.
		N = R.U30();
		for (int32 i = 0; i < N && !R.bError; ++i)
		{
			FAbcScript& S = F.Scripts.AddDefaulted_GetRef();
			S.Init = R.U30();
			ReadTraits(R, S.Traits);
		}
		// Method bodies.
		N = R.U30();
		for (int32 i = 0; i < N && !R.bError; ++i)
		{
			FAbcBody& B = F.Bodies.AddDefaulted_GetRef();
			B.Method = R.U30();
			B.MaxStack = R.U30();
			B.LocalCount = R.U30();
			B.InitScopeDepth = R.U30();
			B.MaxScopeDepth = R.U30();
			const int32 Len = R.U30();
			if (R.Pos + Len > Bytes.Num()) { R.bError = true; break; }
			B.Code = TArray<uint8>(Bytes.GetData() + R.Pos, Len);
			R.Pos += Len;
			const int32 Exceptions = R.U30();
			for (int32 k = 0; k < Exceptions; ++k)
			{
				FAbcException E;
				E.From = R.U30();
				E.To = R.U30();
				E.Target = R.U30();
				E.Type = R.U30();
				E.VarName = R.U30();
				B.Exceptions.Add(E);
			}
			ReadTraits(R, B.Traits);
			if (F.Methods.IsValidIndex(B.Method)) F.Methods[B.Method].Body = i;
		}
		if (R.bError)
		{
			OutError = FString::Printf(TEXT("ABC ends early (at byte %lld of %d)"), R.Pos, Bytes.Num());
			return false;
		}
		return true;
	}
}
