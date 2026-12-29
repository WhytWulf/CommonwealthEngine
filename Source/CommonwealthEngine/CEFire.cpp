// SPDX-License-Identifier: MIT
#include "CEFire.h"
#include "CEWorld/CELocalLightFog.h"
#include "CECharacter.h"
#include "CEGameState.h"
#include "CEDestruction.h"
#include "Components/CapsuleComponent.h"
#include "Components/PointLightComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEScriptSubsystem.h"

namespace
{
	TAutoConsoleVariable<bool> CVarBlastKnockdown(TEXT("ce.Fire.Knockdown"), true, TEXT("Explosions throw characters off their feet (by the explosion's force and knockdown flags) or stagger them."));
	TAutoConsoleVariable<int32> CVarFireLog(TEXT("ce.Fire.Log"), 0, TEXT("Log explosions, fires starting, spreading and catching (2: also everyone near a blast)."));
	TAutoConsoleVariable<int32> CVarFireMaxPatches(TEXT("ce.Fire.MaxPatches"), 32, TEXT("Most fires on the ground at once (they stop spreading past it)."));
	TAutoConsoleVariable<float> CVarFireSpread(TEXT("ce.Fire.SpreadChance"), 0.12f, TEXT("Chance a second that a fire on the ground creeps out to a new spot."));
	TAutoConsoleVariable<float> CVarFireBrushChance(TEXT("ce.Fire.BrushChance"), 0.06f, TEXT("Chance each touch of flame (about three a second) sets dry brush alight."));
	TAutoConsoleVariable<int32> CVarFireFxLights(TEXT("ce.Fx.FireLights"), 12, TEXT("Most lights from fires on the ground and burning characters (nearest first)."));
	TAutoConsoleVariable<float> CVarFireGlow(TEXT("ce.Fx.FireGlow"), 1.f, TEXT("How bright fire's glow is (1 = as made)."));
	const TCHAR* const FireSystemPath = TEXT("/CEWorld/Effects/NS_CE_Fire.NS_CE_Fire");
	const FLinearColor FireColor(1.f, 0.45f, 0.12f);
	/** What catches (model file names), and fuel that goes off (the game's oil pools and gas traps). */
	const TCHAR* const BrushModels = TEXT("leafpile,deadshrub,branchpile,bramble,creosote,haybale,hay,deadbush,driedbush,-fungal,-lod");
	const TCHAR* const OilModels = TEXT("oiltrappuddle");
	const TCHAR* const GasModels = TEXT("gastrap01,gasleakanim");

	bool IsFireExplosion(const FExplosionInfo& E, const FString& PlacedEditorId)
	{
		auto Fiery = [](const FString& S) { return S.Contains(TEXT("fire")) || S.Contains(TEXT("molotov")) || S.Contains(TEXT("incendiar")) || S.Contains(TEXT("oil"))
			|| S.Contains(TEXT("gas")) || S.Contains(TEXT("flame")) || S.Contains(TEXT("napalm")); };
		return Fiery(E.EditorId.ToLower()) || Fiery(PlacedEditorId.ToLower());
	}
}

UCEFireSystem* UCEFireSystem::Get(const UObject* WorldContext)
{
	const UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UCEFireSystem>() : nullptr;
}

TStatId UCEFireSystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UCEFireSystem, STATGROUP_Tickables);
}

void UCEFireSystem::Deinitialize()
{
	if (AActor* H = Holder.Get()) H->Destroy();
	Holder.Reset();
	Super::Deinitialize();
}

AActor* UCEFireSystem::GetHolder()
{
	if (AActor* H = Holder.Get()) return H;
	FActorSpawnParameters Params;
	Params.ObjectFlags |= RF_Transient;
	AActor* H = GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
	if (!H) return nullptr;
	USceneComponent* Root = NewObject<USceneComponent>(H, TEXT("Root"));
	H->SetRootComponent(Root);
	Root->RegisterComponent();
	Holder = H;
	return H;
}

UNiagaraSystem* UCEFireSystem::FireSystem()
{
	static TWeakObjectPtr<UNiagaraSystem> System;
	if (!System.IsValid()) System = LoadObject<UNiagaraSystem>(nullptr, FireSystemPath);
	return System.Get();
}

