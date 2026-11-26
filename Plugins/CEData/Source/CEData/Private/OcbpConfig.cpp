// SPDX-License-Identifier: MIT
#include "CEData/OcbpConfig.h"

namespace
{
	bool IsTrue(const FString& V) { return FCString::Atoi(*V) != 0 || V.Equals(TEXT("true"), ESearchCase::IgnoreCase); }
}

FOcbpConfig CEData::ReadOcbpConfig(const FString& Ini)
{
	FOcbpConfig Out;
	TArray<FString> Lines;
	Ini.ParseIntoArrayLines(Lines);
	FString Section, SectionLower;
	for (const FString& Raw : Lines)
	{
		FString Line = Raw.TrimStartAndEnd();
		if (Line.IsEmpty() || Line[0] == ';' || Line[0] == '#') continue;
		if (Line[0] == '[')
		{
			int32 Close;
			Section = Line.FindChar(']', Close) ? Line.Mid(1, Close - 1).TrimStartAndEnd() : Line.Mid(1);
			SectionLower = Section.ToLower();
			continue;
		}
		FString Key, Value;
		if (!Line.Split(TEXT("="), &Key, &Value)) continue;
		Key.TrimStartAndEndInline();
		Value.TrimStartAndEndInline();
		int32 Comment;
		if (Value.FindChar(';', Comment)) Value.LeftInline(Comment), Value.TrimEndInline();
		if (SectionLower == TEXT("general"))
		{
			const FString K = Key.ToLower();
			if (K == TEXT("playeronly")) Out.bPlayerOnly = IsTrue(Value);
			else if (K == TEXT("npconly")) Out.bNpcOnly = IsTrue(Value);
			else if (K == TEXT("detectarmor")) Out.bDetectArmor = IsTrue(Value);
			else if (K == TEXT("usewhitelist")) Out.bUseWhitelist = IsTrue(Value);
			else if (K == TEXT("femaleonly")) Out.bFemaleOnly = IsTrue(Value);
			else if (K == TEXT("maleonly")) Out.bMaleOnly = IsTrue(Value);
		}
		else if (SectionLower == TEXT("attach")) Out.Attach.Emplace(Key, Value.ToLower());
		else if (SectionLower == TEXT("attach.a")) Out.AttachArmored.Emplace(Key, Value.ToLower());
		else if (SectionLower == TEXT("whitelist"))
		{
			TArray<FString> Entries;
			Value.ParseIntoArray(Entries, TEXT(","));
			TArray<TPair<FString, int8>>& List = Out.Whitelist.FindOrAdd(Key.ToLower());
			for (FString Entry : Entries)
			{
				FString Race = Entry.TrimStartAndEnd(), Sex;
				int8 Which = -1;
				if (Race.Split(TEXT(":"), &Race, &Sex)) Which = Sex.TrimStartAndEnd().Equals(TEXT("female"), ESearchCase::IgnoreCase) ? 1 : Sex.TrimStartAndEnd().Equals(TEXT("male"), ESearchCase::IgnoreCase) ? 0 : -1;
				if (!Race.IsEmpty()) List.Emplace(Race.TrimStartAndEnd().ToLower(), Which);
			}
		}
		else if (SectionLower.StartsWith(TEXT("override.a:"))) Out.OverridesArmored.FindOrAdd(SectionLower.Mid(11)).Add(Key.ToLower(), FCString::Atof(*Value));
		else if (SectionLower.StartsWith(TEXT("override:"))) Out.Overrides.FindOrAdd(SectionLower.Mid(9)).Add(Key.ToLower(), FCString::Atof(*Value));
		else if (!SectionLower.IsEmpty() && Value.IsNumeric()) Out.Sections.FindOrAdd(SectionLower).Add(Key.ToLower(), FCString::Atof(*Value));
	}
	return Out;
}

bool FOcbpConfig::AppliesTo(bool bPlayer, bool bFemale) const
{
	if ((bPlayerOnly && !bPlayer) || (bNpcOnly && bPlayer)) return false;
	return !((bFemaleOnly && !bFemale) || (bMaleOnly && bFemale));
}

TArray<TPair<FString, TMap<FString, float>>> FOcbpConfig::BonesFor(const FString& RaceEditorId, bool bFemale, bool bArmored, bool bPlayer) const
{
	TArray<TPair<FString, TMap<FString, float>>> Out;
	if (!AppliesTo(bPlayer, bFemale)) return Out;
	const bool bA = bDetectArmor && bArmored && AttachArmored.Num() > 0;
	const FString Race = RaceEditorId.ToLower();
	for (const TPair<FString, FString>& Entry : bA ? AttachArmored : Attach)
	{
		const FString Bone = Entry.Key.ToLower();
		if (bUseWhitelist)
		{
			if (const TArray<TPair<FString, int8>>* List = Whitelist.Find(Bone))
			{
				const bool bListed = List->ContainsByPredicate([&](const TPair<FString, int8>& W) { return W.Key == Race && (W.Value < 0 || (W.Value == 1) == bFemale); });
				if (!bListed) continue;
			}
		}
		const TMap<FString, float>* Settings = Sections.Find(Entry.Value);
		if (!Settings) continue;
		TMap<FString, float> Values = *Settings;
		if (const TMap<FString, float>* Over = (bA ? OverridesArmored : Overrides).Find(Bone)) Values.Append(*Over);
		Out.Emplace(Entry.Key, MoveTemp(Values));
	}
	return Out;
}
