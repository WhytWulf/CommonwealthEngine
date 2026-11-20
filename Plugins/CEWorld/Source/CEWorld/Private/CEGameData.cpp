// SPDX-License-Identifier: MIT
#include "CEWorld/CEGameData.h"
#include "CEData/BaseObjectSwap.h"
#include "CEData/FaceBoneRegions.h"
#include "CEData/LooksMenuOverlays.h"
#include "CEData/LooksMenuBody.h"
#include "CEData/LooksMenuPresets.h"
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
	// The game's defaults (rewritten by every game update) first, then the profile's settings over them.
	TArray<FString> IniContents;
	for (const FString& Path : { FPaths::Combine(Mo2.GameDir, TEXT("Fallout4_Default.ini")), FPaths::Combine(Mo2.ProfileDir, TEXT("Fallout4.ini")),
		FPaths::Combine(Mo2.ProfileDir, TEXT("Fallout4Custom.ini")) })
	{
		FString Content;
		if (FFileHelper::LoadFileToString(Content, *Path))
		{
			IniContents.Add(Content);
		}
	}
	int32 Failed = 0;
	Status(TEXT("Opening archives"));
	TArray<FString> Archives = CEData::GetArchiveLoadList(IniContents, Data->LoadOrder, [&](const FString& Name) { return DataRoot.Contains(Name.ToLower()); });
	// The base game's archives, even those the ini lists don't name (an update adding archives while the profile's ini
	// still lists the old set): first, so everything listed still overrides them.
	{
		TArray<FString> Base;
		for (const TPair<FString, FString>& File : DataRoot)
		{
			if (File.Key.StartsWith(TEXT("fallout4 - ")) && File.Key.EndsWith(TEXT(".ba2"))
				&& !Archives.ContainsByPredicate([&](const FString& A) { return A.Equals(File.Key, ESearchCase::IgnoreCase); }))
			{
				Base.Add(FPaths::GetCleanFilename(File.Value));
			}
		}
		Base.Sort();
		if (Base.Num()) UE_LOG(LogCEWorld, Log, TEXT("Archives: %d base game archives not in the ini lists mounted too: %s"), Base.Num(), *FString::Join(Base, TEXT(", ")));
		Archives.Insert(Base, 0);
	}
	for (const FString& Archive : Archives)
	{
		FString Error;
		if (!Data->Vfs.MountArchive(DataRoot[Archive.ToLower()], Error))
		{
			++Failed;
			UE_LOG(LogCEWorld, Warning, TEXT("%s"), *Error);
		}
	}
	Data->Vfs.SetLooseIndex(Mo2.BuildDataIndex());
	Data->GameDataDir = Mo2.GameDataDir();

	// Base Object Swapper files (Data/*_SWAP.ini, read in name order): placed references get other bases.
	{
		TArray<FBaseSwapRule> Rules;
		TArray<FString> Problems;
		int32 Files = 0;
		for (const FString& Path : Data->Vfs.FindPaths(TEXT(""), TEXT("_swap.ini")))
		{
			if (Path.Contains(TEXT("/"))) continue;
			TArray64<uint8> Bytes;
			FString Error;
			if (!Data->Vfs.ReadFile(Path, Bytes, Error)) continue;
			FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), int32(Bytes.Num()));
			Rules.Append(CEData::ParseBaseSwapIni(FString(Text.Length(), Text.Get()), Path, &Problems));
			++Files;
		}
		if (Rules.Num())
		{
			TSharedRef<FBaseObjectSwapper> Swapper = MakeShared<FBaseObjectSwapper>();
			Swapper->Build(Data->Database, Rules, &Problems);
			UE_LOG(LogCEWorld, Log, TEXT("Base object swaps: %d of %d rules from %d files apply (%d lines skipped)"), Swapper->NumRules(), Rules.Num(), Files, Problems.Num());
			for (int32 i = 0; i < FMath::Min(Problems.Num(), 20); ++i) UE_LOG(LogCEWorld, Verbose, TEXT("Base object swaps: %s"), *Problems[i]);
			if (!Swapper->IsEmpty()) Data->Database.SetBaseObjectSwapper(Swapper);
		}
	}

	// Everything left out or read in part, so a broken load order explains itself instead of failing.
	for (const FLoadOrderIssue& Issue : Data->LoadOrder.GetIssues())
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Load order: %s left out: %s"), *Issue.Plugin, *Issue.Message);
	}
	for (const FString& Issue : Data->Database.GetScanIssues())
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Load order: read in part: %s"), *Issue);
	}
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