UPointLightComponent* UCEFireSystem::MakeLight(float Radius)
{
	AActor* H = GetHolder();
	if (!H) return nullptr;
	UPointLightComponent* Light = NewObject<UPointLightComponent>(H);
	Light->SetIntensityUnits(ELightUnits::Candelas);
	Light->SetLightColor(FireColor);
	Light->SetAttenuationRadius(Radius);
	Light->SetSourceRadius(40.f);
	Light->SetCastShadows(false);
	Light->SetIntensity(0.f);
	Light->SetMobility(EComponentMobility::Movable);
	Light->SetupAttachment(H->GetRootComponent());
	Light->SetVolumetricScatteringIntensity(CEWorld::LocalLightFogScatter());
	Light->RegisterComponent();
	return Light;
}

// ================================================================ server

FFormKey UCEFireSystem::ExplosionNamed(const TCHAR* EditorId) const
{
	UCEWorldSubsystem* World = GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	return Data ? Data->GetDatabase().FindByEditorId(CEData::MakeTag("EXPL"), EditorId) : FFormKey();
}

bool UCEFireSystem::Explode(const FVector& At, const FFormKey& Explosion, ACECharacter* Instigator, const FFormKey& Weapon, const FFormKey& Near)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client) return false;
	UCEWorldSubsystem* WorldData = World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = WorldData && WorldData->IsGameDataReady() ? WorldData->GetGameData(Error) : nullptr;
	FRecordData Record;
	FExplosionInfo E;
	if (!Data || !Data->GetDatabase().Read(Explosion, Record, Error) || !CEData::DecodeExplosion(Record, E)) return false;
	FHazardInfo Hazard;
	FRecordData PlacedRecord;
	const bool bHazard = !E.PlacedObject.IsNull() && Data->GetDatabase().Read(E.PlacedObject, PlacedRecord, Error) && CEData::DecodeHazard(PlacedRecord, Hazard);
	const bool bFire = IsFireExplosion(E, bHazard ? Hazard.EditorId : FString());
	// An object it leaves that isn't a hazard (an activator whose script does something there), where it went off.
	if (!E.PlacedObject.IsNull() && !bHazard)
	{
		if (UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>())
		{
			const FFormKey Space = !Near.IsNull() ? Near : Instigator ? Instigator->GetScriptReference() : Scripts->ActingPlayer();
			const FFormKey Left = Scripts->PlaceReferenceAt(E.PlacedObject, At, Space);
			if (CVarFireLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Fire: %s leaves %s (%s)"), *E.EditorId, *Left.ToString(), *E.PlacedObject.ToString());
		}
	}
	// Nothing to see, hear or feel (a marker explosion that only leaves its object): done.
	if (E.Damage <= 0.f && E.Force <= 0.f && E.Model.IsEmpty() && E.Sound.IsNull() && E.Sound2.IsNull() && E.Light.IsNull() && E.Enchantment.IsNull() && !bHazard && !bFire) return true;
	const float Inner = FMath::Max(E.InnerRadius, 10.f) * float(CEWorld::UnitsToCm), Outer = FMath::Max(E.OuterRadius, E.InnerRadius + 10.f) * float(CEWorld::UnitsToCm);
	// Those it reaches (nothing solid in the way): full damage within the inner radius, none past the outer. An NPC's
	// blast spares its own side (the game's way; not with GLXRM_FriendlyFire.dll, whose point is that it doesn't).
	const bool bSparesSide = Instigator && Instigator->IsNpc() && !Data->HasF4sePlugin(TEXT("GLXRM_FriendlyFire.dll"));
	int32 Hurt = 0, Spared = 0;
	for (TActorIterator<ACECharacter> It(World); It; ++It)
	{
		ACECharacter* C = *It;
		if (CVarFireLog.GetValueOnGameThread() > 1 && FVector::Dist(C->GetActorLocation(), At) <= Outer * 2.f)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Fire: near the blast: %s, %.0f cm%s%s"), *C->GetScriptReference().ToString(), FVector::Dist(C->GetActorLocation(), At),
				C->IsDead() ? TEXT(", dead") : TEXT(""), Instigator && C != Instigator && C->IsOnSideOf(*Instigator) ? TEXT(", the thrower's side") : TEXT(""));
		}
		if (C->IsDead()) continue;
		if (bSparesSide && C != Instigator && C->IsOnSideOf(*Instigator) && FVector::Dist(C->GetActorLocation(), At) <= Outer) { ++Spared; continue; }
		const double D = FVector::Dist(C->GetActorLocation(), At);
		if (D > Outer) continue;
		FHitResult Block;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEExplosion), false, C);
		// (Walls and the ground shield; other bodies don't: a character's capsule answers the world-static channel too.)
		if (World->LineTraceSingleByObjectType(Block, At + FVector(0, 0, 30), C->GetActorLocation(), FCollisionObjectQueryParams(ECC_WorldStatic), Params))
		{
			if (CVarFireLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Fire: %s shielded from the blast by %s"), *C->GetScriptReference().ToString(), *GetNameSafe(Block.GetComponent()));
			continue;
		}
		const float Falloff = D <= Inner ? 1.f : float(1.0 - (D - Inner) / FMath::Max(1.0, double(Outer - Inner)));
		if (E.Damage > 0.f)
		{
			// Explosions are physical (armour stops some), less further out.
			FCEHit Blast;
			Blast.Damage.Emplace(FFormKey(), FMath::Max(1.f, E.Damage * Falloff));
			Blast.Weapon = Weapon;
			Blast.bExplosion = true;
			C->TakeHit(Blast, Instigator);
		}
		if (!E.Enchantment.IsNull())
		{
			if (UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>())
			{
				Scripts->CastSpell(E.Enchantment, Instigator ? Instigator->GetScriptReference() : FFormKey(), C->GetScriptReference());
			}
		}
		if (bFire && D <= Inner * 1.2) C->SetOnFire(6.f, 6.f, Instigator);
		// Thrown about: off its feet if the explosion always knocks down, or by chance with its force (less further out,
		// less for big bodies); else rocked back. Corpses are flung too.
		if (CVarBlastKnockdown.GetValueOnGameThread() && Falloff > 0.1f)
		{
			const float Force = E.Force > 0.f ? E.Force : E.Damage;
			const double Size = FMath::Max(40.0, double(C->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()));
			const float Resist = float(FMath::Clamp(FMath::Square(Size / 90.0), 0.5, 6.0));
			FVector Away = C->GetActorLocation() - At;
			Away.Z = 0.0;
			Away = (Away.GetSafeNormal() + FVector(0.0, 0.0, 0.5)).GetSafeNormal();
			const float Speed = FMath::Clamp(Force * Falloff * 6.f / Resist, 250.f, 1100.f);
			const bool bAlways = (E.Flags & 0x4) != 0, bFormula = (E.Flags & 0x8) != 0;
			const float Chance = bAlways ? 1.f : FMath::Clamp(Force * Falloff / (150.f * Resist), 0.f, bFormula ? 0.95f : 0.6f);
			if (C->IsDead() || FMath::FRand() < Chance) C->KnockDown(Away * Speed);
			else C->Stagger(At, FMath::Clamp(Force * Falloff / (100.f * Resist), 0.15f, 1.f));
			if (CVarFireLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Fire: %s throws %s (force %.0f, falloff %.2f, resist %.1f, chance %.2f, flags 0x%x)"),
				*E.EditorId, *C->GetScriptReference().ToString(), Force, Falloff, Resist, Chance, E.Flags);
		}
		++Hurt;
	}
	// Breakable things in reach (cars, canisters: they may go up in turn).
	if (UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this)) Breaking->DamageInRadius(At, Inner, Outer, E.Damage, Instigator);
	// Players near feel it: the view shakes, more the closer (out to a few blast radii).
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		ACECharacter* Body = It->IsValid() ? Cast<ACECharacter>((*It)->GetPawn()) : nullptr;
		if (!Body) continue;
		const double D = FVector::Dist(Body->GetActorLocation(), At), Reach = FMath::Max(double(Outer) * 4.0, 800.0);
		if (D < Reach) Body->ClientShakeCamera(float(FMath::Clamp(1.0 - D / Reach, 0.0, 1.0)) * FMath::Clamp(E.Damage / 100.f, 0.3f, 1.f), 0.6f);
	}
	if (ACEGameState* State = World->GetGameState<ACEGameState>())
	{
		State->MulticastExplosion(At, Outer, bFire);
		if (!E.Sound.IsNull()) State->PlaySoundForAll(E.Sound, &At, nullptr);
	}
	if (CVarFireLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Fire: %s goes off at %.0f %.0f %.0f (%.0f damage, %.0f..%.0f cm, %d reached, %d of the thrower's side spared)%s%s"),
		*E.EditorId, At.X, At.Y, At.Z, E.Damage, Inner, Outer, Hurt, Spared, bFire ? TEXT(", fiery") : TEXT(""), bHazard ? *(TEXT(", leaves ") + Hazard.EditorId) : TEXT(""));
	if (!bFire) return true;
	IgniteNear(At, Outer * 0.6f, Instigator);
	// What it leaves: its fire hazard (its radius, at least the blast's heart), else a flash of flame.
	FHitResult Ground;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEExplosionGround), false);
	FVector Spot = At;
	if (World->LineTraceSingleByChannel(Ground, At + FVector(0, 0, 50), At - FVector(0, 0, 400), ECC_WorldStatic, Params)) Spot = Ground.ImpactPoint;
	if (bHazard)
	{
		const float Radius = FMath::Max(FHazardInfo::FeetToCm(Hazard.Radius), Inner * 0.6f);
		StartFire(Spot, FMath::Clamp(Radius, 80.f, 400.f), FMath::Max(Hazard.Lifetime, 4.f), 8.f, Instigator, 0, Hazard.Spell);
	}
	else
	{
		StartFire(Spot, FMath::Clamp(Inner * 0.5f, 80.f, 300.f), 3.f, 10.f, Instigator, 2);
	}
	return true;
}

