// SPDX-License-Identifier: MIT
// Blocking: action points everyone has (an NPC's restore between blocks), NPCs raising a block against a blow they see
// coming, and Blocking Overhaul (BlockingOverhaul.dll + .esp): what a block costs in AP, the AP below which it fails, and
// the recoil a strong blow forces. Its damage tiers are its own perk's (Mod Incoming Weapon Damage on the blocker, by
// the attacker's tier keyword, which its RobCo Patcher rules put on the races), applied with the other perks in TakeHit.
// The rules follow the mod's description and its MCM settings (its globals, so the sliders work).

#include "CECharacter.h"
#include "CECombatSetup.h"
#include "EngineUtils.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<bool> CVarNpcBlock(TEXT("ce.Combat.NpcBlock"), true, TEXT("NPCs with a melee weapon or fists raise a block against a blow they see coming."));
	TAutoConsoleVariable<float> CVarNpcBlockChance(TEXT("ce.Combat.NpcBlockChance"), 0.35f, TEXT("The chance an NPC blocks a blow it sees coming."));
	TAutoConsoleVariable<bool> CVarBlockLog(TEXT("ce.Combat.BlockLog"), false, TEXT("Log blocks: tier, AP, cost, recoil."));

	TSharedPtr<const FCEGameData> BlockDataOf(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	bool HoldsMeleeNow(const ACECharacter& Body, const FCEGameData& Data)
	{
		if (!Body.IsWeaponDrawn()) return false;
		if (Body.GetEquippedWeapon().IsNull()) return true;
		FItemRecordInfo Info;
		return CEWorld::ReadItem(Data, Body.GetEquippedWeapon(), Info) && Info.Animation != EWeaponAnimation::Gun && Info.Animation != EWeaponAnimation::Bow
			&& Info.Animation != EWeaponAnimation::Grenade && Info.Animation != EWeaponAnimation::Mine;
	}

	/** Blocking Overhaul's records, found by editor ID (its plugin's load order slot varies). */
	struct FCEBlockingOverhaul
	{
		bool bOn = false;
		/** The attacker's tier: Absorb0 (unblockable), Absorb25, Absorb50, Absorb75; none: a blow blocked whole. */
		FFormKey Absorb0, Absorb25, Absorb50, Absorb75;
		TSet<FFormKey> RecoilKeywords, OneHanded, TwoHanded;
		FFormKey PowerArmor;
		TMap<FString, FFormKey> Globals;
		float Global(const UCEScriptSubsystem& Scripts, const TCHAR* Name, float Default) const
		{
			const FFormKey* Key = Globals.Find(Name);
			return Key ? Scripts.GlobalValue(*Key) : Default;
		}
	};

	const FCEBlockingOverhaul& BlockingOverhaulOf(const TSharedPtr<const FCEGameData>& DataPtr)
	{
		// Game thread only (hits are dealt there); rebuilt when the game data changes.
		static TWeakPtr<const FCEGameData> For;
		static TSharedPtr<FCEBlockingOverhaul> Cached;
		if (Cached && For.Pin() == DataPtr) return *Cached;
		Cached = MakeShared<FCEBlockingOverhaul>();
		For = DataPtr;
		const FCEGameData& Data = *DataPtr;
		if (!Data.HasF4sePlugin(TEXT("BlockingOverhaul.dll"))) return *Cached;
		const FFormDatabase& Db = Data.GetDatabase();
		if (Db.FindByEditorId(CEData::MakeTag("PERK"), TEXT("BlockingOverhaul_Perk")).IsNull()) return *Cached;
		const uint32 Keyword = CEData::MakeTag("KYWD");
		Cached->Absorb0 = Db.FindByEditorId(Keyword, TEXT("BlockingOverhaul_Absorb0"));
		Cached->Absorb25 = Db.FindByEditorId(Keyword, TEXT("BlockingOverhaul_Absorb25"));
		Cached->Absorb50 = Db.FindByEditorId(Keyword, TEXT("BlockingOverhaul_Absorb50"));
		Cached->Absorb75 = Db.FindByEditorId(Keyword, TEXT("BlockingOverhaul_Absorb75"));
		Cached->PowerArmor = Db.FindByEditorId(Keyword, TEXT("ArmorTypePower"));
		auto List = [&Db](const TCHAR* EditorId, TSet<FFormKey>& Out)
		{
			const FFormKey Key = Db.FindByEditorId(CEData::MakeTag("FLST"), EditorId);
			FRecordData R;
			FString Error;
			TArray<FFormKey> Forms;
			if (!Key.IsNull() && Db.Read(Key, R, Error) && CEData::DecodeFormList(R, Forms)) Out.Append(Forms);
		};
		List(TEXT("BlockingOverhaul_Recoil_Keywords"), Cached->RecoilKeywords);
		List(TEXT("BlockingOverhaul_Melee1h_Keywords"), Cached->OneHanded);
		List(TEXT("BlockingOverhaul_Melee2h_Keywords"), Cached->TwoHanded);
		static const TCHAR* Names[] = {
			TEXT("Alternative_Blocking_Enabled"), TEXT("Blocking_General_Recoil_Enable"), TEXT("Blocking_PowerAttack_Recoil_Enable"),
			TEXT("ActionPoints_Block_Cost_Enabled"), TEXT("ActionPoints_Block_Cost_Unarmed"), TEXT("ActionPoints_Block_Cost_Unarmed_PowerAttack"),
			TEXT("ActionPoints_Block_Cost_Ripper"), TEXT("ActionPoints_Block_Cost_Melee1H"), TEXT("ActionPoints_Block_Cost_Melee1H_PowerAttack"),
			TEXT("ActionPoints_Block_Cost_Melee2H"), TEXT("ActionPoints_Block_Cost_Melee2H_PowerAttack"), TEXT("ActionPoints_Block_Cost_Medium"),
			TEXT("ActionPoints_Block_Cost_Strong"), TEXT("ActionPoints_Block_Cost_VeryStrong"), TEXT("ActionPoints_Block_Cost_Deadly"),
			TEXT("ActionPoints_Block_Cost_Weight_Multiplier"), TEXT("ActionPoints_Block_Cost_Reduction_Strength_Multiplier"),
			TEXT("ActionPoints_Block_Cost_Reduction_PowerArmor_Multiplier"), TEXT("ActionPoints_Threshold_Melee"), TEXT("ActionPoints_Threshold_Medium"),
			TEXT("ActionPoints_Threshold_Strong"), TEXT("ActionPoints_Threshold_VeryStrong"), TEXT("ActionPoints_Threshold_Deadly"),
			TEXT("ActionPoints_Threshold_PowerArmor") };
		for (const TCHAR* Name : Names)
		{
			const FFormKey Key = Db.FindByEditorId(CEData::MakeTag("GLOB"), FString(TEXT("BlockingOverhaul_")) + Name);
			if (!Key.IsNull()) Cached->Globals.Add(Name, Key);
		}
		Cached->bOn = true;
		UE_LOG(LogCEWorld, Log, TEXT("Blocking Overhaul: on (%d settings, %d recoil keywords)"), Cached->Globals.Num(), Cached->RecoilKeywords.Num());
		return *Cached;
	}

	const FFormKey ActionPointsValue(FName(TEXT("Fallout4.esm")), 0x2D5);
	const FFormKey StrengthValue(FName(TEXT("Fallout4.esm")), 0x2C2);
}

