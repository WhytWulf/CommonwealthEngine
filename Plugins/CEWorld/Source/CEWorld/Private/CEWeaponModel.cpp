// SPDX-License-Identifier: MIT
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEGameData.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"

void CEWorld::AssembleParts(const FString& Root, const TArray<FString>& ModModels, TFunctionRef<const FNifMesh*(const FString& Model)> Points,
	TArray<FCEWeaponPart>& OutParts)
{
	struct FOpen { FString Name; FNifTransform Transform; };
	TArray<FOpen> Open;
	auto Place = [&](const FString& Model, const FNifTransform& At)
	{
		OutParts.Add({ Model, At });
		if (const FNifMesh* Mesh = Points(Model))
		{
			for (const FNifConnectPoint& P : Mesh->ConnectParents) Open.Add({ P.Name, At.Then(P.Transform) });
		}
	};
	if (!Root.IsEmpty()) Place(Root, FNifTransform());
	// Each pass places the mods that fit something open (a barrel goes on once the receiver is there).
	TArray<FString> Left = ModModels;
	for (bool bPlaced = true; bPlaced && Left.Num();)
	{
		bPlaced = false;
		for (int32 i = 0; i < Left.Num(); ++i)
		{
			const FNifMesh* Mesh = Points(Left[i]);
			if (!Mesh) { Left.RemoveAt(i--); continue; }
			int32 Found = INDEX_NONE;
			for (const FString& Child : Mesh->ConnectChildren)
			{
				if (!Child.StartsWith(TEXT("C-"))) continue;
				const FString Want = TEXT("P-") + Child.Mid(2);
				Found = Open.IndexOfByPredicate([&](const FOpen& O) { return O.Name.Equals(Want, ESearchCase::IgnoreCase); });
				if (Found != INDEX_NONE) break;
			}
			// A part with no child points goes on the root (whole-weapon models).
			if (Found == INDEX_NONE && Mesh->ConnectChildren.Num()) continue;
			const FNifTransform At = Found == INDEX_NONE ? FNifTransform() : Open[Found].Transform;
			if (Found != INDEX_NONE) Open.RemoveAt(Found);
			Place(Left[i], At);
			Left.RemoveAt(i--);
			bPlaced = true;
		}
	}
}

void CEWorld::ForEachWeaponMod(const FCEGameData& Data, const FItemRecordInfo& Weapon, TFunctionRef<void(const FObjectModInfo& Mod)> Visit)
{
	TSet<FFormKey> Seen;
	TFunction<void(const FFormKey&, int32)> Expand = [&](const FFormKey& Mod, int32 Depth)
	{
		if (Depth > 8 || Seen.Contains(Mod)) return;
		Seen.Add(Mod);
		FRecordData ModRecord;
		FObjectModInfo ModInfo;
		FString Error;
		if (!Data.GetDatabase().Read(Mod, ModRecord, Error) || !CEData::DecodeObjectMod(ModRecord, ModInfo)) return;
		if (ModInfo.bCollection)
		{
			if (ModInfo.Includes.Num()) Expand(ModInfo.Includes[0].Mod, Depth + 1);
			return;
		}
		Visit(ModInfo);
		for (const FObjectModInfo::FInclude& Include : ModInfo.Includes)
		{
			if (!Include.bOptional) Expand(Include.Mod, Depth + 1);
		}
	};
	for (const FFormKey& Mod : Weapon.DefaultMods) Expand(Mod, 0);
}

void CEWorld::AttachMods(const FCEGameData& Data, TArray<FFormKey>& Mods, TConstArrayView<FFormKey> Attached)
{
	if (Attached.IsEmpty()) return;
	auto PointOf = [&Data](const FFormKey& Mod)
	{
		FRecordData Record;
		FObjectModInfo Info;
		FString Error;
		return Data.GetDatabase().Read(Mod, Record, Error) && CEData::DecodeObjectMod(Record, Info) ? Info.AttachPoint : FFormKey();
	};
	for (const FFormKey& Mod : Attached)
	{
		if (Mod.IsNull() || Mods.Contains(Mod)) continue;
		if (const FFormKey Point = PointOf(Mod); !Point.IsNull())
		{
			Mods.RemoveAll([&](const FFormKey& Other) { return PointOf(Other) == Point; });
		}
		Mods.Add(Mod);
	}
}

