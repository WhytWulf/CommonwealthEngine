// SPDX-License-Identifier: MIT
#include "CEWorld/CEHighHeels.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "HAL/CriticalSection.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

namespace
{
	const TCHAR* HeightFolder = TEXT("f4se/plugins/hhs/");

	/** "key:section" (lower case) to value, as MCM's settings files are read. */
	void ParseSettings(const FString& Text, TMap<FString, FString>& Out)
	{
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines);
		FString Section;
		for (const FString& Raw : Lines)
		{
			const FString Line = Raw.TrimStartAndEnd();
			if (Line.IsEmpty() || Line[0] == ';' || Line[0] == '#') continue;
			if (Line[0] == '[')
			{
				Section = Line.Mid(1, Line.Len() - 2).TrimStartAndEnd().ToLower();
				continue;
			}
			FString Key, Value;
			if (!Line.Split(TEXT("="), &Key, &Value)) continue;
			int32 Comment;
			if (Value.FindChar(';', Comment)) Value.LeftInline(Comment);
			Out.Add(Key.TrimStartAndEnd().ToLower() + TEXT(":") + Section, Value.TrimStartAndEnd());
		}
	}

	TSet<FString> ParseList(const FString& Text)
	{
		TArray<FString> Parts;
		Text.ParseIntoArray(Parts, TEXT(","));
		TSet<FString> Out;
		for (FString& P : Parts)
		{
			P.TrimStartAndEndInline();
			if (!P.IsEmpty()) Out.Add(P.ToLower());
		}
		return Out;
	}

	/** Each height file's model name (lower case) to its height, per load order (they don't change while it's loaded). */
	TSharedRef<const TMap<FString, float>> HeightFiles(const FCEGameData& Data)
	{
		static FCriticalSection Lock;
		static TMap<const FCEGameData*, TSharedRef<const TMap<FString, float>>> ByData;
		FScopeLock Guard(&Lock);
		if (const TSharedRef<const TMap<FString, float>>* Found = ByData.Find(&Data)) return *Found;
		TSharedRef<TMap<FString, float>> Heights = MakeShared<TMap<FString, float>>();
		const FDataVfs& Vfs = Data.GetVfs();
		for (const FString& Path : Vfs.FindPaths(HeightFolder, TEXT(".txt")))
		{
			TArray64<uint8> Bytes;
			FString Error, Text;
			float Height = 0.f;
			if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
			FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
			if (CEWorld::ParseHeelText(Text, Height)) Heights->Add(FPaths::GetBaseFilename(Path).ToLower(), Height);
		}
		UE_LOG(LogCEWorld, Log, TEXT("High heels: %d height files"), Heights->Num());
		ByData.Add(&Data, Heights);
		return Heights;
	}
}

bool FCEHeelSettings::Allows(bool bPlayerActor, bool bFemale, const FString& RaceEditorId, bool bHumanSkeleton) const
{
	if (!bInstalled || (bPlayerActor ? !bPlayer : !bNPCs)) return false;
	if ((Gender == 1 && !bFemale) || (Gender == 2 && bFemale)) return false;
	const bool bListed = Races.Contains(RaceEditorId.ToLower());
	switch (RaceMode)
	{
	case 0: return true;
	case 1: return bListed;
	case 2: return bHumanSkeleton;
	default: return bListed || bHumanSkeleton;
	}
}

bool FCEHeelSettings::DropsIn(bool bInFurniture, TConstArrayView<FString> Keywords) const
{
	if (!bInFurniture || FurnitureMode == 0) return false;
	if (FurnitureMode == 2) return true;
	for (const FString& K : Keywords) if (FurnitureKeywords.Contains(K.ToLower())) return true;
	return false;
}

FCEHeelSettings CEWorld::ReadHeelSettings(const FCEGameData& Data)
{
	FCEHeelSettings Out;
	const FDataVfs& Vfs = Data.GetVfs();
	Out.bInstalled = Vfs.Exists(TEXT("scripts/hhs.pex"));
	if (!Out.bInstalled) return Out;
	TMap<FString, FString> Settings;
	for (const TCHAR* Path : { TEXT("mcm/config/fo4hhs/settings.ini"), TEXT("mcm/settings/fo4hhs.ini") })
	{
		TArray64<uint8> Bytes;
		FString Error, Text;
		if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
		ParseSettings(Text, Settings);
	}
	// The player's changes from the engine's mod settings menu (the game's files are never written).
	FString Changed;
	if (FFileHelper::LoadFileToString(Changed, *FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("MCM"), TEXT("Settings"), TEXT("FO4HHS.ini")))) ParseSettings(Changed, Settings);
	auto Int = [&](const TCHAR* Key, int32 Default)
	{
		const FString* V = Settings.Find(Key);
		return V && !V->IsEmpty() ? FCString::Atoi(**V) : Default;
	};
	Out.bPlayer = Int(TEXT("benableplayer:main"), 1) != 0;
	Out.bNPCs = Int(TEXT("benablenpcs:main"), 1) != 0;
	Out.Gender = Int(TEXT("igender:main"), 0);
	Out.RaceMode = Int(TEXT("irace:race"), 3);
	Out.FurnitureMode = Int(TEXT("ibehaviorfurniture:main"), 1);
	Out.bTextFiles = Int(TEXT("benabletextfile:main"), 1) != 0;
	Out.bSwimming = Int(TEXT("benableswimming:animevent"), 1) != 0;
	if (const FString* Races = Settings.Find(TEXT("srace:race"))) Out.Races = ParseList(*Races);
	if (const FString* Keywords = Settings.Find(TEXT("sfurniturekeyword:main"))) Out.FurnitureKeywords = ParseList(*Keywords);
	return Out;
}

float CEWorld::WornHeelHeight(const FCEGameData& Data, TConstArrayView<FString> Models)
{
	const TSharedRef<const TMap<FString, float>> Heights = HeightFiles(Data);
	float Best = 0.f;
	bool bAny = false;
	for (const FString& Model : Models)
	{
		const float* H = Heights->Find(FPaths::GetBaseFilename(Model).ToLower());
		if (!H) continue;
		Best = bAny ? FMath::Max(Best, *H) : *H;
		bAny = true;
	}
	return Best;
}

bool CEWorld::ParseHeelText(const FString& Text, float& OutHeight)
{
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines);
	for (const FString& Raw : Lines)
	{
		FString Key, Value;
		if (!Raw.Split(TEXT("="), &Key, &Value)) continue;
		if (!Key.TrimStartAndEnd().Equals(TEXT("height"), ESearchCase::IgnoreCase)) continue;
		Value.TrimStartAndEndInline();
		if (Value.IsEmpty() || !(FChar::IsDigit(Value[0]) || Value[0] == '-' || Value[0] == '.' || Value[0] == '+')) return false;
		OutHeight = FCString::Atof(*Value);
		return true;
	}
	return false;
}
