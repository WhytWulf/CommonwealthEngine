// SPDX-License-Identifier: MIT
#include "CEData/BaseObjectSwap.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "Misc/Crc.h"

namespace
{
	/** Record types a swap list names by editor ID (what gets placed in the world). */
	const char SwapTypes[][5] = { "STAT", "MSTT", "SCOL", "MISC", "BOOK", "ACTI", "CONT", "FURN", "LIGH", "ALCH", "WEAP", "ARMO", "AMMO", "KEYM", "NOTE", "FLOR", "TREE", "DOOR", "NPC_", "LVLI", "LVLN", "IDLM", "TERM", "TXST", "BNDS", "PKIN", "CMPO", "GRAS" };

	FFormKey ResolveSwapForm(const FFormDatabase& Database, const FString& Text)
	{
		FFormKey Key;
		if (CEData::ParseSwapFormRef(Text, Key)) return Database.Find(Key) ? Key : FFormKey();
		for (const char (&Type)[5] : SwapTypes)
		{
			const FFormKey Found = Database.FindByEditorId(CEData::MakeTag(Type), Text);
			if (!Found.IsNull()) return Found;
		}
		return FFormKey();
	}

	/** A number from 0 to 1 fixed for this reference and rule (the same every load, on every machine). */
	double Roll(const FFormKey& Reference, int32 Rule, int32 Salt)
	{
		const FString Key = FString::Printf(TEXT("%s|%d|%d"), *Reference.ToString().ToLower(), Rule, Salt);
		return double(FCrc::StrCrc32(*Key) % 1000000u) / 1000000.0;
	}
}

bool CEData::ParseSwapFormRef(const FString& Text, FFormKey& Out)
{
	FString Id, Plugin;
	if (!Text.Split(TEXT("~"), &Id, &Plugin)) return false;
	Id.TrimStartAndEndInline();
	Plugin.TrimStartAndEndInline();
	if (Id.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Id.RightChopInline(2);
	if (Id.IsEmpty() || Plugin.IsEmpty() || Id.Len() > 8) return false;
	for (const TCHAR C : Id) if (!FChar::IsHexDigit(C)) return false;
	Out = FFormKey(FName(*Plugin), uint32(FCString::Strtoui64(*Id, nullptr, 16)));
	return true;
}

TArray<FBaseSwapRule> CEData::ParseBaseSwapIni(const FString& Text, const FString& Source, TArray<FString>* OutProblems)
{
	TArray<FBaseSwapRule> Out;
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines, false);
	enum class ESection { None, Forms, References, Other } Section = ESection::None;
	TArray<FString> Conditions;
	for (int32 n = 0; n < Lines.Num(); ++n)
	{
		FString Line = Lines[n];
		Line.RemoveFromStart(TEXT("\xFEFF"));
		Line.TrimStartAndEndInline();
		if (Line.IsEmpty() || Line.StartsWith(TEXT(";")) || Line.StartsWith(TEXT("#"))) continue;
		if (Line.StartsWith(TEXT("[")))
		{
			FString Header = Line.Mid(1);
			Header.RemoveFromEnd(TEXT("]"));
			FString Name = Header, Filter;
			Header.Split(TEXT("|"), &Name, &Filter);
			Name.TrimStartAndEndInline();
			Section = Name.Equals(TEXT("Forms"), ESearchCase::IgnoreCase) ? ESection::Forms
				: Name.Equals(TEXT("References"), ESearchCase::IgnoreCase) ? ESection::References : ESection::Other;
			Conditions.Reset();
			Filter.ParseIntoArray(Conditions, TEXT(","));
			for (FString& C : Conditions) C.TrimStartAndEndInline();
			Conditions.RemoveAll([](const FString& C) { return C.IsEmpty(); });
			continue;
		}
		if (Section != ESection::Forms && Section != ESection::References) continue;
		TArray<FString> Parts;
		Line.ParseIntoArray(Parts, TEXT("|"), false);
		if (Parts.Num() < 2)
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: no swap"), *Source, n + 1));
			continue;
		}
		FBaseSwapRule Rule;
		Rule.bReference = Section == ESection::References;
		Rule.Original = Parts[0].TrimStartAndEnd();
		Parts[1].ParseIntoArray(Rule.Swaps, TEXT(","));
		for (FString& S : Rule.Swaps) S.TrimStartAndEndInline();
		Rule.Swaps.RemoveAll([](const FString& S) { return S.IsEmpty(); });
		Rule.Properties = Parts.Num() > 2 ? Parts[2].TrimStartAndEnd() : FString();
		if (Parts.Num() > 3)
		{
			const FString Chance = Parts[3].TrimStartAndEnd();
			int32 Open = INDEX_NONE;
			if (Chance.FindChar(TEXT('('), Open)) Rule.Chance = FMath::Clamp(FCString::Atof(*Chance.Mid(Open + 1)), 0.f, 100.f);
		}
		Rule.Conditions = Conditions;
		Rule.Source = Source;
		Rule.Line = n + 1;
		if (Rule.Original.IsEmpty() || Rule.Swaps.IsEmpty())
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: empty form"), *Source, n + 1));
			continue;
		}
		Out.Add(MoveTemp(Rule));
	}
	return Out;
}