FString CEWorld::FirstPersonPartModel(const FCEGameData& Data, const FString& Model)
{
	if (!Model.EndsWith(TEXT(".nif"), ESearchCase::IgnoreCase)) return Model;
	const FString Candidate = Model.LeftChop(4) + TEXT("_1.nif");
	return Data.GetVfs().Exists(Candidate) ? Candidate : Model;
}

namespace
{
	/** Mods' form lists (keywords, enchantments): 0 set / 2 add put it on, 1 removes it. */
	void ChangeForms(TArray<FFormKey>& Forms, const FObjectModInfo::FProperty& P)
	{
		if (P.Form.IsNull()) return;
		if (P.Function == 1) Forms.Remove(P.Form);
		else Forms.AddUnique(P.Form);
	}
	/** Mods' actor values (form + float): 0 set, 1 remove, 2 add. */
	void ChangeValues(TArray<TPair<FFormKey, float>>& Values, const FObjectModInfo::FProperty& P)
	{
		if (P.Form.IsNull() || P.ValueType != 6) return;
		float X = 0.f;
		FMemory::Memcpy(&X, &P.Value2, 4);
		const int32 At = Values.IndexOfByPredicate([&](const TPair<FFormKey, float>& V) { return V.Key == P.Form; });
		if (P.Function == 1) { if (At != INDEX_NONE) Values.RemoveAt(At); return; }
		if (At == INDEX_NONE) Values.Emplace(P.Form, X);
		else if (P.Function == 0) Values[At].Value = X;
		else Values[At].Value += X;
	}
}

