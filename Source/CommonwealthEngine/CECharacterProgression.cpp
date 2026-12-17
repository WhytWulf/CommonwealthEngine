// SPDX-License-Identifier: MIT
// Players' progression, the server's: experience, levels, perk points, perks taken, S.P.E.C.I.A.L. raised. Each player
// has their own; the host's is also the scripts' player's (their AddPerk, HasPerk and GetLevel reach it here, through
// the hooks the game mode sets).
#include "CECharacter.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "Engine/World.h"
#include "CEData/Conditions.h"
#include "CECombatSetup.h"
#include "CEData/PerkRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEGameData.h"

namespace
{
	/** Strength .. Luck (actor values). */
	constexpr uint32 FirstSpecial = 0x2C2;
	bool IsSpecial(const FFormKey& Value, int32& OutIndex)
	{
		if (Value.Plugin != FName(TEXT("Fallout4.esm")) || Value.LocalId < FirstSpecial || Value.LocalId > FirstSpecial + 6) return false;
		OutIndex = int32(Value.LocalId - FirstSpecial);
		return true;
	}
	/** The game's player (NPC_), whose PRKR are every player's own base perks. */
	const FFormKey ProgressionPlayerBase(FName(TEXT("Fallout4.esm")), 0x7);
}

TSet<FFormKey> ACECharacter::GetPerkSet() const
{
	TSet<FFormKey> Out;
	for (const FCEFormRef& P : Progression.Perks) Out.Add(P.ToKey());
	return Out;
}

int32 ACECharacter::XPForLevel(int32 Level, const UCEScriptSubsystem* Scripts)
{
	const float Base = Scripts ? Scripts->GetGameSettingFloat(TEXT("iXPBase"), 200.f) : 200.f;
	const float Bump = Scripts ? Scripts->GetGameSettingFloat(TEXT("iXPBumpBase"), 75.f) : 75.f;
	const int64 N = FMath::Max(0, Level - 1);
	return int32(FMath::Min<int64>(MAX_int32, int64(N * Base + Bump * N * (N - 1) / 2)));
}

TOptional<float> ACECharacter::OwnConditionValue(const FCondition& C) const
{
	int32 Index = 0;
	switch (C.Function)
	{
	case 14: case 277: // GetValue, GetBaseValue: S.P.E.C.I.A.L.
		if (IsSpecial(C.Param1Form, Index)) return float(Special.IsValidIndex(Index) ? Special[Index] : 1);
		return CombatConditionValue(C);
	case 80: return float(Progression.Level); // GetLevel
	case 448: return (GetPerkSet().Contains(C.Param1Form) || GetEquipmentEffects().Perks.Contains(C.Param1Form)) ? 1.f : 0.f; // HasPerk
	default: return CombatConditionValue(C);
	}
}

float ACECharacter::ApplyPerks(uint8 EntryPoint, float Value, TConstArrayView<FFormKey> Tabs, const TArray<FFormKey>* WeaponKeywords) const
{
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return Value;
	TWeakObjectPtr<const ACECharacter> Self(this);
	// The weapon's instance (its mods' keywords: a pipe gun made a rifle, a legendary's) for conditions on it.
	TFunction<TOptional<float>(int32, const FCondition&)> TabValue;
	if (WeaponKeywords)
	{
		// The weapon's tab: the subject that is a WEAP record (the others are references: attacker, target).
		int32 WeaponTab = INDEX_NONE;
		for (int32 i = 0; i < Tabs.Num() && WeaponTab == INDEX_NONE; ++i)
		{
			FRecordData R;
			if (!Tabs[i].IsNull() && Scripts->ReadRecord(Tabs[i], R) && R.Type == CEData::MakeTag("WEAP")) WeaponTab = i + 1;
		}
		if (WeaponTab != INDEX_NONE)
		{
			const TArray<FFormKey> Keywords = *WeaponKeywords;
			TabValue = [Keywords, WeaponTab](int32 Tab, const FCondition& C) -> TOptional<float>
			{
				if (Tab != WeaponTab || (C.Function != 560 && C.Function != 682)) return TOptional<float>();
				return Keywords.Contains(C.Param1Form) ? 1.f : 0.f;
			};
		}
	}
	// Its perks: the player's taken ones, an NPC's record's and scripts'; and what its equipment gives (legendaries).
	TSet<FFormKey> Perks = IsNpc() ? Scripts->GetPerks(GetScriptReference()) : GetPerkSet();
	if (IsNpc() && CombatSetup) Perks.Append(CombatSetup->Perks);
	Perks.Append(GetEquipmentEffects().Perks);
	if (Perks.IsEmpty()) return Value;
	const FFormKey PerkOwner = IsNpc() ? GetScriptReference() : UCEScriptSubsystem::PlayerReference();
	return Scripts->ApplyPerkEntryPoint(PerkOwner, Perks, EntryPoint, Value, Tabs,
		[Self](const FCondition& C) { return Self.IsValid() ? Self->OwnConditionValue(C) : TOptional<float>(); }, TabValue);
}

