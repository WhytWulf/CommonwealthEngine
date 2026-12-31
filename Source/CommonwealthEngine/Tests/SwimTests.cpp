// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "../CESwimming.h"
#include "../CECharacter.h"
#include "Misc/AutomationTest.h"
#include "PreviewScene.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwimWhoTest, "CommonwealthEngine.Gameplay.SwimWho",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwimWhoTest::RunTest(const FString&)
{
	using namespace CESwim;
	// The game's own race flags (RACE DATA).
	constexpr uint32 Dogmeat = 0x01608959, RaiderDog = 0x01808958, Human = 0x50A08943, Mirelurk = 0x52008148;
	constexpr uint32 SuperMutant = 0x10A08902, Deathclaw = 0x00128901, Brahmin = 0x00108908, PowerArmor = 0x52A08903, Bloatfly = 0x02108900;
	for (const uint32 Race : { Dogmeat, RaiderDog, Human, Mirelurk }) TestTrue(FString::Printf(TEXT("%08X swims"), Race), StaysUp(Race, false, false));
	for (const uint32 Race : { SuperMutant, Deathclaw, Brahmin, PowerArmor }) TestFalse(FString::Printf(TEXT("%08X walks the bed"), Race), StaysUp(Race, false, false));
	TestTrue(TEXT("a flyer isn't held under"), StaysUp(Bloatfly, true, false));
	TestTrue(TEXT("a player swims, whatever they wear"), StaysUp(PowerArmor, false, true));

	TestEqual(TEXT("a dog floats higher than a person"), FloatImmersion(Dogmeat, false), CreatureFloat);
	TestEqual(TEXT("a person"), FloatImmersion(Human, true), PersonFloat);

	// The graphs' events: a dog's knows only SwimStart, people's both.
	TestEqual(TEXT("a dog's graph"), StartEvent([](FName E) { return E == FName(TEXT("SwimStart")); }), FName(TEXT("SwimStart")));
	TestEqual(TEXT("a person's graph"), StartEvent([](FName) { return true; }), FName(TEXT("g_SwimStart_MT")));
	TestTrue(TEXT("no swim state"), StartEvent([](FName) { return false; }).IsNone());
	TestTrue(TEXT("a dog swimming"), IsSwimState(TEXT("DefaultRootMoveTypeBehavior/SwimState > SwimBehavior/SwimForward")));
	TestFalse(TEXT("a dog standing"), IsSwimState(TEXT("DefaultRootMoveTypeBehavior/CombatNonCombatState")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwimSurfaceTest, "CommonwealthEngine.Gameplay.SwimSurface",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwimSurfaceTest::RunTest(const FString&)
{
	using namespace CESwim;
	constexpr double Surface = 10357.0, Person = 182.0, Dog = 114.0;

	TestFalse(TEXT("waist deep is wading"), IsDeepEnough(false, 0.55f));
	TestTrue(TEXT("chest deep swims"), IsDeepEnough(false, 0.65f));
	TestTrue(TEXT("still swimming a little higher"), IsDeepEnough(true, 0.55f));
	TestFalse(TEXT("carried up a bank: walking"), IsDeepEnough(true, 0.45f));
	for (const float Float : { PersonFloat, CreatureFloat })
	{
		TestTrue(TEXT("floating is swimming, both ways"), IsDeepEnough(false, Float) && IsDeepEnough(true, Float));
	}
	TestEqual(TEXT("immersion at the floating height"), Immersion(Surface, FloatingFeet(Surface, Person, PersonFloat), Person), PersonFloat, 1e-4f);
	TestEqual(TEXT("dry"), Immersion(Surface, Surface + 10.0, Person), 0.f);
	TestEqual(TEXT("under"), Immersion(Surface, Surface - 500.0, Person), 1.f);

	// A dog's head (97 cm up in its swim clips) is out, its back (75) awash.
	const double DogWater = Surface - FloatingFeet(Surface, Dog, CreatureFloat);
	TestTrue(TEXT("a dog's head is out of the water"), DogWater < 90.0);
	TestTrue(TEXT("and its back about at it"), DogWater > 70.0);

	// Space held from 5 m down, at frame rates from 20 to 144: up to the floating height, never past it.
	const double Floating = FloatingFeet(Surface, Person, PersonFloat);
	for (const double Dt : { 1.0 / 20.0, 1.0 / 60.0, 1.0 / 144.0 })
	{
		double Feet = Floating - 500.0, Highest = Feet;
		for (int32 i = 0; i < int32(5.0 / Dt); ++i)
		{
			Feet += LimitRise(400.0, Feet, Floating, Dt) * Dt;
			Highest = FMath::Max(Highest, Feet);
		}
		TestTrue(TEXT("never above floating"), Highest <= Floating + 1e-3);
		TestEqual(TEXT("held at floating"), Feet, Floating, 1e-3);
	}
	TestEqual(TEXT("already too high: no rise"), LimitRise(400.0, Floating + 20.0, Floating, 0.02), 0.0);
	TestEqual(TEXT("diving isn't held"), LimitRise(-300.0, Floating, Floating, 0.02), -300.0);

	// Nobody steering: brought to the floating height from either side.
	for (const double From : { -25.0, 25.0 })
	{
		double Feet = Floating + From;
		for (int32 i = 0; i < 300; ++i) Feet += LimitRise(SettleSpeed(Feet, Floating), Feet, Floating, 1.0 / 60.0) / 60.0;
		TestEqual(TEXT("settles at floating"), Feet, Floating, 0.5);
	}

	// Out onto things.
	TestTrue(TEXT("a low dock"), CanClimbTo(Surface + 40.0, Floating, Surface, 45.0));
	TestTrue(TEXT("a rock just under the water"), CanClimbTo(Surface - 40.0, Floating, Surface, 45.0));
	TestFalse(TEXT("a pier overhead"), CanClimbTo(Surface + 150.0, Floating, Surface, 45.0));
	TestFalse(TEXT("a step is stepped onto"), CanClimbTo(Floating + 30.0, Floating, Surface, 45.0));
	TestTrue(TEXT("a low dock is dry"), IsShallowLedge(Surface + 40.0, Surface, Person, true));
	TestTrue(TEXT("a rock just under the water is stood on"), IsShallowLedge(Surface - 40.0, Surface, Person, true));
	TestTrue(TEXT("waist deep is stood in"), IsShallowLedge(Surface - 0.55 * Person, Surface, Person, true));
	// Held under a low dock, the feet are deep enough for a ledge that's no way out.
	const double Sunk = Surface - 175.0, DeepLedge = Surface - 125.0;
	TestTrue(TEXT("a deep ledge is within a climb"), CanClimbTo(DeepLedge, Sunk, Surface, 45.0));
	TestFalse(TEXT("but not shallow"), IsShallowLedge(DeepLedge, Surface, Person, false));
	TestFalse(TEXT("a dog's depth is its own"), IsShallowLedge(Surface - 0.55 * Person, Surface, Dog, false));
	const double Borderline = Surface - EnterImmersion * Person + 3.0;
	TestTrue(TEXT("a borderline ledge: allowed, but not asked for"), IsShallowLedge(Borderline, Surface, Person, false) && !IsShallowLedge(Borderline, Surface, Person, true));

	// Pushed at squarely enough, by the angle off it.
	auto PushedAt = [](double Degrees, bool bAsking) { return IsPushedAt(FVector(1.0, 0.0, 0.0).RotateAngleAxis(Degrees, FVector::UpVector), FVector(1.0, 0.0, 0.0), bAsking); };
	for (const double Side : { -1.0, 1.0 })
	{
		for (const double Off : { 0.0, 20.0, 40.0 }) TestTrue(FString::Printf(TEXT("%.0f degrees off: climbs"), Off), PushedAt(Side * Off, true) && PushedAt(Side * Off, false));
		for (const double Off : { 60.0, 72.0, 90.0, 180.0 }) TestFalse(FString::Printf(TEXT("%.0f degrees off: along it, or away"), Off), PushedAt(Side * Off, true) || PushedAt(Side * Off, false));
		TestTrue(TEXT("the host allows a little more than is asked for"), !PushedAt(Side * 48.0, true) && PushedAt(Side * 48.0, false));
	}
	const double Speed = ClimbSpeed(180.0, 980.0);
	TestEqual(TEXT("the climb clears the ledge"), Speed * Speed / (2.0 * 980.0), 180.0 + ClimbClearance, 0.1);

	// The whole climb, free and with every move on the way up losing most of its speed to what it grazes.
	for (const double Dt : { 1.0 / 20.0, 1.0 / 60.0, 1.0 / 144.0 }) for (const double Kept : { 1.0, 0.6 })
	{
		FClimb Climb;
		Climb.bOn = true;
		Climb.Into = FVector(1.0, 0.0, 0.0);
		Climb.Ledge = 165.0;
		Climb.To = 55.0;
		Climb.Left = ClimbSeconds;
		FVector At = FVector::ZeroVector, V = FVector::ZeroVector;
		double Lowest = 1000.0;
		while (Climb.Step(At, 980.0, float(Dt), V))
		{
			TestTrue(TEXT("across only once over the ledge"), Climb.bOver || V.X == 0.0);
			const FVector Before = V;
			V.Z -= 980.0 * Dt;
			At += 0.5 * (Before + V) * Dt * (Climb.bOver ? 1.0 : Kept);
			if (!Climb.bOver) V *= Kept;
			else Lowest = FMath::Min(Lowest, At.Z);
		}
		TestTrue(FString::Printf(TEXT("ends over the ledge (%.0f a second, %.1f kept)"), 1.0 / Dt, Kept), At.X >= 55.0 && Climb.Left > 0.f);
		TestTrue(TEXT("never under its edge on the way across (within a graze)"), Lowest > 163.0);
	}
	FClimb Stuck;
	Stuck.bOn = true;
	Stuck.Into = FVector(1.0, 0.0, 0.0);
	Stuck.Ledge = 165.0;
	Stuck.To = 55.0;
	Stuck.Left = ClimbSeconds;
	int32 Tries = 0;
	FVector StuckVelocity = FVector::ZeroVector;
	while (Tries < 1000 && Stuck.Step(FVector::ZeroVector, 980.0, 0.02f, StuckVelocity)) ++Tries;
	TestTrue(TEXT("something in the way: given up"), !Stuck.bOn && Tries < 100);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwimMoveTest, "CommonwealthEngine.Gameplay.SwimMoves",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwimMoveTest::RunTest(const FString&)
{
	using namespace CESwim;
	// In or out of the water, by where it is and its mode alone.
	TestTrue(TEXT("walked in deep"), IsHeld(true, false, false, 0.7f));
	TestTrue(TEXT("swimming, a little high"), IsHeld(true, true, false, 0.55f));
	TestFalse(TEXT("wading at the same depth"), IsHeld(true, false, false, 0.55f));
	TestFalse(TEXT("climbing out isn't swimming again"), IsHeld(true, false, true, 0.77f));
	TestTrue(TEXT("a climb that missed is"), IsHeld(true, false, false, 0.77f));
	TestFalse(TEXT("a super mutant never"), IsHeld(false, false, false, 1.f));

	// The mode a move starts in.
	for (const EMovementMode Knocked : { MOVE_Walking, MOVE_NavWalking, MOVE_Falling, MOVE_Swimming }) TestEqual(TEXT("held: swimming, whatever it was left in"), int32(ModeFor(true, Knocked)), int32(MOVE_Swimming));
	for (const EMovementMode Left : { MOVE_None, MOVE_Flying, MOVE_Custom }) TestEqual(TEXT("held: left alone"), int32(ModeFor(true, Left)), int32(Left));
	TestEqual(TEXT("out of the water: no longer swimming"), int32(ModeFor(false, MOVE_Swimming)), int32(MOVE_Falling));
	for (const EMovementMode Dry : { MOVE_Walking, MOVE_Falling, MOVE_None, MOVE_Flying }) TestEqual(TEXT("a bed-walker, a climb: as they were"), int32(ModeFor(false, Dry)), int32(Dry));

	// (The arithmetic only; the movement component itself: SwimModes, below.) Up a sloping creek, Space held, the surface found at the start of each move: replayed from a corrected place in the
	// middle, it ends where it did. (With one height for the whole replay it ended centimetres off, and was corrected again.)
	constexpr double Height = 182.0, Dt = 1.0 / 60.0, Along = 260.0 * Dt, Slope = 0.1;
	auto SurfaceAt = [](double X) { return 1000.0 + X * Slope; };
	auto Step = [&](double& X, double& Feet, double Surface)
	{
		Feet += LimitRise(200.0, Feet, FloatingFeet(Surface, Height, PersonFloat), Dt) * Dt;
		X += Along;
	};
	double X = 0.0, Feet = FloatingFeet(SurfaceAt(0.0), Height, PersonFloat), MidX = 0.0, MidFeet = 0.0;
	for (int32 i = 0; i < 24; ++i)
	{
		if (i == 12) { MidX = X; MidFeet = Feet; }
		Step(X, Feet, SurfaceAt(X));
	}
	double ReplayX = MidX, ReplayFeet = MidFeet, StaleX = MidX, StaleFeet = MidFeet;
	for (int32 i = 12; i < 24; ++i)
	{
		Step(ReplayX, ReplayFeet, SurfaceAt(ReplayX));
		Step(StaleX, StaleFeet, SurfaceAt(MidX));
	}
	TestEqual(TEXT("a replay ends where the moves did"), ReplayFeet, Feet, 1e-6);
	TestTrue(TEXT("one height for all of them wouldn't"), FMath::Abs(StaleFeet - Feet) > FMath::Sqrt(3.0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESavedMoveTest, "CommonwealthEngine.Gameplay.SavedMoves",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESavedMoveTest::RunTest(const FString&)
{
	// What a move tells the host.
	FCESavedMove Move;
	Move.Clear();
	TestEqual(TEXT("nothing asked for: no flags, nothing extra sent"), int32(Move.GetCompressedFlags()), 0);
	Move.bSprint = true;
	TestEqual(TEXT("sprinting"), int32(Move.GetCompressedFlags()), int32(CEMoveFlags::Sprint));
	Move.bClimb = true;
	Move.bPressedJump = true;
	Move.bWantsToCrouch = true;
	TestEqual(TEXT("beside Unreal's own"), int32(Move.GetCompressedFlags()),
		int32(CEMoveFlags::Sprint | CEMoveFlags::Climb | FSavedMove_Character::FLAG_JumpPressed | FSavedMove_Character::FLAG_WantsToCrouch));
	Move.Clear();
	TestFalse(TEXT("a reused move starts clean"), Move.bSprint || Move.bClimb);

	// Combined only when made alike.
	auto Make = [](bool bSprint, bool bClimb)
	{
		TSharedPtr<FCESavedMove> New = MakeShared<FCESavedMove>();
		New->Clear();
		New->DeltaTime = 0.01f;
		New->bSprint = bSprint;
		New->bClimb = bClimb;
		return New;
	};
	auto Combine = [](const TSharedPtr<FCESavedMove>& Old, const TSharedPtr<FCESavedMove>& New) { return Old->CanCombineWith(FSavedMovePtr(New), nullptr, 0.125f); };
	TestTrue(TEXT("two alike combine"), Combine(Make(false, false), Make(false, false)));
	TestTrue(TEXT("two sprinting combine"), Combine(Make(true, false), Make(true, false)));
	TestFalse(TEXT("not over the start of a sprint"), Combine(Make(false, false), Make(true, false)));
	TestFalse(TEXT("nor into a climb"), Combine(Make(false, false), Make(false, true)));
	const TSharedPtr<FCESavedMove> Climbing = Make(false, false);
	Climbing->Climb.bOn = true;
	TestFalse(TEXT("nor in the middle of one"), Combine(Make(false, false), Climbing) || Combine(Climbing, Make(false, false)));
	const FSavedMovePtr Acked = Make(false, false);
	TestTrue(TEXT("a lost climb is sent again"), Make(false, true)->IsImportantMove(Acked));
	TestTrue(TEXT("a lost sprint too"), Make(true, false)->IsImportantMove(Acked));

	// The host's count of a sprint: 60 points at 12 a second, and a little over.
	constexpr float Max = 60.f, Dt = 1.f / 60.f;
	float Points = Max;
	int32 Moves = 0;
	for (; Moves < 6000 && CEMoveFlags::MaySprint(Points, Max, false); ++Moves) Points = CEMoveFlags::SprintPoints(Points, Max, true, false, 12.f, 4.f, Dt);
	TestTrue(TEXT("an honest sprint is never cut short"), Moves * Dt >= 5.f);
	TestTrue(TEXT("an endless one is"), Moves * Dt < 7.f);
	Points = CEMoveFlags::SprintPoints(Points, Max, false, false, 12.f, 4.f, Dt);
	TestFalse(TEXT("refused, not again on the next move"), CEMoveFlags::MaySprint(Points, Max, true));
	Points = CEMoveFlags::SprintPoints(Points, Max, false, false, 12.f, 4.f, 2.f);
	TestTrue(TEXT("rested, it may again"), CEMoveFlags::MaySprint(Points, Max, true));
	TestEqual(TEXT("in the air it costs nothing here"), CEMoveFlags::SprintPoints(30.f, Max, true, true, 12.f, 4.f, 1.f), 30.f);
	TestEqual(TEXT("never over the most"), CEMoveFlags::SprintPoints(59.f, Max, false, false, 12.f, 4.f, 10.f), Max);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwimModesTest, "CommonwealthEngine.Gameplay.SwimModes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwimModesTest::RunTest(const FString&)
{
	// A real character and its movement component in an empty world (no game data, no cells: the water is told to it).
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetEditor(false).AllowAudioPlayback(false));
	ACECharacter* Body = Scene.GetWorld()->SpawnActor<ACECharacter>();
	if (!TestNotNull(TEXT("a character"), Body)) return false;
	UCECharacterMovement* Move = Cast<UCECharacterMovement>(Body->GetCharacterMovement());
	if (!TestNotNull(TEXT("its movement"), Move) || !TestNotNull(TEXT("moving it"), Move->UpdatedComponent.Get())) return false;

	const double Height = 2.0 * Body->GetSimpleCollisionHalfHeight(), Feet = Body->GetActorLocation().Z - 0.5 * Height;
	// One move's start, with the water this deep on the body.
	auto Start = [&](double Depth)
	{
		Move->WaterSurfaceZ = Depth > 0.0 ? TOptional<double>(Feet + Depth * Height) : TOptional<double>();
		Move->WaterImmersion = 0.f;
		Move->WaterImmersion = Move->ImmersionDepth();
		Body->HoldByWater();
	};
	auto Is = [&](const TCHAR* What, EMovementMode Mode, bool bInWater)
	{
		TestEqual(What, int32(Move->MovementMode.GetValue()), int32(Mode));
		TestTrue(FString::Printf(TEXT("%s: the water volume"), What), Move->IsInWater() == bInWater);
	};
	constexpr double Deep = 0.77;
	Move->Velocity = FVector::ZeroVector;
	Move->SetMovementMode(MOVE_Falling);
	Start(Deep);
	Is(TEXT("dropped in deep water"), MOVE_Swimming, true);

	// A blow's push, and a throw.
	Body->LaunchCharacter(FVector(250.0, 0.0, 0.0), true, false);
	TestTrue(TEXT("pushed"), Move->HandlePendingLaunch());
	Is(TEXT("a push along the water"), MOVE_Swimming, true);
	Body->LaunchCharacter(FVector(0.0, 0.0, 500.0), true, true);
	Move->HandlePendingLaunch();
	Is(TEXT("thrown up"), MOVE_Falling, true);

	// Knocked out of swimming while the water still has it.
	Move->SetMovementMode(MOVE_Falling);
	Move->Velocity = FVector(250.0, 0.0, 0.0);
	Start(Deep);
	Is(TEXT("staggered"), MOVE_Swimming, true);
	Move->SetMovementMode(MOVE_Walking);
	Start(Deep);
	Is(TEXT("up from a knockdown"), MOVE_Swimming, true);
	Move->SetMovementMode(MOVE_Flying);
	Start(Deep);
	Is(TEXT("flying"), MOVE_Flying, true);
	Move->SetMovementMode(MOVE_None);
	Start(Deep);
	Is(TEXT("held still"), MOVE_None, true);
	Move->SetMovementMode(MOVE_Swimming);

	// A climb: up through the air, and swimming again if it misses.
	Move->SetMovementMode(MOVE_Falling);
	Move->Velocity = FVector(150.0, 0.0, 600.0);
	Start(Deep);
	Is(TEXT("climbing"), MOVE_Falling, false);
	Move->Velocity.Z = -10.0;
	Start(Deep);
	Is(TEXT("a climb that missed"), MOVE_Swimming, true);

	// One under way that lost its speed to something is still a climb; a blow ends it.
	Move->SetMovementMode(MOVE_Falling);
	Move->Velocity = FVector::ZeroVector;
	Move->Climb.bOn = true;
	Start(Deep);
	Is(TEXT("a climb that grazed something"), MOVE_Falling, false);
	Body->LaunchCharacter(FVector(250.0, 0.0, 0.0), true, true);
	Move->HandlePendingLaunch();
	TestFalse(TEXT("hit while climbing"), Move->IsClimbing());

	// Corrections restore the mode, not the volume.
	Start(0.0);
	Is(TEXT("out of the water"), MOVE_Falling, false);
	Move->SetMovementMode(MOVE_Swimming);
	Start(0.55);
	Is(TEXT("corrected to swimming"), MOVE_Swimming, true);
	Start(0.45);
	Is(TEXT("carried up a bank"), MOVE_Falling, false);

	// The flags of a move, to the speeds it's made at, and back into a saved move.
	Move->UpdateFromCompressedFlags(CEMoveFlags::Sprint);
	const float Sprinting = Move->MaxSwimSpeed;
	TestTrue(TEXT("sprinting"), Body->IsSprintGait());
	FCEPredictionData Client(*Move);
	FCESavedMove Saved;
	Saved.Clear();
	Saved.SetMoveFor(Body, 0.01f, FVector(100.0, 0.0, 0.0), Client);
	TestEqual(TEXT("saved with the sprint"), int32(Saved.GetCompressedFlags()), int32(CEMoveFlags::Sprint));
	Move->UpdateFromCompressedFlags(0);
	TestFalse(TEXT("let go"), Body->IsSprintGait());
	TestTrue(TEXT("faster in the water with it"), Sprinting > Move->MaxSwimSpeed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCESwimEyeTest, "CommonwealthEngine.Gameplay.SwimEye",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCESwimEyeTest::RunTest(const FString&)
{
	using namespace CESwim;
	constexpr double Surface = 10357.0;
	const double Floating = FloatingFeet(Surface, 182.0, PersonFloat);
	const double Eye = Surface - 17.0; // (the swim pose's, at its lowest)
	auto Seen = [&](double Under) { return Eye - Under + EyeLift(Surface, Eye - Under, Floating - Under, Floating); };
	TestEqual(TEXT("floating: clear of the water"), Seen(0.0), Surface + EyeAboveWater, 1e-6);
	TestEqual(TEXT("bobbing a little: still"), Seen(8.0), Surface + EyeAboveWater, 1e-6);
	TestEqual(TEXT("dived: the head's own place"), Seen(60.0), Eye - 60.0, 1e-6);
	TestEqual(TEXT("an eye well over the water is left alone"), EyeLift(Surface, Surface + 40.0, Floating, Floating), 0.0);
	TestEqual(TEXT("moving with the body isn't a jump"), EyeJump(9.0, 8.0), 0.0);
	TestEqual(TEXT("a step up the bank is"), EyeJump(39.0, 0.0), 39.0, 1e-6);
	TestEqual(TEXT("a teleport isn't smoothed"), EyeJump(5000.0, 0.0), 0.0);
	double Last = Seen(0.0);
	for (double Under = 1.0; Under <= 60.0; Under += 1.0)
	{
		const double Now = Seen(Under);
		TestTrue(TEXT("only down as they dive, without a jump"), Now <= Last + 1e-6 && Last - Now < 6.0);
		Last = Now;
	}
	return true;
}

#endif
