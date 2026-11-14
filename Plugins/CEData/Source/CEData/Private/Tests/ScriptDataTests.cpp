// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/Mo2Instance.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/ScriptData.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"

namespace ScriptDataTests
{
	constexpr EAutomationTestFlags SdFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;
	constexpr uint32 SdTag(const char (&S)[5]) { return uint32(S[0]) | uint32(S[1]) << 8 | uint32(S[2]) << 16 | uint32(S[3]) << 24; }

	struct FBytes
	{
		TArray<uint8> B;
		template <typename T> FBytes& Add(T V) { B.Append(reinterpret_cast<const uint8*>(&V), sizeof(T)); return *this; }
		FBytes& Str(const char* S) { const uint16 N = uint16(FCStringAnsi::Strlen(S)); Add(N); B.Append(reinterpret_cast<const uint8*>(S), N); return *this; }
		FBytes& Object(uint32 Id, int16 Alias = -1) { return Add(uint16(0)).Add(Alias).Add(Id); }
	};

	FRecordData MakeRecord(uint32 Type, const TArray<uint8>& Vmad)
	{
		FRecordData R;
		R.Type = Type;
		R.Plugin = TEXT("Test.esp");
		R.Masters = { TEXT("Fallout4.esm") };
		R.Data = Vmad;
		R.Fields.Add({ SdTag("VMAD"), 0, Vmad.Num() });
		return R;
	}
}
using namespace ScriptDataTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptDataTest, "CommonwealthEngine.Data.Records.ScriptAttachments", ScriptDataTests::SdFlags)
bool FCEScriptDataTest::RunTest(const FString&)
{
	// A reference with DefaultActivateSelf: PlayerOnly = true, a form array, and a struct property.
	FBytes V;
	V.Add(int16(6)).Add(int16(2)).Add(uint16(1));
	V.Str("DefaultActivateSelf").Add(uint8(0)).Add(uint16(3));
	V.Str("PlayerOnly").Add(uint8(5)).Add(uint8(1)).Add(uint8(1));
	V.Str("TriggeredByReferences").Add(uint8(11)).Add(uint8(1)).Add(uint32(2)).Object(0x00001234).Object(0x01000ABC);
	V.Str("Settings").Add(uint8(7)).Add(uint8(1)).Add(uint32(2))
		.Str("Delay").Add(uint8(4)).Add(uint8(1)).Add(2.5f)
		.Str("Label").Add(uint8(2)).Add(uint8(1)).Str("Hello");
	FScriptData Data;
	FString Error;
	if (!TestTrue(TEXT("decodes"), CEData::DecodeScripts(MakeRecord(SdTag("REFR"), V.B), Data, &Error))) { AddError(Error); return false; }
	if (!TestEqual(TEXT("one script"), Data.Scripts.Num(), 1)) return false;
	const FScriptAttachment& S = Data.Scripts[0];
	TestEqual(TEXT("name"), S.ScriptName, FString(TEXT("DefaultActivateSelf")));
	if (!TestEqual(TEXT("properties"), S.Properties.Num(), 3)) return false;
	TestTrue(TEXT("bool"), S.Properties[0].Value.Type == FScriptPropertyValue::EType::Bool && S.Properties[0].Value.Bool);
	const FScriptPropertyValue& Arr = S.Properties[1].Value;
	TestEqual(TEXT("array elements"), Arr.Elements.Num(), 2);
	if (Arr.Elements.Num() == 2)
	{
		TestTrue(TEXT("master's form"), Arr.Elements[0].Form == FFormKey(TEXT("Fallout4.esm"), 0x1234));
		TestTrue(TEXT("the plugin's own form"), Arr.Elements[1].Form == FFormKey(TEXT("Test.esp"), 0xABC));
	}
	const FScriptPropertyValue& St = S.Properties[2].Value;
	TestTrue(TEXT("struct members"), St.Members.Num() == 2 && St.Members[0].Value.Float == 2.5f && St.Members[1].Value.String == TEXT("Hello"));

	// A quest: fragment script with a stage 10 fragment and an alias with a script.
	FBytes Q;
	Q.Add(int16(6)).Add(int16(2)).Add(uint16(0));
	Q.Add(int8(3)).Add(uint16(1)).Str("Fragments:Quests:QF_MQ101").Add(uint8(0)).Add(uint16(0));
	Q.Add(uint32(10)).Add(uint32(0)).Add(uint8(1)).Str("Fragments:Quests:QF_MQ101").Str("Fragment_Stage_0010_Item_00");
	Q.Add(uint16(1)).Object(0x00012345, 4).Add(int16(6)).Add(int16(2)).Add(uint16(1)).Str("MQ101PlayerScript").Add(uint8(0)).Add(uint16(0));
	if (!TestTrue(TEXT("quest decodes"), CEData::DecodeScripts(MakeRecord(SdTag("QUST"), Q.B), Data, &Error))) { AddError(Error); return false; }
	TestEqual(TEXT("fragment script"), Data.FragmentScript.ScriptName, FString(TEXT("Fragments:Quests:QF_MQ101")));
	TestTrue(TEXT("stage fragment"), Data.Fragments.Num() == 1 && Data.Fragments[0].Stage == 10 && Data.Fragments[0].Function == TEXT("Fragment_Stage_0010_Item_00"));
	TestTrue(TEXT("alias 4 script"), Data.AliasScripts.Contains(4) && Data.AliasScripts[4].Num() == 1 && Data.AliasScripts[4][0].ScriptName == TEXT("MQ101PlayerScript"));

	// Truncated data is rejected.
	TArray<uint8> Cut = V.B;
	Cut.SetNum(Cut.Num() - 3);
	TestFalse(TEXT("truncated VMAD fails"), CEData::DecodeScripts(MakeRecord(SdTag("REFR"), Cut), Data));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptDataRealTest, "CommonwealthEngine.Data.Records.ScriptAttachmentsReal", ScriptDataTests::SdFlags)
