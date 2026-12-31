// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "../CEPlacedActors.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPlacedActorsTest, "CommonwealthEngine.Gameplay.PlacedActors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEPlacedActorsTest::RunTest(const FString&)
{
	using namespace CEPlacedActors;
	const FFormKey Commonwealth(FName(TEXT("Fallout4.esm")), 0x3C), Elsewhere(FName(TEXT("Fallout4.esm")), 0x1234);

	// Dogmeat across the river from Red Rocket: his home square goes as the player reaches the fourth from it, while he
	// swims beside them on loaded ground.
	const FIntPoint Home = GridOf(FVector3f(-69377.f, 80436.f, 0.f));
	TestTrue(TEXT("his home square"), Home == FIntPoint(-17, 19));
	TestEqual(TEXT("the player's, before"), GridOf(FVector3f(-64111.f, 93719.f, 7216.f)).Y - Home.Y, 3);
	TestEqual(TEXT("and after"), GridOf(FVector3f(-62946.f, 95202.f, 7216.f)).Y - Home.Y, 4);
	TestTrue(TEXT("on loaded ground he stays"), StaysOutside(Commonwealth, Commonwealth, true));

	TestFalse(TEXT("left behind on ground that unloaded"), StaysOutside(Commonwealth, Commonwealth, false));
	TestFalse(TEXT("everyone went to another worldspace"), StaysOutside(Commonwealth, Elsewhere, true));
	TestFalse(TEXT("everyone went indoors"), StaysOutside(Commonwealth, FFormKey(), true));
	TestFalse(TEXT("left indoors, at numbers that are ground outside"), StaysOutside(FFormKey(), Commonwealth, true));

	const FVector3f Stood(-64111.f, 93719.f, 7216.f);
	TestFalse(TEXT("ran, and fell as the ground went"), WasMoved(Stood, Stood + FVector3f(300.f, 200.f, -2000.f)));
	TestTrue(TEXT("sent after the player by a script"), WasMoved(Stood, FVector3f(-73820.f, 85913.f, 7230.f)));
	return true;
}

namespace
{
	using FMoved = TOptional<FVector3f>;

	/** One actor with no character, and the decisions TickActors makes about it. */
	struct FPlacedOne
	{
		bool bKept = false;
		FMoved MovedWas, Moved;

