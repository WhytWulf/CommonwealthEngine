// SPDX-License-Identifier: MIT
#include "CEWorld/CEGameData.h"
#include "CEData/BaseObjectSwap.h"
#include "CEData/RecordPatcher.h"
#include "CEData/SpidDistributor.h"
#include "CEData/RecordFilter.h"
#include "CEData/RecordEdit.h"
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
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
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
	FParse::Value(FCommandLine::Get(), TEXT("CEGame="), Source.GameDir);
	if (Source.IsSet())
	{
		Source.From = TEXT("command line");
		return Source;
	}
	// GameData.ini: beside the executable in a packaged game (the package root), or in the project folder.
	TArray<FString> Inis = { FPaths::Combine(FPaths::RootDir(), TEXT("GameData.ini")), FPaths::Combine(FPaths::ProjectDir(), TEXT("GameData.ini")),
		FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("testdata.ini")) };
	for (const FString& IniPath : Inis)
	{
		if (!IFileManager::Get().FileExists(*IniPath)) continue;
		FConfigFile Ini;
		Ini.Read(IniPath);
		Ini.GetString(TEXT("Mo2"), TEXT("Instance"), Source.Mo2Instance);
		Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Source.Mo2Profile);
		Ini.GetString(TEXT("Game"), TEXT("Path"), Source.GameDir);
		Source.Mo2Instance.TrimStartAndEndInline();
		Source.GameDir.TrimStartAndEndInline();
		if (Source.IsSet())
		{
			Source.From = FPaths::ConvertRelativePathToFull(IniPath);
			return Source;
		}
	}
	Source.GameDir = FMo2Instance::FindInstalledGame();
	if (Source.IsSet()) Source.From = TEXT("the installed game");
	return Source;
}

namespace
{
	FCriticalSection ChosenLock;
	TOptional<FCEGameData::FSource> ChosenSource;
}

FCEGameData::FSource FCEGameData::FSource::Current()
{
	{
		FScopeLock Lock(&ChosenLock);
		if (ChosenSource) return *ChosenSource;
	}
	return FromCommandLineOrTestData();
}

void FCEGameData::FSource::Choose(const FSource& Source)
{
	FScopeLock Lock(&ChosenLock);
	ChosenSource = Source;
}

bool FCEGameData::FSource::IsChosen()
{
	FScopeLock Lock(&ChosenLock);
	return ChosenSource.IsSet();
}

bool FCEGameData::FSource::FromCommandLine()
{
	FString Unused;
	return FParse::Value(FCommandLine::Get(), TEXT("CEMo2="), Unused) || FParse::Value(FCommandLine::Get(), TEXT("CEGame="), Unused);
}

FCEGameData::FSource FCEGameData::FSource::BaseGame() const
{
	FSource Out;
	Out.bBaseGameOnly = true;
	Out.From = From;
	if (!GameDir.IsEmpty())
	{
		Out.GameDir = GameDir;
		return Out;
	}
	FMo2Instance Mo2;
	FString Error;
	if (Open(Mo2, Error)) Out.GameDir = Mo2.GameDir;
	return Out;
}

FString FCEGameData::SavedDir()
{
	return SavedDirFor(FSource::Current());
}

