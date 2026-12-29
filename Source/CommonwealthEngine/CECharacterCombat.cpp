// SPDX-License-Identifier: MIT
// Combat: health, damage and death; who an NPC fights (its aggression, aggro radius and factions, and whoever hurt
// it); closing in and attacking with its race's attacks; the player's attacks with the equipped weapon. All decided on
// the server; what everyone sees (health, death, the attack animations) replicates.
#include "CECharacter.h"
#include "CEFire.h"
#include "CEDestruction.h"
#include "CEWorld/CEPrintsSubsystem.h"
#include "CEWorld/CEShotEffects.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEAnimInstance.h"
#include "CECombatSetup.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Engine/CollisionProfile.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEGameState.h"
#include "CEPlayerController.h"
#include "Components/CapsuleComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEData/CombatRecords.h"
#include "CEData/PerkRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/HavokPhysics.h"
#include "CEData/RenderRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"

namespace
{
	TAutoConsoleVariable<float> CVarSkipLineRange(TEXT("ce.SkipLineRange"), 2000.f,
		TEXT("Attack with no weapon drawn skips a line said this near (cm), as in conversations; 0: only in conversations."));
	TAutoConsoleVariable<bool> CVarActorAbilities(TEXT("ce.Combat.ActorAbilities"), true, TEXT("NPCs get their race's and spell list's abilities (constant spells) when they load."));
	TAutoConsoleVariable<float> CVarBlockDamage(TEXT("ce.Combat.BlockDamage"), 0.35f, TEXT("Blocking: the share of a blow from in front that still lands."));
	TAutoConsoleVariable<bool> CVarCombat(TEXT("ce.Combat"), true, TEXT("NPCs fight (detect, chase, attack); off: they leave everyone be."));
	TAutoConsoleVariable<bool> CVarCombatLog(TEXT("ce.Combat.Log"), false, TEXT("Logs combat: setups, targets, attacks, hits, deaths."));
	TAutoConsoleVariable<bool> CVarGodMode(TEXT("ce.Combat.God"), false, TEXT("Players take no damage (the game's tgm)."));
	TAutoConsoleVariable<float> CVarDetect(TEXT("ce.Combat.DetectRange"), 2000.f, TEXT("How far (game units) aggressive NPCs notice those they'd fight."));
	TAutoConsoleVariable<float> CVarRespawn(TEXT("ce.Combat.RespawnSeconds"), 6.f, TEXT("A dead player gets up again after this long (no saves to load yet)."));
	TAutoConsoleVariable<float> CVarReviveGrace(TEXT("ce.Combat.ReviveGraceSeconds"), 5.f,
		TEXT("A player just up again can't be hurt, and enemies leave them be, for this long (else whoever killed them kills them again at once)."));

	bool Log() { return CVarCombatLog.GetValueOnGameThread(); }
	double Units(double GameUnits) { return GameUnits * CEWorld::UnitsToCm; }

	const FFormKey& HealthValue() { static const FFormKey K(FName(TEXT("Fallout4.esm")), 0x0002D4); return K; }
	const FFormKey& AggressionValue() { static const FFormKey K(FName(TEXT("Fallout4.esm")), 0x0002BC); return K; }
	const FFormKey& EnduranceValue() { static const FFormKey K(FName(TEXT("Fallout4.esm")), 0x0002C4); return K; }
	const FFormKey& PlayerFaction() { static const FFormKey K(FName(TEXT("Fallout4.esm")), 0x01C21C); return K; }
}

/** What an NPC fights with and how it decides to: from its (templated) actor base, race and factions. */

namespace
{
	TSharedPtr<const FCEGameData> CombatGameDataOf(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** The reaction between two sets of factions: Enemy if either lists the other's as one, else Ally if either is friendly or they share one. */
	EFactionReaction Reaction(const TArray<FFactionInfo>& Mine, const TArray<FFactionInfo>& Theirs, const UCEScriptSubsystem* Scripts)
	{
		TArray<FFormKey> MyKeys, TheirKeys;
		for (const FFactionInfo& F : Mine) MyKeys.Add(F.Form);
		for (const FFactionInfo& F : Theirs) TheirKeys.Add(F.Form);
		bool bEnemy = false, bFriendly = false;
		auto Look = [&](const TArray<FFactionInfo>& From, const TArray<FFormKey>& ToKeys)
		{
			for (const FFactionInfo& F : From)
			{
				for (const FFormKey& Other : ToKeys)
				{
					// What scripts set (Faction.SetEnemy / SetAlly) over the record's relations.
					const int32 Set = Scripts ? Scripts->GetFactionReactionOverride(F.Form, Other) : -1;
					const EFactionReaction R = Set == 1 ? EFactionReaction::Enemy : Set == 2 ? EFactionReaction::Ally : Set == 3 ? EFactionReaction::Friend
						: Set == 0 ? EFactionReaction::Neutral : F.ReactionTo(Other);
					bEnemy |= R == EFactionReaction::Enemy;
					bFriendly |= R == EFactionReaction::Ally || R == EFactionReaction::Friend;
				}
			}
		};
		Look(Mine, TheirKeys);
		Look(Theirs, MyKeys);
		// Shared factions: on the same side.
		for (const FFormKey& K : MyKeys) bFriendly |= TheirKeys.Contains(K);
		return bEnemy ? EFactionReaction::Enemy : bFriendly ? EFactionReaction::Ally : EFactionReaction::Neutral;
	}
}

FFormKey ACECharacter::GetScriptReference() const
{
	if (IsNpc()) return GetActorReference();
	// A player: theirs (the host's is PlayerRef), kept for when it has no controller for a moment.
	// (The HUD asks every frame: the key is only rebuilt when the player id it stands for changes. PlayerReferenceFor
	// gives PlayerRef, whose PlayerIdOf is 0, for ids 0 and 1, else the id's own key.)
	auto Refresh = [this](uint32 Id)
	{
		if (ScriptPlayerKey.IsNull() || UCEScriptSubsystem::PlayerIdOf(ScriptPlayerKey) != (Id <= 1 ? 0u : Id)) ScriptPlayerKey = UCEScriptSubsystem::PlayerReferenceFor(Id);
	};
	if (HasAuthority())
	{
		if (const ACEPlayerController* PC = Cast<ACEPlayerController>(GetController())) Refresh(PC->ScriptPlayerId);
	}
	else if (ScriptPlayerId) Refresh(ScriptPlayerId);
	if (!ScriptPlayerKey.IsNull()) return ScriptPlayerKey;
	static const FFormKey PlayerRef = UCEScriptSubsystem::PlayerReference();
	return PlayerRef;
}

FFormKey ACECharacter::ScriptLookReference() const
{
	return GetScriptReference();
}

static TAutoConsoleVariable<bool> CVarRagdolls(TEXT("ce.Ragdolls"), true, TEXT("The dead go limp in their skeleton's ragdoll (off: the old fall-over placeholder)."));
static TAutoConsoleVariable<bool> CVarCorpsePose(TEXT("ce.Ragdoll.CorpsePose"), true, TEXT("Placed corpses start their ragdoll from the pose saved on the reference (XRGD) rather than standing."));

int32 ACECharacter::GetCombatBodyPartCount() const { return CombatSetup ? CombatSetup->BodyParts.Num() : -1; }
FFormKey ACECharacter::GetCombatUnarmedWeapon() const { return CombatSetup ? CombatSetup->UnarmedWeapon : FFormKey(); }

void ACECharacter::RefreshRaceCombat()
{
	// What the race gives (hit locations, fists, resistances, attacks, abilities) worked out again; health as it is.
	if (!CombatSetup || bDead) return;
	const float WasHealth = Health, WasMax = HealthMax;
	const FFormKey WasRace = CombatRace;
	const TArray<FFormKey> WasAbilities = CombatRaceAbilities;
	LoadCombat();
	Health = WasHealth;
	HealthMax = WasMax;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	int32 Dispelled = 0;
	if (HasAuthority() && Scripts)
	{
		for (const FFormKey& Spell : WasAbilities)
		{
			if (CombatRaceAbilities.Contains(Spell)) continue;
			Scripts->DispelSpell(GetScriptReference(), Spell);
			++Dispelled;
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Combat %s: race %s -> %s (%d body parts, fists %s, %d abilities, %d dispelled)"), *GetScriptReference().ToString(), *WasRace.ToString(),
		*CombatRace.ToString(), CombatSetup->BodyParts.Num(), *CombatSetup->UnarmedWeapon.ToString(), CombatRaceAbilities.Num(), Dispelled);
}

void ACECharacter::LoadCombat()
{
	TSharedPtr<FCECombatSetup> Setup = MakeShared<FCECombatSetup>();
	CombatSetup = Setup;
	const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Me = GetScriptReference();
	if (!IsNpc())
	{
		// The player: 80 + 5 per point of Endurance (1 until S.P.E.C.I.A.L. is chosen), more each level (UpdatePlayerHealth).
		const float Endurance = Special.Num() == 7 ? float(Special[2]) : Scripts ? FMath::Max(1.f, Scripts->GetActorValue(Me, EnduranceValue())) : 1.f;
		Setup->BaseHealth = 80.f + 5.f * Endurance + (Progression.Level - 1) * (2.5f + 0.5f * Endurance);
		Setup->UnarmedDamage = 4.f;
		if (Data)
		{
			FRecordData R;
			FFactionInfo F;
			FString Error;
			if (Data->GetDatabase().Read(PlayerFaction(), R, Error) && CEData::DecodeFaction(R, F)) Setup->Factions.Add(MoveTemp(F));
			// Fists: the race's unarmed weapon (the human race's, a mod's race's own); its values (resistances some races have).
			FRaceCombatInfo Race;
			FItemRecordInfo Unarmed;
			CombatRace = Appearance.Race.ToKey();
			if (Data->GetDatabase().Read(Appearance.Race.ToKey(), R, Error) && CEData::DecodeRaceCombat(R, Race))
			{
				Setup->Values = Race.Values;
				Setup->UnarmedWeapon = Race.UnarmedWeapon;
				Setup->Attacks = Race.Attacks; // its power attacks' multipliers
				if (Data->GetDatabase().Read(Race.BodyPartData, R, Error)) CEData::DecodeBodyParts(R, Setup->BodyParts);
				if (!Race.UnarmedWeapon.IsNull() && CEWorld::ReadItem(*Data, Race.UnarmedWeapon, Unarmed) && Unarmed.TotalDamage() > 0) Setup->UnarmedDamage = float(Unarmed.TotalDamage());
			}
		}
		HealthMax = Setup->BaseHealth;
		Health = HealthMax;
		return;
	}
	if (!Data) return;
	const FFormDatabase& Db = Data->GetDatabase();
	const uint32 Seed = GetTypeHash(GetActorReference());
	auto ReadNpc = [&](uint16 Part, FNpcCombatInfo& Out)
	{
		FRecordData R;
		FString Error;
		return Db.Read(CEWorld::ResolveNpc(*Data, GetActorBase(), Part, Seed, GetListLevel()), R, Error) && CEData::DecodeNpcCombat(R, Out);
	};
	// Each part from the template that supplies it (ACBS template flags): stats 0x2, factions 0x4, AI data 0x10, attacks 0x800.
	FNpcCombatInfo Stats, Factions, Ai, Attacks, Traits;
	ReadNpc(0x2, Stats);
	ReadNpc(0x4, Factions);
	ReadNpc(0x10, Ai);
	ReadNpc(0x800, Attacks);
	ReadNpc(0x1, Traits);
	{
		FRecordData R;
		FString Error;
		if (Db.Read(CEWorld::ResolveNpc(*Data, GetActorBase(), 0x1, Seed, GetListLevel()), R, Error)) Setup->EditorId = R.GetString(CEData::MakeTag("EDID"));
	}
	Setup->Aggression = Ai.Aggression;
	Setup->Confidence = Ai.Confidence;
	Setup->Assistance = Ai.Assistance;
	Setup->bAggroRadius = Ai.bAggroRadius;
	Setup->AggroRadius = Ai.bAggroRadius ? Units(FMath::Max(Ai.AttackRadius, Ai.WarnAttackRadius)) : 0.0;
	Setup->CrimeFaction = Factions.CrimeFaction;
	for (const TPair<FFormKey, int8>& F : Factions.Factions)
	{
		FRecordData R;
		FString Error;
		FFactionInfo Info;
		if (F.Value >= 0 && Db.Read(F.Key, R, Error) && CEData::DecodeFaction(R, Info)) Setup->Factions.Add(MoveTemp(Info));
	}
	if (bOnPlayerSide)
	{
		// Built in a settlement: the player's, as the game makes what a workshop builds (its template's turret faction
		// would have it shoot its builder).
		Setup->Factions.Reset();
		Setup->CrimeFaction = FFormKey();
		FRecordData R;
		FString Error;
		FFactionInfo Info;
		if (Db.Read(PlayerFaction(), R, Error) && CEData::DecodeFaction(R, Info)) Setup->Factions.Add(MoveTemp(Info));
	}
	// A race scripts gave it (SetRace) stands in for its own, attack race and all: a ghoul made of a human fights as one.
	if (const FFormKey Scripted = Scripts ? Scripts->GetScriptRace(ScriptLookReference()) : FFormKey(); !Scripted.IsNull())
	{
		Traits.Race = Scripted;
		Attacks.AttackRace = FFormKey();
	}
	// Attacks: its own, else its attack race's, else its race's.
	FRaceCombatInfo Race;
	{
		FRecordData R;
		FString Error;
		const FFormKey RaceKey = !Attacks.AttackRace.IsNull() ? Attacks.AttackRace : Traits.Race;
		if (Db.Read(RaceKey, R, Error)) CEData::DecodeRaceCombat(R, Race);
		if (RaceKey != Traits.Race && Db.Read(Traits.Race, R, Error))
		{
			FRaceCombatInfo Own;
			CEData::DecodeRaceCombat(R, Own);
			Race.Values = Own.Values;
			if (Race.UnarmedWeapon.IsNull()) Race.UnarmedWeapon = Own.UnarmedWeapon;
		}
	}
	Setup->Attacks = Attacks.Attacks.Num() ? Attacks.Attacks : Race.Attacks;
	{
		// Body parts: its own race's (not the attack race's).
		FRecordData R;
		FString Error;
		FRaceCombatInfo Own;
		if (Db.Read(Traits.Race, R, Error) && CEData::DecodeRaceCombat(R, Own) && Db.Read(Own.BodyPartData, R, Error)) CEData::DecodeBodyParts(R, Setup->BodyParts);
	}
	{
		FRecordData R;
		FString Error;
		if (Db.Read(CEWorld::ResolveNpc(*Data, GetActorBase(), 0x8, Seed, GetListLevel()), R, Error) && R.Type == CEData::MakeTag("NPC_"))
		{
			for (int32 i = 0; i < R.Count(CEData::MakeTag("PRKR")); ++i)
			{
				uint32 Id = 0;
				if (R.Read(CEData::MakeTag("PRKR"), 0, Id, i) && Id) Setup->Perks.Add(R.ResolveFormId(Id));
			}
		}
	}
	Setup->Values = Stats.Values;
	for (const TPair<FFormKey, float>& V : Race.Values)
	{
		if (!Setup->Values.ContainsByPredicate([&](const TPair<FFormKey, float>& Own) { return Own.Key == V.Key; })) Setup->Values.Add(V);
	}
	Setup->UnarmedWeapon = Race.UnarmedWeapon;
	FItemRecordInfo Unarmed;
	if (!Race.UnarmedWeapon.IsNull() && CEWorld::ReadItem(*Data, Race.UnarmedWeapon, Unarmed) && Unarmed.TotalDamage() > 0) Setup->UnarmedDamage = float(Unarmed.TotalDamage());
	// Health: its own Health value, else its race's, else what the editor worked out.
	float BaseHealth = CEData::FindValue(Stats.Values, HealthValue(), -1.f);
	if (BaseHealth <= 0.f) BaseHealth = CEData::FindValue(Race.Values, HealthValue(), -1.f);
	if (BaseHealth <= 0.f) BaseHealth = Stats.CalculatedHealth > 0 ? float(Stats.CalculatedHealth) : 50.f;
	// One whose level follows the player's (and whose record doesn't fix its health) gets more for each level.
	if (Stats.bPcLevelMult && CEData::FindValue(Stats.Values, HealthValue(), -1.f) <= 0.f)
	{
		const float PerLevel = Scripts ? Scripts->GetGameSettingFloat(TEXT("fNPCHealthLevelBonus"), 5.f) : 5.f;
		BaseHealth += PerLevel * float(GetActorLevel() - 1);
	}
	Setup->BaseHealth = BaseHealth;
	if (Scripts)
	{
		// Scripts read (and may change) these as actor values; what they set wins.
		Scripts->SetActorBaseValue(Me, HealthValue(), BaseHealth, true);
		Scripts->SetActorBaseValue(Me, AggressionValue(), float(Ai.Aggression), true);
		HealthMax = FMath::Max(1.f, Scripts->GetActorBaseValue(Me, HealthValue()));
		Health = FMath::Clamp(Scripts->GetActorValue(Me, HealthValue()), 0.f, HealthMax);
		// Killed earlier (by a script, or in an earlier visit): a corpse.
		if (Scripts->IsActorDead(Me) || Health <= 0.f)
		{
			Health = 0.f;
			bDead = true;
			ApplyDeathState();
		}
	}
	else
	{
		HealthMax = Health = BaseHealth;
	}
	// Its abilities (constant spells: its race's and its own spell list's, what RobCo Patcher and SPID add there), as
	// the game puts them on an actor when it loads. Their effects run (a script effect's script too); a spell already
	// on it isn't added twice.
	if (HasAuthority() && Scripts && CVarActorAbilities.GetValueOnGameThread())
	{
		TArray<FFormKey> Spells;
		auto Collect = [&](const FFormKey& Form)
		{
			FRecordData R;
			FString Error;
			if (Form.IsNull() || !Db.Read(Form, R, Error)) return;
			for (int32 i = 0; i < R.Count(CEData::MakeTag("SPLO")); ++i)
			{
				uint32 Id = 0;
				if (R.Read(CEData::MakeTag("SPLO"), 0, Id, i) && Id) Spells.AddUnique(R.ResolveFormId(Id));
			}
		};
		Collect(Traits.Race);
		CombatRaceAbilities = Spells;
		CombatRace = Traits.Race;
		Collect(CEWorld::ResolveNpc(*Data, GetActorBase(), 0x8, Seed, GetListLevel())); // its spell list's template
		int32 Cast = 0;
		for (const FFormKey& Spell : Spells)
		{
			FRecordData R;
			FString Error;
			FSpellInfo Info;
			if (!Db.Read(Spell, R, Error) || R.Type != CEData::MakeTag("SPEL") || !CEData::DecodeSpell(R, Info) || Info.Type != FSpellInfo::TypeAbility) continue;
			Cast += Scripts->CastSpell(Spell, Me, Me) > 0 ? 1 : 0;
		}
		if (Log() && Cast) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %d abilities on it"), *Me.ToString(), Cast);
	}
	if (Log())
	{
		FString FactionNames;
		for (const FFactionInfo& F : Setup->Factions) FactionNames += F.EditorId + TEXT(" ");
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s (%s): health %.0f/%.0f, aggression %d, confidence %d, assistance %d, aggro radius %.0f, %d attacks, unarmed %.0f, factions %s"),
			*Me.ToString(), *Setup->EditorId, Health, HealthMax, Setup->Aggression, Setup->Confidence, Setup->Assistance, Setup->AggroRadius / CEWorld::UnitsToCm, Setup->Attacks.Num(),
			Setup->UnarmedDamage, *FactionNames);
	}
}

const TArray<FFactionInfo>& ACECharacter::CurrentFactions() const
{
	static const TArray<FFactionInfo> None;
	if (!CombatSetup) return None;
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return CombatSetup->Factions;
	const uint32 Generation = Scripts->GetFactionGeneration();
	if (Generation == FactionCacheGeneration && FactionCacheSetup == CombatSetup.Get()) return FactionCache;
	FactionCacheGeneration = Generation;
	FactionCacheSetup = CombatSetup.Get();
	FactionCache = CombatSetup->Factions;
	TArray<FFormKey> Added, Removed;
	Scripts->GetFactionChanges(GetScriptReference(), Added, Removed);
	FactionCache.RemoveAll([&Removed](const FFactionInfo& F) { return Removed.Contains(F.Form); });
	const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
	for (const FFormKey& Faction : Added)
	{
		if (!Data || FactionCache.ContainsByPredicate([&Faction](const FFactionInfo& F) { return F.Form == Faction; })) continue;
		FRecordData R;
		FString Error;
		FFactionInfo Info;
		if (Data->GetDatabase().Read(Faction, R, Error) && CEData::DecodeFaction(R, Info)) FactionCache.Add(MoveTemp(Info));
	}
	return FactionCache;
}

int32 ACECharacter::FactionRelationTo(const ACECharacter& Other) const
{
	if (&Other == this || !CombatSetup || !Other.CombatSetup) return 0;
	const EFactionReaction R = Reaction(CurrentFactions(), Other.CurrentFactions(), GetWorld()->GetSubsystem<UCEScriptSubsystem>());
	return R == EFactionReaction::Enemy ? 1 : R == EFactionReaction::Ally || R == EFactionReaction::Friend ? 2 : 0;
}

bool ACECharacter::IsHostileTo(const ACECharacter& Other, FString* Why) const
{
	auto Because = [Why](const FString& Reason) { if (Why) *Why = Reason; return true; };
	if (&Other == this || Other.bDead || Other.bNoClip || !CombatSetup || !Other.CombatSetup) return false;
	for (const TWeakObjectPtr<ACECharacter>& A : Attackers) if (A.Get() == &Other) return Because(TEXT("hurt by it"));
	// A player whose crimes its crime faction (or one of its own) hasn't forgiven.
	if (IsNpc() && !Other.IsNpc() && Other.IsCrimeEnemyOf(*this)) return Because(TEXT("crime"));
	const EFactionReaction R = Reaction(CurrentFactions(), Other.CurrentFactions(), GetWorld()->GetSubsystem<UCEScriptSubsystem>());
	if (R == EFactionReaction::Ally || R == EFactionReaction::Friend) return false;
	// Fighting someone it helps (its allies, its friends, whom it follows): it joins in.
	if (Helps(Other.CombatTarget.Get())) return Because(TEXT("fighting one it helps"));
	// Within its aggro radius: attacked, however unaggressive it is.
	if (CombatSetup->bAggroRadius && FVector::Dist(GetActorLocation(), Other.GetActorLocation()) <= CombatSetup->AggroRadius) return Because(TEXT("in its aggro radius"));
	// Aggression as scripts left it (an ambusher's goes up when it's sprung): 1 enemies, 2 neutrals too, 3 anyone.
	int32 Aggression = CombatSetup->Aggression;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Aggression = FMath::RoundToInt(Scripts->GetActorValue(GetScriptReference(), AggressionValue()));
	if (Aggression >= 2) return Because(FString::Printf(TEXT("aggression %d (record %d), reaction %d"), Aggression, CombatSetup->Aggression, int32(R))); // (allies and friends are out already)
	if (Aggression == 1 && R == EFactionReaction::Enemy) return Because(TEXT("aggression 1, enemy faction"));
	return false;
}

bool ACECharacter::IsOnSideOf(const ACECharacter& Other) const
{
	if (&Other == this) return true;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const EFactionReaction R = Reaction(CurrentFactions(), Other.CurrentFactions(), Scripts);
	if (R == EFactionReaction::Ally || R == EFactionReaction::Friend) return true;
	if ((Activity == EActivity::Follow && FollowTarget.Get() == &Other) || (Other.Activity == EActivity::Follow && Other.FollowTarget.Get() == this)) return true;
	return Scripts && ((!Other.IsNpc() && Scripts->IsPlayerTeammate(GetScriptReference())) || (!IsNpc() && Scripts->IsPlayerTeammate(Other.GetScriptReference())));
}

bool ACECharacter::ForgivesHit(ACECharacter& Source, bool bCount)
{
	if (!CombatSetup || !Source.CombatSetup || bDead)
	{
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: hit by %s, no setup (%d %d)"), *GetScriptReference().ToString(), *Source.GetScriptReference().ToString(), CombatSetup != nullptr, Source.CombatSetup != nullptr);
		return false;
	}
	for (const TWeakObjectPtr<ACECharacter>& A : Attackers) if (A.Get() == &Source) { if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: hit by %s, already against it"), *GetScriptReference().ToString(), *Source.GetScriptReference().ToString()); return false; }
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const EFactionReaction R = Reaction(CurrentFactions(), Source.CurrentFactions(), Scripts);
	const bool bFollows = (Activity == EActivity::Follow && FollowTarget.Get() == &Source) || (Source.Activity == EActivity::Follow && Source.FollowTarget.Get() == this);
	// A player's teammate (a companion) and the players: allies, both ways.
	const bool bTeammate = Scripts && ((!Source.IsNpc() && Scripts->IsPlayerTeammate(GetScriptReference()))
		|| (!IsNpc() && Scripts->IsPlayerTeammate(Source.GetScriptReference())));
	bool bAlly = bFollows || bTeammate || R == EFactionReaction::Ally;
	bool bFriend = R == EFactionReaction::Friend;
	// Simple Offence Suppression (po3_SimpleOffenceSuppressionF4.dll): a neutral one the player hits counts as a friend
	// (or an ally, by its ini) for that, so a stray bullet doesn't turn it at once; creatures by its ini.
	if (!bAlly && !bFriend && R == EFactionReaction::Neutral && !Source.IsNpc() && Scripts)
	{
		const TSharedPtr<const FCEGameData> Data = Scripts->GameData();
		if (Data && Data->HasF4sePlugin(TEXT("po3_SimpleOffenceSuppressionF4.dll")))
		{
			const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("po3_SimpleOffenceSuppression.ini"));
			auto Value = [&Ini](const TCHAR* Key, const TCHAR* Default) { const FString* V = Ini.Find(FString(TEXT("settings.")) + Key); return V ? *V : FString(Default); };
			const bool bCombatNow = CombatTarget.IsValid() || Source.CombatTarget.IsValid();
			const bool bCreature = !IsTactician();
			if (!(bCreature && Value(TEXT("bdisablecreatureoffencesuppression"), TEXT("true")).ToBool())
				&& (!Value(TEXT("bonlycombat"), TEXT("false")).ToBool() || bCombatNow))
			{
				if (Value(TEXT("bignorefriendlyfire"), TEXT("false")).ToBool()) return true;
				if (FCString::Atoi(*Value(TEXT("isuppressionmode"), TEXT("0"))) == 1) bAlly = true;
				else bFriend = true;
			}
		}
	}
	if (!bAlly && !bFriend)
	{
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: hit by %s, no friend (reaction %d, activity %d)"), *GetScriptReference().ToString(), *Source.GetScriptReference().ToString(), int32(R), int32(Activity));
		return false;
	}
	// A script's IgnoreFriendlyHits: every one is forgiven. Burning and the like aren't hits.
	if (!bCount) return true;
	if (Scripts && Scripts->IsIgnoringFriendlyHits(GetScriptReference()))
	{
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: friendly hit from %s (%s): forgiven, it ignores friendly hits"), *GetScriptReference().ToString(),
			*Source.GetScriptReference().ToString(), bAlly ? TEXT("ally") : TEXT("friend"));
		return true;
	}
	auto Setting = [Scripts](const TCHAR* Name, float Default) { return Scripts ? Scripts->GetGameSettingFloat(Name, Default) : Default; };
	const double Now = GetWorld()->GetTimeSeconds();
	FFriendHits* Hits = FriendHits.FindByPredicate([&](const FFriendHits& H) { return H.From.Get() == &Source; });
	if (!Hits) { Hits = &FriendHits.AddDefaulted_GetRef(); Hits->From = &Source; }
	if (Now - Hits->Last > Setting(TEXT("fFriendHitTimer"), 10.f)) Hits->Count = 0;
	Hits->Last = Now;
	++Hits->Count;
	const bool bCombat = CombatTarget.IsValid() || Source.CombatTarget.IsValid();
	const float Allowed = bAlly
		? (bCombat ? Setting(TEXT("iAllyHitCombatAllowed"), 1000.f) : Setting(TEXT("iAllyHitNonCombatAllowed"), 3.f))
		: (bCombat ? Setting(TEXT("iFriendHitCombatAllowed"), 3.f) : Setting(TEXT("iFriendHitNonCombatAllowed"), 0.f));
	const bool bForgive = Hits->Count <= int32(Allowed);
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: friendly hit %d from %s (%s, %s; %d allowed)%s"), *GetScriptReference().ToString(), Hits->Count,
		*Source.GetScriptReference().ToString(), bAlly ? TEXT("ally") : TEXT("friend"), bCombat ? TEXT("in combat") : TEXT("out of combat"), int32(Allowed),
		bForgive ? TEXT(": forgiven") : TEXT(": too many, turns on them"));
	if (bForgive) return true;
	FriendHits.RemoveAll([&](const FFriendHits& H) { return H.From.Get() == &Source; });
	return false;
}

