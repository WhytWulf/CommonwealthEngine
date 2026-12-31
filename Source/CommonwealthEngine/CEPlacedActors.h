// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormDatabase.h"
#include "CEData/RenderRecords.h"

/**
 * Which placed actors have a character, apart from the actors themselves. Someone walking about outside belongs where
 * they are, not where their record puts them: a companion's home cell unloads long before the player's side of the map.
 */
namespace CEPlacedActors
{
	/** Where a character last stood on loaded ground outside (null World: indoors, or not known). */
	struct FStanding
	{
		FFormKey World;
		FVector3f Feet = FVector3f::ZeroVector;
		FVector3f Rotation = FVector3f::ZeroVector;
	};

	/** The exterior grid square under a game position. */
	inline FIntPoint GridOf(const FVector3f& Position)
	{
		return FIntPoint(FMath::FloorToInt32(Position.X / FFormDatabase::CellSize), FMath::FloorToInt32(Position.Y / FFormDatabase::CellSize));
	}

	/**
	 * Does a character stay though nothing loaded lists it? In the worldspace it was in, on loaded ground. (Interiors
	 * have coordinates of their own: someone left in one isn't outside for standing at the same numbers.)
	 */
	inline bool StaysOutside(const FFormKey& StoodIn, const FFormKey& WorldHere, bool bGroundLoaded)
	{
		return bGroundLoaded && !StoodIn.IsNull() && StoodIn == WorldHere;
	}

	/**
	 * Teleported since it last stood somewhere (a script's MoveTo after a fast travel, before the ground there is in),
	 * rather than walked there? Further than anyone gets between two looks (half a second), in game units. Up and down
	 * don't count: with its ground gone it falls.
	 */
	inline bool WasMoved(const FVector3f& Stood, const FVector3f& Now)
	{
		return FVector2f::DistSquared(FVector2f(Stood.X, Stood.Y), FVector2f(Now.X, Now.Y)) > FMath::Square(1000.f);
	}

	/**
	 * Has the place a character stands in gone from under it? Everyone can go through a door in one frame, and what's
	 * loaded next may list the character (it's their home, or where they're going): the body is still in the old place.
	 * StoodInterior: the interior it's known to be in (null: none), and whether that's loaded. Else StoodWorld: the
	 * worldspace it last stood in (null: not known), WorldHere: the one laid out where it is now (null: none).
	 * bLetGo: also let go of as only its ground unloads (GoesWithGround).
	 */
	inline bool IsStranded(const FFormKey& StoodInterior, bool bInteriorLoaded, const FFormKey& StoodWorld, const FFormKey& WorldHere, bool bGroundLoaded, bool bLetGo)
	{
		if (!StoodInterior.IsNull()) return !bInteriorLoaded;
		if (StoodWorld.IsNull()) return false;
		return WorldHere != StoodWorld || (bLetGo && !bGroundLoaded);
	}

	/**
	 * Is a character let go of as the ground under it unloads, though its home is loaded and lists it? Everyone but the
	 * living in flight: anyone else can only fall and be put back, and the body kept them from being at home. In flight
	 * too if they follow a player, or did until dismissed (bFollows; known only until a load, so it can't decide the rest).
	 */
	inline bool GoesWithGround(bool bFlying, bool bDead, bool bFollows)
	{
		return bDead || bFollows || !bFlying;
	}

	/** Is an actor's space there to be in: its interior's cell loaded, or its worldspace laid out? Not known: as if it is. */
	inline bool IsSpaceLoaded(const FFormKey& Cell, const FFormKey& World, const TSet<FFormKey>& LoadedCells, TConstArrayView<FFormKey> Worlds)
	{
		return Cell.IsNull() || (World.IsNull() ? LoadedCells.Contains(Cell) : Worlds.Contains(World));
	}

	/** What becomes of someone falling who hasn't stood on anything since they were put where they are. */
	enum class EFall : uint8
	{
		/** On with it. */
		Fall,
		/** Back to where they were put: there's ground there now. */
		Return,
		/** Back there, and held until there is. */
		Hold,
		/** On with it, for good: no ground is coming. */
		GiveUp
	};

	/** How far below where they were put a fall is looked into (cm). */
	inline constexpr double LongFall = 500.0;

	/**
	 * Dropped: how far below where they were put (cm; how far to the side doesn't matter, falls drift). A real drop,
	 * however long, has ground below. bPlaceLoaded: what's to be loaded round that place is. Returns: times put back
	 * since they last stood; ground that never stops them isn't tried for ever.
	 */
	inline EFall FallenFrom(double Dropped, bool bGroundBelow, bool bPlaceLoaded, bool bGroundAtPlace, int32 Returns)
	{
		if (Dropped < LongFall || bGroundBelow) return EFall::Fall;
		if (Returns >= 5) return EFall::GiveUp;
		return bPlaceLoaded && bGroundAtPlace ? EFall::Return : EFall::Hold;
	}

