// SPDX-License-Identifier: MIT
#include "CEInterface.h"

#include "CEData/Mo2Instance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CommonwealthEngine.h"
#include "Engine/GameInstance.h"
#include "HAL/PlatformProcess.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace CEInterface
{
	namespace
	{
		TWeakPtr<const FCEGameData> LibraryData;
		TSharedPtr<CEUI::FSwfLibrary> Library;

		/** [Section] Key=Value lines of the user's Fallout4Prefs.ini (the MO2 profile's, else My Games'). */
		const TMap<FString, FString>& Prefs()
		{
			static TMap<FString, FString> Values;
			static bool bRead = false;
			if (bRead) return Values;
			bRead = true;
			TArray<FString> Candidates;
			const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
			FMo2Instance Instance;
			FString Error;
			if (Source.IsSet() && Source.Open(Instance, Error))
			{
				Candidates.Add(FPaths::Combine(Instance.ProfileDir, TEXT("Fallout4Prefs.ini")));
			}
			Candidates.Add(FPaths::Combine(FPlatformProcess::UserDir(), TEXT("My Games/Fallout4/Fallout4Prefs.ini")));
			for (const FString& Path : Candidates)
			{
				TArray<FString> Lines;
				if (!FFileHelper::LoadFileToStringArray(Lines, *Path)) continue;
				FString Section;
				for (const FString& Raw : Lines)
				{
					const FString Line = Raw.TrimStartAndEnd();
					if (Line.StartsWith(TEXT("[")))
					{
						Section = Line.Mid(1, Line.Len() - 2).ToLower();
						continue;
					}
					FString Key, Value;
					if (Line.Split(TEXT("="), &Key, &Value)) Values.Add(Section + TEXT(":") + Key.TrimEnd().ToLower(), Value.TrimStart());
				}
				UE_LOG(LogCommonwealth, Log, TEXT("Interface colours from %s"), *Path);
				break;
			}
			return Values;
		}

		float Pref(const TCHAR* Key, float Default)
		{
			const FString* V = Prefs().Find(Key);
			return V ? FCString::Atof(**V) : Default;
		}
	}

	TSharedPtr<CEUI::FSwfLibrary> GetLibrary(UGameInstance* Instance)
	{
		UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
		if (!Data)
		{
			return nullptr;
		}
		if (Library && LibraryData.Pin() == Data)
		{
			return Library;
		}
		TWeakPtr<const FCEGameData> Weak = Data;
		Library = MakeShared<CEUI::FSwfLibrary>([Weak](const FString& Path, TArray<uint8>& Out)
		{
			const TSharedPtr<const FCEGameData> Pinned = Weak.Pin();
			TArray64<uint8> Bytes;
			FString ReadError;
			if (!Pinned || !Pinned->GetVfs().ReadFile(Path, Bytes, ReadError) || Bytes.Num() > MAX_int32) return false;
			Out = TArray<uint8>(Bytes.GetData(), int32(Bytes.Num()));
			return true;
		});
		LibraryData = Data;
		FString Language = TEXT("en");
		FParse::Value(FCommandLine::Get(), TEXT("CELanguage="), Language);
		Library->LoadInterfaceConfig(Language);
		Library->AddTranslations(Data->GetTranslations());
		return Library;
	}

	FLinearColor GetHudColor()
	{
		return FLinearColor(Pref(TEXT("interface:ihudcolorr"), 18.f) / 255.f, Pref(TEXT("interface:ihudcolorg"), 255.f) / 255.f,
			Pref(TEXT("interface:ihudcolorb"), 21.f) / 255.f, 1.f);
	}

	FLinearColor GetPipBoyColor()
	{
		return FLinearColor(Pref(TEXT("pipboy:fpipboyeffectcolorr"), 0.08f), Pref(TEXT("pipboy:fpipboyeffectcolorg"), 1.f),
			Pref(TEXT("pipboy:fpipboyeffectcolorb"), 0.09f), 1.f);
	}
}

FString CEInterface::WithoutTags(FString Name)
{
	Name.TrimStartAndEndInline();
	while (Name.StartsWith(TEXT("[")) || Name.StartsWith(TEXT("(")) || Name.StartsWith(TEXT("{")))
	{
		const TCHAR Close = Name[0] == '[' ? ']' : Name[0] == '(' ? ')' : '}';
		int32 End;
		if (!Name.FindChar(Close, End) || End + 1 >= Name.Len()) break;
		Name = Name.Mid(End + 1).TrimStart();
	}
	// "{{{...}}}" anywhere (FIS puts the components at the end).
	for (int32 Open = Name.Find(TEXT("{{{")); Open != INDEX_NONE; Open = Name.Find(TEXT("{{{")))
	{
		const int32 Close = Name.Find(TEXT("}}}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Open);
		if (Close == INDEX_NONE) break;
		Name = (Name.Left(Open) + Name.Mid(Close + 3)).TrimStartAndEnd();
	}
	return Name;
}

FString CEInterface::PlainFromHtml(FString Text)
{
	Text.ReplaceInline(TEXT("<br>"), TEXT("\n"), ESearchCase::IgnoreCase);
	Text.ReplaceInline(TEXT("<br/>"), TEXT("\n"), ESearchCase::IgnoreCase);
	Text.ReplaceInline(TEXT("</p>"), TEXT("\n"), ESearchCase::IgnoreCase);
	// (Every tag out, quoted attributes and all: <font face='$HandwrittenFont'>.)
	FString Plain;
	Plain.Reserve(Text.Len());
	for (int32 i = 0, Depth = 0; i < Text.Len(); ++i)
	{
		if (Text[i] == TEXT('<')) ++Depth;
		else if (Text[i] == TEXT('>') && Depth > 0) --Depth;
		else if (Depth == 0) Plain.AppendChar(Text[i]);
	}
	Plain.ReplaceInline(TEXT("&lt;"), TEXT("<"));
	Plain.ReplaceInline(TEXT("&gt;"), TEXT(">"));
	Plain.ReplaceInline(TEXT("&quot;"), TEXT("\""));
	Plain.ReplaceInline(TEXT("&nbsp;"), TEXT(" "));
	Plain.ReplaceInline(TEXT("&amp;"), TEXT("&"));
	Plain.ReplaceInline(TEXT("\r"), TEXT(""));
	return Plain;
}
