// SPDX-License-Identifier: MIT
// NPCs' AI packages: which one applies (the data's schedule and conditions, in the NPC's own priority order), and what
// its current procedure has the NPC do, carried out by the sandbox machinery in CECharacter.cpp.
#include "CECharacter.h"
#include "CEGameState.h"
#include "Components/CapsuleComponent.h"
#include "EngineUtils.h"
#include "Engine/GameInstance.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/Packages.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/Weather.h"

namespace
{
	TAutoConsoleVariable<bool> CVarPackages(TEXT("ce.AI.Packages"), true, TEXT("NPCs follow their AI packages (else they just sandbox round home)."));
	TAutoConsoleVariable<float> CVarPackageHour(TEXT("ce.AI.Hour"), -1.f, TEXT("Game hour packages see (-1: the game's clock)."));

	bool AILog()
	{
		static const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.AI.Log"));
		return Var && Var->GetBool();
	}
	double DefaultRadius()
	{
		static const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.AI.SandboxRadius"));
		return Var ? Var->GetFloat() : 1000.0;
	}
}

void ACECharacter::LoadPackages()
{
	bPackagesLoaded = true;
	AiPackages.Reset();
	ScenePackageCount = AliasPackageCount = 0;
	AliasPackageForms.Reset();
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	// The packages come from a template when the NPC says so (and that may be a leveled list: the same pick as its looks).
	const FFormKey Npc = CEWorld::ResolveNpc(*Data, ActorBase.ToKey(), FNpcInfo::UseAIPackages, GetTypeHash(ActorReference.ToKey()), GetListLevel());
	FRecordData Record;
	FNpcInfo Info;
	if (!Data->GetDatabase().Read(Npc, Record, Error) || !CEData::DecodeNpc(Record, Info)) return;
	for (const FFormKey& Package : Info.Packages)
	{
		FPackageInfo P;
		FString Why;
		if (CEData::ResolvePackage(Data->GetDatabase(), Package, P, &Why)) AiPackages.Add(MoveTemp(P));
		else if (AILog()) UE_LOG(LogCEWorld, Warning, TEXT("AI %s: package %s: %s"), *ActorReference.ToKey().ToString(), *Package.ToString(), *Why);
	}
	// Then its default package list (DPLT, from the template when it says so): what it falls back on when none of its
	// own applies - the game's master package (ambushers sit in their ambush furniture, patrollers patrol, the rest
	// sandbox). Nested lists are followed.
	const FFormKey ListNpc = CEWorld::ResolveNpc(*Data, ActorBase.ToKey(), FNpcInfo::UseDefaultPackageList, GetTypeHash(ActorReference.ToKey()), GetListLevel());
	FRecordData ListRecord;
	FNpcInfo ListInfo;
	if (Data->GetDatabase().Read(ListNpc, ListRecord, Error) && CEData::DecodeNpc(ListRecord, ListInfo) && !ListInfo.DefaultPackageList.IsNull())
	{
		TArray<FFormKey> Pending = { ListInfo.DefaultPackageList };
		TSet<FFormKey> Seen;
		while (Pending.Num() && Seen.Num() < 64)
		{
			const FFormKey Form = Pending.Pop(EAllowShrinking::No);
			if (Seen.Contains(Form)) continue;
			Seen.Add(Form);
			FRecordData R;
			if (!Data->GetDatabase().Read(Form, R, Error)) continue;
			if (R.Type == CEData::MakeTag("FLST"))
			{
				TArray<FFormKey> Entries;
				CEData::DecodeFormList(R, Entries);
				for (int32 i = Entries.Num() - 1; i >= 0; --i) Pending.Add(Entries[i]); // in order
				continue;
			}
			FPackageInfo P;
			FString Why;
			if (CEData::ResolvePackage(Data->GetDatabase(), Form, P, &Why)) AiPackages.Add(MoveTemp(P));
			else if (AILog()) UE_LOG(LogCEWorld, Warning, TEXT("AI %s: default package %s: %s"), *ActorReference.ToKey().ToString(), *Form.ToString(), *Why);
		}
	}
	if (AILog())
	{
		FString Names;
		for (const FPackageInfo& P : AiPackages) Names += P.EditorId + TEXT(" ");
		UE_LOG(LogCEWorld, Log, TEXT("AI %s (%s): %d packages: %s"), *ActorReference.ToKey().ToString(), *EditorIdOf(ActorBase.ToKey()), AiPackages.Num(), *Names);
	}
}

