// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEWeatherFogConsole.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEGodRaysCommandTest, "CommonwealthEngine.World.GodRaysCommand",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEGodRaysCommandTest::RunTest(const FString&)
{
	using EKind = FCEGodRaysCommand::EKind;
	auto Parse = [](const TCHAR* Line)
	{
		TArray<FString> Args;
		FString(Line).ParseIntoArrayWS(Args);
		return CEWorld::ParseGodRaysCommand(Args);
	};

	TestTrue(TEXT("bare gr prints the state"), Parse(TEXT("")).Kind == EKind::Info);
	TestTrue(TEXT("gr info"), Parse(TEXT("info")).Kind == EKind::Info);
	TestTrue(TEXT("gr off"), Parse(TEXT("off")).Kind == EKind::Off);
	TestTrue(TEXT("gr ON (any case)"), Parse(TEXT("ON")).Kind == EKind::On);

	const FCEGodRaysCommand Scale = Parse(TEXT("scale .8"));
	TestTrue(TEXT("gr scale .8 is a scale"), Scale.Kind == EKind::Scale);
	TestEqual(TEXT("gr scale .8 value"), Scale.Value, 0.8f, 1e-4f);
	TestEqual(TEXT("scale clamped high"), Parse(TEXT("scale 50")).Value, 4.f);
	TestEqual(TEXT("scale clamped low"), Parse(TEXT("scale -2")).Value, 0.f);
	TestTrue(TEXT("scale without a number"), Parse(TEXT("scale")).Kind == EKind::Invalid);
	TestTrue(TEXT("scale with a word"), Parse(TEXT("scale lots")).Kind == EKind::Invalid);

	// The game's sub-commands the engine has no counterpart for are accepted, not errors.
	const FCEGodRaysCommand Grid = Parse(TEXT("grid 12"));
	TestTrue(TEXT("gr grid 12 accepted, ignored"), Grid.Kind == EKind::Ignored);
	TestEqual(TEXT("sub-command kept"), Grid.Sub, FString(TEXT("grid")));
	TestTrue(TEXT("gr MaxCascade 1 accepted, ignored"), Parse(TEXT("MaxCascade 1")).Kind == EKind::Ignored);
	TestTrue(TEXT("gr quality 3 accepted, ignored"), Parse(TEXT("quality 3")).Kind == EKind::Ignored);
	return true;
}

#endif
