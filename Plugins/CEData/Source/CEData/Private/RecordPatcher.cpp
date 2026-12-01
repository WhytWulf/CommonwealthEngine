// SPDX-License-Identifier: MIT
#include "CEData/RecordPatcher.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

using CEData::MakeTag;

namespace
{
	FString Lower(const FString& S) { return S.ToLower(); }

	/** The record types a config folder patches. */
	TArray<uint32> TypesOf(const FString& Type)
	{
		const FString T = Lower(Type);
		if (T == TEXT("ammo")) return { MakeTag("AMMO") };
		if (T == TEXT("armor")) return { MakeTag("ARMO") };
		if (T == TEXT("formlist")) return { MakeTag("FLST") };
		if (T == TEXT("ingestible")) return { MakeTag("ALCH") };
		if (T == TEXT("leveledlist")) return { MakeTag("LVLI"), MakeTag("LVLN"), MakeTag("CONT") };
		if (T == TEXT("misc")) return { MakeTag("MISC") };
		if (T == TEXT("npc")) return { MakeTag("NPC_") };
		if (T == TEXT("objectmodification")) return { MakeTag("OMOD") };
		if (T == TEXT("race")) return { MakeTag("RACE") };
		if (T == TEXT("weapon")) return { MakeTag("WEAP") };
		return {};
	}

	/** A config file outside the type folders: its type from the filter its line starts with. */
	FString TypeFromFilter(const FString& Key)
	{
		static const TPair<const TCHAR*, const TCHAR*> Map[] = {
			{ TEXT("filterbyammos"), TEXT("ammo") }, { TEXT("filterbyarmors"), TEXT("armor") },
			{ TEXT("filterbyformlists"), TEXT("formList") }, { TEXT("filterbyalchs"), TEXT("ingestible") },
			{ TEXT("filterbylls"), TEXT("leveledList") }, { TEXT("filterbycontainers"), TEXT("leveledList") },
			{ TEXT("filterbyhascomponent"), TEXT("misc") }, { TEXT("filterbynpcs"), TEXT("npc") },
			{ TEXT("filterbyomod"), TEXT("objectModification") }, { TEXT("filterbyattachpoint"), TEXT("objectModification") },
			{ TEXT("filterbyraces"), TEXT("race") }, { TEXT("filterbyweapons"), TEXT("weapon") },
		};
		const FString K = Lower(Key);
		for (const auto& Pair : Map) if (K == Pair.Key) return Pair.Value;
		return FString();
	}

	TArray<FString> SplitList(const FString& Value, const TCHAR* Separator = TEXT(","))
	{
		TArray<FString> Parts;
		Value.ParseIntoArray(Parts, Separator, true);
		for (FString& P : Parts) P.TrimStartAndEndInline();
		Parts.RemoveAll([](const FString& P) { return P.IsEmpty(); });
		return Parts;
	}

	bool IsNone(const FString& Value)
	{
		const FString V = Value.TrimStartAndEnd();
		return V.IsEmpty() || V.Equals(TEXT("none"), ESearchCase::IgnoreCase);
	}

	/** A record's fields as an editable list; Commit writes them back (only if something changed). */
	struct FRecordEdit
	{
		FRecordData& R;
		TArray<TPair<uint32, TArray<uint8>>> Fields;
		bool bChanged = false;

		explicit FRecordEdit(FRecordData& In) : R(In)
		{
			for (const FRecordData::FField& F : R.Fields)
			{
				Fields.Emplace(F.Tag, TArray<uint8>(R.Data.GetData() + F.Offset, F.Size));
			}
		}

		int32 Find(uint32 Tag) const
		{
			return Fields.IndexOfByPredicate([Tag](const TPair<uint32, TArray<uint8>>& F) { return F.Key == Tag; });
		}
		int32 Num(uint32 Tag) const
		{
			int32 N = 0;
			for (const auto& F : Fields) N += F.Key == Tag;
			return N;
		}
		/** Where a new field of a repeated kind goes: after the last one (and the extra data following it). */
		int32 InsertAfterLast(uint32 Tag, uint32 Extra = 0) const
		{
			int32 At = INDEX_NONE;
			for (int32 i = 0; i < Fields.Num(); ++i) if (Fields[i].Key == Tag) At = i;
			if (At == INDEX_NONE) return Fields.Num();
			++At;
			while (Extra && At < Fields.Num() && Fields[At].Key == Extra) ++At;
			return At;
		}

