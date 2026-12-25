// SPDX-License-Identifier: MIT
// NPCs fighting with their weapons: guns and flamers fired, melee weapons swung up close; people fight as squads (cover,
// covering fire while one advances, a flanker, falling back hurt). Creatures and robots keep to their weapon's range.
#include "CECharacter.h"
#include "CEWorld/CEDamage.h"
#include "CEGameState.h"
#include "CEFire.h"
#include "CEDestruction.h"
#include "CECombatSetup.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/IConsoleManager.h"
#include "CEData/ItemRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CENavigation.h"
#include "CEWorld/CEShotEffects.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEScriptSubsystem.h"

namespace
{
	TAutoConsoleVariable<bool> CVarTactics(TEXT("ce.Combat.Tactics"), true, TEXT("People with guns take cover, advance by turns under covering fire and flank; off: they stand and shoot."));
	TAutoConsoleVariable<float> CVarNpcAccuracy(TEXT("ce.Combat.NpcSpread"), 1.f, TEXT("Scales how widely NPCs' shots stray (1: as tuned; 0: they never miss)."));
	TAutoConsoleVariable<bool> CVarShowCover(TEXT("ce.Combat.LogTactics"), false, TEXT("Logs NPCs' tactics: cover found, advancing, flanking, covering fire."));

	bool CombatLog()
	{
		static const IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.Log"));
		return V && V->GetBool();
	}
	bool TacticsLog() { return CVarShowCover.GetValueOnGameThread() || CombatLog(); }

	TSharedPtr<const FCEGameData> TacticsGameData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	const TCHAR* StateName(uint8 S)
	{
		static const TCHAR* Names[] = { TEXT("engage"), TEXT("to cover"), TEXT("in cover"), TEXT("advance"), TEXT("flank"), TEXT("retreat") };
		return S < UE_ARRAY_COUNT(Names) ? Names[S] : TEXT("?");
	}

	/** Closest distance from P to the segment A..B. */
	double DistanceToSegment(const FVector& P, const FVector& A, const FVector& B)
	{
		return FMath::PointDistToSegment(P, A, B);
	}
}

bool ACECharacter::IsTactician() const
{
	if (!IsNpc() || !CVarTactics.GetValueOnGameThread()) return false;
	if (Tactics.Tactician >= 0) return Tactics.Tactician != 0;
	const TSharedPtr<const FCEGameData> Data = TacticsGameData(*this);
	if (!Data) return false;
	// (Feral ghouls are ActorTypeGhoul only and fight hand to hand; talking ghouls are ActorTypeNPC.)
	auto IsPeople = [](const FString& K) { return K == TEXT("ActorTypeNPC") || K == TEXT("ActorTypeSuperMutant") || K == TEXT("ActorTypeSynth"); };
	bool bPeople = ActorKeywords.ContainsByPredicate(IsPeople);
	// Most say so on their race (HumanRace: ActorTypeNPC).
	FRecordData Race;
	FString Error;
	if (!bPeople && Data->GetDatabase().Read(Appearance.Race.ToKey(), Race, Error))
	{
		const TConstArrayView<uint8> K = Race.Get(CEData::MakeTag("KWDA"));
		for (int32 o = 0; o + 4 <= K.Num() && !bPeople; o += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, K.GetData() + o, 4);
			FRecordData Keyword;
			if (Data->GetDatabase().Read(Race.ResolveFormId(Id), Keyword, Error)) bPeople = IsPeople(Keyword.GetString(CEData::MakeTag("EDID")));
		}
	}
	Tactics.Tactician = bPeople ? 1 : 0;
	return bPeople;
}

void ACECharacter::KnowWeapons()
{
	// (Scripts fitting a mod to one of its weapons, a legendary's, counts as a change.)
	const UCEScriptSubsystem* ModScripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const uint32 Revision = uint32(InventoryRevision) * 2654435761u + (ModScripts ? ModScripts->GetItemModsRevision() : 0);
	if (Tactics.WeaponsRevision == Revision) return;
	Tactics.WeaponsRevision = Revision;
	Tactics.bHasRanged = Tactics.bHasMelee = Tactics.bHasThrown = false;
	const TSharedPtr<const FCEGameData> Data = TacticsGameData(*this);
	if (!Data) { Tactics.WeaponsRevision = MAX_uint32; return; }
	float BestRanged = -1.f, BestMelee = -1.f;
	for (const FCEInventoryItem& Item : Inventory)
	{
		CEWorld::FCEWeaponUse Use;
		if (!CEWorld::DescribeWeaponUse(*Data, Item.Item.ToKey(), Use, ItemModsOf(Item.Item.ToKey()))) continue;
		const EWeaponAnimation A = Use.Info.Animation;
		if (A == EWeaponAnimation::Mine) continue;
		if (Use.bThrown)
		{
			// Something that goes off (its projectile's explosion): the hardest-hitting one.
			if (Use.Explosion.IsNull()) continue;
			if (!Tactics.bHasThrown || Use.Damage > Tactics.Thrown.Damage) { Tactics.Thrown = Use; Tactics.bHasThrown = true; }
			continue;
		}
		if (Use.bRanged)
		{
			// Nothing to fight with: no damage and nothing set off (PreWar Binoculars, carried by raiders and gunners).
			if (Use.Damage <= 0.f && Use.Explosion.IsNull()) continue;
			// Rounds a second times damage: a minigun over a pipe pistol, a flamer over nothing.
			const float Score = Use.Damage / float(FMath::Max(Use.ShotInterval, 0.05)) + (Use.bFlame ? 0.f : 1.f);
			if (Score > BestRanged) { BestRanged = Score; Tactics.Ranged = Use; Tactics.bHasRanged = true; }
		}
		else if (Use.Damage > BestMelee)
		{
			BestMelee = Use.Damage;
			Tactics.Melee = Use;
			Tactics.bHasMelee = true;
		}
	}
	if (TacticsLog() && (Tactics.bHasRanged || Tactics.bHasMelee))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: weapons (%s): ranged %s (%s, %.0f cm, every %.2f s, %d rounds), melee %s"), *GetScriptReference().ToString(),
			IsTactician() ? TEXT("fights as people do") : TEXT("keeps to its range"),
			Tactics.bHasRanged ? *Tactics.Ranged.Info.EditorId : TEXT("-"), Tactics.Ranged.bFlame ? TEXT("flame") : Tactics.Ranged.bFlies ? TEXT("flying rounds") : TEXT("rounds"), Tactics.Ranged.Range,
			Tactics.Ranged.ShotInterval, Tactics.Ranged.Capacity, Tactics.bHasMelee ? *Tactics.Melee.Info.EditorId : TEXT("-"));
		if (Tactics.bHasThrown) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: throws %s"), *GetScriptReference().ToString(), *Tactics.Thrown.Info.EditorId);
	}
}

void ACECharacter::Wield(const FFormKey& Weapon)
{
	if (!HasAuthority() || Weapon.IsNull() || EquippedWeapon.ToKey() == Weapon) return;
	EquippedWeapon = FCEFormRef(Weapon);
	bWeaponDrawn = true;
	bWeaponDirty = true;
	++InventoryRevision;
	Tactics.WeaponsRevision = InventoryRevision; // (the same weapons)
	Tactics.Magazine = -1;
	if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: wields %s"), *GetScriptReference().ToString(), *Weapon.ToString());
}

