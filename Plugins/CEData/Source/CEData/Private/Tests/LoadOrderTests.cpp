// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/LoadOrder.h"
#include "CEData/Mo2Instance.h"
#include "CEData/PluginHeader.h"
#include "CEData/PluginScanner.h"
#include "PluginTestWriter.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

namespace
{
	constexpr EAutomationTestFlags LoadOrderTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	FString LoadOrderTempDir(const TCHAR* Name)
	{
		const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), Name);
		IFileManager::Get().DeleteDirectory(*Dir, false, true);
		IFileManager::Get().MakeDirectory(*Dir, true);
		return Dir;
	}

	/** Fake plugin set for load-order tests: name -> (flags, masters). */
	struct FFakePlugins
	{
		TMap<FString, TPair<uint32, TArray<FString>>> Plugins;

		void Add(const FString& Name, uint32 Flags = 0, TArray<FString> Masters = {})
		{
			Plugins.Add(Name.ToLower(), { Flags, MoveTemp(Masters) });
		}

		bool Read(const FString& Name, FPluginHeader& Out, FString& Error) const
		{
			const TPair<uint32, TArray<FString>>* Found = Plugins.Find(Name.ToLower());
			if (!Found)
			{
				Error = TEXT("Plugin file not found");
				return false;
			}
			Out = FPluginHeader();
			Out.FileName = Name;
			Out.RecordFlags = Found->Key;
			Out.Masters = Found->Value;
			return true;
		}
	};

	TArray<FString> Names(const FLoadOrder& Order)
	{
		TArray<FString> Out;
		for (const FLoadOrder::FEntry& E : Order.GetEntries())
		{
			Out.Add(E.Header.FileName);
		}
		return Out;
	}

	const FLoadOrderIssue* FindIssue(const FLoadOrder& Order, const TCHAR* Plugin)
	{
		return Order.GetIssues().FindByPredicate([&](const FLoadOrderIssue& I) { return I.Plugin.Equals(Plugin, ESearchCase::IgnoreCase); });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPluginsTxtTest, "CommonwealthEngine.Data.LoadOrder.ParsePluginsTxt", LoadOrderTestFlags)