FString FCEGameData::SavedDirFor(const FSource& Source)
{
	// Worked out once per source (the setup screen may choose one after something asked).
	static FCriticalSection Lock;
	static TMap<FString, FString> Dirs;
	const FString Key = Source.Mo2Instance + TEXT("|") + Source.Mo2Profile + TEXT("|") + Source.GameDir + (Source.bBaseGameOnly ? TEXT("|base") : TEXT(""));
	FScopeLock Scope(&Lock);
	if (const FString* Found = Dirs.Find(Key)) return *Found;
	const FString Dir = [&Source]
	{
		FString Name = TEXT("Fallout4");
		if (Source.bBaseGameOnly)
		{
			// The game alone: its own saves, apart from any modlist's (plain installs already use "Fallout4").
			Name = TEXT("Fallout4");
		}
		else if (!Source.Mo2Instance.IsEmpty())
		{
			FMo2Instance Mo2;
			FString Error;
			FString Instance = Source.Mo2Instance;
			FPaths::NormalizeDirectoryName(Instance);
			const FString Profile = Source.Open(Mo2, Error) ? Mo2.ProfileName : Source.Mo2Profile;
			Name = FPaths::GetCleanFilename(Instance) + (Profile.IsEmpty() ? FString() : TEXT("-") + Profile);
		}
		Name = FPaths::MakeValidFileName(Name, TCHAR('_')).TrimStartAndEnd();
		const FString Setups = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Setups"));
		const FString Out = FPaths::Combine(Setups, Name.IsEmpty() ? FString(TEXT("Default")) : Name);
		IFileManager& Files = IFileManager::Get();
		if (!Files.DirectoryExists(*Setups))
		{
			// The first setup inherits what older builds kept in Saved itself (copied, never moved).
			for (const TCHAR* Sub : { TEXT("SaveGames"), TEXT("MCM"), TEXT("F4SE"), TEXT("NAF") })
			{
				const FString From = FPaths::Combine(FPaths::ProjectSavedDir(), Sub);
				if (!Files.DirectoryExists(*From)) continue;
				const FString To = FPaths::Combine(Out, Sub);
				Files.IterateDirectoryRecursively(*From, [&](const TCHAR* Path, bool bDir)
				{
					if (!bDir)
					{
						const FString Rel = FString(Path).RightChop(From.Len());
						Files.Copy(*(To + Rel), Path, false);
					}
					return true;
				});
				UE_LOG(LogCEWorld, Log, TEXT("Saved: copied %s into %s"), *FPaths::ConvertRelativePathToFull(From), *FPaths::ConvertRelativePathToFull(To));
			}
		}
		Files.MakeDirectory(*Out, true);
		UE_LOG(LogCEWorld, Log, TEXT("Saved: this setup's saves and settings are in %s"), *FPaths::ConvertRelativePathToFull(Out));
		return Out;
	}();
	Dirs.Add(Key, Dir);
	return Dir;
}

bool FCEGameData::FSource::Open(FMo2Instance& Out, FString& OutError) const
{
	return !Mo2Instance.IsEmpty() && !bBaseGameOnly ? FMo2Instance::Load(Mo2Instance, Mo2Profile, Out, OutError) : FMo2Instance::LoadPlainGame(GameDir, Out, OutError);
}

namespace
{
	/** Unleveled World (GLXRM_UnleveledWorld.dll): leveled item and NPC lists' entries all from level 1, encounter zones
	 *  from level 1 and/or up to 127, as its ini says. */
	class FUnleveledWorld : public IRecordFilter
	{
	public:
		bool bItems = true, bCharacters = true, bZoneMin = false, bZoneMax = true;

		virtual void Apply(const FFormDatabase&, FRecordData& R) const override
		{
			using CEData::MakeTag;
			if ((bItems && R.Type == MakeTag("LVLI")) || (bCharacters && R.Type == MakeTag("LVLN")))
			{
				// LVLO: level (u16) first.
				for (const FRecordData::FField& F : R.Fields)
				{
					if (F.Tag != MakeTag("LVLO") || F.Size < 2) continue;
					const uint16 One = 1;
					FMemory::Memcpy(R.Data.GetData() + F.Offset, &One, 2);
				}
			}
			else if (R.Type == MakeTag("ECZN") && (bZoneMin || bZoneMax))
			{
				// DATA: owner, location, rank (i8), min level (i8, 9), flags (u8), max level (i8, 11).
				for (const FRecordData::FField& F : R.Fields)
				{
					if (F.Tag != MakeTag("DATA") || F.Size < 12) continue;
					if (bZoneMin) R.Data[F.Offset + 9] = 1;
					if (bZoneMax) R.Data[F.Offset + 11] = 127;
				}
			}
		}
	};
}

