// SPDX-License-Identifier: MIT
// Item records' layouts as the game's data has them (field offsets cross-checked with xEdit's record definitions).
#include "CEData/ItemRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"

using CEData::MakeTag;

namespace
{
	FString ItemModelPath(const FRecordData& R, uint32 Tag)
	{
		const FString Path = R.GetString(Tag);
		return Path.IsEmpty() ? FString() : CEData::MeshDataPath(Path);
	}

	void ReadItemForms(const FRecordData& R, uint32 Tag, TArray<FFormKey>& Out)
	{
		const TConstArrayView<uint8> Bytes = R.Get(Tag);
		for (int32 At = 0; At + 4 <= Bytes.Num(); At += 4)
		{
			uint32 Id = 0;
			FMemory::Memcpy(&Id, Bytes.GetData() + At, 4);
			if (Id) Out.Add(R.ResolveFormId(Id));
		}
	}

	/** Value (int32) then weight (float): DATA of MISC, KEYM, BOOK, AMMO, NOTE. */
	void ItemValueWeight(const FRecordData& R, FItemRecordInfo& Out)
	{
		R.Read(MakeTag("DATA"), 0, Out.Value);
		R.Read(MakeTag("DATA"), 4, Out.Weight);
	}

	/**
	 * The object template's default combination (OBTS with its Default flag, else the first): its included mods.
	 * OBTS: include count, property count (u32 each), level min/max (u8 + pad each), parent index (s16), default (u8),
	 * keywords (u8 count + form ids), two u8, then includes of 7 bytes (mod, attach point, optional, don't use all).
	 */
	void ItemDefaultMods(const FRecordData& R, TArray<FFormKey>& Out)
	{
		const uint32 Tag = MakeTag("OBTS");
		int32 Chosen = INDEX_NONE;
		for (int32 i = 0; i < R.Count(Tag); ++i)
		{
			uint8 bDefault = 0;
			if (R.Read(Tag, 14, bDefault, i) && bDefault) { Chosen = i; break; }
		}
		if (Chosen == INDEX_NONE && R.Count(Tag) > 0) Chosen = 0;
		if (Chosen == INDEX_NONE) return;
		const TConstArrayView<uint8> B = R.Get(Tag, Chosen);
		uint32 Includes = 0;
		if (B.Num() < 18) return;
		FMemory::Memcpy(&Includes, B.GetData(), 4);
		const int32 Keywords = B[15];
		int64 At = 16 + int64(Keywords) * 4 + 2;
		for (uint32 i = 0; i < Includes && At + 7 <= B.Num(); ++i, At += 7)
		{
			uint32 Id = 0;
			FMemory::Memcpy(&Id, B.GetData() + At, 4);
			if (Id) Out.Add(R.ResolveFormId(Id));
		}
	}
}

bool CEData::IsItemType(uint32 Type)
{
	static const uint32 Types[] = { MakeTag("WEAP"), MakeTag("ARMO"), MakeTag("ALCH"), MakeTag("AMMO"), MakeTag("MISC"), MakeTag("NOTE"), MakeTag("KEYM"), MakeTag("BOOK") };
	for (const uint32 T : Types) if (T == Type) return true;
	return false;
}