bool FCEPluginsTxtTest::RunTest(const FString&)
{
	const FString Content = TEXT("# comment\r\n*First.esm\r\nInactive.esp\r\n\r\n  *Second.esp  \r\n*\r\n*Third.esl");
	const TArray<FString> Active = FLoadOrder::ParsePluginsTxt(Content);
	TestEqual(TEXT("active only, in order"), Active, TArray<FString>({ TEXT("First.esm"), TEXT("Second.esp"), TEXT("Third.esl") }));

	const TArray<FString> Ccc = FLoadOrder::ParseCccFile(TEXT("ccA.esl\nccB.esm\n\n"));
	TestEqual(TEXT("ccc"), Ccc, TArray<FString>({ TEXT("ccA.esl"), TEXT("ccB.esm") }));

	TestEqual(TEXT("MO2 ini unwrap"), FMo2Instance::UnwrapIniValue(TEXT("@ByteArray(D:\\\\Games\\\\FO4)")), FString(TEXT("D:\\Games\\FO4")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELoadOrderRulesTest, "CommonwealthEngine.Data.LoadOrder.Rules", LoadOrderTestFlags)
bool FCELoadOrderRulesTest::RunTest(const FString&)
{
	FFakePlugins Fake;
	Fake.Add(TEXT("Base.esm"), 0x1);
	Fake.Add(TEXT("Dlc.esm"), 0x1, { TEXT("Base.esm") });
	Fake.Add(TEXT("Framework.esm"), 0x1, { TEXT("Base.esm") });
	Fake.Add(TEXT("Patch.esp"), 0, { TEXT("Base.esm"), TEXT("Framework.esm") });
	Fake.Add(TEXT("Light.esl"), 0, { TEXT("Base.esm") });          // light by extension
	Fake.Add(TEXT("FlaggedLight.esp"), 0x200, { TEXT("Base.esm") }); // light by flag, not a master
	Fake.Add(TEXT("Orphan.esp"), 0, { TEXT("NotInstalled.esm") });
	Fake.Add(TEXT("NeedsOrphan.esp"), 0, { TEXT("Orphan.esp") });
	Fake.Add(TEXT("Early.esp"), 0, { TEXT("Late.esp") });
	Fake.Add(TEXT("Late.esp"), 0, { TEXT("Base.esm") });

	const TArray<FString> Implicit = { TEXT("Base.esm"), TEXT("MissingDlc.esm"), TEXT("Dlc.esm") };
	const TArray<FString> Active = {
		TEXT("Patch.esp"),        // non-master listed before a master
		TEXT("Framework.esm"),
		TEXT("Light.esl"),
		TEXT("FlaggedLight.esp"),
		TEXT("Orphan.esp"),
		TEXT("NeedsOrphan.esp"),
		TEXT("Early.esp"),
		TEXT("Late.esp"),
		TEXT("Ghost.esp"),        // listed but not installed
		TEXT("base.ESM"),         // duplicate of an implicit plugin
	};

	const FLoadOrder Order = FLoadOrder::Build(Implicit, Active,
		[&](const FString& Name, FPluginHeader& Out, FString& Err) { return Fake.Read(Name, Out, Err); });

	TestEqual(TEXT("final order"), Names(Order), TArray<FString>({
		TEXT("Base.esm"), TEXT("Dlc.esm"), TEXT("Framework.esm"), TEXT("Light.esl"),
		TEXT("Patch.esp"), TEXT("FlaggedLight.esp"), TEXT("Late.esp") }));

	TestEqual(TEXT("full slots"), Order.NumFull(), 5);
	TestEqual(TEXT("light slots"), Order.NumLight(), 2);
	TestEqual(TEXT("Patch.esp slot"), Order.Find(TEXT("Patch.esp"))->FullIndex, 3);
	TestEqual(TEXT("Late.esp slot"), Order.Find(TEXT("Late.esp"))->FullIndex, 4);
	TestEqual(TEXT("FlaggedLight sub-slot"), Order.Find(TEXT("FlaggedLight.esp"))->LightIndex, 1);
	TestTrue(TEXT("lookup is case-insensitive"), Order.Find(TEXT("PATCH.ESP")) != nullptr);

	TestNull(TEXT("missing implicit DLC is silent"), FindIssue(Order, TEXT("MissingDlc.esm")));

	auto ExpectDisabled = [&](const TCHAR* Plugin, const TCHAR* Contains)
	{
		const FLoadOrderIssue* Issue = FindIssue(Order, Plugin);
		if (TestNotNull(FString::Printf(TEXT("%s reported"), Plugin), Issue))
		{
			TestEqual(FString::Printf(TEXT("%s disabled"), Plugin), Issue->Severity, FLoadOrderIssue::ESeverity::Disabled);
			TestTrue(FString::Printf(TEXT("%s reason '%s'"), Plugin, *Issue->Message), Issue->Message.Contains(Contains));
		}
		TestNull(FString::Printf(TEXT("%s not loaded"), Plugin), Order.Find(Plugin));
	};
	ExpectDisabled(TEXT("Orphan.esp"), TEXT("Missing master 'NotInstalled.esm'"));
	ExpectDisabled(TEXT("NeedsOrphan.esp"), TEXT("'Orphan.esp' was not loaded"));
	ExpectDisabled(TEXT("Early.esp"), TEXT("'Late.esp' loads after"));
	ExpectDisabled(TEXT("Ghost.esp"), TEXT("not found"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELoadOrderLimitsTest, "CommonwealthEngine.Data.LoadOrder.Limits", LoadOrderTestFlags)
bool FCELoadOrderLimitsTest::RunTest(const FString&)
{
	FFakePlugins Fake;
	TArray<FString> Active;
	for (int32 i = 0; i < 300; ++i)
	{
		const FString Name = FString::Printf(TEXT("Mod%03d.esp"), i);
		Fake.Add(Name);
		Active.Add(Name);
	}
	const FLoadOrder Order = FLoadOrder::Build({}, Active,
		[&](const FString& Name, FPluginHeader& Out, FString& Err) { return Fake.Read(Name, Out, Err); });

	TestEqual(TEXT("254 full plugins load"), Order.NumFull(), 254);
	TestEqual(TEXT("46 reported"), Order.GetIssues().Num(), 46);
	const FLoadOrderIssue* Issue = FindIssue(Order, TEXT("Mod254.esp"));
	TestTrue(TEXT("first over the limit is reported"), Issue && Issue->Message.Contains(TEXT("limit 254")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEFormIdTest, "CommonwealthEngine.Data.LoadOrder.FormIds", LoadOrderTestFlags)
bool FCEFormIdTest::RunTest(const FString&)
{
	const FName Self(TEXT("MyMod.esp"));
	const TArray<FName> Masters = { FName(TEXT("Base.esm")), FName(TEXT("Dlc.esm")) };

	TestEqual(TEXT("index 0 -> first master"), CEData::ResolveFileFormId(0x00012345, Self, Masters), FFormKey(TEXT("Base.esm"), 0x012345));
	TestEqual(TEXT("index 1 -> second master"), CEData::ResolveFileFormId(0x01000800, Self, Masters), FFormKey(TEXT("Dlc.esm"), 0x000800));
	TestEqual(TEXT("index == masters -> self"), CEData::ResolveFileFormId(0x02000ABC, Self, Masters), FFormKey(Self, 0x000ABC));
	TestTrue(TEXT("0 -> null"), CEData::ResolveFileFormId(0, Self, Masters).IsNull());
	TestEqual(TEXT("ToString"), FFormKey(TEXT("Fallout4.esm"), 0xA7D34).ToString(), FString(TEXT("Fallout4.esm:0A7D34")));

	FFakePlugins Fake;
	Fake.Add(TEXT("Base.esm"), 0x1);
	Fake.Add(TEXT("Dlc.esm"), 0x1);
	Fake.Add(TEXT("LightA.esl"));
	Fake.Add(TEXT("LightB.esl"));
	Fake.Add(TEXT("MyMod.esp"));
	const FLoadOrder Order = FLoadOrder::Build({ TEXT("Base.esm"), TEXT("Dlc.esm") },
		{ TEXT("LightA.esl"), TEXT("LightB.esl"), TEXT("MyMod.esp") },
		[&](const FString& Name, FPluginHeader& Out, FString& Err) { return Fake.Read(Name, Out, Err); });

	const FFormKey Full(TEXT("MyMod.esp"), 0x000ABC);
	const FFormKey Light(TEXT("LightB.esl"), 0x000801);
	TestEqual(TEXT("full runtime id"), Order.ToRuntimeId(Full), 0x02000ABCu);
	TestEqual(TEXT("light runtime id"), Order.ToRuntimeId(Light), 0xFE001801u);
	TestEqual(TEXT("full round trip"), Order.FromRuntimeId(0x02000ABC), Full);
	TestEqual(TEXT("light round trip"), Order.FromRuntimeId(0xFE001801), Light);
	TestTrue(TEXT("unused slot -> null"), Order.FromRuntimeId(0x7F000001).IsNull());
	TestEqual(TEXT("unloaded plugin -> 0"), Order.ToRuntimeId(FFormKey(TEXT("NotLoaded.esp"), 1)), 0u);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPluginFileTest, "CommonwealthEngine.Data.Plugin.HeaderAndScan", LoadOrderTestFlags)
bool FCEPluginFileTest::RunTest(const FString&)
{
	const FString Dir = LoadOrderTempDir(TEXT("Plugins"));

	FTestPlugin Plugin;
	Plugin.FileName = TEXT("MyMod.esp");
	Plugin.Masters = { TEXT("Base.esm"), TEXT("Dlc.esm") };
	Plugin.Flags = 0x200;
	Plugin.Author = TEXT("Someone");
	Plugin.Records = {
		{ "WEAP", 0x02000801, 0, 16 },        // new form
		{ "WEAP", 0x02000802, 0x40000, 4 },   // new form, compressed flag
		{ "WEAP", 0x00012345, 0, 8 },         // override of Base.esm
		{ "WEAP", 0x01000900, 0x20, 0 },      // deleted override of Dlc.esm
	};
	TestTrue(TEXT("write plugin"), FPluginWriter::Write(Dir, Plugin));

	FPluginHeader Header;
	FString Error;
	const FString Path = FPaths::Combine(Dir, Plugin.FileName);
	if (!TestTrue(FString::Printf(TEXT("read header: %s"), *Error), FPluginHeader::ReadFromFile(Path, Header, Error)))
	{
		return false;
	}
	TestEqual(TEXT("file name"), Header.FileName, Plugin.FileName);
	TestEqual(TEXT("masters"), Header.Masters, Plugin.Masters);
	TestEqual(TEXT("author"), Header.Author, Plugin.Author);
	TestTrue(TEXT("light by flag"), Header.IsLight());
	TestFalse(TEXT("esp is not a master"), Header.IsMaster());

	FPluginScanResult Scan;
	TArray<FPluginRecordInfo> Seen;
	TestTrue(FString::Printf(TEXT("scan: %s"), *Error), CEData::ScanPlugin(Path, Header, Scan, Error, [&](const FPluginRecordInfo& R) { Seen.Add(R); }));
	TestEqual(TEXT("records"), Scan.NumRecords, 4);
	TestEqual(TEXT("groups"), Scan.NumGroups, 1);
	TestEqual(TEXT("new forms"), Scan.NumNewForms, 2);
	TestEqual(TEXT("overrides"), Scan.NumOverrides, 2);
	TestEqual(TEXT("deleted"), Scan.NumDeleted, 1);
	TestEqual(TEXT("compressed"), Scan.NumCompressed, 1);
	TestEqual(TEXT("by type"), Scan.RecordsByType.FindRef(CEData::MakeTag("WEAP")), 4);
	if (Seen.Num() == 4)
	{
		TestEqual(TEXT("override identity"), Seen[2].Form, FFormKey(TEXT("Base.esm"), 0x012345));
		TestEqual(TEXT("new form identity"), Seen[0].Form, FFormKey(TEXT("MyMod.esp"), 0x000801));
	}

	// Extension rules
	FTestPlugin Esl;
	Esl.FileName = TEXT("Small.esl");
	FPluginWriter::Write(Dir, Esl);
	FPluginHeader EslHeader;
	FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Esl.FileName), EslHeader, Error);
	TestTrue(TEXT(".esl is light"), EslHeader.IsLight());
	TestTrue(TEXT(".esl is a master"), EslHeader.IsMaster());

	// Corrupt: not a plugin, and garbage after the last record
	const FString NotPlugin = FPaths::Combine(Dir, TEXT("bad.esp"));
	FFileHelper::SaveStringToFile(TEXT("this is not a plugin at all"), *NotPlugin);
	TestFalse(TEXT("rejects non-plugin"), FPluginHeader::ReadFromFile(NotPlugin, EslHeader, Error));

	TArray<uint8> Bytes;
	FFileHelper::LoadFileToArray(Bytes, *Path);
	Bytes.Append({ 1, 2, 3 });
	const FString Trailing = FPaths::Combine(Dir, TEXT("trailing.esp"));
	FFileHelper::SaveArrayToFile(Bytes, *Trailing);
	TestFalse(TEXT("scan rejects trailing bytes"), CEData::ScanPlugin(Trailing, Header, Scan, Error));
	return true;
}

/**
 * Builds the real load order from an MO2 instance named in
 * <Project>/TestData/testdata.ini (git-ignored), for example:
 *
 *   [Mo2]
 *   Instance=D:\Modding\MyFallout4Instance
 *   Profile=Default
 *   ScanAll=false
 *
 * Any user can point it at their own setup. Skipped when the file is absent.
 * Plugin files copied into TestData/ are always fully scanned.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCERealLoadOrderTest, "CommonwealthEngine.Data.LoadOrder.RealData", LoadOrderTestFlags)
bool FCERealLoadOrderTest::RunTest(const FString&)
{
	const FString TestDataDir = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"));

	// Full record scan of plugin files copied into TestData/
	TArray<FString> LocalPlugins;
	for (const TCHAR* Ext : { TEXT("*.esm"), TEXT("*.esp"), TEXT("*.esl") })
	{
		TArray<FString> Found;
		IFileManager::Get().FindFiles(Found, *FPaths::Combine(TestDataDir, Ext), true, false);
		LocalPlugins.Append(Found);
	}
	for (const FString& Name : LocalPlugins)
	{
		const double Start = FPlatformTime::Seconds();
		FPluginHeader Header;
		FPluginScanResult Scan;
		FString Error;
		const FString Path = FPaths::Combine(TestDataDir, Name);
		if (!TestTrue(FString::Printf(TEXT("%s header: %s"), *Name, *Error), FPluginHeader::ReadFromFile(Path, Header, Error))
			|| !TestTrue(FString::Printf(TEXT("%s scan: %s"), *Name, *Error), CEData::ScanPlugin(Path, Header, Scan, Error)))
		{
			continue;
		}
		// HEDR's count includes groups. It is informational only: Fallout4.esm's
		// own count is stale (80,196 higher than its actual contents), while
		// DLC and mod plugins match exactly.
		if (Header.NumRecords != Scan.NumRecords + Scan.NumGroups)
		{
			AddInfo(FString::Printf(TEXT("%s: HEDR says %d records+groups, file contains %d"), *Name, Header.NumRecords, Scan.NumRecords + Scan.NumGroups));
		}
		AddInfo(FString::Printf(TEXT("%s: %d records (%d new, %d overrides, %d compressed), %d groups, %d types, %.2fs"),
			*Name, Scan.NumRecords, Scan.NumNewForms, Scan.NumOverrides, Scan.NumCompressed, Scan.NumGroups, Scan.RecordsByType.Num(),
			FPlatformTime::Seconds() - Start));
	}

	// Real load order from MO2
	const FString IniPath = FPaths::Combine(TestDataDir, TEXT("testdata.ini"));
	FString InstanceDir, Profile;
	bool bScanAll = false;
	if (IFileManager::Get().FileExists(*IniPath))
	{
		FConfigFile Ini;
		Ini.Read(IniPath);
		Ini.GetString(TEXT("Mo2"), TEXT("Instance"), InstanceDir);
		Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Profile);
		Ini.GetBool(TEXT("Mo2"), TEXT("ScanAll"), bScanAll);
	}
	if (InstanceDir.IsEmpty())
	{
		AddInfo(TEXT("No [Mo2] Instance in TestData/testdata.ini - MO2 load-order test skipped"));
		return true;
	}

	double Start = FPlatformTime::Seconds();
	FMo2Instance Mo2;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("load MO2 instance: %s"), *Error), FMo2Instance::Load(InstanceDir, Profile, Mo2, Error)))
	{
		return false;
	}
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();
	AddInfo(FString::Printf(TEXT("MO2 '%s': %d enabled mods, %d files in Data root, indexed in %.2fs"),
		*Mo2.ProfileName, Mo2.EnabledMods.Num(), DataRoot.Num(), FPlatformTime::Seconds() - Start));

	TArray<FString> Implicit = FLoadOrder::BaseGamePlugins();
	Implicit.Append(Mo2.ReadCccPlugins());
	const TArray<FString> Active = Mo2.ReadActivePlugins();

	Start = FPlatformTime::Seconds();
	const FLoadOrder Order = FLoadOrder::Build(Implicit, Active, [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		const FString* Path = DataRoot.Find(Name.ToLower());
		if (!Path)
		{
			Err = TEXT("Plugin file not found");
			return false;
		}
		return FPluginHeader::ReadFromFile(*Path, Out, Err);
	});
	AddInfo(FString::Printf(TEXT("Load order: %d active listed, %d loaded (%d full, %d light), %d issues, headers read in %.2fs"),
		Active.Num(), Order.Num(), Order.NumFull(), Order.NumLight(), Order.GetIssues().Num(), FPlatformTime::Seconds() - Start));

	for (const FLoadOrderIssue& Issue : Order.GetIssues())
	{
		AddInfo(FString::Printf(TEXT("  %s: %s"), *Issue.Plugin, *Issue.Message));
	}

	TestTrue(TEXT("Fallout4.esm loads first"), Order.Num() > 0 && Order[0].Header.FileName.Equals(TEXT("Fallout4.esm"), ESearchCase::IgnoreCase));

	// Round-trip every loaded plugin's slot through runtime IDs.
	int32 RoundTripFailures = 0;
	for (const FLoadOrder::FEntry& Entry : Order.GetEntries())
	{
		const FFormKey Key(Entry.Name, Entry.IsLight() ? 0x800 : 0x000801);
		RoundTripFailures += Order.FromRuntimeId(Order.ToRuntimeId(Key)) == Key ? 0 : 1;
	}
	TestEqual(TEXT("runtime id round trips"), RoundTripFailures, 0);

	if (bScanAll)
	{
		Start = FPlatformTime::Seconds();
		int64 Records = 0, NewForms = 0, Overrides = 0;
		int32 Failed = 0;
		for (const FLoadOrder::FEntry& Entry : Order.GetEntries())
		{
			FPluginScanResult Scan;
			if (!CEData::ScanPlugin(DataRoot[Entry.Header.FileName.ToLower()], Entry.Header, Scan, Error))
			{
				if (Failed++ < 10) AddError(Error);
				continue;
			}
			Records += Scan.NumRecords;
			NewForms += Scan.NumNewForms;
			Overrides += Scan.NumOverrides;
		}
		AddInfo(FString::Printf(TEXT("Scanned all %d plugins: %lld records (%lld new forms, %lld overrides), %d failed, %.1fs"),
			Order.Num(), Records, NewForms, Overrides, Failed, FPlatformTime::Seconds() - Start));
	}
	return true;
}

#endif
