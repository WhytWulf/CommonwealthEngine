// SPDX-License-Identifier: MIT
#include "CEData/LooksMenuBody.h"
#include "Dom/JsonObject.h"
#include "Math/RandomStream.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

bool CEData::ParseLooksSliders(const FString& Json, const FString& Plugin, TArray<FLooksSlider>& Out, FString& OutError)
{
	TArray<TSharedPtr<FJsonValue>> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root))
	{
		OutError = FString::Printf(TEXT("not a JSON list: %s"), *Reader->GetErrorMessage());
		return false;
	}
	for (const TSharedPtr<FJsonValue>& Value : Root)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Value || !Value->TryGetObject(Object) || !Object) continue;
		FLooksSlider S;
		S.Plugin = Plugin;
		if (!(*Object)->TryGetStringField(TEXT("morph"), S.Morph) || S.Morph.IsEmpty()) continue;
		(*Object)->TryGetStringField(TEXT("name"), S.Name);
		if (S.Name.IsEmpty()) S.Name = S.Morph;
		double Number = 0;
		if ((*Object)->TryGetNumberField(TEXT("minimum"), Number)) S.Minimum = float(Number);
		if ((*Object)->TryGetNumberField(TEXT("maximum"), Number)) S.Maximum = float(Number);
		if ((*Object)->TryGetNumberField(TEXT("interval"), Number) && Number > 0) S.Interval = float(Number);
		if ((*Object)->TryGetNumberField(TEXT("gender"), Number)) S.Gender = int32(Number);
		if (S.Maximum < S.Minimum) Swap(S.Minimum, S.Maximum);
		Out.Add(MoveTemp(S));
	}
	return true;
}

namespace
{
	/** Lines without comments ('#' or ';' to the end), trimmed, empty ones dropped. */
	TArray<FString> IniLines(const FString& Text)
	{
		TArray<FString> Lines, Out;
		Text.ParseIntoArrayLines(Lines);
		for (FString& Line : Lines)
		{
			int32 At;
			if (Line.FindChar(TEXT('#'), At)) Line.LeftInline(At);
			if (Line.FindChar(TEXT(';'), At)) Line.LeftInline(At);
			Line.TrimStartAndEndInline();
			if (!Line.IsEmpty()) Out.Add(MoveTemp(Line));
		}
		return Out;
	}
}

void CEData::ParseBodyGenTemplates(const FString& Text, TMap<FString, TArray<FBodyGenMorph>>& Out)
{
	for (const FString& Line : IniLines(Text))
	{
		FString Name, Body;
		if (!Line.Split(TEXT("="), &Name, &Body)) continue;
		TArray<FString> Parts;
		Body.ParseIntoArray(Parts, TEXT(","));
		TArray<FBodyGenMorph> Morphs;
		for (const FString& Part : Parts)
		{
			FString Morph, Range;
			if (!Part.Split(TEXT("@"), &Morph, &Range)) continue;
			FBodyGenMorph M;
			M.Morph = Morph.TrimStartAndEnd();
			FString Lo, Hi;
			if (Range.Split(TEXT(":"), &Lo, &Hi)) { M.Minimum = FCString::Atof(*Lo); M.Maximum = FCString::Atof(*Hi); }
			else M.Minimum = M.Maximum = FCString::Atof(*Range);
			if (!M.Morph.IsEmpty()) Morphs.Add(MoveTemp(M));
		}
		Out.Add(Name.TrimStartAndEnd(), MoveTemp(Morphs));
	}
}

void CEData::ParseBodyGenMorphs(const FString& Text, TArray<FBodyGenRule>& Out)
{
	for (const FString& Line : IniLines(Text))
	{
		FString Who, Templates;
		if (!Line.Split(TEXT("="), &Who, &Templates)) continue;
		TArray<FString> Fields;
		Who.ParseIntoArray(Fields, TEXT("|"));
		for (FString& F : Fields) F.TrimStartAndEndInline();
		FBodyGenRule R;
		if (Fields.Num() >= 1 && Fields[0].Equals(TEXT("All"), ESearchCase::IgnoreCase))
		{
			for (int32 i = 1; i < Fields.Num(); ++i)
			{
				if (Fields[i].Equals(TEXT("Female"), ESearchCase::IgnoreCase)) R.Gender = 1;
				else if (Fields[i].Equals(TEXT("Male"), ESearchCase::IgnoreCase)) R.Gender = 0;
				else R.Race = Fields[i];
			}
		}
		else if (Fields.Num() == 2)
		{
			R.bAll = false;
			R.Plugin = Fields[0];
			R.FormId = FParse::HexNumber(*Fields[1]) & 0xFFFFFF;
		}
		else continue;
		Templates.ParseIntoArray(R.Templates, TEXT("|"));
		for (FString& T : R.Templates) T.TrimStartAndEndInline();
		R.Templates.RemoveAll([](const FString& T) { return T.IsEmpty(); });
		if (R.Templates.Num()) Out.Add(MoveTemp(R));
	}
}

TArray<TPair<FString, float>> FBodyGen::Pick(const FString& Plugin, uint32 FormId, bool bFemale, const FString& RaceEditorId, uint32 Seed) const
{
	TArray<const FString*> Pool;
	// One NPC's own rule wins (the last one, as later plugins override).
	for (int32 i = Rules.Num() - 1; i >= 0 && Pool.IsEmpty(); --i)
	{
		const FBodyGenRule& R = Rules[i];
		if (R.bAll || R.FormId != (FormId & 0xFFFFFF) || !R.Plugin.Equals(Plugin, ESearchCase::IgnoreCase)) continue;
		for (const FString& T : R.Templates) Pool.Add(&T);
	}
	if (Pool.IsEmpty())
	{
		for (const FBodyGenRule& R : Rules)
		{
			if (!R.bAll || (R.Gender >= 0 && R.Gender != (bFemale ? 1 : 0))) continue;
			if (!R.Race.IsEmpty() && !R.Race.Equals(RaceEditorId, ESearchCase::IgnoreCase)) continue;
			for (const FString& T : R.Templates) Pool.Add(&T);
		}
	}
	TArray<TPair<FString, float>> Out;
	FRandomStream Random{ static_cast<int32>(Seed) };
	// Templates a file names but doesn't define are skipped (tried in random order).
	while (Pool.Num())
	{
		const int32 Index = Random.RandRange(0, Pool.Num() - 1);
		if (const TArray<FBodyGenMorph>* Template = Templates.Find(*Pool[Index]))
		{
			for (const FBodyGenMorph& M : *Template)
			{
				const float Value = FMath::Lerp(M.Minimum, M.Maximum, Random.FRand());
				Out.Emplace(M.Morph, Value);
			}
			break;
		}
		Pool.RemoveAt(Index);
	}
	return Out;
}
