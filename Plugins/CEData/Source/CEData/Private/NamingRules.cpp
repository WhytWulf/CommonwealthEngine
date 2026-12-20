// SPDX-License-Identifier: MIT
#include "CEData/NamingRules.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

bool CEData::DecodeNamingRules(const FRecordData& R, FNamingRules& Out)
{
	Out = FNamingRules();
	if (R.Type != MakeTag("INNR")) return false;
	const uint32 Edid = MakeTag("EDID"), Unam = MakeTag("UNAM"), Vnam = MakeTag("VNAM"), Wnam = MakeTag("WNAM"), Kwda = MakeTag("KWDA"),
		Xnam = MakeTag("XNAM"), Ynam = MakeTag("YNAM");
	auto Bytes = [&R](const FRecordData::FField& F) { return R.Data.GetData() + F.Offset; };
	FNamingRules::FRuleset* Set = nullptr;
	FNamingRules::FName* Name = nullptr;
	for (int32 i = 0; i < R.Fields.Num(); ++i)
	{
		const FRecordData::FField& F = R.Fields[i];
		if (F.Tag == Edid)
		{
			const ANSICHAR* T = reinterpret_cast<const ANSICHAR*>(Bytes(F));
			int32 Length = 0;
			while (Length < F.Size && T[Length]) ++Length;
			Out.EditorId = FString(Length, T);
		}
		else if (F.Tag == Unam && F.Size >= 4) FMemory::Memcpy(&Out.Target, Bytes(F), 4);
		else if (F.Tag == Vnam) { Set = &Out.Rulesets.AddDefaulted_GetRef(); Name = nullptr; }
		else if (F.Tag == Wnam)
		{
			if (!Set) Set = &Out.Rulesets.AddDefaulted_GetRef();
			Name = &Set->Names.AddDefaulted_GetRef();
			Name->TextField = i;
			const ANSICHAR* T = reinterpret_cast<const ANSICHAR*>(Bytes(F));
			int32 Length = 0;
			while (Length < F.Size && T[Length]) ++Length;
			Name->Text = FString(Length, T);
		}
		else if (F.Tag == Kwda && Name)
		{
			for (int32 At = 0; At + 4 <= F.Size; At += 4)
			{
				uint32 Id = 0;
				FMemory::Memcpy(&Id, Bytes(F) + At, 4);
				if (Id) Name->Keywords.Add(R.ResolveFormId(Id));
			}
		}
		else if (F.Tag == Xnam && Name && F.Size >= 6)
		{
			Name->bHasProperty = true;
			FMemory::Memcpy(&Name->PropertyValue, Bytes(F), 4);
			Name->Property = Bytes(F)[4];
			Name->Op = Bytes(F)[5];
		}
		else if (F.Tag == Ynam && Name && F.Size >= 2) FMemory::Memcpy(&Name->Index, Bytes(F), 2);
	}
	return true;
}
