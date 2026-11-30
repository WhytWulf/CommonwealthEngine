// SPDX-License-Identifier: MIT
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeLock.h"

static TAutoConsoleVariable<int32> CVarDifficulty(TEXT("ce.Difficulty"), 2,
	TEXT("The difficulty (0 very easy, 1 easy, 2 normal, 3 hard, 4 very hard, 5 survival): damage the player deals and takes ")
	TEXT("(the game settings fDiffMultHPByPC* / fDiffMultHPToPC*), and Game.GetDifficulty."));

FFormKey CEWorld::PhysicalDamageType()
{
	return FFormKey(FName(TEXT("Fallout4.esm")), 0x060A87);
}

CEWorld::FCEDamageTypeInfo CEWorld::DescribeDamageType(const FCEGameData& Data, const FFormKey& InType)
{
	const FFormKey Type = InType.IsNull() ? PhysicalDamageType() : InType;
	static FCriticalSection Lock;
	static TMap<TPair<const FCEGameData*, FFormKey>, FCEDamageTypeInfo> Known;
	FScopeLock Guard(&Lock);
	const TPair<const FCEGameData*, FFormKey> Key(&Data, Type);
	if (const FCEDamageTypeInfo* Found = Known.Find(Key)) return *Found;
	FCEDamageTypeInfo Info;
	Info.Type = Type;
	Info.Resistance = FFormKey(FName(TEXT("Fallout4.esm")), 0x2E3); // DamageResist
	FRecordData R;
	FString Error;
	if (Data.GetDatabase().Read(Type, R, Error) && R.Type == CEData::MakeTag("DMGT"))
	{
		// DNAM: (actor value, spell) pairs; older forms (and the base game's) give the value as an index into the
		// game's actor values, which start at 0x2BC (index 39 = 0x2E3, DamageResist).
		uint32 Value = 0;
		if (R.Read(CEData::MakeTag("DNAM"), 0, Value) && Value)
		{
			Info.Resistance = Value < 0x200 ? FFormKey(FName(TEXT("Fallout4.esm")), 0x2BC + Value) : R.ResolveFormId(Value);
		}
		const FString Id = R.GetString(CEData::MakeTag("EDID"));
		static const TPair<const TCHAR*, const TCHAR*> Names[] = {
			{ TEXT("dtPhysical"), TEXT("Physical") }, { TEXT("dtEnergy"), TEXT("Energy") }, { TEXT("dtFire"), TEXT("Fire") },
			{ TEXT("dtCryo"), TEXT("Frost") }, { TEXT("dtPoison"), TEXT("Poison") }, { TEXT("dtElectrical"), TEXT("Shock") },
			{ TEXT("dtRadiationExposure"), TEXT("Rads") }, { TEXT("dtRadiationIngestion"), TEXT("Rads") } };
		for (const TPair<const TCHAR*, const TCHAR*>& N : Names)
		{
			if (Id.Equals(N.Key, ESearchCase::IgnoreCase)) Info.SettingName = N.Value;
		}
		Info.bRadiation = Id.StartsWith(TEXT("dtRadiation"), ESearchCase::IgnoreCase);
	}
	Known.Add(Key, Info);
	return Info;
}

float CEWorld::ResistedDamage(float Damage, float Resistance, const FCEResistCurve& Curve)
{
	if (Damage <= 0.f) return 0.f;
	if (Resistance <= 0.f || Curve.Factor <= 0.f) return Damage;
	const float Through = FMath::Pow(Damage * Curve.Factor / Resistance, Curve.Exponent);
	const float Kept = FMath::Clamp(Through, 1.f - Curve.MaxReduction, 1.f - Curve.MinReduction);
	return Damage * Kept;
}

TArray<TPair<FFormKey, float>> CEWorld::WeaponDamageByType(const FItemRecordInfo& Weapon)
{
	TArray<TPair<FFormKey, float>> Out;
	if (Weapon.Damage > 0) Out.Emplace(PhysicalDamageType(), float(Weapon.Damage));
	for (const TPair<FFormKey, int32>& T : Weapon.DamageTypes)
	{
		if (T.Value <= 0) continue;
		if (TPair<FFormKey, float>* Same = Out.FindByPredicate([&](const TPair<FFormKey, float>& O) { return O.Key == T.Key; })) Same->Value += float(T.Value);
		else Out.Emplace(T.Key, float(T.Value));
	}
	return Out;
}