TSharedPtr<FCEGameData> FCEGameData::Load(const FSource& Source, FString& OutError, TFunction<void(const FString&)> OnStatus)
{
	auto Status = [&OnStatus](const FString& S) { if (OnStatus) OnStatus(S); };
	if (!Source.IsSet())
	{
		OutError = TEXT("No Fallout 4 found. Put a GameData.ini beside the game naming your Mod Organizer 2 instance ([Mo2] Instance=) or your game folder ([Game] Path=), or start with -CEMo2=\"<MO2 instance folder>\" or -CEGame=\"<Fallout 4 folder>\".");
		return nullptr;
	}

	double Start = FPlatformTime::Seconds();
	Status(TEXT("Reading the mod list"));
	FMo2Instance Mo2;
	if (!Source.Open(Mo2, OutError))
	{
		return nullptr;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Game data: %s (from %s): game %s, profile %s, %d mods"), Source.Mo2Instance.IsEmpty() ? TEXT("installed game") : *Source.Mo2Instance,
		*Source.From, *Mo2.GameDir, *Mo2.ProfileName, Mo2.EnabledMods.Num());
	TSharedRef<FCEGameData> Data = MakeShared<FCEGameData>();
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();

	Status(TEXT("Reading the load order"));
	TArray<FString> Implicit = FLoadOrder::BaseGamePlugins();
	Implicit.Append(Mo2.ReadCccPlugins());
	// The base game alone: only the plugins the game always loads (and Creation Club's), whatever plugins.txt lists.
	Data->LoadOrder = FLoadOrder::Build(Implicit, Source.bBaseGameOnly ? TArray<FString>() : Mo2.ReadActivePlugins(), [&](const FString& Name, FPluginHeader& Out, FString& Err)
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
	// A profile without its own ini files uses My Games' (MO2's "local settings" off).
	const FString MyGames = FPaths::Combine(FPlatformProcess::UserDir(), TEXT("My Games"), TEXT("Fallout4"));
	const FString IniDir = IFileManager::Get().FileExists(*FPaths::Combine(Mo2.ProfileDir, TEXT("Fallout4.ini"))) ? Mo2.ProfileDir : MyGames;
	for (const FString& Path : { FPaths::Combine(Mo2.GameDir, TEXT("Fallout4_Default.ini")), FPaths::Combine(IniDir, TEXT("Fallout4.ini")),
		FPaths::Combine(IniDir, TEXT("Fallout4Custom.ini")) })
	{
		FString Content;
		if (FFileHelper::LoadFileToString(Content, *Path))
		{
			IniContents.Add(Content);
		}
	}
	// The game's settings, as the game layers them (the field of view, ...).
	for (const FString& Path : { FPaths::Combine(Mo2.GameDir, TEXT("Fallout4_Default.ini")), FPaths::Combine(IniDir, TEXT("Fallout4.ini")),
		FPaths::Combine(IniDir, TEXT("Fallout4Prefs.ini")), FPaths::Combine(IniDir, TEXT("Fallout4Custom.ini")) })
	{
		FString Content;
		if (FFileHelper::LoadFileToString(Content, *Path)) ParseIni(Content, Data->GameIni);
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

	// RobCo Patcher configs (F4SE/Plugins/RobCo_Patcher/<kind>/*.ini, read in path order): records changed as they are
	// read. Only when the patcher itself is installed, as in the game; its own ini can switch kinds off.
	if (Data->Vfs.Exists(TEXT("f4se/plugins/robco_patcher.dll")))
	{
		auto ReadText = [&Data](const FString& Path, FString& Out)
		{
			TArray64<uint8> Bytes;
			FString Error;
			if (!Data->Vfs.ReadFile(Path, Bytes, Error)) return false;
			FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), int32(Bytes.Num()));
			Out = FString(Text.Length(), Text.Get());
			return true;
		};
		TSet<FString> Disabled;
		FString Settings;
		if (ReadText(TEXT("f4se/plugins/robco_patcher.ini"), Settings))
		{
			TArray<FString> Lines;
			Settings.ParseIntoArrayLines(Lines);
			for (const FString& Line : Lines)
			{
				FString Key, Value;
				if (!Line.Split(TEXT("="), &Key, &Value)) continue;
				Key.TrimStartAndEndInline();
				if (Key.StartsWith(TEXT("iEnable"), ESearchCase::IgnoreCase) && Key.EndsWith(TEXT("Patching"), ESearchCase::IgnoreCase) && FCString::Atoi(*Value.TrimStartAndEnd()) == 0)
				{
					Disabled.Add(Key.Mid(7, Key.Len() - 7 - 8).ToLower());
				}
			}
		}
		const FString Prefix = TEXT("f4se/plugins/robco_patcher/");
		TArray<FRobCoRule> Rules;
		TArray<FString> Problems;
		int32 Files = 0;
		for (const FString& Path : Data->Vfs.FindPaths(Prefix, TEXT(".ini")))
		{
			const FString Rest = Path.Mid(Prefix.Len());
			FString Type;
			if (int32 Slash; Rest.FindChar(TEXT('/'), Slash)) Type = Rest.Left(Slash);
			if (Rest.EndsWith(TEXT("example.ini"))) continue;
			FString Text;
			if (!ReadText(Path, Text)) continue;
			TArray<FRobCoRule> FileRules = CEData::ParseRobCoIni(Text, Type, Path, &Problems);
			FileRules.RemoveAll([&Disabled](const FRobCoRule& R) { return Disabled.Contains(R.Type.ToLower()); });
			Rules.Append(MoveTemp(FileRules));
			++Files;
		}
		if (Rules.Num())
		{
			TSharedRef<FRecordPatcher> Patcher = MakeShared<FRecordPatcher>();
			Patcher->MaxLeveledEntries = Data->MaxLeveledEntries();
			Patcher->Build(Data->Database, Rules, &Problems);
			UE_LOG(LogCEWorld, Log, TEXT("RobCo Patcher: %d of %d rules from %d files apply (%d notes)"), Patcher->NumRules(), Rules.Num(), Files, Problems.Num());
			for (int32 i = 0; i < FMath::Min(Problems.Num(), 40); ++i) UE_LOG(LogCEWorld, Log, TEXT("RobCo Patcher: %s"), *Problems[i]);
			if (!Patcher->IsEmpty()) Data->Database.AddRecordFilter(Patcher);
		}
	}

	// Spell Perk Item Distributor files (Data/*_DISTR.ini, read in name order): NPCs get spells, perks, items, outfits,
	// keywords and factions as their records are read. Only when the distributor itself is installed, as in the game.
	if (Data->Vfs.Exists(TEXT("f4se/plugins/po3_spellperkitemdistributorf4.dll")))
	{
		TArray<FSpidRule> Rules;
		TArray<FString> Problems;
		int32 Files = 0;
		for (const FString& Path : Data->Vfs.FindPaths(TEXT(""), TEXT("_distr.ini")))
		{
			if (Path.Contains(TEXT("/"))) continue;
			TArray64<uint8> Bytes;
			FString Error;
			if (!Data->Vfs.ReadFile(Path, Bytes, Error)) continue;
			FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), int32(Bytes.Num()));
			Rules.Append(CEData::ParseSpidIni(FString(Text.Length(), Text.Get()), Path, &Problems));
			++Files;
		}
		if (Rules.Num())
		{
			TSharedRef<FSpidDistributor> Distributor = MakeShared<FSpidDistributor>();
			Distributor->Build(Data->Database, Rules, &Problems);
			UE_LOG(LogCEWorld, Log, TEXT("Spell Perk Item Distributor: %d of %d lines from %d files apply (%d notes)"), Distributor->NumRules(), Rules.Num(), Files, Problems.Num());
			for (int32 i = 0; i < FMath::Min(Problems.Num(), 40); ++i) UE_LOG(LogCEWorld, Log, TEXT("Spell Perk Item Distributor: %s"), *Problems[i]);
			if (!Distributor->IsEmpty()) Data->Database.AddRecordFilter(Distributor);
		}
	}

	if (Data->HasF4sePlugin(TEXT("GLXRM_UnleveledWorld.dll")))
	{
		const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("GLXRM_UnleveledWorld.ini"));
		auto Flag = [&Ini](const TCHAR* Key, bool bDefault) { const FString* V = Ini.Find(FString(TEXT("general.")) + Key); return V ? V->ToBool() : bDefault; };
		TSharedRef<FUnleveledWorld> Unleveled = MakeShared<FUnleveledWorld>();
		Unleveled->bItems = Flag(TEXT("unlevelitems"), true);
		Unleveled->bCharacters = Flag(TEXT("unlevelcharacters"), true);
		Unleveled->bZoneMin = Flag(TEXT("unlevelzoneminlevel"), false);
		Unleveled->bZoneMax = Flag(TEXT("unlevelzonemaxlevel"), true);
		Data->LeveledInjections->bUnlevel = Flag(TEXT("unlevelinjections"), true);
		UE_LOG(LogCEWorld, Log, TEXT("Unleveled World: items %d, characters %d, script injections %d, zone min %d, zone max %d"), Unleveled->bItems, Unleveled->bCharacters,
			Data->LeveledInjections->bUnlevel, Unleveled->bZoneMin, Unleveled->bZoneMax);
		Data->Database.AddRecordFilter(Unleveled);
	}
	// What scripts add to leveled lists, after everything else (Unleveled World flattens them by its own setting).
	Data->LeveledInjections->MaxEntries = Data->MaxLeveledEntries();
	if (Data->LeveledInjections->MaxEntries > 255) UE_LOG(LogCEWorld, Log, TEXT("Leveled lists: Mentats' leveled list fix is on, so patching may take lists past 255 entries"));
	Data->Database.AddRecordFilter(Data->LeveledInjections);
	// Fields scripts set, over everything.
	Data->Database.AddRecordFilter(Data->FieldEdits);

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