void ACECharacter::SetTacticsState(FCombatTactics::EState State, double Now)
{
	if (Tactics.State == State) return;
	if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %s -> %s"), *GetScriptReference().ToString(), StateName(uint8(Tactics.State)), StateName(uint8(State)));
	Tactics.State = State;
	Tactics.StateSince = Now;
	if (State != FCombatTactics::EState::InCover) Tactics.bPeeking = false;
}

void ACECharacter::CrouchForCover(bool bOn)
{
	if (Tactics.bCrouched == bOn) return;
	Tactics.bCrouched = bOn;
	SetSneaking(bOn);
}

void ACECharacter::NotifyShotPassed(ACECharacter* Shooter)
{
	if (!HasAuthority() || bDead || !Shooter || Shooter == this) return;
	const double Now = GetWorld()->GetTimeSeconds();
	Tactics.Suppression = FMath::Min(Tactics.Suppression + 0.35f, 3.f);
	Tactics.LastShotAtMe = Now;
	// Shot at by someone it'd fight, and not fighting yet: it is now.
	if (IsNpc() && !CombatTarget.IsValid() && CombatSetup && IsHostileTo(*Shooter)) StartCombatWith(Shooter);
}

void ACECharacter::SuppressAlong(ACECharacter* Shooter, const FVector& From, const FVector& To, const ACECharacter* Hit)
{
	if (!Shooter || !Shooter->HasAuthority()) return;
	const FBox Span = FBox(TArray<FVector>{ From, To }).ExpandBy(300.0);
	for (TActorIterator<ACECharacter> It(Shooter->GetWorld()); It; ++It)
	{
		ACECharacter* Other = *It;
		if (Other == Shooter || Other == Hit || Other->bDead || !Span.IsInside(Other->GetActorLocation())) continue;
		if (DistanceToSegment(Other->GetActorLocation(), From, To) < 250.0) Other->NotifyShotPassed(Shooter);
	}
}

void ACECharacter::MulticastShot_Implementation(FVector_NetQuantize From, FVector_NetQuantize To)
{
	UCEShotEffects::Shot(this, From, To);
	// Down a see-through scope: its fire sequence (a bolt action's drops out of the lens view while it's worked).
	if (bScopeAimed && IsLocallyControlled()) PlayScopeSequence(bDrawnBoltAction ? TEXT("scopeRechamber") : TEXT("scopeFire"));
}

void ACECharacter::MulticastProjectile_Implementation(FVector_NetQuantize From, FVector_NetQuantize Velocity, float Gravity, const FString& Model, float Seconds)
{
	UCEShotEffects::Projectile(this, this, From, Velocity, Gravity, Model, Seconds);
	if (bScopeAimed && IsLocallyControlled()) PlayScopeSequence(bDrawnBoltAction ? TEXT("scopeRechamber") : TEXT("scopeFire"));
}

void ACECharacter::TickFlights(float DeltaSeconds, double Now)
{
	if (!HasAuthority()) return;
	for (int32 i = Tactics.Flights.Num() - 1; i >= 0; --i)
	{
		FCombatTactics::FFlight& F = Tactics.Flights[i];
		const FVector Next = F.At + F.Velocity * DeltaSeconds;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CENpcProjectile), false, this);
		FCollisionObjectQueryParams Objects;
		Objects.AddObjectTypesToQuery(ECC_WorldStatic);
		Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
		Objects.AddObjectTypesToQuery(ECC_Pawn);
		FHitResult Hit;
		// A little round: whoever it brushes past is hit.
		const bool bHit = GetWorld()->SweepSingleByObjectType(Hit, F.At, Next, FQuat::Identity, Objects, FCollisionShape::MakeSphere(8.f), Params);
		if (!F.Explosion.IsNull() && (bHit || Now >= F.Until || (F.FuseAt > 0.0 && Now >= F.FuseAt)))
		{
			// A grenade or molotov: it goes off where it lands (a fused one lies there till then).
			if (bHit && F.FuseAt > Now && Hit.ImpactNormal.Z > 0.5)
			{
				F.At = FVector(Hit.ImpactPoint) + FVector(0, 0, 5);
				F.Velocity = FVector::ZeroVector;
				F.Gravity = 0.0;
				F.Until = F.FuseAt;
				continue;
			}
			const FVector Where = bHit ? FVector(Hit.ImpactPoint) + FVector(Hit.ImpactNormal) * 10.0 : F.At;
			// Struck square on: the round's own damage first (an explosive round's bullet; a missile's is little), then
			// the blast.
			if (ACECharacter* Struck = bHit ? Cast<ACECharacter>(Hit.GetActor()) : nullptr; Struck && !Struck->bDead && F.Damage > 0.f)
			{
				FCEHit Direct;
				Direct.Damage = F.Typed;
				if (Direct.Damage.IsEmpty()) Direct.Damage.Emplace(FFormKey(), F.Damage);
				Direct.Weapon = F.Weapon;
				Direct.bHasLine = true;
				Direct.LineFrom = F.At - F.Velocity.GetSafeNormal() * 300.0;
				Direct.LineTo = FVector(Hit.ImpactPoint) + F.Velocity.GetSafeNormal() * 60.0;
				Struck->TakeHit(Direct, this);
			}
			if (UCEFireSystem* Fire = UCEFireSystem::Get(this)) Fire->Explode(Where, F.Explosion, this, F.Weapon);
			if (CombatLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: its %s goes off"), *GetScriptReference().ToString(), *F.Weapon.ToString());
			Tactics.Flights.RemoveAtSwap(i);
			continue;
		}
		if (bHit || Now >= F.Until)
		{
			ACECharacter* Victim = bHit ? Cast<ACECharacter>(Hit.GetActor()) : nullptr;
			if (Victim && !Victim->bDead)
			{
				FCEHit Landed;
				Landed.Damage = F.Typed;
				if (Landed.Damage.IsEmpty()) Landed.Damage.Emplace(FFormKey(), FMath::Max(1.f, F.Damage));
				Landed.Weapon = F.Weapon;
				Landed.bHasLine = bHit;
				Landed.LineFrom = F.At - F.Velocity.GetSafeNormal() * 300.0;
				Landed.LineTo = FVector(Hit.ImpactPoint) + F.Velocity.GetSafeNormal() * 60.0;
				Victim->TakeHit(Landed, this);
			}
			else if (bHit) if (UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this)) Breaking->DamageAt(Hit, FMath::Max(1.f, F.Damage), this);
			SuppressAlong(this, F.At - F.Velocity.GetSafeNormal() * 300.0, bHit ? FVector(Hit.ImpactPoint) : Next, Victim);
			if (CombatLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: its round lands on %s"), *GetScriptReference().ToString(),
				Victim ? *Victim->GetScriptReference().ToString() : bHit ? *GetNameSafe(Hit.GetActor()) : TEXT("nothing (spent)"));
			Tactics.Flights.RemoveAtSwap(i);
			continue;
		}
		F.At = Next;
		F.Velocity.Z -= F.Gravity * DeltaSeconds;
	}
}

void ACECharacter::MulticastFlame_Implementation(FVector_NetQuantize From, FVector_NetQuantizeNormal Dir)
{
	UCEShotEffects::Flame(this, this, From, Dir, 0.3f);
}

void ACECharacter::GatherSquad(const ACECharacter* Target, TArray<ACECharacter*>& Out) const
{
	Out.Reset();
	if (!Target) return;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Other = *It;
		if (Other == this || Other->bDead || !Other->IsNpc() || Other->CombatTarget.Get() != Target) continue;
		if (FVector::DistSquared(Other->GetActorLocation(), GetActorLocation()) > FMath::Square(4000.0)) continue;
		if (!Other->Tactics.bHasRanged || !Other->IsTactician()) continue;
		if (IsHostileTo(*Other)) continue;
		Out.Add(Other);
	}
}

