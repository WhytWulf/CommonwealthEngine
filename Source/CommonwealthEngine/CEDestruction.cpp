// SPDX-License-Identifier: MIT
#include "CEDestruction.h"
#include "CECharacter.h"
#include "CEFire.h"
#include "CEGameState.h"
#include "CESettings.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<bool> CVarDestructionLog(TEXT("ce.Destruction.Log"), false, TEXT("Log breakable objects taking damage and changing stage."));
	TAutoConsoleVariable<float> CVarDestructionDamage(TEXT("ce.Destruction.DamageMult"), 1.f, TEXT("Damage breakable objects take, times this."));

	TSharedPtr<const FCEGameData> GameDataOf(const UWorld* World)
	{
		UCEWorldSubsystem* W = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return W && W->IsGameDataReady() ? W->GetGameData(Error) : nullptr;
	}
	bool DestructionLog() { return CVarDestructionLog.GetValueOnGameThread(); }
}

UCEDestructionSystem* UCEDestructionSystem::Get(const UObject* WorldContext)
{
	const UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UCEDestructionSystem>() : nullptr;
}

TStatId UCEDestructionSystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UCEDestructionSystem, STATGROUP_Tickables);
}

void UCEDestructionSystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
}

const FDestructionInfo* UCEDestructionSystem::InfoOf(const FFormKey& Base)
{
	if (Base.IsNull()) return nullptr;
	if (const TSharedPtr<FDestructionInfo>* Found = Bases.Find(Base)) return Found->Get();
	TSharedPtr<FDestructionInfo> Info;
	if (const TSharedPtr<const FCEGameData> Data = GameDataOf(GetWorld()))
	{
		FRecordData Record;
		FString Error;
		FDestructionInfo Decoded;
		if (Data->GetDatabase().Read(Base, Record, Error) && CEData::DecodeDestruction(Record, Decoded)) Info = MakeShared<FDestructionInfo>(MoveTemp(Decoded));
	}
	else return nullptr; // (not cached: data not ready yet)
	Bases.Add(Base, Info);
	return Info.Get();
}

bool UCEDestructionSystem::IsBreakable(const FFormKey& Base)
{
	return InfoOf(Base) != nullptr;
}

bool UCEDestructionSystem::Find(const FFormKey& Reference, ACECellActor*& OutCell, ACECellActor::FPlacedObject& OutPlaced) const
{
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->GetPlacedObject(Reference, OutPlaced)) { OutCell = *It; return true; }
	}
	return false;
}

void UCEDestructionSystem::LookOf(const FDestructionInfo& Info, int32 Stage, FString& OutModel, bool& bOutHidden) const
{
	OutModel.Reset();
	bOutHidden = false;
	for (int32 k = 0; k < Stage && k < Info.Stages.Num(); ++k)
	{
		if (!Info.Stages[k].Model.IsEmpty()) OutModel = Info.Stages[k].Model;
		if (Info.Stages[k].Flags & FDestructionStage::Disable) bOutHidden = true;
	}
}

void UCEDestructionSystem::Broadcast(const FFormKey& Reference, const FString& Model, bool bHidden, bool bRestore)
{
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>()) State->MulticastDestructionStage(FCENetForm(Reference), Model, bHidden, bRestore);
	else ShowStage(Reference, Model, bHidden, bRestore);
}

void UCEDestructionSystem::ShowStage(const FFormKey& Reference, const FString& Model, bool bHidden, bool bRestore)
{
	if (bRestore) Shown.Remove(Reference); else Shown.Add(Reference, { Model, bHidden });
	ACECellActor* Cell = nullptr;
	ACECellActor::FPlacedObject Placed;
	if (!Find(Reference, Cell, Placed)) return;
	if (bRestore) Cell->SetReferenceModel(Reference, FString(), true);
	else if (bHidden) Cell->SetReferenceModel(Reference, FString());
	else if (!Model.IsEmpty()) Cell->SetReferenceModel(Reference, Model);
}