void FCELeveledInjections::Set(const TMap<FFormKey, TArray<FEntry>>& InLists)
{
	TSharedPtr<const TMap<FFormKey, TArray<FEntry>>> Copy;
	if (!InLists.IsEmpty()) Copy = MakeShared<const TMap<FFormKey, TArray<FEntry>>>(InLists);
	FScopeLock Guard(&Lock);
	Lists = MoveTemp(Copy);
}

void FCELeveledInjections::Apply(const FFormDatabase&, FRecordData& R) const
{
	using CEData::MakeTag;
	if (R.Type != MakeTag("LVLI") && R.Type != MakeTag("LVLN")) return;
	TSharedPtr<const TMap<FFormKey, TArray<FEntry>>> Snapshot;
	{
		FScopeLock Guard(&Lock);
		Snapshot = Lists;
	}
	const TArray<FEntry>* Added = Snapshot ? Snapshot->Find(R.Form) : nullptr;
	if (!Added || Added->IsEmpty()) return;
	FRecordEdit E(R);
	for (const FEntry& Entry : *Added)
	{
		if (E.Num(MakeTag("LVLO")) >= MaxEntries) break;
		const uint32 Id = E.Encode(Entry.Form);
		if (!Id) continue;
		// LVLO: level (u16), 2 unused, the form, count (u16), chance none (u8), 1 unused.
		TArray<uint8> B;
		B.SetNumZeroed(12);
		const uint16 Level = uint16(bUnlevel ? 1 : FMath::Clamp(Entry.Level, 1, 0xFFFF));
		const uint16 Count = uint16(FMath::Clamp(Entry.Count, 1, 0xFFFF));
		FMemory::Memcpy(B.GetData(), &Level, 2);
		FMemory::Memcpy(B.GetData() + 4, &Id, 4);
		FMemory::Memcpy(B.GetData() + 8, &Count, 2);
		E.Fields.Insert(TPair<uint32, TArray<uint8>>(MakeTag("LVLO"), MoveTemp(B)), E.InsertAfterLast(MakeTag("LVLO"), MakeTag("COED")));
		E.bChanged = true;
	}
	if (E.bChanged) E.SetCount(MakeTag("LLCT"), MakeTag("LVLO"), 1);
	E.Commit();
}

