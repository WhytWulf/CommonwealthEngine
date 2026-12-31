// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/CharacterMovementComponent.h"

/**
 * The rules of being in water, apart from the actors: who swims, how deep a body floats, where it counts as swimming,
 * and how the surface holds it. Everything here depends only on what it's given: a body's place, its movement mode and
 * the surface over it, all found afresh at the start of each move (ACECharacter::UpdateWaterForMove), so a client's
 * prediction, its replays and the host work from the same things.
 */
namespace CESwim
{
	/** RACE DATA flag "Swims" (dogs, people, mirelurks). Races without it walk the bed (super mutants, deathclaws, brahmin). */
	constexpr uint32 RaceSwims = 0x40;

	/** Swimming starts with this much of the body under (wading below that)... */
	constexpr float EnterImmersion = 0.62f;
	/** ...and ends, carried up a bank or onto a ledge, with this much. Nobody floats this high: something holds them up. */
	constexpr float LeaveImmersion = 0.5f;

	/** How much of a person is under, floating: the eyes about 30 cm above the water. */
	constexpr float PersonFloat = 0.769f;
	/** Of a creature: a dog's swim clips carry its head at 85% of its box and its back at 60%; the water lies between. */
	constexpr float CreatureFloat = 0.70f;

	/** The highest ledge above the water a swimmer climbs onto (cm): a bank's edge, a low dock. */
	constexpr double MaxClimbAboveWater = 60.0;
	/** How far clear of a ledge's top the climb takes the feet (cm). */
	constexpr double ClimbClearance = 25.0;

	/**
	 * Kept up by water (swims at its surface) or not (walks along the bed)? Players always are; others as their race's
	 * record says, and flyers, which the water never held down.
	 */
	bool StaysUp(uint32 RaceFlags, bool bFlies, bool bPlayer);
	/** How much of a body floats under the surface. */
	float FloatImmersion(uint32 RaceFlags, bool bPersonSized);
	/** 0 (dry) .. 1 (fully under). */
	float Immersion(double Surface, double Feet, double Height);
	/** In deep enough to swim, given whether it was a moment ago. */
	bool IsDeepEnough(bool bWasSwimming, float Depth);
	/**
	 * Does the water have it at the start of a move? By its movement mode (which a correction restores), never by
	 * whether it was in the water volume (which one doesn't). Going up through the air it doesn't: a climb or a jump
	 * out of the water isn't swimming again until it falls back.
	 */
	bool IsHeld(bool bStaysUp, bool bSwimming, bool bRisingInAir, float Depth);
	/**
	 * The mode a move starts in. A blow, getting up or a correction can leave a swimmer walking or falling in deep water,
	 * where it sank: swimming again. What stands still or flies is left as it is.
	 */
	EMovementMode ModeFor(bool bHeld, EMovementMode Now);
	/** Where the feet are, floating. */
	double FloatingFeet(double Surface, double Height, float Fraction);
	/** An upward speed held to what reaches the floating height and no further in this step; down is left alone. */
	double LimitRise(double SpeedUp, double Feet, double Floating, double DeltaSeconds);
	/** The speed up that brings a body nobody steers to its floating height, gently. */
	double SettleSpeed(double Feet, double Floating);
	/** May the feet climb from where they are onto a ledge at this height? Lower ones are stepped onto. */
	bool CanClimbTo(double Ledge, double Feet, double Surface, double StepHeight);
	/** The speed up that lifts the feet by Rise and a little over, against Gravity (cm/s2, positive). */
	double ClimbSpeed(double Rise, double Gravity);
	/** How far ahead of the body a wall may be for a climb onto it (cm). Whoever steers asks for it from a little nearer
	 *  than it's allowed from: client and host stand a little apart. */
	constexpr double ClimbReach = 15.0, ClimbAskReach = 10.0;
	/** How squarely it's pushed at: the cosine between the push and the way into the wall (within 50 degrees; to ask, 45).
	 *  Swimming along a pier and leaning on it isn't. */
	constexpr double ClimbFacing = 0.64, ClimbAskFacing = 0.70;
	/** Push and Into: level, unit length. */
	bool IsPushedAt(const FVector& Push, const FVector& Into, bool bAsking);
	/** Is a ledge out of the water, or no further under it than a body wades there (to ask, ClimbAskShallower less)?
	 *  Deeper, it would only swim again. */
	bool IsShallowLedge(double Ledge, double Surface, double Height, bool bAsking);
	constexpr double ClimbAskShallower = 5.0;