bool UCEDestructionSystem::Damage(const FFormKey& Reference, float Amount, ACECharacter* Source, bool bExternal)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client || Reference.IsNull() || Amount <= 0.f) return false;
	UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>();
	ACECellActor* Cell = nullptr;
	ACECellActor::FPlacedObject Placed;
	if (!Scripts || !Find(Reference, Cell, Placed)) return false;
	const FDestructionInfo* Info = InfoOf(Placed.Base);
	if (!Info) return false;
	float Taken = 0.f;
	int32 Stage = 0;
	Scripts->GetDestruction(Reference, Taken, Stage);
	if (Stage >= Info->Stages.Num()) return true; // (as broken as it gets)
	if (bExternal)
	{
		Amount *= CVarDestructionDamage.GetValueOnGameThread();
		// A stage past which only its own burning takes it further.
		if (Stage > 0 && (Info->Stages[Stage - 1].Flags & FDestructionStage::IgnoreExternalDamage)) return true;
	}
	const float Health = float(Info->Health);
	Taken = FMath::Min(Health, Taken + Amount);
	TArray<TPair<FVector, FFormKey>> Blasts;
	bool bDestroyed = false;
	for (int32 k = 0; k < Stage; ++k) bDestroyed |= (Info->Stages[k].Flags & FDestructionStage::Destroy) != 0;
	// Each stage whose share of health it's fallen to, in turn; one that caps damage stops this blow there.
	while (Stage < Info->Stages.Num())
	{
		const FDestructionStage& Next = Info->Stages[Stage];
		const float Threshold = Health * (1.f - Next.HealthPercent / 100.f);
		if (Taken < Threshold - KINDA_SMALL_NUMBER) break;
		const int32 Old = Stage++;
		if (Next.Flags & FDestructionStage::CapDamage) Taken = FMath::Min(Taken, Threshold);
		bDestroyed |= (Next.Flags & FDestructionStage::Destroy) != 0;
		const FVector Center = Placed.Box.IsValid ? Placed.Box.GetCenter() : Placed.World.GetLocation();
		if (DestructionLog()) UE_LOG(LogCEWorld, Log, TEXT("Destruction: %s stage %d -> %d (%.0f/%.0f damage)%s%s%s"), *Reference.ToString(), Old, Stage, Taken, Health,
			Next.Explosion.IsNull() ? TEXT("") : TEXT(", explodes"), Next.Model.IsEmpty() ? TEXT("") : *(TEXT(", becomes ") + Next.Model),
			(Next.Flags & FDestructionStage::Disable) ? TEXT(", gone") : TEXT(""));
		// Its look, its self damage (a fire taking hold, burning down to the blast), scripts told, then its blast.
		FString Model;
		bool bHidden = false;
		LookOf(*Info, Stage, Model, bHidden);
		if (!Next.Model.IsEmpty() || (Next.Flags & FDestructionStage::Disable)) Broadcast(Reference, Model, bHidden, false);
		if (Next.SelfDamagePerSecond > 0) SelfDamage.Add(Reference, { float(Next.SelfDamagePerSecond), Source });
		else SelfDamage.Remove(Reference);
		Scripts->SetDestruction(Reference, Taken, Stage, bDestroyed);
		if (Next.Flags & FDestructionStage::Disable) Scripts->SetEnabled(Reference, false);
		Scripts->NotifyDestructionStageChanged(Reference, Old, Stage);
		if (!Next.Explosion.IsNull()) Blasts.Emplace(Center, Next.Explosion);
		if (Next.Flags & FDestructionStage::CapDamage) break;
	}
	Scripts->SetDestruction(Reference, Taken, Stage, bDestroyed);
	// Its blasts last (they may reach it again: its state is written by then).
	if (UCEFireSystem* Fire = UCEFireSystem::Get(this))
	{
		for (const TPair<FVector, FFormKey>& B : Blasts) Fire->Explode(B.Key, B.Value, Source, FFormKey());
	}
	return true;
}