bool ACECharacter::Helps(const ACECharacter* Other) const
{
	if (!Other || Other == this || Other->bDead || !CombatSetup || !Other->CombatSetup) return false;
	if (Activity == EActivity::Follow && FollowTarget.Get() == Other) return true;
	if (CombatSetup->Assistance == 0) return false;
	const EFactionReaction R = Reaction(CurrentFactions(), Other->CurrentFactions(), GetWorld()->GetSubsystem<UCEScriptSubsystem>());
	return R == EFactionReaction::Ally || (CombatSetup->Assistance >= 2 && R == EFactionReaction::Friend);
}

bool ACECharacter::CanSee(const ACECharacter& Other) const
{
	// Not through the world weather's fog (Fog Gloom).
	if (const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && State->GetSightLimit() < TNumericLimits<float>::Max()
		&& FVector::Dist(GetActorLocation(), Other.GetActorLocation()) > State->GetSightLimit() * CEWorld::UnitsToCm) return false;
	const float MyHalf = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const FVector Eyes = GetActorLocation() + FVector(0.0, 0.0, MyHalf * 0.7);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CECombatSight), false, this);
	Params.AddIgnoredActor(&Other);
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_WorldStatic);
	FHitResult Hit;
	for (const double Up : { 0.5, 0.0 })
	{
		const FVector To = Other.GetActorLocation() + FVector(0.0, 0.0, Other.GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * Up);
		if (!GetWorld()->LineTraceSingleByObjectType(Hit, Eyes, To, Objects, Params)) return true;
	}
	return false;
}

void ACECharacter::SetCombatTarget(ACECharacter* Target)
{
	if (CombatTarget.Get() == Target) return;
	ACECharacter* Previous = CombatTarget.Get();
	// Stalking is for one prey: a new one (or none) and it's out in the open.
	if (bLurking) { bLurking = false; SpottedBy.Reset(); LurkNotice.Reset(); }
	CombatTarget = Target;
	if (IsNpc())
	{
		if (Previous && !Previous->IsNpc()) Previous->UpdatePlayerCombatState();
		if (Target && !Target->IsNpc()) Target->UpdatePlayerCombatState();
	}
	ChasePath.Reset();
	ChaseRepathAt = 0.0;
	bFleeing = false;
	FleeSafeSince = -1.0;
	if (Target) LastSeenTarget = GetWorld()->GetTimeSeconds();
	// The fight over: a creature leaves its combat stance (weapUnequip, where its graph has one).
	if (!Target && bCombatStance)
	{
		bCombatStance = false;
		if (Behavior && Behavior->WouldAnswer(TEXT("weapUnequip"))) PlayGraphEvent(TEXT("weapUnequip"));
	}
	if (Log())
	{
		FString Why;
		if (Target) IsHostileTo(*Target, &Why);
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: target %s%s"), *GetScriptReference().ToString(), Target ? *Target->GetScriptReference().ToString() : TEXT("none"),
			Why.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (%s)"), *Why));
	}
	// Into a fight (spotting them), or out of one with the foe down or gone.
	if (IsNpc() && !bDead)
	{
		if (Target && !Previous) { Bark(TEXT("NOTC"), Target); NextTauntAt = 0.0; }
		else if (!Target && Previous) Bark(TEXT("COTN"), Previous, 1.f, 2.f);
	}
	if (IsNpc())
	{
		// The fight over (or a new one): up from cover, plans dropped.
		if (Tactics.bCrouched) CrouchForCover(false);
		Tactics.Against.Reset();
		Tactics.Path.Reset();
		// Out of any furniture or idle it was in, weapon out.
		if (Target)
		{
			if (IsUsingFurniture()) LeaveFurniture();
			if (!GetEquippedWeapon().IsNull() && !IsWeaponDrawn()) SetWeaponDrawn(true);
		}
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
		{
			Scripts->NotifyCombatState(GetScriptReference(), Target ? Target->GetScriptReference() : FFormKey(), Target ? 1 : 0);
		}
	}
}

bool ACECharacter::IsPlayerInCombat(ACECharacter** Opponent) const
{
	if (IsNpc() || bDead) return false;
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		// (A creature stalking them unseen isn't a fight yet.)
		if (!It->IsNpc() || It->bDead || It->bLurking || It->CombatTarget.Get() != this) continue;
		if (Opponent) *Opponent = *It;
		return true;
	}
	return false;
}

void ACECharacter::UpdatePlayerCombatState()
{
	if (IsNpc() || !HasAuthority()) return;
	ACECharacter* Opponent = nullptr;
	const bool bNow = IsPlayerInCombat(&Opponent);
	if (bNow == bPlayerInCombat) return;
	bPlayerInCombat = bNow;
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: player %s combat (%s)"), *GetScriptReference().ToString(), bNow ? TEXT("enters") : TEXT("leaves"), Opponent ? *Opponent->GetScriptReference().ToString() : TEXT("-"));
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		Scripts->NotifyCombatState(GetScriptReference(), Opponent ? Opponent->GetScriptReference() : FFormKey(), bNow ? 1 : 0);
	}
}

void ACECharacter::StartCombatWith(ACECharacter* Target)
{
	if (!HasAuthority() || bDead) return;
	if (!Target)
	{
		// StopCombat / StopCombatAlarm: it drops its fight and what it held against its foe; on a player, everyone
		// fighting it stops (a surrender, a scene). Hostile factions can still start a new one.
		if (ACECharacter* Was = CombatTarget.Get()) Attackers.Remove(Was);
		if (!IsNpc())
		{
			for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
			{
				if (!It->IsNpc() || It->CombatTarget.Get() != this) continue;
				It->Attackers.Remove(this);
				It->SetCombatTarget(nullptr);
			}
			Attackers.Reset();
		}
	}
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: told to fight %s"), *GetScriptReference().ToString(), Target ? *Target->GetScriptReference().ToString() : TEXT("no one (stop)"));
	if (Target && !Attackers.Contains(Target)) Attackers.Add(Target);
	SetCombatTarget(Target);
}