void UCEFireSystem::StartFire(const FVector& At, float Radius, float Seconds, float Dps, ACECharacter* Instigator, int32 Generation, const FFormKey& Spell)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client) return;
	// One fire per spot: a new one there feeds the one burning.
	for (FPatch& P : Patches)
	{
		if (FVector::Dist(P.At, At) < P.Radius * 0.6f)
		{
			P.Until = FMath::Max(P.Until, World->GetTimeSeconds() + Seconds);
			return;
		}
	}
	if (Patches.Num() >= CVarFireMaxPatches.GetValueOnGameThread()) return;
	const double Now = World->GetTimeSeconds();
	FPatch& P = Patches.AddDefaulted_GetRef();
	P.Id = NextId++;
	P.At = At;
	P.Radius = Radius;
	P.Dps = Dps;
	P.Until = Now + Seconds;
	P.NextTick = Now + 0.3;
	P.NextSpread = Now + 1.0;
	P.Generation = Generation;
	P.Instigator = Instigator;
	P.Spell = Spell;
	if (ACEGameState* State = World->GetGameState<ACEGameState>()) State->MulticastFireStarted(P.Id, At, Radius, Seconds);
	if (CVarFireLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Fire: %d starts at %.0f %.0f %.0f (%.0f cm, %.1f s, generation %d)"), P.Id, At.X, At.Y, At.Z, Radius, Seconds, Generation);
}

