// SPDX-License-Identifier: MIT
#include "CEData/CombatRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

using CEData::MakeTag;

namespace
{
	FFormKey FormAt(const FRecordData& R, TConstArrayView<uint8> B, int32 Offset)
	{
		uint32 Id = 0;
		if (Offset + 4 > B.Num()) return FFormKey();
		FMemory::Memcpy(&Id, B.GetData() + Offset, 4);
		return Id ? R.ResolveFormId(Id) : FFormKey();
	}

	template <typename T>
	T At(TConstArrayView<uint8> B, int32 Offset, T Default)
	{
		if (Offset + int32(sizeof(T)) > B.Num()) return Default;
		T V;
		FMemory::Memcpy(&V, B.GetData() + Offset, sizeof(T));
		return V;
	}

	void ReadValues(const FRecordData& R, TArray<TPair<FFormKey, float>>& Out)
	{
		const TConstArrayView<uint8> B = R.Get(MakeTag("PRPS"));
		for (int32 o = 0; o + 8 <= B.Num(); o += 8)
		{
			const FFormKey AV = FormAt(R, B, o);
			if (!AV.IsNull()) Out.Add({ AV, At<float>(B, o + 4, 0.f) });
		}
	}

	/** ATKD fields, each followed by its ATKE event name. */
	void ReadAttacks(const FRecordData& R, TArray<FActorAttack>& Out)
	{
		FActorAttack* Last = nullptr;
		const uint32 Atkd = MakeTag("ATKD"), Atke = MakeTag("ATKE");
		for (const FRecordData::FField& F : R.Fields)
		{
			const TConstArrayView<uint8> B(R.Data.GetData() + F.Offset, F.Size);
			if (F.Tag == Atkd)
			{
				FActorAttack& A = Out.AddDefaulted_GetRef();
				A.DamageMult = At<float>(B, 0, 1.f);
				A.Chance = At<float>(B, 4, 1.f);
				A.Spell = FormAt(R, B, 8);
				A.Flags = At<uint32>(B, 12, 0);
				A.AttackAngle = At<float>(B, 16, 0.f);
				A.StrikeAngle = At<float>(B, 20, 35.f);
				A.Stagger = At<float>(B, 24, 0.f);
				A.AttackType = FormAt(R, B, 28);
				A.Knockdown = At<float>(B, 32, 0.f);
				A.RecoveryTime = At<float>(B, 36, 1.f);
				Last = &A;
			}
			else if (F.Tag == Atke && Last && B.Num() > 0)
			{
				Last->Event = FString(UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(B.GetData()))).Left(B.Num());
				Last = nullptr;
			}
		}
		Out.RemoveAll([](const FActorAttack& A) { return A.Event.IsEmpty(); });
	}
}

bool CEData::DecodeNpcCombat(const FRecordData& R, FNpcCombatInfo& Out)
{
	if (R.Type != MakeTag("NPC_")) return false;
	Out = FNpcCombatInfo();
	// ACBS: flags, XP offset, level.
	const TConstArrayView<uint8> Acbs = R.Get(MakeTag("ACBS"));
	const uint32 Flags = At<uint32>(Acbs, 0, 0);
	Out.bEssential = (Flags & 0x2) != 0;
	Out.bPcLevelMult = (Flags & 0x80) != 0;
	Out.bProtected = (Flags & 0x800) != 0;
	Out.Level = At<int16>(Acbs, 6, 1);
	// AIDT: aggression, confidence, energy, morality, mood, assistance, aggro radius behaviour, -, then the radii.
	const TConstArrayView<uint8> Ai = R.Get(MakeTag("AIDT"));
	Out.Aggression = At<uint8>(Ai, 0, 0);
	Out.Confidence = At<uint8>(Ai, 1, 2);
	Out.Assistance = At<uint8>(Ai, 5, 0);
	Out.bAggroRadius = At<uint8>(Ai, 6, 0) != 0;
	Out.WarnRadius = At<uint32>(Ai, 8, 0);
	Out.WarnAttackRadius = At<uint32>(Ai, 12, 0);
	Out.AttackRadius = At<uint32>(Ai, 16, 0);
	// SNAM: one per faction (form, rank).
	for (int32 i = 0; i < R.Count(MakeTag("SNAM")); ++i)
	{
		const TConstArrayView<uint8> B = R.Get(MakeTag("SNAM"), i);
		const FFormKey Faction = FormAt(R, B, 0);
		if (!Faction.IsNull()) Out.Factions.Add({ Faction, At<int8>(B, 4, 0) });
	}
	Out.CrimeFaction = R.GetFormKey(MakeTag("CRIF"));
	ReadValues(R, Out.Values);
	Out.CalculatedHealth = At<uint16>(R.Get(MakeTag("DNAM")), 0, 0);
	Out.Race = R.GetFormKey(MakeTag("RNAM"));
	Out.AttackRace = R.GetFormKey(MakeTag("ATKR"));
	ReadAttacks(R, Out.Attacks);
	return true;
}

bool CEData::DecodeRaceCombat(const FRecordData& R, FRaceCombatInfo& Out)
{
	if (R.Type != MakeTag("RACE")) return false;
	Out = FRaceCombatInfo();
	Out.UnarmedWeapon = R.GetFormKey(MakeTag("UNWP"));
	ReadAttacks(R, Out.Attacks);
	ReadValues(R, Out.Values);
	Out.BodyPartData = R.GetFormKey(MakeTag("GNAM"));
	return true;
}

