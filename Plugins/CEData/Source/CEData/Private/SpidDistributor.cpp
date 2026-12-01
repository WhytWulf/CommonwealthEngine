// SPDX-License-Identifier: MIT
#include "CEData/SpidDistributor.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RecordEdit.h"

using CEData::MakeTag;

struct FSpidDistributor::FNpc
{
	FFormKey Form;
	FString EditorId;
	TSet<FFormKey> Keywords;
	TSet<FFormKey> Factions;
	TSet<FFormKey> Perks;
	FFormKey Race, Class, CombatStyle, Outfit, Voice;
	uint32 Flags = 0;
	int32 Level = 0;
};

namespace
{
	struct FSpidAdd
	{
		FFormKey Form;
	};

	bool SpidIsNone(const FString& S) { return S.IsEmpty() || S.Equals(TEXT("NONE"), ESearchCase::IgnoreCase); }

	/** "0x12345~Plugin.esp", "Plugin.esp|0x12345" or a bare "0x12345" (the base game's); false for an editor ID. */
	bool ParseSpidFormId(const FString& InText, FFormKey& Out)
	{
		const FString Text = InText.TrimStartAndEnd();
		FString Id = Text, Plugin = TEXT("Fallout4.esm");
		if (Text.Split(TEXT("~"), &Id, &Plugin)) {}
		else if (Text.Split(TEXT("|"), &Plugin, &Id)) {}
		Id.TrimStartAndEndInline();
		Plugin.TrimStartAndEndInline();
		if (!Id.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) return false;
		Id.RightChopInline(2);
		if (Id.IsEmpty() || Id.Len() > 8) return false;
		for (TCHAR C : Id) if (!FChar::IsHexDigit(C)) return false;
		uint32 Value = uint32(FParse::HexNumber(*Id));
		if (Id.Len() == 8) Value = (Value >> 24) == 0xFE ? (Value & 0xFFF) : (Value & 0xFFFFFF);
		Out = FFormKey(FName(*Plugin), Value);
		return Value != 0;
	}

	void SpidSetForm(FRecordEdit& E, uint32 Tag, const FFormKey& Form)
	{
		const uint32 Id = E.Encode(Form);
		if (!Id) return;
		const int32 I = E.Find(Tag);
		TArray<uint8> Bytes(reinterpret_cast<const uint8*>(&Id), 4);
		if (I != INDEX_NONE) E.Fields[I].Value = MoveTemp(Bytes);
		else E.Fields.Emplace(Tag, MoveTemp(Bytes));
		E.bChanged = true;
	}

	int32 KindOrder(FSpidDistributor::EKind Kind)
	{
		// Keywords and factions first, so the other lines' filters see them.
		return Kind == FSpidDistributor::EKind::Keyword ? 0 : Kind == FSpidDistributor::EKind::Faction ? 1 : 2;
	}
}

TArray<FSpidRule> CEData::ParseSpidIni(const FString& Text, const FString& Source, TArray<FString>* OutProblems)
{
	TArray<FSpidRule> Out;
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines, false);
	for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
	{
		FString Line = Lines[LineIndex];
		Line.RemoveFromStart(TEXT("\xFEFF"));
		int32 Comment;
		if (Line.FindChar(TEXT(';'), Comment)) Line.LeftInline(Comment);
		Line.TrimStartAndEndInline();
		if (Line.IsEmpty() || Line.StartsWith(TEXT("["))) continue;
		FString Type, Rest;
		if (!Line.Split(TEXT("="), &Type, &Rest))
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: can't read '%s'"), *Source, LineIndex + 1, *Line.Left(120)));
			continue;
		}
		TArray<FString> Parts;
		Rest.ParseIntoArray(Parts, TEXT("|"), false);
		for (FString& P : Parts) { P.TrimStartAndEndInline(); if (SpidIsNone(P)) P.Reset(); }
		if (Parts.IsEmpty() || Parts[0].IsEmpty())
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: no form in '%s'"), *Source, LineIndex + 1, *Line.Left(120)));
			continue;
		}
		FSpidRule Rule;
		Rule.Type = Type.TrimStartAndEnd();
		Rule.Form = Parts[0];
		Rule.Fields = TArray<FString>(Parts.GetData() + 1, Parts.Num() - 1);
		Rule.Fields.SetNum(6);
		Rule.Source = Source;
		Rule.Line = LineIndex + 1;
		Out.Add(MoveTemp(Rule));
	}
	return Out;
}