bool UCEFireSystem::IsBurningAt(const FVector& At) const
{
	for (const FPatch& P : Patches) if (FVector::Dist2D(P.At, At) < P.Radius && FMath::Abs(P.At.Z - At.Z) < 200.0) return true;
	return false;
}

TArray<UCEFireSystem::FFuel>& UCEFireSystem::FuelOf(ACECellActor& Cell)
{
	if (TArray<FFuel>* Found = Fuel.Find(&Cell)) return *Found;
	TArray<FFuel>& Out = Fuel.Add(&Cell);
	auto Add = [&](const TCHAR* Models, FFuel::EKind Kind)
	{
		for (const ACECellActor::FFlammable& F : Cell.FindPlacedByModel(Models)) Out.Add({ F.Reference, F.Box, Kind, false });
	};
	Add(OilModels, FFuel::EKind::Oil);
	Add(GasModels, FFuel::EKind::Gas);
	Add(BrushModels, FFuel::EKind::Brush);
	return Out;
}

void UCEFireSystem::IgniteNear(const FVector& At, float Radius, ACECharacter* Instigator)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client) return;
	for (TActorIterator<ACECellActor> It(World); It; ++It)
	{
		for (FFuel& F : FuelOf(**It))
		{
			if (F.bSpent || F.Box.ComputeSquaredDistanceToPoint(At) > FMath::Square(Radius)) continue;
			// Fuel goes up at once; brush takes a while to catch (each touch of flame a chance).
			if (F.Kind == FFuel::EKind::Brush && FMath::FRand() > CVarFireBrushChance.GetValueOnGameThread()) continue;
			Ignite(F, Instigator);
		}
	}
}

