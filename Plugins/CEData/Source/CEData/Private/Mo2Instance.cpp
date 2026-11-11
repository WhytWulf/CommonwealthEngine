// SPDX-License-Identifier: MIT
#include "CEData/Mo2Instance.h"
#include "CEData/LoadOrder.h"
#include "CEData/DataPath.h"

#include "HAL/FileManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace
{
	/** Reads "key=value" from the [General] and [Settings] sections of ModOrganizer.ini. */
	TMap<FString, FString> ReadMo2Ini(const FString& Path)
	{
		TMap<FString, FString> Values;
		TArray<FString> Lines;
		if (!FFileHelper::LoadFileToStringArray(Lines, *Path))
		{
			return Values;
		}
		FString Section;
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.StartsWith(TEXT("[")))
			{
				Section = Line;
				continue;
			}
			FString Key, Value;
			if ((Section == TEXT("[General]") || Section == TEXT("[Settings]")) && Line.Split(TEXT("="), &Key, &Value))
			{
				Values.Add(Key.TrimEnd(), FMo2Instance::UnwrapIniValue(Value.TrimStart()));
			}
		}
		return Values;
	}

	/** Expands %BASE_DIR% and makes relative paths absolute against the base directory. */
	FString ResolveDir(const TMap<FString, FString>& Ini, const TCHAR* Key, const FString& BaseDir, const TCHAR* Default)
	{
		const FString* Value = Ini.Find(Key);
		FString Dir = Value && !Value->IsEmpty() ? *Value : FString(Default);
		Dir.ReplaceInline(TEXT("%BASE_DIR%"), *BaseDir, ESearchCase::IgnoreCase);
		if (FPaths::IsRelative(Dir))
		{
			Dir = FPaths::Combine(BaseDir, Dir);
		}
		FPaths::NormalizeDirectoryName(Dir);
		return Dir;
	}
}

FString FMo2Instance::UnwrapIniValue(const FString& Value)
{
	FString Out = Value;
	if (Out.StartsWith(TEXT("@ByteArray(")) && Out.EndsWith(TEXT(")")))
	{
		Out = Out.Mid(11, Out.Len() - 12);
	}
	Out.ReplaceInline(TEXT("\\\\"), TEXT("\\"));
	return Out;
}

bool FMo2Instance::Load(const FString& InInstanceDir, const FString& ProfileOverride, FMo2Instance& Out, FString& OutError)
{
	Out = FMo2Instance();
	Out.InstanceDir = InInstanceDir;
	FPaths::NormalizeDirectoryName(Out.InstanceDir);

	const FString IniPath = FPaths::Combine(Out.InstanceDir, TEXT("ModOrganizer.ini"));
	if (!IFileManager::Get().FileExists(*IniPath))
	{
		OutError = FString::Printf(TEXT("No ModOrganizer.ini in '%s'"), *Out.InstanceDir);
		return false;
	}
	const TMap<FString, FString> Ini = ReadMo2Ini(IniPath);

	const FString BaseDir = ResolveDir(Ini, TEXT("base_directory"), Out.InstanceDir, *Out.InstanceDir);
	Out.ModsDir = ResolveDir(Ini, TEXT("mod_directory"), BaseDir, TEXT("mods"));
	Out.OverwriteDir = ResolveDir(Ini, TEXT("overwrite_directory"), BaseDir, TEXT("overwrite"));
	const FString ProfilesDir = ResolveDir(Ini, TEXT("profiles_directory"), BaseDir, TEXT("profiles"));

	const FString* GamePath = Ini.Find(TEXT("gamePath"));
	if (!GamePath || GamePath->IsEmpty())
	{
		OutError = TEXT("ModOrganizer.ini has no gamePath");
		return false;
	}
	Out.GameDir = *GamePath;
	FPaths::NormalizeDirectoryName(Out.GameDir);

	const FString* Selected = Ini.Find(TEXT("selected_profile"));
	Out.ProfileName = !ProfileOverride.IsEmpty() ? ProfileOverride : (Selected ? *Selected : FString());
	Out.ProfileDir = FPaths::Combine(ProfilesDir, Out.ProfileName);
	if (Out.ProfileName.IsEmpty() || !IFileManager::Get().DirectoryExists(*Out.ProfileDir))
	{
		OutError = FString::Printf(TEXT("Profile '%s' not found in '%s'"), *Out.ProfileName, *ProfilesDir);
		return false;
	}

	// modlist.txt: highest priority at the top. '+' enabled, '-' disabled, '*' unmanaged (DLC etc.).
	TArray<FString> Lines;
	FFileHelper::LoadFileToStringArray(Lines, *FPaths::Combine(Out.ProfileDir, TEXT("modlist.txt")));
	for (FString Line : Lines)
	{
		Line.TrimStartAndEndInline();
		if (Line.StartsWith(TEXT("+")) && !Line.EndsWith(TEXT("_separator")))
		{
			Out.EnabledMods.Add(Line.RightChop(1));
		}
	}
	return true;
}

FString FMo2Instance::GameDataDir() const
{
	return FPaths::Combine(GameDir, TEXT("Data"));
}

TArray<FString> FMo2Instance::ReadActivePlugins() const
{
	FString Content;
	FFileHelper::LoadFileToString(Content, *FPaths::Combine(ProfileDir, TEXT("plugins.txt")));
	return FLoadOrder::ParsePluginsTxt(Content);
}

TArray<FString> FMo2Instance::ReadCccPlugins() const
{
	FString Content;
	FFileHelper::LoadFileToString(Content, *FPaths::Combine(GameDir, TEXT("Fallout4.ccc")));
	return FLoadOrder::ParseCccFile(Content);
}

TMap<FString, FString> FMo2Instance::BuildDataIndex() const
{
	TArray<FString> Dirs;
	Dirs.Add(GameDataDir());
	for (int32 i = EnabledMods.Num() - 1; i >= 0; --i)
	{
		Dirs.Add(FPaths::Combine(ModsDir, EnabledMods[i]));
	}
	Dirs.Add(OverwriteDir);

	TMap<FString, FString> Index;
	for (const FString& Dir : Dirs)
	{
		const FString Prefix = Dir + TEXT("/");
		IFileManager::Get().IterateDirectoryRecursively(*Dir, [&](const TCHAR* Path, bool bIsDirectory)
		{
			if (!bIsDirectory)
			{
				FString Full(Path);
				FPaths::NormalizeFilename(Full);
				if (Full.StartsWith(Prefix, ESearchCase::IgnoreCase))
				{
					Index.Add(CEData::NormalizeDataPath(Full.RightChop(Prefix.Len())), Full);
				}
			}
			return true;
		});
	}
	return Index;
}

TMap<FString, FString> FMo2Instance::BuildDataRootIndex() const
{
	// Fill from lowest priority to highest so later writes win.
	TArray<FString> Dirs;
	Dirs.Add(GameDataDir());
	for (int32 i = EnabledMods.Num() - 1; i >= 0; --i)
	{
		Dirs.Add(FPaths::Combine(ModsDir, EnabledMods[i]));
	}
	Dirs.Add(OverwriteDir);

	TMap<FString, FString> Index;
	for (const FString& Dir : Dirs)
	{
		TArray<FString> Files;
		IFileManager::Get().FindFiles(Files, *FPaths::Combine(Dir, TEXT("*")), true, false);
		for (const FString& File : Files)
		{
			Index.Add(File.ToLower(), FPaths::Combine(Dir, File));
		}
	}
	return Index;
}