bool ACECharacter::TickCombat(float DeltaSeconds, double Now)
{
	if (!CombatSetup && CombatGameDataOf(*this))
	{
		LoadCombat();
	}
	// Its rounds still in the air land, whatever became of it.
	if (Tactics.Flights.Num()) TickFlights(DeltaSeconds, Now);
	if (bDead)
	{
		if (!IsNpc() && ReviveAt >= 0.0 && Now >= ReviveAt) Revive();
		return true;
	}
	if (bBleedingOut)
	{
		if (!bNoBleedoutRecovery && BleedoutRecoverAt >= 0.0 && Now >= BleedoutRecoverAt) EndBleedout();
		return true;
	}
	// Thrown down or getting up: nothing else until on its feet.
	if (IsKnockedDown()) return true;
	if (!IsNpc() || !CombatSetup || !CVarCombat.GetValueOnGameThread()) return false;
	ACECharacter* Target = CombatTarget.Get();
	if (Target && (Target->bDead || Target->bNoClip || Target->bBleedingOut || Now < Target->ReviveGraceUntil)) { SetCombatTarget(nullptr); Target = nullptr; }
	// Looking for someone to fight: the players (and anyone who hurt it) within range and in sight.
	if (Now >= NextDetectAt)
	{
		NextDetectAt = Now + 0.4;
		const double Range = FMath::Max(CombatSetup->AggroRadius, Units(CVarDetect.GetValueOnGameThread()));
		if (!Target)
		{
			ACECharacter* Best = nullptr;
			double BestDistance = Range;
			auto Consider = [&](ACECharacter* Other)
			{
				if (!Other || Other == this || Other->bBleedingOut || Now < Other->ReviveGraceUntil) return;
				const double D = FVector::Dist(GetActorLocation(), Other->GetActorLocation());
				// A sneaker is fought only once noticed (CECharacterStealth.cpp).
				if (D < BestDistance && IsHostileTo(*Other) && CanSee(*Other) && Other->IsDetectedBy(this)) { Best = Other; BestDistance = D; }
			};
			for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It) Consider(It->IsValid() ? Cast<ACECharacter>((*It)->GetPawn()) : nullptr);
			for (const TWeakObjectPtr<ACECharacter>& A : Attackers) Consider(A.Get());
			// Anyone near who is fighting someone it helps (only for those that help anyone at all).
			if (IsNpc() && (CombatSetup->Assistance > 0 || Activity == EActivity::Follow))
			{
				for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
				{
					ACECharacter* Other = *It;
					if (Other == this || !Other->CombatTarget.IsValid() || !Helps(Other->CombatTarget.Get())) continue;
					if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: %s is fighting %s, whom it helps (%.0f cm, hostile %d, seen %d, noticed %d)"),
						*GetScriptReference().ToString(), *Other->GetName(), *Other->CombatTarget->GetName(), FVector::Dist(GetActorLocation(), Other->GetActorLocation()),
						IsHostileTo(*Other) ? 1 : 0, CanSee(*Other) ? 1 : 0, Other->IsDetectedBy(this) ? 1 : 0);
					// An ally's fight is heard: it comes to help without seeing it, within earshot.
					const double D = FVector::Dist(GetActorLocation(), Other->GetActorLocation());
					if (D < FMath::Min(BestDistance, 4000.0) && IsHostileTo(*Other)) { Best = Other; BestDistance = D; }
				}
			}
			if (Best) SetCombatTarget(Best);
			Target = Best;
		}
		else if (CanSee(*Target) && Target->IsDetectedBy(this))
		{
			LastSeenTarget = Now;
		}
		else if (Now - LastSeenTarget > (Target->IsSneaking() ? 8.0 : 20.0))
		{
			// Lost them a good while: gives up (and forgets they hurt it).
			Attackers.Remove(Target);
			SetCombatTarget(nullptr);
			return false;
		}
	}
	if (!Target) return false;
	// With several players about, people pick their foe (the exposed, the isolated, the less fought).
	if (ACECharacter* Better = RethinkTarget(Target, Now); Better && Better != Target)
	{
		SetCombatTarget(Better);
		Target = Better;
	}
	// The timid run (a deer from a hunter; the cautious once badly hurt).
	if (WantsToFlee(*Target))
	{
		TickFlee(DeltaSeconds, Now, Target);
		return true;
	}
	if (bFleeing)
	{
		bFleeing = false;
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: stops running, turns on %s"), *GetScriptReference().ToString(), *Target->GetScriptReference().ToString());
	}
	TickCombatBarks(Now, Target);
	// Unarmed, or a frame of power armour near: goes to take it first (CECharacterSearch.cpp).
	if (TickCombatSearch(DeltaSeconds, Now, Target)) return true;
	// Creatures stalk unseen before they strike (CECharacterAmbush.cpp).
	if (TickLurk(DeltaSeconds, Now, Target)) return true;
	// Its guns, flamers and squad tactics; the rest of this is hand to hand.
	if (TickWeaponCombat(DeltaSeconds, Now, Target)) return true;
	// Creatures' graphs take attacks only in their combat stance, which weapEquip starts (a dog's, a radstag's: they
	// have no weapon to draw). While none of its attacks would play and that would, it's sent.
	if (Behavior && Now >= NextStanceAt)
	{
		NextStanceAt = Now + 0.5;
		bool bCanAttack = Behavior->WouldAnswer(TEXT("attackStart"));
		for (int32 i = 0; i < CombatSetup->Attacks.Num() && !bCanAttack; ++i) bCanAttack = Behavior->WouldAnswer(FName(*CombatSetup->Attacks[i].Event));
		if (!bCanAttack && Behavior->WouldAnswer(TEXT("weapEquip")))
		{
			if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: into its combat stance (weapEquip)"), *GetScriptReference().ToString());
			PlayGraphEvent(TEXT("weapEquip"));
			bCombatStance = true;
		}
	}

	// Close in, face them, attack.
	const FVector Me = GetActorLocation(), Them = Target->GetActorLocation();
	FVector To = Them - Me;
	To.Z = 0.0;
	const double Distance = To.Size();
	const double Reach = GetCapsuleComponent()->GetScaledCapsuleRadius() + Target->GetCapsuleComponent()->GetScaledCapsuleRadius() + 45.0;
	const float Facing = float(To.Rotation().Yaw);
	SetActorRotation(FRotator(0.0, FMath::FixedTurn(float(GetActorRotation().Yaw), Facing, 540.f * FMath::Min(DeltaSeconds, 0.05f)), 0.0));
	if (AttackLandsAt >= 0.0 && Now >= AttackLandsAt) LandAttack(); // the hit frame never came: lands on time
	if (AttackBusyUntil >= 0.0 && Now >= AttackBusyUntil)
	{
		// No attackStop came: over anyway.
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: swing over (no attackStop in 2 s)"), *GetScriptReference().ToString());
		AttackBusyUntil = -1.0;
	}
	const bool bSwinging = AttackLandsAt >= 0.0 || AttackBusyUntil >= 0.0;
	if (Log() && Now >= NextMeleeLogAt)
	{
		NextMeleeLogAt = Now + 2.0;
		int32 Answers = 0;
		for (const FActorAttack& A : CombatSetup->Attacks) Answers += Behavior && Behavior->WouldAnswer(FName(*A.Event)) ? 1 : 0;
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: melee on %s: %.0f cm (reach %.0f), facing off %.0f, swinging %d, next in %.1f s, graph answers %d of %d attacks%s, drawn %d, speed %.0f"),
			*GetScriptReference().ToString(), *Target->GetScriptReference().ToString(), Distance, Reach, FMath::Abs(FRotator::NormalizeAxis(Facing - float(GetActorRotation().Yaw))),
			bSwinging ? 1 : 0, NextAttackAt - Now, Answers, CombatSetup->Attacks.Num(), Behavior && Behavior->WouldAnswer(TEXT("attackStart")) ? TEXT(" (and attackStart)") : TEXT(""), IsWeaponDrawn() ? 1 : 0, GetVelocity().Size2D());
	}
	if (Distance > Reach * 0.9)
	{
		// Straight at them when there's nothing in the way, else over the navmesh.
		FVector Dir = To.GetSafeNormal();
		const bool bDirect = FMath::Abs(Them.Z - Me.Z) < 120.0 && CanSee(*Target);
		if (!bDirect)
		{
			if (Now >= ChaseRepathAt)
			{
				ChaseRepathAt = Now + 1.0;
				const FVector Feet = Them - FVector(0.0, 0.0, Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
				ChasePath.Reset();
				ChaseIndex = 0;
				PlanRoute(Feet, ChasePath);
			}
			const FVector MyFeet = Me - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
			while (ChasePath.IsValidIndex(ChaseIndex) && FVector::Dist2D(MyFeet, ChasePath[ChaseIndex]) < 45.0) ++ChaseIndex;
			if (ChasePath.IsValidIndex(ChaseIndex))
			{
				Dir = ChasePath[ChaseIndex] - MyFeet;
				Dir.Z = 0.0;
				Dir = Dir.GetSafeNormal();
			}
		}
		// (Not mid-swing: walking off cuts its follow-through.)
		if (!bSwinging) AddMovementInput(Dir, 1.f);
		return true;
	}
	if (Now >= NextAttackAt && !bSwinging && NpcBlockUntil < 0.0 && FMath::Abs(FRotator::NormalizeAxis(Facing - float(GetActorRotation().Yaw))) < 30.f)
	{
		// One of its attacks, by their chances: of those its graph can play now (the race lists every weapon's: a
		// ripper's, a club's, a sneak attack's; sent the wrong one, the graph plays part of a swing or none).
		const TArray<FActorAttack>& Attacks = CombatSetup->Attacks;
		TArray<int32> Playable;
		for (int32 i = 0; i < Attacks.Num(); ++i)
		{
			if (Behavior && Behavior->WouldAnswer(FName(*Attacks[i].Event))) Playable.Add(i);
		}
		// People swing as the player does (attackStart with the weapon out), whatever the graph's state says it takes.
		const FName Fallback = (Behavior && Behavior->WouldAnswer(TEXT("attackStart"))) || (IsTactician() && IsWeaponDrawn()) ? FName(TEXT("attackStart")) : NAME_None;
		// (None now, the last swing still leaving: next tick.)
		if (Playable.IsEmpty() && Fallback.IsNone() && Behavior) return true;
		int32 Pick = INDEX_NONE;
		float Total = 0.f;
		for (const int32 i : Playable) Total += FMath::Max(Attacks[i].Chance, 0.01f);
		float Roll = FMath::FRand() * Total;
		for (const int32 i : Playable)
		{
			Roll -= FMath::Max(Attacks[i].Chance, 0.01f);
			if (Roll <= 0.f) { Pick = i; break; }
		}
		if (Pick == INDEX_NONE && Playable.Num()) Pick = Playable.Last();
		PendingAttack = Pick;
		const FName Event = Attacks.IsValidIndex(Pick) ? FName(*Attacks[Pick].Event) : FName(TEXT("attackStart"));
		PlayGraphEvent(Event);
		AttackLandsAt = Now + 0.6;
		AttackBusyUntil = Now + 2.0;
		Target->NotifyIncomingMelee(this, AttackLandsAt);
		NextAttackAt = Now + FMath::FRandRange(1.4f, 2.4f) + (Attacks.IsValidIndex(Pick) ? Attacks[Pick].RecoveryTime * 0.5f : 0.f);
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: attacks %s (%s)"), *GetScriptReference().ToString(), *Target->GetScriptReference().ToString(), *Event.ToString());
		BarkAttack(Target);
	}
	return true;
}

void ACECharacter::LandAttack()
{
	AttackLandsAt = -1.0;
	ACECharacter* Target = CombatTarget.Get();
	if (!Target || !CombatSetup || bDead) return;
	const double Reach = GetCapsuleComponent()->GetScaledCapsuleRadius() + Target->GetCapsuleComponent()->GetScaledCapsuleRadius() + 80.0;
	const FVector To = Target->GetActorLocation() - GetActorLocation();
	const float Mult = CombatSetup->Attacks.IsValidIndex(PendingAttack) ? CombatSetup->Attacks[PendingAttack].DamageMult : 1.f;
	if (To.Size2D() > Reach || FMath::Abs(To.Z) > 150.0)
	{
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: misses (out of reach)"), *GetScriptReference().ToString());
		return;
	}
	// Its weapon if it holds one, else its unarmed attack (its race's claws or fists), scaled by the attack's multiplier.
	FCEHit Hit;
	Hit.bMelee = true;
	Hit.Scale = Mult;
	// A power attack (its attack data's flag 0x4): Mod Power Attack Damage perks.
	Hit.bPowerAttack = CombatSetup->Attacks.IsValidIndex(PendingAttack) && (CombatSetup->Attacks[PendingAttack].Flags & 0x4);
	if (const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this))
	{
		FItemRecordInfo Info;
		if (!GetEquippedWeapon().IsNull() && CEWorld::ReadItem(*Data, GetEquippedWeapon(), Info) && Info.TotalDamage() > 0)
		{
			CEWorld::ApplyWeaponMods(*Data, Info);
			Hit.Damage = CEWorld::WeaponDamageByType(Info);
			Hit.Weapon = GetEquippedWeapon();
		}
		else if (!CombatSetup->UnarmedWeapon.IsNull() && CEWorld::ReadItem(*Data, CombatSetup->UnarmedWeapon, Info) && Info.TotalDamage() > 0)
		{
			Hit.Damage = CEWorld::WeaponDamageByType(Info);
			Hit.Weapon = CombatSetup->UnarmedWeapon;
			Hit.bUnarmed = true;
		}
	}
	if (Hit.Damage.IsEmpty())
	{
		Hit.Damage.Emplace(FFormKey(), CombatSetup->UnarmedDamage);
		Hit.Weapon = CombatSetup->UnarmedWeapon;
		Hit.bUnarmed = true;
	}
	// The bite or blow shows on whoever it lands on (its weapon's or claws' impacts).
	{
		const FVector Mid = Target->GetActorLocation() + FVector(0.0, 0.0, Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 0.3);
		const FVector Toward = (GetActorLocation() - Mid).GetSafeNormal(UE_SMALL_NUMBER, Target->GetActorForwardVector());
		const FVector At = Mid + Toward * Target->GetCapsuleComponent()->GetScaledCapsuleRadius() * 0.7;
		ShotImpactOn(Target, At, Toward, Hit.Weapon);
		Hit.bHasLine = true;
		Hit.LineFrom = At + Toward * 60.0;
		Hit.LineTo = At - Toward * 30.0;
	}
	Target->TakeHit(Hit, this);
}

bool ACECharacter::IsGodMode() { return CVarGodMode.GetValueOnGameThread(); }

void ACECharacter::ApplyDamage(float Amount, ACECharacter* Source, const FFormKey& Weapon, bool bOverTime)
{
	if (!HasAuthority() || bDead || Amount <= 0.f) return;
	if (!CombatSetup) LoadCombat();
	if (!IsNpc() && CVarGodMode.GetValueOnGameThread()) return;
	if (GetWorld()->GetTimeSeconds() < ReviveGraceUntil) return; // just up again
	LastDamagedTime = GetWorld()->GetTimeSeconds();
	// Hurt while stalking: it strikes. Players' hits do less with more players about (party scaling).
	if (bLurking && Source && Source != this) Spring(TEXT("hurt"));
	if (IsNpc() && Source && !Source->IsNpc()) Amount *= PartyDamageScale();
	// Blocking (the right button with a melee weapon or fists): blows from in front, within arm's reach, land weaker.
	if (bAiming && !bAimIsSights && Source && Source != this && !BlockingOverhaulActive())
	{
		const FVector To = Source->GetActorLocation() - GetActorLocation();
		if (To.Size2D() < 300.0 && FVector::DotProduct(To.GetSafeNormal2D(), GetActorForwardVector().GetSafeNormal2D()) > 0.3)
		{
			Amount *= CVarBlockDamage.GetValueOnGameThread();
			if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat: %s blocks, %.1f damage gets through"), *GetScriptReference().ToString(), Amount);
		}
	}
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	// Essential actors are knocked down, never killed: they keep 1.
	bool bEssential = false;
	if (IsNpc() && Scripts)
	{
		FRecordData R;
		const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
		FString Error;
		uint32 Flags = 0;
		bEssential = Data && Data->GetDatabase().Read(CEWorld::ResolveNpc(*Data, GetActorBase(), 0x2, GetTypeHash(GetActorReference()), GetListLevel()), R, Error)
			&& R.Read(CEData::MakeTag("ACBS"), 0, Flags) && (Flags & 0x2);
	}
	// Scripts' SetEssential (on the reference or its actor base) counts too: Violate makes the player essential.
	if (!bEssential && Scripts) bEssential = Scripts->IsScriptEssential(GetScriptReference(), GetActorBase());
	// Protected ones only a player can kill: anything else knocks them down.
	if (!bEssential && Scripts && !(Source && !Source->IsNpc())) bEssential = Scripts->IsScriptProtected(GetScriptReference(), GetActorBase());
	Health = FMath::Max(bEssential ? 1.f : 0.f, Health - Amount);
	if (Scripts)
	{
		Scripts->SetActorCurrentValue(GetScriptReference(), HealthValue(), Health);
		Scripts->NotifyHit(GetScriptReference(), Source ? Source->GetScriptReference() : FFormKey(), Weapon);
	}
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: hit for %.1f by %s, health %.1f/%.1f"), *GetScriptReference().ToString(), Amount,
		Source ? *Source->GetScriptReference().ToString() : TEXT("nothing"), Health, HealthMax);
	// A hard hit (a share of their health) now and then draws a cry.
	if (IsNpc() && Health > 0.f && Scripts && Amount >= Scripts->GetGameSettingFloat(TEXT("fCombatSpeakHitThreshold"), 0.2f) * FMath::Max(HealthMax, 1.f))
	{
		Bark(TEXT("HIT_"), Source, Scripts->GetGameSettingFloat(TEXT("fCombatSpeakHitChance"), 0.3f), 1.f);
	}
	// A friend's or ally's stray shot (within what the game forgives): it hurts, nothing more.
	const bool bForgiven = Source && Source != this && IsNpc() && ForgivesHit(*Source, !bOverTime);
	if (bForgiven)
	{
		if (Health <= 0.f) Kill(Source);
		else if (bEssential && Health <= 1.f) { if (!bBleedingOut) EnterBleedout(Source); }
		return;
	}
	// Unprovoked (a player striking an NPC that wasn't against them): assault; killing it, murder (Kill).
	const bool bAssault = Source && Source != this && !Source->IsNpc() && IsNpc() && !WrongedBy.Contains(Source) && !IsHostileTo(*Source);
	if (bAssault)
	{
		WrongedBy.Add(Source);
		if (Health > 0.f) Source->CommitCrime(ECrimeType::Assault, FFormKey(), this, 0);
	}
	if (Source && Source != this)
	{
		if (!Attackers.Contains(Source) && Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: hurt by %s (%.1f, %s%s), against it now"), *GetScriptReference().ToString(),
			*Source->GetScriptReference().ToString(), Amount, Weapon.IsNull() ? TEXT("no weapon") : *Weapon.ToString(), bOverTime ? TEXT(", over time") : TEXT(""));
		if (!Attackers.Contains(Source)) Attackers.Add(Source);
		if (IsNpc() && !CombatTarget.IsValid()) SetCombatTarget(Source);
	}
	if (Health <= 0.f) Kill(Source);
	else if (bEssential && Health <= 1.f) { if (!bBleedingOut) EnterBleedout(Source); }
}

ACECharacter* ACECharacter::BodyAlongLine(UWorld* World, const AActor* Ignore, const FVector& Start, const FVector& Dir, double MaxDistance, FHitResult& Out)
{
	if (!World) return nullptr;
	const FVector End = Start + Dir * MaxDistance;
	ACECharacter* Best = nullptr;
	double BestAlong = MaxDistance;
	for (TActorIterator<ACECharacter> It(World); It; ++It)
	{
		ACECharacter* C = *It;
		USkeletalMeshComponent* Body = C ? C->GetMesh() : nullptr;
		if (!C || C == Ignore || C->bDead || !Body || !Body->IsVisible() || Body->GetNumBones() == 0) continue;
		const FBox Box = Body->Bounds.GetBox();
		FVector Entry, Normal;
		float Time = 0.f;
		if (!FMath::LineExtentBoxIntersection(Box, Start, End, FVector::ZeroVector, Entry, Normal, Time)) continue;
		// A bone's width: about a third of the body's thinnest side.
		const FVector Extent = Box.GetExtent();
		const double Width = FMath::Clamp(FMath::Min3(Extent.X, Extent.Y, Extent.Z) * 0.45, 6.0, 35.0);
		for (int32 b = 0; b < Body->GetNumBones(); ++b)
		{
			const FVector Bone = Body->GetBoneLocation(Body->GetBoneName(b));
			const double Along = FVector::DotProduct(Bone - Start, Dir);
			if (Along <= 0.0 || Along >= BestAlong) continue;
			const FVector Nearest = Start + Dir * Along;
			if (FVector::DistSquared(Nearest, Bone) > Width * Width) continue;
			Best = C;
			BestAlong = Along;
			Out = FHitResult(C, Body, Nearest, -Dir);
			Out.ImpactPoint = Out.Location = Nearest;
			Out.ImpactNormal = Out.Normal = -Dir;
			Out.Distance = float(Along);
			Out.bBlockingHit = true;
			Out.TraceStart = Start;
			Out.TraceEnd = End;
		}
	}
	return Best;
}

