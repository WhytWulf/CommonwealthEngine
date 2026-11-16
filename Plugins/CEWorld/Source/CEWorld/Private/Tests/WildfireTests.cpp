// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CEWildfire.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWildfireTest, "CommonwealthEngine.World.Wildfire",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEWildfireTest::RunTest(const FString&)
{
	TestTrue(TEXT("NAC's firestorm is fire weather"), UCEWildfireComponent::IsFireWeather(TEXT("NAC_RadFireStorm")));
	TestFalse(TEXT("a thunderstorm isn't"), UCEWildfireComponent::IsFireWeather(TEXT("NAC_Thunderstorm")));

	// The same objects burn for everyone: only the reference and the shared clock decide.
	const FName Plugin(TEXT("Fallout4.esm"));
	int32 Burning = 0, Same = 0, Changed = 0;
	constexpr int32 Count = 4000;
	for (uint32 i = 0; i < Count; ++i)
	{
		const FFormKey Ref(Plugin, 0x1000 + i);
		const bool bNow = UCEWildfireComponent::ShouldBurn(Ref, 100.0, 1.f);
		Burning += bNow;
		Same += bNow == UCEWildfireComponent::ShouldBurn(Ref, 100.0, 1.f);
		Changed += bNow != UCEWildfireComponent::ShouldBurn(Ref, 140.0, 1.f);
		TestFalse(TEXT("nothing burns without fire weather"), UCEWildfireComponent::ShouldBurn(Ref, 100.0, 0.f));
	}
	TestEqual(TEXT("deterministic"), Same, Count);
	// ce.Fire.Chance (0.35) of them at full fire weather.
	TestTrue(FString::Printf(TEXT("about a third burn (%d of %d)"), Burning, Count), Burning > Count * 0.3 && Burning < Count * 0.4);
	TestTrue(TEXT("fires come and go over the hours"), Changed > Count / 10);
	// Fewer as the storm builds: at half, about half as many.
	int32 Half = 0;
	for (uint32 i = 0; i < Count; ++i) Half += UCEWildfireComponent::ShouldBurn(FFormKey(Plugin, 0x1000 + i), 100.0, 0.5f);
	TestTrue(FString::Printf(TEXT("half the fire weather, about half the fires (%d)"), Half), Half > Burning * 0.4 && Half < Burning * 0.6);
	return true;
}

#endif