namespace
{
	TAutoConsoleVariable<FString> CVarWithoutDlls(TEXT("ce.Mods.WithoutDlls"), TEXT(""),
		TEXT("Debug: F4SE plugin DLLs (comma separated) the engine acts as if absent, to see the game's way without their mods."));
}

int32 FCEGameData::MaxLeveledEntries() const
{
	if (!HasF4sePlugin(TEXT("MentatsF4SE.dll"))) return 255;
	const TMap<FString, FString> Toml = ReadF4sePluginIni(TEXT("MentatsF4SE.toml"));
	const FString* Fix = Toml.Find(TEXT("fixes.bleveledlistcrashfix"));
	return Fix && Fix->TrimStartAndEnd().Equals(TEXT("false"), ESearchCase::IgnoreCase) ? 255 : TNumericLimits<int32>::Max();
}

bool FCEGameData::HasF4sePlugin(const FString& Dll) const
{
	const FString Without = CVarWithoutDlls.GetValueOnAnyThread();
	if (!Without.IsEmpty())
	{
		TArray<FString> Names;
		Without.ParseIntoArray(Names, TEXT(","));
		for (const FString& N : Names) if (N.TrimStartAndEnd().Equals(Dll, ESearchCase::IgnoreCase)) return false;
	}
	return Vfs.Exists(TEXT("f4se/plugins/") + Dll);
}

