// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "PluginBuilder.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

/**
 * What a game update tends to leave behind must not stop the load order: a plugin cut short (an interrupted
 * download), one whose master is gone, a missing implicit plugin (Creation Club content no longer installed), a plugin
 * with a newer header version and record types this engine has never seen.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELoadOrderRobustnessTest, "CommonwealthEngine.Data.LoadOrder.Robustness",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCELoadOrderRobustnessTest::RunTest(const FString&)
{
	const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), TEXT("Robustness"));
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	IFileManager::Get().MakeDirectory(*Dir, true);

	FPluginBuilder Base({}, 0x1);
	Base.BeginGroup(Tag("GLOB"), 0);
	Base.Record("GLOB", 0x800, { Str("EDID", TEXT("BaseGlobal")) });
	Base.EndGroup();
	verify(Base.Save(FPaths::Combine(Dir, TEXT("Base.esm"))));

	// Broken.esp: two globals, then cut off in the middle of the second.
	FPluginBuilder Broken({ TEXT("Base.esm") });
	Broken.BeginGroup(Tag("GLOB"), 0);
	Broken.Record("GLOB", 0x01000900, { Str("EDID", TEXT("BrokenFirst")) });
	Broken.Record("GLOB", 0x01000901, { Str("EDID", TEXT("BrokenSecond")), FFieldWriter("FLTV").Add(1.f) });
	Broken.EndGroup();
	const FString BrokenPath = FPaths::Combine(Dir, TEXT("Broken.esp"));
	verify(Broken.Save(BrokenPath));
	TArray<uint8> Bytes;
	verify(FFileHelper::LoadFileToArray(Bytes, *BrokenPath));
	Bytes.SetNum(Bytes.Num() - 6);
	verify(FFileHelper::SaveArrayToFile(Bytes, *BrokenPath));

	// Orphan.esp needs a master nobody has.
	FPluginBuilder Orphan({ TEXT("Gone.esm") });
	Orphan.BeginGroup(Tag("GLOB"), 0);
	Orphan.Record("GLOB", 0x01000A00, { Str("EDID", TEXT("Orphan")) });
	Orphan.EndGroup();
	verify(Orphan.Save(FPaths::Combine(Dir, TEXT("Orphan.esp"))));

	// Later.esp: after the broken one, with a record type nobody knows (kept, not choked on).
	FPluginBuilder Later({ TEXT("Base.esm") });
	Later.BeginGroup(Tag("GLOB"), 0);
	Later.Record("GLOB", 0x01000B00, { Str("EDID", TEXT("LaterGlobal")), FFieldWriter("ZZZZ").Add(uint32(7)) });
	Later.EndGroup();
	Later.BeginGroup(Tag("NEWT"), 0);
	Later.Record("NEWT", 0x01000B01, { Str("EDID", TEXT("FromTheFuture")) });
	Later.EndGroup();
	verify(Later.Save(FPaths::Combine(Dir, TEXT("Later.esp"))));

	const FLoadOrder Order = FLoadOrder::Build({ TEXT("Base.esm"), TEXT("ccNoLongerInstalled.esl") },
		{ TEXT("Broken.esp"), TEXT("Orphan.esp"), TEXT("Later.esp") }, [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		return FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Name), Out, Err);
	});
	TestEqual(TEXT("plugins kept"), Order.Num(), 3);
	TestNull(TEXT("the orphan is left out"), Order.Find(FName(TEXT("Orphan.esp"))));
	TestTrue(TEXT("and says why"), Order.GetIssues().ContainsByPredicate([](const FLoadOrderIssue& I) { return I.Plugin == TEXT("Orphan.esp") && I.Message.Contains(TEXT("Gone.esm")); }));
	TestFalse(TEXT("a missing implicit plugin isn't an issue"), Order.GetIssues().ContainsByPredicate([](const FLoadOrderIssue& I) { return I.Plugin.StartsWith(TEXT("cc")); }));

	FFormDatabase Db;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("database despite the broken plugin: %s"), *Error), Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error)))
	{
		return false;
	}
	TestEqual(TEXT("one plugin read in part"), Db.GetScanIssues().Num(), 1);
	const FName BrokenName(TEXT("Broken.esp")), LaterName(TEXT("Later.esp"));
	TestNotNull(TEXT("the broken plugin's records before the cut"), Db.Find(FFormKey(BrokenName, 0x900)));
	TestNotNull(TEXT("the plugin after it"), Db.Find(FFormKey(LaterName, 0xB00)));
	TestNotNull(TEXT("unknown record types indexed"), Db.Find(FFormKey(LaterName, 0xB01)));
	FRecordData R;
	TestTrue(TEXT("a record with an unknown field reads"), Db.Read(FFormKey(LaterName, 0xB00), R, Error) && R.GetString(CEData::MakeTag("EDID")) == TEXT("LaterGlobal"));

	// The game's own master can't be done without.
	verify(FFileHelper::SaveArrayToFile(TArray<uint8>({ 'T', 'E', 'S', '4' }), *FPaths::Combine(Dir, TEXT("Base.esm"))));
	FFormDatabase Without;
	FString Fatal;
	TestFalse(TEXT("an unreadable first master stops the load"), Without.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Fatal));
	return true;
}

#endif