		/** A form as a form ID inside this record. A plugin the record's file doesn't list as a master is listed after
		 *  the file itself (which is listed too, so its own IDs keep meaning it). 0 if the list is full. */
		uint32 Encode(const FFormKey& Key)
		{
			int32 Index = R.Masters.IndexOfByKey(Key.Plugin);
			if (Index == INDEX_NONE && Key.Plugin == R.Plugin) Index = R.Masters.Num();
			if (Index == INDEX_NONE)
			{
				if (!R.Masters.Contains(R.Plugin)) R.Masters.Add(R.Plugin);
				Index = R.Masters.Add(Key.Plugin);
			}
			return Index < 0xFF ? (uint32(Index) << 24) | (Key.LocalId & 0xFFFFFF) : 0;
		}
		FFormKey Decode(uint32 Raw) const { return R.ResolveFormId(Raw); }

		static uint32 U32(const TArray<uint8>& B, int32 At) { uint32 V = 0; if (At >= 0 && At + 4 <= B.Num()) FMemory::Memcpy(&V, B.GetData() + At, 4); return V; }
		template <typename T>
		bool Set(uint32 Tag, int32 Offset, const T& Value)
		{
			const int32 I = Find(Tag);
			if (I == INDEX_NONE || Offset + int32(sizeof(T)) > Fields[I].Value.Num()) return false;
			FMemory::Memcpy(Fields[I].Value.GetData() + Offset, &Value, sizeof(T));
			bChanged = true;
			return true;
		}
		template <typename T>
		bool Get(uint32 Tag, int32 Offset, T& Out) const
		{
			const int32 I = Find(Tag);
			if (I == INDEX_NONE || Offset + int32(sizeof(T)) > Fields[I].Value.Num()) return false;
			FMemory::Memcpy(&Out, Fields[I].Value.GetData() + Offset, sizeof(T));
			return true;
		}
		/** A count field kept in step with the fields it counts (added before the first of them if missing). */
		void SetCount(uint32 CountTag, uint32 Tag, int32 Bytes)
		{
			const uint32 N = uint32(Num(Tag));
			TArray<uint8> Value;
			Value.SetNumZeroed(Bytes);
			FMemory::Memcpy(Value.GetData(), &N, FMath::Min(Bytes, 4));
			const int32 I = Find(CountTag);
			if (I != INDEX_NONE) Fields[I].Value = MoveTemp(Value);
			else
			{
				const int32 First = Find(Tag);
				Fields.Insert(TPair<uint32, TArray<uint8>>(CountTag, MoveTemp(Value)), First == INDEX_NONE ? Fields.Num() : First);
			}
		}

		/** Form IDs packed in one field (KWDA, APPR), with an optional count field (KSIZ). */
		void AddToFormArray(uint32 Tag, uint32 CountTag, const TArray<FRecordPatcher::FEntry>& Add)
		{
			int32 I = Find(Tag);
			TSet<FFormKey> Have;
			if (I != INDEX_NONE)
			{
				for (int32 At = 0; At + 4 <= Fields[I].Value.Num(); At += 4) Have.Add(Decode(U32(Fields[I].Value, At)));
			}
			TArray<uint8> Extra;
			for (const FRecordPatcher::FEntry& E : Add)
			{
				if (Have.Contains(E.Form)) continue;
				const uint32 Id = Encode(E.Form);
				if (!Id) continue;
				Have.Add(E.Form);
				Extra.Append(reinterpret_cast<const uint8*>(&Id), 4);
			}
			if (Extra.IsEmpty()) return;
			if (I == INDEX_NONE)
			{
				I = Fields.Num();
				if (CountTag)
				{
					const int32 C = Find(CountTag);
					if (C != INDEX_NONE) I = C + 1;
				}
				Fields.Insert(TPair<uint32, TArray<uint8>>(Tag, TArray<uint8>()), I);
			}
			Fields[I].Value.Append(Extra);
			bChanged = true;
			if (CountTag)
			{
				const uint32 N = uint32(Fields[I].Value.Num() / 4);
				const int32 C = Find(CountTag);
				TArray<uint8> Value(reinterpret_cast<const uint8*>(&N), 4);
				if (C != INDEX_NONE) Fields[C].Value = Value;
				else Fields.Insert(TPair<uint32, TArray<uint8>>(CountTag, Value), I);
			}
		}

		/** One form ID per field (SPLO, LNAM), skipping ones already there. */
		void AddFormFields(uint32 Tag, uint32 CountTag, const TArray<FRecordPatcher::FEntry>& Add)
		{
			TSet<FFormKey> Have;
			for (const auto& F : Fields) if (F.Key == Tag) Have.Add(Decode(U32(F.Value, 0)));
			bool bAdded = false;
			for (const FRecordPatcher::FEntry& E : Add)
			{
				if (Have.Contains(E.Form)) continue;
				const uint32 Id = Encode(E.Form);
				if (!Id) continue;
				Have.Add(E.Form);
				Fields.Insert(TPair<uint32, TArray<uint8>>(Tag, TArray<uint8>(reinterpret_cast<const uint8*>(&Id), 4)), InsertAfterLast(Tag));
				bAdded = true;
			}
			if (!bAdded) return;
			bChanged = true;
			if (CountTag) SetCount(CountTag, Tag, 4);
		}