bool ACECharacter::CoverHides(const ACECharacter& Target, const FVector& Feet) const
{
	const FVector Eyes = Target.GetActorLocation() + FVector(0.0, 0.0, Target.GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.7);
	const FVector Chest = Feet + FVector(0.0, 0.0, 75.0);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CECoverHides), false, &Target);
	Params.AddIgnoredActor(this);
	FHitResult Hit;
	if (!GetWorld()->LineTraceSingleByObjectType(Hit, Eyes, Chest, FCollisionObjectQueryParams(ECC_WorldStatic), Params)) return false;
	// Something close in front of it, not a ridge by the foe; and (Commonwealth Ballistics) not what their rounds go through.
	return FVector::Dist(Hit.ImpactPoint, Chest) < 260.0 && CoverStopsRounds(Target, Hit, (Chest - Eyes).GetSafeNormal());
}

bool ACECharacter::FindCoverSpot(const ACECharacter& Target, const FCoverQuery& Q, FVector& OutFeet)
{
	const double HalfHeight = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const FVector MyFeet = GetActorLocation() - FVector(0.0, 0.0, HalfHeight);
	const FVector Them = Target.GetActorLocation();
	const FVector TheirChest = Them + FVector(0.0, 0.0, Target.GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.3);
	TArray<const FCENavGraph*> Navs;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (const FCENavGraph* Nav = It->GetNavigation(); Nav && Nav->NumTriangles()) Navs.Add(Nav);
	}
	// Spots others hold or head for.
	TArray<FVector> Taken;
	if (!Tactics.UnsafeCover.IsZero()) Taken.Add(Tactics.UnsafeCover);
	Tactics.BadCover.RemoveAll([this](const TPair<FVector, double>& B) { return B.Value < GetWorld()->GetTimeSeconds(); });
	for (const TPair<FVector, double>& B : Tactics.BadCover) Taken.Add(B.Key);
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		const ACECharacter* Other = *It;
		if (Other == this || Other->bDead) continue;
		Taken.Add(Other->GetActorLocation() - FVector(0.0, 0.0, Other->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()));
		if (Other->Tactics.State == FCombatTactics::EState::InCover || Other->Tactics.State == FCombatTactics::EState::ToCover
			|| Other->Tactics.State == FCombatTactics::EState::Advance || Other->Tactics.State == FCombatTactics::EState::Flank)
		{
			Taken.Add(Other->Tactics.Cover);
		}
	}
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CECoverPeek), false, this);
	Params.AddIgnoredActor(&Target);
	const FCollisionObjectQueryParams Walls(ECC_WorldStatic);
	struct FCandidate { FVector Feet; double Score; };
	TArray<FCandidate> Found;
	int32 Tried = 0, OffNav = 0, OutOfRange = 0, IsTaken = 0, Open = 0, NoShot = 0, WrongSide = 0;
	const uint32 Seed = GetUniqueID() * 2654435761u + uint32(GetWorld()->GetTimeSeconds() * 7.0);
	const FVector Side = FVector::CrossProduct((Them - MyFeet).GetSafeNormal2D(), FVector::UpVector);
	for (int32 Ring = 1; Ring <= 4; ++Ring)
	{
		const double R = Q.Radius * Ring / 4.0;
		const int32 Count = 4 + Ring * 2;
		for (int32 k = 0; k < Count; ++k)
		{
			const double Angle = (k + ((Seed >> (Ring * 3)) % 97) / 97.0) * UE_TWO_PI / Count;
			FVector P = Q.Centre + FVector(FMath::Cos(Angle) * R, FMath::Sin(Angle) * R, 0.0);
			++Tried;
			// On the navmesh, where there is one.
			bool bOnNav = Navs.IsEmpty();
			for (const FCENavGraph* Nav : Navs)
			{
				FVector Snapped;
				if (Nav->NearestPoint(P, 250.0, Snapped)) { P = Snapped; bOnNav = true; break; }
			}
			if (!bOnNav || FMath::Abs(P.Z - MyFeet.Z) > 400.0) { ++OffNav; continue; }
			const double ToThem = FVector::Dist2D(P, Them);
			if (ToThem < Q.MinToTarget || ToThem > Q.MaxToTarget || (Q.CloserThan > 0.0 && ToThem > Q.CloserThan) || (Q.FartherThan > 0.0 && ToThem < Q.FartherThan))
			{
				++OutOfRange;
				continue;
			}
			bool bTaken = false;
			for (const FVector& T : Taken) bTaken |= FVector::DistSquared2D(T, P) < FMath::Square(140.0);
			if (bTaken) { ++IsTaken; continue; }
			if (!CoverHides(Target, P)) { ++Open; continue; }
			// Can shoot from it: standing up over it, or leaning out to a side.
			FHitResult Hit;
			bool bShoots = !GetWorld()->LineTraceSingleByObjectType(Hit, P + FVector(0.0, 0.0, 150.0), TheirChest, Walls, Params);
			for (const double Lean : { 75.0, -75.0 })
			{
				if (bShoots) break;
				bShoots = !GetWorld()->LineTraceSingleByObjectType(Hit, P + Side * Lean + FVector(0.0, 0.0, 140.0), TheirChest, Walls, Params);
			}
			if (!bShoots) { ++NoShot; continue; }
			double Score = FVector::Dist(MyFeet, P);
			if (!Q.FlankDir.IsZero())
			{
				// Flanking: well round to the side asked for.
				const double Along = FVector::DotProduct((P - Them).GetSafeNormal2D(), Q.FlankDir);
				if (Along < 0.35) { ++WrongSide; continue; }
				Score -= Along * 1500.0;
			}
			if (Q.CloserThan > 0.0) Score += ToThem * 0.6;
			if (Q.FartherThan > 0.0) Score -= ToThem * 0.4;
			Found.Add({ P, Score });
		}
	}
	Found.Sort([](const FCandidate& A, const FCandidate& B) { return A.Score < B.Score; });
	for (int32 i = 0; i < FMath::Min(3, Found.Num()); ++i)
	{
		TArray<FVector> Route;
		if (!PlanRoute(Found[i].Feet, Route)) continue;
		OutFeet = Found[i].Feet;
		if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: cover at %.0f cm (of %d spots), %.0f cm from the foe"), *GetScriptReference().ToString(),
			FVector::Dist(MyFeet, OutFeet), Found.Num(), FVector::Dist2D(OutFeet, Them));
		return true;
	}
	if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: no cover (%d spots: %d off the navmesh, %d out of range, %d taken, %d in the open, %d no shot, %d wrong side, %d unreachable; %d navmeshes)"),
		*GetScriptReference().ToString(), Tried, OffNav, OutOfRange, IsTaken, Open, NoShot, WrongSide, FMath::Min(3, Found.Num()), Navs.Num());
	return false;
}

bool ACECharacter::HeadFor(const FVector& Spot, double Now)
{
	Tactics.Path.Reset();
	Tactics.PathIndex = 0;
	Tactics.Detours = 0;
	if (!PlanRoute(Spot, Tactics.Path)) return false;
	Tactics.Cover = Spot;
	return true;
}

bool ACECharacter::StepAlong()
{
	const FVector MyFeet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
	while (Tactics.Path.IsValidIndex(Tactics.PathIndex) && FVector::Dist2D(MyFeet, Tactics.Path[Tactics.PathIndex]) < (Tactics.PathIndex == Tactics.Path.Num() - 1 ? 40.0 : 60.0))
	{
		++Tactics.PathIndex;
	}
	if (!Tactics.Path.IsValidIndex(Tactics.PathIndex)) return false;
	FVector Dir = Tactics.Path[Tactics.PathIndex] - MyFeet;
	Dir.Z = 0.0;
	AddMovementInput(Dir.GetSafeNormal(), 1.f);
	return true;
}