TMap<FString, FString> FCEGameData::ReadF4sePluginIni(const FString& File) const
{
	FScopeLock Guard(&PluginIniLock);
	if (const TMap<FString, FString>* Cached = PluginInis.Find(File.ToLower())) return *Cached;
	TMap<FString, FString>& Out = PluginInis.Add(File.ToLower());
	TArray64<uint8> Bytes;
	FString Error;
	if (!Vfs.ReadFile(TEXT("f4se/plugins/") + File, Bytes, Error)) return Out;
	FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), int32(Bytes.Num()));
	ParseIni(FString(Text.Length(), Text.Get()), Out);
	return Out;
}

bool FCEGameData::IsBulletCountedReload(const FFormKey& Weapon) const
{
	FScopeLock Guard(&PluginIniLock);
	if (!BulletCountedWeapons)
	{
		BulletCountedWeapons.Emplace();
		if (HasF4sePlugin(TEXT("BulletCountedReload.dll")))
		{
			for (const FString& Path : Vfs.FindPaths(TEXT("bcr/"), TEXT(".ini")))
			{
				// BCR/DLCCoast.esm.ini: DLCCoast.esm's weapons.
				FString Plugin = FPaths::GetCleanFilename(Path);
				Plugin.RemoveFromEnd(TEXT(".ini"), ESearchCase::IgnoreCase);
				TArray64<uint8> Bytes;
				FString Error;
				if (!LoadOrder.Find(FName(*Plugin)) || !Vfs.ReadFile(Path, Bytes, Error)) continue;
				FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), int32(Bytes.Num()));
				TMap<FString, FString> Ini;
				ParseIni(FString(Text.Length(), Text.Get()), Ini);
				for (const TPair<FString, FString>& Entry : Ini)
				{
					if (!Entry.Key.StartsWith(TEXT("weapons."))) continue;
					const FFormKey Form(FName(*Plugin), uint32(FParse::HexNumber(*Entry.Value)) & 0xFFFFFF);
					if (Database.Find(Form)) BulletCountedWeapons->Add(Form);
				}
			}
			UE_LOG(LogCEWorld, Log, TEXT("Bullet Counted Reload: %d weapons"), BulletCountedWeapons->Num());
		}
	}
	return BulletCountedWeapons->Contains(Weapon);
}