bool ACECharacter::IsActionPointsValue(const FFormKey& Value) { return Value == ActionPointsValue; }

float ACECharacter::ActionPointsNow() const
{
	const float Max = GetActionPointsMax();
	if (ActionPoints < 0.f) return Max;
	// The local player's tick keeps theirs; a remote player's is as their machine last reported it.
	if (!IsNpc()) return ActionPoints;
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const float Rate = Scripts ? Scripts->GetGameSettingFloat(TEXT("fActionPointsRestoreRate"), 4.f) : 4.f;
	return FMath::Min(Max, ActionPoints + Rate * float(GetWorld()->GetTimeSeconds() - ActionPointsStamp));
}

void ACECharacter::SpendActionPoints(float Amount)
{
	if (Amount <= 0.f || (!IsNpc() && IsGodMode())) return;
	ActionPoints = FMath::Max(0.f, ActionPointsNow() - Amount);
	ActionPointsStamp = GetWorld()->GetTimeSeconds();
	if (!IsNpc() && !IsLocallyControlled()) ClientSpendActionPoints(Amount);
}

void ACECharacter::ClientSpendActionPoints_Implementation(float Amount)
{
	if (ActionPoints < 0.f) ActionPoints = GetActionPointsMax();
	ActionPoints = FMath::Max(0.f, ActionPoints - Amount);
}