void ACECharacter::ReactToHit(const FCEHit& Hit, ACECharacter* Source, const FBodyPartInfo* Part, float Share)
{
	if (!HasAuthority() || bDead || Hit.bOverTime || IsKnockedDown() || bRagdoll || bBleedingOut || NafPart.bActive) return;
	// Which way the blow went: along the shot, else from whoever struck.
	FVector Dir = Hit.bHasLine ? (Hit.LineTo - Hit.LineFrom) : Source ? GetActorLocation() - Source->GetActorLocation() : -GetActorForwardVector();
	Dir = Dir.GetSafeNormal(UE_SMALL_NUMBER, -GetActorForwardVector());
	// How hard: the share of its health it took, more for blows (and power attacks) than for rounds.
	const float Strength = FMath::Clamp(Share * 2.5f + (Hit.bMelee ? 0.15f : 0.f) + (Hit.bPowerAttack ? 0.35f : 0.f) + (Hit.bExplosion ? 0.3f : 0.f), 0.1f, 1.f);
	// The part struck flinches (its body part's bone; else the upper body).
	FName Bone = Part && !Part->Node.IsEmpty() ? FName(*Part->Node) : NAME_None;
	if (Bone.IsNone() && GetMesh())
	{
		for (const TCHAR* Try : { TEXT("SPINE2"), TEXT("Spine2"), TEXT("SPINE1"), TEXT("Spine"), TEXT("Pelvis") })
		{
			if (GetMesh()->GetBoneIndex(Try) != INDEX_NONE) { Bone = Try; break; }
		}
	}
	if (!Bone.IsNone()) MulticastHitFlinch(Bone, Dir, Strength);
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now < NextHitReactionAt || FurnitureState != EFurnitureState::None || !Behavior.IsValid()) return;
	// A player only flinches: knocked about by a power attack or a blast, not by every bite.
	if (!IsNpc() && !(Hit.bPowerAttack || Hit.bExplosion)) return;
	// Mid-swing it carries on (a blow isn't cut short by every scratch); a hard hit still staggers it.
	const bool bAttacking = AttackLandsAt >= 0.0 || AttackBusyUntil >= 0.0;
	if (bAttacking && Strength < 0.5f) return;
	NextHitReactionAt = Now + 1.0;
	static const FName HitReaction(TEXT("hitReactionStart"));
	if (Strength < 0.35f && Behavior->WouldAnswer(HitReaction))
	{
		PlayGraphEvent(HitReaction);
		++HitReactionCount;
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: hit reaction (%.2f)"), *GetScriptReference().ToString(), Strength);
		return;
	}
	const int32 Before = HitReactionCount;
	Stagger(GetActorLocation() - Dir * 100.0, Strength);
	if (Log() && HitReactionCount == Before) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: no hit reaction or stagger in its graph here (%.2f)"), *GetScriptReference().ToString(), Strength);
}

void ACECharacter::MulticastHitFlinch_Implementation(FName Bone, FVector_NetQuantizeNormal Direction, float Strength)
{
	if (bDead || GetNetMode() == NM_DedicatedServer) return;
	if (HitFlinches.Num() >= 4) HitFlinches.RemoveAt(0);
	HitFlinches.Add({ Bone, FVector(Direction), FMath::Clamp(Strength, 0.f, 1.f), GetWorld()->GetTimeSeconds() });
	++HitFlinchCount;
}

void ACECharacter::TickHitFlinches()
{
	UCEAnimInstance* Anim = GetMesh() ? Cast<UCEAnimInstance>(GetMesh()->GetAnimInstance()) : nullptr;
	if (HitFlinches.IsEmpty() || bRagdoll || bDead || !Anim)
	{
		if (bFlinchShown && Anim) Anim->SetFlinchRotations(nullptr);
		bFlinchShown = false;
		HitFlinches.Reset();
		return;
	}
	// Each: in fast (60 ms), then easing back over about 0.4 s. The bone bends about an axis across the blow, up to
	// 25 degrees; its parent half as much.
	const double Now = GetWorld()->GetTimeSeconds();
	constexpr double Rise = 0.06, Length = 0.45;
	TMap<FName, FQuat> Turns;
	USkeletalMeshComponent* Body = GetMesh();
	for (int32 i = HitFlinches.Num() - 1; i >= 0; --i)
	{
		const FHitFlinch& F = HitFlinches[i];
		const double T = Now - F.Start;
		if (T > Length) { HitFlinches.RemoveAt(i); continue; }
		const double Envelope = T < Rise ? T / Rise : FMath::Exp(-(T - Rise) * 9.0);
		const FVector Axis = FVector::CrossProduct(FVector::UpVector, F.Direction).GetSafeNormal();
		if (Axis.IsNearlyZero()) continue;
		auto Bend = [&](FName Bone, double Degrees)
		{
			const int32 Index = Body->GetBoneIndex(Bone);
			if (Index == INDEX_NONE) return;
			// Into the space the bone's local rotation is in (its parent's).
			const FName Parent = Body->GetParentBone(Bone);
			const FQuat ParentWorld = Parent.IsNone() ? Body->GetComponentQuat() : Body->GetBoneQuaternion(Parent);
			const FVector LocalAxis = ParentWorld.Inverse().RotateVector(Axis);
			FQuat& Q = Turns.FindOrAdd(Bone, FQuat::Identity);
			Q = FQuat(LocalAxis, FMath::DegreesToRadians(Degrees * Envelope * F.Strength)) * Q;
		};
		Bend(F.Bone, 25.0);
		const FName Up = Body->GetParentBone(F.Bone);
		if (!Up.IsNone()) Bend(Up, 12.0);
	}
	if (HitFlinches.IsEmpty())
	{
		Anim->SetFlinchRotations(nullptr);
		bFlinchShown = false;
		return;
	}
	TArray<TPair<FName, FQuat>> List;
	for (const TPair<FName, FQuat>& T : Turns) List.Emplace(T.Key, T.Value);
	Anim->SetFlinchRotations(MakeShared<const TArray<TPair<FName, FQuat>>>(MoveTemp(List)));
	bFlinchShown = true;
}

void ACECharacter::SetOnFire(float Seconds, float Dps, ACECharacter* Source)
{
	if (!HasAuthority() || bDead || Seconds <= 0.f) return;
	if (GetCharacterMovement() && GetCharacterMovement()->IsSwimming()) return;
	const double Now = GetWorld()->GetTimeSeconds();
	BurnUntil = FMath::Max(BurnUntil, Now + Seconds);
	BurnDps = FMath::Max(bOnFire ? BurnDps : 0.f, Dps);
	if (Source) BurnSource = Source;
	if (bOnFire) return;
	bOnFire = true;
	NextBurnTick = Now + 0.5;
	OnRep_OnFire();
	if (CVarCombatLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: set alight (%.0f s, %.0f a second)"), *GetScriptReference().ToString(), Seconds, Dps);
}

void ACECharacter::ShowOnFire(float Seconds)
{
	if (!HasAuthority()) return;
	const double Now = GetWorld()->GetTimeSeconds();
	if (Seconds < 0.f) { if (BurnDps <= 0.f) BurnUntil = Now; return; }
	if (bDead) return;
	BurnUntil = FMath::Max(BurnUntil, Seconds == 0.f ? Now + 1e9 : Now + Seconds);
	if (bOnFire) return;
	BurnDps = 0.f;
	bOnFire = true;
	NextBurnTick = Now + 0.5;
	OnRep_OnFire();
}

void ACECharacter::Heal(float Amount)
{
	if (!HasAuthority() || bDead || Amount <= 0.f) return;
	Health = FMath::Min(GetHealthCeiling(), Health + Amount); // not past what radiation leaves
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->SetActorCurrentValue(GetScriptReference(), HealthValue(), Health);
}

void ACECharacter::TickBurning(double Now)
{
	const bool bWet = GetCharacterMovement() && GetCharacterMovement()->IsSwimming();
	if (bDead || bWet || Now >= BurnUntil)
	{
		bOnFire = false;
		OnRep_OnFire();
		return;
	}
	if (Now < NextBurnTick) return;
	NextBurnTick = Now + 0.5;
	if (BurnDps > 0.f)
	{
		// Fire damage (resisted by fire resistance), half a second's worth.
		FCEHit Burn;
		Burn.Damage.Emplace(FFormKey(FName(TEXT("Fallout4.esm")), 0x060A82), FMath::Max(1.f, BurnDps * 0.5f));
		Burn.bOverTime = true;
		TakeHit(Burn, BurnSource.Get());
	}
	// Burning things set what they brush against alight (dry brush, an oil pool).
	if (UCEFireSystem* Fire = UCEFireSystem::Get(this)) Fire->IgniteNear(GetActorLocation(), 60.f, BurnSource.Get());
}

void ACECharacter::OnRep_OnFire()
{
	if (UCEFireSystem* Fire = UCEFireSystem::Get(this)) Fire->ShowBurning(this, bOnFire);
}

void ACECharacter::Kill(ACECharacter* Killer)
{
	if (!HasAuthority() || bDead) return;
	Health = 0.f;
	bDead = true;
	bBleedingOut = false;
	Bark(TEXT("DETH"), Killer);
	AttackLandsAt = -1.0;
	AttackBusyUntil = -1.0;
	// A swing asked for as they fell isn't kept for when they're up again.
	Melee.bQueued = Melee.bPowerQueued = false;
	bAttackHeld = false;
	SetCombatTarget(nullptr);
	if (IsUsingFurniture()) LeaveFurniture();
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		Scripts->SetActorCurrentValue(GetScriptReference(), HealthValue(), 0.f);
		if (IsNpc()) Scripts->SetActorDead(GetScriptReference(), true, Killer ? Killer->GetScriptReference() : FFormKey());
	}
	const FVector At = GetActorLocation() / CEWorld::UnitsToCm;
	UE_LOG(LogCEWorld, Log, TEXT("Combat %s (%s): killed by %s at game %.0f %.0f %.0f"), *GetScriptReference().ToString(), CombatSetup ? *CombatSetup->EditorId : TEXT(""),
		Killer ? *Killer->GetScriptReference().ToString() : TEXT("nothing"), At.X, -At.Y, At.Z);
	if (Killer && !Killer->IsNpc() && WrongedBy.Contains(Killer)) Killer->CommitCrime(ECrimeType::Murder, FFormKey(), this, 0);
	// Experience for the player who killed it.
	if (Killer && Killer != this && !Killer->IsNpc() && IsNpc()) Killer->AwardXP(KillExperience(Killer->GetProgression().Level), this);
	if (!IsNpc())
	{
		ReviveAt = GetWorld()->GetTimeSeconds() + CVarRespawn.GetValueOnGameThread();
		UpdatePlayerCombatState(); // dead: out of it
		if (ACEPlayerController* PC = Cast<ACEPlayerController>(Controller)) PC->ClientNotification(TEXT("You died."));
	}
	ApplyDeathState();
}

void ACECharacter::EnterBleedout(ACECharacter* Source)
{
	if (!HasAuthority() || bDead || bBleedingOut) return;
	bBleedingOut = true;
	BleedoutRecoverAt = GetWorld()->GetTimeSeconds() + 12.0;
	AttackLandsAt = -1.0;
	AttackBusyUntil = -1.0;
	Melee.bQueued = Melee.bPowerQueued = false;
	SetCombatTarget(nullptr);
	GetCharacterMovement()->StopMovementImmediately();
	PlayAction(TEXT("ActionBleedoutStart"));
	UE_LOG(LogCEWorld, Log, TEXT("Combat %s: bleeding out (hit by %s)%s"), *GetScriptReference().ToString(),
		Source ? *Source->GetScriptReference().ToString() : TEXT("nothing"), bNoBleedoutRecovery ? TEXT(", won't recover") : TEXT(""));
	// Those fighting it leave it be.
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It) if (It->GetCombatTarget() == this) It->SetCombatTarget(nullptr);
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->NotifyEnterBleedout(GetScriptReference());
}

void ACECharacter::EndBleedout()
{
	if (!HasAuthority() || !bBleedingOut) return;
	bBleedingOut = false;
	BleedoutRecoverAt = -1.0;
	if (!bDead)
	{
		Health = FMath::Max(Health, HealthMax * 0.3f);
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->SetActorCurrentValue(GetScriptReference(), HealthValue(), Health);
		PlayAction(TEXT("ActionBleedoutStop"));
	}
	UE_LOG(LogCEWorld, Log, TEXT("Combat %s: gets up from bleeding out"), *GetScriptReference().ToString());
}

void ACECharacter::Revive()
{
	if (!HasAuthority() || !bDead) return;
	bDead = false;
	ReviveAt = -1.0;
	if (!IsNpc())
	{
		ReviveGraceUntil = GetWorld()->GetTimeSeconds() + CVarReviveGrace.GetValueOnGameThread();
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It) if (It->GetCombatTarget() == this) It->SetCombatTarget(nullptr);
		UpdatePlayerCombatState();
	}
	Health = HealthMax;
	Attackers.Reset();
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		Scripts->SetActorCurrentValue(GetScriptReference(), HealthValue(), Health);
		if (IsNpc()) Scripts->SetActorDead(GetScriptReference(), false);
		// A player up again (the game would load a save) doesn't carry the poison or bleeding they died of.
		else if (const int32 Ended = Scripts->DispelHarmfulEffects(GetScriptReference()))
		{
			UE_LOG(LogCEWorld, Log, TEXT("Combat %s: up again, %d harmful effects ended"), *GetScriptReference().ToString(), Ended);
		}
	}
	ApplyDeathState();
}

void ACECharacter::OnRep_Dead()
{
	ApplyDeathState();
}

void ACECharacter::ApplyDeathState()
{
	if (bDeathShown == bDead) return;
	bDeathShown = bDead;
	UCapsuleComponent* Capsule = GetCapsuleComponent();
	if (bDead)
	{
		bKnockedDown = bGettingUp = false; // limp for good
		if (HasAuthority()) bKnockedState = false;
		// A corpse: still, nothing walks into it or shoots it, the body plays its death.
		GetCharacterMovement()->StopMovementImmediately();
		GetCharacterMovement()->DisableMovement();
		Capsule->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		Capsule->SetCollisionObjectType(ECC_PhysicsBody);
		EndIdle(false);
		if (!bRagdoll) MeshStanding = GetMesh()->GetRelativeTransform(); // (already limp: kept from before it fell)
		DeathHeight = GetMesh()->Bounds.BoxExtent.Z * 2.f;
		if (!StartRagdoll())
		{
			PendingGraphEvents.Add(TEXT("DeathAnimation"));
			DeathFall = 0.f;
		}
		if (Log())
		{
			FTimerHandle Handle;
			GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this]
			{
				UE_LOG(LogCEWorld, Log, TEXT("Combat %s: dead, fall %.2f, standing %s, mesh now %s, actor %s"), *GetScriptReference().ToString(), DeathFall,
					*MeshStanding.GetRotation().Rotator().ToString(), *GetMesh()->GetRelativeRotation().ToString(), *GetActorRotation().ToString());
			}), 1.5f, false);
		}
	}
	else
	{
		if (DeathFall >= 0.f) GetMesh()->SetRelativeTransform(MeshStanding);
		DeathFall = -1.f;
		Capsule->SetCollisionObjectType(ECC_Pawn);
		Capsule->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block);
		BuildBehavior(); // up again: the graph starts over
		// Up from where the body lies, through the graph's get-up (not a snap back to where it stood).
		if (!GetUpFromRagdoll()) StopRagdoll();
		GetCharacterMovement()->SetMovementMode(MOVE_Walking);
	}
}

void ACECharacter::AttackPressed()
{
	// In a conversation the button clicks through what's being said, as the game's does.
	if (bInConversation)
	{
		ServerSkipLine();
		return;
	}
	// Someone near talking (a scene the player is watching, as the prologue's) with nothing in hand to fight with:
	// the click speeds through what they're saying.
	if ((!bWeaponDrawn || ScriptBlocks(FCEInputDisabled::Fighting)) && CVarSkipLineRange.GetValueOnGameThread() > 0.f)
	{
		const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
		if (State && State->IsLineBeingSaidNear(GetActorLocation(), CVarSkipLineRange.GetValueOnGameThread()))
		{
			ServerSkipLine();
			return;
		}
	}
	bAttackHeld = true;
	NextLocalAttack = 0.0;
	AttackPressedAt = GetWorld()->GetTimeSeconds();
	bPressSwung = false;
}

namespace
{
	/** Melee in hand (a blade, a club, fists): held, the button power attacks; else it swings on release. */
	bool HoldsMelee(const ACECharacter& Body, const TSharedPtr<const FCEGameData>& Data)
	{
		if (!Body.IsWeaponDrawn()) return false;
		if (Body.GetEquippedWeapon().IsNull()) return true;
		FItemRecordInfo Info;
		return Data && CEWorld::ReadItem(*Data, Body.GetEquippedWeapon(), Info) && Info.Animation != EWeaponAnimation::Gun
			&& Info.Animation != EWeaponAnimation::Bow && Info.Animation != EWeaponAnimation::Grenade && Info.Animation != EWeaponAnimation::Mine;
	}
	constexpr double PowerAttackHold = 0.4;
}

void ACECharacter::AttackReleased()
{
	// A melee press let go before it became a power attack: a normal swing.
	if (bAttackHeld && !bPressSwung && !bDead && !ScriptBlocks(FCEInputDisabled::Fighting) && HoldsMelee(*this, CombatGameDataOf(*this))) ServerAttack();
	bAttackHeld = false;
}

void ACECharacter::ReleaseCombatInput()
{
	bAttackHeld = false;
	bPressSwung = true; // (a release still to come doesn't swing)
	if (IsLocallyControlled()) ServerSetAiming(false);
}

void ACECharacter::ServerPowerAttack_Implementation()
{
	bPowerAttackNext = true;
	ServerAttack_Implementation();
	bPowerAttackNext = false;
}

void ACECharacter::ServerSkipLine_Implementation()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	if (bInConversation)
	{
		Scripts->SkipConversationLine();
		return;
	}
	// Lines said near this player (as the host hears them).
	TArray<FFormKey> Near;
	const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
	if (State && State->IsLineBeingSaidNear(GetActorLocation(), CVarSkipLineRange.GetValueOnGameThread(), &Near))
	{
		Scripts->SkipLines([&Near](const FFormKey& Speaker) { return Near.Contains(Speaker); });
	}
}

void ACECharacter::TickAttackInput(double Now)
{
	if (!bAttackHeld || bDead || bBleedingOut || Now < NextLocalAttack) return;
	if (ScriptBlocks(FCEInputDisabled::Fighting)) return;
	// Melee: held long enough, a power attack (as the game's: hold to power attack); let go sooner, a swing (AttackReleased).
	if (HoldsMelee(*this, CombatGameDataOf(*this)))
	{
		if (!bPressSwung && Now - AttackPressedAt >= PowerAttackHold)
		{
			bPressSwung = true;
			ServerPowerAttack();
		}
		return;
	}
	// Semi-automatic: once per press; automatic: as fast as the server lets it.
	bool bAutomatic = false;
	if (const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this); Data && !GetEquippedWeapon().IsNull())
	{
		FItemRecordInfo Info;
		bAutomatic = CEWorld::ReadItem(*Data, GetEquippedWeapon(), Info) && Info.IsAutomatic();
	}
	ServerAttack();
	if (bAutomatic) NextLocalAttack = Now + 0.1;
	else bAttackHeld = false;
}