bool ACECharacter::IsStuckOnRoute(double Now)
{
	if (!Tactics.Path.IsValidIndex(Tactics.PathIndex)) return false;
	// Measured while it's on its way (a pause between, in cover or shooting, starts it over).
	const FVector Me = GetActorLocation();
	if (Now - Tactics.LastStuckCheck > 0.5 || FVector::Dist2D(Me, Tactics.ProgressAt3) > 30.0)
	{
		Tactics.ProgressAt3 = Me;
		Tactics.ProgressAt = Now;
	}
	Tactics.LastStuckCheck = Now;
	return Now - Tactics.ProgressAt > 1.5;
}

bool ACECharacter::DetourOnRoute(double Now)
{
	if (!Tactics.Path.IsValidIndex(Tactics.PathIndex) || Tactics.Detours >= 3) return false;
	double Angle = 0.0, Length = 0.0;
	FVector Step;
	if (!FindDetour(Tactics.Path[Tactics.PathIndex], Step, &Angle, &Length)) return false;
	Tactics.Path.Insert(Step, Tactics.PathIndex);
	Tactics.ProgressAt = Now;
	// (A chase keeps it rather than routing afresh into the same wall.)
	ChaseRepathAt = FMath::Max(ChaseRepathAt, Now + 3.0);
	++Tactics.Detours;
	if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: blocked on its way, steps round (%.0f deg, %.0f cm)"), *GetScriptReference().ToString(), Angle, Length);
	return true;
}

bool ACECharacter::FindDetour(const FVector& Next, FVector& OutStep, double* OutAngle, double* OutLength) const
{
	const UCapsuleComponent* Capsule = GetCapsuleComponent();
	const FVector Me = GetActorLocation();
	const FVector Ahead = (Next - Me).GetSafeNormal2D();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CECombatDetour), false, this);
	const FCollisionShape Shape = FCollisionShape::MakeCapsule(Capsule->GetScaledCapsuleRadius(), Capsule->GetScaledCapsuleHalfHeight() * 0.8f);
	// Side steps, the nearer to the way on first; from the step, the next point must be clear as well.
	for (const double Angle : { 50.0, -50.0, 80.0, -80.0, 115.0, -115.0 })
	{
		for (const double Length : { 130.0, 250.0, 450.0 })
		{
			const FVector Step = Me + Ahead.RotateAngleAxis(Angle, FVector::UpVector) * Length + FVector(0.0, 0.0, 20.0);
			FHitResult Hit;
			if (GetWorld()->SweepSingleByChannel(Hit, Me + FVector(0.0, 0.0, 20.0), Step, FQuat::Identity, ECC_Pawn, Shape, Params)) continue;
			const FVector NextUp = Next + FVector(0.0, 0.0, Capsule->GetScaledCapsuleHalfHeight() + 20.0);
			if (GetWorld()->SweepSingleByChannel(Hit, Step, NextUp, FQuat::Identity, ECC_Pawn, Shape, Params)) continue;
			// Ground under it (not a drop).
			if (!GetWorld()->LineTraceSingleByChannel(Hit, Step, Step - FVector(0.0, 0.0, Capsule->GetScaledCapsuleHalfHeight() + 150.0), ECC_Visibility, Params)) continue;
			OutStep = Hit.Location;
			if (OutAngle) *OutAngle = Angle;
			if (OutLength) *OutLength = Length;
			return true;
		}
	}
	return false;
}

