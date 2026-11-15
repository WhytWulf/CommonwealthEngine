// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/Packages.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/Mo2Instance.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"

/** AI packages across the modlist: every PACK decodes and resolves against its template; a known vanilla one exactly. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPackagesRealTest, "CommonwealthEngine.Data.Records.PackagesReal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEPackagesRealTest::RunTest(const FString&)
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

	// DmndRebeccaVisitDugoutInnPackage20x4: 20:00 for four hours, sandbox in the Dugout Inn, two conditions, from the Sandbox template.
	FPackageInfo Rebecca;
	if (TestTrue(TEXT("Rebecca's package resolves"), CEData::ResolvePackage(Db, FFormKey(FName(TEXT("Fallout4.esm")), 0x0644CE), Rebecca, &Error)))
	{
		TestEqual(TEXT("editor id"), Rebecca.EditorId, FString(TEXT("DmndRebeccaVisitDugoutInnPackage20x4")));
		TestEqual(TEXT("hour"), int32(Rebecca.Hour), 20);
		TestEqual(TEXT("four hours"), Rebecca.DurationMinutes, 240);
		TestEqual(TEXT("its conditions"), Rebecca.Conditions.Num(), 2);
		TestEqual(TEXT("template"), Rebecca.Template.LocalId, 0x2CB1u);
		const FPackageInput* Location = Rebecca.FindInput(TEXT("Location"));
		if (TestNotNull(TEXT("a location"), Location))
		{
			TestEqual(TEXT("in a cell"), Location->Location.Type, int32(FPackageLocation::Cell));
			TestEqual(TEXT("the Dugout Inn"), Location->Location.Form.LocalId, 0x1E5Du);
		}
		const FPackageInput* Sitting = Rebecca.FindInput(TEXT("Allow Sitting"));
		if (TestNotNull(TEXT("allow sitting"), Sitting)) TestEqual(TEXT("sits"), Sitting->Integer, 1);
		if (TestEqual(TEXT("tree: sequence of travel, unlock doors, sandbox"), Rebecca.Tree.Num(), 4))
		{
			TestEqual(TEXT("a sequence"), Rebecca.Tree[0].Type, FString(TEXT("Sequence")));
			TestEqual(TEXT("of three"), Rebecca.Tree[0].ChildCount, 3);
			TestEqual(TEXT("travel"), Rebecca.Tree[1].Procedure, FString(TEXT("Travel")));
			TestEqual(TEXT("travel's condition"), Rebecca.Tree[1].Conditions.Num(), 1);
			TestEqual(TEXT("sandbox"), Rebecca.Tree[3].Procedure, FString(TEXT("Sandbox")));
			TestTrue(TEXT("sandbox reads the location"), Rebecca.Tree[3].Inputs.Contains(2));
		}
		TestTrue(TEXT("on at 21:30"), Rebecca.IsScheduled(21.5f));
		TestTrue(TEXT("on at 23:59"), Rebecca.IsScheduled(23.99f));
		TestFalse(TEXT("off at 0:30"), Rebecca.IsScheduled(0.5f));
		TestFalse(TEXT("off at noon"), Rebecca.IsScheduled(12.f));
	}

	int32 Packages = 0, Failed = 0;
	TMap<FString, int32> Procedures;
	Db.ForEachForm([&](const FFormKey& Form, const FFormDatabase::FLocation& Loc)
	{
		if (Loc.bDeleted || Loc.Type != CEData::MakeTag("PACK")) return;
		++Packages;
		FPackageInfo Info;
		FString Why;
		if (!CEData::ResolvePackage(Db, Form, Info, &Why))
		{
			if (++Failed <= 5) AddWarning(FString::Printf(TEXT("%s: %s"), *Form.ToString(), *Why));
			return;
		}
		for (const FPackageBranch& B : Info.Tree) if (B.IsProcedure()) Procedures.FindOrAdd(B.Procedure)++;
	});
	Procedures.ValueSort(TGreater<int32>());
	FString Summary;
	for (const TPair<FString, int32>& P : Procedures) Summary += FString::Printf(TEXT("%s %d, "), *P.Key, P.Value);
	AddInfo(FString::Printf(TEXT("%d packages, %d unresolved; procedures: %s"), Packages, Failed, *Summary));
	TestTrue(TEXT("found the packages"), Packages > 3000);
	TestTrue(TEXT("no more than 0.5% unresolved (bad mod data)"), Failed * 200 <= Packages);
	return true;
}

#endif