void ACECharacter::ServerAttack_Implementation()
{
	const double Now = GetWorld()->GetTimeSeconds();
	if (bDead || bBleedingOut || Now < NextServerAttack || IsUsingFurniture()) return;
	if (!CombatSetup) LoadCombat();
	// Weapon away: the first press draws it.
	if (!bWeaponDrawn)
	{
		SetWeaponDrawn(true);
		NextServerAttack = Now + 0.5;
		return;
	}
	const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
	FItemRecordInfo Weapon;
	const bool bWeapon = Data && !GetEquippedWeapon().IsNull() && CEWorld::ReadItem(*Data, GetEquippedWeapon(), Weapon);
	if (bWeapon) ApplyEquippedWeaponMods(*Data, Weapon);
	const bool bGun = bWeapon && Weapon.Animation == EWeaponAnimation::Gun;
	ACEPlayerController* PC = Cast<ACEPlayerController>(Controller);
	// Reloading: a gun that loads a round at a time (Bullet Counted Reload) with one in stops to fire; others wait.
	if (bGun && bReloading)
	{
		if (!bBulletCountedReload || GetLoadedRounds() <= 0) return;
		EndReload(true, TEXT("fired"));
	}
	MakeNoise(bGun ? 1.f : 0.25f); // heard by those near (a sneaker gives themself away)
	if (bGun && !Weapon.Ammo.IsNull())
	{
		const int32 Carried = CEWorld::InventoryCount(GetInventory(), Weapon.Ammo);
		if (Carried <= 0)
		{
			if (PC) PC->ClientNotification(TEXT("Out of ammo."));
			if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: %s is out of %s"), *Weapon.EditorId, *Weapon.Ammo.ToString());
			if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Weapon.AttackFailSound.IsNull()) State->PlaySoundForAll(Weapon.AttackFailSound, nullptr, this);
			NextServerAttack = Now + 0.5;
			return;
		}
		// The magazine: a gun first drawn comes loaded from what's carried; empty, the press reloads instead.
		const int32 Capacity = FMath::Max(1, Weapon.Capacity);
		if (LoadedWeapon.ToKey() != GetEquippedWeapon())
		{
			LoadedWeapon = EquippedWeapon;
			LoadedRounds = FMath::Min(Capacity, Carried);
		}
		LoadedRounds = FMath::Min(LoadedRounds, Carried);
		if (LoadedRounds <= 0)
		{
			StartReload();
			return;
		}
		if (!IsGodMode()) // tgm: the magazine never runs down
		{
			--LoadedRounds;
			RemoveItem(Weapon.Ammo, 1);
		}
	}
	if (bWeapon && Weapon.Animation == EWeaponAnimation::Grenade)
	{
		// A grenade or molotov: thrown where they look, one from those carried.
		CEWorld::FCEWeaponUse Use;
		if (!CEWorld::DescribeWeaponUse(*Data, GetEquippedWeapon(), Use, GetAttachedWeaponMods()) || Use.Explosion.IsNull()) return;
		if (CEWorld::InventoryCount(GetInventory(), GetEquippedWeapon()) <= 0) return;
		NextServerAttack = Now + 1.0;
		FVector Eyes = GetActorLocation();
		FRotator View = GetActorRotation();
		if (PC) PC->GetPlayerViewPoint(Eyes, View);
		// Lobbed a little above where they look.
		const FVector Launch = (View + FRotator(12.0, 0.0, 0.0)).Vector() * FMath::Clamp(Use.Speed, 900.0, 2000.0);
		const double G = FMath::Max(Use.Gravity, 300.0);
		const FFormKey Thrown = GetEquippedWeapon();
		if (!IsGodMode()) RemoveItem(Thrown, 1);
		FCombatTactics::FFlight& F = Tactics.Flights.AddDefaulted_GetRef();
		F.At = Eyes + View.Vector() * 50.0;
		F.Velocity = Launch;
		F.Gravity = G;
		F.Until = Now + 6.0;
		F.Damage = Use.Damage;
		F.Typed = CEWorld::WeaponDamageByType(Use.Info);
		F.Weapon = Thrown;
		F.Explosion = Use.Explosion;
		F.FuseAt = Use.Fuse > 0.0 ? Now + Use.Fuse : 0.0;
		PlayGraphEvent(TEXT("throwStart"));
		if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Weapon.AttackSound.IsNull()) State->PlaySoundForAll(Weapon.AttackSound, nullptr, this);
		MulticastProjectile(F.At, Launch, float(G), Use.ProjectileModel.IsEmpty() ? Weapon.Model : Use.ProjectileModel, 6.f);
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: throws %s"), *Weapon.EditorId);
		return;
	}
	if (!bGun)
	{
		// A swing, as soon as the graph takes one (TickMeleeSwing): at once from standing, after this one if swinging.
		if (!Melee.bQueued) Melee.QueuedAt = Now;
		Melee.bQueued = true;
		Melee.bPowerQueued |= bPowerAttackNext;
		if (Log() && Melee.bSwinging) UE_LOG(LogCEWorld, Log, TEXT("Combat player: swing queued"));
		return;
	}
	// Fire rate: the weapon's speed (automatic ones fast).
	const float Speed = bWeapon ? FMath::Max(Weapon.Speed, 0.2f) : 1.f;
	NextServerAttack = Now + (bWeapon ? CEWorld::PlayerShotInterval(Weapon) : 0.25 / Speed);
	const FName AttackEvent(TEXT("attackStart"));
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: attack event %s"), *AttackEvent.ToString());
	PlayGraphEvent(AttackEvent);
	CEWorld::FCEWeaponUse Use;
	const bool bUse = Data && bWeapon && CEWorld::DescribeWeaponUse(*Data, GetEquippedWeapon(), Use, GetAttachedWeaponMods());
	if (bUse && Use.bFlame)
	{
		// A flame doing no damage and setting nothing off is a dummy round (PreWar Binoculars' battery, a flame
		// projectile of no range: firing only toggles its zoom and night vision through its script). Nothing comes
		// out; flamers do damage.
		if (Use.Damage > 0.f || !Use.Explosion.IsNull()) PlayerFlame(Use, Now);
		else if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: %s fires a round of no damage: nothing comes out"), *Weapon.EditorId);
		return;
	}
	// The shot as everyone hears it.
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Weapon.AttackSound.IsNull()) State->PlaySoundForAll(Weapon.AttackSound, nullptr, this);
	if (bUse && Use.bFlies && !Use.Explosion.IsNull())
	{
		// A missile, a mini nuke: flies where they look and goes off where it lands.
		FVector Eyes = GetActorLocation();
		FRotator View = GetActorRotation();
		if (PC) PC->GetPlayerViewPoint(Eyes, View);
		FCombatTactics::FFlight& F = Tactics.Flights.AddDefaulted_GetRef();
		F.At = Eyes + View.Vector() * 80.0;
		F.Velocity = View.Vector() * Use.Speed;
		F.Gravity = Use.Gravity;
		F.Until = Now + FMath::Max(1.0, Use.Range / Use.Speed);
		F.Damage = Use.Damage;
		F.Typed = CEWorld::WeaponDamageByType(Use.Info);
		F.Weapon = Use.Weapon;
		F.Explosion = Use.Explosion;
		F.FuseAt = Use.Fuse > 0.0 ? Now + Use.Fuse : 0.0;
		MulticastProjectile(F.At, F.Velocity, float(F.Gravity), Use.ProjectileModel, float(F.Until - Now));
		if (Log())
		{
			FString Mods;
			for (const FFormKey& M : GetAttachedWeaponMods()) Mods += M.ToString() + TEXT(" ");
			UE_LOG(LogCEWorld, Log, TEXT("Combat player: launches %s (explosion %s, projectile %s, mods %s)"), *Weapon.EditorId, *Use.Explosion.ToString(), *Use.Info.Projectile.ToString(), *Mods);
		}
		return;
	}
	LandPlayerAttack(true, Weapon, bWeapon);
}

void ACECharacter::PlayerFlame(const CEWorld::FCEWeaponUse& Use, double Now)
{
	ACEPlayerController* PC = Cast<ACEPlayerController>(Controller);
	FVector Eyes = GetActorLocation();
	FRotator View = GetActorRotation();
	if (PC) PC->GetPlayerViewPoint(Eyes, View);
	const FVector Dir = View.Vector();
	const FVector Right = FRotationMatrix(View).GetUnitAxis(EAxis::Y);
	const FVector Muzzle = Eyes + Dir * 60.0 + Right * 12.0 - FVector(0.0, 0.0, 15.0);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPlayerFlame), false, this);
	FVector End = Eyes + Dir * FMath::Max(Use.Range, 400.0);
	FHitResult Wall;
	if (GetWorld()->LineTraceSingleByChannel(Wall, Eyes, End, ECC_WorldStatic, Params)) End = Wall.ImpactPoint;
	TArray<FHitResult> InStream;
	GetWorld()->SweepMultiByObjectType(InStream, Eyes, End, FQuat::Identity, FCollisionObjectQueryParams(ECC_Pawn), FCollisionShape::MakeSphere(45.f), Params);
	// A second's worth of damage over its moments of fire, to all in the stream; each may catch alight.
	const float Damage = FMath::Max(1.f, Use.Damage * float(Use.ShotInterval) * 4.f);
	FCEHit FlameHit;
	FlameHit.Damage = CEWorld::WeaponDamageByType(Use.Info);
	FlameHit.Weapon = Use.Weapon;
	FlameHit.Scale = float(Use.ShotInterval) * 4.f;
	TSet<ACECharacter*> Burned;
	for (const FHitResult& H : InStream)
	{
		ACECharacter* C = Cast<ACECharacter>(H.GetActor());
		if (!C || C == this || C->bDead || Burned.Contains(C)) continue;
		Burned.Add(C);
		C->TakeHit(FlameHit, this);
		if (FMath::FRand() < 0.08f) C->SetOnFire(5.f, FMath::Max(3.f, Use.Damage * 0.5f), this);
	}
	if (Wall.bBlockingHit && Burned.IsEmpty())
	{
		if (UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this)) Breaking->DamageAt(Wall, Damage, this);
	}
	if (UCEFireSystem* Fire = UCEFireSystem::Get(this))
	{
		Fire->IgniteNear(End, 120.f, this);
		if (Wall.bBlockingHit && Wall.ImpactNormal.Z > 0.6 && FMath::FRand() < 0.04f) Fire->StartFire(Wall.ImpactPoint, 90.f, 4.f, 6.f, this, 3);
	}
	NextServerAttack = Now + Use.ShotInterval;
	if (Now - Tactics.LastFlameFx > 0.12)
	{
		Tactics.LastFlameFx = Now;
		MulticastFlame(Muzzle, (End - Muzzle).GetSafeNormal());
	}
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && Now - Tactics.LastFlameSound > 0.6)
	{
		Tactics.LastFlameSound = Now;
		const FFormKey Sound = !Use.Info.AttackLoopSound.IsNull() ? Use.Info.AttackLoopSound : Use.Info.AttackSound;
		if (!Sound.IsNull()) State->PlaySoundForAll(Sound, nullptr, this);
	}
	if (Log() && (Burned.Num() || Now - Tactics.LastFlameSound < 0.01)) UE_LOG(LogCEWorld, Log, TEXT("Combat player: flames %s (%.0f cm, stopped by %s): %d in it, %.1f each"),
		*Use.Info.EditorId, FVector::Dist(Eyes, End), Wall.bBlockingHit ? *GetNameSafe(Wall.GetActor()) : TEXT("nothing"), Burned.Num(), Damage);
}

void ACECharacter::StartMeleeSwing(FName AttackEvent, double Now)
{
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: attack event %s%s (%.2f s after the graph could take one)"), *AttackEvent.ToString(), Melee.bPowerQueued ? TEXT(" (power attack)") : TEXT(""), Now - Melee.QueuedAt);
	PlayGraphEvent(AttackEvent);
	Melee.bSwinging = Melee.bHitPending = Melee.bSoundPending = true;
	Melee.bQueued = false;
	Melee.bPower = Melee.bPowerQueued;
	Melee.Event = AttackEvent;
	Melee.bPowerQueued = false;
	Melee.Since = Now;
	if (HasAuthority()) NotifyMeleeSwing(Now + 0.4);
}

void ACECharacter::TickMeleeSwing(const TArray<FName>& Raised, double Now, const FCEBehaviorRuntime& Graph)
{
	if (!Melee.bSwinging)
	{
		if (!Melee.bQueued || bDead || bBleedingOut) { Melee.bQueued = false; return; }
		// The attack as the game's action picks it for what's in hand (a swing for a club, a jab for fists);
		// attackStart (what most melee graphs answer to) if no idle under the action fits. Sent once the graph would
		// take it; a graph that never does still gets it (and the blow lands on time).
		FName Event(TEXT("attackStart"));
		const FName Picked = ResolveActionEvent(TEXT("ActionRightAttack"));
		if (!Picked.IsNone()) Event = Picked;
		// A power attack: the graph's power attack (the action's, else the race's attack data flagged 0x4), if it has one.
		if (Melee.bPowerQueued)
		{
			FName Power = ResolveActionEvent(TEXT("ActionRightPowerAttack"));
			if ((Power.IsNone() || !Graph.WouldAnswer(Power)) && CombatSetup)
			{
				for (const FActorAttack& A : CombatSetup->Attacks)
				{
					if ((A.Flags & 0x4) && !A.Event.IsEmpty() && Graph.WouldAnswer(FName(*A.Event))) { Power = FName(*A.Event); break; }
				}
			}
			if (!Power.IsNone() && Graph.WouldAnswer(Power)) Event = Power;
		}
		if (Graph.WouldAnswer(Event))
		{
			Melee.bGraphTakes = true;
			StartMeleeSwing(Event, Now);
		}
		else if (!Melee.bGraphTakes && Now - Melee.QueuedAt > 0.75) StartMeleeSwing(Event, Now); // a graph without attacks
		else if (Melee.bGraphTakes && Now - Melee.QueuedAt > 1.2)
		{
			// Busy too long (staggered, mid-move): the press is dropped rather than swung late.
			Melee.bQueued = Melee.bPowerQueued = false;
			if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: swing dropped (graph busy %.2f s)"), Now - Melee.QueuedAt);
		}
		return;
	}
	static const FName WeaponSwing(TEXT("weaponSwing")), HitFrame(TEXT("HitFrame")), Stop(TEXT("attackStop"));
	const double Age = Now - Melee.Since;
	// The swing before blends out under a new one and its clip's events still come a moment (its attackStop just
	// after the next swing starts in its window): the new swing's own come later than that.
	const bool bOwn = Age > 0.3;
	if (Melee.bSoundPending && ((bOwn && (Raised.Contains(WeaponSwing) || Raised.Contains(HitFrame))) || Age > 0.5))
	{
		Melee.bSoundPending = false;
		const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
		FItemRecordInfo Weapon;
		if (Data && !GetEquippedWeapon().IsNull() && CEWorld::ReadItem(*Data, GetEquippedWeapon(), Weapon) && !Weapon.AttackSound.IsNull())
		{
			if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>()) State->PlaySoundForAll(Weapon.AttackSound, nullptr, this);
		}
	}
	if (Melee.bHitPending && ((bOwn && Raised.Contains(HitFrame)) || Age > 0.8)) LandMeleeSwing();
	// Over at its attackStop, which comes just after the combo window opens (attackWinStart): a swing started in the
	// window is ended by it. The next goes once the graph takes it (above).
	const bool bOver = (bOwn && Raised.Contains(Stop)) || bDead || Age > 2.5;
	if (bOver)
	{
		if (Melee.bHitPending) LandMeleeSwing();
		Melee.bSwinging = false;
		if (Melee.bQueued) Melee.QueuedAt = Now; // (waits from here for the graph)
	}
}

void ACECharacter::LandMeleeSwing()
{
	Melee.bHitPending = false;
	const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
	FItemRecordInfo Weapon;
	const bool bWeapon = Data && !GetEquippedWeapon().IsNull() && CEWorld::ReadItem(*Data, GetEquippedWeapon(), Weapon);
	if (bWeapon) ApplyEquippedWeaponMods(*Data, Weapon);
	TGuardValue<bool> Power(bPowerAttackNext, Melee.bPower);
	LandPlayerAttack(false, Weapon, bWeapon);
}