void ACECharacter::FireWeapon(ACECharacter* Target, const CEWorld::FCEWeaponUse& Use, double Now, bool bCovering)
{
	const double HalfHeight = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const FVector Forward = GetActorForwardVector();
	const FVector Muzzle = GetActorLocation() + FVector(0.0, 0.0, HalfHeight * (IsSneaking() ? 0.35 : 0.5)) + Forward * (GetCapsuleComponent()->GetScaledCapsuleRadius() + 25.0);
	const double TheirHalf = Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	FVector Aim = bCovering ? Tactics.TargetSeenAt + FVector(0.0, 0.0, TheirHalf * 0.4) : Target->GetActorLocation() + FVector(0.0, 0.0, TheirHalf * 0.3);
	const double Distance = FVector::Dist(Muzzle, Aim);
	// Spread (degrees): the weapon, the distance, its own moving, its nerves, the foe crouched; covering fire is sprayed.
	double Spread = Use.bFlame ? 3.0 : Use.Info.IsAutomatic() ? 2.4 : 1.5;
	Spread *= 1.0 + Distance / 3000.0;
	if (GetVelocity().Size2D() > 60.0) Spread *= 1.8;
	Spread *= 1.0 + Tactics.Suppression * 0.5;
	if (Target->IsSneaking()) Spread *= 1.2;
	if (bCovering) Spread *= 2.5;
	if (!IsTactician()) Spread *= 1.25;
	Spread *= FMath::Max(0.f, CVarNpcAccuracy.GetValueOnGameThread());
	const FVector Dir = FMath::VRandCone((Aim - Muzzle).GetSafeNormal(), FMath::DegreesToRadians(Spread));
	const TSharedPtr<const FCEGameData> Data = TacticsGameData(*this);
	ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CENpcShot), false, this);
	FHitResult Hit;
	ACECharacter* Victim = nullptr;
	TArray<FCEShotThrough> Through;
	FVector End = Muzzle + Dir * Use.Range;
	if (Use.bFlame)
	{
		// The stream: as far as it reaches, or a wall; whoever is in it up to there (a wide sweep for people only: one
		// against the world too would stop on the ground in front of it).
		FHitResult Wall;
		if (GetWorld()->LineTraceSingleByChannel(Wall, Muzzle, End, ECC_WorldStatic, Params)) End = Wall.ImpactPoint;
		FCollisionObjectQueryParams Pawns;
		Pawns.AddObjectTypesToQuery(ECC_Pawn);
		TArray<FHitResult> InStream;
		GetWorld()->SweepMultiByObjectType(InStream, Muzzle, End, FQuat::Identity, Pawns, FCollisionShape::MakeSphere(45.f), Params);
		for (const FHitResult& H : InStream)
		{
			ACECharacter* C = Cast<ACECharacter>(H.GetActor());
			if (!C || C == this || C->bDead) continue;
			if (!Victim || C == Target) { Victim = C; Hit = H; }
		}
		if (!Victim) Hit = Wall;
		// Where it splashes: dry brush, oil, gas there catch.
		if (UCEFireSystem* Fire = UCEFireSystem::Get(this))
		{
			Fire->IgniteNear(End, 120.f, this);
			// Now and then the splash keeps burning a moment on the ground.
			if (Wall.bBlockingHit && Wall.ImpactNormal.Z > 0.6 && FMath::FRand() < 0.04f) Fire->StartFire(Wall.ImpactPoint, 90.f, 4.f, 6.f, this, 3);
		}
		if (Now - Tactics.LastFlameFx > 0.12)
		{
			Tactics.LastFlameFx = Now;
			MulticastFlame(Muzzle, Dir);
		}
		if (State && Now - Tactics.LastFlameSound > 0.6)
		{
			Tactics.LastFlameSound = Now;
			const FFormKey Sound = !Use.Info.AttackLoopSound.IsNull() ? Use.Info.AttackLoopSound : Use.Info.AttackSound;
			if (!Sound.IsNull()) State->PlaySoundForAll(Sound, nullptr, this);
		}
	}
	else if (Use.bFlies)
	{
		// A round that flies (a maggot, a missile): led for where they'll be, lifted for its fall; it lands later.
		const double Time = Distance / Use.Speed;
		const FVector Led = (bCovering ? Aim : Aim + Target->GetVelocity() * Time) + FVector(0.0, 0.0, 0.5 * Use.Gravity * Time * Time);
		const FVector Launch = FMath::VRandCone((Led - Muzzle).GetSafeNormal(), FMath::DegreesToRadians(Spread)) * Use.Speed;
		FCombatTactics::FFlight& F = Tactics.Flights.AddDefaulted_GetRef();
		F.At = Muzzle;
		F.Velocity = Launch;
		F.Gravity = Use.Gravity;
		F.Until = Now + Use.Range / Use.Speed;
		F.Damage = Use.Damage;
		F.Typed = CEWorld::WeaponDamageByType(Use.Info);
		F.Weapon = Use.Weapon;
		PlayGraphEvent(TEXT("attackStart"));
		if (State && !Use.Info.AttackSound.IsNull()) State->PlaySoundForAll(Use.Info.AttackSound, nullptr, this);
		MulticastProjectile(Muzzle, Launch, float(Use.Gravity), Use.ProjectileModel, float(Use.Range / Use.Speed));
		MakeNoise(0.5f);
		if (CombatLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: launches %s at %s (%.1f deg spread, %.0f cm/s)"), *GetScriptReference().ToString(),
			*Use.Info.EditorId, *Target->GetScriptReference().ToString(), Spread, Use.Speed);
		return;
	}
	else
	{
		FCollisionObjectQueryParams Objects;
		Objects.AddObjectTypesToQuery(ECC_WorldStatic);
		Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
		Objects.AddObjectTypesToQuery(ECC_Pawn);
		const bool bLineHit = GetWorld()->LineTraceSingleByObjectType(Hit, Muzzle, End, Objects, Params);
		if (!bLineHit || !Cast<ACECharacter>(Hit.GetActor()))
		{
			// A body drawn away from its capsule (a flying creature's) before what the line met.
			FHitResult BodyHit;
			if (ACECharacter* Drawn = BodyAlongLine(GetWorld(), this, Muzzle, Dir, bLineHit ? double(Hit.Distance) : FVector::Dist(Muzzle, End), BodyHit)) Hit = BodyHit;
		}
		if (Hit.bBlockingHit)
		{
			Victim = Cast<ACECharacter>(Hit.GetActor());
			End = Hit.ImpactPoint;
			// Commonwealth Ballistics: on through what it struck (not with playerOnlyPenetration).
			End = ShotThrough(Muzzle, Dir, Use.Range, Hit, PenetrationPower(Use.Info), Through);
		}
		PlayGraphEvent(TEXT("attackStart"));
		if (State && !Use.Info.AttackSound.IsNull()) State->PlaySoundForAll(Use.Info.AttackSound, nullptr, this);
		MulticastShot(Muzzle, End);
		if (!Victim && Hit.bBlockingHit) MulticastShotImpact(Hit.ImpactPoint, Hit.ImpactNormal, UCEShotEffects::FindImpact(this, GetEquippedWeapon(), Hit));
		else if (Victim && Victim != this && Hit.GetActor() == Victim) ShotImpactOn(Victim, Hit.ImpactPoint, Hit.ImpactNormal);
	}
	MakeNoise(Use.bFlame ? 0.6f : 1.f);
	if (!Victim && Hit.bBlockingHit)
	{
		// A breakable thing in the way (a car to hide behind) takes the shot.
		const float Damage = Use.bFlame ? Use.Damage * float(Use.ShotInterval) * 4.f : Use.Damage;
		if (UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this)) Breaking->DamageAt(Hit, FMath::Max(1.f, Damage), this);
	}
	if (Victim && Victim != this && !Victim->bDead)
	{
		// A flamer's damage is a second's worth spread over its moments of fire.
		FCEHit Shot;
		Shot.Damage = CEWorld::WeaponDamageByType(Use.Info);
		if (Shot.Damage.IsEmpty()) Shot.Damage.Emplace(FFormKey(), FMath::Max(1.f, Use.Damage));
		Shot.Weapon = Use.Weapon;
		Shot.Scale = Use.bFlame ? float(Use.ShotInterval) * 4.f : 1.f;
		if (!Use.bFlame)
		{
			Shot.bHasLine = true;
			Shot.LineFrom = Muzzle;
			Shot.LineTo = End + (End - Muzzle).GetSafeNormal() * 60.0;
		}
		Victim->TakeHit(Shot, this);
		// Caught in the flames: a chance each moment of catching alight.
		if (Use.bFlame && Use.Damage > 0.f && FMath::FRand() < 0.08f) Victim->SetOnFire(5.f, FMath::Max(3.f, Use.Damage * 0.5f), this);
	}
	if (!Through.IsEmpty()) ApplyShotThrough(Through, Muzzle, Dir, Use.Info, Use.Weapon);
	SuppressAlong(this, Muzzle, End, Victim);
	if (!bCovering) BarkAttack(Target);
	if (CombatLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %s %s at %s (%.1f deg spread%s), hits %s"), *GetScriptReference().ToString(), Use.bFlame ? TEXT("flames") : TEXT("fires"),
		*Use.Info.EditorId, *Target->GetScriptReference().ToString(), Spread, bCovering ? TEXT(", covering fire") : TEXT(""),
		Victim ? *Victim->GetScriptReference().ToString() : Hit.bBlockingHit ? *GetNameSafe(Hit.GetActor()) : TEXT("nothing"));
}

bool ACECharacter::TryThrow(ACECharacter* Target, double Now, const FVector* FlushAt)
{
	if (!Tactics.bHasThrown || !Target || Now < Tactics.NextThrow || !HasAuthority()) return false;
	const CEWorld::FCEWeaponUse& Use = Tactics.Thrown;
	const FVector From = GetActorLocation() + FVector(0, 0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.8);
	// At their feet; flushing them out, just behind the cover they went to ground at.
	const FVector To = FlushAt ? *FlushAt : Target->GetActorLocation() - FVector(0, 0, Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.8);
	const double Distance = FVector::Dist2D(From, To);
	// In reach, not so close it'd catch itself; and not too often (one every 8-15 s, sooner against a bigger party,
	// sometimes not at all; a flush is meant).
	Tactics.NextThrow = Now + FMath::FRandRange(8.0, 15.0) / (1.0 + 0.3 * (PartySize() - 1));
	if (Distance < (FlushAt ? 500.0 : 600.0) || Distance > FMath::Min(Use.Range > 0.0 ? Use.Range : 2500.0, 2500.0) || (!FlushAt && FMath::FRand() > 0.5f)) return false;
	if (FriendInLineOfFire(FlushAt ? To : Target->GetActorLocation(), Target) || !Inventory.ContainsByPredicate([&](const FCEInventoryItem& I) { return I.Item.ToKey() == Use.Weapon && I.Count > 0; })) { Tactics.WeaponsRevision = MAX_uint32; return false; }
	// A lob: up at 35-45 degrees, fast enough to land at their feet (a little off).
	const double G = FMath::Max(Use.Gravity, 300.0);
	const double Angle = FMath::DegreesToRadians(FMath::FRandRange(35.0, 45.0));
	const double Dz = To.Z - From.Z;
	const double Denom = 2.0 * FMath::Square(FMath::Cos(Angle)) * (Distance * FMath::Tan(Angle) - Dz);
	if (Denom <= 1.0) return false;
	const double Speed = FMath::Min(FMath::Sqrt(G * Distance * Distance / Denom), 3000.0);
	const FVector Flat = ((To - From) * FVector(1, 1, 0)).GetSafeNormal();
	const FVector Velocity = FMath::VRandCone(Flat * FMath::Cos(Angle) + FVector(0, 0, FMath::Sin(Angle)), FMath::DegreesToRadians(3.f)) * Speed;
	RemoveItem(Use.Weapon, 1);
	FCombatTactics::FFlight& F = Tactics.Flights.AddDefaulted_GetRef();
	F.At = From;
	F.Velocity = Velocity;
	F.Gravity = G;
	F.Until = Now + 6.0;
	F.Damage = Use.Damage;
	F.Typed = CEWorld::WeaponDamageByType(Use.Info);
	F.Weapon = Use.Weapon;
	F.Explosion = Use.Explosion;
	F.FuseAt = Use.Fuse > 0.0 ? Now + Use.Fuse : 0.0;
	PlayGraphEvent(TEXT("throwStart"));
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Use.Info.AttackSound.IsNull()) State->PlaySoundForAll(Use.Info.AttackSound, nullptr, this);
	MulticastProjectile(From, Velocity, float(G), Use.ProjectileModel.IsEmpty() ? Use.Info.Model : Use.ProjectileModel, 6.f);
	if (CombatLog() || TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: throws %s at %s (%.0f cm%s)"), *GetScriptReference().ToString(), *Use.Info.EditorId,
		*Target->GetScriptReference().ToString(), Distance, FlushAt ? TEXT(", to flush them out of cover") : TEXT(""));
	return true;
}