	/**
	 * Does someone off their feet still go back to the floor they last stood on, should they fall through? From a seat
	 * or a scene beside it (Distance, cm), whose clips can end a little under that floor; not after a swim or a flight.
	 */
	inline bool KeepsLastFloor(bool bSeatedOrInScene, double Distance) { return bSeatedOrInScene && Distance < 1000.0; }

	/** Stood long enough (seconds) that the times put back start again from none? A floor that doesn't hold can catch them for a moment. */
	inline bool HasSettled(double StoodFor) { return StoodFor >= 2.0; }

	/**
	 * Held where they were put: until it has loaded and there's ground under them. LoadedFor: seconds since it was
	 * loaded with none (an interior, a cell that failed, a hole): not waited for long.
	 */
	inline EFall WhileHeld(bool bPlaceLoaded, bool bGroundAtPlace, double LoadedFor)
	{
		if (!bPlaceLoaded) return EFall::Hold;
		return bGroundAtPlace ? EFall::Fall : LoadedFor < 10.0 ? EFall::Hold : EFall::GiveUp;
	}

	/**
	 * The feet to remember and save: where they are, but for someone below where they were put who hasn't stood since
	 * (bStood) that place. Fallen through missing ground they'd be out of reach, and so would what's on their bodies.
	 */
	inline FVector FeetToKeep(bool bStood, const FVector& Placed, const FVector& Now)
	{
		return !bStood && Now.Z < Placed.Z - 10.0 ? Placed : Now;
	}

	/**
	 * How high the dead's feet go back: as saved, for nothing lets them down again and anything added would add up.
	 * Only out of a floor they'd be a little way into. (Further up it's a seat or a step, not their floor.)
	 */
	inline double FeetOfDead(double Saved, const TOptional<double>& Floor)
	{
		return Floor.IsSet() && *Floor > Saved && *Floor <= Saved + 5.0 ? *Floor : Saved;
	}

	/** The cell a character a script made is in, noted with where scripts had it then (it changes place only by them). */
	struct FMadeHere
	{
		FFormKey Cell;
		TOptional<FVector3f> Moved;
	};

	/** Where someone with no character now belongs. */
	enum class EPlace : uint8
	{
		/** Where their record puts them. */
		Home,
		/** Where they're remembered (a corpse; from a loaded save; let go of only for the limit). */
		Remembered,
		/** Where a script put them. */
		Scripted
	};

	/** The same placement by a script (or none, both times)? */
	inline bool IsSamePlace(const TOptional<FVector3f>& A, const TOptional<FVector3f>& B)
	{
		return A.IsSet() == B.IsSet() && (!A.IsSet() || A->Equals(*B, 1.f));
	}

	/**
	 * bKept: remembered with a place to keep. MovedWas and Moved: where scripts had them as that was remembered, and
	 * have them now (a script that moved them since has the last word).
	 */
	inline EPlace PlaceOf(bool bKept, const TOptional<FVector3f>& MovedWas, const TOptional<FVector3f>& Moved)
	{
		if (bKept && IsSamePlace(MovedWas, Moved)) return EPlace::Remembered;
		return Moved.IsSet() ? EPlace::Scripted : EPlace::Home;
	}

	/** Where they get a character this time. */
	enum class EShown : uint8 { Nowhere, AtHome, There };

	/**
	 * One place each: at home only if that's where they belong, else there once its ground is loaded, whether or not
	 * home is. (Waiting for the other place when nothing but home listed them, they were at neither.)
	 */
	inline EShown Show(EPlace Place, bool bHomeLoaded, bool bThereLoaded)
	{
		if (Place == EPlace::Home) return bHomeLoaded ? EShown::AtHome : EShown::Nowhere;
		return bThereLoaded ? EShown::There : EShown::Nowhere;
	}

	/** Does someone whose character goes keep their place? Corpses, and those only over the limit; the living go home. */
	inline bool KeepsPlace(bool bDead, bool bOverLimit)
	{
		return bDead || bOverLimit;
	}

	/**
	 * Does a loaded save's character keep the place saved with it? Saves don't say who had a character then, but those
	 * who did were near a player. A companion further off is where a script has them, if one does.
	 */
	inline bool KeepsSavedPlace(bool bDead, bool bNearPlayer, bool bTeammate, bool bMoved)
	{
		return bDead || bNearPlayer || (bTeammate && !bMoved);
	}