void UCEFireSystem::Ignite(FFuel& F, ACECharacter* Instigator)
{
	F.bSpent = true;
	const FVector Center = F.Box.GetCenter();
	const float Size = float(FMath::Max(F.Box.GetExtent().X, F.Box.GetExtent().Y));
	if (CVarFireLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Fire: %s catches (%s)"), *F.Reference.ToString(),
		F.Kind == FFuel::EKind::Oil ? TEXT("oil") : F.Kind == FFuel::EKind::Gas ? TEXT("gas") : TEXT("brush"));
	// The game's own traps break by their destruction data (and their scripts set off the fire): as a trap script's
	// DamageObject(5) does.
	if (F.Kind != FFuel::EKind::Brush)
	{
		if (UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this); Breaking && Breaking->Damage(F.Reference, 5.f, Instigator)) return;
	}
	switch (F.Kind)
	{
	case FFuel::EKind::Oil:
		// A whoosh, then the pool burns a good while (the game's oil trap: 30 s).
		if (const FFormKey E = ExplosionNamed(TEXT("ExplosionTrapOil_Initial")); !E.IsNull()) Explode(Center, E, Instigator, FFormKey());
		StartFire(FVector(Center.X, Center.Y, F.Box.Min.Z), FMath::Clamp(Size, 120.f, 600.f), 30.f, 14.f, Instigator, 1);
		break;
	case FFuel::EKind::Gas:
		// Gas goes up all at once.
		if (const FFormKey E = ExplosionNamed(TEXT("ExplosionTrapGas")); !E.IsNull()) Explode(Center, E, Instigator, FFormKey());
		else StartFire(Center, FMath::Clamp(Size, 150.f, 500.f), 2.f, 25.f, Instigator, 3);
		break;
	case FFuel::EKind::Brush:
		StartFire(FVector(Center.X, Center.Y, F.Box.Min.Z + 10.0), FMath::Clamp(Size, 60.f, 200.f), FMath::FRandRange(10.f, 20.f), 6.f, Instigator, 2);
		break;
	}
}