const ACECharacter* ACECharacter::FriendInLineOfFire(const FVector& Aim, const ACECharacter* Target) const
{
	const FVector From = GetActorLocation();
	const FBox Span = FBox(TArray<FVector>{ From, Aim }).ExpandBy(150.0);
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		const ACECharacter* Other = *It;
		if (Other == this || Other == Target || Other->bDead || !Span.IsInside(Other->GetActorLocation())) continue;
		if (IsHostileTo(*Other)) continue;
		// In the way: near the line, between it and the foe.
		const double Along = FVector::DotProduct(Other->GetActorLocation() - From, (Aim - From).GetSafeNormal());
		if (Along <= 0.0 || Along >= FVector::Dist(From, Aim) - 50.0) continue;
		if (FMath::PointDistToSegment(Other->GetActorLocation(), From, Aim) < Other->GetCapsuleComponent()->GetScaledCapsuleRadius() + 45.0) return Other;
	}
	return nullptr;
}

void ACECharacter::TryFire(ACECharacter* Target, const CEWorld::FCEWeaponUse& Use, double Now, bool bCovering)
{
	if (Now < Tactics.NextShot || (Tactics.ReloadEnds >= 0.0 && Now < Tactics.ReloadEnds)) return;
	if (Tactics.ReloadEnds >= 0.0) { Tactics.ReloadEnds = -1.0; Tactics.Magazine = FMath::Max(1, Use.Capacity); }
	const FVector To = (bCovering ? Tactics.TargetSeenAt : Target->GetActorLocation()) - GetActorLocation();
	if (FMath::Abs(FRotator::NormalizeAxis(float(To.Rotation().Yaw) - float(GetActorRotation().Yaw))) > 20.f)
	{
		if (TacticsLog()) UE_LOG(LogCEWorld, VeryVerbose, TEXT("Combat %s: not facing them (%.0f deg off)"), *GetScriptReference().ToString(), FRotator::NormalizeAxis(float(To.Rotation().Yaw) - float(GetActorRotation().Yaw)));
		return;
	}
	if (Tactics.Magazine < 0) Tactics.Magazine = Use.Capacity > 0 ? Use.Capacity : MAX_int32;
	// A friend in the line of fire: holds it (and sidesteps to get a clear line).
	if (const ACECharacter* Friend = FriendInLineOfFire(bCovering ? Tactics.TargetSeenAt : Target->GetActorLocation(), Target))
	{
		const FVector Across = FVector::CrossProduct(To.GetSafeNormal2D(), FVector::UpVector);
		const double Side = FVector::DotProduct(GetActorLocation() - Friend->GetActorLocation(), Across) >= 0.0 ? 1.0 : -1.0;
		AddMovementInput(Across * Side, 1.f);
		Tactics.NextShot = Now + 0.2;
		return;
	}
	if (Tactics.Magazine == 0)
	{
		// Empty: reload (the graph's reload if it has one; the magazine's full after a while either way).
		const FName Event = ResolveActionEvent(TEXT("ActionReload"));
		PlayGraphEvent(Event.IsNone() ? FName(TEXT("reloadStart")) : Event);
		Tactics.ReloadEnds = Now + 2.4 / FMath::Max(Use.Info.Speed, 0.3f);
		if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: reloads %s"), *GetScriptReference().ToString(), *Use.Info.EditorId);
		return;
	}
	if (!bCovering && TryThrow(Target, Now)) { Tactics.NextShot = Now + 1.2; return; }
	FireWeapon(Target, Use, Now, bCovering);
	if (Tactics.Magazine != MAX_int32) --Tactics.Magazine;
	if (Use.bFlame) { Tactics.NextShot = Now + Use.ShotInterval; return; }
	if (Use.Info.IsAutomatic())
	{
		// Bursts: a handful of rounds, then a breath (longer for covering fire's sweeps).
		if (--Tactics.Burst > 0) { Tactics.NextShot = Now + Use.ShotInterval; return; }
		Tactics.Burst = FMath::RandRange(3, bCovering ? 9 : 6);
		Tactics.NextShot = Now + FMath::FRandRange(0.45f, 1.1f);
		return;
	}
	// Creatures' ranged attacks (a bloatfly's spit) come at their attack animation's pace, a couple of seconds apart.
	if (!IsTactician() && Use.Info.bNonPlayable) { Tactics.NextShot = Now + FMath::FRandRange(1.8f, 3.2f); return; }
	Tactics.NextShot = Now + Use.ShotInterval * FMath::FRandRange(1.f, 1.8f);
}

