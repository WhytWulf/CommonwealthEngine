// SPDX-License-Identifier: MIT
#include "CEData/ScriptData.h"
#include "CEData/RecordData.h"

namespace
{
	constexpr uint32 VmadTag(const char (&S)[5]) { return uint32(S[0]) | uint32(S[1]) << 8 | uint32(S[2]) << 16 | uint32(S[3]) << 24; }

	struct FReader
	{
		const FRecordData& Record;
		TConstArrayView<uint8> Data;
		int32 Pos = 0;
		int16 ObjectFormat = 2;
		bool bFailed = false;

		bool Need(int32 N) { if (bFailed || Pos + N > Data.Num()) { bFailed = true; return false; } return true; }
		template <typename T> T Read() { T V{}; if (Need(sizeof(T))) { FMemory::Memcpy(&V, Data.GetData() + Pos, sizeof(T)); Pos += sizeof(T); } return V; }
		FString Str()
		{
			const uint16 Len = Read<uint16>();
			if (!Need(Len)) return FString();
			FString S;
			S.GetCharArray().SetNumUninitialized(Len + 1);
			for (int32 i = 0; i < Len; ++i) S.GetCharArray()[i] = TCHAR(Data[Pos + i]);
			S.GetCharArray()[Len] = 0;
			Pos += Len;
			return S;
		}
		void Object(FScriptPropertyValue& V)
		{
			// Format 2: unused u16, alias s16, form id; format 1: form id, alias, unused.
			uint32 Id = 0;
			if (ObjectFormat == 1) { Id = Read<uint32>(); V.Alias = Read<int16>(); Read<uint16>(); }
			else { Read<uint16>(); V.Alias = Read<int16>(); Id = Read<uint32>(); }
			V.Form = Id ? Record.ResolveFormId(Id) : FFormKey();
		}
		void Value(FScriptPropertyValue& V, int32 Depth)
		{
			using EType = FScriptPropertyValue::EType;
			if (Depth > 8) { bFailed = true; return; }
			switch (V.Type)
			{
			case EType::None: case EType::Variable: break;
			case EType::Object: Object(V); break;
			case EType::String: V.String = Str(); break;
			case EType::Int: V.Int = Read<int32>(); break;
			case EType::Float: V.Float = Read<float>(); break;
			case EType::Bool: V.Bool = Read<uint8>() != 0; break;
			case EType::Struct: Members(V.Members, Depth + 1); break;
			case EType::VariableArray: Read<uint32>(); break; // element count only; the values aren't stored
			case EType::ObjectArray: case EType::StringArray: case EType::IntArray: case EType::FloatArray: case EType::BoolArray: case EType::StructArray:
			{
				const uint32 N = Read<uint32>();
				if (N > uint32(Data.Num())) { bFailed = true; return; }
				const EType Element = EType(uint8(V.Type) - 10);
				for (uint32 i = 0; i < N && !bFailed; ++i)
				{
					FScriptPropertyValue& E = V.Elements.AddDefaulted_GetRef();
					E.Type = Element;
					Value(E, Depth + 1);
				}
				break;
			}
			default: bFailed = true;
			}
		}
		void Members(TArray<FScriptProperty>& Out, int32 Depth)
		{
			const uint32 N = Read<uint32>();
			if (N > uint32(Data.Num())) { bFailed = true; return; }
			for (uint32 i = 0; i < N && !bFailed; ++i) Property(Out.AddDefaulted_GetRef(), Depth);
		}
		void Property(FScriptProperty& P, int32 Depth)
		{
			P.Name = Str();
			P.Value.Type = FScriptPropertyValue::EType(Read<uint8>());
			P.Flags = Read<uint8>();
			Value(P.Value, Depth);
		}
		void Script(FScriptAttachment& S, bool bHasName = true)
		{
			if (bHasName) S.ScriptName = Str();
			S.Flags = Read<uint8>();
			const uint16 N = Read<uint16>();
			for (uint16 i = 0; i < N && !bFailed; ++i) Property(S.Properties.AddDefaulted_GetRef(), 0);
		}
		void Scripts(TArray<FScriptAttachment>& Out)
		{
			const uint16 N = Read<uint16>();
			for (uint16 i = 0; i < N && !bFailed; ++i) Script(Out.AddDefaulted_GetRef());
		}
		void Fragment(FScriptFragment& F)
		{
			Read<uint8>();
			F.ScriptName = Str();
			F.Function = Str();
		}
		/** Begin/end(/change) fragments: a flag per fragment present, in that order. */
		void FlaggedFragments(FScriptData& Out, uint8 Flags, int32 NumFlags)
		{
			for (int32 b = 0; b < NumFlags && !bFailed; ++b)
			{
				if (Flags & (1 << b)) { FScriptFragment& F = Out.Fragments.AddDefaulted_GetRef(); F.Stage = b; Fragment(F); }
			}
		}
	};
}