void FCEGameData::ParseIni(const FString& Text, TMap<FString, FString>& Out)
{
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines);
	FString Section;
	for (FString Line : Lines)
	{
		Line.RemoveFromStart(TEXT("\xFEFF"));
		Line.TrimStartAndEndInline();
		if (Line.IsEmpty() || Line.StartsWith(TEXT(";")) || Line.StartsWith(TEXT("#"))) continue;
		if (Line.StartsWith(TEXT("[")) && Line.EndsWith(TEXT("]"))) { Section = Line.Mid(1, Line.Len() - 2).TrimStartAndEnd().ToLower(); continue; }
		FString Key, Value;
		if (!Line.Split(TEXT("="), &Key, &Value)) continue;
		int32 Comment;
		if (Value.FindChar(TEXT(';'), Comment)) Value.LeftInline(Comment);
		Value.TrimStartAndEndInline();
		Value.TrimQuotesInline();
		Out.Add(Section + TEXT(".") + Key.TrimStartAndEnd().ToLower(), Value);
	}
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
	// The game's own interface strings first (interface/translate_en.txt: $StoreAllJunk and the rest), mods' after.
	const FString Own = FString::Printf(TEXT("interface/translate%s"), *Suffix);
	if (Vfs.Exists(Own)) Paths.Insert(Own, 0);
	for (const FString& Path : Paths)
	{
		TArray64<uint8> Bytes;
		FString Error;
		if (Vfs.ReadFile(Path, Bytes, Error)) CEData::ParseTranslations(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), *Translations);
	}
	// Papyrus Common Library's PCL/Translations/**/*.json ({"$Key": "text"}), which its DLL adds to the game's strings:
	// files ending _Default first, then the language's (_en), then _Override; alphabetical within each.
	int32 PclFiles = 0;
	if (HasF4sePlugin(TEXT("PapyrusCommonLibrary.dll")))
	{
		TArray<FString> Json = Vfs.FindPaths(TEXT("pcl/translations/"), TEXT(".json"));
		Json.Sort();
		const FString Ends[] = { TEXT("_default.json"), FString::Printf(TEXT("_%s.json"), *Language.ToLower()), TEXT("_override.json") };
		for (const FString& End : Ends)
		{
			for (const FString& Path : Json)
			{
				if (!Path.EndsWith(End)) continue;
				TArray64<uint8> Bytes;
				FString Error, Text;
				if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
				FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
				TSharedPtr<FJsonObject> Object;
				if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object) || !Object)
				{
					UE_LOG(LogCEWorld, Warning, TEXT("PCL translations %s: not a JSON object"), *Path);
					continue;
				}
				for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Object->Values)
				{
					FString Value;
					if (Pair.Value && Pair.Value->TryGetString(Value)) Translations->Add(Pair.Key, Value);
				}
				++PclFiles;
			}
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Interface translations: %d strings from %d files (+%d PCL)"), Translations->Num(), Paths.Num(), PclFiles);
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
	// The player's own, saved in character creation.
	int32 Own = 0;
	TArray<FString> Files;
	const FString Dir = UserLooksPresetsDir();
	IFileManager::Get().FindFiles(Files, *(Dir / TEXT("*.json")), true, false);
	Files.Sort();
	for (const FString& File : Files)
	{
		FString Json, Error;
		FLooksPreset Preset;
		if (!FFileHelper::LoadFileToString(Json, *(Dir / File)) || !CEData::ParseLooksPreset(Json, FPaths::GetBaseFilename(File), Preset, Error))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Preset %s: %s"), *(Dir / File), *Error);
			continue;
		}
		FLooksPreset* Same = LooksPresets->FindByPredicate([&](const FLooksPreset& P) { return P.Name.Equals(Preset.Name, ESearchCase::IgnoreCase); });
		if (Same) *Same = MoveTemp(Preset);
		else LooksPresets->Add(MoveTemp(Preset));
		++Own;
	}
	UE_LOG(LogCEWorld, Log, TEXT("LooksMenu presets: %d (%d saved here)"), LooksPresets->Num(), Own);
	return *LooksPresets;
}

FString FCEGameData::UserLooksPresetsDir()
{
	return FPaths::Combine(SavedDir(), TEXT("F4SE"), TEXT("Plugins"), TEXT("F4EE"), TEXT("Presets"));
}

