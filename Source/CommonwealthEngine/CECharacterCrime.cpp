// SPDX-License-Identifier: MIT
// Crime, as the game's: taking what someone owns (stealing), picking their locks (trespass), striking (assault) or
// killing (murder) someone who wasn't against the player. It's a crime only if someone who cares sees it: the owner or
// victim, members of the owning faction, or those whose crime faction (CRIF: a town's guards and residents) it's
// reported to. Crime factions keep the player's crime gold (CRVA) and, if their members attack on sight, turn on the
// player until they let it go (ce.Crime.ForgiveDays) or a script settles it (Faction.PlayerPayCrimeGold...). Factions
// that ignore a kind of crime (Goodneighbor's) shrug it off; owners still mind their own things.
#include "CECrime.h"
#include "CECharacter.h"
#include "CECombatSetup.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "Components/CapsuleComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEData/CombatRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

static TAutoConsoleVariable<bool> CVarCrime(TEXT("ce.Crime"), true, TEXT("Stealing, trespass, assault and murder are crimes when someone who cares sees them."));
static TAutoConsoleVariable<float> CVarCrimeForgiveDays(TEXT("ce.Crime.ForgiveDays"), 1.f,
	TEXT("Game days after the last crime against it that a crime faction stops attacking the player and drops their crime gold (0: only scripts settle it)."));
static TAutoConsoleVariable<float> CVarWitnessRange(TEXT("ce.Crime.WitnessRange"), 2000.f, TEXT("Cm: how far NPCs see crimes (half that crouched)."));

namespace
{
	const FFormKey PlayerBase(FName(TEXT("Fallout4.esm")), 0x7);
	const FFormKey PlayerFactionKey(FName(TEXT("Fallout4.esm")), 0x01C21C);
	const FFormKey GameDaysPassed(FName(TEXT("Fallout4.esm")), 0x39);