	/** Is one grid square within Reach of another, each way (as cells load)? */
	inline bool IsWithin(const FIntPoint& A, const FIntPoint& B, int32 Reach)
	{
		return FMath::Abs(A.X - B.X) <= Reach && FMath::Abs(A.Y - B.Y) <= Reach;
	}

	/**
	 * Is a loaded save's character near one of its players? Only in the place that was saved: interiors and worldspaces
	 * share the same numbers. All of an interior is loaded at once.
	 */
	inline bool IsNearSaved(bool bSamePlace, bool bOutside, TConstArrayView<FIntPoint> Players, const FIntPoint& Square, int32 Reach)
	{
		if (!bSamePlace || !bOutside) return bSamePlace;
		for (const FIntPoint& Player : Players) if (IsWithin(Player, Square, Reach)) return true;
		return false;
	}

	/** Does an actor's own cell still list it? Not once it's noted in another (Noted: null if in none). */
	inline bool IsListedBy(const FFormKey& Cell, const FFormKey& Noted)
	{
		return Noted.IsNull() || Noted == Cell;
	}

	/**
	 * The interior or worldspace (or a cell of it) a scripted placement is in: the cell it's noted in, else the
	 * worldspace the character is out in (null: it's indoors), else its record's cell.
	 */
	inline FFormKey SpaceOf(const FFormKey& Noted, const FFormKey& WorldNow, const FFormKey& HomeCell)
	{
		return !Noted.IsNull() ? Noted : !WorldNow.IsNull() ? WorldNow : HomeCell;
	}

	/** A companion's scripted placements while they follow the player. */
	struct FFollowing
	{
		/** Before was seen (not when they had joined in a loaded save). */
		bool bKnown = false;
		/** As they joined, and the cell that's in (indoors or out; null: none there). */
		TOptional<FPlacement> Before;
		FFormKey BeforeCell;
		/** When last looked at. */
		TOptional<FVector3f> Last;
	};

	/** A player outside: the square they're in, and how many each way load round them. */
	struct FViewer
	{
		FIntPoint Square = FIntPoint::ZeroValue;
		int32 Reach = 0;
	};

	/**
	 * Does someone living, with no character but a place to keep, go on waiting for the ground there (at Square)? While
	 * it's loaded or going to be. Else home: nothing would clear it, and they'd be at neither. (Ground a square past
	 * what loads round a player stays in as they walk off, so it can be there at a save and never after the load.)
	 * bArrived: the players are where they're going, not still being loaded in. Viewers: those in that worldspace.
	 */
	inline bool KeepsWaiting(bool bArrived, bool bGroundLoaded, TConstArrayView<FViewer> Viewers, const FIntPoint& Square)
	{
		if (!bArrived || bGroundLoaded) return true;
		for (const FViewer& Viewer : Viewers) if (IsWithin(Viewer.Square, Square, Viewer.Reach)) return true;
		return false;
	}

	/** What becomes of a companion's scripted placement once dismissed. */
	enum class EDismissed : uint8 { Leave, Before, Home, Stay };

	/**
	 * Following the player moves a companion (a script after a fast travel; left behind): stale once dismissed. Back
	 * to what a script had chosen before they joined, wherever that is and wherever they're dismissed; else home; else
	 * (home is a holding cell nobody can enter, or there's none) they stay where they're dismissed. Not touched: a place
	 * they had all along, or one a script chose as it dismissed them.
	 */
	inline EDismissed AfterDismissal(const FFollowing& Was, const TOptional<FVector3f>& Now, bool bBeforeReachable, bool bHomeReachable)
	{
		const TOptional<FVector3f> Before = Was.Before.IsSet() ? TOptional<FVector3f>(Was.Before->Position) : TOptional<FVector3f>();
		if (!Now.IsSet() || !IsSamePlace(Was.Last, Now) || (Was.bKnown && IsSamePlace(Before, Now))) return EDismissed::Leave;
		if (Was.bKnown && Before.IsSet() && bBeforeReachable) return EDismissed::Before;
		return bHomeReachable ? EDismissed::Home : EDismissed::Stay;
	}

	/** Dismissed and still walking about: where it goes once out of sight (noted already), and the cell it was in. */
	struct FReturning
	{
		FVector3f To = FVector3f::ZeroVector;
		FFormKey ToCell;
		FFormKey StoodIn;
	};

	/**
	 * Order for the limit, nearest first, from the squared distance. Those with a character count as a tenth nearer, so
	 * two at the edge of it don't take turns.
	 */
	inline double Rank(double DistanceSquared, bool bHasCharacter)
	{
		return bHasCharacter ? DistanceSquared * 0.81 : DistanceSquared;
	}
}