		void Commit()
		{
			if (!bChanged) return;
			TArray<uint8> Data;
			for (const auto& F : Fields) FRecordData::AppendField(Data, F.Key, F.Value);
			R.Data = MoveTemp(Data);
			FString Error;
			R.ParseFields(Error);
		}
	};

	TArray<FFormKey> ReadKeywords(const FRecordData& R)
	{
		TArray<FFormKey> Out;
		const TConstArrayView<uint8> B = R.Get(MakeTag("KWDA"));
		for (int32 At = 0; At + 4 <= B.Num(); At += 4)
		{
			uint32 Id = 0;
			FMemory::Memcpy(&Id, B.GetData() + At, 4);
			Out.Add(R.ResolveFormId(Id));
		}
		return Out;
	}

	/** A stable pick in [Min, Max] for a form, the same on every machine and every load. */
	float PickInRange(const FFormKey& Form, float Min, float Max)
	{
		if (Max <= Min) return Min;
		const uint32 Hash = HashCombine(GetTypeHash(Form.Plugin.ToString().ToLower()), ::GetTypeHash(Form.LocalId));
		return FMath::RoundToFloat(Min + (Max - Min) * float(Hash % 10007u) / 10006.f);
	}
}

bool CEData::ParseRobCoFormRef(const FString& Text, FFormKey& Out)
{
	FString Plugin, Id;
	if (!Text.TrimStartAndEnd().Split(TEXT("|"), &Plugin, &Id, ESearchCase::CaseSensitive, ESearchDir::FromEnd)) return false;
	Plugin.TrimStartAndEndInline();
	Id.TrimStartAndEndInline();
	if (Id.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Id.RightChopInline(2);
	if (Plugin.IsEmpty() || Id.IsEmpty() || Id.Len() > 8) return false;
	for (TCHAR C : Id) if (!FChar::IsHexDigit(C)) return false;
	uint32 Value = uint32(FParse::HexNumber(*Id));
	// An id written with its load order byte: FE.. is a light plugin's slot and 12-bit id, anything else a full index.
	if (Id.Len() == 8) Value = (Value >> 24) == 0xFE ? (Value & 0xFFF) : (Value & 0xFFFFFF);
	if (!Value) return false;
	Out = FFormKey(FName(*Plugin), Value);
	return true;
}

TArray<FRobCoRule> CEData::ParseRobCoIni(const FString& Text, const FString& Type, const FString& Source, TArray<FString>* OutProblems)
{
	TArray<FRobCoRule> Out;
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines, false);
	for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
	{
		FString Line = Lines[LineIndex];
		Line.RemoveFromStart(TEXT("\xFEFF"));
		Line.TrimStartAndEndInline();
		if (Line.IsEmpty() || Line.StartsWith(TEXT("//")) || Line.StartsWith(TEXT(";")) || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT("["))) continue;

		// A value written ~like this~ (a name) may hold ':'; everything else splits on it.
		TArray<FString> Parts;
		{
			FString Current;
			bool bQuoted = false;
			for (int32 i = 0; i < Line.Len(); ++i)
			{
				const TCHAR C = Line[i];
				if (!bQuoted && C == TEXT('~') && i > 0 && Line[i - 1] == TEXT('=') && Line.Find(TEXT("~"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i + 1) != INDEX_NONE)
				{
					bQuoted = true;
				}
				else if (bQuoted && C == TEXT('~'))
				{
					bQuoted = false;
				}
				else if (!bQuoted && C == TEXT(':'))
				{
					Parts.Add(Current);
					Current.Reset();
					continue;
				}
				else
				{
					Current.AppendChar(C);
					continue;
				}
				// (the quote marks themselves are dropped)
			}
			Parts.Add(Current);
		}

		FRobCoRule Rule;
		Rule.Type = Type;
		Rule.Source = Source;
		Rule.Line = LineIndex + 1;
		bool bBad = false;
		for (const FString& Part : Parts)
		{
			FString Key, Value;
			if (!Part.Split(TEXT("="), &Key, &Value)) { bBad = true; break; }
			Key.TrimStartAndEndInline();
			if (Key.IsEmpty()) { bBad = true; break; }
			Rule.Pairs.Emplace(Key, Value.TrimStartAndEnd());
		}
		if (bBad || Rule.Pairs.IsEmpty())
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: can't read '%s'"), *Source, LineIndex + 1, *Line.Left(120)));
			continue;
		}
		if (Rule.Type.IsEmpty()) Rule.Type = TypeFromFilter(Rule.Pairs[0].Key);
		if (TypesOf(Rule.Type).IsEmpty())
		{
			if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: no record kind for '%s'"), *Source, LineIndex + 1, *Line.Left(120)));
			continue;
		}
		Out.Add(MoveTemp(Rule));
	}
	return Out;
}