void ACECharacter::ServerReportActionPoints_Implementation(float Value)
{
	ActionPoints = FMath::Max(0.f, Value);
}

bool ACECharacter::BlockingOverhaulActive() const
{
	const TSharedPtr<const FCEGameData> Data = BlockDataOf(*this);
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Data || !Scripts) return false;
	const FCEBlockingOverhaul& Mod = BlockingOverhaulOf(Data);
	return Mod.bOn && Mod.Global(*Scripts, TEXT("Alternative_Blocking_Enabled"), 1.f) != 0.f;
}

void ACECharacter::NotifyIncomingMelee(ACECharacter* Attacker, double LandsAt)
{
	if (!HasAuthority() || !IsNpc() || !Attacker || Attacker == this) return;
	const bool bLog = CVarBlockLog.GetValueOnGameThread();
	auto No = [&](const TCHAR* Why) { if (bLog) UE_LOG(LogCEWorld, Log, TEXT("Block %s: doesn't block %s (%s)"), *GetScriptReference().ToString(), *Attacker->GetScriptReference().ToString(), Why); };
	if (bDead || bBleedingOut || IsKnockedDown()) return No(TEXT("down"));
	if (bAiming) return No(TEXT("already blocking or aiming"));
	if (!CVarNpcBlock.GetValueOnGameThread() || !Behavior.IsValid() || IsUsingFurniture()) return No(TEXT("off, no graph or in furniture"));
	if (AttackLandsAt >= 0.0 || AttackBusyUntil >= 0.0) return No(TEXT("mid-swing"));
	const TSharedPtr<const FCEGameData> Data = BlockDataOf(*this);
	if (!Data || !HoldsMeleeNow(*this, *Data)) return No(TEXT("no melee weapon or fists drawn"));
	// Only a body whose graph has a block (people, ghouls, super mutants: not a radroach), facing the blow.
	if (!Behavior->KnowsEvent(TEXT("blockStart"))) return No(TEXT("its graph has no block"));
	const FVector To = (Attacker->GetActorLocation() - GetActorLocation()).GetSafeNormal2D();
	if (FVector::DotProduct(To, GetActorForwardVector().GetSafeNormal2D()) < 0.3) return No(TEXT("not facing it"));
	if (FMath::FRand() >= CVarNpcBlockChance.GetValueOnGameThread()) return No(TEXT("chance"));
	// Too tired to hold it (Blocking Overhaul's melee threshold): it doesn't try.
	if (BlockingOverhaulActive())
	{
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		if (ActionPointsNow() <= BlockingOverhaulOf(Data).Global(*Scripts, TEXT("ActionPoints_Threshold_Melee"), 19.f)) return No(TEXT("too tired"));
	}
	ServerSetAiming_Implementation(true);
	NpcBlockUntil = FMath::Max(LandsAt, GetWorld()->GetTimeSeconds()) + 0.5;
	if (CVarBlockLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Block %s: raises a block against %s"), *GetScriptReference().ToString(), *Attacker->GetScriptReference().ToString());
}

void ACECharacter::TickNpcBlock(double Now)
{
	if (NpcBlockUntil < 0.0 || Now < NpcBlockUntil) return;
	NpcBlockUntil = -1.0;
	if (bAiming) ServerSetAiming_Implementation(false);
}

void ACECharacter::NotifyMeleeSwing(double LandsAt)
{
	// The one it's swung at: the nearest character ahead within reach.
	ACECharacter* Best = nullptr;
	double BestDist = 350.0;
	const FVector Me = GetActorLocation(), Ahead = GetActorForwardVector().GetSafeNormal2D();
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Other = *It;
		if (Other == this || !Other->IsNpc()) continue;
		const FVector To = Other->GetActorLocation() - Me;
		const double Dist = To.Size2D();
		if (Dist < BestDist && FMath::Abs(To.Z) < 150.0 && FVector::DotProduct(To.GetSafeNormal2D(), Ahead) > 0.5) { Best = Other; BestDist = Dist; }
	}
	if (Best) Best->NotifyIncomingMelee(this, LandsAt);
}

