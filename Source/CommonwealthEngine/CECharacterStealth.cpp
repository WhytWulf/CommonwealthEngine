// SPDX-License-Identifier: MIT
// Sneaking, as the game plays it: Ctrl toggles it, the body crouches into the graphs' sneak states and moves slower,
// and everyone near has to notice the sneaker before they count as seen. The server keeps how far each NPC and player
// has noticed each sneaking player (sight: line of sight, facing, distance, how lit, how fast they move; hearing: shots
// and footsteps close by), says on the sneaker's HUD how hidden they are (HIDDEN, CAUTION, DETECTED, DANGER), keeps
// NPCs from fighting what they haven't noticed, and tells every machine which players have spotted whom. Players who
// haven't spotted a sneaker see the body as a shimmer (the Stealth Boy's refraction), the rest see it as it is.
#include "CECharacter.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "Components/CapsuleComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/LocalLightComponent.h"
#include "Components/MeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/UObjectIterator.h"

namespace
{
	TAutoConsoleVariable<bool> CVarStealth(TEXT("ce.Stealth"), true, TEXT("Sneaking players must be noticed before NPCs fight them (off: sneaking hides nothing)."));
	TAutoConsoleVariable<float> CVarStealthRate(TEXT("ce.Stealth.Rate"), 1.5f,
		TEXT("How fast sneakers are noticed (per second at full sight); 0: never, large: at once."));
	TAutoConsoleVariable<float> CVarStealthForget(TEXT("ce.Stealth.Forget"), 0.15f, TEXT("How fast noticing fades (per second) when there's little to notice."));
	TAutoConsoleVariable<float> CVarStealthRange(TEXT("ce.Stealth.SightRange"), 3000.f, TEXT("Game units beyond which a sneaker can't be seen."));
	TAutoConsoleVariable<bool> CVarStealthLog(TEXT("ce.Stealth.Log"), false, TEXT("Log who notices sneakers, and how lit they are."));
	TAutoConsoleVariable<bool> CVarShimmer(TEXT("ce.Stealth.Shimmer"), true, TEXT("Sneaking players the local player hasn't spotted are drawn as a shimmer."));
	TAutoConsoleVariable<bool> CVarShimmerAll(TEXT("ce.Stealth.ShimmerAll"), false, TEXT("Test: every sneaking player is drawn as a shimmer, the local one too."));

	constexpr float SneakMoveSpeed = 230.f; // cm/s, the crouched walking speed (CECharacter.cpp)
	constexpr int32 PerceptionIndex = 1, AgilityIndex = 5;

	float Square(float X) { return X * X; }
}

void ACECharacter::SneakPressed()
{
	if (bDead || bNoClip || IsUsingFurniture() || ScriptBlocks(FCEInputDisabled::Sneaking)) return;
	// As the game: the sprint goes on (mods take the key while sprinting: Enhanced Movement's slide).
	if (IsSprintingNow()) return;
	SetSneaking(!GetCharacterMovement()->bWantsToCrouch);
}

void ACECharacter::OnStartCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	RecalculateBaseEyeHeight();
	K2_OnStartCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
}

void ACECharacter::OnEndCrouch(float HalfHeightAdjust, float ScaledHalfHeightAdjust)
{
	RecalculateBaseEyeHeight();
	K2_OnEndCrouch(HalfHeightAdjust, ScaledHalfHeightAdjust);
}

void ACECharacter::SetSneaking(bool bOn)
{
	// The owner's wish travels to the server with its moves (Unreal's crouch flag); NPCs crouch on the server.
	if (bOn) Crouch();
	else UnCrouch();
}

float ACECharacter::GetAwarenessOf(const ACECharacter* Observer) const
{
	if (!IsSneaking()) return 1.f;
	const FAwareness* A = Observer ? Awareness.Find(const_cast<ACECharacter*>(Observer)) : nullptr;
	return A ? (A->bDetected ? 1.f : A->Amount) : 0.f;
}