void FSpidDistributor::Build(const FFormDatabase& Database, const TArray<FSpidRule>& InRules, TArray<FString>* OutProblems)
{
	Rules.Reset();
	auto Problem = [OutProblems](const FSpidRule& R, const FString& What)
	{
		if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: %s"), *R.Source, R.Line, *What));
	};
	// A form by ID or by editor ID among the record types it may be.
	auto Resolve = [&Database](const FString& Text, TConstArrayView<uint32> Types, FFormKey& Out, uint32& OutType) -> bool
	{
		if (ParseSpidFormId(Text, Out))
		{
			const FFormDatabase::FLocation* Location = Database.Find(Out);
			if (!Location || Location->bDeleted) return false;
			OutType = Location->Type;
			return Types.IsEmpty() || Types.Contains(OutType);
		}
		for (uint32 Type : Types)
		{
			Out = Database.FindByEditorId(Type, Text);
			if (!Out.IsNull()) { OutType = Type; return true; }
		}
		return false;
	};
	static const uint32 FilterTypes[] = { MakeTag("FACT"), MakeTag("RACE"), MakeTag("KYWD"), MakeTag("CLAS"), MakeTag("CSTY"),
		MakeTag("OTFT"), MakeTag("PERK"), MakeTag("VTYP"), MakeTag("NPC_") };
	static const uint32 ItemTypes[] = { MakeTag("WEAP"), MakeTag("ARMO"), MakeTag("AMMO"), MakeTag("ALCH"), MakeTag("MISC"),
		MakeTag("BOOK"), MakeTag("KEYM"), MakeTag("NOTE"), MakeTag("LVLI") };

	for (const FSpidRule& In : InRules)
	{
		FRule Rule;
		Rule.Index = Rules.Num();
		const FString Type = In.Type.ToLower();
		TArray<uint32> Types;
		if (Type == TEXT("keyword")) { Rule.Kind = EKind::Keyword; Types = { MakeTag("KYWD") }; }
		else if (Type == TEXT("faction")) { Rule.Kind = EKind::Faction; Types = { MakeTag("FACT") }; }
		else if (Type == TEXT("spell")) { Rule.Kind = EKind::Spell; Types = { MakeTag("SPEL") }; }
		else if (Type == TEXT("perk")) { Rule.Kind = EKind::Perk; Types = { MakeTag("PERK") }; }
		else if (Type == TEXT("item")) { Rule.Kind = EKind::Item; Types = TArray<uint32>(ItemTypes, UE_ARRAY_COUNT(ItemTypes)); }
		else if (Type == TEXT("outfit")) { Rule.Kind = EKind::Outfit; Types = { MakeTag("OTFT") }; }
		else if (Type == TEXT("sleepoutfit")) { Rule.Kind = EKind::SleepOutfit; Types = { MakeTag("OTFT") }; }
		else if (Type == TEXT("deathitem")) { Rule.Kind = EKind::DeathItem; Types = { MakeTag("LVLI") }; }
		else if (Type == TEXT("skin")) { Rule.Kind = EKind::Skin; Types = { MakeTag("ARMO") }; }
		else { Problem(In, FString::Printf(TEXT("'%s' not distributed"), *In.Type)); continue; }
		uint32 FormType = 0;
		if (!Resolve(In.Form, Types, Rule.Form, FormType)) continue; // (a form from a mod that isn't loaded)

		bool bDrop = false;
		auto ParseFilter = [&](const FString& Value, bool bStrings, FFilter& Out)
		{
			TArray<FString> Alternatives;
			Value.ParseIntoArray(Alternatives, TEXT(","), true);
			for (FString Alt : Alternatives)
			{
				Alt.TrimStartAndEndInline();
				const bool bExclude = Alt.RemoveFromStart(TEXT("-"));
				TArray<FString> Parts;
				Alt.ParseIntoArray(Parts, TEXT("+"), true);
				TArray<FTerm> Terms;
				bool bResolved = true;
				for (FString Part : Parts)
				{
					Part.TrimStartAndEndInline();
					FTerm Term;
					if (bStrings)
					{
						Term.bWildcard = Part.RemoveFromStart(TEXT("*"));
						Term.Text = Part;
						if (!Term.bWildcard) Term.Form = Database.FindByEditorId(MakeTag("KYWD"), Part);
						if (!Term.Form.IsNull()) Term.FormType = MakeTag("KYWD");
					}
					else if (!Resolve(Part, FilterTypes, Term.Form, Term.FormType))
					{
						bResolved = false; // (a form from a mod that isn't loaded: this alternative can't hold)
					}
					Terms.Add(Term);
				}
				if (bExclude) { if (bResolved) Out.None.Append(Terms); }
				else if (bResolved && Terms.Num()) Out.Any.Add(MoveTemp(Terms));
			}
			// Every alternative named something that isn't loaded: the line can't pick anyone.
			if (!bStrings && Out.Any.IsEmpty() && Alternatives.ContainsByPredicate([](const FString& A) { return !A.TrimStart().StartsWith(TEXT("-")); })) bDrop = true;
		};
		ParseFilter(In.Fields[0], true, Rule.Strings);
		ParseFilter(In.Fields[1], false, Rule.Forms);
		if (bDrop) continue;

		// Level "min/max" (skill levels "N(min/max)" aren't read).
		if (!In.Fields[2].IsEmpty())
		{
			FString Min, Max;
			if (In.Fields[2].Contains(TEXT("("))) Problem(In, TEXT("skill level filter not applied"));
			else if (In.Fields[2].Split(TEXT("/"), &Min, &Max)) { Rule.MinLevel = FCString::Atoi(*Min); Rule.MaxLevel = FCString::Atoi(*Max); }
			else Rule.MinLevel = FCString::Atoi(*In.Fields[2]);
		}
		TArray<FString> Traits;
		In.Fields[3].ParseIntoArray(Traits, TEXT("/"), true);
		for (FString Trait : Traits)
		{
			Trait.TrimStartAndEndInline();
			const bool bNot = Trait.RemoveFromStart(TEXT("-"));
			const uint8 Want = bNot ? 2 : 1;
			if (Trait == TEXT("M")) Rule.Sex = 1;
			else if (Trait == TEXT("F")) Rule.Sex = 2;
			else if (Trait == TEXT("U")) Rule.Unique = Want;
			else if (Trait == TEXT("S")) Rule.Summonable = Want;
			else if (Trait == TEXT("L")) Rule.Leveled = Want;
			else if (!Trait.IsEmpty()) Problem(In, FString::Printf(TEXT("trait '%s' not applied"), *Trait));
		}
		if (!In.Fields[4].IsEmpty())
		{
			FString A, B;
			if (In.Fields[4].Split(TEXT("-"), &A, &B)) { Rule.CountMin = FCString::Atoi(*A); Rule.CountMax = FCString::Atoi(*B); }
			else Rule.CountMin = Rule.CountMax = FCString::Atoi(*In.Fields[4]);
			Rule.CountMin = FMath::Max(1, Rule.CountMin);
			Rule.CountMax = FMath::Max(Rule.CountMin, Rule.CountMax);
		}
		if (!In.Fields[5].IsEmpty()) Rule.Chance = FMath::Clamp(FCString::Atof(*In.Fields[5]), 0.f, 100.f);
		Rules.Add(MoveTemp(Rule));
	}
	Rules.StableSort([](const FRule& A, const FRule& B) { return KindOrder(A.Kind) < KindOrder(B.Kind); });
}

