// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEUI/As3Player.h"
#include "Misc/AutomationTest.h"

using namespace CEUI::As3;

/** Typing into text fields: an HTML field keeps its markup (LooksMenu's preset name field is "<p align="center"></p>"). */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCETextFieldEditTest, "CommonwealthEngine.UI.As3.TextFieldEdit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCETextFieldEditTest::RunTest(const FString&)
{
	TestEqual(TEXT("plain: typed"), EditFieldEnd(TEXT("Ab"), false, TEXT("c"), false), FString(TEXT("Abc")));
	TestEqual(TEXT("plain: backspace"), EditFieldEnd(TEXT("Abc"), false, FString(), true), FString(TEXT("Ab")));
	const FString Empty = TEXT("<p align=\"center\"></p>");
	FString T = Empty;
	for (const TCHAR C : FString(TEXT("Me & <You>"))) T = EditFieldEnd(T, true, FString::Chr(C), false);
	TestEqual(TEXT("html: typed inside its paragraph, escaped"), T, FString(TEXT("<p align=\"center\">Me &amp; &lt;You&gt;</p>")));
	TestEqual(TEXT("html: length without markup"), FieldTextLength(T, true), 10);
	T = EditFieldEnd(T, true, FString(), true);
	TestEqual(TEXT("html: backspace takes an entity whole"), T, FString(TEXT("<p align=\"center\">Me &amp; &lt;You</p>")));
	TestEqual(TEXT("html: nested closing tags"), EditFieldEnd(TEXT("<p><font size=\"20\">ab</font></p>"), true, TEXT("c"), false),
		FString(TEXT("<p><font size=\"20\">abc</font></p>")));
	TestEqual(TEXT("html: backspace on empty keeps the markup"), EditFieldEnd(Empty, true, FString(), true), Empty);
	return true;
}

#endif