bool ACECharacter::TickWeaponCombat(float DeltaSeconds, double Now, ACECharacter* Target)
{
	KnowWeapons();
	if (Tactics.Against.Get() != Target)
	{
		// A new foe: plans start over.
		Tactics.Against = Target;
		Tactics.FightSince = Now;
		Tactics.TargetSeenAt = Target->GetActorLocation();
		Tactics.TargetSeenTime = Now;
		Tactics.Path.Reset();
		Tactics.NextCoverSearch = Now + FMath::FRandRange(0.2f, 0.9f);
		SetTacticsState(FCombatTactics::EState::Engage, Now);
	}
	Tactics.Suppression = FMath::Max(0.f, Tactics.Suppression - DeltaSeconds * 0.6f);
	const FVector Me = GetActorLocation(), Them = Target->GetActorLocation();
	const double Distance = FVector::Dist2D(Me, Them);
	const double Reach = GetCapsuleComponent()->GetScaledCapsuleRadius() + Target->GetCapsuleComponent()->GetScaledCapsuleRadius() + 45.0;
	const bool bSees = CanSee(*Target);
	if (bSees) { Tactics.TargetSeenAt = Them; Tactics.TargetSeenTime = Now; }
	// No gun, or the foe in its face: its melee weapon (or fists), the melee code goes on.
	const bool bMeleeNow = !Tactics.bHasRanged || (Distance < Reach + 120.0 && (Tactics.bHasMelee || !Tactics.Ranged.bFlame));
	if (bMeleeNow)
	{
		if (Tactics.bCrouched) CrouchForCover(false);
		if (Tactics.bHasMelee) Wield(Tactics.Melee.Weapon);
		else if (Tactics.bHasRanged && !Tactics.Ranged.bFlame) Wield(Tactics.Ranged.Weapon); // a gun's butt
		// Drawn (its graph takes swings only with the weapon out).
		if ((Tactics.bHasMelee || Tactics.bHasRanged) && !IsWeaponDrawn()) SetWeaponDrawn(true);
		return false;
	}
	const CEWorld::FCEWeaponUse& Use = Tactics.Ranged;
	Wield(Use.Weapon);
	if (!IsWeaponDrawn()) SetWeaponDrawn(true);
	// Face them (or where they were).
	const FVector Look = (bSees ? Them : Tactics.TargetSeenAt) - Me;
	SetActorRotation(FRotator(0.0, FMath::FixedTurn(float(GetActorRotation().Yaw), float(Look.Rotation().Yaw), 420.f * FMath::Min(DeltaSeconds, 0.05f)), 0.0));
	if (IsTactician() && !Use.bFlame)
	{
		TickTactician(DeltaSeconds, Now, Target, Use, Distance, bSees);
		return true;
	}
	// Robots, creatures, flamers: into the weapon's range and in sight, then fire.
	const double Want = Use.bFlame ? Use.Range * 0.7 : FMath::Clamp(Use.Range * 0.45, 600.0, 2600.0);
	if (!bSees || Distance > Want)
	{
		if (Now >= ChaseRepathAt || !Tactics.Path.IsValidIndex(Tactics.PathIndex))
		{
			ChaseRepathAt = Now + 1.0;
			HeadFor(Them - FVector(0.0, 0.0, Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()), Now);
		}
		if (!StepAlong() && !bSees) AddMovementInput(Look.GetSafeNormal2D(), 1.f);
	}
	if (bSees && Distance <= Use.Range) TryFire(Target, Use, Now, false);
	return true;
}

