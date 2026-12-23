// SPDX-License-Identifier: MIT
#include "CEData/QuestRecords.h"

#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

namespace
{
	constexpr uint32 T(const char (&S)[5]) { return CEData::MakeTag(S); }

	template <typename V>
	V ReadAt(TConstArrayView<uint8> B, int32 Offset, V Default = V())
	{
		if (Offset < 0 || Offset + int32(sizeof(V)) > B.Num()) return Default;
		V Out;
		FMemory::Memcpy(&Out, B.GetData() + Offset, sizeof(V));
		return Out;
	}

	FString ZString(TConstArrayView<uint8> B)
	{
		FString Out;
		for (uint8 C : B)
		{
			if (C == 0) break;
			Out.AppendChar(TCHAR(C));
		}
		return Out;
	}
}

FRecordText CEData::ReadText(TConstArrayView<uint8> Field, bool bLocalized)
{
	FRecordText Out;
	if (bLocalized && Field.Num() == 4) Out.Id = ReadAt<uint32>(Field, 0);
	else Out.Inline = ZString(Field);
	return Out;
}

bool CEData::DecodeQuest(const FRecordData& R, bool bLocalized, FQuestRecord& Out, FString* OutError)
{
	if (R.Type != T("QUST"))
	{
		if (OutError) *OutError = TEXT("not a quest");
		return false;
	}
	Out = FQuestRecord();
	auto Field = [&R](int32 i) { return TConstArrayView<uint8>(R.Data.GetData() + R.Fields[i].Offset, R.Fields[i].Size); };
	auto Form = [&R](TConstArrayView<uint8> B, int32 Offset = 0)
	{
		const uint32 Id = ReadAt<uint32>(B, Offset);
		return Id ? R.ResolveFormId(Id) : FFormKey();
	};

	// Sections in order: header, quest conditions, stages (INDX...), objectives (QOBJ...), aliases (ANAM, then
	// ALST / ALLS / ALCS ... ALED each). Conditions belong to whatever came last.
	enum class ESection : uint8 { Header, Stage, Objective, Alias };
	ESection Section = ESection::Header;
	int32 ConditionsFrom = INDEX_NONE;
	bool bAfterNext = false;
	auto FlushConditions = [&](int32 End)
	{
		if (ConditionsFrom == INDEX_NONE) return;
		TArray<FCondition>* Target = nullptr;
		if (Section == ESection::Header) Target = bAfterNext ? &Out.EventConditions : &Out.Conditions;
		else if (Section == ESection::Stage && Out.Stages.Num() && Out.Stages.Last().LogEntries.Num()) Target = &Out.Stages.Last().LogEntries.Last().Conditions;
		else if (Section == ESection::Alias && Out.Aliases.Num()) Target = &Out.Aliases.Last().Conditions;
		if (Target) CEData::DecodeConditions(R, ConditionsFrom, End, *Target);
		ConditionsFrom = INDEX_NONE;
	};

	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		const uint32 Tag = R.Fields[i].Tag;
		const TConstArrayView<uint8> B = Field(i);
		if (Tag == T("CTDA"))
		{
			if (ConditionsFrom == INDEX_NONE) ConditionsFrom = i;
			continue;
		}
		if (Tag == T("CIS1") || Tag == T("CIS2")) continue;
		FlushConditions(i);
		switch (Tag)
		{
		case T("EDID"): Out.EditorId = ZString(B); break;
		case T("NEXT"): if (Section == ESection::Header) bAfterNext = true; break;
		case T("ENAM"): if (Section == ESection::Header) Out.EventType = ReadAt<uint32>(B, 0); break;
		case T("FULL"):
			if (Section == ESection::Header) Out.Name = ReadText(B, bLocalized);
			break;
		case T("DNAM"):
			if (Section == ESection::Header)
			{
				Out.Flags = ReadAt<uint16>(B, 0);
				Out.Priority = ReadAt<uint8>(B, 2);
				Out.Type = ReadAt<uint8>(B, 8);
			}
			break;
		case T("INDX"):
			Section = ESection::Stage;
			Out.Stages.AddDefaulted_GetRef() = { int32(ReadAt<uint16>(B, 0)), ReadAt<uint8>(B, 2), {} };
			break;
		case T("QSDT"):
			if (Section == ESection::Stage && Out.Stages.Num()) Out.Stages.Last().LogEntries.AddDefaulted_GetRef().Flags = ReadAt<uint8>(B, 0);
			break;
		case T("CNAM"):
			if (Section == ESection::Stage && Out.Stages.Num() && Out.Stages.Last().LogEntries.Num()) Out.Stages.Last().LogEntries.Last().Text = ReadText(B, bLocalized);
			break;
		case T("NAM0"):
			if (Section == ESection::Stage && Out.Stages.Num() && Out.Stages.Last().LogEntries.Num()) Out.Stages.Last().LogEntries.Last().NextQuest = Form(B);
			break;
		case T("QOBJ"):
			Section = ESection::Objective;
			Out.Objectives.AddDefaulted_GetRef().Index = int32(ReadAt<uint16>(B, 0));
			break;
		case T("NNAM"):
			if (Section == ESection::Objective && Out.Objectives.Num()) Out.Objectives.Last().Text = ReadText(B, bLocalized);
			break;
		case T("QSTA"):
			if (Section == ESection::Objective && Out.Objectives.Num()) Out.Objectives.Last().TargetAliases.Add(ReadAt<int32>(B, 0));
			break;
		case T("ALST"): case T("ALLS"): case T("ALCS"):
		{
			Section = ESection::Alias;
			// A collection is written ALCS <id>, ALMI, then ALST <same id> with the alias's name, flags and conditions:
			// that ALST goes on with the collection, it isn't another alias.
			if (Tag == T("ALST") && Out.Aliases.Num() && Out.Aliases.Last().Kind == FQuestRecord::FAlias::EKind::Collection
				&& Out.Aliases.Last().Id == ReadAt<int32>(B, 0) && Out.Aliases.Last().Name.IsEmpty())
			{
				break;
			}
			FQuestRecord::FAlias& A = Out.Aliases.AddDefaulted_GetRef();
			A.Kind = Tag == T("ALLS") ? FQuestRecord::FAlias::EKind::Location : Tag == T("ALCS") ? FQuestRecord::FAlias::EKind::Collection : FQuestRecord::FAlias::EKind::Reference;
			A.Id = ReadAt<int32>(B, 0);
			break;
		}
		case T("FNAM"):
			if (Section == ESection::Objective && Out.Objectives.Num()) Out.Objectives.Last().Flags = ReadAt<uint32>(B, 0);
			else if (Section == ESection::Alias && Out.Aliases.Num()) Out.Aliases.Last().Flags = ReadAt<uint32>(B, 0);
			break;
		default:
			if (Section != ESection::Alias || Out.Aliases.IsEmpty()) break;
			{
				FQuestRecord::FAlias& A = Out.Aliases.Last();
				switch (Tag)
				{
				case T("ALID"): A.Name = ZString(B); break;
				case T("ALFR"): A.ForcedReference = Form(B); break;
				case T("ALUA"): A.UniqueActor = Form(B); break;
				case T("ALFL"): A.SpecificLocation = Form(B); break;
				case T("ALFA"): A.LocationAlias = ReadAt<int32>(B, 0, INDEX_NONE); break;
				case T("ALRT"): A.LocationRefType = Form(B); break;
				case T("ALEQ"): A.ExternalQuest = Form(B); break;
				case T("ALEA"): A.ExternalAlias = ReadAt<int32>(B, 0, INDEX_NONE); break;
				case T("ALCO"): A.CreateObject = Form(B); break;
				case T("ALCA"): A.CreateAtAlias = int32(ReadAt<uint32>(B, 0) & 0xFFFF); break;
				case T("ALPC"): A.Packages.Add(Form(B)); break;
				case T("ALFC"): A.Factions.Add(Form(B)); break;
				case T("ALSP"): A.Spells.Add(Form(B)); break;
				case T("ALNA"): A.NearAlias = ReadAt<int32>(B, 0, INDEX_NONE); break;
				case T("ALNT"): A.NearType = ReadAt<int32>(B, 0); break;
				case T("ALFE"): A.bFromEvent = true; break;
				case T("ALFD"): A.EventMember = ReadAt<uint16>(B, 0); break;
				case T("ALDN"): A.DisplayName = ReadText(B, bLocalized); break;
				case T("KWDA"):
					for (int32 k = 0; k + 4 <= B.Num(); k += 4) A.Keywords.Add(Form(B, k));
					break;
				default: break;
				}
			}
			break;
		}
	}
	FlushConditions(R.Fields.Num());
	return true;
}

void CEData::DecodeLocationReferences(const FRecordData& R, TArray<FLocationReference>& Out)
{
	for (const uint32 Tag : { T("LCSR"), T("ACSR") })
	{
		for (int32 n = 0; n < R.Count(Tag); ++n)
		{
			const TConstArrayView<uint8> B = R.Get(Tag, n);
			for (int32 o = 0; o + 16 <= B.Num(); o += 16)
			{
				FLocationReference& L = Out.AddDefaulted_GetRef();
				auto Form = [&](int32 At) { const uint32 Id = ReadAt<uint32>(B, At); return Id ? R.ResolveFormId(Id) : FFormKey(); };
				L.RefType = Form(o);
				L.Reference = Form(o + 4);
				L.CellOrWorld = Form(o + 8);
				L.Grid = FIntPoint(ReadAt<int16>(B, o + 14), ReadAt<int16>(B, o + 12));
			}
		}
	}
}
