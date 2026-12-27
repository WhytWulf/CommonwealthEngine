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
	/** DAMA: (damage type, amount) pairs. */
	void ReadDamageTypes(const FRecordData& R, FItemRecordInfo& Out)
	{
		const TConstArrayView<uint8> Typed = R.Get(MakeTag("DAMA"));
		for (int32 o = 0; o + 8 <= Typed.Num(); o += 8)
		{
			uint32 Type = 0, Amount = 0;
			FMemory::Memcpy(&Type, Typed.GetData() + o, 4);
			FMemory::Memcpy(&Amount, Typed.GetData() + o + 4, 4);
			if (Type && Amount < 100000) Out.DamageTypes.Emplace(R.ResolveFormId(Type), int32(Amount));
		}
	}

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
	Out.NamingRules = R.GetFormKey(MakeTag("INRD"));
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
		uint32 OnHit = 0;
		if (R.Read(D, 36, OnHit)) Out.OnHit = uint8(FMath::Min<uint32>(OnHit, 3));
		uint16 Capacity = 0;
		if (R.Read(D, 52, Capacity)) Out.Capacity = Capacity;
		uint8 Animation = 0;
		if (R.Read(D, 54, Animation) && Animation <= uint8(EWeaponAnimation::Mine)) Out.Animation = EWeaponAnimation(Animation);
		R.Read(D, 59, Out.Weight);
		uint32 Value = 0;
		if (R.Read(D, 63, Value)) Out.Value = int32(Value);
		uint16 Damage = 0;
		if (R.Read(D, 67, Damage)) Out.Damage = Damage;
		ReadDamageTypes(R, Out);
		for (const TPair<FFormKey, int32>& T : Out.DamageTypes) Out.TypedDamage += T.Value;
		if (const FFormKey Ench = R.GetFormKey(MakeTag("EITM")); !Ench.IsNull()) Out.Enchantments.Add(Ench);
		R.Read(MakeTag("CRDT"), 0, Out.CritDamageMult);
		Out.CritEffect = R.GetFormKey(MakeTag("CRDT"), 8);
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
		Out.Zoom.bHasScope = (Out.WeaponFlags & 0x200000) != 0;
		Out.ZoomData = R.GetFormKey(MakeTag("WZMD"));
		R.Read(MakeTag("FNAM"), 24, Out.SightedTransitionSeconds);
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
		// Resistances to damage types other than physical, and the mods it comes with (armour's materials, linings).
		ReadDamageTypes(R, Out);
		ItemDefaultMods(R, Out.DefaultMods);
		if (const FFormKey Ench = R.GetFormKey(MakeTag("EITM")); !Ench.IsNull()) Out.Enchantments.Add(Ench);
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
	Out.LooseMod = R.GetFormKey(MakeTag("LNAM"));
	{
		const TConstArrayView<uint8> Targets = R.Get(MakeTag("MNAM"));
		for (int32 i = 0; i + 4 <= Targets.Num(); i += 4)
		{
			uint32 Id = 0;
			FMemory::Memcpy(&Id, Targets.GetData() + i, 4);
			if (Id) Out.TargetKeywords.Add(R.ResolveFormId(Id));
		}
	}
	// DATA: include count, property count (u32), two bools, form type (u32), max rank, tier offset (u8), attach point,
	// attach parent slots (u32 count + ids), items (u32 count + 8 bytes each), then includes of 7 bytes.
	const TConstArrayView<uint8> B = R.Get(MakeTag("DATA"));
	if (B.Num() < 24) return true;
	auto U32 = [&](int64 At) { uint32 V = 0; if (At + 4 <= B.Num()) FMemory::Memcpy(&V, B.GetData() + At, 4); return V; };
	const uint32 Includes = U32(0);
	if (const uint32 Point = U32(16)) Out.AttachPoint = R.ResolveFormId(Point);
	int64 At = 20;
	Out.FormType = U32(10);
	for (uint32 i = 0, N = U32(At); i < N && At + 8 + i * 4 <= B.Num(); ++i)
	{
		if (const uint32 Slot = U32(At + 4 + i * 4)) Out.AttachParentSlots.Add(R.ResolveFormId(Slot));
	}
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

