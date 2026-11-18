// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/ActorRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "Misc/AutomationTest.h"

namespace ActorRecordTests
{
	/** A record of Type from (tag, bytes) fields, read as if from Test.esm with no masters. */
	struct FRecordBuilder
	{
		FRecordData R;
		explicit FRecordBuilder(const char (&Type)[5]) { R.Type = CEData::MakeTag(Type); R.Plugin = FName(TEXT("Test.esm")); }
		FRecordBuilder& Field(const char (&Tag)[5], TConstArrayView<uint8> Bytes)
		{
			const uint32 T = CEData::MakeTag(Tag);
			R.Data.Append(reinterpret_cast<const uint8*>(&T), 4);
			const uint16 Size = uint16(Bytes.Num());
			R.Data.Append(reinterpret_cast<const uint8*>(&Size), 2);
			R.Data.Append(Bytes.GetData(), Bytes.Num());
			return *this;
		}
		FRecordBuilder& Str(const char (&Tag)[5], const char* Text) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Text), FCStringAnsi::Strlen(Text) + 1)); }
		template <typename T> FRecordBuilder& Value(const char (&Tag)[5], const T& V) { return Field(Tag, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(&V), sizeof(T))); }
		FRecordBuilder& Empty(const char (&Tag)[5]) { return Field(Tag, TConstArrayView<uint8>()); }
		const FRecordData& Done() { FString Error; R.ParseFields(Error); return R; }
	};
}
using ActorRecordTests::FRecordBuilder;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEActorRecordTest, "CommonwealthEngine.Data.Records.Actors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEActorRecordTest::RunTest(const FString&)
{
	const FFormKey Human = FRecordBuilder("RACE").Done().ResolveFormId(0x13746);
	{
		FRaceInfo Race;
		TestTrue(TEXT("race decodes"), CEData::DecodeRace(FRecordBuilder("RACE").Str("EDID", "HumanRace").Value("WNAM", uint32(0xD64))
			.Empty("MNAM").Str("ANAM", "Actors\\Character\\CharacterAssets\\skeleton.nif")
			.Empty("FNAM").Str("ANAM", "Actors\\Character\\CharacterAssets\\FemaleSkeleton.nif").Done(), Race));
		TestEqual(TEXT("skin armour"), Race.Skin.ToString(), FRecordBuilder("RACE").Done().ResolveFormId(0xD64).ToString());
		TestEqual(TEXT("male skeleton after MNAM"), Race.MaleSkeleton, FString(TEXT("meshes/actors/character/characterassets/skeleton.nif")));
		TestEqual(TEXT("female skeleton after FNAM"), Race.FemaleSkeleton, FString(TEXT("meshes/actors/character/characterassets/femaleskeleton.nif")));
	}
	{
		// Behaviour projects after NAM3 (the same sex markers again), then subgraphs closed by their flags.
		FRaceInfo Race;
		TestTrue(TEXT("race with subgraphs decodes"), CEData::DecodeRace(FRecordBuilder("RACE").Str("EDID", "HumanRace")
			.Empty("MNAM").Str("ANAM", "Actors\\Character\\CharacterAssets\\skeleton.nif")
			.Empty("FNAM").Str("ANAM", "Actors\\Character\\CharacterAssets\\FemaleSkeleton.nif")
			.Empty("NAM3").Empty("MNAM").Str("MODL", "Actors\\Character\\RaiderProject.hkx")
			.Empty("FNAM").Str("MODL", "Actors\\Character\\RaiderProject.hkx")
			.Value("SRAC", uint32(0x13746))
			.Str("SGNM", "Actors\\Character\\Behaviors\\MTBehavior.hkx").Str("SAPT", "Actors\\Character\\Animations\\MT\\Neutral")
			.Str("SAPT", "Actors\\Character\\Animations").Value("SRAF", uint32(0))
			.Value("SAKD", uint32(0x1234)).Str("SGNM", "Actors\\Character\\_1stPerson\\Behaviors\\GunBehavior.hkx")
			.Value("STKD", uint32(0x5678)).Value("SRAF", uint32(1 | (1 << 16))).Done(), Race));
		TestEqual(TEXT("skeleton still from the first markers"), Race.MaleSkeleton, FString(TEXT("meshes/actors/character/characterassets/skeleton.nif")));
		TestEqual(TEXT("male behaviour project"), Race.MaleBehaviorGraph, FString(TEXT("Actors\\Character\\RaiderProject.hkx")));
		TestEqual(TEXT("female behaviour project"), Race.FemaleBehaviorGraph, FString(TEXT("Actors\\Character\\RaiderProject.hkx")));
		TestEqual(TEXT("subgraph template race"), Race.SubgraphTemplateRace, Human);
		if (TestEqual(TEXT("two subgraphs"), Race.Subgraphs.Num(), 2))
		{
			TestEqual(TEXT("first graph"), Race.Subgraphs[0].BehaviorGraph, FString(TEXT("Actors\\Character\\Behaviors\\MTBehavior.hkx")));
			TestEqual(TEXT("first paths"), Race.Subgraphs[0].AnimationPaths.Num(), 2);
			TestEqual(TEXT("first role"), Race.Subgraphs[0].Role, FRaceSubgraph::ERole::MT);
			TestEqual(TEXT("second actor keywords"), Race.Subgraphs[1].ActorKeywords.Num(), 1);
			TestEqual(TEXT("second target keywords"), Race.Subgraphs[1].TargetKeywords.Num(), 1);
			TestEqual(TEXT("second role"), Race.Subgraphs[1].Role, FRaceSubgraph::ERole::Weapon);
			TestTrue(TEXT("second is first person"), Race.Subgraphs[1].bFirstPerson);
		}
	}
	{
		FArmorInfo Armor;
		TestTrue(TEXT("armour decodes"), CEData::DecodeArmor(FRecordBuilder("ARMO").Str("EDID", "SkinNaked").Value("BOD2", uint32(0x38))
			.Value("INDX", uint16(0)).Value("MODL", uint32(0xD6C)).Value("INDX", uint16(0)).Value("MODL", uint32(0xD67)).Done(), Armor));
		TestEqual(TEXT("slots"), Armor.Slots, uint32(0x38));
		TestEqual(TEXT("two addons"), Armor.Addons.Num(), 2);
	}
	{
		FArmorAddonInfo Addon;
		TestTrue(TEXT("addon decodes"), CEData::DecodeArmorAddon(FRecordBuilder("ARMA").Str("EDID", "NakedTorso").Value("RNAM", uint32(0x13746))
			.Str("MOD2", "Actors\\Character\\CharacterAssets\\MaleBody.nif").Str("MOD3", "Actors\\Character\\CharacterAssets\\FemaleBody.nif")
			.Value("MODL", uint32(0xE8D09)).Done(), Addon));
		TestEqual(TEXT("male model"), Addon.Models.For(false), FString(TEXT("meshes/actors/character/characterassets/malebody.nif")));
		TestEqual(TEXT("female model"), Addon.Models.For(true), FString(TEXT("meshes/actors/character/characterassets/femalebody.nif")));
		TestEqual(TEXT("first person falls back to the other sex's when missing, else empty"), Addon.Models.For(false, true), FString());
		TestTrue(TEXT("fits its race"), Addon.FitsRace(Human));
		TestEqual(TEXT("additional race"), Addon.AdditionalRaces.Num(), 1);
	}
	{
		FHeadPartInfo Part;
		TestTrue(TEXT("head part decodes"), CEData::DecodeHeadPart(FRecordBuilder("HDPT").Str("EDID", "HairMale01").Str("MODL", "Actors\\Character\\CharacterAssets\\Hair\\Male\\Hair01.nif")
			.Value("DATA", uint8(0x03)).Value("PNAM", uint32(3)).Value("HNAM", uint32(0x441CF)).Done(), Part));
		TestTrue(TEXT("hair"), Part.Type == EHeadPartType::Hair);
		TestEqual(TEXT("flags"), int32(Part.Flags), 3);
		TestEqual(TEXT("its hairline"), Part.ExtraParts.Num(), 1);
	}
	{
		// IDLE: IdlePointing as Fallout4.esm has it (a dynamic idle), with a parent and previous sibling.
		FIdleInfo Idle;
		const uint8 Data[6] = { 0, 2, 0x01, 0x74, 0x10, 0x00 };
		const uint32 Related[2] = { 0x1234, 0x5678 };
		TestTrue(TEXT("idle decodes"), CEData::DecodeIdle(FRecordBuilder("IDLE").Str("EDID", "IdlePointing").Field("CTDA", TConstArrayView<uint8>(Data, 6))
			.Str("DNAM", "actors\\Character\\Behaviors\\RaiderRootBehavior.hkx").Str("ENAM", "dyn_Activation")
			.Field("ANAM", TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Related), 8)).Field("DATA", Data)
			.Str("GNAM", "Actors\\Character\\Animations\\Pointing01.hkx").Done(), Idle));
		TestEqual(TEXT("event"), Idle.Event, FString(TEXT("dyn_Activation")));
		TestEqual(TEXT("animation as a data path"), Idle.AnimationFile, FString(TEXT("meshes/actors/character/animations/pointing01.hkx")));
		TestEqual(TEXT("parent"), Idle.Parent.LocalId, 0x1234u);
		TestEqual(TEXT("previous sibling"), Idle.PreviousSibling.LocalId, 0x5678u);
		TestEqual(TEXT("looping max"), int32(Idle.LoopMax), 2);
		TestEqual(TEXT("flags"), int32(Idle.Flags), 1);
		TestEqual(TEXT("replay delay"), int32(Idle.ReplayDelay), 16);
		TestEqual(TEXT("conditions"), Idle.NumConditions, 1);
	}
	{
		// FURN: a chair as Fallout4.esm has it (RailroadChairWithWriting): one sit marker 5 units in, entered from all but the rear.
		FFurnitureInfo Furn;
		const uint32 Keywords[2] = { 0x30BB2, 0x139F9E };
		uint8 Snam[24] = {};
		const float Offset[4] = { 0.f, 5.f, 0.f, 1.5f };
		FMemory::Memcpy(Snam, Offset, 16);
		Snam[20] = 0xFD;
		const uint16 Fnpr[2] = { 1, 13 };
		TestTrue(TEXT("furniture decodes"), CEData::DecodeFurniture(FRecordBuilder("FURN").Str("EDID", "RailroadChairWithWriting")
			.Str("MODL", "SetDressing\\FederalistFurniture\\FederalistChairOffice01.nif")
			.Field("KWDA", TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Keywords), 8)).Value("MNAM", uint32(0x40000001))
			.Value("WBDT", uint8(0)).Field("FNPR", TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Fnpr), 4)).Field("SNAM", Snam).Done(), Furn));
		TestEqual(TEXT("model as a data path"), Furn.Model, FString(TEXT("meshes/setdressing/federalistfurniture/federalistchairoffice01.nif")));
		TestEqual(TEXT("keywords"), Furn.Keywords.Num(), 2);
		TestEqual(TEXT("second keyword"), Furn.Keywords.Num() > 1 ? Furn.Keywords[1].LocalId : 0u, 0x139F9Eu);
		TestEqual(TEXT("one marker"), Furn.Markers.Num(), 1);
		if (Furn.Markers.Num() == 1)
		{
			TestTrue(TEXT("marker offset"), Furn.Markers[0].Offset.Equals(FVector3f(0.f, 5.f, 0.f)));
			TestEqual(TEXT("marker heading"), Furn.Markers[0].Heading, 1.5f);
			TestEqual(TEXT("entry types"), int32(Furn.Markers[0].EntryTypes), 0xFD);
			TestEqual(TEXT("sit marker"), int32(Furn.Markers[0].Type), 1);
			TestTrue(TEXT("no marker keyword"), Furn.Markers[0].Keyword.IsNull());
		}
		TestTrue(TEXT("marker 0 in use"), Furn.IsMarkerActive(0));
		TestFalse(TEXT("marker 1 not in use"), Furn.IsMarkerActive(1));
	}
	{
		FNpcInfo Npc;
		const uint8 Acbs[20] = { 0x25 };
		TestTrue(TEXT("npc decodes"), CEData::DecodeNpc(FRecordBuilder("NPC_").Str("EDID", "Player").Field("ACBS", Acbs).Value("RNAM", uint32(0x13746))
			.Value("PNAM", uint32(0x1EEBB)).Value("PNAM", uint32(0x1EEBC)).Value("DOFT", uint32(0x1F0DF))
			.Value("MWGT", FVector3f(0.2f, 0.5f, 0.3f)).Done(), Npc));
		TestTrue(TEXT("female flag"), Npc.bFemale);
		TestTrue(TEXT("race"), Npc.Race == Human);
		TestEqual(TEXT("head parts"), Npc.HeadParts.Num(), 2);
		TestTrue(TEXT("weights"), Npc.Weights.Equals(FVector3f(0.2f, 0.5f, 0.3f)));
		TestTrue(TEXT("no own skin"), Npc.Skin.IsNull());
	}
	{
		// A templated raider: traits from its TPTA entry, the rest from the default template (a leveled list).
		FNpcInfo Npc;
		uint8 Acbs[20] = {};
		const uint16 Flags = FNpcInfo::UseTraits | FNpcInfo::UseKeywords;
		FMemory::Memcpy(Acbs + 14, &Flags, 2);
		uint32 Tpta[13] = {};
		Tpta[0] = 0x11111;
		TestTrue(TEXT("templated npc decodes"), CEData::DecodeNpc(FRecordBuilder("NPC_").Str("EDID", "EncRaider01").Field("ACBS", Acbs)
			.Value("TPLT", uint32(0x22222)).Field("TPTA", TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Tpta), sizeof(Tpta)))
			.Value("KWDA", uint32(0x33333)).Done(), Npc));
		TestEqual(TEXT("traits from its own template"), Npc.TemplateFor(FNpcInfo::UseTraits).LocalId, 0x11111u);
		TestEqual(TEXT("keywords from the default template"), Npc.TemplateFor(FNpcInfo::UseKeywords).LocalId, 0x22222u);
		TestTrue(TEXT("model not templated"), Npc.TemplateFor(FNpcInfo::UseModelAnimation).IsNull());
		TestEqual(TEXT("keyword"), Npc.Keywords.Num(), 1);

		FIdleMarkerInfo Marker;
		const uint32 MarkerIdles[2] = { 0x88888, 0x99999 };
		TestTrue(TEXT("idle marker decodes"), CEData::DecodeIdleMarker(FRecordBuilder("IDLM").Str("EDID", "IdleMarkerLean")
			.Value("IDLF", uint8(0x10)).Value("IDLC", uint8(2)).Value("IDLT", 12.5f)
			.Field("IDLA", TConstArrayView<uint8>(reinterpret_cast<const uint8*>(MarkerIdles), sizeof(MarkerIdles))).Done(), Marker));
		TestEqual(TEXT("marker idles"), Marker.Idles.Num(), 2);
		TestEqual(TEXT("marker timer"), Marker.Timer, 12.5f);
		TestTrue(TEXT("ignored by sandbox"), Marker.IsIgnoredBySandbox());

		TArray<FFormKey> Outfit;
		const uint32 Items[2] = { 0x66666, 0x77777 };
		TestTrue(TEXT("outfit decodes"), CEData::DecodeOutfit(FRecordBuilder("OTFT").Str("EDID", "RaiderOutfit")
			.Field("INAM", TConstArrayView<uint8>(reinterpret_cast<const uint8*>(Items), sizeof(Items))).Done(), Outfit));
		TestEqual(TEXT("outfit items"), Outfit.Num(), 2);

		FLeveledList List;
		const uint8 Entry1[12] = { 1, 0, 0, 0, 0x44, 0x44, 0x04, 0, 1, 0, 0, 0 };
		const uint8 Entry2[12] = { 10, 0, 0, 0, 0x55, 0x55, 0x05, 0, 2, 0, 40, 0 };
		TestTrue(TEXT("leveled list decodes"), CEData::DecodeLeveledList(FRecordBuilder("LVLN").Str("EDID", "LCharRaider")
			.Value("LVLF", uint8(1)).Value("LVLD", uint8(25)).Field("LVLO", Entry1).Field("LVLO", Entry2).Done(), List));
		TestEqual(TEXT("entries"), List.Entries.Num(), 2);
		if (List.Entries.Num() == 2)
		{
			TestEqual(TEXT("first form"), List.Entries[0].Form.LocalId, 0x44444u);
			TestEqual(TEXT("second level"), int32(List.Entries[1].Level), 10);
			TestEqual(TEXT("second count"), int32(List.Entries[1].Count), 2);
			TestEqual(TEXT("entry chance none"), int32(List.Entries[1].ChanceNone), 40);
			TestEqual(TEXT("first entry always"), int32(List.Entries[0].ChanceNone), 0);
		}
		TestEqual(TEXT("list chance none"), int32(List.ChanceNone), 25);
	}
	return true;
}