void FRecordPatcher::Build(const FFormDatabase& Database, const TArray<FRobCoRule>& InRules, TArray<FString>* OutProblems)
{
	Rules.Reset();
	ByForm.Reset();
	ByType.Reset();
	auto Problem = [OutProblems](const FRobCoRule& R, const FString& What)
	{
		if (OutProblems) OutProblems->Add(FString::Printf(TEXT("%s:%d: %s"), *R.Source, R.Line, *What));
	};

	for (const FRobCoRule& In : InRules)
	{
		FRule Rule;
		Rule.Types = TypesOf(In.Type);
		const FString Type = Lower(In.Type);
		bool bDrop = false;

		// Forms of a list that are loaded; a list naming only forms that aren't loaded makes the rule pointless.
		auto Forms = [&](const FString& Value, TArray<FFormKey>& Into) -> bool
		{
			int32 Named = 0;
			for (const FString& Item : SplitList(Value))
			{
				FFormKey Key;
				if (!CEData::ParseRobCoFormRef(Item, Key)) { Problem(In, FString::Printf(TEXT("can't read form '%s'"), *Item)); continue; }
				++Named;
				if (Database.Find(Key)) Into.Add(Key);
			}
			return Named == 0 || Into.Num() > 0;
		};
		auto Entries = [&](const FString& Value, TArray<FEntry>& Into, TFunctionRef<bool(const TArray<FString>&, FEntry&)> Fill)
		{
			for (const FString& Item : SplitList(Value))
			{
				TArray<FString> Fields = SplitList(Item, TEXT("~"));
				FString FormText = Fields.Num() ? Fields[0] : FString();
				// "Plugin|id=count" (objectsToAdd, changeAVIFS)
				FString Rest;
				if (FormText.Split(TEXT("="), &FormText, &Rest)) Fields.Insert(Rest.TrimStartAndEnd(), 1);
				FEntry E;
				if (!CEData::ParseRobCoFormRef(FormText, E.Form)) { Problem(In, FString::Printf(TEXT("can't read form '%s'"), *Item)); continue; }
				if (!Database.Find(E.Form)) continue;
				if (!Fill(Fields, E)) { Problem(In, FString::Printf(TEXT("can't read '%s'"), *Item)); continue; }
				Into.Add(E);
			}
		};
		auto Int = [](const TArray<FString>& F, int32 I, int32 Default) { return F.IsValidIndex(I) && F[I].IsNumeric() ? FCString::Atoi(*F[I]) : Default; };
		auto Number = [&](const FString& Value, float& Out) -> bool
		{
			if (!Value.TrimStartAndEnd().IsNumeric()) { Problem(In, FString::Printf(TEXT("'%s' is not a number"), *Value)); return false; }
			Out = FCString::Atof(*Value);
			return true;
		};
		auto FormOp = [&](EOp Kind, const FString& Value)
		{
			FOp Op;
			Op.Kind = Kind;
			TArray<FFormKey> Keys;
			Forms(Value, Keys);
			if (Keys.IsEmpty()) return;
			Op.To = Keys[0];
			Rule.Ops.Add(Op);
		};

		for (const TPair<FString, FString>& Pair : In.Pairs)
		{
			const FString Key = Lower(Pair.Key);
			const FString& Value = Pair.Value;
			if (Key.StartsWith(TEXT("filter")))
			{
				if (IsNone(Value)) continue;
				TArray<FFormKey> Keys;
				bool bOk = true;
				if (Key == TEXT("filterbyraces") && Type == TEXT("npc")) bOk = Forms(Value, Rule.Races);
				else if (Key == TEXT("filterbykeywords")) bOk = Forms(Value, Rule.KeywordsAll);
				else if (Key == TEXT("filterbykeywordsor")) bOk = Forms(Value, Rule.KeywordsAny);
				else if (Key == TEXT("filterbykeywordsexcluded")) Forms(Value, Rule.KeywordsExcluded);
				else if (Key.EndsWith(TEXT("excluded"))) { Forms(Value, Keys); Rule.Excluded.Append(Keys); }
				else if (Key == TEXT("filterbyattachpoint")) { bOk = Forms(Value, Keys); if (Keys.Num()) Rule.AttachPoint = Keys[0]; }
				else if (Key == TEXT("filterbyhascomponent")) Rule.bHasComponent = Value.ToBool();
				else if (Key == TEXT("filterskipflags")) Rule.bSkipNonPlayable = Value.Contains(TEXT("notplayable"), ESearchCase::IgnoreCase);
				else if (Key == TEXT("filterbyarmors") || Key == TEXT("filterbyweapons") || Key == TEXT("filterbyammos") || Key == TEXT("filterbylls")
					|| Key == TEXT("filterbycontainers") || Key == TEXT("filterbyformlists") || Key == TEXT("filterbyalchs") || Key == TEXT("filterbyomod")
					|| Key == TEXT("filterbynpcs") || Key == TEXT("filterbyraces"))
				{
					bOk = Forms(Value, Keys);
					Rule.Forms.Append(Keys);
				}
				else
				{
					// A filter not understood would widen the rule to records it was never meant for.
					Problem(In, FString::Printf(TEXT("filter '%s' not supported, line skipped"), *Pair.Key));
					bDrop = true;
				}
				if (!bOk) bDrop = true; // (every form it names is missing: the real patcher would match nothing)
				continue;
			}
			if (IsNone(Value)) continue;

			FOp Op;
			if (Key == TEXT("keywordstoadd") || Key == TEXT("attachparentslotkeywordstoadd") || Key == TEXT("spellstoadd")
				|| Key == TEXT("formstoadd") || Key == TEXT("formstoremove"))
			{
				Op.Kind = Key == TEXT("keywordstoadd") ? EOp::AddKeywords : Key == TEXT("spellstoadd") ? EOp::AddSpells
					: Key == TEXT("formstoadd") ? EOp::AddForms : Key == TEXT("formstoremove") ? EOp::RemoveForms : EOp::AddAttachSlots;
				Entries(Value, Op.Entries, [](const TArray<FString>&, FEntry&) { return true; });
			}
			else if (Key == TEXT("objectstoadd"))
			{
				Op.Kind = EOp::AddObjects;
				Entries(Value, Op.Entries, [&](const TArray<FString>& F, FEntry& E) { E.Count = FMath::Max(1, Int(F, 1, 1)); return true; });
			}
			else if (Key == TEXT("addtolls"))
			{
				Op.Kind = EOp::AddToLeveledList;
				Entries(Value, Op.Entries, [&](const TArray<FString>& F, FEntry& E)
				{
					E.Level = Int(F, 1, 1);
					E.Count = FMath::Max(1, Int(F, 2, 1));
					E.ChanceNone = FMath::Clamp(Int(F, 3, 0), 0, 100);
					return true;
				});
			}
			else if (Key == TEXT("addtocontainers"))
			{
				Op.Kind = EOp::AddToContainer;
				Entries(Value, Op.Entries, [&](const TArray<FString>& F, FEntry& E) { E.Count = FMath::Max(1, Int(F, 1, 1)); return true; });
			}
			else if (Key == TEXT("changeavifs"))
			{
				Op.Kind = EOp::SetActorValues;
				Entries(Value, Op.Entries, [](const TArray<FString>& F, FEntry& E)
				{
					if (!F.IsValidIndex(1) || !F[1].IsNumeric()) return false;
					E.Min = E.Max = FCString::Atof(*F[1]);
					if (F.IsValidIndex(2) && F[2].IsNumeric()) E.Max = FCString::Atof(*F[2]);
					return true;
				});
			}
			else if (Key == TEXT("attackdamage") && Type == TEXT("ammo")) { Op.Kind = EOp::AmmoDamage; if (!Number(Value, Op.Value)) continue; }
			else if (Key == TEXT("attackdamage") && Type == TEXT("weapon")) { Op.Kind = EOp::WeaponDamage; if (!Number(Value, Op.Value)) continue; }
			else if (Key == TEXT("bashdamage")) { Op.Kind = EOp::WeaponBashDamage; if (!Number(Value, Op.Value)) continue; }
			else if (Key == TEXT("outofrangedamagemult")) { Op.Kind = EOp::WeaponOutOfRangeMult; if (!Number(Value, Op.Value)) continue; }
			else if (Key == TEXT("damageresist")) { Op.Kind = EOp::ArmorRating; if (!Number(Value, Op.Value)) continue; }
			else if (Key == TEXT("weightmultiply")) { Op.Kind = EOp::WeightMultiply; if (!Number(Value, Op.Value)) continue; }
			else if (Key == TEXT("setnewprojectile")) { FormOp(EOp::AmmoProjectile, Value); continue; }
			else if (Key == TEXT("overrideprojectile")) { FormOp(EOp::WeaponProjectile, Value); continue; }
			else if (Key == TEXT("setnewammo")) { FormOp(EOp::WeaponAmmo, Value); continue; }
			else if (Key == TEXT("fullname")) { Op.Kind = EOp::FullName; Op.Text = Value; }
			else if (Key == TEXT("changeomodpropertiesform"))
			{
				Op.Kind = EOp::OModReplaceForm;
				FString A, B;
				if (!Value.Split(TEXT("="), &A, &B) || !CEData::ParseRobCoFormRef(A, Op.From) || !CEData::ParseRobCoFormRef(B, Op.To))
				{
					Problem(In, FString::Printf(TEXT("can't read '%s'"), *Value));
					continue;
				}
				if (!Database.Find(Op.From) || !Database.Find(Op.To)) continue;
			}
			else
			{
				// (aim models, auto-calculated stats, ammo lists... nothing the engine reads yet)
				Problem(In, FString::Printf(TEXT("'%s' not applied"), *Pair.Key));
				continue;
			}
			if (Op.Kind == EOp::FullName || Op.Kind == EOp::OModReplaceForm || Op.Entries.Num() || Op.Kind >= EOp::AmmoDamage) Rule.Ops.Add(MoveTemp(Op));
		}
		if (bDrop || Rule.Ops.IsEmpty()) continue;

		const int32 Index = Rules.Add(MoveTemp(Rule));
		const FRule& Added = Rules[Index];
		const bool bOtherSelector = Added.KeywordsAll.Num() || Added.KeywordsAny.Num() || Added.Races.Num() || !Added.AttachPoint.IsNull() || Added.bHasComponent;
		if (Added.Forms.Num() && !bOtherSelector)
		{
			for (const FFormKey& Form : Added.Forms) ByForm.FindOrAdd(Form).Add(Index);
		}
		else
		{
			for (uint32 T : Added.Types) ByType.FindOrAdd(T).Add(Index);
		}
	}
}