bool ACECharacter::IsDetectedBy(const ACECharacter* Observer) const
{
	if (!IsSneaking() || !CVarStealth.GetValueOnGameThread()) return true;
	if (!Observer) return false;
	if (HasAuthority())
	{
		const FAwareness* A = Awareness.Find(const_cast<ACECharacter*>(Observer));
		return A && A->bDetected;
	}
	return SpottedBy.Contains(Observer);
}

void ACECharacter::MakeNoise(float Loudness)
{
	if (!HasAuthority()) return;
	NoiseAt = GetWorld()->GetTimeSeconds();
	NoiseLoudness = Loudness;
}

void ACECharacter::Alert(ACECharacter* Observer, float Amount)
{
	if (!HasAuthority() || !Observer || !IsSneaking()) return;
	FAwareness& A = Awareness.FindOrAdd(Observer);
	A.Amount = FMath::Clamp(FMath::Max(A.Amount, Amount), 0.f, 1.f);
	if (A.Amount >= 1.f) A.bDetected = true;
}

float ACECharacter::GetLightLevel(bool bCountOwnLight)
{
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now - LightLevelAt >= 0.5)
	{
		LightLevelAt = Now;
		CachedAmbientLight = AmbientLightLevel();
		// Their own light gives them away (to whoever's looking; a script asking how dark it is here wants the place's).
		CachedLightLevel = bPipboyLight ? 1.f : CachedAmbientLight;
	}
	return bCountOwnLight ? CachedLightLevel : CachedAmbientLight;
}

float ACECharacter::AmbientLightLevel() const
{
	const FVector At = GetActorLocation();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEStealthLight), false, this);
	FCollisionObjectQueryParams Walls(ECC_WorldStatic);
	FHitResult Hit;
	float Level = 0.05f; // never pitch black
	// Daylight (or moonlight) outdoors, a quarter of it in the shade.
	if (const ACEExteriorActor* Ext = Exterior.Get())
	{
		TInlineComponentArray<UDirectionalLightComponent*> Suns(Ext);
		for (const UDirectionalLightComponent* Sun : Suns)
		{
			if (!Sun->IsVisible() || Sun->Intensity <= 0.f) continue;
			const float Day = FMath::Clamp(Sun->Intensity / PI, 0.f, 1.f);
			const FVector ToSun = -Sun->GetForwardVector();
			const bool bShade = GetWorld()->LineTraceSingleByObjectType(Hit, At, At + ToSun * 20000.0, Walls, Params);
			Level = FMath::Max(Level, Day * (bShade ? 0.25f : 1.f));
		}
	}
	// Lamps near enough to reach them, the nearest few that aren't behind a wall.
	TArray<TPair<float, const ULocalLightComponent*>> Near;
	for (TObjectIterator<ULocalLightComponent> It; It; ++It)
	{
		const ULocalLightComponent* L = *It;
		// Not their own (the Pip-Boy light), nor one taken away and waiting to be collected (a light turned off still
		// shows up here, where they stand: it lit them up fully for a moment after the Pip-Boy light went off).
		if (!IsValid(L) || !L->IsRegistered() || L->GetOwner() == this || L->GetWorld() != GetWorld() || !L->IsVisible() || L->Intensity <= 0.f
			|| CarriedLights.Contains(L)) continue;
		const double Radius = L->AttenuationRadius;
		const double D = FVector::Dist(L->GetComponentLocation(), At);
		if (Radius <= 1.0 || D >= Radius) continue;
		const FLinearColor C = L->GetLightColor();
		const float Strength = Square(float(1.0 - D / Radius)) * FMath::Clamp(C.GetLuminance() * 1.5f, 0.2f, 1.f);
		Near.Emplace(Strength, L);
	}
	Near.Sort([](const TPair<float, const ULocalLightComponent*>& A, const TPair<float, const ULocalLightComponent*>& B) { return A.Key > B.Key; });
	float Lamps = 0.f;
	for (int32 i = 0; i < FMath::Min(6, Near.Num()); ++i)
	{
		FCollisionQueryParams LampParams = Params;
		LampParams.AddIgnoredActor(Near[i].Value->GetOwner());
		if (GetWorld()->LineTraceSingleByObjectType(Hit, At, Near[i].Value->GetComponentLocation(), Walls, LampParams)) continue;
		Lamps += Near[i].Key * 1.5f;
	}
	return FMath::Clamp(Level + Lamps, 0.f, 1.f);
}