	TSharedPtr<const FCEGameData> CrimeData(const UObject& Context)
	{
		UGameInstance* Instance = Context.GetWorld() ? Context.GetWorld()->GetGameInstance() : nullptr;
		UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	bool ReadFaction(const FCEGameData& Data, const FFormKey& Faction, FFactionInfo& Out)
	{
		FRecordData R;
		FString Error;
		return !Faction.IsNull() && Data.GetDatabase().Read(Faction, R, Error) && CEData::DecodeFaction(R, Out);
	}

	float Today(UWorld* World)
	{
		const UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		return Scripts ? Scripts->GlobalValue(GameDaysPassed) : 0.f;
	}

	const TCHAR* CrimeName(ECrimeType Type)
	{
		static const TCHAR* const Names[] = { TEXT("stealing"), TEXT("pickpocketing"), TEXT("trespass"), TEXT("assault"), TEXT("murder") };
		return Names[FMath::Min<uint8>(uint8(Type), 4)];
	}
}

bool CECrime::OwnershipOf(const FCEGameData& Data, const FFormKey& Reference, FOwnership& Out)
{
	Out = FOwnership();
	if (Reference.IsNull()) return false;
	const FFormDatabase& Db = Data.GetDatabase();
	FRecordData R;
	FString Error;
	bool bOwned = Db.Read(Reference, R, Error) && CEData::DecodeOwnership(R, Out.Owner, Out.bNoCrime);
	if (!bOwned)
	{
		const FFormKey Cell = Db.GetReferenceCell(Reference);
		bOwned = !Cell.IsNull() && Db.Read(Cell, R, Error) && CEData::DecodeOwnership(R, Out.Owner, Out.bNoCrime);
	}
	if (!bOwned) return false;
	Out.bFaction = Db.Read(Out.Owner, R, Error) && R.Type == CEData::MakeTag("FACT");
	return true;
}

bool CECrime::IsStealing(UWorld* World, const FCEGameData& Data, const FFormKey& Reference, FOwnership* OutOwnership)
{
	FOwnership Own;
	if (!OwnershipOf(Data, Reference, Own) || Own.bNoCrime || Own.Owner == PlayerBase || Own.Owner == PlayerFactionKey) return false;
	if (Own.bFaction)
	{
		// A faction the player is in (the scripts': the host's).
		UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		if (Scripts && Scripts->GetFactionRank(UCEScriptSubsystem::PlayerReference(), Own.Owner) >= 0) return false;
	}
	if (OutOwnership) *OutOwnership = Own;
	return true;
}

bool ACECharacter::CanWitness(const ACECharacter& Criminal) const
{
	if (bDead || !IsNpc()) return false;
	const FVector Me = GetActorLocation(), Them = Criminal.GetActorLocation();
	const double Distance = FVector::Dist(Me, Them);
	double Range = CVarWitnessRange.GetValueOnGameThread();
	if (Criminal.bIsCrouched) Range *= 0.5;
	if (Distance > Range) return false;
	// Right beside it, it's heard (unless crouched); further off it has to be in view (the game's cone is wide: about
	// 190 degrees) with nothing in the way.
	if (Distance <= 200.0 && !Criminal.bIsCrouched) return true;
	if (FVector::DotProduct(GetActorForwardVector(), (Them - Me).GetSafeNormal()) < -0.1) return false;
	return CanSee(Criminal);
}

FCECrimeRecord& ACECharacter::CrimeRecord(const FFormKey& Faction)
{
	for (FCECrimeRecord& R : Progression.Crimes) if (R.Faction.ToKey() == Faction) return R;
	FCECrimeRecord& Added = Progression.Crimes.AddDefaulted_GetRef();
	Added.Faction = FCEFormRef(Faction);
	return Added;
}

bool ACECharacter::CommitCrime(ECrimeType Type, const FFormKey& ThingsOwner, ACECharacter* Victim, int32 Value)
{
	if (!HasAuthority() || IsNpc() || !CVarCrime.GetValueOnGameThread()) return false;
	const TSharedPtr<const FCEGameData> Data = CrimeData(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Data) return false;
	// Stealing what's worth no more than this isn't worth anyone's notice.
	if (Type == ECrimeType::Steal && Value <= FMath::RoundToInt(Scripts ? Scripts->GetGameSettingFloat(TEXT("iCrimeStealDontCareValue"), 0.f) : 0.f)) return false;

	// Who it's against, and the crime factions it's reported to: the owning faction (if it keeps track), the owner's or
	// victim's own crime faction.
	FFormKey OwnerNpc, OwnerFaction;
	TArray<FFormKey> CrimeFactions;
	if (Victim)
	{
		OwnerNpc = Victim->GetActorBase();
		if (!Victim->CombatSetup) Victim->LoadCombat();
		if (Victim->CombatSetup)
		{
			if (!Victim->CombatSetup->CrimeFaction.IsNull()) CrimeFactions.AddUnique(Victim->CombatSetup->CrimeFaction);
			for (const FFactionInfo& F : Victim->CombatSetup->Factions) if (F.TracksCrime()) CrimeFactions.AddUnique(F.Form);
		}
	}
	else if (!ThingsOwner.IsNull())
	{
		FRecordData R;
		FString Error;
		if (Data->GetDatabase().Read(ThingsOwner, R, Error))
		{
			if (R.Type == CEData::MakeTag("FACT"))
			{
				OwnerFaction = ThingsOwner;
				FFactionInfo F;
				if (CEData::DecodeFaction(R, F) && F.TracksCrime()) CrimeFactions.AddUnique(ThingsOwner);
			}
			else
			{
				OwnerNpc = ThingsOwner;
				FNpcCombatInfo Npc;
				if (CEData::DecodeNpcCombat(R, Npc) && !Npc.CrimeFaction.IsNull()) CrimeFactions.AddUnique(Npc.CrimeFaction);
			}
		}
	}

	// Who saw it, of those who care.
	TArray<ACECharacter*> Personal, Witnesses;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* W = *It;
		if (W == this || !W->IsNpc() || W->IsDead()) continue;
		if (!W->CombatSetup) W->LoadCombat();
		if (!W->CombatSetup) continue;
		bool bCompanion = false, bInOwnerFaction = false, bInCrimeFaction = CrimeFactions.Contains(W->CombatSetup->CrimeFaction);
		for (const FFactionInfo& F : W->CombatSetup->Factions)
		{
			bCompanion |= F.EditorId.StartsWith(TEXT("CurrentCompanionFaction")) || F.EditorId.StartsWith(TEXT("CompanionIgnoreCrime"));
			bInOwnerFaction |= !OwnerFaction.IsNull() && F.Form == OwnerFaction;
			bInCrimeFaction |= CrimeFactions.Contains(F.Form);
		}
		if (Scripts && !OwnerFaction.IsNull() && !W->GetActorReference().IsNull()) bInOwnerFaction |= Scripts->GetFactionRank(W->GetActorReference(), OwnerFaction) >= 0;
		const bool bPersonal = W == Victim || (!OwnerNpc.IsNull() && W->GetActorBase() == OwnerNpc) || bInOwnerFaction;
		UE_LOG(LogCommonwealth, Verbose, TEXT("Crime: %s (%s) personal %d crime faction %d companion %d hostile %d can witness %d, %.0f cm"), *W->GetScriptReference().ToString(),
			*W->CombatSetup->EditorId, bPersonal, bInCrimeFaction, bCompanion, W->IsHostileTo(*this), W->CanWitness(*this), FVector::Dist(W->GetActorLocation(), GetActorLocation()));
		if (bCompanion || (!bPersonal && !bInCrimeFaction)) continue;
		// Its enemies don't report it; a victim knows who hit it.
		if (W != Victim && (W->IsHostileTo(*this) || !W->CanWitness(*this))) continue;
		Witnesses.Add(W);
		if (bPersonal)
		{
			Personal.Add(W);
			// An owner's crime faction hears of it from them (a shop's owner faction keeps no track of its own).
			if (!W->CombatSetup->CrimeFaction.IsNull()) CrimeFactions.AddUnique(W->CombatSetup->CrimeFaction);
		}
	}
	if (Witnesses.IsEmpty())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Crime: %s (%s) unseen"), CrimeName(Type), Victim ? *Victim->GetScriptReference().ToString() : *ThingsOwner.ToString());
		return false;
	}

	// Reported: crime gold, and the factions that attack on sight turn on the player.
	const bool bViolent = Type == ECrimeType::Assault || Type == ECrimeType::Murder;
	const float ForgiveDays = CVarCrimeForgiveDays.GetValueOnGameThread();
	FString Reported;
	for (const FFormKey& Faction : CrimeFactions)
	{
		FFactionInfo F;
		if (!ReadFaction(*Data, Faction, F) || F.Ignores(Type)) continue;
		FCECrimeRecord& Record = CrimeRecord(Faction);
		const int32 Gold = F.CrimeGold(Type, Value);
		(bViolent ? Record.GoldViolent : Record.GoldNonViolent) += Gold;
		if (F.bAttackOnSight) Record.bEnemy = true;
		Record.ForgiveDay = ForgiveDays > 0.f ? Today(GetWorld()) + ForgiveDays : 0.f;
		Reported += FString::Printf(TEXT(" %s(+%d%s)"), *F.EditorId, Gold, F.bAttackOnSight ? TEXT(", hostile") : TEXT(""));
	}
	// Owners mind their own things (and victims who they were hit by), whatever their faction ignores.
	for (ACECharacter* W : Personal)
	{
		if (!W->Attackers.Contains(this)) W->Attackers.Add(this);
	}
	++ProgressionRevision;
	FString Seen;
	for (const ACECharacter* W : Witnesses) Seen += TEXT(" ") + (W->CombatSetup ? W->CombatSetup->EditorId : W->GetScriptReference().ToString());
	UE_LOG(LogCommonwealth, Log, TEXT("Crime: %s (%s, worth %d) seen by%s; reported to%s"), CrimeName(Type),
		Victim ? *Victim->GetScriptReference().ToString() : *ThingsOwner.ToString(), Value, *Seen, Reported.IsEmpty() ? TEXT(" no one") : *Reported);
	return true;
}

