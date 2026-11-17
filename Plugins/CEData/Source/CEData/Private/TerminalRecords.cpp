// SPDX-License-Identifier: MIT
#include "CEData/TerminalRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

using CEData::MakeTag;

bool CEData::DecodeTerminal(const FRecordData& R, FTerminalInfo& Out)
{
	if (R.Type != MakeTag("TERM")) return false;
	Out = FTerminalInfo();
	const uint32 CTDA = MakeTag("CTDA"), CIS1 = MakeTag("CIS1"), CIS2 = MakeTag("CIS2");
	auto IsCondition = [&](uint32 Tag) { return Tag == CTDA || Tag == CIS1 || Tag == CIS2; };
	// The conditions right after field i (a body's), or anywhere before the next item (an item's).
	auto ConditionsAfter = [&](int32 i, uint32 Stop, TArray<FCondition>& Conditions)
	{
		int32 End = i + 1;
		while (End < R.Fields.Num() && R.Fields[End].Tag != Stop && (Stop || IsCondition(R.Fields[End].Tag))) ++End;
		DecodeConditions(R, i + 1, End, Conditions);
	};
	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		const FRecordData::FField& F = R.Fields[i];
		const TConstArrayView<uint8> Bytes(R.Data.GetData() + F.Offset, F.Size);
		auto U32 = [&] { uint32 V = 0; if (Bytes.Num() >= 4) FMemory::Memcpy(&V, Bytes.GetData(), 4); return V; };
		if (F.Tag == MakeTag("WNAM") && Out.Items.IsEmpty()) Out.HeaderField = i;
		else if (F.Tag == MakeTag("BTXT"))
		{
			FTerminalInfo::FBody& Body = Out.Bodies.AddDefaulted_GetRef();
			Body.TextField = i;
			ConditionsAfter(i, 0, Body.Conditions);
		}
		else if (F.Tag == MakeTag("ITXT"))
		{
			FTerminalInfo::FItem& Item = Out.Items.AddDefaulted_GetRef();
			Item.TextField = i;
			ConditionsAfter(i, MakeTag("ITXT"), Item.Conditions);
		}
		else if (!Out.Items.IsEmpty())
		{
			FTerminalInfo::FItem& Item = Out.Items.Last();
			if (F.Tag == MakeTag("ANAM") && Bytes.Num() >= 1) Item.Type = Bytes[0];
			else if (F.Tag == MakeTag("ITID") && Bytes.Num() >= 2) Item.Id = uint16(Bytes[0] | (Bytes[1] << 8));
			else if (F.Tag == MakeTag("UNAM")) Item.ShowField = i;
			else if (F.Tag == MakeTag("TNAM") && U32()) Item.Submenu = R.ResolveFormId(U32());
		}
	}
	return true;
}