bool ACECharacter::PerkRequirementsMet(const FFormKey& Rank, FString* WhyNot) const
{
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FPerkRecord* Record = Scripts ? Scripts->GetPerkRecord(Rank) : nullptr;
	if (!Record) { if (WhyNot) *WhyNot = TEXT("not a perk"); return false; }
	if (Progression.Level < Record->Level)
	{
		if (WhyNot) *WhyNot = FString::Printf(TEXT("level %d"), int32(Record->Level));
		return false;
	}
	TWeakObjectPtr<const ACECharacter> Self(this);
	// (Conditions this engine can't answer don't stand in the way: the chart asks for S.P.E.C.I.A.L., levels, perks.)
	if (!Scripts->OwnerConditionsHold(Record->Conditions, UCEScriptSubsystem::PlayerReference(), true,
		[Self](const FCondition& C) { return Self.IsValid() ? Self->OwnConditionValue(C) : TOptional<float>(); }))
	{
		if (WhyNot) *WhyNot = TEXT("requirements not met");
		return false;
	}
	return true;
}

bool ACECharacter::TakePerk(const FFormKey& Head, FString& WhyNot)
{
	if (!HasAuthority() || IsNpc()) return false;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || !Scripts->GetPerkRecord(Head)) { WhyNot = TEXT("not a perk"); return false; }
	if (Progression.PerkPoints <= 0) { WhyNot = TEXT("no perk points"); return false; }
	// The first rank along the chain not yet held.
	const TSet<FFormKey> Held = GetPerkSet();
	FFormKey Rank = Head;
	for (int32 Depth = 0; Depth < 32 && !Rank.IsNull() && Held.Contains(Rank); ++Depth)
	{
		const FPerkRecord* R = Scripts->GetPerkRecord(Rank);
		Rank = R ? R->Next : FFormKey();
	}
	if (Rank.IsNull() || Held.Contains(Rank)) { WhyNot = TEXT("every rank is taken"); return false; }
	if (!PerkRequirementsMet(Rank, &WhyNot)) return false;
	--Progression.PerkPoints;
	Progression.Perks.Add(FCEFormRef(Rank));
	++ProgressionRevision;
	const FPerkRecord* Record = Scripts->GetPerkRecord(Rank);
	UE_LOG(LogCommonwealth, Log, TEXT("Perk taken: %s (%s), %d points left"), *Rank.ToString(), Record ? *Record->EditorId : TEXT(""), Progression.PerkPoints);
	// Abilities a rank grants: the scripts' spells on the player (the host's).
	UpdatePlayerHealth();
	return true;
}

bool ACECharacter::RaiseSpecial(int32 Index, FString& WhyNot)
{
	if (!HasAuthority() || IsNpc() || Index < 0 || Index > 6) return false;
	if (Progression.PerkPoints <= 0) { WhyNot = TEXT("no perk points"); return false; }
	TArray<uint8> Values = Special.Num() == 7 ? Special : TArray<uint8>({ 1, 1, 1, 1, 1, 1, 1 });
	if (Values[Index] >= 10) { WhyNot = TEXT("already 10"); return false; }
	++Values[Index];
	--Progression.PerkPoints;
	SetSpecial(Values);
	// The host's are the scripts' player's actor values too.
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const APlayerController* PC = Cast<APlayerController>(GetController());
	if (Scripts && PC && PC->IsLocalController())
	{
		Scripts->SetActorBaseValue(UCEScriptSubsystem::PlayerReference(), FFormKey(TEXT("Fallout4.esm"), FirstSpecial + Index), Values[Index]);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("S.P.E.C.I.A.L. %d raised to %d, %d points left"), Index, Values[Index], Progression.PerkPoints);
	return true;
}

void ACECharacter::ChangePerk(const FFormKey& Perk, bool bAdd)
{
	if (!HasAuthority() || Perk.IsNull()) return;
	const FCEFormRef Ref(Perk);
	if (bAdd) Progression.Perks.AddUnique(Ref);
	else Progression.Perks.Remove(Ref);
	++ProgressionRevision;
}