#endif

#if WITH_DEV_AUTOMATION_TESTS
namespace ActorRecordTests
{
	/** A CTDA's 32 bytes: compare and flags, value, function, parameters, run on, reference, parameter 3. */
	TArray<uint8> Ctda(uint8 Type, float Value, uint16 Function, uint32 Param1 = 0, uint32 Param2 = 0, uint32 RunOn = 0)
	{
		TArray<uint8> B;
		B.SetNumZeroed(32);
		B[0] = Type;
		FMemory::Memcpy(B.GetData() + 4, &Value, 4);
		FMemory::Memcpy(B.GetData() + 8, &Function, 2);
		FMemory::Memcpy(B.GetData() + 12, &Param1, 4);
		FMemory::Memcpy(B.GetData() + 16, &Param2, 4);
		FMemory::Memcpy(B.GetData() + 20, &RunOn, 4);
		const int32 Minus1 = -1;
		FMemory::Memcpy(B.GetData() + 28, &Minus1, 4);
		return B;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEConditionTest, "CommonwealthEngine.Data.Records.Conditions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEConditionTest::RunTest(const FString&)
{
	using ActorRecordTests::Ctda;
	// GetRandomPercent < 50 OR HasKeyword(0x30BB2) == 1, AND GetGraphVariableInt("iSyncIdleLocomotion") == 0 (named in CIS1).
	const FRecordData R = FRecordBuilder("IDLE").Str("EDID", "Test")
		.Field("CTDA", Ctda(0x80 | 0x01, 50.f, 77)).Field("CTDA", Ctda(0x00, 1.f, 560, 0x30BB2))
		.Field("CTDA", Ctda(0x00, 0.f, 675)).Str("CIS1", "iSyncIdleLocomotion").Done();
	TArray<FCondition> C;
	CEData::DecodeConditions(R, C);
	TestEqual(TEXT("three conditions"), C.Num(), 3);
	if (C.Num() != 3) return false;
	TestTrue(TEXT("less than"), C[0].Compare == FCondition::ECompare::Less);
	TestTrue(TEXT("or"), C[0].IsOr());
	TestTrue(TEXT("random percent"), C[0].Is(EConditionFunction::GetRandomPercent));
	TestEqual(TEXT("value"), C[0].Value, 50.f);
	TestEqual(TEXT("keyword parameter as a form"), C[1].Param1Form.LocalId, 0x30BB2u);
	TestEqual(TEXT("string parameter"), C[2].StringParam1, FString(TEXT("iSyncIdleLocomotion")));
	TestEqual(TEXT("parameter 3"), C[2].Param3, -1);

	// Values: random, keyword, graph variable.
	auto Eval = [&](float Random, float Keyword, float Graph)
	{
		return CEData::EvaluateConditions(C, [&](const FCondition& X)
		{
			return X.Is(EConditionFunction::GetRandomPercent) ? Random : X.Is(EConditionFunction::HasKeyword) ? Keyword : Graph;
		}, [](const FFormKey&) { return 0.f; });
	};
	TestTrue(TEXT("random passes the OR group"), Eval(10.f, 0.f, 0.f));
	TestTrue(TEXT("keyword passes the OR group"), Eval(90.f, 1.f, 0.f));
	TestFalse(TEXT("neither of the OR group"), Eval(90.f, 0.f, 0.f));
	TestFalse(TEXT("OR group holds but the AND fails"), Eval(10.f, 1.f, 1.f));
	TestTrue(TEXT("no conditions hold"), CEData::EvaluateConditions({}, [](const FCondition&) { return 0.f; }, [](const FFormKey&) { return 0.f; }));

	// Global comparison values.
	const FRecordData G = FRecordBuilder("IDLE").Field("CTDA", Ctda(0x60 | 0x04, 0.f, 14)).Done();
	TArray<FCondition> GC;
	CEData::DecodeConditions(G, GC);
	TestTrue(TEXT("compares with a global"), GC.Num() == 1 && GC[0].UsesGlobal());
	TestTrue(TEXT(">= global"), CEData::EvaluateConditions(GC, [](const FCondition&) { return 5.f; }, [](const FFormKey&) { return 5.f; }));
	TestFalse(TEXT("< global fails >="), CEData::EvaluateConditions(GC, [](const FCondition&) { return 4.f; }, [](const FFormKey&) { return 5.f; }));
	return true;
}
#endif
