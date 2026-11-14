// SPDX-License-Identifier: MIT
#include "CEData/ActorRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"

using CEData::MakeTag;

namespace
{
	FString ModelPath(const FRecordData& R, uint32 Tag)
	{
		const FString Path = R.GetString(Tag);
		return Path.IsEmpty() ? FString() : CEData::MeshDataPath(Path);
	}

	/** The fields in record order, for records whose meaning depends on what came before (RACE's sex markers). */
	template <typename F>
	void ForEachField(const FRecordData& R, F&& Visit)
	{
		for (const FRecordData::FField& Field : R.Fields)
		{
			Visit(Field.Tag, TConstArrayView<uint8>(R.Data.GetData() + Field.Offset, Field.Size));
		}
	}

	FString StringOf(TConstArrayView<uint8> Bytes)
	{
		FString Out;
		for (const uint8 C : Bytes)
		{
			if (C == 0) break;
			Out.AppendChar(TCHAR(C));
		}
		return Out;
	}

	uint32 FirstWord(TConstArrayView<uint8> Bytes)
	{
		uint32 V = 0;
		if (Bytes.Num() >= 4) FMemory::Memcpy(&V, Bytes.GetData(), 4);
		return V;
	}
}

bool CEData::DecodeRace(const FRecordData& R, FRaceInfo& Out)
{
	if (R.Type != MakeTag("RACE")) return false;
	Out = FRaceInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Skin = R.GetFormKey(MakeTag("WNAM"));
	// MNAM / FNAM are empty markers: the ANAM (skeleton) after each belongs to that sex.
	int32 Sex = -1;
	ForEachField(R, [&](uint32 Tag, TConstArrayView<uint8> Bytes)
	{
		if (Tag == MakeTag("MNAM") && Bytes.Num() == 0) Sex = 0;
		else if (Tag == MakeTag("FNAM") && Bytes.Num() == 0) Sex = 1;
		else if (Tag == MakeTag("ANAM") && Sex >= 0)
		{
			const FString Path = StringOf(Bytes);
			FString& Target = Sex == 0 ? Out.MaleSkeleton : Out.FemaleSkeleton;
			if (Target.IsEmpty() && !Path.IsEmpty()) Target = CEData::MeshDataPath(Path);
		}
	});
	return true;
}

bool CEData::DecodeArmor(const FRecordData& R, FArmorInfo& Out)
{
	if (R.Type != MakeTag("ARMO")) return false;
	Out = FArmorInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	R.Read(MakeTag("BOD2"), 0, Out.Slots);
	// Armatures: INDX (addon index) then MODL (the ARMA form).
	for (int32 i = 0; i < R.Count(MakeTag("MODL")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("MODL"), 0, Id, i) && Id != 0) Out.Addons.Add(R.ResolveFormId(Id));
	}
	return true;
}

bool CEData::DecodeArmorAddon(const FRecordData& R, FArmorAddonInfo& Out)
{
	if (R.Type != MakeTag("ARMA")) return false;
	Out = FArmorAddonInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	R.Read(MakeTag("BOD2"), 0, Out.Slots);
	Out.Race = R.GetFormKey(MakeTag("RNAM"));
	Out.Models.Male = ModelPath(R, MakeTag("MOD2"));
	Out.Models.Female = ModelPath(R, MakeTag("MOD3"));
	Out.Models.MaleFirstPerson = ModelPath(R, MakeTag("MOD4"));
	Out.Models.FemaleFirstPerson = ModelPath(R, MakeTag("MOD5"));
	for (int32 i = 0; i < R.Count(MakeTag("MODL")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("MODL"), 0, Id, i) && Id != 0) Out.AdditionalRaces.Add(R.ResolveFormId(Id));
	}
	return true;
}

bool CEData::DecodeHeadPart(const FRecordData& R, FHeadPartInfo& Out)
{
	if (R.Type != MakeTag("HDPT")) return false;
	Out = FHeadPartInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Model = ModelPath(R, MakeTag("MODL"));
	R.Read(MakeTag("DATA"), 0, Out.Flags);
	uint32 Type = 0;
	R.Read(MakeTag("PNAM"), 0, Type);
	Out.Type = Type <= 9 ? EHeadPartType(Type) : EHeadPartType::Misc;
	for (int32 i = 0; i < R.Count(MakeTag("HNAM")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("HNAM"), 0, Id, i) && Id != 0) Out.ExtraParts.Add(R.ResolveFormId(Id));
	}
	return true;
}

bool CEData::DecodeNpc(const FRecordData& R, FNpcInfo& Out)
{
	if (R.Type != MakeTag("NPC_")) return false;
	Out = FNpcInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	uint32 Flags = 0;
	R.Read(MakeTag("ACBS"), 0, Flags);
	Out.bFemale = (Flags & 0x1) != 0;
	Out.Race = R.GetFormKey(MakeTag("RNAM"));
	Out.Skin = R.GetFormKey(MakeTag("WNAM"));
	Out.DefaultOutfit = R.GetFormKey(MakeTag("DOFT"));
	for (int32 i = 0; i < R.Count(MakeTag("PNAM")); ++i)
	{
		uint32 Id = 0;
		if (R.Read(MakeTag("PNAM"), 0, Id, i) && Id != 0) Out.HeadParts.Add(R.ResolveFormId(Id));
	}
	FVector3f W;
	if (R.Read(MakeTag("MWGT"), 0, W)) Out.Weights = W;
	return true;
}