bool ACECharacter::IsCrimeEnemyOf(const ACECharacter& Npc) const
{
	if (Progression.Crimes.IsEmpty() || !Npc.CombatSetup) return false;
	for (const FCECrimeRecord& R : Progression.Crimes)
	{
		if (!R.bEnemy) continue;
		const FFormKey Faction = R.Faction.ToKey();
		if (Npc.CombatSetup->CrimeFaction == Faction) return true;
		for (const FFactionInfo& F : Npc.CombatSetup->Factions) if (F.Form == Faction) return true;
	}
	return false;
}

int32 ACECharacter::GetCrimeGold(const FFormKey& Faction, int32 Kind) const
{
	for (const FCECrimeRecord& R : Progression.Crimes)
	{
		if (R.Faction.ToKey() == Faction) return Kind == 1 ? R.GoldNonViolent : Kind == 2 ? R.GoldViolent : R.GoldNonViolent + R.GoldViolent;
	}
	return 0;
}

void ACECharacter::SetCrimeGold(const FFormKey& Faction, int32 Gold, int32 Kind, bool bAdd)
{
	if (!HasAuthority() || Faction.IsNull()) return;
	FCECrimeRecord& R = CrimeRecord(Faction);
	if (Kind == 0) { R.GoldNonViolent = R.GoldViolent = 0; }
	int32& Field = Kind == 2 ? R.GoldViolent : R.GoldNonViolent;
	Field = FMath::Max(0, bAdd ? Field + Gold : Gold);
	++ProgressionRevision;
}