bool CEData::DecodeItem(const FRecordData& R, FItemRecordInfo& Out)
{
	if (!IsItemType(R.Type)) return false;
	Out = FItemRecordInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Model = ItemModelPath(R, MakeTag("MODL"));
	Out.EquipType = R.GetFormKey(MakeTag("ETYP"));
	Out.PickUpSound = R.GetFormKey(MakeTag("YNAM"));
	Out.PutDownSound = R.GetFormKey(MakeTag("ZNAM"));
	ReadItemForms(R, MakeTag("KWDA"), Out.Keywords);
	const bool bNonPlayableFlag = (R.Flags & 0x4) != 0;
	if (R.Type == MakeTag("WEAP"))
	{
		Out.Kind = EItemKind::Weapon;
		Out.bNonPlayable = bNonPlayableFlag;
		Out.FirstPersonModel = ItemModelPath(R, MakeTag("MOD4"));
		const uint32 D = MakeTag("DNAM");
		Out.Ammo = R.GetFormKey(D, 0);
		R.Read(D, 4, Out.Speed);
		R.Read(D, 12, Out.Reach);
		R.Read(D, 16, Out.MinRange);
		R.Read(D, 20, Out.MaxRange);
		R.Read(D, 24, Out.AttackDelay);
		R.Read(D, 48, Out.WeaponFlags);
		uint16 Capacity = 0;
		if (R.Read(D, 52, Capacity)) Out.Capacity = Capacity;
		uint8 Animation = 0;
		if (R.Read(D, 54, Animation) && Animation <= uint8(EWeaponAnimation::Mine)) Out.Animation = EWeaponAnimation(Animation);
		R.Read(D, 59, Out.Weight);
		uint32 Value = 0;
		if (R.Read(D, 63, Value)) Out.Value = int32(Value);
		uint16 Damage = 0;
		if (R.Read(D, 67, Damage)) Out.Damage = Damage;
		// DAMA: (damage type, amount) pairs.
		const TConstArrayView<uint8> Typed = R.Get(MakeTag("DAMA"));
		for (int32 o = 0; o + 8 <= Typed.Num(); o += 8)
		{
			uint32 Amount = 0;
			FMemory::Memcpy(&Amount, Typed.GetData() + o + 4, 4);
			if (Amount < 100000) Out.TypedDamage += int32(Amount);
		}
		// FNAM: animation timings, then the projectile count (28) and the projectile it fires instead of its ammo's (29).
		if (const FFormKey Override = R.GetFormKey(MakeTag("FNAM"), 29); !Override.IsNull()) Out.Projectile = Override;
		// After the damage: sound level (4 bytes), then the sounds.
		Out.AttackSound = R.GetFormKey(D, 73);
		Out.Attack2DSound = R.GetFormKey(D, 77);
		Out.AttackLoopSound = R.GetFormKey(D, 81);
		Out.AttackFailSound = R.GetFormKey(D, 85);
		Out.EquipSound = R.GetFormKey(D, 93);
		Out.UnequipSound = R.GetFormKey(D, 97);
		if (Out.WeaponFlags & 0x100000) Out.bNonPlayable = true;
		ItemDefaultMods(R, Out.DefaultMods);
	}
	else if (R.Type == MakeTag("ARMO"))
	{
		Out.Kind = EItemKind::Apparel;
		Out.bNonPlayable = bNonPlayableFlag;
		Out.Model = ItemModelPath(R, MakeTag("MOD2"));
		if (Out.Model.IsEmpty()) Out.Model = ItemModelPath(R, MakeTag("MOD4"));
		R.Read(MakeTag("BOD2"), 0, Out.Slots);
		R.Read(MakeTag("DATA"), 0, Out.Value);
		R.Read(MakeTag("DATA"), 4, Out.Weight);
		uint16 Rating = 0;
		if (R.Read(MakeTag("FNAM"), 0, Rating)) Out.ArmorRating = Rating;
	}
	else if (R.Type == MakeTag("ALCH"))
	{
		Out.Kind = EItemKind::Aid;
		R.Read(MakeTag("DATA"), 0, Out.Weight);
		R.Read(MakeTag("ENIT"), 0, Out.Value);
	}
	else if (R.Type == MakeTag("AMMO"))
	{
		Out.Kind = EItemKind::Ammo;
		Out.bNonPlayable = bNonPlayableFlag;
		ItemValueWeight(R, Out);
		Out.Projectile = R.GetFormKey(MakeTag("DNAM"), 0);
	}
	else if (R.Type == MakeTag("MISC"))
	{
		// Things that break down into components are junk.
		Out.Kind = R.Get(MakeTag("CVPA")).Num() > 0 ? EItemKind::Junk : EItemKind::Misc;
		ItemValueWeight(R, Out);
	}
	else if (R.Type == MakeTag("NOTE"))
	{
		Out.Kind = EItemKind::Note;
		ItemValueWeight(R, Out);
	}
	else if (R.Type == MakeTag("KEYM"))
	{
		Out.Kind = EItemKind::Key;
		ItemValueWeight(R, Out);
	}
	else
	{
		Out.Kind = EItemKind::Book;
		ItemValueWeight(R, Out);
	}
	return true;
}