bool FRecordPatcher::Matches(const FRule& Rule, const FRecordData& R) const
{
	if (!Rule.Types.Contains(R.Type)) return false;
	bool bSelector = false;
	bool bSelected = false;
	if (Rule.Forms.Num())
	{
		bSelector = true;
		bSelected |= Rule.Forms.Contains(R.Form);
	}
	const bool bNeedKeywords = Rule.KeywordsAll.Num() || Rule.KeywordsAny.Num() || Rule.KeywordsExcluded.Num();
	const TArray<FFormKey> Keywords = bNeedKeywords ? ReadKeywords(R) : TArray<FFormKey>();
	if (Rule.KeywordsAll.Num() || Rule.KeywordsAny.Num())
	{
		bSelector = true;
		bool bAll = true;
		for (const FFormKey& K : Rule.KeywordsAll) bAll &= Keywords.Contains(K);
		bool bAny = Rule.KeywordsAny.IsEmpty();
		for (const FFormKey& K : Rule.KeywordsAny) bAny |= Keywords.Contains(K);
		bSelected |= bAll && bAny;
	}
	if (Rule.Races.Num())
	{
		bSelector = true;
		bSelected |= Rule.Races.Contains(R.GetFormKey(MakeTag("RNAM")));
	}
	if (!Rule.AttachPoint.IsNull())
	{
		bSelector = true;
		uint32 Point = 0;
		bSelected |= R.Read(MakeTag("DATA"), 16, Point) && Point && R.ResolveFormId(Point) == Rule.AttachPoint;
	}
	if (Rule.bHasComponent)
	{
		bSelector = true;
		bSelected |= R.Has(MakeTag("CVPA"));
	}
	if (bSelector && !bSelected) return false;
	if (Rule.Excluded.Contains(R.Form)) return false;
	for (const FFormKey& K : Rule.KeywordsExcluded) if (Keywords.Contains(K)) return false;
	if (Rule.bSkipNonPlayable)
	{
		uint32 WeaponFlags = 0;
		if ((R.Flags & 0x4) || (R.Type == MakeTag("WEAP") && R.Read(MakeTag("DNAM"), 48, WeaponFlags) && (WeaponFlags & 0x100000))) return false;
	}
	return true;
}

