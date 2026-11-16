// SPDX-License-Identifier: MIT
#include "CEWorld/CEGameData.h"
#include "CEData/FaceBoneRegions.h"
#include "CEData/LooksMenuOverlays.h"
#include "Misc/FileHelper.h"
#include "CEData/StringTable.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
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

FString FCEGameData::GetText(const FRecordData& Record, uint32 Tag) const
{
	const TConstArrayView<uint8> Field = Record.Get(Tag);
	if (Field.IsEmpty()) return FString();
	const FLoadOrder::FEntry* Plugin = LoadOrder.Find(Record.Plugin);
	if (!Plugin || !Plugin->Header.IsLocalized() || Field.Num() != 4) return Record.GetString(Tag);
	uint32 Id = 0;
	FMemory::Memcpy(&Id, Field.GetData(), 4);
	return GetLocalizedString(Record.Plugin, Id);
}

FString FCEGameData::GetLocalizedString(FName PluginName, uint32 Id) const
{
	if (Id == 0) return FString();
	TSharedPtr<TMap<uint32, FString>> Table;
	{
		FScopeLock Lock(&StringsLock);
		if (const TSharedPtr<TMap<uint32, FString>>* Found = Strings.Find(PluginName))
		{
			Table = *Found;
		}
		else
		{
			Table = MakeShared<TMap<uint32, FString>>();
			FString Language = TEXT("en");
			FParse::Value(FCommandLine::Get(), TEXT("CELanguage="), Language);
			const TArray<FString> Paths = CEData::StringTablePaths(PluginName.ToString(), Language);
			for (int32 i = 0; i < Paths.Num(); ++i)
			{
				TArray64<uint8> Bytes;
				FString Error;
				if (!Vfs.ReadFile(Paths[i], Bytes, Error)) continue;
				if (!CEData::ParseStringTable(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), i > 0, *Table, Error))
				{
					UE_LOG(LogCEWorld, Warning, TEXT("Strings %s: %s"), *Paths[i], *Error);
				}
			}
			Strings.Add(PluginName, Table);
		}
	}
	return Table->FindRef(Id);
}

TSharedPtr<const TArray<FFaceRegion>> FCEGameData::GetFaceRegions(const FString& RaceEditorId, bool bFemale) const
{
	const FString Path = CEData::FaceRegionsPath(RaceEditorId, bFemale);
	FScopeLock Lock(&FaceRegionsLock);
	if (const TSharedPtr<const TArray<FFaceRegion>>* Found = FaceRegionFiles.Find(Path)) return *Found;
	TSharedPtr<const TArray<FFaceRegion>>& Slot = FaceRegionFiles.Add(Path);
	TArray64<uint8> Bytes;
	FString Error;
	if (!Vfs.Exists(Path) || !Vfs.ReadFile(Path, Bytes, Error)) return nullptr;
	FString Json;
	FFileHelper::BufferToString(Json, Bytes.GetData(), int32(Bytes.Num()));
	TSharedPtr<TArray<FFaceRegion>> Regions = MakeShared<TArray<FFaceRegion>>();
	if (!CEData::ParseFaceRegions(Json, *Regions, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Face regions %s: %s"), *Path, *Error);
		return nullptr;
	}
	Slot = Regions;
	return Slot;
}

const TArray<FLooksOverlay>& FCEGameData::GetLooksOverlays() const
{
	FScopeLock Lock(&OverlaysLock);
	if (Overlays) return *Overlays;
	Overlays = MakeShared<TArray<FLooksOverlay>>();
	static const FString Root = TEXT("f4se/plugins/f4ee/overlays/");
	TMap<FName, TArray<FLooksOverlay>> ByPlugin;
	for (const FString& Path : Vfs.FindPaths(Root, TEXT("/overlays.json")))
	{
		const FString Plugin = Path.Mid(Root.Len(), Path.Len() - Root.Len() - FCString::Strlen(TEXT("/overlays.json")));
		bool bLoaded = false;
		FString PluginName;
		for (int32 i = 0; i < LoadOrder.Num() && !bLoaded; ++i)
		{
			if (LoadOrder[i].Name == FName(*Plugin)) { bLoaded = true; PluginName = LoadOrder[i].Name.ToString(); }
		}
		if (!bLoaded) continue;
		TArray64<uint8> Bytes;
		FString Error, Json;
		if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Json, Bytes.GetData(), int32(Bytes.Num()));
		TArray<FLooksOverlay> List;
		if (!CEData::ParseLooksOverlays(Json, PluginName, List, Error))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Overlays %s: %s"), *Path, *Error);
			continue;
		}
		// "$key" names from the plugin's translation file.
		TMap<FString, FString> Names;
		const FString Translations = FString::Printf(TEXT("interface/translations/%s_en.txt"), *FPaths::GetBaseFilename(Plugin));
		if (Vfs.Exists(Translations) && Vfs.ReadFile(Translations, Bytes, Error)) CEData::ParseTranslations(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), Names);
		for (FLooksOverlay& O : List)
		{
			if (const FString* Name = Names.Find(O.Name)) O.Name = *Name;
			else if (O.Name.StartsWith(TEXT("$"))) O.Name.RightChopInline(1);
		}
		ByPlugin.Add(FName(*PluginName), MoveTemp(List));
	}
	for (int32 i = 0; i < LoadOrder.Num(); ++i)
	{
		if (TArray<FLooksOverlay>* List = ByPlugin.Find(LoadOrder[i].Name)) Overlays->Append(MoveTemp(*List));
	}
	UE_LOG(LogCEWorld, Log, TEXT("LooksMenu overlays: %d from %d plugins"), Overlays->Num(), ByPlugin.Num());
	return *Overlays;
}

const FLooksOverlay* FCEGameData::FindLooksOverlay(const FString& Key) const
{
	return GetLooksOverlays().FindByPredicate([&Key](const FLooksOverlay& O) { return O.Key() == Key; });
}

FString FCEGameData::GetDisplayName(const FFormKey& Form) const
{
	FRecordData Record;
	FString Error;
	if (Form.IsNull() || !Database.Read(Form, Record, Error)) return FString();
	const FString Name = GetText(Record, CEData::MakeTag("FULL"));
	return Name.IsEmpty() ? Record.GetString(CEData::MakeTag("EDID")) : Name;
}