bool CEData::DecodeObjectMod(const FRecordData& R, FObjectModInfo& Out)
{
	if (R.Type != MakeTag("OMOD")) return false;
	Out = FObjectModInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Model = ItemModelPath(R, MakeTag("MODL"));
	Out.bCollection = (R.Flags & 0x80) != 0; // the record's Mod Collection flag
	// DATA: include count, property count (u32), two bools, form type (u32), max rank, tier offset (u8), attach point,
	// attach parent slots (u32 count + ids), items (u32 count + 8 bytes each), then includes of 7 bytes.
	const TConstArrayView<uint8> B = R.Get(MakeTag("DATA"));
	if (B.Num() < 24) return true;
	auto U32 = [&](int64 At) { uint32 V = 0; if (At + 4 <= B.Num()) FMemory::Memcpy(&V, B.GetData() + At, 4); return V; };
	const uint32 Includes = U32(0);
	if (const uint32 Point = U32(16)) Out.AttachPoint = R.ResolveFormId(Point);
	int64 At = 20;
	At += 4 + int64(U32(At)) * 4;
	At += 4 + int64(U32(At)) * 8;
	for (uint32 i = 0; i < Includes && At + 7 <= B.Num(); ++i, At += 7)
	{
		if (const uint32 Id = U32(At)) Out.Includes.Add({ R.ResolveFormId(Id), B[At + 5] != 0 });
	}
	// Then the properties, 24 bytes each: value type, function, property id, two values, step.
	const uint32 NumProperties = U32(4);
	for (uint32 i = 0; i < NumProperties && At + 24 <= B.Num(); ++i, At += 24)
	{
		FObjectModInfo::FProperty& P = Out.Properties.AddDefaulted_GetRef();
		P.ValueType = B[At];
		P.Function = B[At + 4];
		P.Property = uint16(B[At + 8] | B[At + 9] << 8);
		P.Value1 = U32(At + 12);
		P.Value2 = U32(At + 16);
		if ((P.ValueType == 4 || P.ValueType == 6) && P.Value1) P.Form = R.ResolveFormId(P.Value1);
	}
	return true;
}

void CEData::DecodeDefaultTemplateMods(const FRecordData& R, TArray<FFormKey>& Out)
{
	ItemDefaultMods(R, Out);
}

bool CEData::DecodeProjectile(const FRecordData& R, FProjectileInfo& Out)
{
	if (R.Type != MakeTag("PROJ")) return false;
	Out = FProjectileInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	const uint32 D = MakeTag("DNAM");
	R.Read(D, 0, Out.Flags);
	R.Read(D, 2, Out.Type);
	R.Read(D, 4, Out.Gravity);
	R.Read(D, 8, Out.Speed);
	R.Read(D, 12, Out.Range);
	Out.Light = R.GetFormKey(D, 16);
	R.Read(D, 28, Out.ExplosionTimer);
	Out.Explosion = R.GetFormKey(D, 32);
	Out.Model = ItemModelPath(R, MakeTag("MODL"));
	return true;
}

bool CEData::DecodeExplosion(const FRecordData& R, FExplosionInfo& Out)
{
	if (R.Type != MakeTag("EXPL")) return false;
	Out = FExplosionInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Model = ItemModelPath(R, MakeTag("MODL"));
	const uint32 D = MakeTag("DATA");
	Out.Light = R.GetFormKey(D, 0);
	Out.Sound = R.GetFormKey(D, 4);
	Out.Sound2 = R.GetFormKey(D, 8);
	Out.ImpactData = R.GetFormKey(D, 12);
	Out.PlacedObject = R.GetFormKey(D, 16);
	Out.SpawnProjectile = R.GetFormKey(D, 20);
	R.Read(D, 24, Out.Force);
	R.Read(D, 28, Out.Damage);
	R.Read(D, 32, Out.InnerRadius);
	R.Read(D, 36, Out.OuterRadius);
	R.Read(D, 48, Out.Flags);
	return true;
}

bool CEData::DecodeHazard(const FRecordData& R, FHazardInfo& Out)
{
	if (R.Type != MakeTag("HAZD")) return false;
	Out = FHazardInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	Out.Model = ItemModelPath(R, MakeTag("MODL"));
	const uint32 D = MakeTag("DNAM");
	R.Read(D, 0, Out.Limit);
	R.Read(D, 4, Out.Radius);
	R.Read(D, 8, Out.Lifetime);
	R.Read(D, 16, Out.TargetInterval);
	R.Read(D, 20, Out.Flags);
	Out.Spell = R.GetFormKey(D, 24);
	Out.Light = R.GetFormKey(D, 28);
	Out.Sound = R.GetFormKey(D, 36);
	return true;
}

void CEData::DecodeInventory(const FRecordData& R, TArray<FInventoryEntry>& Out)
{
	const uint32 Tag = MakeTag("CNTO");
	for (int32 i = 0; i < R.Count(Tag); ++i)
	{
		FInventoryEntry Entry;
		uint32 Id = 0;
		if (!R.Read(Tag, 0, Id, i) || !Id) continue;
		Entry.Item = R.ResolveFormId(Id);
		R.Read(Tag, 4, Entry.Count, i);
		if (Entry.Count > 0) Out.Add(Entry);
	}
}
