// SPDX-License-Identifier: MIT
// Combat object search: in a fight, people with no weapon pick one up from near them, and people not in power armour
// get into an empty frame near them (as the game's settlers and raiders do); Improved Combat AI Search
// (ImprovedCombatAISearch.dll) narrows who does by its ImprovedCombatAISearch.ini.

#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "Components/CapsuleComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "CEData/ItemRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshop.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<bool> CVarCombatSearch(TEXT("ce.Combat.Search"), true, TEXT("People in a fight pick up a weapon lying near when they have none, and get into empty power armour near."));
	TAutoConsoleVariable<float> CVarWeaponSearchRadius(TEXT("ce.Combat.WeaponSearchRadius"), 1500.f, TEXT("How far (cm) someone unarmed in a fight looks for a weapon."));
	TAutoConsoleVariable<float> CVarArmorSearchRadius(TEXT("ce.Combat.ArmorSearchRadius"), 2500.f, TEXT("How far (cm) someone in a fight looks for empty power armour."));

	bool SearchLog()
	{
		static const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.Log"));
		return Var && Var->GetBool();
	}

	TSharedPtr<const FCEGameData> SearchData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** Who may search, and for what (the game's: everyone; the mod's ini can rule some out). */
	struct FSearchRules
	{
		bool bWeapons = true, bArmor = true;
		bool bWeaponSkipHostile = false, bWeaponSkipNonSettlers = false, bWeaponNotInSettlement = false, bWeaponNotFromWorkshop = false;
		float MaxWeightMale = -1.f, MaxWeightFemale = -1.f;
		bool bArmorSkipHostile = false, bArmorSkipNonSettlers = false, bArmorNotInSettlement = false;
	};

	FSearchRules ReadRules(const FCEGameData& Data)
	{
		FSearchRules R;
		if (!Data.HasF4sePlugin(TEXT("ImprovedCombatAISearch.dll"))) return R;
		const TMap<FString, FString> Ini = Data.ReadF4sePluginIni(TEXT("ImprovedCombatAISearch.ini"));
		auto Num = [&Ini](const TCHAR* Key, float Default) { const FString* V = Ini.Find(Key); return V ? FCString::Atof(**V) : Default; };
		if (Num(TEXT("global.bmodenabled"), 1.f) == 0.f) return R;
		R.bWeaponSkipHostile = Num(TEXT("weaponsearch.bskiphostilenpcs"), 1.f) != 0.f;
		R.bWeaponSkipNonSettlers = Num(TEXT("weaponsearch.bskipnonsettlers"), 0.f) != 0.f;
		R.MaxWeightMale = Num(TEXT("weaponsearch.fmaxweaponweightmale"), -1.f);
		R.MaxWeightFemale = Num(TEXT("weaponsearch.fmaxweaponweightfemale"), -1.f);
		R.bWeaponNotFromWorkshop = Num(TEXT("weaponsearch.bpreventfromworkshop"), 1.f) != 0.f;
		R.bWeaponNotInSettlement = Num(TEXT("weaponsearch.bpreventinsettlement"), 1.f) != 0.f;
		R.bArmorSkipHostile = Num(TEXT("powerarmorsearch.bskiphostilenpcs"), 1.f) != 0.f;
		R.bArmorSkipNonSettlers = Num(TEXT("powerarmorsearch.bskipnonsettlers"), 0.f) != 0.f;
		R.bArmorNotInSettlement = Num(TEXT("powerarmorsearch.bpreventinsettlement"), 1.f) != 0.f;
		return R;
	}
}