int32 FCEGameData::SaveLooksPreset(const FLooksPreset& In, FString& OutError) const
{
	FLooksPreset Preset = In;
	Preset.Name = FPaths::MakeValidFileName(Preset.Name.TrimStartAndEnd(), TCHAR('_'));
	if (Preset.Name.IsEmpty() || Preset.Name.StartsWith(TEXT(".")))
	{
		OutError = TEXT("no name");
		return INDEX_NONE;
	}
	const FString Path = UserLooksPresetsDir() / (Preset.Name + TEXT(".json"));
	if (!FFileHelper::SaveStringToFile(CEData::WriteLooksPreset(Preset), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("couldn't write %s"), *Path);
		return INDEX_NONE;
	}
	GetLooksPresets();
	FScopeLock Lock(&OverlaysLock);
	int32 Index = LooksPresets->IndexOfByPredicate([&](const FLooksPreset& P) { return P.Name.Equals(Preset.Name, ESearchCase::IgnoreCase); });
	if (Index == INDEX_NONE) Index = LooksPresets->Add(MoveTemp(Preset));
	else (*LooksPresets)[Index] = MoveTemp(Preset);
	UE_LOG(LogCEWorld, Log, TEXT("LooksMenu: saved preset %s"), *FPaths::ConvertRelativePathToFull(Path));
	return Index;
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

void FCEFieldEdits::Set(const FFormKey& Form, uint32 Field, int32 Offset, TConstArrayView<uint8> Bytes)
{
	FScopeLock Guard(&Lock);
	TMap<FFormKey, TArray<FEdit>> Next = Edits ? *Edits : TMap<FFormKey, TArray<FEdit>>();
	TArray<FEdit>& List = Next.FindOrAdd(Form);
	List.RemoveAll([&](const FEdit& E) { return E.Field == Field && E.Offset == Offset; });
	List.Add({ Field, Offset, TArray<uint8>(Bytes.GetData(), Bytes.Num()) });
	Edits = MakeShared<const TMap<FFormKey, TArray<FEdit>>>(MoveTemp(Next));
}

void FCEFieldEdits::SetForms(const FFormKey& Form, uint32 Field, const TArray<FFormKey>& Forms)
{
	FScopeLock Guard(&Lock);
	TMap<FFormKey, TArray<FEdit>> Next = Edits ? *Edits : TMap<FFormKey, TArray<FEdit>>();
	TArray<FEdit>& List = Next.FindOrAdd(Form);
	List.RemoveAll([&](const FEdit& E) { return E.Field == Field && E.bForms; });
	FEdit E;
	E.Field = Field;
	E.bForms = true;
	E.Forms = Forms;
	List.Add(MoveTemp(E));
	Edits = MakeShared<const TMap<FFormKey, TArray<FEdit>>>(MoveTemp(Next));
}

void FCEFieldEdits::Reset()
{
	FScopeLock Guard(&Lock);
	Edits.Reset();
}

void FCEFieldEdits::Apply(const FFormDatabase&, FRecordData& Record) const
{
	TSharedPtr<const TMap<FFormKey, TArray<FEdit>>> Now;
	{
		FScopeLock Guard(&Lock);
		Now = Edits;
	}
	const TArray<FEdit>* List = Now ? Now->Find(Record.Form) : nullptr;
	if (!List) return;
	bool bForms = false;
	for (const FEdit& E : *List)
	{
		if (E.bForms) { bForms = true; continue; }
		const FRecordData::FField* F = Record.Fields.FindByPredicate([&](const FRecordData::FField& X) { return X.Tag == E.Field; });
		if (F && E.Offset >= 0 && E.Offset + E.Bytes.Num() <= F->Size) FMemory::Memcpy(Record.Data.GetData() + F->Offset + E.Offset, E.Bytes.GetData(), E.Bytes.Num());
	}
	if (!bForms) return;
	FRecordEdit Edit(Record);
	for (const FEdit& E : *List)
	{
		if (!E.bForms) continue;
		TArray<uint8> Bytes;
		for (const FFormKey& K : E.Forms) { const uint32 Id = Edit.Encode(K); if (Id) Bytes.Append(reinterpret_cast<const uint8*>(&Id), 4); }
		const int32 I = Edit.Find(E.Field);
		if (I != INDEX_NONE) Edit.Fields[I].Value = MoveTemp(Bytes);
		else Edit.Fields.Emplace(E.Field, MoveTemp(Bytes));
		Edit.bChanged = true;
	}
	Edit.Commit();
}