void ACECharacter::SeedProgression()
{
	if (!HasAuthority() || IsNpc() || Progression.bSeeded) return;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FRecordData R;
	if (!Scripts || !Scripts->GameData()) return; // (not loaded yet: next tick)
	Progression.bSeeded = true;
	if (Scripts->ReadRecord(ProgressionPlayerBase, R))
	{
		for (int32 i = 0; i < R.Count(CEData::MakeTag("PRKR")); ++i)
		{
			uint32 Id = 0;
			if (R.Read(CEData::MakeTag("PRKR"), 0, Id, i) && Id) Progression.Perks.AddUnique(FCEFormRef(R.ResolveFormId(Id)));
		}
	}
	++ProgressionRevision;
}

void ACECharacter::SetProgression(const FCEProgression& In)
{
	if (!HasAuthority()) return;
	Progression = In;
	Progression.Level = FMath::Max(1, Progression.Level);
	++ProgressionRevision;
	UpdatePlayerHealth();
}

namespace
{
	/** Perk points a level gives. PerkPointsPerLevel (pppl.dll): its pppl.ini's "level = points" lines (the closest
	 *  lower level's applies; fractions add up over the levels), 2 a level without one. Otherwise the game's one. */
	int32 PerkPointsForLevel(const FCEGameData* Data, int32 Level)
	{
		if (!Data || Level < 2 || !Data->HasF4sePlugin(TEXT("pppl.dll"))) return 1;
		TArray<TPair<int32, float>> Steps;
		for (const TPair<FString, FString>& Pair : Data->ReadF4sePluginIni(TEXT("pppl.ini")))
		{
			FString Key = Pair.Key;
			if (!Key.RemoveFromStart(TEXT("points.")) || !Key.IsNumeric()) continue;
			Steps.Emplace(FCString::Atoi(*Key), FMath::Clamp(FCString::Atof(*Pair.Value), 0.f, 255.f));
		}
		if (Steps.IsEmpty()) Steps.Emplace(2, 2.f);
		Steps.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Key < B.Key; });
		auto Total = [&Steps](int32 UpTo)
		{
			double Sum = 0.0;
			for (int32 L = 2; L <= UpTo; ++L)
			{
				float Rate = 0.f;
				for (const TPair<int32, float>& Step : Steps) if (Step.Key <= L) Rate = Step.Value;
				Sum += Rate;
			}
			return int32(FMath::FloorToDouble(Sum + 1e-6));
		};
		return Total(Level) - Total(Level - 1);
	}
}

int32 ACECharacter::AwardXP(float Amount, const ACECharacter* Victim)
{
	if (!HasAuthority() || IsNpc() || Amount <= 0.f) return 0;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	Amount = ApplyPerks(uint8(EPerkEntryPoint::ModExperience), Amount);
	if (Victim)
	{
		const FFormKey Tabs[] = { Victim->GetScriptReference() };
		Amount = ApplyPerks(uint8(EPerkEntryPoint::ModKillExperience), Amount, Tabs);
	}
	const int32 Gained = FMath::Max(0, FMath::RoundToInt(Amount));
	if (Gained <= 0) return 0;
	Progression.XP += Gained;
	int32 Levels = 0, PointsGained = 0;
	while (Progression.Level < 1000 && Progression.XP >= XPForLevel(Progression.Level + 1, Scripts))
	{
		++Progression.Level;
		const int32 Points = PerkPointsForLevel(Scripts ? Scripts->GameData().Get() : nullptr, Progression.Level);
		Progression.PerkPoints += Points;
		PointsGained += Points;
		++Levels;
	}
	if (PointsGained > 0 && Scripts) Scripts->NotifyPerkPointsGained(PointsGained);
	++ProgressionRevision;
	UE_LOG(LogCommonwealth, Log, TEXT("XP: +%d (%.0f), level %d, %d perk points"), Gained, Progression.XP, Progression.Level, Progression.PerkPoints);
	ACEPlayerController* PC = Cast<ACEPlayerController>(GetController());
	if (PC) PC->ClientXPGained(Gained, Levels > 0 ? Progression.Level : 0);
	if (Levels > 0) UpdatePlayerHealth();
	return Gained;
}

void ACECharacter::AddPerkPoints(int32 Points)
{
	if (!HasAuthority() || Points == 0) return;
	Progression.PerkPoints = FMath::Max(0, Progression.PerkPoints + Points);
	UE_LOG(LogCommonwealth, Log, TEXT("Perk points: %+d by a script, %d now"), Points, Progression.PerkPoints);
	if (Points > 0) if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->NotifyPerkPointsGained(Points);
}