void CEWorld::ApplyWeaponMods(const FCEGameData& Data, FItemRecordInfo& Weapon, TConstArrayView<FFormKey> Attached)
{
	AttachMods(Data, Weapon.DefaultMods, Attached);
	// The zoom: the record a mod sets (ZoomData, 67: a scope's) or the weapon's own, then the mods' zoom properties.
	if (Weapon.Kind == EItemKind::Weapon)
	{
		FFormKey ZoomForm = Weapon.ZoomData;
		ForEachWeaponMod(Data, Weapon, [&](const FObjectModInfo& Mod)
		{
			for (const FObjectModInfo::FProperty& P : Mod.Properties)
			{
				if (P.Property == 67 && !P.Form.IsNull() && P.Function == 0) ZoomForm = P.Form;
				if (P.Property == 48 && P.ValueType == 2) Weapon.Zoom.bHasScope = P.Value1 != 0;
			}
		});
		FRecordData ZoomRecord;
		FString Error;
		if (!ZoomForm.IsNull() && Data.GetDatabase().Read(ZoomForm, ZoomRecord, Error)) CEData::DecodeZoom(ZoomRecord, Weapon.Zoom);
		ForEachWeaponMod(Data, Weapon, [&Weapon](const FObjectModInfo& Mod)
		{
			for (const FObjectModInfo::FProperty& P : Mod.Properties)
			{
				// Float properties: 0 set, 1 multiply and add (by the value's fraction), 2 add.
				auto Float = [&P](float& Value)
				{
					if (P.ValueType != 1) return;
					float X = 0.f;
					FMemory::Memcpy(&X, &P.Value1, 4);
					Value = P.Function == 0 ? X : P.Function == 1 ? Value + Value * X : Value + X;
				};
				switch (P.Property)
				{
				case 49: Float(Weapon.Zoom.FovMult); break;
				case 68: if (P.ValueType == 5 || P.ValueType == 0) Weapon.Zoom.Overlay = P.Value1; break;
				case 69: if (!P.Form.IsNull()) Weapon.Zoom.ImageSpaceModifier = P.Function == 1 ? FFormKey() : P.Form; break;
				case 70: Float(Weapon.Zoom.CameraOffset.X); break;
				case 71: Float(Weapon.Zoom.CameraOffset.Y); break;
				case 72: Float(Weapon.Zoom.CameraOffset.Z); break;
				case 83: Float(Weapon.SightedTransitionSeconds); break;
				default: break;
				}
			}
		});
	}
	// Damage: AttackDamage (28, a float: set, or percentages of the base that add up, or a flat amount) and
	// DamageTypeValues (77: a damage type's amount set, removed or added).
	if (Weapon.Kind == EItemKind::Weapon)
	{
		float Base = float(Weapon.Damage), Percent = 0.f, Flat = 0.f;
		bool bDamageMods = false;
		ForEachWeaponMod(Data, Weapon, [&](const FObjectModInfo& Mod)
		{
			for (const FObjectModInfo::FProperty& P : Mod.Properties)
			{
				if (P.Property == 28 && P.ValueType == 1)
				{
					float X = 0.f;
					FMemory::Memcpy(&X, &P.Value1, 4);
					if (P.Function == 0) Base = X; else if (P.Function == 1) Percent += X; else Flat += X;
					bDamageMods = true;
				}
				else if (P.Property == 77 && !P.Form.IsNull())
				{
					CEData::ChangeDamageType(Weapon.DamageTypes, P.Form, int32(P.Value2), P.Function);
					bDamageMods = true;
				}
				// What a mod adds to the weapon itself: keywords (31; a legendary's, a grip's), enchantments (65), actor
				// values for its wielder (94), the critical multiplier (90) and critical effect (62).
				else if (P.Property == 31) ChangeForms(Weapon.Keywords, P);
				else if (P.Property == 65) ChangeForms(Weapon.Enchantments, P);
				else if (P.Property == 94) ChangeValues(Weapon.ActorValues, P);
				else if (P.Property == 90 && P.ValueType == 1)
				{
					float X = 0.f;
					FMemory::Memcpy(&X, &P.Value1, 4);
					Weapon.CritDamageMult = P.Function == 0 ? X : P.Function == 1 ? Weapon.CritDamageMult * (1.f + X) : Weapon.CritDamageMult + X;
				}
				else if (P.Property == 62 && !P.Form.IsNull()) Weapon.CritEffect = P.Function == 1 ? FFormKey() : P.Form;
			}
		});
		if (bDamageMods)
		{
			Weapon.Damage = FMath::Max(0, FMath::RoundToInt(Base * (1.f + Percent) + Flat));
			Weapon.TypedDamage = 0;
			for (const TPair<FFormKey, int32>& T : Weapon.DamageTypes) Weapon.TypedDamage += T.Value;
		}
	}
	ForEachWeaponMod(Data, Weapon, [&Weapon](const FObjectModInfo& Mod)
	{
		for (const FObjectModInfo::FProperty& P : Mod.Properties)
		{
			// Magazine size (12, AmmoCapacity, an int): set or add (mods' drum magazines).
			if (P.Property == 12 && P.ValueType == 0)
			{
				if (P.Function == 0) Weapon.Capacity = int32(P.Value1);
				else if (P.Function == 2) Weapon.Capacity += int32(P.Value1);
				continue;
			}
			// Ammo (61): what a receiver chambers (Combined Arms' AKM on the pipe gun's record shoots 7.62).
			if (P.Property == 61 && !P.Form.IsNull() && P.Function == 0)
			{
				Weapon.Ammo = P.Form;
				continue;
			}
			if (P.Form.IsNull() || P.Function == 1) continue;
			switch (P.Property)
			{
			case 52: Weapon.AttackSound = P.Form; break;
			case 53: Weapon.Attack2DSound = P.Form; break;
			case 54: Weapon.AttackLoopSound = P.Form; break;
			case 55: Weapon.AttackFailSound = P.Form; break;
			case 57: Weapon.EquipSound = P.Form; break;
			case 58: Weapon.UnequipSound = P.Form; break;
			// The projectile it fires instead of its ammo's (80: a launcher's muzzle picks its rocket).
			case 80: Weapon.Projectile = P.Form; break;
			default: break;
			}
		}
	});
	// Guns that fire their shot from their own animations (mods do) have no attack sound here: the first weapon in
	// load order that shoots the same ammo lends its sounds.
	if (Weapon.Kind == EItemKind::Weapon && Weapon.AttackSound.IsNull() && !Weapon.Ammo.IsNull())
	{
		static FCriticalSection Lock;
		static TMap<TPair<const FCEGameData*, FFormKey>, FItemRecordInfo> Lenders;
		FScopeLock Guard(&Lock);
		const TPair<const FCEGameData*, FFormKey> Key(&Data, Weapon.Ammo);
		FItemRecordInfo* Lender = Lenders.Find(Key);
		if (!Lender)
		{
			// A plain one if there is: not a silenced variant.
			Lender = &Lenders.Add(Key);
			for (const FFormKey& Form : Data.GetDatabase().GetFormsOfType(CEData::MakeTag("WEAP")))
			{
				FRecordData R, SoundRecord;
				FItemRecordInfo Other;
				FString Error;
				if (!Data.GetDatabase().Read(Form, R, Error) || !CEData::DecodeItem(R, Other) || Other.Ammo != Weapon.Ammo || Other.AttackSound.IsNull()) continue;
				const FString SoundId = Data.GetDatabase().Read(Other.AttackSound, SoundRecord, Error) ? SoundRecord.GetString(CEData::MakeTag("EDID")) : FString();
				const bool bQuiet = SoundId.Contains(TEXT("Silenc")) || SoundId.Contains(TEXT("Suppress"));
				if (Lender->AttackSound.IsNull() || !bQuiet) *Lender = Other;
				if (!bQuiet) break;
			}
			// Only silenced ones: their plain sound, by name (WPNPistolAFireSilenced: WPNPistolAFire).
			FRecordData SoundRecord;
			FString Error;
			if (!Lender->AttackSound.IsNull() && Data.GetDatabase().Read(Lender->AttackSound, SoundRecord, Error))
			{
				FString Plain = SoundRecord.GetString(CEData::MakeTag("EDID"));
				if (Plain.ReplaceInline(TEXT("Silenced"), TEXT("")) + Plain.ReplaceInline(TEXT("Suppressed"), TEXT("")) > 0)
				{
					const FFormKey Found = Data.GetDatabase().FindByEditorId(CEData::MakeTag("SNDR"), Plain);
					if (!Found.IsNull()) Lender->AttackSound = Found;
				}
			}
		}
		Weapon.AttackSound = Lender->AttackSound;
		if (Weapon.Attack2DSound.IsNull()) Weapon.Attack2DSound = Lender->Attack2DSound;
		if (Weapon.EquipSound.IsNull()) Weapon.EquipSound = Lender->EquipSound;
		if (Weapon.UnequipSound.IsNull()) Weapon.UnequipSound = Lender->UnequipSound;
		if (Weapon.AttackFailSound.IsNull()) Weapon.AttackFailSound = Lender->AttackFailSound;
	}
}