bool UCEDestructionSystem::DamageAt(const FHitResult& Hit, float Amount, ACECharacter* Source)
{
	const ACECellActor* Cell = Cast<ACECellActor>(Hit.GetActor());
	if (!Cell) return false;
	const FFormKey Reference = Cell->ReferenceAt(Hit);
	if (Reference.IsNull()) return false;
	if (Damage(Reference, Amount, Source)) return true;
	// No destruction data: a breakable prop, maybe (broken along the shot).
	const FVector Along = (Hit.TraceEnd - Hit.TraceStart).GetSafeNormal();
	return DamageProp(Reference, Amount, Hit.ImpactPoint, Along.IsNearlyZero() ? -Hit.ImpactNormal : Along);
}

const TArray<ACECellActor::FPlacedObject>& UCEDestructionSystem::BreakablesOf(ACECellActor& Cell)
{
	if (const TArray<ACECellActor::FPlacedObject>* Found = Breakables.Find(&Cell)) return *Found;
	TArray<ACECellActor::FPlacedObject> List = Cell.GetPlacedObjects();
	List.RemoveAll([this](const ACECellActor::FPlacedObject& O) { return !InfoOf(O.Base); });
	return Breakables.Add(&Cell, MoveTemp(List));
}

void UCEDestructionSystem::DamageInRadius(const FVector& At, float Inner, float Outer, float Amount, ACECharacter* Source)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client || Amount <= 0.f) return;
	TArray<TPair<FFormKey, float>> Hits;
	for (TActorIterator<ACECellActor> It(World); It; ++It)
	{
		for (const ACECellActor::FPlacedObject& O : BreakablesOf(**It))
		{
			const double D = FMath::Sqrt(O.Box.ComputeSquaredDistanceToPoint(At));
			if (D > Outer) continue;
			// Not through walls (the object's own shape doesn't count).
			FHitResult Block;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(CEBlastObject), false);
			if (World->LineTraceSingleByChannel(Block, At, O.Box.GetCenter(), ECC_WorldStatic, Params) && Block.GetActor() != *It) continue;
			const float Falloff = D <= Inner ? 1.f : float(1.0 - (D - Inner) / FMath::Max(1.0, double(Outer - Inner)));
			Hits.Emplace(O.Reference, Amount * Falloff);
		}
	}
	// Breakable props too, thrown away from it.
	TArray<TTuple<FFormKey, float, FVector>> PropHits;
	if (FCEGameModifiers::Of(World).bBreakableProps)
	{
		for (TActorIterator<ACECellActor> It(World); It; ++It)
		{
			for (const ACECellActor::FPlacedObject& O : PropsOf(**It))
			{
				const double D = FMath::Sqrt(O.Box.ComputeSquaredDistanceToPoint(At));
				if (D > Outer) continue;
				FHitResult Block;
				FCollisionQueryParams Params(SCENE_QUERY_STAT(CEBlastProp), false);
				// (Only the world's walls shield it: not characters, not loose things.)
				if (World->LineTraceSingleByChannel(Block, At, O.Box.GetCenter(), ECC_WorldStatic, Params) && Block.GetActor() != *It
					&& Cast<ACECellActor>(Block.GetActor())) continue;
				const float Falloff = D <= Inner ? 1.f : float(1.0 - (D - Inner) / FMath::Max(1.0, double(Outer - Inner)));
				PropHits.Emplace(O.Reference, Amount * Falloff, O.Box.GetCenter());
			}
		}
	}
	// (Applied after: a blast setting off another changes the lists.)
	for (const TPair<FFormKey, float>& H : Hits) Damage(H.Key, H.Value, Source);
	for (const TTuple<FFormKey, float, FVector>& H : PropHits) DamageProp(H.Get<0>(), H.Get<1>(), H.Get<2>(), (H.Get<2>() - At).GetSafeNormal());
}