bool FCEScriptDataRealTest::RunTest(const FString&)
{
	const FString IniPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"), TEXT("testdata.ini"));
	FString InstanceDir, Profile;
	if (IFileManager::Get().FileExists(*IniPath))
	{
		FConfigFile Ini;
		Ini.Read(IniPath);
		Ini.GetString(TEXT("Mo2"), TEXT("Instance"), InstanceDir);
		Ini.GetString(TEXT("Mo2"), TEXT("Profile"), Profile);
	}
	if (InstanceDir.IsEmpty())
	{
		AddInfo(TEXT("No [Mo2] Instance in TestData/testdata.ini - skipped"));
		return true;
	}
	FMo2Instance Mo2;
	FString Error;
	if (!TestTrue(TEXT("MO2"), FMo2Instance::Load(InstanceDir, Profile, Mo2, Error))) return false;
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();
	TArray<FString> Implicit = FLoadOrder::BaseGamePlugins();
	Implicit.Append(Mo2.ReadCccPlugins());
	const FLoadOrder Order = FLoadOrder::Build(Implicit, Mo2.ReadActivePlugins(), [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		const FString* Path = DataRoot.Find(Name.ToLower());
		return Path ? FPluginHeader::ReadFromFile(*Path, Out, Err) : (Err = TEXT("not found"), false);
	});
	FFormDatabase Db;
	if (!TestTrue(TEXT("database"), Db.Build(Order, [&](const FString& Name) { return DataRoot.FindRef(Name.ToLower()); }, Error))) return false;

	// Every record of the types that carry scripts, across the whole load order.
	const TSet<uint32> Types = { SdTag("QUST"), SdTag("INFO"), SdTag("SCEN"), SdTag("PACK"), SdTag("PERK"), SdTag("TERM"), SdTag("REFR"), SdTag("ACHR"),
		SdTag("ACTI"), SdTag("DOOR"), SdTag("CONT"), SdTag("NPC_"), SdTag("FURN"), SdTag("MGEF"), SdTag("WEAP"), SdTag("ARMO"), SdTag("MISC"), SdTag("BOOK") };
	const double Start = FPlatformTime::Seconds();
	int32 WithScripts = 0, Failed = 0, Read = 0;
	TMap<FString, int32> FailedByPlugin;
	Db.ForEachForm([&](const FFormKey& Form, const FFormDatabase::FLocation& Loc)
	{
		if (Loc.bDeleted || !Types.Contains(Loc.Type)) return;
		FRecordData Record;
		FString Why;
		if (!Db.Read(Form, Record, Why) || !Record.Has(SdTag("VMAD"))) return;
		++Read;
		FScriptData Data;
		if (CEData::DecodeScripts(Record, Data, &Why)) { WithScripts += Data.IsEmpty() ? 0 : 1; return; }
		FailedByPlugin.FindOrAdd(Record.Plugin.ToString())++;
		if (++Failed <= 5) AddWarning(FString::Printf(TEXT("%s (%s): %s"), *Form.ToString(), *Record.Plugin.ToString(), *Why));
	});
	AddInfo(FString::Printf(TEXT("%d records with VMAD, %d with scripts, %d malformed, in %.1f s"), Read, WithScripts, Failed, FPlatformTime::Seconds() - Start));
	for (const TPair<FString, int32>& P : FailedByPlugin) AddInfo(FString::Printf(TEXT("  malformed in %s: %d"), *P.Key, P.Value));
	TestTrue(TEXT("found scripted records"), WithScripts > 10000);
	TestTrue(TEXT("no more than 0.1% malformed (bad mod data)"), Failed * 1000 <= Read);
	return true;
}

#endif
