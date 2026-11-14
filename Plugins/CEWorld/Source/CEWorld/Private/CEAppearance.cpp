// SPDX-License-Identifier: MIT
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"

namespace
{
	template <typename T, typename F>
	bool ReadAs(const FCEGameData& Data, const FFormKey& Key, T& Out, F&& Decode)
	{
		FRecordData Record;
		FString Error;
		return !Key.IsNull() && Data.GetDatabase().Read(Key, Record, Error) && Decode(Record, Out);
	}
}

FCEAppearance CEWorld::AppearanceOf(const FCEGameData& Data, const FFormKey& Npc)
{
	FCEAppearance Out;
	FNpcInfo Info;
	if (ReadAs(Data, Npc, Info, &CEData::DecodeNpc))
	{
		Out.Race = Info.Race;
		Out.bFemale = Info.bFemale;
		for (const FFormKey& Part : Info.HeadParts) Out.HeadParts.Add(Part);
		Out.Weights = Info.Weights;
	}
	return Out;
}

bool CEWorld::ResolveLook(const FCEGameData& Data, const FCEAppearance& Appearance, FCEActorLook& Out, FString& OutError)
{
	Out = FCEActorLook();
	const FFormKey Race = Appearance.Race.ToKey();
	FRaceInfo RaceInfo;
	if (!ReadAs(Data, Race, RaceInfo, &CEData::DecodeRace))
	{
		OutError = FString::Printf(TEXT("race %s can't be read"), *Race.ToString());
		return false;
	}
	Out.Skeleton = Appearance.bFemale && !RaceInfo.FemaleSkeleton.IsEmpty() ? RaceInfo.FemaleSkeleton : RaceInfo.MaleSkeleton;

	// The naked body: the race's skin armour, each addon that fits the race.
	FArmorInfo Skin;
	if (ReadAs(Data, RaceInfo.Skin, Skin, &CEData::DecodeArmor))
	{
		for (const FFormKey& AddonKey : Skin.Addons)
		{
			FArmorAddonInfo Addon;
			if (ReadAs(Data, AddonKey, Addon, &CEData::DecodeArmorAddon) && Addon.FitsRace(Race))
			{
				const FString& Model = Addon.Models.For(Appearance.bFemale);
				if (!Model.IsEmpty()) Out.Body.AddUnique(Model);
			}
		}
	}

	// Head parts and the parts they bring, skipping those made for the other sex.
	TFunction<void(const FFormKey&, int32)> AddPart = [&](const FFormKey& Key, int32 Depth)
	{
		FHeadPartInfo Part;
		if (Depth > 4 || !ReadAs(Data, Key, Part, &CEData::DecodeHeadPart)) return;
		const uint8 SexFlags = Part.Flags & 0x6;
		if (SexFlags != 0 && !(SexFlags & (Appearance.bFemale ? 0x4 : 0x2))) return;
		if (!Part.Model.IsEmpty()) Out.Head.AddUnique(Part.Model);
		for (const FFormKey& Extra : Part.ExtraParts) AddPart(Extra, Depth + 1);
	};
	for (const FCEFormRef& Part : Appearance.HeadParts) AddPart(Part.ToKey(), 0);
	return true;
}