bool ACECharacter::ConditionsHold(TConstArrayView<FCondition> Conditions)
{
	if (Conditions.IsEmpty()) return true;
	// The body answers what it knows (its sitting, keywords, health...); quest stages, aliases, globals and the rest go
	// to the scripts' conditions. Functions neither knows count as holding.
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
	{
		return Scripts->OwnerConditionsHold(Conditions, GetScriptReference(), true, [this](const FCondition& C) { return BodyConditionValue(C); });
	}
	return CEData::EvaluateConditions(Conditions, [&](const FCondition& C) { return ConditionValue(C); }, [](const FFormKey&) { return 0.f; });
}

bool ACECharacter::FindPlacedReference(const FFormKey& Reference, FTransform& OutTransform, FFormKey* OutBase, uint32* OutType) const
{
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->FindReference(Reference, OutTransform, OutBase, OutType)) return true;
	}
	return false;
}

void ACECharacter::RefreshAliasPackages()
{
	// What its quest aliases give it, after any scene's and before its own: changed when it's put in (or let out of)
	// an alias, or a quest starts or stops.
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts || !IsNpc()) return;
	const TArray<FFormKey> Now = Scripts->GetAliasPackages(GetScriptReference());
	if (Now == AliasPackageForms) return;
	AliasPackageForms = Now;
	AiPackages.RemoveAt(ScenePackageCount, FMath::Clamp(AliasPackageCount, 0, AiPackages.Num() - ScenePackageCount));
	AliasPackageCount = 0;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	for (int32 i = 0; Data && i < Now.Num(); ++i)
	{
		FPackageInfo P;
		if (CEData::ResolvePackage(Data->GetDatabase(), Now[i], P)) AiPackages.Insert(MoveTemp(P), ScenePackageCount + AliasPackageCount++);
	}
	ActivePackage = -2;
	PackageCheckAt = 0.0;
	if (AILog())
	{
		FString Names;
		for (int32 i = 0; i < AliasPackageCount; ++i) Names += AiPackages[ScenePackageCount + i].EditorId + TEXT(" ");
		UE_LOG(LogCEWorld, Log, TEXT("AI %s: %d alias packages: %s"), *ActorReference.ToKey().ToString(), AliasPackageCount, *Names);
	}
}

void ACECharacter::SetScenePackages(const TArray<FFormKey>& Packages)
{
	if (!bPackagesLoaded) LoadPackages();
	AiPackages.RemoveAt(0, FMath::Min(ScenePackageCount, AiPackages.Num()));
	ScenePackageCount = 0;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	for (int32 i = 0; Data && i < Packages.Num(); ++i)
	{
		FPackageInfo P;
		if (CEData::ResolvePackage(Data->GetDatabase(), Packages[i], P)) AiPackages.Insert(MoveTemp(P), ScenePackageCount++);
	}
	// Choose again now.
	ActivePackage = -2;
	PackageCheckAt = 0.0;
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: %d scene packages"), *ActorReference.ToKey().ToString(), ScenePackageCount);
}

bool ACECharacter::MoveToPackageLocation()
{
	if (!AiPackages.IsValidIndex(ActivePackage)) return false;
	const FPackageInfo& P = AiPackages[ActivePackage];
	for (const FPackageInput& In : P.Inputs)
	{
		FVector Centre;
		double Radius = 0.0;
		if (In.Location.Type == FPackageLocation::None || !ResolveLocation(In.Location, Centre, Radius, P.OwnerQuest)) continue;
		const double HalfHeight = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		TeleportTo(Centre + FVector(0.0, 0.0, HalfHeight + 2.0), GetActorRotation());
		return true;
	}
	return false;
}