bool CEData::DecodeBodyParts(const FRecordData& R, TArray<FBodyPartInfo>& Out)
{
	if (R.Type != MakeTag("BPTD")) return false;
	Out.Reset();
	// Each part: BPTN (name), BPNN (node), BPNT (VATS target), BPND (its data), in that order.
	const int32 Count = FMath::Min(R.Count(MakeTag("BPNN")), R.Count(MakeTag("BPND")));
	for (int32 i = 0; i < Count; ++i)
	{
		FBodyPartInfo& P = Out.AddDefaulted_GetRef();
		const TConstArrayView<uint8> Name = R.Get(MakeTag("BPNN"), i);
		for (const uint8 Ch : Name) { if (!Ch) break; P.Node.AppendChar(TCHAR(Ch)); }
		const TConstArrayView<uint8> B = R.Get(MakeTag("BPND"), i);
		P.DamageMult = At<float>(B, 0, 1.f);
		P.Flags = At<uint8>(B, 64, 0);
		P.PartType = At<uint8>(B, 65, 0);
		P.HealthPercent = At<uint8>(B, 66, 0);
		P.Condition = FormAt(R, B, 67);
		P.ExplodeDebris = FormAt(R, B, 4);
		P.ExplodeExplosion = FormAt(R, B, 8);
		P.ExplodeDebrisScale = At<float>(B, 12, 1.f);
		P.SeverDebris = FormAt(R, B, 16);
		P.SeverExplosion = FormAt(R, B, 20);
		P.SeverDebrisScale = At<float>(B, 24, 1.f);
		P.ExplodeChance = At<uint8>(B, 72, 0);
		P.NonLethalChance = At<uint8>(B, 73, 0);
		if (i < R.Count(MakeTag("NAM1")))
		{
			for (const uint8 Ch : R.Get(MakeTag("NAM1"), i)) { if (!Ch) break; P.GoreModel.AppendChar(TCHAR(Ch)); }
		}
	}
	return true;
}

bool CEData::DecodeDebris(const FRecordData& R, TArray<TPair<uint8, FString>>& Out)
{
	if (R.Type != MakeTag("DEBR")) return false;
	Out.Reset();
	for (int32 i = 0; i < R.Count(MakeTag("DATA")); ++i)
	{
		const TConstArrayView<uint8> B = R.Get(MakeTag("DATA"), i);
		if (B.Num() < 3) continue;
		FString Model;
		for (int32 c = 1; c < B.Num() && B[c]; ++c) Model.AppendChar(TCHAR(B[c]));
		if (!Model.IsEmpty()) Out.Emplace(B[0], Model);
	}
	return true;
}

bool CEData::DecodeFaction(const FRecordData& R, FFactionInfo& Out)
{
	if (R.Type != MakeTag("FACT")) return false;
	Out = FFactionInfo();
	Out.Form = R.Form;
	Out.EditorId = R.GetString(MakeTag("EDID"));
	// XNAM: faction, modifier, reaction.
	for (int32 i = 0; i < R.Count(MakeTag("XNAM")); ++i)
	{
		const TConstArrayView<uint8> B = R.Get(MakeTag("XNAM"), i);
		const FFormKey Other = FormAt(R, B, 0);
		if (!Other.IsNull()) Out.Relations.Add({ Other, EFactionReaction(FMath::Min<uint32>(At<uint32>(B, 8, 0), 3)) });
	}
	Out.Flags = At<uint32>(R.Get(MakeTag("DATA")), 0, 0);
	// CRVA: arrest, attack on sight (bytes), murder, assault, trespass, pickpocket, -, (u16s), steal multiplier (float), escape.
	const TConstArrayView<uint8> Crime = R.Get(MakeTag("CRVA"));
	Out.bArrest = At<uint8>(Crime, 0, 0) != 0;
	Out.bAttackOnSight = At<uint8>(Crime, 1, 0) != 0;
	Out.MurderGold = At<uint16>(Crime, 2, 0);
	Out.AssaultGold = At<uint16>(Crime, 4, 0);
	Out.TrespassGold = At<uint16>(Crime, 6, 0);
	Out.PickpocketGold = At<uint16>(Crime, 8, 0);
	Out.StealMult = At<float>(Crime, 12, 0.f);
	Out.EscapeGold = At<uint16>(Crime, 16, 0);
	return true;
}

bool CEData::DecodeOwnership(const FRecordData& R, FFormKey& OutOwner, bool& bOutNoCrime)
{
	// XOWN: owner, (a u32), flags (bit 0: no crime).
	const TConstArrayView<uint8> B = R.Get(MakeTag("XOWN"));
	OutOwner = B.Num() >= 4 ? FormAt(R, B, 0) : FFormKey();
	bOutNoCrime = (At<uint8>(B, 8, 0) & 1) != 0;
	return !OutOwner.IsNull();
}

float CEData::FindValue(const TArray<TPair<FFormKey, float>>& Values, const FFormKey& Value, float Default)
{
	for (const TPair<FFormKey, float>& V : Values) if (V.Key == Value) return V.Value;
	return Default;
}