bool ACECharacter::TickCombatSearch(float DeltaSeconds, double Now, ACECharacter* Target)
{
	FCombatSearch& S = CombatSearch;
	if (!CVarCombatSearch.GetValueOnGameThread() || !IsTactician() || IsUsingFurniture())
	{
		S.Goal = FFormKey();
		return false;
	}
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = SearchData(*this);
	if (!Scripts || !Data) return false;
	UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
	if (!S.Goal.IsNull())
	{
		// Gone meanwhile (someone else took it), or too long getting there: forget it.
		const bool bGone = S.bDropped ? !(Ws && Ws->GetItems().Contains(S.Goal)) : Scripts->IsDisabled(S.Goal);
		if (bGone || Now > S.GiveUpAt || (S.bArmor && IsInPowerArmor()))
		{
			if (!bGone && Now > S.GiveUpAt) S.Unreachable.Add(S.Goal, Now + 60.0);
			S.Goal = FFormKey();
			return false;
		}
		const FVector Feet = GetActorLocation() - FVector(0.0, 0.0, GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
		if (FVector::Dist2D(Feet, S.At) <= 110.0 && FMath::Abs(Feet.Z - S.At.Z) < 150.0)
		{
			const FFormKey Goal = S.Goal;
			S.Goal = FFormKey();
			if (S.bArmor)
			{
				if (SearchLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: gets into power armour %s mid-fight"), *GetScriptReference().ToString(), *Goal.ToString());
				ActivateForPackage(Goal);
			}
			else
			{
				// Picked up and drawn.
				int32 Count = 1;
				if (S.bDropped && Ws)
				{
					Count = FMath::Max(1, Scripts->GetDroppedCount(Goal));
					Ws->HostRemove(Goal);
				}
				else Scripts->SetEnabled(Goal, false);
				AddItem(S.Base, Count);
				PlayItemSound(S.Base, true);
				KnowWeapons();
				if (SearchLog()) UE_LOG(LogCEWorld, Log, TEXT("Combat %s: picks up %s (%s) mid-fight"), *GetScriptReference().ToString(), *S.Base.ToString(), *Goal.ToString());
			}
			return true;
		}
		// On its way: a route there, followed (bumping along straight if there's none).
		if (Now >= ChaseRepathAt || !Tactics.Path.IsValidIndex(Tactics.PathIndex))
		{
			ChaseRepathAt = Now + 1.0;
			HeadFor(S.At, Now);
		}
		if (!StepAlong()) AddMovementInput((S.At - GetActorLocation()).GetSafeNormal2D(), 1.f);
		return true;
	}
	if (Now < S.NextLook) return false;
	S.NextLook = Now + FMath::FRandRange(2.5f, 4.f);
	const FSearchRules Rules = ReadRules(*Data);
	KnowWeapons();
	// Who it is: a settler, someone hostile to the players, in a settlement.
	bool bSettler = false;
	for (const FFactionInfo& F : CurrentFactions()) bSettler |= F.EditorId == TEXT("WorkshopNPCFaction");
	bool bHostile = false;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		if (const ACECharacter* Player = It->IsValid() ? Cast<ACECharacter>((*It)->GetPawn()) : nullptr) bHostile |= IsHostileTo(*Player);
	}
	const bool bInSettlement = Ws && Ws->FindWorkshopAt(GetActorLocation()) != nullptr;
	const bool bWantWeapon = !Tactics.bHasRanged && !Tactics.bHasMelee && !(Rules.bWeaponSkipHostile && bHostile)
		&& !(Rules.bWeaponSkipNonSettlers && !bSettler) && !(Rules.bWeaponNotInSettlement && bInSettlement);
	const FString& Race = EditorIdOf(Appearance.Race.ToKey());
	const bool bWantArmor = !IsInPowerArmor() && (Race == TEXT("HumanRace") || Race == TEXT("GhoulRace")) && !(Rules.bArmorSkipHostile && bHostile)
		&& !(Rules.bArmorSkipNonSettlers && !bSettler) && !(Rules.bArmorNotInSettlement && bInSettlement);
	if (SearchLog())
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Combat %s: looks about (wants a weapon %d, power armour %d; settler %d, hostile %d, in a settlement %d, race %s)"),
			*GetScriptReference().ToString(), bWantWeapon ? 1 : 0, bWantArmor ? 1 : 0, bSettler ? 1 : 0, bHostile ? 1 : 0, bInSettlement ? 1 : 0, *Race);
	}
	if (!bWantWeapon && !bWantArmor) return false;
	// Not if the foe is right on it: nothing to be gained running past them.
	const double FoeDistance = Target ? FVector::Dist2D(Target->GetActorLocation(), GetActorLocation()) : 1e9;
	double Best = TNumericLimits<double>::Max();
	auto Consider = [&](const FFormKey& Reference, const FFormKey& Base, const FVector& At, bool bArmor, bool bDropped)
	{
		if (const double* Until = S.Unreachable.Find(Reference); Until && Now < *Until) return;
		const double D = FVector::Dist(At, GetActorLocation());
		// Nearer it than the foe is (or the foe well away), and the nearest such.
		if (D >= Best || (Target && FVector::Dist2D(At, Target->GetActorLocation()) < D * 0.5 && FoeDistance < 1500.0)) return;
		Best = D;
		S.Goal = Reference;
		S.Base = Base;
		S.At = At;
		S.bArmor = bArmor;
		S.bDropped = bDropped;
	};
	TArray<FFormKey> Taken;
	if (bWantArmor)
	{
		// (Frames someone is in are gone from the world.)
		const double Radius = CVarArmorSearchRadius.GetValueOnGameThread();
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
		{
			for (const ACECellActor::FUsable& U : It->FindUsables(GetActorLocation(), Radius))
			{
				if (U.BaseType == CEData::MakeTag("FURN") && CEWorld::IsPowerArmorFurniture(*Data, U.Base) && SearchLog())
				{
					UE_LOG(LogCEWorld, Verbose, TEXT("Combat %s: frame %s %.0f cm off%s"), *GetScriptReference().ToString(), *U.Reference.ToString(),
						FVector::Dist(U.Transform.GetLocation(), GetActorLocation()), Scripts->IsDisabled(U.Reference) ? TEXT(" (disabled)") : TEXT(""));
				}
				if (U.BaseType == CEData::MakeTag("FURN") && !Scripts->IsDisabled(U.Reference) && CEWorld::IsPowerArmorFurniture(*Data, U.Base))
				{
					Consider(U.Reference, U.Base, U.Transform.GetLocation(), true, false);
				}
			}
		}
	}
	// Made or moved by scripts since the cells loaded (a frame someone stepped out of, a gun put down).
	if (bWantArmor || bWantWeapon)
	{
		const double ArmorRadius = CVarArmorSearchRadius.GetValueOnGameThread(), WeaponRadius = CVarWeaponSearchRadius.GetValueOnGameThread();
		const float MaxWeight = Appearance.bFemale ? Rules.MaxWeightFemale : Rules.MaxWeightMale;
		Scripts->ForEachLooseReference([&](const FFormKey& Reference, const FFormKey& Base, const FPlacement& Placement)
		{
			const FVector At = Scripts->ToUnrealAt(Reference, Placement.Position); // (in its own area: others are far)
			const double D = FVector::Dist(At, GetActorLocation());
			if (D > FMath::Max(ArmorRadius, WeaponRadius)) return;
			FRecordData R;
			FString Error;
			if (!Data->GetDatabase().Read(Base, R, Error)) return;
			if (bWantArmor && D <= ArmorRadius && R.Type == CEData::MakeTag("FURN") && CEWorld::IsPowerArmorFurniture(*Data, Base)) Consider(Reference, Base, At, true, false);
			else if (bWantWeapon && D <= WeaponRadius && R.Type == CEData::MakeTag("WEAP"))
			{
				CEWorld::FCEWeaponUse Use;
				if (CEWorld::DescribeWeaponUse(*Data, Base, Use) && !Use.bThrown && !Use.Info.bNonPlayable && (MaxWeight < 0.f || Use.Info.Weight <= MaxWeight)) Consider(Reference, Base, At, false, false);
			}
		});
	}
	if (bWantWeapon && S.Goal.IsNull())
	{
		const double Radius = CVarWeaponSearchRadius.GetValueOnGameThread();
		const float MaxWeight = Appearance.bFemale ? Rules.MaxWeightFemale : Rules.MaxWeightMale;
		auto Usable = [&](const FFormKey& Base)
		{
			CEWorld::FCEWeaponUse Use;
			if (!CEWorld::DescribeWeaponUse(*Data, Base, Use) || Use.bThrown || Use.Info.Animation == EWeaponAnimation::Mine || Use.Info.bNonPlayable) return false;
			return MaxWeight < 0.f || Use.Info.Weight <= MaxWeight;
		};
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
		{
			for (const ACECellActor::FUsable& U : It->FindPlacedOfType(GetActorLocation(), Radius, CEData::MakeTag("WEAP")))
			{
				if (Usable(U.Base)) Consider(U.Reference, U.Base, U.Transform.GetLocation(), false, false);
			}
		}
		// Dropped ones (the mod's "from workshop": what a settlement holds, so not those when it says so).
		if (Ws && !Rules.bWeaponNotFromWorkshop)
		{
			for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Ws->GetItems())
			{
				if (!Pair.Value.Workbench.IsNull() || Scripts->GetDroppedCount(Pair.Key) <= 0 || Ws->TypeOf(Pair.Value.Base) != CEData::MakeTag("WEAP")) continue;
				const FVector At = CEWorld::ToUnrealPosition(Pair.Value.Placement.Position);
				if (FVector::Dist(At, GetActorLocation()) <= Radius && Usable(Pair.Value.Base)) Consider(Pair.Key, Pair.Value.Base, At, false, true);
			}
		}
	}
	if (S.Goal.IsNull()) return false;
	S.GiveUpAt = Now + 12.0;
	Tactics.Path.Reset();
	ChaseRepathAt = 0.0;
	if (SearchLog())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Combat %s: goes for %s %s (%s) %.0f cm off"), *GetScriptReference().ToString(), S.bArmor ? TEXT("power armour") : TEXT("a weapon"),
			*S.Goal.ToString(), *EditorIdOf(S.Base), Best);
	}
	return true;
}