bool ACECharacter::ResolveLocation(const FPackageLocation& L, FVector& OutCentre, double& OutRadius, const FFormKey& Quest) const
{
	OutRadius = L.Radius > 0 ? L.Radius * CEWorld::UnitsToCm : DefaultRadius();
	OutCentre = SandboxHome;
	switch (L.Type)
	{
	case FPackageLocation::Reference:
	{
		FTransform Where;
		if (!FindPlacedReference(L.Form, Where)) return false; // somewhere not loaded (another cell): not here, not yet
		OutCentre = Where.GetLocation();
		if (L.Radius <= 0) OutRadius = 200.0;
		return true;
	}
	case FPackageLocation::Cell:
		// The whole cell, if it's one that's loaded.
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
		{
			if (It->GetCell() == L.Form)
			{
				if (L.Radius <= 0) OutRadius = 5000.0;
				return true;
			}
		}
		return false;
	case FPackageLocation::NearPackageStart:
		OutCentre = PackageStartLocation;
		return true;
	case FPackageLocation::NearSelf:
		OutCentre = GetActorLocation();
		return true;
	case FPackageLocation::EditorLocationCell:
		// The cell it was placed in (it was spawned with it loaded): all of it.
		if (L.Radius <= 0) OutRadius = 5000.0;
		return true;
	case FPackageLocation::RefAlias:
	{
		// What the owning quest's alias holds: a character where it stands, else a placed reference.
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const FFormKey Held = Scripts ? Scripts->GetAliasReference(Quest, int32(L.Value)) : FFormKey();
		if (Held.IsNull()) return false;
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
		{
			if (It->GetScriptReference() == Held)
			{
				OutCentre = It->GetActorLocation();
				if (L.Radius <= 0) OutRadius = 150.0;
				return true;
			}
		}
		FTransform Where;
		if (!FindPlacedReference(Held, Where)) return false;
		OutCentre = Where.GetLocation();
		if (L.Radius <= 0) OutRadius = 150.0;
		return true;
	}
	case FPackageLocation::LocationAlias:
	case FPackageLocation::RefCollectionAlias:
		return false; // a location (or collection): not placed here
	default:
		return true; // near where it was placed (editor location, linked reference, object or keyword nearby)
	}
}