bool CEData::DecodeScripts(const FRecordData& Record, FScriptData& Out, FString* OutError)
{
	Out = FScriptData();
	const TConstArrayView<uint8> Data = Record.Get(VmadTag("VMAD"));
	if (Data.IsEmpty()) return true;
	FReader R{ Record, Data };
	R.Read<int16>(); // version
	R.ObjectFormat = R.Read<int16>();
	R.Scripts(Out.Scripts);
	const uint32 Type = Record.Type;
	if (!R.bFailed && R.Pos < Data.Num())
	{
		R.Read<int8>(); // extra bind data version
		if (Type == VmadTag("QUST"))
		{
			const uint16 Count = R.Read<uint16>();
			Out.FragmentScript.ScriptName = R.Str();
			if (!Out.FragmentScript.ScriptName.IsEmpty()) R.Script(Out.FragmentScript, false);
			for (uint16 i = 0; i < Count && !R.bFailed; ++i)
			{
				FScriptFragment& F = Out.Fragments.AddDefaulted_GetRef();
				F.Stage = int32(R.Read<uint32>());
				F.Index = int32(R.Read<uint32>());
				R.Fragment(F);
			}
			const uint16 Aliases = R.Read<uint16>();
			for (uint16 a = 0; a < Aliases && !R.bFailed; ++a)
			{
				FScriptPropertyValue Alias;
				R.Object(Alias);
				R.Read<int16>();
				const int16 Saved = R.ObjectFormat;
				R.ObjectFormat = R.Read<int16>();
				R.Scripts(Out.AliasScripts.FindOrAdd(Alias.Alias));
				R.ObjectFormat = Saved;
			}
		}
		else if (Type == VmadTag("INFO") || Type == VmadTag("PACK") || Type == VmadTag("SCEN"))
		{
			const uint8 Flags = R.Read<uint8>();
			R.Script(Out.FragmentScript);
			R.FlaggedFragments(Out, Flags, Type == VmadTag("PACK") ? 3 : 2);
			if (Type == VmadTag("SCEN"))
			{
				const uint16 N = R.Read<uint16>();
				for (uint16 i = 0; i < N && !R.bFailed; ++i)
				{
					FScriptFragment& F = Out.PhaseFragments.AddDefaulted_GetRef();
					F.Stage = R.Read<uint8>() == 2 ? 1 : 0; // phase flag: 1 start, 2 completion
					F.Index = int32(R.Read<uint32>());
					R.Fragment(F);
				}
			}
		}
		else if (Type == VmadTag("PERK") || Type == VmadTag("TERM"))
		{
			R.Script(Out.FragmentScript);
			const uint16 N = R.Read<uint16>();
			for (uint16 i = 0; i < N && !R.bFailed; ++i)
			{
				FScriptFragment& F = Out.Fragments.AddDefaulted_GetRef();
				F.Index = int32(R.Read<uint32>());
				R.Fragment(F);
			}
		}
	}
	if (R.bFailed || R.Pos != Data.Num())
	{
		if (OutError) *OutError = FString::Printf(TEXT("VMAD malformed at byte %d of %d"), R.Pos, Data.Num());
		return false;
	}
	return true;
}