float CEWorld::WornResistance(const FCEGameData& Data, TConstArrayView<FFormKey> Worn, const FFormKey& InType)
{
	const FFormKey Type = InType.IsNull() ? PhysicalDamageType() : InType;
	float Total = 0.f;
	for (const FFormKey& Item : Worn)
	{
		FItemRecordInfo Info;
		if (!ReadItem(Data, Item, Info) || Info.Kind != EItemKind::Apparel) continue;
		ApplyArmorMods(Data, Info);
		if (Type == PhysicalDamageType()) Total += float(Info.ArmorRating);
		for (const TPair<FFormKey, int32>& T : Info.DamageTypes) if (T.Key == Type) Total += float(T.Value);
	}
	return Total;
}

int32 CEWorld::GetDifficulty()
{
	return FMath::Clamp(CVarDifficulty.GetValueOnAnyThread(), 0, 6);
}

const TCHAR* CEWorld::DifficultySuffix(int32 Difficulty)
{
	static const TCHAR* Suffixes[] = { TEXT("VE"), TEXT("E"), TEXT("N"), TEXT("H"), TEXT("VH"), TEXT("SV"), TEXT("TSV") };
	return Suffixes[FMath::Clamp(Difficulty, 0, 6)];
}

bool CEWorld::BuiltInGameSetting(const FString& Name, float& Out)
{
	for (const bool bBy : { true, false })
	{
		const FString Prefix = bBy ? TEXT("fDiffMultHPByPC") : TEXT("fDiffMultHPToPC");
		if (!Name.StartsWith(Prefix, ESearchCase::IgnoreCase)) continue;
		const FString Suffix = Name.Mid(Prefix.Len());
		for (int32 d = 0; d <= 6; ++d)
		{
			if (Suffix.Equals(DifficultySuffix(d), ESearchCase::IgnoreCase)) { Out = DefaultDifficultyMult(d, bBy); return true; }
		}
	}
	return false;
}

float CEWorld::DefaultDifficultyMult(int32 Difficulty, bool bByPlayer)
{
	static const float ByPlayer[] = { 2.f, 1.5f, 1.f, 0.75f, 0.5f, 0.5f, 1.f };
	static const float ToPlayer[] = { 0.5f, 0.75f, 1.f, 1.5f, 2.f, 2.f, 1.f };
	const int32 D = FMath::Clamp(Difficulty, 0, 6);
	return bByPlayer ? ByPlayer[D] : ToPlayer[D];
}

float CEWorld::FCEEquipmentEffects::ValueOf(const FFormKey& Value) const
{
	float Sum = 0.f;
	for (const TPair<FFormKey, float>& V : Values) if (V.Key == Value) Sum += V.Value;
	return Sum;
}

float CEWorld::FCEEquipmentEffects::ResistanceTo(const FFormKey& InType) const
{
	const FFormKey Type = InType.IsNull() ? PhysicalDamageType() : InType;
	float Sum = 0.f;
	for (const TPair<FFormKey, float>& R : Resistances) if (R.Key == Type) Sum += R.Value;
	return Sum;
}

TArray<FFormKey> CEWorld::EnchantmentPerks(const FCEGameData& Data, const FFormKey& Enchantment)
{
	static FCriticalSection Lock;
	static TMap<TPair<const FCEGameData*, FFormKey>, TArray<FFormKey>> Known;
	FScopeLock Guard(&Lock);
	const TPair<const FCEGameData*, FFormKey> Key(&Data, Enchantment);
	if (const TArray<FFormKey>* Found = Known.Find(Key)) return *Found;
	TArray<FFormKey> Perks;
	FRecordData R;
	FString Error;
	FSpellInfo Spell;
	if (Data.GetDatabase().Read(Enchantment, R, Error) && CEData::DecodeSpell(R, Spell))
	{
		for (const FEffectItem& E : Spell.Effects)
		{
			FRecordData ER;
			FMagicEffectInfo Effect;
			if (Data.GetDatabase().Read(E.Effect, ER, Error) && CEData::DecodeMagicEffect(ER, Effect) && !Effect.Perk.IsNull()) Perks.AddUnique(Effect.Perk);
		}
	}
	Known.Add(Key, Perks);
	return Perks;
}

void CEWorld::AddEquipmentEffects(const FCEGameData& Data, const FItemRecordInfo& Item, FCEEquipmentEffects& Out)
{
	for (const FFormKey& K : Item.Keywords) Out.Keywords.AddUnique(K);
	Out.Values.Append(Item.ActorValues);
	for (const FFormKey& Ench : Item.Enchantments) for (const FFormKey& Perk : EnchantmentPerks(Data, Ench)) Out.Perks.Add(Perk);
	if (Item.Kind != EItemKind::Apparel) return;
	if (Item.ArmorRating > 0) Out.Resistances.Emplace(PhysicalDamageType(), float(Item.ArmorRating));
	for (const TPair<FFormKey, int32>& T : Item.DamageTypes) Out.Resistances.Emplace(T.Key, float(T.Value));
}
