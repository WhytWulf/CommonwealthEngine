// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEWorld/CENafData.h"
#include "CEWorld/CENafScenes.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	// Test data in NAF's XML vocabulary (made up for the tests: harmless poses).
	const TCHAR* AnimationXml = TEXT(R"(<?xml version="1.0"?>
<animationData>
	<defaults source="Test.esp"/>
	<!-- a comment -->
	<animation id="Wave" offset="0,0,0,0">
		<actor file="Actors\Character\Animations\Test\Wave.hkx"><action id="Smiling"/></actor>
	</animation>
	<animation id="Handshake" offset="0,-30,0,0:0,30,0,180">
		<actor gender="F" file="Actors\Character\Animations\Test\ShakeA.hkx"/>
		<actor gender="M" file="Actors\Character\Animations\Test\ShakeB.hkx" startEquipmentSet="Gloves"/>
	</animation>
	<animation id="StretchA"><actor file="Actors\Character\Animations\Test\StretchA.hkx"><action id="NoFace"/><action id="Straining"/></actor></animation>
	<animation id="StretchB"><actor file="Actors\Character\Animations\Test\StretchB.hkx"/></animation>
	<animation id="DogSit"><actor skeleton="Dog" file="Actors\Dog\Animations\Sit.hkx"/></animation>
</animationData>)");
	const TCHAR* PositionXml = TEXT(R"(<positionData>
	<position id="Wave" animation="Wave" tags="Greeting,Solo"/>
	<position id="Handshake" animation="Handshake" tags="greeting,Pair"/>
	<position id="Stretch" animationGroup="Stretching" tags="Exercise"/>
	<position id="HiddenWave" animation="Wave" tags="Greeting" isHidden="true"/>
	<position id="BenchWave" animation="Wave" tags="Greeting" location="Benches"/>
	<position id="Chat" positionTree="ChatTree"/>
</positionData>)");
	const TCHAR* GroupXml = TEXT(R"(<animationGroupData>
	<animationGroup id="Stretching" sequential="true">
		<stage animation="StretchA" loops="2"/>
		<stage animation="StretchB"/>
	</animationGroup>
</animationGroupData>)");
	const TCHAR* TreeXml = TEXT(R"(<positionTreeData>
	<tree id="ChatTree">
		<branch id="Start" positionID="Wave" time="5">
			<branch id="Shake" positionID="Stretch"/>
		</branch>
	</tree>
</positionTreeData>)");
	const TCHAR* OtherXml = TEXT(R"(<furnitureData>
	<defaults source="Test.esp"/>
	<group id="Benches"><furniture form="0x0801"/><furniture form="802" source="Other.esp"/></group>
	<equipmentSet id="Gloves">
		<condition isFemale="false"><unEquip bipedSlot="R Hand"/><unEquip bipedSlot="Possibly Weapons3"/><unEquip bipedSlot="33"/></condition>
	</equipmentSet>
	<condition><protectKeyword form="0x900"/></condition>
	<race form="0x13746" source="Fallout4.esm" skeleton="Human" startEvent="dyn_ActivationLoop" stopEvent="IdleStop"/>
	<action id="Smiling"><self mfgSet="Smile"/></action>
	<action id="NoFace"><self startEquipmentSet="Gloves"/></action>
	<action id="Straining"><self mfgSet="Effort"/></action>
	<mfgSet id="Smile"><setting morphID="17" intensity="80" lock="true"/><setting morphID="40" intensity="80"/></mfgSet>
	<mfgSet id="Effort"><setting morphID="0" intensity="100"/><setting morphID="2" intensity="30.4"/></mfgSet>
	<race form="0x1D698" source="Fallout4.esm" skeleton="Dog" grpah="Dog"/>
</furnitureData>)");

	TSharedRef<CENaf::FData> MakeData()
	{
		TSharedRef<CENaf::FData> D = MakeShared<CENaf::FData>();
		for (const TCHAR* Xml : { AnimationXml, PositionXml, GroupXml, TreeXml, OtherXml }) D->AddFile(Xml, TEXT("test.xml"));
		return D;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCENafDataTest, "CommonwealthEngine.World.Naf.Data",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCENafDataTest::RunTest(const FString& Parameters)
{
	const TSharedRef<CENaf::FData> D = MakeData();
	TestEqual(TEXT("animations"), D->Animations.Num(), 5);
	TestEqual(TEXT("positions"), D->Positions.Num(), 6);
	const CENaf::FAnimation* Shake = D->Animations.Find(TEXT("handshake"));
	if (TestNotNull(TEXT("handshake"), Shake))
	{
		TestEqual(TEXT("two slots"), Shake->Slots.Num(), 2);
		TestEqual(TEXT("slot gender"), Shake->Slots[1].Gender, FString(TEXT("M")));
		TestEqual(TEXT("slot equipment"), Shake->Slots[1].StartEquipmentSet, FString(TEXT("Gloves")));
		TestEqual(TEXT("offsets"), Shake->Offsets.Num(), 2);
		if (Shake->Offsets.Num() == 2) TestEqual(TEXT("second turn"), Shake->Offsets[1].W, 180.f);
	}
	const CENaf::FAnimationGroup* G = D->Groups.Find(TEXT("stretching"));
	if (TestNotNull(TEXT("group"), G)) { TestEqual(TEXT("stages"), G->Stages.Num(), 2); TestEqual(TEXT("loops"), G->Stages[0].Loops, 2); }
	const CENaf::FTree* T = D->Trees.Find(TEXT("chattree"));
	if (TestNotNull(TEXT("tree"), T) && T->Branches.Num() == 2)
	{
		TestEqual(TEXT("child's parent"), T->Branches[1].Parent, 0);
		TestEqual(TEXT("root's child"), T->Branches[0].Children.Num(), 1);
		TestEqual(TEXT("timed"), T->Branches[0].Time, 5.f);
	}
	const CENaf::FFurnitureGroup* Benches = D->Furniture.Find(TEXT("benches"));
	if (TestNotNull(TEXT("furniture"), Benches) && Benches->Forms.Num() == 2)
	{
		TestTrue(TEXT("default source"), Benches->Forms[0] == FFormKey(TEXT("Test.esp"), 0x801));
		TestTrue(TEXT("own source, hex without 0x"), Benches->Forms[1] == FFormKey(TEXT("Other.esp"), 0x802));
	}
	const CENaf::FEquipmentSet* Gloves = D->EquipmentSets.Find(TEXT("gloves"));
	if (TestNotNull(TEXT("equipment set"), Gloves) && Gloves->Rules.Num() == 1)
	{
		TestEqual(TEXT("males"), Gloves->Rules[0].Female, 0);
		TestTrue(TEXT("slots by name and number"), Gloves->Rules[0].UnEquipSlots.Contains(35) && Gloves->Rules[0].UnEquipSlots.Contains(33) && Gloves->Rules[0].UnEquipSlots.Num() == 2);
	}
	TestEqual(TEXT("protected keyword"), D->ProtectedKeywords.Num(), 1);
	TestEqual(TEXT("dog skeleton"), D->SkeletonOf(FFormKey(TEXT("Fallout4.esm"), 0x1D698)), FString(TEXT("Dog")));
	TestEqual(TEXT("unlisted race is human"), D->SkeletonOf(FFormKey(TEXT("Fallout4.esm"), 0x1234)), FString(TEXT("Human")));
	{
		// Races the data doesn't list: same skeleton model as a listed race -> its entry; a human skeleton -> Human; another creature -> none.
		CENaf::FData R = *D;
		const FFormKey DogRace(TEXT("Fallout4.esm"), 0x1D698), RaiderDog(TEXT("Fallout4.esm"), 0x187AF9), Ghoul(TEXT("Fallout4.esm"), 0xEAFB6), Alien(TEXT("Mod.esp"), 0x801);
		const int32 N = R.InferRaces({ { DogRace, TEXT("Actors\\Dog\\CharacterAssets\\skeleton.nif") }, { RaiderDog, TEXT("actors/dog/characterassets/Skeleton.nif") },
			{ Ghoul, TEXT("Actors\\Character\\CharacterAssets\\skeleton.nif") }, { Alien, TEXT("Actors\\Alien\\CharacterAssets\\skeleton.nif") } });
		TestEqual(TEXT("one race given a listed race's entry"), N, 1);
		TestEqual(TEXT("raider dog is a dog"), R.SkeletonOf(RaiderDog), FString(TEXT("Dog")));
		TestEqual(TEXT("its graph event data too"), R.Races.FindChecked(RaiderDog).Graph, FString(TEXT("Dog")));
		TestEqual(TEXT("human skeleton stays human"), R.SkeletonOf(Ghoul), FString(TEXT("Human")));
		TestEqual(TEXT("unknown creature has none"), R.SkeletonOf(Alien), FString());
		CENaf::FActorTraits A;
		A.Skeleton = R.SkeletonOf(Alien);
		TestEqual(TEXT("so no position fits it"), R.FindPositions({ A }, CENaf::FQuery()).Num(), 0);
	}
	TestEqual(TEXT("misspelt graph"), D->Races.FindChecked(FFormKey(TEXT("Fallout4.esm"), 0x1D698)).Graph, FString(TEXT("Dog")));

	TestEqual(TEXT("slot names"), CENaf::BipedSlot(TEXT("BODY")), 33);
	TestEqual(TEXT("slot numbers"), CENaf::BipedSlot(TEXT("45")), 45);
	TestEqual(TEXT("bad slot"), CENaf::BipedSlot(TEXT("Elbow")), -1);
	TestEqual(TEXT("split"), CENaf::SplitList(TEXT(" a, ,b ,")).Num(), 2);

	// Matching: tags, gender order, hidden and furniture positions, skeletons.
	CENaf::FActorTraits Man, Woman, Dog;
	Woman.bFemale = true;
	Dog.Skeleton = TEXT("Dog");
	CENaf::FQuery Q;
	Q.IncludeTags = TEXT("greeting");
	TArray<CENaf::FData::FMatch> M = D->FindPositions({ Man }, Q);
	TestEqual(TEXT("one man greets: the wave only (hidden and furniture ones out)"), M.Num(), 1);
	M = D->FindPositions({ Man, Woman }, Q);
	if (TestEqual(TEXT("a pair: the handshake"), M.Num(), 1)) TestTrue(TEXT("woman in the F slot"), M[0].Order == TArray<int32>{ 1, 0 });
	Q.ExcludeTags = TEXT("pair");
	TestEqual(TEXT("excluded tag"), D->FindPositions({ Man, Woman }, Q).Num(), 0);
	Q = CENaf::FQuery();
	Q.RequireTags = TEXT("greeting,solo");
	TestEqual(TEXT("required tags"), D->FindPositions({ Woman }, Q).Num(), 1);
	Q = CENaf::FQuery();
	Q.Furniture = FFormKey(TEXT("Other.esp"), 0x802);
	M = D->FindPositions({ Woman }, Q);
	TestTrue(TEXT("on a bench: the bench wave only"), M.Num() == 1 && M[0].Position->Id == TEXT("BenchWave"));
	Q = CENaf::FQuery();
	Q.Position = TEXT("HiddenWave");
	TestEqual(TEXT("named hidden position"), D->FindPositions({ Man }, Q).Num(), 1);
	Q.Position = TEXT("Handshake");
	TestEqual(TEXT("named: gender relaxed"), D->FindPositions({ Man, Man }, Q).Num(), 1);
	Q = CENaf::FQuery();
	TestEqual(TEXT("no human positions for a dog"), D->FindPositions({ Dog }, Q).Num(), 0);
	// Actions and face sets.
	const CENaf::FMfgSet* Effort = D->MfgSets.Find(TEXT("effort"));
	TestTrue(TEXT("face set read"), Effort && Effort->Settings.Num() == 2 && Effort->Settings[1].Key == 2 && Effort->Settings[1].Value == 30);
	const CENaf::FAction* NoFace = D->Actions.Find(TEXT("noface"));
	TestTrue(TEXT("action read"), NoFace && NoFace->MfgSet.IsEmpty() && NoFace->StartEquipmentSet == TEXT("Gloves"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCENafScenesTest, "CommonwealthEngine.World.Naf.Scenes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCENafScenesTest::RunTest(const FString& Parameters)
{
	FCENafScenes S;
	S.SetData(MakeData());
	TMap<FFormKey, FCENafScenes::FActor> World;
	TMap<FFormKey, FCENafPlay> Playing;
	TArray<FString> Events;
	TArray<FString> EquipmentSets;
	S.Host.Describe = [&](const FFormKey& A, FCENafScenes::FActor& Out) { const FCENafScenes::FActor* F = World.Find(A); if (F) Out = *F; return F != nullptr; };
	S.Host.Play = [&](const FFormKey& A, const FCENafPlay* P) { if (P) Playing.Add(A, *P); else Playing.Remove(A); };
	S.Host.ClipDuration = [](const FString&) { return 2.f; };
	S.Host.ApplyEquipmentSet = [&](const FFormKey&, const CENaf::FEquipmentSet& Set) { EquipmentSets.Add(Set.Id); };
	TMap<FFormKey, FString> Faces;
	S.Host.ApplyFace = [&](const FFormKey& A, const CENaf::FMfgSet* Face) { if (Face) Faces.Add(A, Face->Id); else Faces.Remove(A); };
	S.OnEvent = [&](FCENafScenes::EEvent E, uint32, const TArray<FFormKey>&, const FString& P, const FString&) { Events.Add(FString::Printf(TEXT("%d:%s"), int32(E), *P)); };

	const FFormKey Ann(TEXT("Test.esp"), 1), Bob(TEXT("Test.esp"), 2);
	World.Add(Ann, { FVector3f(100.f, 200.f, 0.f), 0.f, true });
	World.Add(Bob, { FVector3f(150.f, 200.f, 0.f), 0.f, false });
	FRandomStream Random(1);

	// A handshake: both placed around Ann, facing each other, the same clock.
	FCENafScenes::FSettings Set;
	Set.Query.Position = TEXT("Handshake");
	Set.Duration = 10.f;
	FCENafScenes::FResult R = S.Start({ Bob, Ann }, Set, 100.0, Random);
	TestTrue(TEXT("started"), R.bOk);
	TestEqual(TEXT("both play"), Playing.Num(), 2);
	if (Playing.Num() == 2)
	{
		const FCENafPlay& A = Playing[Ann];
		const FCENafPlay& B = Playing[Bob];
		TestTrue(TEXT("Ann (F) plays the F clip"), A.File == TEXT("meshes/actors/character/animations/test/shakea.hkx"));
		TestTrue(TEXT("placed at the first actor's place, offset"), A.Position.Equals(FVector3f(150.f, 170.f, 0.f), 0.01f));
		TestTrue(TEXT("Ann's partner opposite"), B.Position.Equals(FVector3f(150.f, 230.f, 0.f), 0.01f));
		TestTrue(TEXT("turned round"), FMath::IsNearlyEqual(B.Heading, PI, 0.001f));
		TestEqual(TEXT("one clock"), A.StartTime, B.StartTime);
		TestEqual(TEXT("human start event"), A.StartEvent, FString(TEXT("dyn_ActivationLoop")));
	}
	TestTrue(TEXT("the man's equipment set"), EquipmentSets.Contains(TEXT("Gloves")));
	TestEqual(TEXT("scene of an actor"), S.SceneOf(Ann), R.Scene);
	TestFalse(TEXT("busy actors can't start another"), S.Validate({ Ann }, FCENafScenes::FSettings()).IsEmpty());
	S.Tick(105.0, Random);
	TestTrue(TEXT("still on"), S.IsRunning(R.Scene));
	S.Tick(110.5, Random);
	TestFalse(TEXT("time's up"), S.IsRunning(R.Scene));
	TestEqual(TEXT("parts ended"), Playing.Num(), 0);
	TestTrue(TEXT("start and end heard"), Events.Num() >= 2 && Events[0].StartsWith(TEXT("0:")) && Events.Last().StartsWith(TEXT("2:")));

	// Stages: StretchA twice (2 s clip = 4 s), then StretchB for good.
	Set = FCENafScenes::FSettings();
	Set.Query.Position = TEXT("Stretch");
	Set.Duration = -1.f;
	EquipmentSets.Reset();
	R = S.Start({ Ann }, Set, 200.0, Random);
	TestTrue(TEXT("stage 1"), Playing.Contains(Ann) && Playing[Ann].File.EndsWith(TEXT("stretcha.hkx")));
	TestTrue(TEXT("stage 1's face, from the slot's first action with one"), Faces.Contains(Ann) && Faces[Ann] == TEXT("Effort"));
	TestTrue(TEXT("an action's equipment set"), EquipmentSets.Contains(TEXT("Gloves")));
	S.Tick(203.0, Random);
	TestTrue(TEXT("still stage 1"), Playing[Ann].File.EndsWith(TEXT("stretcha.hkx")));
	S.Tick(204.1, Random);
	TestTrue(TEXT("stage 2"), Playing[Ann].File.EndsWith(TEXT("stretchb.hkx")));
	TestFalse(TEXT("stage 2 has no face action: neutral again"), Faces.Contains(Ann));
	S.Tick(500.0, Random);
	TestTrue(TEXT("no time limit, last stage stays"), S.IsRunning(R.Scene) && Playing[Ann].File.EndsWith(TEXT("stretchb.hkx")));
	// Speed keeps the phase: 1 s into a 2 s clip at double speed is 0.5 s of real time from the new start.
	S.SetSpeed(R.Scene, 2.f, 501.0);
	TestTrue(TEXT("speed"), FMath::IsNearlyEqual(Playing[Ann].Speed, 2.f));
	World[Ann].bDead = true;
	S.Tick(502.0, Random);
	TestFalse(TEXT("ends when an actor dies"), S.IsRunning(R.Scene));
	World[Ann].bDead = false;

	// A tree: the wave, then after 5 s its child (the stretch).
	Set = FCENafScenes::FSettings();
	Set.Query.Position = TEXT("Chat");
	R = S.Start({ Ann }, Set, 600.0, Random);
	TestTrue(TEXT("tree starts at its root"), R.bOk && Playing[Ann].File.EndsWith(TEXT("wave.hkx")));
	TestTrue(TEXT("the wave smiles"), Faces.Contains(Ann) && Faces[Ann] == TEXT("Smile"));
	Events.Reset();
	S.Tick(605.5, Random);
	TestTrue(TEXT("timed branch moves on"), Playing[Ann].File.EndsWith(TEXT("stretcha.hkx")));
	TestTrue(TEXT("tree position change heard"), Events.ContainsByPredicate([](const FString& E) { return E.StartsWith(TEXT("4:")); }));
	TestTrue(TEXT("the next branch's face"), Faces.Contains(Ann) && Faces[Ann] == TEXT("Effort"));
	S.Stop(R.Scene, 606.0);
	TestFalse(TEXT("stopped"), S.IsRunning(R.Scene));
	TestEqual(TEXT("faces back to neutral when the scene ends"), Faces.Num(), 0);

	// What can't start.
	Set = FCENafScenes::FSettings();
	Set.Query.Position = TEXT("NoSuchPosition");
	TestFalse(TEXT("unknown position"), S.Start({ Ann }, Set, 700.0, Random).bOk);
	TestFalse(TEXT("unloaded actor"), S.Start({ FFormKey(TEXT("Test.esp"), 99) }, FCENafScenes::FSettings(), 700.0, Random).bOk);
	TestFalse(TEXT("no actors"), S.Start({}, FCENafScenes::FSettings(), 700.0, Random).bOk);
	return true;
}

#endif