void ACECharacter::LandPlayerAttack(bool bGun, const FItemRecordInfo& Weapon, bool bWeapon)
{
	ACEPlayerController* PC = Cast<ACEPlayerController>(Controller);
	// Where they aim: the view.
	FVector Eyes = GetActorLocation();
	FRotator View = GetActorRotation();
	if (PC) PC->GetPlayerViewPoint(Eyes, View);
	const FVector Dir = View.Vector();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEAttack), false, this);
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_WorldStatic);
	Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
	Objects.AddObjectTypesToQuery(ECC_Pawn);
	FHitResult Hit;
	bool bHit = false;
	ACECharacter* Victim = nullptr;
	if (bGun)
	{
		const double Range = Units(8000.0);
		bHit = GetWorld()->LineTraceSingleByObjectType(Hit, Eyes, Eyes + Dir * Range, Objects, Params);
		Victim = bHit ? Cast<ACECharacter>(Hit.GetActor()) : nullptr;
		// Through grass and twigs: a creature just behind the first thing the shot touches (within a body's width) is hit.
		if (!Victim)
		{
			FCollisionObjectQueryParams Pawns(ECC_Pawn);
			FHitResult PawnHit;
			if (GetWorld()->LineTraceSingleByObjectType(PawnHit, Eyes, Eyes + Dir * Range, Pawns, Params)
				&& (!bHit || PawnHit.Distance < Hit.Distance + 40.0))
			{
				Victim = Cast<ACECharacter>(PawnHit.GetActor());
				if (Victim) { Hit = PawnHit; bHit = true; }
			}
		}
		// A body drawn away from its capsule (a flying creature's): the round meets it where it's drawn.
		if (!Victim)
		{
			FHitResult BodyHit;
			if (ACECharacter* Drawn = BodyAlongLine(GetWorld(), this, Eyes, Dir, bHit ? double(Hit.Distance) : Range, BodyHit))
			{
				Victim = Drawn;
				Hit = BodyHit;
				bHit = true;
			}
		}
	}
	else
	{
		// A blow lands on whoever is in front within the weapon's reach (the game's combat distance times its reach),
		// as the game has it: not only on what's under the crosshair, so creatures at the feet are hit as well.
		const double Reach = Units(141.0 * FMath::Max(Weapon.Reach, 0.5f)) + GetCapsuleComponent()->GetScaledCapsuleRadius();
		const FVector Me = GetActorLocation();
		const FVector Flat = FVector(Dir.X, Dir.Y, 0.0).GetSafeNormal();
		double Best = TNumericLimits<double>::Max();
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
		{
			ACECharacter* Other = *It;
			if (Other == this || Other->bDead) continue;
			const double Radius = Other->GetCapsuleComponent()->GetScaledCapsuleRadius();
			const double HalfHeight = Other->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
			const FVector To = Other->GetActorLocation() - Me;
			const double Across = To.Size2D() - Radius;
			if (Log() && To.Size() < 1000.0)
			{
				UE_LOG(LogCEWorld, Log, TEXT("Combat player: swing reach %.0f; %s %.0f across, %.0f up, radius %.0f half height %.0f, facing %.2f"), Reach,
					*Other->GetScriptReference().ToString(), Across, To.Z, Radius, HalfHeight, FVector::DotProduct(FVector(Dir.X, Dir.Y, 0.0).GetSafeNormal(), FVector(To.X, To.Y, 0.0).GetSafeNormal()));
			}
			if (Across > Reach) continue;
			// Height: anything from the feet to a little above the head of either.
			if (To.Z > GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 2.0 + HalfHeight || To.Z < -(Reach + HalfHeight)) continue;
			// In front: within the swing's arc (wider up close, where a body fills more of the view).
			const FVector ToFlat = FVector(To.X, To.Y, 0.0).GetSafeNormal();
			const double Cos = FVector::DotProduct(Flat, ToFlat);
			const double HalfArc = FMath::DegreesToRadians(Across < Units(40.0) ? 70.0 : 45.0);
			if (To.Size2D() > Radius && Cos < FMath::Cos(HalfArc)) continue;
			// Not through walls: a clear line to its middle or its top.
			FCollisionQueryParams Sight(SCENE_QUERY_STAT(CEAttackSight), false, this);
			Sight.AddIgnoredActor(Other);
			FCollisionObjectQueryParams Walls(ECC_WorldStatic);
			FHitResult Blocked;
			const FVector Middle = Other->GetActorLocation();
			const FVector Top = Middle + FVector(0, 0, HalfHeight * 0.8);
			if (GetWorld()->LineTraceSingleByObjectType(Blocked, Eyes, Middle, Walls, Sight)
				&& GetWorld()->LineTraceSingleByObjectType(Blocked, Eyes, Top, Walls, Sight))
			{
				if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: %s out of sight behind %s %s (%s) at %s (eyes %s, %.0f along)"), *Other->GetScriptReference().ToString(),
					Blocked.GetActor() ? *Blocked.GetActor()->GetName() : TEXT("?"), *GetNameSafe(Blocked.GetComponent()),
					Blocked.GetComponent() && Blocked.GetComponent()->IsA<UStaticMeshComponent>() ? *GetNameSafe(Cast<UStaticMeshComponent>(Blocked.GetComponent())->GetStaticMesh()) : TEXT("-"),
					*Blocked.ImpactPoint.ToCompactString(), *Eyes.ToCompactString(), Blocked.Distance);
				continue;
			}
			// The nearest to where they aim.
			const double Score = Across + (1.0 - Cos) * Reach;
			if (Score < Best) { Best = Score; Victim = Other; }
		}
		bHit = Victim != nullptr;
		if (!Victim)
		{
			const double Range = Units(FMath::Max(Weapon.Reach, 1.f) * 100.0) + 40.0;
			bHit = GetWorld()->SweepSingleByObjectType(Hit, Eyes, Eyes + Dir * Range, FQuat::Identity, Objects, FCollisionShape::MakeSphere(25.f), Params);
		}
	}
	const float Damage = bWeapon && Weapon.TotalDamage() > 0 ? float(Weapon.TotalDamage()) : CombatSetup ? CombatSetup->UnarmedDamage : 4.f;
	// Commonwealth Ballistics: on through what it struck, by its caliber and their material.
	TArray<FCEShotThrough> Through;
	FVector ShotEnd = bHit ? FVector(Hit.ImpactPoint) : Eyes + Dir * Units(8000.0);
	if (bGun && bHit && bWeapon) ShotEnd = ShotThrough(Eyes, Dir, Units(8000.0), Hit, PenetrationPower(Weapon), Through);
	if (bGun)
	{
		// The tracer (from a little below and right of the view, where the gun is), and rounds passing those near the line.
		const FVector End = ShotEnd;
		const FVector Right = FRotationMatrix(View).GetUnitAxis(EAxis::Y);
		MulticastShot(Eyes + Dir * 60.0 + Right * 12.0 - FVector(0.0, 0.0, 10.0), End);
		SuppressAlong(this, Eyes, End, Victim);
	}
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: %s %s, hits %s"), bGun ? TEXT("fires") : TEXT("swings"),
		bWeapon ? *Weapon.EditorId : TEXT("fists"), Victim ? *Victim->GetScriptReference().ToString() : bHit && Hit.GetActor() ? *Hit.GetActor()->GetName() : TEXT("nothing"));
	if (Victim)
	{
		FCEHit Strike;
		Strike.bMelee = !bGun;
		if (bGun)
		{
			const FVector At = bHit ? FVector(Hit.ImpactPoint) : Victim->GetActorLocation();
			ShotImpactOn(Victim, At, bHit && Hit.GetActor() == Victim ? FVector(Hit.ImpactNormal) : -Dir);
			Strike.bHasLine = true;
			Strike.LineFrom = Eyes;
			Strike.LineTo = At + Dir * 60.0;
		}
		else if (bPowerAttackNext)
		{
			// A power attack: the race's power attack multiplier (attack data flagged 0x4), and its perks.
			// The attack data of the one played; else the most any (non-bash) power attack of its race gives.
			Strike.bPowerAttack = true;
			float Best = 0.f;
			bool bExact = false;
			for (const FActorAttack& A : CombatSetup ? CombatSetup->Attacks : TArray<FActorAttack>())
			{
				if (!(A.Flags & 0x4) || A.DamageMult <= 0.f) continue;
				if (!bExact && A.Event.Equals(Melee.Event.ToString(), ESearchCase::IgnoreCase)) { Best = A.DamageMult; bExact = true; }
				else if (!bExact && !(A.Flags & 0x2)) Best = FMath::Max(Best, A.DamageMult);
			}
			if (Best > 0.f) Strike.Scale = Best;
			if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: power attack x%.2f (%d attacks)"), Strike.Scale, CombatSetup ? CombatSetup->Attacks.Num() : -1);
		}
		if (bWeapon && Weapon.TotalDamage() > 0)
		{
			Strike.Damage = CEWorld::WeaponDamageByType(Weapon);
			Strike.Weapon = GetEquippedWeapon();
		}
		else
		{
			// Fists: the race's unarmed weapon, its damage by type.
			FItemRecordInfo Fists;
			const TSharedPtr<const FCEGameData> FistData = CombatGameDataOf(*this);
			if (CombatSetup && FistData && !CombatSetup->UnarmedWeapon.IsNull() && CEWorld::ReadItem(*FistData, CombatSetup->UnarmedWeapon, Fists) && Fists.TotalDamage() > 0)
			{
				Strike.Damage = CEWorld::WeaponDamageByType(Fists);
				Strike.Weapon = CombatSetup->UnarmedWeapon;
			}
			else Strike.Damage.Emplace(FFormKey(), Damage);
			Strike.bUnarmed = true;
			Strike.bMelee = true;
		}
		// A blow shows on the body too (blood, sparks off a robot), as a round's does: the weapon's impacts, or the fists'.
		if (Strike.bMelee)
		{
			const FVector At = bHit && Hit.GetActor() == Victim ? FVector(Hit.ImpactPoint)
				: Victim->GetActorLocation() - (Victim->GetActorLocation() - Eyes).GetSafeNormal2D() * Victim->GetCapsuleComponent()->GetScaledCapsuleRadius() * 0.7;
			ShotImpactOn(Victim, At, -Dir, Strike.Weapon);
			Strike.bHasLine = true; // (where on the body: its part flinches)
			Strike.LineFrom = Eyes;
			Strike.LineTo = At + Dir * 30.0;
		}
		Victim->TakeHit(Strike, this);
	}
	if (!Through.IsEmpty()) ApplyShotThrough(Through, Eyes, Dir, Weapon, GetEquippedWeapon());
	if (!Victim && bHit && Hit.GetActor() && !BreakLight(&Hit))
	{
		// Something breakable (a car, a canister): it takes the blow.
		if (UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this)) Breaking->DamageAt(Hit, Damage, this);
		// Where it struck: its mark, sound and puff (and in the ground, a small crater) on every machine.
		if (bGun) MulticastShotImpact(Hit.ImpactPoint, Hit.ImpactNormal, UCEShotEffects::FindImpact(this, GetEquippedWeapon(), Hit));
	}
}

bool ACECharacter::BreakLight(const FHitResult* Hit, FFormKey Light)
{
	if (!HasAuthority()) return false;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return false;
	ACECellActor* Cell = Hit ? Cast<ACECellActor>(Hit->GetActor()) : nullptr;
	if (Light.IsNull() && Cell) Light = Cell->FindBreakableLight(*Hit);
	if (Light.IsNull()) return false;
	FVector Where = Hit ? FVector(Hit->ImpactPoint) : GetActorLocation();
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->GetLightLocation(Light, Where)) break;
	}
	// Dark here, then (replicated) everywhere.
	if (!Scripts->BreakLight(Light)) return false;
	FString Model;
	FFormKey Sound;
	ACECellActor::GetLightBreakEffect(GetWorld(), Model, Sound);
	if (ACEGameState* State = GetWorld()->GetGameState<ACEGameState>(); State && !Sound.IsNull()) State->PlaySoundForAll(Sound, &Where, nullptr);
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat: %s broke light %s at %s"), *GetScriptReference().ToString(), *Light.ToString(), *Where.ToCompactString());
	return true;
}

void ACECharacter::ShotImpactOn(const ACECharacter* Victim, const FVector& Where, const FVector& Normal, const FFormKey& Weapon)
{
	if (!Victim) return;
	const FFormKey Impact = UCEShotEffects::FindImpactOnMaterial(this, Weapon.IsNull() ? GetEquippedWeapon() : Weapon, UCEShotEffects::RaceImpactMaterial(this, Victim->Appearance.Race.ToKey()));
	if (!Impact.IsNull()) MulticastShotImpact(Where, Normal, Impact, true);
}

void ACECharacter::MulticastShotImpact_Implementation(FVector_NetQuantize Where, FVector_NetQuantizeNormal Normal, FCEFormRef Impact, bool bOnActor)
{
	UCEShotEffects::Impact(this, Where, Normal, Impact.ToKey(), bOnActor);
	if (bOnActor || Normal.Z <= 0.5) return;
	FCEPrint Print;
	Print.Shape = ECEPrintShape::Round;
	Print.Location = Where;
	Print.Length = Print.Width = 9.f;
	Print.Depth = 1.f;
	UCEPrintsSubsystem::Add(this, Print);
}

void ACECharacter::StartDead()
{
	if (!HasAuthority() || bDead) return;
	Health = 0.f;
	bDead = true;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		Scripts->SetActorCurrentValue(GetScriptReference(), HealthValue(), 0.f);
		Scripts->SetActorDead(GetScriptReference(), true, FFormKey(), false);
	}
	ApplyDeathState();
}

void ACECharacter::SetCorpsePose(const FPlacement& Reference, const TArray<FPlacement>& Pose)
{
	CorpsePose.Reset();
	if (!HasAuthority() || Pose.Num() < 2) return;
	FPlacement Place = Reference;
	Place.Scale = 1.f;
	FTransform ReferenceWorld = CEWorld::ToUnrealTransform(Place);
	ReferenceWorld.AddToTranslation(CEWorld::AreaOrigin(CEWorld::AreaSlotAt(GetActorLocation())));
	for (int32 i = 0; i < Pose.Num(); ++i)
	{
		FPlacement Entry = Pose[i];
		Entry.Scale = 1.f;
		const FTransform Local = CEWorld::ToUnrealTransform(Entry);
		CorpsePose.Add(i == 0 ? Local * ReferenceWorld : Local);
	}
}

bool ACECharacter::PoseCorpse()
{
	USkeletalMeshComponent* Body = GetMesh();
	const USkeletalMesh* SkelMesh = Body->GetSkeletalMeshAsset();
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	const FHavokPhysics* Physics = nullptr;
	if (!CVarCorpsePose.GetValueOnGameThread()) return false;
	if (!Cache || !SkelMesh || MeshSkeleton.IsEmpty() || !Cache->GetRagdoll(MeshSkeleton, *SkelMesh, &Physics) || !Physics) return false;
	const FReferenceSkeleton& Ref = SkelMesh->GetRefSkeleton();
	const int32 NumBones = Ref.GetNum();
	// The saved entries go by the bones with a ragdoll body, depth-first through the skeleton in the file's order
	// (COM, the left leg down, the right leg, then up the spine, the left arm, the neck and head, the right arm).
	TArray<bool> HasBody;
	HasBody.Init(false, NumBones);
	for (const FHavokBody& B : Physics->Bodies)
	{
		const int32 Bone = B.Node.IsEmpty() ? INDEX_NONE : Ref.FindBoneIndex(FName(*B.Node));
		if (Bone != INDEX_NONE) HasBody[Bone] = true;
	}
	TArray<TArray<int32>> ChildBones;
	ChildBones.SetNum(NumBones);
	TArray<int32> Roots;
	for (int32 i = 0; i < NumBones; ++i)
	{
		const int32 Parent = Ref.GetParentIndex(i);
		(Parent == INDEX_NONE ? Roots : ChildBones[Parent]).Add(i);
	}
	TArray<int32> Order;
	TArray<int32> Stack;
	for (int32 r = Roots.Num() - 1; r >= 0; --r) Stack.Add(Roots[r]);
	while (Stack.Num())
	{
		const int32 Bone = Stack.Pop();
		if (HasBody[Bone]) Order.Add(Bone);
		for (int32 c = ChildBones[Bone].Num() - 1; c >= 0; --c) Stack.Add(ChildBones[Bone][c]);
	}
	if (Order.Num() != CorpsePose.Num())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Corpse %s: saved pose has %d bodies, the ragdoll %d; lying limp instead"), *GetScriptReference().ToString(), CorpsePose.Num(), Order.Num());
		return false;
	}
	// The saved offsets are the bones' own (give or take another skeleton's proportions): if most aren't, the order is off.
	const TArray<FTransform>& Local = Ref.GetRefBonePose();
	int32 Mismatched = 0;
	for (int32 e = 1; e < Order.Num(); ++e)
	{
		if (FMath::Abs(CorpsePose[e].GetLocation().Size() - Local[Order[e]].GetLocation().Size()) > 8.0) ++Mismatched;
	}
	if (Mismatched > Order.Num() / 3)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Corpse %s: saved pose doesn't fit the skeleton (%d of %d bones off); lying limp instead"), *GetScriptReference().ToString(), Mismatched, Order.Num());
		return false;
	}
	TArray<int32> EntryOf;
	EntryOf.Init(INDEX_NONE, NumBones);
	for (int32 e = 0; e < Order.Num(); ++e) EntryOf[Order[e]] = e;
	// Down the skeleton (parents come first): the root where it was saved, posed bones turned as saved (at their own
	// lengths: the joints hold them there anyway), the rest as they rest.
	const FTransform Component = Body->GetComponentTransform();
	TArray<FTransform> WorldPose;
	WorldPose.SetNum(NumBones);
	for (int32 i = 0; i < NumBones; ++i)
	{
		const int32 Parent = Ref.GetParentIndex(i);
		const int32 Entry = EntryOf[i];
		if (Entry == 0)
		{
			WorldPose[i] = CorpsePose[0];
			WorldPose[i].SetScale3D(Component.GetScale3D());
			continue;
		}
		FTransform Bone = Local[i];
		if (Entry > 0) Bone.SetRotation(CorpsePose[Entry].GetRotation());
		WorldPose[i] = Bone * (Parent == INDEX_NONE ? Component : WorldPose[Parent]);
	}
	RagdollKeep.Reset();
	for (const int32 Bone : Order)
	{
		FTransform Placed = WorldPose[Bone];
		Placed.SetScale3D(FVector::OneVector);
		RagdollKeep.Add(Ref.GetBoneName(Bone), Placed);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Corpse %s: lying in its saved pose (%d bodies, root at %s)"), *GetScriptReference().ToString(), Order.Num(),
		*CorpsePose[0].GetLocation().ToCompactString());
	return true;
}

void ACECharacter::PlaceLimpBody(const FVector& Feet)
{
	USkeletalMeshComponent* Body = GetMesh();
	if (!bRagdoll || !Body || !Body->IsSimulatingPhysics()) return;
	// (The capsule stays where it stood when it fell: moving the actor moved the bodies by as much, wherever they lay.)
	const FBoxSphereBounds B = Body->Bounds;
	const FVector Delta = Feet + FVector(0.0, 0.0, B.BoxExtent.Z + 2.0) - B.Origin;
	for (FBodyInstance* Bone : Body->Bodies)
	{
		if (!Bone) continue;
		FTransform T = Bone->GetUnrealWorldTransform();
		T.AddToTranslation(Delta);
		Bone->SetBodyTransform(T, ETeleportType::TeleportPhysics);
		Bone->SetLinearVelocity(FVector::ZeroVector, false);
		Bone->SetAngularVelocityInRadians(FVector::ZeroVector, false);
	}
	Body->WakeAllRigidBodies();
	RagdollStill = 0.f;
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: limp body moved by %s"), *GetScriptReference().ToString(), *Delta.ToCompactString());
}

bool ACECharacter::StartRagdoll()
{
	if (bRagdoll) return true;
	USkeletalMeshComponent* Body = GetMesh();
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Cache || !Body->GetSkeletalMeshAsset() || MeshSkeleton.IsEmpty() || !CVarRagdolls.GetValueOnGameThread()) return false;
	UPhysicsAsset* Ragdoll = Cache->GetRagdoll(MeshSkeleton, *Body->GetSkeletalMeshAsset());
	if (!Ragdoll) return false;
	// The bodies are the corpse now: its capsule stays where it stood, so it stops blocking or being seen (looks hit the bodies).
	GetCapsuleComponent()->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Body->SetCollisionProfileName(TEXT("Ragdoll"));
	Body->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
	Body->SetCollisionResponseToChannel(ECC_Camera, ECR_Ignore);
	// What looks and activation see (the Ragdoll profile ignores them): the corpse is searched where it lies.
	Body->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
	Body->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	Body->SetPhysicsAsset(Ragdoll, true);
	// Limp from the pose it was in, moving as it was.
	Body->bPauseAnims = true;
	Body->SetSimulatePhysics(true);
	UCEPrintsSubsystem::TrackBody(Body); // a body falling leaves its mark in snow and mud
	Body->SetPhysicsBlendWeight(1.f);
	Body->SetAllPhysicsLinearVelocity(GetVelocity());
	Body->WakeAllRigidBodies();
	bRagdoll = true;
	if (Log())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: ragdoll (%s, %d bodies, %d made) at %s, mesh at %s, collision %d"), *GetScriptReference().ToString(), *MeshSkeleton,
			Ragdoll->SkeletalBodySetups.Num(), Body->Bodies.Num(), *Body->Bounds.Origin.ToCompactString(), *Body->GetComponentLocation().ToCompactString(), int32(Body->GetCollisionEnabled()));
		for (const float Delay : { 0.25f, 1.f, 2.f })
		{
			FTimerHandle Handle;
			GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this, Delay]
			{
				UE_LOG(LogCEWorld, Log, TEXT("Combat %s: ragdoll after %.2f s at %s (actor %s)"), *GetScriptReference().ToString(), Delay,
					*GetMesh()->Bounds.Origin.ToCompactString(), *GetActorLocation().ToCompactString());
				// Bones without a body keep the pose they had (wings, antennae): they shouldn't move.
				for (int32 b = 0; b < GetMesh()->GetNumBones(); ++b)
				{
					if (GetMesh()->GetBodyInstance(GetMesh()->GetBoneName(b))) continue;
					UE_LOG(LogCEWorld, Log, TEXT("Combat %s:   loose bone %s %s"), *GetScriptReference().ToString(), *GetMesh()->GetBoneName(b).ToString(),
						*GetMesh()->GetBoneTransform(b, FTransform::Identity).GetRotation().Rotator().ToCompactString());
				}
			}), Delay, false);
		}
	}
	return true;
}