void FRecordPatcher::Apply(FRecordData& R) const
{
	if (Rules.IsEmpty() || R.IsDeleted()) return;
	TArray<int32> Candidates;
	if (const TArray<int32>* Found = ByForm.Find(R.Form)) Candidates.Append(*Found);
	if (const TArray<int32>* Found = ByType.Find(R.Type)) Candidates.Append(*Found);
	if (Candidates.IsEmpty()) return;
	Candidates.Sort();

	for (int32 i = 0; i < Candidates.Num(); ++i)
	{
		if (i && Candidates[i] == Candidates[i - 1]) continue;
		const FRule& Rule = Rules[Candidates[i]];
		if (!Matches(Rule, R)) continue;
		FRecordEdit E(R);
		for (const FOp& Op : Rule.Ops)
		{
			switch (Op.Kind)
			{
			case EOp::AddKeywords:
				E.AddToFormArray(MakeTag("KWDA"), MakeTag("KSIZ"), Op.Entries);
				break;
			case EOp::AddAttachSlots:
				if (R.Type == MakeTag("OMOD"))
				{
					// DATA: ... attach point (16), then the attach parent slots as a count (20) and form IDs.
					const int32 I = E.Find(MakeTag("DATA"));
					if (I == INDEX_NONE || E.Fields[I].Value.Num() < 24) break;
					TArray<uint8>& B = E.Fields[I].Value;
					const uint32 N = FRecordEdit::U32(B, 20);
					if (24 + int64(N) * 4 > B.Num()) break;
					TSet<FFormKey> Have;
					for (uint32 k = 0; k < N; ++k) Have.Add(E.Decode(FRecordEdit::U32(B, 24 + k * 4)));
					uint32 Count = N;
					for (const FEntry& Entry : Op.Entries)
					{
						if (Have.Contains(Entry.Form)) continue;
						const uint32 Id = E.Encode(Entry.Form);
						if (!Id) continue;
						Have.Add(Entry.Form);
						B.Insert(reinterpret_cast<const uint8*>(&Id), 4, 24 + Count * 4);
						++Count;
					}
					if (Count != N) { FMemory::Memcpy(B.GetData() + 20, &Count, 4); E.bChanged = true; }
				}
				else E.AddToFormArray(MakeTag("APPR"), 0, Op.Entries);
				break;
			case EOp::AddSpells:
				E.AddFormFields(MakeTag("SPLO"), MakeTag("SPCT"), Op.Entries);
				break;
			case EOp::AddForms:
				E.AddFormFields(MakeTag("LNAM"), 0, Op.Entries);
				break;
			case EOp::RemoveForms:
				for (int32 k = E.Fields.Num() - 1; k >= 0; --k)
				{
					if (E.Fields[k].Key != MakeTag("LNAM")) continue;
					const FFormKey Form = E.Decode(FRecordEdit::U32(E.Fields[k].Value, 0));
					if (Op.Entries.ContainsByPredicate([&](const FEntry& X) { return X.Form == Form; })) { E.Fields.RemoveAt(k); E.bChanged = true; }
				}
				break;
			case EOp::AddObjects:
			case EOp::AddToContainer:
				if (R.Type != MakeTag("NPC_") && R.Type != MakeTag("CONT")) break;
				for (const FEntry& Entry : Op.Entries)
				{
					const uint32 Id = E.Encode(Entry.Form);
					if (!Id) continue;
					TArray<uint8> B;
					B.Append(reinterpret_cast<const uint8*>(&Id), 4);
					const int32 Count = Entry.Count;
					B.Append(reinterpret_cast<const uint8*>(&Count), 4);
					E.Fields.Insert(TPair<uint32, TArray<uint8>>(MakeTag("CNTO"), MoveTemp(B)), E.InsertAfterLast(MakeTag("CNTO"), MakeTag("COED")));
					E.bChanged = true;
				}
				if (E.bChanged) E.SetCount(MakeTag("COCT"), MakeTag("CNTO"), 4);
				break;
			case EOp::AddToLeveledList:
				if (R.Type != MakeTag("LVLI") && R.Type != MakeTag("LVLN")) break;
				for (const FEntry& Entry : Op.Entries)
				{
					if (E.Num(MakeTag("LVLO")) >= 255) break;
					const uint32 Id = E.Encode(Entry.Form);
					if (!Id) continue;
					// LVLO: level (u16), 2 unused, the form, count (u16), chance none (u8), 1 unused.
					TArray<uint8> B;
					B.SetNumZeroed(12);
					const uint16 Level = uint16(FMath::Clamp(Entry.Level, 1, 0xFFFF));
					const uint16 Count = uint16(FMath::Clamp(Entry.Count, 1, 0xFFFF));
					FMemory::Memcpy(B.GetData(), &Level, 2);
					FMemory::Memcpy(B.GetData() + 4, &Id, 4);
					FMemory::Memcpy(B.GetData() + 8, &Count, 2);
					B[10] = uint8(Entry.ChanceNone);
					E.Fields.Insert(TPair<uint32, TArray<uint8>>(MakeTag("LVLO"), MoveTemp(B)), E.InsertAfterLast(MakeTag("LVLO"), MakeTag("COED")));
					E.bChanged = true;
				}
				if (E.bChanged) E.SetCount(MakeTag("LLCT"), MakeTag("LVLO"), 1);
				break;
			case EOp::SetActorValues:
			{
				// PRPS: actor value form + float, 8 bytes each.
				int32 I = E.Find(MakeTag("PRPS"));
				if (I == INDEX_NONE) I = E.Fields.Add(TPair<uint32, TArray<uint8>>(MakeTag("PRPS"), TArray<uint8>()));
				TArray<uint8>& B = E.Fields[I].Value;
				for (const FEntry& Entry : Op.Entries)
				{
					const float Value = PickInRange(R.Form, Entry.Min, Entry.Max);
					int32 At = 0;
					for (; At + 8 <= B.Num(); At += 8) if (E.Decode(FRecordEdit::U32(B, At)) == Entry.Form) break;
					if (At + 8 > B.Num())
					{
						const uint32 Id = E.Encode(Entry.Form);
						if (!Id) continue;
						At = B.AddZeroed(8);
						FMemory::Memcpy(B.GetData() + At, &Id, 4);
					}
					FMemory::Memcpy(B.GetData() + At + 4, &Value, 4);
					E.bChanged = true;
				}
				break;
			}
			case EOp::AmmoDamage:
				if (R.Type == MakeTag("AMMO")) E.Set(MakeTag("DNAM"), 8, Op.Value);
				break;
			case EOp::AmmoProjectile:
				if (R.Type == MakeTag("AMMO")) E.Set(MakeTag("DNAM"), 0, E.Encode(Op.To));
				break;
			case EOp::WeaponDamage:
				E.Set(MakeTag("DNAM"), 67, uint16(FMath::Clamp(FMath::RoundToInt(Op.Value), 0, 0xFFFF)));
				break;
			case EOp::WeaponBashDamage:
				E.Set(MakeTag("DNAM"), 55, Op.Value);
				break;
			case EOp::WeaponOutOfRangeMult:
				E.Set(MakeTag("DNAM"), 32, Op.Value);
				break;
			case EOp::WeaponAmmo:
				E.Set(MakeTag("DNAM"), 0, E.Encode(Op.To));
				break;
			case EOp::WeaponProjectile:
				E.Set(MakeTag("FNAM"), 29, E.Encode(Op.To));
				break;
			case EOp::ArmorRating:
				if (R.Type == MakeTag("ARMO")) E.Set(MakeTag("FNAM"), 0, uint16(FMath::Clamp(FMath::RoundToInt(Op.Value), 0, 0xFFFF)));
				break;
			case EOp::FullName:
			{
				// A plain string (a localized plugin's 4-byte field would be read as a string table id, so never 4 bytes).
				TArray<uint8> B;
				for (TCHAR C : Op.Text) B.Add(C < 256 ? uint8(C) : uint8('?'));
				B.Add(0);
				if (B.Num() == 4) B.Add(0);
				const int32 I = E.Find(MakeTag("FULL"));
				if (I != INDEX_NONE) E.Fields[I].Value = MoveTemp(B);
				else E.Fields.Insert(TPair<uint32, TArray<uint8>>(MakeTag("FULL"), MoveTemp(B)), FMath::Min(E.Fields.Num(), 1));
				E.bChanged = true;
				break;
			}
			case EOp::WeightMultiply:
			{
				float Weight = 0.f;
				if (E.Get(MakeTag("DATA"), 4, Weight)) E.Set(MakeTag("DATA"), 4, Weight * Op.Value);
				break;
			}
			case EOp::OModReplaceForm:
			{
				if (R.Type != MakeTag("OMOD")) break;
				const int32 I = E.Find(MakeTag("DATA"));
				if (I == INDEX_NONE) break;
				TArray<uint8>& B = E.Fields[I].Value;
				if (B.Num() < 24) break;
				// Past the attach parent slots, items and includes (as DecodeObjectMod), then 24-byte properties.
				const uint32 Includes = FRecordEdit::U32(B, 0);
				const uint32 Properties = FRecordEdit::U32(B, 4);
				int64 At = 20;
				At += 4 + int64(FRecordEdit::U32(B, int32(At))) * 4;
				At += 4 + int64(FRecordEdit::U32(B, int32(At))) * 8;
				At += int64(Includes) * 7;
				for (uint32 k = 0; k < Properties && At + 24 <= B.Num(); ++k, At += 24)
				{
					const uint8 ValueType = B[At];
					if (ValueType != 4 && ValueType != 6) continue;
					const uint32 Id = FRecordEdit::U32(B, int32(At + 12));
					if (!Id || E.Decode(Id) != Op.From) continue;
					const uint32 New = E.Encode(Op.To);
					if (!New) continue;
					FMemory::Memcpy(B.GetData() + At + 12, &New, 4);
					E.bChanged = true;
				}
				break;
			}
			}
		}
		E.Commit();
	}
}
