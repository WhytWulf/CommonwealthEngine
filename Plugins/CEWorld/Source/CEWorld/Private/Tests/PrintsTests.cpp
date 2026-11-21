// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEWorld/CEAssetCache.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPrintsGroundTest, "CommonwealthEngine.World.Prints.SoftGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCEPrintsGroundTest::RunTest(const FString& Parameters)
{
	// Soft ground takes prints when wet; paving and rock don't, whatever else the name says.
	TestTrue(TEXT("dirt"), UCEAssetCache::IsSoftGround(TEXT("textures/landscape/ground/dirt01_d.dds")));
	TestTrue(TEXT("leaf litter"), UCEAssetCache::IsSoftGround(TEXT("textures/landscape/ground/forestfloorleaves01_d.dds")));
	TestTrue(TEXT("mud"), UCEAssetCache::IsSoftGround(TEXT("textures/Landscape/MudPuddle_d.dds")));
	TestFalse(TEXT("concrete"), UCEAssetCache::IsSoftGround(TEXT("textures/architecture/concrete/concretefloor01_d.dds")));
	TestFalse(TEXT("road"), UCEAssetCache::IsSoftGround(TEXT("textures/landscape/roads/road01_d.dds")));
	TestFalse(TEXT("rock with dirt in its name"), UCEAssetCache::IsSoftGround(TEXT("textures/landscape/rocks/rockdirt01_d.dds")));
	TestFalse(TEXT("unknown"), UCEAssetCache::IsSoftGround(TEXT("textures/clutter/toaster_d.dds")));
	TestFalse(TEXT("none"), UCEAssetCache::IsSoftGround(FString()));
	return true;
}

#endif