void ACECharacter::SyncRagdollPose(float DeltaSeconds)
{
	if (GetNetMode() == NM_Standalone) return;
	if (!bRagdoll)
	{
		// Up again (a corpse's body being rebuilt keeps its pose: it's limp again in a moment).
		if (!bDead && HostRagdoll.Bodies.Num() > 0) HostRagdoll = FCENetRagdoll();
		RagdollStill = 0.f;
		return;
	}
	const USkeletalMeshComponent* Body = GetMesh();
	float Fastest = 0.f;
	for (const FBodyInstance* Instance : Body->Bodies)
	{
		if (Instance && Instance->IsValidBodyInstance() && Instance->IsInstanceAwake()) Fastest = FMath::Max(Fastest, float(Instance->GetUnrealWorldVelocity().Size()));
	}
	RagdollStill = Fastest < 5.f ? RagdollStill + DeltaSeconds : 0.f;
	const bool bAtRest = RagdollStill > 1.f;
	if (bAtRest && HostRagdoll.bAtRest && HostRagdoll.Bodies.Num() > 0) return;
	const double Now = GetWorld()->GetTimeSeconds();
	if (!bAtRest && Now < NextRagdollSync) return;
	NextRagdollSync = Now + 0.1;
	FCENetRagdoll Pose;
	Pose.bAtRest = bAtRest;
	for (const FBodyInstance* Instance : Body->Bodies)
	{
		if (!Instance || !Instance->IsValidBodyInstance() || Instance->InstanceBoneIndex < 0 || Instance->InstanceBoneIndex > MAX_uint16) continue;
		const FTransform At = Instance->GetUnrealWorldTransform();
		FCENetRagdollBody& Part = Pose.Bodies.AddDefaulted_GetRef();
		Part.Bone = uint16(Instance->InstanceBoneIndex);
		Part.Location = At.GetLocation();
		Part.Rotation = At.Rotator();
	}
	// (Unchanged: nothing sent.)
	bool bChanged = Pose.bAtRest != HostRagdoll.bAtRest || Pose.Bodies.Num() != HostRagdoll.Bodies.Num();
	for (int32 i = 0; !bChanged && i < Pose.Bodies.Num(); ++i)
	{
		const FCENetRagdollBody& A = Pose.Bodies[i];
		const FCENetRagdollBody& B = HostRagdoll.Bodies[i];
		bChanged = A.Bone != B.Bone || FVector::DistSquared(A.Location, B.Location) > 0.25 || !A.Rotation.Equals(B.Rotation, 0.5f);
	}
	if (bChanged) HostRagdoll = MoveTemp(Pose);
}

void ACECharacter::OnRep_HostRagdoll()
{
	++HostRagdollUpdates;
	HostRagdollChanged = GetWorld()->GetTimeSeconds();
	if (!bRagdoll && bDead) KeepHostRagdoll();
}

void ACECharacter::KeepHostRagdoll()
{
	const USkeletalMeshComponent* Body = GetMesh();
	if (HostRagdoll.Bodies.Num() == 0 || !Body->GetSkeletalMeshAsset()) return;
	RagdollKeep.Reset();
	for (const FCENetRagdollBody& Part : HostRagdoll.Bodies)
	{
		if (Part.Bone < Body->GetNumBones()) RagdollKeep.Add(Body->GetBoneName(Part.Bone), FTransform(Part.Rotation, FVector(Part.Location)));
	}
}

float ACECharacter::HostRagdollGap() const
{
	if (!bRagdoll || HostRagdoll.Bodies.Num() == 0) return -1.f;
	const USkeletalMeshComponent* Body = GetMesh();
	float Gap = 0.f;
	for (const FCENetRagdollBody& Part : HostRagdoll.Bodies)
	{
		if (Part.Bone >= Body->GetNumBones()) continue;
		const FBodyInstance* Instance = Body->GetBodyInstance(Body->GetBoneName(Part.Bone));
		if (Instance && Instance->IsValidBodyInstance()) Gap = FMath::Max(Gap, float(FVector::Dist(Instance->GetUnrealWorldTransform().GetLocation(), FVector(Part.Location))));
	}
	return Gap;
}

void ACECharacter::FollowHostRagdoll(float DeltaSeconds)
{
	if (!bRagdoll || HostRagdoll.Bodies.Num() == 0 || DeltaSeconds <= 0.f) return;
	USkeletalMeshComponent* Body = GetMesh();
	// Each body is pushed towards where the host's is (closing the gap in about this long): the joints keep the
	// limbs together and the ground stays solid, and the host's next place arrives before it gets there.
	constexpr float Catch = 0.15f;
	// The host's pose has stopped changing (at rest, or about to get up): close enough, the bodies are put exactly there.
	const bool bSettled = HostRagdoll.bAtRest || GetWorld()->GetTimeSeconds() - HostRagdollChanged > 0.3;
	const bool bSnap = bSettled && HostRagdollGap() < 40.f;
	// (Gravity pulls each body down over the step after its velocity is set: that much more up keeps it on course.)
	const FVector Lift(0.0, 0.0, -GetWorld()->GetGravityZ() * DeltaSeconds);
	bool bAllThere = true;
	for (const FCENetRagdollBody& Part : HostRagdoll.Bodies)
	{
		if (Part.Bone >= Body->GetNumBones()) continue;
		FBodyInstance* Instance = Body->GetBodyInstance(Body->GetBoneName(Part.Bone));
		if (!Instance || !Instance->IsValidBodyInstance()) continue;
		const FTransform Now = Instance->GetUnrealWorldTransform();
		const FVector Gap = FVector(Part.Location) - Now.GetLocation();
		FQuat Turn = Part.Rotation.Quaternion() * Now.GetRotation().Inverse();
		Turn.EnforceShortestArcWith(FQuat::Identity);
		FVector Axis;
		float Angle = 0.f;
		Turn.ToAxisAndAngle(Axis, Angle);
		if (Gap.SizeSquared() < 1.0 && Angle < FMath::DegreesToRadians(1.f))
		{
			if (HostRagdoll.bAtRest && Instance->IsInstanceAwake())
			{
				Instance->SetLinearVelocity(FVector::ZeroVector, false);
				Instance->SetAngularVelocityInRadians(FVector::ZeroVector, false);
			}
			continue;
		}
		bAllThere = false;
		if (bSnap || Gap.SizeSquared() > FMath::Square(150.0))
		{
			// Far off (it fell another way, or was built somewhere else), or the host's has settled: just put there.
			Instance->SetBodyTransform(FTransform(Part.Rotation, FVector(Part.Location)), ETeleportType::TeleportPhysics);
			Instance->SetLinearVelocity(FVector::ZeroVector, false);
			Instance->SetAngularVelocityInRadians(FVector::ZeroVector, false);
			continue;
		}
		Instance->SetLinearVelocity(Gap / Catch + Lift, false);
		Instance->SetAngularVelocityInRadians(Axis * (Angle / Catch), false);
	}
	if ((bAllThere || bSnap) && HostRagdoll.bAtRest && Body->IsAnyRigidBodyAwake()) Body->PutAllRigidBodiesToSleep();
}

void ACECharacter::StopRagdoll()
{
	if (!bRagdoll) return;
	bRagdoll = false;
	USkeletalMeshComponent* Body = GetMesh();
	Body->SetSimulatePhysics(false);
	Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Body->SetPhysicsAsset(nullptr, true);
	Body->bPauseAnims = false;
	Body->SetRelativeTransform(MeshStanding);
	GetCapsuleComponent()->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
}

namespace
{
	/** The root graph's state the game puts a ragdolled body in, getting it up again (humans' and creatures' root behaviours). */
	const TCHAR* const GetUpStateName = TEXT("RagdollAndGetUp");

	/** A bone's transform in the mesh's space at a clip's time: its tracks where it has them, the rest pose elsewhere. */
	FTransform ClipModelTransform(const FCEAnimClip& Clip, const FReferenceSkeleton& Ref, int32 Bone, float Time)
	{
		FTransform Out = FTransform::Identity;
		for (int32 b = Bone; b != INDEX_NONE; b = Ref.GetParentIndex(b))
		{
			const int32 Track = Clip.TrackBones.IndexOfByKey(Ref.GetBoneName(b));
			Out = Out * (Track != INDEX_NONE ? Clip.Sample(Track, Time) : Ref.GetRefBonePose()[b]);
		}
		return Out;
	}
}

void ACECharacter::KnockDown(const FVector& Velocity)
{
	if (!HasAuthority() || bKnockedDown) return;
	if (NafPart.bActive || (!bDead && FurnitureState != EFurnitureState::None))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Knockdown %s: stays put (%s)"), *GetScriptReference().ToString(), NafPart.bActive ? TEXT("in a scene") : TEXT("in furniture"));
		return;
	}
	MulticastKnockDown(Velocity);
	// (Runs here at once: down only if it went limp; one without a ragdoll was thrown on its feet.)
	bKnockedState = bKnockedDown && !bDead;
}

void ACECharacter::OnRep_KnockedState()
{
	// (Those watching were told by the multicast; this is for a body just come into view.)
	if (!bKnockedState || bDead || bKnockedDown || GetGameTimeSinceCreation() > 2.f) return;
	if (HasBody() && !bBodyDirty) BeginKnockDown(FVector::ZeroVector);
	else bKnockPending = true;
}

void ACECharacter::MulticastKnockDown_Implementation(FVector_NetQuantize10 Velocity)
{
	// A corpse: flung where it lies.
	if (bDead)
	{
		if (bRagdoll) GetMesh()->SetAllPhysicsLinearVelocity(Velocity, true);
		return;
	}
	BeginKnockDown(Velocity);
}

void ACECharacter::BeginKnockDown(const FVector& Velocity)
{
	if (bDead || bKnockedDown) return;
	if (bGettingUp) EndGetUp(); // knocked again on the way up
	EndIdle(false);
	if (!bRagdoll) MeshStanding = GetMesh()->GetRelativeTransform();
	if (!StartRagdoll())
	{
		// No ragdoll for its skeleton: thrown, on its feet.
		LaunchCharacter(Velocity * 0.4, true, true);
		UE_LOG(LogCEWorld, Log, TEXT("Knockdown %s: no ragdoll for %s, thrown on its feet"), *GetScriptReference().ToString(), *MeshSkeleton);
		return;
	}
	GetCharacterMovement()->StopMovementImmediately();
	GetCharacterMovement()->DisableMovement();
	// Thrown harder high up than at the feet: it tips back as it goes, rather than flying upright like a board.
	{
		USkeletalMeshComponent* Body = GetMesh();
		const double Feet = GetActorLocation().Z - GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		const double Tall = FMath::Max(50.0, 2.0 * GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
		for (int32 b = 0; b < Body->GetNumBones(); ++b)
		{
			const FName Bone = Body->GetBoneName(b);
			if (!Body->GetBodyInstance(Bone)) continue;
			const double Up = FMath::Clamp((Body->GetBoneLocation(Bone).Z - Feet) / Tall, 0.0, 1.0);
			Body->SetPhysicsLinearVelocity(Velocity * (0.45 + 0.9 * Up), true, Bone);
		}
	}
	bKnockedDown = true;
	KnockTime = KnockStill = 0.f;
	UE_LOG(LogCEWorld, Log, TEXT("Knockdown %s: thrown at %.0f cm/s"), *GetScriptReference().ToString(), Velocity.Size());
}

void ACECharacter::MulticastGetUp_Implementation()
{
	if (bKnockedDown && !bDead)
	{
		bKnockedDown = false;
		if (HasAuthority()) bKnockedState = false;
		if (!GetUpFromRagdoll()) StopRagdoll();
		GetCharacterMovement()->SetMovementMode(MOVE_Walking);
	}
}

void ACECharacter::TickKnockdown(float DeltaSeconds)
{
	if (bKnockedDown)
	{
		KnockTime += DeltaSeconds;
		if (!HasAuthority()) return;
		// Up once it has lain still a moment (the body's root part barely moving), or after a while whatever.
		const USkeletalMeshComponent* Body = GetMesh();
		FName Root = NAME_None;
		for (int32 b = 0; b < Body->GetNumBones() && Root.IsNone(); ++b) if (Body->GetBodyInstance(Body->GetBoneName(b))) Root = Body->GetBoneName(b);
		const double Speed = Root.IsNone() ? 0.0 : Body->GetPhysicsLinearVelocity(Root).Size();
		KnockStill = Speed < 30.0 ? KnockStill + DeltaSeconds : 0.f;
		if (((KnockTime > 1.5f && KnockStill > 0.5f) || KnockTime > 8.f) && !bTestStayDown) MulticastGetUp();
		return;
	}
	if (bGettingUp)
	{
		GetUpTime += DeltaSeconds;
		if (GetUpTime > FMath::Max(GetUpLength, 0.5f) + 1.f) EndGetUp(); // the clip never asked: up anyway
	}
}

TArray<FTransform> ACECharacter::CaptureBoneWorld() const
{
	TArray<FTransform> Out;
	const USkeletalMeshComponent* Body = GetMesh();
	Out.SetNum(Body->GetNumBones());
	for (int32 b = 0; b < Out.Num(); ++b) Out[b] = Body->GetBoneTransform(b);
	return Out;
}

bool ACECharacter::GetUpFromRagdoll()
{
	if (!bRagdoll) return false;
	USkeletalMeshComponent* Body = GetMesh();
	const USkeletalMesh* Asset = Body->GetSkeletalMeshAsset();
	if (!Asset) return false;
	const FReferenceSkeleton& Ref = Asset->GetRefSkeleton();
	const TArray<FTransform> World = CaptureBoneWorld();
	if (World.Num() != Ref.GetNum()) return false;
	// The ragdoll's root part (the pelvis): what's matched.
	int32 Pelvis = INDEX_NONE;
	for (int32 b = 0; b < Ref.GetNum() && Pelvis == INDEX_NONE; ++b) if (Body->GetBodyInstance(Ref.GetBoneName(b))) Pelvis = b;
	if (Pelvis == INDEX_NONE) return false;

	// The get-up whose first frame lies the pelvis as the ragdoll's lies (face up or down: how its axes point up and
	// down, whatever way it faces), and the turn that lines it up.
	const FQuat Lying = World[Pelvis].GetRotation();
	const int32 HeadBone = Ref.FindBoneIndex(TEXT("Head"));
	const double LyingHead = HeadBone != INDEX_NONE ? World[HeadBone].GetLocation().Z - World[Pelvis].GetLocation().Z : 0.0;
	FString Clip;
	double Best = TNumericLimits<double>::Max(), Yaw = GetActorRotation().Yaw;
	FTransform Rest = FTransform::Identity;
	for (int32 b = Pelvis; b != INDEX_NONE; b = Ref.GetParentIndex(b)) Rest = Rest * Ref.GetRefBonePose()[b];
	FVector PelvisInActor = MeshStanding.TransformPosition(Rest.GetLocation());
	float ClipLength = 0.f, ClipStart = 0.f;
	if (Behavior.IsValid())
	{
		for (const FString& Candidate : Behavior->PoseMatchClipsUnder(GetUpStateName))
		{
			const TSharedPtr<const FCEAnimClip> Anim = Behavior->LoadClip(Candidate);
			if (!Anim.IsValid() || Anim->NumFrames == 0) continue;
			// Through its first part (a body slumped half up against a wall starts partway): how its pelvis lies and how
			// high its head is over it, against the ragdoll's; starting at the beginning is preferred a little.
			for (float T = 0.f; T <= Anim->Duration * 0.6f; T += 0.05f)
			{
				const FTransform InActor = ClipModelTransform(*Anim, Ref, Pelvis, T) * MeshStanding;
				const FQuat Start = InActor.GetRotation();
				double Score = 0.3 * T, Cross = 0.0, Dot = 0.0;
				for (const FVector& Axis : { FVector::ForwardVector, FVector::RightVector, FVector::UpVector })
				{
					const FVector A = Start.RotateVector(Axis), B = Lying.RotateVector(Axis);
					Score += FMath::Square(A.Z - B.Z);
					Cross += A.X * B.Y - A.Y * B.X;
					Dot += A.X * B.X + A.Y * B.Y;
				}
				if (HeadBone != INDEX_NONE)
				{
					const double Head = (ClipModelTransform(*Anim, Ref, HeadBone, T) * MeshStanding).GetLocation().Z - InActor.GetLocation().Z;
					Score += FMath::Square((Head - LyingHead) / 40.0);
				}
				if (Score >= Best) continue;
				Best = Score;
				Clip = Candidate;
				ClipStart = T;
				Yaw = FMath::RadiansToDegrees(FMath::Atan2(Cross, Dot));
				PelvisInActor = InActor.GetLocation();
				ClipLength = Anim->Duration - T;
			}
		}
	}
	// Where the actor stands so that clip's pelvis is the ragdoll's: over it, its feet on the ground beneath.
	const FRotator Facing(0.0, Yaw, 0.0);
	const FVector PelvisAt = World[Pelvis].GetLocation();
	FVector At = PelvisAt - Facing.RotateVector(FVector(PelvisInActor.X, PelvisInActor.Y, 0.0));
	const double HalfHeight = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	FHitResult Ground;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEGetUpGround), false, this);
	At.Z = GetWorld()->LineTraceSingleByChannel(Ground, PelvisAt + FVector(0.0, 0.0, 30.0), PelvisAt - FVector(0.0, 0.0, 300.0), ECC_WorldStatic, Params)
		? Ground.ImpactPoint.Z + HalfHeight + 2.0 : PelvisAt.Z - PelvisInActor.Z;
	GetWorld()->FindTeleportSpot(this, At, Facing);

	StopRagdoll();
	SetActorLocationAndRotation(At, Facing, false, nullptr, ETeleportType::TeleportPhysics);
	if (Controller && IsLocallyControlled() && !IsNpc())
	{
		FRotator View = Controller->GetControlRotation();
		View.Yaw = Yaw;
		Controller->SetControlRotation(View);
	}
	bHeadTracked = false;

	// The pose to fade from: the ragdoll's, in the body's new place.
	const FTransform Component = Body->GetComponentTransform();
	TArray<FTransform> InComponent;
	InComponent.SetNum(World.Num());
	for (int32 b = 0; b < World.Num(); ++b) InComponent[b] = World[b].GetRelativeTransform(Component);
	TArray<TPair<FName, FTransform>> Pose;
	Pose.Reserve(World.Num());
	for (int32 b = 0; b < World.Num(); ++b)
	{
		const int32 Parent = Ref.GetParentIndex(b);
		FTransform Local = Parent == INDEX_NONE ? InComponent[b] : InComponent[b].GetRelativeTransform(InComponent[Parent]);
		Local.NormalizeRotation();
		Pose.Emplace(Ref.GetBoneName(b), Local);
	}
	const bool bGraph = Behavior.IsValid() && !Clip.IsEmpty() && Behavior->ForceState(GetUpStateName);
	if (bGraph)
	{
		Behavior->SetInt(TEXT("iGetUpType"), 1); // the get-up pose matcher (0 reanimate, 2 into swimming)
		Behavior->SetPoseMatchClip(Clip, ClipStart);
		Behavior->SendEvent(TEXT("GetUpStart"));
		bGettingUp = true;
		GetUpTime = 0.f;
		GetUpLength = ClipLength;
	}
	if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(Body->GetAnimInstance())) Anim->CarryPose(MoveTemp(Pose), bGraph ? 0.35f : 0.6f);
	UE_LOG(LogCEWorld, Log, TEXT("Knockdown %s: gets up %s (%s from %.2f s, fit %.2f, head %.0f cm over the pelvis) at %s yaw %.0f"), *GetScriptReference().ToString(),
		bGraph ? TEXT("through its graph") : TEXT("by a fade"), Clip.IsEmpty() ? TEXT("no get-up clip") : *FPaths::GetBaseFilename(Clip), ClipStart,
		Best < TNumericLimits<double>::Max() ? Best : -1.0, LyingHead, *At.ToCompactString(), Yaw);
	return true;
}

