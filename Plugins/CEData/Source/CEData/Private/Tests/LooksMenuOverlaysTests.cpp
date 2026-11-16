// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/LooksMenuOverlays.h"
#include "Misc/AutomationTest.h"

/** LooksMenu overlay lists and translation files, as overlay mods ship them. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELooksOverlaysTest, "CommonwealthEngine.Data.LooksMenuOverlays",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCELooksOverlaysTest::RunTest(const FString&)
{
	const FString Json = TEXT(R"([
		{ "id": "Tat_Back", "name": "$Tat Back", "slots": [ { "slot": 3, "material": "overlays\\Tats\\Back.BGEM" } ], "playable": true, "gender": 1 },
		{ "id": "Tat_Face", "slots": [ { "slot": 2, "material": "Materials\\overlays\\Tats\\Face.bgem" } ] },
		{ "id": "NoSlots", "slots": [] }
	])");
	TArray<FLooksOverlay> Overlays;
	FString Error;
	if (!TestTrue(Error, CEData::ParseLooksOverlays(Json, TEXT("Tats.esp"), Overlays, Error))) return false;
	if (!TestEqual(TEXT("overlays with slots"), Overlays.Num(), 2)) return false;
	TestEqual(TEXT("material path"), Overlays[0].Slots[0].Material, FString(TEXT("materials/overlays/tats/back.bgem")));
	TestEqual(TEXT("prefixed path"), Overlays[1].Slots[0].Material, FString(TEXT("materials/overlays/tats/face.bgem")));
	TestEqual(TEXT("slot"), Overlays[1].Slots[0].Slot, 2);
	TestTrue(TEXT("female fits"), Overlays[0].Fits(true));
	TestFalse(TEXT("male doesn't"), Overlays[0].Fits(false));
	TestTrue(TEXT("no gender fits both"), Overlays[1].Fits(false) && Overlays[1].Fits(true));
	TestEqual(TEXT("name defaults to id"), Overlays[1].Name, FString(TEXT("Tat_Face")));
	TestEqual(TEXT("key"), Overlays[0].Key(), FString(TEXT("Tats.esp|Tat_Back")));

	// UTF-16 with a byte order mark, as the mods' translation files are.
	const FString Text = TEXT("$Tat Back\tBack Tattoo\r\n$Other\tOther\r\n");
	TArray<uint8> Bytes = { 0xFF, 0xFE };
	for (const TCHAR C : Text) { Bytes.Add(uint8(C & 0xFF)); Bytes.Add(uint8(C >> 8)); }
	TMap<FString, FString> Names;
	CEData::ParseTranslations(Bytes, Names);
	TestEqual(TEXT("translated"), Names.FindRef(TEXT("$Tat Back")), FString(TEXT("Back Tattoo")));
	TestEqual(TEXT("entries"), Names.Num(), 2);
	return true;
}

#endif
