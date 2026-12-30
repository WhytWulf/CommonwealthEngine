// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "../CESamMenu.h"
#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESamMenuCompileTest, "CommonwealthEngine.Game.SamMenu.Compile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCESamMenuCompileTest::RunTest(const FString& Parameters)
{
	// A list menu with its own rows (the shape of SAM's Looks page): each row's func must reach the movie as numbers.
	const FString Looks = TEXT("{\"type\":\"list\",\"update\":true,\"list\":[")
		TEXT("{\"name\":\"$SAM_ShowLooksMenu\",\"func\":{\"type\":\"sam\",\"name\":\"ShowLooksMenu\"}},")
		TEXT("{\"name\":\"$SAM_BodyMorphsMenu\",\"func\":{\"type\":\"menu\",\"name\":\"BodyMorphCategories\"}}]}");
	TArray<FString> Bad;
	const FString Out = CESamMenu::CompileMenuJson(Looks, Bad);
	TestTrue(TEXT("compiles"), !Out.IsEmpty());
	TestEqual(TEXT("nothing the movie can't call"), Bad.Num(), 0);
	TSharedPtr<FJsonObject> Menu;
	const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Out);
	if (!TestTrue(TEXT("reads back"), FJsonSerializer::Deserialize(Reader, Menu) && Menu.IsValid())) return false;
	TestEqual(TEXT("menu type list"), Menu->GetNumberField(TEXT("type")), 3.0);
	const TArray<TSharedPtr<FJsonValue>>& Rows = Menu->GetArrayField(TEXT("list"));
	if (!TestEqual(TEXT("two rows"), Rows.Num(), 2)) return false;
	const TSharedPtr<FJsonObject> Sam = Rows[0]->AsObject()->GetObjectField(TEXT("func"));
	const TSharedPtr<FJsonObject> Push = Rows[1]->AsObject()->GetObjectField(TEXT("func"));
	TestEqual(TEXT("row name kept"), Rows[0]->AsObject()->GetStringField(TEXT("name")), FString(TEXT("$SAM_ShowLooksMenu")));
	TestEqual(TEXT("sam function"), Sam->GetNumberField(TEXT("type")), 1.0);
	TestTrue(TEXT("default:true"), Sam->GetBoolField(TEXT("default")));
	TestEqual(TEXT("menu function"), Push->GetNumberField(TEXT("type")), 6.0);
	TestEqual(TEXT("menu name kept"), Push->GetStringField(TEXT("name")), FString(TEXT("BodyMorphCategories")));

	// Unknown function types are reported (the movie would say "Could not resolve function type").
	Bad.Reset();
	CESamMenu::CompileMenuJson(TEXT("{\"type\":\"list\",\"get\":{\"type\":\"bogus\",\"name\":\"X\"}}"), Bad);
	TestEqual(TEXT("an unknown type reported"), Bad.Num(), 1);
	Bad.Reset();
	CESamMenu::CompileMenuJson(TEXT("{\"type\":\"mixed\",\"items\":[{\"name\":\"A\",\"type\":\"list\",\"func\":{\"type\":\"sam\",\"name\":\"F\"}}],")
		TEXT("\"save\":{\"name\":\"$SAM_Save\",\"type\":\"func\",\"func\":{\"type\":\"entry\",\"entry\":{\"title\":\"T\",\"func\":{\"type\":\"sam\",\"name\":\"G\"}}}}}"), Bad);
	TestEqual(TEXT("items, hotkeys and entries compile"), Bad.Num(), 0);

	// A slider menu's own range (Body Morphs' shape): its type is the movie's VALUE enum (int 2, float 3), not a
	// function type. Read as 0, the rows showed no values, their thumbs sat nowhere and dragging sent nothing.
	for (const TPair<const TCHAR*, double>& Case : { TPair<const TCHAR*, double>(TEXT("int"), 2.0), TPair<const TCHAR*, double>(TEXT("float"), 3.0) })
	{
		Bad.Reset();
		const FString Slider = CESamMenu::CompileMenuJson(FString::Printf(TEXT("{\"type\":\"slider\",\"slider\":{\"type\":\"%s\",\"min\":-100,\"max\":200,\"step\":1,\"stepkey\":1},")
			TEXT("\"get\":{\"type\":\"sam\",\"name\":\"GetRows\",\"args\":[{\"type\":\"var\",\"name\":\"page\"}]},\"set\":{\"type\":\"sam\",\"name\":\"SetRow\"}}"), Case.Key), Bad);
		TSharedPtr<FJsonObject> SliderMenu;
		const TSharedRef<TJsonReader<TCHAR>> SliderReader = TJsonReaderFactory<TCHAR>::Create(Slider);
		if (!TestTrue(TEXT("slider menu reads back"), FJsonSerializer::Deserialize(SliderReader, SliderMenu) && SliderMenu.IsValid())) return false;
		TestEqual(TEXT("menu type slider"), SliderMenu->GetNumberField(TEXT("type")), 5.0);
		const TSharedPtr<FJsonObject> Range = SliderMenu->GetObjectField(TEXT("slider"));
		TestEqual(FString::Printf(TEXT("slider value type %s"), Case.Key), Range->GetNumberField(TEXT("type")), Case.Value);
		TestEqual(TEXT("slider min kept"), Range->GetNumberField(TEXT("min")), -100.0);
		TestEqual(TEXT("slider max kept"), Range->GetNumberField(TEXT("max")), 200.0);
		TestFalse(TEXT("the range isn't a function"), Range->HasField(TEXT("default")));
		TestEqual(TEXT("get arg type var"), SliderMenu->GetObjectField(TEXT("get"))->GetArrayField(TEXT("args"))[0]->AsObject()->GetNumberField(TEXT("type")), 1.0);
		TestEqual(TEXT("slider menu compiles clean"), Bad.Num(), 0);
	}
	return true;
}

#endif