bool ACECharacter::TakeForPackage(const FFormKey& Reference)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (Reference.IsNull() || bDead || !Scripts) return false;
	UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
	const bool bDropped = Ws && Ws->GetItems().Contains(Reference);
	if (!bDropped && Scripts->IsDisabled(Reference)) return false;
	FTransform Where;
	FFormKey Base;
	uint32 Type = 0;
	if (!FindPackageReference(Reference, Where, &Base, &Type) || Base.IsNull()) return false;
	// Things that go in a pocket; not furniture, doors, people.
	static const uint32 Items[] = { CEData::MakeTag("WEAP"), CEData::MakeTag("ARMO"), CEData::MakeTag("MISC"), CEData::MakeTag("ALCH"),
		CEData::MakeTag("AMMO"), CEData::MakeTag("BOOK"), CEData::MakeTag("KEYM"), CEData::MakeTag("NOTE"), CEData::MakeTag("INGR") };
	bool bItem = false;
	for (const uint32 T : Items) bItem |= Type == T;
	if (!bItem) return false;
	int32 Count = 1;
	if (bDropped)
	{
		Count = FMath::Max(1, Scripts->GetDroppedCount(Reference));
		Ws->HostRemove(Reference);
	}
	else Scripts->SetEnabled(Reference, false);
	AddItem(Base, Count);
	PlayItemSound(Base, true);
	if (Type == CEData::MakeTag("WEAP")) KnowWeapons();
	UE_LOG(LogCEWorld, Log, TEXT("AI %s: acquires %d x %s (%s)"), *GetScriptReference().ToString(), Count, *Base.ToString(), *Reference.ToString());
	return true;
}