FString FCEGameData::GetFieldText(const FRecordData& Record, int32 Field) const
{
	if (!Record.Fields.IsValidIndex(Field)) return FString();
	const FRecordData::FField& F = Record.Fields[Field];
	const uint8* Bytes = Record.Data.GetData() + F.Offset;
	const FLoadOrder::FEntry* Plugin = LoadOrder.Find(Record.Plugin);
	if (Plugin && Plugin->Header.IsLocalized() && F.Size == 4)
	{
		uint32 Id = 0;
		FMemory::Memcpy(&Id, Bytes, 4);
		return GetLocalizedString(Record.Plugin, Id);
	}
	int32 Len = 0;
	while (Len < F.Size && Bytes[Len]) ++Len;
	return FString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(Bytes), Len);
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
		for (FLooksOverlay& O : List) O.Name = Translate(O.Name);
		ByPlugin.Add(FName(*PluginName), MoveTemp(List));
	}
	for (int32 i = 0; i < LoadOrder.Num(); ++i)
	{
		if (TArray<FLooksOverlay>* List = ByPlugin.Find(LoadOrder[i].Name)) Overlays->Append(MoveTemp(*List));
	}
	UE_LOG(LogCEWorld, Log, TEXT("LooksMenu overlays: %d from %d plugins"), Overlays->Num(), ByPlugin.Num());
	return *Overlays;
}

FName FCEGameData::LoadedPlugin(const FString& Folder) const
{
	const FName Name(*Folder);
	for (const FLoadOrder::FEntry& Entry : LoadOrder.GetEntries()) if (Entry.Name == Name) return Entry.Name;
	return NAME_None;
}

const TMap<FString, FString>& FCEGameData::GetTranslations() const
{
	FScopeLock Lock(&OverlaysLock);
	if (Translations) return *Translations;
	Translations = MakeShared<TMap<FString, FString>>();
	FString Language = TEXT("en");
	FParse::Value(FCommandLine::Get(), TEXT("CELanguage="), Language);
	const FString Suffix = FString::Printf(TEXT("_%s.txt"), *Language.ToLower());
	TArray<FString> Paths = Vfs.FindPaths(TEXT("interface/translations/"), Suffix);
	Paths.Sort();
	for (const FString& Path : Paths)
	{
		TArray64<uint8> Bytes;
		FString Error;
		if (Vfs.ReadFile(Path, Bytes, Error)) CEData::ParseTranslations(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), *Translations);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Interface translations: %d strings from %d files"), Translations->Num(), Paths.Num());
	return *Translations;
}

FString FCEGameData::Translate(const FString& Text) const
{
	if (!Text.StartsWith(TEXT("$"))) return Text;
	const FString* Found = GetTranslations().Find(Text);
	return Found ? *Found : Text.RightChop(1);
}

const TArray<FLooksSlider>& FCEGameData::GetBodySliders() const
{
	{
		FScopeLock Lock(&OverlaysLock);
		if (BodySliders) return *BodySliders;
	}
	GetTranslations();
	FScopeLock Lock(&OverlaysLock);
	if (BodySliders) return *BodySliders;
	TSharedPtr<TArray<FLooksSlider>> Out = MakeShared<TArray<FLooksSlider>>();
	static const FString Root = TEXT("f4se/plugins/f4ee/sliders/");
	TMap<FName, TArray<FLooksSlider>> ByPlugin;
	for (const FString& Path : Vfs.FindPaths(Root, TEXT("/sliders.json")))
	{
		const FName Plugin = LoadedPlugin(Path.Mid(Root.Len(), Path.Len() - Root.Len() - FCString::Strlen(TEXT("/sliders.json"))));
		if (Plugin.IsNone()) continue;
		TArray64<uint8> Bytes;
		FString Error, Json;
		if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Json, Bytes.GetData(), int32(Bytes.Num()));
		TArray<FLooksSlider> List;
		if (!CEData::ParseLooksSliders(Json, Plugin.ToString(), List, Error))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Sliders %s: %s"), *Path, *Error);
			continue;
		}
		for (FLooksSlider& S : List)
		{
			const FString* Name = S.Name.StartsWith(TEXT("$")) ? Translations->Find(S.Name) : nullptr;
			S.Name = Name ? *Name : S.Name.StartsWith(TEXT("$")) ? S.Name.RightChop(1) : S.Name;
		}
		ByPlugin.Add(Plugin, MoveTemp(List));
	}
	for (const FLoadOrder::FEntry& Entry : LoadOrder.GetEntries())
	{
		const TArray<FLooksSlider>* List = ByPlugin.Find(Entry.Name);
		if (!List) continue;
		for (const FLooksSlider& S : *List)
		{
			if (!Out->ContainsByPredicate([&](const FLooksSlider& O) { return O.Morph == S.Morph && O.Gender == S.Gender; })) Out->Add(S);
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("LooksMenu body sliders: %d from %d plugins"), Out->Num(), ByPlugin.Num());
	BodySliders = Out;
	return *BodySliders;
}