bool CEWorld::AssembleWeapon(const FCEGameData& Data, const FFormKey& Weapon, TArray<FCEWeaponPart>& OutParts, FString& OutError,
	TConstArrayView<FFormKey> Attached)
{
	FRecordData Record;
	FItemRecordInfo Info;
	if (!Data.GetDatabase().Read(Weapon, Record, OutError) || !CEData::DecodeItem(Record, Info) || Info.Kind != EItemKind::Weapon)
	{
		if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("%s isn't a weapon"), *Weapon.ToString());
		return false;
	}
	// A collection applies one of its mods (the first: what a fresh one looks like); a mod applies itself and
	// what it includes (a receiver bringing its sights).
	TArray<FString> ModModels;
	TSet<FFormKey> Seen;
	TFunction<void(const FFormKey&, int32)> Expand = [&](const FFormKey& Mod, int32 Depth)
	{
		if (Depth > 8 || Seen.Contains(Mod)) return;
		Seen.Add(Mod);
		FRecordData ModRecord;
		FObjectModInfo ModInfo;
		FString Error;
		if (!Data.GetDatabase().Read(Mod, ModRecord, Error) || !CEData::DecodeObjectMod(ModRecord, ModInfo)) return;
		if (ModInfo.bCollection)
		{
			if (ModInfo.Includes.Num()) Expand(ModInfo.Includes[0].Mod, Depth + 1);
			return;
		}
		if (!ModInfo.Model.IsEmpty()) ModModels.AddUnique(ModInfo.Model);
		for (const FObjectModInfo::FInclude& Include : ModInfo.Includes)
		{
			if (!Include.bOptional) Expand(Include.Mod, Depth + 1);
		}
	};
	AttachMods(Data, Info.DefaultMods, Attached);
	for (const FFormKey& Mod : Info.DefaultMods) Expand(Mod, 0);
	TMap<FString, TSharedPtr<FNifMesh>> Read;
	auto Points = [&](const FString& Model) -> const FNifMesh*
	{
		if (TSharedPtr<FNifMesh>* Found = Read.Find(Model)) return Found->Get();
		TSharedPtr<FNifMesh> Mesh;
		TArray64<uint8> Bytes;
		FString Error;
		if (Data.GetVfs().ReadFile(Model, Bytes, Error))
		{
			Mesh = MakeShared<FNifMesh>();
			if (!CEData::ReadNif(Bytes, *Mesh, Error)) Mesh.Reset();
		}
		Read.Add(Model, Mesh);
		return Mesh.Get();
	};
	OutParts.Reset();
	AssembleParts(Info.Model, ModModels, Points, OutParts);
	return OutParts.Num() > 0;
}