void UCEDestructionSystem::Clear(const FFormKey& Reference)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	float Taken = 0.f;
	int32 Stage = 0;
	Scripts->GetDestruction(Reference, Taken, Stage);
	Scripts->SetDestruction(Reference, 0.f, 0, false);
	SelfDamage.Remove(Reference);
	if (Stage > 0) Broadcast(Reference, FString(), false, true);
}

void UCEDestructionSystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	const double Now = World->GetTimeSeconds();
	const bool bServer = World->GetNetMode() != NM_Client;
	UCEScriptSubsystem* Scripts = World->GetSubsystem<UCEScriptSubsystem>();
	TickProps(Now);
	if (bServer && Scripts && !Scripts->DamageReference)
	{
		TWeakObjectPtr<UCEDestructionSystem> Self(this);
		Scripts->DamageReference = [Self, World](const FFormKey& Reference, float Amount, const FFormKey& Cause)
		{
			UCEDestructionSystem* D = Self.Get();
			if (!D) return;
			ACECharacter* By = nullptr;
			for (TActorIterator<ACECharacter> It(World); It && !Cause.IsNull(); ++It) if (It->GetScriptReference() == Cause) { By = *It; break; }
			D->Damage(Reference, Amount, By, true);
		};
		Scripts->ClearReferenceDestruction = [Self](const FFormKey& Reference) { if (UCEDestructionSystem* D = Self.Get()) D->Clear(Reference); };
	}
	// Burning down: each second its stage's self damage.
	if (bServer && Now >= NextSelfTick)
	{
		NextSelfTick = Now + 1.0;
		TArray<TPair<FFormKey, FSelfDamage>> Burning = SelfDamage.Array();
		for (const TPair<FFormKey, FSelfDamage>& B : Burning) Damage(B.Key, B.Value.PerSecond, B.Value.Source.Get(), false);
	}
	// Cells loaded (or reloaded): their damaged objects drawn as they are.
	for (auto It = Breakables.CreateIterator(); It; ++It) if (!It.Key().IsValid()) It.RemoveCurrent();
	for (auto It = Drawn.CreateIterator(); It; ++It) if (!It->IsValid()) It.RemoveCurrent();
	if (Now < NextDrawCheck) return;
	NextDrawCheck = Now + 0.5;
	TArray<ACECellActor*> New;
	// (Once its objects are there: a cell still building has none yet.)
	for (TActorIterator<ACECellActor> It(World); It; ++It) if (!Drawn.Contains(*It) && It->GetPlacedItems().Num() > 0) New.Add(*It);
	if (New.IsEmpty()) return;
	TMap<FFormKey, FShown> Looks = Shown;
	if (bServer && Scripts)
	{
		for (const TPair<FFormKey, int32>& S : Scripts->GetDestructionStages())
		{
			for (ACECellActor* Cell : New)
			{
				ACECellActor::FPlacedObject Placed;
				if (!Cell->GetPlacedObject(S.Key, Placed)) continue;
				const FDestructionInfo* Info = InfoOf(Placed.Base);
				if (!Info) break;
				FShown Look;
				LookOf(*Info, S.Value, Look.Model, Look.bHidden);
				Looks.Add(S.Key, Look);
				Shown.Add(S.Key, Look);
				// A stage that was burning down goes on doing so.
				if (S.Value > 0 && S.Value <= Info->Stages.Num() && Info->Stages[S.Value - 1].SelfDamagePerSecond > 0)
				{
					SelfDamage.Add(S.Key, { float(Info->Stages[S.Value - 1].SelfDamagePerSecond), nullptr });
				}
				break;
			}
		}
	}
	for (ACECellActor* Cell : New)
	{
		Drawn.Add(Cell);
		for (const TPair<FFormKey, FShown>& L : Looks)
		{
			ACECellActor::FPlacedObject Placed;
			if (!Cell->GetPlacedObject(L.Key, Placed)) continue;
			if (L.Value.bHidden) Cell->SetReferenceModel(L.Key, FString());
			else if (!L.Value.Model.IsEmpty()) Cell->SetReferenceModel(L.Key, L.Value.Model);
		}
	}
}