const TArray<FLooksPreset>& FCEGameData::GetLooksPresets() const
{
	FScopeLock Lock(&OverlaysLock);
	if (LooksPresets) return *LooksPresets;
	LooksPresets = MakeShared<TArray<FLooksPreset>>();
	for (const FString& Path : Vfs.FindPaths(TEXT("f4se/plugins/f4ee/presets/"), TEXT(".json")))
	{
		TArray64<uint8> Bytes;
		FString Error, Json;
		if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Json, Bytes.GetData(), int32(Bytes.Num()));
		FLooksPreset Preset;
		if (CEData::ParseLooksPreset(Json, FPaths::GetBaseFilename(Path), Preset, Error)) LooksPresets->Add(MoveTemp(Preset));
		else UE_LOG(LogCEWorld, Warning, TEXT("Preset %s: %s"), *Path, *Error);
	}
	LooksPresets->Sort([](const FLooksPreset& A, const FLooksPreset& B) { return A.Name < B.Name; });
	UE_LOG(LogCEWorld, Log, TEXT("LooksMenu presets: %d"), LooksPresets->Num());
	return *LooksPresets;
}

const FBodyGen& FCEGameData::GetBodyGen() const
{
	FScopeLock Lock(&OverlaysLock);
	if (BodyGen) return *BodyGen;
	BodyGen = MakeShared<FBodyGen>();
	static const FString Root = TEXT("f4se/plugins/f4ee/bodygen/");
	TMap<FName, TPair<FString, FString>> ByPlugin; // templates, morphs
	for (const FString& Path : Vfs.FindPaths(Root, TEXT(".ini")))
	{
		FString Rest = Path.RightChop(Root.Len());
		FString Folder, File;
		if (!Rest.Split(TEXT("/"), &Folder, &File) || File.Contains(TEXT("/"))) continue; // not in a Backup folder
		const FName Plugin = LoadedPlugin(Folder);
		if (Plugin.IsNone()) continue;
		TArray64<uint8> Bytes;
		FString Error, Text;
		if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
		if (File == TEXT("templates.ini")) ByPlugin.FindOrAdd(Plugin).Key = MoveTemp(Text);
		else if (File == TEXT("morphs.ini")) ByPlugin.FindOrAdd(Plugin).Value = MoveTemp(Text);
	}
	for (const FLoadOrder::FEntry& Entry : LoadOrder.GetEntries())
	{
		if (const TPair<FString, FString>* Files = ByPlugin.Find(Entry.Name))
		{
			CEData::ParseBodyGenTemplates(Files->Key, BodyGen->Templates);
			CEData::ParseBodyGenMorphs(Files->Value, BodyGen->Rules);
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("BodyGen: %d templates, %d rules from %d plugins"), BodyGen->Templates.Num(), BodyGen->Rules.Num(), ByPlugin.Num());
	return *BodyGen;
}

const TArray<FLooksSkin>& FCEGameData::GetLooksSkins() const
{
	FScopeLock Lock(&OverlaysLock);
	if (LooksSkins) return *LooksSkins;
	LooksSkins = MakeShared<TArray<FLooksSkin>>();
	static const FString Root = TEXT("f4se/plugins/f4ee/skin/");
	TMap<FName, TArray<FLooksSkin>> ByPlugin;
	for (const FString& Path : Vfs.FindPaths(Root, TEXT("/skin.json")))
	{
		const FName Plugin = LoadedPlugin(Path.Mid(Root.Len(), Path.Len() - Root.Len() - FCString::Strlen(TEXT("/skin.json"))));
		if (Plugin.IsNone()) continue;
		TArray64<uint8> Bytes;
		FString Error, Json;
		if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Json, Bytes.GetData(), int32(Bytes.Num()));
		TArray<FLooksSkin> List;
		if (!CEData::ParseLooksSkins(Json, Plugin.ToString(), List, Error))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Skins %s: %s"), *Path, *Error);
			continue;
		}
		for (FLooksSkin& S : List) S.Name = Translate(S.Name);
		ByPlugin.Add(Plugin, MoveTemp(List));
	}
	for (int32 i = 0; i < LoadOrder.Num(); ++i)
	{
		if (TArray<FLooksSkin>* List = ByPlugin.Find(LoadOrder[i].Name)) LooksSkins->Append(MoveTemp(*List));
	}
	UE_LOG(LogCEWorld, Log, TEXT("LooksMenu skins: %d from %d plugins"), LooksSkins->Num(), ByPlugin.Num());
	return *LooksSkins;
}

const FLooksSkin* FCEGameData::FindLooksSkin(const FString& KeyOrId) const
{
	const TArray<FLooksSkin>& Skins = GetLooksSkins();
	if (const FLooksSkin* Found = Skins.FindByPredicate([&](const FLooksSkin& S) { return S.Key() == KeyOrId; })) return Found;
	return Skins.FindByPredicate([&](const FLooksSkin& S) { return S.Id.Equals(KeyOrId, ESearchCase::IgnoreCase); });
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