bool FSpidDistributor::Matches(const FRule& Rule, const FNpc& Npc) const
{
	auto Holds = [&Npc](const FTerm& T) -> bool
	{
		if (!T.Text.IsEmpty())
		{
			if (T.bWildcard) return Npc.EditorId.Contains(T.Text);
			if (Npc.EditorId.Equals(T.Text, ESearchCase::IgnoreCase)) return true;
			return !T.Form.IsNull() && Npc.Keywords.Contains(T.Form);
		}
		switch (T.FormType)
		{
		case MakeTag("FACT"): return Npc.Factions.Contains(T.Form);
		case MakeTag("RACE"): return Npc.Race == T.Form;
		case MakeTag("KYWD"): return Npc.Keywords.Contains(T.Form);
		case MakeTag("CLAS"): return Npc.Class == T.Form;
		case MakeTag("CSTY"): return Npc.CombatStyle == T.Form;
		case MakeTag("OTFT"): return Npc.Outfit == T.Form;
		case MakeTag("PERK"): return Npc.Perks.Contains(T.Form);
		case MakeTag("VTYP"): return Npc.Voice == T.Form;
		case MakeTag("NPC_"): return Npc.Form == T.Form;
		default: return false;
		}
	};
	auto Passes = [&Holds](const FFilter& F) -> bool
	{
		for (const FTerm& T : F.None) if (Holds(T)) return false;
		if (F.Any.IsEmpty()) return true;
		for (const TArray<FTerm>& All : F.Any)
		{
			bool bAll = true;
			for (const FTerm& T : All) bAll &= Holds(T);
			if (bAll) return true;
		}
		return false;
	};
	if (!Passes(Rule.Strings) || !Passes(Rule.Forms)) return false;
	const bool bLevelMult = (Npc.Flags & 0x80) != 0;
	if (!bLevelMult && (Rule.MinLevel || Rule.MaxLevel))
	{
		if (Npc.Level < Rule.MinLevel || (Rule.MaxLevel && Npc.Level > Rule.MaxLevel)) return false;
	}
	if (Rule.Sex && ((Npc.Flags & 0x1) != 0) != (Rule.Sex == 2)) return false;
	if (Rule.Unique && ((Npc.Flags & 0x20) != 0) != (Rule.Unique == 1)) return false;
	if (Rule.Summonable && ((Npc.Flags & 0x4000) != 0) != (Rule.Summonable == 1)) return false;
	if (Rule.Leveled && bLevelMult != (Rule.Leveled == 1)) return false;
	if (Rule.Chance < 100.f)
	{
		// Rolled per NPC, the same way on every machine and every load.
		const uint32 Hash = HashCombine(GetTypeHash(Npc.Form.Plugin.ToString().ToLower()), HashCombine(::GetTypeHash(Npc.Form.LocalId), ::GetTypeHash(Rule.Index)));
		if (float(Hash % 10000u) >= Rule.Chance * 100.f) return false;
	}
	return true;
}