void UCEFireSystem::TickServer(double Now)
{
	UWorld* World = GetWorld();
	ACEGameState* State = World->GetGameState<ACEGameState>();
	for (int32 i = Patches.Num() - 1; i >= 0; --i)
	{
		if (Now < Patches[i].Until) continue;
		if (CVarFireLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Fire: %d burns out"), Patches[i].Id);
		if (State) State->MulticastFireOut(Patches[i].Id);
		Patches.RemoveAtSwap(i);
	}
	const int32 Count = Patches.Num();
	for (int32 i = 0; i < Count; ++i)
	{
		FPatch P = Patches[i]; // (StartFire below may grow the array)
		if (Now >= P.NextTick)
		{
			// Those standing in it: hurt, and maybe set alight.
			Patches[i].NextTick = Now + 0.3;
			for (TActorIterator<ACECharacter> It(World); It; ++It)
			{
				ACECharacter* C = *It;
				if (C->IsDead()) continue;
				const FVector Feet = C->GetActorLocation() - FVector(0, 0, C->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
				if (FVector::Dist2D(Feet, P.At) > P.Radius + C->GetCapsuleComponent()->GetScaledCapsuleRadius() || FMath::Abs(Feet.Z - P.At.Z) > 150.0) continue;
				// The hazard's spell (the game's fire: damage over a few seconds, flames on them), else fire of its own.
				UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>();
				if (!P.Spell.IsNull() && Scripts && Scripts->CastSpell(P.Spell, P.Instigator.IsValid() ? P.Instigator->GetScriptReference() : FFormKey(), C->GetScriptReference()) > 0) continue;
				FCEHit Burn;
				Burn.Damage.Emplace(FFormKey(FName(TEXT("Fallout4.esm")), 0x060A82), FMath::Max(1.f, P.Dps * 0.3f));
				Burn.bOverTime = true;
				C->TakeHit(Burn, P.Instigator.Get());
				if (FMath::FRand() < 0.2f) C->SetOnFire(5.f, 5.f, P.Instigator.Get());
			}
			IgniteNear(P.At, P.Radius, P.Instigator.Get());
			// What breaks in it burns too (a car in a fire catches).
			if (UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this)) Breaking->DamageInRadius(P.At, P.Radius, P.Radius * 1.2f, P.Dps * 0.3f, P.Instigator.Get());
		}
		if (Now >= P.NextSpread)
		{
			Patches[i].NextSpread = Now + 1.0;
			if (P.Generation < 2 && FMath::FRand() < CVarFireSpread.GetValueOnGameThread())
			{
				// Creeps out a little way, onto ground (not off a ledge into nothing).
				const FVector Dir = FRotator(0.0, FMath::FRandRange(0.0, 360.0), 0.0).Vector();
				const FVector Try = P.At + Dir * P.Radius * FMath::FRandRange(0.9f, 1.5f);
				FHitResult Ground;
				FCollisionQueryParams Params(SCENE_QUERY_STAT(CEFireSpread), false);
				if (World->LineTraceSingleByChannel(Ground, Try + FVector(0, 0, 120), Try - FVector(0, 0, 250), ECC_WorldStatic, Params) && Ground.ImpactNormal.Z > 0.6)
				{
					const float Left = float(P.Until - Now);
					if (Left > 2.f) StartFire(Ground.ImpactPoint, P.Radius * 0.8f, Left * 0.8f, P.Dps * 0.8f, P.Instigator.Get(), P.Generation + 1);
				}
			}
		}
	}
}

// ================================================================ visuals

void UCEFireSystem::ShowFire(int32 Id, const FVector& At, float Radius, float Seconds)
{
	if (GetWorld()->GetNetMode() == NM_DedicatedServer) return;
	AActor* H = GetHolder();
	UNiagaraSystem* System = FireSystem();
	if (!H) return;
	FFlames& F = Flames.AddDefaulted_GetRef();
	F.Id = Id;
	F.At = At;
	F.Radius = Radius;
	// (Laid out the same on every machine: seeded by the fire's id, which the host's replication carries.)
	FRandomStream Dice(Id);
	F.Phase = Dice.FRand() * 100.f;
	F.Until = GetWorld()->GetTimeSeconds() + Seconds;
	// NS_CE_Fire at scale 1 is a fire about 2 m across: a few of them spread over the patch.
	const int32 Count = FMath::Clamp(FMath::RoundToInt(Radius / 110.f), 1, 4);
	for (int32 k = 0; System && k < Count; ++k)
	{
		const FVector Off = Count == 1 ? FVector::ZeroVector : FRotator(0.0, 360.0 * k / Count + Dice.FRandRange(-20.0, 20.0), 0.0).Vector() * Radius * 0.45;
		UNiagaraComponent* Fx = NewObject<UNiagaraComponent>(H);
		Fx->SetAsset(System);
		Fx->SetAutoDestroy(false);
		Fx->SetupAttachment(H->GetRootComponent());
		Fx->SetWorldLocation(At + Off);
		Fx->SetWorldScale3D(FVector(FMath::Clamp(Radius / (Count * 100.f), 0.35f, 1.3f) * Dice.FRandRange(0.85f, 1.15f)));
		Fx->RegisterComponent();
		Fx->Activate(true);
		F.Fx.Add(Fx);
	}
	F.Light = MakeLight(FMath::Max(700.f, Radius * 7.f));
	if (UPointLightComponent* L = F.Light.Get()) L->SetWorldLocation(At + FVector(0, 0, 90));
}

int32 UCEFireSystem::NumFiresShown() const
{
	const double Now = GetWorld()->GetTimeSeconds();
	int32 N = 0;
	for (const FFlames& F : Flames) N += F.Until > Now;
	return N;
}

TArray<UCEFireSystem::FBurning> UCEFireSystem::GetBurning() const
{
	TArray<FBurning> Out;
	for (const FPatch& P : Patches) Out.Add({ P.Id, P.At, P.Radius, P.Until });
	return Out;
}

void UCEFireSystem::ApplyBurning(const TArray<FBurning>& HostFires, double ServerToLocal)
{
	const double Now = GetWorld()->GetTimeSeconds();
	for (const FBurning& B : HostFires)
	{
		const double Until = B.Until + ServerToLocal;
		FFlames* Shown = Flames.FindByPredicate([&](const FFlames& F) { return F.Id == B.Id; });
		if (!Shown) { if (Until > Now) ShowFire(B.Id, B.At, B.Radius, float(Until - Now)); }
		else if (Shown->Until > Now && Until > Shown->Until) Shown->Until = Until;
	}
	for (const FFlames& F : Flames)
	{
		if (F.Until > Now && !HostFires.ContainsByPredicate([&](const FBurning& B) { return B.Id == F.Id; })) HideFire(F.Id);
	}
}

void UCEFireSystem::HideFire(int32 Id)
{
	for (FFlames& F : Flames)
	{
		if (F.Id != Id) continue;
		F.Until = FMath::Min(F.Until, GetWorld()->GetTimeSeconds());
	}
}

void UCEFireSystem::ShowExplosion(const FVector& At, float Radius, bool bFire)
{
	if (GetWorld()->GetNetMode() == NM_DedicatedServer) return;
	FFlash& F = Flashes.AddDefaulted_GetRef();
	F.Start = GetWorld()->GetTimeSeconds();
	F.Peak = bFire ? 9000.f : 14000.f;
	F.Light = MakeLight(FMath::Max(1200.f, Radius * 2.5f));
	if (UPointLightComponent* L = F.Light.Get())
	{
		L->SetLightColor(bFire ? FireColor : FLinearColor(1.f, 0.75f, 0.45f));
		L->SetWorldLocation(At + FVector(0, 0, 80));
	}
	// A fireball: the fire effect, big, for a moment.
	if (UNiagaraSystem* System = FireSystem(); System && GetHolder())
	{
		UNiagaraComponent* Fx = NewObject<UNiagaraComponent>(GetHolder());
		Fx->SetAsset(System);
		Fx->SetAutoDestroy(false);
		Fx->SetupAttachment(GetHolder()->GetRootComponent());
		Fx->SetWorldLocation(At);
		Fx->SetWorldScale3D(FVector(FMath::Clamp(Radius / 250.f, 0.8f, 2.5f)));
		Fx->RegisterComponent();
		Fx->Activate(true);
		F.Fx = Fx;
	}
}

void UCEFireSystem::ShowBurning(AActor* Actor, bool bBurning)
{
	if (!Actor || GetWorld()->GetNetMode() == NM_DedicatedServer) return;
	const int32 At = Burning.IndexOfByPredicate([Actor](const FBurningFx& B) { return B.Actor.Get() == Actor; });
	if (!bBurning)
	{
		if (At == INDEX_NONE) return;
		if (UNiagaraComponent* Fx = Burning[At].Fx.Get()) Fx->DestroyComponent();
		if (UPointLightComponent* L = Burning[At].Light.Get()) L->DestroyComponent();
		Burning.RemoveAtSwap(At);
		return;
	}
	if (At != INDEX_NONE) return;
	FBurningFx& B = Burning.AddDefaulted_GetRef();
	B.Actor = Actor;
	B.Phase = FMath::FRand() * 100.f;
	if (UNiagaraSystem* System = FireSystem())
	{
		UNiagaraComponent* Fx = NewObject<UNiagaraComponent>(Actor);
		Fx->SetAsset(System);
		Fx->SetAutoDestroy(false);
		Fx->SetupAttachment(Actor->GetRootComponent());
		Fx->SetRelativeLocation(FVector(0, 0, -40));
		Fx->SetWorldScale3D(FVector(0.45f));
		Fx->RegisterComponent();
		Fx->Activate(true);
		B.Fx = Fx;
	}
	B.Light = MakeLight(800.f);
}

void UCEFireSystem::TickVisuals(double Now, float DeltaTime)
{
	const float Glow = FMath::Max(0.f, CVarFireGlow.GetValueOnGameThread());
	// Flicker: two slow waves and a quick one, different for each fire.
	auto Flicker = [Now](float Phase) { return 0.72f + 0.14f * FMath::Sin(float(Now) * 7.3f + Phase) + 0.09f * FMath::Sin(float(Now) * 13.1f + Phase * 1.7f) + 0.05f * FMath::FRand(); };
	// Lights only for the nearest few (each light costs).
	FVector View = FVector::ZeroVector;
	if (const APlayerController* PC = GetWorld()->GetFirstPlayerController(); PC && PC->PlayerCameraManager) View = PC->PlayerCameraManager->GetCameraLocation();
	TArray<TPair<double, UPointLightComponent*>> Lit;
	for (int32 i = Flames.Num() - 1; i >= 0; --i)
	{
		FFlames& F = Flames[i];
		if (Now >= F.Until)
		{
			// Out: the flames already in the air die down, the light fades over a second.
			if (F.FadeUntil == 0.0)
			{
				F.FadeUntil = Now + 1.5;
				for (const TWeakObjectPtr<UNiagaraComponent>& Fx : F.Fx) if (UNiagaraComponent* C = Fx.Get()) C->Deactivate();
			}
			if (Now >= F.FadeUntil)
			{
				for (const TWeakObjectPtr<UNiagaraComponent>& Fx : F.Fx) if (UNiagaraComponent* C = Fx.Get()) C->DestroyComponent();
				if (UPointLightComponent* L = F.Light.Get()) L->DestroyComponent();
				Flames.RemoveAtSwap(i);
				continue;
			}
		}
		if (UPointLightComponent* L = F.Light.Get())
		{
			const float Fade = F.FadeUntil > 0.0 ? float((F.FadeUntil - Now) / 1.5) : 1.f;
			L->SetIntensity(Glow * Fade * FMath::Clamp(F.Radius / 100.f, 0.8f, 4.f) * 220.f * Flicker(F.Phase));
			Lit.Emplace(FVector::DistSquared(View, F.At), L);
		}
	}
	for (int32 i = Burning.Num() - 1; i >= 0; --i)
	{
		FBurningFx& B = Burning[i];
		AActor* A = B.Actor.Get();
		if (!A) { if (UPointLightComponent* L = B.Light.Get()) L->DestroyComponent(); Burning.RemoveAtSwap(i); continue; }
		if (UPointLightComponent* L = B.Light.Get())
		{
			L->SetWorldLocation(A->GetActorLocation() + FVector(0, 0, 40));
			L->SetIntensity(Glow * 160.f * Flicker(B.Phase));
			Lit.Emplace(FVector::DistSquared(View, A->GetActorLocation()), L);
		}
	}
	Lit.Sort([](const TPair<double, UPointLightComponent*>& A, const TPair<double, UPointLightComponent*>& B) { return A.Key < B.Key; });
	const int32 MaxLights = CVarFireFxLights.GetValueOnGameThread();
	for (int32 i = 0; i < Lit.Num(); ++i) Lit[i].Value->SetVisibility(i < MaxLights);
	for (int32 i = Flashes.Num() - 1; i >= 0; --i)
	{
		FFlash& F = Flashes[i];
		const float T = float(Now - F.Start);
		if (T > 0.7f)
		{
			if (UPointLightComponent* L = F.Light.Get()) L->DestroyComponent();
			if (UNiagaraComponent* Fx = F.Fx.Get()) Fx->DestroyComponent();
			Flashes.RemoveAtSwap(i);
			continue;
		}
		if (UNiagaraComponent* Fx = F.Fx.Get(); Fx && T > 0.35f && Fx->IsActive()) Fx->Deactivate();
		if (UPointLightComponent* L = F.Light.Get()) L->SetIntensity(Glow * F.Peak * FMath::Square(1.f - T / 0.7f));
	}
}

void UCEFireSystem::Tick(float DeltaTime)
{
	const double Now = GetWorld()->GetTimeSeconds();
	if (GetWorld()->GetNetMode() != NM_Client) TickServer(Now);
	if (GetWorld()->GetNetMode() != NM_DedicatedServer) TickVisuals(Now, DeltaTime);
	// Cells unloaded: their fuel goes with them.
	for (auto It = Fuel.CreateIterator(); It; ++It) if (!It.Key().IsValid()) It.RemoveCurrent();
}
