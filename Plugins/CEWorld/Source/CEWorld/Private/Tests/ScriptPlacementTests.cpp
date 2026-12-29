// SPDX-License-Identifier: MIT
// Scripts' kept reference placements (FCEScriptPlacements): the decode's answer, kept per record; moved references first.
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEScriptPlacements.h"
#include "Misc/AutomationTest.h"

namespace ScriptPlacementTests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	FFormKey Key(uint32 Id) { return FFormKey(FName(TEXT("Test.esm")), Id); }

	/** A placed reference (REFR) at Position, rotated by Rotation, scaled by Scale. */
	TSharedPtr<const FRecordData> MakeReference(uint32 Id, const FVector3f& Position, const FVector3f& Rotation, float Scale)
	{
		const TSharedPtr<FRecordData> R = MakeShared<FRecordData>();
		R->Type = CEData::MakeTag("REFR");
		R->Form = Key(Id);
		R->Plugin = FName(TEXT("Test.esm"));
		R->BaseOverride = Key(0x10); // a reference decodes only with a base (NAME)
		auto Add = [&R](uint32 Tag, const void* Bytes, int32 Size)
		{
			FRecordData::FField F;
			F.Tag = Tag;
			F.Offset = R->Data.Num();
			F.Size = Size;
			R->Data.Append(static_cast<const uint8*>(Bytes), Size);
			R->Fields.Add(F);
		};
		const float Data[6] = { Position.X, Position.Y, Position.Z, Rotation.X, Rotation.Y, Rotation.Z };
		Add(CEData::MakeTag("DATA"), Data, sizeof(Data));
		Add(CEData::MakeTag("XSCL"), &Scale, sizeof(Scale));
		return R;
	}

	bool Same(const FPlacement& A, const FPlacement& B)
	{
		return A.Position.Equals(B.Position, 1e-4f) && A.Rotation.Equals(B.Rotation, 1e-4f) && FMath::IsNearlyEqual(A.Scale, B.Scale, 1e-4f);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptPlacementsDecodeTest, "CommonwealthEngine.World.Scripts.Placements.Decode", ScriptPlacementTests::Flags)
