// SPDX-License-Identifier: MIT
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEIdleTree.h"
#include "CEData/Mo2Instance.h"
#include "CEData/PluginHeader.h"
#include "CEData/RenderRecords.h"

#include "HAL/FileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"

FCEGameData::FSource FCEGameData::FSource::FromCommandLineOrTestData()
{
	FSource Source;
	FParse::Value(FCommandLine::Get(), TEXT("CEMo2="), Source.Mo2Instance);
	FParse::Value(FCommandLine::Get(), TEXT("CEMo2Profile="), Source.Mo2Profile);
	if (Source.IsSet())
	{
		return Source;
	}
	const FString IniPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("testdata.ini"));
	if (IFileManager::Get().FileExists(*IniPath))
	{
		FConfigFile Ini;
		Ini.Read(IniPath);
		Ini.GetString(TEXT("Mo2"), TEXT("Instance"), Source.Mo2Instance);
		Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Source.Mo2Profile);
	}
	return Source;
}

TSharedPtr<FCEGameData> FCEGameData::Load(const FSource& Source, FString& OutError, TFunction<void(const FString&)> OnStatus)
{
	auto Status = [&OnStatus](const FString& S) { if (OnStatus) OnStatus(S); };
	if (!Source.IsSet())
	{
		OutError = TEXT("No game data configured (use -CEMo2=\"<MO2 instance folder>\" or TestData/testdata.ini)");
		return nullptr;
	}

	double Start = FPlatformTime::Seconds();
	Status(TEXT("Reading the mod list"));
	FMo2Instance Mo2;
	if (!FMo2Instance::Load(Source.Mo2Instance, Source.Mo2Profile, Mo2, OutError))
	{
		return nullptr;
	}
	TSharedRef<FCEGameData> Data = MakeShared<FCEGameData>();
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();

	Status(TEXT("Reading the load order"));
	TArray<FString> Implicit = FLoadOrder::BaseGamePlugins();
	Implicit.Append(Mo2.ReadCccPlugins());
	Data->LoadOrder = FLoadOrder::Build(Implicit, Mo2.ReadActivePlugins(), [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		const FString* Path = DataRoot.Find(Name.ToLower());
		if (!Path)
		{
			Err = TEXT("not found");
			return false;
		}
		return FPluginHeader::ReadFromFile(*Path, Out, Err);
	});
	Status(FString::Printf(TEXT("Indexing records in %d plugins"), Data->LoadOrder.Num()));
	if (!Data->Database.Build(Data->LoadOrder, [&](const FString& Name) { return DataRoot.FindRef(Name.ToLower()); }, OutError))
	{
		return nullptr;
	}
	const double DbTime = FPlatformTime::Seconds() - Start;

	Start = FPlatformTime::Seconds();
	TArray<FString> IniContents;
	for (const TCHAR* Name : { TEXT("Fallout4.ini"), TEXT("Fallout4Custom.ini") })
	{
		FString Content;
		if (FFileHelper::LoadFileToString(Content, *FPaths::Combine(Mo2.ProfileDir, Name)))
		{
			IniContents.Add(Content);
		}
	}
	int32 Failed = 0;
	Status(TEXT("Opening archives"));
	for (const FString& Archive : CEData::GetArchiveLoadList(IniContents, Data->LoadOrder, [&](const FString& Name) { return DataRoot.Contains(Name.ToLower()); }))
	{
		FString Error;
		if (!Data->Vfs.MountArchive(DataRoot[Archive.ToLower()], Error))
		{
			++Failed;
			UE_LOG(LogCEWorld, Warning, TEXT("%s"), *Error);
		}
	}
	Data->Vfs.SetLooseIndex(Mo2.BuildDataIndex());

	UE_LOG(LogCEWorld, Log, TEXT("Game data: %d plugins, %d forms (%.1fs); %d archives mounted, %d failed (%.1fs)"),
		Data->LoadOrder.Num(), Data->Database.NumForms(), DbTime, Data->Vfs.NumArchives(), Failed, FPlatformTime::Seconds() - Start);
	return Data;
}

const FCEIdleTree& FCEGameData::GetIdleTree() const
{
	FScopeLock Lock(&IdleTreeLock);
	if (!IdleTree)
	{
		const double Start = FPlatformTime::Seconds();
		TSharedPtr<FCEIdleTree> Tree = MakeShared<FCEIdleTree>();
		Tree->Build(Database);
		UE_LOG(LogCEWorld, Log, TEXT("Idle trees: %d idles read in %.0f ms"), Tree->Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
		IdleTree = Tree;
	}
	return *IdleTree;
}