float ACECharacter::DetectionRate(const ACECharacter& Observer)
{
	const FVector To = GetActorLocation() - Observer.GetActorLocation();
	const float Units = float(To.Size() / CEWorld::UnitsToCm);
	const float Speed = float(GetVelocity().Size2D());
	const float Moving = FMath::Clamp(Speed / SneakMoveSpeed, 0.f, 1.f);
	float Sight = 0.f;
	if (Units < CVarStealthRange.GetValueOnGameThread() && Observer.CanSee(*this))
	{
		// Where they look: a player where they aim, an NPC the way it faces; half as well to the side, hardly behind.
		const FVector Looking = Observer.IsNpc() ? Observer.GetActorForwardVector() : Observer.GetBaseAimRotation().Vector();
		const float Cos = float(FVector::DotProduct(Looking.GetSafeNormal2D(), To.GetSafeNormal2D()));
		const float Facing = Cos > 0.5f ? 1.f : Cos > 0.f ? FMath::Lerp(0.4f, 1.f, Cos / 0.5f) : FMath::Lerp(0.08f, 0.4f, Cos + 1.f);
		const float Near = Square(FMath::Clamp(1.f - Units / CVarStealthRange.GetValueOnGameThread(), 0.f, 1.f));
		const float Lit = 0.15f + 0.85f * GetLightLevel();
		Sight = Facing * Near * Lit * (0.5f + 0.5f * Moving);
	}
	// Heard: a shot carries far, footsteps only close by.
	float Heard = 0.f;
	if (GetWorld()->GetTimeSeconds() - NoiseAt < 1.5) Heard += 2.f * NoiseLoudness * Square(FMath::Clamp(1.f - Units / 2500.f, 0.f, 1.f));
	Heard += 0.4f * Moving * Square(FMath::Clamp(1.f - Units / 500.f, 0.f, 1.f));
	// Agility hides (1: 1.2x as noticeable, 10: 0.75x); Perception notices (5: as is).
	const float Agility = Special.IsValidIndex(AgilityIndex) ? float(Special[AgilityIndex]) : 5.f;
	const float Perception = !Observer.IsNpc() && Observer.Special.IsValidIndex(PerceptionIndex) ? float(Observer.Special[PerceptionIndex]) : 5.f;
	float Rate = CVarStealthRate.GetValueOnGameThread() * (Sight + Heard) * (1.25f - 0.05f * Agility) * (0.5f + 0.1f * Perception);
	// Someone already fighting them looks hard.
	if (Observer.CombatTarget.Get() == this) Rate *= 3.f;
	return Rate;
}