		/** Its character goes: remembered. */
		void LetGo(bool bDead, bool bOverLimit = false)
		{
			bKept = CEPlacedActors::KeepsPlace(bDead, bOverLimit);
			MovedWas = Moved;
		}
		/** A save read back: only the scripts' placement and whether it's dead come with it. */
		void Reload(bool bDead, bool bNearPlayer, bool bTeammate = false)
		{
			bKept = CEPlacedActors::KeepsSavedPlace(bDead, bNearPlayer, bTeammate, Moved.IsSet());
			MovedWas = Moved;
		}
		CEPlacedActors::EPlace Place() const { return CEPlacedActors::PlaceOf(bKept, MovedWas, Moved); }
		CEPlacedActors::EShown Shown(bool bHome, bool bThere) const { return CEPlacedActors::Show(Place(), bHome, bThere); }
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPlacedActorsWhereTest, "CommonwealthEngine.Gameplay.PlacedActorsWhere",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEPlacedActorsWhereTest::RunTest(const FString&)
{
	using namespace CEPlacedActors;
	const FVector3f X(-73820.f, 85913.f, 7230.f), Y(10000.f, 5000.f, 0.f), Home(-69377.f, 80436.f, 0.f);

	// Away: there whenever that's loaded, home loaded or not, and never at home (so never twice).
	auto IsAway = [this](const TCHAR* What, const FPlacedOne& One)
	{
		TestTrue(FString::Printf(TEXT("%s: there, home not loaded"), What), One.Shown(false, true) == EShown::There);
		TestTrue(FString::Printf(TEXT("%s: there only, both loaded"), What), One.Shown(true, true) == EShown::There);
		TestTrue(FString::Printf(TEXT("%s: not at home meanwhile"), What), One.Shown(true, false) == EShown::Nowhere);
	};
	auto IsHome = [this](const TCHAR* What, const FPlacedOne& One)
	{
		TestTrue(FString::Printf(TEXT("%s: at home"), What), One.Shown(true, false) == EShown::AtHome);
		TestTrue(FString::Printf(TEXT("%s: at home only, both loaded"), What), One.Shown(true, true) == EShown::AtHome);
		TestTrue(FString::Printf(TEXT("%s: not there"), What), One.Shown(false, true) == EShown::Nowhere);
	};

	// A companion left behind at X, then dismissed: home, or where a script had them before they joined.
	{
		FPlacedOne Dog;
		Dog.Moved = X;
		Dog.LetGo(false);
		IsAway(TEXT("left behind"), Dog);
		auto Followed = [](bool bKnown, const FMoved& Before, const FMoved& Last)
		{
			FFollowing Was;
			Was.bKnown = bKnown;
			if (Before.IsSet()) { Was.Before = FPlacement(); Was.Before->Position = *Before; }
			Was.Last = Last;
			return Was;
		};
		TestTrue(TEXT("dismissed: home"), AfterDismissal(Followed(true, FMoved(), X), X, false, true) == EDismissed::Home);
		TestTrue(TEXT("joined before the save was loaded: home"), AfterDismissal(Followed(false, FMoved(), X), X, false, true) == EDismissed::Home);
		TestTrue(TEXT("a quest had moved them first: back there"), AfterDismissal(Followed(true, Y, X), X, true, true) == EDismissed::Before);
		TestTrue(TEXT("never moved while following"), AfterDismissal(Followed(true, Y, Y), Y, true, true) == EDismissed::Leave);
		TestTrue(TEXT("sent somewhere by the dismissal"), AfterDismissal(Followed(true, FMoved(), X), Y, false, true) == EDismissed::Leave);
		TestTrue(TEXT("never moved at all"), AfterDismissal(Followed(true, FMoved(), FMoved()), FMoved(), false, true) == EDismissed::Leave);
		// Home a holding cell.
		TestTrue(TEXT("holding cell: the earlier spot if there is one"), AfterDismissal(Followed(true, Y, X), X, true, false) == EDismissed::Before);
		TestTrue(TEXT("holding cell: else they stay"), AfterDismissal(Followed(true, FMoved(), X), X, false, false) == EDismissed::Stay);
		TestTrue(TEXT("holding cell, joined before the load: they stay"), AfterDismissal(Followed(false, FMoved(), X), X, false, false) == EDismissed::Stay);
		TestTrue(TEXT("the earlier spot was a holding cell: home"), AfterDismissal(Followed(true, Y, X), X, false, true) == EDismissed::Home);
		// Home is written as a placement, so "there" is home.
		Dog.Moved = Home;
		Dog.LetGo(false);
		TestTrue(TEXT("dismissed: found where the placement is"), Dog.Place() == EPlace::Scripted && Dog.Moved->Equals(Home));
	}

	// Which place the earlier spot is in, kept with it so it holds wherever they're dismissed.
	{
		const FName Game(TEXT("Fallout4.esm"));
		const FFormKey World(Game, 0x3C), Interior(Game, 0x1001), HomeCell(Game, 0x1002);
		TestTrue(TEXT("earlier spot an interior"), SpaceOf(Interior, World, HomeCell) == Interior);
		TestTrue(TEXT("earlier spot outside"), SpaceOf(FFormKey(), World, HomeCell) == World);
		TestTrue(TEXT("moved about at home indoors"), SpaceOf(FFormKey(), FFormKey(), HomeCell) == HomeCell);
		// Sent back to a cell: only that one lists them.
		TestTrue(TEXT("noted nowhere: home lists them"), IsListedBy(HomeCell, FFormKey()));
		TestTrue(TEXT("noted at home: home lists them"), IsListedBy(HomeCell, HomeCell));
		TestFalse(TEXT("noted elsewhere: home doesn't"), IsListedBy(HomeCell, Interior));
	}

	// Its place gone while something loaded still lists it.
	{
		const FName Game(TEXT("Fallout4.esm"));
		const FFormKey World(Game, 0x3C), Other(Game, 0x2001), Room(Game, 0x1001), None;
		TestTrue(TEXT("dismissed outside, everyone went into its home"), IsStranded(None, false, World, None, true, true));
		TestTrue(TEXT("dismissed indoors, everyone went into another interior"), IsStranded(Room, false, None, None, true, true));
		TestFalse(TEXT("dismissed indoors, everyone still there"), IsStranded(Room, true, None, None, true, true));
		TestFalse(TEXT("dismissed outside, still about"), IsStranded(None, false, World, World, true, true));
		TestTrue(TEXT("dismissed outside, walked away from"), IsStranded(None, false, World, World, false, true));
		TestTrue(TEXT("anyone outside, everyone went into its home"), IsStranded(None, false, World, None, true, false));
		TestTrue(TEXT("anyone, everyone went to its home worldspace"), IsStranded(None, false, World, Other, true, false));
		TestFalse(TEXT("in flight, only its ground unloaded"), IsStranded(None, false, World, World, false, false));
		TestFalse(TEXT("at home indoors, never outside"), IsStranded(None, false, None, None, true, false));
	}

	// Dismissed far from home, saved, loaded (which forgets the dismissal), and the player gone home: the ground under
	// the body unloads with home loaded. Let go of, then at home, once.
	{
		const FName Game(TEXT("Fallout4.esm"));
		const FFormKey World(Game, 0x3C), None;
		TestTrue(TEXT("on foot: goes with the ground, dismissed or not"), GoesWithGround(false, false, false));
		TestTrue(TEXT("a corpse does"), GoesWithGround(false, true, false) && GoesWithGround(true, true, false));
		TestFalse(TEXT("the living in flight don't"), GoesWithGround(true, false, false));
		TestTrue(TEXT("unless they follow a player, or did"), GoesWithGround(true, false, true));
		for (const bool bScripted : { true, false }) // (a companion's home is written as a placement; a wanderer's isn't)
		{
			FPlacedOne One;
			if (bScripted) One.Moved = Home;
			One.Reload(false, true);
			TestTrue(TEXT("loaded beside the player: as saved"), One.Place() == EPlace::Remembered);
			TestFalse(TEXT("its body stays while its ground does"), IsStranded(None, false, World, World, true, GoesWithGround(false, false, false)));
			TestTrue(TEXT("and goes with it"), IsStranded(None, false, World, World, false, GoesWithGround(false, false, false)));
			One.LetGo(false);
			TestTrue(TEXT("then it's at home"), bScripted ? One.Place() == EPlace::Scripted && One.Moved->Equals(Home) : One.Place() == EPlace::Home);
		}
	}

	// Saved from three squares off, the ground there still in; a load brings in two each way.
	{
		const FIntPoint Saved(-15, 23);
		const FViewer Host[] = { { FIntPoint(-15, 20), 2 } }, Near[] = { { FIntPoint(-15, 21), 2 } };
		const FViewer Friend[] = { { FIntPoint(-15, 20), 2 }, { FIntPoint(-14, 24), 2 } }, ShortFriend[] = { { FIntPoint(-15, 20), 2 }, { FIntPoint(-15, 25), 1 } };
		TestTrue(TEXT("near as it's saved"), IsNearSaved(true, true, TArray<FIntPoint>{ Host[0].Square }, Saved, 3));
		TestTrue(TEXT("still loading in: waits"), KeepsWaiting(false, false, Host, Saved));
		TestFalse(TEXT("loaded in, and that ground isn't coming: home"), KeepsWaiting(true, false, Host, Saved));
		TestTrue(TEXT("in reach, however slow it is: waits"), KeepsWaiting(true, false, Near, Saved));
		TestTrue(TEXT("a friend is near: waits"), KeepsWaiting(true, false, Friend, Saved));
		TestFalse(TEXT("a friend's reach is their own"), KeepsWaiting(true, false, ShortFriend, Saved));
		TestTrue(TEXT("loaded there: waits its turn"), KeepsWaiting(true, true, Host, Saved));
		TestFalse(TEXT("nobody in that worldspace"), KeepsWaiting(true, false, TConstArrayView<FViewer>(), Saved));
		// No longer kept: where a script put them (home, for the dismissed; where they stay, if that's a holding cell), else home.
		FPlacedOne One;
		One.Moved = Home;
		One.Reload(false, true);
		TestTrue(TEXT("waiting: not at home"), One.Shown(true, false) == EShown::Nowhere);
		One.bKept = false;
		TestTrue(TEXT("not waiting: where the script has it"), One.Place() == EPlace::Scripted);
		One.Moved.Reset();
		TestTrue(TEXT("or at home"), One.Place() == EPlace::Home);
	}

	// Made by a script: only where its own space is.
	{
		const FName Game(TEXT("Fallout4.esm"));
		const FFormKey World(Game, 0x3C), Other(Game, 0x2001), Square(Game, 0x3001), A(Game, 0x1001), B(Game, 0x1002), None;
		TSet<FFormKey> InB, Out;
		InB.Add(B);
		Out.Add(Square);
		const TArray<FFormKey> NoWorlds, Worlds = { World };
		TestFalse(TEXT("made in A, everyone in B"), IsSpaceLoaded(A, None, InB, NoWorlds));
		TestFalse(TEXT("made in A, everyone outside"), IsSpaceLoaded(A, None, Out, Worlds));
		TestTrue(TEXT("made in B"), IsSpaceLoaded(B, None, InB, NoWorlds));
		TestTrue(TEXT("made outside, its square loaded or not"), IsSpaceLoaded(Square, World, Out, Worlds) && IsSpaceLoaded(A, World, Out, Worlds));
		TestFalse(TEXT("made outside, everyone indoors"), IsSpaceLoaded(Square, World, InB, NoWorlds));
		TestFalse(TEXT("made in another worldspace"), IsSpaceLoaded(Square, Other, Out, Worlds));
		TestTrue(TEXT("not known: as before"), IsSpaceLoaded(None, None, InB, NoWorlds));
	}

	// Moved by a script, no companion: there, and back there after wandering.
	{
		FPlacedOne Npc;
		IsHome(TEXT("never moved"), Npc);
		Npc.Moved = X;
		IsAway(TEXT("moved by a script, never met"), Npc); // (nothing remembered: its cell was never loaded)
		Npc.LetGo(false);
		IsAway(TEXT("moved by a script, seen"), Npc);
		Npc.Reload(false, false);
		IsAway(TEXT("moved by a script, reloaded"), Npc);
	}

	// Beside the player far from home as the game was saved; then left.
	{
		FPlacedOne Trader;
		Trader.Reload(false, true);
		TestTrue(TEXT("saved beside the player: as saved"), Trader.Place() == EPlace::Remembered);
		IsAway(TEXT("saved beside the player"), Trader);
		FPlacedOne Sent = Trader;
		Sent.Moved = Y;
		TestTrue(TEXT("a script moves them after the load"), Sent.Place() == EPlace::Scripted);
		Trader.LetGo(false);
		IsHome(TEXT("left behind after the load"), Trader);
	}
	// Moved by a script with no character, then saved: written as moved, and there however the load takes it.
	{
		FPlacedOne Npc;
		Npc.Moved = Y;
		Npc.LetGo(true);
		TestTrue(TEXT("not moved since: saved where it was"), IsSamePlace(Npc.MovedWas, Npc.Moved));
		Npc.Moved = X;
		TestFalse(TEXT("moved since: saved where it's put"), IsSamePlace(Npc.MovedWas, Npc.Moved));
		FPlacedOne Near = Npc, Far = Npc;
		Near.Reload(false, true);
		IsAway(TEXT("moved while gone, loaded near it"), Near);
		Far.Reload(false, false);
		TestTrue(TEXT("moved while gone, loaded far off"), Far.Place() == EPlace::Scripted);
	}
	// Near a saved player: in the same place, not only at the same numbers.
	{
		const FIntPoint Players[] = { FIntPoint(0, 0) };
		TestTrue(TEXT("outside, same worldspace"), IsNearSaved(true, true, Players, FIntPoint(1, -3), 3));
		TestFalse(TEXT("outside, too far"), IsNearSaved(true, true, Players, FIntPoint(4, 0), 3));
		TestFalse(TEXT("an interior's numbers, saved outside"), IsNearSaved(false, true, Players, FIntPoint(0, 0), 3));
		TestFalse(TEXT("the ground's numbers, saved indoors"), IsNearSaved(false, false, Players, FIntPoint(0, 0), 3));
		TestTrue(TEXT("anywhere in the saved interior"), IsNearSaved(true, false, Players, FIntPoint(9, 9), 3));
	}

	// Killed far from home: its ground goes and comes back, with a save between.
	{
		FPlacedOne Corpse;
		Corpse.LetGo(true);
		IsAway(TEXT("corpse"), Corpse);
		Corpse.Reload(true, false);
		IsAway(TEXT("corpse, reloaded"), Corpse);
		Corpse.LetGo(true);
		IsAway(TEXT("corpse, seen again"), Corpse);
	}

	// Saves made before this: the same fields, with placements left by following. Everyone is somewhere.
	{
		FPlacedOne Old;
		Old.Reload(false, false);
		IsHome(TEXT("old save: the living, long gone"), Old);
		Old.Reload(false, false, true);
		IsAway(TEXT("old save: a companion that vanished"), Old);
		Old.Moved = X;
		Old.Reload(false, false, true);
		TestTrue(TEXT("old save: a companion a script had moved"), Old.Place() == EPlace::Scripted);
		Old.Reload(false, false);
		IsAway(TEXT("old save: a dismissed companion"), Old);
	}
	TestTrue(TEXT("on the last square kept loaded"), IsWithin(FIntPoint(-17, 19), FIntPoint(-14, 22), 3));
	TestFalse(TEXT("one further"), IsWithin(FIntPoint(-17, 19), FIntPoint(-17, 23), 3));

	// The limit: let go of over it, they keep their place, so they're ranked by the same spot as before.
	{
		FPlacedOne Wanderer;
		Wanderer.LetGo(false, true);
		IsAway(TEXT("over the limit"), Wanderer);
		// Two at the edge of it, the player swaying between them: whoever has the character keeps it.
		bool bFirstHas = true;
		int32 Changes = 0;
		for (int32 i = 0; i < 20; ++i)
		{
			const double Sway = i % 2 ? 100.0 : -100.0;
			const bool bFirst = Rank(FMath::Square(5000.0 + Sway), bFirstHas) < Rank(FMath::Square(5000.0 - Sway), !bFirstHas);
			Changes += bFirst != bFirstHas;
			bFirstHas = bFirst;
		}
		TestEqual(TEXT("no taking turns"), Changes, 0);
		TestTrue(TEXT("someone clearly nearer does take over"), Rank(FMath::Square(4000.0), false) < Rank(FMath::Square(5000.0), true));
		Wanderer.LetGo(false);
		IsHome(TEXT("its ground unloaded too"), Wanderer);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEPlacedActorsFallTest, "CommonwealthEngine.Gameplay.PlacedActorsFall",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEPlacedActorsFallTest::RunTest(const FString&)
{
	using namespace CEPlacedActors;
	// Falling, never having stood.
	TestTrue(TEXT("just put there"), FallenFrom(100.0, false, false, false, 0) == EFall::Fall);
	TestTrue(TEXT("a real drop, however long"), FallenFrom(60000.0, true, true, true, 0) == EFall::Fall);
	TestTrue(TEXT("put in mid-air over ground"), FallenFrom(3000.0, true, false, false, 0) == EFall::Fall);
	TestTrue(TEXT("the ground isn't in"), FallenFrom(600.0, false, false, false, 0) == EFall::Hold);
	TestTrue(TEXT("nor all of it, though something is there"), FallenFrom(600.0, false, false, true, 0) == EFall::Hold);
	TestTrue(TEXT("it came in as they fell, 900 m down"), FallenFrom(90000.0, false, true, true, 0) == EFall::Return);
	TestTrue(TEXT("loaded, but with none"), FallenFrom(600.0, false, true, false, 0) == EFall::Hold);
	TestTrue(TEXT("it never stops them"), FallenFrom(600.0, false, true, true, 5) == EFall::GiveUp);

	// Put back on a floor each second: given up if it's gone, not for five falls with standing between.
	auto Falls = [](double StoodBetween)
	{
		int32 Returns = 0, Times = 0;
		while (Times < 20 && FallenFrom(600.0, false, true, true, Returns) == EFall::Return)
		{
			++Times;
			++Returns;
			if (HasSettled(StoodBetween)) Returns = 0;
		}
		return Times;
	};
	TestEqual(TEXT("the floor is gone"), Falls(0.0), 5);
	TestEqual(TEXT("it catches them for a moment"), Falls(0.2), 5);
	TestEqual(TEXT("separate falls"), Falls(60.0), 20);

	TestTrue(TEXT("out of a seat, under the floor: back on it"), KeepsLastFloor(true, 120.0));
	TestFalse(TEXT("a scene far from where they stood"), KeepsLastFloor(true, 50000.0));
	TestFalse(TEXT("swam or flew"), KeepsLastFloor(false, 120.0));

	// Held.
	TestTrue(TEXT("held while it loads"), WhileHeld(false, false, 0.0) == EFall::Hold);
	TestTrue(TEXT("until it's all in"), WhileHeld(false, true, 0.0) == EFall::Hold);
	TestTrue(TEXT("then let down"), WhileHeld(true, true, 0.0) == EFall::Fall);
	TestTrue(TEXT("no ground indoors or in a failed cell: a moment"), WhileHeld(true, false, 1.0) == EFall::Hold);
	TestTrue(TEXT("not for ever"), WhileHeld(true, false, 10.0) == EFall::GiveUp);

	// What's saved.
	const FVector Placed(-116571.0, -107571.0, 11520.0), Fallen(-116507.0, -107636.0, -80277.0);
	TestTrue(TEXT("fallen, never stood: where it was put"), FeetToKeep(false, Placed, Fallen) == Placed);
	TestTrue(TEXT("stood since: where it is"), FeetToKeep(true, Placed, Fallen) == Fallen);
	const FVector Up = Placed + FVector(300.0, 0.0, 200.0);
	TestTrue(TEXT("not below it: where it is"), FeetToKeep(false, Placed, Up) == Up);

	// A corpse's height, over many visits and saves.
	double Feet = 11520.0;
	for (int32 i = 0; i < 100; ++i) Feet = FeetOfDead(Feet, TOptional<double>(11518.0));
	TestEqual(TEXT("never higher"), Feet, 11520.0);
	TestEqual(TEXT("no floor found: as saved"), FeetOfDead(Feet, TOptional<double>()), Feet);
	TestEqual(TEXT("a little into the floor: onto it"), FeetOfDead(Feet, TOptional<double>(Feet + 3.0)), Feet + 3.0);
	TestEqual(TEXT("a seat over the feet isn't the floor"), FeetOfDead(Feet, TOptional<double>(Feet + 45.0)), Feet);
	return true;
}

#endif