bool ACECharacter::IsCrimeEnemy(const FFormKey& Faction) const
{
	for (const FCECrimeRecord& R : Progression.Crimes) if (R.Faction.ToKey() == Faction) return R.bEnemy;
	return false;
}

void ACECharacter::SetCrimeEnemy(const FFormKey& Faction, bool bEnemy)
{
	if (!HasAuthority() || Faction.IsNull()) return;
	FCECrimeRecord& R = CrimeRecord(Faction);
	R.bEnemy = bEnemy;
	R.ForgiveDay = 0.f;
	++ProgressionRevision;
	if (bEnemy) return;
	// Made peace: its members stop fighting this player (unless struck since).
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (!It->IsNpc() || !It->CombatSetup) continue;
		bool bMember = It->CombatSetup->CrimeFaction == Faction;
		for (const FFactionInfo& F : It->CombatSetup->Factions) bMember |= F.Form == Faction;
		if (bMember && It->GetCombatTarget() == this) It->SetCombatTarget(nullptr);
	}
}

void ACECharacter::NoteStolen(const FFormKey& Item, const FFormKey& From, int32 Count)
{
	if (!HasAuthority() || Item.IsNull() || Count <= 0) return;
	for (FCEStolenItem& S : Progression.Stolen)
	{
		if (S.Item.ToKey() == Item && S.Owner.ToKey() == From) { S.Count += Count; ++ProgressionRevision; return; }
	}
	FCEStolenItem& Added = Progression.Stolen.AddDefaulted_GetRef();
	Added.Item = FCEFormRef(Item);
	Added.Owner = FCEFormRef(From);
	Added.Count = Count;
	++ProgressionRevision;
}

void ACECharacter::TickCrime()
{
	if (!HasAuthority() || IsNpc()) return;
	// Stolen things no longer carried (dropped, stored, used) are forgotten.
	for (int32 i = Progression.Stolen.Num() - 1; i >= 0; --i)
	{
		FCEStolenItem& S = Progression.Stolen[i];
		const int32 Carried = CEWorld::InventoryCount(GetInventory(), S.Item.ToKey());
		if (S.Count > Carried) { S.Count = Carried; ++ProgressionRevision; }
		if (S.Count <= 0) Progression.Stolen.RemoveAt(i);
	}
	if (Progression.Crimes.IsEmpty()) return;
	const float Now = Today(GetWorld());
	for (int32 i = Progression.Crimes.Num() - 1; i >= 0; --i)
	{
		const FCECrimeRecord R = Progression.Crimes[i];
		if (R.ForgiveDay <= 0.f || Now < R.ForgiveDay) continue;
		UE_LOG(LogCommonwealth, Log, TEXT("Crime: %s lets it go"), *R.Faction.ToKey().ToString());
		Progression.Crimes.RemoveAt(i);
		SetCrimeEnemy(R.Faction.ToKey(), false);
		Progression.Crimes.RemoveAll([&R](const FCECrimeRecord& X) { return X.Faction == R.Faction; });
	}
}
