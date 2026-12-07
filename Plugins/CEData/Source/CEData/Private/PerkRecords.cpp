// SPDX-License-Identifier: MIT
#include "CEData/PerkRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

bool CEData::DecodePerk(const FRecordData& R, FPerkRecord& Out)
{
	Out = FPerkRecord();
	if (R.Type != MakeTag("PERK")) return false;
	const uint32 Edid = MakeTag("EDID"), Desc = MakeTag("DESC"), Data = MakeTag("DATA"), Ctda = MakeTag("CTDA"), Nnam = MakeTag("NNAM"),
		Snam = MakeTag("SNAM"), Fnam = MakeTag("FNAM"), Prke = MakeTag("PRKE"), Prkc = MakeTag("PRKC"), Epft = MakeTag("EPFT"),
		Epfd = MakeTag("EPFD"), Prkf = MakeTag("PRKF");
	auto Bytes = [&R](const FRecordData::FField& F) { return R.Data.GetData() + F.Offset; };
	auto Text = [&](const FRecordData::FField& F)
	{
		const ANSICHAR* T = reinterpret_cast<const ANSICHAR*>(Bytes(F));
		int32 Length = 0;
		while (Length < F.Size && T[Length]) ++Length;
		return FString(Length, T);
	};
	auto Form = [&](const FRecordData::FField& F, int32 At = 0)
	{
		uint32 Id = 0;
		if (F.Size >= At + 4) FMemory::Memcpy(&Id, Bytes(F) + At, 4);
		return Id ? R.ResolveFormId(Id) : FFormKey();
	};
	auto Float = [&](const FRecordData::FField& F, int32 At = 0)
	{
		float V = 0.f;
		if (F.Size >= At + 4) FMemory::Memcpy(&V, Bytes(F) + At, 4);
		return V;
	};

	// The header part: up to the first effect.
	int32 i = 0;
	int32 FirstCondition = INDEX_NONE, EndConditions = INDEX_NONE;
	for (; i < R.Fields.Num() && R.Fields[i].Tag != Prke; ++i)
	{
		const FRecordData::FField& F = R.Fields[i];
		if (F.Tag == Edid) Out.EditorId = Text(F);
		else if (F.Tag == Desc) Out.DescriptionField = i;
		else if (F.Tag == Ctda) { if (FirstCondition == INDEX_NONE) FirstCondition = i; EndConditions = i + 1; }
		else if (F.Tag == Data && F.Size >= 3)
		{
			const uint8* B = Bytes(F);
			Out.bTrait = B[0] != 0;
			Out.Level = B[1];
			Out.NumRanks = FMath::Max<uint8>(1, B[2]);
			Out.bPlayable = F.Size >= 4 && B[3] != 0;
			Out.bHidden = F.Size >= 5 && B[4] != 0;
		}
		else if (F.Tag == Nnam) Out.Next = Form(F);
		else if (F.Tag == Snam) Out.Sound = Form(F);
		else if (F.Tag == Fnam) Out.Swf = Text(F);
	}
	if (FirstCondition != INDEX_NONE)
	{
		// (CIS1/CIS2 follow their CTDA.)
		int32 End = EndConditions;
		while (End < i && (R.Fields[End].Tag == MakeTag("CIS1") || R.Fields[End].Tag == MakeTag("CIS2"))) ++End;
		DecodeConditions(R, FirstCondition, End, Out.Conditions);
	}

	// Effects: PRKE, DATA, (PRKC + conditions)*, EPFT, EPFB, EPF2, EPF3, EPFD, PRKF.
	while (i < R.Fields.Num())
	{
		const FRecordData::FField& Header = R.Fields[i];
		if (Header.Tag != Prke || Header.Size < 3) { ++i; continue; }
		FPerkRecord::FEffect& E = Out.Effects.AddDefaulted_GetRef();
		E.Type = Bytes(Header)[0];
		E.Rank = Bytes(Header)[1];
		E.Priority = Bytes(Header)[2];
		int32 Tab = INDEX_NONE, TabStart = INDEX_NONE;
		auto CloseTab = [&](int32 End)
		{
			if (Tab == INDEX_NONE) return;
			if (E.Tabs.Num() <= Tab) E.Tabs.SetNum(Tab + 1);
			TArray<FCondition> Conditions;
			DecodeConditions(R, TabStart, End, Conditions);
			E.Tabs[Tab].Append(Conditions);
			Tab = INDEX_NONE;
		};
		for (++i; i < R.Fields.Num() && R.Fields[i].Tag != Prke; ++i)
		{
			const FRecordData::FField& F = R.Fields[i];
			if (F.Tag == Data)
			{
				const uint8* B = Bytes(F);
				if (E.Type == 0) { E.Form = Form(F); if (F.Size >= 6) FMemory::Memcpy(&E.Stage, B + 4, 2); }
				else if (E.Type == 1) E.Form = Form(F);
				else if (E.Type == 2 && F.Size >= 2) { E.EntryPoint = B[0]; E.Function = B[1]; }
			}
			else if (F.Tag == Prkc && F.Size >= 1)
			{
				CloseTab(i);
				Tab = FMath::Max(0, int32(int8(Bytes(F)[0])));
				TabStart = i + 1;
			}
			else if (F.Tag == Epft && F.Size >= 1)
			{
				CloseTab(i);
				E.ParamType = Bytes(F)[0];
			}
			else if (F.Tag == MakeTag("EPFB") && F.Size >= 2)
			{
				CloseTab(i);
				FMemory::Memcpy(&E.EntryId, Bytes(F), 2);
			}
			else if (F.Tag == MakeTag("EPF2"))
			{
				CloseTab(i);
				E.LabelField = i;
			}
			else if (F.Tag == MakeTag("EPF3") && F.Size >= 2)
			{
				CloseTab(i);
				FMemory::Memcpy(&E.ActivateFlags, Bytes(F), 2);
			}
			else if (F.Tag == Epfd)
			{
				CloseTab(i);
				switch (E.ParamType)
				{
				case 1: E.Value = Float(F); break;
				case 2: E.Value = Float(F); E.Value2 = Float(F, 4); break;
				case 3: case 4: case 5: E.ParamForm = Form(F); break;
				case 8: E.ParamForm = Form(F); E.Value = Float(F, 4); break;
				default: break;
				}
			}
			else if (F.Tag == Prkf)
			{
				CloseTab(i);
				++i;
				break;
			}
		}
		CloseTab(i);
	}
	return true;
}
