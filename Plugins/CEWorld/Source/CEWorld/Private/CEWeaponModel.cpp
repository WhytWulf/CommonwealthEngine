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

void CEWorld::ApplyWeaponMods(const FCEGameData& Data, FItemRecordInfo& Weapon)
{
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

bool CEWorld::AssembleWeapon(const FCEGameData& Data, const FFormKey& Weapon, TArray<FCEWeaponPart>& OutParts, FString& OutError)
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