	/**
	 * A climb under way: straight up beside the ledge, then across onto it. The speed is set afresh at the start of each
	 * move: one push at the start was used up by whatever the body grazed on the way (a dock's uneven boards), and it
	 * fell back. Part of a player's saved moves, so a replay goes on from where the climb was.
	 */
	struct FClimb
	{
		bool bOn = false;
		/** Over the ledge: going across. */
		bool bOver = false;
		/** Level, toward the ledge. */
		FVector Into = FVector::ZeroVector;
		/** The ledge's height, and how far along Into the climb ends. */
		double Ledge = 0.0, To = 0.0;
		/** Seconds until it's given up (something in the way). */
		float Left = 0.f;

		/** The velocity for a move starting with the feet here; false: the climb is over, Velocity left alone. */
		bool Step(const FVector& Feet, double Gravity, float DeltaSeconds, FVector& Velocity);
	};
	constexpr float ClimbSeconds = 1.5f;
	/** How far over the ledge the feet are before it goes across, and how fast it does (cm, cm/s). */
	constexpr double ClimbOver = 8.0, ClimbAcross = 200.0;

	/** The part of the eye's move up or down in a frame that's a jump, not its body's speed (stepping up a bank, the swim
	 *  pose let go): hidden, and eased in. Little ones and teleports aren't. */
	double EyeJump(double Moved, double Expected);

	/** How far the first-person eye is kept over the water while floating (cm): the swim pose holds the head under it. */
	constexpr double EyeAboveWater = 25.0;
	/** How far that raises it: to there at the surface, no more from 10 to 40 cm of diving (the feet under where they float). */
	double EyeLift(double Surface, double Eye, double Feet, double Floating);
	/** The event that puts a graph in its swim state: people's movement graph has its own, creatures' the plain one. None: it can't swim. */
	FName StartEvent(TFunctionRef<bool(FName Event)> Knows);
	/** Do a graph's active states (FCEBehaviorRuntime::DescribeActive) show it swimming? */
	bool IsSwimState(const FString& ActiveStates);
}

/** What a player's moves tell the host besides Unreal's own (jump, crouch, acceleration): two spare bits of the flags byte. */
namespace CEMoveFlags
{
	constexpr uint8 Sprint = FSavedMove_Character::FLAG_Custom_0;
	/** This move starts with a climb out of the water (the host looks for the ledge itself). */
	constexpr uint8 Climb = FSavedMove_Character::FLAG_Custom_1;

	uint8 Pack(bool bSprint, bool bClimb);

	/**
	 * The host's own count of a remote player's action points, for sprinting only: spent by sprinting, restored
	 * otherwise. Never under what an honest machine counts by more than a little, so it may run down to -Slack(Max)
	 * before the host stops believing in the sprint.
	 */
	float SprintPoints(float Points, float Max, bool bSprinting, bool bInAir, float Drain, float Restore, float DeltaSeconds);
	/** (Refused, only once some have come back: not on and off from move to move.) */
	bool MaySprint(float Points, float Max, bool bRefused);
	inline float Slack(float Max) { return 0.25f * Max; }
}

/** A move as the owning client keeps it until the host has answered: with the sprint and the climb it was made with. */
class FCESavedMove : public FSavedMove_Character
{
public:
	using Super = FSavedMove_Character;
	bool bSprint = false;
	bool bClimb = false;
	/** The climb it started in the middle of, if any. */
	CESwim::FClimb Climb;
	virtual void Clear() override;
	virtual bool CanCombineWith(const FSavedMovePtr& NewMove, ACharacter* Character, float MaxDelta) const override;
	virtual void PrepMoveFor(ACharacter* Character) override;
	virtual void SetMoveFor(ACharacter* Character, float InDeltaTime, FVector const& NewAccel, class FNetworkPredictionData_Client_Character& ClientData) override;
	/** (Moves with different flags are never combined, and are sent again if lost: Unreal's rules for this byte.) */
	virtual uint8 GetCompressedFlags() const override;
};

class FCEPredictionData : public FNetworkPredictionData_Client_Character
{
public:
	explicit FCEPredictionData(const UCharacterMovementComponent& Movement) : FNetworkPredictionData_Client_Character(Movement) {}
	virtual FSavedMovePtr AllocateNewMove() override { return FSavedMovePtr(new FCESavedMove()); }
};