bool CEData::DecodeZoom(const FRecordData& R, FWeaponZoom& Out)
{
	if (R.Type != MakeTag("ZOOM")) return false;
	const bool bScope = Out.bHasScope;
	Out = FWeaponZoom();
	Out.bHasScope = bScope;
	const uint32 G = MakeTag("GNAM");
	R.Read(G, 0, Out.FovMult);
	R.Read(G, 4, Out.Overlay);
	Out.ImageSpaceModifier = R.GetFormKey(G, 8);
	R.Read(G, 12, Out.CameraOffset.X);
	R.Read(G, 16, Out.CameraOffset.Y);
	R.Read(G, 20, Out.CameraOffset.Z);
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
	Out.Enchantment = R.GetFormKey(MakeTag("EITM"));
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
	R.Read(D, 40, Out.TaperFullRadius);
	R.Read(D, 44, Out.TaperWeight);
	R.Read(D, 48, Out.TaperCurve);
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

bool CEData::DecodeDestruction(const FRecordData& R, FDestructionInfo& Out)
{
	Out = FDestructionInfo();
	// The fields in order: DEST (health, stage count, flags), then per stage DSTD, optional DSTA / DMDL, DSTF.
	FDestructionStage* Stage = nullptr;
	bool bIn = false;
	for (const FRecordData::FField& F : R.Fields)
	{
		const uint8* B = R.Data.GetData() + F.Offset;
		if (F.Tag == MakeTag("DEST") && F.Size >= 6)
		{
			FMemory::Memcpy(&Out.Health, B, 4);
			Out.Flags = B[5];
			bIn = true;
		}
		else if (!bIn) continue;
		else if (F.Tag == MakeTag("DSTD") && F.Size >= 20)
		{
			Stage = &Out.Stages.AddDefaulted_GetRef();
			Stage->HealthPercent = B[0];
			Stage->Index = B[1];
			Stage->ModelStage = B[2];
			Stage->Flags = B[3];
			FMemory::Memcpy(&Stage->SelfDamagePerSecond, B + 4, 4);
			uint32 Id = 0;
			FMemory::Memcpy(&Id, B + 8, 4);
			Stage->Explosion = Id ? R.ResolveFormId(Id) : FFormKey();
			FMemory::Memcpy(&Id, B + 12, 4);
			Stage->Debris = Id ? R.ResolveFormId(Id) : FFormKey();
			FMemory::Memcpy(&Stage->DebrisCount, B + 16, 4);
		}
		else if (Stage && F.Tag == MakeTag("DMDL") && F.Size > 1)
		{
			Stage->Model = CEData::MeshDataPath(FString(FCStringAnsi::Strnlen(reinterpret_cast<const ANSICHAR*>(B), F.Size), reinterpret_cast<const ANSICHAR*>(B)));
		}
		else if (Stage && F.Tag == MakeTag("DSTA") && F.Size > 1)
		{
			Stage->Sequence = FString(FCStringAnsi::Strnlen(reinterpret_cast<const ANSICHAR*>(B), F.Size), reinterpret_cast<const ANSICHAR*>(B));
		}
		else if (F.Tag == MakeTag("DSTF")) Stage = nullptr;
		else if (F.Tag != MakeTag("DAMC") && F.Tag != MakeTag("DMDT") && F.Tag != MakeTag("DMDC") && F.Tag != MakeTag("DMDS")) bIn = Stage != nullptr;
	}
	return Out.IsValid();
}

bool CEData::DecodeMagicEffect(const FRecordData& R, FMagicEffectInfo& Out)
{
	if (R.Type != MakeTag("MGEF")) return false;
	Out = FMagicEffectInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	const uint32 D = MakeTag("DATA");
	R.Read(D, 0, Out.Flags);
	Out.AssociatedItem = R.GetFormKey(D, 8);
	Out.ResistValue = R.GetFormKey(D, 16);
	Out.HitShader = R.GetFormKey(D, 32);
	R.Read(D, 60, Out.SecondValueWeight);
	R.Read(D, 64, Out.Archetype);
	Out.ImageSpaceModifier = R.GetFormKey(D, 132);
	Out.Perk = R.GetFormKey(D, 136);
	Out.ActorValue = R.GetFormKey(D, 68);
	Out.Projectile = R.GetFormKey(D, 72);
	Out.Explosion = R.GetFormKey(D, 76);
	R.Read(D, 80, Out.CastingType);
	R.Read(D, 84, Out.Delivery);
	Out.SecondActorValue = R.GetFormKey(D, 88);
	Out.HitArt = R.GetFormKey(D, 96);
	ReadItemForms(R, MakeTag("KWDA"), Out.Keywords);
	return true;
}

bool CEData::DecodeSpell(const FRecordData& R, FSpellInfo& Out)
{
	Out = FSpellInfo();
	Out.EditorId = R.GetString(MakeTag("EDID"));
	if (R.Type == MakeTag("SPEL"))
	{
		R.Read(MakeTag("SPIT"), 8, Out.Type);
		R.Read(MakeTag("SPIT"), 16, Out.CastingType);
		R.Read(MakeTag("SPIT"), 20, Out.Delivery);
	}
	FEffectItem* Item = nullptr;
	for (int32 FieldIndex = 0; FieldIndex < R.Fields.Num(); ++FieldIndex)
	{
		const FRecordData::FField& F = R.Fields[FieldIndex];
		const uint8* B = R.Data.GetData() + F.Offset;
		if (Item) Item->EndField = FieldIndex;
		if (F.Tag == MakeTag("EFID") && F.Size >= 4)
		{
			uint32 Id = 0;
			FMemory::Memcpy(&Id, B, 4);
			Item = Id ? &Out.Effects.AddDefaulted_GetRef() : nullptr;
			if (Item) { Item->Effect = R.ResolveFormId(Id); Item->FirstField = FieldIndex + 1; Item->EndField = FieldIndex + 1; }
		}
		else if (Item && F.Tag == MakeTag("EFIT") && F.Size >= 12)
		{
			FMemory::Memcpy(&Item->Magnitude, B, 4);
			FMemory::Memcpy(&Item->Area, B + 4, 4);
			FMemory::Memcpy(&Item->Duration, B + 8, 4);
		}
		else if (Item && F.Tag == MakeTag("CTDA")) Item->bConditional = true;
		else if (Item && F.Tag != MakeTag("CIS1") && F.Tag != MakeTag("CIS2") && F.Tag != MakeTag("EFIT")) Item = nullptr; // (its list ends)
	}
	if (Item) Item->EndField = R.Fields.Num();
	return Out.Effects.Num() > 0;
}

void CEData::ChangeDamageType(TArray<TPair<FFormKey, int32>>& Types, const FFormKey& Type, int32 Amount, uint8 Function)
{
	const int32 At = Types.IndexOfByPredicate([&](const TPair<FFormKey, int32>& T) { return T.Key == Type; });
	if (Function == 1)
	{
		if (At != INDEX_NONE) Types.RemoveAt(At);
		return;
	}
	if (At == INDEX_NONE) Types.Emplace(Type, Amount);
	else if (Function == 0) Types[At].Value = Amount;
	else Types[At].Value += Amount;
}