void ACECharacter::TickStealth(double Now)
{
	if (Now < NextStealthAt) return;
	const float Dt = float(FMath::Clamp(Now - (NextStealthAt - 0.2), 0.0, 1.0));
	NextStealthAt = Now + 0.2;
	if (!IsSneaking() || bDead || !CVarStealth.GetValueOnGameThread())
	{
		Awareness.Reset();
		if (SpottedBy.Num()) SpottedBy.Reset();
		if (StealthState) StealthState = 0;
		return;
	}
	const double Range = double(FMath::Max(CVarStealthRange.GetValueOnGameThread(), 2500.f)) * CEWorld::UnitsToCm;
	const float Forget = CVarStealthForget.GetValueOnGameThread();
	TSet<ACECharacter*> Seen;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* O = *It;
		if (O == this || O->bDead || O->bNoClip || FVector::DistSquared(O->GetActorLocation(), GetActorLocation()) > Range * Range) continue;
		Seen.Add(O);
		FAwareness& A = Awareness.FindOrAdd(O);
		const float Rate = DetectionRate(*O);
		const float Before = A.Amount;
		A.Amount = FMath::Clamp(A.Amount + (Rate - Forget) * Dt, 0.f, 1.f);
		const bool bWas = A.bDetected;
		if (A.Amount >= 1.f) A.bDetected = true;
		else if (A.Amount < 0.5f) A.bDetected = false;
		if (CVarStealthLog.GetValueOnGameThread() && (bWas != A.bDetected || FMath::Abs(Before - A.Amount) > 0.05f))
		{
			UE_LOG(LogCEWorld, Log, TEXT("Stealth %s: %s notices %.2f (rate %.2f/s, light %.2f)%s"), *GetScriptReference().ToString(), *O->GetScriptReference().ToString(),
				A.Amount, Rate, CachedLightLevel, bWas != A.bDetected ? (A.bDetected ? TEXT(" - detected") : TEXT(" - lost")) : TEXT(""));
		}
	}
	// Those out of range forget.
	for (auto It = Awareness.CreateIterator(); It; ++It)
	{
		ACECharacter* O = It->Key.Get();
		if (!O || O->bDead) { It.RemoveCurrent(); continue; }
		if (Seen.Contains(O)) continue;
		It->Value.Amount = FMath::Max(0.f, It->Value.Amount - Forget * Dt);
		if (It->Value.Amount < 0.5f) It->Value.bDetected = false;
		if (It->Value.Amount <= 0.f) It.RemoveCurrent();
	}
	// The HUD (NPCs only: other players are company) and who of the players has spotted them.
	uint8 State = 0;
	TArray<TObjectPtr<ACECharacter>> Spotters;
	for (const TPair<TWeakObjectPtr<ACECharacter>, FAwareness>& Pair : Awareness)
	{
		ACECharacter* O = Pair.Key.Get();
		if (!O) continue;
		if (!O->IsNpc())
		{
			if (Pair.Value.bDetected) Spotters.Add(O);
			continue;
		}
		if (Pair.Value.bDetected) State = FMath::Max<uint8>(State, O->CombatTarget.Get() == this ? 3 : 2);
		else if (Pair.Value.Amount >= 0.25f) State = FMath::Max<uint8>(State, 1);
	}
	if (CVarStealthLog.GetValueOnGameThread() && Now >= StealthLogAt)
	{
		StealthLogAt = Now + 2.0;
		FString List;
		for (const TPair<TWeakObjectPtr<ACECharacter>, FAwareness>& Pair : Awareness)
		{
			if (const ACECharacter* O = Pair.Key.Get()) List += FString::Printf(TEXT(" %s=%.2f%s"), *O->GetScriptReference().ToString(), Pair.Value.Amount, Pair.Value.bDetected ? TEXT("!") : TEXT(""));
		}
		UE_LOG(LogCEWorld, Log, TEXT("Stealth %s: state %d, light %.2f, %d near:%s"), *GetScriptReference().ToString(), State, CachedLightLevel, Seen.Num(), *List);
	}
	if (State != StealthState) StealthState = State;
	Spotters.Sort([](const ACECharacter& A, const ACECharacter& B) { return A.GetUniqueID() < B.GetUniqueID(); });
	if (Spotters != SpottedBy) SpottedBy = MoveTemp(Spotters);
}

