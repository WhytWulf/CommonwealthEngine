// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEWorld/CENavigation.h"
#include "CEWorld/CECoordinates.h"
#include "Misc/AutomationTest.h"

namespace NavigationTests
{
	FNavmesh::FTriangle Tri(uint16 A, uint16 B, uint16 C, int16 E0, int16 E1, int16 E2, uint16 Flags = 0)
	{
		FNavmesh::FTriangle T;
		T.Vertex[0] = A; T.Vertex[1] = B; T.Vertex[2] = C;
		T.Edge[0] = E0; T.Edge[1] = E1; T.Edge[2] = E2;
		T.Flags = Flags;
		return T;
	}

	/** An L: squares A (0-100, 0-100), B (100-200, 0-100) and C (100-200, 100-200), game units. */
	FNavmesh LShape()
	{
		FNavmesh M;
		M.Form = FFormKey(FName(TEXT("Test.esm")), 0x100);
		M.Vertices = { {0, 0, 0}, {100, 0, 0}, {200, 0, 0}, {0, 100, 0}, {100, 100, 0}, {200, 100, 0}, {100, 200, 0}, {200, 200, 0} };
		M.Triangles = {
			Tri(0, 1, 4, -1, 3, 1), Tri(0, 4, 3, 0, -1, -1),
			Tri(1, 2, 5, -1, -1, 3), Tri(1, 5, 4, 2, 4, 0),
			Tri(4, 5, 7, 3, -1, 5), Tri(4, 7, 6, 4, -1, -1),
		};
		return M;
	}

	FVector Game(double X, double Y) { return CEWorld::ToUnrealPosition(FVector3f(float(X), float(Y), 0.f)); }

	/** Inside the L (game units, with a little slack). */
	bool InL(const FVector& P)
	{
		const double X = P.X / CEWorld::UnitsToCm, Y = -P.Y / CEWorld::UnitsToCm;
		const bool bAB = X > -1 && X < 201 && Y > -1 && Y < 101;
		const bool bC = X > 99 && X < 201 && Y > 99 && Y < 201;
		return bAB || bC;
	}

	bool StaysInL(const TArray<FVector>& Points, const FVector& Start)
	{
		FVector From = Start;
		for (const FVector& To : Points)
		{
			for (int32 s = 0; s <= 20; ++s) if (!InL(FMath::Lerp(From, To, s / 20.0))) return false;
			From = To;
		}
		return true;
	}
}

/** Paths over the game's navmesh turn where the walls do, a body's width off the corner, and nowhere else. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCENavPathTest, "CommonwealthEngine.World.Navigation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCENavPathTest::RunTest(const FString&)
{
	using namespace NavigationTests;
	const double Radius = 10.0 * CEWorld::UnitsToCm;
	{
		FCENavGraph Graph;
		Graph.Add(LShape());
		Graph.Build();
		TestEqual(TEXT("triangles"), Graph.NumTriangles(), 6);
		TestEqual(TEXT("a point over A"), Graph.FindTriangle(Game(20, 10)), 0);
		TestEqual(TEXT("nothing far off"), Graph.FindTriangle(Game(600, 600)), int32(INDEX_NONE));

		const FVector Start = Game(30, 70), End = Game(170, 170);
		TArray<FVector> Path;
		if (!TestTrue(TEXT("round the corner"), Graph.FindPath(Start, End, Radius, Path))) return false;
		TestTrue(FString::Printf(TEXT("turns (%d points)"), Path.Num()), Path.Num() >= 2);
		TestTrue(TEXT("ends at the goal"), Path.Last().Equals(End, 1.0));
		TestTrue(TEXT("never leaves the floor"), StaysInL(Path, Start));
		const double Corner = FVector::Dist2D(Path[0], Game(100, 100));
		TestTrue(FString::Printf(TEXT("first turn by the inside corner, off it (%.0f cm)"), Corner), Corner > 0.5 * Radius && Corner < 2.0 * Radius);

		Path.Reset();
		TestTrue(TEXT("straight across one square"), Graph.FindPath(Game(10, 10), Game(190, 90), Radius, Path));
		TestEqual(TEXT("in one go"), Path.Num(), 1);
	}
	{
		// The same L as two navmeshes joined by edge links (as neighbouring cells are).
		FNavmesh First = LShape(), Second = LShape();
		Second.Form = FFormKey(FName(TEXT("Test.esm")), 0x200);
		First.Triangles.SetNum(4);
		First.Triangles[3].Edge[1] = 0;
		First.Triangles[3].Flags |= FNavmesh::FTriangle::EdgeLink1;
		First.EdgeLinks.Add({ 0, Second.Form, 0, 0 });
		Second.Triangles = { Tri(4, 5, 7, 0, -1, 1, FNavmesh::FTriangle::EdgeLink0), Tri(4, 7, 6, 0, -1, -1) };
		Second.EdgeLinks.Add({ 0, First.Form, 3, 1 });
		FCENavGraph Graph;
		Graph.Add(First);
		Graph.Add(Second);
		Graph.Build();
		TArray<FVector> Path;
		TestTrue(TEXT("across navmeshes"), Graph.FindPath(Game(30, 70), Game(170, 170), Radius, Path));
	}
	{
		// An island no edge reaches.
		FNavmesh Island;
		Island.Form = FFormKey(FName(TEXT("Test.esm")), 0x300);
		Island.Vertices = { {500, 500, 0}, {600, 500, 0}, {500, 600, 0} };
		Island.Triangles = { Tri(0, 1, 2, -1, -1, -1) };
		FCENavGraph Graph;
		Graph.Add(LShape());
		Graph.Add(Island);
		Graph.Build();
		TArray<FVector> Path;
		TestFalse(TEXT("no way to an island"), Graph.FindPath(Game(30, 70), Game(520, 520), Radius, Path));
	}
	return true;
}

#endif