void FSpidDistributor::Apply(const FFormDatabase& Database, FRecordData& R) const
{
	if (Rules.IsEmpty() || R.Type != MakeTag("NPC_") || R.IsDeleted()) return;
	if (R.Form == FFormKey(FName(TEXT("Fallout4.esm")), 0x7)) return; // (the player gets nothing distributed)

	FNpc Npc;
	auto Describe = [&]()
	{
		Npc = FNpc();
		Npc.Form = R.Form;
		Npc.EditorId = R.GetString(MakeTag("EDID"));
		auto AddForms = [](uint32 Tag, TSet<FFormKey>& Into, const FRecordData& From)
		{
			const TConstArrayView<uint8> B = From.Get(Tag);
			for (int32 At = 0; At + 4 <= B.Num(); At += 4) { uint32 Id = 0; FMemory::Memcpy(&Id, B.GetData() + At, 4); Into.Add(From.ResolveFormId(Id)); }
		};
		AddForms(MakeTag("KWDA"), Npc.Keywords, R);
		Npc.Race = R.GetFormKey(MakeTag("RNAM"));
		FRecordData Race;
		FString Error;
		if (!Npc.Race.IsNull() && Database.Read(Npc.Race, Race, Error)) AddForms(MakeTag("KWDA"), Npc.Keywords, Race);
		for (int32 i = 0; i < R.Count(MakeTag("SNAM")); ++i) { uint32 Id = 0; if (R.Read(MakeTag("SNAM"), 0, Id, i) && Id) Npc.Factions.Add(R.ResolveFormId(Id)); }
		for (int32 i = 0; i < R.Count(MakeTag("PRKR")); ++i) { uint32 Id = 0; if (R.Read(MakeTag("PRKR"), 0, Id, i) && Id) Npc.Perks.Add(R.ResolveFormId(Id)); }
		Npc.Class = R.GetFormKey(MakeTag("CNAM"));
		Npc.CombatStyle = R.GetFormKey(MakeTag("ZNAM"));
		Npc.Outfit = R.GetFormKey(MakeTag("DOFT"));
		Npc.Voice = R.GetFormKey(MakeTag("VTCK"));
		R.Read(MakeTag("ACBS"), 0, Npc.Flags);
		uint16 Level = 0;
		if (R.Read(MakeTag("ACBS"), 6, Level)) Npc.Level = Level;
	};
	Describe();

	for (const FRule& Rule : Rules)
	{
		if (!Matches(Rule, Npc)) continue;
		FRecordEdit E(R);
		const TArray<FSpidAdd> Add = { { Rule.Form } };
		switch (Rule.Kind)
		{
		case EKind::Keyword:
			E.AddToFormArray(MakeTag("KWDA"), MakeTag("KSIZ"), Add);
			break;
		case EKind::Spell:
			E.AddFormFields(MakeTag("SPLO"), MakeTag("SPCT"), Add);
			break;
		case EKind::Faction:
		case EKind::Perk:
		{
			// SNAM: faction, rank (s8). PRKR: perk, rank (u8).
			const bool bFaction = Rule.Kind == EKind::Faction;
			if (bFaction ? Npc.Factions.Contains(Rule.Form) : Npc.Perks.Contains(Rule.Form)) break;
			const uint32 Id = E.Encode(Rule.Form);
			if (!Id) break;
			TArray<uint8> B(reinterpret_cast<const uint8*>(&Id), 4);
			B.Add(bFaction ? 0 : 1);
			const uint32 Tag = bFaction ? MakeTag("SNAM") : MakeTag("PRKR");
			E.Fields.Insert(TPair<uint32, TArray<uint8>>(Tag, MoveTemp(B)), E.InsertAfterLast(Tag));
			E.bChanged = true;
			if (!bFaction) E.SetCount(MakeTag("PRKZ"), Tag, 4);
			break;
		}
		case EKind::Item:
		{
			const uint32 Id = E.Encode(Rule.Form);
			if (!Id) break;
			int32 Count = Rule.CountMin;
			if (Rule.CountMax > Rule.CountMin) Count += int32(HashCombine(GetTypeHash(R.Form), ::GetTypeHash(Rule.Index)) % uint32(Rule.CountMax - Rule.CountMin + 1));
			TArray<uint8> B(reinterpret_cast<const uint8*>(&Id), 4);
			B.Append(reinterpret_cast<const uint8*>(&Count), 4);
			E.Fields.Insert(TPair<uint32, TArray<uint8>>(MakeTag("CNTO"), MoveTemp(B)), E.InsertAfterLast(MakeTag("CNTO"), MakeTag("COED")));
			E.bChanged = true;
			E.SetCount(MakeTag("COCT"), MakeTag("CNTO"), 4);
			break;
		}
		case EKind::Outfit: SpidSetForm(E, MakeTag("DOFT"), Rule.Form); break;
		case EKind::SleepOutfit: SpidSetForm(E, MakeTag("SOFT"), Rule.Form); break;
		case EKind::DeathItem: SpidSetForm(E, MakeTag("INAM"), Rule.Form); break;
		case EKind::Skin: SpidSetForm(E, MakeTag("WNAM"), Rule.Form); break;
		}
		if (E.bChanged)
		{
			E.Commit();
			Describe();
		}
	}
}