void ACECharacter::TickPoseWatch(float DeltaSeconds)
{
	PoseWatch -= DeltaSeconds;
	const TArray<FTransform> World = CaptureBoneWorld();
	// The bones' movement this frame, less the actor's own (walking carries every bone): the largest, and where.
	const FVector Carried = GetVelocity() * DeltaSeconds;
	double Jump = 0.0;
	int32 Worst = INDEX_NONE;
	if (PoseWatchLast.Num() == World.Num())
	{
		for (int32 b = 0; b < World.Num(); ++b)
		{
			// Not the skeleton's helpers (the camera, its target, the bumper, weapon and anim-object nodes): nothing shows them.
			const FString Name = GetMesh()->GetBoneName(b).ToString();
			if (Name.StartsWith(TEXT("Cam")) || Name.StartsWith(TEXT("CharacterBumper")) || Name.StartsWith(TEXT("Weapon")) || Name.StartsWith(TEXT("AnimObject"))) continue;
			const double D = FVector::Dist(World[b].GetLocation() - Carried, PoseWatchLast[b]);
			if (D > Jump) { Jump = D; Worst = b; }
		}
	}
	PoseWatchLast.SetNum(World.Num());
	for (int32 b = 0; b < World.Num(); ++b) PoseWatchLast[b] = World[b].GetLocation();
	const double Yaw = GetActorRotation().Yaw, Turned = FMath::Abs(FRotator::NormalizeAxis(Yaw - PoseWatchYaw));
	PoseWatchYaw = Yaw;
	const int32 Head = GetMesh()->GetBoneIndex(TEXT("Head"));
	const TCHAR* Phase = bKnockedDown ? TEXT("limp") : bGettingUp ? TEXT("getting up") : bBleedingOut ? TEXT("bleeding out") : bDead ? TEXT("dead")
		: FurnitureState != EFurnitureState::None ? TEXT("furniture") : TEXT("up");
	UE_LOG(LogCEWorld, Log, TEXT("Pose %s: %s, dt %.3f, largest move %.1f cm (%s), turned %.1f, head %.0f cm over feet, clip %s"), *GetScriptReference().ToString(), Phase, DeltaSeconds, Jump,
		Worst != INDEX_NONE ? *GetMesh()->GetBoneName(Worst).ToString() : TEXT("-"), Turned,
		Head != INDEX_NONE && World.IsValidIndex(Head) ? World[Head].GetLocation().Z - (GetActorLocation().Z - GetCapsuleComponent()->GetScaledCapsuleHalfHeight()) : -1.0,
		Behavior.IsValid() ? *FPaths::GetBaseFilename(Behavior->GetActiveAnimation()) : TEXT("-"));
}

void ACECharacter::EndGetUp()
{
	if (!bGettingUp) return;
	bGettingUp = false;
	if (Behavior.IsValid()) Behavior->ForceStartStateOf(GetUpStateName);
	// The get-up ends crouched: the rest of the way up is the fade into the graph's usual pose.
	if (UCEAnimInstance* Anim = Cast<UCEAnimInstance>(GetMesh()->GetAnimInstance())) Anim->RequestPoseBlend(0.5f);
	if (Behavior.IsValid()) Behavior->SetPoseMatchClip(FString());
	// Down and out still (an essential at no health): back into its bleed-out.
	if (HasAuthority() && bBleedingOut) PlayAction(TEXT("ActionBleedoutStart"));
	UE_LOG(LogCEWorld, Log, TEXT("Knockdown %s: on its feet (%.2f s)"), *GetScriptReference().ToString(), GetUpTime);
}

void ACECharacter::Stagger(const FVector& From, float Strength)
{
	if (!HasAuthority() || bDead || IsKnockedDown() || bBleedingOut || !Behavior.IsValid() || FurnitureState != EFurnitureState::None) return;
	// Which way it's pushed, as the body faces, and how hard: the graph's stagger for that, the nearest it has.
	const FVector Away = (GetActorLocation() - From).GetSafeNormal2D();
	const double Ahead = FVector::DotProduct(Away, GetActorForwardVector()), Side = FVector::DotProduct(Away, GetActorRightVector());
	const TCHAR* Dir = Ahead <= -0.5 ? TEXT("Back") : Ahead >= 0.5 ? TEXT("Forward") : Side > 0.0 ? TEXT("Right") : TEXT("Left");
	const TCHAR* Size = Strength < 0.34f ? TEXT("Small") : Strength < 0.67f ? TEXT("Medium") : TEXT("Large");
	const TArray<FString> Wanted = {
		FString::Printf(TEXT("MT_stagger%s%s"), Dir, Size), FString::Printf(TEXT("MT_stagger%sMedium"), Dir), FString::Printf(TEXT("MT_staggerBack%s"), Size),
		TEXT("MT_staggerBackMedium"), FString::Printf(TEXT("Stagger%s"), Size), TEXT("StaggerMedium"), TEXT("StaggerSmall"), TEXT("staggerStart") };
	for (const FString& Event : Wanted)
	{
		if (!Behavior->WouldAnswer(FName(*Event))) continue;
		MulticastGraphEvent(FName(*Event));
		++HitReactionCount;
		LaunchCharacter(Away * 250.0 * FMath::Clamp(Strength, 0.f, 1.f), true, false);
		UE_LOG(LogCEWorld, Log, TEXT("Knockdown %s: staggers (%s, %.2f)"), *GetScriptReference().ToString(), *Event, Strength);
		return;
	}
}

FTransform ACECharacter::DeathFallTransform() const
{
	// Eased in: slow to start, fast as it hits the floor.
	const float T = DeathFall * DeathFall;
	// People fall back about their feet; low creatures roll over and come to rest on their backs.
	const bool bPerson = DeathHeight > 100.f;
	FTransform Fall;
	if (bPerson)
	{
		Fall.SetRotation(FQuat(FVector::RightVector, FMath::DegreesToRadians(-88.f * T)));
		// Lying, the body's back is a hand's width off the floor.
		Fall.SetLocation(FVector(0.0, 0.0, 12.0 * T));
	}
	else
	{
		// Lifted as it rolls, so it comes down on its back.
		const float Height = DeathHeight;
		Fall.SetRotation(FQuat(FVector::ForwardVector, FMath::DegreesToRadians(180.f * T)));
		Fall.SetLocation(FVector(0.0, 0.0, Height * FMath::Sin(PI * T * 0.5f)));
	}
	// Turned in the actor's frame about the feet: where the standing mesh's origin is.
	const FVector Feet = MeshStanding.GetLocation();
	return MeshStanding * FTransform(-Feet) * Fall * FTransform(Feet);
}

float ACECharacter::KillExperience(int32 PlayerLevel) const
{
	// Its level (FCELeveling: its record's, or a multiple of where it stands'), plus its XP offset (ACBS), then more the
	// higher it is: an approximation of the game's (fXPModBase, fXPModMult).
	const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
	FRecordData R;
	FString Error;
	int16 Offset = 0;
	if (Data && Data->GetDatabase().Read(CEWorld::ResolveNpc(*Data, GetActorBase(), 0x2, GetTypeHash(GetActorReference()), GetListLevel()), R, Error))
	{
		R.Read(CEData::MakeTag("ACBS"), 4, Offset);
	}
	const float Effective = float(IsNpc() ? GetActorLevel() : FMath::Max(1, PlayerLevel));
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const float Base = Scripts ? Scripts->GetGameSettingFloat(TEXT("fXPModBase"), 1.f) : 1.f;
	const float Mult = Scripts ? Scripts->GetGameSettingFloat(TEXT("fXPModMult"), 0.03f) : 0.03f;
	return FMath::Max(1.f, 3.f * Effective * (Base + Mult * Effective) + Offset);
}

void ACECharacter::UpdatePlayerHealth()
{
	if (!HasAuthority() || IsNpc() || !CombatSetup) return;
	const float Endurance = Special.Num() == 7 ? float(Special[2]) : 1.f;
	const float Max = 80.f + 5.f * Endurance + (Progression.Level - 1) * (2.5f + 0.5f * Endurance);
	const float Fraction = HealthMax > 0.f ? Health / HealthMax : 1.f;
	CombatSetup->BaseHealth = Max;
	HealthMax = Max;
	if (!bDead) Health = FMath::Clamp(Fraction * Max, 1.f, Max);
}

// ---------------------------------------------------------------- Reloading, aiming and blocking

bool ACECharacter::ReadDrawnGun(FItemRecordInfo& Out) const
{
	const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
	if (!Data || !bWeaponDrawn || GetEquippedWeapon().IsNull() || !CEWorld::ReadItem(*Data, GetEquippedWeapon(), Out)) return false;
	ApplyEquippedWeaponMods(*Data, Out);
	return Out.Animation == EWeaponAnimation::Gun;
}

void ACECharacter::ReloadPressed()
{
	if (!IsLocallyControlled() || ScriptBlocks(FCEInputDisabled::Fighting)) return;
	ReloadPressedAt = GetWorld()->GetTimeSeconds();
	bReloadKeyUsed = false;
}

void ACECharacter::ReloadReleased()
{
	if (!IsLocallyControlled() || ReloadPressedAt < 0.0) return;
	ReloadPressedAt = -1.0;
	if (bReloadKeyUsed) return;
	// At a settlement's workbench: Transfer (its inventory), as the game's R there.
	if (ACEPlayerController* Pc = Cast<ACEPlayerController>(GetController()); Pc && !Pc->RolloverWorkbench.IsNull())
	{
		Pc->ServerWorkshopTransfer(FCEFormRef(Pc->RolloverWorkbench));
		return;
	}
	// A perk's activate choice on what's looked at (Collect, Eat...).
	if (ACEPlayerController* Pc = Cast<ACEPlayerController>(GetController()); Pc && !Pc->RolloverPerk.IsNull())
	{
		Pc->ServerPerkActivate(FCEFormRef(Pc->RolloverPerkTarget), FCEFormRef(Pc->RolloverPerk), Pc->RolloverPerkEntry);
		return;
	}
	// A tap: draw a holstered weapon, else reload.
	if (!bWeaponDrawn) ToggleWeapon();
	else ServerReload();
}

void ACECharacter::ServerReload_Implementation()
{
	if (!bDead && !IsUsingFurniture()) StartReload();
}

bool ACECharacter::StartReload()
{
	FItemRecordInfo Gun;
	if (!HasAuthority() || bReloading || !ReadDrawnGun(Gun) || Gun.Ammo.IsNull()) return false;
	const int32 Carried = CEWorld::InventoryCount(GetInventory(), Gun.Ammo);
	const int32 Capacity = FMath::Max(1, Gun.Capacity);
	const int32 Loaded = LoadedWeapon.ToKey() == GetEquippedWeapon() ? LoadedRounds : 0;
	if (Carried <= Loaded || Loaded >= Capacity)
	{
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: no reload (%d loaded of %d, %d carried)"), Loaded, Capacity, Carried);
		return false;
	}
	if (bAiming) ServerSetAiming_Implementation(false);
	bReloading = true;
	// Bullet Counted Reload: each reloadComplete in the clip puts one round in (the magazine as it is, a new gun's empty).
	const TSharedPtr<const FCEGameData> Data = CombatGameDataOf(*this);
	bBulletCountedReload = Data && Data->IsBulletCountedReload(GetEquippedWeapon());
	ReloadRoundsThisPass = 0;
	if (bBulletCountedReload && LoadedWeapon.ToKey() != GetEquippedWeapon())
	{
		LoadedWeapon = EquippedWeapon;
		LoadedRounds = 0;
	}
	// The graph's reload (ActionReload, as the idle tree picks it for this weapon); it says when it's done. If it never
	// does (a graph without one), the magazine fills after a while.
	const FName Event = ResolveActionEvent(TEXT("ActionReload"));
	PlayGraphEvent(Event.IsNone() ? FName(TEXT("reloadStart")) : Event);
	const float Speed = FMath::Max(Gun.Speed, 0.2f);
	ReloadEnds = GetWorld()->GetTimeSeconds() + 6.0 / Speed;
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: reload %s (event %s%s), %d loaded of %d, %d carried"), *Gun.EditorId, Event.IsNone() ? TEXT("reloadStart") : *Event.ToString(),
		bBulletCountedReload ? TEXT(", a round at a time") : TEXT(""), Loaded, Capacity, Carried);
	return true;
}

void ACECharacter::TickWeaponHandling(double Now, const TArray<FName>* Raised)
{
	// R held: holster.
	if (IsLocallyControlled() && ReloadPressedAt >= 0.0 && !bReloadKeyUsed && Now - ReloadPressedAt >= 0.4)
	{
		bReloadKeyUsed = true;
		if (bWeaponDrawn) ToggleWeapon();
	}
	if (!HasAuthority() || !bReloading) return;
	// Done: the reload's end in the graph (its annotations), or its time up; or nothing to reload any more.
	// Holstered or killed partway: the reload is lost (the magazine stays as it was).
	if (!bWeaponDrawn || bDead)
	{
		bReloading = false;
		return;
	}
	if (bBulletCountedReload)
	{
		TickBulletCountedReload(Now, Raised);
		return;
	}
	bool bDone = Now >= ReloadEnds;
	if (Raised)
	{
		for (const FName& E : *Raised)
		{
			const FString S = E.ToString();
			if (S.Contains(TEXT("reloadComplete"), ESearchCase::IgnoreCase) || S.Contains(TEXT("reloadEnd"), ESearchCase::IgnoreCase)
				|| S.Equals(TEXT("ReloadStateExit"), ESearchCase::IgnoreCase))
			{
				bDone = true;
				if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: reload done on %s"), *S);
			}
		}
	}
	if (!bDone) return;
	bReloading = false;
	FItemRecordInfo Gun;
	if (ReadDrawnGun(Gun) && !Gun.Ammo.IsNull())
	{
		LoadedWeapon = EquippedWeapon;
		LoadedRounds = FMath::Min(FMath::Max(1, Gun.Capacity), CEWorld::InventoryCount(GetInventory(), Gun.Ammo));
		if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: reloaded, %d in the magazine"), LoadedRounds);
	}
}

void ACECharacter::TickBulletCountedReload(double Now, const TArray<FName>* Raised)
{
	FItemRecordInfo Gun;
	if (!ReadDrawnGun(Gun) || Gun.Ammo.IsNull())
	{
		EndReload(true, TEXT("no gun"));
		return;
	}
	const int32 Capacity = FMath::Max(1, Gun.Capacity);
	const int32 Carried = CEWorld::InventoryCount(GetInventory(), Gun.Ammo);
	const float Speed = FMath::Max(Gun.Speed, 0.2f);
	bool bClipEnded = false;
	if (Raised)
	{
		for (const FName& E : *Raised)
		{
			const FString S = E.ToString();
			if (S.Equals(TEXT("reloadComplete"), ESearchCase::IgnoreCase))
			{
				LoadedWeapon = EquippedWeapon;
				LoadedRounds = FMath::Min3(LoadedRounds + 1, Capacity, Carried);
				++ReloadRoundsThisPass;
				ReloadEnds = Now + 6.0 / Speed;
				if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: a round in, %d of %d"), LoadedRounds, Capacity);
				if (LoadedRounds >= Capacity || LoadedRounds >= Carried)
				{
					EndReload(true, TEXT("full"));
					return;
				}
			}
			else if (S.Contains(TEXT("reloadEnd"), ESearchCase::IgnoreCase) || S.Equals(TEXT("ReloadStateExit"), ESearchCase::IgnoreCase)) bClipEnded = true;
		}
	}
	if (bClipEnded)
	{
		// Its clip loads fewer than it holds: again, while that put rounds in (a clip with no marks fills it, as others).
		if (ReloadRoundsThisPass > 0 && LoadedRounds < FMath::Min(Capacity, Carried))
		{
			ReloadRoundsThisPass = 0;
			const FName Event = ResolveActionEvent(TEXT("ActionReload"));
			PlayGraphEvent(Event.IsNone() ? FName(TEXT("reloadStart")) : Event);
			ReloadEnds = Now + 6.0 / Speed;
			if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: reload again, %d of %d"), LoadedRounds, Capacity);
			return;
		}
		if (ReloadRoundsThisPass == 0) LoadedRounds = FMath::Min(Capacity, Carried);
		EndReload(false, TEXT("clip ended"));
		return;
	}
	if (Now >= ReloadEnds)
	{
		if (ReloadRoundsThisPass == 0) LoadedRounds = FMath::Min(Capacity, Carried);
		EndReload(true, TEXT("timed out"));
	}
}

void ACECharacter::EndReload(bool bStopClip, const TCHAR* Why)
{
	if (!bReloading) return;
	bReloading = false;
	LoadedWeapon = EquippedWeapon;
	// The graph leaves its reload as at the clip's end.
	if (bStopClip) PlayGraphEvent(TEXT("reloadEnd"));
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: reload ends (%s), %d in the magazine"), Why, LoadedRounds);
}

void ACECharacter::AimPressed()
{
	if (!IsLocallyControlled() || bInConversation || ScriptBlocks(FCEInputDisabled::Fighting)) return;
	ServerSetAiming(true);
}

void ACECharacter::AimReleased()
{
	if (IsLocallyControlled()) ServerSetAiming(false);
}

void ACECharacter::ServerSetAiming_Implementation(bool bOn)
{
	if (bOn && (bDead || !bWeaponDrawn || bReloading || IsUsingFurniture())) return;
	if (bOn == bAiming) return;
	bAiming = bOn;
	// The same action either way: the idle tree makes it the sights for guns and the block for melee weapons and fists.
	FItemRecordInfo Gun;
	bAimIsSights = bOn ? ReadDrawnGun(Gun) : bAimIsSights;
	// Guns: the idle tree's pick for this weapon (rifleSightedStart, pistolSightedStart...). Melee weapons and fists:
	// the melee graphs' block (the idle tree's sighted idles are the guns' whatever is drawn).
	const FString Action = bOn ? TEXT("ActionSighted") : TEXT("ActionSightedRelease");
	const FName Event = bAimIsSights ? ResolveActionEvent(Action) : FName();
	// Nothing picked (a pistol: no third-person sighted idle for it): the first person's own sighted idles' events
	// (1stPSightedStart / 1stPSightedRelease), which the rifle and the pistol-wrapping gun graphs both take.
	const FName Fallback = bOn ? (bAimIsSights ? FName(TEXT("rifleSightedStart")) : FName(TEXT("blockStart"))) : (bAimIsSights ? FName(TEXT("rifleSightedEnd")) : FName(TEXT("blockStop")));
	PlayGraphEvent(Event.IsNone() ? Fallback : Event);
	if (Log()) UE_LOG(LogCEWorld, Log, TEXT("Combat player: %s %s (event %s)"), bOn ? TEXT("aims") : TEXT("lowers"), bAimIsSights ? TEXT("sights") : TEXT("block"),
		Event.IsNone() ? *Fallback.ToString() : *Event.ToString());
	if (!bOn) bAimIsSights = false;
}
