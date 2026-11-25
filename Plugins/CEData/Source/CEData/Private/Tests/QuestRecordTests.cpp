// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/QuestRecords.h"
#include "CEData/RecordData.h"
#include "PluginBuilder.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

/** A quest's stages, log entries (with conditions), objectives and aliases; dialogue responses know their topic. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEQuestRecordTest, "CommonwealthEngine.Data.Records.Quest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEQuestRecordTest::RunTest(const FString&)
{
	const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), TEXT("Quest"));
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	IFileManager::Get().MakeDirectory(*Dir, true);

	// GetStageDone(this quest, 10) == 1.
	const FTestField StageDone = FFieldWriter("CTDA").Add(uint8(0)).Zeros(3).Add(1.f).Add(uint16(59)).Zeros(2).Add(uint32(0x800)).Add(uint32(10))
		.Add(uint32(0)).Add(uint32(0)).Add(int32(-1));
	FPluginBuilder P({}, 0x1);
	P.BeginGroup(Tag("QUST"), 0);
	P.Record("QUST", 0x800, {
		Str("EDID", TEXT("TestQuest")), Str("FULL", TEXT("Out of Time")),
		FFieldWriter("DNAM").Add(uint16(0x1 | 0x100)).Add(uint8(60)).Zeros(5).Add(uint8(1)).Zeros(3),
		FFieldWriter("INDX").Add(uint16(0)).Add(uint8(0x02)).Add(uint8(0)),
		FFieldWriter("QSDT").Add(uint8(0)),
		FFieldWriter("INDX").Add(uint16(20)).Add(uint8(0)).Add(uint8(0)),
		FFieldWriter("QSDT").Add(uint8(0)), StageDone, Str("CNAM", TEXT("After ten")),
		FFieldWriter("QSDT").Add(uint8(0x1)), Str("CNAM", TEXT("Otherwise")), Form("NAM0", 0x801),
		FFieldWriter("QOBJ").Add(uint16(10)), FFieldWriter("FNAM").Add(uint32(0)), Str("NNAM", TEXT("Leave the vault")), FFieldWriter("QSTA").Add(int32(1)).Add(uint32(0)),
		FFieldWriter("ANAM").Add(uint32(3)),
		FFieldWriter("ALST").Add(int32(0)), Str("ALID", TEXT("Door")), FFieldWriter("FNAM").Add(uint32(0x2)), Form("ALFR", 0x900), FFieldWriter("ALED"),
		FFieldWriter("ALLS").Add(int32(1)), Str("ALID", TEXT("Place")), FFieldWriter("FNAM").Add(uint32(0)), Form("ALFL", 0x901), FFieldWriter("ALED"),
		FFieldWriter("ALST").Add(int32(2)), Str("ALID", TEXT("Marker")), FFieldWriter("FNAM").Add(uint32(0)), FFieldWriter("ALFA").Add(int32(1)), Form("ALRT", 0x902), FFieldWriter("ALED"),
		// As the game writes a collection: ALCS, ALMI, then ALST with the same id carrying its name and flags.
		FFieldWriter("ALCS").Add(int32(3)), FFieldWriter("ALMI").Add(uint8(0)), FFieldWriter("ALST").Add(int32(3)), Str("ALID", TEXT("Workshops")),
		FFieldWriter("FNAM").Add(uint32(0x8)), FFieldWriter("ALED"),
		FFieldWriter("ALST").Add(int32(4)), Str("ALID", TEXT("NearDoor")), FFieldWriter("FNAM").Add(uint32(0x20)), FFieldWriter("ALNA").Add(int32(0)),
		FFieldWriter("ALNT").Add(int32(1)), FFieldWriter("ALED") });
	P.Record("QUST", 0x801, { Str("EDID", TEXT("NextQuest")) });
	P.EndGroup();
	P.BeginGroup(Tag("DIAL"), 0);
	P.Record("DIAL", 0xA00, { Str("EDID", TEXT("TestTopic")), Form("QNAM", 0x800) });
	P.BeginGroup(0xA00, 7);
	P.Record("INFO", 0xA01, {});
	P.EndGroup();
	P.EndGroup();
	verify(P.Save(FPaths::Combine(Dir, TEXT("Quest.esm"))));

	const FLoadOrder Order = FLoadOrder::Build({ TEXT("Quest.esm") }, {}, [&](const FString& Name, FPluginHeader& Out, FString& Err)
	{
		return FPluginHeader::ReadFromFile(FPaths::Combine(Dir, Name), Out, Err);
	});
	FFormDatabase Db;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("build: %s"), *Error), Db.Build(Order, [&](const FString& Name) { return FPaths::Combine(Dir, Name); }, Error))) return false;
	const FName Plugin(TEXT("Quest.esm"));
	TestEqual(TEXT("response's topic"), Db.GetInfoTopic(FFormKey(Plugin, 0xA01)), FFormKey(Plugin, 0xA00));
	TestTrue(TEXT("a topic has no topic"), Db.GetInfoTopic(FFormKey(Plugin, 0xA00)).IsNull());

	FRecordData R;
	FQuestRecord Q;
	if (!TestTrue(TEXT("read"), Db.Read(FFormKey(Plugin, 0x800), R, Error)) || !TestTrue(TEXT("decode"), CEData::DecodeQuest(R, false, Q, &Error))) return false;
	TestEqual(TEXT("editor id"), Q.EditorId, FString(TEXT("TestQuest")));
	TestEqual(TEXT("name"), Q.Name.Inline, FString(TEXT("Out of Time")));
	TestTrue(TEXT("start game enabled"), Q.IsStartGameEnabled());
	TestEqual(TEXT("priority"), int32(Q.Priority), 60);
	TestEqual(TEXT("type"), int32(Q.Type), 1);
	if (TestEqual(TEXT("stages"), Q.Stages.Num(), 2))
	{
		TestEqual(TEXT("start-up stage"), int32(Q.Stages[0].Flags), int32(FQuestRecord::StartUpStage));
		const FQuestRecord::FStage* S = Q.FindStage(20);
		if (TestNotNull(TEXT("stage 20"), S) && TestEqual(TEXT("two entries"), S->LogEntries.Num(), 2))
		{
			TestEqual(TEXT("first entry's condition"), S->LogEntries[0].Conditions.Num(), 1);
			TestEqual(TEXT("its function"), int32(S->LogEntries[0].Conditions[0].Function), 59);
			TestEqual(TEXT("its text"), S->LogEntries[0].Text.Inline, FString(TEXT("After ten")));
			TestTrue(TEXT("second has none"), S->LogEntries[1].Conditions.IsEmpty());
			TestEqual(TEXT("completes"), int32(S->LogEntries[1].Flags), 1);
			TestEqual(TEXT("next quest"), S->LogEntries[1].NextQuest, FFormKey(Plugin, 0x801));
		}
	}
	const FQuestRecord::FObjective* O = Q.FindObjective(10);
	if (TestNotNull(TEXT("objective 10"), O))
	{
		TestEqual(TEXT("its text"), O->Text.Inline, FString(TEXT("Leave the vault")));
		TestEqual(TEXT("its target alias"), O->TargetAliases.Num() == 1 ? O->TargetAliases[0] : -1, 1);
	}
	if (TestEqual(TEXT("aliases"), Q.Aliases.Num(), 5))
	{
		TestEqual(TEXT("door name"), Q.Aliases[0].Name, FString(TEXT("Door")));
		TestTrue(TEXT("optional"), Q.Aliases[0].IsOptional());
		TestEqual(TEXT("forced"), Q.Aliases[0].ForcedReference, FFormKey(Plugin, 0x900));
		TestTrue(TEXT("location"), Q.Aliases[1].Kind == FQuestRecord::FAlias::EKind::Location);
		TestEqual(TEXT("specific location"), Q.Aliases[1].SpecificLocation, FFormKey(Plugin, 0x901));
		TestEqual(TEXT("location alias"), Q.Aliases[2].LocationAlias, 1);
		TestEqual(TEXT("ref type"), Q.Aliases[2].LocationRefType, FFormKey(Plugin, 0x902));
		TestTrue(TEXT("collection"), Q.Aliases[3].Kind == FQuestRecord::FAlias::EKind::Collection);
		TestEqual(TEXT("collection's ALST continues it"), Q.Aliases[3].Name, FString(TEXT("Workshops")));
		TestEqual(TEXT("collection flags"), Q.Aliases[3].Flags, uint32(0x8));
		TestTrue(TEXT("alias by id"), Q.FindAlias(3) == &Q.Aliases[3]);
		TestEqual(TEXT("near alias"), Q.Aliases[4].NearAlias, 0);
		TestEqual(TEXT("near type"), Q.Aliases[4].NearType, 1);
		TestTrue(TEXT("loaded area"), Q.Aliases[4].IsInLoadedArea());
		TestEqual(TEXT("others aren't near"), Q.Aliases[0].NearAlias, int32(INDEX_NONE));
	}
	return true;
}

#endif