void ACECharacter::UpdateCloak()
{
	bool bWant = false;
	// Invisible (a Stealth Boy) or see-through (SetAlpha between 0 and 1): a shimmer to everyone, the one it's on too.
	if (!bDead && (bScriptInvisible || (ScriptAlpha > 0.01f && ScriptAlpha < 0.99f))) bWant = true;
	else if (IsSneaking() && !IsNpc() && !bDead && CVarShimmer.GetValueOnGameThread())
	{
		// As the local player sees it: a shimmer, unless they've spotted this sneaker.
		const APlayerController* Local = GetWorld()->GetFirstPlayerController();
		const ACECharacter* Viewer = Local ? Cast<ACECharacter>(Local->GetPawn()) : nullptr;
		if (CVarShimmerAll.GetValueOnGameThread()) bWant = true;
		else if (Viewer && Viewer != this && !IsLocallyControlled()) bWant = CVarStealth.GetValueOnGameThread() && !SpottedBy.Contains(Viewer);
	}
	else if (bLurking && IsNpc() && !bDead && CVarShimmer.GetValueOnGameThread())
	{
		// A creature stalking: a shimmer to players who haven't spotted it (CECharacterAmbush.cpp).
		const APlayerController* Local = GetWorld()->GetFirstPlayerController();
		const ACECharacter* Viewer = Local ? Cast<ACECharacter>(Local->GetPawn()) : nullptr;
		bWant = CVarShimmerAll.GetValueOnGameThread() || (Viewer && !SpottedBy.Contains(Viewer));
	}
	if (!bWant && !bCloaked) return;
	auto IsCloakMaterial = [this](UMaterialInterface* M)
	{
		return M && CloakMaterial && (M == CloakMaterial || M->GetBaseMaterial() == CloakMaterial->GetBaseMaterial());
	};
	if (!bWant)
	{
		// Seen: everything as it was.
		bCloaked = false;
		for (const FCloaked& C : CloakedMeshes)
		{
			UMeshComponent* Part = C.Mesh.Get();
			if (!Part) continue;
			for (int32 Slot = 0; Slot < Part->GetNumMaterials() && Slot < C.Slots.Num(); ++Slot)
			{
				if (IsCloakMaterial(Part->GetMaterial(Slot))) Part->SetMaterial(Slot, C.Slots[Slot].Get());
			}
			Part->SetCastShadow(C.bShadow);
		}
		CloakedMeshes.Reset();
		CloakKeepAlive.Reset();
		return;
	}
	if (!CloakMaterial)
	{
		UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_Stealth.M_CE_Stealth"));
		if (!Base)
		{
			static bool bWarned = false;
			if (!bWarned) UE_LOG(LogCEWorld, Error, TEXT("Base material M_CE_Stealth missing - run Scripts\\CreateMaterials.ps1 -Only M_CE_Stealth"));
			bWarned = true;
			return;
		}
		CloakMaterial = UMaterialInstanceDynamic::Create(Base, this);
	}
	if (!bCloaked) UE_LOG(LogCEWorld, Log, TEXT("Stealth: %s shimmers here"), *GetName());
	bCloaked = true;
	// Every mesh on the body and what it carries; parts made since (a rebuilt body, a weapon drawn) as they come.
	TInlineComponentArray<UMeshComponent*> Meshes(this);
	TArray<AActor*> Attached;
	GetAttachedActors(Attached, true, true);
	for (AActor* A : Attached)
	{
		TInlineComponentArray<UMeshComponent*> Theirs(A);
		Meshes.Append(Theirs);
	}
	CloakedMeshes.RemoveAll([](const FCloaked& C) { return !C.Mesh.IsValid(); });
	for (UMeshComponent* Part : Meshes)
	{
		if (!Part || !Part->IsRegistered() || CloakedMeshes.ContainsByPredicate([Part](const FCloaked& C) { return C.Mesh.Get() == Part; })) continue;
		FCloaked& C = CloakedMeshes.AddDefaulted_GetRef();
		C.Mesh = Part;
		C.bShadow = Part->CastShadow;
		for (int32 Slot = 0; Slot < Part->GetNumMaterials(); ++Slot)
		{
			UMaterialInterface* Was = Part->GetMaterial(Slot);
			C.Slots.Add(Was);
			if (Was) CloakKeepAlive.Add(Was);
			Part->SetMaterial(Slot, CloakMaterial);
		}
		Part->SetCastShadow(false);
	}
}
