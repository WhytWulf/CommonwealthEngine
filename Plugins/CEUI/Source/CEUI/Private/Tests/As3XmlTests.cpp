// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEUI/As3.h"
#include "Misc/AutomationTest.h"

using namespace CEUI::As3;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEAs3XmlTest, "CommonwealthEngine.UI.As3.Xml",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCEAs3XmlTest::RunTest(const FString&)
{
	FVm Vm;
	FClass* XmlClass = Vm.FindClass(TEXT("XML"));
	TestNotNull(TEXT("XML class"), XmlClass);
	if (!XmlClass) return false;
	const FValue Source = FValue::String(TEXT(
		"<?xml version=\"1.0\"?>\n<!-- wheel -->\n<wheel name=\"Main\">\n  <item id=\"a\" key=\"72\">Alpha &amp; one</item>\n"
		"  <item id=\"b\"><![CDATA[<b>]]></item>\n  <group><item id=\"c\">Deep</item></group>\n</wheel>"));
	const FValue Doc = FValue::Object(Vm.Construct(XmlClass, MakeArrayView(&Source, 1)));
	TestFalse(TEXT("parses"), Vm.HasError());
	if (Vm.HasError()) { AddError(Vm.TakeError().Message); return false; }

	const FValue Items = Vm.Get(Doc, TEXT("item"));
	TestEqual(TEXT("two direct items"), Vm.ToNumber(Vm.CallMethod(Items, TEXT("length"), {})), 2.0);
	TestEqual(TEXT("first item text"), Vm.ToString(Vm.Get(Items, TEXT("0"))), FString(TEXT("Alpha & one")));
	TestEqual(TEXT("attribute"), Vm.ToString(Vm.Get(Vm.Get(Items, TEXT("0")), TEXT("@key"))), FString(TEXT("72")));
	TestEqual(TEXT("cdata"), Vm.ToString(Vm.Get(Items, TEXT("1"))), FString(TEXT("<b>")));
	TestEqual(TEXT("root attribute"), Vm.ToString(Vm.Get(Doc, TEXT("@name"))), FString(TEXT("Main")));
	TestEqual(TEXT("name()"), Vm.ToString(Vm.CallMethod(Doc, TEXT("name"), {})), FString(TEXT("wheel")));
	const FValue Star = FValue::String(TEXT("item"));
	TestEqual(TEXT("descendants"), Vm.ToNumber(Vm.CallMethod(Vm.CallMethod(Doc, TEXT("descendants"), MakeArrayView(&Star, 1)), TEXT("length"), {})), 3.0);
	TestEqual(TEXT("missing child is empty"), Vm.ToString(Vm.Get(Doc, TEXT("nothing"))), FString());

	// Writing: an attribute and a new child.
	Vm.Set(Doc, TEXT("@name"), FValue::String(TEXT("Renamed")));
	Vm.Set(Doc, TEXT("extra"), FValue::Int(5));
	TestEqual(TEXT("set attribute"), Vm.ToString(Vm.Get(Doc, TEXT("@name"))), FString(TEXT("Renamed")));
	TestEqual(TEXT("added child"), Vm.ToString(Vm.Get(Doc, TEXT("extra"))), FString(TEXT("5")));
	const FString Out = Vm.ToString(Vm.CallMethod(Doc, TEXT("toXMLString"), {}));
	TestTrue(TEXT("serialises"), Out.StartsWith(TEXT("<wheel name=\"Renamed\">")) && Out.Contains(TEXT("<item id=\"a\" key=\"72\">Alpha &amp; one</item>")) && Out.Contains(TEXT("<extra>5</extra>")));
	TestEqual(TEXT("typeof"), Vm.TypeOf(Doc), FString(TEXT("xml")));

	// Malformed markup throws.
	const FValue Bad = FValue::String(TEXT("<a><b></a>"));
	Vm.Construct(XmlClass, MakeArrayView(&Bad, 1));
	TestTrue(TEXT("malformed throws"), Vm.HasError());
	if (Vm.HasError()) Vm.TakeError();
	return true;
}

#endif
