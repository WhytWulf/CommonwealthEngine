// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CECharGen.h"
#include "CEWorld/CEGameData.h"
#include "Misc/AutomationTest.h"

/** Character creation's choices from the real load order: races, presets, head parts, hair colours, localized names. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCECharGenRealTest, "CommonwealthEngine.World.CharGenReal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCECharGenRealTest::RunTest(const FString&)
{
	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	if (!Source.IsSet())
	{
		AddInfo(TEXT("No game data configured - skipped"));
		return true;
	}
	FString Error;
	const TSharedPtr<FCEGameData> Data = FCEGameData::Load(Source, Error);
	if (!TestTrue(Error, Data.IsValid())) return false;
	const FFormKey Human(FName(TEXT("Fallout4.esm")), 0x013746);
	TestEqual(TEXT("a localized name"), Data->GetDisplayName(Human), FString(TEXT("Human")));
	// Body shape: the race's bone scales, different for thin and large.
	{
		FCEAppearance Thin;
		Thin.Race = FCEFormRef(Human);
		Thin.Weights = FVector3f(1.f, 0.f, 0.f);
		FCEAppearance Large = Thin;
		Large.Weights = FVector3f(0.f, 0.f, 2.f); // not normalised: ResolveLook normalises
		FCEActorLook ThinLook, LargeLook;
		FString E;
		TestTrue(TEXT("thin look"), CEWorld::ResolveLook(*Data, Thin, ThinLook, E));
		TestTrue(TEXT("large look"), CEWorld::ResolveLook(*Data, Large, LargeLook, E));
		AddInfo(FString::Printf(TEXT("%d bone scales"), ThinLook.BoneScales.Num()));
		TestTrue(TEXT("bone scales"), ThinLook.BoneScales.Num() > 20 && ThinLook.BoneScales.Num() == LargeLook.BoneScales.Num());
		int32 Bigger = 0;
		for (int32 i = 0; i < FMath::Min(ThinLook.BoneScales.Num(), LargeLook.BoneScales.Num()); ++i)
		{
			Bigger += LargeLook.BoneScales[i].Value.Y > ThinLook.BoneScales[i].Value.Y + 0.01f;
		}
		TestTrue(TEXT("large is bigger than thin for most bones"), Bigger > ThinLook.BoneScales.Num() / 2);
	}
	for (const bool bFemale : { false, true })
	{
		const FCECharGenOptions Options = CEWorld::CharGenOptions(*Data, Human, bFemale);
		FString Races;
		for (const FCECharGenOption& R : Options.Races) Races += R.Name + TEXT(", ");
		AddInfo(FString::Printf(TEXT("%s: races %s; %d presets, %d hair, %d facial hair, %d eyes, %d brows, %d scars, %d hair colours"),
			bFemale ? TEXT("female") : TEXT("male"), *Races, Options.Presets.Num(), Options.HeadParts[3].Num(), Options.HeadParts[4].Num(),
			Options.HeadParts[2].Num(), Options.HeadParts[6].Num(), Options.HeadParts[5].Num(), Options.HairColors.Num()));
		TestTrue(TEXT("Human is playable"), Options.Races.ContainsByPredicate([&](const FCECharGenOption& O) { return O.Form == Human; }));
		TestTrue(TEXT("presets"), Options.Presets.Num() >= 10);
		TestTrue(TEXT("hairstyles"), Options.HeadParts[3].Num() >= 20);
		TestTrue(TEXT("eyes"), Options.HeadParts[2].Num() >= 2);
		TestEqual(TEXT("hair colours"), Options.HairColors.Num(), 32);
		TestFalse(TEXT("hair colours have names"), Options.HairColors.ContainsByPredicate([](const FCECharGenOption& O) { return O.Name.IsEmpty(); }));
		if (bFemale) TestEqual(TEXT("no beards for women"), Options.HeadParts[4].Num(), 0);
		else TestTrue(TEXT("beards"), Options.HeadParts[4].Num() > 5);
		if (Options.Presets.Num())
		{
			FCEAppearance Start;
			Start.Race = FCEFormRef(Human);
			Start.bFemale = bFemale;
			const FCEAppearance Preset = CEWorld::ApplyPreset(*Data, Start, Options.Presets[0].Form);
			TestTrue(TEXT("a preset has a face"), Preset.HeadParts.Num() > 0);
			TestEqual(TEXT("keeps the sex"), Preset.bFemale, bFemale);
			// Face: the race's feature groups and sliders, and a set preset reaching the head's morphs.
			FString Groups;
			for (const FCECharGenFaceGroup& G : Options.FaceGroups) Groups += FString::Printf(TEXT("%s(%d: %s...) "), *G.Name, G.Keys.Num(), *G.Names[0]);
			FString Sliders;
			for (const FCECharGenSlider& S : Options.FaceSliders) Sliders += S.Name + TEXT(", ");
			AddInfo(FString::Printf(TEXT("face groups %s; sliders %s"), *Groups, *Sliders));
			TestTrue(TEXT("face groups"), Options.FaceGroups.Num() >= 7);
			TestEqual(TEXT("face sliders"), Options.FaceSliders.Num(), 10);
			const FCECharGenFaceGroup* Nose = Options.FaceGroups.FindByPredicate([](const FCECharGenFaceGroup& G) { return G.Name == TEXT("Nose"); });
			if (TestNotNull(TEXT("nose group"), Nose))
			{
				FCEAppearance Face = Preset;
				CEWorld::SetFacePreset(*Nose, Face, 1);
				TestEqual(TEXT("preset picked"), CEWorld::GetFacePreset(*Nose, Face), 1);
				CEWorld::SetFacePreset(*Nose, Face, 2);
				TestEqual(TEXT("one per group"), CEWorld::GetFacePreset(*Nose, Face), 2);
				Face.SetMorph(Options.FaceSliders[0].Key, -0.5f);
				FCEActorLook Look;
				FString E;
				TestTrue(TEXT("face look"), CEWorld::ResolveLook(*Data, Face, Look, E));
				FString Morphs;
				for (const TPair<FString, float>& M : Look.FaceMorphs) Morphs += FString::Printf(TEXT("%s=%.2f "), *M.Key, M.Value);
				AddInfo(FString::Printf(TEXT("face morphs %s"), *Morphs));
				TestTrue(TEXT("preset and slider morphs"), Look.FaceMorphs.Num() >= 2);
				// Sculpt: the race's regions; a set region switches to the face-bones skeleton and moves its bones.
				AddInfo(FString::Printf(TEXT("%d sculpt regions"), Options.SculptRegions.Num()));
				TestTrue(TEXT("sculpt regions"), Options.SculptRegions.Num() >= 30);
				const FCECharGenSculptRegion* Tip = Options.SculptRegions.FindByPredicate([](const FCECharGenSculptRegion& R) { return R.Name == TEXT("Nose - Tip"); });
				if (TestNotNull(TEXT("nose tip region"), Tip))
				{
					FCEFaceRegion Region;
					Region.Id = Tip->Id;
					Region.Position = FVector3f(1.f, 0.f, 0.f);
					Region.Scale = 1.f;
					FCEAppearance Sculpted = Face;
					Sculpted.FaceRegions.Reset();
					Sculpted.SetFaceRegion(Region);
					FCEActorLook SculptLook;
					TestTrue(TEXT("sculpted look"), CEWorld::ResolveLook(*Data, Sculpted, SculptLook, E));
					AddInfo(FString::Printf(TEXT("sculpt skeleton %s, %d face bones, head %s"), *SculptLook.Skeleton, SculptLook.FaceBones.Num(),
						SculptLook.Head.Num() ? *SculptLook.Head[0] : TEXT("-")));
					TestTrue(TEXT("face-bones skeleton"), SculptLook.Skeleton.Contains(TEXT("facebones")));
					TestTrue(TEXT("a face-bones head part"), SculptLook.Head.ContainsByPredicate([](const FString& H) { return H.Contains(TEXT("_facebones")); }));
					TestTrue(TEXT("nose bone moved"), SculptLook.FaceBones.ContainsByPredicate([](const TPair<FName, FTransform3f>& B)
					{
						return B.Key == TEXT("bone_C_Nose") && !B.Value.GetTranslation().IsNearlyZero() && !B.Value.GetScale3D().Equals(FVector3f(1.f));
					}));
				}
				TestTrue(TEXT("a head part has chargen morphs"), Look.HeadMorphFiles.ContainsByPredicate([](const FString& F) { return F.EndsWith(TEXT(".tri")); }));
			}
			if (Options.HeadParts[3].Num())
			{
				FCEAppearance Changed = Preset;
				CEWorld::SetHeadPart(*Data, Changed, 3, Options.HeadParts[3].Last().Form);
				const int32 Hairs = Changed.HeadParts.FilterByPredicate([&](const FCEFormRef& P) { return CEWorld::HeadPartType(*Data, P.ToKey()) == 3; }).Num();
				TestEqual(TEXT("one hairstyle at a time"), Hairs, 1);
				TestTrue(TEXT("the new one"), Changed.HeadParts.Contains(FCEFormRef(Options.HeadParts[3].Last().Form)));
			}
		}
	}
	return true;
}

#endif
