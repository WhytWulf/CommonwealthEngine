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
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEShotEffects.h"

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

void ACECharacter::GetIntoOwnPowerArmor(const FCEGameData& Data)
{
	// An NPC with a power armour frame of its own (PFRN: the prologue's soldiers at the vault gate, Brotherhood knights)
	// starts in it: a frame made from it (its pieces rolled from the frame's contents) and stepped into, once (the
	// scripts' state keeps that, and whether it later got out).
	if (!HasAuthority() || !IsNpc() || bDead) return;
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FFormKey Self = GetScriptReference();
	if (!Scripts || Self.IsNull()) return;
	const FFormKey Npc = CEWorld::ResolveNpc(Data, ActorBase.ToKey(), FNpcInfo::UseInventory, GetTypeHash(ActorReference.ToKey()), GetListLevel());
	FRecordData Record;
	FString Error;
	FFormKey Frame;
	for (const FFormKey& Form : { Npc, ActorBase.ToKey() })
	{
		if (Frame.IsNull() && !Form.IsNull() && Data.GetDatabase().Read(Form, Record, Error)) Frame = Record.GetFormKey(CEData::MakeTag("PFRN"));
	}
	if (Frame.IsNull() || !CEWorld::IsPowerArmorFurniture(Data, Frame)) return;
	Scripts->GiveOwnPowerArmor(Self, Frame);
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
	GetIntoOwnPowerArmor(*Data);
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

bool ACECharacter::FindPackageReference(const FFormKey& Reference, FTransform& OutTransform, FFormKey* OutBase, uint32* OutType) const
{
	if (FindPlacedReference(Reference, OutTransform, OutBase, OutType)) return true;
	// One made or put down since (a frame the player stepped out of, something dropped): where the scripts have it.
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FPlacement At;
	if (!Scripts || Reference.IsNull() || Scripts->IsDisabled(Reference) || !Scripts->FindReference(Reference, At)) return false;
	OutTransform = FTransform(Scripts->ToUnrealAt(Reference, At.Position));
	const FFormKey Base = Scripts->ReferenceBase(Reference);
	if (OutBase) *OutBase = Base;
	if (OutType)
	{
		const TSharedPtr<const FCEGameData> Data = Scripts->GameData();
		FRecordData R;
		FString Error;
		*OutType = Data && Data->GetDatabase().Read(Base, R, Error) ? R.Type : 0;
	}
	return true;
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
	if (ScriptPathDone) EndScriptPath(false);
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
		// A character (the player: Codsworth greets them once within 225 units), where it stands.
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
		{
			if (It->GetScriptReference() != L.Form) continue;
			OutCentre = It->GetActorLocation();
			if (L.Radius <= 0) OutRadius = 200.0;
			return true;
		}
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
	case FPackageLocation::NearLinkedReference:
	{
		// Its linked reference (by the keyword; scripts can relink it): the prologue's neighbours each stand at their
		// marker on the vault lift. Not where it was placed.
		const FFormKey Linked = GetLinkedReference(L.Form);
		if (Linked.IsNull()) return true; // nothing linked: about where it was placed
		FTransform Where;
		if (!FindPlacedReference(Linked, Where)) return false; // not loaded yet
		OutCentre = Where.GetLocation();
		if (L.Radius <= 0) OutRadius = 200.0;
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
			FoundLists.Reset();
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
	// Packages flagged Weapon Drawn (the vault gate's soldiers, minigun out) hold it out; Weapons Unequipped ones away.
	{
		constexpr uint32 PackageWeaponsUnequipped = 0x00200000, PackageWeaponDrawn = 0x00800000;
		const uint32 Flags = AiPackages.IsValidIndex(ActivePackage) ? AiPackages[ActivePackage].Flags : 0;
		const bool bFree = !IsDead() && !IsUsingFurniture() && !GetCombatTarget();
		if ((Flags & PackageWeaponDrawn) && bFree && !GetEquippedWeapon().IsNull())
		{
			if (!IsWeaponDrawn())
			{
				SetWeaponDrawn(true);
				bPackageDrewWeapon = true;
			}
		}
		else if (bPackageDrewWeapon || (Flags & PackageWeaponsUnequipped))
		{
			if (bFree && IsWeaponDrawn()) SetWeaponDrawn(false);
			bPackageDrewWeapon = false;
		}
	}
	// A stacked branch runs whichever of its children can now (Codsworth patrols his hedges until the player comes
	// near, then goes to greet them): looked at again each second, switched when another would run.
	// (Only while it runs one: a stacked branch that's done stays done; the gate soldiers' restarted every second.)
	if (AiPackages.IsValidIndex(ActivePackage) && PackageRunner.HasStacked() && PackageRunner.GetStackedChoice() != INDEX_NONE && Now >= StackedCheckAt)
	{
		StackedCheckAt = Now + 1.0;
		FCEPackageRunner Probe;
		Probe.Start(AiPackages[ActivePackage], [this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
		// (Each stacked branch on the way down: one inside another switches while the outer one stays.)
		if (Probe.GetStackedChoices() != PackageRunner.GetStackedChoices())
		{
			if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: %s: its stacked branch moves from %d to %d (procedure %d to %d)"), *ActorReference.ToKey().ToString(),
				*AiPackages[ActivePackage].EditorId, PackageRunner.GetStackedChoice(), Probe.GetStackedChoice(), PackageRunner.GetCurrent(), Probe.GetCurrent());
			PackageRunner.Start(AiPackages[ActivePackage], [this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
			SetUpProcedure = -2;
		}
	}
	if (SetUpProcedure != (ActivePackage == INDEX_NONE ? -1 : PackageRunner.GetCurrent())) SetUpActivity();
	// A procedure that lasts a while (a meal): over.
	else if (PackagePatrol.ResumeAt > 0.0 && Now >= PackagePatrol.ResumeAt && PackagePatrol.Package == ActivePackage && PackagePatrol.Node == SetUpProcedure)
	{
		ContinuePatrol();
	}
	else if (ProcedureEndsAt > 0.0 && Now >= ProcedureEndsAt)
	{
		ProcedureEndsAt = 0.0;
		CompleteProcedure();
	}
}

void ACECharacter::EvaluatePackageNow()
{
	if (!HasAuthority() || !IsNpc()) return;
	// Picked again on the next tick, and the tree walked from the top even if it's the same package: a branch whose
	// conditions no longer hold (an ambusher whose aggression went up) gives way to the next.
	PackageCheckAt = 0.0;
	ActivePackage = -2;
}

void ACECharacter::DebugRunPackage(const FPackageInfo& Package)
{
	if (!bPackagesLoaded) LoadPackages();
	AiPackages.Insert(Package, 0);
	++ScenePackageCount;
	ActivePackage = -2;
	PackageCheckAt = 0.0;
}

static const TCHAR* ScriptPathPackage = TEXT("CE_PathToReference");

bool ACECharacter::PathToReference(const FFormKey& Target, float WalkRunPercent, TFunction<void(bool)> OnDone)
{
	FTransform Where;
	if (!HasAuthority() || IsDead() || Target.IsNull() || !FindPackageReference(Target, Where)) return false;
	if (ScriptPathDone) EndScriptPath(false);
	if (!bPackagesLoaded) LoadPackages();
	// A package of one Travel step to the reference, at the pace asked for (walk, fast walk, jog, run).
	FPackageInfo P;
	P.EditorId = ScriptPathPackage;
	P.Speed = WalkRunPercent < 0.35f ? 0 : WalkRunPercent < 0.6f ? 3 : WalkRunPercent < 0.9f ? 1 : 2;
	FPackageBranch& Root = P.Tree.AddDefaulted_GetRef();
	Root.Type = TEXT("Sequence");
	Root.ChildCount = 1;
	FPackageBranch& Step = P.Tree.AddDefaulted_GetRef();
	Step.Type = TEXT("Procedure");
	Step.Procedure = TEXT("Travel");
	FPackageInput& In = P.Inputs.AddDefaulted_GetRef();
	In.Index = 0;
	In.Type = TEXT("Location");
	In.Location.Type = FPackageLocation::Reference;
	In.Location.Form = Target;
	In.Location.Radius = 100;
	P.InputNames.Add(0, TEXT("Location"));
	Step.Inputs.Add(0);
	AiPackages.Insert(MoveTemp(P), 0);
	++ScenePackageCount;
	ScriptPathDone = MoveTemp(OnDone);
	ScriptPathGivesUpAt = GetWorld()->GetTimeSeconds() + 120.0;
	ActivePackage = -2;
	PackageCheckAt = 0.0;
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: script path to %s"), *ActorReference.ToKey().ToString(), *Target.ToString());
	return true;
}

void ACECharacter::EndScriptPath(bool bArrived)
{
	const int32 At = AiPackages.IndexOfByPredicate([](const FPackageInfo& P) { return P.EditorId == ScriptPathPackage; });
	if (At != INDEX_NONE)
	{
		AiPackages.RemoveAt(At);
		if (At < ScenePackageCount) --ScenePackageCount;
		ActivePackage = -2;
		PackageCheckAt = 0.0;
	}
	TFunction<void(bool)> Done = MoveTemp(ScriptPathDone);
	ScriptPathDone = nullptr;
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: script path %s"), *ActorReference.ToKey().ToString(), bArrived ? TEXT("arrived") : TEXT("given up"));
	if (Done) Done(bArrived);
}

void ACECharacter::CompleteProcedure()
{
	if (!AiPackages.IsValidIndex(ActivePackage)) return;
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
		ArriveThen = EArrive::Complete;
		ProcedureEndsAt = 0.0;
		bKeepSeat = false;
		ActivateTarget = FFormKey();
		if (!AiPackages.IsValidIndex(ActivePackage))
		{
			// None, or about to be picked again (-2, EvaluatePackageNow: a greeting that ends sets up straight away).
			SetUpProcedure = -1;
			break;
		}
		SetUpProcedure = PackageRunner.GetCurrent();
		const FPackageInfo& P = AiPackages[ActivePackage];
		const FPackageBranch* B = PackageRunner.GetCurrentProcedure();
		if (!B)
		{
			// A script's path: there (the script goes on, the package goes).
			if (P.EditorId == ScriptPathPackage)
			{
				EndScriptPath(true);
				SetUpProcedure = -1;
				break;
			}
			// Done: stay put until the package changes.
			Activity = EActivity::Wait;
			break;
		}
		if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: %s step %d: %s"), *ActorReference.ToKey().ToString(), *P.EditorId, SetUpProcedure, *B->Procedure);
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
		// An object list (what an earlier Find found, or what this one fills).
		int32 ListInput = INDEX_NONE;
		for (const int32 Index : B->Inputs)
		{
			if (const FPackageInput* In = P.FindInput(Index); In && In->Type == TEXT("ObjectList")) { ListInput = Index; break; }
		}
		const TArray<FFormKey>* Found = ListInput != INDEX_NONE && B->Procedure != TEXT("Find") ? FoundLists.Find(ListInput) : nullptr;
		// A place to go or keep about that's what was found (the nearest of it), when nothing else says where.
		FVector FoundAt = FVector::ZeroVector;
		bool bFoundPlace = false;
		if (Found && Found->Num())
		{
			FTransform Where;
			for (const FFormKey& Ref : *Found)
			{
				if (FindPackageReference(Ref, Where)) { FoundAt = Where.GetLocation(); bFoundPlace = true; break; }
			}
		}
		if (!Location && bFoundPlace)
		{
			ActivityCentre = FoundAt;
			ActivityRadius = 300.0;
		}
		auto Flag = [&](const TCHAR* Name, bool bDefault)
		{
			const FPackageInput* In = P.FindInput(Name);
			return In ? In->Integer != 0 : bDefault;
		};
		// A number input, by the first of its names the package has (templates name the same thing differently).
		auto Number = [&](std::initializer_list<const TCHAR*> Names, float Default)
		{
			for (const TCHAR* N : Names)
			{
				if (const FPackageInput* In = P.FindInput(FString(N))) return In->Type == TEXT("Float") ? In->Number : float(In->Integer);
			}
			return Default;
		};
		const double Now = GetWorld()->GetTimeSeconds();
		const FString& Name = B->Procedure;
		bForceGreetOnArrival = false;
		GuardPost.bActive = false;
		// Guarding an area alongside what it does (the runner's background guard): the post, then the procedure.
		if (PackageRunner.GetBackground() != INDEX_NONE) SetUpGuardPost(P);
		EscortTarget.Reset();
		// The package's preferred speed (0 walk, 1 jog, 2 run, 3 fast walk) for getting where it's going.
		static constexpr float Paces[4] = { 0.28f, 0.65f, 1.f, 0.42f };
		TravelPace = Paces[FMath::Min<int32>(P.Speed, 3)];
		if (Name == TEXT("UnlockDoors") || Name == TEXT("LockDoors") || Name == TEXT("Headtrack") || Name == TEXT("KeepAnEyeOn"))
		{
			PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
			continue;
		}
		bool bPatrols = false;
		if (Name == TEXT("Patrol"))
		{
			// From its first marker (its target) along the markers' chain of links, waiting at each as long as it says
			// (idle markers) or the package's default; round again if repeatable, else on with the package at the end.
			FPackagePatrol& Pt = PackagePatrol;
			UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			if (Pt.Package != ActivePackage || Pt.Node != SetUpProcedure || Pt.Point.IsNull())
			{
				Pt = FPackagePatrol();
				Pt.Package = ActivePackage;
				Pt.Node = SetUpProcedure;
				if (Target && Target->Type == FPackageTarget::Reference) Pt.Start = Target->Form;
				else if (Target && Target->Type == FPackageTarget::LinkedReference)
				{
					Pt.Start = Scripts ? Scripts->LinkedReference(ActorReference.ToKey(), Target->Form) : FFormKey();
					if (Pt.Start.IsNull()) Pt.Start = GetLinkedReference(Target->Form);
				}
				else if (Target && Target->Type == FPackageTarget::RefAlias && Scripts) Pt.Start = Scripts->GetAliasReference(P.OwnerQuest, int32(Target->Value));
				Pt.bRepeat = Flag(TEXT("Repeatable?"), Flag(TEXT("Patrol Repeatable?"), Flag(TEXT("Patrol Repeatable"), Flag(TEXT("Repeatable"), Flag(TEXT("Patrol: Repeatable?"), true)))));
				Pt.DefaultWait = Number({ TEXT("Default Wait Time"), TEXT("Patrol Default Wait Time"), TEXT("Patrol: Default Wait Time"), TEXT("Default Wait Time (seconds)"), TEXT("Patrol Wait Time") }, 0.f);
				Pt.PointRadius = FMath::Clamp(double(Number({ TEXT("Patrol Point Radius"), TEXT("Patrol Radius"), TEXT("Point Radius"), TEXT("PointRadius"), TEXT("Patrol: Point Radius"), TEXT("Patrol: Radius") }, 64.f)) * CEWorld::UnitsToCm, 60.0, 400.0);
				Pt.Point = Pt.Start;
				// Joining it part way: at the nearest of its markers.
				const bool bNearest = Flag(TEXT("Start At Nearest?"), Flag(TEXT("Patrol Start At Nearest?"), Flag(TEXT("Patrol StartAtNearestPoint"), Flag(TEXT("StartAtNearest"), Flag(TEXT("Patrol: Start At Nearest?"), false)))));
				if (bNearest && Scripts && !Pt.Start.IsNull())
				{
					double Best = TNumericLimits<double>::Max();
					TSet<FFormKey> Seen;
					for (FFormKey At = Pt.Start; !At.IsNull() && !Seen.Contains(At) && Seen.Num() < 64; At = Scripts->LinkedReference(At, FFormKey()))
					{
						Seen.Add(At);
						FTransform W;
						if (!FindPackageReference(At, W)) continue;
						const double D = FVector::DistSquared(W.GetLocation(), GetActorLocation());
						if (D < Best) { Best = D; Pt.Point = At; }
					}
				}
				if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: patrols from %s (%s, waits %.1f s)"), *ActorReference.ToKey().ToString(), *Pt.Point.ToString(),
					Pt.bRepeat ? TEXT("repeating") : TEXT("once"), Pt.DefaultWait);
			}
			FTransform W;
			if (!Pt.Point.IsNull() && FindPackageReference(Pt.Point, W))
			{
				bPatrols = true;
				ActivityCentre = W.GetLocation();
				ActivityRadius = Pt.PointRadius;
				if (Pt.ResumeAt > 0.0) Activity = EActivity::Wait; // waiting at a marker
				else
				{
					Activity = EActivity::Travel;
					ArriveThen = EArrive::Patrol;
				}
			}
			else Pt.Point = FFormKey();
		}
		if (bPatrols) {}
		else if (Name == TEXT("Sandbox") || Name == TEXT("Patrol"))
		{
			// (A patrol whose markers aren't loaded: about where it is.)
			Activity = EActivity::Sandbox;
			bAllowSitting = Flag(TEXT("Allow Sitting"), true);
			bAllowIdleMarkers = Flag(TEXT("Allow Idle Markers"), true);
			bAllowBeds = Flag(TEXT("Allow Sleeping"), false) && Flag(TEXT("Allow Special Furniture"), false);
		}
		else if (Name == TEXT("Travel"))
		{
			if ((!Location && !bFoundPlace) || FVector::Dist2D(GetActorLocation(), ActivityCentre) <= FMath::Max(ActivityRadius, 150.0))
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
			if (Found)
			{
				// What its Find found (beds, chairs, markers): any free one of them; nothing found, on to the next.
				if (Found->IsEmpty())
				{
					PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
					continue;
				}
				ActivityTargets = *Found;
			}
			else if (Target && Target->Type == FPackageTarget::Reference && !Target->Form.IsNull()) ActivityTargets.Add(Target->Form);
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
		else if (Name == TEXT("Escort") && (Location || bFoundPlace))
		{
			// Leads whom it escorts (the player: the nearest one) to the package's place, stopping for them when they
			// fall behind; done on arriving there (the vault doctor walking the family to the cryopods).
			if (FVector::Dist2D(GetActorLocation(), ActivityCentre) <= FMath::Max(ActivityRadius, 150.0))
			{
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			EscortTarget = FindForceGreetTarget(Target, P.OwnerQuest);
			EscortWait = FMath::Clamp(double(Number({ TEXT("Escort Distance"), TEXT("Max Distance"), TEXT("Wait Distance") }, 350.f)) * CEWorld::UnitsToCm, 300.0, 1500.0);
			Activity = EActivity::Travel;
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
			if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: follows %s (target type %d)"), *ActorReference.ToKey().ToString(), *FollowTarget->GetName(), Target ? Target->Type : -1);
		}
		else if (Name == TEXT("Find"))
		{
			// What it finds (chairs, beds, markers within its location) fills its object list, for the steps after it.
			if (ListInput != INDEX_NONE)
			{
				bool bRandom = false;
				for (const int32 Index : B->Inputs)
				{
					const FPackageInput* In = P.FindInput(Index);
					const FString* InName = P.InputNames.Find(Index);
					if (In && In->Type == TEXT("Bool") && InName && InName->Contains(TEXT("Random"))) bRandom |= In->Integer != 0;
				}
				TArray<FFormKey> List = Target ? FindForPackage(*Target, bRandom) : TArray<FFormKey>();
				if (AILog())
				{
					UE_LOG(LogCEWorld, Log, TEXT("AI %s: finds %d (selector type %d value %u%s) within %.0f cm"), *ActorReference.ToKey().ToString(), List.Num(),
						Target ? Target->Type : -1, Target ? Target->Value : 0u, Target && !Target->Form.IsNull() ? *(TEXT(" ") + Target->Form.ToString()) : TEXT(""), ActivityRadius);
				}
				FoundLists.Add(ListInput, MoveTemp(List));
			}
			PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
			continue;
		}
		else if (Name == TEXT("Eat"))
		{
			// A meal: where it sat down, else somewhere to sit within the place (or about it); done after a while.
			ProcedureEndsAt = Now + SandboxRandom.FRandRange(25.f, 50.f);
			if (FurnitureState == EFurnitureState::Seated)
			{
				Activity = EActivity::Wait;
				bKeepSeat = true;
			}
			else
			{
				Activity = EActivity::Sandbox;
				bAllowIdleMarkers = false;
			}
		}
		else if (Name == TEXT("GuardArea"))
		{
			// Keeps about the area it guards, warning off (then attacking) those who come in.
			Activity = EActivity::Sandbox;
			SetUpGuardPost(P);
		}
		else if (Name == TEXT("Guard") || Name == TEXT("HoldPosition"))
		{
			if (Name == TEXT("Guard")) SetUpGuardPost(P);
			// To its post, then stays there (until the package changes).
			if (Location && FVector::Dist2D(GetActorLocation(), ActivityCentre) > 150.0)
			{
				Activity = EActivity::Travel;
				ActivityRadius = 100.0;
				ArriveThen = EArrive::Hold;
			}
			else Activity = EActivity::Wait;
		}
		else if (Name == TEXT("Range"))
		{
			// Keeps within range of whom it ranges about (a caravan's leader).
			FollowTarget = FindForceGreetTarget(Target, P.OwnerQuest);
			if (!FollowTarget.IsValid())
			{
				Activity = EActivity::Wait;
				break;
			}
			Activity = EActivity::Follow;
			FollowNear = FMath::Clamp(double(Number({ TEXT("Max Radius"), TEXT("Range radius"), TEXT("Max Distance") }, 300.f)) * CEWorld::UnitsToCm, 200.0, 2000.0);
		}
		else if (Name == TEXT("Activate"))
		{
			// Up to what it's to use, then uses it.
			if (Found) ActivateTarget = Found->Num() ? (*Found)[0] : FFormKey();
			else if (Target && Target->Type == FPackageTarget::Reference) ActivateTarget = Target->Form;
			else if (Target && Target->Type == FPackageTarget::LinkedReference) ActivateTarget = GetLinkedReference(Target->Form);
			else if (Target && Target->Type == FPackageTarget::RefAlias)
			{
				const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
				ActivateTarget = Scripts ? Scripts->GetAliasReference(P.OwnerQuest, int32(Target->Value)) : FFormKey();
			}
			FTransform Where;
			if (ActivateTarget.IsNull() || !FindPackageReference(ActivateTarget, Where))
			{
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			ActivityCentre = Where.GetLocation();
			ActivityRadius = 100.0;
			if (FVector::Dist2D(GetActorLocation(), ActivityCentre) <= 170.0)
			{
				ActivateForPackage(ActivateTarget);
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			Activity = EActivity::Travel;
			ArriveThen = EArrive::Activate;
		}
		else if (Name == TEXT("Acquire"))
		{
			// Up to the item it's to get (a reference, an alias's, or what a Find found), then picks it up.
			if (Found) ActivateTarget = Found->Num() ? (*Found)[0] : FFormKey();
			else if (Target && Target->Type == FPackageTarget::Reference) ActivateTarget = Target->Form;
			else if (Target && Target->Type == FPackageTarget::LinkedReference) ActivateTarget = GetLinkedReference(Target->Form);
			else if (Target && Target->Type == FPackageTarget::RefAlias)
			{
				const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
				ActivateTarget = Scripts ? Scripts->GetAliasReference(P.OwnerQuest, int32(Target->Value)) : FFormKey();
			}
			FTransform Where;
			if (ActivateTarget.IsNull() || !FindPackageReference(ActivateTarget, Where))
			{
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			ActivityCentre = Where.GetLocation();
			ActivityRadius = 80.0;
			if (FVector::Dist2D(GetActorLocation(), ActivityCentre) <= 140.0)
			{
				TakeForPackage(ActivateTarget);
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			Activity = EActivity::Travel;
			ArriveThen = EArrive::Acquire;
		}
		else if (Name == TEXT("Flee"))
		{
			// Away from what it flees (somewhere it names, else a good way off directly away), running; it stays there.
			const FPackageInput* From = P.FindInput(TEXT("Flee From Ref"));
			if (!From) From = P.FindInput(TEXT("Move Away From Ref"));
			const ACECharacter* Threat = From ? FindForceGreetTarget(&From->Target, P.OwnerQuest).Get() : CombatTarget.Get();
			if (!Threat) Threat = FindForceGreetTarget(nullptr, P.OwnerQuest).Get();
			const FPackageInput* To = P.FindInput(TEXT("Flee To Location"));
			FVector Centre;
			double Radius = 0.0;
			if (To && To->Location.Type != FPackageLocation::None && ResolveLocation(To->Location, Centre, Radius, P.OwnerQuest))
			{
				ActivityCentre = Centre;
				ActivityRadius = FMath::Max(Radius, 150.0);
			}
			else
			{
				const double Far = FMath::Clamp(double(Number({ TEXT("Distance to Flee"), TEXT("FleeDist") }, 1500.f)) * CEWorld::UnitsToCm, 600.0, 6000.0);
				FVector Away = Threat ? (GetActorLocation() - Threat->GetActorLocation()).GetSafeNormal2D() : GetActorForwardVector();
				if (Away.IsNearlyZero()) Away = GetActorForwardVector();
				// Straight away if there's a way there, else the nearest heading off that line (and nearer) there is.
				ActivityCentre = GetActorLocation() + Away * Far;
				bool bFound = false;
				for (const double Scale : { 1.0, 0.6 })
				{
					for (const float Turn : { 0.f, 30.f, -30.f, 60.f, -60.f, 90.f, -90.f })
					{
						const FVector Spot = GetActorLocation() + Away.RotateAngleAxis(Turn, FVector::UpVector) * Far * Scale;
						TArray<FVector> Route;
						if (PlanRoute(Spot, Route)) { ActivityCentre = Spot; bFound = true; break; }
					}
					if (bFound) break;
				}
				ActivityRadius = 300.0;
			}
			TravelPace = 1.f;
			Activity = EActivity::Travel;
			ArriveThen = EArrive::Hold;
		}
		else if (Name == TEXT("UseWeapon"))
		{
			// Shoots at its target (the package's: a person, or a placed thing), in volleys, from where it names.
			FPackageShooting& S = PackageShooting;
			S = FPackageShooting();
			for (const int32 Index : B->Inputs)
			{
				const FPackageInput* In = P.FindInput(Index);
				const FString* InName = P.InputNames.Find(Index);
				if (!In || In->Target.Type == FPackageTarget::None || (InName && (InName->Contains(TEXT("Weapon")) || InName->StartsWith(TEXT("self"))))) continue;
				if (ACECharacter* Who = FindForceGreetTarget(&In->Target, P.OwnerQuest).Get(); Who && Who != this) { S.Victim = Who; break; }
				FTransform Where;
				if (In->Target.Type == FPackageTarget::Reference && FindPackageReference(In->Target.Form, Where)) { S.Placed = In->Target.Form; S.At = Where.GetLocation(); break; }
			}
			if (!S.Victim.IsValid() && S.Placed.IsNull())
			{
				PackageRunner.Complete([this](TConstArrayView<FCondition> C) { return ConditionsHold(C); });
				continue;
			}
			const int32 Volleys = FMath::RoundToInt(Number({ TEXT("Volleys To Fire"), TEXT("VolleysToFire") }, 0.f));
			S.VolleysLeft = Volleys > 0 ? Volleys : MAX_int32;
			S.ShotsMin = FMath::Max(1, FMath::RoundToInt(Number({ TEXT("Volley Shots Min"), TEXT("VolleyShotsMin") }, 1.f)));
			S.ShotsMax = FMath::Max(S.ShotsMin, FMath::RoundToInt(Number({ TEXT("Volley Shots Max"), TEXT("VolleyShotsMax") }, 3.f)));
			S.WaitMin = FMath::Max(0.2f, Number({ TEXT("Volley Wait Min"), TEXT("VolleyWaitMin") }, 1.f));
			S.WaitMax = FMath::Max(S.WaitMin, Number({ TEXT("Volley Wait Max"), TEXT("VolleyWaitMax") }, 3.f));
			S.bHarmless = Flag(TEXT("Do No Damage?"), false);
			S.bAimOnly = Flag(TEXT("Aim Without Firing?"), false);
			S.bAlwaysHit = Flag(TEXT("Always Hit?"), false) || Flag(TEXT("AlwaysHit"), false);
			S.NextShot = Now + SandboxRandom.FRandRange(0.5f, 1.5f);
			if (Location && FVector::Dist2D(GetActorLocation(), ActivityCentre) > FMath::Max(ActivityRadius, 150.0))
			{
				Activity = EActivity::Travel;
				ArriveThen = EArrive::Shoot;
			}
			else Activity = EActivity::Shoot;
		}
		else if (Name == TEXT("Hover") || Name == TEXT("Orbit"))
		{
			// Up into the air over its location (where the package started, if none), then holds there or circles it.
			FPackageFlight& F = PackageFlight;
			F.Centre = Location ? ActivityCentre : PackageStartLocation;
			F.Height = FMath::Clamp(double(Number({ TEXT("Height"), TEXT("HoverHeight") }, 1000.f)) * CEWorld::UnitsToCm, 300.0, 20000.0);
			F.Radius = 0.0;
			F.bThere = false;
			F.StartedAt = Now;
			if (Name == TEXT("Orbit"))
			{
				const double Inner = Number({ TEXT("InnerRadius") }, 1500.f), Outer = Number({ TEXT("OuterRadius") }, 2500.f);
				F.Radius = FMath::Clamp(0.5 * (Inner + FMath::Max(Inner, Outer)) * CEWorld::UnitsToCm, 1000.0, 20000.0);
				F.Turn = Number({ TEXT("Rotate") }, 0.f) < 0.f ? -1.0 : 1.0;
				const FVector From = GetActorLocation() - F.Centre;
				F.Angle = FMath::Atan2(From.Y, From.X);
			}
			Activity = EActivity::Fly;
		}
		else
		{
			// Not modelled: stand where it is.
			Activity = EActivity::Wait;
		}
		break;
	}
	// Done flying: down under its own weight (the game lands it with its own animations; not read yet).
	if (Was == EActivity::Fly && Activity != EActivity::Fly && GetCharacterMovement()->MovementMode == MOVE_Flying)
	{
		GetCharacterMovement()->SetMovementMode(MOVE_Falling);
		if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: comes down"), *ActorReference.ToKey().ToString());
	}
	const bool bChanged = Was != Activity || WasTargets != ActivityTargets || WasBase != ActivityTargetBase || Activity == EActivity::Travel;
	if (bChanged)
	{
		// Drop what it was doing for the new activity (a seat it may keep if it's still what it's for).
		if (Sandbox == ESandbox::Walking) { Sandbox = ESandbox::Waiting; SandboxTarget = FFormKey(); }
		if (Sandbox == ESandbox::Using && !bKeepSeat && !(Activity == EActivity::Sandbox && Was == EActivity::Sandbox))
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
	// What scripts linked (SetLinkedRef) comes first, then the placed reference's own links.
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
	{
		const FFormKey Self = GetScriptReference();
		if (!Self.IsNull()) return Scripts->LinkedReference(Self, Keyword);
	}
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
	const bool bPackage = AiPackages.IsValidIndex(ActivePackage);
	const FPackageBranch* B = bPackage ? PackageRunner.GetCurrentProcedure() : nullptr;
	const TCHAR* Names[] = { TEXT("sandbox"), TEXT("travel"), TEXT("use target"), TEXT("wait"), TEXT("follow"), TEXT("shoot"), TEXT("fly") };
	return FString::Printf(TEXT("%s%s%s: %s round (%.0f %.0f) within %.0f cm, pace %.2f%s%s"),
		bPackage ? *AiPackages[ActivePackage].EditorId : TEXT("default"), B ? TEXT(" / ") : TEXT(""), B ? *B->Procedure : TEXT(""),
		Names[int32(Activity)], ActivityCentre.X / CEWorld::UnitsToCm, -ActivityCentre.Y / CEWorld::UnitsToCm, ActivityRadius, TravelPace,
		ActivityTargets.Num() ? *FString::Printf(TEXT(", target %s"), *ActivityTargets[0].ToString()) : TEXT(""),
		ActivityTargetBase.IsNull() ? TEXT("") : *FString::Printf(TEXT(", any %s"), *ActivityTargetBase.ToString()));
}

void ACECharacter::ArriveForPackage()
{
	const EArrive What = ArriveThen;
	ArriveThen = EArrive::Complete;
	switch (What)
	{
	case EArrive::Hold:
		// At its post (or far enough away): stays.
		Activity = EActivity::Wait;
		if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: holds here"), *ActorReference.ToKey().ToString());
		break;
	case EArrive::Activate:
		ActivateForPackage(ActivateTarget);
		CompleteProcedure();
		break;
	case EArrive::Patrol:
		ArriveAtPatrolPoint();
		break;
	case EArrive::Acquire:
		TakeForPackage(ActivateTarget);
		CompleteProcedure();
		break;
	case EArrive::Shoot:
		Activity = EActivity::Shoot;
		break;
	default:
		CompleteProcedure();
		break;
	}
}

void ACECharacter::ActivateForPackage(const FFormKey& Reference)
{
	if (Reference.IsNull() || bDead) return;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	FTransform Where;
	FFormKey Base;
	uint32 Type = 0;
	FindPackageReference(Reference, Where, &Base, &Type);
	// Its scripts hear it (as when the player uses it).
	if (Scripts) Scripts->OnActivated(Reference, GetScriptReference());
	if (Type == CEData::MakeTag("FURN"))
	{
		// A power armour frame: into it; other furniture: used.
		if (Data && CEWorld::IsPowerArmorFurniture(*Data, Base))
		{
			if (!IsInPowerArmor() && Scripts)
			{
				if (IsWeaponDrawn()) SetWeaponDrawn(false);
				Scripts->SwitchPowerArmor(GetScriptReference(), Reference);
			}
		}
		else UseFurnitureReference(Reference);
	}
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: activates %s (%s)"), *ActorReference.ToKey().ToString(), *Reference.ToString(), *Base.ToString());
}

void ACECharacter::TickPackageShooting(float DeltaSeconds, double Now)
{
	FPackageShooting& S = PackageShooting;
	ACECharacter* Victim = S.Victim.Get();
	if (Victim && Victim->IsDead()) Victim = nullptr;
	if (!Victim && S.Placed.IsNull())
	{
		Activity = EActivity::Wait;
		CompleteProcedure();
		return;
	}
	const FVector Aim = Victim ? Victim->GetActorLocation() + FVector(0.0, 0.0, Victim->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.3) : S.At;
	// Gun out, facing it.
	KnowWeapons();
	if (Tactics.bHasRanged) Wield(Tactics.Ranged.Weapon);
	if (!IsWeaponDrawn()) SetWeaponDrawn(true);
	const FVector Look = Aim - GetActorLocation();
	SetActorRotation(FRotator(0.0, FMath::FixedTurn(float(GetActorRotation().Yaw), float(Look.Rotation().Yaw), 300.f * FMath::Min(DeltaSeconds, 0.05f)), 0.0));
	if (S.bAimOnly || !Tactics.bHasRanged || Now < S.NextShot) return;
	if (FMath::Abs(FRotator::NormalizeAxis(float(Look.Rotation().Yaw) - float(GetActorRotation().Yaw))) > 15.f) return;
	if (S.ShotsLeft <= 0)
	{
		if (S.VolleysLeft <= 0)
		{
			// Its volleys fired: on with the package.
			Activity = EActivity::Wait;
			CompleteProcedure();
			return;
		}
		if (S.VolleysLeft != MAX_int32) --S.VolleysLeft;
		S.ShotsLeft = FMath::RandRange(S.ShotsMin, S.ShotsMax);
	}
	FirePackageShot(Aim, Victim);
	--S.ShotsLeft;
	S.NextShot = Now + (S.ShotsLeft > 0 ? FMath::Max(Tactics.Ranged.ShotInterval, 0.12) : double(FMath::FRandRange(S.WaitMin, S.WaitMax)));
}

void ACECharacter::FirePackageShot(const FVector& Aim, ACECharacter* Victim)
{
	const CEWorld::FCEWeaponUse& Use = Tactics.Ranged;
	const FVector Muzzle = GetActorLocation() + FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.5)
		+ GetActorForwardVector() * (GetCapsuleComponent()->GetScaledCapsuleRadius() + 25.0);
	const FVector Dir = PackageShooting.bAlwaysHit ? (Aim - Muzzle).GetSafeNormal() : FMath::VRandCone((Aim - Muzzle).GetSafeNormal(), FMath::DegreesToRadians(1.5f));
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPackageShot), false, this);
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_WorldStatic);
	Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
	Objects.AddObjectTypesToQuery(ECC_Pawn);
	FHitResult Hit;
	FVector End = Muzzle + Dir * FMath::Max(Use.Range, FVector::Dist(Muzzle, Aim) + 100.0);
	ACECharacter* Struck = nullptr;
	if (GetWorld()->LineTraceSingleByObjectType(Hit, Muzzle, End, Objects, Params))
	{
		End = Hit.ImpactPoint;
		Struck = Cast<ACECharacter>(Hit.GetActor());
	}
	if (PackageShooting.bAlwaysHit && Victim) Struck = Victim;
	PlayGraphEvent(TEXT("attackStart"));
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Use.Info.AttackSound.IsNull()) State->PlaySoundForAll(Use.Info.AttackSound, nullptr, this);
	MulticastShot(Muzzle, End);
	if (!Struck && Hit.bBlockingHit) MulticastShotImpact(Hit.ImpactPoint, Hit.ImpactNormal, UCEShotEffects::FindImpact(this, GetEquippedWeapon(), Hit));
	else if (Struck && Struck != this && Hit.GetActor() == Struck) ShotImpactOn(Struck, Hit.ImpactPoint, Hit.ImpactNormal);
	MakeNoise(1.f);
	// Practice, a show, a warning shot: harmless when the package says so.
	if (Struck && Struck != this && !Struck->IsDead() && !PackageShooting.bHarmless)
	{
		FCEHit Shot;
		Shot.Damage = CEWorld::WeaponDamageByType(Use.Info);
		if (Shot.Damage.IsEmpty()) Shot.Damage.Emplace(FFormKey(), FMath::Max(1.f, Use.Damage));
		Shot.Weapon = Use.Weapon;
		Shot.bHasLine = true;
		Shot.LineFrom = Muzzle;
		Shot.LineTo = End + Dir * 60.0;
		Struck->TakeHit(Shot, this);
	}
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: package shot with %s at %s, hits %s%s"), *ActorReference.ToKey().ToString(), *Use.Info.EditorId,
		Victim ? *Victim->GetScriptReference().ToString() : *PackageShooting.Placed.ToString(), Struck ? *Struck->GetScriptReference().ToString() : *GetNameSafe(Hit.GetActor()),
		PackageShooting.bHarmless ? TEXT(" (no damage)") : TEXT(""));
}

TArray<FFormKey> ACECharacter::FindForPackage(const FPackageTarget& Target, bool bRandomize)
{
	TArray<FFormKey> Found;
	if (Target.Type == FPackageTarget::Reference)
	{
		if (!Target.Form.IsNull()) Found.Add(Target.Form);
		return Found;
	}
	if (Target.Type == FPackageTarget::LinkedReference)
	{
		const FFormKey Linked = GetLinkedReference(Target.Form);
		if (!Linked.IsNull()) Found.Add(Linked);
		return Found;
	}
	if (Target.Type != FPackageTarget::ObjectId && Target.Type != FPackageTarget::ObjectType && Target.Type != FPackageTarget::Keyword) return Found;
	// Object types (the editor's list): 10 furniture, 26 beds, 27 chairs. Others (food, weapons, headtrack markers)
	// aren't looked for: nothing after a Find uses them yet.
	static constexpr uint32 AnyFurniture = 10, Beds = 26, Chairs = 27;
	if (Target.Type == FPackageTarget::ObjectType && Target.Value != AnyFurniture && Target.Value != Beds && Target.Value != Chairs) return Found;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return Found;
	TArray<ACECellActor::FUsable> Candidates;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) Candidates.Append(It->FindUsables(ActivityCentre, FMath::Max(ActivityRadius, 300.0)));
	const FVector Here = GetActorLocation();
	Candidates.Sort([&Here](const ACECellActor::FUsable& A, const ACECellActor::FUsable& B)
	{
		return FVector::DistSquared(A.Transform.GetLocation(), Here) < FVector::DistSquared(B.Transform.GetLocation(), Here);
	});
	TMap<FFormKey, bool> Matches;
	for (const ACECellActor::FUsable& U : Candidates)
	{
		bool* Known = Matches.Find(U.Base);
		if (!Known)
		{
			bool bMatch = false;
			if (Target.Type == FPackageTarget::ObjectId) bMatch = U.Base == Target.Form;
			else if (U.BaseType == CEData::MakeTag("FURN"))
			{
				FRecordData Record;
				FFurnitureInfo Furniture;
				if (Data->GetDatabase().Read(U.Base, Record, Error) && CEData::DecodeFurniture(Record, Furniture))
				{
					if (Target.Type == FPackageTarget::Keyword) bMatch = Furniture.Keywords.Contains(Target.Form);
					else
					{
						const int32 Kind = FurnitureKind(Furniture);
						bMatch = Target.Value == AnyFurniture || (Target.Value == Beds && Kind == 1) || (Target.Value == Chairs && Kind == 0);
					}
				}
			}
			Known = &Matches.Add(U.Base, bMatch);
		}
		if (*Known) Found.AddUnique(U.Reference);
		if (Found.Num() >= 24) break;
	}
	if (bRandomize)
	{
		for (int32 i = Found.Num() - 1; i > 0; --i) Found.Swap(i, SandboxRandom.RandRange(0, i));
	}
	return Found;
}

void ACECharacter::TickPackageFlight(float DeltaSeconds, double Now)
{
	UCharacterMovementComponent* Move = GetCharacterMovement();
	if (bDead) return;
	if (Move->MovementMode != MOVE_Flying)
	{
		Move->SetMovementMode(MOVE_Flying);
		Move->MaxFlySpeed = 1800.f;
		Move->BrakingDecelerationFlying = 600.f;
		if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: takes to the air (%s %.0f cm up, radius %.0f)"), *ActorReference.ToKey().ToString(),
			PackageFlight.Radius > 0.0 ? TEXT("orbit") : TEXT("hover"), PackageFlight.Height, PackageFlight.Radius);
	}
	FPackageFlight& F = PackageFlight;
	const FVector Over = F.Centre + FVector(0.0, 0.0, F.Height);
	FVector Goal = Over;
	FVector Face;
	if (F.Radius > 0.0)
	{
		// Round the circle at about cruising speed, a point a little ahead of it along the way; out to it first.
		const FVector Here = GetActorLocation();
		const double Off = FVector::Dist2D(Here, Over);
		if (FMath::Abs(Off - F.Radius) < 0.25 * F.Radius) F.Angle += F.Turn * double(DeltaSeconds) * 1200.0 / F.Radius;
		else F.Angle = FMath::Atan2(Here.Y - Over.Y, Here.X - Over.X);
		const double Lead = F.Angle + F.Turn * 0.35;
		Goal = Over + FVector(FMath::Cos(Lead), FMath::Sin(Lead), 0.0) * F.Radius;
		// The open side toward what it circles (the gunner's door: its left).
		Face = (Over - Here).GetSafeNormal2D().RotateAngleAxis(F.Turn > 0.0 ? 90.0 : -90.0, FVector::UpVector);
	}
	FVector ToGo = Goal - GetActorLocation();
	const double Dist = ToGo.Size();
	if (F.Radius <= 0.0) Face = ToGo.Size2D() > 300.0 ? ToGo.GetSafeNormal2D() : GetActorForwardVector();
	// There: over the spot, or on the circle at its height.
	const bool bOnStation = F.Radius > 0.0
		? FMath::Abs(FVector::Dist2D(GetActorLocation(), Over) - F.Radius) < 150.0 && FMath::Abs(GetActorLocation().Z - Over.Z) < 100.0
		: Dist < 80.0;
	if (!F.bThere && (bOnStation || Now > F.StartedAt + 15.0))
	{
		F.bThere = true;
		if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: %s, %.0f cm over its spot%s"), *ActorReference.ToKey().ToString(),
			F.Radius > 0.0 ? TEXT("circling") : TEXT("hovering"), GetActorLocation().Z - F.Centre.Z, bOnStation ? TEXT("") : TEXT(" (held back)"));
	}
	// Slows as it comes over the spot; holds once there.
	if (Dist > 60.0) AddMovementInput(ToGo / Dist, float(FMath::Clamp(Dist / 800.0, 0.15, 1.0)));
	if (!Face.IsNearlyZero())
	{
		SetActorRotation(FRotator(0.0, FMath::FixedTurn(float(GetActorRotation().Yaw), float(Face.Rotation().Yaw), 45.f * FMath::Min(DeltaSeconds, 0.1f)), 0.0));
	}
}

void ACECharacter::ArriveAtPatrolPoint()
{
	FPackagePatrol& Pt = PackagePatrol;
	float Wait = Pt.DefaultWait;
	FTransform Where;
	FFormKey Base;
	uint32 Type = 0;
	if (FindPackageReference(Pt.Point, Where, &Base, &Type) && Type == CEData::MakeTag("IDLM"))
	{
		// An idle marker: its own time there (IDLT), facing the way it does (placed things face +Y).
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		FRecordData R;
		float Timer = 0.f;
		if (Data && Data->GetDatabase().Read(Base, R, Error) && R.Read(CEData::MakeTag("IDLT"), 0, Timer) && Timer > 0.f) Wait = Timer;
		SetActorRotation(FRotator(0.0, Where.Rotator().Yaw - 90.0, 0.0));
	}
	if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: at patrol point %s, waits %.1f s"), *ActorReference.ToKey().ToString(), *Pt.Point.ToString(), Wait);
	if (Wait > 0.05f)
	{
		Activity = EActivity::Wait;
		Pt.ResumeAt = GetWorld()->GetTimeSeconds() + Wait;
		return;
	}
	ContinuePatrol();
}

void ACECharacter::ContinuePatrol()
{
	FPackagePatrol& Pt = PackagePatrol;
	Pt.ResumeAt = 0.0;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Next = Scripts ? Scripts->LinkedReference(Pt.Point, FFormKey()) : FFormKey();
	Pt.Visited.Add(Pt.Point);
	if (!Next.IsNull() && !Pt.Visited.Contains(Next)) Pt.Point = Next;
	else if (Pt.bRepeat)
	{
		// Round again: on round a loop, or back to the first marker from the end of a line.
		Pt.Point = Next.IsNull() ? Pt.Start : Next;
		Pt.Visited.Reset();
	}
	else
	{
		if (AILog()) UE_LOG(LogCEWorld, Log, TEXT("AI %s: patrol done"), *ActorReference.ToKey().ToString());
		Pt.Point = FFormKey();
		CompleteProcedure();
		return;
	}
	SetUpActivity();
}

FString ACECharacter::DescribeAI() const
{
	const double Now = GetWorld()->GetTimeSeconds();
	return FString::Printf(TEXT("package %s, ") , *GetCurrentPackageForm().ToString()) + FString::Printf(TEXT("activity %d, sandbox %d (next in %.1f s, path %d/%d), furniture %d, script AI %s, scene packages %d, centre %.0f cm away (radius %.0f), falling %d (movement mode %d, ticking %d), velocity %s, at %s"),
		int32(Activity), int32(Sandbox), SandboxUntil - Now, SandboxPathIndex, SandboxPath.Num(), int32(FurnitureState), bScriptAIOff ? TEXT("off") : TEXT("on"),
		ScenePackageCount, FVector::Dist2D(GetActorLocation(), ActivityCentre), ActivityRadius, GetCharacterMovement()->IsFalling() ? 1 : 0,
		int32(GetCharacterMovement()->MovementMode.GetValue()), GetCharacterMovement()->IsComponentTickEnabled() ? 1 : 0, *GetCharacterMovement()->Velocity.ToCompactString(), *GetActorLocation().ToCompactString());
}

bool ACECharacter::EscortLagging() const
{
	if (!EscortTarget.IsValid() || EscortTarget.Get() == this) return false;
	// Behind it and far off (one already nearer the place than it is isn't holding it up).
	const double Apart = FVector::Dist2D(EscortTarget->GetActorLocation(), GetActorLocation());
	const double TheyToGo = FVector::Dist2D(EscortTarget->GetActorLocation(), ActivityCentre);
	const double ItToGo = FVector::Dist2D(GetActorLocation(), ActivityCentre);
	return Apart > EscortWait && TheyToGo > ItToGo;
}