void FBaseObjectSwapper::Build(const FFormDatabase& Database, const TArray<FBaseSwapRule>& In, TArray<FString>* OutProblems)
{
	Rules.Reset();
	ByBase.Reset();
	ByReference.Reset();
	TMap<FString, FFormKey> Resolved;
	auto Resolve = [&](const FString& Text)
	{
		if (const FFormKey* Found = Resolved.Find(Text)) return *Found;
		return Resolved.Add(Text, ResolveSwapForm(Database, Text));
	};
	for (const FBaseSwapRule& R : In)
	{
		const FFormKey Original = Resolve(R.Original);
		if (Original.IsNull())
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: %s isn't loaded"), *R.Source, R.Line, *R.Original));
			continue;
		}
		FRule Rule;
		for (const FString& S : R.Swaps)
		{
			const FFormKey Swap = Resolve(S);
			if (!Swap.IsNull()) Rule.Swaps.Add(Swap);
		}
		if (Rule.Swaps.IsEmpty())
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: none of its %d swaps is loaded"), *R.Source, R.Line, R.Swaps.Num()));
			continue;
		}
		Rule.Chance = R.Chance;
		for (const FString& C : R.Conditions)
		{
			if (C.StartsWith(TEXT("-"))) Rule.Excluded.Add(C.Mid(1).ToLower());
			else Rule.Required.Add(C.ToLower());
		}
		Rule.Index = Rules.Num();
		(R.bReference ? ByReference : ByBase).FindOrAdd(Original).Add(Rules.Num());
		Rules.Add(MoveTemp(Rule));
	}
}

TSharedRef<const TSet<FString>> FBaseObjectSwapper::PlaceOf(const FFormDatabase& Database, const FFormKey& Cell) const
{
	{
		FScopeLock Guard(&Lock);
		if (const TSharedRef<const TSet<FString>>* Found = Places.Find(Cell)) return *Found;
	}
	TSharedRef<TSet<FString>> Place = MakeShared<TSet<FString>>();
	FRecordData Record;
	FString Error;
	auto EditorIdOf = [&](const FFormKey& Form) -> FString
	{
		FRecordData R;
		FString E;
		return !Form.IsNull() && Database.Read(Form, R, E) ? R.GetString(CEData::MakeTag("EDID")).ToLower() : FString();
	};
	if (!Cell.IsNull() && Database.Read(Cell, Record, Error))
	{
		Place->Add(Record.GetString(CEData::MakeTag("EDID")).ToLower());
		Place->Add(EditorIdOf(Database.GetCellWorld(Cell)));
		// The location and the ones it's in, with their keywords (LocTypeClearable, LocTypeSettlement...).
		FFormKey Location = Record.GetFormKey(CEData::MakeTag("XLCN"));
		for (int32 Depth = 0; Depth < 8 && !Location.IsNull(); ++Depth)
		{
			FRecordData L;
			if (!Database.Read(Location, L, Error)) break;
			Place->Add(L.GetString(CEData::MakeTag("EDID")).ToLower());
			const TConstArrayView<uint8> Keywords = L.Get(CEData::MakeTag("KWDA"));
			for (int32 k = 0; k + 4 <= Keywords.Num(); k += 4)
			{
				uint32 Raw = 0;
				FMemory::Memcpy(&Raw, Keywords.GetData() + k, 4);
				Place->Add(EditorIdOf(L.ResolveFormId(Raw)));
			}
			Location = L.GetFormKey(CEData::MakeTag("PNAM"));
		}
		Place->Remove(FString());
	}
	FScopeLock Guard(&Lock);
	return Places.Add(Cell, Place);
}

FFormKey FBaseObjectSwapper::Swap(const FFormDatabase& Database, const FRecordData& Reference, const FFormKey& Base) const
{
	const TArray<int32>* ForReference = ByReference.Find(Reference.Form);
	const TArray<int32>* ForBase = Base.IsNull() ? nullptr : ByBase.Find(Base);
	if (!ForReference && !ForBase) return FFormKey();
	TSharedPtr<const TSet<FString>> Place;
	// A reference's own swap wins over its base's; the last file (and line) listing it wins among each.
	for (const TArray<int32>* List : { ForReference, ForBase })
	{
		if (!List) continue;
		for (int32 i = List->Num() - 1; i >= 0; --i)
		{
			const FRule& Rule = Rules[(*List)[i]];
			if (Rule.Required.Num() || Rule.Excluded.Num())
			{
				if (!Place) Place = PlaceOf(Database, Database.GetReferenceCell(Reference.Form));
				if (Rule.Required.Num() && !Rule.Required.ContainsByPredicate([&](const FString& C) { return Place->Contains(C); })) continue;
				if (Rule.Excluded.ContainsByPredicate([&](const FString& C) { return Place->Contains(C); })) continue;
			}
			if (Rule.Chance < 100.f && Roll(Reference.Form, Rule.Index, 0) * 100.0 >= Rule.Chance) return FFormKey();
			const int32 Pick = Rule.Swaps.Num() > 1 ? FMath::Min(Rule.Swaps.Num() - 1, int32(Roll(Reference.Form, Rule.Index, 1) * Rule.Swaps.Num())) : 0;
			return Rule.Swaps[Pick];
		}
	}
	return FFormKey();
}