bool FCEScriptPlacementsDecodeTest::RunTest(const FString&)
{
	const TSharedPtr<const FRecordData> Record = ScriptPlacementTests::MakeReference(0x801, FVector3f(100.f, -250.f, 32.5f), FVector3f(0.1f, 0.2f, 1.5f), 2.f);
	FPlacedReference Decoded;
	TestTrue(TEXT("the record decodes"), CEData::DecodeReference(*Record, Decoded));

	FCEScriptPlacements Cache;
	FPlacement First;
	TestTrue(TEXT("placed"), Cache.Locate(ScriptPlacementTests::Key(0x801), Record, 0, First));
	TestTrue(TEXT("the decode's answer"), ScriptPlacementTests::Same(First, Decoded.Placement));
	TestEqual(TEXT("decoded once"), Cache.NumDecodes(), 1);

	FPlacement Again;
	TestTrue(TEXT("placed again"), Cache.Locate(ScriptPlacementTests::Key(0x801), Record, 0, Again));
	TestTrue(TEXT("kept answer: the same"), ScriptPlacementTests::Same(Again, Decoded.Placement));
	TestEqual(TEXT("kept answer: not decoded again"), Cache.NumDecodes(), 1);

	FPlacement None;
	TestFalse(TEXT("no record: not placed"), Cache.Locate(ScriptPlacementTests::Key(0x802), nullptr, 0, None));
	TestEqual(TEXT("no record: nothing kept"), Cache.Num(), 1);

	// Limit: emptied once full, so it never grows past it.
	FCEScriptPlacements Small;
	FPlacement P;
	for (uint32 i = 0; i < 5; ++i) Small.Locate(ScriptPlacementTests::Key(0x900 + i), ScriptPlacementTests::MakeReference(0x900 + i, FVector3f(float(i), 0.f, 0.f), FVector3f::ZeroVector, 1.f), 2, P);
	TestTrue(TEXT("limit kept"), Small.Num() <= 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptPlacementsOrderTest, "CommonwealthEngine.World.Scripts.Placements.MovedFirst", ScriptPlacementTests::Flags)
bool FCEScriptPlacementsOrderTest::RunTest(const FString&)
{
	const TSharedPtr<const FRecordData> Record = ScriptPlacementTests::MakeReference(0x801, FVector3f(10.f, 20.f, 30.f), FVector3f::ZeroVector, 1.f);
	FCEScriptPlacements Cache;
	FPlacement Kept;
	Cache.Locate(ScriptPlacementTests::Key(0x801), Record, 0, Kept); // the record's answer is kept

	FPlacement MovedTo;
	MovedTo.Position = FVector3f(500.f, 600.f, 700.f);
	FPlacement CharacterAt;
	CharacterAt.Position = FVector3f(-1.f, -2.f, -3.f);
	bool bMoved = true, bCharacter = false;
	int32 RecordAsks = 0;
	auto Character = [&](FPlacement& Out) { if (bCharacter) Out = CharacterAt; return bCharacter; };
	auto Moved = [&](FPlacement& Out) { if (bMoved) Out = MovedTo; return bMoved; };
	auto FromRecord = [&](FPlacement& Out) { ++RecordAsks; return Cache.Locate(ScriptPlacementTests::Key(0x801), Record, 0, Out); };

	FPlacement Out;
	TestTrue(TEXT("moved: placed"), FCEScriptPlacements::LocateInOrder(Character, Moved, FromRecord, Out));
	TestTrue(TEXT("a moved reference wins over its kept placement"), ScriptPlacementTests::Same(Out, MovedTo));
	TestEqual(TEXT("moved: the record isn't asked"), RecordAsks, 0);

	bCharacter = true;
	TestTrue(TEXT("character: placed"), FCEScriptPlacements::LocateInOrder(Character, Moved, FromRecord, Out));
	TestTrue(TEXT("a character's live position comes first"), ScriptPlacementTests::Same(Out, CharacterAt));

	bCharacter = bMoved = false;
	TestTrue(TEXT("back home: placed"), FCEScriptPlacements::LocateInOrder(Character, Moved, FromRecord, Out));
	TestTrue(TEXT("not moved: the record's placement"), ScriptPlacementTests::Same(Out, Kept));
	TestEqual(TEXT("not moved: the record asked"), RecordAsks, 1);
	TestEqual(TEXT("still decoded only once"), Cache.NumDecodes(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScriptPlacementsResetTest, "CommonwealthEngine.World.Scripts.Placements.NewData", ScriptPlacementTests::Flags)
bool FCEScriptPlacementsResetTest::RunTest(const FString&)
{
	FCEScriptPlacements Cache;
	const TSharedPtr<const FRecordData> Record = ScriptPlacementTests::MakeReference(0x801, FVector3f(1.f, 2.f, 3.f), FVector3f::ZeroVector, 1.f);
	FPlacement Out;
	Cache.Locate(ScriptPlacementTests::Key(0x801), Record, 0, Out);

	// New game data (or a record edit): the record cache holds a new record for the form; the kept answer no longer holds.
	const TSharedPtr<const FRecordData> Edited = ScriptPlacementTests::MakeReference(0x801, FVector3f(9.f, 8.f, 7.f), FVector3f::ZeroVector, 1.f);
	TestTrue(TEXT("new record: placed"), Cache.Locate(ScriptPlacementTests::Key(0x801), Edited, 0, Out));
	TestTrue(TEXT("new record: its placement"), Out.Position.Equals(FVector3f(9.f, 8.f, 7.f), 1e-4f));
	TestEqual(TEXT("new record: decoded again"), Cache.NumDecodes(), 2);
	TestTrue(TEXT("new record: kept"), Cache.Locate(ScriptPlacementTests::Key(0x801), Edited, 0, Out) && Cache.NumDecodes() == 2);

	// The record a kept answer came from gone (the record cache emptied) and read again: decoded again, even if the new
	// copy happens to sit where the old one did.
	TSharedPtr<const FRecordData> Old = ScriptPlacementTests::MakeReference(0x803, FVector3f(4.f, 4.f, 4.f), FVector3f::ZeroVector, 1.f);
	Cache.Locate(ScriptPlacementTests::Key(0x803), Old, 0, Out);
	Old.Reset();
	const TSharedPtr<const FRecordData> Reread = ScriptPlacementTests::MakeReference(0x803, FVector3f(5.f, 5.f, 5.f), FVector3f::ZeroVector, 1.f);
	TestTrue(TEXT("re-read: placed"), Cache.Locate(ScriptPlacementTests::Key(0x803), Reread, 0, Out));
	TestTrue(TEXT("re-read: the new record's placement"), Out.Position.Equals(FVector3f(5.f, 5.f, 5.f), 1e-4f));
	TestEqual(TEXT("re-read: decoded again"), Cache.NumDecodes(), 4);

	Cache.Reset();
	TestEqual(TEXT("reset: empty"), Cache.Num(), 0);
	TestTrue(TEXT("reset: placed again"), Cache.Locate(ScriptPlacementTests::Key(0x801), Edited, 0, Out));
	TestEqual(TEXT("reset: decoded again"), Cache.NumDecodes(), 5);
	return true;
}

#endif