void ACECharacter::ResolveBlockedBlow(const FCEHit& Hit, ACECharacter* Source)
{
	if (!HasAuthority() || !Hit.bMelee || Hit.bExplosion || !Source || Source == this || !IsAiming() || IsAimingDownSights()) return;
	const TSharedPtr<const FCEGameData> Data = BlockDataOf(*this);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Data || !Scripts || !BlockingOverhaulActive()) return;
	const FCEBlockingOverhaul& Mod = BlockingOverhaulOf(Data);
	auto G = [&](const TCHAR* Name, float Default) { return Mod.Global(*Scripts, Name, Default); };
	const FFormKey Them = Source->GetScriptReference();
	auto Has = [&](const FFormKey& Keyword) { return !Keyword.IsNull() && Scripts->HasKeyword(Them, Keyword); };

	// The attacker's tier (its race's keyword), and the weapon's class for a blow blocked whole.
	enum class ETier : uint8 { Melee, Medium, Strong, VeryStrong, Deadly };
	const ETier Tier = Has(Mod.Absorb0) ? ETier::Deadly : Has(Mod.Absorb25) ? ETier::VeryStrong : Has(Mod.Absorb50) ? ETier::Strong
		: Has(Mod.Absorb75) ? ETier::Medium : ETier::Melee;
	FItemRecordInfo Weapon;
	const bool bWeapon = !Hit.Weapon.IsNull() && CEWorld::ReadItem(*Data, Hit.Weapon, Weapon);
	auto WeaponIs = [&](const TSet<FFormKey>& Keywords) { return bWeapon && Weapon.Keywords.ContainsByPredicate([&](const FFormKey& K) { return Keywords.Contains(K); }); };
	const bool bPowerArmor = !Mod.PowerArmor.IsNull() && GetEquipmentEffects().Keywords.Contains(Mod.PowerArmor);
	float Threshold = 0.f, Cost = 0.f;
	const TCHAR* What = TEXT("");
	switch (Tier)
	{
	case ETier::Melee:
		Threshold = bPowerArmor ? G(TEXT("ActionPoints_Threshold_PowerArmor"), 19.f) : G(TEXT("ActionPoints_Threshold_Melee"), 19.f);
		if (bWeapon && Weapon.EditorId.Contains(TEXT("Ripper"))) { Cost = G(TEXT("ActionPoints_Block_Cost_Ripper"), 2.5f); What = TEXT("ripper"); }
		else if (WeaponIs(Mod.TwoHanded)) { Cost = Hit.bPowerAttack ? G(TEXT("ActionPoints_Block_Cost_Melee2H_PowerAttack"), 40.f) : G(TEXT("ActionPoints_Block_Cost_Melee2H"), 25.f); What = TEXT("2H"); }
		else if (WeaponIs(Mod.OneHanded)) { Cost = Hit.bPowerAttack ? G(TEXT("ActionPoints_Block_Cost_Melee1H_PowerAttack"), 30.f) : G(TEXT("ActionPoints_Block_Cost_Melee1H"), 20.f); What = TEXT("1H"); }
		else { Cost = Hit.bPowerAttack ? G(TEXT("ActionPoints_Block_Cost_Unarmed_PowerAttack"), 25.f) : G(TEXT("ActionPoints_Block_Cost_Unarmed"), 15.f); What = TEXT("unarmed"); }
		break;
	case ETier::Medium: Threshold = G(TEXT("ActionPoints_Threshold_Medium"), 34.f); Cost = G(TEXT("ActionPoints_Block_Cost_Medium"), 35.f); What = TEXT("medium"); break;
	case ETier::Strong: Threshold = G(TEXT("ActionPoints_Threshold_Strong"), 44.f); Cost = G(TEXT("ActionPoints_Block_Cost_Strong"), 45.f); What = TEXT("strong"); break;
	case ETier::VeryStrong: Threshold = G(TEXT("ActionPoints_Threshold_VeryStrong"), 74.f); Cost = G(TEXT("ActionPoints_Block_Cost_VeryStrong"), 60.f); What = TEXT("very strong"); break;
	case ETier::Deadly: Threshold = G(TEXT("ActionPoints_Threshold_Deadly"), 79.f); Cost = G(TEXT("ActionPoints_Block_Cost_Deadly"), 75.f); What = TEXT("unblockable"); break;
	}
	// Held (its perk lessens the blow, by the same AP test) unless unblockable or too tired; holding it costs AP: more
	// for a heavier weapon, less for a stronger blocker, half in power armour.
	const float Before = ActionPointsNow();
	const bool bHeld = Tier != ETier::Deadly && Before > Threshold;
	float Spent = 0.f;
	if (bHeld && G(TEXT("ActionPoints_Block_Cost_Enabled"), 1.f) != 0.f)
	{
		Spent = Cost + (bWeapon ? Weapon.Weight * G(TEXT("ActionPoints_Block_Cost_Weight_Multiplier"), 0.75f) : 0.f)
			- CombatValue(StrengthValue) * G(TEXT("ActionPoints_Block_Cost_Reduction_Strength_Multiplier"), 0.5f);
		if (bPowerArmor) Spent *= G(TEXT("ActionPoints_Block_Cost_Reduction_PowerArmor_Multiplier"), 0.5f);
		Spent = FMath::Max(0.f, Spent);
		SpendActionPoints(Spent);
	}
	// Recoil: a block broken (unblockable, too tired), a blow from a strong attacker, a power attack: rocked back.
	bool bRecoil = false;
	if (G(TEXT("Blocking_General_Recoil_Enable"), 1.f) != 0.f)
	{
		bRecoil = !bHeld || Mod.RecoilKeywords.Array().ContainsByPredicate([&](const FFormKey& K) { return Has(K); })
			|| (Hit.bPowerAttack && G(TEXT("Blocking_PowerAttack_Recoil_Enable"), 1.f) != 0.f);
		if (bRecoil) Stagger(Source->GetActorLocation(), !bHeld || Tier >= ETier::Strong ? 0.6f : 0.3f);
	}
	if (CVarBlockLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Block %s: %s blow from %s (%s), AP %.0f vs threshold %.0f: %s, spends %.1f, %s"), *GetScriptReference().ToString(), What,
			*Them.ToString(), bWeapon ? *Weapon.EditorId : TEXT("no weapon"), Before, Threshold, bHeld ? TEXT("held") : TEXT("broken"), Spent,
			bRecoil ? TEXT("recoils") : TEXT("steady"));
	}
}

