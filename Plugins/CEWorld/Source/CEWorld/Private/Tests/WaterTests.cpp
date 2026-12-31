// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "HAL/IConsoleManager.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEExteriorActor.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWaterOpticsTest, "CommonwealthEngine.World.Water.Optics",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCEWaterOpticsTest::RunTest(const FString& Parameters)
{
	FWaterType Ocean;
	Ocean.FogDepth = 3007.f;
	Ocean.ShallowColor = FColor(45, 62, 62);
	Ocean.DeepColor = FColor(46, 61, 57);
	Ocean.UnderwaterColor = FColor(80, 88, 78);
	FWaterType Murky;
	Murky.FogDepth = 254.f;
	Murky.ShallowColor = FColor(58, 50, 39);
	Murky.DeepColor = FColor(33, 33, 24);
	Murky.UnderwaterColor = FColor(65, 60, 48);

	const FCEWaterOptics Sea = UCEAssetCache::WaterOptics(Ocean), Marsh = UCEAssetCache::WaterOptics(Murky);
	auto Mean = [](const FVector3f& V) { return (V.X + V.Y + V.Z) / 3.f; };
	// The bottom still fades out over the type's visibility, however the loss is split.
	// (From above the ocean's 20 m counts as 13; a lake's under 10 m as it is.)
	TestEqual(TEXT("sea extinction"), Mean(Sea.Scattering + Sea.Absorption), 3.f / 13.f, 0.003f);
	FWaterType Lake = Ocean;
	Lake.FogDepth = 1413.f;
	const FCEWaterOptics Pond = UCEAssetCache::WaterOptics(Lake);
	TestEqual(TEXT("lake extinction"), Mean(Pond.Scattering + Pond.Absorption), CEData::WaterExtinctionPerMeter(Lake), 0.003f);
	// Pale rock seen through two metres of sea keeps most of its own colour.
	const FVector3f Loss = Sea.Scattering + Sea.Absorption;
	TestTrue(TEXT("rock under the sea isn't turquoise"), FMath::Exp(-2.f * Loss.X) > 0.75f * FMath::Exp(-2.f * Loss.Z));
	TestEqual(TEXT("marsh extinction"), Mean(Marsh.Scattering + Marsh.Absorption), CEData::WaterExtinctionPerMeter(Murky), 0.01f);
	TestTrue(TEXT("marsh clouds sooner"), Mean(Marsh.Scattering) > Mean(Sea.Scattering) * 5.f);
	TestTrue(TEXT("marsh is brown"), Marsh.Scattering.X / (Marsh.Scattering.X + Marsh.Absorption.X) > Marsh.Scattering.Z / (Marsh.Scattering.Z + Marsh.Absorption.Z));
	TestTrue(TEXT("sea is blue-green"), Sea.Scattering.Z / (Sea.Scattering.Z + Sea.Absorption.Z) > 1.5f * Sea.Scattering.X / (Sea.Scattering.X + Sea.Absorption.X));
	TestTrue(TEXT("clear water takes red first"), Sea.Scattering.X + Sea.Absorption.X > Sea.Scattering.Z + Sea.Absorption.Z);
	TestTrue(TEXT("sun carries on further in clear water"), Sea.PhaseG > Marsh.PhaseG);
	TestTrue(TEXT("nothing negative"), Marsh.Absorption.GetMin() >= 0.f && Sea.Absorption.GetMin() >= 0.f);
	TestTrue(TEXT("scatter 0 = none"), UCEAssetCache::WaterOptics(Murky, 1.f, 0.f).Scattering.IsZero());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWaterFlowTest, "CommonwealthEngine.World.Water.Flow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCEWaterFlowTest::RunTest(const FString& Parameters)
{
	FWaterType Creek;
	Creek.Scroll = FVector2f(-0.1f, -0.85f); // south
	const FLinearColor Flow = UCEAssetCache::WaterFlow(Creek, 30.f);
	TestEqual(TEXT("game south is Unreal +Y"), Flow.G, 25.5f, 0.01f);
	TestTrue(TEXT("a creek runs fast"), Flow.A > 0.5f);
	FWaterType Ocean;
	Ocean.Scroll = FVector2f(-0.46f, -0.12f);
	TestEqual(TEXT("the sea's drift isn't white water"), UCEAssetCache::WaterFlow(Ocean, 30.f).A, 0.f);
	TestTrue(TEXT("still water stays"), UCEAssetCache::WaterFlow(FWaterType(), 30.f) == FLinearColor(0, 0, 0, 0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWaterBedTintTest, "CommonwealthEngine.World.Water.BedTint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCEWaterBedTintTest::RunTest(const FString& Parameters)
{
	const FLinearColor None(0.f, 0.f, 0.f, 0.f);
	FWaterType Creek;
	Creek.Scroll = FVector2f(-0.1f, -0.85f);
	const FLinearColor Tint = UCEAssetCache::WaterBedTint(Creek, true, 1.f);
	TestTrue(TEXT("a placed creek darkens at full strength"), Tint.Equals(FLinearColor(0.64f, 0.48f, 0.62f, 0.f), 0.001f));
	TestTrue(TEXT("and greens"), Tint.G < Tint.R && Tint.G < Tint.B);
	TestTrue(TEXT("the pebbles stay visible"), FMath::Exp(-2.f * Tint.GetMax()) > 0.25f);
	TestTrue(TEXT("strength 0 = none"), UCEAssetCache::WaterBedTint(Creek, true, 0.f) == None);
	TestTrue(TEXT("a river of the same type, drawn by the cell, stays"), UCEAssetCache::WaterBedTint(Creek, false, 1.f) == None);
	FWaterType River;
	River.Scroll = FVector2f(0.1f, 0.42f);
	TestTrue(TEXT("placed river and lake pieces match the cells beside them"), UCEAssetCache::WaterBedTint(River, true, 1.f) == None);
	TestTrue(TEXT("ponds stay"), UCEAssetCache::WaterBedTint(FWaterType(), true, 1.f) == None);
	// It comes in gradually with the type's speed.
	auto At = [](float Speed)
	{
		FWaterType Type;
		Type.Scroll = FVector2f(0.f, Speed);
		return UCEAssetCache::WaterBedTint(Type, true, 1.f).R;
	};
	TestEqual(TEXT("none just below the threshold"), At(0.49f), 0.f);
	TestEqual(TEXT("none at it"), At(0.5f), 0.f);
	TestTrue(TEXT("barely any just above it"), At(0.51f) > 0.f && At(0.51f) < 0.01f);
	TestEqual(TEXT("half way between"), At(0.65f), 0.32f, 0.001f);
	TestEqual(TEXT("all of it from 0.8"), At(0.8f), 0.64f, 0.0001f);
	for (float Speed = 0.4f; Speed < 1.f; Speed += 0.02f)
	{
		const float Step = At(Speed + 0.02f) - At(Speed);
		TestTrue(FString::Printf(TEXT("no jump or drop at %.2f"), Speed), Step >= 0.f && Step < 0.07f);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCELodShadowsTest, "CommonwealthEngine.World.Lod.Shadows",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCELodShadowsTest::RunTest(const FString& Parameters)
{
	auto At = [](int32 Mode, float Degrees, bool bNow)
	{
		return ACEExteriorActor::LodObjectsCastShadows(Mode, FMath::Sin(FMath::DegreesToRadians(Degrees)), bNow);
	};
	TestTrue(TEXT("low sun: trees and buildings shadow"), At(2, 5.f, false));
	TestFalse(TEXT("midday: they don't"), At(2, 60.f, true));
	TestFalse(TEXT("terrain only: never"), At(1, 5.f, false) || At(1, 5.f, true));
	TestFalse(TEXT("off"), At(0, 5.f, true));
	TestTrue(TEXT("between the limits: stays on"), At(2, 11.f, true));
	TestFalse(TEXT("between the limits: stays off"), At(2, 11.f, false));
	IConsoleVariable* Setting = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Lod.Shadows"));
	TestTrue(TEXT("terrain only unless asked for more"), Setting && Setting->GetDefaultValue() == TEXT("1"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEWaterViewTest, "CommonwealthEngine.World.Water.UnderwaterView",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCEWaterViewTest::RunTest(const FString& Parameters)
{
	const double Calm = ACEExteriorActor::WaveReach(0.f), Gale = ACEExteriorActor::WaveReach(1.f);
	TestEqual(TEXT("waves in still air (cm)"), Calm, 6.15, 0.01);
	TestEqual(TEXT("waves in full wind (cm)"), Gale, 30.75, 0.01);
	for (const double Reach : { 0.0, Calm, Gale })
	{
		for (const bool bNow : { false, true })
		{
			TestFalse(TEXT("above the water: clear"), ACEExteriorActor::IsViewUnderwater(-1.0, Reach, bNow));
			TestFalse(TEXT("in a trough: clear"), ACEExteriorActor::IsViewUnderwater(Reach * 0.9, Reach, bNow));
			TestTrue(TEXT("well under: fog"), ACEExteriorActor::IsViewUnderwater(Reach + 10.0, Reach, bNow));
		}
		// Bobbing about the limit changes nothing.
		TestFalse(TEXT("at the limit: stays clear"), ACEExteriorActor::IsViewUnderwater(Reach + 2.0, Reach, false));
		TestTrue(TEXT("at the limit: stays under"), ACEExteriorActor::IsViewUnderwater(Reach + 2.0, Reach, true));
	}
	return true;
}

#endif
