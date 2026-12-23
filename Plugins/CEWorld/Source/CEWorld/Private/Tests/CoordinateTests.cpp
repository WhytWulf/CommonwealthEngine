// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEData/NifFile.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEData/PluginHeader.h"

#include "Misc/AutomationTest.h"

namespace CoordinateTests
{
	constexpr EAutomationTestFlags CoordinateTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	FVector3f GameApply(const FPlacement& P, const FVector3f& V, bool bAlternative = false)
	{
		double M[3][3];
		// The alternative (opposite rotation sense) is what a wrong convention would produce.
		CEWorld::GameRotationMatrix(bAlternative ? -P.Rotation : P.Rotation, M);
		const FVector3f R(
			float(M[0][0] * V.X + M[0][1] * V.Y + M[0][2] * V.Z),
			float(M[1][0] * V.X + M[1][1] * V.Y + M[1][2] * V.Z),
			float(M[2][0] * V.X + M[2][1] * V.Y + M[2][2] * V.Z));
		return P.Position + R * P.Scale;
	}
}

using namespace CoordinateTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCECoordinateTest, "CommonwealthEngine.World.Coordinates", CoordinateTests::CoordinateTestFlags)
bool FCECoordinateTest::RunTest(const FString&)
{
	// Positive Z rotation turns clockwise seen from above: east becomes south.
	double M[3][3];
	CEWorld::GameRotationMatrix(FVector3f(0, 0, UE_HALF_PI), M);
	TestTrue(TEXT("+90 deg about Z: east -> south"), FVector3d(M[0][0], M[1][0], M[2][0]).Equals(FVector3d(0, -1, 0), 1e-6));

	TestEqual(TEXT("70 units = 1 m"), CEWorld::ToUnrealPosition(FVector3f(70, 0, 0)).X, 100.0, 1e-6);
	TestEqual(TEXT("Y mirrored"), CEWorld::ToUnrealPosition(FVector3f(0, 70, 0)).Y, -100.0, 1e-6);

	// Axis faces (X+, X-, Y+, Y-, Z+, Z-): the Unreal face is the one the converted direction points along.
	const FVector3f FaceDirs[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
	for (int32 Face = 0; Face < 6; ++Face)
	{
		TestEqual(FString::Printf(TEXT("face %d"), Face), CEWorld::ToUnrealDirection(FaceDirs[Face]), FaceDirs[CEWorld::ToUnrealFace(Face)]);
	}

	// Triangle facing: a game triangle whose CCW normal is +Z (and a random one) must, after conversion,
	// have Unreal's front-face normal ((p2-p0) x (p1-p0), see StaticMeshOperations.cpp) along the converted normal.
	{
		FRandomStream Tris(99);
		for (int32 i = 0; i < 50; ++i)
		{
			const FVector3f G[3] = { FVector3f(Tris.VRand() * 100.0), FVector3f(Tris.VRand() * 100.0), FVector3f(Tris.VRand() * 100.0) };
			const FVector3f GameNormal = FVector3f::CrossProduct(G[1] - G[0], G[2] - G[0]); // FVector cross is the standard formula
			int32 C[3];
			CEWorld::ToUnrealTriangle(0, C);
			const FVector P0 = CEWorld::ToUnrealPosition(G[C[0]]), P1 = CEWorld::ToUnrealPosition(G[C[1]]), P2 = CEWorld::ToUnrealPosition(G[C[2]]);
			const FVector UnrealFront = FVector::CrossProduct(P2 - P0, P1 - P0);
			if (FVector::DotProduct(UnrealFront, FVector(CEWorld::ToUnrealDirection(GameNormal))) <= 0)
			{
				AddError(FString::Printf(TEXT("triangle %d faces backwards after conversion"), i));
				break;
			}
		}
	}

	// The Unreal transform of a placement must agree with the game transform followed by the conversion.
	FRandomStream Random(1234);
	for (int32 i = 0; i < 200; ++i)
	{
		FPlacement P;
		P.Position = FVector3f(Random.FRandRange(-5000, 5000), Random.FRandRange(-5000, 5000), Random.FRandRange(-500, 500));
		P.Rotation = FVector3f(Random.FRandRange(-PI, PI), Random.FRandRange(-PI, PI), Random.FRandRange(-PI, PI));
		P.Scale = Random.FRandRange(0.5f, 2.f);
		const FVector3f V(Random.FRandRange(-100, 100), Random.FRandRange(-100, 100), Random.FRandRange(-100, 100));

		const FVector Expected = CEWorld::ToUnrealPosition(GameApply(P, V));
		const FVector Actual = CEWorld::ToUnrealTransform(P).TransformPosition(CEWorld::ToUnrealPosition(V));
		if (!Actual.Equals(Expected, 0.05))
		{
			AddError(FString::Printf(TEXT("placement %d: %s vs %s"), i, *Actual.ToString(), *Expected.ToString()));
			break;
		}

		// Composition used for static-collection parts: Local then Reference.
		FPlacement Local;
		Local.Position = FVector3f(Random.FRandRange(-200, 200), Random.FRandRange(-200, 200), Random.FRandRange(-200, 200));
		Local.Rotation = FVector3f(Random.FRandRange(-PI, PI), Random.FRandRange(-PI, PI), Random.FRandRange(-PI, PI));
		Local.Scale = Random.FRandRange(0.5f, 2.f);
		const FVector ExpectedPart = CEWorld::ToUnrealPosition(GameApply(P, GameApply(Local, V)));
		const FVector ActualPart = (CEWorld::ToUnrealTransform(Local) * CEWorld::ToUnrealTransform(P)).TransformPosition(CEWorld::ToUnrealPosition(V));
		if (!ActualPart.Equals(ExpectedPart, 0.05))
		{
			AddError(FString::Printf(TEXT("part %d: %s vs %s"), i, *ActualPart.ToString(), *ExpectedPart.ToString()));
			break;
		}
	}
	// Headings: 0 faces north (game +Y = Unreal -Y), 90 degrees east (+X), -90 west (-X).
	TestEqual(TEXT("heading 0 faces north"), CEWorld::ToUnrealYaw(0.f), -90.0, 1e-4);
	TestEqual(TEXT("heading 90 faces east"), CEWorld::ToUnrealYaw(UE_HALF_PI), 0.0, 1e-4);
	TestEqual(TEXT("heading -90 faces west"), FMath::Abs(CEWorld::ToUnrealYaw(-UE_HALF_PI)), 180.0, 1e-4);
	return true;
}

/**
 * Real data: static collections in Fallout4.esm ship a baked combined mesh.
 * Placing the parts with our rotation convention should reproduce its bounds;
 * the opposite rotation sense should not. Exact equality isn't required for
 * every collection (some baked meshes leave out part geometry), so the test
 * compares how often each convention matches.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEScolConventionTest, "CommonwealthEngine.World.StaticCollectionConvention", CoordinateTests::CoordinateTestFlags)
bool FCEScolConventionTest::RunTest(const FString&)
{
	const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
	if (!Source.IsSet())
	{
		AddInfo(TEXT("No game data configured - skipped"));
		return true;
	}
	FString Error;
	const TSharedPtr<FCEGameData> Data = FCEGameData::Load(Source, Error);
	if (!TestTrue(Error, Data.IsValid()))
	{
		return false;
	}

	auto MeshBounds = [&](const FString& Path, TFunctionRef<FVector3f(const FVector3f&)> Xform, FBox3f& InOut)
	{
		TArray64<uint8> Bytes;
		FNifMesh Mesh;
		FString Err;
		if (!Data->GetVfs().ReadFile(Path, Bytes, Err) || !CEData::ReadNif(Bytes, Mesh, Err))
		{
			return false;
		}
		for (const FNifShape& Shape : Mesh.Shapes)
		{
			if (!Shape.Shader.bEffect)
			{
				for (const FVector3f& P : Shape.Positions) InOut += Xform(P);
			}
		}
		return true;
	};

	const FName Fallout4(TEXT("Fallout4.esm"));
	int32 Checked = 0, Tilted = 0, Matched = 0, TiltedMatched = 0, AlternativeTiltedMatched = 0;
	for (uint32 Local = 0x200000; Local < 0x260000 && Checked < 40; ++Local)
	{
		const FFormKey Key(Fallout4, Local);
		const FFormDatabase::FLocation* Where = Data->GetDatabase().Find(Key);
		if (!Where || Where->Type != CEData::MakeTag("SCOL"))
		{
			continue;
		}
		FRecordData Record;
		FBaseObject Scol;
		if (!Data->GetDatabase().Read(Key, Record, Error) || !CEData::DecodeBaseObject(Record, Scol) || Scol.Parts.Num() == 0)
		{
			continue;
		}
		const FString Combined = FString::Printf(TEXT("meshes/scol/fallout4.esm/cm%08x.nif"), Local);
		FBox3f Expected(ForceInit);
		if (!MeshBounds(Combined, [](const FVector3f& P) { return P; }, Expected))
		{
			continue;
		}
		FBox3f Actual(ForceInit), Alternative(ForceInit);
		bool bAllParts = true;
		bool bAnyTilt = false;
		for (const FStaticCollectionPart& Part : Scol.Parts)
		{
			FRecordData PartRecord;
			FBaseObject PartBase;
			if (!Data->GetDatabase().Read(Part.Base, PartRecord, Error) || !CEData::DecodeBaseObject(PartRecord, PartBase) || PartBase.Model.IsEmpty())
			{
				bAllParts = false;
				break;
			}
			for (const FPlacement& P : Part.Placements)
			{
				bAnyTilt |= FMath::Abs(P.Rotation.X) > 0.1f || FMath::Abs(P.Rotation.Y) > 0.1f;
				const FString PartMesh = CEData::MeshDataPath(PartBase.Model);
				if (!MeshBounds(PartMesh, [&](const FVector3f& V) { return GameApply(P, V); }, Actual)
					|| !MeshBounds(PartMesh, [&](const FVector3f& V) { return GameApply(P, V, true); }, Alternative))
				{
					bAllParts = false;
				}
			}
		}
		if (!bAllParts || !Actual.IsValid)
		{
			continue;
		}
		// Half-float vertex precision: allow a little slack relative to size.
		const float Tolerance = 0.5f + Expected.GetSize().GetMax() * 0.005f;
		auto Same = [&](const FBox3f& B) { return B.Min.Equals(Expected.Min, Tolerance) && B.Max.Equals(Expected.Max, Tolerance); };
		++Checked;
		Matched += Same(Actual) ? 1 : 0;
		if (bAnyTilt)
		{
			++Tilted;
			TiltedMatched += Same(Actual) ? 1 : 0;
			AlternativeTiltedMatched += Same(Alternative) ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("Static collections: %d checked, %d match their combined mesh exactly; with tilted parts: %d, of which %d match (opposite rotation sense: %d)"),
		Checked, Matched, Tilted, TiltedMatched, AlternativeTiltedMatched));
	TestTrue(TEXT("found collections with tilted parts to check"), Tilted >= 5);
	TestTrue(TEXT("our convention matches most tilted collections"), TiltedMatched * 2 > Tilted);
	TestTrue(TEXT("the opposite convention matches far fewer"), AlternativeTiltedMatched * 3 < TiltedMatched);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEGlideTest, "CommonwealthEngine.World.Glide", CoordinateTests::CoordinateTestFlags)
bool FCEGlideTest::RunTest(const FString&)
{
	FPlacement From, To;
	From.Position = FVector3f(0.f, 0.f, 0.f);
	To.Position = FVector3f(100.f, 0.f, 50.f);
	From.Rotation = FVector3f(0.f, 0.f, FMath::DegreesToRadians(170.f));
	To.Rotation = FVector3f(0.f, 0.f, FMath::DegreesToRadians(-170.f));
	To.Scale = 2.f;
	const FPlacement Half = CEWorld::GlidePlacement(From, To, 0.5f);
	TestTrue(TEXT("half way along"), Half.Position.Equals(FVector3f(50.f, 0.f, 25.f), 0.01f));
	TestEqual(TEXT("scale half way"), Half.Scale, 1.5f, 0.001f);
	// 170 to -170 turns 20 degrees through 180, not 340 back through 0.
	TestEqual(TEXT("turns the short way"), FMath::Abs(FMath::RadiansToDegrees(FMath::UnwindRadians(Half.Rotation.Z))), 180.f, 0.01f);
	TestTrue(TEXT("ends exactly there"), CEWorld::GlidePlacement(From, To, 1.f).Rotation.Equals(To.Rotation));
	TestEqual(TEXT("seconds by speed"), CEWorld::GlideSeconds(From, To, 10.f, 0.f), FMath::Sqrt(12500.f) / 10.f, 0.01f);
	TestEqual(TEXT("seconds by turning when slower"), CEWorld::GlideSeconds(From, To, 1000.f, 2.f), 10.f, 0.01f);
	TestEqual(TEXT("no speed: at once"), CEWorld::GlideSeconds(From, To, 0.f, 0.f), 0.f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEGameRotationTest, "CommonwealthEngine.World.GameRotationRoundTrip", CoordinateTests::CoordinateTestFlags)
bool FCEGameRotationTest::RunTest(const FString&)
{
	// What physics leaves a thing at goes back into the game's angles (a can fired from a machine, where it came to rest):
	// read back, the angles give the same turn, tilted or not.
	const FVector3f Cases[] = { { 0.f, 0.f, 0.f }, { 0.f, 0.f, 1.2f }, { 0.4f, -0.3f, 2.5f }, { -1.1f, 0.7f, -0.6f }, { 0.2f, 1.4f, 0.9f } };
	for (const FVector3f& R : Cases)
	{
		const FQuat U = CEWorld::ToUnrealRotation(R);
		const FQuat Back = CEWorld::ToUnrealRotation(CEWorld::ToGameRotation(U));
		TestTrue(FString::Printf(TEXT("%s turns back the same"), *R.ToString()), U.Equals(Back, 1e-4) || U.Equals(-Back, 1e-4));
	}
	// An untilted heading reads back as itself.
	TestEqual(TEXT("heading"), CEWorld::ToGameRotation(CEWorld::ToUnrealRotation(FVector3f(0.f, 0.f, 1.2f))).Z, 1.2f, 1e-4f);
	return true;
}

#endif