void ACECharacter::DebugMeleeStrike(ACECharacter* Target, bool bPower)
{
	if (!HasAuthority() || !Target) return;
	if (!CombatSetup) LoadCombat();
	const TSharedPtr<const FCEGameData> Data = BlockDataOf(*this);
	FCEHit Hit;
	Hit.bMelee = true;
	Hit.bPowerAttack = bPower;
	FItemRecordInfo Info;
	if (Data && !GetEquippedWeapon().IsNull() && CEWorld::ReadItem(*Data, GetEquippedWeapon(), Info) && Info.TotalDamage() > 0 && Info.Animation != EWeaponAnimation::Gun)
	{
		Hit.Damage = CEWorld::WeaponDamageByType(Info);
		Hit.Weapon = GetEquippedWeapon();
	}
	else if (Data && CombatSetup && !CombatSetup->UnarmedWeapon.IsNull() && CEWorld::ReadItem(*Data, CombatSetup->UnarmedWeapon, Info) && Info.TotalDamage() > 0)
	{
		Hit.Damage = CEWorld::WeaponDamageByType(Info);
		Hit.Weapon = CombatSetup->UnarmedWeapon;
		Hit.bUnarmed = true;
	}
	else
	{
		Hit.Damage.Emplace(FFormKey(), CombatSetup ? CombatSetup->UnarmedDamage : 5.f);
		Hit.bUnarmed = true;
	}
	Target->TakeHit(Hit, this);
}
