// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"

namespace CEData::Havok
{
	/**
	 * A Havok binary packfile (64-bit layout): a 64-byte header, section headers, then the sections. Objects live in
	 * __data__; its fixup tables say where pointers point (local: same section, global: another section) and which
	 * class each object is (virtual fixups name a string in __classnames__).
	 */
	struct FPackfile
	{
		TConstArrayView<uint8> Bytes;
		int64 DataStart = 0;
		int64 DataSize = 0;
		/** Pointer slot offset -> target offset, both relative to __data__. */
		TMap<int32, int32> Pointers;
		/** Object offset -> class name. */
		TMap<int32, FString> Classes;

		bool Parse(FString& OutError)
		{
			if (Bytes.Num() < 64 || Read<uint32>(0) != 0x57E0E057u || Read<uint32>(4) != 0x10C0C010u)
			{
				OutError = TEXT("not a Havok packfile");
				return false;
			}
			const int32 FileVersion = Read<int32>(12);
			// Layout rules: pointer size, little endian, reuse padding, empty base class optimisation.
			if (Bytes[16] != 8 || Bytes[17] != 1)
			{
				OutError = FString::Printf(TEXT("unsupported packfile layout (pointer size %d, little endian %d)"), Bytes[16], Bytes[17]);
				return false;
			}
			const int32 NumSections = Read<int32>(20);
			const uint16 MaxPredicate = Read<uint16>(60);
			const uint16 PredicateBytes = Read<uint16>(62);
			int64 At = 64 + (FileVersion >= 11 && MaxPredicate != 0xFFFF ? PredicateBytes : 0);
			const int64 HeaderSize = 48 + (FileVersion >= 11 ? 16 : 0);
			struct FSection { FString Tag; uint32 Start, Local, Global, Virtual, Exports; };
			TArray<FSection> Sections;
			for (int32 i = 0; i < NumSections && i < 16; ++i, At += HeaderSize)
			{
				if (At + 48 > Bytes.Num()) break;
				FSection S;
				const char* Tag = reinterpret_cast<const char*>(Bytes.GetData() + At);
				S.Tag = FString(FCStringAnsi::Strnlen(Tag, 19), Tag);
				S.Start = Read<uint32>(At + 20);
				S.Local = Read<uint32>(At + 24);
				S.Global = Read<uint32>(At + 28);
				S.Virtual = Read<uint32>(At + 32);
				S.Exports = Read<uint32>(At + 36);
				Sections.Add(S);
			}
			const int32 Data = Sections.IndexOfByPredicate([](const FSection& S) { return S.Tag == TEXT("__data__"); });
			const int32 Names = Sections.IndexOfByPredicate([](const FSection& S) { return S.Tag == TEXT("__classnames__"); });
			if (Data == INDEX_NONE || Names == INDEX_NONE)
			{
				OutError = TEXT("packfile has no data or class name section");
				return false;
			}
			const FSection& D = Sections[Data];
			if (int64(D.Start) + D.Exports > Bytes.Num() || D.Local > D.Global || D.Global > D.Virtual || D.Virtual > D.Exports)
			{
				OutError = TEXT("packfile data section out of range");
				return false;
			}
			DataStart = D.Start;
			DataSize = D.Local;
			for (int64 F = D.Start + D.Local; F + 8 <= int64(D.Start) + D.Global; F += 8)
			{
				const int32 Slot = Read<int32>(F);
				if (Slot != -1) Pointers.Add(Slot, Read<int32>(F + 4));
			}
			for (int64 F = D.Start + D.Global; F + 12 <= int64(D.Start) + D.Virtual; F += 12)
			{
				const int32 Slot = Read<int32>(F);
				if (Slot != -1 && Read<int32>(F + 4) == Data) Pointers.Add(Slot, Read<int32>(F + 8));
			}
			const FSection& N = Sections[Names];
			for (int64 F = D.Start + D.Virtual; F + 12 <= int64(D.Start) + D.Exports; F += 12)
			{
				const int32 Object = Read<int32>(F);
				const int64 Name = int64(N.Start) + Read<int32>(F + 8);
				if (Object == -1 || Name < 0 || Name >= Bytes.Num()) continue;
				const char* Text = reinterpret_cast<const char*>(Bytes.GetData() + Name);
				Classes.Add(Object, FString(FCStringAnsi::Strnlen(Text, int32(Bytes.Num() - Name)), Text));
			}
			return true;
		}

		template <typename T>
		T Read(int64 Offset) const
		{
			T Value{};
			if (Offset >= 0 && Offset + int64(sizeof(T)) <= Bytes.Num()) FMemory::Memcpy(&Value, Bytes.GetData() + Offset, sizeof(T));
			return Value;
		}
		/** Reads at an offset in __data__. */
		template <typename T>
		T Get(int32 Offset) const
		{
			return Offset >= 0 && Offset + int64(sizeof(T)) <= DataSize ? Read<T>(DataStart + Offset) : T{};
		}
		FVector3f Vector(int32 Offset) const { return FVector3f(Get<float>(Offset), Get<float>(Offset + 4), Get<float>(Offset + 8)); }
		int32 Pointer(int32 Slot) const { const int32* P = Pointers.Find(Slot); return P ? *P : INDEX_NONE; }
		/** A C string in __data__ that a pointer slot points to (hkStringPtr). */
		FString String(int32 Slot) const
		{
			const int32 At = Pointer(Slot);
			if (At < 0 || At >= DataSize) return FString();
			const char* Text = reinterpret_cast<const char*>(Bytes.GetData() + DataStart + At);
			return FString(FCStringAnsi::Strnlen(Text, int32(DataSize - At)), Text);
		}
		/** Objects of a class, in file order. */
		TArray<int32> ObjectsOf(const TCHAR* ClassName) const
		{
			TArray<int32> Out;
			for (const TPair<int32, FString>& C : Classes) if (C.Value == ClassName) Out.Add(C.Key);
			Out.Sort();
			return Out;
		}
		const FString& Class(int32 Object) const { static const FString None; const FString* C = Classes.Find(Object); return C ? *C : None; }
		/** hkArray: pointer, size, capacity and flags. */
		int32 ArrayData(int32 Offset, int32& OutNum, int32 MaxNum = 4096) const
		{
			OutNum = FMath::Clamp(Get<int32>(Offset + 8), 0, MaxNum);
			return Pointer(Offset);
		}
	};
}