void ACECharacter::TickTactician(float DeltaSeconds, double Now, ACECharacter* Target, const CEWorld::FCEWeaponUse& Use, double Distance, bool bSees)
{
	using EState = FCombatTactics::EState;
	const FVector Them = Target->GetActorLocation();
	const double Ideal = FMath::Clamp(Use.Range * 0.4, 900.0, 2500.0);
	TArray<ACECharacter*> Squad;
	GatherSquad(Target, Squad);
	// The squad calls out what it sees: where the foe was last seen by any of them.
	for (const ACECharacter* M : Squad)
	{
		if (M->Tactics.Against.Get() == Target && M->Tactics.TargetSeenTime > Tactics.TargetSeenTime)
		{
			Tactics.TargetSeenAt = M->Tactics.TargetSeenAt;
			Tactics.TargetSeenTime = M->Tactics.TargetSeenTime;
		}
	}
	bool bSquadMoving = false;
	int32 SquadShooting = 0;
	for (const ACECharacter* M : Squad)
	{
		const EState S = M->Tactics.State;
		bSquadMoving |= (S == EState::Advance || S == EState::Flank || S == EState::ToCover) && M->GetVelocity().Size2D() > 40.0;
		SquadShooting += (S == EState::Engage || (S == EState::InCover && M->Tactics.bPeeking)) ? 1 : 0;
	}
	const bool bMoving = Tactics.State == EState::ToCover || Tactics.State == EState::Advance || Tactics.State == EState::Flank || Tactics.State == EState::Retreat;
	if (bMoving)
	{
		CrouchForCover(false);
		const bool bGoing = StepAlong();
		if (TacticsLog() && Now >= Tactics.NextThink)
		{
			Tactics.NextThink = Now + 1.0;
			const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
			UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %s, point %d/%d (%.0f cm on, %.0f cm up), %.0f cm to go, speed %.0f (max %.0f, mode %d)"), *GetScriptReference().ToString(),
				StateName(uint8(Tactics.State)), Tactics.PathIndex, Tactics.Path.Num(),
				Tactics.Path.IsValidIndex(Tactics.PathIndex) ? FVector::Dist2D(Feet, Tactics.Path[Tactics.PathIndex]) : -1.0,
				Tactics.Path.IsValidIndex(Tactics.PathIndex) ? Tactics.Path[Tactics.PathIndex].Z - Feet.Z : 0.0,
				FVector::Dist2D(Feet, Tactics.Cover), GetVelocity().Size2D(), GetCharacterMovement()->GetMaxSpeed(), int32(GetCharacterMovement()->MovementMode.GetValue()));
		}
		// Stuck (pressing against a ledge or clutter the route doesn't know of): a way round, else that spot's no good
		// for a while.
		if (bGoing && IsStuckOnRoute(Now) && !DetourOnRoute(Now))
		{
			if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: stuck on the way (%s), gives it up"), *GetScriptReference().ToString(), StateName(uint8(Tactics.State)));
			if (Tactics.State == EState::ToCover) Tactics.BadCover.Emplace(Tactics.Cover, Now + 30.0);
			Tactics.Path.Reset();
			Tactics.PathIndex = 0;
			SetTacticsState(EState::Engage, Now);
			Tactics.NextCoverSearch = Now + 3.0;
			ChaseRepathAt = Now + 3.0;
			return;
		}
		// Runs for it; snaps a shot off now and then on the way.
		if (bSees && Distance <= Use.Range && FMath::FRand() < 0.35f) TryFire(Target, Use, Now, false);
		if (!bGoing || Now - Tactics.StateSince > 9.0)
		{
			SetTacticsState(bGoing ? EState::Engage : EState::InCover, Now);
			Tactics.bPeeking = false;
			Tactics.HideUntil = Now + FMath::FRandRange(0.5f, 1.2f);
		}
		return;
	}
	// They've gone to ground (seen moments ago, not now): a grenade behind their cover, one from the squad at a time,
	// and the rest watch the spot to cut them down as they break.
	const double Unseen = Now - Tactics.TargetSeenTime;
	if (!bSees && Tactics.bHasThrown && Unseen > 1.5 && Unseen < 15.0 && Now >= Tactics.NextThrow
		&& !Squad.ContainsByPredicate([Now](const ACECharacter* M) { return Now - M->Tactics.LastFlushAt < 7.0; }))
	{
		const FVector Feet = Tactics.TargetSeenAt - FVector(0.0, 0.0, Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
		const FVector Beyond = Feet + (Feet - GetActorLocation()).GetSafeNormal2D() * 90.0;
		if (TryThrow(Target, Now, &Beyond))
		{
			Tactics.LastFlushAt = Now;
			for (ACECharacter* M : Squad)
			{
				M->Tactics.FlushWatchUntil = Now + 5.0;
				M->Tactics.HideUntil = FMath::Min(M->Tactics.HideUntil, Now + 1.0);
			}
			return;
		}
	}
	const bool bHurt = GetHealth() < GetHealthMax() * 0.3f;
	if (Tactics.State == EState::InCover)
	{
		// The cover no longer hides it (the foe moved round): find more.
		if (Now >= Tactics.NextThink)
		{
			Tactics.NextThink = Now + 0.4;
			if (!CoverHides(*Target, Tactics.Cover))
			{
				if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: cover is flanked"), *GetScriptReference().ToString());
				SetTacticsState(EState::Engage, Now);
				Tactics.NextCoverSearch = Now;
				return;
			}
		}
		const bool bCoveringFire = (bSquadMoving || Now < Tactics.FlushWatchUntil) && !bSees;
		if (!Tactics.bPeeking)
		{
			CrouchForCover(true);
			// Down behind it: reload while there, stay down while rounds keep coming.
			if (Tactics.Magazine >= 0 && Tactics.Magazine < FMath::Max(1, Use.Capacity) / 2 && Tactics.ReloadEnds < 0.0)
			{
				Tactics.Magazine = 0;
				TryFire(Target, Use, Now, false); // (starts the reload)
			}
			if (Tactics.Suppression > 1.f) Tactics.HideUntil = FMath::Max(Tactics.HideUntil, Now + 0.3);
			if (Now >= Tactics.HideUntil)
			{
				Tactics.bPeeking = true;
				// Up longer while a squadmate is moving: covering fire.
				Tactics.PeekUntil = Now + FMath::FRandRange(1.4f, 2.6f) * (bSquadMoving ? 1.8f : 1.f);
			}
		}
		else
		{
			CrouchForCover(false);
			if (bSees || bCoveringFire || (bSquadMoving && Now - Tactics.TargetSeenTime < 6.0)) TryFire(Target, Use, Now, !bSees);
			// Watching a flushed foe's cover: up till they break (or the moment passes).
			if (Now < Tactics.FlushWatchUntil && !bSees) Tactics.PeekUntil = FMath::Max(Tactics.PeekUntil, Now + 0.3);
			if (Now >= Tactics.PeekUntil || (Tactics.Suppression > 1.6f && !bSquadMoving))
			{
				Tactics.bPeeking = false;
				Tactics.HideUntil = Now + FMath::FRandRange(0.8f, 1.8f) * (1.f + Tactics.Suppression * 0.5f);
			}
		}
		if (Now < Tactics.NextCoverSearch || Now - Tactics.StateSince < 2.5) return;
		Tactics.NextCoverSearch = Now + 1.5;
		const FVector Flat = (Them - GetActorLocation()).GetSafeNormal2D();
		// Hurt: back, to cover farther off.
		if (bHurt)
		{
			FCoverQuery Q;
			Q.Centre = GetActorLocation() - Flat * 800.0;
			Q.Radius = 900.0;
			Q.FartherThan = Distance + 300.0;
			Q.MaxToTarget = Use.Range;
			FVector Spot;
			if (FindCoverSpot(*Target, Q, Spot) && HeadFor(Spot, Now)) { SetTacticsState(EState::Retreat, Now); return; }
		}
		// The flanker (one of a squad of two or more): round the side while the others pin them down.
		TArray<ACECharacter*> All = Squad;
		All.Add(this);
		All.Sort([](const ACECharacter& A, const ACECharacter& B) { return A.GetUniqueID() < B.GetUniqueID(); });
		// (Against three or more players, a squad of four or more sends two, one round each side.)
		const int32 Flankers = PartySize() >= 3 && All.Num() >= 4 ? 2 : 1;
		const int32 MyIndex = All.IndexOfByKey(this);
		const bool bFlanker = All.Num() >= 2 && MyIndex >= 1 && MyIndex <= Flankers;
		if (bFlanker && (!bSquadMoving || Flankers > 1) && Now - Tactics.FightSince > 6.0 && Target->GetVelocity().Size2D() < 150.0)
		{
			FVector Mean = FVector::ZeroVector;
			for (const ACECharacter* M : All) Mean += M->GetActorLocation();
			Mean /= All.Num();
			const FVector From = (Mean - Them).GetSafeNormal2D();
			const bool bLeft = Flankers > 1 ? MyIndex == 1 : (GetUniqueID() & 1) != 0;
			const FVector SideDir = FVector::CrossProduct(From, FVector::UpVector) * (bLeft ? 1.0 : -1.0);
			FCoverQuery Q;
			Q.FlankDir = (SideDir * 0.85 + From * 0.15).GetSafeNormal();
			Q.Centre = Them + Q.FlankDir * FMath::Min(Distance * 0.75, Ideal);
			Q.Radius = 900.0;
			Q.MinToTarget = 500.0;
			Q.MaxToTarget = FMath::Min(Use.Range * 0.8, Distance + 800.0);
			FVector Spot;
			if (FindCoverSpot(*Target, Q, Spot) && HeadFor(Spot, Now))
			{
				if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: flanks %s"), *GetScriptReference().ToString(), *Target->GetScriptReference().ToString());
				SetTacticsState(EState::Flank, Now);
				return;
			}
		}
		// Too far, or they've hidden: forward to nearer cover, one at a time, while the others shoot (alone: when not pinned).
		const bool bWantCloser = Distance > Ideal * 1.2 || Now - Tactics.TargetSeenTime > 4.0;
		const bool bMayMove = !bSquadMoving && (SquadShooting > 0 || (Squad.IsEmpty() && Tactics.Suppression < 0.4f));
		if (bWantCloser && bMayMove)
		{
			FCoverQuery Q;
			Q.Centre = GetActorLocation() + Flat * FMath::Min(Distance * 0.4, 1200.0);
			Q.Radius = 800.0;
			Q.CloserThan = Distance - 300.0;
			Q.MinToTarget = 500.0;
			Q.MaxToTarget = Use.Range * 0.85;
			FVector Spot;
			if (FindCoverSpot(*Target, Q, Spot) && HeadFor(Spot, Now))
			{
				if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: advances (%d covering)"), *GetScriptReference().ToString(), SquadShooting);
				SetTacticsState(EState::Advance, Now);
			}
		}
		return;
	}
	// Engage: out in the open. Cover, if there's any about; meanwhile shoot (and close in if they're far or hidden).
	CrouchForCover(false);
	if (Now >= Tactics.NextCoverSearch)
	{
		Tactics.NextCoverSearch = Now + 2.0;
		FCoverQuery Q;
		Q.Centre = GetActorLocation() + (Them - GetActorLocation()).GetSafeNormal2D() * (Distance > Ideal * 1.3 ? 500.0 : 0.0);
		Q.Radius = 1000.0;
		Q.MinToTarget = 450.0;
		Q.MaxToTarget = FMath::Min(Use.Range * 0.85, FMath::Max(Distance + 500.0, Ideal));
		FVector Spot;
		if (FindCoverSpot(*Target, Q, Spot) && HeadFor(Spot, Now))
		{
			SetTacticsState(EState::ToCover, Now);
			return;
		}
	}
	if (!bSees || Distance > Use.Range * 0.8)
	{
		if (Now >= ChaseRepathAt || !Tactics.Path.IsValidIndex(Tactics.PathIndex))
		{
			ChaseRepathAt = Now + 1.0;
			const bool bRoute = HeadFor(Tactics.TargetSeenAt - FVector(0.0, 0.0, Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()), Now);
			if (TacticsLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: closes in on where it last saw them (%.0f cm off, %s, %d points, speed %.0f)"), *GetScriptReference().ToString(),
				FVector::Dist2D(GetActorLocation(), Tactics.TargetSeenAt), bRoute ? TEXT("route") : TEXT("no route"), Tactics.Path.Num(), GetVelocity().Size2D());
		}
		if (IsStuckOnRoute(Now) && !DetourOnRoute(Now)) ChaseRepathAt = Now + 2.0;
		StepAlong();
	}
	if (bSees && Distance <= Use.Range) TryFire(Target, Use, Now, false);
	else if (!bSees && Now < Tactics.FlushWatchUntil) TryFire(Target, Use, Now, true);
}