void CEWorld::ApplyArmorMods(const FCEGameData& Data, FItemRecordInfo& Armor, TConstArrayView<FFormKey> Attached)
{
	if (Armor.Kind != EItemKind::Apparel) return;
	AttachMods(Data, Armor.DefaultMods, Attached);
	// Rating (6: set, percentages of the base that add up, or a flat amount; an int or a float) and DamageTypeValue
	// (9: a resistance set, removed or added).
	float Base = float(Armor.ArmorRating), Percent = 0.f, Flat = 0.f;
	bool bRatingMods = false;
	ForEachWeaponMod(Data, Armor, [&](const FObjectModInfo& Mod)
	{
		for (const FObjectModInfo::FProperty& P : Mod.Properties)
		{
			if (P.Property == 6 && (P.ValueType == 0 || P.ValueType == 1))
			{
				float X = float(int32(P.Value1));
				if (P.ValueType == 1) FMemory::Memcpy(&X, &P.Value1, 4);
				if (P.Function == 0) Base = X; else if (P.Function == 1) Percent += X; else Flat += X;
				bRatingMods = true;
			}
			else if (P.Property == 9 && !P.Form.IsNull()) CEData::ChangeDamageType(Armor.DamageTypes, P.Form, int32(P.Value2), P.Function);
			else if (P.Property == 0) ChangeForms(Armor.Enchantments, P);
			else if (P.Property == 3) ChangeForms(Armor.Keywords, P);
			else if (P.Property == 10) ChangeValues(Armor.ActorValues, P);
		}
	});
	if (bRatingMods) Armor.ArmorRating = FMath::Max(0, FMath::RoundToInt(Base * (1.f + Percent) + Flat));
}

TArray<FFormKey> CEWorld::MaterialSwapsOf(const FCEGameData& Data, const FFormKey& Item, TConstArrayView<FFormKey> Attached)
{
	TArray<FFormKey> Out;
	FRecordData Record;
	FItemRecordInfo Info;
	FString Error;
	if (Item.IsNull() || !Data.GetDatabase().Read(Item, Record, Error) || !CEData::DecodeItem(Record, Info)) return Out;
	AttachMods(Data, Info.DefaultMods, Attached);
	const uint32 Mswp = CEData::MakeTag("MSWP");
	ForEachWeaponMod(Data, Info, [&](const FObjectModInfo& Mod)
	{
		for (const FObjectModInfo::FProperty& P : Mod.Properties)
		{
			if (P.Form.IsNull() || P.Function == 1) continue; // (1: removes a form)
			const FFormDatabase::FLocation* At = Data.GetDatabase().Find(P.Form);
			if (At && At->Type == Mswp && !At->bDeleted) Out.AddUnique(P.Form);
		}
	});
	return Out;
}

TMap<FString, FString> CEWorld::ReadMaterialSwaps(const FCEGameData& Data, TConstArrayView<FFormKey> Swaps)
{
	TMap<FString, FString> Out;
	const uint32 Bnam = CEData::MakeTag("BNAM"), Snam = CEData::MakeTag("SNAM");
	for (const FFormKey& Swap : Swaps)
	{
		FRecordData R;
		FString Error;
		if (!Data.GetDatabase().Read(Swap, R, Error)) continue;
		// (Each original BNAM is followed by its replacement SNAM; an empty replacement leaves it.)
		auto Text = [&R](uint32 Field, int32 i)
		{
			const TConstArrayView<uint8> B = R.Get(Field, i);
			FString S;
			for (const uint8 C : B) { if (!C) break; S.AppendChar(TCHAR(C)); }
			return S;
		};
		const int32 Count = FMath::Min(R.Count(Bnam), R.Count(Snam));
		for (int32 i = 0; i < Count; ++i)
		{
			const FString From = CEData::MaterialDataPath(Text(Bnam, i));
			const FString To = CEData::MaterialDataPath(Text(Snam, i));
			if (!From.IsEmpty() && !To.IsEmpty() && From != To) Out.Add(From, To);
		}
	}
	return Out;
}
