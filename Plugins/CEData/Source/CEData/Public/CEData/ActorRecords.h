// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/**
 * What an actor is drawn from: its race (skeleton, naked skin), armour and its addons (the meshes each race and sex
 * wears), head parts, and the NPC's own choices. Field layouts follow public community documentation (xEdit's FO4
 * definitions). Model paths are data paths ("meshes/...").
 */

/** A model per sex, in third and first person (ARMA MOD2..MOD5). Empty where the record has none. */
struct CEDATA_API FActorModels
{
	FString Male, Female, MaleFirstPerson, FemaleFirstPerson;
	const FString& For(bool bFemale, bool bFirstPerson = false) const
	{
		const FString& Own = bFemale ? (bFirstPerson ? FemaleFirstPerson : Female) : (bFirstPerson ? MaleFirstPerson : Male);
		const FString& Other = bFemale ? (bFirstPerson ? MaleFirstPerson : Male) : (bFirstPerson ? FemaleFirstPerson : Female);
		return Own.IsEmpty() ? Other : Own;
	}
};

struct CEDATA_API FRaceInfo
{
	FString EditorId;
	/** Skin armour worn under everything (body, hands). */
	FFormKey Skin;
	/** Skeleton models (ANAM after the male / female markers). */
	FString MaleSkeleton, FemaleSkeleton;
};

struct CEDATA_API FArmorInfo
{
	FString EditorId;
	/** Biped slots covered (bit n = slot 30 + n). */
	uint32 Slots = 0;
	/** Addons (ARMA), in the order the record lists them. */
	TArray<FFormKey> Addons;
};

struct CEDATA_API FArmorAddonInfo
{
	FString EditorId;
	uint32 Slots = 0;
	FFormKey Race;
	/** Further races this addon fits. */
	TArray<FFormKey> AdditionalRaces;
	FActorModels Models;
	bool FitsRace(const FFormKey& R) const { return Race == R || AdditionalRaces.Contains(R); }
};

/** Head part kinds (HDPT PNAM). */
enum class EHeadPartType : uint8 { Misc = 0, Face = 1, Eyes = 2, Hair = 3, FacialHair = 4, Scar = 5, Eyebrows = 6, Meatcaps = 7, Teeth = 8, HeadRear = 9 };

struct CEDATA_API FHeadPartInfo
{
	FString EditorId;
	FString Model;
	EHeadPartType Type = EHeadPartType::Misc;
	/** DATA: 0x1 playable, 0x2 male, 0x4 female, 0x8 is an extra part, 0x10 solid tint, 0x20 uses body texture. */
	uint8 Flags = 0;
	/** Parts that come along with this one (HNAM): a hair's hairline, eyes' lashes. */
	TArray<FFormKey> ExtraParts;
};

struct CEDATA_API FNpcInfo
{
	FString EditorId;
	FFormKey Race;
	bool bFemale = false;
	/** Own skin armour (WNAM), overriding the race's; null for none. */
	FFormKey Skin;
	TArray<FFormKey> HeadParts;
	FFormKey DefaultOutfit;
	/** Body shape (MWGT): thin, muscular, fat (they add up to 1). */
	FVector3f Weights = FVector3f(1.f / 3.f, 1.f / 3.f, 1.f / 3.f);
};

namespace CEData
{
	CEDATA_API bool DecodeRace(const FRecordData& Record, FRaceInfo& Out);
	CEDATA_API bool DecodeArmor(const FRecordData& Record, FArmorInfo& Out);
	CEDATA_API bool DecodeArmorAddon(const FRecordData& Record, FArmorAddonInfo& Out);
	CEDATA_API bool DecodeHeadPart(const FRecordData& Record, FHeadPartInfo& Out);
	CEDATA_API bool DecodeNpc(const FRecordData& Record, FNpcInfo& Out);
}