void ACECharacter::TickPackages(double Now)
{
	if (!bPackagesLoaded) LoadPackages();
	if (Now >= PackageCheckAt)
	{
		RefreshAliasPackages();
		PackageCheckAt = Now + 5.0;
		float Hour = CVarPackageHour.GetValueOnGameThread();
		if (Hour < 0.f)
		{
			const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
			Hour = State ? State->GetGameHour() : 12.f;
		}
		int32 Chosen = INDEX_NONE;
		if (CVarPackages.GetValueOnGameThread())
		{
			for (int32 i = 0; i < AiPackages.Num() && Chosen == INDEX_NONE; ++i)
			{
				const FPackageInfo& P = AiPackages[i];
				if (!P.IsScheduled(Hour) || !ConditionsHold(P.Conditions)) continue;
				// Where it happens has to be somewhere loaded (packages elsewhere wait for travel between cells).
				const FPackageInput* Location = P.FindInput(TEXT("Location"));
				FVector Centre;
				double Radius;
				if (Location && Location->Location.Type != FPackageLocation::None && !ResolveLocation(Location->Location, Centre, Radius, P.OwnerQuest)) continue;
				Chosen = i;
			}
		}
		if (Chosen != ActivePackage)
		{
			ActivePackage = Chosen;
			PackageStartLocation = GetActorLocation();
			if (Chosen != INDEX_NONE) PackageRunner.Start(AiPackages[Chosen], [this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
			else PackageRunner.Reset();
			SetUpProcedure = -2;
			if (AILog())
			{
				UE_LOG(LogCEWorld, Log, TEXT("AI %s: package %s (hour %.1f)"), *ActorReference.ToKey().ToString(),
					Chosen != INDEX_NONE ? *AiPackages[Chosen].EditorId : TEXT("(none: sandbox round home)"), Hour);
			}
		}
	}
	if (SetUpProcedure != (ActivePackage == INDEX_NONE ? -1 : PackageRunner.GetCurrent())) SetUpActivity();
}

void ACECharacter::EvaluatePackageNow()
{
	if (!HasAuthority() || !IsNpc()) return;
	// Picked again on the next tick, and the tree walked from the top even if it's the same package: a branch whose
	// conditions no longer hold (an ambusher whose aggression went up) gives way to the next.
	PackageCheckAt = 0.0;
	ActivePackage = -2;
}

void ACECharacter::CompleteProcedure()
{
	if (ActivePackage == INDEX_NONE) return;
	PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
	SetUpActivity();
}

void ACECharacter::SetUpActivity()
{
	const EActivity Was = Activity;
	const TArray<FFormKey> WasTargets = ActivityTargets;
	const FFormKey WasBase = ActivityTargetBase;
	// Procedures that are done as soon as they start (doors, head tracking): straight on to the next. Bounded.
	for (int32 Guard = 0; Guard < 16; ++Guard)
	{
		Activity = EActivity::Sandbox;
		ActivityCentre = SandboxHome;
		ActivityRadius = DefaultRadius();
		bAllowSitting = bAllowIdleMarkers = true;
		bAllowBeds = false;
		ActivityTargets.Reset();
		ActivityTargetBase = FFormKey();
		bActivityStays = false;
		if (ActivePackage == INDEX_NONE)
		{
			SetUpProcedure = -1;
			break;
		}
		SetUpProcedure = PackageRunner.GetCurrent();
		const FPackageInfo& P = AiPackages[ActivePackage];
		const FPackageBranch* B = PackageRunner.GetCurrentProcedure();
		if (!B)
		{
			// Done: stay put until the package changes.
			Activity = EActivity::Wait;
			break;
		}
		// The procedure's inputs: where (a location), what (a target), and flags by name.
		const FPackageLocation* Location = nullptr;
		const FPackageTarget* Target = nullptr;
		for (const int32 Index : B->Inputs)
		{
			const FPackageInput* In = P.FindInput(Index);
			if (!In) continue;
			if (!Location && In->Location.Type != FPackageLocation::None) Location = &In->Location;
			if (!Target && In->Target.Type != FPackageTarget::None) Target = &In->Target;
		}
		if (Location) ResolveLocation(*Location, ActivityCentre, ActivityRadius, P.OwnerQuest);
		auto Flag = [&](const TCHAR* Name, bool bDefault)
		{
			const FPackageInput* In = P.FindInput(Name);
			return In ? In->Integer != 0 : bDefault;
		};
		const FString& Name = B->Procedure;
		bForceGreetOnArrival = false;
		bPatrolOnArrival = false;
		// The package's preferred speed (0 walk, 1 jog, 2 run, 3 fast walk) for getting where it's going.
		static constexpr float Paces[4] = { 0.28f, 0.65f, 1.f, 0.42f };
		TravelPace = Paces[FMath::Min<int32>(P.Speed, 3)];
		if (Name == TEXT("UnlockDoors") || Name == TEXT("LockDoors") || Name == TEXT("Headtrack") || Name == TEXT("KeepAnEyeOn"))
		{
			PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
			continue;
		}
		if (Name == TEXT("Sandbox") || Name == TEXT("Patrol"))
		{
			// A patrol starts at its marker (its target, a single reference): there first, then round it. (Following
			// the markers' linked chain isn't modelled yet.)
			FTransform Start;
			if (Name == TEXT("Patrol") && Target && Target->Type == FPackageTarget::Reference && !Target->Form.IsNull() && FindPlacedReference(Target->Form, Start))
			{
				ActivityCentre = Start.GetLocation();
				ActivityRadius = 400.0;
				if (FVector::Dist2D(GetActorLocation(), ActivityCentre) > ActivityRadius)
				{
					Activity = EActivity::Travel;
					bPatrolOnArrival = true;
					break;
				}
			}
			Activity = EActivity::Sandbox;
			bAllowSitting = Flag(TEXT("Allow Sitting"), true);
			bAllowIdleMarkers = Flag(TEXT("Allow Idle Markers"), true);
			bAllowBeds = Flag(TEXT("Allow Sleeping"), false) && Flag(TEXT("Allow Special Furniture"), false);
		}
		else if (Name == TEXT("Travel"))
		{
			if (!Location || FVector::Dist2D(GetActorLocation(), ActivityCentre) <= FMath::Max(ActivityRadius, 150.0))
			{
				// Already there (or nowhere to go).
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			Activity = EActivity::Travel;
		}
		else if (Name == TEXT("ForceGreet"))
		{
			// Up to whom it's to talk to (the player: the nearest one), then a greeting; the procedure's done when
			// it's said.
			ForceGreetTarget = FindForceGreetTarget(Target, P.OwnerQuest);
			if (!ForceGreetTarget.IsValid())
			{
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			ActivityCentre = ForceGreetTarget->GetActorLocation();
			ActivityRadius = 120.0;
			if (FVector::Dist2D(GetActorLocation(), ActivityCentre) <= 200.0)
			{
				Activity = EActivity::Wait;
				StartForceGreet();
			}
			else
			{
				Activity = EActivity::Travel;
				bForceGreetOnArrival = true;
			}
		}
		else if (Name == TEXT("Sit") || Name == TEXT("Sleep") || Name == TEXT("UseIdleMarker"))
		{
			Activity = EActivity::UseTarget;
			bActivityStays = Name != TEXT("UseIdleMarker");
			bAllowBeds = Name == TEXT("Sleep");
			bAllowSitting = Name != TEXT("UseIdleMarker");
			bAllowIdleMarkers = Name == TEXT("UseIdleMarker");
			if (Target && Target->Type == FPackageTarget::Reference && !Target->Form.IsNull()) ActivityTargets.Add(Target->Form);
			else if (Target && Target->Type == FPackageTarget::LinkedReference)
			{
				// Its own linked reference (keyworded or not): the cryo dead's own pods.
				const FFormKey Linked = GetLinkedReference(Target->Form);
				if (!Linked.IsNull()) ActivityTargets.Add(Linked);
			}
			else if (Target && Target->Type == FPackageTarget::ObjectId && !Target->Form.IsNull()) ActivityTargetBase = Target->Form;
			else if (Location && Location->Type == FPackageLocation::Reference) ActivityTargets.Add(Location->Form);
			// Otherwise: any free one of the kind within the location.
		}
		else if (Name == TEXT("Follow") || Name == TEXT("Escort") || Name == TEXT("Accompany") || Name == TEXT("FollowTo"))
		{
			// After whom it follows (the player: the nearest one), keeping near them, hurrying when left behind.
			FollowTarget = FindForceGreetTarget(Target, P.OwnerQuest);
			if (!FollowTarget.IsValid())
			{
				Activity = EActivity::Wait;
				break;
			}
			Activity = EActivity::Follow;
			FollowNear = 250.0;
		}
		else
		{
			// Not modelled yet (patrol, guard, eat, weapons...): stand where it is.
			Activity = EActivity::Wait;
		}
		break;
	}
	const bool bChanged = Was != Activity || WasTargets != ActivityTargets || WasBase != ActivityTargetBase || Activity == EActivity::Travel;
	if (bChanged)
	{
		// Drop what it was doing for the new activity (a seat it may keep if it's still what it's for).
		if (Sandbox == ESandbox::Walking) { Sandbox = ESandbox::Waiting; SandboxTarget = FFormKey(); }
		if (Sandbox == ESandbox::Using && !(Activity == EActivity::Sandbox && Was == EActivity::Sandbox))
		{
			if (SandboxType == CEData::MakeTag("FURN")) { if (FurnitureState == EFurnitureState::Seated) LeaveFurniture(); }
			else { PlayIdle(FString()); Sandbox = ESandbox::Waiting; SandboxTarget = FFormKey(); }
		}
		if (Sandbox == ESandbox::Waiting) SandboxUntil = FMath::Min(SandboxUntil, GetWorld()->GetTimeSeconds() + 1.0);
	}
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: %s"), *ActorReference.ToKey().ToString(), *DescribeActivity());
	// Loaded in the middle of it: already in the furniture its package names (as the game places them), not walking there.
	if (!bFirstActivitySet)
	{
		bFirstActivitySet = true;
		SnapIntoActivityTarget();
	}
}

FFormKey ACECharacter::GetLinkedReference(const FFormKey& Keyword) const
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData R;
	if (!Data || ActorReference.ToKey().IsNull() || !Data->GetDatabase().Read(ActorReference.ToKey(), R, Error)) return FFormKey();
	const uint32 LinkTag = R.Count(CEData::MakeTag("XLKR")) > 0 ? CEData::MakeTag("XLKR") : CEData::MakeTag("LNKR");
	for (int32 i = 0; i < R.Count(LinkTag); ++i)
	{
		const TConstArrayView<uint8> B = R.Get(LinkTag, i);
		if (B.Num() < 8) continue;
		uint32 K = 0, To = 0;
		FMemory::Memcpy(&K, B.GetData(), 4);
		FMemory::Memcpy(&To, B.GetData() + 4, 4);
		if ((K ? R.ResolveFormId(K) : FFormKey()) == Keyword && To) return R.ResolveFormId(To);
	}
	return FFormKey();
}

bool ACECharacter::SnapIntoActivityTarget()
{
	if (Activity != EActivity::UseTarget || ActivityTargets.Num() != 1 || IsUsingFurniture() || bDead) return false;
	FTransform Transform;
	FFormKey Base;
	uint32 Type = 0;
	if (!FindPlacedReference(ActivityTargets[0], Transform, &Base, &Type) || Type != CEData::MakeTag("FURN")) return false;
	if (!UseFurnitureReference(ActivityTargets[0])) return false;
	Sandbox = ESandbox::Using;
	SandboxTarget = ActivityTargets[0];
	SandboxBase = Base;
	SandboxType = Type;
	SandboxTransform = Transform;
	SandboxUntil = bActivityStays ? GetWorld()->GetTimeSeconds() + 1e9 : GetWorld()->GetTimeSeconds() + 30.0;
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: starts in %s"), *ActorReference.ToKey().ToString(), *ActivityTargets[0].ToString());
	return true;
}

TWeakObjectPtr<ACECharacter> ACECharacter::FindForceGreetTarget(const FPackageTarget* Target, const FFormKey& Quest) const
{
	// Whom it names: a placed actor, its linked reference (a herd's leader), what a quest alias holds. The players
	// only when it names the player or nobody: someone named who isn't about is followed by nobody (a radstag whose
	// herd leader is gone doesn't take up with the player instead).
	const FFormKey Player(FName(TEXT("Fallout4.esm")), 0x14);
	FFormKey Named;
	if (Target)
	{
		switch (Target->Type)
		{
		case FPackageTarget::Reference: Named = Target->Form; break;
		case FPackageTarget::LinkedReference: Named = GetLinkedReference(Target->Form); if (Named.IsNull()) return nullptr; break;
		case FPackageTarget::RefAlias:
		{
			const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			Named = Scripts ? Scripts->GetAliasReference(Quest, int32(Target->Value)) : FFormKey();
			if (Named.IsNull()) return nullptr;
			break;
		}
		case FPackageTarget::None: break;
		default: return nullptr; // (an object of a kind, a keyword, itself: not someone to follow)
		}
	}
	if (!Named.IsNull() && Named != Player)
	{
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
		{
			if (*It != this && (It->GetActorReference() == Named || It->GetScriptReference() == Named)) return It->IsDead() ? nullptr : *It;
		}
		return nullptr;
	}
	ACECharacter* Best = nullptr;
	double BestDistance = TNumericLimits<double>::Max();
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (It->IsNpc() || It->IsDead()) continue;
		const double D = FVector::DistSquared(It->GetActorLocation(), GetActorLocation());
		if (D < BestDistance) { BestDistance = D; Best = *It; }
	}
	return Best;
}

void ACECharacter::StartForceGreet()
{
	bForceGreetOnArrival = false;
	if (ACECharacter* Who = ForceGreetTarget.Get())
	{
		const FVector To = Who->GetActorLocation() - GetActorLocation();
		SetActorRotation(FRotator(0.0, To.Rotation().Yaw, 0.0));
	}
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const int32 Procedure = PackageRunner.GetCurrent();
	TWeakObjectPtr<ACECharacter> Self(this);
	auto Done = [Self, Procedure]()
	{
		// Said: on with the package (if it's still at this step).
		if (ACECharacter* Me = Self.Get(); Me && Me->PackageRunner.GetCurrent() == Procedure) Me->CompleteProcedure();
	};
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: force greets %s"), *ActorReference.ToKey().ToString(), ForceGreetTarget.IsValid() ? *ForceGreetTarget->GetName() : TEXT("nobody"));
	if (!Scripts || !Scripts->Greet(GetScriptReference(), Done)) Done();
}

FString ACECharacter::DescribeActivity() const
{
	const FPackageBranch* B = ActivePackage != INDEX_NONE ? PackageRunner.GetCurrentProcedure() : nullptr;
	const TCHAR* Names[] = { TEXT("sandbox"), TEXT("travel"), TEXT("use target"), TEXT("wait"), TEXT("follow") };
	return FString::Printf(TEXT("%s%s%s: %s round (%.0f %.0f) within %.0f cm, pace %.2f%s%s"),
		ActivePackage != INDEX_NONE ? *AiPackages[ActivePackage].EditorId : TEXT("default"), B ? TEXT(" / ") : TEXT(""), B ? *B->Procedure : TEXT(""),
		Names[int32(Activity)], ActivityCentre.X / CEWorld::UnitsToCm, -ActivityCentre.Y / CEWorld::UnitsToCm, ActivityRadius, TravelPace,
		ActivityTargets.Num() ? *FString::Printf(TEXT(", target %s"), *ActivityTargets[0].ToString()) : TEXT(""),
		ActivityTargetBase.IsNull() ? TEXT("") : *FString::Printf(TEXT(", any %s"), *ActivityTargetBase.ToString()));
}
